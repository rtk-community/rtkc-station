/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de `update::run` (update.rs, contrat 17) sur la boucle libevent : suites d'un redémarrage
 * (retour arrière à rapporter, confirmation due), puis lecture du plan toutes les 30 s,
 * téléchargement (reprise par `Range`, cinq réponses au plus), vérification, bascule A/B et
 * arrêt avec le code 75. Chaque `await` du Rust devient une étape relancée par un rappel ou un
 * minuteur ; l'ordre des actions et des rapports au hub est le même. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mj_hub.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openssl/crypto.h>

#include "station/st_diffusion.h"
#include "station/st_etats.h"
#include "station/st_horloge.h"
#include "station/st_keyrot.h"
#include "station/st_provenance.h"
#include "station/st_sd.h"
#include "station/st_settings.h"
#include "station/st_shared.h"
#include "station/st_system.h"
#include "station/st_update.h"
#include "../../station/src/st_util.h"

typedef enum {
    P_ROLLBACK_ARCHIVE, /* après le rapport « rolled_back » */
    P_CONFIRM,          /* attente de la chaîne en service (toutes les 5 s) */
    P_PLAN,             /* plan toutes les 30 s */
    P_PLAN_WAIT,        /* `continue` : 30 s avant le plan suivant */
    P_DOWNLOAD,         /* après le rapport « downloading » */
    P_EXIT,             /* après le rapport « applied » : arrêt dans 500 ms */
} phase;

struct st_upd_run {
    st_hub_link *l;
    struct event_base *base;
    char *dir, *config_dir, *key;
    st_diffusion *avant; /* ce que diffusait la base avant la mise à jour à confirmer */
    st_shared *shared;
    bool master;
    int64_t min_uptime_s;
    int64_t started_ms;
    struct event *timer;
    phase ph;
    sj *rollback, *pending;
    int64_t confirm_within;
    bool has_busy;
    int64_t busy;
    /* rapport en cours */
    sj *rep_body;
    char *rep_path, *rep_state;
    int rep_attempt;
    phase after; /* étape suivante après le rapport */
    /* plan en cours */
    sj *plan;
    int64_t id;
    char *version;
    int64_t t0_ms;
    uint8_t *dl;
    size_t dl_n;
    uint64_t expected;
    int tries;
    bool stopped;
};

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void arm(st_upd_run *r, uint64_t ms)
{
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000};
    /* `tokio::time::sleep` part de l'instant présent, pas de l'heure gardée par la boucle */
    event_base_update_cache_time(r->base);
    evtimer_add(r->timer, &tv);
}

/* `serde` d'un `DateTime<Utc>` : `to_rfc3339_opts(AutoSi, true)`. */
static void utc_serde(ge_ds *d, int64_t secs, uint32_t nanos)
{
    time_t t = (time_t)secs;
    struct tm tm;
    gmtime_r(&t, &tm);
    st_ds_printf(d, "%04d-%02d-%02dT%02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
                 tm.tm_sec);
    if (nanos % 1000000000u == 0) {
    } else if (nanos % 1000000u == 0) {
        st_ds_printf(d, ".%03u", nanos / 1000000u);
    } else if (nanos % 1000u == 0) {
        st_ds_printf(d, ".%06u", nanos / 1000u);
    } else {
        st_ds_printf(d, ".%09u", nanos);
    }
    ge_ds_ch(d, 'Z');
}

static sj *utc_json(int64_t secs, uint32_t nanos)
{
    ge_ds d = {0};
    utc_serde(&d, secs, nanos);
    sj *v = sj_str(d.s ? d.s : "");
    ge_ds_free(&d);
    return v;
}

static void status(st_upd_run *r, sj *v) { mj_hub_set_status(r->l, false, v); }

static sj *obj_state(const char *state)
{
    sj *o = sj_obj();
    if (o) (void)sj_set(o, "state", sj_str(state));
    return o;
}

