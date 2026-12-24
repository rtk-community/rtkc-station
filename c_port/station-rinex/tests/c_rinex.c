/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C de la tranche 2 (rinex en réseau) : exécution de rclone (délai,
 * sorties trop longues, binaire absent, stderr vide ou hors UTF-8), envoi sans fichier, texte
 * « lossy », dates chrono, tic rapide de la tâche (réécriture de la période en cours), durées
 * des clôtures et dernière erreur (propres au C : une clôture réussie, puis une erreur injectée
 * à chaque étape, compteurs, forme JSON, rien à montrer avant la première clôture). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <time.h>

#include <event2/event.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sim.h"

#include "../src/st_attente.h"
#include "srx_th.h"
#include "station/st_etats.h"
#include "station/st_loops.h"
#include "station/st_rinex_run.h"

typedef struct {
    bool done;
    int rc;
    ge_ds text;
} rc_res;

static void rc_cb(void *arg, int rc, const char *text, size_t n)
{
    rc_res *r = arg;
    r->done = true;
    r->rc = rc;
    ge_ds_catn(&r->text, text, n);
}

static void spin(struct event_base *b, bool *flag)
{
    for (int k = 0; k < 20000 && !*flag; k++) {
        struct timeval tv = {0, 2000};
        event_base_loopexit(b, &tv);
        event_base_dispatch(b);
    }
}

/* `sh -c script` par le lanceur de rclone. */
static void sh(struct event_base *b, const char *script, uint32_t timeout_ms, rc_res *r)
{
    *r = (rc_res){0};
    const char *args[] = {"-c", script};
    ge_ds err = {0};
    st_rclone *x = st_rclone_start(b, "/bin/sh", args, 2, timeout_ms, rc_cb, r, &err);
    C_CHECK(x != nullptr, "lancement de /bin/sh");
    ge_ds_free(&err);
    if (x) spin(b, &r->done);
}

static bool text_is(const rc_res *r, const char *s) { return r->text.s && !strcmp(r->text.s, s); }

static void c_rclone(void)
{
    struct event_base *b = event_base_new();
    rc_res r;
    sh(b, "printf 'ok\\n'", 0, &r);
    C_CHECK(r.rc == 0 && text_is(&r, "ok\n"), "sortie standard rendue");
    ge_ds_free(&r.text);
    sh(b, "echo a >&2; echo '  b  ' >&2; exit 3", 0, &r);
    C_CHECK(r.rc == -1 && text_is(&r, "rclone -c : b"), "dernière ligne de stderr, rognée");
    ge_ds_free(&r.text);
    sh(b, "exit 1", 0, &r);
    C_CHECK(r.rc == -1 && text_is(&r, "rclone -c : échec"), "stderr vide : échec");
    ge_ds_free(&r.text);
    sh(b, "printf 'x\\n\\n' >&2; exit 1", 0, &r);
    C_CHECK(r.rc == -1 && text_is(&r, "rclone -c : "), "dernière ligne vide");
    ge_ds_free(&r.text);
    sh(b, "printf 'a\\377b' >&2; exit 1", 0, &r);
    C_CHECK(r.rc == -1 && text_is(&r, "rclone -c : a\xEF\xBF\xBD" "b"), "stderr hors UTF-8");
    ge_ds_free(&r.text);
    sh(b, "head -c 1100000 /dev/zero", 0, &r);
    C_CHECK(r.rc == -1 && text_is(&r, "sortie rclone trop volumineuse"), "sortie trop longue");
    ge_ds_free(&r.text);
    sh(b, "head -c 1048576 /dev/zero", 0, &r);
    C_CHECK(r.rc == 0 && r.text.len == 1048576, "sortie de 1 Mio exactement");
    ge_ds_free(&r.text);
    sh(b, "head -c 70000 /dev/zero >&2", 0, &r);
    C_CHECK(r.rc == -1 && text_is(&r, "sortie rclone trop volumineuse"), "stderr trop long");
    ge_ds_free(&r.text);
    sh(b, "sleep 5", 200, &r);
    C_CHECK(r.rc == -1 && text_is(&r, "rclone -c : plus de 30 min"), "délai dépassé, processus tué");
    ge_ds_free(&r.text);
    /* Binaire absent : message de lancement. */
    ge_ds err = {0};
    const char *args[] = {"copyto"};
    st_rclone *x = st_rclone_start(b, "/nonexistent/rclone", args, 1, 0, rc_cb, &r, &err);
    C_CHECK(!x && err.s &&
                !strcmp(err.s, "/nonexistent/rclone introuvable (paquet rclone, puis « rclone config »): No such "
                               "file or directory (os error 2)"),
            "binaire absent");
    ge_ds_free(&err);
    /* Abandon pendant l'exécution. */
    r = (rc_res){0};
    const char *a2[] = {"-c", "sleep 5"};
    x = st_rclone_start(b, "/bin/sh", a2, 2, 0, rc_cb, &r, &err);
    C_CHECK(x != nullptr, "lancement");
    st_rclone_cancel(x);
    C_CHECK(!r.done, "abandon sans rappel");
    ge_ds_free(&err);
    event_base_free(b);
}

static void c_texts(void)
{
    ge_ds d = {0};
    st_utf8_lossy(&d, "\xE0\x80\xF4\x90\x80\xED\xA0\x80\xF0\x9F\x98\x80" "a\xC2", 15);
    /* E0 80 : 2 substituts ; F4 90 80 : 3 ; ED A0 80 : 3 ; 😀 ; a ; C2 final : 1. */
    C_CHECK(d.s && !strcmp(d.s, "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF"
                                "\xBD\xEF\xBF\xBD\xF0\x9F\x98\x80"
                                "a\xEF\xBF\xBD"),
            "from_utf8_lossy");
    ge_ds_free(&d);
    C_CHECK(st_ymd8_valid("20240229", 8) && !st_ymd8_valid("20230229", 8) && st_ymd8_valid("00000229", 8) &&
                !st_ymd8_valid("19000229", 8) && !st_ymd8_valid("20261301", 8) && !st_ymd8_valid("2026110a", 8) &&
                !st_ymd8_valid("20261100", 8),
            "NaiveDate %Y%m%d");
}

typedef struct {
    bool done;
} flag_t;
static void push_cb(void *arg, int rc, char **errs, size_t n)
{
    (void)rc;
    flag_t *f = arg;
    f->done = true;
    C_CHECK(n == 1 && !strcmp(errs[0], "destination ou jour d'envoi invalide"), "envoi refusé");
}

static void c_push(void)
{
    struct event_base *b = event_base_new();
    flag_t f = {0};
    const char *files[] = {"/nonexistent"};
    st_push *p = st_push_files(b, "rclone", "depot:x", "20261332", files, 1, "/tmp", 0, push_cb, &f);
    C_CHECK(!p && f.done, "jour invalide : rappel immédiat");
    event_base_free(b);
}

/* Tic rapide : la période ouverte est réécrite depuis son tampon. */
static void c_tick(void)
{
    char racine[512], dir[600];
    srx_base(racine, sizeof racine, "tick");
    srx_rm_rf(racine);
    snprintf(dir, sizeof dir, "%s/rinex", racine);
    srx_mkdir_p(dir);
    struct event_base *b = event_base_new();
    st_rinex_status st = {.state = "waiting_data"};
    st_rinex_settings c = {.dir = dir, .version = 3.04, .period = ST_RINEX_HOURLY, .interval_s = 1, .keep_days = 30,
                           .marker = "BASE00FRA"};
    st_rinex_task_opts o = {.base = b, .cfg = &c, .status = &st, .flush_ms = 50};
    st_rinex_task *t = st_rinex_task_start(&o);
    C_CHECK(t != nullptr, "tâche démarrée");
    if (t) {
        for (int k = 0; k < 20; k++) {
            struct timeval tv = {0, 10000};
            event_base_loopexit(b, &tv);
            event_base_dispatch(b);
        }
        C_CHECK(!strcmp(st.state, "writing") && !st.last_error, "état après reprise et tics à vide");
        st_rinex_task_lagged(t, 3);
        C_CHECK(st.lagged_frames == 3, "trames perdues comptées");
        st_rinex_task_free(t);
    }
    st_rinex_status_free(&st);
    event_base_free(b);
    srx_rm_rf(racine);
}

/* Minuteries des boucles fluxhist et etats (pas courts). */
static const st_pipeline_status *one_pipe(void *arg, size_t *n)
{
    static st_input_status in = {.label = "i", .state = "receiving"};
    static st_pipeline_status p = {.id = "c-flux", .inputs = &in, .n_inputs = 1};
    in.bytes += 1000;
    (void)arg;
    *n = 1;
    return &p;
}

static sj *snap_refused(void *arg)
{
    (void)arg;
    return sj_parse("{\"hubs\":[{\"state\":\"refused\",\"last_error\":\"401\"}]}", 49);
}

