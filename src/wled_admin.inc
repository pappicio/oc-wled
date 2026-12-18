/* WLED administration from the plugin: LAN scan, read config, network/mDNS, LED count and boot preset.
 * Everything goes through the official WLED JSON API:
 *   GET  /json/info, /json/cfg, /json/effects
 *   POST /json/cfg   (the whole object read from GET, with only our fields changed)
 *   POST /json/state ({"psave":N} saves the current state as preset N, {"rb":true} reboots)
 * Included by wled.c. */

#include <fcntl.h>

#define BOOT_PRESET 250

/* ---------- small HTTP helpers on a plain IPv4/host */

static Json *wa_get(const char *host, const char *path, int timeout, char *err, size_t esz)
{
    Link probe;
    char ip[64], e2[100];
    int v6 = 0;
    SB u;
    HttpResp r;
    Json *j = NULL;
    link_init(&probe);
    if (link_ip(&probe, host, ip, sizeof(ip), &v6) != 0) {
        snprintf(err, esz, "non trovo %s", host);
        close(probe.sock);
        return NULL;
    }
    close(probe.sock);
    sb_init(&u);
    link_url(ip, v6, path, &u);
    if (http_request("GET", u.p, NULL, NULL, 0, timeout, 2 * 1024 * 1024, &r) != 0) snprintf(err, esz, "%s", r.err);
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
    Link probe;
    SB u;
    HttpResp r;
    size_t n;
    char *txt;
    link_init(&probe);
    if (link_ip(&probe, host, ip, sizeof(ip), &v6) != 0) {
        snprintf(err, esz, "non trovo %s", host);
        close(probe.sock);
        return -1;
    }
    close(probe.sock);
    txt = json_dump(body, -1, 0, &n);
    sb_init(&u);
    link_url(ip, v6, path, &u);
    ok = http_request("POST", u.p, "Content-Type: application/json\r\n", txt, n, 6, 65536, &r);
    if (ok != 0) snprintf(err, esz, "%s", r.err);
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