static sj *obj_full(const char *state, int64_t id, const char *version, const char *reason)
{
    sj *o = obj_state(state);
    if (!o) return nullptr;
    (void)sj_set(o, "update_id", sj_i64(id));
    if (version) (void)sj_set(o, "version", sj_str(version));
    if (reason) (void)sj_set(o, "reason", sj_str(reason));
    return o;
}

/* `chain_up(shared, st)`. Propre au C : une chaîne sans récepteur, déjà muette ou coupée ne bloque pas une mise à
 * jour (st_diffusion_sorties ; `avant` nullptr : mise à jour pas encore faite). */
static bool chain_up(st_upd_run *r, const st_diffusion *avant)
{
    size_t np = 0;
    const st_pipeline_status *ps = r->shared ? st_shared_pipelines(r->shared, &np) : nullptr;
    if (!st_diffusion_sorties(avant, r->dir, ps, np)) return false;
    const char *st = mj_hub_state(r->l);
    return st && !strcmp(st, "ok");
}

/* La base diffuse comme avant la mise à jour. Récepteur déjà muet avant : rien à attendre de lui. */
static bool comme_avant(const st_upd_run *r)
{
    size_t np = 0;
    const st_pipeline_status *ps = r->shared ? st_shared_pipelines(r->shared, &np) : nullptr;
    return st_diffusion_comme_avant(r->avant, ps, np, st_mono_ms());
}

static void step(st_upd_run *r);
static void boot(st_upd_run *r);

static void exit_restart(st_upd_run *r)
{
    r->stopped = true;
    st_sd_exit(r->base, r->dir, ST_UPD_EXIT_RESTART, "mise à jour par le hub");
}

/* ---- report() ----------------------------------------------------------------------------- */

static void rep_send(st_upd_run *r);

static void rep_finish(st_upd_run *r)
{
    sj_free(r->rep_body);
    free(r->rep_path);
    free(r->rep_state);
    r->rep_body = nullptr;
    r->rep_path = r->rep_state = nullptr;
    r->ph = r->after;
    step(r);
}

static void rep_done(void *ctx, int status, sj *v, st_call_error *e)
{
    st_upd_run *r = ctx;
    (void)status;
    sj_free(v);
    if (!e) {
        rep_finish(r);
        return;
    }
    ge_ds t = {0};
    st_call_error_text(&t, e);
    st_log("warn", "station_core::update", "mise à jour : rapport « %s » refusé : %s", r->rep_state, t.s ? t.s : "");
    ge_ds_free(&t);
    bool retry = e->retryable;
    st_call_error_free(e);
    free(e);
    if (!retry || ++r->rep_attempt >= 3) {
        rep_finish(r);
        return;
    }
    r->ph = (phase)-1; /* le minuteur relance l'envoi */
    arm(r, 3000u * (uint64_t)r->rep_attempt);
}

static void rep_send(st_upd_run *r) { mj_hub_post_json(r->l, r->rep_path, r->rep_body, rep_done, r); }

/* `report(client, id, state, reason, duration_s, gap_s)`, puis la phase `after`. */
static void report(st_upd_run *r, int64_t id, const char *state, const char *reason, bool has_d, double d, bool has_g,
                   double g, phase after)
{
    sj *b = sj_obj();
    ge_ds at = {0}, path = {0};
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    utc_serde(&at, (int64_t)ts.tv_sec, (uint32_t)(ts.tv_nsec / 1000000) * 1000000u);
    if (b) {
        (void)sj_set(b, "state", sj_str(state));
        (void)sj_set(b, "version", sj_str(ST_UPD_VERSION));
        (void)sj_set(b, "reason", reason ? sj_str(reason) : sj_null());
        (void)sj_set(b, "duration_s", has_d ? sj_f64(d) : sj_null());
        (void)sj_set(b, "stream_gap_s", has_g ? sj_f64(g) : sj_null());
        /* to_rfc3339_opts(Millis, true) : toujours trois décimales */
        if (at.len > 20 && at.s[19] != '.') {
            at.len--;
            ge_ds_cat(&at, ".000Z");
        }
        (void)sj_set(b, "occurred_at_utc", sj_str(at.s ? at.s : ""));
    }
    st_ds_printf(&path, "/api/v1/station/update/%lld/report", (long long)id);
    ge_ds_free(&at);
    r->rep_body = b;
    r->rep_path = st_ds_take(&path);
    r->rep_state = st_strdup(state);
    r->rep_attempt = 0;
    r->after = after;
    rep_send(r);
}

