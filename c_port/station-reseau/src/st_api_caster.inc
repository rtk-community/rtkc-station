/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* POST /api/setup/test-caster sur la Station en service. Les extracteurs
 * JSON restent communs à cette route et à la maintenance du récepteur. */
#include "station/st_cli.h"
#include "station/st_ntrip.h"
#include "station/st_setup.h"
#include "station/st_valid.h"

/* Acceptation de serde (champs inconnus ignorés, défauts, champ en double refusé). Le texte des
 * refus de syntaxe (400) est celui de serde_json ; celui d'un refus de données (422) garde le
 * préfixe d'axum, sans le détail de serde (écart voulu, voir README). */
static bool jstr(const sj *o, const char *k, bool required, bool opt, char **out, bool *bad)
{
    *out = nullptr;
    if (sj_count_key(o, k) > 1) {
        *bad = true;
        return false;
    }
    const sj *v = sj_get(o, k);
    bool present = false;
    for (size_t i = 0; i < o->o.n; i++) present |= !strcmp(o->o.m[i].k, k);
    if (!present) {
        if (required) *bad = true;
        return !required;
    }
    if (opt && (!v || v->kind == SJ_NULL)) return true;
    const char *p;
    size_t n;
    if (!v || !sj_as_str(v, &p, &n) || strlen(p) != n) {
        /* chaîne avec NUL : acceptée par serde, refusée ici (écart voulu : chemins et noms C) */
        *bad = true;
        return false;
    }
    *out = st_strndup(p, n);
    if (!*out) *bad = true;
    return *out != nullptr;
}

static bool jnum(const sj *o, const char *k, uint64_t max, bool opt, bool *has, uint64_t *out, bool *bad)
{
    *has = false;
    if (sj_count_key(o, k) > 1) {
        *bad = true;
        return false;
    }
    bool present = false;
    for (size_t i = 0; i < o->o.n; i++) present |= !strcmp(o->o.m[i].k, k);
    if (!present) return true;
    const sj *v = sj_get(o, k);
    if (opt && (!v || v->kind == SJ_NULL)) return true;
    uint64_t u;
    if (!v || v->kind != SJ_U64 || !sj_as_u64(v, &u) || u > max) {
        *bad = true;
        return false;
    }
    *has = true;
    *out = u;
    return true;
}

static bool jbool(const sj *o, const char *k, bool *out, bool *bad)
{
    if (sj_count_key(o, k) > 1) {
        *bad = true;
        return false;
    }
    bool present = false;
    for (size_t i = 0; i < o->o.n; i++) present |= !strcmp(o->o.m[i].k, k);
    if (!present) return true;
    if (!sj_as_bool(sj_get(o, k), out)) {
        *bad = true;
        return false;
    }
    return true;
}

static bool caster_of(const sj *o, st_caster_req *c, bool *bad)
{
    *c = (st_caster_req){.port = 2101, .version = 2};
    if (!o || o->kind != SJ_OBJ) {
        *bad = true;
        return false;
    }
    bool has;
    uint64_t u = 0;
    jstr(o, "host", true, false, &c->host, bad);
    if (!*bad && jnum(o, "port", 65535, false, &has, &u, bad) && has) c->port = (uint16_t)u;
    if (!*bad) jstr(o, "mountpoint", true, false, &c->mountpoint, bad);
    if (!*bad) jstr(o, "user", false, true, &c->user, bad);
    if (!*bad) jstr(o, "password", true, false, &c->password, bad);
    if (!*bad && jnum(o, "version", 255, false, &has, &u, bad) && has) c->version = (uint8_t)u;
    if (!*bad) jbool(o, "tls", &c->tls, bad);
    return !*bad;
}

/* `Json<T>` : Content-Type, syntaxe (texte de serde_json, 400), puis données (422). Rend
 * l'objet lu, ou nullptr et la réponse de refus. */
