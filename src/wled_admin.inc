/* WLED administration from the plugin: LAN scan, read config, network/mDNS, LED count and boot preset.
 * Everything goes through the official WLED JSON API:
 *   GET  /json/info, /json/cfg, /json/effects
 *   POST /json/cfg   (the whole object read from GET, with only our fields changed)
 *   POST /json/state ({"psave":N} saves the current state as preset N, {"rb":true} reboots)
 * Included by wled.c. */

#include <fcntl.h>

#define BOOT_PRESET 250

static void spawn(void *(*fn)(void *), void *arg, size_t stack);

/* Always talk to WLED by IP: a name (name.local) is resolved once and the IP kept until WLED stops answering.
 * The streaming link already holds the IP of the configured host: reuse it, no second lookup. */
static Resolver WA_RES;
static pthread_once_t WA_RES_ONCE = PTHREAD_ONCE_INIT;
static void wa_res_init(void) { resolver_init(&WA_RES, 60.0); WA_RES.sticky = 1; }
static int wa_resolve(const char *host, char *ip, size_t isz, int *v6)
{
    pthread_once(&WA_RES_ONCE, wa_res_init);
    if (!host || !*host) return -1;
    pthread_mutex_lock(&LINK.res.mu);
    if (!strcmp(LINK.res.host, host) && LINK.res.addr[0]) {
        snprintf(ip, isz, "%s", LINK.res.addr);
        if (v6) *v6 = LINK.res.v6;
        pthread_mutex_unlock(&LINK.res.mu);
        return 0;
    }
    pthread_mutex_unlock(&LINK.res.mu);
    return resolver_get(&WA_RES, host, ip, isz, v6);
}
static void wa_forget(void)
{
    pthread_once(&WA_RES_ONCE, wa_res_init);
    resolver_forget(&WA_RES);
    resolver_forget(&LINK.res);
}

/* ---------- small HTTP helpers on a plain IPv4/host */

static Json *wa_get(const char *host, const char *path, int timeout, char *err, size_t esz)
{
    char ip[64], e2[100];
    int v6 = 0;
    SB u;
    HttpResp r;
    Json *j = NULL;
    if (wa_resolve(host, ip, sizeof(ip), &v6) != 0) {
        snprintf(err, esz, "non trovo %s", host);
        return NULL;
    }
    sb_init(&u);
    link_url(ip, v6, path, &u);
    if (http_request("GET", u.p, NULL, NULL, 0, timeout, 2 * 1024 * 1024, &r) != 0) { snprintf(err, esz, "%s", r.err); wa_forget(); }
    else if (r.status < 200 || r.status >= 300) snprintf(err, esz, "%s: HTTP %d", path, r.status);
    else {
        j = json_parse(r.body ? r.body : "", r.len, e2, sizeof(e2));
        if (!j) snprintf(err, esz, "%s: risposta non valida", path);
    }
    http_resp_free(&r);
    sb_free(&u);
    return j;
}

static int wa_post(const char *host, const char *path, const Json *body, char *err, size_t esz)
{
    char ip[64];
    int v6 = 0, ok;
    SB u;
    HttpResp r;
    size_t n;
    char *txt;
    if (wa_resolve(host, ip, sizeof(ip), &v6) != 0) {
        snprintf(err, esz, "non trovo %s", host);
        return -1;
    }
    txt = json_dump(body, -1, 0, &n);
    sb_init(&u);
    link_url(ip, v6, path, &u);
    ok = http_request("POST", u.p, "Content-Type: application/json\r\n", txt, n, 6, 65536, &r);
    if (ok != 0) { snprintf(err, esz, "%s", r.err); if (strcmp(path, "/json/state") != 0 || !strstr(txt, "\"rb\"")) wa_forget(); }
    else if (r.status < 200 || r.status >= 300) { snprintf(err, esz, "%s: HTTP %d", path, r.status); ok = -1; }
    http_resp_free(&r);
    sb_free(&u);
    free(txt);
    return ok == 0 ? 0 : -1;
}

