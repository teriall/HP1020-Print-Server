// IPP print service for one physical A4 engine. No PDF interpreter on device.
#include "ipp.h"
#include "portal.h"
#include "raster.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "mdns.h"

#define LOG "ipp"
#define A4 "iso_a4_210x297mm"
#define PWG "image/pwg-raster"
static char URI[72],admin_url[56];
#define TITLE "HP LaserJet 1020"
#define UUID "893e1ca0-b66f-427c-853a-8c459892013c"
#define LIMIT (512U*1024*1024)

typedef struct {
    int fd,pos,len;
    uint8_t input[4096],response[7168];
    unsigned remain,total,used;
    bool chunked,next,finished,overflow;
    int64_t deadline;
    int op,copies,job;
    char format[80];
} request;
static atomic_int current_id,job_state,impressions;
atomic_bool cancelled;
static bool send_all(int fd,const void *ptr,size_t n){
    const char *p=ptr;
    while(n){
        int sent=send(fd,p,n,0);
        if(sent<=0)return false;
        p+=sent;n-=sent;
    }
    return true;
}
static int raw(request *r){
    if(r->pos==r->len){
        if(esp_timer_get_time()>r->deadline)return -2;
        r->len=recv(r->fd,r->input,sizeof r->input,0);
        r->pos=0;
        if(r->len<=0){r->len=0;return -2;}
    }
    return r->input[r->pos++];
}
static bool line(request *r,char *s,size_t cap){
    size_t i=0;
    while(i+1<cap){
        int c=raw(r);
        if(c<=0)return false;
        if(c=='\n'){s[i]=0;return true;}
        if(c!='\r')s[i++]=c;
    }
    return false;
}
static bool headers(request *r){
    char s[1024];
    if(!line(r,s,sizeof s) || (strncmp(s,"POST /ipp/print ",16) &&
       strncmp(s,"POST /ipp/print/",16) && strncmp(s,"POST / ",7)))return false;
    bool cont=false,length=false;
    for(int i=0;i<60;i++){
        if(!line(r,s,sizeof s))return false;
        if(!s[0]){
            if(length==r->chunked)return false;
            static const char ok[]="HTTP/1.1 100 Continue\r\n\r\n";
            return !cont || send_all(r->fd,ok,sizeof ok-1);
        }
        char *p=strchr(s,':');
        if(!p)return false;
        *p++=0;
        while(*p==' ' || *p=='\t')p++;
        if(!strcasecmp(s,"Content-Length")){
            char *end;
            unsigned long v=strtoul(p,&end,10);
            if(length || *end || !v || v>LIMIT)return false;
            r->remain=v;length=true;
        }else if(!strcasecmp(s,"Transfer-Encoding")){
            if(strcasecmp(p,"chunked"))return false;
            r->chunked=true;
        }else if(!strcasecmp(s,"Expect"))cont=!strcasecmp(p,"100-continue");
    }
    return false;
}
static int read_byte(void *ctx){
    request *r=ctx;
    if(r->op==2 && job_state==5 && cancelled)return -2;
    if(r->finished)return -1;
    if(!r->remain){
        if(!r->chunked)return -1;
        char s[96],*end;
        if(r->next && (!line(r,s,sizeof s) || *s))return -2;
        r->next=true;
        if(!line(r,s,sizeof s))return -2;
        unsigned long size=strtoul(s,&end,16);
        if(end==s || (*end && *end!=';') || size>LIMIT-r->total)return -2;
        r->remain=size;
        if(!size){
            if(!line(r,s,sizeof s) || *s)return -2;
            r->finished=true;return -1;
        }
    }
    r->remain--;r->total++;
    return raw(r);
}
static bool bytes(request *r,void *buf,unsigned n){
    uint8_t *p=buf;
    while(n--){
        int c=read_byte(r);if(c<0)return false;
        *p++=c;
    }
    return true;
}
static int word(request *r){
    int a=read_byte(r),b=read_byte(r);
    return a<0 || b<0 ? -1:a*256+b;
}
static bool parse(request *r){
    if(!bytes(r,r->response,8))return false;
    uint8_t *h=r->response;
    r->op=h[2]*256+h[3];r->copies=1;r->used=8;
    char name[256]={0};
    uint8_t value[1025];
    for(int i=0;i<1024 && r->total<65536;i++){
        int tag=read_byte(r);
        if(tag<1)return false;
        if(tag==3)return true;
        if(tag<16){name[0]=0;continue;}
        int n=word(r);
        if(n<0 || n>=sizeof name || !bytes(r,name,n))return false;
        if(n)name[n]=0;
        int len=word(r);
        if(len<0 || len>=sizeof value || !bytes(r,value,len))return false;
        value[len]=0;
        if(!strcmp(name,"document-format"))strlcpy(r->format,(char*)value,sizeof r->format);
        if(tag==0x21 && len==4){
            uint32_t v;
            memcpy(&v,value,4);
            if(!strcmp(name,"copies"))r->copies=ntohl(v);
            if(!strcmp(name,"job-id"))r->job=ntohl(v);
        }
    }
    return false;
}
static void append(request *r,const void *p,size_t n){
    if(n>sizeof r->response-r->used){r->overflow=true;return;}
    if(n)memcpy(r->response+r->used,p,n);
    r->used+=n;
}
static void byte(request *r,uint8_t v){append(r,&v,1);}
static void field(request *r,uint8_t tag,const char *name,const void *value,int len){
    uint16_t a=htons(strlen(name)),b=htons(len);
    byte(r,tag);append(r,&a,2);append(r,name,strlen(name));append(r,&b,2);append(r,value,len);
}
static void text(request *r,int t,const char *n,const char *v){field(r,t,n,v,strlen(v));}
static void num(request *r,int t,const char *n,int v){uint32_t x=htonl(v);field(r,t,n,&x,4);}
static void flag(request *r,const char *n,bool v){uint8_t b=v;field(r,0x22,n,&b,1);}
static void range(request *r,const char *n,int a,int b){uint32_t pair[]={htonl(a),htonl(b)};field(r,0x33,n,pair,8);}
static void resolution(request *r,const char *n,int dpi){
    uint8_t v[]={0,0,dpi>>8,dpi&255,0,0,dpi>>8,dpi&255,3};
    field(r,0x32,n,v,9);
}
#define KEY(n,v) text(r,0x44,n,v)
#define INT(n,v) num(r,0x21,n,v)
#define MEMBER(v) text(r,0x4a,"",v)
static void media(request *r,const char *name){
    field(r,0x34,name,NULL,0); MEMBER("media-size");field(r,0x34,"",NULL,0);
    MEMBER("x-dimension");INT("",21000);MEMBER("y-dimension");INT("",29700);
    field(r,0x37,"",NULL,0);
    MEMBER("media-bottom-margin");INT("",500);MEMBER("media-left-margin");INT("",500);
    MEMBER("media-right-margin");INT("",500);MEMBER("media-top-margin");INT("",500);
    field(r,0x37,"",NULL,0);
}
static void attributes(request *r){
    int s=printer;
    bool idle=s==READY, busy=s==BUSY;
    byte(r,4);
    text(r,0x45,"printer-uri-supported",URI);
    KEY("uri-authentication-supported","none");KEY("uri-security-supported","none");
    text(r,0x42,"printer-name",TITLE);
    text(r,0x41,"printer-info",TITLE " Wi-Fi");
    text(r,0x41,"printer-location","ESP32-S3");
    text(r,0x41,"printer-make-and-model",TITLE);
    text(r,0x45,"printer-more-info",admin_url);
    text(r,0x45,"printer-uuid","urn:uuid:" UUID);
    num(r,0x23,"printer-state",idle?3:busy?4:5);
    KEY("printer-state-reasons",idle||busy?"none":"offline-report");
    flag(r,"printer-is-accepting-jobs",idle||busy);
    INT("printer-up-time",esp_timer_get_time()/1000000);
    INT("queued-job-count",busy?1:0);
    KEY("ipp-versions-supported","1.1");KEY("","2.0");
    int ops[]={2,4,8,9,10,11};
    for(int i=0;i<6;i++)num(r,0x23,i?"":"operations-supported",ops[i]);
    text(r,0x47,"charset-configured","utf-8");text(r,0x47,"charset-supported","utf-8");
    text(r,0x48,"natural-language-configured","en");text(r,0x48,"generated-natural-language-supported","en");
    text(r,0x49,"document-format-default",PWG);text(r,0x49,"document-format-supported",PWG);
    KEY("compression-supported","none");flag(r,"color-supported",false);
    KEY("print-color-mode-default","monochrome");KEY("print-color-mode-supported","monochrome");
    KEY("output-mode-supported","monochrome");KEY("sides-default","one-sided");KEY("sides-supported","one-sided");
    KEY("media-default",A4);KEY("media-ready",A4);KEY("media-supported",A4);
    KEY("media-type-supported","stationery");KEY("media-source-supported","auto");
    KEY("media-col-supported","media-size");KEY("","media-top-margin");KEY("","media-left-margin");
    KEY("","media-bottom-margin");KEY("","media-right-margin");
    INT("media-bottom-margin-supported",500);INT("media-top-margin-supported",500);
    INT("media-left-margin-supported",500);INT("media-right-margin-supported",500);
    media(r,"media-col-default");media(r,"media-col-ready");media(r,"media-col-database");
    field(r,0x34,"media-size-supported",NULL,0);MEMBER("x-dimension");INT("",21000);
    MEMBER("y-dimension");INT("",29700);field(r,0x37,"",NULL,0);
    resolution(r,"printer-resolution-default",300);
    resolution(r,"printer-resolution-supported",300);resolution(r,"",600);
    resolution(r,"pwg-raster-document-resolution-supported",300);resolution(r,"",600);
    KEY("pwg-raster-document-type-supported","sgray_8");KEY("","black_1");
    KEY("pwg-raster-document-sheet-back","normal");
    num(r,0x23,"print-quality-default",4);num(r,0x23,"print-quality-supported",4);num(r,0x23,"",5);
    INT("copies-default",1);range(r,"copies-supported",1,99);
    flag(r,"multiple-document-jobs-supported",false);
    KEY("multiple-document-handling-supported","separate-documents-uncollated-copies");
    KEY("job-creation-attributes-supported","copies");KEY("","media");KEY("","media-col");
    KEY("","print-color-mode");KEY("","printer-resolution");KEY("","sides");KEY("","print-quality");
    KEY("which-jobs-supported","not-completed");KEY("","completed");KEY("","all");
    num(r,0x23,"orientation-requested-default",3);num(r,0x23,"orientation-requested-supported",3);
    INT("number-up-default",1);INT("number-up-supported",1);
}
static void job_attrs(request *r){
    int id=current_id, state=job_state;
    char uri[96];snprintf(uri,sizeof uri,"%s/%d",URI,id);
    byte(r,2);INT("job-id",id);text(r,0x45,"job-uri",uri);
    text(r,0x45,"job-printer-uri",URI);num(r,0x23,"job-state",state);
    KEY("job-state-reasons",state==9?"job-completed-successfully":state==5?"job-printing":
        state==7?"job-canceled-by-user":"aborted-by-system");
    INT("job-impressions-completed",impressions);
    text(r,0x42,"job-name","Mobile print");
}
static bool deliver(const void *p,size_t n){return !cancelled && usb_write_job(p,n);}
static int service(request *r){
    byte(r,1);text(r,0x47,"attributes-charset","utf-8");text(r,0x48,"attributes-natural-language","en");
    switch(r->op){
    case 11:attributes(r);return 0;
    case 10:if(job_state==5)job_attrs(r);return 0;
    case 9:
        if(!current_id || (r->job && r->job!=current_id))return 0x406;
        job_attrs(r);return 0;
    case 8:
        if(job_state!=5 || r->job!=current_id)return 0x406;
        cancelled=true;return 0;
    case 2:case 4:break;
    default:return 0x501;
    }
    if(*r->format && strcmp(r->format,PWG) && strcmp(r->format,"application/octet-stream"))return 0x40a;
    if(r->copies<1 || r->copies>99)return 0x40b;
    if(r->op==4)return 0;
    if(!usb_begin())return 0x507;
    current_id++;job_state=5;impressions=0;
    int pages=0;
    bool ok=raster_print(read_byte,r,deliver,r->copies,&pages);
    impressions=pages;job_state=cancelled?7:ok?9:8;
    ESP_LOGI(LOG,"Job %d: %d pages, %u bytes, state %d",(int)current_id,pages,r->total,(int)job_state);
    job_attrs(r);
    usb_finish();
    return ok?0:0x411;
}
static void handle(request *r){
    if(!headers(r) || !parse(r)){
        static const char bad[]="HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        send_all(r->fd,bad,sizeof bad-1);return;
    }
    int status=service(r);
    byte(r,3);
    if(r->overflow)return;
    r->response[2]=status>>8;r->response[3]=status;
    char h[160];
    int n=snprintf(h,sizeof h,"HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",r->used);
    send_all(r->fd,h,n);send_all(r->fd,r->response,r->used);
}
static int listener;
static QueueHandle_t clients;
static void dispatcher(void *arg){
    for(;;){
        int fd=accept(listener,NULL,NULL);
        if(fd<0){vTaskDelay(pdMS_TO_TICKS(100));continue;}
        if(xQueueSend(clients,&fd,0)!=pdTRUE)close(fd);
    }
}
static void worker(void *arg){
    request *r=arg;
    for(;;){
        int fd;
        xQueueReceive(clients,&fd,portMAX_DELAY);
        struct sockaddr_in local;
        socklen_t len=sizeof local;
        if(!getsockname(fd,(struct sockaddr*)&local,&len) && local.sin_addr.s_addr!=inet_addr("192.168.4.1")){
            struct timeval timeout={.tv_sec=30};
            setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);
            setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout);
            memset(r,0,sizeof *r);r->fd=fd;r->deadline=esp_timer_get_time()+600000000LL;
            handle(r);
        }
        close(fd);
    }
}
void ipp_start(void){
    snprintf(URI,sizeof URI,"ipp://%s.local:631/ipp/print",hostname);
    snprintf(admin_url,sizeof admin_url,"http://%s.local/",hostname);
    if(!raster_init()){ESP_LOGE(LOG,"No raster PSRAM, RAW only");return;}
    listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(631),.sin_addr.s_addr=htonl(INADDR_ANY)};
    if(listener<0 || bind(listener,(struct sockaddr*)&addr,sizeof addr) || listen(listener,4)){
        ESP_LOGE(LOG,"Cannot listen on 631");if(listener>=0)close(listener);return;
    }
    clients=xQueueCreate(3,sizeof(int));
    if(!clients){close(listener);return;}
    for(int i=0;i<2;i++){
        request *r=heap_caps_malloc(sizeof *r,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!r || xTaskCreatePinnedToCore(worker,"ipp",16384,r,3,NULL,1)!=pdPASS){
            free(r);if(!i){close(listener);return;}break;
        }
    }
    if(xTaskCreate(dispatcher,"ipp_listen",3584,NULL,4,NULL)!=pdPASS){close(listener);return;}
    mdns_txt_item_t txt[]={{"txtvers","1"},{"qtotal","1"},{"rp","ipp/print"},{"ty",TITLE},
       {"product","(" TITLE ")"},{"pdl",PWG},{"Color","F"},{"Duplex","F"},{"USB_MFG","HP"},
       {"USB_MDL","LaserJet 1020"},{"UUID",UUID},{"adminurl",admin_url}};
    esp_err_t err=mdns_service_add(TITLE,"_ipp","_tcp",631,txt,sizeof txt/sizeof txt[0]);
    if(err==ESP_OK)err=mdns_service_subtype_add_for_host(TITLE,"_ipp","_tcp",NULL,"_print");
    ESP_LOGI(LOG,"IPP port 631, mDNS %s, PSRAM free %u",esp_err_to_name(err),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