/* ---- download() --------------------------------------------------------------------------- */

static void dl_get(st_upd_run *r);
static void after_download(st_upd_run *r, const char *err);

static void dl_done(void *ctx, int status, uint8_t *b, size_t n, const char *err)
{
    st_upd_run *r = ctx;
    if (status > 0) {
        if (status == 206) {
            if ((uint64_t)n > r->expected - r->dl_n) {
                free(b);
                after_download(r, "réponse au-delà de la taille annoncée");
                return;
            }
            uint8_t *x = realloc(r->dl, r->dl_n + n + 1);
            if (!x) {
                free(b);
                after_download(r, "mémoire épuisée");
                return;
            }
            memcpy(x + r->dl_n, b, n);
            r->dl = x;
            r->dl_n += n;
            free(b);
        } else {
            free(r->dl);
            r->dl = b;
            r->dl_n = n;
        }
        if ((uint64_t)r->dl_n == r->expected) {
            after_download(r, nullptr);
            return;
        }
        if (r->tries >= 5) {
            after_download(r, "téléchargement incomplet après cinq réponses");
            return;
        }
        r->tries++;
        dl_get(r);
        return;
    }
    if (r->tries >= 5) {
        after_download(r, err);
        return;
    }
    r->ph = (phase)-2; /* le minuteur relance la requête */
    arm(r, 5000u * (uint64_t)r->tries);
    r->tries++;
}

static void dl_get(st_upd_run *r)
{
    const char *u = "";
    size_t un = 0;
    const sj *rel = sj_get(r->plan, "release"), *url = rel ? sj_get(rel, "url") : nullptr;
    if (!url || !sj_as_str(url, &u, &un)) u = "", un = 0;
    char *path = st_strndup(u, un);
    mj_hub_get_bytes(r->l, path ? path : "", (uint64_t)r->dl_n, r->expected, dl_done, r);
    free(path);
}

static void download(st_upd_run *r)
{
    const sj *rel = sj_get(r->plan, "release"), *sz = rel ? sj_get(rel, "size") : nullptr;
    uint64_t expected = 0;
    if (!sz || !sj_as_u64(sz, &expected)) expected = 0;
    r->expected = expected;
    free(r->dl);
    r->dl = nullptr;
    r->dl_n = 0;
    r->tries = 1;
    if (expected == 0 || expected > ST_UPD_MAX_BINARY_BYTES) {
        after_download(r, "taille du binaire hors budget (1 à 128 Mio)");
        return;
    }
    const char *u = "";
    size_t un = 0;
    const sj *url = rel ? sj_get(rel, "url") : nullptr;
    if (!url || !sj_as_str(url, &u, &un)) u = "", un = 0;
    /* `client.resource_url(path)?` avant le premier essai */
    char *path = st_strndup(u, un);
    ge_ds full = {0}, e = {0};
    bool ok = st_hub_resource_url(mj_hub_origin(r->l), path ? path : "", &full, &e);
    free(path);
    ge_ds_free(&full);
    if (!ok) {
        after_download(r, e.s ? e.s : "");
        ge_ds_free(&e);
        return;
    }
    dl_get(r);
}

