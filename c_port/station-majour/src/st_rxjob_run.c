/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de `receiver_job::run` (receiver_job.rs, contrat 18) sur la boucle libevent : inventaire
 * des résultats en attente et leur rapport au hub (archivage une fois acceptés), puis toutes les
 * 10 s l'ordre gardé par la liaison (`receiver_update`) : fenêtre, contrôle de la signature,
 * téléchargement (reprise par `Range`, cinq réponses au plus), tâche écrite, puis arrêt avec le
 * code 77. Chaque `await` du Rust devient une étape relancée par un rappel ou un minuteur ; l'ordre
 * des actions et des rapports au hub est le même. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mj_hub.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <openssl/crypto.h>

#include "station/st_keyrot.h"
#include "station/st_rxjob.h"
#include "station/st_sd.h"
#include "station/st_settings.h"
#include "station/st_system.h"
#include "station/st_update.h"
#include "../../station/src/st_util.h"

#define LOGT "station_core::receiver_job"

typedef enum {
    P_PEND_NEXT,   /* résultat suivant de l'inventaire */
    P_PEND_REPORT, /* rapport du résultat en cours (après l'attente de reprise) */
    P_PEND_DONE,   /* après le rapport d'un résultat */
    P_TICK,        /* ordre, toutes les 10 s */
    P_LOOP,        /* `continue` après un rapport : 10 s avant l'ordre suivant */
    P_DOWNLOAD,    /* après le rapport « downloading » */
    P_EXIT_WAIT,   /* après le rapport « running » : 500 ms */
    P_EXIT,
    P_REP_SEND,  /* nouvel essai d'un rapport */
    P_REP_RETRY, /* rapport : trois essais échoués, attente finie */
    P_DL_GET,    /* nouvelle requête de téléchargement */
    P_BOOT,
} phase;

typedef enum { O_ACCEPTED, O_RETRY, O_REFUSED } outcome;

struct st_rxj_run {
    st_hub_link *l;
    struct event_base *base;
    char *pipeline, *hub_url, *target, *key;
    uint32_t baud;
    char *logical;
    st_rxj_results dir;
    struct event *timer;
    phase ph;
    bool stopped;
    /* inventaire */
    st_rxj_pitem *pend;
    size_t npend, ipend;
    uint64_t delay;
    /* rapport en cours */
    char *rep_path;
    sj *rep_body;
    int rep_attempt;
    outcome rep_out;
    phase after;
    /* ordre en cours */
    bool has_busy;
    int64_t busy, id;
    sj *body;
    st_rxj_order ord;
    st_utc nb, na;
    uint8_t *dl;
    size_t dl_n;
    int tries;
};

static void arm(st_rxj_run *r, uint64_t ms)
{
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000};
    event_base_update_cache_time(r->base);
    evtimer_add(r->timer, &tv);
}

static void step(st_rxj_run *r);

/* `set_status(st, v)` (receiver_update). */
static void status(st_rxj_run *r, sj *v) { mj_hub_set_status(r->l, true, v); }

static sj *obj(const char *state)
{
    sj *o = sj_obj();
    if (o) (void)sj_set(o, "state", sj_str(state));
    return o;
}

static void put(sj *o, const char *k, sj *v)
{
    if (o) (void)sj_set(o, k, v);
    else sj_free(v);
}

