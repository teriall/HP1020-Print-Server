// Regenerate with cc -Imain tools/testpage.c main/jbig/*.c -o /tmp/page && /tmp/page > main/testpage.h
#include <stdio.h>
#include "raster.c"
static bool output(const void *p,size_t n){
    const unsigned char *b=p;
    for(size_t i=0;i<n;i++)printf("%u,%s",b[i],i%32==31?"\n":"");
    return true;
}
static void box(int x,int y,int width,int height,int step){
    for(int j=y;j<y+height;j+=step)
        for(int i=x;i<x+width;i++)w->bitmap[j*STRIDE+i/8]|=128>>(i%8);
}
int main(void){
    if(!raster_init())return 1;
    memset(w,0,sizeof *w);
    w->ok=true;w->write=output;
    puts("static const unsigned char testpage[]={");
    const char *glyphs[]={"99f9999","e99e888","2622227","6999996","e11688f","6999996"};
    for(int i=0;i<6;i++)for(int y=0;y<7;y++)for(int x=0;x<4;x++){
        char v=glyphs[i][y];
        if((v>'9'?v-'a'+10:v-'0')&(8>>x))box(660+i*620+x*120,850+y*120,120,120,1);
    }
    for(int i=0;i<2;i++){
        box(300,300+i*6400,4350,8,1);
        box(300+i*4350,300,8,6400,1);
    }
    for(int i=0;i<8;i++){
        box(600+i*480,2400,400,700,i+1);
        for(int j=0;j<390;j+=2*(i+1))box(600+i*480+j,3800,i+1,800,1);
        box(600,5100+i*140,3750,i+1,1);
    }
    static const char start[]="\033%-12345X@PJL JOB\n@PJL USTATUS JOB = ON\n@PJL USTATUS PAGE = ON\n\033%-12345XJZJZ";
    int attrs[]={1,0,2,1,0,0};
    emit(start,sizeof start-1);chunk(0,0,3,attrs);
    page(1);
    chunk(1,0,0,NULL);
    static const char end[]="\033%-12345X@PJL EOJ\n\033%-12345X";
    emit(end,sizeof end-1);
    puts("};");
    return !w->ok;
}
