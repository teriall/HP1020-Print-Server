#include <stdio.h>
#include "raster.h"
int rd(void *ctx){return fgetc(stdin);}
bool wr(const void *p,size_t n){return fwrite(p,1,n,stdout)==n;}
int main(void){int pages;if(!raster_init()||!raster_print(rd,NULL,wr,1,&pages))return 1; fprintf(stderr,"Pages: %d\n",pages);}
