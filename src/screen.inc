/* screen.inc - the page on the printer's touchscreen (a HappyPlugin of HappyScreen). Included by wled.c after custom_api.inc.
 *
 * The ticks: actions ("s:paused") and effects ("b:fire", "u:mine") that have a button there. One choice for this plugin and for
 * oc-tunneled-wled: it is on the board of the API Server (bridge/data/oc-wled-screen), a copy is in oc_wled_data/screen.json, and
 * the higher "rev" wins. The board is a file of this machine: it is looked at when somebody asks, and read only if it changed.
 * "on" is the page itself, on the touchscreen or not: the command oc-happyscreen of the API Server puts it there and takes it away.
 *   GET  /api/screen           {"rev", "on", "items", "note"}
 *   POST /api/screen           {"items"} and/or {"on"}
 * The agent: this daemon signs up to Moonraker as "oc_wled" and the page calls server.extensions.request. Nothing goes through
 * Klipper, so a print is never touched. */

#define SCR_MOST 40
#define WS_MOST (1024 * 1024)

static char SCR_PATH[600], SCR_BOARD[700], SCR_CMD[700], SCR_NOTE[300];
static int SCR_PAGE = -1, SCR_BUSY;     /* the page as it was last asked for; being asked now */
static Json *SCR;               /* {"rev", "on", "items"}, valid; guarded by G */
static int SCR_CHANGES;         /* an effect was saved or deleted: its name may be another */
static struct timespec SCR_SEEN;
static off_t SCR_SIZE = -1;
static ino_t SCR_INO;

static int is_test_state(const char *s);
static void spawn(void *(*fn)(void *), void *arg, size_t stack);

static const char *const SCR_TEXT[] = {"Idle", "Heating", "Bed heating", "Ready", "Printing", "Paused", "Print finished",
                                       "Print cancelled", "Cooldown", "Error", "Waiting Klipper", "Klipper ready"};  /* as TEST_STATES */

static const char *scr_state_text(const char *state)
{
    size_t k;
    for (k = 0; k < sizeof(TEST_STATES) / sizeof(TEST_STATES[0]); k++)
        if (!strcmp(TEST_STATES[k], state)) return SCR_TEXT[k];
    return state;
}

/* A valid copy of the items. *wrong counts those left out. */
static Json *scr_items(const Json *raw, int *wrong)
{
    Json *out = jarr();
    size_t k, q;
    *wrong = 0;
    if (!raw || raw->t != J_ARR) { *wrong = 1; return out; }
    for (k = 0; k < raw->len; k++) {
        const Json *x = raw->items[k];
        char path[760];
        int builtin, ok = x->t == J_STR && strlen(x->s) < 60 && out->len < SCR_MOST;
        if (ok) ok = starts_with(x->s, "s:") ? is_test_state(x->s + 2) : eid_path(x->s, path, sizeof(path), &builtin);
        for (q = 0; ok && q < out->len; q++) if (!strcmp(out->items[q]->s, x->s)) ok = 0;
        if (ok) jpush(out, jstr(x->s));
        else (*wrong)++;
    }
    return out;
}

static Json *scr_read(const char *path)
{
    char err[80];
    size_t n;
    char *txt = read_file(path, &n, 64 * 1024);
    Json *j, *r = NULL;
    const Json *rev, *items;
    if (!txt) return NULL;
    j = json_parse(txt, n, err, sizeof(err));
    free(txt);
    rev = j && j->t == J_OBJ ? jget(j, "rev") : NULL;
    items = rev ? jget(j, "items") : NULL;
    if (rev && rev->t == J_INT && rev->i >= 0 && items && items->t == J_ARR) {
        int wrong;
        r = jobj();
        const Json *on = jget(j, "on");
        jset(r, "rev", jint(rev->i));
        jset(r, "on", jbool(!(on && on->t == J_BOOL && !on->b)));
        jset(r, "items", scr_items(items, &wrong));
    }
    json_free(j);
    return r;
}

static long long scr_rev(const Json *s) { return s ? jget(s, "rev")->i : -1; }

