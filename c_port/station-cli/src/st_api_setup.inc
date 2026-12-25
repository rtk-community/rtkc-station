/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Assistant de mise en route autonome (station-core/src/setup.rs : `run`, `run_add`, `serve`,
 * `router`, `ports`, `serial_candidates`, `test_caster`, `save`) sur libevent.
 * Inclus à la fin de station-reseau/src/st_api.c (réponses, extracteur JSON, envoi, réponses
 * différées) ; lot A, tranche 2, point 7 (station-cli). Les routes du récepteur (`detect`,
 * `survey`, `receiver/{preview,apply,restore}`) sont dans st_api_rx.inc, inclus après.
 *
 * Écart voulu avec le Rust : le code de mise en route n'existe plus. L'assistant s'ouvre avec le mot de
 * passe de la page (celui d'origine sur une Station neuve), par /api/login, comme la Station en service ;
 * la session sert encore après le redémarrage. */
#include <dirent.h>
#include <signal.h>
#include <math.h>

#include "station/st_cli.h"
#include "station/st_ntrip.h"
#include "station/st_setup.h"
#include "station/st_valid.h"
#include "../../station-cli/src/cli_int.h"

/* Accès : le mot de passe et les sessions de la page, avec les fonctions de la Station en service
 * (login_open, mark_session, garde_admise). `api` ne porte que ce qu'elles lisent : dossier, connexion,
 * sessions, limites d'essais, noms d'hôtes déclarés. */
struct st_setup_app {
    bool master, add;
    const char *config, *listen;
    st_api api;
    st_config vide;      /* configuration lue par la connexion : aucun courriel */
    const char *session; /* session de la demande en cours, ou nullptr */
    struct event_base *base;
    struct event *bye;
    int exit_code;
    int signo; /* SIGTERM ou SIGINT reçu */
    st_rxhost *rx; /* récepteur : détection, moyenne, configuration */
};
typedef struct st_setup_app setup_app;

/* Routes du récepteur (st_api_rx.inc). */
static void setup_rx_route(setup_app *a, const char *p, const st_req *r, st_resp *out);
static void rx_later(st_later *l, void *arg);
static void rx_pending_free(st_resp *out);

/* Signal d'arrêt : fin de la boucle, mémoire rendue, puis le même signal (st_cli_main), comme le
 * processus Rust qu'il tue. */
static void setup_signal(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    setup_app *a = arg;
    a->signo = (int)fd;
    event_base_loopbreak(a->base);
}

/* Session exigée ; sinon le refus 401 dans out. */
static bool setup_check(setup_app *a, const st_req *r, st_resp *out)
{
    ctx_t c = {.a = &a->api, .r = r, .session = (char *)a->session};
    return !need_login(&c, out);
}

/* `serial_candidates()` : celle de l'API (st_api.c). */
static void setup_ports(setup_app *a, const st_req *r, st_resp *out)
{
    if (!setup_check(a, r, out)) return;
    st_config c;
    bool loaded = false;
    if (a->add) {
        st_err e = {0};
        loaded = config_load_cli(a->config, &c, &e) == 0;
        st_err_free(&e);
    }
    sj *all = serial_candidates(), *keep = sj_arr();
    for (size_t i = 0; all && keep && i < all->a.n; i++) {
        const sj *p = all->a.v[i];
        bool used = false;
        static const char *const K[] = {"path", "device"};
        for (size_t k = 0; k < 2 && loaded && !used; k++) {
            const char *v;
            size_t vn;
            if (!sj_as_str(sj_get(p, K[k]), &v, &vn)) continue;
            for (size_t q = 0; q < c.n_pipelines && !used; q++)
                for (size_t j = 0; j < c.pipelines[q].n_inputs && !used; j++) {
                    const st_input *in = &c.pipelines[q].inputs[j];
                    used = in->kind == ST_IN_SERIAL && in->device && strlen(in->device) == vn && !memcmp(in->device, v, vn);
                }
        }
        if (!used && !sj_push(keep, sj_clone(p))) break;
    }
    if (loaded) st_config_free(&c);
    sj_free(all);
    sj *o = sj_obj();
    if (o && keep && sj_set(o, "ports", keep) && sj_set(o, "add", sj_bool(a->add)))
        json_resp(out, 200, o);
    else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
}

/* ---- Corps JSON : CasterReq, SaveReq ----------------------------------------------------- */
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
    return true;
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

static bool f64_of(const sj *v, double *out)
{
    if (!v) return false;
    if (v->kind == SJ_F64) *out = v->f;
    else if (v->kind == SJ_U64) *out = (double)v->u;
    else if (v->kind == SJ_I64) *out = (double)v->i;
    else return false;
    return true;
}

static bool save_of(const sj *o, st_save_req *r, bool *bad)
{
    *r = (st_save_req){0};
    uint64_t u = 0;
    if (!jstr(o, "name", false, false, &r->name, bad)) return false;
    if (!r->name) r->name = st_strdup("");
    if (!jstr(o, "update_signing_key", false, true, &r->update_signing_key, bad)) return false;
    /* input : énumération à étiquette interne `kind` */
    if (sj_count_key(o, "input") != 1) {
        *bad = true;
        return false;
    }
    const sj *in = sj_get(o, "input");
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
        if (!jstr(in, "device", true, false, &r->input.device, bad)) return false;
        if (!jnum(in, "baud", UINT32_MAX, true, &r->input.has_baud, &u, bad)) return false;
        r->input.baud = (uint32_t)u;
    } else if (kn == 3 && !memcmp(k, "tcp", 3)) {
        r->input.tcp = true;
        if (!jstr(in, "address", true, false, &r->input.address, bad)) return false;
    } else {
        *bad = true;
        return false;
    }
    if (sj_count_key(o, "position") > 1) {
        *bad = true;
        return false;
    }
    const sj *p = sj_get(o, "position");
    if (p && p->kind != SJ_NULL) {
        static const char *const L[] = {"lat", "lon", "h"};
        double *d[] = {&r->lat, &r->lon, &r->h};
        if (p->kind != SJ_OBJ) {
            *bad = true;
            return false;
        }
        for (size_t i = 0; i < 3; i++)
            if (sj_count_key(p, L[i]) != 1 || !f64_of(sj_get(p, L[i]), d[i])) {
                *bad = true;
                return false;
            }
        r->has_position = true;
    }
    if (!jnum(o, "station_id", 65535, true, &r->has_station_id, &u, bad)) return false;
    r->station_id = (uint16_t)u;
    if (!jstr(o, "antenna", false, true, &r->antenna, bad)) return false;
    if (!jstr(o, "frame", false, true, &r->frame, bad)) return false;
    if (!jstr(o, "origin", false, true, &r->origin, bad)) return false;
    if (sj_count_key(o, "caster") != 1) {
        *bad = true;
        return false;
    }
    return caster_of(sj_get(o, "caster"), &r->caster, bad);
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
    setup_app *app;
    st_later *l;
    st_ntrip_open *open;
    struct event *timer;
    char *user;
} tc_t;

