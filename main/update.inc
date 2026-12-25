#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
// #ifndef CONFIG_SECURE_SIGNED_ON_UPDATE
// #error Signed updates required
// #endif

static const char *restriction(httpd_req_t *r){
    if(!online || on_setup(r)) return "lan";
    return "";
}
static esp_err_t server_info(httpd_req_t *r){
    char info[150];
    snprintf(info,sizeof info,"{\"version\":\"%.31s\",\"slot\":\"%s\",\"reason\":\"%s\"}",
             esp_app_get_description()->version,esp_ota_get_running_partition()->label,restriction(r));
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,info);
}
static esp_err_t update_server(httpd_req_t *r){
    const char *deny=restriction(r);
    if(*deny) return fail(r,"403 Forbidden",deny);
    const esp_partition_t *target=esp_ota_get_next_update_partition(NULL);
    size_t left=r->content_len;
    if(!target || left>target->size || left<8192 || left%4096)
        return fail(r,"400 Bad Request","image");
    static uint8_t buf[4096];
    size_t have=0;
    while(have<sizeof buf){
        int n=httpd_req_recv(r,(char*)buf+have,sizeof buf-have);
        if(n<=0) return ESP_FAIL;
        have+=n;
    }
    esp_app_desc_t desc;
    memcpy(&desc,buf+sizeof(esp_image_header_t)+sizeof(esp_image_segment_header_t),sizeof desc);
    if(buf[0]!=ESP_IMAGE_HEADER_MAGIC || desc.magic_word!=ESP_APP_DESC_MAGIC_WORD ||
       strncmp(desc.project_name,esp_app_get_description()->project_name,sizeof desc.project_name))
        return fail(r,"400 Bad Request","image");
    esp_ota_handle_t h;
    if(esp_ota_begin(target,OTA_WITH_SEQUENTIAL_WRITES,&h)!=ESP_OK)
        return fail(r,"500 Internal Server Error","flash");
    for(;;){
        if(!have || esp_ota_write(h,buf,have)!=ESP_OK){
            esp_ota_abort(h);
            return fail(r,"409 Conflict","stopped");
        }
        left-=have;
        if(!left) break;
        int n=httpd_req_recv(r,(char*)buf,left<sizeof buf?left:sizeof buf);
        have=n>0?n:0;
    }
    if(esp_ota_end(h)!=ESP_OK) return fail(r,"400 Bad Request","image");
    if(*restriction(r) || esp_ota_set_boot_partition(target)!=ESP_OK)
        return fail(r,"409 Conflict","stopped");
    httpd_resp_sendstr(r,"ok");
    vTaskDelay(pdMS_TO_TICKS(850));
    esp_restart();
}