/* caller holds G */
static void scr_write(int board)
{
    size_t n;
    char *t = json_dump(SCR, -1, 1, &n);
    mkdir_p(DATA, 0755);
    if (write_file_atomic(SCR_PATH, t, n, 0644) != 0) wlog("cannot save the ticks of the touchscreen");
    if (board) {
        char dir[700], *s;
        snprintf(dir, sizeof(dir), "%s", SCR_BOARD);
        if ((s = strrchr(dir, '/'))) *s = '\0';
        mkdir_p(dir, 0755);
        if (write_file_atomic(SCR_BOARD, t, n, 0644) != 0) WLD("touchscreen: cannot write %s", SCR_BOARD);
    }
    free(t);
}

/* Runs the command of the API Server, once at start and then when "on" changes. */
static void *scr_page_thread(void *arg)
{
    (void)arg;
    for (;;) {
        char err[300] = "", note[300], *out = NULL;
        size_t n = 0;
        int on;
        pthread_mutex_lock(&G);
        on = gb(SCR, "on");
        if (on == SCR_PAGE) {
            SCR_BUSY = 0;
            pthread_mutex_unlock(&G);
            return NULL;
        }
        SCR_PAGE = on;
        pthread_mutex_unlock(&G);
        if (access(SCR_CMD, X_OK) != 0) snprintf(note, sizeof(note), "Update api-server on the printer.");
        else {
            char *argv[] = {SCR_CMD, "--own", on ? "install" : "remove", "oc-wled", NULL};
            run_child(argv, "", 0, &out, &n, err, sizeof(err), 30);
            snprintf(note, sizeof(note), "%.290s", out && n ? out : err);
            str_trim(note);
        }
        free(out);
        WLA("touchscreen: %s", note[0] ? note : "nothing to do");
        pthread_mutex_lock(&G);
        snprintf(SCR_NOTE, sizeof(SCR_NOTE), "%s", note);
        pthread_mutex_unlock(&G);
    }
}

/* caller holds G */
static void scr_page(void)
{
    if (SCR_BUSY || gb(SCR, "on") == SCR_PAGE) return;
    SCR_BUSY = 1;
    spawn(scr_page_thread, NULL, 128 * 1024);
}

/* The board against the copy here. Caller holds G. */
static void scr_sync_board(void)
{
    struct stat st;
    Json *there;
    if (stat(SCR_BOARD, &st) != 0) {
        if (scr_rev(SCR) > 0) scr_write(1);
        else return;
        if (stat(SCR_BOARD, &st) != 0) return;
    }
    if (st.st_size == SCR_SIZE && st.st_ino == SCR_INO && st.st_mtim.tv_sec == SCR_SEEN.tv_sec && st.st_mtim.tv_nsec == SCR_SEEN.tv_nsec) return;
    there = scr_read(SCR_BOARD);
    if (scr_rev(there) > scr_rev(SCR)) {
        json_free(SCR);
        SCR = there;
        scr_write(0);
        WLA("touchscreen: choice of the board, %d buttons", (int)jget(SCR, "items")->len);
    } else {
        long long rev = scr_rev(there);
        json_free(there);
        if (rev < scr_rev(SCR) && scr_rev(SCR) > 0) {
            scr_write(1);
            if (stat(SCR_BOARD, &st) != 0) return;
        }
    }
    SCR_SEEN = st.st_mtim;
    SCR_SIZE = st.st_size;
    SCR_INO = st.st_ino;
}

static void scr_sync(void)
{
    scr_sync_board();
    scr_page();
}

static void scr_init(const char *oc)
{
    static const char *const FIRST[] = {"s:heating", "s:printing", "s:paused", "s:complete"};
    snprintf(SCR_PATH, sizeof(SCR_PATH), "%s/screen.json", DATA);
    snprintf(SCR_BOARD, sizeof(SCR_BOARD), "%s/bridge/data/oc-wled-screen", oc);
    snprintf(SCR_CMD, sizeof(SCR_CMD), "%s/bridge/cmd/oc-happyscreen", oc);
    SCR = scr_read(SCR_PATH);
    if (!SCR) {
        Json *a = jarr();
        size_t k;
        for (k = 0; k < 4; k++) jpush(a, jstr(FIRST[k]));
        SCR = jobj();
        jset(SCR, "rev", jint(0));
        jset(SCR, "on", jbool(1));
        jset(SCR, "items", a);
    }
    scr_sync_board();
}

