/* custom.inc - user / shared layer effects ("oc-wled-effect/1").
 *
 * Included by wled.c after the draw helpers (carriage_u, seg_geom, smooth, fx_*) and before draw_effect().
 * An effect is plain data: a list of layers (max 8). Nothing is executed, every field is validated and clamped,
 * so a JSON downloaded from anywhere cannot do harm.
 *
 * A layer paints pixels (colour + alpha) into one region (all / x1 / y / x2 / x1+x2) and is composited over the
 * layers below with blend replace | add | multiply. Effects are state independent: the same effect can be used for
 * any state. Layers with "drive":"progress" follow the state's progress (heating, printing, cooldown); in the other
 * states they loop on time instead. */

#define CE_MAX_LAYERS 8
#define CE_MAX_BYTES (16 * 1024)
#define CE_MAX_USER 64
#define CE_SCRATCH 2048
#define CE_NSTATES 11
#define CE_FORMAT "oc-wled-effect/1"

static const char *const CE_STATES[CE_NSTATES] = {"idle",   "heating",   "ready",     "printing", "paused",
                                                  "complete", "cancelled", "cooldown", "error",
                                                  "klipper_wait", "klipper_ok"};
static const char *const CE_TARGETS[] = {"all", "x1", "y", "x2", "x1+x2", NULL};
static const char *const CE_TYPES[] = {"solid", "gradient", "rainbow", "breathe", "flash",
                                       "chase", "sparkle",  "fill",    "carriage",
                                       "fire", "meteor", "scanner", "twinkle", "candle", "heartbeat",
                                       "lightning", "waves", "plasma", "police", "theater", "wled", NULL};
static const char *const CE_DRIVES[] = {"time", "progress", NULL};
static const char *const CE_LINKS[] = {"same", "mirror", NULL};
static const char *const CE_BLENDS[] = {"replace", "add", "multiply", NULL};
static const char *const CE_AXES[] = {"x", "y", NULL};
/* WLED-style effects (layer type "wled"), drawn in wled_fx.inc */
static const char *const CE_WFX[] = {
    /* classics */  "wipe", "wipe_random", "sweep", "fade", "scan", "dual_scan", "blink", "running",
    /* colours */   "colorloop", "rainbow_cycle", "colorwaves", "pride", "palette_flow",
    /* sparkles */  "sparkle", "sparkle_dark", "glitter", "twinklefox", "dissolve",
    /* bursts */    "fireworks", "popcorn", "ripple",
    /* motion */    "comet", "sinelon", "juggle", "bpm", "bouncing_balls",
    /* nature */    "fire_flicker", "lake", "pacifica",
    /* strobe */    "strobe", "multi_strobe", "strobe_rainbow",
    NULL};

enum { WF_WIPE, WF_WIPE_RANDOM, WF_SWEEP, WF_FADE, WF_SCAN, WF_DUAL_SCAN, WF_BLINK, WF_RUNNING,
       WF_COLORLOOP, WF_RAINBOW_CYCLE, WF_COLORWAVES, WF_PRIDE, WF_PALETTE_FLOW,
       WF_SPARKLE, WF_SPARKLE_DARK, WF_GLITTER, WF_TWINKLEFOX, WF_DISSOLVE,
       WF_FIREWORKS, WF_POPCORN, WF_RIPPLE,
       WF_COMET, WF_SINELON, WF_JUGGLE, WF_BPM, WF_BOUNCING_BALLS,
       WF_FIRE_FLICKER, WF_LAKE, WF_PACIFICA,
       WF_STROBE, WF_MULTI_STROBE, WF_STROBE_RAINBOW };

/* defaults per type: solid gradient rainbow breathe flash chase sparkle fill carriage
 *                    fire meteor scanner twinkle candle heartbeat lightning waves plasma police theater */
#define CE_NTYPES 21
static const double CE_D_SPEED[CE_NTYPES] = {0, 0, 0.15, 0, 0, 0.5, 1, 0, 0, 1, 0.4, 0.4, 0.5, 1, 0, 0, 0.3, 0.2, 0, 1, 0};
static const double CE_D_WIDTH[CE_NTYPES] = {6, 6, 6, 6, 6, 6, 6, 6, 10, 6, 12, 8, 6, 6, 6, 6, 6, 6, 6, 6, 6};
static const double CE_D_PERIOD[CE_NTYPES] = {0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1.2, 0, 0, 0, 0, 0, 0};

enum { CT_SOLID, CT_GRADIENT, CT_RAINBOW, CT_BREATHE, CT_FLASH, CT_CHASE, CT_SPARKLE, CT_FILL, CT_CARRIAGE,
       CT_FIRE, CT_METEOR, CT_SCANNER, CT_TWINKLE, CT_CANDLE, CT_HEARTBEAT, CT_LIGHTNING, CT_WAVES, CT_PLASMA,
       CT_POLICE, CT_THEATER, CT_WLED };

static Json *CE[CE_NSTATES]; /* effect selected for each state (validated), or NULL = built-in behaviour */
static Json *OV_CUSTOM;      /* effect under test (inline, from /api/test) */
static char EFF_BUILTIN[640], EFF_USER[640];

