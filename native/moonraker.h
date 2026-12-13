#ifndef OCWLED_MOONRAKER_H
#define OCWLED_MOONRAKER_H
#include "wled_native.h"
typedef struct { char host[256]; int port; bool https; char url[320],chamber_led_name[64]; char objects_query[8192]; int objects_ready; } MoonClient;
void moon_init(MoonClient *m);
int moon_fetch(MoonClient *m,const WledConfig *cfg,PrinterStatus *status);
int moon_run_script(MoonClient *m,const WledConfig *cfg,const char *script);
#endif
