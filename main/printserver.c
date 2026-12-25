#include "esp_ota_ops.h"
#include "soc/soc.h"
#include "soc/usb_struct.h"
#include "portal.h"
#include "ipp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"
#include "usb/usb_host.h"

#define TRANSFER_BUFFER_SIZE 4096
#define DEVICE_ID_MAX_SIZE 1024
#define PRINTER_BOOT_MS 35000
#define PRINTER_INTERFACE 0
#define PRINTER_BULK_OUT 0x01
#define PRINT_PORT 9100
#define POLL_MS 20
#define JOB_IDLE_MS 30000

static const char *TAG = "hp1020_printserver";

extern const uint8_t firmware_start[] asm("_binary_sihp1020_dl_start");
extern const uint8_t firmware_end[] asm("_binary_sihp1020_dl_end");

typedef struct {
    uint8_t pending_address;
    usb_device_handle_t open_device;
    bool disconnected;
} printer_connection_t;

static void client_event(const usb_host_client_event_msg_t *event, void *arg)
{
    printer_connection_t *connection = arg;
    if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        ESP_LOGI(TAG,"USB new device address=%u", (unsigned)event->new_dev.address);
        connection->pending_address = event->new_dev.address;
    } else if (event->event == USB_HOST_CLIENT_EVENT_DEV_GONE &&
               event->dev_gone.dev_hdl == connection->open_device) {
        connection->disconnected = true;
        printer = OFFLINE;
    }
}

static void transfer_complete(usb_transfer_t *transfer)
{
    bool *complete = transfer->context;
    *complete = true;
}

static esp_err_t run_transfer(usb_host_client_handle_t client, usb_transfer_t *transfer)
{
    bool complete = false;
    transfer->callback = transfer_complete;
    transfer->context = &complete;
    esp_err_t result = transfer->bEndpointAddress == 0
        ? usb_host_transfer_submit_control(client, transfer)
        : usb_host_transfer_submit(transfer);
    if (result != ESP_OK) {
        return result;
    }

    int previous = printer;
    bool reported_wait = false;
    while (!complete) {
        result = usb_host_client_handle_events(client, pdMS_TO_TICKS(5000));
        if (result == ESP_ERR_TIMEOUT && !reported_wait) {
            ESP_LOGW(TAG, "Transfer pending on endpoint 0x%02x. Disconnect printer if it does not respond.",
                     transfer->bEndpointAddress);
            reported_wait = true;
            printer = STALLED;
        }
    }

    if (reported_wait) printer = previous;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        ESP_LOGW(TAG, "USB transfer status: %d", transfer->status);
        return ESP_FAIL;
    }
    return ESP_OK;
}