static sj *setup_json(const st_req *r, const char *name, st_resp *out)
{
    if (!json_content_type(r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return nullptr;
    }
    sj *v = sj_parse(r->body, r->body_n);
    if (v && v->kind == SJ_OBJ) {
        sj_free(v);
        v = sj_parse_multi(r->body, r->body_n);
    }
    if (!v) {
        /* syntaxe : texte de serde_json par l'extracteur commun (400) */
        sf_value none[1];
        ge_ds m = {0};
        int st = st_serde_struct(r->body, r->body_n, name, nullptr, 0, none, &m);
        if (st < 0)
            err(out, 500, "internal", "mémoire épuisée", true);
        else
            text_resp(out, st ? st : 400, m.s ? m.s : "");
        ge_ds_free(&m);
        return nullptr;
    }
    if (v->kind != SJ_OBJ) {
        /* Écart voulu : la forme positionnelle (tableau) des structures n'est pas acceptée. */
        sj_free(v);
        text_resp(out, 422, "Failed to deserialize the JSON body into the target type");
        return nullptr;
    }
    return v;
}

static void setup_data_refused(st_resp *out)
{
    text_resp(out, 422, "Failed to deserialize the JSON body into the target type");
}

/* ---- test_caster ------------------------------------------------------------------------- */
typedef struct {
    st_caster_req c;
    st_api *app;
    st_later *l;
    st_ntrip_open *open;
    struct event *timer;
    char *user;
} tc_t;

/* La réservation appartient à la réponse dès son acceptation. Elle est
 * rendue aussi si le navigateur ferme la page avant la fin de l'essai. */
static void tc_free(void *arg)
{
    tc_t *t = arg;
    t->app->caster_busy = false;
    if (t->open) st_ntrip_open_cancel(t->open);
    if (t->timer) event_free(t->timer);
    st_caster_req_free(&t->c);
    free(t->user);
    free(t);
}

static void tc_gone(void *arg)
{
    tc_t *t = arg;
    st_resp out = {0};
    st_later_reply(t->l, &out);
    tc_free(t);
}

static void tc_reply(tc_t *t, bool ok, const char *code, const char *msg)
{
    st_resp out = {0};
    sj *o = sj_obj();
    if (o && sj_set(o, "ok", sj_bool(ok)) && sj_set(o, "code", sj_str(code)) && sj_set(o, "message", sj_str(msg)))
        json_resp(&out, 200, o);
    else {
        sj_free(o);
        err(&out, 500, "internal", "mémoire épuisée", true);
    }
    st_later_reply(t->l, &out);
    tc_free(t);
}

static void tc_done(void *arg, st_ntrip_conn *c, st_ntrip_err *e)
{
    tc_t *t = arg;
    t->open = nullptr;
    if (c) {
        /* Après l'accord du caster, fermeture sans transmettre de corrections. */
        st_ntrip_conn_free(c);
        tc_reply(t, true, "ok", "Le caster accepte cette source.");
        return;
    }
    switch (e ? e->kind : ST_NTRIP_OTHER) {
    case ST_NTRIP_UNAUTHORIZED: tc_reply(t, false, "auth_refused", "Mot de passe ou utilisateur refusé par le caster."); break;
    case ST_NTRIP_MOUNTPOINT_NOT_FOUND:
        tc_reply(t, false, "not_found", "Point de montage inconnu de ce caster (ou refus d'accès, selon le caster).");
        break;
    case ST_NTRIP_CONFLICT: tc_reply(t, false, "conflict", "Ce point de montage est déjà alimenté par une autre source."); break;
    default: tc_reply(t, false, "network", e && e->text.s ? e->text.s : ""); break;
    }
    /* Le client NTRIP libère e au retour de ce rappel. */
}

static void tc_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    tc_t *t = arg;
    tc_reply(t, false, "timeout", "Le caster ne répond pas.");
}

static void tc_start(st_later *l, void *arg)
{
    tc_t *t = arg;
    t->l = l;
    st_later_on_gone(l, tc_gone, t);
    struct event_base *base = t->app->base;
    ge_sv mp = ge_sv_trim(ge_sv_cstr(t->c.mountpoint));
    t->user = t->c.user && ge_sv_trim(ge_sv_cstr(t->c.user)).n ? st_strdup(t->c.user) : st_strndup(mp.p, mp.n);
    st_ntrip_ep ep = {.host = t->c.host, .port = t->c.port, .user = t->user, .password = t->c.password,
                      .agent = st_prov_texte("NTRIP RtkcStation/" ST_VERSION, "NTRIP RTKCStation/" ST_VERSION), .tls = t->c.tls};
    t->timer = evtimer_new(base, tc_timeout, t);
    struct timeval tv = {12, 0};
    if (!t->user || !t->timer || evtimer_add(t->timer, &tv)) {
        tc_reply(t, false, "network", "mémoire épuisée");
        return;
    }
    t->open = st_ntrip_connect(base, &ep, t->c.mountpoint, t->c.version == 1 ? ST_NTRIP_SOURCE_V1 : ST_NTRIP_SOURCE_V2,
                               tc_done, t);
    if (!t->open) tc_reply(t, false, "network", "mémoire épuisée");
}

static void test_caster(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (c->a->caster_busy) {
        err(out, 409, "caster_busy", "Un essai de connexion est déjà en cours.", true);
        return;
    }
    sj *v = setup_json(c->r, "CasterReq", out);
    if (!v) return;
    tc_t *t = calloc(1, sizeof *t);
    if (!t) {
        sj_free(v);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    bool bad = false;
    caster_of(v, &t->c, &bad);
    sj_free(v);
    if (bad) {
        st_caster_req_free(&t->c);
        free(t);
        setup_data_refused(out);
        return;
    }
    t->app = c->a;
    c->a->caster_busy = true;
    out->later = tc_start;
    out->later_arg = t;
    out->later_free = tc_free;
}
