#include "wled.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void){WledInfo i;assert(wled_fetch_info_at("127.0.0.1",18080,&i,3)==0);assert(!strcmp(i.name,"WLED-test"));assert(!strcmp(i.version,"0.14.0"));assert(i.count==70);assert(wled_set_state_at("127.0.0.1",18080,1,255,3)==0);assert(wled_set_state_at("127.0.0.1",18080,0,255,3)==0);char err[128];assert(wled_check_local_at("127.0.0.1",18080,&i,err,sizeof err)==0);assert(wled_check_local_at("8.8.8.8",18080,&i,err,sizeof err)<0);puts("WLED JSON API/check: passed");return 0;}