static void c_loops(void)
{
    struct event_base *b = event_base_new();
    st_fluxhist *h = st_fluxhist_new();
    st_fluxhist_task *ft = st_fluxhist_task_start(b, h, one_pipe, nullptr, nullptr, nullptr, 20);
    char dir[512];
    srx_base(dir, sizeof dir, "etats-c");
    srx_rm_rf(dir);
    srx_mkdir_p(dir);
    st_etats_task *et = st_etats_task_start(b, dir, snap_refused, nullptr, 20);
    C_CHECK(ft && et, "boucles démarrées");
    for (int k = 0; k < 15; k++) {
        struct timeval tv = {0, 10000};
        event_base_loopexit(b, &tv);
        event_base_dispatch(b);
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    sj *hi = st_fluxhist_history(h, (int64_t)ts.tv_sec * 1000 + 1000, 60, 360);
    const sj *ch = hi ? sj_at(sj_get(hi, "chains"), 0) : nullptr;
    C_CHECK(ch && sj_len(sj_get(ch, "t")) >= 2, "relevés de la boucle fluxhist");
    sj_free(hi);
    sj *j = st_etats_read(dir, 10);
    C_CHECK(j && sj_len(j) == 1, "liaison au hub inscrite une seule fois");
    sj_free(j);
    st_fluxhist_task_free(ft);
    st_etats_task_free(et);
    st_fluxhist_free(h);
    event_base_free(b);
    srx_rm_rf(dir);
}

/* ==== Durées des clôtures et dernière erreur (propre au C, sans équivalent Rust) ============ */
/* Heure de la première frontière des essais : 2026-12-02T15:00:00Z. */
#define CL_H1 1796223600LL
/* Frontière et keep_days de la tâche démarrée par cl_start (changés par l'essai de la purge). */
static int64_t cl_h1 = CL_H1;
static uint32_t cl_keep = 3650;

typedef struct {
    uint8_t **f;
    size_t *n;
    size_t count, cap;
} cl_frames;

static void cl_push(cl_frames *v, const uint8_t *p, size_t n)
{
    if (v->count == v->cap) {
        size_t nc = v->cap ? 2 * v->cap : 256;
        v->f = realloc(v->f, nc * sizeof *v->f);
        v->n = realloc(v->n, nc * sizeof *v->n);
        v->cap = nc;
    }
    v->f[v->count] = malloc(n);
    memcpy(v->f[v->count], p, n);
    v->n[v->count++] = n;
}

static void cl_frames_free(cl_frames *v)
{
    for (size_t k = 0; k < v->count; k++) free(v->f[k]);
    free(v->f);
    free(v->n);
    *v = (cl_frames){0};
}

/* Trames RTCM (MSM7 du monde simulé) des époques `from` .. `to` (s Unix, pas de 1 s). */
static uint16_t cl_id; /* numéro de station des trames */
static void cl_epochs(ge_sim_world *w, int64_t from, int64_t to, cl_frames *out)
{
    for (int64_t s = from; s <= to; s++) {
        ge_epoch te = ge_epoch_from_unix_utc((double)s, ge_leap_global());
        ge_epoch_obs ep = {0};
        if (ge_sim_next_epoch(w, te, &ep, nullptr) != GC_OK) continue;
        ge_payloads pl = {0};
        if (ge_encode_msm7(&ep, cl_id, &pl) == GC_OK)
            for (size_t k = 0; k < pl.n; k++) {
                uint8_t f[1100];
                size_t fn = 0;
                if (gc_encode_frame(pl.items[k].data, pl.items[k].len, f, sizeof f, &fn) == GC_OK && fn)
                    cl_push(out, f, fn);
            }
        ge_payloads_free(&pl);
        ge_epoch_obs_free(&ep);
    }
}

/* Horloge monotone à pas fixe (1 ms par lecture, lue aussi par le fil de publication). */
static _Atomic int64_t cl_step_ns;
static int64_t cl_step_clock(void *arg)
{
    (void)arg;
    return atomic_fetch_add(&cl_step_ns, 1000000) + 1000000;
}

/* Horloge de la tâche : fixée près des époques (le décodeur en tire la semaine GPS). */
static int64_t cl_task_ms;
static int64_t cl_task_clock(void *arg)
{
    (void)arg;
    return cl_task_ms;
}

/* Journal des clôtures capturé. */
static ge_ds cl_log;
static void cl_logger(const char *level, const char *msg)
{
    st_ds_printf(&cl_log, "%s|%s\n", level, msg);
}

typedef struct {
    char racine[512], dir[600], depot[600];
    struct event_base *b;
    st_rinex_settings c;
    st_rinex_status st;
    st_rinex_task *t;
    ge_sim_world w;
} cl_env;

static void cl_turn(struct event_base *b)
{
    struct timeval tv = {0, 2000};
    event_base_loopexit(b, &tv);
    event_base_dispatch(b);
}

static void cl_spin(cl_env *e, int64_t min_ms)
{
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int k = 0; k < 200000; k++) {
        clock_gettime(CLOCK_MONOTONIC, &b);
        int64_t el = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
        if (el >= min_ms && (!e->t || st_rinex_task_idle(e->t))) return;
        struct timeval tv = {0, 2000};
        event_base_loopexit(e->b, &tv);
        event_base_dispatch(e->b);
    }
}

/* Tâche démarrée sur un dossier vide ; `push` : dépôt de la doublure de rclone ; `step` :
 * horloge monotone à pas fixe (sinon CLOCK_MONOTONIC). */
static bool cl_start(cl_env *e, const char *nom, const char *push, bool step, const char *ctl)
{
    *e = (cl_env){0};
    srx_base(e->racine, sizeof e->racine, nom);
    srx_rm_rf(e->racine);
    snprintf(e->dir, sizeof e->dir, "%s/rinex", e->racine);
    snprintf(e->depot, sizeof e->depot, "%s/faux", e->racine);
    srx_mkdir_p(e->dir);
    srx_mkdir_p(e->depot);
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e->depot);
    if (!srx_write(p, ctl ? ctl : "", ctl ? strlen(ctl) : 0)) return false;
    setenv("FAUX_RCLONE_DIR", e->depot, 1);
    e->b = event_base_new();
    e->c = (st_rinex_settings){.dir = e->dir, .version = 3.04, .period = ST_RINEX_HOURLY, .interval_s = 1,
                               .keep_days = cl_keep, .marker = "BASE00FRA", .push = push};
    e->st = (st_rinex_status){.state = "waiting_data"};
    ge_sim_config sc;
    ge_sim_config_default(&sc);
    sc.start = ge_epoch_from_unix_utc((double)(cl_h1 - 60), ge_leap_global());
    sc.duration_s = 4 * 3600.0;
    sc.interval_s = 1.0;
    sc.seed = 7;
    if (ge_sim_world_new(&e->w, &sc) != GC_OK) return false;
    atomic_store(&cl_step_ns, 0);
    cl_task_ms = (cl_h1 + 5) * 1000;
    const char *faux = getenv("ST_FAUX_RCLONE");
    st_rinex_task_opts o = {.base = e->b, .cfg = &e->c, .status = &e->st, .clock = cl_task_clock,
                            .rclone = faux ? faux : "faux-rclone", .label = "base/rinex",
                            .mono = step ? cl_step_clock : nullptr};
    e->t = st_rinex_task_start(&o);
    cl_spin(e, 0);
    return e->t != nullptr;
}

/* Époques `from` .. `to` envoyées, puis boucle jusqu'au calme. */
static void cl_feed(cl_env *e, int64_t from, int64_t to)
{
    cl_frames v = {0};
    cl_epochs(&e->w, from, to, &v);
    for (size_t k = 0; k < v.count; k++) C_CHECK(st_rinex_task_frame(e->t, v.f[k], v.n[k]) == 0, "trame reçue");
    cl_frames_free(&v);
    cl_spin(e, 20);
}

static void cl_stop(cl_env *e)
{
    if (e->t) {
        st_rinex_task_close(e->t);
        while (!st_rinex_task_finished(e->t)) cl_turn(e->b);
        st_rinex_task_free(e->t);
        e->t = nullptr;
    }
    ge_sim_world_free(&e->w);
    event_base_free(e->b);
    st_rinex_status_free(&e->st);
    srx_rm_rf(e->racine);
}

static int64_t cl_phase(const st_rinex_closure *c, int k) { return c->phase_seen[k] ? c->phase_ns[k] : -1; }

/* Étapes vues = `want` (masque de bits ST_RXP_*), toutes ≥ 1 pas ; somme = durée totale. */
static bool cl_phases(const st_rinex_closure *c, unsigned want)
{
    int64_t sum = 0;
    bool ok = true;
    for (int k = 0; k < ST_RXP_TIMED; k++) {
        bool w = (want >> k) & 1u;
        if (c->phase_seen[k] != w || (w && c->phase_ns[k] < 1000000)) ok = false;
        if (c->phase_seen[k]) sum += c->phase_ns[k];
    }
    if (ok && sum == c->duration_ns) return true;
    /* Diagnostic de l'échec : étapes vues et durées. */
    fprintf(stderr, "étapes (attendu %#x) :", want);
    for (int k = 0; k < ST_RXP_TIMED; k++)
        if (c->phase_seen[k]) fprintf(stderr, " %s=%lld", st_rinex_phase_name(k), (long long)c->phase_ns[k]);
    fprintf(stderr, " ; total %lld\n", (long long)c->duration_ns);
    return false;
}

#define PH(x) (1u << (x))

static bool has_text(const ge_ds *d, const char *s) { return d->s && strstr(d->s, s) != nullptr; }

