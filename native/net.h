#ifndef OCWLED_NET_H
#define OCWLED_NET_H
#include <stddef.h>
#include <stdint.h>
#include <netinet/in.h>
int oc_resolve_ipv4(const char *host,struct in_addr *out);
int oc_http_request(const char *host,int port,const char *method,const char *path,const char *content_type,const char *body,char **response,size_t *length,int timeout_s);
int oc_https_request(const char *host,int port,const char *method,const char *path,const char *content_type,const char *body,char **response,size_t *length,int timeout_s);
int oc_wled_send(const char *host,int port,const uint8_t *rgb,size_t leds,int offset,int timeout_s);
#endif