static int wa_ipv4(const char *s, int out[4])
{
    unsigned a, b, c, d;
    char tail;
    if (!s || sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return -1;
    if (a > 255 || b > 255 || c > 255 || d > 255) return -1;
    out[0] = (int)a; out[1] = (int)b; out[2] = (int)c; out[3] = (int)d;
    return 0;
}

static Json *wa_iparr(const int v[4])
{
    Json *a = jarr();
    int k;
    for (k = 0; k < 4; k++) jpush(a, jint(v[k]));
    return a;
}

static void wa_ipstr(const Json *a, char *out, size_t sz)
{
    long long v[4] = {0, 0, 0, 0};
    size_t k;
    if (a && a->t == J_ARR)
        for (k = 0; k < 4 && k < a->len; k++) jto_int(a->items[k], &v[k]);
    snprintf(out, sz, "%lld.%lld.%lld.%lld", v[0], v[1], v[2], v[3]);
}

static Json *wa_fail(const char *msg)
{
    Json *r = jobj();
    jset(r, "ok", jbool(0));
    jset(r, "error", jstr(msg));
    return r;
}

/* host from the request body, else the configured one */
static void wa_host(const Json *data, char *host, size_t sz)
{
    py_str(jget(data, "host"), host, sz);
    str_trim(host);
    if (!strcmp(host, "None")) host[0] = '\0';
    if (!host[0]) {
        pthread_mutex_lock(&G);
        snprintf(host, sz, "%s", gs(jget(CFG, "wled"), "host"));
        pthread_mutex_unlock(&G);
    }
}

/* first WiFi entry of cfg.nw.ins (WLED 0.14+), NULL if missing */
static Json *wa_wifi0(Json *cfg)
{
    Json *nw = jget(cfg, "nw"), *ins = nw ? jget(nw, "ins") : NULL;
    if (!ins || ins->t != J_ARR || !ins->len || ins->items[0]->t != J_OBJ) return NULL;
    return ins->items[0];
}

/* first LED output of cfg.hw.led.ins, NULL if missing */
static Json *wa_led0(Json *cfg, Json **led_out)
{
    Json *hw = jget(cfg, "hw"), *led = hw ? jget(hw, "led") : NULL, *ins = led ? jget(led, "ins") : NULL;
    if (led_out) *led_out = led;
    if (!ins || ins->t != J_ARR || !ins->len || ins->items[0]->t != J_OBJ) return NULL;
    return ins->items[0];
}

/* ---------- scan: every /24 the printer sits on, port 80 then /json/info */

static Json *wled_scan(void)
{
    uint32_t addrs[8], masks[8];
    int nets = local_ipv4_nets(addrs, masks, 8), k;
    Json *r = jobj(), *list = jarr();
    char seen[8][16];
    int nseen = 0;
    for (k = 0; k < nets; k++) {
        uint32_t base = addrs[k] & 0xFFFFFF00u, self = addrs[k];
        int h, nopen = 0;
        char base_s[16];
        struct pollfd pf[256];
        int idx[256], np = 0, i;
        double t0;
        snprintf(base_s, sizeof(base_s), "%u.%u.%u", base >> 24, (base >> 16) & 255, (base >> 8) & 255);
        {   /* skip duplicate /24 and non-private nets */
            char ip[20];
            int dup = 0, s;
            for (s = 0; s < nseen; s++) if (!strcmp(seen[s], base_s)) dup = 1;
            snprintf(ip, sizeof(ip), "%s.1", base_s);
            if (dup || !is_lan(ip, 0)) continue;
            if (nseen < 8) snprintf(seen[nseen++], sizeof(seen[0]), "%s", base_s);
        }
        for (h = 1; h < 255; h++) {
            struct sockaddr_in sa;
            int fd;
#ifndef OC_TEST_SCAN_SELF
            if ((base | (uint32_t)h) == self) continue;
#else
            (void)self;
#endif
            fd = socket(AF_INET, SOCK_STREAM, 0);
            if (fd < 0) continue;
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
            memset(&sa, 0, sizeof(sa));
            sa.sin_family = AF_INET;
            sa.sin_port = htons(80);
            sa.sin_addr.s_addr = htonl(base | (uint32_t)h);
            if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0 || errno == EINPROGRESS) {
                pf[np].fd = fd; pf[np].events = POLLOUT; pf[np].revents = 0; idx[np] = h; np++;
            } else close(fd);
        }
        {   /* wait up to 1.2 s for connects */
            int open_h[256];
            t0 = mono();
            while (mono() - t0 < 1.2) {
                int left = 0;
                if (poll(pf, (nfds_t)np, 100) < 0) break;
                for (i = 0; i < np; i++) {
                    if (pf[i].fd < 0) continue;
                    if (pf[i].revents & (POLLOUT | POLLERR | POLLHUP)) {
                        int e = 0;
                        socklen_t el = sizeof(e);
                        getsockopt(pf[i].fd, SOL_SOCKET, SO_ERROR, &e, &el);
                        if (e == 0 && (pf[i].revents & POLLOUT)) open_h[nopen++] = idx[i];
                        close(pf[i].fd);
                        pf[i].fd = -1;
                    } else left++;
                }
                if (!left) break;
            }
            for (i = 0; i < np; i++) if (pf[i].fd >= 0) close(pf[i].fd);
            for (i = 0; i < nopen && i < 64; i++) {
                char ip[20], err[120];
                Json *inf;
                snprintf(ip, sizeof(ip), "%s.%d", base_s, open_h[i]);
                inf = wa_get(ip, "/json/info", 2, err, sizeof(err));
                if (inf && inf->t == J_OBJ && (jget(inf, "leds") || !strcmp(jstr_or(inf, "brand", ""), "WLED"))
                    && jget(inf, "ver")) {
                    Json *d = jobj(), *leds = jget(inf, "leds");
                    const Json *cnt = leds && leds->t == J_OBJ ? jget(leds, "count") : NULL;
                    jset(d, "ip", jstr(ip));
                    jset(d, "name", jstr(jstr_or(inf, "name", "")));
                    jset(d, "ver", jstr(jstr_or(inf, "ver", "")));
                    jset(d, "brand", jstr(jstr_or(inf, "brand", "")));
                    jset(d, "mac", jstr(jstr_or(inf, "mac", "")));
                    jset(d, "leds", cnt ? json_dup(cnt) : jint(0));
                    jpush(list, d);
                }
                json_free(inf);
            }
        }
    }
    jset(r, "ok", jbool(1));
    jset(r, "devices", list);
    return r;
}