/* Clôture réussie, sans envoi : étapes jusqu'au nettoyage, durées exactes (horloge à pas). */
static void c_cloture_ok(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "cl-ok", nullptr, true, nullptr), "clôture : tâche démarrée");
    if (!e.t) return;
    ge_ds_free(&cl_log);
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    C_CHECK(e.st.closures == 0 && !e.st.last_closure.has && !e.st.last_failure.message, "avant la frontière : rien");
    /* Rien à montrer : objet de la sortie inchangé, octet pour octet. */
    sj *o = sj_parse("{\"label\":\"base/rinex\",\"state\":\"writing\",\"last_error\":null}", 55);
    ge_ds a = {0}, b = {0};
    sj_write(&a, o);
    C_CHECK(st_rinex_status_c_fields(&e.st, o), "champs C : rien à ajouter");
    sj_write(&b, o);
    C_CHECK(a.s && b.s && !strcmp(a.s, b.s), "avant la première clôture : sortie identique à celle du Rust");
    ge_ds_free(&a);
    ge_ds_free(&b);
    sj_free(o);
    cl_feed(&e, CL_H1, CL_H1 + 2);
    const st_rinex_closure *c = &e.st.last_closure;
    C_CHECK(e.st.closures == 1 && e.st.failed_closures == 0 && e.st.recoveries == 0, "une clôture comptée");
    C_CHECK(c->has && c->ok && c->failed_phase == ST_RXP_NONE && !strcmp(c->origin, "rotation") &&
                c->period_start == CL_H1 - 3600 && c->started_at_ms == (CL_H1 + 5) * 1000,
            "clôture : période, origine, début, issue");
    C_CHECK(cl_phases(c, PH(ST_RXP_SNAPSHOT) | PH(ST_RXP_ECRITURE) | PH(ST_RXP_PUBLICATION) | PH(ST_RXP_NETTOYAGE)),
            "clôture sans envoi : snapshot, ecriture, publication, nettoyage ; somme = durée");
    C_CHECK(!e.st.last_failure.message && !e.st.last_error && !strcmp(e.st.state, "writing"), "aucune erreur");
    C_CHECK(has_text(&cl_log, "info|[rinex] base/rinex : période 2026-12-02T14:00:00Z clôturée en ") &&
                has_text(&cl_log, "(rotation ; snapshot "),
            "journal : une ligne info par clôture");
    cl_stop(&e);
}

/* Fin du flux, horloge réelle : durées bornées par le temps mesuré autour. */
static void c_cloture_fin(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "cl-fin", nullptr, false, nullptr), "fin : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 14);
    int64_t m0 = st_rinex_mono_default(nullptr);
    st_rinex_task_close(e.t);
    while (!st_rinex_task_finished(e.t)) cl_turn(e.b);
    int64_t m1 = st_rinex_mono_default(nullptr);
    const st_rinex_closure *c = &e.st.last_closure;
    int64_t sum = 0;
    for (int k = 0; k < ST_RXP_TIMED; k++) {
        C_CHECK(!c->phase_seen[k] || c->phase_ns[k] >= 0, "durée d'étape ≥ 0");
        if (c->phase_seen[k]) sum += c->phase_ns[k];
    }
    C_CHECK(e.st.closures == 1 && c->ok && !strcmp(c->origin, "end_of_stream") && c->period_start == CL_H1,
            "fin du flux : clôture de la période ouverte");
    C_CHECK(sum <= c->duration_ns && c->duration_ns <= m1 - m0, "somme des étapes ≤ durée ≤ temps mesuré");
    cl_stop(&e);
}

/* Échec à l'étape `snapshot` : tampon effacé avant la frontière. */
static void c_cloture_snapshot(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "cl-snap", nullptr, true, nullptr), "snapshot : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    ge_ds sp = {0};
    st_rinex_spool_path(&e.c, CL_H1 - 3600, &sp);
    C_CHECK(sp.s && unlink(sp.s) == 0, "tampon effacé");
    ge_ds_free(&sp);
    cl_feed(&e, CL_H1, CL_H1 + 2);
    const st_rinex_closure *c = &e.st.last_closure;
    C_CHECK(e.st.closures == 1 && e.st.failed_closures == 1 && c->has && !c->ok && c->failed_phase == ST_RXP_SNAPSHOT,
            "snapshot : clôture en échec à cette étape");
    C_CHECK(cl_phases(c, PH(ST_RXP_SNAPSHOT)), "snapshot : seule étape vue");
    const st_rinex_failure *f = &e.st.last_failure;
    C_CHECK(f->message && e.st.last_error && !strcmp(f->message, e.st.last_error) &&
                !strcmp(f->message, "RINEX : No such file or directory (os error 2)") && f->phase == ST_RXP_SNAPSHOT &&
                !strcmp(f->origin, "rotation") && f->has_period && f->period_start == CL_H1 - 3600 &&
                f->at_ms == (CL_H1 + 5) * 1000,
            "snapshot : dernière erreur (texte de last_error, étape, période, heure)");
    cl_stop(&e);
}

/* Échec à l'étape `publication` : un dossier à la place du fichier RINEX publié. */
static void c_cloture_publication(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "cl-pub", nullptr, true, nullptr), "publication : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    ge_ds n = {0};
    st_rinex_obs_file_name(&e.c, CL_H1 - 3600, &n);
    char p[1200];
    snprintf(p, sizeof p, "%s/20261202/%s/x", e.dir, n.s ? n.s : "");
    srx_mkdir_p(p);
    ge_ds_free(&n);
    cl_feed(&e, CL_H1, CL_H1 + 2);
    const st_rinex_closure *c = &e.st.last_closure;
    C_CHECK(e.st.failed_closures == 1 && !c->ok && c->failed_phase == ST_RXP_PUBLICATION,
            "publication : clôture en échec à cette étape");
    C_CHECK(cl_phases(c, PH(ST_RXP_SNAPSHOT) | PH(ST_RXP_ECRITURE) | PH(ST_RXP_PUBLICATION)),
            "publication : étapes vues jusqu'à l'échec");
    C_CHECK(e.st.last_failure.message && e.st.last_failure.phase == ST_RXP_PUBLICATION &&
                strstr(e.st.last_failure.message, "(os error 21)"),
            "publication : dernière erreur");
    C_CHECK(has_text(&cl_log, "warn|[rinex] base/rinex : clôture de la période 2026-12-02T14:00:00Z en échec à "
                              "l'étape publication après "),
            "journal : clôture en échec au niveau warn");
    cl_stop(&e);
}

/* Envoi en échec, puis clôture suivante réussie : la dernière erreur reste, compteurs. */
/* Enregistrements (page Vigie), bouton « Réessayer » : un envoi en échec garde le tampon ; une fois
 * le dépôt revenu, st_rinex_task_retry_now lance tout de suite la passe de reprise, qui renvoie la
 * période et efface le tampon (sans attendre le tour suivant, 1 min plus tard). */
static void c_reessai_envoi(void)
{
    C_CHECK(!st_rinex_task_retry_now(nullptr), "réessai : sans tâche, refusé");
    cl_env e;
    C_CHECK(cl_start(&e, "cl-reessai", "depot:base", true, "fail 1400\n"), "réessai : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    cl_feed(&e, CL_H1, CL_H1 + 2);
    C_CHECK(e.st.failed_closures == 1 && e.st.recoveries == 0, "réessai : envoi en échec, aucune reprise encore");
    ge_ds sp = {0};
    st_rinex_spool_path(&e.c, CL_H1 - 3600, &sp);
    struct stat sb;
    C_CHECK(sp.s && stat(sp.s, &sb) == 0, "réessai : tampon de la période gardé après l'échec");
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "", 0), "réessai : dépôt revenu");
    cl_spin(&e, 20);
    C_CHECK(e.st.recoveries == 0 && sp.s && stat(sp.s, &sb) == 0, "réessai : rien ne part seul avant le tour suivant");
    C_CHECK(st_rinex_task_retry_now(e.t), "réessai : passe de reprise demandée");
    cl_spin(&e, 20);
    C_CHECK(e.st.recoveries == 1 && e.st.failed_recoveries == 0 && e.st.last_recovery.has && e.st.last_recovery.ok &&
                e.st.last_recovery.period_start == CL_H1 - 3600,
            "réessai : période renvoyée par la reprise");
    C_CHECK(sp.s && stat(sp.s, &sb) != 0 && errno == ENOENT, "réessai : tampon effacé après l'envoi réussi");
    snprintf(p, sizeof p, "%s/push.jsonl", e.dir);
    char j[4096] = "";
    FILE *f = fopen(p, "r");
    size_t n = f ? fread(j, 1, sizeof j - 1, f) : 0;
    if (f) fclose(f);
    j[n] = 0;
    C_CHECK(strstr(j, "\"ok\":false") && strstr(j, "\"ok\":true"), "réessai : journal d'envoi, échec puis succès");
    ge_ds_free(&sp);
    st_rinex_task_close(e.t);
    C_CHECK(!st_rinex_task_retry_now(e.t), "réessai : tâche en fermeture, refusé");
    cl_stop(&e);
}