static void fail_report(st_upd_run *r, const char *prefix, const char *e)
{
    status(r, obj_full("failed", r->id, r->version, e));
    ge_ds t = {0};
    st_ds_printf(&t, "%s: %s", prefix, e);
    report(r, r->id, "failed", t.s, false, 0, false, 0, P_PLAN_WAIT);
    ge_ds_free(&t);
}

/* Propre au C : écriture du firmware d'un récepteur en cours depuis la page. Le plan attend et est
 * relu ensuite (le Rust relancerait la Station au milieu de l'écriture). */
static bool wait_firmware(st_upd_run *r, int64_t id, const char *version)
{
    if (!st_firmware_writing()) return false;
    status(r, obj_full("waiting", id, version, "écriture du firmware d'un récepteur en cours"));
    r->has_busy = false;
    r->ph = P_PLAN;
    arm(r, 30000);
    return true;
}

static void after_download(st_upd_run *r, const char *err)
{
    if (err) {
        st_log("error", "station_core::update", "mise à jour %s : téléchargement : %s", r->version, err);
        fail_report(r, "download", err);
        return;
    }
    const sj *rel = sj_get(r->plan, "release");
    const sj *m = rel ? sj_get(rel, "manifest") : nullptr;
    ge_ds e = {0};
    if (!st_upd_check_binary(r->dl, r->dl_n, m, &e)) {
        st_log("error", "station_core::update", "mise à jour %s : %s", r->version, e.s);
        fail_report(r, "checksum", e.s);
        ge_ds_free(&e);
        return;
    }
    if (wait_firmware(r, r->id, r->version)) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    sj *pending = sj_obj();
    const sj *sha = rel ? sj_get(rel, "sha256") : nullptr, *cw = sj_get(r->plan, "confirm_within_s");
    uint64_t c = 300;
    if (!cw || !sj_as_u64(cw, &c)) c = 300;
    if (pending) {
        (void)sj_set(pending, "update_id", sj_i64(r->id));
        (void)sj_set(pending, "version", sj_str(r->version));
        (void)sj_set(pending, "sha256", sha ? sj_clone(sha) : sj_null());
        (void)sj_set(pending, "applied_at_utc", utc_json((int64_t)ts.tv_sec, (uint32_t)ts.tv_nsec));
        (void)sj_set(pending, "attempts", sj_u64(0));
        (void)sj_set(pending, "confirm_within_s", sj_u64(c));
    }
    if (!st_write_permit_acquire()) {
        sj_free(pending);
        sj *o = obj_state("deferred");
        if (o) {
            (void)sj_set(o, "update_id", sj_i64(r->id));
            (void)sj_set(o, "reason", sj_str("configuration ou autre mise à jour en cours ; reprise au redémarrage"));
        }
        status(r, o);
        r->stopped = true;
        return;
    }
    bool ok = st_upd_apply(r->dir, r->version, strlen(r->version), r->dl, r->dl_n, pending, nullptr, nullptr, &e);
    sj_free(pending);
    if (!ok) {
        st_write_permit_release();
        st_log("error", "station_core::update", "mise à jour %s : bascule : %s", r->version, e.s ? e.s : "");
        fail_report(r, "apply", e.s ? e.s : "");
        ge_ds_free(&e);
        return;
    }
    double dl = (double)(now_ms() - r->t0_ms) / 1000.0;
    status(r, obj_full("applied", r->id, r->version, nullptr));
    report(r, r->id, "applied", nullptr, true, dl, false, 0, P_EXIT);
}

/* ---- boucle ------------------------------------------------------------------------------- */

static bool str_is(const sj *v, const char *s)
{
    const char *p;
    size_t n;
    return v && sj_as_str(v, &p, &n) && n == strlen(s) && memcmp(p, s, n) == 0;
}

static bool parse_utc(const sj *v, st_utc *out)
{
    const char *p;
    size_t n;
    return v && sj_as_str(v, &p, &n) && st_chrono_parse_utc(p, n, out) == nullptr;
}