/* ---------- read: what the WLED tab shows */

static Json *wled_read(const char *host)
{
    char err[200], s[32];
    Json *inf, *cfg, *fx, *r, *w, *led = NULL, *l0, *id, *def;
    if (!host[0]) return wa_fail("nessun WLED scelto");
    inf = wa_get(host, "/json/info", 4, err, sizeof(err));
    if (!inf) return wa_fail(err);
    cfg = wa_get(host, "/json/cfg", 4, err, sizeof(err));
    if (!cfg || cfg->t != J_OBJ) { json_free(inf); json_free(cfg); return wa_fail(err[0] ? err : "/json/cfg non valido"); }
    fx = wa_get(host, "/json/effects", 4, err, sizeof(err));
    r = jobj();
    jset(r, "ok", jbool(1));
    jset(r, "host", jstr(host));
    jset(r, "name", jstr(jstr_or(inf, "name", "")));
    jset(r, "ver", jstr(jstr_or(inf, "ver", "")));
    jset(r, "ip", jstr(jstr_or(inf, "ip", "")));
    jset(r, "mac", jstr(jstr_or(inf, "mac", "")));
    id = jget(cfg, "id");
    jset(r, "mdns", jstr(id ? jstr_or(id, "mdns", "") : ""));
    w = wa_wifi0(cfg);
    if (w) {
        int dhcp;
        wa_ipstr(jget(w, "ip"), s, sizeof(s));
        dhcp = !strcmp(s, "0.0.0.0");
        jset(r, "dhcp", jbool(dhcp));
        jset(r, "static_ip", jstr(dhcp ? "" : s));
        wa_ipstr(jget(w, "gw"), s, sizeof(s));
        jset(r, "gw", jstr(strcmp(s, "0.0.0.0") ? s : ""));
        wa_ipstr(jget(w, "sn"), s, sizeof(s));
        jset(r, "sn", jstr(strcmp(s, "0.0.0.0") ? s : "255.255.255.0"));
        jset(r, "ssid", jstr(jstr_or(w, "ssid", "")));
    } else jset(r, "net_error", jstr("cfg.nw.ins non presente in questa versione di WLED"));
    l0 = wa_led0(cfg, &led);
    if (l0) {
        const Json *pin = jget(l0, "pin");
        jset(r, "led_len", json_dup(jget(l0, "len") ? jget(l0, "len") : jget(led, "total")));
        jset(r, "led_pin", pin && pin->t == J_ARR && pin->len ? json_dup(pin->items[0]) : jnull());
        jset(r, "led_outputs", jint(led && jget(led, "ins") ? (long long)jget(led, "ins")->len : 0));
    } else jset(r, "led_error", jstr("cfg.hw.led.ins non presente in questa versione di WLED"));
    def = jget(cfg, "def");
    jset(r, "boot_preset", def && jget(def, "ps") ? json_dup(jget(def, "ps")) : jint(0));
    jset(r, "boot_is_ours", jbool(def && jget(def, "ps") && gn(def, "ps") == BOOT_PRESET));
    if (fx && fx->t == J_ARR) jset(r, "effects", fx); else { json_free(fx); jset(r, "effects", jarr()); }
    json_free(inf);
    json_free(cfg);
    return r;
}

/* ---------- one shot: network, name, LED count, data pin, boot look; then a single reboot */