static int ce_enum(const char *const *tbl, const char *s)
{
    int k;
    for (k = 0; tbl[k]; k++)
        if (!strcmp(tbl[k], s)) return k;
    return -1;
}

static int ce_fail(char *err, size_t esz, int layer, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static int ce_fail(char *err, size_t esz, int layer, const char *fmt, ...)
{
    char msg[220];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (layer > 0) snprintf(err, esz, "layer %d: %s", layer, msg);
    else snprintf(err, esz, "%s", msg);
    return -1;
}

static int ce_getnum(const Json *o, const char *key, double def, double lo, double hi, double *out, char *err,
                     size_t esz, int layer)
{
    const Json *j = jget(o, key);
    double v;
    if (!j || j->t == J_NULL) { *out = def; return 0; }
    if (!jnum(j, &v) || v != v) return ce_fail(err, esz, layer, "'%s' must be a number", key);
    *out = clampd(v, lo, hi);
    return 0;
}

static int ce_getenum(const Json *o, const char *key, const char *const *tbl, const char *def, const char **out,
                      char *err, size_t esz, int layer)
{
    const Json *j = jget(o, key);
    int k;
    if (!j || j->t == J_NULL) { *out = def; return 0; }
    if (j->t == J_STR && (k = ce_enum(tbl, j->s)) >= 0) { *out = tbl[k]; return 0; }
    {
        char list[160] = "";
        for (k = 0; tbl[k]; k++) {
            if (k) strncat(list, ", ", sizeof(list) - strlen(list) - 1);
            strncat(list, tbl[k], sizeof(list) - strlen(list) - 1);
        }
        return ce_fail(err, esz, layer, "'%s' must be one of: %s", key, list);
    }
}

static int ce_getbool(const Json *o, const char *key, int def, int *out, char *err, size_t esz, int layer)
{
    const Json *j = jget(o, key);
    if (!j || j->t == J_NULL) { *out = def; return 0; }
    if (j->t != J_BOOL) return ce_fail(err, esz, layer, "'%s' must be true or false", key);
    *out = j->b ? 1 : 0;
    return 0;
}

static int ce_getcolor(const Json *o, const char *key, const char *def, char *out, char *err, size_t esz, int layer)
{
    const Json *j = jget(o, key);
    const char *s = def;
    if (j && j->t != J_NULL) {
        if (j->t != J_STR || !is_color(j->s)) return ce_fail(err, esz, layer, "'%s' must be a colour like #ff8800", key);
        s = j->s;
    }
    snprintf(out, 8, "%s", s);
    str_lower(out);
    return 0;
}

/* text field: trimmed, no control characters */
static int ce_gettext(const Json *o, const char *key, size_t maxlen, int required, char *out, size_t osz, char *err,
                      size_t esz)
{
    const Json *j = jget(o, key);
    const unsigned char *p;
    out[0] = '\0';
    if (!j || j->t == J_NULL) {
        if (required) return ce_fail(err, esz, 0, "'%s' is required", key);
        return 0;
    }
    if (j->t != J_STR) return ce_fail(err, esz, 0, "'%s' must be text", key);
    snprintf(out, osz, "%s", j->s);
    str_trim(out);
    for (p = (const unsigned char *)out; *p; p++)
        if (*p < 0x20) return ce_fail(err, esz, 0, "'%s' contains control characters", key);
    if (strlen(out) > maxlen) return ce_fail(err, esz, 0, "'%s' is too long (max %zu)", key, maxlen);
    if (required && !out[0]) return ce_fail(err, esz, 0, "'%s' is required", key);
    return 0;
}

static Json *ce_layer(const Json *L, int ln, char *err, size_t esz)
{
    Json *o = jobj();
    const char *s, *tg;
    double v;
    int ti = -1, b = 0;
    char col[8];
    const Json *tj, *cl;
    if (!L || L->t != J_OBJ) { ce_fail(err, esz, ln, "object expected"); goto bad; }
    tj = jget(L, "type");
    if (!tj || tj->t != J_STR || (ti = ce_enum(CE_TYPES, tj->s)) < 0) {
        ce_fail(err, esz, ln, "missing or unknown 'type' (solid, gradient, rainbow, breathe, flash, chase, sparkle, fill, carriage, fire, meteor, scanner, twinkle, candle, heartbeat, lightning, waves, plasma, police, theater, wled)");
        goto bad;
    }
    jset(o, "type", jstr(CE_TYPES[ti]));
#define ENUM(key, tbl, def, var)                                                                                       \
    do {                                                                                                               \
        if (ce_getenum(L, key, tbl, def, &s, err, esz, ln)) goto bad;                                                  \
        var = s;                                                                                                       \
        jset(o, key, jstr(s));                                                                                         \
    } while (0)
#define NUM(key, def, lo, hi)                                                                                          \
    do {                                                                                                               \
        if (ce_getnum(L, key, def, lo, hi, &v, err, esz, ln)) goto bad;                                                \
        jset(o, key, jdbl(v));                                                                                         \
    } while (0)
#define BOOL(key, def)                                                                                                 \
    do {                                                                                                               \
        if (ce_getbool(L, key, def, &b, err, esz, ln)) goto bad;                                                       \
        jset(o, key, jbool(b));                                                                                        \
    } while (0)
    ENUM("target", CE_TARGETS, "all", tg);
    ENUM("drive", CE_DRIVES, ti == CT_FILL ? "progress" : "time", s);
    ENUM("link", CE_LINKS, "same", s);
    ENUM("blend", CE_BLENDS, "replace", s);
    ENUM("axis", CE_AXES, !strcmp(tg, "y") ? "y" : "x", s);
    NUM("opacity", 100.0, 0.0, 100.0);
    NUM("brightness", 100.0, 0.0, 100.0);
    NUM("speed", CE_D_SPEED[ti], 0.0, 10.0);
    NUM("width", CE_D_WIDTH[ti], 1.0, 200.0);
    NUM("scale", 1.0, 0.1, 20.0);
    if (ce_getnum(L, "period_s", CE_D_PERIOD[ti], 0.0, 60.0, &v, err, esz, ln)) goto bad;
    if (v > 0.0 && v < 0.2) v = 0.2;
    jset(o, "period_s", jdbl(v));
    NUM("hz", 2.5, 0.1, 20.0);
    NUM("duty", 50.0, 1.0, 99.0);
    NUM("density", 15.0, 1.0, 100.0);
    NUM("floor", 15.0, 0.0, 100.0);
    if (ce_getnum(L, "count", 1.0, 1.0, 16.0, &v, err, esz, ln)) goto bad;
    jset(o, "count", jint((long long)(v + 0.5)));
    BOOL("reverse", 0);
    BOOL("bounce", 0);
    NUM("sx", 128.0, 0.0, 255.0);
    NUM("ix", 128.0, 0.0, 255.0);
#undef ENUM
#undef NUM
#undef BOOL
    if (ti == CT_WLED) {   /* WLED-style effect name */
        const Json *fj = jget(L, "fx");
        if (!fj || fj->t != J_STR || ce_enum(CE_WFX, fj->s) < 0) { ce_fail(err, esz, ln, "unknown WLED effect 'fx'"); goto bad; }
        jset(o, "fx", jstr(fj->s));
    }
    if (ce_getcolor(L, "color", "#ffffff", col, err, esz, ln)) goto bad;
    jset(o, "color", jstr(col));
    cl = jget(L, "colors");
    {
        Json *arr = jarr();
        if (!cl || cl->t == J_NULL) {
            jpush(arr, jstr("#ff0000"));
            jpush(arr, jstr("#0000ff"));
        } else if (cl->t != J_ARR || cl->len < 1 || cl->len > 6) {
            json_free(arr);
            ce_fail(err, esz, ln, "'colors' must be a list of 1 to 6 colours");
            goto bad;
        } else {
            size_t k;
            for (k = 0; k < cl->len; k++) {
                const Json *c = cl->items[k];
                if (c->t != J_STR || !is_color(c->s)) {
                    json_free(arr);
                    ce_fail(err, esz, ln, "'colors' must contain colours like #ff8800");
                    goto bad;
                }
                snprintf(col, sizeof(col), "%s", c->s);
                str_lower(col);
                jpush(arr, jstr(col));
            }
        }
        jset(o, "colors", arr);
    }
    return o;
bad:
    json_free(o);
    return NULL;
}

/* Validates and canonicalises an effect. Returns a new Json or NULL (err filled). */
static Json *effect_validate(const Json *raw, char *err, size_t esz)
{
    Json *o = NULL, *layers = NULL, *uses = NULL;
    const Json *lj, *fj;
    char text[220];
    double v;
    size_t k;
    int has_progress = 0, has_carriage = 0, has_segments = 0;
    err[0] = '\0';
    if (!raw || raw->t != J_OBJ) { ce_fail(err, esz, 0, "object expected"); return NULL; }
    fj = jget(raw, "format");
    if (fj && fj->t != J_NULL && (fj->t != J_STR || strcmp(fj->s, CE_FORMAT) != 0)) {
        ce_fail(err, esz, 0, "unsupported format (expected \"%s\")", CE_FORMAT);
        return NULL;
    }
    o = jobj();
    jset(o, "format", jstr(CE_FORMAT));
    if (ce_gettext(raw, "name", 60, 1, text, sizeof(text), err, esz)) goto bad;
    jset(o, "name", jstr(text));
    if (ce_gettext(raw, "author", 40, 0, text, sizeof(text), err, esz)) goto bad;
    jset(o, "author", jstr(text));
    {   /* where the effect is listed: builtin, wled (shipped with the plugin) or custom (made / shared by users) */
        const Json *pj = jget(raw, "position");
        const char *pos = "custom";
        if (pj && pj->t == J_STR && (!strcmp(pj->s, "builtin") || !strcmp(pj->s, "wled") || !strcmp(pj->s, "custom"))) pos = pj->s;
        jset(o, "position", jstr(pos));
    }
    if (ce_gettext(raw, "description", 200, 0, text, sizeof(text), err, esz)) goto bad;
    jset(o, "description", jstr(text));
    if (ce_getnum(raw, "duration_s", 6.0, 0.5, 600.0, &v, err, esz, 0)) goto bad;
    jset(o, "duration_s", jdbl(v));
    lj = jget(raw, "layers");
    if (!lj || lj->t != J_ARR || lj->len < 1) { ce_fail(err, esz, 0, "'layers' must be a list with at least 1 layer"); goto bad; }
    if (lj->len > CE_MAX_LAYERS) { ce_fail(err, esz, 0, "too many layers (max %d)", CE_MAX_LAYERS); goto bad; }
    layers = jarr();
    for (k = 0; k < lj->len; k++) {
        Json *l = ce_layer(lj->items[k], (int)k + 1, err, esz);
        if (!l) goto bad;
        if (!strcmp(gs(l, "drive"), "progress")) has_progress = 1;
        if (!strcmp(gs(l, "type"), "carriage")) has_carriage = 1;
        if (strcmp(gs(l, "target"), "all") != 0) has_segments = 1;
        jpush(layers, l);
    }
    jset(o, "layers", layers);
    layers = NULL;
    uses = jarr();
    if (has_progress) jpush(uses, jstr("progress"));
    if (has_carriage) jpush(uses, jstr("carriage"));
    if (has_segments) jpush(uses, jstr("segments"));
    jset(o, "uses", uses);
    return o;
bad:
    json_free(layers);
    json_free(o);
    return NULL;
}

static int ce_uses(const Json *ef, const char *what)
{
    const Json *u = ef ? jget(ef, "uses") : NULL;
    size_t k;
    for (k = 0; u && u->t == J_ARR && k < u->len; k++)
        if (u->items[k]->t == J_STR && !strcmp(u->items[k]->s, what)) return 1;
    return 0;
}

/* ----- files: "b:<name>" = shipped with the plugin (read only), "u:<name>" = user effects */

static int eid_valid(const char *s)
{
    size_t n = strlen(s), k;
    if (n < 1 || n > 40) return 0;
    for (k = 0; k < n; k++)
        if (!((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= '0' && s[k] <= '9') || s[k] == '_' || s[k] == '-')) return 0;
    return 1;
}

static int eid_path(const char *id, char *path, size_t sz, int *builtin)
{
    const char *dir;
    if (!id || strlen(id) < 3 || id[1] != ':' || !eid_valid(id + 2)) return 0;
    if (id[0] == 'b') { dir = EFF_BUILTIN; *builtin = 1; }
    else if (id[0] == 'u') { dir = EFF_USER; *builtin = 0; }
    else return 0;
    if (!dir[0]) return 0;
    snprintf(path, sz, "%s/%s.json", dir, id + 2);
    return 1;
}

static Json *effect_load(const char *id, char *err, size_t esz)
{
    char path[760];
    int builtin;
    size_t n;
    char *txt;
    Json *raw, *ef;
    if (!eid_path(id, path, sizeof(path), &builtin)) { snprintf(err, esz, "invalid effect id"); return NULL; }
    txt = read_file(path, &n, CE_MAX_BYTES);
    if (!txt) { snprintf(err, esz, "effect not found"); return NULL; }
    raw = json_parse(txt, n, err, esz);
    free(txt);
    if (!raw) { if (!err[0]) snprintf(err, esz, "invalid JSON"); return NULL; }
    ef = effect_validate(raw, err, esz);
    json_free(raw);
    return ef;
}

/* caller holds G. Reloads the effect selected by each state ("states.<s>.custom"). */
static void custom_reload(void)
{
    int k;
    for (k = 0; k < CE_NSTATES; k++) {
        char path[64], err[200];
        const char *id;
        json_free(CE[k]);
        CE[k] = NULL;
        snprintf(path, sizeof(path), "states.%s", CE_STATES[k]);
        id = gs(cfg_sec(path), "custom");
        if (!id[0]) continue;
        CE[k] = effect_load(id, err, sizeof(err));
        if (!CE[k]) wlog("custom effect '%s' for %s: %s", id, CE_STATES[k], err);
    }
}

/* effect in use for a state (the one under test wins during a test) */
static const Json *custom_for(const char *state)
{
    int k;
    if (E.ov_on && OV_CUSTOM) return OV_CUSTOM;
    for (k = 0; k < CE_NSTATES; k++)
        if (!strcmp(state, CE_STATES[k])) return CE[k];
    return NULL;
}

static int custom_carriage_active(void) { return ce_uses(custom_for(E.state), "carriage"); }

/* ----- rendering */

typedef struct { C3 c; double a; } Px;
typedef struct { double now, p, duration; int has_p; } CCtx;

static Px CE_PX[CE_SCRATCH];
static double ce_cpos[CE_MAX_LAYERS][2];
static int ce_chas[CE_MAX_LAYERS][2];

static unsigned char ce_heat[CE_MAX_LAYERS][2][CE_SCRATCH]; /* fire: heat per pixel */
static double ce_heat_acc[CE_MAX_LAYERS][2];
static unsigned ce_rng = 0x2545F491U;
static unsigned ce_rand8(void) { ce_rng ^= ce_rng << 13; ce_rng ^= ce_rng >> 17; ce_rng ^= ce_rng << 5; return ce_rng & 255; }

static double ce_tri(double x)
{
    x -= floor(x);
    return 1.0 - fabs(2.0 * x - 1.0);
}

static unsigned ce_h32(unsigned x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

static double ce_rnd(unsigned i, unsigned slot, unsigned salt)
{
    return ce_h32(ce_h32(i + 0x9e3779b9U) ^ (slot * 2654435761U) ^ salt) / 4294967296.0;
}

/* smooth value noise in time, per index (0..1) */
static double ce_noise(unsigned i, double t, unsigned salt)
{
    double f = floor(t), u = t - f;
    double a = ce_rnd(i, (unsigned)(long long)f, salt), b = ce_rnd(i, (unsigned)((long long)f + 1), salt);
    u = u * u * (3.0 - 2.0 * u);
    return a + (b - a) * u;
}

/* progress of the state, if it has one */
static int custom_progress(const char *state, const Info *info, double *p)
{
    if (!strcmp(state, "heating") || !strcmp(state, "printing")) { *p = clamp01(info->p); return 1; }
    if (!strcmp(state, "cooldown")) { *p = clamp01(1.0 - info->norm); return 1; }
    return 0;
}

/* phase 0..1 of a layer: state progress, or a time loop */
static double ce_phase(const Json *L, const CCtx *x)
{
    if (!strcmp(gs(L, "drive"), "progress")) {
        double period;
        if (x->has_p) return clamp01(x->p);
        period = gn(L, "period_s");
        if (period <= 0.0) period = x->duration;
        return fmod(x->now / (period > 0.1 ? period : 0.1), 1.0);
    }
    return fmod(x->now * gn(L, "speed"), 1.0);
}

static int ce_stops(const Json *L, C3 *stops)
{
    const Json *cl = jget(L, "colors");
    int cnt = 0;
    size_t k;
    for (k = 0; cl && cl->t == J_ARR && k < cl->len && cnt < 6; k++)
        if (cl->items[k]->t == J_STR) stops[cnt++] = hexc(cl->items[k]->s);
    if (cnt == 0) stops[cnt++] = (C3){255, 255, 255};
    return cnt;
}

#include "wled_fx.inc"

/* Paints one layer into CE_PX[0..cnt). Returns 1 when the layer already applied "flip" itself (carriage). */
static int ce_render_layer(const Json *L, const CCtx *x, int cnt, int li, int sub, int flip, double dt)
{
    int ti = ce_enum(CE_TYPES, gs(L, "type")), i;
    double bri = gn(L, "brightness") / 100.0, width = gn(L, "width");
    C3 color = scalec(hexc(gs(L, "color")), bri), stops[6];
    int ns = ce_stops(L, stops);
    for (i = 0; i < cnt; i++) CE_PX[i] = (Px){{0, 0, 0}, 0.0};
    switch (ti) {
    case CT_SOLID:
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){color, 1.0};
        break;
    case CT_GRADIENT: {
        double scale = gn(L, "scale"), scroll = x->now * gn(L, "speed");
        for (i = 0; i < cnt; i++) {
            double t = (i + 0.5) / cnt * scale + scroll, pos;
            pos = (scale <= 1.0 && gn(L, "speed") == 0.0) ? clamp01(t) : ce_tri(t);
            CE_PX[i] = (Px){scalec(gradient(stops, ns, pos), bri), 1.0};
        }
        break;
    }
    case CT_RAINBOW: {
        double scale = gn(L, "scale"), scroll = x->now * gn(L, "speed");
        for (i = 0; i < cnt; i++) {
            double h = fmod((double)i / cnt * scale + scroll, 1.0);
            C3 c = hsv1(h < 0 ? h + 1.0 : h);
            CE_PX[i] = (Px){(C3){c.r * 255 * bri, c.g * 255 * bri, c.b * 255 * bri}, 1.0};
        }
        break;
    }
    case CT_BREATHE: {
        double level;
        if (!strcmp(gs(L, "drive"), "progress")) level = ce_phase(L, x);
        else {
            double period = gn(L, "period_s"), fl = gn(L, "floor") / 100.0;
            double wave = 0.5 - 0.5 * cos(2.0 * M_PI * x->now / (period > 0.2 ? period : 2.0));
            level = fl + (1.0 - fl) * wave;
        }
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){scalec(color, level), 1.0};
        break;
    }
    case CT_FLASH: {
        int on = fmod(x->now * gn(L, "hz"), 1.0) < gn(L, "duty") / 100.0;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){color, on ? 1.0 : 0.0};
        break;
    }
    case CT_CHASE: {
        double raw = ce_phase(L, x), sigma = width / 2.5 > 0.5 ? width / 2.5 : 0.5;
        int heads = (int)gn(L, "count"), bounce = gb(L, "bounce"), h;
        if (heads < 1) heads = 1;
        for (i = 0; i < cnt; i++) {
            double best = 0.0, bd = 1e9;
            for (h = 0; h < heads; h++) {
                double ph = fmod(raw + (double)h / heads, 1.0), pos, d, k;
                if (bounce) pos = ce_tri(ph) * (cnt - 1 > 0 ? cnt - 1 : 0);
                else pos = ph * cnt;
                d = fabs(i - pos);
                if (!bounce && d > cnt / 2.0) d = cnt - d;
                k = exp(-0.5 * (d / sigma) * (d / sigma));
                if (k > best) { best = k; bd = d; }
            }
            CE_PX[i] = (Px){scalec(gradient(stops, ns, clamp01(bd / width)), bri), best};
        }
        break;
    }
    case CT_SPARKLE: {
        double rate = gn(L, "speed") * 8.0, dens = gn(L, "density") / 100.0, slotf, frac;
        unsigned slot;
        if (rate < 0.5) rate = 0.5;
        slotf = floor(x->now * rate);
        frac = x->now * rate - slotf;
        slot = (unsigned)fmod(slotf, 4294967296.0);
        for (i = 0; i < cnt; i++) {
            double r = ce_rnd((unsigned)i, slot, 0x5bd1e995U);
            if (r < dens) {
                double pick = ce_rnd((unsigned)i, slot, 0x1b873593U);
                CE_PX[i] = (Px){scalec(gradient(stops, ns, pick), bri), sin(M_PI * frac)};
            }
        }
        break;
    }
    case CT_FILL: {
        double lit = ce_phase(L, x) * cnt;
        for (i = 0; i < cnt; i++)
            CE_PX[i] = (Px){scalec(gradient(stops, ns, (i + 0.5) / cnt), bri), clamp01(lit - i)};
        break;
    }
    case CT_FIRE: {   /* heat simulation: sparks at the start, heat rises and cools */
        double steps;
        int k, spark = (int)(gn(L, "density") * 2.55), cool = 30 + (int)(gn(L, "floor") * 1.5);
        unsigned char *h = ce_heat[li][sub & 1];
        if (cnt > CE_SCRATCH) cnt = CE_SCRATCH;
        ce_heat_acc[li][sub & 1] += (dt > 0 && dt < 0.5 ? dt : 0.02) * 50.0 * (gn(L, "speed") > 0 ? gn(L, "speed") : 1.0);
        steps = floor(ce_heat_acc[li][sub & 1]);
        ce_heat_acc[li][sub & 1] -= steps;
        if (steps > 6) steps = 6;
        while (steps-- > 0) {
            int c2 = (cool * 10) / (cnt > 0 ? cnt : 1) + 2;
            for (k = 0; k < cnt; k++) { int v = h[k] - (int)(ce_rand8() % (unsigned)c2); h[k] = (unsigned char)(v < 0 ? 0 : v); }
            for (k = cnt - 1; k >= 2; k--) h[k] = (unsigned char)((h[k - 1] + h[k - 2] + h[k - 2]) / 3);
            if ((int)ce_rand8() < spark) {
                int y = (int)(ce_rand8() % (unsigned)(cnt < 7 ? (cnt > 0 ? cnt : 1) : 7)), v = h[y] + 160 + (int)(ce_rand8() % 96);
                h[y] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
        for (i = 0; i < cnt; i++) {
            double t = h[i] / 255.0;
            CE_PX[i] = (Px){scalec(gradient(stops, ns, t), bri), t < 0.02 ? 0.0 : 1.0};
        }
        break;
    }
    case CT_METEOR: {   /* bright head with a flickering, fading tail */
        double ph = ce_phase(L, x), pos = gb(L, "bounce") ? ce_tri(ph) * (cnt - 1 > 0 ? cnt - 1 : 0) : ph * cnt;
        int dir = gb(L, "bounce") ? (fmod(ph, 1.0) < 0.5 ? 1 : -1) : 1;
        for (i = 0; i < cnt; i++) {
            double d = (pos - i) * dir;
            if (!gb(L, "bounce") && d < 0) d += cnt;
            if (d >= 0 && d <= width) {
                double k = pow(1.0 - d / width, 1.6) * (d < 1.0 ? 1.0 : 0.55 + 0.45 * ce_noise((unsigned)i, x->now * 9.0, 0x3c6ef372U));
                CE_PX[i] = (Px){scalec(gradient(stops, ns, d / width), bri), k};
            }
        }
        break;
    }
    case CT_SCANNER: {   /* bouncing eye with a trail (one or two eyes) */
        double ph = ce_phase(L, x), pos = ce_tri(ph) * (cnt - 1 > 0 ? cnt - 1 : 0);
        int dir = fmod(ph, 1.0) < 0.5 ? 1 : -1, eyes = (int)gn(L, "count") >= 2 ? 2 : 1, e;
        for (e = 0; e < eyes; e++) {
            double p = e ? (cnt - 1) - pos : pos;
            int dd = e ? -dir : dir;
            for (i = 0; i < cnt; i++) {
                double d = (p - i) * dd, k;
                if (d < -0.5 || d > width) continue;
                k = d < 0.5 ? 1.0 : exp(-3.0 * d / width);
                if (k > CE_PX[i].a) CE_PX[i] = (Px){scalec(gradient(stops, ns, clamp01(d / width)), bri), k};
            }
        }
        break;
    }
    case CT_TWINKLE: {   /* pixels softly fade in and out at random */
        double dens = gn(L, "density") / 100.0, sp = gn(L, "speed") > 0 ? gn(L, "speed") : 0.5;
        for (i = 0; i < cnt; i++) {
            double rate = sp * (0.6 + 0.8 * ce_rnd((unsigned)i, 7, 0x85ebca6bU)), t = x->now * rate + ce_rnd((unsigned)i, 3, 0xc2b2ae35U) * 7.0;
            double cyc = floor(t), fr = t - cyc;
            unsigned c = (unsigned)(long long)cyc;
            if (ce_rnd((unsigned)i, c, 0x27d4eb2fU) < dens) {
                double lv = sin(M_PI * fr);
                CE_PX[i] = (Px){scalec(gradient(stops, ns, ce_rnd((unsigned)i, c, 0x165667b1U)), bri), lv * lv};
            }
        }
        break;
    }
    case CT_CANDLE: {   /* warm flicker, a little different on every pixel */
        double sp = gn(L, "speed") > 0 ? gn(L, "speed") : 1.0, g = 0.65 * ce_noise(0, x->now * 3.0 * sp, 0x9e3779b1U) + 0.35 * ce_noise(1, x->now * 11.0 * sp, 0x7f4a7c15U);
        double fl = gn(L, "floor") / 100.0;
        for (i = 0; i < cnt; i++) {
            double l = g * (0.85 + 0.15 * ce_noise((unsigned)i + 9, x->now * 5.0 * sp, 0x94d049bbU));
            CE_PX[i] = (Px){scalec(color, fl + (1.0 - fl) * l), 1.0};
        }
        break;
    }
    case CT_HEARTBEAT: {   /* "lub-dub" double pulse */
        double per = gn(L, "period_s") > 0.2 ? gn(L, "period_s") : 1.2, t = fmod(x->now / per, 1.0), fl = gn(L, "floor") / 100.0;
        double p1 = exp(-pow((t - 0.06) / 0.045, 2)), p2 = 0.75 * exp(-pow((t - 0.26) / 0.06, 2)), l = p1 > p2 ? p1 : p2;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){scalec(color, fl + (1.0 - fl) * l), 1.0};
        break;
    }
    case CT_LIGHTNING: {   /* random bursts of short flashes on a part of the strip */
        double rate = 6.0, sl = floor(x->now * rate), fr = x->now * rate - sl, dens = gn(L, "density") / 100.0;
        unsigned slot = (unsigned)(long long)sl;
        if (ce_rnd(0, slot, 0xa511e9b3U) < dens * 0.35) {
            int a = (int)(ce_rnd(1, slot, 0x63d83595U) * cnt), len = (int)(cnt * (0.25 + 0.75 * ce_rnd(2, slot, 0x2c1b3c6dU)));
            double k = (0.5 + 0.5 * ce_rnd(3, slot, 0x297a2d39U)) * exp(-fr * 5.0) * (fr < 0.45 || fr > 0.6 ? 1.0 : 0.2);
            for (i = 0; i < len; i++) CE_PX[(a + i) % (cnt > 0 ? cnt : 1)] = (Px){color, k};
        }
        break;
    }
    case CT_WAVES: {   /* moving sine waves of light */
        double sc = gn(L, "scale"), sp = gn(L, "speed");
        for (i = 0; i < cnt; i++) {
            double w = 0.5 + 0.5 * sin(2.0 * M_PI * ((double)i / (cnt > 0 ? cnt : 1) * sc - x->now * sp));
            CE_PX[i] = (Px){scalec(gradient(stops, ns, (i + 0.5) / cnt), bri), w * w};
        }
        break;
    }
    case CT_PLASMA: {   /* overlapping sines mapped on the colours */
        double sc = gn(L, "scale"), sp = gn(L, "speed") * 2.0 * M_PI;
        for (i = 0; i < cnt; i++) {
            double u = (double)i / (cnt > 0 ? cnt : 1) * sc * 2.0 * M_PI;
            double v = sin(u * 1.0 + x->now * sp) + sin(u * 1.7 - x->now * sp * 0.6) + sin(u * 0.6 + x->now * sp * 1.3 + 1.0);
            CE_PX[i] = (Px){scalec(gradient(stops, ns, (v + 3.0) / 6.0), bri), 1.0};
        }
        break;
    }
    case CT_POLICE: {   /* two halves, double strobe each, alternating */
        double t = fmod(x->now * gn(L, "hz") * 0.5, 1.0);
        int a = (t < 0.08) || (t >= 0.16 && t < 0.24), b = (t >= 0.5 && t < 0.58) || (t >= 0.66 && t < 0.74);
        C3 c1 = scalec(stops[0], bri), c2 = scalec(stops[ns > 1 ? 1 : 0], bri);
        for (i = 0; i < cnt; i++) {
            int first = i < cnt / 2;
            CE_PX[i] = (Px){first ? c1 : c2, (first ? a : b) ? 1.0 : 0.0};
        }
        break;
    }
    case CT_THEATER: {   /* every Nth pixel lit, marching */
        int gap = (int)gn(L, "count"), off;
        if (gap < 2) gap = 3;
        off = (int)fmod(floor(x->now * gn(L, "speed") * 8.0), (double)gap);
        for (i = 0; i < cnt; i++)
            if ((i + off) % gap == 0) CE_PX[i] = (Px){scalec(gradient(stops, ns, (i + 0.5) / cnt), bri), 1.0};
        break;
    }
    case CT_WLED:
        wf_render(L, x, cnt, bri, stops, ns);
        break;
    case CT_CARRIAGE: {
        const Json *pr = cfg_sec("states.printing");
        int axis = !strcmp(gs(L, "axis"), "y");
        double u, target, pos, sigma = width / 2.5 > 0.5 ? width / 2.5 : 0.5;
        if (E.ov_on && !E.ov.fixed) {
            u = 0.5 - 0.5 * cos(2.0 * M_PI * x->now / (axis ? 4.3 : 6.0));
        } else u = carriage_u(x->now, &E.status, pr, axis ? "y" : "x", 0);
        if (flip) u = 1.0 - u;
        target = u * (cnt - 1 > 0 ? cnt - 1 : 0);
        pos = smooth(ce_cpos[li][sub], ce_chas[li][sub], target, dt);
        ce_cpos[li][sub] = pos;
        ce_chas[li][sub] = 1;
        for (i = 0; i < cnt; i++) {
            double d = (i - pos) / sigma;
            CE_PX[i] = (Px){color, exp(-0.5 * d * d)};
        }
        return 1;
    }
    }
    return 0;
}