static void c_cloture_envoi(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "cl-envoi", "depot:base", true, "fail 1400\n"), "envoi : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    cl_feed(&e, CL_H1, CL_H1 + 2);
    const st_rinex_closure *c = &e.st.last_closure;
    C_CHECK(e.st.closures == 1 && e.st.failed_closures == 1 && !c->ok && c->failed_phase == ST_RXP_ENVOI,
            "envoi : clôture en échec à cette étape");
    C_CHECK(cl_phases(c, PH(ST_RXP_SNAPSHOT) | PH(ST_RXP_ECRITURE) | PH(ST_RXP_PUBLICATION) | PH(ST_RXP_ENVOI)),
            "envoi : étapes vues jusqu'à l'échec");
    C_CHECK(e.st.last_failure.message && strstr(e.st.last_failure.message, "RINEX : envoi : ") &&
                e.st.last_failure.phase == ST_RXP_ENVOI,
            "envoi : dernière erreur");
    char *avant = e.st.last_failure.message ? st_strdup(e.st.last_failure.message) : nullptr;
    int64_t at = e.st.last_failure.at_ms;
    cl_task_ms = (CL_H1 + 3600 + 5) * 1000;
    cl_feed(&e, CL_H1 + 3600 - 3, CL_H1 + 3600 + 2);
    C_CHECK(e.st.closures == 2 && e.st.failed_closures == 1 && c->ok && c->period_start == CL_H1,
            "clôture suivante réussie, compteurs");
    C_CHECK(cl_phases(c, PH(ST_RXP_SNAPSHOT) | PH(ST_RXP_ECRITURE) | PH(ST_RXP_PUBLICATION) | PH(ST_RXP_ENVOI) |
                             PH(ST_RXP_NETTOYAGE)),
            "clôture avec envoi : toutes les étapes");
    C_CHECK(!e.st.last_error && !strcmp(e.st.state, "writing"), "last_error effacé par le succès (comme le Rust)");
    C_CHECK(avant && e.st.last_failure.message && !strcmp(avant, e.st.last_failure.message) &&
                e.st.last_failure.at_ms == at && e.st.last_failure.phase == ST_RXP_ENVOI &&
                e.st.last_failure.period_start == CL_H1 - 3600,
            "dernière erreur gardée après le succès");
    free(avant);
    /* Forme JSON des champs propres au C. */
    sj *o = sj_obj();
    C_CHECK(o && st_rinex_status_c_fields(&e.st, o), "champs C écrits");
    ge_ds d = {0};
    sj_write(&d, o);
    sj_free(o);
    sj *v = d.s ? sj_parse(d.s, d.len) : nullptr;
    const sj *cl = v ? sj_get(v, "closure") : nullptr, *lf = v ? sj_get(v, "last_failure") : nullptr;
    const sj *last = cl ? sj_get(cl, "last") : nullptr;
    C_CHECK(cl && lf && last && sj_len(cl) == 6 && sj_len(last) == 7 && sj_len(lf) == 5 &&
                sj_is_null(sj_get(cl, "last_recovery")) && sj_is_null(sj_get(last, "failed_phase")),
            "JSON : membres de closure, last, last_failure");
    const char *sv;
    size_t sn;
    C_CHECK(last && sj_as_str(sj_get(last, "period_start"), &sv, &sn) && sn == 20 &&
                !memcmp(sv, "2026-12-02T15:00:00Z", 20) && sj_as_str(sj_get(last, "started_at"), &sv, &sn) &&
                sn == 24 && !memcmp(sv, "2026-12-02T16:00:05.000Z", 24) &&
                sj_as_str(sj_get(last, "outcome"), &sv, &sn) && sn == 2 && !memcmp(sv, "ok", 2) &&
                sj_len(sj_get(last, "phases_ms")) == 5,
            "JSON : dernière clôture");
    C_CHECK(lf && sj_as_str(sj_get(lf, "phase"), &sv, &sn) && sn == 5 && !memcmp(sv, "envoi", 5) &&
                sj_as_str(sj_get(lf, "period_start"), &sv, &sn) && !memcmp(sv, "2026-12-02T14:00:00Z", 20) &&
                sj_as_str(sj_get(lf, "origin"), &sv, &sn) && sn == 8 && !memcmp(sv, "rotation", 8),
            "JSON : dernière erreur");
    C_CHECK(d.s && strstr(d.s, "\"count\":2") && strstr(d.s, "\"failed\":1") && strstr(d.s, "\"recoveries\":0"),
            "JSON : compteurs");
    sj_free(v);
    ge_ds_free(&d);
    cl_stop(&e);
}

/* Échec à l'étape `nettoyage` : tampon effacé pendant l'envoi (doublure lente). */
static void c_cloture_nettoyage(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "cl-net", "depot:base", true, "sleep 1\n"), "nettoyage : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    cl_frames v = {0};
    cl_epochs(&e.w, CL_H1, CL_H1 + 2, &v);
    for (size_t k = 0; k < v.count; k++) C_CHECK(st_rinex_task_frame(e.t, v.f[k], v.n[k]) == 0, "trame reçue");
    cl_frames_free(&v);
    char p[700];
    snprintf(p, sizeof p, "%s/rclone.log", e.depot);
    struct stat sb;
    for (int k = 0; k < 20000 && stat(p, &sb) != 0; k++) cl_turn(e.b); /* doublure lancée */
    ge_ds sp = {0};
    st_rinex_spool_path(&e.c, CL_H1 - 3600, &sp);
    C_CHECK(sp.s && unlink(sp.s) == 0, "tampon effacé pendant l'envoi");
    ge_ds_free(&sp);
    cl_spin(&e, 20);
    const st_rinex_closure *c = &e.st.last_closure;
    C_CHECK(e.st.failed_closures == 1 && !c->ok && c->failed_phase == ST_RXP_NETTOYAGE,
            "nettoyage : clôture en échec à cette étape");
    C_CHECK(cl_phases(c, PH(ST_RXP_SNAPSHOT) | PH(ST_RXP_ECRITURE) | PH(ST_RXP_PUBLICATION) | PH(ST_RXP_ENVOI) |
                             PH(ST_RXP_NETTOYAGE)),
            "nettoyage : toutes les étapes vues");
    C_CHECK(e.st.last_failure.phase == ST_RXP_NETTOYAGE && e.st.last_failure.message &&
                !strcmp(e.st.last_failure.message, "RINEX : No such file or directory (os error 2)"),
            "nettoyage : dernière erreur");
    cl_stop(&e);
}

/* Clôture refusée : la précédente est encore en cours (envoi lent). */
static void c_cloture_occupee(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "cl-occ", "depot:base", true, "sleep 1\n"), "occupée : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    cl_frames v = {0};
    cl_epochs(&e.w, CL_H1, CL_H1 + 2, &v);
    cl_epochs(&e.w, CL_H1 + 3600 - 2, CL_H1 + 3600 + 2, &v);
    for (size_t k = 0; k < v.count; k++) C_CHECK(st_rinex_task_frame(e.t, v.f[k], v.n[k]) == 0, "trame reçue");
    cl_frames_free(&v);
    cl_spin(&e, 20);
    C_CHECK(e.st.closures == 2 && e.st.failed_closures == 1, "deux clôtures, une refusée");
    const st_rinex_failure *f = &e.st.last_failure;
    C_CHECK(f->message && f->phase == ST_RXP_OCCUPEE && f->period_start == CL_H1 &&
                strstr(f->message, "publication occupee"),
            "occupée : dernière erreur (étape occupee, période refusée)");
    C_CHECK(e.st.last_closure.ok && e.st.last_closure.period_start == CL_H1 - 3600,
            "la clôture en cours se termine ensuite");
    C_CHECK(has_text(&cl_log, "l'étape occupee"), "journal : clôture refusée");
    cl_stop(&e);
}

/* Reprise : inventaire impossible (étape reprise), puis tampons illisibles laissés par un arrêt
 * (étape ecriture d'une reprise, durée de l'inventaire comptée). */
static void c_cloture_reprise(void)
{
    char racine[512], fichier[600];
    srx_base(racine, sizeof racine, "cl-rep");
    srx_rm_rf(racine);
    srx_mkdir_p(racine);
    snprintf(fichier, sizeof fichier, "%s/pas-un-dossier", racine);
    C_CHECK(srx_write(fichier, "x", 1), "fichier écrit");
    struct event_base *b = event_base_new();
    st_rinex_status st = {.state = "waiting_data"};
    st_rinex_settings c = {.dir = fichier, .version = 3.04, .period = ST_RINEX_HOURLY, .interval_s = 1,
                           .keep_days = 3650, .marker = "BASE00FRA"};
    cl_task_ms = (CL_H1 + 5) * 1000;
    st_rinex_task_opts o = {.base = b, .cfg = &c, .status = &st, .clock = cl_task_clock, .mono = cl_step_clock};
    st_rinex_task *t = st_rinex_task_start(&o);
    for (int k = 0; t && k < 200 && !st_rinex_task_idle(t); k++) {
        struct timeval tv = {0, 2000};
        event_base_loopexit(b, &tv);
        event_base_dispatch(b);
    }
    const st_rinex_failure *f = &st.last_failure;
    C_CHECK(f->message && st.last_error && !strcmp(f->message, st.last_error) && f->phase == ST_RXP_REPRISE &&
                !strcmp(f->origin, "recovery") && !f->has_period && st.recoveries == 0 && st.closures == 0,
            "reprise : inventaire en échec (étape reprise, sans période)");
    sj *obj = sj_obj();
    C_CHECK(obj && st_rinex_status_c_fields(&st, obj) && !sj_get(obj, "closure") &&
                sj_is_null(sj_get(sj_get(obj, "last_failure"), "period_start")),
            "JSON : dernière erreur seule");
    sj_free(obj);
    st_rinex_task_free(t);
    st_rinex_status_free(&st);
    /* Tampons illisibles de deux heures passées : repris au démarrage, refusés à l'écriture. */
    char dir[700], p[900];
    snprintf(dir, sizeof dir, "%s/rinex", racine);
    snprintf(p, sizeof p, "%s/20261202", dir);
    srx_mkdir_p(p);
    for (int k = 1; k <= 2; k++) {
        snprintf(p, sizeof p, "%s/20261202/.spool-%lld.rtcm", dir, (long long)(CL_H1 - 3600 * (k + 1)));
        C_CHECK(srx_write(p, "pas du RTCM", 11), "tampon illisible écrit");
    }
    st = (st_rinex_status){.state = "waiting_data"};
    c.dir = dir;
    t = st_rinex_task_start(&o);
    for (int k = 0; t && k < 2000 && !st_rinex_task_idle(t); k++) {
        struct timeval tv = {0, 2000};
        event_base_loopexit(b, &tv);
        event_base_dispatch(b);
    }
    const st_rinex_closure *r = &st.last_recovery;
    C_CHECK(st.recoveries == 2 && st.failed_recoveries == 2 && st.closures == 0 && !st.last_closure.has,
            "reprise : deux clôtures de reprise comptées à part");
    C_CHECK(r->has && !r->ok && r->failed_phase == ST_RXP_ECRITURE && !strcmp(r->origin, "recovery") &&
                r->period_start == CL_H1 - 7200,
            "reprise : échec à l'étape ecriture, dernière période reprise");
    C_CHECK(cl_phases(r, PH(ST_RXP_REPRISE) | PH(ST_RXP_SNAPSHOT) | PH(ST_RXP_ECRITURE)) &&
                cl_phase(r, ST_RXP_REPRISE) >= 1000000,
            "reprise : durée de l'inventaire comptée dans la clôture");
    C_CHECK(st.last_failure.message &&
                !strcmp(st.last_failure.message, "RINEX : tampon sans observations conserve pour examen") &&
                st.last_failure.phase == ST_RXP_ECRITURE,
            "reprise : dernière erreur");
    st_rinex_task_free(t);
    st_rinex_status_free(&st);
    event_base_free(b);
    srx_rm_rf(racine);
}