static int wa_mdns_ok(const char *s)
{
    size_t n = strlen(s), k;
    if (!n || n > 32 || s[0] == '-' || s[n - 1] == '-') return 0;
    for (k = 0; k < n; k++) if (!(islower((unsigned char)s[k]) || isdigit((unsigned char)s[k]) || s[k] == '-')) return 0;
    return 1;
}

static Json *wled_apply(const Json *data)
{
    char host[300], err[200], mdns[64], ips[40], gws[40], sns[40], newhost[300], col[16];
    int dhcp = jtruthy(jget(data, "dhcp")), ip[4] = {0, 0, 0, 0}, gw[4] = {0, 0, 0, 0}, sn[4] = {255, 255, 255, 0};
    int zero[4] = {0, 0, 0, 0}, rr = 0, gg = 0, bb = 0, bri;
    long long leds = 0, pin = -1, fx = 0, bri_pc = 50;
    Json *cfg, *w, *id, *l0, *led = NULL, *def, *st, *seg, *segs, *cols, *c, *ps, *rb, *r;

    wa_host(data, host, sizeof(host));
    if (!host[0]) return wa_fail("nessun WLED scelto");
    /* --- validate everything before touching WLED */
    py_str(jget(data, "mdns"), mdns, sizeof(mdns));
    str_trim(mdns);
    str_lower(mdns);
    if (!strcmp(mdns, "none")) mdns[0] = '\0';
    if (mdns[0] && !wa_mdns_ok(mdns)) return wa_fail("nome non valido: solo a-z, 0-9 e trattino, max 32");
    py_str(jget(data, "ip"), ips, sizeof(ips));
    py_str(jget(data, "gw"), gws, sizeof(gws));
    py_str(jget(data, "sn"), sns, sizeof(sns));
    if (!dhcp) {
        if (wa_ipv4(str_trim(ips), ip) != 0 || wa_ipv4(str_trim(gws), gw) != 0 || wa_ipv4(str_trim(sns), sn) != 0)
            return wa_fail("IP, gateway e subnet devono essere nel formato 192.168.1.50");
        if (!is_lan(ips, 0)) return wa_fail("l'IP deve essere di una rete locale");
    }
    if (jget(data, "leds") && jto_int(jget(data, "leds"), &leds) != 0) leds = 0;
    if (jget(data, "pin") && jto_int(jget(data, "pin"), &pin) != 0) pin = -1;
    if (jget(data, "fx")) jto_int(jget(data, "fx"), &fx);
    if (jget(data, "bri")) jto_int(jget(data, "bri"), &bri_pc);
    py_str(jget(data, "color"), col, sizeof(col));
    if (!is_color(col) || sscanf(col + 1, "%2x%2x%2x", &rr, &gg, &bb) != 3) return wa_fail("colore non valido");
    if (leds < 0 || leds > 2000) return wa_fail("numero LED fuori limite (1-2000)");
    if (pin > 48) return wa_fail("pin non valido (0-48)");
    if (fx < 0 || fx > 255) return wa_fail("effetto non valido");
    bri_pc = bri_pc < 1 ? 1 : bri_pc > 100 ? 100 : bri_pc;
    bri = (int)(bri_pc * 255 / 100);

    cfg = wa_get(host, "/json/cfg", 4, err, sizeof(err));
    if (!cfg || cfg->t != J_OBJ) { json_free(cfg); return wa_fail(err[0] ? err : "/json/cfg non valido"); }
    w = wa_wifi0(cfg);
    if (!w) { json_free(cfg); return wa_fail("questa versione di WLED non ha cfg.nw.ins: rete non modificabile"); }
    l0 = wa_led0(cfg, &led);
    if ((leds > 0 || pin >= 0) && !l0) { json_free(cfg); return wa_fail("questa versione di WLED non ha cfg.hw.led.ins"); }

    /* --- 1) look now, saved as boot preset (before the reboot) */
    st = jobj();
    jset(st, "live", jbool(0));      /* WLED ignores psave while it is in realtime (our UDP stream) */
    jset(st, "on", jbool(1));
    jset(st, "bri", jint(bri));
    jset(st, "transition", jint(0));
    segs = jarr();
    seg = jobj();
    jset(seg, "id", jint(0));
    jset(seg, "fx", jint(fx));
    cols = jarr();
    c = jarr(); jpush(c, jint(rr)); jpush(c, jint(gg)); jpush(c, jint(bb)); jpush(cols, c);
    c = jarr(); jpush(c, jint(0)); jpush(c, jint(0)); jpush(c, jint(0)); jpush(cols, c);
    c = jarr(); jpush(c, jint(0)); jpush(c, jint(0)); jpush(c, jint(0)); jpush(cols, c);
    jset(seg, "col", cols);
    jpush(segs, seg);
    jset(st, "seg", segs);
    if (wa_post(host, "/json/state", st, err, sizeof(err)) != 0) { json_free(st); json_free(cfg); return wa_fail(err); }
    json_free(st);
    usleep(300 * 1000);
    ps = jobj();
    jset(ps, "live", jbool(0));      /* the stream may have put WLED back in realtime meanwhile */
    jset(ps, "psave", jint(BOOT_PRESET));
    jset(ps, "n", jstr("OpenCreator boot"));
    jset(ps, "ib", jbool(1));
    jset(ps, "sb", jbool(0));
    if (wa_post(host, "/json/state", ps, err, sizeof(err)) != 0) { json_free(ps); json_free(cfg); return wa_fail(err); }
    json_free(ps);
    usleep(300 * 1000);

    /* --- 2) config: network, name, LEDs, pin, boot preset */
    jset(w, "ip", wa_iparr(dhcp ? zero : ip));
    jset(w, "gw", wa_iparr(dhcp ? zero : gw));
    jset(w, "sn", wa_iparr(dhcp ? (int[4]){255, 255, 255, 0} : sn));
    if (mdns[0]) {
        id = jget(cfg, "id");
        if (!id || id->t != J_OBJ) { id = jobj(); jset(cfg, "id", id); }
        jset(id, "mdns", jstr(mdns));
    }
    if (l0 && leds > 0) {
        jset(l0, "len", jint(leds));
        if (led && jget(led, "total") && jget(led, "ins")->len == 1) jset(led, "total", jint(leds));
    }
    if (l0 && pin >= 0) {
        Json *pa = jget(l0, "pin");
        if (pa && pa->t == J_ARR && pa->len) { json_free(pa->items[0]); pa->items[0] = jint(pin); }
        else { pa = jarr(); jpush(pa, jint(pin)); jset(l0, "pin", pa); }
    }
    def = jget(cfg, "def");
    if (!def || def->t != J_OBJ) { def = jobj(); jset(cfg, "def", def); }
    jset(def, "ps", jint(BOOT_PRESET));
    jset(def, "on", jbool(1));
    jset(def, "bri", jint(bri));
    {   /* brightness is handled by oc-wled: WLED automatic brightness limiter off (max current 0, global and per
           output, as WLED itself does when the box is unticked) and global brightness factor 100 % */
        Json *light;
        if (led && led->t == J_OBJ) {
            Json *ins = jget(led, "ins");
            size_t k;
            jset(led, "maxpwr", jint(0));
            if (ins && ins->t == J_ARR)
                for (k = 0; k < ins->len; k++)
                    if (ins->items[k]->t == J_OBJ) jset(ins->items[k], "maxpwr", jint(0));
        }
        light = jget(cfg, "light");
        if (!light || light->t != J_OBJ) { light = jobj(); jset(cfg, "light", light); }
        jset(light, "scale-bri", jint(100));
    }
    if (wa_post(host, "/json/cfg", cfg, err, sizeof(err)) != 0) { json_free(cfg); return wa_fail(err); }
    json_free(cfg);

    /* --- 3) single reboot */
    usleep(500 * 1000);
    rb = jobj();
    jset(rb, "rb", jbool(1));
    wa_post(host, "/json/state", rb, err, sizeof(err));   /* WLED may drop the connection while rebooting */
    json_free(rb);

    if (!dhcp) snprintf(newhost, sizeof(newhost), "%s", ips);
    else if (mdns[0]) snprintf(newhost, sizeof(newhost), "%s.local", mdns);
    else snprintf(newhost, sizeof(newhost), "%s", host);
    {   /* plugin follows the new address and remembers the boot look */
        Json *nw, *wl;
        pthread_mutex_lock(&G);
        nw = json_dup(CFG);
        pthread_mutex_unlock(&G);
        wl = jget(nw, "wled");
        if (wl) {
            jset(wl, "host", jstr(newhost));
            jset(wl, "boot_effect", jint(fx));
            jset(wl, "boot_color", jstr(col));
            jset(wl, "boot_brightness", jint(bri_pc));
        }
        daemon_set_config(nw);
        json_free(nw);
    }
    wlog("WLED applied: %s, mDNS \"%s\", %lld LED, pin %lld, boot fx %lld %s %lld%%; rebooting, plugin host -> %s",
         dhcp ? "DHCP" : ips, mdns, leds, pin, fx, col, bri_pc, newhost);
    r = jobj();
    jset(r, "ok", jbool(1));
    jset(r, "host", jstr(newhost));
    return r;
}

