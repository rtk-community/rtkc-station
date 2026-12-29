/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Routes du récepteur en maintenance. Inclus à la fin de station-reseau/src/st_api.c
 * après st_api_caster.inc, qui contient les extracteurs JSON communs.
 * Le travail sur le récepteur reste dans st_rxsetup.c. */

/* Garde : jeton de maintenance puis port permis. */
typedef struct {
    st_rxhost *h;
    bool (*check)(void *g, const st_req *r, st_resp *out);
    bool (*allowed)(void *g, const st_setup_input *in, st_resp *out);
    void *g;
} rx_gate;

/* ---- Corps JSON : SetupInput, SurveyReq, RxReq, RestoreReq -------------------------------------- */
static bool input_body(const sj *in, st_setup_input *i, bool *bad)
{
    *i = (st_setup_input){0};
    if (!in || in->kind != SJ_OBJ || sj_count_key(in, "kind") != 1) {
        *bad = true;
        return false;
    }
    const char *k;
    size_t kn;
    if (!sj_as_str(sj_get(in, "kind"), &k, &kn)) {
        *bad = true;
        return false;
    }
    if (kn == 6 && !memcmp(k, "serial", 6)) {
        uint64_t u = 0;
        if (!jstr(in, "device", true, false, &i->device, bad)) return false;
        if (!jnum(in, "baud", UINT32_MAX, true, &i->has_baud, &u, bad)) return false;
        i->baud = (uint32_t)u;
        return true;
    }
    if (kn == 3 && !memcmp(k, "tcp", 3)) {
        i->tcp = true;
        return jstr(in, "address", true, false, &i->address, bad);
    }
    *bad = true;
    return false;
}

/* Champ `key` (requis) de type `SetupInput`. */
static bool input_of(const sj *o, const char *key, st_setup_input *i, bool *bad)
{
    *i = (st_setup_input){0};
    if (sj_count_key(o, key) != 1) {
        *bad = true;
        return false;
    }
    return input_body(sj_get(o, key), i, bad);
}

static bool rxreq_of(const sj *o, int op, st_rxreq *r, bool *bad)
{
    bool restore = op == 2;
    *r = (st_rxreq){.rate_hz = 1};
    if (!input_of(o, "input", &r->input, bad)) return false;
    bool has;
    uint64_t u = 0;
    if (restore) {
        if (!jstr(o, "backup", true, false, &r->backup, bad)) return false;
    } else if (op == 4) {
        if (!jbool(o, "save_only", &r->save_only, bad)) return false;
        if (r->input.tcp || !r->input.has_baud || !r->input.baud || sj_count_key(o, "model") ||
            sj_count_key(o, "uart_baud") || sj_count_key(o, "rate_hz") || sj_count_key(o, "persist")) {
            *bad = true;
            return false;
        }
        if (sj_count_key(o, "port") && !jstr(o, "port", true, false, &r->port, bad)) return false;
    } else {
        if (!jstr(o, "model", true, false, &r->model, bad)) return false;
        if (!jstr(o, "port", true, false, &r->port, bad)) return false;
        if (!jnum(o, "rate_hz", UINT32_MAX, false, &has, &u, bad)) return false;
        if (has) r->rate_hz = (uint32_t)u;
    }
    if (!jbool(o, "persist", &r->persist, bad)) return false;
    if (!jbool(o, "confirm", &r->confirm, bad)) return false;
    if (restore) return true;
    if (!jnum(o, "uart_baud", UINT32_MAX, true, &r->has_uart_baud, &u, bad)) return false;
    r->uart_baud = (uint32_t)u;
    if (sj_count_key(o, "login") > 1) {
        *bad = true;
        return false;
    }
    const sj *l = sj_get(o, "login");
    if (l && l->kind != SJ_NULL) {
        if (l->kind != SJ_OBJ) {
            *bad = true;
            return false;
        }
        if (!jstr(l, "user", true, false, &r->user, bad)) return false;
        if (!jstr(l, "password", true, false, &r->password, bad)) return false;
        if (!jbool(l, "save", &r->login_save, bad)) return false;
        if (op == 4 && r->login_save) {
            *bad = true;
            return false;
        }
        r->has_login = true;
    }
    return true;
}