static int utc_cmp(st_utc a, int64_t ns_now_s, uint32_t ns_now)
{
    if (a.secs != ns_now_s) return a.secs < ns_now_s ? -1 : 1;
    return a.nanos < ns_now ? -1 : a.nanos > ns_now;
}

/* `key.trim().is_empty()` (espaces ASCII et U+00A0, U+2000…U+200A, U+3000 et les autres
 * blancs Unicode courants). */
static st_upd_consent_fn consent_fn;
static void *consent_arg;

void st_upd_set_consent(st_upd_consent_fn fn, void *arg)
{
    consent_fn = fn;
    consent_arg = arg;
}

static bool blank(const char *k)
{
    for (const unsigned char *p = (const unsigned char *)k; *p;) {
        if (*p == ' ' || (*p >= 9 && *p <= 13)) {
            p++;
        } else if (p[0] == 0xc2 && (p[1] == 0x85 || p[1] == 0xa0)) {
            p += 2;
        } else if (p[0] == 0xe2 && p[1] == 0x80 && ((p[2] >= 0x80 && p[2] <= 0x8a) || p[2] == 0xa8 || p[2] == 0xa9 || p[2] == 0xaf)) {
            p += 3;
        } else if ((p[0] == 0xe2 && p[1] == 0x81 && p[2] == 0x9f) || (p[0] == 0xe3 && p[1] == 0x80 && p[2] == 0x80) ||
                   (p[0] == 0xe1 && p[1] == 0x9a && p[2] == 0x80)) {
            p += 3;
        } else {
            return false;
        }
    }
    return true;
}