static esp_err_t send_bulk(usb_host_client_handle_t,usb_transfer_t*,const uint8_t*,size_t);
#include "monitor.inc"
#include "testpage.h"
static atomic_int manual;
static bool reopen;
static esp_err_t read_firmware_version(usb_host_client_handle_t client, usb_transfer_t *transfer,
                                      bool *has_version)
{
    // USB Printer Class GET_DEVICE_ID, configuration index 0, interface 0, alternate setting 0.
    const usb_setup_packet_t setup = {
        .bmRequestType = 0xa1,
        .bRequest = 0,
        .wValue = 0,
        .wIndex = 0,
        .wLength = DEVICE_ID_MAX_SIZE,
    };

    transfer->bEndpointAddress = 0;
    transfer->num_bytes = sizeof(setup) + DEVICE_ID_MAX_SIZE;
    memcpy(transfer->data_buffer, &setup, sizeof(setup));
    esp_err_t result = run_transfer(client, transfer);
    if (result != ESP_OK) {
        return result;
    }

    int received = transfer->actual_num_bytes - (int)sizeof(setup);
    const uint8_t *id = transfer->data_buffer + sizeof(setup);
    if (received < 2 || received > DEVICE_ID_MAX_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    int declared = (id[0] << 8) | id[1];
    if (declared < 2) {
        return ESP_ERR_INVALID_SIZE;
    }
    int length = declared < received ? declared : received;
    ESP_LOGI(TAG, "IEEE 1284 Device ID: %.*s", length - 2, (const char *)id + 2);

    *has_version = false;
    for (int i = 2; i + 6 < length; ++i) {
        if ((i == 2 || id[i - 1] == ';') && memcmp(id + i, "FWVER:", 6) == 0 &&
            id[i + 6] != ';' && id[i + 6] != 0) {
            xSemaphoreTake(metrics,portMAX_DELAY);
            int k=0;
            for(int j=i+6;j<length && id[j] && id[j]!=';' && k<31;j++){
                unsigned ch=id[j];
                fwver[k++]=(ch>=32 && ch<127 && ch!=34 && ch!=92)?ch:'_';
            }
            fwver[k]=0;
            xSemaphoreGive(metrics);
            *has_version = true;
            break;
        }
    }
    return ESP_OK;
}

static esp_err_t send_bulk(usb_host_client_handle_t client, usb_transfer_t *transfer,
                           const uint8_t *data, size_t remaining)
{
    transfer->bEndpointAddress = PRINTER_BULK_OUT;

    while (remaining > 0) {
        size_t chunk = remaining < TRANSFER_BUFFER_SIZE ? remaining : TRANSFER_BUFFER_SIZE;
        memcpy(transfer->data_buffer, data, chunk);
        transfer->num_bytes = (int)chunk;
        esp_err_t result = run_transfer(client, transfer);
        if (result != ESP_OK) {
            return result;
        }
        if (transfer->actual_num_bytes != (int)chunk) {
            return ESP_ERR_INVALID_SIZE;
        }
        data += chunk;
        remaining -= chunk;
    }
    return ESP_OK;
}


static void receive_job(int socket_fd, usb_host_client_handle_t client, usb_transfer_t *transfer,
                        const printer_connection_t *connection)
{
    size_t received_total = 0;
    TickType_t last_data = xTaskGetTickCount();
    transfer->bEndpointAddress = PRINTER_BULK_OUT;

    while (!connection->disconnected && !cancelled) {
        usb_host_client_handle_events(client, 0);
        if (connection->disconnected) {
            break;
        }
        ssize_t count = recv(socket_fd, transfer->data_buffer, TRANSFER_BUFFER_SIZE, MSG_DONTWAIT);
        if (count == 0) {
            if (received_total != 0) {
                ESP_LOGI(TAG, "Job sent to printer: %u bytes", (unsigned)received_total);
            }
            return;
        }
        if (count < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                ESP_LOGW(TAG, "TCP job interrupted: errno %d", errno);
                return;
            }
            if (xTaskGetTickCount() - last_data >= pdMS_TO_TICKS(JOB_IDLE_MS)) {
                ESP_LOGW(TAG, "TCP job timed out");
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(POLL_MS));
            continue;
        }

        transfer->num_bytes = (int)count;
        esp_err_t result = run_transfer(client, transfer);
        if (result != ESP_OK || transfer->actual_num_bytes != count) {
            ESP_LOGW(TAG, "USB job interrupted after %u bytes", (unsigned)received_total);
            return;
        }
        received_total += count;
        last_data = xTaskGetTickCount();
    }
    if(!cancelled)ESP_LOGW(TAG, "Printer disconnected during TCP job");
}

// The USB client is owned by app_main. IPP transfers borrow the data
// until app_main acknowledges each request. RAW and IPP share one gate.
typedef struct { const void *data; size_t len; } usb_block_t;
static SemaphoreHandle_t gate;
static QueueHandle_t blocks, replies;

bool printer_command(const char *cmd){
    if(!strcmp(cmd,"cancel")){
        if(printer!=BUSY)return false;
        cancelled=true;
        audit_event(9);
        return true;
    }
    int op=!strcmp(cmd,"test")?1:!strcmp(cmd,"reconnect")?2:0;
    if(!op || xSemaphoreTake(gate,0)!=pdTRUE)return false;
    bool ok=printer==READY && !manual;
    if(ok)manual=op;
    xSemaphoreGive(gate);
    return ok;
}
bool usb_begin(void){
    if(xSemaphoreTake(gate,0)!=pdTRUE) return false;
    if(manual){xSemaphoreGive(gate);return false;}
    cancelled=false;
    int expected=READY;
    if(!atomic_compare_exchange_strong(&printer,&expected,BUSY)){
        xSemaphoreGive(gate);
        return false;
    }
    return true;
}
void usb_finish(void){
    int expected=BUSY;
    atomic_compare_exchange_strong(&printer,&expected,READY);
    xSemaphoreGive(gate);
}
bool usb_write_job(const void *data,size_t len){
    if(printer!=BUSY) return false;
    usb_block_t block={data,len};
    bool ok=false;
    xQueueSend(blocks,&block,portMAX_DELAY);
    xQueueReceive(replies,&ok,portMAX_DELAY);
    return ok;
}

