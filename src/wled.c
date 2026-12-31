/* OpenCreator WLED - native daemon (printer state -> WLED strip + settings web page).
 * Port of app/wled_daemon.py, engine.py, effects.py, config.py, moonraker.py, wled.py, netutil.py. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <malloc.h>
#ifndef __GLIBC__      /* musl gives the memory back by itself and has none of these */
#define malloc_trim(n) ((void)0)
#define M_ARENA_MAX 0
#define M_TRIM_THRESHOLD 0
#define mallopt(a, b) ((void)0)
#endif
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "json.h"
#include "util.h"
#include "oc_peer.h"

#define VERSION "0.7.0"
#define MAX_BODY (64 * 1024)
#define INFO_EVERY 15.0
#define FADE_S 0.5
#define DEFAULT_LEDS 65

#include "defaults.inc"
#include "limits.inc"

/* ------------------------------------------------------------ globals */

static pthread_mutex_t G; /* recursive: guards config, engine and daemon state */
static volatile int stopping;

static char DATA[512], CFG_PATH[600], STATE_PATH[600], CL_PATH[600], WEB_DIR[600];
static char API_CONFIG[600], TUNNEL_MARKER[600];
static Json *CFG, *DEFAULTS;

/* activity log: 0 off (startup and errors only, as always), 1 activity (state changes, power, tests),
   2 debug (+ Moonraker changes, hysteresis, latches, sudden dark frames, send errors), 3 verbose (+ every poll) */
static volatile int LOGLV;
#define WLA(...) do { if (LOGLV >= 1) wlog(__VA_ARGS__); } while (0)
#define WLD(...) do { if (LOGLV >= 2) wlog(__VA_ARGS__); } while (0)
#define WLV(...) do { if (LOGLV >= 3) wlog(__VA_ARGS__); } while (0)

static void wlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void wlog(const char *fmt, ...)
{
    va_list ap;
    pthread_mutex_lock(&G);
    printf("[OpenCreator WLED] ");
    if (LOGLV > 0) {   /* timestamps only when the activity log is on: the default log stays as before */
        struct timeval tv;
        struct tm tmv;
        char ts[16];
        gettimeofday(&tv, NULL);
        localtime_r(&tv.tv_sec, &tmv);
        strftime(ts, sizeof(ts), "%H:%M:%S", &tmv);
        printf("%s.%d ", ts, (int)(tv.tv_usec / 100000));
    }
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    pthread_mutex_unlock(&G);
}

