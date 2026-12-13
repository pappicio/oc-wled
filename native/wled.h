#ifndef OCWLED_WLED_H
#define OCWLED_WLED_H
#include <stddef.h>
#include <netinet/in.h>
typedef struct { char name[128],version[64]; int count; char ip[INET_ADDRSTRLEN]; } WledInfo;
int wled_fetch_info(const char *host,WledInfo *info,int timeout_s);
int wled_fetch_info_at(const char *host,int http_port,WledInfo *info,int timeout_s);
int wled_set_state(const char *host,int on,int brightness,int timeout_s);
int wled_set_state_at(const char *host,int http_port,int on,int brightness,int timeout_s);
int wled_send_frame(const char *host,int port,const unsigned char *rgb,size_t leds,int offset);
int wled_check_local(const char *host,WledInfo *info,char *error,size_t error_size);
int wled_check_local_at(const char *host,int http_port,WledInfo *info,char *error,size_t error_size);
#endif