static void serve_printer(usb_host_client_handle_t client, usb_transfer_t *transfer,
                          const printer_connection_t *connection)
{
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(PRINT_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    const int reuse_address = 1;
    int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener < 0 || setsockopt(listener, SOL_SOCKET, SO_REUSEADDR,
                                    &reuse_address, sizeof(reuse_address)) < 0 ||
        fcntl(listener, F_SETFL, O_NONBLOCK) < 0 ||
        bind(listener, (const struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(listener, 1) < 0) {
        printer = FAULT;
        ESP_LOGE(TAG, "Cannot open TCP port %d: errno %d", PRINT_PORT, errno);
        if (listener >= 0) {
            close(listener);
        }
        return;
    }
    xSemaphoreTake(metrics,portMAX_DELAY);
    static bool seen;
    if(seen)reconnects++;
    seen=true;
    log_locked(6);
    xSemaphoreGive(metrics);
    printer = READY;
    ESP_LOGI(TAG, "Printer ready. Listening on TCP %d.", PRINT_PORT);

    while (!connection->disconnected) {
        usb_host_client_handle_events(client, 0);
        if (connection->disconnected) {
            break;
        }
        if(xSemaphoreTake(gate,0)!=pdTRUE){
            usb_block_t block;
            if(xQueueReceive(blocks,&block,pdMS_TO_TICKS(20))==pdTRUE){
                bool ok=send_bulk(client,transfer,block.data,block.len)==ESP_OK;
                xQueueSend(replies,&ok,portMAX_DELAY);
            }
            continue;
        }
        int op=atomic_exchange(&manual,0);
        if(op==2){
            reopen=true;
            printer=INIT;
            xSemaphoreGive(gate);
            break;
        }
        if(op==1){
            cancelled=false;
            printer=BUSY;
            audit_event(8);
            for(size_t i=0;i<sizeof testpage && !cancelled;i+=TRANSFER_BUFFER_SIZE){
                size_t n=sizeof testpage-i;
                if(send_bulk(client,transfer,testpage+i,n>TRANSFER_BUFFER_SIZE?TRANSFER_BUFFER_SIZE:n)!=ESP_OK){
                    audit_event(10);
                    break;
                }
            }
            printer=connection->disconnected?OFFLINE:READY;
            xSemaphoreGive(gate);
            continue;
        }
        monitor_step(client,transfer,connection);
        if(connection->disconnected){xSemaphoreGive(gate);break;}
        int socket_fd = accept(listener, NULL, NULL);
        if (socket_fd >= 0) {
            cancelled=false;
            printer = BUSY;
            struct sockaddr_in local;
            socklen_t len = sizeof local;
            if (getsockname(socket_fd, (struct sockaddr *)&local, &len) == 0 &&
                local.sin_addr.s_addr != inet_addr("192.168.4.1"))
                receive_job(socket_fd, client, transfer, connection);
            close(socket_fd);
            printer = connection->disconnected?OFFLINE:READY;
        }
        xSemaphoreGive(gate);
        if(socket_fd<0) vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
    manual=0;
    printer=OFFLINE;
    // Complete a racing producer before closing the USB handle.
    while(xSemaphoreTake(gate,0)!=pdTRUE){
        usb_block_t block;
        if(xQueueReceive(blocks,&block,pdMS_TO_TICKS(20))==pdTRUE){
            bool ok=false;
            xQueueSend(replies,&ok,portMAX_DELAY);
        }
    }
    xSemaphoreGive(gate);
    close(listener);
    ESP_LOGI(TAG, "Printer disconnected. TCP port %d closed.", PRINT_PORT);
}

static esp_err_t test_printer(usb_host_client_handle_t client, printer_connection_t *connection)
{
    usb_transfer_t *transfer;
    esp_err_t result = usb_host_transfer_alloc(TRANSFER_BUFFER_SIZE, 0, &transfer);
    if (result != ESP_OK) {
        return result;
    }
    transfer->device_handle = connection->open_device;

    bool has_version = false;
    result = read_firmware_version(client, transfer, &has_version);
    if (result == ESP_OK && has_version) {
        ESP_LOGI(TAG, "FWVER found. Firmware is running.");
    } else if (result == ESP_OK) {
        printer = UPLOAD;
        size_t firmware_size = (size_t)(firmware_end - firmware_start);
        ESP_LOGI(TAG, "Sending sihp1020.dl (%u bytes)", (unsigned)firmware_size);
        result = send_bulk(client, transfer, firmware_start, firmware_size);
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "Firmware sent. Waiting 35 seconds for printer startup.");
            for (int i=0; i<PRINTER_BOOT_MS/100 && !connection->disconnected; ++i) {
                usb_host_client_handle_events(client, 0);
                vTaskDelay(pdMS_TO_TICKS(100));
            }

            // Process a disconnect or re-enumeration before sending another request.
            usb_host_client_handle_events(client, 0);
            if (connection->disconnected) {
                ESP_LOGI(TAG, "Printer disconnected. Waiting for USB enumeration.");
            } else {
                result = read_firmware_version(client, transfer, &has_version);
                if (result == ESP_OK && has_version) {
                    ESP_LOGI(TAG, "PASS: FWVER found after upload.");
                } else if (result == ESP_OK) {
                    ESP_LOGW(TAG, "Firmware sent, but FWVER was absent.");
                    result = ESP_ERR_NOT_FOUND;
                }
            }
        }
    }
    if (result == ESP_OK && has_version && !connection->disconnected) {
        serve_printer(client, transfer, connection);
    }
    ESP_ERROR_CHECK(usb_host_transfer_free(transfer));
    return result;
}

static void handle_device(usb_host_client_handle_t client, printer_connection_t *connection)
{
    uint8_t address = connection->pending_address;
    connection->pending_address = 0;
    connection->disconnected = false;
    usb_device_handle_t device;
    esp_err_t result = usb_host_device_open(client, address, &device);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Cannot open USB device: %s", esp_err_to_name(result));
        return;
    }
    connection->open_device = device;

    const usb_device_desc_t *descriptor;
    result = usb_host_get_device_descriptor(device, &descriptor);
    if (result == ESP_OK) {
        ESP_LOGI(TAG, "USB VID:PID=%04x:%04x", descriptor->idVendor, descriptor->idProduct);
    } else {
        ESP_LOGW(TAG, "USB descriptor error: %s", esp_err_to_name(result));
    }
    if (result == ESP_OK && descriptor->idVendor == 0x03f0 && descriptor->idProduct == 0x2b17) {
        printer = INIT;
        ESP_LOGI(TAG, "HP LaserJet 1020 attached");
        result = usb_host_interface_claim(client, device, PRINTER_INTERFACE, 0);
        if (result == ESP_OK) {
            monitor_attach(device);
            result = test_printer(client, connection);
            monitor_detach(client,connection);
            esp_err_t release = usb_host_interface_release(client, device, PRINTER_INTERFACE);
            if (release != ESP_OK) {
                ESP_LOGW(TAG, "Cannot release printer interface: %s", esp_err_to_name(release));
            }
        }
        if (result != ESP_OK) {
            printer = FAULT;
            ESP_LOGW(TAG, "Printer initialization failed: %s", esp_err_to_name(result));
        }
    }
    result = usb_host_device_close(client, device);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Cannot close USB device: %s", esp_err_to_name(result));
    }
    if (connection->disconnected) printer = OFFLINE;
    if(reopen && !connection->disconnected && result==ESP_OK)connection->pending_address=address;
    reopen=false;
    connection->open_device = NULL;
}