/* Purge et publication du jour fermé (README, « Défauts trouvés dans le Rust », point 1) : à minuit,
 * keep_days = 0 rend le jour qui se ferme plus vieux que la limite de la purge. La purge (lancée au
 * changement de jour, juste après la clôture) ne doit pas courir contre la publication de ce jour :
 * la clôture se termine (écriture, publication, envoi, nettoyage), puis le jour est purgé. Plusieurs
 * passages, l'ordre des fils pouvant varier. */
static void c_purge_publication(void)
{
    const int64_t minuit = 1796256000LL; /* 2026-12-03T00:00:00Z */
    for (int k = 0; k < 5; k++) {
        cl_h1 = minuit;
        cl_keep = 0;
        cl_env e;
        bool ok = cl_start(&e, "cl-purge", "depot:base", true, nullptr);
        cl_h1 = CL_H1;
        cl_keep = 3650;
        C_CHECK(ok, "purge : tâche démarrée");
        if (!e.t) return;
        cl_feed(&e, minuit - 4, minuit - 1);
        cl_feed(&e, minuit, minuit + 2);
        char p[800];
        snprintf(p, sizeof p, "%s/20261202", e.dir);
        struct stat sb;
        bool garde = stat(p, &sb) == 0;
        const st_rinex_closure *c = &e.st.last_closure;
        if (!(e.st.closures == 1 && e.st.failed_closures == 0 && c->ok && c->period_start == minuit - 3600) || garde)
            fprintf(stderr, "purge, passage %d : clôtures %llu, en échec %llu, dernière erreur « %s », jour fermé %s\n",
                    k, (unsigned long long)e.st.closures, (unsigned long long)e.st.failed_closures,
                    e.st.last_failure.message ? e.st.last_failure.message : "", garde ? "gardé" : "purgé");
        C_CHECK(e.st.closures == 1 && e.st.failed_closures == 0 && c->ok && c->period_start == minuit - 3600,
                "purge à minuit, keep_days = 0 : la clôture du jour fermé se termine sans erreur");
        C_CHECK(!garde, "purge à minuit, keep_days = 0 : jour fermé purgé après sa publication");
        snprintf(p, sizeof p, "%s/push.jsonl", e.dir);
        char j[4096] = "";
        FILE *f = fopen(p, "r");
        size_t n = f ? fread(j, 1, sizeof j - 1, f) : 0;
        if (f) fclose(f);
        j[n] = 0;
        C_CHECK(strstr(j, "\"ok\":true") && !strstr(j, "\"ok\":false"), "purge à minuit : envoi réussi");
        cl_stop(&e);
    }
}

/* ==== Parties d'une période et heure sûre (propre au C, voir st_rinex.h et st_rinex_run.h) ==== */
#define PA_JOUR "20261202"
#define PA_BASE "BASE00FRA_R_20263361500_01H"

static st_horloge_etat pa_etat;
static st_horloge_etat pa_sonde(void *arg)
{
    (void)arg;
    return pa_etat;
}

/* Tâche relancée sur le même dossier, avec la sonde de l'heure. */
static void pa_task(cl_env *e)
{
    const char *faux = getenv("ST_FAUX_RCLONE");
    st_rinex_task_opts o = {.base = e->b, .cfg = &e->c, .status = &e->st, .clock = cl_task_clock,
                            .rclone = faux ? faux : "faux-rclone", .label = "base/rinex", .heure = pa_sonde};
    e->t = st_rinex_task_start(&o);
    cl_spin(e, 0);
}

/* Fin de la tâche : `coupure`, comme un arrêt du programme (tampon laissé) ; sinon fin du flux. */
static void pa_end(cl_env *e, bool coupure)
{
    if (coupure) {
        st_rinex_task_abandon(e->t); /* la rend aussi */
    } else {
        st_rinex_task_close(e->t);
        while (!st_rinex_task_finished(e->t)) cl_turn(e->b);
        st_rinex_task_free(e->t);
    }
    e->t = nullptr;
}

/* Dossier vide, heure à CL_H1 + 60, tâche lancée. */
static bool pa_start(cl_env *e, const char *nom, const char *push, st_horloge_etat etat)
{
    ge_ds_free(&cl_log);
    cl_id = 0;
    if (!cl_start(e, nom, push, false, nullptr)) return false;
    pa_end(e, true);
    pa_etat = etat;
    cl_task_ms = (CL_H1 + 60) * 1000;
    pa_task(e);
    return e->t != nullptr;
}

static char *pa_read(const cl_env *e, const char *rel)
{
    char p[1200];
    size_t n = 0;
    snprintf(p, sizeof p, "%s/%s", e->dir, rel);
    return srx_slurp(p, &n);
}

/* Époques d'un fichier RINEX 3 du dossier : -1 s'il n'existe pas. */
static int pa_epochs(const cl_env *e, const char *rel)
{
    char *s = pa_read(e, rel);
    if (!s) return -1;
    int n = 0;
    for (const char *p = s; (p = strstr(p, "\n> ")) != nullptr; p++) n++;
    free(s);
    return n;
}

static bool pa_has(const cl_env *e, const char *rel, const char *text)
{
    char *s = pa_read(e, rel);
    bool ok = s && strstr(s, text);
    free(s);
    return ok;
}

/* Fichiers dont le nom contient ce motif, dans le dossier et ses jours (tampons, attente…). */
static int pa_count(const char *dir, const char *motif)
{
    int n = 0;
    DIR *d = opendir(dir);
    for (const struct dirent *f; d && (f = readdir(d));) {
        char p[1200];
        struct stat sb;
        if (!strcmp(f->d_name, ".") || !strcmp(f->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, f->d_name);
        if (stat(p, &sb) == 0 && S_ISDIR(sb.st_mode))
            n += pa_count(p, motif);
        else
            n += strstr(f->d_name, motif) != nullptr;
    }
    if (d) closedir(d);
    return n;
}

static int pa_left(const cl_env *e, const char *motif) { return pa_count(e->dir, motif); }

#define PA_OBS PA_JOUR "/" PA_BASE "_01S_MO.rnx"
#define PA_OBS2 PA_JOUR "/" PA_BASE "-2_01S_MO.rnx"
#define PA_SUIV PA_JOUR "/BASE00FRA_R_20263361600_01H_01S_MO.rnx"
#define PA_OBS3 PA_JOUR "/" PA_BASE "-3_01S_MO.rnx"

/* Horloge en retard de 7 jours, jamais dite sûre : le bon fichier d'il y a une semaine reste
 * intact ; l'heure venue, les trames gardées sont publiées à leur vraie date. */
static void c_heure_retard(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-retard", nullptr, ST_HORLOGE_NON_SYNCHRO), "retard : tâche démarrée");
    if (!e.t) return;
    char vieux[] = "20261125/BASE00FRA_R_20263291500_01H_01S_MO.rnx", p[1200];
    snprintf(p, sizeof p, "%s/20261125", e.dir);
    srx_mkdir_p(p);
    snprintf(p, sizeof p, "%s/%s", e.dir, vieux);
    C_CHECK(srx_write(p, "bon fichier\n", 12), "retard : fichier d'il y a une semaine");
    cl_task_ms = (CL_H1 + 60 - 7 * 86400) * 1000;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 19);
    C_CHECK(pa_has(&e, vieux, "bon fichier"), "retard : fichier de la semaine d'avant intact");
    C_CHECK(pa_left(&e, "_MO.rnx") == 1 && pa_left(&e, ".spool-") == 0, "retard : rien de daté, rien de publié");
    C_CHECK(has_text(&cl_log, "heure pas encore sûre"), "retard : dit au journal");
    /* Arrêt et relance du programme (même démarrage de la machine) : l'attente continue. */
    pa_end(&e, true);
    pa_task(&e);
    cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
    C_CHECK(pa_left(&e, ".attente-") == 1, "retard : trames en attente");
    cl_task_ms = (CL_H1 + 60) * 1000;
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_feed(&e, CL_H1 + 25, CL_H1 + 29);
    C_CHECK(pa_left(&e, ".attente-") == 0, "retard : attente vidée");
    pa_end(&e, false);
    C_CHECK(pa_has(&e, vieux, "bon fichier"), "retard : fichier de la semaine d'avant toujours intact");
    C_CHECK(pa_epochs(&e, PA_OBS) == 20, "retard : les 20 époques à leur vraie date");
    C_CHECK(pa_left(&e, "_MO.rnx") == 2, "retard : un seul nouveau fichier");
    cl_stop(&e);
}