static void scr_edited(void)
{
    pthread_mutex_lock(&G);
    SCR_CHANGES++;
    pthread_mutex_unlock(&G);
}

/* caller holds G */
static Json *scr_shown(void)
{
    Json *r = json_dup(SCR);
    jset(r, "note", jstr(SCR_NOTE));
    return r;
}

static void api_screen_get(Req *rq)
{
    Json *r;
    pthread_mutex_lock(&G);
    scr_sync();
    r = scr_shown();
    pthread_mutex_unlock(&G);
    send_json(rq, 200, r);
}

static void api_screen_post(Req *rq, const Json *data)
{
    int wrong = 0;
    const Json *on = jget(data, "on"), *raw = jget(data, "items");
    Json *items = raw ? scr_items(raw, &wrong) : NULL, *r;
    if ((!on && !raw) || (on && on->t != J_BOOL)) {
        json_free(items);
        send_err(rq, 400, "'items' or 'on' expected");
        return;
    }
    if (wrong) {
        json_free(items);
        send_err(rq, 400, "at most 40 actions and effects, each one once");
        return;
    }
    pthread_mutex_lock(&G);
    scr_sync();
    jset(SCR, "rev", jint(scr_rev(SCR) + 1));
    if (on) jset(SCR, "on", jbool(on->b));
    if (items) jset(SCR, "items", items);
    scr_write(1);
    SCR_SIZE = -1;
    scr_page();
    r = scr_shown();
    pthread_mutex_unlock(&G);
    send_json(rq, 200, r);
}

/* ------------------------------------------------------------ what the page can ask */

/* [{"id", "text"}] in the order of the ticks, without the effects that are not here. Caller holds G. */
static Json *scr_buttons(void)
{
    const Json *items = jget(SCR, "items");
    Json *out = jarr();
    size_t k;
    for (k = 0; k < items->len; k++) {
        const char *id = items->items[k]->s;
        char err[200];
        Json *b, *ef = NULL;
        if (id[0] != 's' && !(ef = effect_load(id, err, sizeof(err)))) continue;
        b = jobj();
        jset(b, "id", jstr(id));
        jset(b, "text", jstr(ef ? gs(ef, "name") : scr_state_text(id + 2)));
        json_free(ef);
        jpush(out, b);
    }
    return out;
}

static Json *agent_state(void)
{
    char label[48];
    Json *r = jobj();
    const Json *w;
    pthread_mutex_lock(&G);
    if (E.ov_on && mono() >= E.ov.until) E.ov_on = 0;
    scr_sync();
    w = jget(CFG, "wled");
    snprintf(label, sizeof(label), "%lld.%d", scr_rev(SCR), SCR_CHANGES);
    jset(r, "on", jbool(!manual_off));
    jset(r, "brightness", jint((long long)nearbyint(gn(w, "master_brightness") * 100 / 255)));
    jset(r, "state", jstr(E.state));
    jset(r, "strip", jbool(info_ok));
    jset(r, "chosen", jbool(gs(w, "host")[0] != '\0'));
    jset(r, "enabled", jbool(gb(CFG, "enabled")));
    jset(r, "testing", jbool(E.ov_on));
    jset(r, "playing", jstr(E.ov_on ? E.ov.name : ""));
    jset(r, "id", jstr(E.ov_on ? E.ov.item : ""));
    jset(r, "buttons", jstr(label));
    pthread_mutex_unlock(&G);
    return r;
}

