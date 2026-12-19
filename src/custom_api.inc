/* custom_api.inc - HTTP API of the layer effects. Included by wled.c right before handle_get().
 *   GET  /api/effects          list (built-in + user), metadata only
 *   POST /api/effects/get      {id}                 -> full validated effect
 *   POST /api/effects/save     {id?, effect}        -> validate + store as user effect ("u:<slug>")
 *   POST /api/effects/delete   {id}                 -> remove a user effect
 * Ids: "b:<name>" built-in (read only, effects/builtin/ in the plugin), "u:<name>" user (oc_wled_data/effects). */

static void effects_scan(Json *arr, const char *dir, char prefix, int builtin)
{
    struct dirent **nl = NULL;
    int cnt, k;
    if (!dir[0]) return;
    cnt = scandir(dir, &nl, NULL, alphasort);
    if (cnt < 0) return;
    for (k = 0; k < cnt; k++) {
        const char *nm = nl[k]->d_name;
        size_t l = strlen(nm);
        char stem[64], id[80], err[200];
        Json *ef, *m;
        if (l < 6 || l - 5 > 40 || strcmp(nm + l - 5, ".json") != 0) { free(nl[k]); continue; }
        memcpy(stem, nm, l - 5);
        stem[l - 5] = '\0';
        if (!eid_valid(stem)) { free(nl[k]); continue; }
        snprintf(id, sizeof(id), "%c:%s", prefix, stem);
        ef = effect_load(id, err, sizeof(err));
        if (!ef) {
            wlog("effect %s ignored: %s", id, err);
            free(nl[k]);
            continue;
        }
        m = jobj();
        jset(m, "id", jstr(id));
        jset(m, "name", jstr(gs(ef, "name")));
        jset(m, "author", jstr(gs(ef, "author")));
        /* only effects shipped with the plugin can be builtin / wled; anything in the user folder is custom */
        jset(m, "position", jstr(builtin ? (!strcmp(gs(ef, "position"), "wled") ? "wled" : "builtin") : "custom"));
        jset(m, "description", jstr(gs(ef, "description")));
        jset(m, "builtin", jbool(builtin));
        jset(m, "uses", json_dup(jget(ef, "uses")));
        jset(m, "layers", jint((long long)jget(ef, "layers")->len));
        jpush(arr, m);
        json_free(ef);
        free(nl[k]);
    }
    free(nl);
}

static int effects_user_count(void)
{
    struct dirent **nl = NULL;
    int cnt, k, total = 0;
    cnt = scandir(EFF_USER, &nl, NULL, NULL);
    if (cnt < 0) return 0;
    for (k = 0; k < cnt; k++) {
        size_t l = strlen(nl[k]->d_name);
        if (l > 5 && !strcmp(nl[k]->d_name + l - 5, ".json")) total++;
        free(nl[k]);
    }
    free(nl);
    return total;
}

static void api_effects_list(Req *rq)
{
    Json *r = jobj(), *arr = jarr();
    effects_scan(arr, EFF_BUILTIN, 'b', 1);
    effects_scan(arr, EFF_USER, 'u', 0);
    jset(r, "effects", arr);
    {
        Json *st = jarr();
        int k;
        for (k = 0; k < CE_NSTATES; k++) jpush(st, jstr(CE_STATES[k]));
        jset(r, "states", st);
    }
    jset(r, "max_layers", jint(CE_MAX_LAYERS));
    send_json(rq, 200, r);
}

static void api_effects_get(Req *rq, const Json *data)
{
    char id[80], err[220], path[760];
    int builtin = 0;
    Json *ef, *r;
    py_str(jget(data, "id"), id, sizeof(id));
    if (!eid_path(id, path, sizeof(path), &builtin)) { send_err(rq, 400, "invalid effect id"); return; }
    ef = effect_load(id, err, sizeof(err));
    if (!ef) { send_err(rq, 404, err); return; }
    r = jobj();
    jset(r, "id", jstr(id));
    jset(r, "builtin", jbool(builtin));
    jset(r, "effect", ef);
    send_json(rq, 200, r);
}