static void tc_reply(tc_t *t, bool ok, const char *code, const char *msg)
{
    st_resp out = {0};
    sj *o = sj_obj();
    if (o && sj_set(o, "ok", sj_bool(ok)) && sj_set(o, "code", sj_str(code)) && sj_set(o, "message", sj_str(msg)))
        json_resp(&out, 200, o);
    else
        sj_free(o);
    st_later_reply(t->l, &out);
    if (t->timer) event_free(t->timer);
    st_caster_req_free(&t->c);
    free(t->user);
    free(t);
}

static void tc_done(void *arg, st_ntrip_conn *c, st_ntrip_err *e)
{
    tc_t *t = arg;
    t->open = nullptr;
    if (c) {
        /* la connexion d'essai est refermée aussitôt : rien n'est envoyé au caster */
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
    if (e) st_ntrip_err_free(e);
}

static void tc_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    tc_t *t = arg;
    if (t->open) st_ntrip_open_cancel(t->open);
    t->open = nullptr;
    tc_reply(t, false, "timeout", "Le caster ne répond pas.");
}

static void tc_start(st_later *l, void *arg)
{
    tc_t *t = arg;
    t->l = l;
    struct event_base *base = t->app->base;
    ge_sv mp = ge_sv_trim(ge_sv_cstr(t->c.mountpoint));
    t->user = t->c.user && ge_sv_trim(ge_sv_cstr(t->c.user)).n ? st_strdup(t->c.user) : st_strndup(mp.p, mp.n);
    st_ntrip_ep ep = {.host = t->c.host, .port = t->c.port, .user = t->user, .password = t->c.password,
                      .agent = st_prov_texte("NTRIP RtkcStation/" ST_VERSION, "NTRIP RTKCStation/" ST_VERSION), .tls = t->c.tls};
    t->timer = evtimer_new(base, tc_timeout, t);
    struct timeval tv = {12, 0};
    if (!t->timer || evtimer_add(t->timer, &tv)) {
        tc_reply(t, false, "network", "mémoire épuisée");
        return;
    }
    t->open = st_ntrip_connect(base, &ep, t->c.mountpoint, t->c.version == 1 ? ST_NTRIP_SOURCE_V1 : ST_NTRIP_SOURCE_V2,
                               tc_done, t);
    if (!t->open) tc_reply(t, false, "network", "mémoire épuisée");
}