/* A button: 10 seconds, or with keep until it is stopped or a print starts. */
static int agent_play(const Json *asked, char *err, size_t esz)
{
    const char *id = jstr_or(asked, "id", "");
    const Json *items, *kj = jget(asked, "keep");
    Json *ef = NULL;
    size_t k;
    int found = 0, keep = kj && kj->t == J_BOOL && kj->b, off;
    pthread_mutex_lock(&G);
    items = jget(SCR, "items");
    for (k = 0; k < items->len; k++) if (!strcmp(items->items[k]->s, id)) found = 1;
    pthread_mutex_unlock(&G);
    if (!found) { snprintf(err, esz, "not one of the buttons"); return -1; }
    if (id[0] != 's' && !(ef = effect_load(id, err, esz))) return -1;
    pthread_mutex_lock(&G);
    json_free(OV_CUSTOM);
    OV_CUSTOM = ef;
    memset(&E.ov, 0, sizeof(E.ov));
    snprintf(E.ov.state, sizeof(E.ov.state), "%s", ef ? "complete" : id + 2);
    snprintf(E.ov.item, sizeof(E.ov.item), "%s", id);
    snprintf(E.ov.name, sizeof(E.ov.name), "%s", ef ? gs(ef, "name") : scr_state_text(id + 2));
    E.ov.keep = keep && strcmp(E.status.print_state, "printing") != 0 && strcmp(E.status.print_state, "paused") != 0;
    E.ov.start = mono();
    E.ov.until = E.ov.start + (E.ov.keep ? 9e9 : 10.0);
    E.ov_on = 1;
    WLA("touchscreen: %s%s", E.ov.name, E.ov.keep ? ", kept on" : "");
    off = manual_off;
    pthread_mutex_unlock(&G);
    if (off) daemon_set_power(1);
    wake_up();
    return 0;
}

/* The answer to one request, or NULL with the reason in err. */
static Json *agent_answer(const char *method, const Json *asked, char *err, size_t esz)
{
    Json *r;
    if (!strcmp(method, "power")) {
        const Json *on = jget(asked, "on");
        if (!on || on->t != J_BOOL) { snprintf(err, esz, "'on' must be true or false"); return NULL; }
        daemon_set_power(on->b);
    } else if (!strcmp(method, "brightness")) {
        double v;
        if (py_float(jget(asked, "value"), &v, err, esz) != 0) return NULL;
        daemon_set_brightness(v);
    } else if (!strcmp(method, "play")) {
        if (agent_play(asked, err, esz) != 0) return NULL;
    } else if (!strcmp(method, "test_stop")) {
        pthread_mutex_lock(&G);
        E.ov_on = 0;
        pthread_mutex_unlock(&G);
    } else if (strcmp(method, "state") != 0 && strcmp(method, "buttons") != 0) {
        snprintf(err, esz, "unknown request");
        return NULL;
    }
    r = agent_state();
    if (!strcmp(method, "buttons")) {
        pthread_mutex_lock(&G);
        jset(r, "items", scr_buttons());
        pthread_mutex_unlock(&G);
    }
    return r;
}

/* ------------------------------------------------------------ the websocket */

typedef struct {
    int fd;
    char url[300];
    unsigned char buf[4096];
    size_t at, n;
} Ws;

static void moon_url(char *out, size_t sz)
{
    pthread_mutex_lock(&G);
    snprintf(out, sz, "%s", MOON.url);
    pthread_mutex_unlock(&G);
}

static int aws_send(Ws *w, int opcode, const char *data, size_t n)
{
    unsigned char head[14], mask[4];
    size_t h = 2, k;
    char hex[9], *out;
    unsigned v = 0;
    int r;
    if (n > 65535) return -1;
    rand_hex(hex, 4);
    sscanf(hex, "%x", &v);
    for (k = 0; k < 4; k++) mask[k] = (unsigned char)(v >> (8 * k));
    head[0] = (unsigned char)(0x80 | opcode);
    if (n < 126) head[1] = (unsigned char)(0x80 | n);
    else {
        head[1] = 0x80 | 126;
        head[2] = (unsigned char)(n >> 8);
        head[3] = (unsigned char)n;
        h = 4;
    }
    memcpy(head + h, mask, 4);
    h += 4;
    out = malloc(h + n + 1);
    if (!out) return -1;
    memcpy(out, head, h);
    for (k = 0; k < n; k++) out[h + k] = (char)((unsigned char)data[k] ^ mask[k & 3]);
    r = write_all(w->fd, out, h + n);
    free(out);
    return r;
}