static void ce_slug(const char *name, char *out, size_t sz)
{
    size_t o = 0;
    int dash = 0;
    const char *p;
    for (p = name; *p && o < 36 && o + 1 < sz; p++) {
        char c = (char)tolower((unsigned char)*p);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) { out[o++] = c; dash = 0; }
        else if (o > 0 && !dash) { out[o++] = '-'; dash = 1; }
    }
    while (o > 0 && out[o - 1] == '-') o--;
    out[o] = '\0';
    if (!o) snprintf(out, sz, "effect");
}

static void api_effects_save(Req *rq, const Json *data)
{
    char err[220], id[80], path[760], slug[48];
    const Json *ej = jget(data, "effect"), *ij = jget(data, "id");
    Json *ef, *r;
    char *text;
    size_t len;
    int builtin = 0, is_new = 1;
    ef = effect_validate(ej, err, sizeof(err));
    if (ef) jset(ef, "position", jstr("custom"));   /* saved by a user: always custom */
    if (!ef) { send_err(rq, 400, err); return; }
    if (ij && ij->t == J_STR && ij->s[0]) {
        if (!eid_path(ij->s, path, sizeof(path), &builtin)) { json_free(ef); send_err(rq, 400, "invalid effect id"); return; }
        if (builtin) { json_free(ef); send_err(rq, 400, "built-in effects are read only: save a copy instead"); return; }
        snprintf(id, sizeof(id), "%s", ij->s);
        is_new = access(path, F_OK) != 0;
    } else {
        int k;
        ce_slug(gs(ef, "name"), slug, sizeof(slug));
        for (k = 1; k < 100; k++) {
            if (k == 1) snprintf(id, sizeof(id), "u:%s", slug);
            else snprintf(id, sizeof(id), "u:%s-%d", slug, k);
            eid_path(id, path, sizeof(path), &builtin);
            if (access(path, F_OK) != 0) break;
        }
        if (k >= 100) { json_free(ef); send_err(rq, 400, "too many effects with this name"); return; }
    }
    if (is_new && effects_user_count() >= CE_MAX_USER) {
        json_free(ef);
        send_err(rq, 400, "too many user effects (delete some first)");
        return;
    }
    text = json_dump(ef, 2, 1, &len);
    if (!text || len + 1 > CE_MAX_BYTES) {
        free(text);
        json_free(ef);
        send_err(rq, 400, "effect too large");
        return;
    }
    {
        char *t = malloc(len + 2);
        memcpy(t, text, len);
        t[len] = '\n';
        t[len + 1] = '\0';
        free(text);
        text = t;
    }
    mkdir_p(EFF_USER, 0755);
    if (write_file_atomic(path, text, strlen(text), 0644) != 0) {
        free(text);
        json_free(ef);
        send_err(rq, 500, "cannot write effect file");
        return;
    }
    free(text);
    pthread_mutex_lock(&G);
    custom_reload();
    pthread_mutex_unlock(&G);
    wake_up();
    r = jobj();
    jset(r, "ok", jbool(1));
    jset(r, "id", jstr(id));
    jset(r, "effect", ef);
    send_json(rq, 200, r);
}

static void api_effects_delete(Req *rq, const Json *data)
{
    char id[80], path[760];
    int builtin = 0;
    Json *r;
    py_str(jget(data, "id"), id, sizeof(id));
    if (!eid_path(id, path, sizeof(path), &builtin)) { send_err(rq, 400, "invalid effect id"); return; }
    if (builtin) { send_err(rq, 400, "built-in effects cannot be deleted"); return; }
    if (unlink(path) != 0) { send_err(rq, 404, "effect not found"); return; }
    pthread_mutex_lock(&G);
    custom_reload();
    pthread_mutex_unlock(&G);
    wake_up();
    r = jobj();
    jset(r, "ok", jbool(1));
    send_json(rq, 200, r);
}
