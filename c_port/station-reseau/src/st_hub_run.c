/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/hub.rs et hub/telemetry.rs, liaison en marche (lot A, tranche 2).
 * Voir st_hub_run.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "station/st_update.h"
#include "station/st_hub_run.h"
#include "station/st_horloge.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#include <event2/event.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_agents.h"
#include "station/st_hub.h"
#include "station/st_hub_avis.h"
#include "station/st_notify.h"
#include "station/st_monitor.h"
#include "station/st_netc.h"
#include "station/st_osnma.h"
#include "station/st_place.h"
#include "station/st_reports.h"
#include "station/st_settings.h"
#include "station/st_shared.h"
#include "../../station-majour/src/mj_hub.h"
#include "station/st_url.h"
#include "../../station/src/st_util.h"

#define MIN_GAP_MS 2100
#define TELEMETRY_EVERY_S 60
#define EVENTS_KEPT 30
#define EXCHANGES_MAX 400
#define MAX_JSON 4194304u
#define CORE_VERSION ST_VERSION

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* `chrono::Utc::now().to_rfc3339_opts(Millis, true)`. */
static void utc_millis(ge_ds *d)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    time_t t = ts.tv_sec;
    gmtime_r(&t, &tm);
    st_ds_printf(d, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                 tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);
}

/* `backoff::jitter()` : uniforme dans [0,5 ; 1]. */
static double jitter(void)
{
    uint64_t r = 0;
    if (RAND_bytes((unsigned char *)&r, sizeof r) != 1) r = (uint64_t)mono_ms() * 2654435761u;
    return 0.5 + 0.5 * ((double)(r >> 11) / 9007199254740991.0);
}

/* ---- journal des échanges -------------------------------------------------------------------- */

static struct {
    sj *v[EXCHANGES_MAX];
    size_t head, n;
} X;

/* Temps de réponse du hub (propre au C, données Vigie, st_hub_rtt_take) : échanges répondus, hors
 * lecture longue des événements (`wait_s`, qui attend exprès jusqu'à 30 s). */
static struct {
    uint64_t sum, n, max, fail;
    uint64_t last[10];
    size_t ln, lh;
} RTT;

static void note_rtt(const char *path, bool answered, uint64_t ms)
{
    if (path && strstr(path, "wait_s=")) return;
    if (!answered) {
        RTT.fail++;
        return;
    }
    RTT.sum += ms;
    RTT.n++;
    if (ms > RTT.max) RTT.max = ms;
    RTT.last[(RTT.lh + RTT.ln) % 10] = ms;
    if (RTT.ln < 10)
        RTT.ln++;
    else
        RTT.lh = (RTT.lh + 1) % 10;
}

void st_hub_rtt_take(st_hub_rtt *out)
{
    *out = (st_hub_rtt){.sum_ms = RTT.sum, .n = RTT.n, .max_ms = RTT.max, .fail = RTT.fail};
    RTT.sum = RTT.n = RTT.max = RTT.fail = 0;
}

bool st_hub_rtt_recent(double *avg_ms)
{
    if (!RTT.ln) return false;
    uint64_t s = 0;
    for (size_t k = 0; k < RTT.ln; k++) s += RTT.last[(RTT.lh + k) % 10];
    *avg_ms = (double)s / (double)RTT.ln;
    return true;
}

void st_hub_rtt_note(const char *path, bool answered, uint64_t ms) { note_rtt(path, answered, ms); }

static void note_exchange(const char *base, const char *token, const char *method, const char *path, size_t sent,
                          uint64_t started, bool has_status, uint16_t status, const char *code, const char *text,
                          size_t tn)
{
    note_rtt(path, has_status, mono_ms() - started);
    sj *body = st_hub_exchange_body(text, tn, token);
    ge_ds at = {0};
    utc_millis(&at);
    sj *line = sj_obj();
    bool ok = body && line && sj_set(line, "at_utc", sj_str(at.s ? at.s : "")) &&
              sj_set(line, "hub", sj_str(st_hub_exchange_metadata(base, 256))) &&
              sj_set(line, "method", sj_str(st_hub_exchange_metadata(method, 16))) &&
              sj_set(line, "path", sj_str(st_hub_exchange_metadata(path, 2048))) &&
              sj_set(line, "status", has_status ? sj_u64(status) : sj_null()) &&
              sj_set(line, "code", code ? sj_str(st_hub_exchange_metadata(code, 256)) : sj_null()) &&
              sj_set(line, "ms", sj_u64(mono_ms() - started)) && sj_set(line, "sent", sj_u64(sent)) &&
              sj_set(line, "received", sj_u64(tn));
    if (ok) {
        ok = sj_set(line, "body", body);
        body = nullptr;
    }
    ok = ok && st_hub_redact(&line, token);
    sj_free(body);
    ge_ds_free(&at);
    if (!ok) {
        sj_free(line);
        return;
    }
    if (X.n == EXCHANGES_MAX) {
        sj_free(X.v[X.head]);
        X.head = (X.head + 1) % EXCHANGES_MAX;
        X.n--;
    }
    X.v[(X.head + X.n) % EXCHANGES_MAX] = line;
    X.n++;
}