/* The next n bytes (out may be NULL: thrown away). A quiet line is asked if it is still there: after 20 seconds it is not. */
static int aws_read(Ws *w, void *out, size_t n)
{
    unsigned char *o = out;
    int quiet = 0;
    while (n) {
        size_t part;
        if (w->at == w->n) {
            char url[300];
            ssize_t r;
            struct pollfd pf = {w->fd, POLLIN, 0};
            moon_url(url, sizeof(url));
            if (stopping || strcmp(url, w->url) != 0) return -1;
            if (poll(&pf, 1, 2500) == 0) {
                if (++quiet > 8) return -1;
                if (quiet % 4 == 0 && aws_send(w, 9, "", 0) != 0) return -1;
                continue;
            }
            r = recv(w->fd, w->buf, sizeof(w->buf), 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return -1;
            w->at = 0;
            w->n = (size_t)r;
            quiet = 0;
        }
        part = w->n - w->at < n ? w->n - w->at : n;
        if (o) { memcpy(o, w->buf + w->at, part); o += part; }
        w->at += part;
        n -= part;
    }
    return 0;
}

static int aws_open(Ws *w)
{
    char host[256], ip[64], *colon, *h = host, line[600];
    int port = 80, v6 = 0, k, one = 1;
    struct sockaddr_storage ss;
    socklen_t sl;
    struct timeval tv = {5, 0};
    size_t n = 0;
    SB q;
    unsigned char c;
    if (!starts_with(w->url, "http://")) return -1;
    snprintf(host, sizeof(host), "%s", w->url + 7);
    if ((colon = strchr(host, '/'))) *colon = '\0';
    if (host[0] == '[') {
        char *rb = strchr(host, ']');
        if (!rb) return -1;
        *rb = '\0';
        h = host + 1;
        if (rb[1] == ':') port = atoi(rb + 2);
    } else if ((colon = strrchr(host, ':'))) { *colon = '\0'; port = atoi(colon + 1); }
    if (port < 1 || port > 65535 || resolve_host_ip(h, ip, sizeof(ip), &v6) != 0) return -1;
    memset(&ss, 0, sizeof(ss));
    if (v6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons((uint16_t)port);
        inet_pton(AF_INET6, ip, &a->sin6_addr);
        sl = sizeof(*a);
    } else {
        struct sockaddr_in *a = (struct sockaddr_in *)&ss;
        a->sin_family = AF_INET;
        a->sin_port = htons((uint16_t)port);
        inet_pton(AF_INET, ip, &a->sin_addr);
        sl = sizeof(*a);
    }
    w->fd = socket(ss.ss_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (w->fd < 0) return -1;
    setsockopt(w->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));    /* for connect too */
    setsockopt(w->fd, IPPROTO_TCP, 1 /* TCP_NODELAY */, &one, sizeof(one));
    if (connect(w->fd, (struct sockaddr *)&ss, sl) != 0) return -1;
    sb_init(&q);
    sb_addf(&q, "GET /websocket HTTP/1.1\r\nHost: %s%s%s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                "Sec-WebSocket-Key: b2Mtd2xlZC1hZ2VudC0wMQ==\r\nSec-WebSocket-Version: 13\r\n\r\n", v6 ? "[" : "", h, v6 ? "]" : "", port);
    k = write_all(w->fd, q.p, q.n);
    sb_free(&q);
    if (k != 0) return -1;
    for (k = 0; k < 60; k++) {          /* the answer, line by line up to the empty one */
        n = 0;
        do {
            if (aws_read(w, &c, 1) != 0) return -1;
            if (n + 1 < sizeof(line)) line[n++] = (char)c;
        } while (c != '\n');
        line[n] = '\0';
        if (k == 0 && !strstr(line, " 101")) return -1;
        if (!strcmp(line, "\r\n")) return 0;
    }
    return -1;
}

/* One text message in *out (malloc), or -1. */
static int aws_message(Ws *w, char **out, size_t *len)
{
    char *text = NULL;
    size_t total = 0;
    for (;;) {
        unsigned char head[2], ext[8], small[126];
        unsigned long long size;
        int op, k;
        if (aws_read(w, head, 2) != 0) break;
        op = head[0] & 0x0F;
        size = head[1] & 0x7F;
        if (size > 125) {
            int bytes = size == 126 ? 2 : 8;
            if (aws_read(w, ext, (size_t)bytes) != 0) break;
            for (size = 0, k = 0; k < bytes; k++) size = size << 8 | ext[k];
        }
        if (size > WS_MOST || total + size > WS_MOST || op == 8) break;
        if (op == 0 || op == 1) {
            char *t;
            if (op == 1) total = 0;
            t = realloc(text, total + (size_t)size + 1);
            if (!t) break;
            text = t;
            if (aws_read(w, text + total, (size_t)size) != 0) break;
            total += (size_t)size;
            if (head[0] & 0x80) {
                text[total] = '\0';
                *out = text;
                *len = total;
                return 0;
            }
        } else if (op == 9 && size <= 125) {
            if (aws_read(w, small, (size_t)size) != 0 || aws_send(w, 10, (char *)small, (size_t)size) != 0) break;
        } else if (aws_read(w, NULL, (size_t)size) != 0) break;
    }
    free(text);
    return -1;
}

static int aws_json(Ws *w, Json *j)
{
    size_t n;
    char *t = json_dump(j, -1, 1, &n);
    int r = aws_send(w, 1, t, n);
    free(t);
    json_free(j);
    return r;
}

static void agent_talk(Ws *w)
{
    Json *j = jobj(), *p = jobj();
    char *text;
    size_t n;
    if (aws_open(w) != 0) { json_free(j); json_free(p); return; }
    jset(p, "client_name", jstr("oc_wled"));
    jset(p, "version", jstr(VERSION));
    jset(p, "type", jstr("agent"));
    jset(p, "url", jstr("https://github.com/pappicio/oc-wled"));
    jset(j, "jsonrpc", jstr("2.0"));
    jset(j, "id", jint(1));
    jset(j, "method", jstr("server.connection.identify"));
    jset(j, "params", p);
    if (aws_json(w, j) != 0) return;
    while (aws_message(w, &text, &n) == 0) {
        const Json *id, *m, *a;
        char err[200] = "";
        int r = 0;
        if (!strstr(text, "\"id\"")) { free(text); continue; }      /* the news Moonraker sends to everybody */
        j = json_parse(text, n, err, sizeof(err));
        free(text);
        if (!j || j->t != J_OBJ) { json_free(j); return; }
        id = jget(j, "id");
        m = jget(j, "method");
        a = jget(j, "params");
        if (id && m && m->t == J_STR) {
            Json *none = jobj(), *out = jobj(), *res;
            err[0] = '\0';
            res = agent_answer(m->s, a && a->t == J_OBJ ? a : none, err, sizeof(err));
            jset(out, "jsonrpc", jstr("2.0"));
            jset(out, "id", json_dup(id));
            if (res) jset(out, "result", res);
            else {
                Json *e = jobj();
                jset(e, "code", jint(400));
                jset(e, "message", jstr(err));
                jset(out, "error", e);
            }
            json_free(none);
            r = aws_json(w, out);
        } else if (!m && jget(j, "error")) {        /* the one before is still signed up: later */
            WLD("touchscreen: Moonraker refused the agent");
            r = -1;
        }
        json_free(j);
        if (r != 0) return;
    }
}

static void *agent_loop(void *arg)
{
    static Ws w;
    (void)arg;
    while (!stopping) {
        moon_url(w.url, sizeof(w.url));
        w.fd = -1;
        w.at = w.n = 0;
        if (w.url[0]) agent_talk(&w);
        if (w.fd >= 0) close(w.fd);
        sleep_s(5.0);
    }
    return NULL;
}
