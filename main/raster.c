// Fixed A4 print engine. JBIG parameters and ZjStream layout match foo2zjs -z1 -P -L0.
#include "raster.h"
#include "jbig/jbig.h"
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define YIELD() vTaskDelay(1)
#else
#define YIELD() ((void)0)
#endif
enum { W=4958, H=7017, STRIDE=624, BLOCK=65536 };
typedef struct {
    uint8_t bitmap[STRIDE*H], bid[BLOCK+20], row[15500], header[1796];
    int buffered;
    bool ok,bih;
    writer_t write;
} work_t;
static work_t *w;
bool raster_init(void){
#ifdef ESP_PLATFORM
    w=heap_caps_malloc(sizeof *w,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    w=malloc(sizeof *w);
#endif
    return w!=NULL;
}
static uint32_t be(const uint8_t *p){
    return (uint32_t)p[0]<<24 | p[1]<<16 | p[2]<<8 | p[3];
}
static void put(uint8_t *p,uint32_t v){
    p[0]=v>>24;p[1]=v>>16;p[2]=v>>8;p[3]=v;
}
static void emit(const void *p,size_t n){
    if(w->ok) w->ok=w->write(p,n);
}
static void chunk(int type,int size,int n,const int *items){
    uint8_t h[16+13*12]={0};
    put(h,16+size+n*12); put(h+4,type); put(h+8,n);
    put(h+12,(n*12<<16)|0x5a5a);
    for(int i=0;i<n;i++){
        uint8_t *p=h+16+i*12;
        put(p,12);put(p+4,(items[2*i]<<16)|0x100);put(p+8,items[2*i+1]);
    }
    emit(h,16+12*n);
}
static void flush_bid(bool last){
    int n=w->buffered;
    if(last){
        int pad=16+((4-n%4)%4);
        memset(w->bid+n,0,pad);n+=pad;
    }
    chunk(5,n,0,NULL);emit(w->bid,n);w->buffered=0;
}
static void encoded(unsigned char *p,size_t n,void *ctx){
    (void)ctx;
    if(!w->bih){
        if(n!=20){w->ok=false;return;}
        chunk(4,20,0,NULL);emit(p,n);w->bih=true;return;
    }
    while(n && w->ok){
        if(w->buffered==BLOCK) flush_bid(false);
        size_t take=BLOCK-w->buffered;
        if(take>n)take=n;
        memcpy(w->bid+w->buffered,p,take);
        w->buffered+=take;p+=take;n-=take;
    }
}
static void page(int copies){
    int attr[]={23,0,17,W,18,H,16,1,12,W,13,H,7,1,8,600,9,600,5,7,4,copies,3,9,6,1};
    chunk(2,0,13,attr);
    w->bih=false;w->buffered=0;
    struct jbg_enc_state enc;
    unsigned char *plane=w->bitmap;
    jbg_enc_init(&enc,STRIDE*8,H,1,&plane,encoded,NULL);
    jbg_enc_options(&enc,JBG_ILEAVE|JBG_SMID,JBG_DELAY_AT|JBG_LRLTWO|JBG_TPDON|JBG_TPBON|JBG_DPON,128,0,0);
    jbg_enc_out(&enc);jbg_enc_free(&enc);
    if(!w->bih || !w->buffered) w->ok=false;
    if(w->ok) flush_bid(true);
    chunk(6,0,0,NULL);chunk(3,0,0,NULL);
}
// PWG raster: run length is in pixels (bytes for packed 1-bit samples).
static bool decode(reader_t get,void *ctx){
    const uint8_t *h=w->header;
    unsigned dpi=be(h+276),width=be(h+372),height=be(h+376);
    unsigned bits=be(h+388),line=be(h+392),space=be(h+400);
    if((dpi!=300 && dpi!=600) || dpi!=be(h+280) || be(h+396)!=0) return false;
    int scale=600/dpi;
    if(width<4900/scale || width>5010/scale || height<6950/scale || height>7100/scale) return false;
    if(!((bits==1 || bits==8) && (space==18 || space==0 || space==3)) &&
       !(bits==24 && (space==19 || space==1))) return false;
    if(line!=(width*bits+7)/8 || line>sizeof w->row) return false;
    unsigned unit=bits==24?3:1;
    memset(w->bitmap,0,sizeof w->bitmap);
    static const int threshold[16]={8,136,40,168,200,72,232,104,56,184,24,152,248,120,216,88};
    for(unsigned y=0;y<height;){
        int count=get(ctx);
        if(count<0 || count+1>height-y)return false;
        unsigned reps=count+1,done=0;
        while(done<line){
            int code=get(ctx);
            if(code<0)return false;
            if(code==128){memset(w->row+done,space==3?0:255,line-done);break;}
            unsigned units=code<128?code+1:257-code;
            if(units*unit>line-done)return false;
            unsigned bytes=code<128?unit:units*unit;
            for(unsigned k=0;k<bytes;k++){
                int b=get(ctx);if(b<0)return false;
                w->row[done+k]=b;
            }
            if(code<128)for(unsigned k=1;k<units;k++)memcpy(w->row+done+k*unit,w->row+done,unit);
            done+=unit*units;
        }
        for(unsigned dy=y*scale;dy<(y+reps)*scale && dy<H;dy++){
            uint8_t *dest=w->bitmap+dy*STRIDE;
            if(dy>=y*scale+4){memcpy(dest,dest-4*STRIDE,STRIDE);continue;}
            for(unsigned x=0;x<width && x*scale<W;x++){
                const uint8_t *p=w->row+x*unit;
                int gray=bits==1?((w->row[x/8]&(128>>(x%8)))?255:0):
                         bits==8?*p:(77*p[0]+150*p[1]+29*p[2])>>8;
                if(space==3)gray=255-gray;
                for(int d=0;d<scale;d++){
                    int dx=x*scale+d;
                    if(gray<threshold[(dy%4)*4+dx%4])dest[dx/8]|=128>>(dx%8);
                }
            }
        }
        if((y>>8)!=((y+reps)>>8))YIELD();
        y+=reps;
    }
    return true;
}
bool raster_print(reader_t get,void *ctx,writer_t out,int copies,int *pages){
    *pages=0;
    if(!w || copies<1 || copies>99)return false;
    for(int i=0;i<4;i++)if(get(ctx)!="RaS2"[i])return false;
    w->write=out;w->ok=true;
    bool complete=false;
    for(;;){
        int c=get(ctx);
        if(c==-1){complete=*pages>0;break;}
        if(c<0 || *pages>=100)break;
        w->header[0]=c;
        for(int i=1;i<1796;i++){
            int b=get(ctx);if(b<0)goto finish;
            w->header[i]=b;
        }
        if(!decode(get,ctx))break;
        if(!*pages){
            static const char start[]="\033%-12345X@PJL JOB\n@PJL SET JAMRECOVERY=OFF\n@PJL SET DENSITY=3\n@PJL SET ECONOMODE=OFF\n@PJL SET RET=MEDIUM\n@PJL INFO STATUS\n@PJL USTATUS DEVICE = ON\n@PJL USTATUS JOB = ON\n@PJL USTATUS PAGE = ON\n@PJL USTATUS TIMED = 30\n@PJL SET JOBATTR=\"JobAttr4=00000000000000\"\0\033%-12345XJZJZ";
            int attrs[]={1,0,2,1,0,0};
            emit(start,sizeof start-1);chunk(0,0,3,attrs);
        }
        page(copies);
        if(!w->ok)return false;
        ++*pages;
    }
finish:
    if(*pages){
        static const char end[]="\033%-12345X@PJL EOJ\n\033%-12345X";
        chunk(1,0,0,NULL);emit(end,sizeof end-1);
    }
    return complete && w->ok;
}
