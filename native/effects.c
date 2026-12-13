#include "wled_native.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static double clampd(double v,double lo,double hi){return v<lo?lo:v>hi?hi:v;}
RGB wled_hex(const char *s){RGB c={255,255,255}; unsigned x=0;if(s&&s[0]=='#'&&strlen(s)==7&&sscanf(s+1,"%x",&x)==1){c.r=(x>>16)&255;c.g=(x>>8)&255;c.b=x&255;}return c;}
RGB wled_mix(RGB a,RGB b,double t){t=clampd(t,0,1);RGB c={a.r+(b.r-a.r)*t,a.g+(b.g-a.g)*t,a.b+(b.b-a.b)*t};return c;}
static RGB scale(RGB a,double k){RGB c={a.r*k,a.g*k,a.b*k};return c;}
static RGB grad(const RGB *s,int n,double t){t=clampd(t,0,1);if(n<2)return s[0];double p=t*(n-1);int i=(int)p;if(i>=n-1)return s[n-1];return wled_mix(s[i],s[i+1],p-i);}
static void solid(Frame *f,RGB c,double level){for(size_t i=0;i<f->count;i++)f->pixels[i]=scale(c,level);}
void wled_draw_carriage(Frame *f,double pos,RGB base,RGB glow,double base_level,double width){double sigma=fmax(.5,width/2.5);RGB bg=scale(base,base_level);for(size_t i=0;i<f->count;i++){double d=((double)i-pos)/sigma;f->pixels[i]=wled_mix(bg,glow,exp(-.5*d*d));}}
void wled_draw_progress(Frame *f,double p,RGB color,double level,double unlit){double lit=clampd(p,0,1)*f->count;for(size_t i=0;i<f->count;i++){double k=clampd(lit-i,0,1);f->pixels[i]=scale(color,level*(unlit+(1-unlit)*k));}}
void wled_draw_carriage_progress(Frame *f,double pos,double p,RGB bar,RGB glow,double base_level,double glow_level,double width){wled_draw_progress(f,p,bar,base_level,.15);glow=scale(glow,glow_level);double sigma=fmax(.5,width/2.5);for(size_t i=0;i<f->count;i++){double d=((double)i-pos)/sigma;f->pixels[i]=wled_mix(f->pixels[i],glow,exp(-.5*d*d));}}
static void heating(Frame *f,double p,const RGB *stops,int ns,double level,bool fill){if(!fill){solid(f,grad(stops,ns,p),level);return;}double lit=clampd(p,0,1)*f->count;for(size_t i=0;i<f->count;i++)f->pixels[i]=scale(grad(stops,ns,((double)i+.5)/f->count),level*clampd(lit-i,0,1));}
static void breathe(Frame *f,RGB c,double level,double t,double period){period=fmax(.5,period);double wave=.5-.5*cos(2*M_PI*t/period);solid(f,c,level*(.15+.85*wave));}
static void flash(Frame *f,RGB c,double level,double t){solid(f,c,((int)(t*5.0)%2==0)?level:0);}
static void hsv(double h,double *r,double *g,double *b){double x=h*6, i=floor(x),q=x-i,p=0,t=1-q;switch(((int)i)%6){case 0:*r=1;*g=q;*b=p;break;case 1:*r=t;*g=1;*b=p;break;case 2:*r=p;*g=1;*b=q;break;case 3:*r=p;*g=t;*b=1;break;case 4:*r=q;*g=p;*b=1;break;default:*r=1;*g=p;*b=t;}}
static void rainbow(Frame *f,double now,double level){for(size_t i=0;i<f->count;i++){double r,g,b;hsv(fmod((double)i/fmax(1,f->count)+now*.15,1),&r,&g,&b);f->pixels[i]=(RGB){r*255*level,g*255*level,b*255*level};}}
void wled_draw_state(Frame *f,const StateConfig *s,const char *state,double p,const char *kind,double now){RGB c=wled_hex(s->color);double level=s->brightness/100.0;if(!strcmp(state,"heating")){RGB stops[6];int n=0;char (*arr)[8]=!strcmp(kind,"bed")?(char (*)[8])s->bed_gradient:(char (*)[8])s->gradient;n=!strcmp(kind,"bed")?s->bed_gradient_count:s->gradient_count;for(int i=0;i<n;i++)stops[i]=wled_hex(arr[i]);heating(f,p,stops,n,level,!strcmp(s->mode,"fill"));}
 else if(!strcmp(state,"ready")){if(s->breathe)breathe(f,c,level,now,2);else solid(f,c,level);}
 else if(!strcmp(state,"paused"))breathe(f,c,level,now,s->period_s);
 else if(!strcmp(state,"complete")){if(!strcmp(s->effect,"rainbow"))rainbow(f,now,level);else if(!strcmp(s->effect,"pulse"))breathe(f,c,level,now,2);else solid(f,c,level);}
 else if(!strcmp(state,"cancelled"))flash(f,c,level,now);
 else if(!strcmp(state,"cooldown"))solid(f,wled_mix(wled_hex(s->to_color),wled_hex(s->from_color),p),level);
 else if(!strcmp(state,"error"))breathe(f,c,level,now,1.5);
 else solid(f,c,level);
}
uint8_t *wled_frame_bytes(const Frame *f){if(!f||!f->pixels)return NULL;uint8_t *b=malloc(f->count*3);if(!b)return NULL;for(size_t i=0;i<f->count;i++){RGB c=f->pixels[i];b[i*3]=(uint8_t)floor(clampd(c.r,0,255)+.5);b[i*3+1]=(uint8_t)floor(clampd(c.g,0,255)+.5);b[i*3+2]=(uint8_t)floor(clampd(c.b,0,255)+.5);}return b;}
