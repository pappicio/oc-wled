#include "wled.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
int main(void){unsigned char *rgb=malloc(500*3);assert(rgb);for(int i=0;i<1500;i++)rgb[i]=(unsigned char)(i&255);assert(wled_send_frame("127.0.0.1",21324,rgb,500,10)==0);free(rgb);puts("WLED DNRGB sender: passed");return 0;}