/* ---------- boot look only (no network/LED changes, no reboot): effect + colour + brightness saved as WLED boot preset */
static Json *wled_bootlook(const Json *data)
{
    char host[300], err[200], col[16];
    int rr = 0, gg = 0, bb = 0, bri;
    long long fx = 0, bri_pc = 50;
    Json *st, *segs, *seg, *cols, *c, *cf, *def, *r;

    wa_host(data, host, sizeof(host));
    if (!host[0]) return wa_fail("nessun WLED scelto");
    if (jget(data, "fx")) jto_int(jget(data, "fx"), &fx);
    if (jget(data, "bri")) jto_int(jget(data, "bri"), &bri_pc);
    py_str(jget(data, "color"), col, sizeof(col));
    if (!is_color(col) || sscanf(col + 1, "%2x%2x%2x", &rr, &gg, &bb) != 3) return wa_fail("colore non valido");
    if (fx < 0 || fx > 255) return wa_fail("effetto non valido");
    bri_pc = bri_pc < 1 ? 1 : bri_pc > 100 ? 100 : bri_pc;
    bri = (int)(bri_pc * 255 / 100);

    /* one request: leave realtime (WLED ignores psave while our UDP stream is on), set the look, save it as preset */
    st = jobj();
    jset(st, "live", jbool(0));
    jset(st, "on", jbool(1));
    jset(st, "bri", jint(bri));
    jset(st, "transition", jint(0));
    segs = jarr();
    seg = jobj();
    jset(seg, "id", jint(0));
    jset(seg, "fx", jint(fx));
    cols = jarr();
    c = jarr(); jpush(c, jint(rr)); jpush(c, jint(gg)); jpush(c, jint(bb)); jpush(cols, c);
    c = jarr(); jpush(c, jint(0)); jpush(c, jint(0)); jpush(c, jint(0)); jpush(cols, c);
    c = jarr(); jpush(c, jint(0)); jpush(c, jint(0)); jpush(c, jint(0)); jpush(cols, c);
    jset(seg, "col", cols);
    jpush(segs, seg);
    jset(st, "seg", segs);
    jset(st, "psave", jint(BOOT_PRESET));
    jset(st, "n", jstr("OpenCreator boot"));
    jset(st, "ib", jbool(1));
    jset(st, "sb", jbool(0));
    if (wa_post(host, "/json/state", st, err, sizeof(err)) != 0) { json_free(st); return wa_fail(err); }
    json_free(st);
    usleep(500 * 1000);

    /* boot preset = ours */
    cf = jobj();
    def = jobj();
    jset(def, "ps", jint(BOOT_PRESET));
    jset(def, "on", jbool(1));
    jset(def, "bri", jint(bri));
    jset(cf, "def", def);
    if (wa_post(host, "/json/cfg", cf, err, sizeof(err)) != 0) { json_free(cf); return wa_fail(err); }
    json_free(cf);

    {   /* remember the look in the plugin config */
        Json *nw, *wl;
        pthread_mutex_lock(&G);
        nw = json_dup(CFG);
        pthread_mutex_unlock(&G);
        wl = jget(nw, "wled");
        if (wl) {
            jset(wl, "boot_effect", jint(fx));
            jset(wl, "boot_color", jstr(col));
            jset(wl, "boot_brightness", jint(bri_pc));
        }
        daemon_set_config(nw);
        json_free(nw);
    }
    wlog("WLED boot look saved: fx %lld %s %lld%% (preset %d, boot preset set)", fx, col, bri_pc, BOOT_PRESET);
    r = jobj();
    jset(r, "ok", jbool(1));
    return r;
}

