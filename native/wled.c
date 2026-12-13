#include "wled.h"
#include "net.h"
#include "json.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void strval(const JDoc*d,int o,const char*k,char*out,size_t n){int t=j_get(d,o,k);if(t>=0)j_string(d,t,out,n);}
int wled_fetch_info_at(const char*host,int http_port,WledInfo*info,int timeout_s){memset(info,0,sizeof(*info));struct in_addr ip;if(oc_resolve_ipv4(host,&ip))return -1;if(!inet_ntop(AF_INET,&ip,info->ip,sizeof info->ip))return -1;char *body=NULL;size_t n=0;if(oc_http_request(host,http_port,"GET","/json/info",NULL,NULL,&body,&n,timeout_s))return -1;JDoc d;if(j_parse(&d,body)<0){free(body);return -1;}strval(&d,0,"name",info->name,sizeof info->name);strval(&d,0,"ver",info->version,sizeof info->version);int leds=j_get(&d,0,"leds");info->count=(int)j_number(&d,j_get(&d,leds,"count"),0);j_free(&d);free(body);return 0;}
int wled_set_state_at(const char*host,int http_port,int on,int brightness,int timeout_s){char body[128];if(on)snprintf(body,sizeof body,"{\"on\":true,\"bri\":%d,\"lor\":0,\"live\":false}",brightness<1?1:brightness>255?255:brightness);else snprintf(body,sizeof body,"{\"on\":false}");char *response=NULL;size_t n=0;int rc=oc_http_request(host,http_port,"POST","/json/state","application/json",body,&response,&n,timeout_s);free(response);return rc;}
int wled_send_frame(const char*host,int port,const unsigned char*rgb,size_t leds,int offset){return oc_wled_send(host,port,rgb,leds,offset,1);}
static int private_ip(struct in_addr ip){uint32_t x=ntohl(ip.s_addr);return (x>>24)==10||(x>>20)==0xac1||(x>>16)==0xc0a8||(x>>16)==0xa9fe||(x>>24)==127;}
int wled_check_local_at(const char*host,int http_port,WledInfo*info,char*error,size_t es){struct in_addr ip;if(oc_resolve_ipv4(host,&ip)){snprintf(error,es,"cannot resolve %s",host?host:"");return -1;}if(!private_ip(ip)){snprintf(error,es,"not a local network address");return -1;}int rc=wled_fetch_info_at(host,http_port,info,4);if(rc){snprintf(error,es,"WLED HTTP connection failed");return -1;}return 0;}

int wled_fetch_info(const char*h,WledInfo*i,int t){return wled_fetch_info_at(h,80,i,t);}
int wled_set_state(const char*h,int on,int bri,int t){return wled_set_state_at(h,80,on,bri,t);}
int wled_check_local(const char*h,WledInfo*i,char*e,size_t n){return wled_check_local_at(h,80,i,e,n);}