static void setup_test_caster(setup_app *a, const st_req *r, st_resp *out)
{
    sj *v = setup_json(r, "CasterReq", out);
    if (!v) return;
    tc_t *t = calloc(1, sizeof *t);
    bool bad = false;
    if (!t) {
        sj_free(v);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    caster_of(v, &t->c, &bad);
    sj_free(v);
    if (bad) {
        st_caster_req_free(&t->c);
        free(t);
        setup_data_refused(out);
        return;
    }
    if (!setup_check(a, r, out)) {
        st_caster_req_free(&t->c);
        free(t);
        return;
    }
    t->app = a;
    out->later = tc_start;
    out->later_arg = t;
}

/* ---- save -------------------------------------------------------------------------------- */
static void setup_bye(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    setup_app *a = arg;
    a->exit_code = 0;
    event_base_loopbreak(a->base);
}

/* Arrêt différé : la réponse part d'abord. */
static void setup_arret(setup_app *a)
{
    if (!a->base) return; /* essais sans réseau */
    if (!a->bye) a->bye = evtimer_new(a->base, setup_bye, a);
    struct timeval tv = {1, 500000};
    if (a->bye) (void)evtimer_add(a->bye, &tv);
}

/* `/api/vigie/restauration/{apercu,appliquer}` d'une Station neuve : le code de la Station en service. */
static void setup_restauration(setup_app *a, ctx_t *c, bool appliquer, st_resp *out)
{
    if (!resto_session(c, out)) return;
    st_resto_lieu l = {.config_path = a->config, .neuf = true, .listen = a->listen};
    if (a->add) {
        st_resto_refus e = {.code = "existe"};
        resto_refus(out, &e);
    } else if (!appliquer) {
        resto_apercu(c, out, l);
    } else if (resto_appliquer(c, out, l, a->api.dir)) {
        setup_arret(a);
    }
}

static void setup_save(setup_app *a, const st_req *r, st_resp *out)
{
    sj *v = setup_json(r, "SaveReq", out);
    if (!v) return;
    st_save_req q;
    bool bad = false;
    save_of(v, &q, &bad);
    sj_free(v);
    if (bad) {
        st_save_req_free(&q);
        setup_data_refused(out);
        return;
    }
    st_config cfg = {0}, full = {0};
    bool has_cfg = false, has_full = false;
    ge_ds e = {0}, dir = {0};
    char *id = nullptr;
    if (!setup_check(a, r, out)) goto out;
    if (!q.caster.password[0] || !ge_sv_trim(ge_sv_cstr(q.caster.mountpoint)).n ||
        !ge_sv_trim(ge_sv_cstr(q.caster.host)).n) {
        err(out, 422, "invalid", "caster : adresse, point de montage et mot de passe requis", false);
        goto out;
    }
    if (!st_setup_build_config(&q, &cfg, &e)) {
        err(out, 422, "invalid", e.s ? e.s : "", false);
        goto out;
    }
    has_cfg = true;
    free(cfg.listen);
    cfg.listen = st_strdup(a->listen);
    {
        st_err ve = {0};
        if (cli_validate(&cfg, st_edition_mode(a->master), &ve)) {
            st_err_alt(&e, &ve);
            st_err_free(&ve);
            err(out, 422, "invalid", e.s ? e.s : "", false);
            goto out;
        }
    }
    if (!st_rs_parent(a->config, &dir)) ge_ds_cat(&dir, ".");
    if (!dir.s) ge_ds_cat(&dir, "");
    int w;
    if (a->add) {
        if (st_setup_add_receiver(a->config, &cfg, st_edition_mode(a->master), &full, &id, &e)) {
            err(out, 422, "invalid", e.s ? e.s : "", false);
            goto out;
        }
        has_full = true;
        ge_ds sn = {0};
        st_ds_printf(&sn, "caster-%s", id);
        w = st_setup_write_files(dir.s, a->config, &full, q.caster.password, sn.s, nullptr, &e);
        ge_ds_free(&sn);
    } else {
        struct stat sb;
        if (stat(a->config, &sb) == 0) {
            err(out, 409, "exists", "une configuration existe déjà : l'assistant ne la remplace pas", false);
            goto out;
        }
        w = st_setup_write_files(dir.s, a->config, &cfg, q.caster.password, "caster", nullptr, &e);
    }
    if (w) {
        ge_ds m = {0};
        st_ds_printf(&m, "%s (le dossier de configuration doit être accessible en écriture pendant la mise en route)",
                     e.s ? e.s : "");
        err(out, 500, "write_failed", m.s ? m.s : "", false);
        ge_ds_free(&m);
        goto out;
    }
    st_log("info", "station_core::setup", "assistant : configuration enregistrée dans %s ; redémarrage", a->config);
    setup_arret(a);
    {
        sj *o = sj_obj();
        if (o && sj_set(o, "saved", sj_bool(true)) && sj_set(o, "restart_in_s", sj_u64(2)))
            json_resp(out, 200, o);
        else
            sj_free(o);
    }
out:
    if (has_cfg) st_config_free(&cfg);
    if (has_full) st_config_free(&full);
    free(id);
    ge_ds_free(&e);
    ge_ds_free(&dir);
    st_save_req_free(&q);
}

/* ---- Routeur ----------------------------------------------------------------------------- */
static void setup_html(st_resp *out)
{
    const st_ui_file *f = st_ui_find("setup.html");
    out->status = 200;
    hdr(out, "cache-control", "no-store");
    hdr(out, "x-content-type-options", "nosniff");
    hdr(out, "content-type", "text/html; charset=utf-8");
    if (f) ge_ds_catn(&out->body, (const char *)f->data, f->len);
}

static void setup_static_json(st_resp *out, bool health)
{
    sj *o = sj_obj();
    if (o && (!health || sj_set(o, "ok", sj_bool(true))) && sj_set(o, "setup", sj_bool(true)))
        json_resp(out, 200, o);
    else
        sj_free(o);
}

/* La demande est admise (garde_admise) ; c : adresse locale et session. */
static void setup_route(setup_app *a, ctx_t *cx, st_resp *out)
{
    const st_req *r = cx->r;
    a->session = cx->session;
    const char *p = r->path, *m = r->method;
    bool get = !strcmp(m, "GET") || !strcmp(m, "HEAD"), post = !strcmp(m, "POST"), del = !strcmp(m, "DELETE");
#define ONLY(cond, allow)                                                                                             \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            out->status = 405;                                                                                        \
            hdr(out, "allow", allow);                                                                                 \
            return;                                                                                                   \
        }                                                                                                             \
    } while (0)
    if (strncmp(p, "/ui/", 4) == 0 && p[4] && !strchr(p + 4, '/')) {
        ONLY(get, "GET,HEAD");
        bool nul = false;
        char *name = pct_decode(p + 4, strlen(p + 4), &nul);
        if (!name) {
            text_resp(out, 400, "Invalid URL: Cannot parse `name` with value `…`");
            return;
        }
        ui_script(cx, out, nul ? "" : name);
        free(name);
        return;
    }
    /* ---- Interface Vigie de l'assistant (PROPRE AU C, le
     * Rust répond 404). /vigie et /vigie/ mènent à l'assistant Vigie (mise-en-route.html) ; tout
     * autre /vigie/{nom} : vigie_ui (liste fermée intégrée au programme, politique ST_CSP_VIGIE). */
    if (!strcmp(p, "/vigie") || !strcmp(p, "/vigie/")) {
        ONLY(get, "GET,HEAD");
        out->status = 302;
        hdr(out, "location", "/vigie/mise-en-route.html");
        hdr(out, "cache-control", "no-store");
        return;
    }
    if (vigie_ui(r, out)) return;
    /* ---- fin du bloc vigie-station-sans-maquette */
    if (!strcmp(p, "/")) {
        ONLY(get, "GET,HEAD");
        /* Programme unique : l'ancienne page de l'assistant (setup.html du Rust) n'est plus servie ;
         * la racine mène à l'assistant Vigie, comme /vigie. Hors programme unique : page du Rust. */
        if (st_prov_unique()) {
            out->status = 302;
            hdr(out, "location", "/vigie/mise-en-route.html");
            hdr(out, "cache-control", "no-store");
        } else {
            setup_html(out);
        }
    } else if (!strcmp(p, "/health") || !strcmp(p, "/api/status")) {
        ONLY(get, "GET,HEAD");
        setup_static_json(out, p[1] == 'h');
    } else if (!strcmp(p, "/api/login")) {
        ONLY(get || post, "GET,HEAD,POST");
        if (get)
            login_state(cx, out);
        else
            login_open(cx, out);
    } else if (!strcmp(p, "/api/login/setup")) {
        /* ajout d'un récepteur à une Station sans mot de passe : il se choisit d'abord */
        ONLY(post, "POST");
        login_setup(cx, out);
    } else if (!strcmp(p, "/api/logout")) {
        ONLY(post, "POST");
        logout(cx, out);
    } else if (!strcmp(p, "/api/setup/ports")) {
        ONLY(get, "GET,HEAD");
        setup_ports(a, r, out);
    } else if (!strcmp(p, "/api/setup/detect") || !strcmp(p, "/api/setup/receiver/preview") ||
               !strcmp(p, "/api/setup/receiver/apply") || !strcmp(p, "/api/setup/receiver/restore")) {
        ONLY(post, "POST");
        setup_rx_route(a, p, r, out);
    } else if (!strcmp(p, "/api/setup/survey")) {
        ONLY(get || post || del, "POST,GET,HEAD,DELETE");
        setup_rx_route(a, p, r, out);
    } else if (!strcmp(p, "/api/setup/test-caster")) {
        ONLY(post, "POST");
        setup_test_caster(a, r, out);
    } else if (!strcmp(p, "/api/setup/save")) {
        ONLY(post, "POST");
        setup_save(a, r, out);
    } else if (!strcmp(p, "/api/vigie/restauration/apercu") || !strcmp(p, "/api/vigie/restauration/appliquer")) {
        ONLY(post, "POST");
        setup_restauration(a, cx, !strcmp(p + 24, "appliquer"), out);
    } else if (!strcmp(p, "/api/position/parse")) {
        ONLY(post, "POST");
        position_parse(cx, out);
    } else {
        out->status = 404; /* routeur sans repli : 404 sans corps */
    }