static void usb_library_task(void *arg)
{
    while (true) {
        uint32_t events;
        ESP_ERROR_CHECK(usb_host_lib_handle_events(portMAX_DELAY, &events));
    }
}

void app_main(void)
{
    gate=xSemaphoreCreateMutex();
    blocks=xQueueCreate(1,sizeof(usb_block_t));
    replies=xQueueCreate(1,sizeof(bool));
    if(!gate || !blocks || !replies) abort();

    start_wifi();
    ipp_start();

    const usb_host_config_t host_config = {
        .intr_flags = ESP_INTR_FLAG_LOWMED,
        .peripheral_map = 1,
    };
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    ESP_ERROR_CHECK(xTaskCreate(usb_library_task, "usb_library", 4096, NULL, 5, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);

    printer_connection_t connection = {0};
    const usb_host_client_config_t client_config = {
        .max_num_event_msg = 5,
        .async = {
            .client_event_callback = client_event,
            .callback_arg = &connection,
        },
    };
    usb_host_client_handle_t client;
    ESP_ERROR_CHECK(usb_host_client_register(&client_config, &client));
    esp_ota_img_states_t state;
    if(esp_ota_get_state_partition(esp_ota_get_running_partition(),&state)==ESP_OK &&
       state==ESP_OTA_IMG_PENDING_VERIFY)
        ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
    ESP_LOGI(TAG, "USB Host ready. Connect HP LaserJet 1020.");
    uint32_t previous_port = UINT32_MAX;
    unsigned samples = 0;
    while (true) {
        // Read only. PRTPWR is a controller flag, not a VBUS voltage measurement.
        uint32_t port = USB0.hprt;
        if (port != previous_port || samples == 10 || samples == 50 || samples == 150) {
            ESP_LOGI(TAG, "USB HPRT=0x%08x connected=%u enabled=%u lines=%u power_flag=%u",
                     (unsigned)port, (unsigned)(port & 1), (unsigned)((port >> 2) & 1),
                     (unsigned)((port >> 10) & 3), (unsigned)((port >> 12) & 1));
            previous_port = port;
        }
        if (samples < 151) samples++;
        if (connection.pending_address != 0) {
            handle_device(client, &connection);
        } else {
            usb_host_client_handle_events(client, samples < 151 ? pdMS_TO_TICKS(100) : portMAX_DELAY);
        }
    }
}
