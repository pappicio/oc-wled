#include "moonraker.h"
#include "net.h"
#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <arpa/inet.h>
#include <math.h>
#include <unistd.h>

static void copystr(char*d,size_t n,const char*s){if(!n)return;size_t z=strlen(s?s:"");if(z>=n)z=n-1;memcpy(d,s?s:"",z);d[z]=0;}
static int read_file(const char *p,char *b,size_t n){FILE*f=fopen(p,"rb");if(!f)return -1;size_t z=fread(b,1,n-1,f);fclose(f);b[z]=0;return (int)z;}
static int marker_tunneled(void){return access("/usr/data/opencreator/tunneled/tunneled.sh",X_OK)==0;}
static int parse_url(const char*u,char*h,size_t hn,int*port,bool*https){const char*p;if(!strncmp(u,"http://",7)){p=u+7;*https=false;*port=80;}else if(!strncmp(u,"https://",8)){p=u+8;*https=true;*port=443;}else return -1;const char*end=strpbrk(p,"/\?#");size_t n=end?(size_t)(end-p):strlen(p);if(!n||n>=hn)return -1;char tmp[320];memcpy(tmp,p,n);tmp[n]=0;if(tmp[0]=='['){char *rb=strchr(tmp,']');if(!rb)return -1;if(rb[1]==':'){char*e;long v=strtol(rb+2,&e,10);if(!rb[2]||*e||v<1||v>65535)return -1;*port=(int)v;}else if(rb[1])return -1;}else{char *colon=strrchr(tmp,':');if(colon){*colon++=0;char*e;long v=strtol(colon,&e,10);if(!*colon||*e||v<1||v>65535)return -1;*port=(int)v;}}copystr(h,hn,tmp);return 0;}
static int select_base(MoonClient*m,const WledConfig*c){char host[256]="127.0.0.1";int port=7125;bool https=false;if(c->moonraker_url[0]){if(parse_url(c->moonraker_url,host,sizeof host,&port,&https)){m->url[0]=0;return -1;}}else if(marker_tunneled()){char raw[4096];if(read_file("/usr/data/opencreator/api-server.json",raw,sizeof raw)<0){m->url[0]=0;return -1;}JDoc d;if(j_parse(&d,raw)<0){m->url[0]=0;return -1;}int t=j_get(&d,0,"remote_host");char remote[256]="";j_string(&d,t,remote,sizeof remote);char *rp=remote;while(isspace((unsigned char)*rp))rp++;if(rp!=remote)memmove(remote,rp,strlen(rp)+1);size_t rn=strlen(remote);while(rn&&isspace((unsigned char)remote[rn-1]))remote[--rn]=0;j_free(&d);struct in_addr ip;if(!remote[0]||oc_resolve_ipv4(remote,&ip)||!inet_ntop(AF_INET,&ip,host,sizeof host)){m->url[0]=0;return -1;}}if(strcmp(m->host,host)||m->port!=port||m->https!=https){copystr(m->host,sizeof m->host,host);m->port=port;m->https=https;m->objects_ready=0;m->objects_query[0]=0;}if(c->moonraker_url[0])copystr(m->url,sizeof m->url,c->moonraker_url);else snprintf(m->url,sizeof m->url,"http://%s:%d",host,port);return 0;}
void moon_init(MoonClient*m){memset(m,0,sizeof(*m));}
static int get_json(MoonClient*m,const char*path,JDoc*d,char**body){size_t n=0;char *b=NULL;int hrc=m->https?oc_https_request(m->host,m->port,"GET",path,NULL,NULL,&b,&n,3):oc_http_request(m->host,m->port,"GET",path,NULL,NULL,&b,&n,3);if(hrc){return -1;}if(j_parse(d,b)<0){free(b);return -1;}if(body)*body=b;else free(b);return 0;}
static int is_extruder(const char*s);
static int make_objects(MoonClient*m,const WledConfig*c){
 JDoc d;char *body=NULL;
 if(get_json(m,"/printer/objects/list",&d,&body))return -1;
 int r=j_get(&d,0,"result"),a=j_get(&d,r,"objects");
 if(a<0||d.tokens[a].type!=J_ARRAY){free(body);j_free(&d);return -1;}
 char led_object[96];
 snprintf(led_object,sizeof led_object,"led %s",c->chamber_led_name);
 size_t used=0;
 for(int i=0;i<d.tokens[a].size;i++){
  int t=j_at(&d,a,i);char name[128];
  if(j_string(&d,t,name,sizeof name))continue;
  if(strcmp(name,"webhooks")&&strcmp(name,"print_stats")&&
     strcmp(name,"toolhead")&&strcmp(name,"motion_report")&&
     strcmp(name,"virtual_sdcard")&&strcmp(name,"heater_bed")&&
     strcmp(name,led_object)&&!is_extruder(name))continue;
  size_t n=strlen(name);
  if(used+n*3+2>=sizeof m->objects_query)break;
  if(used)m->objects_query[used++]='&';
  for(size_t z=0;z<n;z++){
   unsigned char ch=(unsigned char)name[z];
   if(ch==' '){memcpy(m->objects_query+used,"%20",3);used+=3;}
   else m->objects_query[used++]=(char)ch;
  }
 }
 m->objects_query[used]=0;m->objects_ready=used>0;
 free(body);j_free(&d);return m->objects_ready?0:-1;
}
static double getnum(const JDoc*d,int o,const char*k,double def){return j_number(d,j_get(d,o,k),def);}
static void getstr(const JDoc*d,int o,const char*k,char*out,size_t n,const char*def){copystr(out,n,def);int t=j_get(d,o,k);if(t>=0)j_string(d,t,out,n);}
static void pair(const JDoc*d,int o,double*t,double*g){*t=getnum(d,o,"temperature",0);*g=getnum(d,o,"target",0);}
static int is_extruder(const char*s){if(strncmp(s,"extruder",8))return 0;return !s[8]||isdigit((unsigned char)s[8]);}
int moon_fetch(MoonClient*m,const WledConfig*c,PrinterStatus*s){memset(s,0,sizeof(*s));copystr(s->klippy,sizeof s->klippy,"unknown");copystr(s->print_state,sizeof s->print_state,"standby");copystr(s->active_extruder,sizeof s->active_extruder,"extruder");if(select_base(m,c)){return -1;}if(strcmp(m->chamber_led_name,c->chamber_led_name)){copystr(m->chamber_led_name,sizeof m->chamber_led_name,c->chamber_led_name);m->objects_ready=0;m->objects_query[0]=0;}if(!m->objects_ready&&make_objects(m,c)){return -1;}char path[9000];snprintf(path,sizeof path,"/printer/objects/query?%s",m->objects_query);JDoc d;char *body=NULL;if(get_json(m,path,&d,&body)){m->objects_ready=0;return -1;}int result=j_get(&d,0,"result"),status=j_get(&d,result,"status");if(status<0){free(body);j_free(&d);m->objects_ready=0;return -1;}s->connected=true;int o=j_get(&d,status,"webhooks");getstr(&d,o,"state",s->klippy,sizeof s->klippy,"unknown");o=j_get(&d,status,"print_stats");getstr(&d,o,"state",s->print_state,sizeof s->print_state,"standby");s->filament_used=getnum(&d,o,"filament_used",0);o=j_get(&d,status,"virtual_sdcard");s->progress=getnum(&d,o,"progress",0);o=j_get(&d,status,"toolhead");getstr(&d,o,"homed_axes",s->homed_axes,sizeof s->homed_axes,"");getstr(&d,o,"extruder",s->active_extruder,sizeof s->active_extruder,"extruder");int pos=j_get(&d,j_get(&d,status,"motion_report"),"live_position");if(pos<0||d.tokens[pos].type!=J_ARRAY||d.tokens[pos].size<3)pos=j_get(&d,o,"position");if(pos>=0&&d.tokens[pos].type==J_ARRAY&&d.tokens[pos].size>=3){for(int i=0;i<3;i++)s->pos[i]=j_number(&d,j_at(&d,pos,i),0);s->has_pos=true;}int live=j_get(&d,j_get(&d,status,"motion_report"),"live_velocity");s->live_velocity=fabs(getnum(&d,j_get(&d,status,"motion_report"),"live_velocity",0));(void)live;int amin=j_get(&d,o,"axis_minimum"),amax=j_get(&d,o,"axis_maximum");(void)amin;(void)amax;
 char chamber_key[96];snprintf(chamber_key,sizeof chamber_key,"led %s",c->chamber_led_name);int chamber=j_get(&d,j_get(&d,status,chamber_key),"color_data");int first=j_at(&d,chamber,0);if(first>=0&&d.tokens[first].type==J_ARRAY&&d.tokens[first].size>=4){s->has_chamber_led=true;for(int i=0;i<4;i++)s->chamber_led[i]=j_number(&d,j_at(&d,first,i),0);}
 for(int i=status+1;i<d.tokens[status].next;){if(d.tokens[i].type==J_STRING){char name[64];if(!j_string(&d,i,name,sizeof name)&&is_extruder(name)&&s->extruder_count<8){int v=i+1;Heater*h=&s->extruders[s->extruder_count++];copystr(h->name,sizeof h->name,name);pair(&d,v,&h->temp,&h->target);}i=d.tokens[i+1].next;}else i=d.tokens[i].next;}
 o=j_get(&d,status,"heater_bed");pair(&d,o,&s->bed_temp,&s->bed_target);free(body);j_free(&d);return 0;}
static void form_encode(const char*s,char*out,size_t cap){size_t n=0;for(;*s&&n+4<cap;s++){unsigned char c=(unsigned char)*s;if(isalnum(c)||c=='_'||c=='-'||c=='.')out[n++]=(char)c;else if(c==' ')out[n++]='+';else{static const char h[]="0123456789ABCDEF";out[n++]='%';out[n++]=h[c>>4];out[n++]=h[c&15];}}out[n]=0;}
int moon_run_script(MoonClient*m,const WledConfig*c,const char*script){if(select_base(m,c))return -1;char enc[4096],body[4200];form_encode(script,enc,sizeof enc);snprintf(body,sizeof body,"script=%s",enc);char *response=NULL;size_t n;int rc=m->https?oc_https_request(m->host,m->port,"POST","/printer/gcode/script","application/x-www-form-urlencoded",body,&response,&n,3):oc_http_request(m->host,m->port,"POST","/printer/gcode/script","application/x-www-form-urlencoded",body,&response,&n,3);free(response);return rc;}