/* Draws the effect selected for `state`. Returns 1 and fills *out, or 0 to let the built-in effect draw. */
static int custom_draw(const char *state, const Info *info, double now, double dt, int n, Frame *out)
{
    const Json *ef = custom_for(state), *layers, *pr, *st;
    CCtx x;
    Frame f;
    size_t li;
    int seg_on, rx, ry;
    char path[64];
    double level = 1.0;
    if (!ef) return 0;
    layers = jget(ef, "layers");
    if (!layers || layers->t != J_ARR) return 0;
    x.now = (E.ov_on && OV_CUSTOM) || (E.ov_on && !strcmp(E.ov.state, state)) ? now - E.ov.start : now; /* tests start at phase 0 */
    x.duration = gn(ef, "duration_s") > 0 ? gn(ef, "duration_s") : 6.0;
    x.p = 0;
    x.has_p = custom_progress(state, info, &x.p);
    pr = cfg_sec("states.printing");
    seg_on = gb(pr, "segments_enabled");
    rx = gb(pr, "reverse_x");
    ry = gb(pr, "reverse_y");
    f = fnew(n);
    for (li = 0; li < layers->len && li < CE_MAX_LAYERS; li++) {
        const Json *L = layers->items[li];
        int ti = ce_enum(CE_TARGETS, gs(L, "target")), base = gb(L, "reverse"), same = !strcmp(gs(L, "link"), "same");
        int blend = ce_enum(CE_BLENDS, gs(L, "blend"));
        double op = gn(L, "opacity") / 100.0;
        struct { int start, count, flip, sub; } reg[2];
        int nr = 0, r, start, count;
        if (ti <= 0 || !seg_on) {
            reg[nr].start = 0; reg[nr].count = n; reg[nr].flip = base; reg[nr].sub = 0; nr++;
        } else {
            if ((ti == 1 || ti == 4) && seg_geom(pr, "x1", n, &start, &count)) {
                reg[nr].start = start; reg[nr].count = count; reg[nr].flip = base ^ rx; reg[nr].sub = 0; nr++;
            }
            if (ti == 2 && seg_geom(pr, "y", n, &start, &count)) {
                reg[nr].start = start; reg[nr].count = count; reg[nr].flip = base ^ ry; reg[nr].sub = 0; nr++;
            }
            if ((ti == 3 || ti == 4) && seg_geom(pr, "x2", n, &start, &count)) {
                /* X2 is wired the other way round: "same" keeps X1 and X2 in step on the carriage,
                 * "mirror" runs them in opposite physical directions */
                reg[nr].start = start; reg[nr].count = count; reg[nr].flip = base ^ rx ^ same; reg[nr].sub = 1; nr++;
            }
        }
        for (r = 0; r < nr; r++) {
            int cnt = reg[r].count > CE_SCRATCH ? CE_SCRATCH : reg[r].count, i;
            int applied = ce_render_layer(L, &x, cnt, (int)li, reg[r].sub, reg[r].flip, dt);
            for (i = 0; i < cnt; i++) {
                int j = (!applied && reg[r].flip) ? cnt - 1 - i : i;
                double a = clamp01(CE_PX[i].a * op);
                C3 *d;
                if (a <= 0.0 || reg[r].start + j >= n) continue;
                d = &f.p[reg[r].start + j];
                if (blend == 1) {
                    d->r += CE_PX[i].c.r * a; d->g += CE_PX[i].c.g * a; d->b += CE_PX[i].c.b * a;
                } else if (blend == 2) {
                    *d = mixc(*d, (C3){d->r * CE_PX[i].c.r / 255.0, d->g * CE_PX[i].c.g / 255.0,
                                       d->b * CE_PX[i].c.b / 255.0}, a);
                } else *d = mixc(*d, CE_PX[i].c, a);
            }
        }
    }
    snprintf(path, sizeof(path), "states.%s", state);
    st = cfg_sec(path);
    if (st && jget(st, "brightness")) level = gn(st, "brightness") / 100.0;
    if (level != 1.0) {
        int i;
        for (i = 0; i < f.n; i++) f.p[i] = scalec(f.p[i], level);
    }
    *out = f;
    return 1;
}