static void plan_tick(st_upd_run *r)
{
    const char *motif = st_upd_suspension();
    if (motif || !r->key || blank(r->key)) {
        sj *o = obj_state("disabled");
        if (o)
            (void)sj_set(o, "reason",
                         sj_str(motif ? motif : "clé publique de mise à jour à épingler dans [hub] update_signing_key"));
        status(r, o);
        arm(r, 30000);
        return;
    }
    const sj *rb = mj_hub_resource(r->l, "update");
    sj *body = rb ? sj_clone(rb) : sj_null();
    int64_t id;
    if (!sj_as_i64(sj_get(body, "update_id"), &id)) {
        /* `st.update["state"]` : statut courant */
        sj *cur = st_hub_link_status(r->l);
        const sj *u = cur ? sj_get(cur, "update") : nullptr, *s = u ? sj_get(u, "state") : nullptr;
        bool keep = str_is(s, "confirmed") || str_is(s, "failed") || str_is(s, "rolled_back") || str_is(s, "skipped");
        sj_free(cur);
        if (!r->has_busy && !keep) {
            const sj *un = sj_get(body, "unavailable");
            const char *code;
            size_t cn;
            if (un && sj_as_str(un, &code, &cn)) {
                sj *o = obj_state("unavailable");
                const sj *msg = sj_get(body, "message");
                if (o) {
                    (void)sj_set(o, "reason", sj_strn(code, cn));
                    (void)sj_set(o, "message", msg ? sj_clone(msg) : sj_null());
                }
                status(r, o);
            } else {
                status(r, obj_state("idle"));
            }
        }
        sj_free(body);
        arm(r, 30000);
        return;
    }
    if (r->has_busy && r->busy == id) {
        sj_free(body);
        arm(r, 30000);
        return;
    }
    const sj *rel = sj_get(body, "release");
    const char *vp;
    size_t vn;
    char *version = rel && sj_as_str(sj_get(rel, "version"), &vp, &vn) ? st_strndup(vp, vn) : st_strdup("?");
    st_utc nb, na;
    bool hb = parse_utc(sj_get(body, "not_before_utc"), &nb), ha = parse_utc(sj_get(body, "not_after_utc"), &na);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (!hb || !ha) {
        free(version);
        sj_free(body);
        arm(r, 30000);
        return;
    }
    if (utc_cmp(nb, ts.tv_sec, (uint32_t)ts.tv_nsec) > 0 || utc_cmp(na, ts.tv_sec, (uint32_t)ts.tv_nsec) < 0) {
        bool before = utc_cmp(nb, ts.tv_sec, (uint32_t)ts.tv_nsec) > 0;
        sj *o = obj_full(before ? "planned" : "window_passed", id, version, nullptr);
        if (o && before) (void)sj_set(o, "not_before_utc", utc_json(nb.secs, nb.nanos));
        status(r, o);
        free(version);
        sj_free(body);
        arm(r, 30000);
        return;
    }
    char arch[32];
    const char *ed = st_upd_identity(r->master, arch);
    {
        /* Programme unique : une ancienne Master accepte aussi l'édition « station » (signature,
         * architecture, taille, empreinte et version contrôlées comme avant). */
        const char *me;
        size_t mn;
        const sj *rel = sj_get(body, "release");
        const sj *man = rel ? sj_get(rel, "manifest") : nullptr;
        const sj *f = man ? sj_get(man, "edition") : nullptr;
        if (f && sj_as_str(f, &me, &mn)) {
            const char *use = st_prov_update_edition(r->master, me, mn);
            if (use) ed = use;
        }
    }
    ge_ds e = {0};
    free(r->version);
    r->version = version;
    r->id = id;
    sj_free(r->plan);
    r->plan = body;
    if (!st_upd_check_delivery(body, r->key, ed, arch, ST_UPD_VERSION, &e)) {
        const char *state = strstr(e.s, "signature") ? "failed" : "skipped";
        st_log("warn", "station_core::update", "mise à jour %s : %s", version, e.s);
        status(r, obj_full(state, id, version, e.s));
        r->has_busy = true;
        r->busy = id;
        report(r, id, state, e.s, false, 0, false, 0, P_PLAN_WAIT);
        ge_ds_free(&e);
        return;
    }
    if (consent_fn) {
        /* Propre au C : accord de la Station (préférences et bouton « Installer » de la page). */
        ge_ds why = {0};
        if (!consent_fn(consent_arg, id, version, ST_UPD_VERSION, &why)) {
            status(r, obj_full("waiting", id, version, why.s ? why.s : "en attente de votre accord"));
            ge_ds_free(&why);
            arm(r, 30000);
            return;
        }
        ge_ds_free(&why);
    }
    int64_t uptime = (now_ms() - r->started_ms) / 1000;
    if (uptime < r->min_uptime_s || !chain_up(r, nullptr)) {
        ge_ds why = {0};
        st_ds_printf(&why, "chaîne pas encore stable (%lld s)", (long long)uptime);
        status(r, obj_full("waiting", id, version, why.s));
        ge_ds_free(&why);
        arm(r, 30000);
        return;
    }
    if (wait_firmware(r, id, version)) return;
    r->has_busy = true;
    r->busy = id;
    status(r, obj_full("downloading", id, version, nullptr));
    report(r, id, "downloading", nullptr, false, 0, false, 0, P_DOWNLOAD);
}