#undef ONLY
}

void st_setup_app_handle(st_setup_app *a, const st_req *r, st_resp *out)
{
    *out = (st_resp){0};
    if (!garde_admise(&a->api, r, out)) return;
    ctx_t c = {.a = &a->api, .r = r, .local = demande_locale(r), .session = mark_session(&a->api, r)};
    /* Session d'abord, avant de lire le corps. Les gestionnaires la vérifient encore avant d'agir : setup_route
     * est aussi l'entrée du fuzz, qui lit les corps sans session. */
    bool reserve = !strncmp(r->path, "/api/setup/", 11) || !strcmp(r->path, "/api/position/parse") ||
                   !strncmp(r->path, "/api/vigie/restauration/", 24);
    if (!reserve || !need_login(&c, out)) setup_route(a, &c, out);
    a->session = nullptr;
    free(c.session);
}

static void setup_on_request(struct evhttp_request *req, void *arg)
{
    setup_app *a = arg;
    struct evhttp_connection *con = evhttp_request_get_connection(req);
    st_cnx_requete(req);
    if (!headers_ok(evhttp_request_get_input_headers(req))) {
        evhttp_add_header(evhttp_request_get_output_headers(req), "Connection", "close");
        evhttp_send_reply(req, 400, "Bad Request", nullptr);
        return;
    }
    const char *uri = evhttp_request_get_uri(req);
    const char *q = strchr(uri, '?');
    char *path = st_strndup(uri, q ? (size_t)(q - uri) : strlen(uri));
    if (!path) {
        evhttp_send_error(req, 500, nullptr);
        return;
    }
    char ip[ST_CNX_IP_MAX];
    st_cnx_ip(con, ip);
    struct evbuffer *in = evhttp_request_get_input_buffer(req);
    size_t bn = evbuffer_get_length(in);
    const char *body = bn ? (const char *)evbuffer_pullup(in, -1) : "";
    st_req r = {.method = method_name(evhttp_request_get_command(req)),
                .path = path,
                .query = q ? q + 1 : nullptr,
                .body = body,
                .body_n = bn,
                .peer_ip = ip,
                .header = st_cnx_entete,
                .hctx = evhttp_request_get_input_headers(req)};
    st_resp out;
    st_setup_app_handle(a, &r, &out);
    free(path);
    if (out.later) {
        st_later *l = calloc(1, sizeof *l);
        void (*fn)(st_later *, void *) = out.later;
        void *larg = out.later_arg;
        st_resp_free(&out);
        if (!l) {
            evhttp_send_error(req, 500, nullptr);
            return;
        }
        l->req = req;
        l->con = con;
        if (con) st_cnx_fermeture(con, later_gone, l);
        fn(l, larg);
        return;
    }
    send_out(nullptr, req, con, &out);
}

