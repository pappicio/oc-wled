#include "moonraker.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void){WledConfig c;wled_config_defaults(&c);strcpy(c.moonraker_url,"http://127.0.0.1:17125");MoonClient m;moon_init(&m);PrinterStatus s;assert(moon_fetch(&m,&c,&s)==0);assert(s.connected);assert(!strcmp(s.klippy,"ready"));assert(!strcmp(s.print_state,"printing"));assert(s.progress>.49&&s.progress<.51);assert(s.filament_used>12.2&&s.filament_used<12.4);assert(s.extruder_count==2);assert(s.bed_target==60);assert(s.has_pos&&s.pos[0]==128&&s.pos[1]==90);assert(s.has_chamber_led&&s.chamber_led[3]==.4);assert(moon_run_script(&m,&c,"SET_LED LED=chamber_led RED=0") == 0);puts("Moonraker HTTP/parser: passed");return 0;}
