#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
// Pure state transitions, also exercised by tests/telemetry.c.
typedef struct {
    uint32_t baseline,day,month,year,ymd,start,undated;
    uint8_t initialized;
} counters_t;
typedef struct {
    int code,online,job,pages,total;
    int64_t status_at,count_at,job_at;
    bool query_due;
    uint32_t starts,ends;
} events_t;
enum { NO_JOB, IN_PROGRESS, COMPLETE, FAILED, UNCONFIRMED };

static void advance(counters_t *c,uint32_t total,uint32_t date){
    // Never attribute the printer's prior lifetime count to this installation.
    if(!c->initialized || total<c->baseline){
        *c=(counters_t){.initialized=1,.baseline=total};
    }
    uint32_t delta=total-c->baseline;
    c->baseline=total;
    if(!date){c->undated+=delta;return;}
    if(!c->start)c->start=date;
    if(c->ymd/10000!=date/10000)c->year=0;
    if(c->ymd/100!=date/100)c->month=0;
    if(c->ymd!=date)c->day=0;
    c->ymd=date;
    c->day+=delta;c->month+=delta;c->year+=delta;
}
static int number(const char *v){
    if(!v || *v<'0'|| *v>'9')return -1;
    char *end;
    unsigned long n=strtoul(v,&end,10);
    if(n>2147483647UL || (*end && *end!='\n'))return -1;
    return (int)n;
}
static const char *field(const char *s,const char *name){
    const char *p=strstr(s,name);
    return p?p+strlen(name):NULL;
}
static void parse_event(events_t *e,const char *buf,int64_t now){
    const char *s=strstr(buf,"@PJL ");
    if(!s)return;
    const char *v=field(s,"@PJL INFO PAGECOUNT\n");
    if(v){
        int n=number(v);
        if(n>=0){e->total=n;e->count_at=now;}
        return;
    }
    if(strstr(s,"@PJL USTATUS JOB\n")){
        if(strstr(s,"\nSTART\n")){
            e->starts++;
            e->job=IN_PROGRESS;e->pages=0;e->job_at=now;
        }else if(strstr(s,"\nEND\n")){
            e->ends++;
            int n=number(field(s,"\nPAGES="));
            e->job=strstr(s,"\nRESULT=OK\n") && n>=0 ? COMPLETE :
                   (strstr(s,"\nRESULT=")&&!strstr(s,"\nRESULT=OK\n"))?FAILED:UNCONFIRMED;
            e->pages=n;e->job_at=now;e->query_due=true;
        }
        return;
    }
    v=field(s,"@PJL USTATUS PAGE\n");
    if(v){
        int n=number(v);
        if(n>=0){e->job=IN_PROGRESS;e->pages=n;e->job_at=now;e->query_due=true;}
        return;
    }
    if(!strstr(s,"@PJL INFO STATUS\n")&&!strstr(s,"@PJL USTATUS DEVICE\n")&&
       !strstr(s,"@PJL USTATUS TIMED\n"))return;
    int code=number(field(s,"\nCODE="));
    if(code<0)return;
    e->code=code;e->status_at=now;
    e->online=strstr(s,"\nONLINE=TRUE\n")?1:strstr(s,"\nONLINE=FALSE\n")?0:-1;
}
typedef struct {char line[512];size_t used;bool overflow;} frame_t;
static void feed(frame_t *f,events_t *e,const uint8_t *data,size_t len,int64_t now){
    for(size_t i=0;i<len;i++){
        unsigned ch=data[i];
        if(ch=='\f'){
            if(!f->overflow){f->line[f->used]=0;parse_event(e,f->line,now);}
            f->used=0;f->overflow=false;
        }else if(ch!='\r' && ch){
            if(f->used<sizeof f->line-1)f->line[f->used++]=(char)ch;
            else f->overflow=true;
        }
    }
}