/* Mot de passe et sessions de l'assistant. Station neuve : pose le mot de passe d'origine ; un mot de
 * passe déjà là est gardé et demandé. Illisible : rien n'est écrit, l'assistant ne démarre pas. */
static bool setup_acces(setup_app *a, st_err *e)
{
    st_api *p = &a->api;
    st_config c;
    bool lue = a->add;
    if (lue && config_load_cli(a->config, &c, e)) return false;
    p->cfg = &a->vide;
    p->dir = dossier_config(a->config);
    if (p->dir)
        p->login = st_login_from_config(lue ? c.api_password_file : nullptr, lue && c.api_user != nullptr, p->dir);
    if (lue) st_config_free(&c);
    if (!p->login) {
        st_err_set(e, "mémoire épuisée");
        return false;
    }
    const char *ligne = st_login_line(p->login);
    if (ligne && !ligne[0]) {
        st_err_set(e, "le mot de passe de la page est illisible (raison ci-dessus) : rien n'a été écrit ; réparez le "
                      "fichier ou choisissez un autre mot de passe sur la machine (sudo rtkc-station --reset-password)");
        return false;
    }
    if (!ligne && !a->add) {
        ge_ds m = {0};
        (void)sd_create_dir_all(p->dir); /* dossier absent, comme à l'enregistrement ; un échec est dit ci-dessous */
        bool ok = st_login_poser_origine(p->login, &m);
        if (!ok)
            st_err_set(e, "mot de passe d'origine non écrit : %s (le dossier de configuration doit être accessible en "
                          "écriture pendant la mise en route)", m.s ? m.s : "");
        ge_ds_free(&m);
        if (!ok) return false;
    }
    char fp[65];
    st_sess_fingerprint(st_login_line(p->login), fp);
    if (!st_sessions_load(&p->sessions, p->dir, fp)) {
        st_err_set(e, "mémoire épuisée");
        return false;
    }
    st_per_address_init(&p->per_address);
    const char *noms = getenv("STATION_ALLOWED_HOSTS");
    st_declared_hosts(noms ? noms : "", &p->declared, &p->n_declared);
    return true;
}