/* ---------- effect preview on the real strip: pause plugin streaming, show the look, read colours back */

/* full-strip colours (hex RRGGBB...) -> plugin frame coordinates (offset, reverse, plugin LED count),
   so the C preview (X1 / Y / X2) shows each colour on the right side. Takes ownership of all. */
static void wl_prev_store(char *all)
{
    char *m;
    const Json *wc;
    long off, cnt, tot, i;
    int rev;
    pthread_mutex_lock(&G);
    wc = jget(CFG, "wled");
    off = (long)gn(wc, "offset");
    cnt = engine_n();
    tot = (long)(strlen(all) / 6);
    rev = gb(wc, "reverse");
    if (off < 0) off = 0;
    m = malloc((size_t)cnt * 6 + 1);
    for (i = 0; i < cnt; i++) {
        long src = off + (rev ? cnt - 1 - i : i);
        memcpy(m + i * 6, src < tot ? all + src * 6 : "000000", 6);
    }
    m[cnt * 6] = '\0';
    for (i = 0; m[i]; i++) m[i] = (char)tolower((unsigned char)m[i]);
    free(wl_prev_hex);
    wl_prev_hex = m;
    pthread_mutex_unlock(&G);
    free(all);
}

static double wl_prev_left(void)
{
    double u;
    pthread_mutex_lock(&G);
    u = wl_prev_until;
    pthread_mutex_unlock(&G);
    return stopping ? 0 : u - mono();
}