static void confirm_tick(st_upd_run *r)
{
    const sj *p = r->pending;
    int64_t id = 0;
    if (!sj_as_i64(sj_get(p, "update_id"), &id)) id = 0;
    int64_t now = now_ms();
    int64_t elapsed = (now - r->started_ms) / 1000;
    if (chain_up(r, r->avant) && comme_avant(r)) {
        st_utc a;
        bool has_a = parse_utc(sj_get(p, "applied_at_utc"), &a);
        double duration = 0;
        if (has_a) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            /* `(Utc::now() - a).num_milliseconds()` */
            int64_t ns = ((int64_t)ts.tv_sec - a.secs) * 1000000000 + ((int64_t)ts.tv_nsec - (int64_t)a.nanos);
            duration = (double)(ns / 1000000) / 1000.0;
        }
        double gap = 0;
        const sj *g = sj_get(p, "stream_gap_s");
        bool has_g = g && sj_as_f64(g, &gap);
        if (!has_g && has_a) {
            gap = duration;
            has_g = true;
        }
        ge_ds e = {0};
        if (!st_upd_archive(r->dir, "pending", p, &e)) {
            ge_ds t = {0};
            st_ds_printf(&t, "archivage : %s", e.s ? e.s : "");
            sj *o = obj_state("failed");
            if (o) (void)sj_set(o, "reason", sj_str(t.s));
            status(r, o);
            ge_ds_free(&t);
            ge_ds_free(&e);
            r->stopped = true;
            return;
        }
        const char *vp = "?";
        size_t vn = 1;
        if (!sj_as_str(sj_get(p, "version"), &vp, &vn)) vp = "?", vn = 1;
        char *version = st_strndup(vp, vn);
        st_log("info", "station_core::update", "mise à jour %s confirmée", version);
        status(r, obj_full("confirmed", id, version, nullptr));
        free(version);
        if (id > 0) {
            report(r, id, "confirmed", nullptr, has_a, duration, has_g, gap, P_PLAN_WAIT);
            return;
        }
        r->ph = P_PLAN;
        arm(r, 30000);
        return;
    }
    if (elapsed > r->confirm_within) {
        const char *vp = "?";
        size_t vn = 1;
        if (!sj_as_str(sj_get(p, "version"), &vp, &vn)) vp = "?", vn = 1;
        st_log("error", "station_core::update",
               "mise à jour %.*s : pas de confirmation possible en %lld s ; arrêt pour retour arrière", (int)vn, vp,
               (long long)r->confirm_within);
        exit_restart(r);
        return;
    }
    arm(r, 5000);
}

static void start_confirm(st_upd_run *r)
{
    const sj *p = r->pending;
    if (!p || str_is(sj_get(p, "origin"), "manual")) {
        r->ph = P_PLAN;
        arm(r, 30000);
        return;
    }
    int64_t id = 0, w = 300;
    if (!sj_as_i64(sj_get(p, "update_id"), &id)) id = 0;
    if (!sj_as_i64(sj_get(p, "confirm_within_s"), &w)) w = 300;
    r->confirm_within = w < 60 ? 60 : w > 600 ? 600 : w;
    st_utc a;
    size_t np = 0;
    const st_pipeline_status *ps = r->shared ? st_shared_pipelines(r->shared, &np) : nullptr;
    st_diffusion_free(r->avant);
    r->avant = st_diffusion_new(r->dir, r->config_dir, ps, np,
                                parse_utc(sj_get(p, "applied_at_utc"), &a) ? a.secs * 1000 + a.nanos / 1000000 : st_now_ms());
    const char *vp = "?";
    size_t vn = 1;
    if (!sj_as_str(sj_get(p, "version"), &vp, &vn)) vp = "?", vn = 1;
    char *version = st_strndup(vp, vn);
    status(r, obj_full("confirming", id, version, nullptr));
    st_log("info", "station_core::update", "mise à jour %s : confirmation attendue sous %lld s", version,
           (long long)r->confirm_within);
    free(version);
    r->ph = P_CONFIRM;
    arm(r, 5000);
}

