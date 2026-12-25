// Fixed-size history. Only printer feedback counts as a confirmed job.
typedef struct { uint32_t when; int32_t pages, result; } record_t;
typedef struct { uint32_t ym, sheets; } month_t;
typedef struct {
    record_t jobs[20];
    month_t months[12];
    uint32_t done, failed, unknown;
} history_t;
static history_t history;
static bool dirty;
static int64_t retry_history;
static record_t journal[32];
static unsigned reconnects;
static char fwver[32];
static uint32_t stamp(void){
    time_t now=time(NULL);
    return now>=1704067200 ? (uint32_t)now : 0;
}
static void log_locked(int code){
    memmove(journal+1,journal,sizeof journal-sizeof *journal);
    journal[0]=(record_t){stamp(),esp_timer_get_time()/1000000,code};
}
void audit_event(int code){
    if(!metrics)return;
    xSemaphoreTake(metrics,portMAX_DELAY);
    log_locked(code);
    xSemaphoreGive(metrics);
}
static void job_locked(int result,int pages){
    record_t *j=history.jobs;
    memmove(j+1,j,sizeof history.jobs-sizeof *j);
    *j=(record_t){stamp(),pages,result};
    if(result==COMPLETE)history.done++;
    else if(result==FAILED)history.failed++;
    else history.unknown++;
    log_locked(result);
    dirty=true;
}
static void update_month(void){
    uint32_t ym=counts.ymd/100;
    if(!ym)return;
    month_t *m=history.months;
    if(m->ym!=ym){
        memmove(m+1,m,sizeof history.months-sizeof *m);
        *m=(month_t){ym,0};
        dirty=true;
    }
    if(m->sheets!=counts.month){m->sheets=counts.month;dirty=true;}
}
static void save_history(int64_t now){
    if(!nv || !dirty || now<retry_history)return;
    if(nvs_set_blob(nv,"history1",&history,sizeof history)==ESP_OK && nvs_commit(nv)==ESP_OK)
        dirty=false;
    else retry_history=now+30000000;
}
esp_err_t diagnostics(httpd_req_t *r){
    wifi_ap_record_t ap;
    int db=esp_wifi_sta_get_ap_info(&ap)==ESP_OK?ap.rssi:0;
    char buf[4096];
    size_t n=0;
#define ADD(...) do { int z=snprintf(buf+n,sizeof buf-n,__VA_ARGS__); if(z<0 || z>=sizeof buf-n)goto overflow; n+=z; }while(0)
    xSemaphoreTake(metrics,portMAX_DELAY);
    ADD("{\"up\":%lld,\"reset\":%d,\"ram\":%u,\"psram\":%u,\"rssi\":%d,\"fw\":\"%s\",\"usb\":%u,\"host\":\"%s\",",
        (long long)(esp_timer_get_time()/1000000),esp_reset_reason(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),db,fwver,reconnects,hostname);
    ADD("\"done\":%lu,\"failed\":%lu,\"unknown\":%lu,\"jobs\":[",
        (unsigned long)history.done,(unsigned long)history.failed,(unsigned long)history.unknown);
    for(int i=0;i<20 && history.jobs[i].result;i++){
        record_t j=history.jobs[i];
        ADD("%s[%lu,%d,%d]",i?",":"",(unsigned long)j.when,(int)j.pages,(int)j.result);
    }
    ADD("],\"months\":[");
    for(int i=0;i<12 && history.months[i].ym;i++)
        ADD("%s[%lu,%lu]",i?",":"",(unsigned long)history.months[i].ym,(unsigned long)history.months[i].sheets);
    ADD("],\"events\":[");
    for(int i=0;i<32 && journal[i].result;i++)
        ADD("%s[%lu,%d,%d]",i?",":"",(unsigned long)journal[i].when,(int)journal[i].pages,(int)journal[i].result);
    ADD("]}");
    xSemaphoreGive(metrics);
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_send(r,buf,n);
overflow:
    xSemaphoreGive(metrics);
    return ESP_FAIL;
#undef ADD
}