static int ws_full_write(int fd, const unsigned char *b, size_t n)
{
    while (n) {
        ssize_t w = send(fd, b, n, MSG_NOSIGNAL);
        if (w <= 0) return -1;
        b += w;
        n -= (size_t)w;
    }
    return 0;
}

static int ws_full_read(int fd, unsigned char *b, size_t n)
{
    while (n) {
        ssize_t r = recv(fd, b, n, 0);
        if (r <= 0) return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}

/* client -> server frames must be masked */
static int ws_send(int fd, int opcode, const char *data, size_t n)
{
    unsigned char h[8], mk[4] = {0x13, 0x57, 0x9b, 0xdf}, *buf;
    size_t hl = 2, k;
    int rc;
    if (n > 125) return -1;
    h[0] = (unsigned char)(0x80 | opcode);
    h[1] = (unsigned char)(0x80 | n);
    memcpy(h + hl, mk, 4);
    hl += 4;
    buf = malloc(hl + n);
    memcpy(buf, h, hl);
    for (k = 0; k < n; k++) buf[hl + k] = (unsigned char)data[k] ^ mk[k & 3];
    rc = ws_full_write(fd, buf, hl + n);
    free(buf);
    return rc;
}

/* WLED "Peek": websocket /ws, send {"lv":true}, binary frames 'L', ver, [w, h,] r g b ... ; 0 if it worked */
static int wl_prev_ws(const char *host)
{
    char ip[64], req[400], resp[1024];
    int v6 = 0, fd, got = 0;
    size_t rl = 0;
    struct sockaddr_in sa;
    struct timeval tv = {1, 0};
    if (wa_resolve(host, ip, sizeof(ip), &v6) != 0 || v6) return -1;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(80);
    inet_pton(AF_INET, ip, &sa.sin_addr);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) { close(fd); return -1; }
    snprintf(req, sizeof(req),
             "GET /ws HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Key: b2Mtd2xlZC1wcmV2aWV3IQ==\r\nSec-WebSocket-Version: 13\r\n\r\n", ip);
    if (ws_full_write(fd, (const unsigned char *)req, strlen(req)) != 0) { close(fd); return -1; }
    while (rl < sizeof(resp) - 1) {   /* read the handshake answer up to the blank line */
        ssize_t r = recv(fd, resp + rl, 1, 0);
        if (r <= 0) { close(fd); return -1; }
        rl++;
        resp[rl] = '\0';
        if (rl >= 4 && !memcmp(resp + rl - 4, "\r\n\r\n", 4)) break;
    }
    if (!strstr(resp, " 101")) { close(fd); return -1; }
    if (ws_send(fd, 1, "{\"lv\":true}", 11) != 0) { close(fd); return -1; }
    while (wl_prev_left() > 0) {
        unsigned char h[2], ext[8], *pl;
        unsigned long long len;
        int op;
        if (ws_full_read(fd, h, 2) != 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) { ws_send(fd, 1, "{\"lv\":true}", 11); continue; }
            break;
        }
        op = h[0] & 0x0f;
        len = h[1] & 0x7f;
        if (len == 126) { if (ws_full_read(fd, ext, 2) != 0) break; len = ((unsigned)ext[0] << 8) | ext[1]; }
        else if (len == 127) {
            int k;
            if (ws_full_read(fd, ext, 8) != 0) break;
            for (len = 0, k = 0; k < 8; k++) len = (len << 8) | ext[k];
        }
        if (len > 65536) break;
        pl = malloc((size_t)len + 1);
        if (len && ws_full_read(fd, pl, (size_t)len) != 0) { free(pl); break; }
        if (op == 8) { free(pl); break; }
        if (op == 9) ws_send(fd, 10, (const char *)pl, len <= 125 ? (size_t)len : 0);
        if (op == 2 && len >= 2 && pl[0] == 'L') {
            size_t start = pl[1] >= 2 ? 4 : 2, q, n = 0;   /* v2 (2D) carries width/height */
            SB b;
            sb_init(&b);
            for (q = start; q + 2 < len && n < 2000; q += 3, n++) sb_addf(&b, "%02x%02x%02x", pl[q], pl[q + 1], pl[q + 2]);
            if (n) { wl_prev_store(sb_take(&b)); got = 1; }
            sb_free(&b);
        }
        free(pl);
    }
    ws_send(fd, 1, "{\"lv\":false}", 12);
    ws_send(fd, 8, "", 0);
    close(fd);
    return got ? 0 : -1;
}

static char wl_prev_host[300];