static sj *utc_json(st_utc t)
{
    ge_ds d = {0};
    st_rxj_utc_serde(&d, t);
    sj *v = sj_strn(d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    return v;
}

static sj *s_json(const st_rxj_s *s) { return s->p ? sj_strn(s->p, s->n) : sj_null(); }

/* {"state", "receiver_update_id", "reason", "target"} */
static void refused(st_rxj_run *r, int64_t id, const char *reason)
{
    sj *o = obj("refused");
    put(o, "receiver_update_id", sj_i64(id));
    put(o, "reason", sj_str(reason));
    put(o, "target", sj_str(r->target));
    status(r, o);
}

/* ---- report() ----------------------------------------------------------------------------- */

static void rep_finish(st_rxj_run *r, outcome o)
{
    free(r->rep_path);
    sj_free(r->rep_body);
    r->rep_path = nullptr;
    r->rep_body = nullptr;
    r->rep_out = o;
    r->ph = r->after;
    step(r);
}

static void rep_done(void *ctx, int st, sj *v, st_call_error *e)
{
    st_rxj_run *r = ctx;
    (void)st;
    sj_free(v);
    if (r->stopped || mj_hub_stopping(r->l)) {
        if (e) {
            st_call_error_free(e);
            free(e);
        }
        return;
    }
    if (!e) {
        rep_finish(r, O_ACCEPTED);
        return;
    }
    /* Ordre inconnu ou déjà clos côté hub : rien de plus à dire. */
    if (e->has_http && (e->http == 404 || e->http == 409)) {
        st_call_error_free(e);
        free(e);
        rep_finish(r, O_ACCEPTED);
        return;
    }
    ge_ds t = {0};
    st_call_error_text(&t, e);
    st_log("warn", LOGT, "récepteur : rapport refusé : %s", t.s ? t.s : "");
    ge_ds_free(&t);
    bool retry = e->retryable;
    st_call_error_free(e);
    free(e);
    if (!retry) {
        rep_finish(r, O_REFUSED);
        return;
    }
    r->rep_attempt++;
    r->ph = r->rep_attempt >= 3 ? P_REP_RETRY : P_REP_SEND;
    arm(r, 3000u * (uint64_t)r->rep_attempt);
}

static void rep_send(st_rxj_run *r) { mj_hub_post_json(r->l, r->rep_path, r->rep_body, rep_done, r); }

/* `report(client, id, body)` (body pris), puis la phase `after` avec `rep_out`. */
static void report(st_rxj_run *r, int64_t id, sj *body, phase after)
{
    ge_ds p = {0};
    st_ds_printf(&p, "/api/v1/station/receiver-update/%lld/report", (long long)id);
    free(r->rep_path);
    sj_free(r->rep_body);
    r->rep_path = st_ds_take(&p);
    r->rep_body = body ? body : sj_null();
    r->rep_attempt = 0;
    r->after = after;
    rep_send(r);
}

static void report_refused(st_rxj_run *r, int64_t id, const char *reason)
{
    sj *b = obj("refused");
    put(b, "reason", sj_str(reason));
    report(r, id, b, P_LOOP);
}

/* ---- inventaire --------------------------------------------------------------------------- */

static sj *pending_body(const st_rxj_result *x)
{
    sj *b = sj_obj();
    put(b, "state", s_json(&x->state));
    put(b, "reason", s_json(&x->reason));
    put(b, "before_version", s_json(&x->before));
    put(b, "after_version", s_json(&x->after));
    return b;
}

static void pend_next(st_rxj_run *r)
{
    if (r->ipend >= r->npend) {
        st_rxj_pending_free(r->pend, r->npend);
        r->pend = nullptr;
        r->npend = r->ipend = 0;
        r->ph = P_TICK;
        arm(r, 10000);
        return;
    }
    const st_rxj_result *x = &r->pend[r->ipend].r;
    sj *o = obj("");
    put(o, "state", s_json(&x->state));
    put(o, "receiver_update_id", sj_i64(x->receiver_update_id));
    put(o, "before_version", s_json(&x->before));
    put(o, "after_version", s_json(&x->after));
    put(o, "reason", s_json(&x->reason));
    put(o, "at_utc", utc_json(x->at));
    put(o, "target", sj_str(r->target));
    status(r, o);
    /* Le hub peut être injoignable au démarrage : on réessaie jusqu'à ce qu'il réponde. */
    r->delay = 5;
    report(r, x->receiver_update_id, pending_body(x), P_PEND_DONE);
}

static void pend_done(st_rxj_run *r)
{
    st_rxj_pitem *it = &r->pend[r->ipend];
    if (r->rep_out == O_RETRY) {
        r->ph = P_PEND_REPORT;
        arm(r, r->delay * 1000);
        r->delay = r->delay * 2 > 300 ? 300 : r->delay * 2;
        return;
    }
    if (r->rep_out == O_REFUSED) {
        sj *o = obj("report_refused");
        put(o, "receiver_update_id", sj_i64(it->r.receiver_update_id));
        put(o, "reason", sj_str("rapport refusé définitivement ; preuve locale conservée"));
        put(o, "target", sj_str(r->target));
        status(r, o);
    } else {
        ge_ds e = {0};
        if (!st_rxj_archive(&r->dir, &it->snap, &e))
            st_log("error", LOGT, "récepteur : résultat conservé, archivage refusé (%s)", e.s ? e.s : "");
        ge_ds_free(&e);
    }
    r->ipend++;
    pend_next(r);
}

static void boot(st_rxj_run *r)
{
    ge_ds e = {0};
    if (!st_rxj_results_create(r->logical, &r->dir, &e)) {
        ge_ds t = {0};
        st_ds_printf(&t, "stockage des tâches : %s", e.s ? e.s : "");
        sj *o = obj("refused");
        put(o, "reason", sj_str(t.s));
        put(o, "target", sj_str(r->target));
        status(r, o);
        ge_ds_free(&t);
        ge_ds_free(&e);
        r->stopped = true;
        return;
    }
    sj *o = obj("idle");
    put(o, "target", sj_str(r->target));
    status(r, o);
    /* 1. Inventaire complet et borné avant tout envoi. */
    if (!st_rxj_pending(&r->dir, r->pipeline, 4096, 128, &r->pend, &r->npend, &e)) {
        st_log("error", LOGT, "récepteur : inventaire des résultats refusé (Ok(Err(%s)))", e.s ? e.s : "");
        ge_ds_free(&e);
        o = obj("refused");
        put(o, "reason", sj_str("inventaire des résultats incomplet ou illisible : revue locale requise"));
        put(o, "target", sj_str(r->target));
        status(r, o);
        r->stopped = true;
        return;
    }
    r->ipend = 0;
    pend_next(r);
}

/* ---- download() --------------------------------------------------------------------------- */

static void after_download(st_rxj_run *r, const char *err);
static void dl_get(st_rxj_run *r);

static const char *url_of(const st_rxj_run *r, size_t *n)
{
    const sj *f = r->body && r->body->kind == SJ_OBJ ? sj_get(r->body, "firmware") : nullptr;
    const sj *u = f && f->kind == SJ_OBJ ? sj_get(f, "url") : nullptr;
    const char *p;
    if (u && sj_as_str(u, &p, n)) return p;
    *n = 0;
    return "";
}

static void dl_done(void *ctx, int st, uint8_t *b, size_t n, const char *err)
{
    st_rxj_run *r = ctx;
    if (r->stopped || mj_hub_stopping(r->l)) {
        free(b);
        return;
    }
    uint64_t expected = r->ord.size;
    if (st > 0) {
        if (st == 206) {
            if ((uint64_t)n > expected - r->dl_n) {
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
            if (n) memcpy(x + r->dl_n, b, n);
            r->dl = x;
            r->dl_n += n;
            free(b);
        } else {
            free(r->dl);
            r->dl = b;
            r->dl_n = n;
        }
        if ((uint64_t)r->dl_n == expected) {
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
    r->ph = P_DL_GET;
    arm(r, 5000u * (uint64_t)r->tries);
    r->tries++;
}

static void dl_get(st_rxj_run *r)
{
    size_t un;
    const char *u = url_of(r, &un);
    char *path = st_strndup(u, un);
    mj_hub_get_bytes(r->l, path ? path : "", (uint64_t)r->dl_n, r->ord.size, dl_done, r);
    free(path);
}

static void download(st_rxj_run *r)
{
    free(r->dl);
    r->dl = nullptr;
    r->dl_n = 0;
    r->tries = 1;
    uint64_t expected = r->ord.size;
    if (expected == 0 || expected > ST_UPD_MAX_BINARY_BYTES) {
        after_download(r, "taille du binaire hors budget (1 à 128 Mio)");
        return;
    }
    size_t un;
    const char *u = url_of(r, &un);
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

static bool s_copy(st_rxj_s *d, const st_rxj_s *s)
{
    d->p = malloc(s->n + 1);
    if (!d->p) return false;
    memcpy(d->p, s->p, s->n + 1);
    d->n = s->n;
    return true;
}

static bool s_from(st_rxj_s *d, const char *p)
{
    st_rxj_s t = {(char *)p, strlen(p)};
    return s_copy(d, &t);
}

/* Propre au C : écriture du firmware d'un récepteur en cours depuis la page (elle peut viser un autre
 * récepteur). L'ordre du hub attend et est relu ensuite : il demande un redémarrage. */
static bool wait_firmware(st_rxj_run *r, int64_t id)
{
    if (!st_firmware_writing()) return false;
    sj *o = obj("waiting");
    put(o, "receiver_update_id", sj_i64(id));
    put(o, "reason", sj_str("écriture du firmware d'un récepteur en cours"));
    put(o, "target", sj_str(r->target));
    status(r, o);
    r->has_busy = false;
    r->ph = P_TICK;
    arm(r, 10000);
    return true;
}

static void after_download(st_rxj_run *r, const char *err)
{
    int64_t id = r->id;
    if (err) {
        ge_ds t = {0};
        st_ds_printf(&t, "téléchargement : %s", err);
        refused(r, id, t.s);
        report_refused(r, id, t.s);
        ge_ds_free(&t);
        return;
    }
    char sha[65];
    st_upd_sha256_hex(r->dl, r->dl_n, sha);
    if ((uint64_t)r->dl_n != r->ord.size || r->ord.sha.n != 64 || memcmp(r->ord.sha.p, sha, 64)) {
        const char *reason = "fichier reçu différent du manifeste (taille ou SHA-256)";
        refused(r, id, reason);
        report_refused(r, id, reason);
        return;
    }
    if (wait_firmware(r, id)) return; /* commencée pendant le téléchargement */
    /* Job */
    st_rxj_job j = {0};
    ge_ds file = {0};
    ge_ds_cat(&file, r->logical);
    if (file.len && file.s[file.len - 1] != '/') ge_ds_ch(&file, '/');
    st_ds_printf(&file, "%lld-", (long long)id);
    ge_ds_catn(&file, r->ord.name.p, r->ord.name.n);
    const sj *fw = sj_get(r->body, "firmware");
    const sj *m = fw && fw->kind == SJ_OBJ ? sj_get(fw, "manifest") : nullptr;
    const sj *sg = fw && fw->kind == SJ_OBJ ? sj_get(fw, "signature") : nullptr;
    const char *sp = "";
    size_t sn = 0;
    if (!sg || !sj_as_str(sg, &sp, &sn)) sp = "", sn = 0;
    st_rxj_s sig = {(char *)sp, sn};
    j.receiver_update_id = id;
    j.size = r->ord.size;
    j.baud = r->baud;
    j.not_after = r->na;
    j.created_at = st_rxj_now();
    j.has_proof = true;
    j.proof.not_before = r->nb;
    j.proof.manifest = m ? sj_clone(m) : sj_null();
    st_rxj_s fs = {file.s ? file.s : (char *)"", file.len};
    bool ok = s_from(&j.pipeline, r->pipeline) && s_copy(&j.brand, &r->ord.brand) && s_copy(&j.product, &r->ord.product) &&
              s_copy(&j.version, &r->ord.version) && s_copy(&j.file, &fs) && s_copy(&j.file_name, &r->ord.name) &&
              s_copy(&j.sha256, &r->ord.sha) && s_from(&j.target, r->target) && s_from(&j.proof.hub_url, r->hub_url) &&
              s_copy(&j.proof.signature, &sig) && j.proof.manifest;
    ge_ds_free(&file);
    if (!ok) {
        st_rxj_job_free(&j);
        refused(r, id, "écriture de la tâche : mémoire épuisée");
        report_refused(r, id, "écriture de la tâche : mémoire épuisée");
        return;
    }
    if (!st_write_permit_acquire()) {
        sj *o = obj("deferred");
        put(o, "receiver_update_id", sj_i64(id));
        put(o, "reason", sj_str("configuration ou autre mise à jour en cours ; reprise au redémarrage"));
        status(r, o);
        st_rxj_job_free(&j);
        r->stopped = true;
        return;
    }
    ge_ds e = {0}, top = {0};
    bool q = st_rxj_queue_job(r->logical, &j, r->dl, r->dl_n, &e, &top);
    st_rxj_job_free(&j);
    free(r->dl);
    r->dl = nullptr;
    r->dl_n = 0;
    if (!q) {
        st_write_permit_release();
        ge_ds t = {0};
        st_ds_printf(&t, "écriture de la tâche : %s", top.s ? top.s : "");
        refused(r, id, t.s);
        report_refused(r, id, t.s);
        ge_ds_free(&t);
        ge_ds_free(&e);
        ge_ds_free(&top);
        return;
    }
    ge_ds_free(&e);
    ge_ds_free(&top);
    /* permit.commit() : la porte reste fermée jusqu'à la fin du programme */
    sj *o = obj("running");
    put(o, "receiver_update_id", sj_i64(id));
    put(o, "product", s_json(&r->ord.product));
    put(o, "version", s_json(&r->ord.version));
    put(o, "target", sj_str(r->target));
    status(r, o);
    sj *b = obj("running");
    report(r, id, b, P_EXIT_WAIT);
}

/* ---- boucle des ordres -------------------------------------------------------------------- */

static bool str_is(const sj *v, const char *s)
{
    const char *p;
    size_t n;
    return v && sj_as_str(v, &p, &n) && n == strlen(s) && !memcmp(p, s, n);
}

static bool parse_utc(const sj *v, st_utc *out)
{
    const char *p;
    size_t n;
    return v && sj_as_str(v, &p, &n) && st_chrono_parse_utc(p, n, out) == nullptr;
}

static int utc_cmp(st_utc a, st_utc b)
{
    if (a.secs != b.secs) return a.secs < b.secs ? -1 : 1;
    return a.nanos < b.nanos ? -1 : a.nanos > b.nanos;
}

/* `body["firmware"][k].as_str().unwrap_or("?")`. */
static sj *fw_str(const sj *body, const char *k)
{
    const sj *f = body->kind == SJ_OBJ ? sj_get(body, "firmware") : nullptr;
    const sj *v = f && f->kind == SJ_OBJ ? sj_get(f, k) : nullptr;
    const char *p;
    size_t n;
    return v && sj_as_str(v, &p, &n) ? sj_strn(p, n) : sj_str("?");
}

/* `Path::exists` (suit les liens). */
static bool exists(int dirfd, const char *name)
{
    struct stat st;
    return fstatat(dirfd, name, &st, 0) == 0;
}

static void tick(st_rxj_run *r)
{
    if (!r->key) {
        sj *o = obj("disabled");
        put(o, "reason", sj_str("clé publique de firmware à épingler dans la configuration"));
        put(o, "target", sj_str(r->target));
        status(r, o);
        arm(r, 10000);
        return;
    }
    const sj *rb = mj_hub_resource(r->l, "receiver_update");
    sj *body = rb ? sj_clone(rb) : sj_null();
    int64_t id;
    const sj *idv = body && body->kind == SJ_OBJ ? sj_get(body, "receiver_update_id") : nullptr;
    if (!idv || !sj_as_i64(idv, &id)) {
        const sj *cur = mj_hub_status(r->l, true);
        const sj *s = cur && cur->kind == SJ_OBJ ? sj_get(cur, "state") : nullptr;
        bool keep = str_is(s, "installed") || str_is(s, "failed") || str_is(s, "refused");
        if (!keep) {
            const sj *un = body && body->kind == SJ_OBJ ? sj_get(body, "unavailable") : nullptr;
            const char *code;
            size_t cn;
            if (un && sj_as_str(un, &code, &cn)) {
                sj *o = obj("unavailable");
                put(o, "reason", sj_strn(code, cn));
                put(o, "target", sj_str(r->target));
                status(r, o);
            } else {
                sj *o = obj("idle");
                put(o, "target", sj_str(r->target));
                status(r, o);
            }
        }
        sj_free(body);
        arm(r, 10000);
        return;
    }
    if (r->has_busy && r->busy == id) {
        sj_free(body);
        arm(r, 10000);
        return;
    }
    ge_ds e = {0};
    if (!st_rxj_admit_order(&r->dir, id, body, &e)) {
        refused(r, id, e.s ? e.s : "");
        ge_ds_free(&e);
        sj_free(body);
        arm(r, 10000);
        return;
    }
    st_utc nb, na;
    bool hb = parse_utc(body->kind == SJ_OBJ ? sj_get(body, "not_before_utc") : nullptr, &nb);
    bool ha = parse_utc(body->kind == SJ_OBJ ? sj_get(body, "not_after_utc") : nullptr, &na);
    if (!hb || !ha) {
        sj_free(body);
        arm(r, 10000);
        return;
    }
    st_utc now = st_rxj_now();
    if (utc_cmp(now, nb) < 0) {
        sj *o = obj("planned");
        put(o, "receiver_update_id", sj_i64(id));
        put(o, "product", fw_str(body, "product"));
        put(o, "version", fw_str(body, "version"));
        put(o, "not_before_utc", utc_json(nb));
        put(o, "target", sj_str(r->target));
        status(r, o);
        sj_free(body);
        arm(r, 10000);
        return;
    }
    if (utc_cmp(now, na) > 0) {
        sj *o = obj("window_passed");
        put(o, "receiver_update_id", sj_i64(id));
        put(o, "version", fw_str(body, "version"));
        put(o, "target", sj_str(r->target));
        status(r, o);
        sj_free(body);
        arm(r, 10000);
        return;
    }
    if (wait_firmware(r, id)) {
        sj_free(body);
        return;
    }
    if (exists(r->dir.fd, "job.json") || exists(r->dir.fd, "job.running.json")) {
        /* Une autre chaîne (Master) a déjà une tâche : chacune son tour. */
        sj *o = obj("waiting");
        put(o, "receiver_update_id", sj_i64(id));
        put(o, "version", fw_str(body, "version"));
        put(o, "reason", sj_str("une autre mise à jour de récepteur est en cours"));
        put(o, "target", sj_str(r->target));
        status(r, o);
        sj_free(body);
        arm(r, 10000);
        return;
    }
    r->has_busy = true;
    r->busy = id;
    r->id = id;
    r->nb = nb;
    r->na = na;
    sj_free(r->body);
    r->body = body;
    st_rxj_order_free(&r->ord);
    if (!st_rxj_check_order(body, r->key, &r->ord, &e)) {
        st_log("error", LOGT, "récepteur : ordre n° %lld refusé : %s", (long long)id, e.s ? e.s : "");
        refused(r, id, e.s ? e.s : "");
        report_refused(r, id, e.s ? e.s : "");
        ge_ds_free(&e);
        return;
    }
    sj *o = obj("downloading");
    put(o, "receiver_update_id", sj_i64(id));
    put(o, "product", s_json(&r->ord.product));
    put(o, "version", s_json(&r->ord.version));
    put(o, "target", sj_str(r->target));
    status(r, o);
    report(r, id, obj("downloading"), P_DOWNLOAD);
}

static void step(st_rxj_run *r)
{
    if (r->stopped || mj_hub_stopping(r->l)) return;
    switch (r->ph) {
    case P_BOOT: boot(r); return;
    case P_PEND_NEXT: pend_next(r); return;
    case P_PEND_REPORT: {
        const st_rxj_result *x = &r->pend[r->ipend].r;
        report(r, x->receiver_update_id, pending_body(x), P_PEND_DONE);
        return;
    }
    case P_PEND_DONE: pend_done(r); return;
    case P_TICK: tick(r); return;
    case P_LOOP:
        r->ph = P_TICK;
        arm(r, 10000);
        return;
    case P_DOWNLOAD: download(r); return;
    case P_EXIT_WAIT:
        st_log("warn", LOGT,
               "récepteur : %s %s téléchargé et vérifié ; arrêt de la chaîne pour la mise à jour (code %d)",
               r->ord.product.p, r->ord.version.p, ST_RXJ_EXIT);
        r->ph = P_EXIT;
        arm(r, 500);
        return;
    case P_EXIT:
        r->stopped = true;
        /* `std::process::exit(77)` : rien n'est noté dans l'état du programme */
        st_sd_exit_now(r->base, ST_RXJ_EXIT);
        return;
    case P_REP_SEND: rep_send(r); return;
    case P_REP_RETRY: rep_finish(r, O_RETRY); return;
    case P_DL_GET:
        r->ph = P_DOWNLOAD;
        dl_get(r);
        return;
    }
}

static void timer_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    step(arg);
}

st_rxj_run *st_rxj_run_start(st_hub_link *l, struct event_base *base, const char *state_dir, const char *pipeline,
                             const char *hub_url, const char *target, uint32_t baud, const char *pinned_key)
{
    st_rxj_run *r = calloc(1, sizeof *r);
    if (!r) return nullptr;
    ge_ds d = {0};
    ge_ds_cat(&d, state_dir);
    if (d.len && d.s[d.len - 1] != '/') ge_ds_ch(&d, '/');
    ge_ds_cat(&d, "receiver");
    *r = (st_rxj_run){.l = l, .base = base, .pipeline = st_strdup(pipeline), .hub_url = st_strdup(hub_url),
                      .target = st_strdup(target), .key = pinned_key ? st_strdup(pinned_key) : nullptr, .baud = baud,
                      .logical = st_ds_take(&d), .dir = {-1}, .ph = P_BOOT};
    r->timer = evtimer_new(base, timer_cb, r);
    if (!r->pipeline || !r->hub_url || !r->target || !r->logical || !r->timer || (pinned_key && !r->key)) {
        st_rxj_run_free(r);
        return nullptr;
    }
    /* `tokio::spawn` : départ au prochain tour de la boucle */
    struct timeval z = {0, 0};
    evtimer_add(r->timer, &z);
    return r;
}

void st_rxj_run_free(st_rxj_run *r)
{
    if (!r) return;
    if (r->timer) event_free(r->timer);
    st_rxj_results_close(&r->dir);
    st_rxj_pending_free(r->pend, r->npend);
    free(r->pipeline);
    free(r->hub_url);
    free(r->target);
    if (r->key) {
        OPENSSL_cleanse(r->key, strlen(r->key));
        free(r->key);
    }
    free(r->logical);
    free(r->rep_path);
    sj_free(r->rep_body);
    sj_free(r->body);
    st_rxj_order_free(&r->ord);
    free(r->dl);
    free(r);
}
