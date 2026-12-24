#include "portal.h"
#include "mbedtls/base64.h"
#define DEFAULT_AUTH "Basic YWRtaW46YWRtaW4="
#include <string.h>
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "mdns.h"
#include "freertos/semphr.h"

#define COUNT 5
typedef struct { char name[33], key[65]; } profile_t;
static profile_t profiles[COUNT];
static SemaphoreHandle_t lock;
static nvs_handle_t store;
static char auth[104], apkey[64];
static atomic_bool online, setup, scanning;
static atomic_int requested = -1;
static esp_netif_t *sta;
atomic_int printer;
extern const char page[] asm("_binary_index_html_start");

static void event(void *arg,esp_event_base_t base,int32_t id,void *data){
    if(base==WIFI_EVENT) online=false;
    else {
        ip_event_got_ip_t *ip=data;
        online=true;
        ESP_LOGI("portal","Wi-Fi IP: " IPSTR,IP2STR(&ip->ip_info.ip));
    }
}

static void network(void *arg){
    int cursor=0, seconds=0, retry=0;
    for(;;){
        int next=atomic_exchange(&requested,-1);
        if(next>=0){
            cursor=next;
            online=false;
            esp_wifi_disconnect();
            vTaskDelay(pdMS_TO_TICKS(350));
            retry=0;
        }
        if(online){
            seconds=retry=0;
            if(setup && esp_wifi_set_mode(WIFI_MODE_STA)==ESP_OK) setup=false;
        }else{
            if(++seconds>=22 && !setup){
                if(esp_wifi_set_mode(WIFI_MODE_APSTA)==ESP_OK) setup=true;
            }
            if(!scanning && retry--<=0){
                profile_t p={0};
                xSemaphoreTake(lock,portMAX_DELAY);
                for(int i=0;i<COUNT;i++){
                    p=profiles[cursor];
                    cursor=(cursor+1)%COUNT;
                    if(p.name[0]) break;
                }
                xSemaphoreGive(lock);
                esp_wifi_disconnect();
                if(p.name[0]){
                    wifi_config_t cfg={.sta={.threshold.authmode=WIFI_AUTH_WPA2_PSK,.sae_pwe_h2e=WPA3_SAE_PWE_BOTH}};
                    memcpy(cfg.sta.ssid,p.name,32);
                    memcpy(cfg.sta.password,p.key,64);
                    if(esp_wifi_set_config(WIFI_IF_STA,&cfg)==ESP_OK) esp_wifi_connect();
                }else seconds=22;
                retry=9;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static esp_err_t fail(httpd_req_t *r,const char *status,const char *reason){
    httpd_resp_set_status(r,status);
    httpd_resp_sendstr(r,reason);
    return ESP_FAIL;
}

static esp_err_t scan_networks(httpd_req_t *r){
    if(printer==BUSY) return fail(r,"409 Conflict","Printing");
    // Only the HTTP task uses the scan buffer.
    static wifi_ap_record_t aps[24];
    uint16_t count=24;
    scanning=true;
    esp_err_t err=esp_wifi_scan_start(NULL,true);
    if(err==ESP_OK){
        err=esp_wifi_scan_get_ap_records(&count,aps);
        if(err!=ESP_OK) esp_wifi_clear_ap_list();
    }
    scanning=false;
    if(err!=ESP_OK) return fail(r,"503 Service Unavailable","Retry");
    for(int i=0;i<count;i++){
        wifi_ap_record_t *a=&aps[i];
        if(!a->ssid[0] || strpbrk((char*)a->ssid,"\n\r")) continue;
        const char *type="Unsupported";
        switch(a->authmode){
            case WIFI_AUTH_WPA_PSK: break;
            case WIFI_AUTH_WPA_WPA2_PSK:
            case WIFI_AUTH_WPA2_PSK:type="WPA2";break;
            case WIFI_AUTH_WPA2_WPA3_PSK:type="WPA2/3";break;
            case WIFI_AUTH_WPA3_PSK:type="WPA3";break;
            case WIFI_AUTH_OPEN:type="Open";break;
            default:break;
        }
        char line[80];
        int len=snprintf(line,sizeof line,"%d %s %.32s\n",a->rssi,type,(char*)a->ssid);
        if(httpd_resp_send_chunk(r,line,len)!=ESP_OK) return ESP_FAIL;
    }
    return httpd_resp_send_chunk(r,NULL,0);
}

static esp_err_t handler(httpd_req_t *r){
    char input[128]={0};
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"X-Frame-Options","DENY");
    httpd_resp_set_hdr(r,"X-Content-Type-Options","nosniff");
    httpd_resp_set_hdr(r,"Content-Security-Policy","default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
    if(httpd_req_get_hdr_value_str(r,"Authorization",input,sizeof input)!=ESP_OK || strcmp(input,auth)){
        httpd_resp_set_hdr(r,"WWW-Authenticate","Basic realm=\"HP1020 Admin\", charset=\"UTF-8\"");
        return fail(r,"401 Unauthorized","Login required");
    }
    if(!strcmp(r->uri,"/")){
        httpd_resp_set_hdr(r,"X-Default-Password",!strcmp(auth,DEFAULT_AUTH)?"1":"0");
        httpd_resp_set_type(r,"text/html; charset=utf-8");
        return httpd_resp_sendstr(r,page);
    }
    httpd_resp_set_type(r,"text/plain; charset=utf-8");
    if(r->method==HTTP_GET){
        httpd_resp_set_hdr(r,"X-Default-Password",!strcmp(auth,DEFAULT_AUTH)?"1":"0");
        esp_netif_ip_info_t ip={0};
        wifi_ap_record_t info={0};
        bool connected=online && esp_wifi_sta_get_ap_info(&info)==ESP_OK;
        if(connected) esp_netif_get_ip_info(sta,&ip);
        char out[512];
        int n=snprintf(out,sizeof out,"%d\n" IPSTR "\n%d\n%d\n%.32s\n",
            atomic_load(&printer),IP2STR(&ip.ip),info.rssi,(int)setup,(char*)info.ssid);
        xSemaphoreTake(lock,portMAX_DELAY);
        for(int i=0;i<COUNT;i++) n+=snprintf(out+n,sizeof out-n,"%.32s\n",profiles[i].name);
        xSemaphoreGive(lock);
        return httpd_resp_send(r,out,n);
    }
    if(httpd_req_get_hdr_value_str(r,"X-HP1020",input,sizeof input)!=ESP_OK || strcmp(input,"1"))
        return fail(r,"403 Forbidden","Forbidden");
    if(!strcmp(r->uri,"/scan")) return scan_networks(r);
    if(!r->content_len || r->content_len>=sizeof input)
        return fail(r,"400 Bad Request","Invalid length");
    size_t n=0;
    while(n<r->content_len){
        int got=httpd_req_recv(r,input+n,r->content_len-n);
        if(got<=0) return ESP_FAIL;
        n+=got;
    }
    input[n]=0;
    if(strlen(input)!=n || strchr(input,'\r')) return fail(r,"400 Bad Request","Invalid data");
    if(!strcmp(r->uri,"/password")){
        if(n<8 || n>63 || strchr(input,'\n'))
            return fail(r,"400 Bad Request","Use 8 to 63 bytes");
        char raw[70], encoded[sizeof auth]="Basic ";
        size_t used=0;
        snprintf(raw,sizeof raw,"admin:%.63s",input);
        if(mbedtls_base64_encode((unsigned char*)encoded+6,sizeof encoded-6,&used,
                                  (unsigned char*)raw,strlen(raw))!=0)
            return fail(r,"500 Internal Server Error","Encoding failed");
        encoded[6+used]=0;
        if(nvs_set_str(store,"admin_v2",encoded)!=ESP_OK || nvs_commit(store)!=ESP_OK)
            return fail(r,"500 Internal Server Error","Storage error");
        strlcpy(auth,encoded,sizeof auth);
        return httpd_resp_sendstr(r,"changed");
    }
    profile_t updated[COUNT];
    memcpy(updated,profiles,sizeof updated); // Only this HTTP task writes.
    int idx=-1;
    bool connect=false;
    if(input[0]=='+' || input[0]=='='){
        char *name=input+1,*key=strchr(name,'\n');
        if(!key) return fail(r,"400 Bad Request","Invalid format");
        *key++=0;
        if(!*name || strlen(name)>32 || strlen(key)<8 || strlen(key)>63 || strchr(key,'\n'))
            return fail(r,"400 Bad Request","Invalid credentials");
        for(int i=0;i<COUNT;i++){
            if(!strcmp(updated[i].name,name)){idx=i;break;}
            if(idx<0 && !updated[i].name[0]) idx=i;
        }
        if(idx<0) return fail(r,"409 Conflict","Full");
        updated[idx]=(profile_t){0};
        strcpy(updated[idx].name,name);
        strcpy(updated[idx].key,key);
        connect=input[0]=='=' || !online;
    }else{
        if(n!=2 || input[1]<'0' || input[1]>='0'+COUNT || (input[0]!='-' && input[0]!='>'))
            return fail(r,"400 Bad Request","Invalid slot");
        idx=input[1]-'0';
        if(!updated[idx].name[0]) return fail(r,"400 Bad Request","Empty");
        if(input[0]=='>') connect=true;
        else{
            wifi_ap_record_t info={0};
            if(esp_wifi_sta_get_ap_info(&info)==ESP_OK && !strncmp((char*)info.ssid,updated[idx].name,32))
                return fail(r,"409 Conflict","Active");
            updated[idx]=(profile_t){0};
        }
    }
    if(connect && printer==BUSY) return fail(r,"409 Conflict","Busy");
    if(memcmp(updated,profiles,sizeof updated)){
        if(nvs_set_blob(store,"profiles",updated,sizeof updated)!=ESP_OK || nvs_commit(store)!=ESP_OK)
            return fail(r,"500 Internal Server Error","NVS");
        xSemaphoreTake(lock,portMAX_DELAY);
        memcpy(profiles,updated,sizeof updated);
        xSemaphoreGive(lock);
    }
    esp_err_t result=httpd_resp_sendstr(r,connect?"switch":"saved");
    if(connect) requested=idx;
    return result;
}

void start_wifi(void){
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_flash_init_partition("settings"));
    ESP_ERROR_CHECK(nvs_open_from_partition("settings","portal",NVS_READWRITE,&store));
    size_t sz=sizeof profiles;
    ESP_ERROR_CHECK(nvs_get_blob(store,"profiles",profiles,&sz));
    if(sz!=sizeof profiles) abort();
    for(int i=0;i<COUNT;i++) if(profiles[i].name[32] || profiles[i].key[64]) abort();
    sz=sizeof auth;
    esp_err_t state=nvs_get_str(store,"admin_v2",auth,&sz);
    if(state==ESP_ERR_NVS_NOT_FOUND) strlcpy(auth,DEFAULT_AUTH,sizeof auth);
    else ESP_ERROR_CHECK(state);
    sz=sizeof apkey;
    ESP_ERROR_CHECK(nvs_get_str(store,"ap",apkey,&sz));
    if(strlen(auth)<22 || strlen(apkey)<12) abort();
    lock=xSemaphoreCreateMutex();
    if(!lock) abort();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta=esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    ESP_ERROR_CHECK(esp_netif_set_hostname(sta,"hp1020"));
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,event,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,event,NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    wifi_config_t cfg={.ap={.ssid="HP1020-Setup",.authmode=WIFI_AUTH_WPA2_PSK,.max_connection=3}};
    strlcpy((char*)cfg.ap.password,apkey,sizeof cfg.ap.password);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(mdns_init());
    ESP_ERROR_CHECK(mdns_hostname_set("hp1020"));
    ESP_ERROR_CHECK(mdns_service_add("HP LaserJet 1020","_http","_tcp",80,NULL,0));
    httpd_config_t config=HTTPD_DEFAULT_CONFIG();
    config.stack_size=8192;
    config.lru_purge_enable=true;
    config.max_open_sockets=5;
    httpd_handle_t http;
    ESP_ERROR_CHECK(httpd_start(&http,&config));
    httpd_uri_t routes[]={{.uri="/",.method=HTTP_GET,.handler=handler},
                          {.uri="/status",.method=HTTP_GET,.handler=handler},
                          {.uri="/scan",.method=HTTP_POST,.handler=handler},
                          {.uri="/password",.method=HTTP_POST,.handler=handler},
                          {.uri="/wifi",.method=HTTP_POST,.handler=handler}};
    for(int i=0;i<sizeof routes/sizeof routes[0];i++) ESP_ERROR_CHECK(httpd_register_uri_handler(http,&routes[i]));
    if(xTaskCreate(network,"profiles",5120,NULL,4,NULL)!=pdPASS) abort();
}