static double mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void sleep_s(double s)
{
    struct timespec ts;
    if (s <= 0) return;
    ts.tv_sec = (time_t)s;
    ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

static const char *envd(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && *v ? v : def;
}

/* ------------------------------------------------------------ Json helpers */

static const Json *jpath(const Json *root, const char *path)
{
    char part[64];
    const Json *cur = root;
    while (cur && *path) {
        size_t n = strcspn(path, ".");
        if (n >= sizeof(part)) return NULL;
        memcpy(part, path, n);
        part[n] = '\0';
        if (cur->t != J_OBJ) return NULL;
        cur = jget(cur, part);
        path += n;
        if (*path == '.') path++;
    }
    return cur;
}

static int jnum(const Json *j, double *out)
{
    if (!j) return 0;
    if (j->t == J_INT) { *out = (double)j->i; return 1; }
    if (j->t == J_DBL) { *out = j->d; return 1; }
    return 0;
}

static double gn(const Json *o, const char *key)
{
    const Json *j = o ? jget(o, key) : NULL;
    double d = 0;
    if (j && j->t == J_BOOL) return j->b;
    jnum(j, &d);
    return d;
}

static int gb(const Json *o, const char *key)
{
    const Json *j = o ? jget(o, key) : NULL;
    return j ? jtruthy(j) : 0;
}

static const char *gs(const Json *o, const char *key)
{
    const Json *j = o ? jget(o, key) : NULL;
    return j && j->t == J_STR ? j->s : "";
}

static const Json *cfg_sec(const char *path) { return jpath(CFG, path); }

/* Python float(x): 0 ok, -1 error (msg filled) */
static int py_float(const Json *j, double *out, char *msg, size_t msz)
{
    if (!j || j->t == J_NULL) {
        snprintf(msg, msz, "float() argument must be a string or a real number, not 'NoneType'");
        return -1;
    }
    if (j->t == J_INT || j->t == J_DBL) { jnum(j, out); return 0; }
    if (j->t == J_BOOL) { *out = j->b; return 0; }
    if (j->t == J_STR) {
        char *e, *t = xstrdup(j->s);
        char *s = str_trim(t);
        double v;
        if (*s) {
            v = strtod(s, &e);
            if (*e == '\0') { *out = v; free(t); return 0; }
        }
        snprintf(msg, msz, "could not convert string to float: '%s'", j->s);
        free(t);
        return -1;
    }
    snprintf(msg, msz, "float() argument must be a string or a real number, not '%s'", j->t == J_ARR ? "list" : "dict");
    return -1;
}

static void py_str(const Json *j, char *out, size_t sz)
{
    if (!j) { out[0] = '\0'; return; }
    switch (j->t) {
    case J_STR: snprintf(out, sz, "%s", j->s); break;
    case J_NULL: snprintf(out, sz, "None"); break;
    case J_BOOL: snprintf(out, sz, "%s", j->b ? "True" : "False"); break;
    default: {
        char *d = json_dump(j, -1, 1, NULL);
        snprintf(out, sz, "%s", d);
        free(d);
    }
    }
}

/* ------------------------------------------------------------ config */

static int is_color(const char *s)
{
    int k;
    if (!s || strlen(s) != 7 || s[0] != '#') return 0;
    for (k = 1; k < 7; k++)
        if (!isxdigit((unsigned char)s[k])) return 0;
    return 1;
}

static int is_host(const char *s)
{
    size_t n = strlen(s), k;
    if (n < 1 || n > 253) return 0;
    for (k = 0; k < n; k++)
        if (!isalnum((unsigned char)s[k]) && s[k] != '.' && s[k] != '_' && s[k] != '-') return 0;
    return 1;
}

static int is_url(const char *s)
{
    const char *p;
    size_t n = 0;
    if (!strncmp(s, "http://", 7)) p = s + 7;
    else if (!strncmp(s, "https://", 8)) p = s + 8;
    else return 0;
    while (p[n] && (isalnum((unsigned char)p[n]) || strchr("._:[]-", p[n]))) n++;
    if (n < 1 || n > 253) return 0;
    p += n;
    if (*p == '/') p++;
    return *p == '\0';
}

static int in_list(const char *where, const char *const *tbl, size_t cnt, size_t *idx)
{
    size_t k;
    for (k = 0; k < cnt; k++)
        if (!strcmp(tbl[k], where)) { *idx = k; return 1; }
    return 0;
}

static const char *CH_KEYS[] = {"language", "states.heating.mode", "states.printing.effect", "states.printing.axis",
                                "states.complete.effect", "states.klipper_wait.effect", "states.klipper_ok.effect", "log_level"};
static const char *CH_VALS[][5] = {{"auto", "it", "en", NULL},
                                   {"fill", "fade", NULL},
                                   {"carriage", "progress", "carriage_progress", "solid", NULL},
                                   {"x", "y", NULL},
                                   {"rainbow", "pulse", "solid", NULL},
                                   {"breathe", "solid", "rainbow", NULL},
                                   {"solid", "pulse", "flash", "rainbow", NULL},
                                   {"off", "activity", "debug", "verbose", NULL}};
static const char *CL_KEYS[] = {"states.heating.gradient", "states.heating.bed_gradient", "states.printing.tool_colors"};
static const int CL_LO[] = {2, 2, 4}, CL_HI[] = {6, 6, 4};

static Json *sanitize(const Json *raw, const Json *def, const char *path)
{
    Json *out = jobj();
    size_t k, ix;
    int isobj = raw && raw->t == J_OBJ;
    for (k = 0; k < def->len; k++) {
        const char *key = def->keys[k];
        const Json *dv = def->items[k], *val = isobj ? jget(raw, key) : NULL;
        char where[200];
        if (!val) val = dv;
        if (path[0]) snprintf(where, sizeof(where), "%s.%s", path, key);
        else snprintf(where, sizeof(where), "%s", key);

        if (dv->t == J_OBJ) {
            jset(out, key, sanitize(val, dv, where));
        } else if (in_list(where, CL_KEYS, 3, &ix)) {
            Json *arr = jarr();
            size_t q;
            if (val->t == J_ARR) {
                for (q = 0; q < val->len; q++) {
                    const Json *c = val->items[q];
                    if (c->t == J_STR && is_color(c->s)) {
                        char *l = xstrdup(c->s);
                        str_lower(l);
                        jpush(arr, jstr(l));
                        free(l);
                    }
                }
            }
            if ((int)arr->len < CL_LO[ix]) {
                json_free(arr);
                arr = json_dup(dv);
            }
            while ((int)arr->len > CL_HI[ix]) {
                json_free(arr->items[arr->len - 1]);
                arr->len--;
            }
            jset(out, key, arr);
        } else if (in_list(where, CH_KEYS, 8, &ix)) {
            int ok = 0, q;
            if (val->t == J_STR)
                for (q = 0; CH_VALS[ix][q]; q++)
                    if (!strcmp(CH_VALS[ix][q], val->s)) ok = 1;
            jset(out, key, json_dup(ok ? val : dv));
        } else if (dv->t == J_BOOL) {
            jset(out, key, json_dup(val->t == J_BOOL ? val : dv));
        } else if (dv->t == J_INT || dv->t == J_DBL) {
            double v, lo = -1e9, hi = 1e9;
            size_t q;
            if (!strcmp(where, "version") || !jnum(val, &v) || v != v) {
                jset(out, key, json_dup(dv));
                continue;
            }
            for (q = 0; q < sizeof(LIMITS) / sizeof(LIMITS[0]); q++)
                if (!strcmp(LIMITS[q].k, where)) { lo = LIMITS[q].lo; hi = LIMITS[q].hi; }
            v = v < lo ? lo : v;
            v = v > hi ? hi : v;
            if (dv->t == J_INT) jset(out, key, jint((long long)rint(v)));
            else jset(out, key, jdbl(v));
        } else if (dv->t == J_STR && dv->s[0] == '#') {
            if (val->t == J_STR && is_color(val->s)) {
                char *l = xstrdup(val->s);
                str_lower(l);
                jset(out, key, jstr(l));
                free(l);
            } else jset(out, key, json_dup(dv));
        } else if (!strcmp(where, "wled.host")) {
            jset(out, key, jstr(val->t == J_STR && is_host(val->s) ? val->s : ""));
        } else if (!strcmp(where, "moonraker_url")) {
            if (val->t == J_STR && is_url(val->s)) {
                char *t = xstrdup(val->s);
                size_t l = strlen(t);
                while (l && t[l - 1] == '/') t[--l] = '\0';
                jset(out, key, jstr(t));
                free(t);
            } else jset(out, key, jstr(""));
        } else {
            jset(out, key, json_dup(val->t == J_STR ? val : dv));
        }
    }
    return out;
}

static int save_config(const Json *c)
{
    char *s = json_dump(c, 2, 1, NULL), *t;
    int rc;
    size_t n;
    if (!s) return -1;
    n = strlen(s);
    t = malloc(n + 2);
    memcpy(t, s, n);
    t[n] = '\n';
    t[n + 1] = '\0';
    free(s);
    mkdir_p(DATA, 0755);
    rc = write_file_atomic(CFG_PATH, t, n + 1, 0644);
    free(t);
    return rc;
}

static Json *load_config(void)
{
    size_t n;
    char *txt = read_file(CFG_PATH, &n, 1024 * 1024);
    if (txt) {
        char err[100];
        Json *raw = json_parse(txt, n, err, sizeof(err));
        free(txt);
        if (raw) {
            Json *c = sanitize(raw, DEFAULTS, "");
            json_free(raw);
            return c;
        }
    }
    return json_dup(DEFAULTS);
}

/* ------------------------------------------------------------ effects */

typedef struct { double r, g, b; } C3;
typedef struct { C3 *p; int n; } Frame;

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static double clamp01(double v) { return clampd(v, 0.0, 1.0); }

static C3 hexc(const char *s)
{
    unsigned r = 0, g = 0, b = 0;
    if (s && strlen(s) >= 7) sscanf(s + 1, "%2x%2x%2x", &r, &g, &b);
    return (C3){(double)r, (double)g, (double)b};
}

static C3 mixc(C3 a, C3 b, double t)
{
    t = clamp01(t);
    return (C3){a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

static C3 scalec(C3 c, double k) { return (C3){c.r * k, c.g * k, c.b * k}; }
static int eqc(C3 a, C3 b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

static Frame fnew(int n)
{
    Frame f;
    f.n = n;
    f.p = calloc((size_t)(n > 0 ? n : 1), sizeof(C3));
    return f;
}

static void ffree(Frame *f)
{
    free(f->p);
    f->p = NULL;
    f->n = 0;
}

static Frame fdup(const Frame *a)
{
    Frame f = fnew(a->n);
    memcpy(f.p, a->p, (size_t)a->n * sizeof(C3));
    return f;
}

static C3 gradient(const C3 *stops, int cnt, double t)
{
    double pos;
    int index;
    t = clamp01(t);
    if (cnt == 1) return stops[0];
    pos = t * (cnt - 1);
    index = (int)pos;
    if (index >= cnt - 1) return stops[cnt - 1];
    return mixc(stops[index], stops[index + 1], pos - index);
}

static Frame fx_solid(int n, C3 c, double level)
{
    Frame f = fnew(n);
    int i;
    for (i = 0; i < n; i++) f.p[i] = scalec(c, level);
    return f;
}

static Frame fx_heating(int n, double progress, const C3 *stops, int cnt, double level, int fill)
{
    int i;
    if (!fill) return fx_solid(n, gradient(stops, cnt, progress), level);
    {
        Frame f = fnew(n);
        double lit = clamp01(progress) * n;
        for (i = 0; i < n; i++) {
            double coverage = clamp01(lit - i);
            f.p[i] = scalec(gradient(stops, cnt, (i + 0.5) / n), level * coverage);
        }
        return f;
    }
}

static Frame fx_carriage(int n, double pos, C3 base, C3 glow, double base_level, double width)
{
    double sigma = width / 2.5 > 0.5 ? width / 2.5 : 0.5;
    C3 bg = scalec(base, base_level);
    Frame f = fnew(n);
    int i;
    for (i = 0; i < n; i++) {
        double d = (i - pos) / sigma;
        f.p[i] = mixc(bg, glow, exp(-0.5 * (d * d)));
    }
    return f;
}

static Frame fx_progress_bar(int n, double progress, C3 color, double level)
{
    double lit = clamp01(progress) * n, unlit = 0.15;
    Frame f = fnew(n);
    int i;
    for (i = 0; i < n; i++) {
        double k = clamp01(lit - i);
        f.p[i] = scalec(color, level * (unlit + (1.0 - unlit) * k));
    }
    return f;
}

static Frame fx_carriage_progress(int n, double pos, double progress, C3 bar_color, C3 glow, double base_level,
                                  double glow_level, double width)
{
    double sigma = width / 2.5 > 0.5 ? width / 2.5 : 0.5;
    Frame bar = fx_progress_bar(n, progress, bar_color, base_level);
    C3 g = scalec(glow, glow_level);
    int i;
    for (i = 0; i < n; i++) {
        double d = (i - pos) / sigma;
        bar.p[i] = mixc(bar.p[i], g, exp(-0.5 * (d * d)));
    }
    return bar;
}

static Frame fx_breathe(int n, C3 color, double level, double t, double period)
{
    double wave;
    if (period < 0.5) period = 0.5;
    wave = 0.5 - 0.5 * cos(2.0 * M_PI * t / period);
    return fx_solid(n, color, level * (0.15 + 0.85 * wave));
}

static Frame fx_flash(int n, C3 color, double level, double t)
{
    int on = ((long long)(t * 2.5 * 2)) % 2 == 0;
    return fx_solid(n, color, on ? level : 0.0);
}

static C3 hsv1(double h)
{
    double v = 1.0, s = 1.0, f, p, q, t;
    int i = (int)(h * 6.0);
    f = h * 6.0 - i;
    p = v * (1.0 - s);
    q = v * (1.0 - s * f);
    t = v * (1.0 - s * (1.0 - f));
    i %= 6;
    switch (i) {
    case 0: return (C3){v, t, p};
    case 1: return (C3){q, v, p};
    case 2: return (C3){p, v, t};
    case 3: return (C3){p, q, v};
    case 4: return (C3){t, p, v};
    default: return (C3){v, p, q};
    }
}

static Frame fx_rainbow(int n, double t, double level)
{
    Frame f = fnew(n);
    int i, den = n > 1 ? n : 1;
    for (i = 0; i < n; i++) {
        double h = fmod((double)i / den + t * 0.15, 1.0);
        C3 c;
        if (h < 0) h += 1.0;
        c = hsv1(h);
        f.p[i] = (C3){c.r * 255 * level, c.g * 255 * level, c.b * 255 * level};
    }
    return f;
}

/* writes bytes (3 per LED); returns length */
static size_t to_bytes(const Frame *f, unsigned char *out)
{
    int i;
    for (i = 0; i < f->n; i++) {
        out[i * 3] = (unsigned char)(int)(clampd(f->p[i].r, 0, 255) + 0.5);
        out[i * 3 + 1] = (unsigned char)(int)(clampd(f->p[i].g, 0, 255) + 0.5);
        out[i * 3 + 2] = (unsigned char)(int)(clampd(f->p[i].b, 0, 255) + 0.5);
    }
    return (size_t)f->n * 3;
}

/* ------------------------------------------------------------ status (Moonraker) */

#define MAXEXT 16
typedef struct { char name[32]; double t, g; } Heater;
typedef struct {
    int connected;
    char klippy[32], print_state[32], active_extruder[32], homed[16];
    double progress, filament_used;
    Heater ext[MAXEXT];
    int next;
    double bed_t, bed_g;
    int has_pos;
    double pos[3], amin[3], amax[3], live_velocity;
    int has_led;
    double led[4];
} Status;

static void status_init(Status *s)
{
    memset(s, 0, sizeof(*s));
    snprintf(s->klippy, sizeof(s->klippy), "unknown");
    snprintf(s->print_state, sizeof(s->print_state), "standby");
    snprintf(s->active_extruder, sizeof(s->active_extruder), "extruder");
    s->amax[0] = s->amax[1] = s->amax[2] = 250.0;
}

/* ------------------------------------------------------------ engine */

typedef struct {
    char state[16];
    int has_p;
    double p;
    int has_motion;
    char motion[12];
    int fixed;          /* static test: carriage held at a fraction of the travel */
    double frac[2];     /* X / Y position as fraction of max travel (0, 0.5, 1) */
    int x2_inverted;    /* static test: X2 mirrored instead of following X1 */
    double start, until;
    int keep;           /* from the touchscreen: until a print starts */
    char name[64], item[64];
} Override;

typedef struct {
    char kind[8];
    int has_kind;
    double p, norm;
    int test, has_motion;
    char motion[12];
} Info;

typedef struct { char name[32]; double v; int used; } HMap;

static struct {
    int detected_leds;
    Status status;
    int ov_on;
    Override ov;
    char state[16];
    char prev_ps[32];
    int has_prev;
    int has_timer;
    char tstate[16];
    double tuntil;
    HMap heat_start[MAXEXT + 2], heat_prev[MAXEXT + 2];
    double cool_peak;
    int cooling;
    int has_pos;
    double pos;
    int has_seg[3];
    double seg_pos[3];
    int dbg_has[3];            /* last target LED of x1 / y / x2 (for the static tests) */
    int dbg_local[3], dbg_count[3], dbg_global[3];
    int has_last;
    double last;
    int has_key;
    char key_state[16], key_kind[8];
    int key_n;
    int has_fade;
    Frame fade_from;
    double fade_t0;
    int has_out;
    Frame out;
    int has_idle_since;
    double idle_since;
    int heat_done;             /* printing: target reached once, temperature analysis off until not printing */
    double heat_done_ext_g, heat_done_bed_g;   /* targets when it was reached (a raised target re-opens it) */
    int heat_idle_ready;       /* outside printing: last heating check said ready (hysteresis) */
    double heat_sig;           /* targets seen when heat_idle_ready was set */
    int kl_ready;              /* Klipper considered ready (after hysteresis) */
    int klipper;               /* link variable: -1 = null (not connected yet since start), 1 = connected, 0 = was connected, now lost */
    double kl_ready_since;     /* ready continuously since (0 = not ready now) */
    double kl_lost_since;      /* not ready continuously since (0 = ready now) */
    double kl_wait_since;      /* when we started waiting for Klipper */
    double kl_ok_until;        /* "Klipper connected" effect visible until */
} E;

static const char *TEST_STATES[] = {"idle", "heating", "heating_bed", "ready", "printing",
                                    "paused", "complete", "cancelled", "cooldown", "error",
                                    "klipper_wait", "klipper_ok"};

static int engine_n(void)
{
    const Json *w = cfg_sec("wled");
    long lc = (long)gn(w, "led_count");
    if (lc > 0) return (int)lc;
    if (E.detected_leds > 0) {
        long v = E.detected_leds - (long)gn(w, "offset");
        return (int)(v > 1 ? v : 1);
    }
    {   /* no WLED answering (e.g. simulator): use the end of the farthest enabled segment */
        const Json *pr = cfg_sec("states.printing"), *sg = jget(pr, "segments");
        static const char *names[] = {"x1", "y", "x2"};
        long end = 0;
        int k;
        if (gb(pr, "segments_enabled") && sg)
            for (k = 0; k < 3; k++) {
                const Json *z = jget(sg, names[k]);
                if (z && gb(z, "enabled")) {
                    long e = (long)gn(z, "start") + (long)gn(z, "count");
                    if (e > end) end = e;
                }
            }
        if (end > 0 && end <= 2000) return (int)end;
    }
    return DEFAULT_LEDS;
}

static int custom_carriage_active(void);

static int poll_interval_ms(void)
{
    const Json *eng = cfg_sec("engine"), *pr = cfg_sec("states.printing");
    const char *effect = gs(pr, "effect");
    int carriage_effect = !strcmp(effect, "carriage") || !strcmp(effect, "carriage_progress");
    int preprint, follows;
    if (E.status.connected && E.status.has_led) return (int)gn(eng, "poll_carriage_ms");
    if (custom_carriage_active()) return (int)gn(eng, "poll_carriage_ms");
    preprint = E.status.connected && !strcmp(E.status.print_state, "printing") && E.status.filament_used < 1.0;
    follows = (!strcmp(E.state, "printing") || !strcmp(E.state, "idle") || preprint) && carriage_effect;
    if (follows) return (int)gn(eng, "poll_carriage_ms");
    if (!strcmp(E.state, "printing")) return (int)gn(eng, "poll_fast_ms");
    return (int)gn(eng, "poll_ms");
}

static HMap *hm_find(HMap *m, const char *name, int create)
{
    int k;
    for (k = 0; k < MAXEXT + 2; k++)
        if (m[k].used && !strcmp(m[k].name, name)) return &m[k];
    if (!create) return NULL;
    for (k = 0; k < MAXEXT + 2; k++)
        if (!m[k].used) {
            m[k].used = 1;
            snprintf(m[k].name, sizeof(m[k].name), "%s", name);
            return &m[k];
        }
    return NULL;
}

static void track_heater(const char *name, double temp, double target)
{
    HMap *p = hm_find(E.heat_prev, name, 0);
    double previous = p ? p->v : 0.0;
    if (target > 0 && previous <= 0) {
        HMap *s = hm_find(E.heat_start, name, 1);
        if (s) s->v = temp < target - 10.0 ? temp : target - 10.0;
    }
    if (target <= 0) {
        HMap *s = hm_find(E.heat_start, name, 0);
        if (s) s->used = 0;
    }
    p = hm_find(E.heat_prev, name, 1);
    if (p) p->v = target;
}

static void engine_update_status(const Status *s)
{
    int k;
    E.status = *s;
    if (s->connected) {
        for (k = 0; k < s->next; k++) track_heater(s->ext[k].name, s->ext[k].t, s->ext[k].g);
        track_heater("heater_bed", s->bed_t, s->bed_g);
    }
}

static double heat_progress(const char *name, double temp, double target)
{
    HMap *s = hm_find(E.heat_start, name, 0);
    double start = s ? s->v : 20.0, den = target - start;
    if (den < 5.0) den = 5.0;
    return clamp01((temp - start) / den);
}

/* returns 0 none, 1 hotend, 2 bed, 3 ready */
/* Heating check: only the mounted tool (active extruder) and, if enabled, the bed.
 * A heater is "heating" while it is below target - tol_c (default 5 C).
 * hold_ready: a heater already considered ready leaves it only 5 C further down (idle hysteresis).
 * Returns 1 hotend heating, 2 bed heating, 3 all at temperature, 0 nothing heating. */
static int engine_heating(const Status *s, double *p, int hold_ready)
{
    const Json *h = cfg_sec("states.heating");
    int bed_on = gb(h, "bed_enabled");
    double tol = gn(h, "tol_c") > 0 ? gn(h, "tol_c") : 5.0, slack = hold_ready ? 5.0 : 0.0;
    int k, act = -1, any_hot = 0;
    for (k = 0; k < s->next; k++) if (!strcmp(s->ext[k].name, s->active_extruder)) act = k;
    for (k = 0; k < s->next; k++) {
        if (act >= 0 && k != act) continue;   /* only the mounted tool drives the LEDs */
        if (s->ext[k].g > 0) {
            any_hot = 1;
            if (s->ext[k].t < s->ext[k].g - tol - slack) {
                *p = heat_progress(s->ext[k].name, s->ext[k].t, s->ext[k].g);
                return 1;
            }
        }
    }
    if (bed_on && s->bed_g > 0) {
        if (s->bed_t < s->bed_g - tol - slack) {
            *p = heat_progress("heater_bed", s->bed_t, s->bed_g);
            return 2;
        }
        *p = 1.0;
        return 3;
    }
    if (any_hot) { *p = 1.0; return 3; }
    return 0;
}

static int state_enabled(const char *name)
{
    char path[64];
    const Json *j;
    snprintf(path, sizeof(path), "states.%s", name);
    j = cfg_sec(path);
    if (j && jget(j, "enabled")) return gb(j, "enabled");
    return 1;
}

static char kl_last[16] = "idle";   /* last state shown, kept during short Klipper drops */
static Info kl_last_info;           /* ...and how it was drawn (progress, heating kind, cooldown level) */
static int kl_grace;

static void decide_inner(double now, char *state, Info *info);
static void decide(double now, char *state, Info *info)
{
    static char logged[16];
    kl_grace = 0;
    decide_inner(now, state, info);
    /* single gate: while the klipper variable is not 1 (null at start, 0 after a loss) nothing but the "waiting for
       Klipper" look may be drawn - no other state, no overlay, no grace copy of an older state */
    if (!E.ov_on && E.klipper != 1) {
        memset(info, 0, sizeof(*info));
        snprintf(state, 16, "%s", state_enabled("klipper_wait") ? "klipper_wait" : "idle");
        kl_grace = 0;
    }
    if (!kl_grace && !E.ov_on) {
        snprintf(kl_last, sizeof(kl_last), "%s", state);
        kl_last_info = *info;
    }
    if (strcmp(logged, state) != 0) {   /* activity log: one line per state change, with why */
        WLA("state %s -> %s (klipper %s, moonraker %s, klippy %s, print %s, filament %.1f%s%s)", logged[0] ? logged : "-", state,
            E.klipper < 0 ? "null" : E.klipper ? "1" : "0", E.status.connected ? "ok" : "down", E.status.klippy, E.status.print_state, E.status.filament_used,
            E.ov_on ? ", test" : "", kl_grace ? ", short Klipper drop ignored" : "");
        snprintf(logged, sizeof(logged), "%s", state);
    }
}

static void decide_inner(double now, char *state, Info *info)
{
    const Json *states = cfg_sec("states");
    const Status *s = &E.status;
    const char *ps;
    int preprint;
    memset(info, 0, sizeof(*info));
    if (E.ov_on && (now >= E.ov.until || (E.ov.keep && s->connected && (!strcmp(s->print_state, "printing") ||
                                                                        !strcmp(s->print_state, "paused"))))) { E.ov_on = 0; WLA("test finished"); }
    if (E.ov_on) {
        double progress = E.ov.has_p ? E.ov.p : fmod(now - E.ov.start, 8.0) / 8.0;
        const char *name = E.ov.state;
        info->test = 1;
        info->p = progress;
        if (!strcmp(name, "heating") || !strcmp(name, "heating_bed")) {
            snprintf(state, 16, "heating");
            snprintf(info->kind, sizeof(info->kind), "%s", !strcmp(name, "heating") ? "hotend" : "bed");
            info->has_kind = 1;
            return;
        }
        if (!strcmp(name, "cooldown")) {
            snprintf(state, 16, "cooldown");
            info->norm = 1.0 - progress;
            return;
        }
        snprintf(state, 16, "%s", name);
        info->has_motion = E.ov.has_motion;
        snprintf(info->motion, sizeof(info->motion), "%s", E.ov.motion);
        return;
    }
    {   /* Klipper link with hysteresis: during boot Moonraker/Klipper may answer "ready" for a moment and then drop
           again (firmware restart, slow polls). Ready must hold 2 s before "connected", and not-ready must hold for a while
           before going back to "waiting" (states.klipper_ok.stable_s / states.klipper_wait.lost_s); in between the previous state is kept, so nothing flashes. */
        int ready = s->connected && (!strcmp(s->klippy, "ready") || !strcmp(s->klippy, "shutdown") ||
                                     !strcmp(s->klippy, "error"));
        if (ready) {
            if (E.kl_lost_since > 0) WLD("klipper ready again after %.1f s", now - E.kl_lost_since);
            E.kl_lost_since = 0;
            if (E.kl_ready_since <= 0) E.kl_ready_since = now;
        } else {
            if (E.kl_ready_since > 0) WLD("klipper not ready after %.1f s ready (moonraker %s, klippy %s)", now - E.kl_ready_since,
                                          s->connected ? "ok" : "down", s->klippy);
            E.kl_ready_since = 0;
            if (E.kl_lost_since <= 0) E.kl_lost_since = now;
        }
        if (E.kl_ready) {
            if (!ready && now - E.kl_lost_since >= gn(cfg_sec("states.klipper_wait"), "lost_s")) {   /* really gone */
                E.kl_ready = 0;
                if (E.klipper != -1) E.klipper = 0;
                WLD("klipper counted as lost (down for %.1f s)", now - E.kl_lost_since);
                E.kl_wait_since = now;
                E.kl_ok_until = 0;
            }
        } else if (ready && now - E.kl_ready_since >= gn(cfg_sec("states.klipper_ok"), "stable_s")) {   /* really back */
            E.kl_ready = 1;
            E.klipper = 1;
            WLD("klipper counted as connected (stable for %.1f s)", now - E.kl_ready_since);
            /* "connected" effect only after a real wait (not a plugin restart with Klipper already up) */
            if (E.kl_wait_since > 0 && now - E.kl_wait_since >= gn(cfg_sec("states.klipper_ok"), "stable_s") + 1.0 && !strcmp(s->klippy, "ready"))
                E.kl_ok_until = now + gn(cfg_sec("states.klipper_ok"), "duration_s");
        }
        if (!E.kl_ready) {
            if (E.kl_wait_since <= 0) E.kl_wait_since = now;
            E.kl_ok_until = 0;
            snprintf(state, 16, "%s", state_enabled("klipper_wait") ? "klipper_wait" : "idle");
            return;
        }
        if (!ready) {   /* short drop while connected: keep what we were showing */
            /* same state AND same drawing data: before, the state was kept but progress / heating level / cooldown
               level fell back to 0 for that moment, so the bar went empty = the short dark flash */
            snprintf(state, 16, "%s", kl_last);
            *info = kl_last_info;
            kl_grace = 1;
            return;
        }
    }
    if (!strcmp(s->klippy, "shutdown") || !strcmp(s->klippy, "error")) { snprintf(state, 16, "error"); return; }
    ps = s->print_state;
    if (now < E.kl_ok_until && state_enabled("klipper_ok") && strcmp(ps, "printing") && strcmp(ps, "paused")) {
        snprintf(state, 16, "klipper_ok");
        info->p = 1.0 - (E.kl_ok_until - now) / (gn(cfg_sec("states.klipper_ok"), "duration_s") > 0 ? gn(cfg_sec("states.klipper_ok"), "duration_s") : 1.0);
        return;
    }
    if (!E.has_prev || strcmp(ps, E.prev_ps) != 0) {
        if (!strcmp(ps, "complete") || !strcmp(ps, "cancelled")) {
            char path[64];
            snprintf(path, sizeof(path), "states.%s", ps);
            E.has_timer = 1;
            snprintf(E.tstate, sizeof(E.tstate), "%s", ps);
            E.tuntil = now + gn(cfg_sec(path), "duration_s");
        } else if (!strcmp(ps, "printing") || !strcmp(ps, "paused")) {
            E.has_timer = 0;
        }
        snprintf(E.prev_ps, sizeof(E.prev_ps), "%s", ps);
        E.has_prev = 1;
    }
    if (!strcmp(ps, "error")) { snprintf(state, 16, "error"); return; }
    if (!strcmp(ps, "paused")) { snprintf(state, 16, "paused"); return; }

    preprint = !strcmp(ps, "printing") && s->filament_used < 1.0;
    if (!strcmp(ps, "printing") && !preprint) {
        snprintf(state, 16, "printing");
        info->p = s->progress;
        info->has_kind = 0;
        return;
    }
    {
        int heat = 0, printing = !strcmp(ps, "printing");
        double hp = 0, sig = s->bed_g, ext_g = 0, tol = gn(jget(states, "heating"), "tol_c");
        int k;
        for (k = 0; k < s->next; k++) if (!strcmp(s->ext[k].name, s->active_extruder)) ext_g = s->ext[k].g;
        sig += ext_g * 1000.0;
        if (!printing && E.heat_done) WLD("heating check back on (print %s)", ps);
        if (!printing) E.heat_done = 0;   /* paused / complete / cancelled / standby: analysis back on */
        /* staged print start (tool at target-100, then full target): a target raised by more than the
           tolerance is a new, wanted heating step, not a flicker */
        if (E.heat_done && (ext_g > E.heat_done_ext_g + tol || s->bed_g > E.heat_done_bed_g + tol)) {
            WLD("target raised (tool %.0f->%.0f, bed %.0f->%.0f): heating check back on", E.heat_done_ext_g, ext_g, E.heat_done_bed_g, s->bed_g);
            E.heat_done = 0;
        }
        if (printing && E.heat_done) { snprintf(state, 16, "ready"); return; }   /* reached once: no more checks */
        if (printing) heat = engine_heating(s, &hp, 0);
        else if (gb(jget(states, "heating"), "idle_heating")) {
            if (sig != E.heat_sig) E.heat_idle_ready = 0;   /* new target: start over */
            heat = engine_heating(s, &hp, E.heat_idle_ready);
            E.heat_idle_ready = heat == 3;
            E.heat_sig = sig;
        }
        if (heat == 1 || heat == 2) {
            snprintf(state, 16, "heating");
            snprintf(info->kind, sizeof(info->kind), "%s", heat == 1 ? "hotend" : "bed");
            info->has_kind = 1;
            info->p = hp;
            return;
        }
        if (heat == 3) {
            if (printing) {
                E.heat_done = 1; E.heat_done_ext_g = ext_g; E.heat_done_bed_g = s->bed_g;
                WLD("temperatures reached (tool %.0f, bed %.0f): heating check off until the print stops", ext_g, s->bed_g);
            }
            snprintf(state, 16, "ready");
            return;
        }
    }
    if (!strcmp(ps, "printing")) {
        snprintf(state, 16, "printing");
        info->p = s->progress;
        return;
    }
    if (E.has_timer && now < E.tuntil && state_enabled(E.tstate)) {
        snprintf(state, 16, "%s", E.tstate);
        info->p = 1.0;
        return;
    }
    {
        double hottest = 0.0, low = gn(jget(states, "cooldown"), "low_temp");
        int k, targets = 0;
        for (k = 0; k < s->next; k++) {
            if (k == 0 || s->ext[k].t > hottest) hottest = s->ext[k].t;
            if (s->ext[k].g > 0) targets = 1;
        }
        /* hysteresis: enter above low_temp, leave only 3 C below it, so a tool hovering at the threshold does not
           flip cooldown <-> idle */
        if (!targets && (hottest > low || (E.cooling && hottest > low - 3.0))) {
            if (!E.cooling) {
                WLD("cooldown on (hottest %.1f C)", hottest);
                E.cooling = 1;
                E.cool_peak = hottest > low + 10.0 ? hottest : low + 10.0;
            }
            if (hottest > E.cool_peak) E.cool_peak = hottest;
            snprintf(state, 16, "cooldown");
            info->norm = clamp01((hottest - low) / (E.cool_peak - low));
            return;
        }
        if (E.cooling) WLD("cooldown off (hottest %.1f C)", hottest);
        E.cooling = 0;
    }
    snprintf(state, 16, "idle");
}

static int homed_xy(const Status *s) { return s->has_pos && strchr(s->homed, 'x') && strchr(s->homed, 'y'); }

/* Calibrated carriage position (0..1) from a physical coordinate in mm: same maths for the real carriage
 * and for the static tests, so max travel and min/max offset adjust are always honoured. */
static double cal_u(const Json *st, int axis, double position)
{
    double limit = gn(st, axis == 0 ? "max_x" : "max_y");
    double raw_u, mn, mx, offset, den;
    if (limit <= 0 && jget(st, axis == 0 ? "max_x" : "max_y") == NULL) limit = 256;
    den = limit > 1e-6 ? limit : 1e-6;
    raw_u = clamp01(position / den);
    mn = gn(st, axis == 0 ? "x_min_offset_adjust" : "y_min_offset_adjust");
    mx = gn(st, axis == 0 ? "x_max_offset_adjust" : "y_max_offset_adjust");
    offset = mn + (mx - mn) * raw_u;
    return clamp01((position + offset) / den);
}

/* simulated physical position (mm) of a static test on one axis */
static double fixed_pos_mm(const Json *st, int axis)
{
    double limit = gn(st, axis == 0 ? "max_x" : "max_y");
    if (limit <= 0 && jget(st, axis == 0 ? "max_x" : "max_y") == NULL) limit = 256;
    return E.ov.frac[axis] * limit;
}

/* st: printing section; axis/invert passed explicitly */
static double carriage_u(double now, const Status *status, const Json *st, const char *axis_s, int invert)
{
    double u;
    if (E.ov_on && !strcmp(E.ov.state, "printing") && E.ov.fixed) {
        int axis = !strcmp(axis_s, "x") ? 0 : 1;
        u = cal_u(st, axis, fixed_pos_mm(st, axis));
    } else if (E.ov_on && !strcmp(E.ov.state, "printing")) {
        const char *motion = E.ov.has_motion ? E.ov.motion : "";
        if (!strcmp(motion, "x") && !strcmp(axis_s, "y")) u = 0.5;
        else if (!strcmp(motion, "y") && !strcmp(axis_s, "x")) u = 0.5;
        else u = 0.5 - 0.5 * cos(2.0 * M_PI * (now - E.ov.start) / 6.0);
    } else if (status->connected) {
        if (homed_xy(status)) {
            int axis = !strcmp(axis_s, "x") ? 0 : 1;
            u = cal_u(st, axis, status->pos[axis]);
        } else u = 0.5;
    } else {
        u = clamp01(status->progress);
    }
    if (invert) u = 1.0 - u;
    return u;
}

static double smooth(double old, int has, double target, double dt)
{
    if (!has || dt <= 0 || dt > 1.0) return target;
    return old + (target - old) * (1.0 - exp(-dt * 10.0));
}

static int seg_geom(const Json *st, const char *name, int n, int *start, int *count)
{
    const Json *segs = jget(st, "segments"), *seg = segs ? jget(segs, name) : NULL;
    long s, c;
    if (!seg || !gb(seg, "enabled")) return 0;
    s = (long)gn(seg, "start");
    if (s < 0) s = 0;
    if (s > n) s = n;
    c = (long)gn(seg, "count");
    if (c > n - s) c = n - s;
    if (c < 0) c = 0;
    if (c <= 0) return 0;
    *start = (int)s;
    *count = (int)c;
    return 1;
}

static void put_range(Frame *f, int start, const Frame *part)
{
    memcpy(f->p + start, part->p, (size_t)part->n * sizeof(C3));
}

static Frame draw_printing(int n, const Info *info, double now, double dt, const char *background, int has_bb,
                           double bb)
{
    const Json *st = cfg_sec("states.printing");
    const Status *s = &E.status;
    C3 base = hexc(gs(st, "base_color")), glow = hexc(gs(st, "glow_color")), carriage_glow;
    double progress = info->p, base_level, glow_level;
    const char *effect = gs(st, "effect");
    if (background) base = hexc(background);
    if (!background && gb(st, "use_tool_colors") && !info->test) {
        const char *name = s->active_extruder;
        const Json *tc = jget(st, "tool_colors");
        int index = 0;
        if (strlen(name) > 8 && strspn(name + 8, "0123456789") == strlen(name + 8)) index = atoi(name + 8);
        if (!strncmp(name, "extruder", 8) && tc && index < (int)tc->len) base = hexc(tc->items[index]->s);
    }
    if (info->test) progress = fmod(now - E.ov.start, 12.0) / 12.0;
    base_level = (has_bb ? bb : gn(st, "base_brightness")) / 100.0;
    glow_level = gn(st, "glow_brightness") / 100.0;
    carriage_glow = eqc(glow, base) ? hexc(jget(st, "secondary_color") ? gs(st, "secondary_color") : "#0000ff") : glow;
    if (!strcmp(effect, "solid")) return fx_solid(n, glow, glow_level);
    if (!strcmp(effect, "progress")) return fx_progress_bar(n, progress, hexc(gs(st, "progress_color")), glow_level);
    if (gb(st, "segments_enabled")) {
        Frame frame;
        double axis_u[2];
        int q;
        static const char *names[3] = {"x1", "y", "x2"};
        static const int axes[3] = {0, 1, 0};
        if (!strcmp(effect, "carriage_progress"))
            frame = fx_progress_bar(n, progress, hexc(gs(st, "progress_color")), base_level);
        else frame = fx_solid(n, base, base_level);
        axis_u[0] = carriage_u(now, s, st, "x", 0);
        axis_u[1] = carriage_u(now, s, st, "y", 0);
        for (q = 0; q < 3; q++) {
            int start, count, reverse = gb(st, axes[q] ? "reverse_y" : "reverse_x");
            double u, target, pos;
            Frame part;
            if (!seg_geom(st, names[q], n, &start, &count)) continue;
            if (q == 2) reverse = !reverse;
            if (q == 2 && E.ov_on && E.ov.fixed && E.ov.x2_inverted) reverse = !reverse; /* static test: X2 mirrored */
            u = reverse ? 1.0 - axis_u[axes[q]] : axis_u[axes[q]];
            target = u * (count - 1 > 0 ? count - 1 : 0);
            pos = smooth(E.seg_pos[q], E.has_seg[q], target, dt);
            E.seg_pos[q] = pos;
            E.has_seg[q] = 1;
            E.dbg_has[q] = 1;
            E.dbg_local[q] = (int)(target + 0.5);
            E.dbg_count[q] = count;
            E.dbg_global[q] = start + E.dbg_local[q];
            if (!strcmp(effect, "carriage_progress"))
                part = fx_carriage_progress(count, pos, progress, hexc(gs(st, "progress_color")), glow, base_level,
                                            glow_level, gn(st, "glow_width"));
            else part = fx_carriage(count, pos, base, carriage_glow, base_level, gn(st, "glow_width"));
            put_range(&frame, start, &part);
            ffree(&part);
        }
        return frame;
    }
    {
        double u = carriage_u(now, s, st, gs(st, "axis"), gb(st, "invert"));
        double rs = gn(st, "range_start"), re = gn(st, "range_end");
        double target = (rs / 100.0 + u * (re - rs) / 100.0) * (n - 1);
        E.pos = smooth(E.pos, E.has_pos, target, dt);
        E.has_pos = 1;
        if (!strcmp(effect, "carriage_progress"))
            return fx_carriage_progress(n, E.pos, progress, hexc(gs(st, "progress_color")), glow, base_level,
                                        glow_level, gn(st, "glow_width"));
        return fx_carriage(n, E.pos, base, carriage_glow, base_level, gn(st, "glow_width"));
    }
}

#include "custom.inc"

static double level_of(const Json *st) { return (jget(st, "brightness") ? gn(st, "brightness") : 100.0) / 100.0; }

static Frame draw_effect(const char *state, const Info *info, double now, double dt, int n)
{
    const Json *states = cfg_sec("states");
    const Json *st;
    {
        Frame cf;
        if (custom_draw(state, info, now, dt, n, &cf)) return cf; /* user / shared layer effect */
    }
    if (!strcmp(state, "heating")) {
        C3 stops[6];
        int cnt = 0, k;
        const Json *lst;
        st = jget(states, "heating");
        lst = jget(st, !strcmp(info->kind, "bed") ? "bed_gradient" : "gradient");
        for (k = 0; lst && k < (int)lst->len && k < 6; k++) stops[cnt++] = hexc(lst->items[k]->s);
        return fx_heating(n, info->p, stops, cnt, level_of(st), !strcmp(gs(st, "mode"), "fill"));
    }
    if (!strcmp(state, "ready")) {
        st = jget(states, "ready");
        if (gb(st, "breathe")) return fx_breathe(n, hexc(gs(st, "color")), level_of(st), now, 2.0);
        return fx_solid(n, hexc(gs(st, "color")), level_of(st));
    }
    if (!strcmp(state, "printing")) return draw_printing(n, info, now, dt, NULL, 0, 0);
    if (!strcmp(state, "paused")) {
        st = jget(states, "paused");
        return fx_breathe(n, hexc(gs(st, "color")), level_of(st), now, gn(st, "period_s"));
    }
    if (!strcmp(state, "complete")) {
        const char *eff;
        st = jget(states, "complete");
        eff = gs(st, "effect");
        if (!strcmp(eff, "rainbow")) return fx_rainbow(n, now, level_of(st));
        if (!strcmp(eff, "pulse")) return fx_breathe(n, hexc(gs(st, "color")), level_of(st), now, 2.0);
        return fx_solid(n, hexc(gs(st, "color")), level_of(st));
    }
    if (!strcmp(state, "cancelled")) {
        st = jget(states, "cancelled");
        return fx_flash(n, hexc(gs(st, "color")), level_of(st), now);
    }
    if (!strcmp(state, "cooldown")) {
        st = jget(states, "cooldown");
        return fx_solid(n, mixc(hexc(gs(st, "to")), hexc(gs(st, "from")), info->norm), level_of(st));
    }
    if (!strcmp(state, "error")) {
        st = jget(states, "error");
        return fx_breathe(n, hexc(gs(st, "color")), level_of(st), now, 1.5);
    }
    if (!strcmp(state, "klipper_wait")) {
        const char *eff;
        st = jget(states, "klipper_wait");
        eff = gs(st, "effect");
        if (!strcmp(eff, "rainbow")) return fx_rainbow(n, now, level_of(st));
        if (!strcmp(eff, "solid")) return fx_solid(n, hexc(gs(st, "color")), level_of(st));
        return fx_breathe(n, hexc(gs(st, "color")), level_of(st), now, gn(st, "period_s"));
    }
    if (!strcmp(state, "klipper_ok")) {
        const char *eff;
        st = jget(states, "klipper_ok");
        eff = gs(st, "effect");
        if (!strcmp(eff, "rainbow")) return fx_rainbow(n, now, level_of(st));
        if (!strcmp(eff, "pulse")) return fx_breathe(n, hexc(gs(st, "color")), level_of(st), now, 1.0);
        if (!strcmp(eff, "flash")) return fx_flash(n, hexc(gs(st, "color")), level_of(st), now);
        return fx_solid(n, hexc(gs(st, "color")), level_of(st));
    }
    st = jget(states, "idle");
    if (!strcmp(gs(jget(states, "printing"), "effect"), "carriage") && E.status.connected && homed_xy(&E.status))
        return draw_printing(n, &(Info){.p = 0.0}, now, dt, gs(st, "color"), 1, gn(st, "brightness"));
    return fx_solid(n, hexc(gs(st, "color")), level_of(st));
}

static Frame draw(const char *state, const Info *info, double now, double dt, int n)
{
    char path[64];
    const Json *st;
    snprintf(path, sizeof(path), "states.%s", state);
    st = cfg_sec(path);
    if (st && jget(st, "fallback_off") && !gb(st, "enabled") && !info->test) {
        if (gb(st, "fallback_off")) return fx_solid(n, (C3){0, 0, 0}, 1.0);
        return fx_solid(n, hexc(gs(st, "fallback_color")), gn(st, "fallback_brightness") / 100.0);
    }
    return draw_effect(state, info, now, dt, n);
}

static void apply_overlay(Frame *frame, double now, int n, double dt)
{
    const Json *st = cfg_sec("states.printing");
    const Status *status = &E.status;
    const char *effect = gs(st, "effect");
    C3 base, glow, cg;
    double width = gn(st, "glow_width"), sigma = width / 2.5 > 0.5 ? width / 2.5 : 0.5;
    if ((strcmp(effect, "carriage") && strcmp(effect, "carriage_progress")) || !status->connected ||
        !homed_xy(status))
        return;
    base = hexc(gs(st, "base_color"));
    glow = hexc(gs(st, "glow_color"));
    cg = eqc(glow, base) ? hexc(jget(st, "secondary_color") ? gs(st, "secondary_color") : "#0000ff") : glow;

#define APPLY_RANGE(START, COUNT, POS)                                                                                 \
    do {                                                                                                               \
        int i_;                                                                                                        \
        for (i_ = 0; i_ < (COUNT); i_++) {                                                                             \
            double d_ = (i_ - (POS)) / sigma;                                                                          \
            frame->p[(START) + i_] = mixc(frame->p[(START) + i_], cg, exp(-0.5 * (d_ * d_)));                          \
        }                                                                                                              \
    } while (0)

    if (gb(st, "segments_enabled")) {
        double axis_u[2];
        int q;
        static const char *names[3] = {"x1", "y", "x2"};
        static const int axes[3] = {0, 1, 0};
        axis_u[0] = carriage_u(now, status, st, "x", 0);
        axis_u[1] = carriage_u(now, status, st, "y", 0);
        for (q = 0; q < 3; q++) {
            int start, count, reverse = gb(st, axes[q] ? "reverse_y" : "reverse_x");
            double u, target, pos;
            if (!seg_geom(st, names[q], n, &start, &count)) continue;
            if (q == 2) reverse = !reverse;
            u = reverse ? 1.0 - axis_u[axes[q]] : axis_u[axes[q]];
            target = u * (count - 1 > 0 ? count - 1 : 0);
            pos = smooth(E.seg_pos[q], E.has_seg[q], target, dt);
            E.seg_pos[q] = pos;
            E.has_seg[q] = 1;
            APPLY_RANGE(start, count, pos);
        }
    } else {
        double u = carriage_u(now, status, st, gs(st, "axis"), gb(st, "invert"));
        double rs = gn(st, "range_start"), re = gn(st, "range_end");
        double target = (rs / 100.0 + u * (re - rs) / 100.0) * (n - 1);
        E.pos = smooth(E.pos, E.has_pos, target, dt);
        E.has_pos = 1;
        APPLY_RANGE(0, n, E.pos);
    }
#undef APPLY_RANGE
}

static int engine_power(const char *state, double now)
{
    double minutes = gn(cfg_sec("wled"), "idle_power_off_min");
    if (strcmp(state, "idle") != 0) { E.has_idle_since = 0; return 1; }
    if (!E.has_idle_since) { E.has_idle_since = 1; E.idle_since = now; }
    return !(minutes > 0 && now - E.idle_since >= minutes * 60.0);
}

/* caller holds G. Fills state (16 bytes); returns power. E.out holds the frame. */
static int engine_render(char *state_out)
{
    double now = mono(), dt;
    int n = engine_n();
    char state[16];
    Info info;
    Frame frame;
    dt = E.has_last ? now - E.last : 0.0;
    E.last = now;
    E.has_last = 1;
    decide(now, state, &info);
    frame = draw(state, &info, now, dt, n);
    if (!custom_for(state) &&
        (!strcmp(state, "idle") ||
         ((!strcmp(state, "heating") || !strcmp(state, "ready")) && !strcmp(E.status.print_state, "printing") &&
          E.status.filament_used < 1.0)))
        apply_overlay(&frame, now, n, dt);
    {
        const char *kind = info.has_kind ? info.kind : "";
        int changed = !E.has_key || strcmp(E.key_state, state) != 0 || strcmp(E.key_kind, kind) != 0 || E.key_n != n;
        if (changed) {
            if (E.has_out && E.out.n == n) {
                if (E.has_fade) ffree(&E.fade_from);
                E.fade_from = fdup(&E.out);
                E.has_fade = 1;
                E.fade_t0 = now;
            }
            snprintf(E.key_state, sizeof(E.key_state), "%s", state);
            snprintf(E.key_kind, sizeof(E.key_kind), "%s", kind);
            E.key_n = n;
            E.has_key = 1;
        }
    }
    if (E.has_fade) {
        double t = (now - E.fade_t0) / FADE_S;
        if (t >= 1.0) {
            ffree(&E.fade_from);
            E.has_fade = 0;
        } else if (E.fade_from.n == frame.n) {
            int i;
            for (i = 0; i < frame.n; i++) frame.p[i] = mixc(E.fade_from.p[i], frame.p[i], t);
        }
    }
    if (E.has_out) ffree(&E.out);
    E.out = frame;
    E.has_out = 1;
    snprintf(E.state, sizeof(E.state), "%s", state);
    snprintf(state_out, 16, "%s", state);
    return engine_power(state, now);
}

/* ------------------------------------------------------------ name resolution */

typedef struct {
    pthread_mutex_t mu;
    double ttl;
    char host[260], addr[64];
    int v6;
    double stamp;
    int sticky;        /* keep the IP until resolver_forget() (name resolved once, then IP only) */
    double fail_at;    /* last failed lookup, to avoid hammering Avahi */
} Resolver;

static void resolver_init(Resolver *r, double ttl)
{
    memset(r, 0, sizeof(*r));
    pthread_mutex_init(&r->mu, NULL);
    r->ttl = ttl;
    r->stamp = -1e9;
    r->fail_at = -1e9;
}

/* drop the cached IP: next use resolves the name again (e.g. WLED got a new DHCP address) */
static void resolver_forget(Resolver *r)
{
    pthread_mutex_lock(&r->mu);
    r->addr[0] = '\0';
    pthread_mutex_unlock(&r->mu);
}

/* 0 ok (out/v6 filled), -1 unresolved */
static int resolver_get(Resolver *r, const char *host, char *out, size_t osz, int *v6)
{
    double now = mono();
    int rc;
    pthread_mutex_lock(&r->mu);
    if (strcmp(host, r->host) != 0) {
        snprintf(r->host, sizeof(r->host), "%s", host);
        r->addr[0] = '\0';
        r->stamp = -1e9;
    }
    if ((!r->addr[0] || (!r->sticky && now - r->stamp >= r->ttl)) && !(!r->addr[0] && now - r->fail_at < 5.0)) {
        char ip[64];
        int v = 0;
        int ok = resolve_host_ip(host, ip, sizeof(ip), &v) == 0;
        if (ok) {
            snprintf(r->addr, sizeof(r->addr), "%s", ip);
            r->v6 = v;
            r->stamp = now;
        } else r->fail_at = now;
    }
    rc = r->addr[0] ? 0 : -1;
    if (rc == 0) {
        snprintf(out, osz, "%s", r->addr);
        if (v6) *v6 = r->v6;
    }
    pthread_mutex_unlock(&r->mu);
    return rc;
}

static int is_lan(const char *ip, int v6)
{
    if (!v6) {
        unsigned a, b, c, d;
        if (sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return 0;
        if (a == 10 || a == 127 || a == 0) return 1;
        if (a == 172 && b >= 16 && b <= 31) return 1;
        if (a == 192 && b == 168) return 1;
        if (a == 169 && b == 254) return 1;
        if (a == 198 && (b == 18 || b == 19)) return 1;
        if (a >= 240) return 1;
        if (a == 192 && b == 0 && (c == 0 || c == 2)) return 1;
        if (a == 198 && b == 51 && c == 100) return 1;
        if (a == 203 && b == 0 && c == 113) return 1;
        return 0;
    } else {
        struct in6_addr a6;
        if (inet_pton(AF_INET6, ip, &a6) != 1) return 0;
        if ((a6.s6_addr[0] & 0xfe) == 0xfc) return 1;
        if (a6.s6_addr[0] == 0xfe && (a6.s6_addr[1] & 0xc0) == 0x80) return 1;
        if (IN6_IS_ADDR_LOOPBACK(&a6) || IN6_IS_ADDR_UNSPECIFIED(&a6)) return 1;
        return 0;
    }
}

static void url_quote(SB *b, const char *s, int plus)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '_' || c == '.' || c == '-' || c == '~') sb_addn(b, (const char *)&c, 1);
        else if (c == ' ' && plus) sb_add(b, "+");
        else sb_addf(b, "%%%02X", c);
    }
}

/* ------------------------------------------------------------ Moonraker */

typedef struct {
    Resolver res;
    char url[300];
    char **objects;
    size_t nobj;
    int have_objects;
} Moon;

static Moon MOON;

static void moon_forget(void)
{
    size_t k;
    for (k = 0; k < MOON.nobj; k++) free(MOON.objects[k]);
    free(MOON.objects);
    MOON.objects = NULL;
    MOON.nobj = 0;
    MOON.have_objects = 0;
}

static const char *moon_mode = "soc";   /* where Moonraker is read from: "manual", "tunneled" or "soc" (status badge) */

static void moon_base_url(char *out, size_t sz)
{
    char forced[300];
    struct stat st;
    out[0] = '\0';
    pthread_mutex_lock(&G);
    snprintf(forced, sizeof(forced), "%s", gs(CFG, "moonraker_url"));
    pthread_mutex_unlock(&G);
    if (forced[0]) { moon_mode = "manual"; snprintf(out, sz, "%s", forced); return; }
    moon_mode = "soc";
    if (stat(TUNNEL_MARKER, &st) == 0 && S_ISREG(st.st_mode) && access(TUNNEL_MARKER, X_OK) == 0) {
        char host[260] = "", ip[64];
        int v6 = 0;
        size_t n;
        char *txt = read_file(API_CONFIG, &n, 1024 * 1024);
        if (txt) {
            char err[80];
            Json *j = json_parse(txt, n, err, sizeof(err));
            if (j && j->t == J_OBJ) {
                const Json *h = jget(j, "remote_host");
                if (h) py_str(h, host, sizeof(host));
                str_trim(host);
            }
            json_free(j);
            free(txt);
        }
        moon_mode = "tunneled";
        if (oc_peer_linked(ip, sizeof(ip)) == 0) { snprintf(out, sz, "http://%s:7125", ip); return; }
        if (!host[0] || resolver_get(&MOON.res, host, ip, sizeof(ip), &v6) != 0) return;
        snprintf(out, sz, v6 ? "http://[%s]:7125" : "http://%s:7125", ip);
        return;
    }
    snprintf(out, sz, "http://127.0.0.1:7125");
}

static Json *moon_get(const char *base, const char *path)
{
    SB u;
    HttpResp r;
    Json *j = NULL;
    char err[80];
    sb_init(&u);
    sb_addf(&u, "%s%s", base, path);
    if (http_request("GET", u.p, NULL, NULL, 0, 3, 4 * 1024 * 1024, &r) == 0 && r.status >= 200 && r.status < 300 &&
        r.body)
        j = json_parse(r.body, r.len, err, sizeof(err));
    http_resp_free(&r);
    sb_free(&u);
    return j;
}

static int is_extruder(const char *n)
{
    if (strncmp(n, "extruder", 8) != 0) return 0;
    return strspn(n + 8, "0123456789") == strlen(n + 8);
}

static double numd(const Json *j, double def)
{
    double d;
    if (j && j->t == J_BOOL) return j->b;
    return jnum(j, &d) ? d : def;
}

static int triple(const Json *a, double *out)
{
    int k;
    if (!a || a->t != J_ARR || a->len < 1) return 0;
    for (k = 0; k < 3; k++) {
        double d = 0;
        if (k < (int)a->len) {
            if (!jnum(a->items[k], &d)) return 0;
        }
        out[k] = d;
    }
    return 1;
}

static void pair(const Json *sec, double *t, double *g)
{
    double a = 0, b = 0;
    const Json *x = sec && sec->t == J_OBJ ? jget(sec, "temperature") : NULL, *y = sec && sec->t == J_OBJ ? jget(sec, "target") : NULL;
    if ((x && !jnum(x, &a)) || (y && !jnum(y, &b))) a = b = 0;
    *t = a;
    *g = b;
}

static void moon_parse(const Json *st, Status *out)
{
    size_t k;
    const Json *wh = jget(st, "webhooks"), *ps = jget(st, "print_stats"), *vs = jget(st, "virtual_sdcard"),
               *th = jget(st, "toolhead"), *mr = jget(st, "motion_report"), *led = jget(st, "led chamber_led");
    const Json *live, *tpos;
    status_init(out);
    out->connected = 1;
    snprintf(out->klippy, sizeof(out->klippy), "ready");
    if (wh && jget(wh, "state")) py_str(jget(wh, "state"), out->klippy, sizeof(out->klippy));
    snprintf(out->print_state, sizeof(out->print_state), "standby");
    if (ps && jget(ps, "state")) py_str(jget(ps, "state"), out->print_state, sizeof(out->print_state));
    out->filament_used = ps ? numd(jget(ps, "filament_used"), 0.0) : 0.0;
    out->progress = vs ? numd(jget(vs, "progress"), 0.0) : 0.0;
    if (th) {
        if (jget(th, "homed_axes")) py_str(jget(th, "homed_axes"), out->homed, sizeof(out->homed));
        if (jget(th, "extruder")) py_str(jget(th, "extruder"), out->active_extruder, sizeof(out->active_extruder));
        triple(jget(th, "axis_minimum"), out->amin);
        triple(jget(th, "axis_maximum"), out->amax);
    }
    live = mr ? jget(mr, "live_position") : NULL;
    tpos = th ? jget(th, "position") : NULL;
    if (jtruthy(live) ? triple(live, out->pos) : (jtruthy(tpos) && triple(tpos, out->pos))) out->has_pos = 1;
    out->live_velocity = mr ? fabs(numd(jget(mr, "live_velocity"), 0.0)) : 0.0;
    if (led) {
        const Json *cd = jget(led, "color_data");
        if (cd && cd->t == J_ARR && cd->len > 0 && cd->items[0]->t == J_ARR && cd->items[0]->len >= 4) {
            double v[4];
            int q, ok = 1;
            for (q = 0; q < 4; q++)
                if (!jnum(cd->items[0]->items[q], &v[q])) ok = 0;
            if (ok) {
                out->has_led = 1;
                memcpy(out->led, v, sizeof(v));
            }
        }
    }
    for (k = 0; k < st->len; k++) {
        if (is_extruder(st->keys[k]) && out->next < MAXEXT) {
            Heater *h = &out->ext[out->next++];
            snprintf(h->name, sizeof(h->name), "%s", st->keys[k]);
            pair(st->items[k], &h->t, &h->g);
        }
    }
    if (jget(st, "heater_bed")) pair(jget(st, "heater_bed"), &out->bed_t, &out->bed_g);
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void moon_fetch(Status *out)
{
    char base[300];
    Json *j = NULL, *data = NULL;
    status_init(out);
    moon_base_url(base, sizeof(base));
    if (strcmp(base, MOON.url) != 0) {
        pthread_mutex_lock(&G);
        snprintf(MOON.url, sizeof(MOON.url), "%s", base);
        pthread_mutex_unlock(&G);
        moon_forget();
    }
    if (!base[0]) return;
    if (!MOON.have_objects) {
        const Json *l;
        size_t k;
        j = moon_get(base, "/printer/objects/list");
        l = j ? jpath(j, "result.objects") : NULL;
        if (!l || l->t != J_ARR) goto fail;
        for (k = 0; k < l->len; k++) {
            if (l->items[k]->t != J_STR) continue;
            MOON.objects = realloc(MOON.objects, (MOON.nobj + 1) * sizeof(char *));
            MOON.objects[MOON.nobj++] = xstrdup(l->items[k]->s);
        }
        MOON.have_objects = 1;
        json_free(j);
        j = NULL;
    }
    {
        char **w = malloc((MOON.nobj + 1) * sizeof(char *));
        size_t k, nw = 0;
        SB q;
        const Json *st;
        for (k = 0; k < MOON.nobj; k++) {
            const char *o = MOON.objects[k];
            if (!strcmp(o, "webhooks") || !strcmp(o, "print_stats") || !strcmp(o, "toolhead") ||
                !strcmp(o, "motion_report") || !strcmp(o, "virtual_sdcard") || !strcmp(o, "heater_bed") ||
                !strcmp(o, "led chamber_led") || is_extruder(o))
                w[nw++] = MOON.objects[k];
        }
        qsort(w, nw, sizeof(char *), cmp_str);
        sb_init(&q);
        sb_add(&q, "/printer/objects/query?");
        for (k = 0; k < nw; k++) {
            if (k) sb_add(&q, "&");
            url_quote(&q, w[k], 0);
        }
        free(w);
        data = moon_get(base, q.p);
        sb_free(&q);
        st = data ? jpath(data, "result.status") : NULL;
        if (!st || st->t != J_OBJ) goto fail;
        moon_parse(st, out);
        json_free(data);
        return;
    }
fail:
    json_free(j);
    json_free(data);
    moon_forget();
    status_init(out);
}

static int moon_run_script(const char *script)
{
    char base[300];
    SB u, body;
    HttpResp r;
    int ok;
    moon_base_url(base, sizeof(base));
    if (!base[0]) return 0;
    sb_init(&u);
    sb_init(&body);
    sb_addf(&u, "%s/printer/gcode/script", base);
    sb_add(&body, "script=");
    url_quote(&body, script, 1);
    ok = http_request("POST", u.p, "Content-Type: application/x-www-form-urlencoded\r\n", body.p, body.n, 3, 65536,
                      &r) == 0 && r.status >= 200 && r.status < 300;
    http_resp_free(&r);
    sb_free(&u);
    sb_free(&body);
    return ok;
}

/* ------------------------------------------------------------ WLED link */

typedef struct {
    Resolver res;
    int sock;
    char ip[64];
    int v6;
    int has_ip;
} Link;

static Link LINK;

static void link_init(Link *l)
{
    resolver_init(&l->res, 60.0);
    l->res.sticky = 1;
    l->sock = socket(AF_INET, SOCK_DGRAM, 0);
    l->has_ip = 0;
    l->ip[0] = '\0';
}

/* resolve host, remember address; 0 ok */
static int link_ip(Link *l, const char *host, char *ip, size_t isz, int *v6)
{
    char tmp[64];
    int v = 0;
    if (!host || !*host || resolver_get(&l->res, host, tmp, sizeof(tmp), &v) != 0) {
        pthread_mutex_lock(&G);
        l->has_ip = 0;
        l->ip[0] = '\0';
        pthread_mutex_unlock(&G);
        return -1;
    }
    pthread_mutex_lock(&G);
    snprintf(l->ip, sizeof(l->ip), "%s", tmp);
    l->v6 = v;
    l->has_ip = 1;
    pthread_mutex_unlock(&G);
    if (ip) snprintf(ip, isz, "%s", tmp);
    if (v6) *v6 = v;
    return 0;
}

static void link_url(const char *ip, int v6, const char *path, SB *u)
{
    sb_addf(u, v6 ? "http://[%s]%s" : "http://%s%s", ip, path);
}

static Json *link_fetch_path(Link *l, const char *host, const char *path, int timeout, char *err, size_t esz);
static Json *link_fetch_info(Link *l, const char *host, int timeout, char *err, size_t esz)
{
    return link_fetch_path(l, host, "/json/info", timeout, err, esz);
}

static Json *link_fetch_path(Link *l, const char *host, const char *path, int timeout, char *err, size_t esz)
{
    char ip[64];
    int v6;
    SB u;
    HttpResp r;
    Json *j = NULL;
    if (link_ip(l, host, ip, sizeof(ip), &v6) != 0) {
        snprintf(err, esz, "cannot resolve %s", host);
        return NULL;
    }
    sb_init(&u);
    link_url(ip, v6, path, &u);
    if (http_request("GET", u.p, NULL, NULL, 0, timeout, 1024 * 1024, &r) != 0) {
        snprintf(err, esz, "%s", r.err);
    } else if (r.status < 200 || r.status >= 300) {
        snprintf(err, esz, "HTTP Error %d", r.status);
    } else {
        char e2[100];
        j = json_parse(r.body ? r.body : "", r.len, e2, sizeof(e2));
        if (!j || j->t != J_OBJ) {
            snprintf(err, esz, "invalid response");
            json_free(j);
            j = NULL;
        }
    }
    http_resp_free(&r);
    sb_free(&u);
    return j;
}

static int link_post_path(Link *l, const char *host, const char *path, const char *json_body, char *err, size_t esz);

static int link_post_state(Link *l, const char *host, const char *json_body, char *err, size_t esz)
{
    return link_post_path(l, host, "/json/state", json_body, err, esz);
}

static int link_post_path(Link *l, const char *host, const char *path, const char *json_body, char *err, size_t esz)
{
    char ip[64];
    int v6, ok;
    SB u;
    HttpResp r;
    if (link_ip(l, host, ip, sizeof(ip), &v6) != 0) {
        snprintf(err, esz, "cannot resolve %s", host);
        return -1;
    }
    sb_init(&u);
    link_url(ip, v6, path, &u);
    ok = http_request("POST", u.p, "Content-Type: application/json\r\n", json_body, strlen(json_body), 3, 65536, &r);
    if (ok != 0) snprintf(err, esz, "%s", r.err);
    else if (r.status < 200 || r.status >= 300) { snprintf(err, esz, "HTTP Error %d", r.status); ok = -1; }
    http_resp_free(&r);
    sb_free(&u);
    return ok == 0 ? 0 : -1;
}

#define MAX_PER_PACKET 489

static int link_send(Link *l, const char *host, int port, const Frame *f, int offset)
{
    char ip[64];
    int v6, total = f->n, start;
    struct sockaddr_in sa;
    unsigned char *data, pkt[4 + MAX_PER_PACKET * 3];
    if (link_ip(l, host, ip, sizeof(ip), &v6) != 0 || v6) return 0;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) return 0;
    data = malloc((size_t)total * 3 + 1);
    to_bytes(f, data);
    for (start = 0; start < total; start += MAX_PER_PACKET) {
        int count = total - start < MAX_PER_PACKET ? total - start : MAX_PER_PACKET, index = offset + start;
        pkt[0] = 4;
        pkt[1] = 255;
        pkt[2] = (unsigned char)((index >> 8) & 255);
        pkt[3] = (unsigned char)(index & 255);
        memcpy(pkt + 4, data + (size_t)start * 3, (size_t)count * 3);
        if (sendto(l->sock, pkt, (size_t)(4 + count * 3), MSG_NOSIGNAL, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
            free(data);
            return 0;
        }
    }
    free(data);
    return 1;
}

/* ------------------------------------------------------------ daemon state */

static int wled_seen;   /* WLED answered at least once: before that it is still booting and shows its own boot preset */
static int manual_off, info_ok, desired_power = 1, applied_power = -1, applied_master = -1;
static Json *winfo;
static double last_info, last_send;
static double wl_prev_until;   /* WLED effect preview: plugin streaming paused until then */
static char *wl_prev_hex;      /* colours read back from WLED /json/live during the preview */
static unsigned char *last_payload;
static size_t last_len;
static Status moon_status;
static pthread_cond_t wake_cv;
static int wake_flag;

static int cl_active;
static int cl_has_saved;
static double cl_saved[4];
static int cl_has_prev;
static double cl_prev[3];
static double cl_last_motion;

static void wake_up(void)
{
    pthread_mutex_lock(&G);
    wake_flag = 1;
    pthread_cond_signal(&wake_cv);
    pthread_mutex_unlock(&G);
}

static void wake_wait(double secs)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += (time_t)secs;
    ts.tv_nsec += (long)((secs - (double)(time_t)secs) * 1e9);
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&G);
    /* recursive mutex held once here: cond_wait releases it */
    if (!wake_flag) pthread_cond_timedwait(&wake_cv, &G, &ts);
    wake_flag = 0;
    pthread_mutex_unlock(&G);
}

static void engine_set_detected(int n)
{
    E.detected_leds = n;
}

static void log_level_apply(void)
{
    static const char *names[] = {"off", "activity", "debug", "verbose"};
    const char *v = gs(CFG, "log_level");
    int k, lv = 0, old = LOGLV;
    for (k = 0; k < 4; k++) if (!strcmp(v, names[k])) lv = k;
    if (lv == old) return;
    LOGLV = lv > old ? lv : old;   /* log the change itself at the higher of the two levels */
    wlog("activity log: %s -> %s", names[old], names[lv]);
    LOGLV = lv;
}

static void daemon_set_config(const Json *raw)
{
    Json *nw = sanitize(raw, DEFAULTS, ""), *old;
    char oldhost[300];
    pthread_mutex_lock(&G);
    snprintf(oldhost, sizeof(oldhost), "%s", gs(jget(CFG, "wled"), "host"));
    if (save_config(nw) != 0) wlog("cannot save config");
    old = CFG;
    CFG = nw;
    json_free(old);
    log_level_apply();
    WLA("settings saved");
    if (strcmp(gs(jget(CFG, "wled"), "host"), oldhost) != 0) {
        json_free(winfo);
        winfo = NULL;
        info_ok = 0;
        last_info = 0.0;
        engine_set_detected(0);
    }
    /* no forced re-post of on/brightness here: every save made WLED flash (master changes are caught anyway) */
    custom_reload();
    pthread_mutex_unlock(&G);
    wake_up();
}

static void daemon_set_power(int on)
{
    char buf[40];
    pthread_mutex_lock(&G);
    manual_off = !on;
    snprintf(buf, sizeof(buf), "{\"off\": %s}", manual_off ? "true" : "false");
    mkdir_p(DATA, 0755);
    if (write_file_atomic(STATE_PATH, buf, strlen(buf), 0644) != 0) wlog("cannot save power state");
    pthread_mutex_unlock(&G);
    wake_up();
}

static void daemon_set_brightness(double percent)
{
    Json *nw, *w;
    percent = percent < 1.0 ? 1.0 : percent > 100.0 ? 100.0 : percent;
    pthread_mutex_lock(&G);
    nw = json_dup(CFG);
    w = jget(nw, "wled");
    {
        long long v = (long long)rint(percent * 255 / 100);
        jset(w, "master_brightness", jint(v < 1 ? 1 : v));
    }
    pthread_mutex_unlock(&G);
    daemon_set_config(nw);
    json_free(nw);
}

/* ----- chamber LED */

static void cl_save(void)
{
    if (!cl_has_saved) {
        unlink(CL_PATH);
        return;
    }
    {
        Json *j = jobj(), *a = jarr();
        char *s;
        int k;
        jset(j, "active", jbool(1));
        for (k = 0; k < 4; k++) jpush(a, jdbl(cl_saved[k]));
        jset(j, "color", a);
        s = json_dump(j, -1, 1, NULL);
        mkdir_p(DATA, 0755);
        write_file_atomic(CL_PATH, s, strlen(s), 0644);
        free(s);
        json_free(j);
    }
}

static void cl_load(void)
{
    size_t n;
    char *t = read_file(CL_PATH, &n, 65536);
    if (t) {
        char err[80];
        Json *j = json_parse(t, n, err, sizeof(err));
        const Json *c = j ? jget(j, "color") : NULL;
        if (j && j->t == J_OBJ && jtruthy(jget(j, "active")) && c && c->t == J_ARR && c->len == 4) {
            int k, ok = 1;
            double v[4];
            for (k = 0; k < 4; k++)
                if (!jnum(c->items[k], &v[k])) ok = 0;
            if (ok) {
                memcpy(cl_saved, v, sizeof(v));
                cl_has_saved = 1;
                cl_active = 1;
                wlog("restored saved chamber_led state");
            }
        }
        json_free(j);
        free(t);
    }
}

static void update_chamber_led(const Status *st, double now)
{
    int moving, active;
    if (!st->connected) return;
    moving = st->live_velocity > 0.1;
    if (st->has_pos) {
        if (cl_has_prev) {
            int k;
            for (k = 0; k < 3; k++)
                if (fabs(st->pos[k] - cl_prev[k]) > 0.05) moving = 1;
        }
        memcpy(cl_prev, st->pos, sizeof(cl_prev));
        cl_has_prev = 1;
    }
    if (moving) cl_last_motion = now;
    active = !strcmp(st->print_state, "printing") || !strcmp(st->print_state, "paused") ||
             now - cl_last_motion < 1.5;
    if (active && !cl_active) {
        if (!st->has_led) return;
        memcpy(cl_saved, st->led, sizeof(cl_saved));
        cl_has_saved = 1;
        cl_active = 1;
        cl_save();
        if (moon_run_script("SET_LED LED=chamber_led RED=0 GREEN=0 BLUE=0 WHITE=0")) {
            wlog("chamber_led switched off");
        } else {
            cl_active = 0;
            cl_has_saved = 0;
            cl_save();
        }
    } else if (active && cl_active && st->has_led &&
               (st->led[0] > 0.001 || st->led[1] > 0.001 || st->led[2] > 0.001 || st->led[3] > 0.001)) {
        if (moon_run_script("SET_LED LED=chamber_led RED=0 GREEN=0 BLUE=0 WHITE=0"))
            wlog("chamber_led switched off after daemon restart");
    } else if (!active && cl_active && cl_has_saved) {
        char sc[200];
        snprintf(sc, sizeof(sc), "SET_LED LED=chamber_led RED=%.5f GREEN=%.5f BLUE=%.5f WHITE=%.5f", cl_saved[0],
                 cl_saved[1], cl_saved[2], cl_saved[3]);
        if (moon_run_script(sc)) {
            cl_active = 0;
            cl_has_saved = 0;
            cl_save();
            wlog("chamber_led restored");
        }
    }
}

/* ----- worker threads */

static void poll_log(const Status *a, const Status *b)
{
    double ea = 0, eb = 0, ta = 0, tb = 0;
    int k;
    for (k = 0; k < a->next; k++) if (!strcmp(a->ext[k].name, a->active_extruder)) { ea = a->ext[k].g; ta = a->ext[k].t; }
    for (k = 0; k < b->next; k++) if (!strcmp(b->ext[k].name, b->active_extruder)) { eb = b->ext[k].g; tb = b->ext[k].t; }
    if (a->connected != b->connected) wlog("moonraker %s", b->connected ? "answering" : "not answering");
    if (strcmp(a->klippy, b->klippy)) wlog("klippy %s -> %s", a->klippy, b->klippy);
    if (strcmp(a->print_state, b->print_state)) wlog("print %s -> %s", a->print_state, b->print_state);
    if (strcmp(a->active_extruder, b->active_extruder)) wlog("active tool %s -> %s", a->active_extruder, b->active_extruder);
    if (ea != eb || a->bed_g != b->bed_g) wlog("targets: tool %.0f, bed %.0f", eb, b->bed_g);
    WLV("poll: moonraker %s, klippy %s, print %s, %s %.1f/%.0f, bed %.1f/%.0f, filament %.1f, progress %.3f",
        b->connected ? "ok" : "down", b->klippy, b->print_state, b->active_extruder, tb, eb, b->bed_t, b->bed_g,
        b->filament_used, b->progress);
    (void)ta;
}

static Status last_good;
static double last_good_at;

static void *poll_loop(void *arg)
{
    double last_trim = 0;
    (void)arg;
    while (!stopping) {
        Status st;
        int ms;
        Status show;
        double now;
        moon_fetch(&st);
        now = mono();
        pthread_mutex_lock(&G);
        if (LOGLV >= 2) poll_log(&moon_status, &st);
        moon_status = st;
        /* a single failed poll used to hand the engine an empty status (progress 0, temperatures 0, no position):
           the state was kept by the Klipper hysteresis, but for one frame the bar/heating drew empty = a dark flash.
           For as long as the hysteresis keeps the state, keep drawing from the last good data. */
        show = st;
        if (st.connected) { last_good = st; last_good_at = now; }
        else if (last_good_at > 0 && now - last_good_at <= gn(cfg_sec("states.klipper_wait"), "lost_s") + 1.0) {
            show = last_good;
            show.connected = 0;   /* still counts as "not answering" for the hysteresis */
            WLD("poll failed: drawing from data %.1f s old", now - last_good_at);
        }
        pthread_mutex_unlock(&G);
        update_chamber_led(&st, now);
        pthread_mutex_lock(&G);
        engine_update_status(&show);
        ms = poll_interval_ms();
        pthread_mutex_unlock(&G);
        if (now - last_trim >= 5.0) {   /* give the freed Moonraker JSON back to the system */
            malloc_trim(0);
            last_trim = now;
        }
        sleep_s(ms / 1000.0);
    }
    return NULL;
}


/* Write the Klipper-waiting colour into WLED itself (preset 200 + "boot preset"), so that at the next power-up WLED starts in
   that colour on its own, before this plugin even runs. Done whenever the colour/brightness of the waiting state is saved
   (and once at start); nothing is written when it did not change. */
static void __attribute__((unused)) wled_boot_sync(const char *host, int master)
{
    static char cached[400];
    static double retry_at;
    char sig[400], old[400] = "", body[400], err[100], path[620];
    int r, g, b;
    C3 col;
    double lvl;
    const Json *st, *w;
    FILE *f;
    if (mono() < retry_at) return;
    pthread_mutex_lock(&G);
    w = jget(CFG, "wled");
    if (strcmp(gs(w, "device"), "wled") != 0 || !gb(w, "boot_sync") || applied_power != 1) {   /* strip off: do not turn it on */
        pthread_mutex_unlock(&G);
        return;
    }
    st = cfg_sec("states.klipper_wait");
    col = hexc(gs(st, "color"));
    /* fixed colour at the MEAN brightness of the waiting effect: breathe swings 15 %..100 % of the level (mean 57.5 %),
       solid / rainbow stay at the level */
    lvl = level_of(st) * (!strcmp(gs(st, "effect"), "breathe") ? (0.15 + 1.0) / 2.0 : 1.0);
    r = (int)(col.r * lvl + 0.5);
    g = (int)(col.g * lvl + 0.5);
    b = (int)(col.b * lvl + 0.5);
    pthread_mutex_unlock(&G);
    snprintf(sig, sizeof(sig), "%s|%d,%d,%d|%d", host, r, g, b, master);
    if (!strcmp(sig, cached)) return;
    snprintf(path, sizeof(path), "%s/wled_boot.sig", DATA);
    if ((f = fopen(path, "r")) != NULL) {
        if (fgets(old, sizeof(old), f)) old[strcspn(old, "\n")] = 0;
        fclose(f);
    }
    if (!strcmp(sig, old)) { snprintf(cached, sizeof(cached), "%s", sig); return; }
    snprintf(body, sizeof(body),
             "{\"live\":false,\"on\":true,\"bri\":%d,\"seg\":[{\"id\":0,\"col\":[[%d,%d,%d]],\"fx\":0}],\"psave\":200,\"n\":\"OpenCreator boot\",\"ib\":true,\"sb\":true}",
             master, r, g, b);
    if (link_post_state(&LINK, host, body, err, sizeof(err)) != 0) { wlog("WLED boot look not saved: %s", err); retry_at = mono() + 30.0; return; }
    snprintf(body, sizeof(body), "{\"def\":{\"ps\":200,\"on\":true,\"bri\":%d}}", master);
    if (link_post_path(&LINK, host, "/json/cfg", body, err, sizeof(err)) != 0) { wlog("WLED boot preset not set: %s", err); retry_at = mono() + 30.0; return; }
    if ((f = fopen(path, "w")) != NULL) { fprintf(f, "%s\n", sig); fclose(f); }
    snprintf(cached, sizeof(cached), "%s", sig);
    wlog("WLED will start at power-up in the waiting colour (%d,%d,%d)", r, g, b);
}

static void *control_loop(void *arg)
{
    (void)arg;
    while (!stopping) {
        char host[300], err[200];
        int enabled, master, power;
        double now;
        wake_wait(0.5);
        pthread_mutex_lock(&G);
        snprintf(host, sizeof(host), "%s", gs(jget(CFG, "wled"), "host"));
        enabled = gb(CFG, "enabled");
        master = (int)gn(jget(CFG, "wled"), "master_brightness");
        pthread_mutex_unlock(&G);
        if (!host[0] || !enabled) continue;
        now = mono();
        if (now - last_info >= INFO_EVERY) {
            Json *inf;
            last_info = now;
            inf = link_fetch_info(&LINK, host, 3, err, sizeof(err));
            pthread_mutex_lock(&G);
            if (inf) {
                const Json *leds = jget(inf, "leds");
                const Json *cnt = leds && leds->t == J_OBJ ? jget(leds, "count") : NULL;
                double c = 0;
                json_free(winfo);
                winfo = inf;
                if (!info_ok) {
                    char nm[120], cs[40];
                    py_str(jget(inf, "name"), nm, sizeof(nm));
                    if (!jget(inf, "name")) snprintf(nm, sizeof(nm), "None");
                    if (cnt) py_str(cnt, cs, sizeof(cs)); else snprintf(cs, sizeof(cs), "None");
                    wlog("WLED connected: %s (%s LEDs)", nm, cs);
                    applied_power = applied_master = -1;
                }
                info_ok = 1;
                wled_seen = 1;
                if (jtruthy(cnt)) jnum(cnt, &c);
                engine_set_detected((int)c);
            } else {
                if (info_ok) wlog("WLED unreachable: %s", err);
                else WLD("WLED still unreachable: %s", err);
                resolver_forget(&LINK.res);   /* maybe a new DHCP address: look the name up again */
                info_ok = 0;
                last_info = now - INFO_EVERY + 2.0;
            }
            pthread_mutex_unlock(&G);
        }
        if (!info_ok) continue;
        pthread_mutex_lock(&G);
        power = desired_power;
        pthread_mutex_unlock(&G);
        if (mono() < wl_prev_until) continue;
        /* wled_boot_sync(host, master);  replaced by the "Boot Printer" card (/api/wled/bootlook) */
        if (power != applied_power || (power && master != applied_master)) {
            char body[100];
            Json *ws = link_fetch_path(&LINK, host, "/json/state", 3, err, sizeof(err));
            if (ws) {   /* WLED already as wanted (plugin restart, reconnect): touching it makes the strip flash */
                const Json *on = jget(ws, "on");
                double bri = -1;
                int is_on = on && on->t == J_BOOL && on->b;
                if (jget(ws, "bri")) jnum(jget(ws, "bri"), &bri);
                json_free(ws);
                if (power && is_on && (int)bri == master) {
                    WLD("WLED already on at the right brightness: nothing sent");
                    applied_power = power;
                    applied_master = master;
                    continue;
                }
            }
            if (power) snprintf(body, sizeof(body), "{\"on\": true, \"bri\": %d, \"lor\": 0, \"tt\": 0}", master);
            else {
                /* our frames have no expiry (255): without "live": false WLED keeps showing the last one, even if off.
                   Always sent, also if it says it is off. The pause lets a frame being sent arrive first: it would light it again */
                snprintf(body, sizeof(body), "{\"on\": false, \"live\": false, \"tt\": 0}");
                sleep_s(0.1);
            }
            if (link_post_state(&LINK, host, body, err, sizeof(err)) == 0) {
                WLA("WLED %s%s", power ? "on" : "off", power ? "" : " (state with no light, or turned off by hand)");
                applied_power = power;
                if (power) applied_master = master;
            } else {
                wlog("WLED state change failed: %s", err);
                info_ok = 0;
            }
        }
    }
    return NULL;
}

static void *render_loop(void *arg)
{
    (void)arg;
    while (!stopping) {
        double started = mono();
        char state[16];
        int power, enabled, reverse, port, offset, fps;
        char host[300];
        Frame out = {NULL, 0};
        pthread_mutex_lock(&G);
        power = engine_render(state);
        power = power && !manual_off;
        if (power != desired_power) {
            desired_power = power;
            wake_flag = 1;
            pthread_cond_signal(&wake_cv);
        }
        {
            const Json *w = jget(CFG, "wled");
            enabled = gb(CFG, "enabled");
            snprintf(host, sizeof(host), "%s", gs(w, "host"));
            reverse = gb(w, "reverse");
            port = (int)gn(w, "udp_port");
            offset = (int)gn(w, "offset");
            fps = (int)gn(jget(CFG, "engine"), "fps");
        }
        /* first frame only once the LED count is known (auto mode): before that it would be drawn with a wrong size.
           (No wait for the on/brightness check any more: it can take seconds and WLED shows its own colours meanwhile) */
        if (enabled && host[0] && power && wled_seen && (E.klipper != -1 || E.ov_on) && !(mono() < wl_prev_until) &&
            !((long)gn(jget(CFG, "wled"), "led_count") <= 0 && E.detected_leds <= 0)) {
            int i;
            out = fdup(&E.out);
            if (reverse)
                for (i = 0; i < out.n; i++) out.p[i] = E.out.p[out.n - 1 - i];
        }
        pthread_mutex_unlock(&G);
        if (out.p) {
            unsigned char *payload = malloc((size_t)out.n * 3 + 1);
            size_t len = to_bytes(&out, payload);
            double now = mono();
            if (LOGLV >= 2) {   /* dips: total light falling by more than 40% in one frame (a whole-strip flash), or the
                                   number of LEDs changing; logged with the state so a flash can be matched to its cause */
                static double prev_sum = -1;
                static int prev_n = -1;
                double sum = 0;
                size_t q;
                for (q = 0; q < len; q++) sum += payload[q];
                if (prev_n >= 0 && prev_n != out.n) WLD("frame size %d -> %d LEDs (state %s)", prev_n, out.n, state);
                if (prev_sum > 30.0 * out.n && sum < prev_sum * 0.6)
                    WLD("frame dip: light %.0f%% -> %.0f%% (state %s, %d LEDs)", prev_sum * 100.0 / (765.0 * out.n),
                        sum * 100.0 / (765.0 * out.n), state, out.n);
                else if (prev_sum >= 0 && sum > 30.0 * out.n && prev_sum < sum * 0.6)
                    WLD("frame back up: light %.0f%% -> %.0f%% (state %s)", prev_sum * 100.0 / (765.0 * out.n),
                        sum * 100.0 / (765.0 * out.n), state);
                prev_sum = sum;
                prev_n = out.n;
            }
            if (LOGLV >= 2 && last_send > 0 && now - last_send > 0.6) WLD("stream gap: nothing sent for %.1f s", now - last_send);
            if (!last_payload || len != last_len || memcmp(payload, last_payload, len) != 0 || now - last_send >= 0.25) {
                if (!link_send(&LINK, host, port, &out, offset)) WLD("frame not sent to %s (address or network error)", host);
                free(last_payload);
                last_payload = payload;
                last_len = len;
                last_send = now;
            } else free(payload);
            ffree(&out);
        }
        if (fps < 1) fps = 1;
        sleep_s(1.0 / fps - (mono() - started));
    }
    return NULL;
}

static void release_strip(void)
{
    char host[300];
    int port, offset, reverse;
    Frame out = {NULL, 0};
    pthread_mutex_lock(&G);
    {
        const Json *w = jget(CFG, "wled");
        snprintf(host, sizeof(host), "%s", gs(w, "host"));
        port = (int)gn(w, "udp_port");
        offset = (int)gn(w, "offset");
        reverse = gb(w, "reverse");
    }
    if (host[0] && E.has_out) {
        int i;
        out = fdup(&E.out);
        if (reverse)
            for (i = 0; i < out.n; i++) out.p[i] = E.out.p[out.n - 1 - i];
    }
    pthread_mutex_unlock(&G);
    if (out.p) {
        link_send(&LINK, host, port, &out, offset);
        ffree(&out);
    }
}

/* ------------------------------------------------------------ status / check */

static Json *jpair(double a, double b)
{
    Json *l = jarr();
    jpush(l, jdbl(a));
    jpush(l, jdbl(b));
    return l;
}

static Json *daemon_status(void)
{
    Json *r = jobj(), *pr, *mo, *wl;
    const Status *s;
    double ht = 0, hg = 0;
    int k;
    char *hex = NULL;
    pthread_mutex_lock(&G);
    s = &moon_status;
    for (k = 0; k < s->next; k++)
        if (k == 0 || s->ext[k].g > hg || (s->ext[k].g == hg && s->ext[k].t > ht)) {
            ht = s->ext[k].t;
            hg = s->ext[k].g;
        }
    if (E.has_out) {
        unsigned char *b = malloc((size_t)E.out.n * 3 + 1);
        size_t len = to_bytes(&E.out, b), q;
        hex = malloc(len * 2 + 1);
        for (q = 0; q < len; q++) sprintf(hex + q * 2, "%02x", b[q]);
        hex[len * 2] = '\0';
        free(b);
    } else hex = xstrdup("");
    if (mono() < wl_prev_until && wl_prev_hex) { free(hex); hex = xstrdup(wl_prev_hex); }
    jset(r, "wl_preview", jdbl(mono() < wl_prev_until ? wl_prev_until - mono() : 0.0));
    jset(r, "version", jstr(VERSION));
    jset(r, "moon_mode", jstr(moon_mode));
    jset(r, "enabled", jbool(gb(CFG, "enabled")));
    jset(r, "state", jstr(E.state));
    jset(r, "klipper", E.klipper < 0 ? jnull() : jint(E.klipper));
    jset(r, "n", jint(engine_n()));
    jset(r, "frame", jstr(hex));
    free(hex);
    jset(r, "testing", jbool(E.ov_on));
    if (E.ov_on && E.ov.has_motion) jset(r, "test_motion", jstr(E.ov.motion));
    else jset(r, "test_motion", jnull());
    if (E.ov_on && E.ov.fixed) {
        const Json *pst = cfg_sec("states.printing");
        Json *ts = jobj(), *leds = jobj();
        static const char *const NAMES[3] = {"x1", "y", "x2"};
        int q;
        jset(ts, "x_mm", jdbl(nearbyint(fixed_pos_mm(pst, 0) * 10.0) / 10.0));
        jset(ts, "y_mm", jdbl(nearbyint(fixed_pos_mm(pst, 1) * 10.0) / 10.0));
        jset(ts, "x_frac", jdbl(E.ov.frac[0]));
        jset(ts, "y_frac", jdbl(E.ov.frac[1]));
        jset(ts, "x2", jstr(E.ov.x2_inverted ? "inverted" : "same"));
        jset(ts, "x_u", jdbl(nearbyint(cal_u(pst, 0, fixed_pos_mm(pst, 0)) * 1000.0) / 1000.0));
        jset(ts, "y_u", jdbl(nearbyint(cal_u(pst, 1, fixed_pos_mm(pst, 1)) * 1000.0) / 1000.0));
        for (q = 0; q < 3; q++) {
            Json *l;
            if (!E.dbg_has[q]) continue;
            l = jobj();
            jset(l, "led", jint(E.dbg_local[q]));
            jset(l, "of", jint(E.dbg_count[q]));
            jset(l, "global", jint(E.dbg_global[q]));
            jset(leds, NAMES[q], l);
        }
        jset(ts, "leds", leds);
        jset(r, "test_static", ts);
    } else jset(r, "test_static", jnull());
    pr = jobj();
    jset(pr, "connected", jbool(s->connected));
    jset(pr, "klippy", jstr(s->klippy));
    jset(pr, "print_state", jstr(s->print_state));
    jset(pr, "progress", jdbl(nearbyint(s->progress * 1000.0) / 1000.0));
    jset(pr, "hotend", jpair(ht, hg));
    jset(pr, "bed", jpair(s->bed_t, s->bed_g));
    jset(pr, "active_extruder", jstr(s->active_extruder));
    jset(r, "printer", pr);
    mo = jobj();
    jset(mo, "url", jstr(MOON.url));
    jset(mo, "connected", jbool(s->connected));
    jset(r, "moonraker", mo);
    wl = jobj();
    jset(wl, "host", jstr(gs(jget(CFG, "wled"), "host")));
    jset(wl, "ip", jstr(LINK.has_ip ? LINK.ip : ""));
    jset(wl, "ok", jbool(info_ok));
    {
        const Json *nm = winfo ? jget(winfo, "name") : NULL, *vr = winfo ? jget(winfo, "ver") : NULL;
        const Json *leds = winfo ? jget(winfo, "leds") : NULL, *cnt = leds && leds->t == J_OBJ ? jget(leds, "count") : NULL;
        jset(wl, "name", nm ? json_dup(nm) : jstr(""));
        jset(wl, "version", vr ? json_dup(vr) : jstr(""));
        jset(wl, "count", cnt ? json_dup(cnt) : jint(0));
    }
    jset(wl, "power", applied_power < 0 ? jnull() : jbool(applied_power));
    jset(wl, "manual_off", jbool(manual_off));
    jset(wl, "brightness", jint((long long)nearbyint(gn(jget(CFG, "wled"), "master_brightness") * 100 / 255)));
    jset(r, "wled", wl);
    pthread_mutex_unlock(&G);
    return r;
}

static int wa_resolve(const char *host, char *ip, size_t isz, int *v6);
static void wa_forget(void);

static Json *check_wled(const char *host)
{
    Json *r = jobj();
    Link probe;
    char ip[64], err[200];
    int v6 = 0;
    if (!is_host(host)) {
        jset(r, "ok", jbool(0));
        jset(r, "error", jstr("invalid host"));
        return r;
    }
    link_init(&probe);
    if (wa_resolve(host, ip, sizeof(ip), &v6) != 0) {   /* cached IP, name looked up only once */
        char m[300];
        snprintf(m, sizeof(m), "cannot resolve %s", host);
        jset(r, "ok", jbool(0));
        jset(r, "error", jstr(m));
    } else if (!is_lan(ip, v6)) {
        jset(r, "ok", jbool(0));
        jset(r, "error", jstr("not a local network address"));
    } else {
        Json *inf = link_fetch_info(&probe, ip, 4, err, sizeof(err));
        if (!inf) {
            wa_forget();
            jset(r, "ok", jbool(0));
            jset(r, "error", jstr(err));
            jset(r, "ip", jstr(ip));
        } else {
            const Json *nm = jget(inf, "name"), *vr = jget(inf, "ver"), *leds = jget(inf, "leds");
            const Json *cnt = leds && leds->t == J_OBJ ? jget(leds, "count") : NULL;
            jset(r, "ok", jbool(1));
            jset(r, "ip", jstr(ip));
            jset(r, "name", nm ? json_dup(nm) : jstr(""));
            jset(r, "version", vr ? json_dup(vr) : jstr(""));
            jset(r, "count", cnt ? json_dup(cnt) : jint(0));
            json_free(inf);
        }
    }
    close(probe.sock);
    return r;
}

/* ------------------------------------------------------------ web server */

typedef struct {
    int fd;
    char method[16], path[2048];
    long clen;
    char *body;
    size_t blen;
} Req;

static int write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static const char *reason(int c)
{
    switch (c) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    default: return "Error";
    }
}

