#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"

static const char *restriction(httpd_req_t *r){
    if(!online || on_setup(r)) return "lan";
    return "";
}
static bool valid_name(const char *s){
    size_t n=strlen(s);
    return n && n<32 && s[0]!='-' && s[n-1]!='-' &&
        strspn(s,"abcdefghijklmnopqrstuvwxyz0123456789-")==n;
}
static const esp_partition_t *previous_image(void){
    uint8_t sub;
    if(nvs_get_u8(store,"previous",&sub)!=ESP_OK)return NULL;
    const esp_partition_t *p=esp_partition_find_first(ESP_PARTITION_TYPE_APP,sub,NULL);
    if(!p || p==esp_ota_get_running_partition())return NULL;
    esp_ota_img_states_t state;
    if(sub!=ESP_PARTITION_SUBTYPE_APP_FACTORY &&
       (esp_ota_get_state_partition(p,&state)!=ESP_OK || state!=ESP_OTA_IMG_VALID))return NULL;
    esp_app_desc_t d;
    if(esp_ota_get_partition_description(p,&d)!=ESP_OK ||
       strncmp(d.project_name,esp_app_get_description()->project_name,sizeof d.project_name))return NULL;
    return p;
}
static const char *previous_label(void){
    const esp_partition_t *p=previous_image();
    return p?p->label:"";
}
static bool select_image(const esp_partition_t *target){
    return nvs_set_u8(store,"previous",esp_ota_get_running_partition()->subtype)==ESP_OK &&
           nvs_commit(store)==ESP_OK && esp_ota_set_boot_partition(target)==ESP_OK;
}
static esp_err_t control(httpd_req_t *r){
    if(*restriction(r))return fail(r,"403 Forbidden","lan");
    char cmd[40]={0};
    if(!r->content_len || r->content_len>=sizeof cmd)return fail(r,"400 Bad Request","command");
    size_t pos=0;
    while(pos<r->content_len){
        int n=httpd_req_recv(r,cmd+pos,r->content_len-pos);
        if(n<=0)return ESP_FAIL;
        pos+=n;
    }
    if(!strncmp(cmd,"host=",5)){
        if(!valid_name(cmd+5))return fail(r,"400 Bad Request","name");
        if(nvs_set_str(store,"host",cmd+5)!=ESP_OK || nvs_commit(store)!=ESP_OK)
            return fail(r,"500 Internal Server Error","settings");
    }else if(!strcmp(cmd,"rollback")){
        const esp_partition_t *p=previous_image();
        if(!p || !select_image(p))return fail(r,"409 Conflict","image");
    }else if(strcmp(cmd,"restart")){
        if(!printer_command(cmd))return fail(r,"409 Conflict","busy");
        return httpd_resp_sendstr(r,"ok");
    }
    httpd_resp_sendstr(r,"ok");
    vTaskDelay(pdMS_TO_TICKS(850));
    esp_restart();
}
static esp_err_t server_info(httpd_req_t *r){
    char info[220];
    snprintf(info,sizeof info,"{\"version\":\"%.31s\",\"slot\":\"%s\",\"reason\":\"%s\",\"previous\":\"%s\"}",
             esp_app_get_description()->version,esp_ota_get_running_partition()->label,restriction(r),previous_label());
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,info);
}
static esp_err_t update_server(httpd_req_t *r){
    const char *deny=restriction(r);
    if(*deny) return fail(r,"403 Forbidden",deny);
    const esp_partition_t *target=esp_ota_get_next_update_partition(NULL);
    size_t left=r->content_len;
    if(!target || left>target->size || left<8192)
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
    if(*restriction(r) || !select_image(target))
        return fail(r,"409 Conflict","stopped");
    httpd_resp_sendstr(r,"ok");
    vTaskDelay(pdMS_TO_TICKS(850));
    esp_restart();
}