void st_setup_app_free(st_setup_app *a)
{
    if (!a) return;
    st_api *p = &a->api;
    if (p->login) st_login_free(p->login);
    st_sessions_free(&p->sessions);
    st_per_address_free(&p->per_address);
    for (size_t k = 0; k < p->n_declared; k++) free(p->declared[k]);
    free(p->declared);
    free(p->dir);
    free(a);
}

st_setup_app *st_setup_app_new(const char *config, const char *listen, bool master, bool add, st_err *e)
{
    setup_app *a = calloc(1, sizeof *a);
    if (!a) {
        st_err_set(e, "mémoire épuisée");
        return nullptr;
    }
    a->master = master;
    a->add = add;
    a->config = config;
    a->listen = listen;
    a->exit_code = -1;
    if (setup_acces(a, e)) return a;
    st_setup_app_free(a);
    return nullptr;
}

int st_cli_setup(const char *config, const char *listen, bool master, bool add, st_err *e)
{
    char host[256];
    const char *colon = strrchr(listen, ':');
    char *end = nullptr;
    unsigned long port = colon ? strtoul(colon + 1, &end, 10) : 0;
    size_t hn = colon ? (size_t)(colon - listen) : 0;
    if (!colon || hn >= sizeof host || !end || *end || !colon[1] || port > 65535 ||
        !st_rust_socket_addr_ok(listen, strlen(listen))) {
        /* Écart voulu : une adresse à résoudre (nom d'hôte) n'est pas essayée. */
        st_err_set(e, "invalid socket address");
        st_err_context(e, "écoute de l'assistant sur %s", listen);
        return -1;
    }
    memcpy(host, listen, hn);
    host[hn] = 0;
    if (hn >= 2 && host[0] == '[' && host[hn - 1] == ']') {
        memmove(host, host + 1, hn - 2);
        host[hn - 2] = 0;
    }
    setup_app *a = st_setup_app_new(config, listen, master, add, e);
    if (!a) return -1;
    a->base = event_base_new();
    a->rx = a->base ? st_rxhost_new(a->base, config, nullptr, nullptr, nullptr) : nullptr;
    struct evhttp *http = a->rx ? evhttp_new(a->base) : nullptr;
    struct event *sig[2] = {nullptr, nullptr};
    for (int k = 0; a->base && k < 2; k++) {
        sig[k] = evsignal_new(a->base, k ? SIGINT : SIGTERM, setup_signal, a);
        if (sig[k]) (void)event_add(sig[k], nullptr);
    }
    int rc = -1;
    st_keepalive *beat = nullptr;
    st_cnxs *cnx = nullptr;
    if (!http) {
        st_err_set(e, "mémoire épuisée");
        goto out;
    }
    evhttp_set_default_content_type(http, nullptr);
    evhttp_set_allowed_methods(http, EVHTTP_REQ_GET | EVHTTP_REQ_POST | EVHTTP_REQ_HEAD | EVHTTP_REQ_PUT |
                                         EVHTTP_REQ_DELETE | EVHTTP_REQ_OPTIONS | EVHTTP_REQ_PATCH);
    cnx = st_cnxs_new(a->base, http, ST_CNX_SILENCE_MS, nullptr, nullptr); /* petite limite de corps partout */
    if (!cnx) {
        st_err_set(e, "mémoire épuisée");
        goto out;
    }
    evhttp_set_gencb(http, setup_on_request, a);
    struct evhttp_bound_socket *s = evhttp_bind_socket_with_handle(http, host, (uint16_t)port);
    if (!s) {
        st_err_io(e, errno);
        st_err_context(e, "écoute de l'assistant sur %s", listen);
        goto out;
    }
    st_cnxs_ecoute(cnx, s);
    /* `WatchdogKeepalive::start()` : WATCHDOG=1 toutes les 20 s tant que l'assistant tourne (rien
     * sans NOTIFY_SOCKET), premier battement tout de suite. */
    beat = st_keepalive_start(a->base, getenv("NOTIFY_SOCKET"), 20000);
    st_log("info", "station_core::setup", "%s : %s (%s) : assistant sur http://%s",
           st_prov_nom(master),
           add ? "ajout d'un récepteur" : "aucune configuration", config, listen);
    fprintf(stderr, "\n  Assistant de mise en route : ouvrez http://<adresse de cette machine>:%s\n\n", colon + 1);
    fflush(stderr);
    event_base_dispatch(a->base);
    rc = a->exit_code == 0 ? 0 : a->signo ? -2 : -1;
    if (rc == -2) st_cli_term_signal = a->signo;
    else if (rc) st_err_set(e, "assistant arrêté");
out:
    st_keepalive_stop(beat);
    for (int k = 0; k < 2; k++)
        if (sig[k]) event_free(sig[k]);
    if (a->bye) event_free(a->bye);
    if (http) evhttp_free(http);
    st_cnxs_free(cnx);
    /* après evhttp_free : les réponses en attente n'ont plus de requête */
    st_rxhost_free(a->rx);
    st_netc_abort_all();
    if (a->base) event_base_free(a->base);
    st_setup_app_free(a);
    return rc;
}