static void *wl_prev_thread(void *arg)
{
    char host[300];
    (void)arg;
    pthread_mutex_lock(&G);
    snprintf(host, sizeof(host), "%s", wl_prev_host);
    pthread_mutex_unlock(&G);
    if (wl_prev_ws(host) != 0) {
        /* fallback: HTTP /json/live (only in WLED builds with JSON live enabled) */
        while (wl_prev_left() > 0) {
            char err[120];
            Json *lv = wa_get(host, "/json/live", 2, err, sizeof(err));
            if (lv && lv->t == J_OBJ && jget(lv, "leds") && jget(lv, "leds")->t == J_ARR) {
                const Json *a = jget(lv, "leds");
                long long step = 1;
                size_t k, rep, n = 0;
                SB b;
                if (jget(lv, "n")) jto_int(jget(lv, "n"), &step);
                if (step < 1 || step > 64) step = 1;
                sb_init(&b);
                for (k = 0; k < a->len && n < 2000; k++) {
                    const char *c = a->items[k]->t == J_STR ? a->items[k]->s : "000000";
                    size_t l = strlen(c);
                    const char *rgb = l >= 6 ? c + l - 6 : "000000";   /* WWRRGGBB -> RRGGBB */
                    for (rep = 0; rep < (size_t)step && n < 2000; rep++, n++) sb_addn(&b, rgb, 6);
                }
                wl_prev_store(sb_take(&b));
                sb_free(&b);
            }
            json_free(lv);
            usleep(250 * 1000);
        }
    }
    pthread_mutex_lock(&G);
    free(wl_prev_hex);
    wl_prev_hex = NULL;
    pthread_mutex_unlock(&G);
    wake_up();
    return NULL;
}

static Json *wled_preview(const Json *data)
{
    char host[300], err[200], col[16];
    long long fx = 0, bri_pc = 50, secs = 10;
    int rr = 0, gg = 0, bb = 0, running;
    Json *st, *segs, *seg, *cols, *c, *r;
    wa_host(data, host, sizeof(host));
    if (!host[0]) return wa_fail("nessun WLED scelto");
    if (jget(data, "fx")) jto_int(jget(data, "fx"), &fx);
    if (jget(data, "bri")) jto_int(jget(data, "bri"), &bri_pc);
    if (jget(data, "seconds")) jto_int(jget(data, "seconds"), &secs);
    py_str(jget(data, "color"), col, sizeof(col));
    if (!is_color(col) || sscanf(col + 1, "%2x%2x%2x", &rr, &gg, &bb) != 3) return wa_fail("colore non valido");
    if (fx < 0 || fx > 255) return wa_fail("effetto non valido");
    bri_pc = bri_pc < 1 ? 1 : bri_pc > 100 ? 100 : bri_pc;
    secs = secs < 3 ? 3 : secs > 60 ? 60 : secs;

    pthread_mutex_lock(&G);
    running = mono() < wl_prev_until;
    wl_prev_until = mono() + (double)secs;   /* stop streaming first, so WLED leaves realtime */
    snprintf(wl_prev_host, sizeof(wl_prev_host), "%s", host);
    pthread_mutex_unlock(&G);
    usleep(60 * 1000);

    st = jobj();
    jset(st, "live", jbool(0));       /* leave realtime mode now */
    jset(st, "on", jbool(1));
    jset(st, "bri", jint(bri_pc * 255 / 100));
    jset(st, "transition", jint(0));
    segs = jarr();
    seg = jobj();
    jset(seg, "id", jint(0));
    jset(seg, "fx", jint(fx));
    cols = jarr();
    c = jarr(); jpush(c, jint(rr)); jpush(c, jint(gg)); jpush(c, jint(bb)); jpush(cols, c);
    c = jarr(); jpush(c, jint(0)); jpush(c, jint(0)); jpush(c, jint(0)); jpush(cols, c);
    c = jarr(); jpush(c, jint(0)); jpush(c, jint(0)); jpush(c, jint(0)); jpush(cols, c);
    jset(seg, "col", cols);
    jpush(segs, seg);
    jset(st, "seg", segs);
    if (wa_post(host, "/json/state", st, err, sizeof(err)) != 0) {
        json_free(st);
        pthread_mutex_lock(&G);
        wl_prev_until = 0;
        pthread_mutex_unlock(&G);
        return wa_fail(err);
    }
    json_free(st);
    WLA("WLED effect test: fx %d, %s, %d%%, %d s", (int)fx, col, (int)bri_pc, (int)secs);
    if (!running) spawn(wl_prev_thread, NULL, 128 * 1024);
    r = jobj();
    jset(r, "ok", jbool(1));
    jset(r, "seconds", jint(secs));
    return r;
}