/* Éphémérides de `want` satellites d'une constellation, t0e à CL_H1. */
static void pa_eph_n(cl_env *e, gc_constellation sys, size_t want)
{
    size_t done = 0;
    for (uint8_t prn = 1; prn < 64 && done < want; prn++) {
        ge_kepler_eph k = {.sat = {sys, prn}, .sqrt_a = 5153.7, .e = 0.01, .i0 = 0.95};
        ge_epoch at = ge_epoch_from_unix_utc((double)CL_H1, ge_leap_global());
        k.toe = k.toc = at;
        uint8_t b[128], f[160];
        size_t n = 0, fn = 0;
        if (ge_eph_to_rtcm(&k, b, sizeof b, &n) != GC_OK || gc_encode_frame(b, n, f, sizeof f, &fn) != GC_OK) continue;
        C_CHECK(st_rinex_task_frame(e->t, f, fn) == 0, "éphéméride reçue");
        done++;
    }
    C_CHECK(done == want, "éphémérides codées");
    cl_spin(e, 20);
}

static void pa_eph(cl_env *e, gc_constellation sys) { pa_eph_n(e, sys, 6); }

/* Station sans serveur de temps : les éphémérides du flux confirment une horloge juste, jamais une
 * horloge en retard, même d'une semaine exactement. */
static void c_heure_ephemerides(void)
{
    static const gc_constellation sys[] = {GC_GPS, GC_GALILEO, GC_BEIDOU};
    static const int late_d[] = {7, 14, 5, -7};
    for (size_t s = 0; s < 3; s++) {
        cl_env e;
        C_CHECK(pa_start(&e, "pa-eph", nullptr, ST_HORLOGE_NON_SYNCHRO), "éphémérides : tâche démarrée");
        if (!e.t) return;
        for (size_t k = 0; k < sizeof late_d / sizeof *late_d; k++) {
            cl_task_ms = (CL_H1 + 60 - late_d[k] * 86400) * 1000;
            pa_eph(&e, sys[s]);
            cl_feed(&e, CL_H1 + 10 + (int64_t)k, CL_H1 + 10 + (int64_t)k);
            C_CHECK(pa_left(&e, ".spool-") == 0, "éphémérides : horloge fausse jamais confirmée");
        }
        cl_task_ms = (CL_H1 + 60) * 1000;
        pa_eph(&e, sys[s]);
        cl_feed(&e, CL_H1 + 14, CL_H1 + 19);
        pa_end(&e, false);
        C_CHECK(pa_epochs(&e, PA_OBS) == 10, "éphémérides : horloge juste confirmée, tout est publié");
        cl_stop(&e);
    }
}

/* Trames d'un démarrage précédent, sans heure : rangées à part, jamais publiées en RINEX. */
static void c_heure_inconnue(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-inconnue", nullptr, ST_HORLOGE_SYNCHRO), "inconnue : tâche démarrée");
    if (!e.t) return;
    char p[1200];
    snprintf(p, sizeof p, "%s/.attente-0123abcd.rtcm", e.dir);
    C_CHECK(srx_write(p, "ancien", 6), "inconnue : reste écrit");
    cl_feed(&e, CL_H1 + 10, CL_H1 + 12);
    C_CHECK(pa_has(&e, PA_JOUR "/heure-inconnue-0123abcd.rtcm3", "ancien") && pa_left(&e, ".attente-") == 0,
            "inconnue : rangé dans le jour");
    C_CHECK(has_text(&cl_log, "impossibles à dater"), "inconnue : dit au journal");
    cl_stop(&e);
}

/* Heure déjà publiée, tampon effacé : la suite va à côté, le premier fichier reste. */
static void c_jamais_remplace(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-garde", nullptr, ST_HORLOGE_SYNCHRO), "jamais remplacé : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 7, "jamais remplacé : premier fichier publié");
    pa_task(&e);
    cl_feed(&e, CL_H1 + 30, CL_H1 + 33);
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 7, "jamais remplacé : premier fichier intact");
    C_CHECK(pa_epochs(&e, PA_OBS2) == 4, "jamais remplacé : la suite à côté");
    C_CHECK(has_text(&cl_log, "partie 2 : fichiers « -2 »"), "jamais remplacé : dit au journal");
    pa_task(&e);
    cl_feed(&e, CL_H1 + 40, CL_H1 + 41);
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 7 && pa_epochs(&e, PA_OBS2) == 4 && pa_epochs(&e, PA_OBS3) == 2,
            "jamais remplacé : troisième partie");
    C_CHECK(pa_left(&e, ".spool-") == 0, "jamais remplacé : aucun tampon laissé");
    cl_stop(&e);
}

/* Le numéro de station change dans le flux : deux parties publiées et envoyées, puis la période
 * suivante reprend son nom ordinaire. */
static void c_numero_flux(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-numero", "depot:base", ST_HORLOGE_SYNCHRO), "numéro : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    cl_id = 5;
    cl_feed(&e, CL_H1 + 17, CL_H1 + 21);
    C_CHECK(pa_epochs(&e, PA_OBS) == 7, "numéro : première partie publiée sans attendre");
    cl_task_ms = (CL_H1 + 3600 + 5) * 1000;
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
    C_CHECK(e.st.closures == 2 && e.st.failed_closures == 0 && !e.st.last_error, "numéro : deux clôtures réussies");
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 7 && pa_epochs(&e, PA_OBS2) == 5, "numéro : les deux parties publiées");
    C_CHECK(pa_epochs(&e, PA_JOUR "/BASE00FRA_R_20263361600_01H_01S_MO.rnx") == 3, "numéro : période suivante");
    C_CHECK(pa_left(&e, ".spool-") == 0, "numéro : aucun tampon laissé");
    char p[1200];
    size_t n = 0;
    snprintf(p, sizeof p, "%s/rclone.log", e.depot);
    char *log = srx_slurp(p, &n);
    C_CHECK(log && strstr(log, PA_BASE "_01S_MO.rnx") && strstr(log, PA_BASE "-2_01S_MO.rnx"),
            "numéro : les deux parties envoyées");
    free(log);
    C_CHECK(has_text(&cl_log, "numéro de station du flux changé (0, puis 5)"), "numéro : dit au journal");
    cl_stop(&e);
}

/* Numéro changé pendant un arrêt du programme, puis aller et retour pendant un envoi lent. */
static void c_numero_reprise(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-reprise", nullptr, ST_HORLOGE_SYNCHRO), "numéro, relance : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    pa_end(&e, true);
    cl_id = 5;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
    pa_end(&e, true);
    /* Même numéro : la deuxième partie continue. */
    pa_task(&e);
    cl_feed(&e, CL_H1 + 25, CL_H1 + 27);
    cl_task_ms = (CL_H1 + 3600 + 5) * 1000;
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
    C_CHECK(st_rinex_task_retry_now(e.t), "numéro, relance : reprise demandée");
    cl_spin(&e, 20);
    C_CHECK(pa_epochs(&e, PA_OBS) == 7 && pa_epochs(&e, PA_OBS2) == 8, "numéro, relance : deux parties publiées");
    C_CHECK(e.st.recoveries == 1 && e.st.failed_recoveries == 0, "numéro, relance : une reprise réussie");
    cl_stop(&e);

    C_CHECK(pa_start(&e, "pa-lent", "depot:base", ST_HORLOGE_SYNCHRO), "numéro, envoi lent : tâche démarrée");
    if (!e.t) return;
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "sleep 1\n", 8), "numéro, envoi lent : doublure lente");
    cl_frames v = {0};
    for (int k = 0; k < 3; k++) {
        cl_id = k == 1 ? 5 : 0;
        cl_task_ms += 5000;
        cl_epochs(&e.w, CL_H1 + 10 + 5 * k, CL_H1 + 13 + 5 * k, &v);
        for (size_t i = 0; i < v.count; i++) C_CHECK(st_rinex_task_frame(e.t, v.f[i], v.n[i]) == 0, "trame reçue");
        cl_frames_free(&v);
        for (int i = 0; i < 20; i++) cl_turn(e.b);
    }
    cl_spin(&e, 20);
    cl_task_ms = (CL_H1 + 3600 + 5) * 1000;
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
    (void)st_rinex_task_retry_now(e.t);
    cl_spin(&e, 20);
    C_CHECK(pa_epochs(&e, PA_OBS) == 4 && pa_epochs(&e, PA_OBS2) == 4 && pa_epochs(&e, PA_OBS3) == 4,
            "numéro, envoi lent : trois parties publiées");
    cl_stop(&e);
}

