#include "portal.h"
#include "monitor.h"
#include "mbedtls/base64.h"
#include "lwip/sockets.h"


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
static char auth[104], apkey[64], active_key[64];
static atomic_bool online, setup, scanning;
static atomic_int requested = -1;
static esp_netif_t *sta;
atomic_int printer;
char hostname[32]="hp1020";
extern const char page[] asm("_binary_index_html_start");

static void event(void *arg,esp_event_base_t base,int32_t id,void *data){
    if(base==WIFI_EVENT){online=false;audit_event(11);}
    else {
        ip_event_got_ip_t *ip=data;
        online=true;
        audit_event(12);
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

static bool on_setup(httpd_req_t *r){
    struct sockaddr_storage addr={0};
    socklen_t len=sizeof addr;
    if(!setup || getsockname(httpd_req_to_sockfd(r),(struct sockaddr*)&addr,&len)) return false;
    if(addr.ss_family==AF_INET)
        return ((struct sockaddr_in*)&addr)->sin_addr.s_addr==inet_addr("192.168.4.1");
#if CONFIG_LWIP_IPV6
    static const uint8_t mapped[16]={0,0,0,0,0,0,0,0,0,0,255,255,192,168,4,1};
    if(addr.ss_family==AF_INET6)
        return !memcmp(((struct sockaddr_in6*)&addr)->sin6_addr.s6_addr,mapped,16);
#endif
    return false;
}

static esp_err_t redirect_setup(httpd_req_t *r){
    if(!on_setup(r)) return httpd_resp_send_404(r);
    httpd_resp_set_status(r,"302 Found");
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"Location","http://192.168.4.1/");
    return httpd_resp_sendstr(r,"Open http://192.168.4.1/");
}

// One IN question. Return a short-lived IPv4 record or an empty AAAA response.
static int dns_reply(uint8_t *q,int n){
    if(n<17 || (q[2]&0xf8) || q[4] || q[5]!=1) return 0;
    int i=12;
    while(i<n && q[i]){
        if(q[i]>63) return 0;
        i+=1+q[i];
    }
    if(i>266 || i+5>n || q[i+3] || q[i+4]!=1) return 0;
    bool a=q[i+1]==0 && q[i+2]==1;
    q[2]=0x80|(q[2]&1);
    q[3]=0x80;
    memset(q+6,0,6);
    i+=5;
    if(!a) return i;
    const uint8_t rr[]={192,12,0,1,0,1,0,0,0,0,0,4,192,168,4,1};
    q[7]=1;
    memcpy(q+i,rr,sizeof rr);
    return i+sizeof rr;
}

static void setup_dns(void *arg){
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(53),.sin_addr.s_addr=inet_addr("192.168.4.1")};
    struct timeval tv={.tv_sec=1};
    for(;;){
        while(!setup) vTaskDelay(pdMS_TO_TICKS(100));
        int fd=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if(fd>=0 && !bind(fd,(struct sockaddr*)&addr,sizeof addr) &&
           !setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv)){
            ESP_LOGI("portal","Setup DNS ready");
            while(setup){
                uint8_t packet[512];
                struct sockaddr_in from={0};
                socklen_t size=sizeof from;
                int n=recvfrom(fd,packet,sizeof packet,0,(struct sockaddr*)&from,&size);
                if(n<=0 || !setup || (ntohl(from.sin_addr.s_addr)>>8)!=0xc0a804) continue;
                int count=dns_reply(packet,n);
                if(count) sendto(fd,packet,count,0,(struct sockaddr*)&from,size);
            }
        }
        if(fd>=0) close(fd);
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

#include "update.inc"
static esp_err_t handler(httpd_req_t *r){
    char input[128]={0};
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"X-Frame-Options","DENY");
    httpd_resp_set_hdr(r,"X-Content-Type-Options","nosniff");
    httpd_resp_set_hdr(r,"Content-Security-Policy","default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
    if(r->method==HTTP_GET && !strcmp(r->uri,"/") && on_setup(r)){
        char host[80];
        if(httpd_req_get_hdr_value_str(r,"Host",host,sizeof host)==ESP_OK &&
           strcmp(host,"192.168.4.1") && strcmp(host,"192.168.4.1:80"))
            return redirect_setup(r);
    }
    if(r->method==HTTP_GET && !strcmp(r->uri,"/")){
        httpd_resp_set_type(r,"text/html; charset=utf-8");
        return httpd_resp_sendstr(r,page);
    }
    if(auth[0] && (httpd_req_get_hdr_value_str(r,"Authorization",input,sizeof input)!=ESP_OK || strcmp(input,auth))){
        return fail(r,"401 Unauthorized","Sign in");
    }
    httpd_resp_set_type(r,"text/plain; charset=utf-8");
    if(r->method==HTTP_GET && !strcmp(r->uri,"/diagnostics")) return diagnostics(r);
    if(r->method==HTTP_GET && !strcmp(r->uri,"/server")) return server_info(r);
    if(r->method==HTTP_GET && !strcmp(r->uri,"/metrics")) return monitor_http(r);
    if(r->method==HTTP_GET){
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
        n+=snprintf(out+n,sizeof out-n,"%d%d%d\n",!!active_key[0],!!apkey[0],strcmp(active_key,apkey)!=0);
        return httpd_resp_send(r,out,n);
    }
    if(httpd_req_get_hdr_value_str(r,"X-HP1020",input,sizeof input)!=ESP_OK || strcmp(input,"1"))
        return fail(r,"403 Forbidden","Forbidden");
    if(!strcmp(r->uri,"/control")) return control(r);
    if(!strcmp(r->uri,"/update")) return update_server(r);
    if(!strcmp(r->uri,"/metrics")) return monitor_http(r);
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
    if(!strcmp(r->uri,"/setup-key")){
        const char *key=input+1;
        if(!((input[0]=='-' && n==1) || (input[0]=='+' && n>=9 && n<=64)))
            return fail(r,"400 Bad Request","Invalid setup key length");
        for(size_t i=1;i<n;i++) if(input[i]<32 || input[i]>126)
            return fail(r,"400 Bad Request","Use printable ASCII");
        if(nvs_set_str(store,"ap",key)!=ESP_OK || nvs_commit(store)!=ESP_OK)
            return fail(r,"500 Internal Server Error","Storage error");
        strlcpy(apkey,key,sizeof apkey);
        return httpd_resp_sendstr(r,"saved");
    }
    if(!strcmp(r->uri,"/password")){
        if(n==1 && input[0]=='-' && auth[0]){
            if(nvs_erase_key(store,"admin_v2")!=ESP_OK || nvs_commit(store)!=ESP_OK)
                return fail(r,"500 Internal Server Error","Storage error");
            memset(auth,0,sizeof auth);
            return httpd_resp_sendstr(r,"removed");
        }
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
    esp_err_t read_profiles=nvs_get_blob(store,"profiles",profiles,&sz);
    if(read_profiles==ESP_ERR_NVS_NOT_FOUND){
        memset(profiles,0,sizeof profiles);
        ESP_ERROR_CHECK(nvs_set_blob(store,"profiles",profiles,sizeof profiles));
    }else{
        ESP_ERROR_CHECK(read_profiles);
        if(sz!=sizeof profiles) abort();
    }
    for(int i=0;i<COUNT;i++) if(profiles[i].name[32] || profiles[i].key[64]) abort();
    sz=sizeof auth;
    esp_err_t state=nvs_get_str(store,"admin_v2",auth,&sz);
    if(state==ESP_ERR_NVS_NOT_FOUND) auth[0]=0;
    else ESP_ERROR_CHECK(state);
    sz=sizeof apkey;
    esp_err_t read_ap=nvs_get_str(store,"ap",apkey,&sz);
    if(read_ap==ESP_ERR_NVS_NOT_FOUND) apkey[0]=0;
    else ESP_ERROR_CHECK(read_ap);
    ESP_ERROR_CHECK(nvs_commit(store));
    if((auth[0] && strlen(auth)<22) || (apkey[0] && strlen(apkey)<8)) abort();
    strlcpy(active_key,apkey,sizeof active_key);
    lock=xSemaphoreCreateMutex();
    if(!lock) abort();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta=esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    sz=sizeof hostname;
    if(nvs_get_str(store,"host",hostname,&sz)!=ESP_OK || !valid_name(hostname))
        strcpy(hostname,"hp1020");
    ESP_ERROR_CHECK(esp_netif_set_hostname(sta,hostname));
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,event,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,event,NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    wifi_config_t cfg={.ap={.ssid="HP1020-Setup",.authmode=apkey[0]?WIFI_AUTH_WPA2_PSK:WIFI_AUTH_OPEN,.max_connection=3}};
    strlcpy((char*)cfg.ap.password,apkey,sizeof cfg.ap.password);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    monitor_init();
    ESP_ERROR_CHECK(mdns_init());
    ESP_ERROR_CHECK(mdns_hostname_set(hostname));
    ESP_ERROR_CHECK(mdns_service_add("HP LaserJet 1020","_http","_tcp",80,NULL,0));
    httpd_config_t config=HTTPD_DEFAULT_CONFIG();
    config.uri_match_fn=httpd_uri_match_wildcard;
    config.max_uri_handlers=15;
    config.stack_size=16384;
    config.lru_purge_enable=true;
    config.max_open_sockets=5;
    httpd_handle_t http;
    ESP_ERROR_CHECK(httpd_start(&http,&config));
    httpd_uri_t routes[]={{.uri="/control",.method=HTTP_POST,.handler=handler},
                          {.uri="/diagnostics",.method=HTTP_GET,.handler=handler},
                          {.uri="/",.method=HTTP_GET,.handler=handler},
                          {.uri="/metrics",.method=HTTP_GET,.handler=handler},
                          {.uri="/metrics",.method=HTTP_POST,.handler=handler},
                          {.uri="/server",.method=HTTP_GET,.handler=handler},
                          {.uri="/update",.method=HTTP_POST,.handler=handler},
                          {.uri="/status",.method=HTTP_GET,.handler=handler},
                          {.uri="/scan",.method=HTTP_POST,.handler=handler},
                          {.uri="/password",.method=HTTP_POST,.handler=handler},
                          {.uri="/setup-key",.method=HTTP_POST,.handler=handler},
                          {.uri="/wifi",.method=HTTP_POST,.handler=handler}};
    for(int i=0;i<sizeof routes/sizeof routes[0];i++) ESP_ERROR_CHECK(httpd_register_uri_handler(http,&routes[i]));
    httpd_uri_t probe={.uri="/*",.method=HTTP_GET,.handler=redirect_setup};
    ESP_ERROR_CHECK(httpd_register_uri_handler(http,&probe));
    if(xTaskCreate(setup_dns,"setup_dns",4096,NULL,4,NULL)!=pdPASS) abort();
    if(xTaskCreate(network,"profiles",5120,NULL,4,NULL)!=pdPASS) abort();
}