#include "wled_admin.inc"

static void send_raw(Req *rq, int code, const char *ctype, const char *body, size_t len)
{
    char head[300];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n\r\n", code,
                     reason(code), ctype, len);
    if (write_all(rq->fd, head, (size_t)n) == 0 && len) write_all(rq->fd, body, len);
}

static void send_json(Req *rq, int code, Json *j)
{
    char *b = json_dump(j, -1, 1, NULL);
    send_raw(rq, code, "application/json", b, strlen(b));
    free(b);
    json_free(j);
}

static void send_err(Req *rq, int code, const char *msg)
{
    Json *j = jobj();
    jset(j, "error", jstr(msg));
    send_json(rq, code, j);
}

static int hdr(const char *line, const char *name, char *out, size_t sz)
{
    size_t n = strlen(name);
    if (strncasecmp(line, name, n) != 0 || line[n] != ':') return 0;
    snprintf(out, sz, "%s", line + n + 1);
    str_trim(out);
    return 1;
}

static int read_request(Req *rq)
{
    char *buf = malloc(16385), *end = NULL, *line, *save = NULL;
    size_t have = 0, hdr_len, extra;
    struct timeval tv = {10, 0};
    int first = 1;
    setsockopt(rq->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(rq->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (!buf) return -1;
    while (have < 16384) {
        ssize_t r = recv(rq->fd, buf + have, 16384 - have, 0);
        if (r <= 0) { free(buf); return -1; }
        have += (size_t)r;
        buf[have] = '\0';
        if ((end = strstr(buf, "\r\n\r\n"))) break;
    }
    if (!end) { free(buf); return -1; }
    *end = '\0';
    hdr_len = (size_t)(end - buf) + 4;
    extra = have - hdr_len;
    for (line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char tmp[64];
        if (first) {
            char *s1 = strchr(line, ' '), *s2, *q;
            first = 0;
            if (!s1) { free(buf); return -1; }
            *s1++ = '\0';
            s2 = strchr(s1, ' ');
            if (!s2) { free(buf); return -1; }
            *s2 = '\0';
            snprintf(rq->method, sizeof(rq->method), "%s", line);
            snprintf(rq->path, sizeof(rq->path), "%s", s1);
            q = strchr(rq->path, '?');
            if (q) *q = '\0';
            continue;
        }
        if (hdr(line, "Content-Length", tmp, sizeof(tmp))) rq->clen = atol(tmp);
    }
    if (rq->clen > MAX_BODY || rq->clen < 0) {
        rq->clen = -1;
    } else if (rq->clen > 0) {
        size_t need = (size_t)rq->clen;
        rq->body = malloc(need + 1);
        if (!rq->body) { free(buf); return -1; }
        if (extra > need) extra = need;
        memcpy(rq->body, buf + hdr_len, extra);
        rq->blen = extra;
        while (rq->blen < need) {
            ssize_t r = recv(rq->fd, rq->body + rq->blen, need - rq->blen, 0);
            if (r <= 0) break;
            rq->blen += (size_t)r;
        }
        rq->body[rq->blen] = '\0';
    }
    free(buf);
    return 0;
}

static const char *mime_of(const char *p)
{
    const char *e = strrchr(p, '.');
    if (!e) return "application/octet-stream";
    if (!strcmp(e, ".html") || !strcmp(e, ".htm")) return "text/html";
    if (!strcmp(e, ".js")) return "text/javascript";
    if (!strcmp(e, ".css")) return "text/css";
    if (!strcmp(e, ".json")) return "application/json";
    if (!strcmp(e, ".png")) return "image/png";
    if (!strcmp(e, ".svg")) return "image/svg+xml";
    if (!strcmp(e, ".ico")) return "image/vnd.microsoft.icon";
    if (!strcmp(e, ".txt")) return "text/plain";
    return "application/octet-stream";
}

#include "custom_api.inc"
#include "screen.inc"

static void handle_get(Req *rq)
{
    const char *path = rq->path;
    if (!strcmp(path, "/api/status")) { send_json(rq, 200, daemon_status()); return; }
    if (!strcmp(path, "/api/effects")) { api_effects_list(rq); return; }
    if (!strcmp(path, "/api/screen")) { api_screen_get(rq); return; }
    if (!strcmp(path, "/api/config")) {
        Json *r = jobj(), *ts = jarr();
        size_t k;
        pthread_mutex_lock(&G);
        jset(r, "config", json_dup(CFG));
        pthread_mutex_unlock(&G);
        jset(r, "defaults", json_dup(DEFAULTS));
        for (k = 0; k < sizeof(TEST_STATES) / sizeof(TEST_STATES[0]); k++) jpush(ts, jstr(TEST_STATES[k]));
        jset(r, "test_states", ts);
        send_json(rq, 200, r);
        return;
    }
    if (!strcmp(path, "/") || !strcmp(path, "/index.html")) path = "/index.html";
    {
        char target[800];
        size_t n;
        char *data;
        if (strstr(path, "..") || strstr(path, "//") || strlen(path) > 200) { send_err(rq, 404, "not found"); return; }
        snprintf(target, sizeof(target), "%s%s", WEB_DIR, path);
        data = read_file(target, &n, 8 * 1024 * 1024);
        if (!data) { send_err(rq, 404, "not found"); return; }
        send_raw(rq, 200, mime_of(target), data, n);
        free(data);
    }
}

static int is_test_state(const char *s)
{
    size_t k;
    for (k = 0; k < sizeof(TEST_STATES) / sizeof(TEST_STATES[0]); k++)
        if (!strcmp(TEST_STATES[k], s)) return 1;
    return 0;
}

static int valid_motion(const Json *m)
{
    return !m || m->t == J_NULL ||
           (m->t == J_STR && (!strcmp(m->s, "x") || !strcmp(m->s, "y") || !strcmp(m->s, "diagonal") || !strcmp(m->s, "static")));
}

static void handle_post(Req *rq)
{
    Json *data;
    char err[300], msg[300];
    const char *path = rq->path;
    if (rq->clen < 0) { send_err(rq, 400, "body too large"); return; }
    if (rq->clen == 0 || !rq->body || !rq->blen) data = jobj();
    else {
        data = json_parse(rq->body, rq->blen, err, sizeof(err));
        if (!data) { send_err(rq, 400, err[0] ? err : "invalid JSON"); return; }
    }
    if (data->t != J_OBJ) { json_free(data); send_err(rq, 400, "object expected"); return; }

    if (!strcmp(path, "/api/config")) {
        Json *r = jobj();
        daemon_set_config(data);
        pthread_mutex_lock(&G);
        jset(r, "config", json_dup(CFG));
        pthread_mutex_unlock(&G);
        send_json(rq, 200, r);
    } else if (!strcmp(path, "/api/effects/get")) {
        api_effects_get(rq, data);
    } else if (!strcmp(path, "/api/screen")) {
        api_screen_post(rq, data);
    } else if (!strcmp(path, "/api/effects/save")) {
        api_effects_save(rq, data);
        scr_edited();
    } else if (!strcmp(path, "/api/effects/delete")) {
        api_effects_delete(rq, data);
        scr_edited();
    } else if (!strcmp(path, "/api/wled/scan")) {
        send_json(rq, 200, wled_scan());
    } else if (!strcmp(path, "/api/wled/read")) {
        char host[300];
        wa_host(data, host, sizeof(host));
        send_json(rq, 200, wled_read(host));
    } else if (!strcmp(path, "/api/wled/preview")) {
        send_json(rq, 200, wled_preview(data));
    } else if (!strcmp(path, "/api/wled/preview/stop")) {
        Json *r = jobj();
        pthread_mutex_lock(&G);
        if (mono() < wl_prev_until) WLA("WLED effect test stopped");
        wl_prev_until = 0;
        pthread_mutex_unlock(&G);
        wake_up();
        jset(r, "ok", jbool(1));
        send_json(rq, 200, r);
    } else if (!strcmp(path, "/api/wled/bootlook")) {
        send_json(rq, 200, wled_bootlook(data));
    } else if (!strcmp(path, "/api/wled/apply")) {
        send_json(rq, 200, wled_apply(data));
    } else if (!strcmp(path, "/api/wled/check")) {
        char host[300];
        py_str(jget(data, "host"), host, sizeof(host));
        str_trim(host);
        send_json(rq, 200, check_wled(host));
    } else if (!strcmp(path, "/api/test")) {
        const Json *pj = jget(data, "progress"), *mj = jget(data, "motion"), *sj = jget(data, "seconds");
        double progress = 0, seconds = 20, fixed_frac[2] = {0.5, 0.5};
        int has_p = 0, fixed_on = 0, fixed_x2_inv = 0;
        char state[64];
        if (pj && pj->t != J_NULL) {
            if (py_float(pj, &progress, msg, sizeof(msg)) != 0) goto bad;
            progress = clamp01(progress);
            has_p = 1;
        }
        if (!valid_motion(mj)) { snprintf(msg, sizeof(msg), "unknown carriage test motion"); goto bad; }
        py_str(jget(data, "state"), state, sizeof(state));
        if (sj) {
            if (py_float(sj, &seconds, msg, sizeof(msg)) != 0) goto bad;
        }
        {
            int is_static = mj && mj->t == J_STR && !strcmp(mj->s, "static");
            seconds = seconds < 1.0 ? 1.0 : seconds > (is_static ? 600.0 : 120.0) ? (is_static ? 600.0 : 120.0) : seconds;
            if (is_static) {
                /* static test: x / y = start|center|end, x2 = same|inverted */
                const Json *xj = jget(data, "x"), *yj = jget(data, "y"), *x2j = jget(data, "x2");
                static const char *const POS[] = {"start", "center", "end"};
                static const double FRAC[] = {0.0, 0.5, 1.0};
                int k, ok;
                fixed_frac[0] = fixed_frac[1] = 0.5;
                for (k = 0; k < 2; k++) {
                    const Json *pj = k == 0 ? xj : yj;
                    int q;
                    if (!pj || pj->t == J_NULL) continue;
                    ok = 0;
                    if (pj->t == J_STR)
                        for (q = 0; q < 3; q++)
                            if (!strcmp(pj->s, POS[q])) { fixed_frac[k] = FRAC[q]; ok = 1; }
                    if (!ok) { snprintf(msg, sizeof(msg), "position must be start, center or end"); goto bad; }
                }
                if (x2j && x2j->t != J_NULL) {
                    if (x2j->t != J_STR || (strcmp(x2j->s, "same") && strcmp(x2j->s, "inverted"))) {
                        snprintf(msg, sizeof(msg), "x2 must be same or inverted");
                        goto bad;
                    }
                    fixed_x2_inv = !strcmp(x2j->s, "inverted");
                }
                fixed_on = 1;
            }
        }
        if (!is_test_state(state)) { snprintf(msg, sizeof(msg), "unknown state"); goto bad; }
        {
            const Json *cj = jget(data, "custom");
            Json *cust = NULL;
            if (cj && cj->t != J_NULL) {
                cust = effect_validate(cj, msg, sizeof(msg));
                if (!cust) goto bad;
            }
            pthread_mutex_lock(&G);
            json_free(OV_CUSTOM);
            OV_CUSTOM = cust;
            pthread_mutex_unlock(&G);
        }
        pthread_mutex_lock(&G);
        E.ov_on = 1;
        memset(&E.ov, 0, sizeof(E.ov));
        snprintf(E.ov.state, sizeof(E.ov.state), "%s", state);
        E.ov.has_p = has_p;
        E.ov.p = progress;
        if (mj && mj->t == J_STR) {
            E.ov.has_motion = 1;
            snprintf(E.ov.motion, sizeof(E.ov.motion), "%s", mj->s);
        }
        if (fixed_on) {
            E.ov.fixed = 1;
            E.ov.frac[0] = fixed_frac[0];
            E.ov.frac[1] = fixed_frac[1];
            E.ov.x2_inverted = fixed_x2_inv;
            memset(E.dbg_has, 0, sizeof(E.dbg_has));
        }
        E.ov.start = mono();
        E.ov.until = E.ov.start + seconds;
        WLA("test %s for %.0f s", state, seconds);
        pthread_mutex_unlock(&G);
        {
            Json *r = jobj();
            jset(r, "ok", jbool(1));
            send_json(rq, 200, r);
        }
    } else if (!strcmp(path, "/api/power")) {
        const Json *on = jget(data, "on");
        int want;
        Json *r = jobj();
        if (!on || on->t == J_NULL || (on->t == J_STR && !strcmp(on->s, "toggle"))) want = manual_off;
        else if (on->t == J_BOOL) want = on->b;
        else if (on->t == J_INT) want = on->i == 1;
        else if (on->t == J_DBL) want = on->d == 1.0;
        else if (on->t == J_STR) want = !strcmp(on->s, "1") || !strcmp(on->s, "true") || !strcmp(on->s, "on");
        else want = 0;
        daemon_set_power(want);
        jset(r, "ok", jbool(1));
        jset(r, "on", jbool(!manual_off));
        send_json(rq, 200, r);
    } else if (!strcmp(path, "/api/brightness")) {
        double v;
        Json *r = jobj();
        if (py_float(jget(data, "value"), &v, msg, sizeof(msg)) != 0) { json_free(r); goto bad; }
        daemon_set_brightness(v);
        jset(r, "ok", jbool(1));
        send_json(rq, 200, r);
    } else if (!strcmp(path, "/api/test/stop")) {
        Json *r = jobj();
        pthread_mutex_lock(&G);
        if (E.ov_on) WLA("test stopped");
        E.ov_on = 0;
        pthread_mutex_unlock(&G);
        jset(r, "ok", jbool(1));
        send_json(rq, 200, r);
    } else {
        send_err(rq, 404, "not found");
    }
    json_free(data);
    return;
bad:
    json_free(data);
    send_err(rq, 400, msg);
}

static void *conn_thread(void *arg)
{
    Req rq;
    memset(&rq, 0, sizeof(rq));
    rq.fd = (int)(intptr_t)arg;
    if (read_request(&rq) == 0) {
        if (!strcmp(rq.method, "GET")) handle_get(&rq);
        else if (!strcmp(rq.method, "POST")) handle_post(&rq);
        else send_err(&rq, 400, "Unsupported method");
    }
    free(rq.body);
    shutdown(rq.fd, SHUT_RDWR);
    close(rq.fd);
    return NULL;
}

static void on_term(int sig)
{
    (void)sig;
    stopping = 1;
}

static void spawn(void *(*fn)(void *), void *arg, size_t stack)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, stack);
    if (pthread_create(&t, &at, fn, arg) != 0) wlog("pthread_create failed: %s", strerror(errno));
    pthread_attr_destroy(&at);
}

