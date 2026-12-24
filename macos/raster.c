#include <cups/raster.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int main(int argc,char **argv){
    if(argc!=6 && argc!=7) return 1;
    int fd=argc==7?open(argv[6],O_RDONLY):0;
    if(fd<0) return 1;
    cups_raster_t *r=cupsRasterOpen(fd,CUPS_RASTER_READ);
    if(!r) return 1;
    cups_page_header2_t h;
    unsigned char row[1024];
    int pages=0;
    while(cupsRasterReadHeader2(r,&h)){
        unsigned bytes=(h.cupsWidth+7)/8;
        if(h.cupsWidth<4800 || h.cupsWidth>5000 || h.cupsHeight<6800 ||
           h.cupsHeight>7100 || h.cupsBitsPerPixel!=1 ||
           h.HWResolution[0]!=600 || h.HWResolution[1]!=600 ||
           h.cupsBytesPerLine<bytes || h.cupsBytesPerLine>sizeof row ||
           (h.cupsColorSpace!=CUPS_CSPACE_K && h.cupsColorSpace!=CUPS_CSPACE_W)){
            fprintf(stderr,"ERROR: Expected monochrome A4 at 600 dpi\n");
            return 1;
        }
        printf("P4\n%u %u\n",h.cupsWidth,h.cupsHeight);
        for(unsigned y=0;y<h.cupsHeight;y++){
            if(cupsRasterReadPixels(r,row,h.cupsBytesPerLine)!=h.cupsBytesPerLine) return 1;
            if(h.cupsColorSpace==CUPS_CSPACE_W)
                for(unsigned i=0;i<bytes;i++) row[i]^=255;
            if(fwrite(row,1,bytes,stdout)!=bytes) return 1;
        }
        pages++;
    }
    cupsRasterClose(r);
    close(fd);
    return !pages || fflush(stdout)!=0;
}
