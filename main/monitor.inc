// The USB host client owns all transfers and feeds complete PJL messages to telemetry.h.
#include "monitor.h"
#include "telemetry.h"
#include "usb/usb_helpers.h"
#include "esp_timer.h"
#include "esp_netif_sntp.h"
#include <sys/time.h>
static events_t events={.total=-1,.online=-1};
static frame_t frame;
static counters_t counts,saved;
static SemaphoreHandle_t metrics;
static nvs_handle_t nv;
static bool storage_ok;
static usb_transfer_t *rx;
static bool pending,stopping;
static int64_t next_rx,next_query,last_query,last_count,save_after,check_date;
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "history.inc"
static uint32_t local_day(void){
    time_t now=time(NULL);
    if(now<1704067200)return 0;
    struct tm tm;
    if(!localtime_r(&now,&tm))return 0;
    return (tm.tm_year+1900)*10000+(tm.tm_mon+1)*100+tm.tm_mday;
}
void monitor_init(void){
    metrics=xSemaphoreCreateMutex();
    if(!metrics)abort();
    setenv("TZ","CET-1CEST,M3.5.0,M10.5.0/3",1);
    tzset();
    storage_ok=nvs_open_from_partition("settings","meter",NVS_READWRITE,&nv)==ESP_OK;
    if(storage_ok){
        size_t size=sizeof counts;
        if(nvs_get_blob(nv,"periods",&counts,&size)!=ESP_OK || size!=sizeof counts)
            memset(&counts,0,sizeof counts);
        saved=counts;
        size=sizeof history;
        if(nvs_get_blob(nv,"history1",&history,&size)!=ESP_OK || size!=sizeof history)
            memset(&history,0,sizeof history);
        update_month();
    }
    audit_event(5);
    esp_sntp_config_t ntp=ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_sntp_init(&ntp));
}
esp_err_t monitor_http(httpd_req_t *r){
    if(r->method==HTTP_POST){
        // A browser can supply initial time when the LAN has no NTP access.
        char b[11]={0};
        if(r->content_len!=10)return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Bad clock");
        int off=0;
        while(off<10){
            int n=httpd_req_recv(r,b+off,10-off);
            if(n<=0)return ESP_FAIL;
            off+=n;
        }
        long long t=strtoll(b,NULL,10);
        if(t<1704067200LL || t>=4102444800LL)return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Bad clock");
        if(!local_day()){
            struct timeval tv={.tv_sec=t};
            settimeofday(&tv,NULL);
        }
        return httpd_resp_sendstr(r,"OK");
    }
    xSemaphoreTake(metrics,portMAX_DELAY);
    events_t e=events;
    counters_t c=counts;
    bool ok=storage_ok;
    xSemaphoreGive(metrics);
    int64_t now=esp_timer_get_time();
    uint32_t day=local_day();
    if(day && c.initialized)advance(&c,c.baseline,day);
    if(e.job==IN_PROGRESS && e.code==10001 && e.status_at>e.job_at && now-e.job_at>15000000)
        e.job=UNCONFIRMED;
    char out[560];
    snprintf(out,sizeof out,
        "{\"usb\":%d,\"code\":%d,\"online\":%d,\"age\":%lld,\"job\":%d,\"pages\":%d,\"jobAge\":%lld,"
        "\"total\":%ld,\"current\":%d,\"today\":%lu,\"month\":%lu,\"year\":%lu,\"date\":%lu,"
        "\"since\":%lu,\"undated\":%lu,\"storage\":%d}",
        (int)printer,e.code,e.online,e.status_at?(long long)((now-e.status_at)/1000000):-1LL,
        e.job,e.pages,e.job_at?(long long)((now-e.job_at)/1000000):-1LL,
        e.total>=0?(long)e.total:c.initialized?(long)c.baseline:-1L,e.total>=0,
        (unsigned long)c.day,(unsigned long)c.month,(unsigned long)c.year,(unsigned long)day,
        (unsigned long)c.start,(unsigned long)c.undated,ok);
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,out);
}
static void checkpoint(int64_t now){
    if(now<check_date && last_count==events.count_at)return;
    check_date=now+1000000;
    uint32_t day=local_day();
    xSemaphoreTake(metrics,portMAX_DELAY);
    if(events.total>=0){
        advance(&counts,(uint32_t)events.total,day);
        last_count=events.count_at;
        update_month();
    }
    save_history(now);
    counters_t value=counts;
    xSemaphoreGive(metrics);
    if(nv && now>=save_after && memcmp(&value,&saved,sizeof value)){
        bool ok=nvs_set_blob(nv,"periods",&value,sizeof value)==ESP_OK && nvs_commit(nv)==ESP_OK;
        if(ok)saved=value;
        save_after=now+(ok?2000000:30000000);
        xSemaphoreTake(metrics,portMAX_DELAY);
        storage_ok=ok;
        xSemaphoreGive(metrics);
    }
}
static void rx_done(usb_transfer_t *t){
    pending=false;
    if(stopping)return;
    int64_t now=esp_timer_get_time();
    if(t->status!=USB_TRANSFER_STATUS_COMPLETED){
        next_rx=now+2000000;
        frame=(frame_t){0};
        return;
    }
    if(t->actual_num_bytes>0){
        xSemaphoreTake(metrics,portMAX_DELAY);
        for(int i=0;i<t->actual_num_bytes;i++){
            int old=events.job,code=events.code,pages=events.pages;
            uint32_t starts=events.starts,ends=events.ends;
            feed(&frame,&events,t->data_buffer+i,1,now);
            if(code!=events.code && events.code)log_locked(events.code);
            if(starts!=events.starts){
                if(old==IN_PROGRESS)job_locked(UNCONFIRMED,pages);
                log_locked(1);
            }
            if(ends!=events.ends)job_locked(events.job,events.pages);
        }
        xSemaphoreGive(metrics);
    }
    pending=usb_host_transfer_submit(t)==ESP_OK;
    if(!pending)next_rx=now+2000000;
}
static void monitor_attach(usb_device_handle_t dev){
    const usb_config_desc_t *cfg;
    stopping=false;pending=false;frame=(frame_t){0};
    last_count=last_query=next_rx=next_query=check_date=0;
    if(usb_host_get_active_config_descriptor(dev,&cfg)!=ESP_OK)return;
    int offset=0;
    const usb_intf_desc_t *it=usb_parse_interface_descriptor(cfg,PRINTER_INTERFACE,0,&offset);
    if(!it)return;
    for(int i=0;i<it->bNumEndpoints;i++){
        int pos=offset;
        const usb_ep_desc_t *ep=usb_parse_endpoint_descriptor_by_index(it,i,cfg->wTotalLength,&pos);
        if(!ep || (ep->bmAttributes&3)!=2 || !(ep->bEndpointAddress&128) ||
           !ep->wMaxPacketSize || ep->wMaxPacketSize>64)continue;
        if(usb_host_transfer_alloc(64,0,&rx)!=ESP_OK)return;
        rx->device_handle=dev;
        rx->bEndpointAddress=ep->bEndpointAddress;
        rx->num_bytes=ep->wMaxPacketSize;
        rx->callback=rx_done;
        return;
    }
}
static void monitor_step(usb_host_client_handle_t client,usb_transfer_t *t,const printer_connection_t *c){
    int64_t now=esp_timer_get_time();
    checkpoint(now);
    if(!rx || c->disconnected)return;
    if(!pending && now>=next_rx){
        if(next_rx)usb_host_endpoint_clear(c->open_device,rx->bEndpointAddress);
        pending=usb_host_transfer_submit(rx)==ESP_OK;
        next_rx=now+3000000;
    }
    if(!pending)return;
    // The print gate is held here. No control strings inside a RAW or IPP stream.
    if(events.query_due){
        events.query_due=false;
        next_query=now+600000;
    }
    bool stale=!events.status_at || now-events.status_at>42000000;
    if(now<next_query && !((stale || events.total<0) && now-last_query>10000000))return;
    static const char setup[]="\033%-12345X@PJL USTATUS DEVICE = ON\r\n@PJL USTATUS JOB = ON\r\n@PJL USTATUS PAGE = ON\r\n@PJL USTATUS TIMED = 30\r\n@PJL INFO STATUS\r\n@PJL INFO PAGECOUNT\r\n\033%-12345X";
    static const char poll[]="\033%-12345X@PJL INFO STATUS\r\n@PJL INFO PAGECOUNT\r\n\033%-12345X";
    const char *q=stale?setup:poll;
    last_query=now;
    next_query=now+120000000;
    if(send_bulk(client,t,(const uint8_t*)q,strlen(q))!=ESP_OK)next_query=now+10000000;
}
static void monitor_detach(usb_host_client_handle_t client,const printer_connection_t *c){
    stopping=true;
    if(rx && pending && !c->disconnected && usb_host_endpoint_halt(c->open_device,rx->bEndpointAddress)==ESP_OK)
        usb_host_endpoint_flush(c->open_device,rx->bEndpointAddress);
    while(pending)usb_host_client_handle_events(client,pdMS_TO_TICKS(50));
    if(rx)usb_host_transfer_free(rx);
    rx=NULL;
    save_after=check_date=0;
    checkpoint(esp_timer_get_time());
    xSemaphoreTake(metrics,portMAX_DELAY);
    events.code=0;events.online=-1;events.status_at=0;events.total=-1;events.count_at=0;
    if(events.job==IN_PROGRESS){
        events.job=UNCONFIRMED;
        job_locked(events.job,events.pages);
        save_history(esp_timer_get_time());
    }
    fwver[0]=0;
    log_locked(7);
    xSemaphoreGive(metrics);
}