/* Étape suivante (appelée par un rappel ou un minuteur). */
static void step(st_upd_run *r)
{
    if (r->stopped || mj_hub_stopping(r->l)) return;
    switch ((int)r->ph) {
    case -1:
        r->ph = r->after;
        rep_send(r);
        return;
    case -2:
        r->ph = P_DOWNLOAD;
        dl_get(r);
        return;
    case P_ROLLBACK_ARCHIVE: {
        ge_ds e = {0};
        bool ok = st_upd_archive(r->dir, "rollback", r->rollback, &e);
        if (!ok) {
            ge_ds t = {0};
            st_ds_printf(&t, "archivage : %s", e.s ? e.s : "");
            sj *o = obj_state("failed");
            if (o) (void)sj_set(o, "reason", sj_str(t.s));
            status(r, o);
            ge_ds_free(&t);
            ge_ds_free(&e);
            r->stopped = true;
            return;
        }
        start_confirm(r);
        return;
    }
    case P_CONFIRM:
        confirm_tick(r);
        return;
    case P_PLAN:
        plan_tick(r);
        return;
    case P_PLAN_WAIT:
        r->ph = P_PLAN;
        arm(r, 30000);
        return;
    case -4:
        boot(r);
        return;
    case P_DOWNLOAD:
        r->t0_ms = now_ms();
        download(r);
        return;
    case P_EXIT:
        st_log("warn", "station_core::update",
               "mise à jour %s installée ; arrêt pour relance par le lanceur (code %d)", r->version,
               ST_UPD_EXIT_RESTART);
        r->ph = (phase)-3;
        arm(r, 500);
        return;
    case -3:
        exit_restart(r);
        return;
    default:
        return;
    }
}

static void timer_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_upd_run *r = arg;
    /* report() et download() relancent leur envoi ; les phases se continuent */
    step(r);
}

static void boot(st_upd_run *r)
{
    st_upd_start_state(r->dir, nullptr, &r->pending, &r->rollback);
    if (r->rollback) {
        int64_t id = 0;
        if (!sj_as_i64(sj_get(r->rollback, "update_id"), &id)) id = 0;
        const char *rp = "retour arrière par le lanceur";
        size_t rn = strlen(rp);
        if (!sj_as_str(sj_get(r->rollback, "reason"), &rp, &rn)) rp = "retour arrière par le lanceur", rn = strlen(rp);
        char *reason = st_strndup(rp, rn);
        st_log("warn", "station_core::update", "mise à jour : retour arrière (%s)", reason);
        sj *o = obj_full("rolled_back", id, nullptr, reason);
        status(r, o);
        if (id > 0) report(r, id, "rolled_back", reason, false, 0, false, 0, P_ROLLBACK_ARCHIVE);
        else {
            r->ph = P_ROLLBACK_ARCHIVE;
            step(r);
        }
        free(reason);
        return;
    }
    start_confirm(r);
}

st_upd_run *st_upd_run_start(st_hub_link *l, struct event_base *base, const char *upd_dir, const char *config_dir,
                             st_shared *shared, bool master, uint64_t min_uptime_s, const char *pinned_key)
{
    st_upd_run *r = calloc(1, sizeof *r);
    if (!r) return nullptr;
    r->l = l;
    r->base = base;
    r->dir = st_strdup(upd_dir);
    r->config_dir = st_strdup(config_dir);
    r->key = pinned_key ? st_strdup(pinned_key) : nullptr;
    r->shared = shared;
    r->master = master;
    r->min_uptime_s = min_uptime_s > INT64_MAX ? INT64_MAX : (int64_t)min_uptime_s;
    r->started_ms = now_ms();
    r->timer = evtimer_new(base, timer_cb, r);
    if (!r->dir || !r->config_dir || !r->timer || (pinned_key && !r->key)) {
        st_upd_run_free(r);
        return nullptr;
    }
    /* `tokio::spawn` : départ au prochain tour de la boucle */
    struct timeval z = {0, 0};
    r->ph = (phase)-4;
    evtimer_add(r->timer, &z);
    return r;
}

void st_upd_run_free(st_upd_run *r)
{
    if (!r) return;
    if (r->timer) event_free(r->timer);
    free(r->dir);
    free(r->config_dir);
    st_diffusion_free(r->avant);
    if (r->key) {
        OPENSSL_cleanse(r->key, strlen(r->key));
        free(r->key);
    }
    sj_free(r->rollback);
    sj_free(r->pending);
    sj_free(r->rep_body);
    free(r->rep_path);
    free(r->rep_state);
    sj_free(r->plan);
    free(r->version);
    free(r->dl);
    free(r);
}