static const char *kv_header(const void *ctx, const char *name)
{
    const char *const *h = ctx;
    return !strcmp(name, "content-type") ? h[0] : nullptr;
}

int st_setup_request_check(bool add, const char *config, const char *method, const char *path, const char *ctype,
                           const char *body, size_t n)
{
    setup_app a = {.add = add, .config = config, .listen = "127.0.0.1:0", .exit_code = -1};
    a.api.cfg = &a.vide;
    a.api.login = st_login_new("", "", false); /* un mot de passe est là, aucun n'est accepté : jamais de session */
    if (!a.api.login) return 0;
    const char *h[1] = {ctype};
    st_req r = {.method = method, .path = path, .body = body, .body_n = n, .peer_ip = "127.0.0.1", .header = kv_header,
                .hctx = h};
    st_resp out = {0};
    ctx_t c = {.a = &a.api, .r = &r, .local = true};
    setup_route(&a, &c, &out);
    int st = out.status;
    if (out.later == rx_later) {
        rx_pending_free(&out);
    } else if (out.later) {
        tc_t *t = out.later_arg;
        st_caster_req_free(&t->c);
        free(t);
    }
    st_resp_free(&out);
    st_login_free(a.api.login);
    st_per_address_free(&a.api.per_address);
    return st;
}
