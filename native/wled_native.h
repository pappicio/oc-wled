#ifndef OC_WLED_NATIVE_H
#define OC_WLED_NATIVE_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct { double r,g,b; } RGB;
typedef struct { char name[32]; double temp,target; } Heater;
typedef struct {
    bool connected; char klippy[24], print_state[24], active_extruder[32], homed_axes[8];
    double progress, filament_used, pos[3], live_velocity;
    bool has_pos; Heater extruders[8]; size_t extruder_count; double bed_temp,bed_target;
    bool has_chamber_led; double chamber_led[4];
} PrinterStatus;
typedef struct { bool enabled; int start,count; } Segment;
typedef struct {
    bool enabled,has_fallback; char color[8],from_color[8],to_color[8]; int brightness; bool fallback_off; char fallback_color[8]; int fallback_brightness;
    bool breathe; double period_s,duration_s;
    char effect[24],mode[12],gradient[6][8],bed_gradient[6][8]; int gradient_count,bed_gradient_count;
    bool bed_enabled,idle_heating; char axis[2]; bool invert,use_tool_colors,segments_enabled,reverse_x,reverse_y;
    char base_color[8],glow_color[8],secondary_color[8],progress_color[8],tool_colors[4][8];
    int base_brightness,glow_brightness,glow_width,max_x,max_y,range_start,range_end;
    double x_min_offset_adjust,x_max_offset_adjust,y_min_offset_adjust,y_max_offset_adjust,low_temp;
    Segment x1,y,x2;
} StateConfig;
typedef struct {
    bool enabled,reverse,chamber_led_startup_off;
    char chamber_led_name[64],language[8],moonraker_url[256],wled_host[256];
    int udp_port,led_count,offset,master_brightness,idle_power_off_min;
    int fps,poll_ms,poll_fast_ms,poll_carriage_ms; StateConfig idle,heating,ready,printing,paused,complete,cancelled,cooldown,error;
} WledConfig;
typedef struct { RGB *pixels; size_t count; } Frame;
typedef struct {
    WledConfig cfg; PrinterStatus status; int detected_leds; char state[24],prev_print_state[24],last_kind[16];
    double timer_until; char timer_state[24]; bool timer_active;
    double heat_start[9],heat_prev[9]; bool heat_start_valid[9]; char heat_names[9][32];
    double cool_peak,idle_since,last_render,fade_t0,pos,pos_x1,pos_y,pos_x2;
    bool cooling,has_idle_since,has_last_render,has_pos,has_pos_x1,has_pos_y,has_pos_x2;
    RGB *last_frame,*fade_from,*out; size_t last_count,fade_count; bool has_fade;
    bool override_active; char override_state[24],override_motion[16]; double override_progress,override_start,override_until; bool override_has_progress;
} WledEngine;
void wled_config_defaults(WledConfig *c);
void wled_engine_init(WledEngine *e,const WledConfig *c);
void wled_engine_status(WledEngine *e,const PrinterStatus *s);
int wled_engine_set_override(WledEngine *e,const char *state,double progress,bool has_progress,double seconds,const char *motion,double now);
void wled_engine_clear_override(WledEngine *e);
int wled_engine_poll_interval(const WledEngine *e);
int wled_engine_render(WledEngine *e,double now,Frame *out,bool *power);
void wled_engine_free(WledEngine *e);
void wled_draw_state(Frame *f,const StateConfig *s,const char *state,double p,const char *kind,double now);
void wled_draw_carriage(Frame *f,double pos,RGB base,RGB glow,double base_level,double width);
void wled_draw_progress(Frame *f,double progress,RGB color,double level,double unlit);
void wled_draw_carriage_progress(Frame *f,double pos,double progress,RGB bar,RGB glow,double base_level,double glow_level,double width);
RGB wled_mix(RGB a,RGB b,double t);
RGB wled_hex(const char *s);
uint8_t *wled_frame_bytes(const Frame *f);
#endif