/* Deux bases mêlées trame par trame : pas une partie par trame, le tampon reste. */
static void c_numero_mele(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-mele", nullptr, ST_HORLOGE_SYNCHRO), "numéros mêlés : tâche démarrée");
    if (!e.t) return;
    for (int k = 0; k < 10; k++) {
        cl_id = k % 2 ? 5 : 0;
        cl_feed(&e, CL_H1 + 10 + k, CL_H1 + 10 + k);
    }
    pa_end(&e, false);
    C_CHECK(has_text(&cl_log, "mêlés dans le flux") && pa_left(&e, "_MO.rnx") <= 2 && pa_left(&e, ".rtcm") == 1,
            "numéros mêlés : dit au journal, tampon gardé");
    cl_stop(&e);
}

/* Antenne changée pendant l'heure : chaque partie garde la sienne. Position seule corrigée : un
 * seul fichier, avec la dernière position. */
static void c_antenne(void)
{
    char a1[] = "ANT_UN          NONE", a2[] = "ANT_DEUX        NONE", rec[] = "RECEPTEUR";
    st_station_rewrite s1 = {.antenna = a1, .receiver = rec, .has_antenna_height = true, .antenna_height_m = 0.5,
                             .has_ecef = true, .ecef = {4201000, 168000, 4780000}};
    st_station_rewrite s2 = s1, s3 = s1;
    s2.antenna = a2;
    s3.antenna_height_m = 1.25;
    for (int k = 0; k < 2; k++) {
        cl_env e;
        C_CHECK(pa_start(&e, "pa-antenne", nullptr, ST_HORLOGE_SYNCHRO), "antenne : tâche démarrée");
        if (!e.t) return;
        pa_end(&e, true);
        e.c.station = &s1;
        pa_task(&e);
        cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
        pa_end(&e, true);
        e.c.station = k ? &s3 : &s2;
        pa_task(&e);
        cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
        cl_task_ms = (CL_H1 + 3600 + 5) * 1000;
        cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
        (void)st_rinex_task_retry_now(e.t);
        cl_spin(&e, 20);
        C_CHECK(pa_epochs(&e, PA_OBS) == 7 && pa_epochs(&e, PA_OBS2) == 5, "antenne : deux parties publiées");
        C_CHECK(pa_has(&e, PA_OBS, "ANT_UN ") && pa_has(&e, PA_OBS, "        0.5000 "),
                "antenne : la première garde l'ancienne");
        C_CHECK(pa_has(&e, PA_OBS2, k ? "        1.2500 " : "ANT_DEUX "), "antenne : la seconde a la nouvelle");
        C_CHECK(pa_left(&e, ".spool-") == pa_left(&e, ".spool-1796227200"), "antenne : tampons publiés effacés");
        cl_stop(&e);
    }
    cl_env e;
    C_CHECK(pa_start(&e, "pa-position", nullptr, ST_HORLOGE_SYNCHRO), "position : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    e.c.station = &s1;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    pa_end(&e, true);
    s3 = s1;
    s3.ecef[0] = 4202000;
    e.c.station = &s3;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 12 && pa_epochs(&e, PA_OBS2) == -1 && pa_has(&e, PA_OBS, "4202000.0000"),
            "position : un seul fichier, dernière position");
    cl_stop(&e);
}

/* Attente jamais datée d'un démarrage à l'autre : 512 Mio pour tous ses fichiers, les plus anciens
 * effacés d'abord (fichiers creux ici). */
static void c_attente_limite(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-limite", nullptr, ST_HORLOGE_NON_SYNCHRO), "limite : tâche démarrée");
    if (!e.t) return;
    char p[1200];
    for (int k = 0; k < 5; k++) {
        /* Le nom ne suit pas l'âge : le plus ancien est le 4, puis le 3… */
        snprintf(p, sizeof p, "%s/.attente-0000000%d.rtcm", e.dir, k);
        FILE *f = fopen(p, "wb");
        if (f) fclose(f);
        C_CHECK(truncate(p, 200 * 1024 * 1024) == 0, "limite : ancien fichier");
        C_CHECK(utimensat(AT_FDCWD, p, (struct timespec[2]){{1700000000 - k, 0}, {1700000000 - k, 0}}, 0) == 0,
                "limite : date de l'ancien fichier");
    }
    cl_feed(&e, CL_H1 + 10, CL_H1 + 12);
    C_CHECK(pa_left(&e, ".attente-") == 3 && pa_left(&e, ".attente-00000000") == 1 &&
                pa_left(&e, ".attente-00000001") == 1,
            "limite : les plus anciens effacés, les plus récents gardés");
    C_CHECK(has_text(&cl_log, "attente pleine"), "limite : dit au journal");
    C_CHECK(!e.st.last_error, "limite : trames de ce démarrage gardées");
    cl_stop(&e);
}

/* Trames relues : datées par leur âge. Reçues il y a cinq jours, sans l'âge elles iraient à la même
 * heure de la semaine suivante, plus proche de l'horloge. */
static void c_attente_age(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-age", nullptr, ST_HORLOGE_NON_SYNCHRO), "âge : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    st_attente a;
    C_CHECK(st_attente_open(&a, e.dir) == 0, "âge : attente ouverte");
    cl_frames v = {0};
    cl_epochs(&e.w, CL_H1 + 10, CL_H1 + 19, &v);
    for (size_t k = 0; k < v.count; k++)
        C_CHECK(st_attente_put(&a, v.f[k], v.n[k], st_mono_ms() - 5 * 86400000LL, false) == 0, "âge : trame gardée");
    cl_frames_free(&v);
    st_attente_close(&a, nullptr);
    cl_task_ms = (CL_H1 + 15 + 5 * 86400) * 1000;
    pa_etat = ST_HORLOGE_SYNCHRO;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 20, CL_H1 + 20); /* une trame, pour que l'heure soit regardée */
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) >= 9, "âge : époques au jour de leur réception");
    cl_stop(&e);
}

/* Trois satellites ne suffisent pas à confirmer l'heure ; le quatrième, si. */
static void c_heure_quatre(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-quatre", nullptr, ST_HORLOGE_NON_SYNCHRO), "quatre satellites : tâche démarrée");
    if (!e.t) return;
    pa_eph_n(&e, GC_GPS, 3);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 11);
    C_CHECK(pa_left(&e, ".attente-") == 1 && pa_left(&e, ".spool-") == 0, "quatre satellites : trois, pas assez");
    pa_eph_n(&e, GC_GPS, 4);
    cl_feed(&e, CL_H1 + 12, CL_H1 + 13);
    C_CHECK(pa_left(&e, ".attente-") == 0 && pa_left(&e, ".spool-") == 1, "quatre satellites : heure sûre");
    cl_stop(&e);
}

/* Il ne reste de l'heure publiée que la navigation : elle n'est pas remplacée non plus. */
static void c_navigation_seule(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-nav", nullptr, ST_HORLOGE_SYNCHRO), "navigation seule : tâche démarrée");
    if (!e.t) return;
    char p[1200];
    snprintf(p, sizeof p, "%s/" PA_JOUR, e.dir);
    srx_mkdir_p(p);
    snprintf(p, sizeof p, "%s/" PA_JOUR "/" PA_BASE "_MN.rnx", e.dir);
    C_CHECK(srx_write(p, "navigation\n", 11), "navigation seule : fichier publié");
    pa_eph(&e, GC_GPS);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 13);
    pa_end(&e, false);
    C_CHECK(pa_has(&e, PA_JOUR "/" PA_BASE "_MN.rnx", "navigation"), "navigation seule : fichier intact");
    C_CHECK(pa_epochs(&e, PA_OBS2) == 4 && pa_epochs(&e, PA_OBS) == -1, "navigation seule : la suite à côté");
    cl_stop(&e);
}

/* Trames envoyées d'un coup, sans tour de boucle, sous le numéro de station `id`. */
static void pa_push(cl_env *e, uint16_t id, int64_t from, int64_t to)
{
    cl_frames v = {0};
    cl_id = id;
    cl_epochs(&e->w, from, to, &v);
    for (size_t k = 0; k < v.count; k++) C_CHECK(st_rinex_task_frame(e->t, v.f[k], v.n[k]) == 0, "trame reçue");
    cl_frames_free(&v);
}

/* Numéro changé à la première époque de l'heure suivante, ou juste avant elle : la partie d'avant, vide
 * ou encore en publication, ne met pas la sortie en erreur. */
static void c_numero_heure_pile(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-pile", nullptr, ST_HORLOGE_SYNCHRO), "heure pile : tâche démarrée");
    if (!e.t) return;
    cl_task_ms = (CL_H1 + 3595) * 1000;
    cl_feed(&e, CL_H1 + 3590, CL_H1 + 3599);
    cl_id = 5;
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3600);
    cl_feed(&e, CL_H1 + 3601, CL_H1 + 3604);
    C_CHECK(!e.st.last_error && !e.st.failed_closures && !e.st.last_failure.message, "heure pile : aucune erreur");
    C_CHECK(pa_left(&e, ".spool-") == 1, "heure pile : tampon vide effacé");
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 10 && pa_epochs(&e, PA_OBS2) == -1 && pa_epochs(&e, PA_SUIV) == 5,
            "heure pile : toutes les époques publiées");
    cl_stop(&e);

    C_CHECK(pa_start(&e, "pa-pile-lent", "depot:base", ST_HORLOGE_SYNCHRO), "juste avant l'heure : tâche démarrée");
    if (!e.t) return;
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "sleep 1\n", 8), "juste avant l'heure : doublure lente");
    cl_task_ms = (CL_H1 + 3595) * 1000;
    pa_push(&e, 0, CL_H1 + 3590, CL_H1 + 3596);
    pa_push(&e, 5, CL_H1 + 3597, CL_H1 + 3603);
    cl_spin(&e, 20);
    cl_spin(&e, 20); /* la reprise suit la première publication */
    C_CHECK(!e.st.last_error && !e.st.failed_closures && !e.st.last_failure.message,
            "juste avant l'heure : aucune erreur");
    C_CHECK(pa_epochs(&e, PA_OBS) == 7 && pa_epochs(&e, PA_OBS2) == 3,
            "juste avant l'heure : les deux parties publiées sans attendre le tour suivant");
    cl_stop(&e);
}