/* ---- Réponses différées ------------------------------------------------------------------------ */
typedef struct {
    st_rxhost *h;
    int op; /* 0 aperçu, 1 envoi, 2 retour arrière, 3 détection, 4 réglage conseillé */
    st_setup_input in;
    st_rxreq req;
} rx_pending;

static void rx_reply(st_later *l, int status, sj *body)
{
    st_resp out = {0};
    if (status > 0)
        json_resp(&out, status, body);
    else
        sj_free(body);
    st_later_reply(l, &out);
}

static void rx_done(void *arg, int status, sj *body) { rx_reply(arg, status, body); }

/* La requête différée vit jusqu'au dernier accusé, y compris si le
 * navigateur est parti. Le fil du récepteur a déjà rendu le verrou. */
static void configure_done(void *arg, int status, sj *body)
{
    if (status > 0) {
        ge_ds e = {0};
        (void)st_maint_close(st_later_api(arg)->maint, "réglage terminé", &e);
        ge_ds_free(&e);
    }
    rx_reply(arg, status, body);
}

static void rx_pending_free(void *arg)
{
    rx_pending *p = arg;
    st_setup_input_free(&p->in);
    st_rxreq_free(&p->req);
    free(p);
}

static void rx_later(st_later *l, void *arg)
{
    rx_pending *p = arg;
    if (p->op == 3) {
        if (!st_rxhost_detect(p->h, &p->in, rx_done, l)) rx_reply(l, 500, st_rx_err_json("internal", "mémoire épuisée"));
    } else {
        int st;
        sj *b;
        st_rxhost_done done = p->op == 4 ? configure_done : rx_done;
        if (!st_rxhost_receiver(p->h, p->op, &p->req, done, l, &st, &b)) rx_reply(l, st, b);
    }
    rx_pending_free(p);
}

static bool rx_defer(st_resp *out, rx_pending *p)
{
    if (!p) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return false;
    }
    out->later = rx_later;
    out->later_arg = p;
    out->later_free = rx_pending_free;
    return true;
}

/* ---- Routes ----------------------------------------------------------------------------------- */
static void rx_route_detect(const rx_gate *g, const st_req *r, st_resp *out)
{
    sj *v = setup_json(r, "SetupInput", out);
    if (!v) return;
    st_setup_input in;
    bool bad = false;
    input_body(v, &in, &bad);
    sj_free(v);
    if (bad) {
        st_setup_input_free(&in);
        setup_data_refused(out);
        return;
    }
    if (!g->check(g->g, r, out) || !g->allowed(g->g, &in, out)) {
        st_setup_input_free(&in);
        return;
    }
    rx_pending *p = calloc(1, sizeof *p);
    if (p) {
        p->h = g->h;
        p->op = 3;
        p->in = in;
    } else {
        st_setup_input_free(&in);
    }
    (void)rx_defer(out, p);
}

static void rx_route_receiver(const rx_gate *g, int op, const st_req *r, st_resp *out)
{
    sj *v = setup_json(r, op == 2 ? "RestoreReq" : "RxReq", out);
    if (!v) return;
    st_rxreq q;
    bool bad = false;
    if (!rxreq_of(v, op, &q, &bad)) bad = true;
    sj_free(v);
    if (bad) {
        st_rxreq_free(&q);
        setup_data_refused(out);
        return;
    }
    if (!g->check(g->g, r, out) || !g->allowed(g->g, &q.input, out)) {
        st_rxreq_free(&q);
        return;
    }
    if (op == 4) q.observed = ((st_api *)g->g)->maintenance_observed;
    rx_pending *p = calloc(1, sizeof *p);
    if (p) {
        p->h = g->h;
        p->op = op;
        p->req = q;
    } else {
        st_rxreq_free(&q);
    }
    (void)rx_defer(out, p);
}

