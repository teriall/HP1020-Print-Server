#include <assert.h>
#include "telemetry.h"
static const char trace[]="@PJL USTATUS DEVICE\r\nCODE=41004\r\nDISPLAY=\"\"\r\nONLINE=FALSE\r\n\f"
"@PJL USTATUS DEVICE\r\nCODE=40021\r\nONLINE=FALSE\r\n\f"
"@PJL USTATUS DEVICE\r\nCODE=10003\r\nONLINE=FALSE\r\n\f"
"@PJL USTATUS DEVICE\r\nCODE=10023\r\nONLINE=TRUE\r\n\f"
"@PJL USTATUS PAGE\r\n1\r\n\f@PJL USTATUS JOB\r\nEND\r\nRESULT=OK\r\nPAGES=1\r\n\f"
"@PJL USTATUS DEVICE\r\nCODE=10001\r\nDISPLAY=\"\"\r\nONLINE=TRUE\r\n\f"
"@PJL INFO PAGECOUNT\r\n5471\r\n\f";
static void push(frame_t *f,events_t *e,const char *s){
 feed(f,e,(const uint8_t*)s,strlen(s),9000);
}
int main(void){
 for(size_t split=0;split<sizeof trace;split++){
  events_t e={0};frame_t f={0};
  feed(&f,&e,(const uint8_t*)trace,split,8000);
  feed(&f,&e,(const uint8_t*)trace+split,strlen(trace)-split,9000);
  assert(e.code==10001&&e.online==1&&e.total==5471&&e.job==COMPLETE&&e.pages==1&&e.query_due);
 }
 events_t e={0};frame_t f={0};
 push(&f,&e,"@PJL USTATUS JOB\nSTART\n\f");assert(e.job==IN_PROGRESS);
 push(&f,&e,"@PJL USTATUS PAGE\n1\n\f");assert(e.job==IN_PROGRESS&&e.pages==1);
 push(&f,&e,"@PJL INFO STATUS\nCODE=40600\nONLINE=FALSE\n\f");assert(e.code==40600&&!e.online);
 push(&f,&e,"@PJL USTATUS JOB\nEND\nRESULT=CANCELED\nPAGES=1\n\f");assert(e.job==FAILED);
 push(&f,&e,"@PJL USTATUS JOB\nEND\nPAGES=1\n\f");assert(e.job==UNCONFIRMED);
 push(&f,&e,"@PJL USTATUS JOB\nEND\nRESULT=OK\nPAGES=2\n");assert(e.job==UNCONFIRMED);
 push(&f,&e,"\f");assert(e.job==COMPLETE&&e.pages==2);
 assert(e.starts==1 && e.ends==3);
 push(&f,&e,"@PJL USTATUS JOB\nEND\nRESULT=OK\nPAGES=4\n\f");
 assert(e.ends==4 && e.job==COMPLETE && e.pages==4);
 for(int i=0;i<650;i++)push(&f,&e,"x");
 push(&f,&e,"\f@PJL INFO PAGECOUNT\n42\n\f");assert(e.total==42);
 push(&f,&e,"@PJL INFO PAGECOUNT\n42x\n\f");assert(e.total==42);
 counters_t c={0};
 advance(&c,5471,20261225);assert(!c.day&&!c.month&&!c.year);
 advance(&c,5472,20261225);advance(&c,5472,20261225);
 assert(c.day==1&&c.month==1&&c.year==1);
 counters_t restored=c;
 advance(&restored,5473,20261226);assert(restored.day==1&&restored.month==2&&restored.year==2);
 advance(&restored,5474,20270101);assert(restored.day==1&&restored.month==1&&restored.year==1);
 advance(&restored,5477,20270201);assert(restored.day==3&&restored.month==3&&restored.year==4);
 advance(&restored,5478,0);assert(restored.undated==1&&restored.year==4);
 advance(&restored,1,20270202);assert(!restored.day&&!restored.month&&!restored.year);
 puts("PJL frames, printer events, completion and calendar counters OK");
}