int main(int argc, char **argv)
{
    char exe[512], oc[400];
    const char *data_dir = "/usr/data/opencreator/oc_wled_data", *bind_ip = "0.0.0.0";
    int port = 8790, k, ls, one = 1;
    struct sockaddr_in sa;
    pthread_mutexattr_t ma;
    pthread_condattr_t ca;
    struct sigaction act;

    for (k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "--data-dir") && k + 1 < argc) data_dir = argv[++k];
        else if (!strcmp(argv[k], "--port") && k + 1 < argc) port = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--bind") && k + 1 < argc) bind_ip = argv[++k];
    }
    /* one heap for all threads: poll/control/render/web threads would each keep their own arena */
    mallopt(M_ARENA_MAX, 1);
    mallopt(M_TRIM_THRESHOLD, 64 * 1024);
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&G, &ma);
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&wake_cv, &ca);

    snprintf(DATA, sizeof(DATA), "%s", data_dir);
    snprintf(CFG_PATH, sizeof(CFG_PATH), "%s/config.json", DATA);
    snprintf(STATE_PATH, sizeof(STATE_PATH), "%s/state.json", DATA);
    snprintf(CL_PATH, sizeof(CL_PATH), "%s/chamber_led_state.json", DATA);
    snprintf(EFF_USER, sizeof(EFF_USER), "%s/effects", DATA);
    {
        const char *d = getenv("OC_PLUGIN_ROOT");
        if (d && *d) snprintf(exe, sizeof(exe), "%s", d);
        else {
            ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
            char *s;
            if (n <= 0) return 1;
            exe[n] = '\0';
            if ((s = strrchr(exe, '/'))) *s = '\0';
            if ((s = strrchr(exe, '/'))) *s = '\0';
        }
        snprintf(WEB_DIR, sizeof(WEB_DIR), "%s/web", exe);
        snprintf(EFF_BUILTIN, sizeof(EFF_BUILTIN), "%s/effects/builtin", exe);
    }
    snprintf(oc, sizeof(oc), "%s", envd("OC_ROOT", "/usr/data/opencreator"));
    {
        char tmp[700];
        snprintf(tmp, sizeof(tmp), "%s/api-server.json", oc);
        snprintf(API_CONFIG, sizeof(API_CONFIG), "%s", envd("OC_API_CONFIG", tmp));
        snprintf(tmp, sizeof(tmp), "%s/tunneled/tunneled.sh", oc);
        snprintf(TUNNEL_MARKER, sizeof(TUNNEL_MARKER), "%s", envd("OC_TUNNELED_SCRIPT", tmp));
    }

    DEFAULTS = json_parse(DEFAULTS_JSON, sizeof(DEFAULTS_JSON) - 1, NULL, 0);
    if (!DEFAULTS) return 1;
    {
        size_t n;
        char *t = read_file(STATE_PATH, &n, 4096);
        if (t) {
            char err[40];
            Json *j = json_parse(t, n, err, sizeof(err));
            manual_off = j && j->t == J_OBJ && jtruthy(jget(j, "off"));
            json_free(j);
            free(t);
        }
    }
    CFG = load_config();
    log_level_apply();
    custom_reload();
    scr_init(oc);
    status_init(&E.status);
    status_init(&moon_status);
    E.klipper = -1;   /* null until Klipper has connected once */
    snprintf(E.state, sizeof(E.state), "idle");
    resolver_init(&MOON.res, 30.0);
    link_init(&LINK);
    cl_load();

    memset(&act, 0, sizeof(act));
    act.sa_handler = on_term;
    sigaction(SIGTERM, &act, NULL);
    sigaction(SIGINT, &act, NULL);

    spawn(poll_loop, NULL, 192 * 1024);
    spawn(control_loop, NULL, 128 * 1024);
    spawn(render_loop, NULL, 192 * 1024);
    spawn(agent_loop, NULL, 192 * 1024);
    pthread_mutex_lock(&G);
    scr_page();
    pthread_mutex_unlock(&G);

    ls = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, bind_ip, &sa.sin_addr);
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ls, 16) != 0) {
        wlog("cannot listen on port %d: %s", port, strerror(errno));
        return 1;
    }
    wlog("Web page on port %d", port);
    while (!stopping) {
        struct pollfd pf = {ls, POLLIN, 0};
        int r = poll(&pf, 1, 500);
        if (r > 0 && (pf.revents & POLLIN)) {
            int c = accept(ls, NULL, NULL);
            if (c >= 0) spawn(conn_thread, (void *)(intptr_t)c, 128 * 1024);
        }
    }
    release_strip();
    wlog("Stopped");
    _exit(0);
}