sj *st_hub_exchanges(size_t n)
{
    sj *a = sj_arr();
    if (!a) return nullptr;
    size_t k = n < X.n ? n : X.n;
    for (size_t i = X.n - k; i < X.n; i++)
        if (!sj_push(a, sj_clone(X.v[(X.head + i) % EXCHANGES_MAX]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

/* ---- rapports --------------------------------------------------------------------------------- */

typedef struct {
    const char *level;
    char *code, *message;
} report;

#define REPORTS_CAP 64

static struct {
    st_hub_link *owner; /* liaison qui envoie les rapports (la première qui les accepte) */
    report q[REPORTS_CAP];
    size_t head, n;
} R;

static void report_free(report *r)
{
    free(r->code);
    free(r->message);
    *r = (report){0};
}

static void reports_kick(st_hub_link *l);

void st_hub_report(const char *level, const char *target, const char *message)
{
    if (!R.owner) return;
    if (R.n == REPORTS_CAP) return; /* try_send : canal plein, rapport perdu */
    size_t mn;
    char *m = st_reports_scrub(message, strlen(message), &mn);
    char *c = st_strdup(target);
    if (!m || !c) {
        free(m);
        free(c);
        return;
    }
    R.q[(R.head + R.n) % REPORTS_CAP] = (report){level, c, m};
    R.n++;
    reports_kick(R.owner);
}

/* ---- liaison --------------------------------------------------------------------------------- */

typedef struct {
    char *name;
    int64_t fetched_ms;
    bool has_stale;
    uint64_t stale_after_s;
    sj *body;
} resource;

#define NRES 10

typedef void (*call_cb)(st_hub_link *l, int status, sj *v, st_call_error *e);

/* `hub::Client` : origine vérifiée, jeton, AC du hub (HTTPS). */
struct st_hub_client {
    struct event_base *base;
    char *origin, *token;
    void *tls_ctx;
    bool halted, token_refused;
};

typedef struct {
    st_hub_client *c;
    st_hub_call_cb cb;
    void *arg;
    char *method, *path;
    size_t sent;
    uint64_t started;
} pending;

struct st_hub_link {
    const st_hub_config *cfg;
    struct event_base *base;
    char *dir;
    const st_config *full;
    st_shared *shared;
    size_t pidx;
    bool master, telemetry_on;
    sj *metadata;
    char *metadata_sent;
    /* client */
    bool client_ok;
    st_hub_client *client;
    /* HubStatus */
    const char *state, *events_state, *metadata_state;
    char *hub_instance_id, *last_error, *last_error_code;
    bool has_next_try;
    int64_t next_try_ms;
    resource res[NRES];
    size_t nres;
    uint64_t requests, telemetry_sent, telemetry_refused, reports_sent, reports_dropped;
    uint64_t telemetry_4xx, resumed_calls;
    bool resume_pending;
    sj *events;
    int64_t event_cursor;
    bool resync;
    bool has_metadata_revision;
    int64_t metadata_revision;
    sj *update, *receiver_update;
    /* boucle principale */
    struct event *tick;
    int64_t next_due[9];
    bool due_set[9];
    int64_t next_telemetry;
    st_horloge_veille clock;
    uint32_t attempts;
    bool have_meta;
    int64_t rotate_retry_ms; /* rotation de clé remise pendant l'écriture d'un firmware ; 0 : aucune */
    int job;        /* indice dans CADENCES de la requête en cours, -1 : meta, -2 : aucune */
    int64_t job_now;
    /* événements */
    struct event *ev_timer;
    char *cursor_path;
    st_hub_cursor cur;
    uint32_t ev_attempts;
    /* rapports */
    struct event *rep_wake;
    bool rep_busy;
    st_hour_filter filter;
    bool stopping;
    /* rotation de la clé de publication à la lecture de `meta` */
    char *config_path, *fingerprint;
    st_mode edition_mode;
    st_hub_exit_fn exit_fn;
    void *exit_arg;
    /* update::run et receiver_job::run (station-majour) */
    st_upd_run *upd;
    st_rxj_run *rxj;
    /* Vigie, groupe « état » (propre au C) : relance demandée depuis la page et son résultat */
    struct {
        bool asked, done, ok, has_rtt, has_rev_before, has_rev_after;
        int64_t asked_ms, at_ms, rev_before, rev_after;
        uint64_t rtt_ms;
        char *error;
    } rl;
    /* Vigie, page État › Position (propre au C) : demande de nouvelle moyenne au hub (document 23),
     * envoyée ou relue seulement à la demande de la page ; dernière demande connue et dernier refus. */
    struct {
        bool busy, read, pending;
        int64_t read_ms, at_ms;
        sj *request;
        char *error, *error_code, *mp, *reason, *comment;
        bool has_http, has_retry;
        bool denied; /* dernier envoi refusé en 403 : une relecture réussie ne l'efface pas */
        uint16_t http;
        uint64_t retry_after_s;
    } moy;
};

static const struct {
    const char *name, *path;
    uint64_t every;
} CAD[9] = {
    {"status", "/api/v1/station/status", 10},
    {"generations", "/api/v1/station/generations", 60},
    {"position_check", "/api/v1/station/position-check", 300},
    {"stream_advice", "/api/v1/station/stream-advice", 600},
    {"metadata", "/api/v1/station/metadata", 600},
    {"update", "/api/v1/station/update", 600},
    {"receiver_update", "/api/v1/station/receiver-update", 600},
    {"fleet_context", "/api/v1/station/fleet-context", 120},
    {nullptr, nullptr, 0},
};
#define NCAD 8

st_hub_link *st_hub_link_new(const st_hub_config *cfg)
{
    st_hub_link *l = calloc(1, sizeof *l);
    if (!l) return nullptr;
    l->cfg = cfg;
    l->state = "starting";
    l->events_state = "starting";
    l->metadata_state = "";
    l->events = sj_arr();
    l->job = -2;
    if (!l->events) {
        free(l);
        return nullptr;
    }
    st_hour_filter_init(&l->filter);
    return l;
}

static resource *res_get(st_hub_link *l, const char *name)
{
    for (size_t i = 0; i < l->nres; i++)
        if (strcmp(l->res[i].name, name) == 0) return &l->res[i];
    return nullptr;
}

static void res_remove(st_hub_link *l, const char *name)
{
    for (size_t i = 0; i < l->nres; i++)
        if (strcmp(l->res[i].name, name) == 0) {
            free(l->res[i].name);
            sj_free(l->res[i].body);
            l->res[i] = l->res[--l->nres];
            return;
        }
}

static void res_set(st_hub_link *l, const char *name, int64_t at, const sj *v)
{
    res_remove(l, name);
    if (l->nres >= NRES) return;
    resource *r = &l->res[l->nres];
    r->name = st_strdup(name);
    r->body = sj_clone(v);
    uint64_t s;
    const sj *sv = sj_get(v, "stale_after_s");
    r->has_stale = sv && sv->kind == SJ_U64 && sj_as_u64(sv, &s);
    r->stale_after_s = r->has_stale ? s : 0;
    r->fetched_ms = at;
    if (r->name && r->body)
        l->nres++;
    else {
        free(r->name);
        sj_free(r->body);
    }
}

static const sj *res_body(st_hub_link *l, const char *name)
{
    resource *r = res_get(l, name);
    return r ? r->body : nullptr;
}

static void set_str(char **p, const char *v)
{
    free(*p);
    *p = v ? st_strdup(v) : nullptr;
}

static sj *ostr(const char *s) { return s ? sj_str(s) : sj_null(); }

sj *st_hub_link_status(const st_hub_link *l)
{
    sj *o = sj_obj(), *rs = sj_obj();
    bool ok = o && rs;
    for (size_t i = 0; ok && i < l->nres; i++) {
        const resource *r = &l->res[i];
        sj *x = sj_obj();
        ok = x && sj_set(x, "fetched_ms", sj_i64(r->fetched_ms)) &&
             sj_set(x, "stale_after_s", r->has_stale ? sj_u64(r->stale_after_s) : sj_null()) &&
             sj_set(x, "body", sj_clone(r->body)) && sj_set(rs, r->name, x);
        if (!ok) sj_free(x);
    }
    ok = ok && sj_set(o, "state", sj_str(l->state)) && sj_set(o, "url", sj_str(l->cfg->url ? l->cfg->url : "")) &&
         sj_set(o, "hub_instance_id", ostr(l->hub_instance_id)) && sj_set(o, "resources", rs);
    if (ok) rs = nullptr;
    ok = ok && sj_set(o, "last_error", ostr(l->last_error)) && sj_set(o, "last_error_code", ostr(l->last_error_code)) &&
         sj_set(o, "next_try_ms", l->has_next_try ? sj_i64(l->next_try_ms) : sj_null()) &&
         sj_set(o, "requests", sj_u64(l->requests)) && sj_set(o, "telemetry_sent", sj_u64(l->telemetry_sent)) &&
         sj_set(o, "telemetry_refused", sj_u64(l->telemetry_refused)) && sj_set(o, "events", sj_clone(l->events)) &&
         sj_set(o, "event_cursor", sj_i64(l->event_cursor)) && sj_set(o, "events_state", sj_str(l->events_state)) &&
         sj_set(o, "resync", sj_bool(l->resync)) && sj_set(o, "reports_sent", sj_u64(l->reports_sent)) &&
         sj_set(o, "reports_dropped", sj_u64(l->reports_dropped)) &&
         sj_set(o, "metadata_state", sj_str(l->metadata_state)) &&
         sj_set(o, "metadata_revision", l->has_metadata_revision ? sj_i64(l->metadata_revision) : sj_null()) &&
         sj_set(o, "update", l->update ? sj_clone(l->update) : sj_null()) &&
         sj_set(o, "receiver_update", l->receiver_update ? sj_clone(l->receiver_update) : sj_null());
    sj_free(rs);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

const char *st_hub_link_status_state(const st_hub_link *l, const char **last_error)
{
    *last_error = l->last_error;
    return l->state;
}

bool st_hub_link_401(st_hub_link *l)
{
    return l && l->client && l->client->token_refused;
}

void st_hub_link_agents_view(st_hub_link *l, bool *linked, const sj **fleet, const char **verdict, size_t *verdict_n)
{
    *linked = l->state && !strcmp(l->state, "ok");
    /* `resources["fleet_context"]`, sauf si le hub le dit indisponible (`unavailable`). */
    const sj *fc = res_body(l, "fleet_context");
    *fleet = fc && !sj_get(fc, "unavailable") ? fc : nullptr;
    const sj *pc = res_body(l, "position_check");
    if (!pc || !sj_as_str(sj_get(pc, "verdict"), verdict, verdict_n)) {
        *verdict = nullptr;
        *verdict_n = 0;
    }
}

/* ---- appel au hub (`Client::call`) ---------------------------------------------------------- */

static st_call_error *err_new(bool has_http, uint16_t http, const char *code, const char *msg, bool retryable,
                              bool has_ra, uint64_t ra, sj *body)
{
    st_call_error *e = calloc(1, sizeof *e);
    if (!e) {
        sj_free(body);
        return nullptr;
    }
    *e = (st_call_error){has_http, http, st_strdup(code), st_strdup(msg), retryable, has_ra, ra, body ? body : sj_null()};
    return e;
}

/* Tous les appels authentifiés du client permanent partagent ce jeton,
 * y compris les événements et les téléchargements. Un 2xx illisible ne
 * suffit pas à annuler un refus déjà reçu. */
static void token_result(st_hub_client *client, const st_http_result *r, int status)
{
    if (r->kind == ST_HTTP_STATUS && r->status == 401) client->token_refused = true;
    else if (status >= 200 && status < 300) client->token_refused = false;
}

static void call_done(void *ctx, st_http_result *r)
{
    pending *pd = ctx;
    st_hub_client *l = pd->c;
    if (l->halted) {
        st_hub_call_cb cb = pd->cb;
        void *arg = pd->arg;
        free(pd->method);
        free(pd->path);
        free(pd);
        cb(arg, -2, nullptr, nullptr);
        return;
    }
    int status = -1;
    sj *val = nullptr;
    st_call_error *e = nullptr;
    if (r->kind == ST_HTTP_BUILDER || r->kind == ST_HTTP_REQUEST) {
        const char *code = "network";
        ge_ds msg = {0};
        if (r->cert) {
            code = "certificate";
            const char *why = r->cert == 1   ? "il n'est pas signé par l'autorité de certification enregistrée pour ce hub"
                              : r->cert == 2 ? "il ne porte pas l'adresse utilisée pour joindre le hub"
                              : r->cert == 3 ? "il est expiré"
                              : r->cert == 4 ? "il n'est pas encore valable (horloge de la station ?)"
                                             : "il est invalide";
            st_ds_printf(&msg,
                         "certificat du hub refusé : %s. Aucune donnée ni jeton n'a été envoyé ; si le hub a changé "
                         "d'autorité, refaire l'appairage",
                         why);
        } else {
            st_http_error_text(&msg, r, false);
        }
        note_exchange(l->origin, l->token, pd->method, pd->path, pd->sent, pd->started, false, 0, code,
                      msg.s ? msg.s : "", msg.len);
        e = err_new(false, 0, code, msg.s ? msg.s : "", true, false, 0, nullptr);
        ge_ds_free(&msg);
    } else {
        uint16_t st = (uint16_t)r->status;
        bool too = r->too_large, incomplete = !too && !r->body_ok;
        if (too || incomplete) {
            const char *code = too ? "response_too_large" : "response_incomplete";
            static const char REF[] = "réponse du hub refusée";
            note_exchange(l->origin, l->token, pd->method, pd->path, pd->sent, pd->started, true, st, code, REF,
                          sizeof REF - 1);
            e = err_new(true, st, code, "réponse du hub trop grande ou incomplète", incomplete, r->has_retry_after,
                        r->retry_after, nullptr);
        } else {
            const char *b = r->body.s ? r->body.s : "";
            size_t bn = r->body.len;
            sj *parsed = st == 204 && bn == 0 ? sj_null() : sj_parse(b, bn);
            bool ok2 = st >= 200 && st < 300;
            if (!parsed && ok2) {
                static const char INV[] = "réponse JSON invalide";
                note_exchange(l->origin, l->token, pd->method, pd->path, pd->sent, pd->started, true, st,
                              "invalid_json", INV, sizeof INV - 1);
                e = err_new(true, st, "invalid_json", "réponse JSON du hub invalide", false, false, 0, nullptr);
            } else {
                size_t cap = bn * 3 + 1, tn = 0;
                char *text = malloc(cap);
                if (text && gc_utf8_lossy((const uint8_t *)b, bn, text, cap, &tn) != 0) tn = 0;
                sj *v = parsed ? parsed : sj_null();
                const char *code = nullptr;
                size_t cn;
                const sj *cv = sj_get(v, "code");
                char *code_s = cv && sj_as_str(cv, &code, &cn) ? st_strndup(code, cn) : nullptr;
                note_exchange(l->origin, l->token, pd->method, pd->path, pd->sent, pd->started, true, st, code_s,
                              text ? text : "", tn);
                free(code_s);
                free(text);
                if (ok2) {
                    status = st;
                    val = v;
                } else {
                    (void)st_hub_redact(&v, l->token);
                    const char *p;
                    size_t n;
                    const sj *c2 = sj_get(v, "code"), *m2 = sj_get(v, "error"), *r2 = sj_get(v, "retryable"),
                             *a2 = sj_get(v, "retry_after_s");
                    char *code2 = c2 && sj_as_str(c2, &p, &n) ? st_strndup(p, n) : st_strdup("http_error");
                    ge_ds msg = {0};
                    if (m2 && sj_as_str(m2, &p, &n))
                        ge_ds_catn(&msg, p, n);
                    else
                        st_ds_printf(&msg, "réponse %u sans corps JSON", (unsigned)st);
                    bool rb;
                    bool retry = r2 && sj_as_bool(r2, &rb) ? rb : (st >= 500 || st == 429);
                    uint64_t ra;
                    bool has_ra = a2 && a2->kind == SJ_U64 && sj_as_u64(a2, &ra);
                    if (!has_ra) {
                        has_ra = r->has_retry_after;
                        ra = r->retry_after;
                    }
                    e = err_new(true, st, code2 ? code2 : "http_error", msg.s ? msg.s : "", retry, has_ra, ra, v);
                    free(code2);
                    ge_ds_free(&msg);
                }
            }
        }
    }
    /* La route de découverte est publique, elle ne vérifie pas le jeton. */
    if (strcmp(pd->path, "/api/v1/meta")) token_result(l, r, status);
    st_hub_call_cb cb = pd->cb;
    void *arg = pd->arg;
    free(pd->method);
    free(pd->path);
    free(pd);
    cb(arg, status, val, e);
}

/* Seul le programme annonce la double signature. Le micrologiciel garde son propre circuit. */
static bool programme_https(const char *url, const char *path, char annonce[128])
{
    static const char route[] = "/api/v1/station/update";
    if (strncmp(url, "https://", 8) || strncmp(path, route, sizeof route - 1) ||
        (path[sizeof route - 1] && path[sizeof route - 1] != '/'))
        return false;
    char arch[32];
    (void)st_upd_identity(false, arch);
    int n = snprintf(annonce, 128, "project-v1/%s/%s", ST_VERSION, arch);
    return n > 0 && n < 128;
}

/* `call(method, path, body, headers, timeout)` : cb appelé plus tard (ou tout de suite si le
 * chemin est refusé). */
int st_hub_call(st_hub_client *c, const char *method, const char *path, const sj *body, const st_kv *extra,
                size_t nextra, unsigned timeout_s, st_hub_call_cb cb, void *arg)
{
    /* Pas de client (liaison sans jeton…) : erreur rendue, jamais de déréférencement (relecture
     * de la PR #60 ; rep_send ne l'appelle déjà plus dans ce cas). */
    if (!c) {
        cb(arg, -1, nullptr, err_new(false, 0, "network", "liaison au hub sans client", false, false, 0, nullptr));
        return 0;
    }
    ge_ds url = {0}, e = {0};
    if (!st_hub_resource_url(c->origin, path, &url, &e)) {
        st_call_error *ce = err_new(false, 0, "invalid_resource_url", e.s ? e.s : "", false, false, 0, nullptr);
        ge_ds_free(&e);
        cb(arg, -1, nullptr, ce);
        return 0;
    }
    pending *pd = calloc(1, sizeof *pd);
    ge_ds auth = {0}, js = {0};
    st_ds_printf(&auth, "Bearer %s", c->token);
    st_kv h[8];
    size_t nh = 0;
    h[nh++] = (st_kv){"authorization", auth.s ? auth.s : ""};
    h[nh++] = (st_kv){"accept", "application/json"};
    char annonce[128];
    if (programme_https(url.s, path, annonce))
        h[nh++] = (st_kv){"x-station-update", annonce};
    for (size_t i = 0; i < nextra && nh < 7; i++) h[nh++] = extra[i];
    if (body) {
        sj_write(&js, body);
        h[nh++] = (st_kv){"content-type", "application/json"};
    }
    bool ok = pd != nullptr;
    if (ok) {
        *pd = (pending){c, cb, arg, st_strdup(method), st_strdup(path), body ? js.len : 0, mono_ms()};
        st_http_req rq = {.method = method, .url = url.s, .h = h, .nh = nh, .accept_any = false, .has_body = body != nullptr,
                          .body = js.s ? js.s : "", .n = js.len, .timeout_s = timeout_s, .tls_ctx = c->tls_ctx,
                          .limit = MAX_JSON};
        ok = pd->method && pd->path && st_http_request(c->base, &rq, call_done, pd);
        if (!ok) {
            free(pd->method);
            free(pd->path);
            free(pd);
        }
    }
    if (auth.s) OPENSSL_cleanse(auth.s, auth.len);
    ge_ds_free(&auth);
    ge_ds_free(&js);
    ge_ds_free(&url);
    return ok ? 0 : -2;
}

typedef struct {
    st_hub_link *l;
    call_cb cb;
} tramp;

static void tramp_done(void *arg, int status, sj *v, st_call_error *e)
{
    tramp *t = arg;
    st_hub_link *l = t->l;
    call_cb cb = t->cb;
    free(t);
    if (status == -2 && !e) return; /* liaison arrêtée : réponse ignorée */
    cb(l, status, v, e);
}

static void hub_call(st_hub_link *l, const char *method, const char *path, const sj *body, const st_kv *extra,
                     size_t nextra, unsigned timeout_s, call_cb cb)
{
    tramp *t = malloc(sizeof *t);
    if (t) *t = (tramp){l, cb};
    if (!t || st_hub_call(l->client, method, path, body, extra, nextra, timeout_s, tramp_done, t) != 0) {
        free(t);
        cb(l, -1, nullptr, err_new(false, 0, "network", "mémoire épuisée", true, false, 0, nullptr));
    } else if (l->resume_pending && l->job != -2 && l->job_now >= l->next_try_ms) {
        /* Premier appel de la boucle principale réellement relancé après le délai. */
        l->resumed_calls++;
        l->resume_pending = false;
    }
}

static void uuid4(char out[37])
{
    uint8_t r[16];
    if (RAND_bytes(r, 16) != 1) memset(r, 0, 16);
    r[6] = (uint8_t)((r[6] & 0x0f) | 0x40);
    r[8] = (uint8_t)((r[8] & 0x3f) | 0x80);
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3],
             r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
}

/* ---- boucle principale --------------------------------------------------------------------- */

static void arm_tick(st_hub_link *l)
{
    struct timeval tv = {MIN_GAP_MS / 1000, (MIN_GAP_MS % 1000) * 1000};
    event_add(l->tick, &tv);
}

static bool fonction_annoncee(const sj *s, const char *cle, const char *feature)
{
    const sj *f = s ? sj_get(s, cle) : nullptr;
    if (!f || f->kind != SJ_ARR) return false;
    for (size_t i = 0; i < f->a.n; i++) {
        const char *p;
        size_t n;
        if (sj_as_str(f->a.v[i], &p, &n) && n == strlen(feature) && memcmp(p, feature, n) == 0) return true;
    }
    return false;
}

static bool hub_has(st_hub_link *l, const char *feature)
{
    return fonction_annoncee(res_body(l, "status"), "features", feature);
}

static bool source_generation(st_hub_link *l, int64_t *g)
{
    return st_hub_source_generation(res_body(l, "generations"), res_body(l, "status"), g);
}

/* ---- Vigie, groupe « état » (propre au C) : relance de la liaison depuis la page ------------- */
/* Premier tour commencé après la demande : son résultat est celui de la relance. */
static void relance_fin(st_hub_link *l, bool ok)
{
    if (!l->rl.asked || l->rl.done || l->job_now < l->rl.asked_ms) return;
    l->rl.done = true;
    l->rl.ok = ok;
    l->rl.at_ms = now_ms();
    l->rl.has_rtt = false;
    if (ok && RTT.ln) {
        l->rl.rtt_ms = RTT.last[(RTT.lh + RTT.ln - 1) % 10];
        l->rl.has_rtt = true;
    }
    l->rl.has_rev_after = l->has_metadata_revision;
    l->rl.rev_after = l->metadata_revision;
    set_str(&l->rl.error, ok ? nullptr : l->last_error);
}

bool st_hub_link_relancer(st_hub_link *l, int64_t now)
{
    if (!l || l->stopping || !l->tick) return false;
    if (!strcmp(l->metadata_state, "refused")) {
        l->metadata_state = "pending";
        free(l->metadata_sent);
        l->metadata_sent = nullptr;
    }
    l->rl.asked = true;
    l->rl.done = false;
    l->rl.asked_ms = now;
    l->rl.has_rev_before = l->has_metadata_revision;
    l->rl.rev_before = l->metadata_revision;
    set_str(&l->rl.error, nullptr);
    /* liaison rouverte : attente remise à zéro, métadonnées relues (`meta`) au prochain tour */
    l->resume_pending = false;
    l->attempts = 0;
    l->has_next_try = false;
    l->resync = true;
    if (l->job == -2) {
        event_del(l->tick);
        event_active(l->tick, EV_TIMEOUT, 0);
    }
    return true;
}

sj *st_hub_link_relance_json(const st_hub_link *l)
{
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "url", sj_str(l->cfg && l->cfg->url ? l->cfg->url : "")) &&
              sj_set(o, "state", sj_str(l->state ? l->state : "")) &&
              sj_set(o, "asked_ms", l->rl.asked ? sj_i64(l->rl.asked_ms) : sj_null()) &&
              sj_set(o, "done", sj_bool(l->rl.done)) && sj_set(o, "ok", l->rl.done ? sj_bool(l->rl.ok) : sj_null()) &&
              sj_set(o, "at_ms", l->rl.done ? sj_i64(l->rl.at_ms) : sj_null()) &&
              sj_set(o, "rtt_ms", l->rl.done && l->rl.has_rtt ? sj_u64(l->rl.rtt_ms) : sj_null()) &&
              sj_set(o, "revision_before", l->rl.asked && l->rl.has_rev_before ? sj_i64(l->rl.rev_before) : sj_null()) &&
              sj_set(o, "revision", l->rl.done && l->rl.has_rev_after ? sj_i64(l->rl.rev_after) : sj_null()) &&
              sj_set(o, "error", l->rl.error ? sj_str(l->rl.error) : sj_null()) &&
              sj_set(o, "next_try_ms", l->has_next_try ? sj_i64(l->next_try_ms) : sj_null());
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ---- Vigie, page État › Position (propre au C) : demande de nouvelle moyenne au hub ---------- */
/* Document 23 : POST /api/v1/station/survey-request (portée reference:declare) et GET (status:read).
 * Rien n'est lancé par le hub sans l'accord de l'opérateur ; la Station n'envoie qu'au clic. */
static const char MOY_PATH[] = "/api/v1/station/survey-request";

/* Reliée : état "ok", avec un client (jeton). */
static bool moy_reliee(const st_hub_link *l)
{
    return l && !l->stopping && l->client && l->state && strcmp(l->state, "ok") == 0;
}

/* Point de montage de la Station pour le hub : celui de l'enveloppe de la dernière réponse à
 * survey-request (la base du jeton), sinon celui de /status (absent tant que le hub n'a pas de
 * fenêtre d'observation : 409 no_observation). */
static bool moy_mp(st_hub_link *l, const char **mp, size_t *mpn)
{
    if (l->moy.mp) {
        *mp = l->moy.mp;
        *mpn = strlen(l->moy.mp);
        return *mpn > 0;
    }
    const sj *s = res_body(l, "status");
    return s && sj_as_str(sj_get(s, "mountpoint"), mp, mpn) && *mpn > 0;
}

static void moy_post_done(st_hub_link *l, int status, sj *v, st_call_error *e);

static void moy_erreur(st_hub_link *l, int status, const st_call_error *e, const char *defaut)
{
    ge_ds t = {0};
    if (e) st_call_error_text(&t, e);
    set_str(&l->moy.error, t.s ? t.s : defaut);
    ge_ds_free(&t);
    set_str(&l->moy.error_code, e && e->code ? e->code : "http_error");
    l->moy.has_http = e ? e->has_http : status > 0;
    l->moy.http = e ? e->http : (uint16_t)(status > 0 ? status : 0);
    l->moy.has_retry = e && e->has_retry_after;
    l->moy.retry_after_s = e && e->has_retry_after ? e->retry_after_s : 0;
    l->moy.denied = false;
}

/* Envoi de la demande gardée (motif, commentaire) au point de montage connu ; faux si impossible. */
static bool moy_envoyer(st_hub_link *l)
{
    const char *mp;
    size_t mpn;
    if (!moy_mp(l, &mp, &mpn)) return false;
    sj *b = sj_obj();
    bool ok = b && sj_set(b, "mountpoint", sj_strn(mp, mpn)) && sj_set(b, "reason", sj_str(l->moy.reason)) &&
              (!l->moy.comment || sj_set(b, "comment", sj_str(l->moy.comment)));
    if (ok) hub_call(l, "POST", MOY_PATH, b, nullptr, 0, 30, moy_post_done);
    sj_free(b);
    return ok;
}

/* Réponse du hub : la demande (`request`, objet ou null) remplace celle qu'on connaissait ; le
 * point de montage de l'enveloppe est gardé. */
static void moy_fin(st_hub_link *l, int status, sj *v, st_call_error *e, bool post)
{
    bool envoi = post || l->moy.pending; /* échec à montrer comme celui d'un envoi */
    l->moy.at_ms = now_ms();
    if (!e && status >= 200 && status < 300) {
        const sj *r = v ? sj_get(v, "request") : nullptr;
        const char *mp;
        size_t mpn;
        if (v && sj_as_str(sj_get(v, "mountpoint"), &mp, &mpn) && mpn > 0 && !memchr(mp, 0, mpn)) {
            char *m = st_strndup(mp, mpn);
            if (m) {
                free(l->moy.mp);
                l->moy.mp = m;
            }
        }
        if (r || !post) {
            sj *c = r ? sj_clone(r) : sj_null();
            if (c) {
                sj_free(l->moy.request);
                l->moy.request = c;
            }
        }
        l->moy.read = true;
        if (post) l->moy.denied = false;
        if (!l->moy.denied) {
            set_str(&l->moy.error, nullptr);
            set_str(&l->moy.error_code, nullptr);
            l->moy.has_http = l->moy.has_retry = false;
        }
        if (!post && l->moy.pending) {
            /* Demande en attente du point de montage : elle part maintenant. */
            l->moy.pending = false;
            sj_free(v);
            if (moy_envoyer(l)) return; /* busy reste vrai jusqu'à la réponse */
            moy_erreur(l, 0, nullptr, "point de montage inconnu du hub : demande non envoyée");
            l->moy.busy = false;
            return;
        }
    } else if (envoi || !l->moy.error) {
        /* Échec d'un envoi (toujours montré) ou d'une relecture (montré tant qu'aucun refus d'envoi
         * n'est affiché) : texte, code, statut HTTP et attente demandée par le hub. */
        moy_erreur(l, status, e, "réponse inattendue du hub");
        l->moy.denied = post && l->moy.has_http && l->moy.http == 403;
    }
    l->moy.pending = false;
    l->moy.busy = false;
    sj_free(v);
    if (e) {
        st_call_error_free(e);
        free(e);
    }
}

static void moy_post_done(st_hub_link *l, int status, sj *v, st_call_error *e) { moy_fin(l, status, v, e, true); }
static void moy_get_done(st_hub_link *l, int status, sj *v, st_call_error *e) { moy_fin(l, status, v, e, false); }

int st_hub_link_moyenne_demander(st_hub_link *l, const char *reason, const char *comment, int64_t now_ms)
{
    if (!moy_reliee(l)) return 1;
    if (l->moy.busy) return 2;
    char *r = st_strdup(reason), *c = comment && *comment ? st_strdup(comment) : nullptr;
    if (!r || (comment && *comment && !c)) {
        free(r);
        free(c);
        return -1;
    }
    free(l->moy.reason);
    free(l->moy.comment);
    l->moy.reason = r;
    l->moy.comment = c;
    l->moy.busy = true;
    l->moy.read_ms = now_ms;
    const char *mp;
    size_t mpn;
    if (moy_mp(l, &mp, &mpn)) {
        if (moy_envoyer(l)) return 0;
        l->moy.busy = false;
        return -1;
    }
    /* Point de montage pas encore connu : relu d'abord (enveloppe de GET survey-request). */
    l->moy.pending = true;
    hub_call(l, "GET", MOY_PATH, nullptr, nullptr, 0, 30, moy_get_done);
    return 0;
}

bool st_hub_link_moyenne_lire(st_hub_link *l, int64_t now_ms)
{
    if (!moy_reliee(l) || l->moy.busy) return false;
    /* Même délai après un échec : un hub sans cette fonction n'est pas relu à chaque page. */
    if (now_ms >= l->moy.read_ms && now_ms - l->moy.read_ms < 20000) return false;
    l->moy.busy = true;
    l->moy.read_ms = now_ms;
    hub_call(l, "GET", MOY_PATH, nullptr, nullptr, 0, 30, moy_get_done);
    return true;
}

sj *st_hub_link_moyenne_json(st_hub_link *l, bool details)
{
    const char *mp = nullptr;
    size_t mpn = 0;
    bool reliee = moy_reliee(l), connu = moy_mp(l, &mp, &mpn);
    const char *pl = l->cfg && l->cfg->pipeline ? l->cfg->pipeline
                     : l->full && l->full->n_pipelines ? l->full->pipelines[0].id
                                                       : "";
    sj *req = sj_null();
    if (l->moy.request && !sj_is_null(l->moy.request)) {
        sj_free(req);
        req = sj_clone(l->moy.request);
        /* Sans connexion : ni le mot de la Station ni le motif du refus. */
        if (req && !details && (!sj_set(req, "comment", sj_null()) || !sj_set(req, "refusal_reason", sj_null()))) {
            sj_free(req);
            req = nullptr;
        }
    }
    sj *o = req ? sj_obj() : nullptr;
    bool ok = o && sj_set(o, "request", req) && sj_set(o, "pipeline", sj_str(pl)) && sj_set(o, "url", sj_str(l->cfg && l->cfg->url ? l->cfg->url : "")) &&
              sj_set(o, "state", sj_str(l->state ? l->state : "")) && sj_set(o, "linked", sj_bool(reliee)) &&
              sj_set(o, "mountpoint", connu ? sj_strn(mp, mpn) : sj_null()) && sj_set(o, "busy", sj_bool(l->moy.busy)) &&
              sj_set(o, "known", sj_bool(l->moy.read)) &&
              sj_set(o, "at_ms", l->moy.at_ms ? sj_i64(l->moy.at_ms) : sj_null()) &&
              sj_set(o, "error", l->moy.error ? sj_str(l->moy.error) : sj_null()) &&
              sj_set(o, "error_code", l->moy.error_code ? sj_str(l->moy.error_code) : sj_null()) &&
              sj_set(o, "http", l->moy.error && l->moy.has_http ? sj_u64(l->moy.http) : sj_null()) &&
              sj_set(o, "retry_after_s", l->moy.error && l->moy.has_retry ? sj_u64(l->moy.retry_after_s) : sj_null());
    if (!ok) {
        if (!o) sj_free(req);
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* Résultat d'un tour (Ok : e nullptr). */
static void finish_round(st_hub_link *l, st_call_error *e)
{
    int64_t now = l->job_now;
    l->requests++;
    if (!e) {
        l->attempts = 0;
        l->state = "ok";
        set_str(&l->last_error, nullptr);
        set_str(&l->last_error_code, nullptr);
        l->has_next_try = false;
        relance_fin(l, true);
    } else {
        ge_ds t = {0};
        st_call_error_text(&t, e);
        fprintf(stderr, "hub : %s\n", t.s ? t.s : "");
        set_str(&l->last_error, t.s ? t.s : "");
        ge_ds_free(&t);
        set_str(&l->last_error_code, e->code);
        relance_fin(l, false);
        uint64_t secs;
        uint32_t ms;
        int r = st_hub_retry_delay(e, l->attempts, jitter(), &secs, &ms);
        if (r < 0) {
            /* `Duration::from_secs_f64` panique : la tâche de la liaison s'arrête */
            fprintf(stderr, "hub : délai de nouvel essai hors limites, liaison arrêtée\n");
            st_call_error_free(e);
            free(e);
            l->job = -2;
            return;
        }
        if (r > 0) {
            l->attempts++;
            l->resume_pending = true;
            l->state = st_hub_link_state(e);
            uint64_t d = secs * 1000u + ms; /* `as_millis() as i64` (repli) */
            int64_t retry_at = (int64_t)((uint64_t)now + d);
            /* Sans fenêtre QC, le statut et les conseils ne peuvent pas encore être lus.
             * Conserver pour chaque route son délai de reprise, sans suspendre la télémétrie
             * annoncée indépendamment dans /meta. */
            bool sans_fenetre = l->job >= 0 && (!strcmp(CAD[l->job].name, "status") ||
                                !strcmp(CAD[l->job].name, "stream_advice")) &&
                                l->telemetry_on && e->has_http && e->http == 409 && e->code &&
                                !strcmp(e->code, "no_observation") &&
                                fonction_annoncee(res_body(l, "meta"), "station_features", "recording");
            if (sans_fenetre) {
                res_remove(l, CAD[l->job].name);
                if (retry_at < now + 30000) retry_at = now + 30000;
            }
            l->has_next_try = !sans_fenetre;
            l->next_try_ms = retry_at;
            if (l->job >= 0) {
                l->next_due[l->job] = retry_at;
                l->due_set[l->job] = true;
            }
        } else {
            l->state = "error";
            if (l->job >= 0) {
                l->next_due[l->job] = now + 600000;
                l->due_set[l->job] = true;
            }
        }
        st_call_error_free(e);
        free(e);
    }
    l->job = -2;
    arm_tick(l);
}

/* `key_rotation_state::advance` à la lecture de `meta` : rotation vérifiée de la clé de
 * publication, écrite dans station.toml (`Change::HubRotate`) quand aucun travail de mise à jour
 * n'est en attente, puis sortie 76 (redémarrage). */
static bool absent(const char *dir, const char *rel)
{
    ge_ds p = {0};
    ge_ds_cat(&p, dir);
    if (p.len && p.s[p.len - 1] != '/') ge_ds_ch(&p, '/');
    ge_ds_cat(&p, rel);
    struct stat sb;
    bool r = !p.oom && lstat(p.s, &sb) != 0 && errno == ENOENT;
    ge_ds_free(&p);
    return r;
}

static void rotate_on_meta(st_hub_link *l, const sj *chain)
{
    if (!chain || !l->config_path || !l->fingerprint) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    st_utc now = {(int64_t)ts.tv_sec, (uint32_t)ts.tv_nsec};
    bool has = false;
    ge_ds key = {0}, hist = {0}, err = {0};
    int rc = st_keyrot_advance(l->cfg, chain, now, &has, &key, &hist, &err);
    if (rc) {
        fprintf(stderr, "chaîne de rotation refusée : %s\n", err.s ? err.s : "");
    } else if (has) {
        const char *env = getenv("STATION_BASE_DIR");
        const char *state = env ? env : l->dir;
        /* Propre au C : la porte des écritures aussi. Fermée (changement en attente, écriture du
         * firmware d'un récepteur en cours), la rotation est reprise à la lecture suivante de `meta`,
         * faite toutes les 10 s pendant l'écriture. */
        if (st_firmware_writing()) l->rotate_retry_ms = now_ms() + 10000;
        if (absent(state, "bin/pending.json") && absent(state, "bin/rollback.json") &&
            absent(state, "receiver/job.json") && st_write_permit_acquire()) {
            ge_ds backup = {0}, what = {0}, e2 = {0};
            clock_gettime(CLOCK_REALTIME, &ts);
            st_utc now2 = {(int64_t)ts.tv_sec, (uint32_t)ts.tv_nsec};
            int r = st_settings_rewrite_rotate(l->config_path, l->edition_mode, l->cfg->pipeline, l->fingerprint, chain,
                                               now2, &backup, &what, &e2);
            if (r == 0) {
                fprintf(stderr, "rotation de clé vérifiée et enregistrée ; redémarrage requis\n");
                if (l->exit_fn) l->exit_fn(l->exit_arg, 76, "demande du hub");
            } else {
                st_write_permit_release();
                fprintf(stderr, "rotation de clé refusée : %s\n", e2.s ? e2.s : "");
            }
            ge_ds_free(&backup);
            ge_ds_free(&what);
            ge_ds_free(&e2);
        }
    }
    ge_ds_free(&key);
    ge_ds_free(&hist);
    ge_ds_free(&err);
}

void st_hub_link_set_rotation(st_hub_link *l, const char *config_path, st_mode edition_mode, const char *fingerprint,
                              st_hub_exit_fn exit_fn, void *arg)
{
    free(l->config_path);
    free(l->fingerprint);
    l->config_path = config_path ? st_strdup(config_path) : nullptr;
    l->fingerprint = fingerprint ? st_strdup(fingerprint) : nullptr;
    l->edition_mode = edition_mode;
    l->exit_fn = exit_fn;
    l->exit_arg = arg;
}

void st_hub_link_set_fingerprint(st_hub_link *l, const char *fingerprint)
{
    if (!l || !l->config_path) return; /* pas de rotation */
    free(l->fingerprint);
    l->fingerprint = fingerprint ? st_strdup(fingerprint) : nullptr;
}

static void got_resource(st_hub_link *l, int status, sj *v, st_call_error *e)
{
    (void)status;
    const char *name = l->job == -1 ? "meta" : CAD[l->job].name;
    if (e) {
        sj *u = st_hub_optional_unavailable(name, e);
        if (u) {
            st_call_error_free(e);
            free(e);
            e = nullptr;
            v = u;
        }
    }
    if (!e && l->job == -1 && l->cfg->update_signing_key) rotate_on_meta(l, sj_get(v, "update_key_rotations"));
    if (!e) {
        int64_t now = l->job_now;
        if (l->job >= 0) {
            l->next_due[l->job] = now + (int64_t)CAD[l->job].every * 1000;
            l->due_set[l->job] = true;
        }
        l->have_meta = true;
        const char *p;
        size_t n;
        const sj *iv = sj_get(v, "hub_instance_id");
        if (iv && sj_as_str(iv, &p, &n)) {
            free(l->hub_instance_id);
            l->hub_instance_id = st_strndup(p, n);
        }
        res_set(l, name, now, v);
        sj_free(v);
    }
    finish_round(l, e);
}

static void got_metadata(st_hub_link *l, int status, sj *v, st_call_error *e)
{
    (void)status;
    if (!e) {
        l->metadata_state = "sent";
        int64_t rev;
        const sj *rv = sj_get(v, "revision");
        l->has_metadata_revision = rv && sj_as_i64(rv, &rev);
        l->metadata_revision = l->has_metadata_revision ? rev : 0;
        res_remove(l, "metadata");
        sj_free(v);
        sj *d = st_hub_gate_metadata(l->metadata, res_body(l, "meta"));
        ge_ds t = {0};
        if (d) sj_write(&t, d);
        sj_free(d);
        free(l->metadata_sent);
        l->metadata_sent = st_ds_take(&t);
        finish_round(l, nullptr);
        return;
    }
    if ((e->has_http && e->http == 403) || strcmp(e->code, "antenna_unknown") == 0 ||
        strcmp(e->code, "antenna_format") == 0) {
        l->metadata_state = "refused";
        fprintf(stderr, "hub : déclaration de l'antenne refusée (%s) : %s\n", e->code, e->message);
        st_call_error_free(e);
        free(e);
        finish_round(l, nullptr);
        return;
    }
    l->metadata_state = "error";
    if (strcmp(e->code, "generation_mismatch") == 0) res_remove(l, "generations");
    finish_round(l, e);
}

static void got_telemetry(st_hub_link *l, int status, sj *v, st_call_error *e)
{
    (void)status;
    sj_free(v);
    if (!e) {
        l->telemetry_sent++;
    } else {
        l->telemetry_refused++;
        if (e->has_http && e->http >= 400 && e->http < 500) l->telemetry_4xx++;
        if (strcmp(e->code, "generation_mismatch") == 0) res_remove(l, "generations");
    }
    finish_round(l, e);
}

static sj *host_info(void)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    char b[4096];
    size_t n;
    bool has_up = false, has_load = false, has_mem = false, has_temp = false;
    uint64_t up = 0;
    double load = 0, mem = 0, temp = 0;
    char *s = st_read_small("/proc/uptime", sizeof b, &n);
    if (s) {
        ge_ws_iter it = ge_ws(ge_sv_of(s, n));
        ge_sv t;
        double v;
        if (ge_ws_next(&it, &t) && gc_parse_f64(t.p, t.n, &v)) {
            has_up = true;
            up = gc_f64_as_u64(v);
        }
        free(s);
    }
    s = st_read_small("/proc/loadavg", sizeof b, &n);
    if (s) {
        ge_ws_iter it = ge_ws(ge_sv_of(s, n));
        ge_sv t;
        has_load = ge_ws_next(&it, &t) && gc_parse_f64(t.p, t.n, &load);
        free(s);
    }
    s = st_read_small("/proc/meminfo", 1 << 16, &n);
    if (s) {
        double tot = 0, av = 0;
        bool ht = false, ha = false;
        ge_lines ls;
        ge_lines_init(&ls, s, n);
        ge_sv line;
        while (ge_lines_next(&ls, &line)) {
            bool isT = ge_sv_starts_with(line, "MemTotal:"), isA = ge_sv_starts_with(line, "MemAvailable:");
            if ((!isT || ht) && (!isA || ha)) continue;
            ge_ws_iter it = ge_ws(line);
            ge_sv t;
            double v;
            if (ge_ws_next(&it, &t) && ge_ws_next(&it, &t) && gc_parse_f64(t.p, t.n, &v)) {
                if (isT) {
                    ht = true;
                    tot = v;
                } else {
                    ha = true;
                    av = v;
                }
            } else {
                if (isT) ht = true, tot = NAN;
                if (isA) ha = true, av = NAN;
            }
        }
        if (ht && ha && !isnan(tot) && !isnan(av)) {
            has_mem = true;
            mem = round((tot - av) / tot * 100.0);
        }
        free(s);
    }
    s = st_read_small("/sys/class/thermal/thermal_zone0/temp", sizeof b, &n);
    if (s) {
        ge_sv t = ge_sv_trim(ge_sv_of(s, n));
        double v;
        if (gc_parse_f64(t.p, t.n, &v)) {
            has_temp = true;
            temp = round(v / 100.0) / 10.0;
        }
        free(s);
    }
    bool ok = sj_set(o, "uptime_s", has_up ? sj_u64(up) : sj_null()) &&
              sj_set(o, "load_1", has_load && isfinite(load) ? sj_f64(load) : sj_null()) &&
              sj_set(o, "mem_used_pct", has_mem && isfinite(mem) ? sj_f64(mem) : sj_null()) &&
              sj_set(o, "cpu_temp_c", has_temp && isfinite(temp) ? sj_f64(temp) : sj_null());
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* Contrat 08. Une seule chaîne, jamais un message libre ni un chemin. Une erreur prime
 * sur l'attente, puis sur l'écriture. À état égal, préférer le volume le plus rempli. */
static sj *etat_enregistrement(st_hub_link *l)
{
    size_t n;
    const st_pipeline_status *ps = st_shared_pipelines(l->shared, &n);
    if (!ps || l->pidx >= n) return nullptr;
    const st_pipeline_status *p = &ps[l->pidx];
    const st_place *place = st_shared_place(l->shared);
    enum rang { ARRET, ECRITURE, ATTENTE, PAUSE } priorite = ARRET;
    static const char *const etats[] = {"off", "writing", "waiting", "paused"};
    const char *motif = nullptr;
    uint64_t libre = 0;
    bool mesure = false;
    for (size_t i = 0; i < p->n_outputs; i++) {
        const st_output_status *o = &p->outputs[i];
        if (!o->kind || (strcmp(o->kind, "file") && strcmp(o->kind, "rinex"))) continue;
        if (!o->state) return nullptr;
        if (!strcmp(o->state, "disabled")) continue;
        enum rang rang = !strcmp(o->state, "error") ? PAUSE : !strcmp(o->state, "writing") ? ECRITURE : ATTENTE;
        if (rang < priorite) continue;
        const char *raison = nullptr;
        if (rang == PAUSE) {
            const char *e = o->last_error ? o->last_error : "";
            raison = !strcmp(e, ST_PLACE_MOTIF_PLEIN) ? "space" : !strcmp(e, ST_PLACE_MOTIF_ABSENT) ? "missing" :
                     !strcmp(e, ST_PLACE_MUET) ? "unresponsive" : "io";
        }
        uint64_t octets = 0;
        bool lu = (!raison || !strcmp(raison, "space")) && st_place_libre(place, p->id, i, &octets) && octets <= INT64_MAX;
        if (rang == priorite && (!lu || (mesure && octets >= libre))) continue;
        priorite = rang;
        motif = raison;
        mesure = lu;
        libre = octets;
    }
    sj *r = sj_obj();
    if (r && sj_set(r, "state", sj_str(etats[priorite])) &&
        (!motif || sj_set(r, "reason", sj_str(motif))) && (!mesure || sj_set(r, "free_bytes", sj_u64(libre)))) return r;
    sj_free(r);
    return nullptr;
}

/* Double accord : télémétrie de cette liaison déjà active et URL exacte choisie
 * par l'exploitant. Aucun chemin, libellé de sortie ou message d'erreur transmis. */
static bool diagnostic_hub(const st_hub_link *l, sj *services)
{
    const char *dest = getenv("STATION_DIAGNOSTIC_HUB");
    if (!l->telemetry_on || !dest || !*dest || !l->cfg->url || strcmp(dest, l->cfg->url) != 0) return true;
    return sj_set(services, "telemetry_4xx", sj_u64(l->telemetry_4xx)) &&
           sj_set(services, "telemetry_errors", sj_u64(l->telemetry_refused)) &&
           sj_set(services, "resumed_calls", sj_u64(l->resumed_calls)) &&
           sj_set(services, "reports_dropped", sj_u64(l->reports_dropped));
}

/* `telemetry_body(shared, pidx, sample_id)`. */
static sj *telemetry_body(st_hub_link *l, const char *sample)
{
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(l->shared, &np);
    int64_t now = now_ms(), mono = st_mono_ms();
    const st_pipeline_status *p = l->pidx < np ? &ps[l->pidx] : nullptr;
    sj *receiver = nullptr, *net = nullptr;
    ge_ds mount = {0};
    ge_ds_catn(&mount, "", 0);
    if (p) {
        st_finding *f = nullptr;
        size_t nf = 0;
        if (!st_crosscheck(ps, np, &f, &nf)) nf = 0;
        const st_input_status *inp = p->has_active_input && p->active_input < p->n_inputs ? &p->inputs[p->active_input]
                                                                                           : nullptr;
        const st_output_status *out = nullptr;
        for (size_t i = 0; i < p->n_outputs && !out; i++)
            if (strncmp(p->outputs[i].label, "ntrip", 5) == 0) out = &p->outputs[i];
        if (out) {
            const char *sl = strrchr(out->label, '/');
            ge_ds_cat(&mount, sl ? sl + 1 : out->label);
        }
        sj *cross = sj_arr();
        for (size_t i = 0; cross && i < nf; i++)
            if (strcmp(f[i].pipeline, p->id) == 0) {
                sj *x = sj_obj();
                if (!x || !sj_set(x, "kind", sj_str(f[i].kind)) || !sj_set(x, "level", sj_str(f[i].level)) ||
                    !sj_set(x, "message", sj_str(f[i].message)) || !sj_push(cross, x)) {
                    sj_free(x);
                }
            }
        st_findings_free(f, nf);
        sj *health = sj_null();
        if (inp && inp->has_rx_health_ms && now - inp->rx_health_ms < ST_MON_RX_HEALTH_FRESH_MS && inp->has_rx_health) {
            ge_ds pd = {0};
            st_pipeline_json(&pd, p);
            sj *pj = sj_parse(pd.s ? pd.s : "", pd.len);
            ge_ds_free(&pd);
            const sj *ins = pj ? sj_get(pj, "inputs") : nullptr;
            const sj *h = ins && ins->kind == SJ_ARR && p->active_input < ins->a.n ? sj_get(ins->a.v[p->active_input], "rx_health")
                                                                                 : nullptr;
            if (h) {
                sj_free(health);
                health = sj_clone(h);
                if (health && health->kind == SJ_OBJ) (void)sj_set(health, "antenna_seen_ok", sj_bool(inp->antenna_seen_ok));
            }
            sj_free(pj);
        }
        ge_ds kind = {0};
        if (inp) {
            ge_ws_iter it = ge_ws(ge_sv_cstr(inp->label));
            ge_sv t;
            ge_ds_catn(&kind, "", 0);
            if (ge_ws_next(&it, &t)) ge_ds_sv(&kind, t);
        }
        /* Une mise à l'heure modifie la date UTC, pas l'âge de la dernière trame. */
        int64_t age = inp && inp->has_last_frame_ms
                          ? st_horloge_duree_ms(inp->last_frame_ms, now, inp->has_last_frame_mono,
                                               inp->last_frame_mono_ms, mono)
                          : -1;
        receiver = sj_obj();
        if (receiver &&
            !(sj_set(receiver, "last_byte_age_s", age >= 0 ? sj_f64((double)age / 1000.0) : sj_null()) &&
              sj_set(receiver, "crc_errors", inp ? sj_u64(inp->crc_errors) : sj_null()) &&
              sj_set(receiver, "connections", inp ? sj_u64(inp->connections) : sj_null()) &&
              sj_set(receiver, "active_input", p->has_active_input ? sj_u64(p->active_input) : sj_null()) &&
              sj_set(receiver, "active_kind", inp ? sj_str(kind.s ? kind.s : "") : sj_null()) &&
              sj_set(receiver, "inputs", sj_u64(p->n_inputs)) && sj_set(receiver, "switches", sj_u64(p->switches)) &&
              sj_set(receiver, "switches_last_hour", sj_u64(st_pipeline_switches_last_hour(p, now))) &&
              sj_set(receiver, "crosscheck", cross) && sj_set(receiver, "health", health))) {
            sj_free(receiver);
            receiver = nullptr;
        }
        ge_ds_free(&kind);
        sj *outs = sj_arr();
        for (size_t i = 0; outs && i < p->n_outputs; i++) {
            const st_output_status *o = &p->outputs[i];
            if (strncmp(o->label, "ntrip", 5) != 0) continue;
            ge_ds nm = {0};
            if (o->name)
                ge_ds_cat(&nm, o->name);
            else
                st_ds_printf(&nm, "sortie %zu", i + 1);
            sj *x = sj_obj();
            if (!x || !sj_set(x, "name", sj_str(nm.s ? nm.s : "")) || !sj_set(x, "state", sj_str(o->state)) ||
                !sj_set(x, "connected", sj_bool(o->has_connected_since_ms)) || !sj_set(x, "sessions", sj_u64(o->sessions)) ||
                !sj_set(x, "uplink_bytes", sj_u64(o->bytes_sent)) || !sj_set(x, "antenna", ostr(o->antenna)) ||
                !sj_push(outs, x))
                sj_free(x);
            ge_ds_free(&nm);
        }
        net = sj_obj();
        if (net && !(sj_set(net, "source_sessions", out ? sj_u64(out->sessions) : sj_null()) &&
                     sj_set(net, "uplink_bytes", out ? sj_u64(out->bytes_sent) : sj_null()) && sj_set(net, "outputs", outs))) {
            sj_free(net);
            net = nullptr;
        }
    }
    ge_ds at = {0};
    utc_millis(&at);
    sj *o = sj_obj(), *svc = sj_obj();
    bool ok = o && svc && sj_set(svc, "rtkc_station", sj_str("running")) &&
              sj_set(svc, "edition", sj_str(l->master ? "master" : "station")) &&
              sj_set(o, "api_version", sj_str("1.0")) && sj_set(o, "mountpoint", sj_str(mount.s ? mount.s : "")) &&
              sj_set(o, "sample_id", sj_str(sample)) && sj_set(o, "observed_at_utc", sj_str(at.s ? at.s : "")) &&
              sj_set(o, "time_scale", sj_str("UTC")) && sj_set(o, "host", host_info()) &&
              sj_set(o, "network", net ? net : sj_null()) && sj_set(o, "receiver", receiver ? receiver : sj_null()) &&
              diagnostic_hub(l, svc) && sj_set(o, "services", svc);
    ge_ds_free(&at);
    ge_ds_free(&mount);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* Les dates transmises au hub restent en UTC. Les délais internes suivent le temps écoulé. */
static void link_clock(st_hub_link *l, int64_t now, int64_t mono)
{
    int64_t jump = st_horloge_saut(&l->clock, now, mono, ST_HORLOGE_SEUIL_MS);
    if (!jump) return;
    if (l->has_next_try) l->next_try_ms += jump;
    if (l->rotate_retry_ms) l->rotate_retry_ms += jump;
    if (l->next_telemetry) l->next_telemetry += jump;
    for (int k = 0; k < NCAD; k++)
        if (l->due_set[k]) l->next_due[k] += jump;
}

static void tick_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_hub_link *l = arg;
    int64_t now = now_ms();
    link_clock(l, now, st_mono_ms());
    if (l->resync) {
        l->resync = false;
        memset(l->due_set, 0, sizeof l->due_set);
        l->have_meta = false;
    }
    if (l->rotate_retry_ms && now >= l->rotate_retry_ms) {
        l->rotate_retry_ms = 0;
        l->have_meta = false;
    }
    if (l->has_next_try && now < l->next_try_ms) {
        arm_tick(l);
        return;
    }
    l->job_now = now;
    if (!l->have_meta) {
        l->job = -1;
        hub_call(l, "GET", "/api/v1/meta", nullptr, nullptr, 0, 15, got_resource);
        return;
    }
    int best = -1;
    int64_t bd = 0;
    bool fleet = hub_has(l, "fleet_context");
    for (int k = 0; k < NCAD; k++) {
        if (k == 6 && !l->cfg->receiver_updates) continue;
        if (k == 7 && !fleet) continue;
        int64_t d = l->due_set[k] ? l->next_due[k] : 0;
        if (d > now) continue;
        /* Après lecture de la clé dans /meta, annoncer la compatibilité HTTPS même
         * si le Hub n’a encore aucune observation. Respecter ensuite la cadence
         * normale et tous les délais de reprise. */
        if (!l->due_set[k] && !strcmp(CAD[k].name, "update") && l->upd && l->cfg->update_signing_key &&
            !strncmp(mj_hub_origin(l), "https://", 8)) {
            best = k;
            break;
        }
        if (best < 0 || d < bd) {
            best = k;
            bd = d;
        }
    }
    if (best >= 0) {
        l->job = best;
        hub_call(l, "GET", CAD[best].path, nullptr, nullptr, 0, 15, got_resource);
        return;
    }
    int64_t gen;
    if (l->metadata && strcmp(l->metadata_state, "refused") != 0 && source_generation(l, &gen)) {
        sj *d = st_hub_gate_metadata(l->metadata, res_body(l, "meta"));
        ge_ds t = {0};
        if (d) sj_write(&t, d);
        bool differs = !l->metadata_sent || strcmp(l->metadata_sent, t.s ? t.s : "") != 0;
        ge_ds_free(&t);
        if (d && differs) {
            l->job = -3;
            (void)sj_set(d, "api_version", sj_str("1.0"));
            (void)sj_set(d, "generation", sj_i64(gen));
            (void)sj_set(d, "time_scale", sj_str("UTC"));
            const sj *st = res_body(l, "status");
            const sj *mp = st ? sj_get(st, "mountpoint") : nullptr;
            const char *p;
            size_t n;
            if (mp && sj_as_str(mp, &p, &n)) (void)sj_setn(d, "mountpoint", 10, sj_strn(p, n));
            char id[37], im[32];
            uuid4(id);
            snprintf(im, sizeof im, "\"%lld\"", (long long)gen);
            st_kv h[2] = {{"idempotency-key", id}, {"if-match", im}};
            hub_call(l, "PUT", "/api/v1/station/metadata", d, h, 2, 15, got_metadata);
            sj_free(d);
            return;
        }
        sj_free(d);
    }
    if (l->telemetry_on && now >= l->next_telemetry) {
        l->next_telemetry = now + TELEMETRY_EVERY_S * 1000;
        l->job = -4;
        if (!source_generation(l, &gen)) {
            finish_round(l, nullptr);
            return;
        }
        char id[37], im[32];
        uuid4(id);
        sj *body = telemetry_body(l, id);
        if (body && fonction_annoncee(res_body(l, "meta"), "station_features", "recording")) {
            sj *etat = etat_enregistrement(l);
            if (etat) (void)sj_set(body, "recording", etat);
        }
        /* Résumé des agents (`agents::telemetry_summary`) quand le hub l'accepte ; rien avant
         * leur premier pas. */
        if (body && hub_has(l, "agents")) {
            sj *a = st_ag_telemetry_summary(st_agents_report());
            if (a) (void)sj_set(body, "agents", a);
        }
        /* OSNMA en lecture seule (propre au C) : seulement si le réglage est actif et que le hub l'annonce
         * (un hub qui ne le connaît pas refuserait toute la télémétrie). */
        if (body && st_osnma_enabled() && hub_has(l, "osnma")) {
            size_t np2;
            const st_pipeline_status *pp = st_shared_pipelines(l->shared, &np2);
            const st_pipeline_status *p2 = l->pidx < np2 ? &pp[l->pidx] : nullptr;
            const st_input_status *in2 = p2 ? st_osnma_input_of(p2) : nullptr;
            st_osnma_view none = {0};
            st_osnma_settings os;
            st_osnma_current(&os);
            (void)sj_set(body, "osnma", st_osnma_view_json(in2 ? &in2->osnma : &none, &os, now_ms()));
        }
        const sj *st = res_body(l, "status");
        if (!st && body && sj_get(body, "recording")) st = res_body(l, "generations");
        const sj *mp = st ? sj_get(st, "mountpoint") : nullptr;
        const char *p;
        size_t n;
        if (body && mp && sj_as_str(mp, &p, &n)) (void)sj_set(body, "mountpoint", sj_strn(p, n));
        snprintf(im, sizeof im, "\"%lld\"", (long long)gen);
        st_kv h[2] = {{"idempotency-key", id}, {"if-match", im}};
        if (!body) {
            finish_round(l, nullptr);
            return;
        }
        hub_call(l, "POST", "/api/v1/station/telemetry", body, h, 2, 15, got_telemetry);
        sj_free(body);
        return;
    }
    arm_tick(l);
}

/* ---- événements ---------------------------------------------------------------------------- */

static void ev_poll(st_hub_link *l);

static void ev_timer_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    ev_poll(arg);
}

static void ev_sleep(st_hub_link *l, uint64_t ms)
{
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)((ms % 1000) * 1000)};
    event_add(l->ev_timer, &tv);
}

static void ev_soon(st_hub_link *l)
{
    struct timeval tv = {0, 0};
    event_add(l->ev_timer, &tv);
}

/* `persist_cursor` : vrai si enregistré ; sinon état d'erreur et attente de 5 s. */
static bool persist(st_hub_link *l, st_hub_cursor *next,sj *list)
{
    if (!list||st_hub_save_events(l->cursor_path, next,list) != 0) {
        sj_free(list);
        fprintf(stderr, "hub : curseur non enregistré, progression suspendue\n");
        l->events_state = "error";
        /* L'attente ne concerne que les événements. La télémétrie garde ses échéances. */
        st_hub_cursor_free(next);
        ev_sleep(l, 5000);
        return false;
    }
    sj_free(l->events);l->events=list;
    st_hub_cursor_free(&l->cur);
    l->cur = *next;
    *next = (st_hub_cursor){0};
    return true;
}

static void got_events(st_hub_link *l, int status, sj *v, st_call_error *e)
{
    (void)status;
    if (!e) {
        l->ev_attempts = 0;
        int64_t next;
        const char *why;
        if (st_hub_validate_event_page(v, l->cur.after, &next, &why) != 0) {
            fprintf(stderr, "hub : page d'événements refusée (%s), curseur conservé\n", why);
            l->events_state = "error";
            l->resync = true;
            sj_free(v);
            ev_sleep(l, 5000);
            return;
        }
        const char *p;
        size_t n;
        const sj *iv = sj_get(v, "hub_instance_id");
        char *inst = iv && sj_as_str(iv, &p, &n) && n > 0 && n <= 128 ? st_strndup(p, n) : nullptr;
        if (l->cur.hub_instance_id && inst && strcmp(l->cur.hub_instance_id, inst) != 0) {
            fprintf(stderr, "hub : nouvelle instance, événements relus depuis le début\n");
            st_hub_cursor cand = {inst, 0};
            sj_free(v);
            if (!persist(l, &cand,sj_arr())) return;
            l->resync = true;

            l->event_cursor = 0;
            ev_soon(l);
            return;
        }
        const sj *evs = sj_get(v, "events");
        size_t ne = evs && evs->kind == SJ_ARR ? evs->a.n : 0;
        bool same_inst = (!l->cur.hub_instance_id && !inst) ||
                         (l->cur.hub_instance_id && inst && strcmp(l->cur.hub_instance_id, inst) == 0);
        int64_t previous=l->cur.after;
        if (next != l->cur.after || !same_inst || ne) {
            st_hub_cursor cand = {inst, next};
            inst = nullptr;
            sj *list=sj_clone(l->events);
            int64_t seen=previous;
            for(size_t j=0;list&&j<ne;j++){
                const sj *ev=sj_at(evs,j);int64_t seq=st_avis_num(ev,"seq");
                if(seq<=seen||seq>next)continue;
                seen=seq;
                if(!sj_push(list,sj_clone(ev))){sj_free(list);list=nullptr;break;}
                if(sj_len(list)>EVENTS_KEPT){
                    sj_free(list->a.v[0]);memmove(list->a.v,list->a.v+1,EVENTS_KEPT*sizeof *list->a.v);list->a.n--;
                }
            }
            if (!persist(l, &cand,list)) {
                sj_free(v);
                return;
            }
        }
        free(inst);
        l->events_state = "ok";
        l->event_cursor = l->cur.after;
        for (size_t i = 0; i < ne; i++) {
            const sj *ev = evs->a.v[i];
            const sj *t = sj_get(ev, "type");
            if (t && sj_as_str(t, &p, &n)) {
                static const char *const R[] = {"state_changed",  "reference_changed",     "position_verdict",
                                                "advice_changed", "update_planned", "receiver_update_planned"};
                for (size_t k = 0; k < 6; k++)
                    if (n == strlen(R[k]) && memcmp(p, R[k], n) == 0) l->resync = true;
            }
            int64_t seq=st_avis_num(ev,"seq");
            if(seq>previous&&seq<=next&&st_avis_notify(ev,now_ms())&&!strcmp(st_avis_str(ev,"type"),"operator_message")){
                const char *level=st_avis_str(ev,"severity");
                if(strcmp(level,"critical")&&strcmp(level,"warning"))level="info";
                st_notify_publish("message","hub.operator",level,st_avis_str(ev,"message"));
                previous=seq;
            }
        }
        sj_free(v);
        ev_soon(l);
        return;
    }
    if (strcmp(e->code, "events_expired") == 0 || strcmp(e->code, "cursor_ahead") == 0) {
        st_hub_cursor rs = {0};
        if (!st_hub_resync_cursor(e->body, &rs)) {
            fprintf(stderr, "hub : bornes de resynchronisation invalides, curseur conservé\n");
            l->events_state = "error";
            l->resync = true;
            st_call_error_free(e);
            free(e);
            ev_sleep(l, 5000);
            return;
        }
        fprintf(stderr, "hub : événements %s (%s) : resynchronisation\n", e->code, e->message);
        st_call_error_free(e);
        free(e);
        if (!persist(l, &rs,rs.after<l->cur.after?sj_arr():sj_clone(l->events))) return;
        l->resync = true;
        l->events_state = "resync";
        l->event_cursor = l->cur.after;
        ev_soon(l);
        return;
    }
    uint64_t secs = 600;
    uint32_t ms = 0;
    if (st_hub_retry_delay(e, l->ev_attempts, jitter(), &secs, &ms) <= 0) {
        secs = 600;
        ms = 0;
    }
    l->ev_attempts++;
    l->events_state = e->has_http && (e->http == 401 || e->http == 403) ? "refused" : "retry";
    st_call_error_free(e);
    free(e);
    ev_sleep(l, secs * 1000u + ms);
}

static void ev_poll(st_hub_link *l)
{
    char path[96];
    snprintf(path, sizeof path, "/api/v1/station/events?after=%lld&wait_s=30", (long long)l->cur.after);
    hub_call(l, "GET", path, nullptr, nullptr, 0, 45, got_events);
}

/* ---- rapports --------------------------------------------------------------------------------- */

static void rep_send(st_hub_link *l);

static void rep_wake_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    rep_send(arg);
}

static void reports_kick(st_hub_link *l)
{
    if (!l->rep_busy && l->rep_wake) event_active(l->rep_wake, 0, 0);
}

static void got_report(st_hub_link *l, int status, sj *v, st_call_error *e)
{
    (void)status;
    sj_free(v);
    if (e) {
        l->reports_dropped++;
        st_call_error_free(e);
        free(e);
    } else {
        l->reports_sent++;
    }
    l->rep_busy = false;
    rep_send(l);
}

static void rep_send(st_hub_link *l)
{
    /* Liaison sans client (jeton absent ou illisible, adresse refusée…) : le Rust abandonne alors
     * `hub::run` et sa file de rapports, et les rapports suivants sont perdus sans envoi. Le C
     * envoyait au client nul et plantait (banc hub, scénario « jeton absent »). */
    if (!l->client) {
        while (R.n) {
            report_free(&R.q[R.head]);
            R.head = (R.head + 1) % REPORTS_CAP;
            R.n--;
        }
        return;
    }
    while (R.n && !l->rep_busy) {
        report r = R.q[R.head];
        R.q[R.head] = (report){0};
        R.head = (R.head + 1) % REPORTS_CAP;
        R.n--;
        size_t fn;
        char *fp = st_reports_fingerprint(r.code, strlen(r.code), r.message, strlen(r.message), &fn);
        if (!fp || !st_hour_filter_admit(&l->filter, now_ms(), fp, fn)) {
            free(fp);
            l->reports_dropped++;
            report_free(&r);
            continue;
        }
        free(fp);
        st_report rp = {r.level, r.code, r.message};
        sj *body = st_reports_body_now(&rp, l->master ? "rtkc-station-master" : "rtkc-station");
        report_free(&r);
        if (!body) {
            l->reports_dropped++;
            continue;
        }
        l->rep_busy = true;
        hub_call(l, "POST", "/api/v1/reports", body, nullptr, 0, 15, got_report);
        sj_free(body);
    }
}

/* ---- Client ------------------------------------------------------------------------------ */
st_hub_client *st_hub_client_new(struct event_base *base, const char *url, const char *token, const char *ca_pem,
                                 size_t ca_n, ge_ds *err)
{
    bool tls;
    ge_ds norm = {0};
    if (st_hub_check_url(url, strlen(url), &tls, &norm, err) != 0) {
        ge_ds_free(&norm);
        return nullptr;
    }
    size_t dots = 0;
    for (const char *p = token; *p; p++) dots += *p == '.';
    if (strncmp(token, "st1.", 4) != 0 || dots != 2) {
        ge_ds_free(&norm);
        ge_ds_cat(err, "jeton du hub : forme st1.<identifiant>.<secret> attendue");
        return nullptr;
    }
    st_hub_client *c = calloc(1, sizeof *c);
    if (!c) {
        ge_ds_free(&norm);
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    c->base = base;
    c->origin = st_ds_take(&norm);
    c->token = st_strdup(token);
    if (!c->origin || !c->token) {
        st_hub_client_free(c);
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    if (tls) {
        if (!ca_pem) {
            st_hub_client_free(c);
            ge_ds_cat(err, "hub en HTTPS : ca_file (AC du hub) obligatoire");
            return nullptr;
        }
        size_t nc = 0;
        c->tls_ctx = st_netc_ca_new(ca_pem, ca_n, &nc);
        if (!c->tls_ctx || nc == 0) {
            st_hub_client_free(c);
            ge_ds_cat(err, "AC du hub : aucun certificat PEM");
            return nullptr;
        }
    }
    return c;
}

st_hub_client *st_hub_client_from_config(struct event_base *base, const st_hub_config *cfg, const char *base_dir,
                                         ge_ds *err)
{
    bool tls;
    ge_ds norm = {0};
    if (st_hub_check_url(cfg->url ? cfg->url : "", cfg->url ? strlen(cfg->url) : 0, &tls, &norm, err) != 0) {
        ge_ds_free(&norm);
        return nullptr;
    }
    ge_ds_free(&norm);
    st_secret sec = {0};
    sec.password_file = cfg->token_file;
    ge_ds tok = {0};
    int r = st_secret_load_chain(&sec, base_dir, &tok, err);
    if (r < 0) return nullptr;
    const char *t = r > 0 && tok.s ? tok.s : "";
    char *pem = nullptr;
    size_t n = 0;
    if (tls && cfg->ca_file) {
        size_t dots = 0;
        for (const char *p = t; *p; p++) dots += *p == '.';
        if (strncmp(t, "st1.", 4) != 0 || dots != 2) {
            st_secret_free(&tok);
            ge_ds_cat(err, "jeton du hub : forme st1.<identifiant>.<secret> attendue");
            return nullptr;
        }
        ge_ds path = {0};
        if (cfg->ca_file[0] == '/') {
            ge_ds_cat(&path, cfg->ca_file);
        } else {
            ge_ds_cat(&path, base_dir);
            if (path.len && path.s[path.len - 1] != '/') ge_ds_ch(&path, '/');
            ge_ds_cat(&path, cfg->ca_file);
        }
        pem = st_read_small(path.s ? path.s : "", 64u << 20, &n);
        ge_ds_free(&path);
        if (!pem) {
            int e = errno;
            st_secret_free(&tok);
            st_ds_printf(err, "lecture de l'AC du hub: %s (os error %d)", strerror(e), e);
            return nullptr;
        }
    }
    st_hub_client *c = st_hub_client_new(base, cfg->url, t, pem, n, err);
    st_secret_free(&tok);
    free(pem);
    return c;
}

void st_hub_client_free(st_hub_client *c)
{
    if (!c) return;
    free(c->origin);
    if (c->token) {
        OPENSSL_cleanse(c->token, strlen(c->token));
        free(c->token);
    }
    st_netc_ca_free(c->tls_ctx);
    free(c);
}

void st_hub_client_halt(st_hub_client *c)
{
    if (c) c->halted = true;
}

const char *st_hub_client_token(const st_hub_client *c) { return c->token; }

/* ---- démarrage --------------------------------------------------------------------------- */

static void client_error(st_hub_link *l, const char *msg)
{
    l->state = "error";
    set_str(&l->last_error, msg);
}

bool st_hub_link_start(st_hub_link *l, struct event_base *base, const char *base_dir, const st_config *full,
                       st_shared *shared, bool edition_master, bool reports, sj *metadata, bool updater)
{
    const st_hub_config *cfg = l->cfg;
    l->base = base;
    l->full = full;
    l->shared = shared;
    l->master = edition_master;
    l->dir = st_strdup(base_dir);
    l->metadata_state = !cfg->metadata ? "disabled" : metadata ? "pending" : "none";
    if (!cfg->metadata) {
        sj_free(metadata);
        metadata = nullptr;
    }
    l->metadata = metadata;
    /* File des rapports ouverte AVANT la lecture du jeton, comme le Rust (lib.rs : `reports::channel`,
     * puis `hub::run` qui crée le client) : un avertissement levé par cette lecture (« fichier de
     * secret lisible par d'autres comptes ») part au hub. */
    if (reports && !R.owner) {
        R.owner = l;
        l->rep_wake = event_new(base, -1, 0, rep_wake_cb, l);
        if (!l->rep_wake) return false;
    }
    /* Client::new */
    ge_ds err = {0};
    l->client = st_hub_client_from_config(base, cfg, base_dir, &err);
    if (!l->client) {
        client_error(l, err.s ? err.s : "");
        ge_ds_free(&err);
        return l->dir != nullptr;
    }
    l->client_ok = true;
    /* chaîne décrite */
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(shared, &np);
    l->pidx = 0;
    if (cfg->pipeline)
        for (size_t i = 0; i < np; i++)
            if (strcmp(ps[i].id, cfg->pipeline) == 0) {
                l->pidx = i;
                break;
            }
    if (cfg->events) {
        const char *first = full->n_pipelines ? full->pipelines[0].id : nullptr;
        ge_ds cp = {0};
        ge_ds_cat(&cp, base_dir);
        if (cp.len && cp.s[cp.len - 1] != '/') ge_ds_ch(&cp, '/');
        if (cfg->pipeline && (!first || strcmp(cfg->pipeline, first) != 0))
            st_ds_printf(&cp, "hub-events-%s.json", cfg->pipeline);
        else
            ge_ds_cat(&cp, "hub-events.json");
        l->cursor_path = st_ds_take(&cp);
        if (!st_hub_load_events(l->cursor_path, &l->cur,&l->events)) l->cur = (st_hub_cursor){0};
        if (!l->cur.hub_instance_id) l->cur.after = 0;
        l->event_cursor = l->cur.after;
        l->ev_timer = evtimer_new(base, ev_timer_cb, l);
        if (!l->ev_timer || !l->cursor_path) return false;
        ev_soon(l);
    } else {
        l->events_state = "disabled";
    }
    if (updater && cfg->update) {
        /* update::run (contrat 17) : station-majour/src/st_update_run.c ; versions dans
         * STATION_BASE_DIR, sinon à côté de la configuration. */
        const char *ud = getenv("STATION_BASE_DIR");
        l->update = sj_null();
        l->upd = st_upd_run_start(l, base, ud ? ud : base_dir, base_dir, shared, edition_master,
                                  cfg->update_min_uptime_s, cfg->update_signing_key);
        if (!l->upd) return false;
    } else {
        l->update = sj_parse("{\"state\":\"disabled\"}", 20);
    }
    if (cfg->receiver_updates && cfg->receiver_target) {
        /* receiver_job::run (contrat 18) : station-majour/src/st_rxjob_run.c ; tâches dans
         * `receiver_job::state_dir(base_dir)`. */
        const char *sd = getenv("STATION_BASE_DIR");
        const st_pipeline_status *pp = l->pidx < np ? &ps[l->pidx] : nullptr;
        l->receiver_update = sj_null();
        l->rxj = st_rxj_run_start(l, base, sd ? sd : base_dir, pp && pp->id ? pp->id : "", cfg->url,
                                  cfg->receiver_target, cfg->has_receiver_baud ? cfg->receiver_baud : 115200,
                                  cfg->update_signing_key);
        if (!l->rxj) return false;
    } else if (cfg->receiver_updates) {
        l->receiver_update = sj_obj();
        if (l->receiver_update) {
            (void)sj_set(l->receiver_update, "state", sj_str("disabled"));
            (void)sj_set(l->receiver_update, "reason", sj_str("aucun port du récepteur : entrée série ou receiver_target"));
        }
    } else {
        l->receiver_update = sj_parse("{\"state\":\"disabled\"}", 20);
    }
    l->telemetry_on = cfg->telemetry;
    int64_t origin = now_ms();
    link_clock(l, origin, st_mono_ms());
    l->next_telemetry = origin + 15000;
    l->tick = evtimer_new(base, tick_cb, l);
    if (!l->tick) return false;
    arm_tick(l);
    return l->dir != nullptr;
}

void st_hub_link_halt(st_hub_link *l)
{
    l->stopping = true;
    if (l->client) l->client->halted = true;
}

void st_hub_link_free(st_hub_link *l)
{
    if (!l) return;
    l->stopping = true;
    if (R.owner == l) {
        R.owner = nullptr;
        while (R.n) {
            report_free(&R.q[R.head]);
            R.head = (R.head + 1) % REPORTS_CAP;
            R.n--;
        }
    }
    st_upd_run_free(l->upd);
    st_rxj_run_free(l->rxj);
    if (l->tick) event_free(l->tick);
    if (l->ev_timer) event_free(l->ev_timer);
    if (l->rep_wake) event_free(l->rep_wake);
    for (size_t i = 0; i < l->nres; i++) {
        free(l->res[i].name);
        sj_free(l->res[i].body);
    }
    sj_free(l->events);
    sj_free(l->update);
    sj_free(l->receiver_update);
    sj_free(l->metadata);
    free(l->metadata_sent);
    free(l->rl.error);
    sj_free(l->moy.request);
    free(l->moy.error);
    free(l->moy.error_code);
    free(l->moy.mp);
    free(l->moy.reason);
    free(l->moy.comment);
    free(l->dir);
    free(l->config_path);
    free(l->fingerprint);
    st_hub_client_free(l->client);
    free(l->hub_instance_id);
    free(l->last_error);
    free(l->last_error_code);
    free(l->cursor_path);
    st_hub_cursor_free(&l->cur);
    st_hour_filter_free(&l->filter);
    free(l);
}

void st_hub_globals_free(void)
{
    while (X.n) {
        sj_free(X.v[X.head]);
        X.head = (X.head + 1) % EXCHANGES_MAX;
        X.n--;
    }
}

/* ---- update::run et receiver_job::run (station-majour/src/mj_hub.h) ------------------------- */

const sj *mj_hub_resource(st_hub_link *l, const char *name) { return res_body(l, name); }

void mj_hub_set_status(st_hub_link *l, bool receiver, sj *v)
{
    sj **p = receiver ? &l->receiver_update : &l->update;
    sj_free(*p);
    *p = v ? v : sj_null();
}

const char *mj_hub_state(st_hub_link *l) { return l->state; }

const sj *mj_hub_status(st_hub_link *l, bool receiver) { return receiver ? l->receiver_update : l->update; }

bool mj_hub_stopping(st_hub_link *l) { return l->stopping; }

const char *mj_hub_origin(st_hub_link *l) { return l->client && l->client->origin ? l->client->origin : ""; }

/* `client.post_json` par l'API d'appel générique ; réponse ignorée si la liaison est arrêtée
 * (comme `hub_call`). */
typedef struct {
    mj_json_cb cb;
    void *ctx;
} mj_post;

static void mj_post_done(void *arg, int status, sj *v, st_call_error *e)
{
    mj_post p = *(mj_post *)arg;
    free(arg);
    if (status == -2 && !e) return;
    p.cb(p.ctx, status, v, e);
}

void mj_hub_post_json(st_hub_link *l, const char *path, const sj *body, mj_json_cb cb, void *ctx)
{
    mj_post *p = malloc(sizeof *p);
    if (p) *p = (mj_post){cb, ctx};
    if (!p || st_hub_call(l->client, "POST", path, body, nullptr, 0, 20, mj_post_done, p) != 0) {
        free(p);
        cb(ctx, -1, nullptr, err_new(false, 0, "network", "mémoire épuisée", true, false, 0, nullptr));
    }
}

typedef struct {
    st_hub_link *l;
    mj_bytes_cb cb;
    void *ctx;
    char *path;
    uint64_t from, expected, started;
} mj_get;

/* `binary_range_length(Content-Range, from, expected)`. */
static bool mj_range_length(const char *v, uint64_t from, uint64_t expected, uint64_t *len)
{
    if (!v || strncmp(v, "bytes ", 6) != 0) return false;
    const char *r = v + 6, *slash = strchr(r, '/'), *dash = memchr(r, '-', slash ? (size_t)(slash - r) : 0);
    if (!slash || !dash) return false;
    uint64_t x[3];
    const char *b[3] = {r, dash + 1, slash + 1}, *e[3] = {dash, slash, slash + strlen(slash)};
    for (int k = 0; k < 3; k++) {
        const char *p = b[k];
        if (p < e[k] && *p == '+') p++; /* u64::from_str accepte « + » */
        if (p == e[k]) return false;
        uint64_t n = 0;
        for (; p < e[k]; p++) {
            if (*p < '0' || *p > '9' || ckd_mul(&n, n, 10u) || ckd_add(&n, n, (uint64_t)(*p - '0'))) return false;
        }
        x[k] = n;
    }
    if (!(x[0] == from && x[0] <= x[1] && x[1] < x[2] && x[2] == expected)) return false;
    *len = x[1] - x[0] + 1;
    return true;
}

static void mj_get_done(void *ctx, st_http_result *r)
{
    mj_get *g = ctx;
    st_hub_link *l = g->l;
    if (l->stopping) {
        free(g->path);
        free(g);
        return;
    }
    ge_ds msg = {0};
    uint8_t *bytes = nullptr;
    size_t n = 0;
    int status = -1;
    if (r->kind == ST_HTTP_BUILDER || r->kind == ST_HTTP_REQUEST) {
        const char *code = "network";
        if (r->cert) {
            code = "certificate";
            const char *why = r->cert == 1   ? "il n'est pas signé par l'autorité de certification enregistrée pour ce hub"
                              : r->cert == 2 ? "il ne porte pas l'adresse utilisée pour joindre le hub"
                              : r->cert == 3 ? "il est expiré"
                              : r->cert == 4 ? "il n'est pas encore valable (horloge de la station ?)"
                                             : "il est invalide";
            st_ds_printf(&msg,
                         "certificat du hub refusé : %s. Aucune donnée ni jeton n'a été envoyé ; si le hub a changé "
                         "d'autorité, refaire l'appairage",
                         why);
        } else {
            st_http_error_text(&msg, r, false);
        }
        note_exchange(l->client->origin, l->client->token, "GET", g->path, 0, g->started, false, 0, code, msg.s ? msg.s : "", msg.len);
    } else if (r->status != 200 && r->status != 206) {
        note_exchange(l->client->origin, l->client->token, "GET", g->path, 0, g->started, true, (uint16_t)r->status, nullptr, "", 0);
        st_ds_printf(&msg, "réponse %d", r->status);
    } else {
        uint64_t limit = g->expected;
        bool ranged = r->status == 206, ok = true;
        if (ranged && !mj_range_length(r->content_range, g->from, g->expected, &limit)) {
            ge_ds_cat(&msg, "Content-Range incohérent avec le téléchargement");
            ok = false;
        }
        if (ok && (r->too_large || (r->has_content_length && r->content_length > limit) || r->body.len > limit)) {
            ge_ds_cat(&msg, "response_too_large");
            ok = false;
        }
        if (ok && !r->body_ok) {
            ge_ds_cat(&msg, "response_incomplete");
            ok = false;
        }
        if (ok && ranged && r->body.len != limit) {
            ge_ds_cat(&msg, "corps différent de Content-Range");
            ok = false;
        }
        if (ok) {
            ge_ds t = {0};
            st_ds_printf(&t, "(binaire, %zu octets depuis l'octet %llu)", r->body.len, (unsigned long long)g->from);
            note_exchange(l->client->origin, l->client->token, "GET", g->path, 0, g->started, true, (uint16_t)r->status, nullptr,
                          t.s, t.len);
            ge_ds_free(&t);
            n = r->body.len;
            bytes = malloc(n ? n : 1);
            if (bytes) {
                if (n) memcpy(bytes, r->body.s, n);
                status = r->status;
            } else {
                ge_ds_cat(&msg, "mémoire épuisée");
            }
        }
    }
    token_result(l->client, r, status);
    mj_bytes_cb cb = g->cb;
    void *cctx = g->ctx;
    free(g->path);
    free(g);
    cb(cctx, status, bytes, n, msg.s ? msg.s : "");
    ge_ds_free(&msg);
}

void mj_hub_get_bytes(st_hub_link *l, const char *path, uint64_t from, uint64_t expected, mj_bytes_cb cb, void *ctx)
{
    if (expected == 0 || expected > 128ull * 1024 * 1024 || from >= expected) {
        cb(ctx, -1, nullptr, 0, "taille ou position de téléchargement invalide");
        return;
    }
    ge_ds url = {0}, e = {0}, auth = {0}, range = {0};
    if (!st_hub_resource_url(l->client->origin, path, &url, &e)) {
        cb(ctx, -1, nullptr, 0, e.s ? e.s : "");
        ge_ds_free(&e);
        return;
    }
    mj_get *g = calloc(1, sizeof *g);
    st_ds_printf(&auth, "Bearer %s", l->client->token);
    st_kv h[3];
    size_t nh = 0;
    h[nh++] = (st_kv){"authorization", auth.s ? auth.s : ""};
    char annonce[128];
    if (programme_https(url.s, path, annonce))
        h[nh++] = (st_kv){"x-station-update", annonce};
    if (from > 0) {
        st_ds_printf(&range, "bytes=%llu-", (unsigned long long)from);
        h[nh++] = (st_kv){"range", range.s};
    }
    bool ok = g != nullptr;
    if (ok) {
        *g = (mj_get){l, cb, ctx, st_strdup(path), from, expected, mono_ms()};
        st_http_req rq = {.method = "GET", .url = url.s, .h = h, .nh = nh, .accept_any = true, .timeout_s = 600,
                          .tls_ctx = l->client->tls_ctx, .limit = (size_t)expected};
        ok = g->path && st_http_request(l->base, &rq, mj_get_done, g);
        if (!ok) {
            free(g->path);
            free(g);
        }
    }
    if (auth.s) OPENSSL_cleanse(auth.s, auth.len);
    ge_ds_free(&auth);
    ge_ds_free(&range);
    ge_ds_free(&url);
    if (!ok) cb(ctx, -1, nullptr, 0, "mémoire épuisée");
}