static void rx_route_survey(const rx_gate *g, const st_req *r, st_resp *out)
{
    if (!strcmp(r->method, "POST")) {
        sj *v = setup_json(r, "SurveyReq", out);
        if (!v) return;
        st_setup_input in;
        bool bad = false, has = false;
        uint64_t secs = 0;
        if (input_of(v, "input", &in, &bad) && jnum(v, "seconds", UINT64_MAX, false, &has, &secs, &bad) && !has)
            bad = true;
        sj_free(v);
        if (bad) {
            st_setup_input_free(&in);
            setup_data_refused(out);
            return;
        }
        if (!g->check(g->g, r, out) || !g->allowed(g->g, &in, out)) {
            st_setup_input_free(&in);
            return;
        }
        uint64_t s = secs < 30 ? 30 : secs > 86400 ? 86400 : secs;
        bool ok = st_rxhost_survey_start(g->h, &in, s);
        st_setup_input_free(&in);
        sj *o = sj_obj();
        if (ok && sj_set(o, "started", sj_bool(true)) && sj_set(o, "seconds", sj_u64(s)))
            json_resp(out, 200, o);
        else {
            sj_free(o);
            err(out, 500, "internal", "moyenne impossible à lancer", true);
        }
        return;
    }
    if (!g->check(g->g, r, out)) return;
    if (!strcmp(r->method, "DELETE")) {
        st_rxhost_survey_stop(g->h);
        sj *o = sj_obj();
        if (sj_set(o, "stopped", sj_bool(true)))
            json_resp(out, 200, o);
        else
            sj_free(o);
        return;
    }
    out->status = 200;
    hdr(out, "content-type", "application/json");
    st_rxhost_survey_json(g->h, &out->body);
}

/* ---- Station en service (setup::Maintenance) ---------------------------------------------------- */
static bool maint_gate_check(void *g, const st_req *r, st_resp *out)
{
    const char *code = "", *msg = "";
    int st = st_maint_setup_check(((st_api *)g)->maint, hv(r, "x-setup-code"), &code, &msg);
    if (!st) return true;
    err(out, st, code, msg, false);
    return false;
}

/* Envoi d'un profil, choisi ou conseillé, retour à un profil d'avant : le jeton, puis une session. */
static bool maint_gate_session(void *g, const st_req *r, st_resp *out)
{
    if (!maint_gate_check(g, r, out)) return false;
    ctx_t c = {.a = g, .r = r, .local = demande_locale(r), .session = mark_session(g, r)};
    bool refus = need_session(&c, out);
    free(c.session);
    return !refus;
}

static bool maint_gate_allowed(void *g, const st_setup_input *in, st_resp *out)
{
    if (st_maint_setup_allowed(((st_api *)g)->maint, !in->tcp, in->tcp ? in->address : in->device)) return true;
    err(out, 403, "port_not_in_maintenance", "ce port n'est pas celui du récepteur en maintenance", false);
    return false;
}

static bool configure_allowed(void *g, const st_setup_input *in, st_resp *out)
{
    if (st_maint_configure_target(((st_api *)g)->maint, in->device, in->baud)) return true;
    err(out, 403, "port_not_in_maintenance", "le port ou la vitesse a changé", false);
    return false;
}

static rx_gate maint_gate(ctx_t *c) { return (rx_gate){c->a->rx, maint_gate_check, maint_gate_allowed, c->a}; }

static void rx_detect_route(ctx_t *c, st_resp *out)
{
    rx_gate g = maint_gate(c);
    rx_route_detect(&g, c->r, out);
}

static void rx_survey_route(ctx_t *c, st_resp *out)
{
    rx_gate g = maint_gate(c);
    rx_route_survey(&g, c->r, out);
}

static void rx_preview_route(ctx_t *c, st_resp *out)
{
    rx_gate g = maint_gate(c);
    rx_route_receiver(&g, 0, c->r, out);
}

static void rx_configure_route(ctx_t *c, st_resp *out)
{
    rx_gate g = maint_gate(c);
    g.check = maint_gate_session;
    g.allowed = configure_allowed;
    rx_route_receiver(&g, 4, c->r, out);
}

static void rx_apply_route(ctx_t *c, st_resp *out)
{
    rx_gate g = maint_gate(c);
    g.check = maint_gate_session;
    rx_route_receiver(&g, 1, c->r, out);
}

static void rx_restore_route(ctx_t *c, st_resp *out)
{
    rx_gate g = maint_gate(c);
    g.check = maint_gate_session;
    rx_route_receiver(&g, 2, c->r, out);
}

static bool maint_rx_lock(void *m) { return st_maint_rx_try_lock(m); }
static void maint_rx_unlock(void *m) { st_maint_rx_unlock(m); }
static void maint_survey_stop(void *h) { st_rxhost_survey_stop(h); }