/* Toutes les 30 s : la partie d'après la coupure n'a rien à garder quand l'heure se ferme, elle est effacée
 * à sa clôture, sans erreur. */
static void c_partie_vide_cloture(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-vide-fin", nullptr, ST_HORLOGE_SYNCHRO), "partie vide close : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    e.c.interval_s = 30;
    pa_task(&e);
    cl_task_ms = (CL_H1 + 3595) * 1000;
    cl_feed(&e, CL_H1 + 3575, CL_H1 + 3595);
    cl_id = 5;
    cl_feed(&e, CL_H1 + 3596, CL_H1 + 3599);
    C_CHECK(pa_left(&e, "-2.rtcm") == 1, "partie vide close : partie ouverte");
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3615);
    C_CHECK(!e.st.last_error && !e.st.failed_closures && e.st.closures == 2, "partie vide close : sans erreur");
    C_CHECK(pa_left(&e, "-2.rtcm") == 0 && pa_left(&e, "_MO.rnx") == 1, "partie vide close : tampon effacé");
    cl_stop(&e);
}

/* Partie sans rien à garder laissée par un arrêt : effacée par la reprise, sans erreur. */
static void c_partie_vide_reprise(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-vide", nullptr, ST_HORLOGE_SYNCHRO), "partie vide : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    e.c.interval_s = 30;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 25, CL_H1 + 45);
    cl_id = 5;
    cl_feed(&e, CL_H1 + 46, CL_H1 + 54); /* aucune époque à garder toutes les 30 s */
    pa_end(&e, true);
    C_CHECK(pa_left(&e, "-2.rtcm") == 1, "partie vide : tampon laissé par l'arrêt");
    cl_task_ms = (CL_H1 + 3605) * 1000;
    pa_task(&e);
    C_CHECK(pa_left(&e, ".spool-") == 0, "partie vide : tampon effacé par la reprise");
    C_CHECK(!e.st.last_error && !e.st.failed_recoveries && pa_left(&e, "_MO.rnx") == 1, "partie vide : sans erreur");
    cl_stop(&e);
}

/* Deux vrais changements de numéro restés dans la file pendant la reprise du démarrage : l'écart se
 * mesure à la réception, ce n'est pas un mélange. */
static void c_numero_file(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "pa-file", nullptr, ST_HORLOGE_SYNCHRO), "numéros en file : tâche démarrée");
    if (!e.t) return;
    for (int k = 0; k < 3; k++) {
        cl_task_ms += 5000;
        pa_push(&e, k == 1 ? 5 : 0, CL_H1 + 10 + 5 * k, CL_H1 + 13 + 5 * k);
    }
    cl_spin(&e, 20);
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
    (void)st_rinex_task_retry_now(e.t);
    cl_spin(&e, 20);
    C_CHECK(!has_text(&cl_log, "mêlés dans le flux"), "numéros en file : pas pris pour un mélange");
    C_CHECK(pa_epochs(&e, PA_OBS) == 4 && pa_epochs(&e, PA_OBS2) == 4 && pa_epochs(&e, PA_OBS3) == 4,
            "numéros en file : trois parties publiées");
    cl_stop(&e);
}

/* Tâche relancée avec une autre antenne, sur le même dossier. */
static void pa_antenna(cl_env *e, const st_station_rewrite *s)
{
    pa_end(e, true);
    e->c.station = s;
    pa_task(e);
}

/* Antenne déclarée en cours d'heure, puis changée ; antenne changée pendant l'attente de l'heure. */
static void c_antenne_attente(void)
{
    char a1[] = "ANT_UN          NONE", a2[] = "ANT_DEUX        NONE";
    st_station_rewrite s1 = {.antenna = a1}, s2 = {.antenna = a2};
    cl_env e;
    C_CHECK(pa_start(&e, "pa-ant-tard", nullptr, ST_HORLOGE_SYNCHRO), "antenne tardive : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 13);
    pa_antenna(&e, &s1);
    cl_feed(&e, CL_H1 + 15, CL_H1 + 19);
    pa_antenna(&e, &s2);
    cl_feed(&e, CL_H1 + 20, CL_H1 + 27);
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
    (void)st_rinex_task_retry_now(e.t);
    cl_spin(&e, 20);
    C_CHECK(pa_epochs(&e, PA_OBS) == 9 && pa_has(&e, PA_OBS, "ANT_UN "), "antenne tardive : première partie");
    C_CHECK(pa_epochs(&e, PA_OBS2) == 8 && pa_has(&e, PA_OBS2, "ANT_DEUX "), "antenne tardive : seconde partie");
    cl_stop(&e);

    /* k = 0 : la dernière tâche a reçu des trames avant l'heure sûre ; 1 : aucune, l'antenne d'après l'attente
     * est celle qu'elle déclare ; 2 : arrêt au milieu de la relecture, l'antenne lue n'est pas oubliée. */
    for (int k = 0; k < 3; k++) {
        C_CHECK(pa_start(&e, "pa-ant-attente", nullptr, ST_HORLOGE_NON_SYNCHRO), "antenne, attente : tâche démarrée");
        if (!e.t) return;
        pa_antenna(&e, &s1);
        cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
        if (k == 2) {
            st_attente a;
            uint8_t b[ST_ATTENTE_TRAME_MAX];
            size_t n;
            int64_t ms;
            bool ant;
            pa_end(&e, true);
            C_CHECK(st_attente_resume(&a, e.dir) && st_attente_next(&a, b, &n, &ms, &ant) && ant &&
                        st_attente_next(&a, b, &n, &ms, &ant) && !ant,
                    "antenne, attente : antenne puis trame");
            st_attente_mark(&a);
            st_attente_close(&a, nullptr);
            pa_task(&e);
        }
        pa_antenna(&e, &s2);
        if (k != 1) cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
        C_CHECK(pa_left(&e, ".attente-") == 1 && pa_left(&e, ".spool-") == 0, "antenne, attente : rien de daté");
        pa_etat = ST_HORLOGE_SYNCHRO;
        cl_feed(&e, CL_H1 + 25, CL_H1 + 26);
        cl_feed(&e, CL_H1 + 27, CL_H1 + 28);
        pa_end(&e, false);
        C_CHECK(pa_epochs(&e, PA_OBS) == 7,
                "antenne, attente : première partie entière");
        C_CHECK(pa_has(&e, PA_OBS, "ANT_UN ") && !pa_has(&e, PA_OBS, "ANT_DEUX "),
                "antenne, attente : la première garde l'ancienne");
        C_CHECK(pa_epochs(&e, PA_OBS2) == (k == 1 ? 4 : 9) && pa_has(&e, PA_OBS2, "ANT_DEUX "),
                "antenne, attente : la seconde a la nouvelle");
        C_CHECK(pa_left(&e, "_MO.rnx") == 2 && pa_left(&e, ".spool-") == 0 && pa_left(&e, ".attente-") == 0,
                "antenne, attente : rien d'autre");
        cl_stop(&e);
    }
}

static void c_parties(void)
{
    c_attente_limite();
    c_attente_age();
    c_heure_quatre();
    c_navigation_seule();
    c_numero_heure_pile();
    c_partie_vide_cloture();
    c_partie_vide_reprise();
    c_numero_file();
    c_antenne_attente();
    c_heure_retard();
    c_heure_ephemerides();
    c_heure_inconnue();
    c_jamais_remplace();
    c_numero_flux();
    c_numero_reprise();
    c_numero_mele();
    c_antenne();
    cl_id = 0;
}

static void c_cloture(void)
{
    st_rinex_set_logger(cl_logger);
    C_CHECK(!strcmp(st_rinex_phase_name(ST_RXP_REPRISE), "reprise") &&
                !strcmp(st_rinex_phase_name(ST_RXP_NETTOYAGE), "nettoyage") &&
                !strcmp(st_rinex_phase_name(ST_RXP_OCCUPEE), "occupee") && !st_rinex_phase_name(ST_RXP_COUNT) &&
                !st_rinex_phase_name(ST_RXP_NONE),
            "noms des étapes");
    c_cloture_ok();
    c_cloture_fin();
    c_cloture_snapshot();
    c_cloture_publication();
    c_cloture_envoi();
    c_reessai_envoi();
    c_cloture_nettoyage();
    c_cloture_occupee();
    c_cloture_reprise();
    c_purge_publication();
    c_parties();
    st_rinex_set_logger(nullptr);
    ge_ds_free(&cl_log);
}

void run_c_specific(void)
{
    c_loops();
    c_rclone();
    c_texts();
    c_push();
    c_tick();
    c_cloture();
}
