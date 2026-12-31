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
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/resource.h>
#include <sys/xattr.h>
#include <time.h>

#include <event2/event.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sim.h"

#include "../src/st_attente.h"
#include "srx_th.h"
#include "station/st_etats.h"
#include "station/st_files.h"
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
/* Place du disque simulée et tour de la tâche (0 : 60 s), changés par les essais du disque plein. */
static bool (*cl_low)(void *, const char *);
static uint32_t cl_flush;
static int64_t (*cl_mono)(void *); /* horloge monotone des tâches de pa_task */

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
static int pa_count(const char *dir, const char *motif);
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

/* Place accordée par l'essai aux gros fichiers. */
static bool (*cl_place)(void *arg, uint64_t octets);
static void (*cl_jours)(void *arg);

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
                               .keep_days = cl_keep, .marker = "BASE00FRA", .push = push, .place = cl_place, .jours = cl_jours};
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
                            .mono = step ? cl_step_clock : nullptr, .flush_ms = cl_flush, .low_space = cl_low};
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

#define PA_JOUR "20261202"
#define PA_BASE "BASE00FRA_R_20263361500_01H"
#define PA_OBS PA_JOUR "/" PA_BASE "_01S_MO.rnx"

static char *pa_read(const cl_env *e, const char *rel)
{
    char p[1200];
    size_t n = 0;
    snprintf(p, sizeof p, "%s/%s", e->dir, rel);
    return srx_slurp(p, &n);
}

/* Toutes les époques ont-elles le même nombre de satellites (aucune n'est coupée) ? */
static bool pa_whole(const cl_env *e, const char *rel)
{
    char *s = pa_read(e, rel);
    int was = 0;
    bool ok = s != nullptr;
    for (const char *p = s; ok && (p = strstr(p, "\n> ")) != nullptr; p++) {
        int flag = 0, sats = 0;
        ok = sscanf(p, "\n> %*d %*d %*d %*d %*d %*f %d %d", &flag, &sats) == 2 && sats > 0 && (!was || sats == was);
        was = sats;
    }
    free(s);
    return ok && was;
}

/* ==== Disque plein, envois en panne ========================================================= */
static bool there(const char *fmt, const char *dir, const char *name)
{
    char p[1200];
    struct stat sb;
    snprintf(p, sizeof p, fmt, dir, name);
    return lstat(p, &sb) == 0;
}

static void put(const char *dir, const char *day, const char *name)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", dir, day);
    srx_mkdir_p(p);
    snprintf(p, sizeof p, "%s/%s/%s", dir, day, name);
    C_CHECK(srx_write(p, "contenu", 7), "fichier d'essai écrit");
}

static size_t count(const char *s, const char *what)
{
    size_t n = 0;
    for (; s && (s = strstr(s, what)) != nullptr; s += strlen(what)) n++;
    return n;
}

/* Tampon impossible à ouvrir (un dossier à sa place, comme un disque plein) au début de deux heures de
 * suite : le vieux jour est purgé quand même. L'obstacle levé, l'enregistrement reprend dans l'heure
 * en cours, au contrôle d'une minute, sans attendre l'heure suivante. */
static void c_ouverture_impossible(void)
{
    cl_keep = 30;
    cl_env e;
    bool ok = cl_start(&e, "cl-ouv", nullptr, false, nullptr);
    cl_keep = 3650;
    C_CHECK(ok, "ouverture : tâche démarrée");
    if (!e.t) return;
    ge_ds a = {0}, b = {0};
    st_rinex_spool_path(&e.c, CL_H1 - 3600, &a);
    st_rinex_spool_path(&e.c, CL_H1, &b);
    if (a.s) srx_mkdir_p(a.s);
    if (b.s) srx_mkdir_p(b.s);
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    C_CHECK(!strcmp(e.st.state, "error") && e.st.last_failure.phase == ST_RXP_TAMPON, "ouverture : tampon refusé");
    put(e.dir, "20261001", "vieux.rnx");
    cl_feed(&e, CL_H1, CL_H1 + 2);
    C_CHECK(!strcmp(e.st.state, "error"), "ouverture : heure suivante refusée aussi");
    C_CHECK(!there("%s/%s", e.dir, "20261001"), "ouverture en échec : le vieux jour est purgé quand même");
    C_CHECK(b.s && rmdir(b.s) == 0, "ouverture : obstacle levé");
    cl_feed(&e, CL_H1 + 3, CL_H1 + 6);
    C_CHECK(b.s && !there("%s%s", b.s, ""), "ouverture : pas de nouvel essai avant une minute");
    cl_task_ms = (CL_H1 + 70) * 1000;
    cl_feed(&e, CL_H1 + 65, CL_H1 + 75);
    struct stat sb = {0};
    C_CHECK(b.s && lstat(b.s, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_size > 0, "tampon rouvert dans la même heure");
    C_CHECK(!strcmp(e.st.state, "writing") && !e.st.last_error, "tampon rouvert : état remis à l'écriture");
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed(&e, CL_H1 + 3598, CL_H1 + 3602);
    ge_ds n = {0};
    st_rinex_obs_file_name(&e.c, CL_H1, &n);
    char p[1200];
    snprintf(p, sizeof p, "%s/20261202/%s", e.dir, n.s ? n.s : "");
    size_t len = 0;
    char *t = srx_slurp(p, &len);
    /* 15:00:06 UTC (dernière époque reçue avant le nouvel essai) : 15:00:24 en temps GPS (18 s). */
    const char *first = t ? strstr(t, "\n> 2026 12 02 ") : nullptr;
    C_CHECK(e.st.last_closure.ok && first && !strncmp(first, "\n> 2026 12 02 15 00 24.0", 24) &&
                strstr(t, "\n> 2026 12 02 15 01 23.0"),
            "heure publiée à partir de la réouverture, dernière époque entière reçue comprise");
    C_CHECK(pa_whole(&e, PA_OBS), "heure rouverte : aucune époque coupée");
    free(t);
    ge_ds_free(&n);
    ge_ds_free(&a);
    ge_ds_free(&b);
    cl_stop(&e);
}

/* Journal des envois plein : il tourne, l'envoi réussi reste réussi et le tampon part ; journal
 * impossible à écrire : pareil, la raison est au journal du programme. */
static void c_journal_envois_plein(void)
{
    static const char L[] = "{\"at_utc\":\"2026-12-01T00:00:00Z\",\"file\":\"x\","
                            "\"to\":\"y\",\"ok\":true,\"error\":null}\n";
    for (int cas = 0; cas < 2; cas++) {
        cl_env e;
        C_CHECK(cl_start(&e, "cl-jpl", "depot:base", true, nullptr), "journal plein : tâche démarrée");
        if (!e.t) return;
        ge_ds_free(&cl_log);
        char p[700];
        snprintf(p, sizeof p, "%s/push.jsonl", e.dir);
        size_t w = 0;
        if (cas) {
            srx_mkdir_p(p);
        } else {
            FILE *f = fopen(p, "wb");
            for (; f && w + sizeof L - 1 <= 8u * 1024 * 1024; w += sizeof L - 1) fwrite(L, 1, sizeof L - 1, f);
            if (f) fclose(f);
        }
        cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
        cl_feed(&e, CL_H1, CL_H1 + 2);
        ge_ds sp = {0};
        st_rinex_spool_path(&e.c, CL_H1 - 3600, &sp);
        C_CHECK(e.st.closures == 1 && e.st.failed_closures == 0 && !e.st.last_error,
                cas ? "journal impossible : envoi réussi, clôture réussie"
                    : "journal plein : envoi réussi, clôture réussie");
        C_CHECK(sp.s && !there("%s%s", sp.s, ""), "journal plein ou impossible : tampon effacé après l'envoi");
        struct stat sb = {0};
        if (cas) {
            C_CHECK(has_text(&cl_log, "warn|") && has_text(&cl_log, "journal d'envoi indisponible"),
                    "journal impossible : dit au journal du programme");
        } else {
            size_t n = 0;
            char *j = srx_slurp(p, &n);
            C_CHECK(j && n < 4096 && count(j, "\"ok\":true") >= 1 && !strstr(j, "\"ok\":false"),
                    "journal plein : nouveau journal, envoi noté");
            free(j);
            snprintf(p, sizeof p, "%s/push.jsonl.1", e.dir);
            C_CHECK(stat(p, &sb) == 0 && (size_t)sb.st_size == w, "journal plein : l'ancien gardé en push.jsonl.1");
        }
        ge_ds_free(&sp);
        cl_stop(&e);
    }
}

/* Dépôt en panne : la reprise renvoie le fichier déjà publié sans le réécrire (même inode), en espaçant
 * ses essais ; fichier effacé à la main : il est refait. */
static void c_reprise_espacee(void)
{
    cl_flush = 20;
    cl_env e;
    bool ok = cl_start(&e, "cl-esp", "depot:base", false, "fail base\n");
    cl_flush = 0;
    C_CHECK(ok, "reprise espacée : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 - 4, CL_H1 + 2);
    ge_ds n = {0};
    st_rinex_obs_file_name(&e.c, CL_H1 - 3600, &n);
    char p[1200];
    snprintf(p, sizeof p, "%s/20261202/%s", e.dir, n.s ? n.s : "");
    ge_ds_free(&n);
    struct stat a = {0}, b = {0};
    C_CHECK(stat(p, &a) == 0 && e.st.failed_closures == 1, "reprise espacée : fichier publié, envoi en échec");
    cl_spin(&e, 1500); /* environ 75 tours : sans espacement, une reprise tous les deux tours */
    C_CHECK(e.st.recoveries >= 2 && e.st.failed_recoveries == e.st.recoveries, "reprise espacée : essais refaits");
    if (e.st.recoveries > 8) fprintf(stderr, "reprises : %llu\n", (unsigned long long)e.st.recoveries);
    C_CHECK(e.st.recoveries <= 8, "dépôt en panne : essais de plus en plus espacés");
    C_CHECK(stat(p, &b) == 0 && a.st_ino == b.st_ino && a.st_mtim.tv_sec == b.st_mtim.tv_sec &&
                a.st_mtim.tv_nsec == b.st_mtim.tv_nsec,
            "dépôt en panne : fichier déjà publié jamais réécrit");
    uint64_t before = e.st.recoveries;
    C_CHECK(unlink(p) == 0 && st_rinex_task_retry_now(e.t), "reprise espacée : fichier effacé, « Réessayer »");
    for (int k = 0; k < 5000 && e.st.recoveries == before; k++) cl_turn(e.b);
    C_CHECK(stat(p, &b) == 0, "fichier effacé : refait depuis le tampon");
    char q[700];
    snprintf(q, sizeof q, "%s/ctl", e.depot);
    C_CHECK(srx_write(q, "", 0) && st_rinex_task_retry_now(e.t), "reprise espacée : dépôt revenu");
    for (int k = 0; k < 5000 && e.st.failed_recoveries == e.st.recoveries; k++) cl_turn(e.b);
    size_t la = 0, lb = 0;
    char *ta = srx_slurp(p, &la);
    snprintf(q, sizeof q, "%s/depot/base/20261202%s", e.depot, strrchr(p, '/'));
    char *tb = srx_slurp(q, &lb);
    C_CHECK(e.st.last_recovery.ok && ta && tb && la && la == lb && !memcmp(ta, tb, la),
            "dépôt revenu : le fichier publié est arrivé tel quel");
    free(ta);
    free(tb);
    cl_stop(&e);
}

/* Place simulée : insuffisante tant que le dossier `low_until` existe (nullptr : toujours). */
static bool low_on;
static const char *low_until;
static bool low_sim(void *arg, const char *dir)
{
    (void)arg;
    return low_on && (!low_until || there("%s/%s", dir, low_until));
}

/* Jours jamais envoyés, plus vieux que keep_days : gardés et signalés tant que la place le permet ; puis
 * effacés du plus ancien au plus récent, juste ce qu'il faut, fichiers nommés au journal. */
static void c_purge_jamais_envoye(void)
{
    const int64_t J1 = CL_H1 - 31 * 86400LL, J2 = J1 + 86400; /* 1er et 2 novembre 2026, 15 h */
    cl_keep = 1;
    cl_low = low_sim;
    low_on = false;
    low_until = nullptr;
    cl_env e;
    bool ok = cl_start(&e, "cl-jam", "depot:base", true, "fail base\n");
    cl_keep = 3650;
    cl_low = nullptr;
    C_CHECK(ok, "jamais envoyé : tâche démarrée");
    if (!e.t) return;
    ge_ds_free(&cl_log);
    ge_ds n1 = {0}, n2 = {0}, n3 = {0};
    st_rinex_obs_file_name(&e.c, J1, &n1);
    st_rinex_obs_file_name(&e.c, J2, &n2);
    st_rinex_obs_file_name(&e.c, J2 + 86400, &n3);
    char sp[64];
    put(e.dir, "20261101", n1.s);
    snprintf(sp, sizeof sp, ".spool-%lld.rtcm", (long long)J1);
    put(e.dir, "20261101", sp);
    put(e.dir, "20261102", n2.s);
    snprintf(sp, sizeof sp, ".spool-%lld.rtcm", (long long)J2);
    put(e.dir, "20261102", sp);
    put(e.dir, "20261103", n3.s); /* envoyé : son tampon a été effacé */
    cl_feed(&e, CL_H1 - 4, CL_H1 + 2);
    C_CHECK(!there("%s/%s", e.dir, "20261103"), "jour envoyé, trop vieux : purgé");
    C_CHECK(there("%s/%s", e.dir, "20261101") && there("%s/%s", e.dir, "20261102"),
            "jours jamais envoyés : gardés malgré leur âge");
    C_CHECK(count(cl_log.s, "2 jour(s) de plus de 1 jours gardé(s)") == 1, "jours jamais envoyés : dits une fois");
    low_on = true;
    low_until = "20261101";
    cl_task_ms = (CL_H1 + 80) * 1000;
    cl_feed(&e, CL_H1 + 75, CL_H1 + 78);
    C_CHECK(!there("%s/%s", e.dir, "20261101") && there("%s/%s", e.dir, "20261102"),
            "place insuffisante : le plus ancien effacé, pas plus que nécessaire");
    C_CHECK(has_text(&cl_log, "warn|[rinex] base/rinex : place insuffisante, jour 20261101 effacé ; 1 fichier(s) "
                              "jamais envoyé(s) au dépôt : ") && n1.s && has_text(&cl_log, n1.s) &&
                n2.s && !has_text(&cl_log, n2.s),
            "place insuffisante : jour et fichiers perdus nommés au journal");
    low_until = nullptr;
    cl_task_ms = (CL_H1 + 150) * 1000;
    cl_feed(&e, CL_H1 + 145, CL_H1 + 148);
    C_CHECK(!there("%s/%s", e.dir, "20261102") && there("%s/%s", e.dir, "20261202"),
            "place toujours insuffisante : le suivant effacé, le jour en cours jamais");
    low_on = false;
    ge_ds_free(&n1);
    ge_ds_free(&n2);
    ge_ds_free(&n3);
    cl_stop(&e);
}

/* Enregistrement en pause, faute de place (st_place.h) : la durée de conservation est toujours suivie, au
 * démarrage puis à chaque jour, et le reste n'est pas touché. */
static void c_pause_conservation(void)
{
    cl_keep = 1;
    cl_env e;
    bool ok = cl_start(&e, "cl-pause", nullptr, false, nullptr);
    cl_keep = 3650;
    C_CHECK(ok, "pause : tâche démarrée");
    if (!e.t) return;
    put(e.dir, "20261110", "a.rnx");
    put(e.dir, "20261201", "b.rnx");
    put(e.dir, "20261202", "c.rnx");
    cl_frames v = {0};
    cl_epochs(&e.w, CL_H1, CL_H1, &v);
    if (v.count) st_rinex_task_paused(e.t, v.f[0], v.n[0]);
    C_CHECK(v.count && !there("%s/%s", e.dir, "20261110"), "pause : jour au-delà de la durée effacé");
    C_CHECK(there("%s/%s", e.dir, "20261201") && there("%s/%s", e.dir, "20261202"), "pause : les autres jours restent");
    C_CHECK(!pa_count(e.dir, ".spool-"), "pause : rien d'enregistré");
    /* Même jour : rien de plus ; le lendemain, le jour suivant part à son tour. */
    cl_task_ms += 3600 * 1000;
    if (v.count) st_rinex_task_paused(e.t, v.f[0], v.n[0]);
    C_CHECK(there("%s/%s", e.dir, "20261201"), "pause : jour encore dans la durée gardé");
    cl_task_ms += 86400 * 1000;
    if (v.count) st_rinex_task_paused(e.t, v.f[0], v.n[0]);
    C_CHECK(!there("%s/%s", e.dir, "20261201") && there("%s/%s", e.dir, "20261202"), "pause au changement de jour : durée suivie");
    cl_frames_free(&v);
    cl_stop(&e);
}

/* Place insuffisante pour un gros fichier : remis, rien de perdu, puis fait. */
static _Atomic int pl_appels, pl_refus; /* pl_refus : numéro de l'appel à partir duquel la place manque ; 0 : jamais */
static bool pl_place(void *arg, uint64_t octets)
{
    (void)arg;
    if (octets <= 65536) return true; /* ouverture d'un tampon */
    int k = atomic_fetch_add(&pl_appels, 1) + 1, r = atomic_load(&pl_refus);
    return octets && (!r || k < r);
}

static void pl_regle(int refus)
{
    atomic_store(&pl_appels, 0);
    atomic_store(&pl_refus, refus);
}

/* Jours occupés, dits par la tâche dès qu'ils changent (st_place_occupe). */
static const st_rinex_task *pl_tache;
static unsigned pl_vus;
static char pl_jours[2][9];
static void pl_dire(void *arg)
{
    (void)arg;
    if (!pl_tache) return;
    (void)st_rinex_task_busy_days(pl_tache, pl_jours);
    pl_vus += !strcmp(pl_jours[0], "20261202") || !strcmp(pl_jours[1], "20261202");
}

static void c_fichier_remis(void)
{
    cl_jours = pl_dire;
    cl_place = pl_place;
    pl_regle(1);
    cl_env e;
    bool ok = cl_start(&e, "cl-remis", nullptr, false, nullptr);
    cl_place = nullptr;
    cl_jours = nullptr;
    C_CHECK(ok, "fichier remis : tâche démarrée");
    if (!e.t) return;
    pl_tache = e.t;
    cl_feed(&e, CL_H1 - 120, CL_H1 - 1);
    cl_feed(&e, CL_H1, CL_H1 + 3);
    C_CHECK(pa_count(e.dir, ".spool-") == 2 && !pa_count(e.dir, ".rnx") && !pa_count(e.dir, ".station-"),
            "place insuffisante à la clôture : tampon gardé, rien de publié");
    C_CHECK(!strcmp(e.st.state, "error") && e.st.last_error && strstr(e.st.last_error, ST_RINEX_SANS_PLACE) && !e.st.last_closure.ok,
            "place insuffisante : dite dans l'état");
    /* Elle manque au milieu du fichier. */
    pl_regle(2);
    C_CHECK(st_rinex_task_retry_now(e.t), "fichier remis : nouvel essai");
    cl_spin(&e, 60);
    C_CHECK(atomic_load(&pl_appels) >= 2 && pa_count(e.dir, ".spool-") == 2 && !pa_count(e.dir, ".rnx") && !pa_count(e.dir, ".station-"),
            "place épuisée pendant l'écriture : aucun morceau laissé, tampon gardé");
    /* La place revient. */
    pl_regle(0);
    C_CHECK(st_rinex_task_retry_now(e.t), "place revenue : nouvel essai");
    cl_spin(&e, 60);
    C_CHECK(pa_count(e.dir, ".spool-") == 1 && pa_count(e.dir, "1400_01H_01S_MO.rnx") == 1 && !strcmp(e.st.state, "writing") && !e.st.last_error,
            "place revenue : fichier publié, tampon effacé");
    C_CHECK(pl_vus >= 1 && !pl_jours[0][0] && !pl_jours[1][0], "jours occupés : dits au début du travail, puis rendus");
    pl_tache = nullptr;
    /* Pause qui dure plus que la période : le tampon est fermé et publié, sa place est rendue. */
    cl_frames v = {0};
    cl_epochs(&e.w, CL_H1 + 4, CL_H1 + 4, &v);
    cl_task_ms += 3600 * 1000;
    if (v.count) st_rinex_task_paused(e.t, v.f[0], v.n[0]);
    cl_spin(&e, 60);
    C_CHECK(!pa_count(e.dir, ".spool-") && pa_count(e.dir, "1500_01H_01S_MO.rnx") == 1, "période finie pendant la pause : fichier publié");
    /* Puis l'enregistrement reprend dans l'heure du moment. */
    cl_feed(&e, CL_H1 + 3605, CL_H1 + 3610);
    C_CHECK(pa_count(e.dir, ".spool-") == 1, "reprise après la pause");
    cl_frames_free(&v);
    cl_stop(&e);
}

/* Doublure qui attend tant que `<dépôt>/attente` existe, puis passe la main à $ST_FAUX_SUITE. */
static bool porte_ecrire(const char *p)
{
    static const char SH[] = "#!/bin/sh\n"
                             "while [ -e \"$FAUX_RCLONE_DIR/attente\" ]; do sleep 0.05; done\n"
                             "exec \"$ST_FAUX_SUITE\" \"$@\"\n";
    return srx_write(p, SH, sizeof SH - 1) && chmod(p, 0755) == 0;
}

/* Dépôt qui ne répond pas. */
static bool gate_start(cl_env *e, const char *nom)
{
    char rac[512], porte[600];
    srx_base(rac, sizeof rac, nom);
    snprintf(porte, sizeof porte, "%s/porte", rac);
    const char *f = getenv("ST_FAUX_RCLONE");
    char *faux = f ? st_strdup(f) : nullptr;
    if (!faux) return false;
    setenv("ST_FAUX_SUITE", faux, 1);
    setenv("ST_FAUX_RCLONE", porte, 1);
    cl_low = low_sim;
    low_on = false;
    bool ok = cl_start(e, nom, "depot:base", false, "fail base\n");
    cl_low = nullptr;
    setenv("ST_FAUX_RCLONE", faux, 1);
    free(faux);
    return ok && porte_ecrire(porte);
}

static void gate(cl_env *e, bool closed)
{
    char p[700];
    snprintf(p, sizeof p, "%s/attente", e->depot);
    if (closed)
        C_CHECK(srx_write(p, "", 0), "dépôt muet");
    else
        C_CHECK(unlink(p) == 0, "dépôt qui répond de nouveau");
}

/* Époques données sans attendre le calme (un envoi est tenu), puis tours de boucle jusqu'à `gone`. */
static void feed_until_gone(cl_env *e, int64_t from, int64_t to, const char *gone)
{
    cl_frames v = {0};
    cl_epochs(&e->w, from, to, &v);
    for (size_t k = 0; k < v.count; k++) C_CHECK(st_rinex_task_frame(e->t, v.f[k], v.n[k]) == 0, "trame reçue");
    cl_frames_free(&v);
    for (int k = 0; k < 500 && there("%s/%s", e->dir, gone); k++) cl_turn(e->b);
}

static void old_day(cl_env *e, const char *day, int64_t start)
{
    char sp[64];
    snprintf(sp, sizeof sp, ".spool-%lld.rtcm", (long long)start);
    put(e->dir, day, sp);
}

/* Envoi tenu par un dépôt qui ne répond pas : la place est faite quand même, au changement de jour
 * (avant d'ouvrir le nouveau fichier) puis au contrôle d'une minute, sans toucher au jour envoyé. */
static void c_purge_pendant_envoi(void)
{
    const int64_t minuit = 1796256000LL; /* 2026-12-03T00:00:00Z */
    const int64_t j1 = minuit - 32 * 86400LL, j2 = j1 + 86400;
    cl_h1 = minuit - 3600;
    cl_keep = 0;
    cl_env e;
    bool ok = gate_start(&e, "cl-tenu");
    cl_h1 = CL_H1;
    cl_keep = 3650;
    C_CHECK(ok, "envoi tenu : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, minuit - 3604, minuit - 3598);
    C_CHECK(e.st.failed_closures == 1, "envoi tenu : 22 h publiée, envoi en échec");
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "", 0), "consigne");
    old_day(&e, "20261101", j1);
    old_day(&e, "20261102", j2);
    gate(&e, true);
    uint64_t before = e.st.recoveries;
    C_CHECK(st_rinex_task_retry_now(e.t), "envoi tenu : reprise lancée");
    /* Les deux vieux tampons, illisibles, sont refusés ; l'envoi de 22 h reste en attente. */
    for (int k = 0; k < 5000 && e.st.recoveries < before + 2; k++) cl_turn(e.b);
    uint64_t failed = e.st.failed_recoveries;
    low_on = true;
    low_until = "20261101";
    cl_task_ms = (minuit + 1) * 1000;
    feed_until_gone(&e, minuit - 2, minuit + 2, "20261101");
    C_CHECK(!st_rinex_task_idle(e.t), "envoi tenu : toujours en cours au changement de jour");
    C_CHECK(!there("%s/%s", e.dir, "20261101") && there("%s/%s", e.dir, "20261102"),
            "envoi en cours au changement de jour : place faite sans attendre");
    low_until = "20261102";
    cl_task_ms = (minuit + 80) * 1000;
    feed_until_gone(&e, minuit + 75, minuit + 78, "20261102");
    C_CHECK(!st_rinex_task_idle(e.t), "envoi tenu : toujours en cours une minute après");
    C_CHECK(!there("%s/%s", e.dir, "20261102"), "envoi en cours, place insuffisante : jour effacé au contrôle suivant");
    low_until = nullptr;
    cl_task_ms = (minuit + 150) * 1000;
    feed_until_gone(&e, minuit + 145, minuit + 148, "20261202");
    C_CHECK(there("%s/%s", e.dir, "20261202"), "jour en cours d'envoi : jamais effacé pendant l'envoi");
    low_on = false;
    gate(&e, false);
    cl_spin(&e, 20);
    C_CHECK(e.st.last_recovery.ok && e.st.failed_recoveries == failed, "envoi tenu puis repris : réussi");
    cl_stop(&e);
}

/* Jour effacé pendant l'envoi d'une période plus ancienne de la même passe : sauté sans erreur. */
static void c_reprise_jour_efface(void)
{
    const int64_t minuit = 1796256000LL;
    cl_h1 = minuit - 3600;
    cl_env e;
    bool ok = gate_start(&e, "cl-saut");
    cl_h1 = CL_H1;
    C_CHECK(ok, "jour effacé : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, minuit - 3604, minuit - 3598);
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "", 0), "consigne");
    /* Second passage de la tâche, à partir du tampon de 22 h : la période en cours est celle de 23 h. */
    st_rinex_task_abandon(e.t);
    st_rinex_status_free(&e.st);
    e.st = (st_rinex_status){.state = "waiting_data"};
    old_day(&e, "20261203", minuit + 3600);
    gate(&e, true);
    cl_task_ms = (minuit + 86400) * 1000;
    snprintf(p, sizeof p, "%s/porte", e.racine);
    st_rinex_task_opts o = {.base = e.b, .cfg = &e.c, .status = &e.st, .clock = cl_task_clock, .rclone = p,
                            .label = "base/rinex"};
    e.t = st_rinex_task_start(&o);
    C_CHECK(e.t, "jour effacé : tâche relancée");
    if (!e.t) return;
    snprintf(p, sizeof p, "%s/20261203", e.dir);
    /* Envoi de 22 h commencé (fichier publié), le jour suivant de la passe est effacé. */
    for (int k = 0; k < 100; k++) cl_turn(e.b);
    C_CHECK(!st_rinex_task_idle(e.t) && !e.st.recoveries, "jour effacé : envoi tenu");
    srx_rm_rf(p);
    gate(&e, false);
    cl_spin(&e, 20);
    C_CHECK(e.st.recoveries >= 1 && !e.st.failed_recoveries && !e.st.last_error,
            "jour effacé pendant la passe : sauté sans erreur");
    cl_stop(&e);
}

/* Jour impossible à effacer, disque plein : dit une seule fois au journal. */
static void c_effacement_impossible(void)
{
    const int64_t j1 = CL_H1 - 31 * 86400LL;
    cl_keep = 1;
    cl_low = low_sim;
    low_on = true;
    low_until = nullptr;
    cl_env e;
    bool ok = cl_start(&e, "cl-imp", "depot:base", false, nullptr);
    cl_keep = 3650;
    cl_low = nullptr;
    C_CHECK(ok, "effacement impossible : tâche démarrée");
    if (!e.t) return;
    ge_ds_free(&cl_log);
    char p[700];
    for (int k = 0; k < 2; k++) {
        const char *day = k ? "20261102" : "20261101";
        old_day(&e, day, j1 + k * 86400);
        ge_ds publie = {0};
        st_rinex_obs_file_name(&e.c, j1 + k * 86400, &publie);
        put(e.dir, day, publie.s ? publie.s : "x");
        ge_ds_free(&publie);
        snprintf(p, sizeof p, "%s/%s/dossier", e.dir, day);
        srx_mkdir_p(p);
    }
    for (int k = 0; k < 5; k++) {
        cl_task_ms = (CL_H1 + 5 + 70 * k) * 1000;
        cl_feed(&e, CL_H1 + 70 * k, CL_H1 + 70 * k + 3);
    }
    C_CHECK(there("%s/%s", e.dir, "20261101") && there("%s/%s", e.dir, "20261102"), "effacement impossible : gardés");
    size_t n1 = count(cl_log.s, "jour 20261101 à effacer, effacement en échec");
    size_t n2 = count(cl_log.s, "jour 20261102 à effacer, effacement en échec");
    if (n1 != 1 || n2 != 1) fprintf(stderr, "effacements en échec au journal : %zu et %zu\n", n1, n2);
    C_CHECK(n1 == 1 && n2 == 1, "effacement impossible : une seule ligne par jour, pas une par minute");
    low_on = false;
    cl_stop(&e);
}

/* Tampon restant = jamais envoyé, même sous un ancien nom de station ou un autre découpage. */
static void c_jour_jamais_envoye(void)
{
    char dir[512], sp[64];
    srx_base(dir, sizeof dir, "cl-nom");
    srx_rm_rf(dir);
    st_rinex_settings c = {.dir = dir, .version = 3.04, .period = ST_RINEX_HOURLY, .interval_s = 1,
                           .marker = "ANCI00FRA", .push = "depot:base"};
    ge_ds ancien = {0}, noms = {0};
    st_rinex_obs_file_name(&c, CL_H1, &ancien);
    snprintf(sp, sizeof sp, ".spool-%lld.rtcm", (long long)CL_H1);
    put(dir, "20261202", ancien.s ? ancien.s : "x");
    put(dir, "20261202", sp);
    int fd = st_ad_open(dir);
    C_CHECK(fd >= 0 && st_rinex_day_unsent(&c, fd, "20261202", &noms) == 1 && ancien.s && !strcmp(noms.s, ancien.s),
            "jamais envoyé : fichier publié nommé");
    ge_ds_free(&noms);
    c.marker = "NEUF00FRA";
    C_CHECK(st_rinex_day_unsent(&c, fd, "20261202", &noms) == 1 && noms.s && !strcmp(noms.s, sp),
            "ancien nom de station : compté comme jamais envoyé, tampon nommé");
    ge_ds_free(&noms);
    c.period = ST_RINEX_DAILY;
    C_CHECK(st_rinex_day_unsent(&c, fd, "20261202", &noms) == 1, "horaire devenu journalier : jamais envoyé");
    ge_ds_free(&noms);
    char p[700];
    snprintf(p, sizeof p, "%s/20261202/%s", dir, sp);
    C_CHECK(srx_write(p, "", 0) && st_rinex_day_unsent(&c, fd, "20261202", &noms) == 0, "tampon vide : rien à envoyer");
    ge_ds_free(&noms);
    C_CHECK(unlink(p) == 0 && st_rinex_day_unsent(&c, fd, "20261202", &noms) == 0, "tampon parti : jour envoyé");
    ge_ds_free(&noms);
    ge_ds_free(&ancien);
    if (fd >= 0) close(fd);
    srx_rm_rf(dir);
}

/* Ouverture arrêtée au milieu d'une époque (taille de fichier limitée, comme un disque plein) : le
 * tampon revient à sa taille d'avant ; l'ouverture suivante ajoute l'époque entière. */
static void c_ouverture_coupee(void)
{
    char dir[512];
    srx_base(dir, sizeof dir, "cl-coupe");
    srx_rm_rf(dir);
    srx_mkdir_p(dir);
    st_rinex_settings c = {.dir = dir, .version = 3.04, .period = ST_RINEX_HOURLY, .interval_s = 1, .marker = "B"};
    static uint8_t a[300], b[300];
    memset(a, 'a', sizeof a);
    memset(b, 'b', sizeof b);
    ge_sv f[2] = {{(const char *)a, sizeof a}, {(const char *)b, sizeof b}};
    ge_ds err = {0}, sp = {0};
    int fd = -1;
    C_CHECK(st_rinex_open_spool(&c, CL_H1, f, 1, &fd, &err) == 0, "ouverture coupée : tampon de départ");
    if (fd >= 0) close(fd);
    struct rlimit l, court;
    getrlimit(RLIMIT_FSIZE, &l);
    void (*old)(int) = signal(SIGXFSZ, SIG_IGN);
    court = (struct rlimit){.rlim_cur = 700, .rlim_max = l.rlim_max};
    C_CHECK(setrlimit(RLIMIT_FSIZE, &court) == 0, "ouverture coupée : taille limitée");
    int r = st_rinex_open_spool(&c, CL_H1, f, 2, &fd, &err);
    setrlimit(RLIMIT_FSIZE, &l);
    signal(SIGXFSZ, old);
    C_CHECK(r == -3 && err.len, "ouverture coupée : refusée");
    st_rinex_spool_path(&c, CL_H1, &sp);
    struct stat st = {0};
    C_CHECK(sp.s && stat(sp.s, &st) == 0 && st.st_size == 300, "ouverture coupée : tampon remis à sa taille d'avant");
    C_CHECK(st_rinex_open_spool(&c, CL_H1, f, 2, &fd, &err) == 0 && fstat(fd, &st) == 0 && st.st_size == 900,
            "ouverture suivante : époque entière");
    if (!r || st.st_size == 900) close(fd);
    ge_ds_free(&err);
    ge_ds_free(&sp);
    srx_rm_rf(dir);
}

/* ==== Parties d'une période et heure sûre (propre au C, voir st_rinex.h et st_rinex_run.h) ==== */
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
                            .rclone = faux ? faux : "faux-rclone", .label = "base/rinex", .heure = pa_sonde,
                            .mono = cl_mono, .low_space = cl_low};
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

/* L'heure se règle pendant que le récepteur reste muet, avec ou sans relance du service. */
static void c_heure_sans_trame(void)
{
    for (int relance = 0; relance < 2; relance++) {
        cl_env e;
        C_CHECK(pa_start(&e, "pa-sans-trame", nullptr, ST_HORLOGE_NON_SYNCHRO),
                "heure sans trame : tâche démarrée");
        if (!e.t) return;
        cl_feed(&e, CL_H1 + 10, CL_H1 + 14);
        C_CHECK(st_rinex_task_retry_now(e.t), "heure sans trame : tour avant synchronisation");
        cl_spin(&e, 20);
        C_CHECK(pa_left(&e, ".attente-") == 1 && pa_left(&e, ".spool-") == 0,
                "heure sans trame : observations en attente tant que l'heure est incertaine");

        pa_etat = ST_HORLOGE_SYNCHRO;
        if (relance) {
            pa_end(&e, true);
            pa_task(&e);
        } else {
            C_CHECK(st_rinex_task_retry_now(e.t), "heure sans trame : tour après synchronisation");
        }
        cl_spin(&e, 20);
        C_CHECK(pa_left(&e, ".attente-") == 0 && pa_left(&e, ".spool-") == 1,
                "heure sans trame : tampon daté sans nouvelle trame");
        pa_end(&e, false);
        C_CHECK(pa_epochs(&e, PA_OBS) == 5 && pa_left(&e, ".spool-") == 0,
                "heure sans trame : cinq époques publiées à la bonne date");
        cl_stop(&e);
    }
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
    C_CHECK(pa_epochs(&e, PA_OBS) == 12 && pa_epochs(&e, PA_OBS2) == -1 && pa_has(&e, PA_OBS, "4201999.6712"),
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

/* ==== Croisements : disque plein, envois en panne, heure sûre et parties ======================= */
/* Obstacle à la place d'un tampon ou d'un jour : l'ouverture échoue, comme sur un disque plein. */
static void pa_wall(const cl_env *e, const char *rel, bool up)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", e->dir, rel);
    if (up)
        srx_mkdir_p(p);
    else
        C_CHECK(rmdir(p) == 0, "obstacle levé");
}

/* Taille des fichiers limitée (0 : comme avant), comme un disque plein au milieu d'une écriture. */
static void pa_limit(rlim_t max)
{
    static struct rlimit was;
    static void (*old)(int);
    if (max) {
        getrlimit(RLIMIT_FSIZE, &was);
        old = signal(SIGXFSZ, SIG_IGN);
        C_CHECK(setrlimit(RLIMIT_FSIZE, &(struct rlimit){.rlim_cur = max, .rlim_max = was.rlim_max}) == 0,
                "taille des fichiers limitée");
    } else {
        setrlimit(RLIMIT_FSIZE, &was);
        signal(SIGXFSZ, old);
    }
}

#define PA_TAMPON PA_JOUR "/.spool-1796223600.rtcm"

/* Disque plein pendant l'attente de l'heure, puis à l'ouverture du premier tampon : les trames restent
 * en attente, même après un arrêt, et tout est publié quand la place revient. */
static void c_attente_disque_plein(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "cr-plein", nullptr, ST_HORLOGE_NON_SYNCHRO), "attente, disque plein : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 14);
    pa_limit(100);
    cl_feed(&e, CL_H1 + 15, CL_H1 + 16);
    C_CHECK(!strcmp(e.st.state, "error"), "attente, disque plein : dit");
    pa_limit(0);
    cl_feed(&e, CL_H1 + 17, CL_H1 + 19);
    C_CHECK(!strcmp(e.st.state, "writing") && !e.st.last_error, "attente : l'erreur part quand la place revient");
    pa_wall(&e, PA_TAMPON, true);
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_feed(&e, CL_H1 + 20, CL_H1 + 21);
    C_CHECK(!strcmp(e.st.state, "error") && pa_left(&e, ".attente-") == 1, "relecture, disque plein : trames gardées");
    pa_limit(100);
    pa_eph_n(&e, GC_GPS, 1); /* perdue */
    pa_limit(0);
    pa_eph_n(&e, GC_GPS, 1);
    C_CHECK(!strcmp(e.st.state, "error"), "relecture arrêtée : l'erreur reste, même si l'attente s'écrit de nouveau");
    /* Fin de la tâche (réglage changé) puis arrêt du programme : rien d'oublié. */
    pa_end(&e, false);
    C_CHECK(pa_left(&e, ".attente-") == 1 && pa_left(&e, "_MO.rnx") == 0, "relecture, arrêt : attente laissée");
    pa_task(&e);
    cl_feed(&e, CL_H1 + 22, CL_H1 + 23);
    pa_end(&e, true);
    pa_task(&e);
    cl_feed(&e, CL_H1 + 24, CL_H1 + 25);
    pa_wall(&e, PA_TAMPON, false);
    cl_feed(&e, CL_H1 + 26, CL_H1 + 26);
    C_CHECK(pa_left(&e, ".spool-") == 0, "relecture : pas de nouvel essai avant une minute");
    cl_task_ms += 70000;
    cl_feed(&e, CL_H1 + 27, CL_H1 + 29);
    C_CHECK(!strcmp(e.st.state, "writing") && !e.st.last_error && pa_left(&e, ".attente-") == 0,
            "relecture : reprise quand la place revient");
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 18 && pa_left(&e, "_MO.rnx") == 1 && pa_whole(&e, PA_OBS),
            "attente, disque plein : tout est publié");
    cl_stop(&e);
}

/* La relecture de l'attente laisse la réserve du disque entière : elle s'arrête, puis reprend seule là où elle en était. */
static void c_attente_reserve(void)
{
    cl_env e;
    cl_place = pl_place;
    pl_regle(1);
    bool ok = pa_start(&e, "cr-reserve", nullptr, ST_HORLOGE_NON_SYNCHRO);
    cl_place = nullptr;
    C_CHECK(ok, "attente et réserve : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 29);
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_feed(&e, CL_H1 + 30, CL_H1 + 31);
    C_CHECK(pa_left(&e, ".attente-") == 1 && pa_left(&e, ".spool-") == 0, "relecture à la réserve : rien n'est écrit, l'attente reste");
    C_CHECK(st_rinex_task_a_publier(e.t) > 65536, "relecture à la réserve : place encore à prendre annoncée");
    /* Deux tours, puis la réserve de nouveau. */
    pl_regle(2);
    (void)st_rinex_task_retry_now(e.t);
    cl_spin(&e, 60);
    pl_regle(0);
    (void)st_rinex_task_retry_now(e.t);
    cl_spin(&e, 60);
    C_CHECK(pa_left(&e, ".attente-") == 0 && pa_left(&e, ".spool-") == 1, "place revenue : relecture finie, sans trame nouvelle");
    cl_feed(&e, CL_H1 + 32, CL_H1 + 34);
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 25 && pa_whole(&e, PA_OBS), "relecture à la réserve : aucune époque perdue, coupée ni en double");
    cl_stop(&e);
}

/* Dossier parti avec son disque, puis enregistrement accepté ailleurs sous le même chemin : le tampon ouvert n'est plus là,
 * un autre s'ouvre à la place. */
static void c_tampon_disparu(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "cr-disparu", nullptr, ST_HORLOGE_SYNCHRO), "tampon disparu : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 12);
    char autre[700];
    snprintf(autre, sizeof autre, "%s/parti", e.racine);
    C_CHECK(rename(e.dir, autre) == 0, "tampon disparu : disque parti");
    srx_mkdir_p(e.dir);
    (void)st_rinex_task_retry_now(e.t);
    cl_feed(&e, CL_H1 + 13, CL_H1 + 20);
    C_CHECK(pa_left(&e, ".spool-") == 1, "tampon disparu : un autre s'ouvre tout de suite");
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) >= 7 && pa_whole(&e, PA_OBS), "tampon disparu : la suite est publiée");
    cl_stop(&e);
}

/* Écritures refusées en nombre : une ligne au journal, puis une par minute, avec le nombre de trames perdues. */
static int64_t jb_ns;
static int64_t jb_mono(void *arg)
{
    (void)arg;
    return jb_ns;
}

static size_t jb_lignes(void) { return cl_log.s ? count(cl_log.s, "warn|") : 0; }

static void c_journal_borne(void)
{
    cl_env e;
    st_rinex_mono avant = cl_mono;
    cl_mono = jb_mono;
    jb_ns = 5000000000LL;
    bool ok = pa_start(&e, "cr-journal", nullptr, ST_HORLOGE_SYNCHRO);
    cl_mono = avant;
    C_CHECK(ok, "journal borné : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 12);
    ge_ds_free(&cl_log);
    pa_limit(300);
    cl_frames v = {0};
    cl_epochs(&e.w, CL_H1 + 13, CL_H1 + 13, &v);
    for (int k = 0; v.count && k < 1000; k++) (void)st_rinex_task_frame(e.t, v.f[v.count - 1], v.n[v.count - 1]);
    cl_spin(&e, 20);
    size_t un = jb_lignes();
    jb_ns += 61000000000LL;
    for (int k = 0; v.count && k < 1000; k++) (void)st_rinex_task_frame(e.t, v.f[v.count - 1], v.n[v.count - 1]);
    cl_spin(&e, 20);
    size_t deux = jb_lignes();
    pa_limit(0);
    if (un != 1 || deux > 3) fprintf(stderr, "lignes au journal : %zu, puis %zu\n", un, deux);
    C_CHECK(un == 1 && deux > 1 && deux <= 3 && strstr(cl_log.s, "1001 trames perdues"), "écritures refusées : deux lignes par minute au plus, trames comptées");
    cl_frames_free(&v);
    cl_stop(&e);
}

/* Disque plein au milieu de la relecture : le tampon reste coupé à une fin de trame, la suite attend. */
static void c_attente_ecriture_coupee(void)
{
    for (int arret = 0; arret < 2; arret++) {
        cl_env e;
        C_CHECK(pa_start(&e, "cr-coupee", nullptr, ST_HORLOGE_NON_SYNCHRO), "relecture coupée : tâche démarrée");
        if (!e.t) return;
        cl_feed(&e, CL_H1 + 10, CL_H1 + 29);
        char p[1200];
        DIR *d = opendir(e.dir);
        struct stat sb = {0};
        for (const struct dirent *f; d && (f = readdir(d));)
            if (!strncmp(f->d_name, ".attente-", 9)) {
                snprintf(p, sizeof p, "%s/%s", e.dir, f->d_name);
                (void)stat(p, &sb);
            }
        if (d) closedir(d);
        C_CHECK(sb.st_size > 4000, "relecture coupée : trames en attente");
        pa_wall(&e, PA_TAMPON, true);
        pa_etat = ST_HORLOGE_SYNCHRO;
        cl_feed(&e, CL_H1 + 30, CL_H1 + 31);
        pa_wall(&e, PA_TAMPON, false);
        cl_task_ms += 70000;
        pa_limit((rlim_t)sb.st_size / 2 + 7);
        pa_eph_n(&e, GC_GPS, 1); /* une trame sans mesure, pour le nouvel essai ; elle est perdue */
        C_CHECK(!strcmp(e.st.state, "error") && pa_left(&e, ".attente-") == 1 && pa_left(&e, ".spool-") == 1,
                "relecture coupée : le reste attend");
        if (arret) {
            pa_end(&e, true);
            pa_limit(0);
            st_rinex_status_free(&e.st);
            e.st = (st_rinex_status){.state = "waiting_data"};
            pa_task(&e);
        } else {
            pa_limit(0);
        }
        cl_task_ms += 70000;
        cl_feed(&e, CL_H1 + 32, CL_H1 + 34);
        C_CHECK(!strcmp(e.st.state, "writing") && !e.st.last_error && pa_left(&e, ".attente-") == 0,
                "relecture coupée : reprise");
        pa_end(&e, false);
        C_CHECK(pa_epochs(&e, PA_OBS) == 25 && pa_whole(&e, PA_OBS), "relecture coupée : aucune époque perdue ni coupée");
        cl_stop(&e);
    }
}

/* Partie 2 impossible à ouvrir : rouverte à la minute comme partie 2, même si le numéro de station est
 * revenu à celui de la partie 1, qui attend sa publication ; un essai raté ne consomme pas de partie. */
static void c_reouverture_partie(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "cr-partie", nullptr, ST_HORLOGE_SYNCHRO), "partie rouverte : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    char un[] = "ANT_UN          NONE";
    st_station_rewrite ant = {.antenna = un};
    e.c.station = &ant;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    char jour[1200], cote[1200];
    snprintf(jour, sizeof jour, "%s/" PA_JOUR, e.dir);
    snprintf(cote, sizeof cote, "%s/cote", e.dir);
    C_CHECK(rename(jour, cote) == 0 && srx_write(jour, "x", 1), "partie rouverte : jour inaccessible");
    cl_id = 5;
    cl_feed(&e, CL_H1 + 17, CL_H1 + 18);
    C_CHECK(!strcmp(e.st.state, "error"), "partie rouverte : partie 2 refusée");
    C_CHECK(unlink(jour) == 0 && rename(cote, jour) == 0, "partie rouverte : jour revenu");
    cl_id = 0;
    pa_limit(200); /* assez pour l'antenne, pas pour les trames d'amorçage */
    cl_task_ms += 70000;
    cl_feed(&e, CL_H1 + 80, CL_H1 + 82);
    pa_limit(0);
    C_CHECK(pa_left(&e, "-2.") == 0 && pa_left(&e, "-3.") == 0, "partie rouverte : essai raté, rien de laissé");
    cl_task_ms += 70000;
    cl_feed(&e, CL_H1 + 150, CL_H1 + 154);
    C_CHECK(!strcmp(e.st.state, "writing") && pa_left(&e, "-2.rtcm") == 1 && pa_left(&e, "-3.") == 0,
            "partie rouverte : c'est la partie 2");
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
    (void)st_rinex_task_retry_now(e.t);
    cl_spin(&e, 20);
    C_CHECK(pa_epochs(&e, PA_OBS) == 7 && pa_epochs(&e, PA_OBS2) == 6, "partie rouverte : deux parties publiées");
    C_CHECK(pa_whole(&e, PA_OBS) && pa_whole(&e, PA_OBS2), "partie rouverte : aucune époque coupée");
    cl_stop(&e);
}

/* Trames en attente et disque plein : sans heure sûre, aucun jour n'est purgé (l'âge n'est pas connu) ;
 * l'heure venue, la place est faite, et ni l'attente ni l'heure relue ne sont touchées. */
static void c_attente_purge(void)
{
    cl_keep = 30;
    cl_low = low_sim;
    low_on = true;
    low_until = nullptr;
    cl_env e;
    bool ok = pa_start(&e, "cr-purge", "depot:base", ST_HORLOGE_NON_SYNCHRO);
    cl_keep = 3650;
    C_CHECK(ok, "attente, purge : tâche démarrée");
    if (!e.t) return;
    put(e.dir, "20261001", "vieux.rnx");
    put(e.dir, "20261130", "recent.rnx");
    old_day(&e, "20261101", CL_H1 - 31 * 86400LL);
    cl_task_ms = (CL_H1 + 60 + 365 * 86400LL) * 1000; /* horloge fausse, un an trop loin */
    cl_feed(&e, CL_H1 + 10, CL_H1 + 14);
    cl_task_ms += 70000;
    cl_feed(&e, CL_H1 + 15, CL_H1 + 19);
    C_CHECK(there("%s/%s", e.dir, "20261001") && there("%s/%s", e.dir, "20261130") &&
                there("%s/%s", e.dir, "20261101"),
            "attente, purge : rien d'effacé sans heure sûre");
    cl_task_ms = (CL_H1 + 60) * 1000;
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
    C_CHECK(!there("%s/%s", e.dir, "20261001") && !there("%s/%s", e.dir, "20261101") &&
                there("%s/%s", e.dir, "20261130"),
            "attente, purge : place faite à la bonne date, l'heure venue");
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 15 && pa_left(&e, ".attente-") == 0, "attente, purge : aucune trame perdue");
    low_on = false;
    cl_low = nullptr;
    cl_stop(&e);
}

/* Envoi tenu par un dépôt muet, trames en attente derrière lui : la place est faite quand même. */
static void c_attente_purge_envoi(void)
{
    cl_keep = 30;
    cl_env e;
    bool ok = gate_start(&e, "cr-tenu");
    cl_keep = 3650;
    C_CHECK(ok, "attente, envoi tenu : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    char p[700], porte[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "", 0), "consigne");
    snprintf(porte, sizeof porte, "%s/porte", e.racine);
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_task_ms = (CL_H1 - 60) * 1000;
    pa_task(&e);
    cl_feed(&e, CL_H1 - 80, CL_H1 - 70);
    pa_end(&e, true); /* tampon de 14 h laissé */
    pa_etat = ST_HORLOGE_NON_SYNCHRO;
    cl_task_ms = (CL_H1 - 60) * 1000; /* 14 h encore en cours : pas de reprise au démarrage */
    st_rinex_task_opts o = {.base = e.b, .cfg = &e.c, .status = &e.st, .clock = cl_task_clock, .rclone = porte,
                            .label = "base/rinex", .heure = pa_sonde, .low_space = low_sim};
    e.t = st_rinex_task_start(&o);
    cl_spin(&e, 0);
    cl_task_ms = (CL_H1 + 60) * 1000;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 14);
    old_day(&e, "20261101", CL_H1 - 31 * 86400LL);
    gate(&e, true);
    C_CHECK(st_rinex_task_retry_now(e.t), "attente, envoi tenu : reprise lancée");
    snprintf(p, sizeof p, "%s/20261202/BASE00FRA_R_20263361400_01H_01S_MO.rnx", e.dir);
    for (int k = 0; k < 5000 && !there("%s%s", p, ""); k++) cl_turn(e.b);
    low_on = true;
    low_until = "20261101";
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_task_ms += 70000;
    feed_until_gone(&e, CL_H1 + 15, CL_H1 + 19, "20261101");
    C_CHECK(!st_rinex_task_idle(e.t) && pa_left(&e, ".attente-") == 1, "attente, envoi tenu : relecture suspendue");
    C_CHECK(!there("%s/%s", e.dir, "20261101"), "attente, envoi tenu : place faite quand même");
    C_CHECK(there("%s%s", p, ""), "attente, envoi tenu : heure en cours d'envoi gardée");
    low_on = false;
    gate(&e, false);
    cl_spin(&e, 20);
    pa_end(&e, false);
    C_CHECK(pa_epochs(&e, PA_OBS) == 10 && pa_left(&e, ".attente-") == 0 && pa_left(&e, ".spool-") == 0,
            "attente, envoi tenu : aucune trame perdue");
    cl_stop(&e);
}

/* Deux parties laissées en tampon hier par un arrêt, tâche prête à les reprendre demain. */
static bool pa_deux_parties(cl_env *e, const char *nom, const char *push)
{
    if (!pa_start(e, nom, push, ST_HORLOGE_SYNCHRO)) return false;
    pa_end(e, true);
    e->c.push = nullptr;
    char s1[] = "ANT_UN          NONE", s2[] = "ANT_DEUX        NONE";
    st_station_rewrite a1 = {.antenna = s1}, a2 = {.antenna = s2};
    e->c.station = &a1;
    pa_task(e);
    cl_feed(e, CL_H1 + 10, CL_H1 + 16);
    pa_end(e, true);
    e->c.station = &a2;
    pa_task(e);
    cl_feed(e, CL_H1 + 20, CL_H1 + 24);
    pa_end(e, true);
    e->c.station = nullptr;
    e->c.push = push;
    cl_task_ms = (CL_H1 + 86400) * 1000;
    return pa_left(e, ".spool-") == 4; /* deux tampons, deux antennes */
}

/* « Supprimer le jour » pendant l'envoi de sa partie 1 : ni erreur, ni jour qui revient, partie 2 sautée. */
static void c_reprise_suppression(void)
{
    cl_env e;
    C_CHECK(gate_start(&e, "cr-suppr"), "jour supprimé : dépôt prêt");
    if (!e.t) return;
    cl_stop(&e);
    C_CHECK(pa_deux_parties(&e, "cr-suppr", "depot:base"), "jour supprimé : deux tampons laissés");
    char p[700];
    snprintf(p, sizeof p, "%s/porte", e.racine);
    C_CHECK(porte_ecrire(p), "jour supprimé : doublure écrite");
    gate(&e, true);
    ge_ds_free(&cl_log);
    st_rinex_task_opts o = {.base = e.b, .cfg = &e.c, .status = &e.st, .clock = cl_task_clock, .rclone = p,
                            .label = "base/rinex", .heure = pa_sonde};
    e.t = st_rinex_task_start(&o);
    for (int k = 0; k < 5000 && pa_left(&e, "_MO.rnx") == 0; k++) cl_turn(e.b);
    for (int k = 0; k < 50; k++) cl_turn(e.b); /* envoi commencé */
    C_CHECK(!st_rinex_task_idle(e.t) && pa_left(&e, "_MO.rnx") == 1, "jour supprimé : envoi de la partie 1 tenu");
    snprintf(p, sizeof p, "%s/" PA_JOUR, e.dir);
    srx_rm_rf(p);
    gate(&e, false);
    cl_spin(&e, 20);
    C_CHECK(!e.st.last_error && !e.st.failed_recoveries && !e.st.last_failure.message, "jour supprimé : aucune erreur");
    C_CHECK(!there("%s/%s", e.dir, PA_JOUR), "jour supprimé : il ne revient pas");
    C_CHECK(has_text(&cl_log, "supprimé pendant sa reprise"), "jour supprimé : dit au journal");
    cl_stop(&e);
}

/* Efface le jour au troisième relevé d'horloge du fil de calcul : juste avant l'écriture du RINEX. */
static char cr_jour[1200];
static pthread_t cr_boucle;
static _Atomic int cr_releves;
static int64_t cr_mono(void *arg)
{
    if (!pthread_equal(pthread_self(), cr_boucle) && atomic_fetch_add(&cr_releves, 1) == 2) srx_rm_rf(cr_jour);
    return st_rinex_mono_default(arg);
}

static void c_reprise_suppression_calcul(void)
{
    cl_env e;
    C_CHECK(pa_deux_parties(&e, "cr-calcul", nullptr), "jour supprimé, calcul : deux tampons laissés");
    snprintf(cr_jour, sizeof cr_jour, "%s/" PA_JOUR, e.dir);
    cr_boucle = pthread_self();
    atomic_store(&cr_releves, 0);
    cl_mono = cr_mono;
    pa_task(&e);
    cl_spin(&e, 20);
    cl_mono = nullptr;
    C_CHECK(atomic_load(&cr_releves) > 2, "jour supprimé, calcul : effacé en plein calcul");
    C_CHECK(!e.st.last_error && !e.st.failed_recoveries, "jour supprimé, calcul : aucune erreur");
    C_CHECK(!there("%s/%s", e.dir, PA_JOUR), "jour supprimé, calcul : il ne revient pas");
    cl_stop(&e);
}

static ino_t pa_ino(const cl_env *e, const char *rel)
{
    char p[1200];
    struct stat sb = {0};
    snprintf(p, sizeof p, "%s/%s", e->dir, rel);
    return stat(p, &sb) == 0 ? sb.st_ino : 0;
}

static void cl_feed_libre(cl_env *e, int64_t from, int64_t to);
static void ar_fini(void *arg) { ++*(int *)arg; }

/* Enregistrement arrêté par l'utilisateur : la tâche « finition » publie le tampon de l'heure en cours sans
 * prendre de trame ni purger, même derrière une longue file ; reprise pendant un envoi muet : la tâche finit
 * tout de suite. */
static void c_arret_enregistrement(void)
{
    cl_env e;
    C_CHECK(gate_start(&e, "ar-fin"), "arrêt : dépôt prêt");
    if (!e.t) return;
    pa_end(&e, true);
    e.c.push = nullptr;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    pa_end(&e, true);
    C_CHECK(pa_left(&e, ".spool-") > 0 && pa_left(&e, "_MO.rnx") == 0, "arrêt : tampon de l'heure en cours laissé");
    /* Quarante heures plus anciennes en attente : plus qu'une passe de reprise. */
    char dst[1200], cp[2600], j[16];
    for (int k = 1; k <= 40; k++) {
        time_t h = (time_t)(CL_H1 - 86400 - k * 3600);
        struct tm tm;
        gmtime_r(&h, &tm);
        strftime(j, sizeof j, "%Y%m%d", &tm);
        snprintf(dst, sizeof dst, "%s/%s", e.dir, j);
        (void)mkdir(dst, 0755);
        snprintf(cp, sizeof cp, "%s/.spool-%lld.rtcm", dst, (long long)h);
        C_CHECK(srx_write(cp, "x", 1), "arrêt : tampon plus ancien");
    }
    e.c.keep_days = 1;
    int fini = 0;
    st_rinex_task_opts o = {.base = e.b, .cfg = &e.c, .status = &e.st, .clock = cl_task_clock, .label = "base/rinex",
                            .finition = true, .done = ar_fini, .done_arg = &fini};
    e.t = st_rinex_task_start(&o);
    C_CHECK(e.t && st_rinex_task_frame(e.t, (const uint8_t *)"x", 1) == 0, "arrêt : trame ignorée");
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t) && fini == 1, "arrêt : la tâche finit seule");
    C_CHECK(pa_epochs(&e, PA_OBS) == 7, "arrêt : heure en cours publiée jusqu'à l'arrêt");
    C_CHECK(there("%s/%s", e.dir, j), "arrêt : aucun jour purgé");
    st_rinex_task_free(e.t);
    /* Reprise : la suite de l'heure va dans la partie 2, la première ne change pas. */
    ino_t i1 = pa_ino(&e, PA_OBS);
    e.c.keep_days = 3650;
    e.c.push = "depot:base";
    char porte[700];
    snprintf(porte, sizeof porte, "%s/porte", e.racine);
    o.finition = false;
    o.rclone = porte;
    fini = 0;
    e.t = st_rinex_task_start(&o);
    cl_spin(&e, 0);
    cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
    gate(&e, true);
    st_rinex_task_close(e.t);
    for (int k = 0; k < 5000 && !pa_ino(&e, PA_OBS2); k++) cl_turn(e.b);
    for (int k = 0; k < 50; k++) cl_turn(e.b);
    C_CHECK(!st_rinex_task_finished(e.t) && pa_epochs(&e, PA_OBS2) == 5, "arrêt : publié, envoi tenu par le dépôt");
    st_rinex_task_hurry(e.t);
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t) && fini == 1, "reprise : l'envoi muet n'est pas attendu");
    C_CHECK(pa_ino(&e, PA_OBS) == i1, "reprise : premier fichier intact");
    gate(&e, false);
    cl_stop(&e);
}

/* Arrêt par l'utilisateur, dépôt qui ne répond pas : les fichiers sont fermés et complets sur place d'abord, les
 * envois suivent. Au démarrage, un envoi tenu n'empêche pas les trames d'aller sur le disque. */
static void c_arret_depot_muet(void)
{
    static const char H14[] = PA_JOUR "/BASE00FRA_R_20263361400_01H_01S_MO.rnx";
    cl_env e;
    C_CHECK(gate_start(&e, "ar-muet"), "arrêt, dépôt muet : dépôt prêt");
    if (!e.t) return;
    char p[1300], porte[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "", 0), "consigne");
    gate(&e, true);
    cl_feed_libre(&e, CL_H1 - 4, CL_H1 + 6);
    for (int k = 0; k < 5000 && !pa_ino(&e, H14); k++) cl_turn(e.b);
    for (int k = 0; k < 50; k++) cl_turn(e.b);
    C_CHECK(!st_rinex_task_stopping(e.t), "arrêt, dépôt muet : aucun arrêt demandé");
    st_rinex_task_stop(e.t);
    C_CHECK(st_rinex_task_stopping(e.t), "arrêt, dépôt muet : fermeture annoncée");
    for (int k = 0; k < 5000 && st_rinex_task_stopping(e.t); k++) cl_turn(e.b);
    C_CHECK(!st_rinex_task_finished(e.t) && !st_rinex_task_stopping(e.t), "arrêt, dépôt muet : fermé, envoi tenu");
    C_CHECK(pa_epochs(&e, H14) == 4 && pa_epochs(&e, PA_OBS) == 7, "arrêt, dépôt muet : deux heures complètes sur place");
    C_CHECK(pa_left(&e, ".spool-") == 2, "arrêt, dépôt muet : deux heures à envoyer");
    st_rinex_task_abandon(e.t);
    /* Relance, dépôt toujours muet : l'heure suivante s'écrit quand même. À l'arrêt, elle passe avant celles qui attendent. */
    snprintf(p, sizeof p, "%s/%s", e.dir, PA_OBS);
    C_CHECK(unlink(p) == 0, "arrêt, dépôt muet : fichier à refaire");
    snprintf(porte, sizeof porte, "%s/porte", e.racine);
    cl_task_ms = (CL_H1 + 3605) * 1000;
    st_rinex_task_opts o = {.base = e.b, .cfg = &e.c, .status = &e.st, .clock = cl_task_clock, .rclone = porte,
                            .label = "base/rinex", .debut_ms = 300};
    e.t = st_rinex_task_start(&o);
    cl_feed_libre(&e, CL_H1 + 3600, CL_H1 + 3606);
    for (int k = 0; k < 5000 && pa_left(&e, ".spool-") < 3; k++) cl_turn(e.b);
    C_CHECK(pa_left(&e, ".spool-") == 3 && !st_rinex_task_idle(e.t), "démarrage, dépôt muet : trames sur le disque");
    st_rinex_task_stop(e.t);
    for (int k = 0; k < 5000 && st_rinex_task_stopping(e.t); k++) cl_turn(e.b);
    C_CHECK(pa_epochs(&e, PA_SUIV) == 7, "démarrage, dépôt muet, arrêt : heure complète sur place");
    struct stat avant = {0}, apres = {0};
    bool la = stat(p, &avant) == 0;
    snprintf(p, sizeof p, "%s/%s", e.dir, PA_SUIV);
    la = la && stat(p, &apres) == 0;
    C_CHECK(la && (apres.st_mtim.tv_sec < avant.st_mtim.tv_sec ||
                   (apres.st_mtim.tv_sec == avant.st_mtim.tv_sec && apres.st_mtim.tv_nsec <= avant.st_mtim.tv_nsec)),
            "arrêt : le fichier en cours est fermé avant les autres");
    gate(&e, false);
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t) && pa_left(&e, ".spool-") == 0, "arrêt : le dépôt répond, tout est envoyé");
    snprintf(p, sizeof p, "%s/depot/base/" PA_JOUR, e.depot);
    C_CHECK(pa_count(p, "_MO.rnx") == 3, "arrêt : trois fichiers au dépôt");
    cl_stop(&e);
}

/* Arrêt avant que l'heure soit sûre : la tâche l'attend sans rien prendre de plus, puis publie. */
static void c_arret_sans_heure(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "ar-heure", nullptr, ST_HORLOGE_NON_SYNCHRO), "arrêt sans heure : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    st_rinex_task_stop(e.t);
    for (int k = 0; k < 50; k++) cl_turn(e.b);
    const char *s = st_rinex_task_stopping(e.t);
    C_CHECK(s && !strcmp(s, "clock") && pa_left(&e, "_MO.rnx") == 0, "arrêt sans heure : attente annoncée");
    cl_feed(&e, CL_H1 + 17, CL_H1 + 20);
    /* Reprise pendant l'attente : la tâche rend la main, rien n'est perdu. */
    st_rinex_task_hurry(e.t);
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    st_rinex_task_free(e.t);
    pa_task(&e);
    cl_feed(&e, CL_H1 + 21, CL_H1 + 24);
    st_rinex_task_stop(e.t);
    pa_etat = ST_HORLOGE_SYNCHRO;
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t) && pa_epochs(&e, PA_OBS) == 11, "arrêt sans heure : publié, jusqu'à l'arrêt");
    C_CHECK(pa_left(&e, ".attente-") == 0 && pa_left(&e, ".spool-") == 0, "arrêt sans heure : plus rien en attente");
    cl_stop(&e);
}

static bool ar_place;
static bool ar_place_fn(void *arg, uint64_t octets)
{
    (void)arg;
    (void)octets;
    return ar_place;
}

/* Arrêt alors que la place manque : l'arrêt le dit, le tampon reste, et le fichier sort dès qu'elle revient. */
static void c_arret_sans_place(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "ar-place", nullptr, ST_HORLOGE_SYNCHRO), "arrêt sans place : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    ar_place = true;
    e.c.place = ar_place_fn;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    ar_place = false;
    st_rinex_task_stop(e.t);
    for (int k = 0; k < 200; k++) cl_turn(e.b);
    const char *s = st_rinex_task_stopping(e.t);
    C_CHECK(s && !strcmp(s, "space") && !st_rinex_task_finished(e.t), "arrêt sans place : dit");
    C_CHECK(pa_left(&e, ".spool-") > 0 && pa_left(&e, "_MO.rnx") == 0, "arrêt sans place : mesures gardées");
    /* Reprise puis arrêt pendant cette attente : même heure, rien de perdu. */
    st_rinex_task_hurry(e.t);
    for (int k = 0; k < 200 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t), "arrêt sans place : la reprise n'attend pas");
    st_rinex_task_free(e.t);
    ar_place = true;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 17, CL_H1 + 20);
    ar_place = false;
    st_rinex_task_stop(e.t);
    for (int k = 0; k < 200; k++) cl_turn(e.b);
    ar_place = true;
    C_CHECK(st_rinex_task_retry_now(e.t), "arrêt sans place : place revenue");
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t) && pa_epochs(&e, PA_OBS) == 11 && pa_left(&e, ".spool-") == 0,
            "arrêt sans place : fichier complet");
    cl_stop(&e);
}

/* Arrêt alors que le dossier n'est plus là (disque débranché) : jamais dit fini, publié à son retour. */
static void c_arret_disque_parti(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "ar-parti", nullptr, ST_HORLOGE_SYNCHRO), "arrêt, disque parti : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    char parti[700];
    snprintf(parti, sizeof parti, "%s-parti", e.dir);
    C_CHECK(rename(e.dir, parti) == 0 && symlink("/dev/null/x", e.dir) == 0, "arrêt, disque parti : dossier retiré");
    st_rinex_task_stop(e.t);
    for (int k = 0; k < 200; k++) cl_turn(e.b);
    const char *s = st_rinex_task_stopping(e.t);
    C_CHECK(s && !strcmp(s, "unreadable") && !st_rinex_task_finished(e.t), "arrêt, disque parti : dit");
    C_CHECK(unlink(e.dir) == 0 && rename(parti, e.dir) == 0, "arrêt, disque parti : dossier revenu");
    C_CHECK(st_rinex_task_retry_now(e.t), "arrêt, disque parti : nouvel essai");
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t) && pa_epochs(&e, PA_OBS) == 7 && pa_left(&e, ".spool-") == 0,
            "arrêt, disque parti : fichier complet au retour");
    cl_stop(&e);
}

/* La même chose, un dossier vide à la place du disque : la Station n'y écrit rien, et ne dit pas l'arrêt fini. */
static void c_arret_disque_absent(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "ar-absent", nullptr, ST_HORLOGE_SYNCHRO), "arrêt, disque absent : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    ar_place = true;
    e.c.place = ar_place_fn;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    char parti[700];
    snprintf(parti, sizeof parti, "%s-parti", e.dir);
    C_CHECK(rename(e.dir, parti) == 0 && mkdir(e.dir, 0755) == 0, "arrêt, disque absent : dossier vide");
    ar_place = false;
    st_rinex_task_stop(e.t);
    for (int k = 0; k < 200; k++) cl_turn(e.b);
    const char *s = st_rinex_task_stopping(e.t);
    C_CHECK(s && !strcmp(s, "unreadable") && !st_rinex_task_finished(e.t), "arrêt, disque absent : dit");
    ar_place = true;
    C_CHECK(rmdir(e.dir) == 0 && rename(parti, e.dir) == 0, "arrêt, disque absent : revenu");
    C_CHECK(st_rinex_task_retry_now(e.t), "arrêt, disque absent : nouvel essai");
    for (int k = 0; k < 5000 && !st_rinex_task_finished(e.t); k++) cl_turn(e.b);
    C_CHECK(st_rinex_task_finished(e.t) && pa_epochs(&e, PA_OBS) == 7, "arrêt, disque absent : fichier complet au retour");
    cl_stop(&e);
}

/* Dépôt en panne, deux parties de la même heure : chacune est renvoyée telle quelle. */
static void c_parties_en_panne(void)
{
    cl_env e;
    C_CHECK(pa_deux_parties(&e, "cr-panne", "depot:base"), "parties, panne : deux tampons laissés");
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "fail base\n", 10), "parties, panne : dépôt en panne");
    pa_task(&e);
    ino_t i1 = pa_ino(&e, PA_OBS), i2 = pa_ino(&e, PA_OBS2);
    C_CHECK(i1 && i2 && e.st.failed_recoveries == 2, "parties, panne : publiées, envois en échec");
    for (int k = 0; k < 2; k++) {
        C_CHECK(st_rinex_task_retry_now(e.t), "parties, panne : réessai");
        cl_spin(&e, 20);
    }
    C_CHECK(e.st.failed_recoveries == 6 && pa_ino(&e, PA_OBS) == i1 && pa_ino(&e, PA_OBS2) == i2,
            "parties, panne : aucune des deux réécrite");
    char f2[1200];
    snprintf(f2, sizeof f2, "%s/" PA_OBS2, e.dir);
    C_CHECK(unlink(f2) == 0 && st_rinex_task_retry_now(e.t), "parties, panne : fichier de la partie 2 perdu");
    cl_spin(&e, 20);
    i2 = pa_ino(&e, PA_OBS2);
    C_CHECK(i2 && pa_ino(&e, PA_OBS) == i1, "parties, panne : la partie 2 seule est refaite");
    C_CHECK(srx_write(p, "", 0) && st_rinex_task_retry_now(e.t), "parties, panne : dépôt revenu");
    cl_spin(&e, 20);
    C_CHECK(pa_left(&e, ".spool-") == 0 && pa_ino(&e, PA_OBS) == i1 && pa_ino(&e, PA_OBS2) == i2,
            "parties, panne : les deux envoyées");
    C_CHECK(there("%s/depot/base/%s", e.depot, PA_OBS) && there("%s/depot/base/%s", e.depot, PA_OBS2),
            "parties, panne : les deux au dépôt");
    cl_stop(&e);
}

/* Numéro changé juste avant l'heure, dépôt lent et en panne : la partie qui attendait son tour est publiée
 * dès la fin de l'envoi, même quand les reprises sont espacées. */
static void c_partie_sans_attente(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "cr-attend", "depot:base", ST_HORLOGE_SYNCHRO), "partie sans attente : tâche démarrée");
    if (!e.t) return;
    char p[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "sleep 0.3\nfail base\n", 20), "partie sans attente : dépôt lent, en panne");
    static const char *const obs2[] = {PA_OBS2, PA_JOUR "/BASE00FRA_R_20263361600_01H-2_01S_MO.rnx",
                                       PA_JOUR "/BASE00FRA_R_20263361700_01H-2_01S_MO.rnx"};
    for (int h = 0; h < 3; h++) {
        int64_t fin = CL_H1 + 3600 * (h + 1);
        cl_task_ms = (fin - 5) * 1000;
        pa_push(&e, h % 2 ? 5 : 0, fin - 10, fin - 4);
        pa_push(&e, h % 2 ? 0 : 5, fin - 3, fin + 3);
        cl_spin(&e, 20);
        cl_spin(&e, 20);
        C_CHECK(pa_epochs(&e, obs2[h]) == 3, "partie sans attente : publiée malgré le dépôt en panne");
    }
    cl_stop(&e);
}

/* Seule la partie 2 d'un jour trop vieux n'a pas été envoyée : le jour est gardé, son fichier nommé. */
static void c_partie_jamais_envoyee(void)
{
    char dir[512];
    srx_base(dir, sizeof dir, "cr-jamais");
    srx_rm_rf(dir);
    st_rinex_settings c = {.dir = dir, .version = 3.04, .period = ST_RINEX_HOURLY, .interval_s = 1,
                           .marker = "BASE00FRA", .push = "depot:base"};
    put(dir, PA_JOUR, PA_BASE "_01S_MO.rnx");
    put(dir, PA_JOUR, PA_BASE "-2_01S_MO.rnx");
    put(dir, PA_JOUR, ".spool-1796223600-2.rtcm");
    put(dir, PA_JOUR, ".spool-1796223600-2.meta");
    ge_ds noms = {0};
    int fd = st_ad_open(dir);
    C_CHECK(fd >= 0 && st_rinex_day_unsent(&c, fd, PA_JOUR, &noms) == 1 && noms.s &&
                !strcmp(noms.s, PA_BASE "-2_01S_MO.rnx"),
            "partie jamais envoyée : comptée, son fichier nommé");
    if (fd >= 0) close(fd);
    ge_ds_free(&noms);
    srx_rm_rf(dir);
}

/* ---- Relecture et arrêt : une époque n'est ni perdue, ni coupée, ni dans deux fichiers -------- */
/* Époques des fichiers du jour ; -1 : l'une d'elles est incomplète. */
static int pa_total(const cl_env *e)
{
    static const char *const f[] = {PA_OBS, PA_OBS2, PA_OBS3, PA_SUIV,
                                    PA_JOUR "/BASE00FRA_R_20263361600_01H-2_01S_MO.rnx"};
    int sum = 0, files = 0;
    for (size_t k = 0; k < sizeof f / sizeof *f; k++) {
        int n = pa_epochs(e, f[k]);
        if (n < 0) continue;
        if (!pa_whole(e, f[k])) return -1;
        sum += n;
        files++;
    }
    return files == pa_left(e, "_MO.rnx") ? sum : -1;
}

/* Tampon de l'heure suivante impossible à ouvrir pendant la relecture, puis arrêt et relance. */
static void c_relecture_heure_suivante(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "cr-suivante", nullptr, ST_HORLOGE_NON_SYNCHRO), "heure suivante : tâche démarrée");
    if (!e.t) return;
    cl_task_ms = (CL_H1 + 3620) * 1000;
    cl_feed(&e, CL_H1 + 3590, CL_H1 + 3609);
    pa_wall(&e, PA_JOUR "/.spool-1796227200.rtcm", true);
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_feed(&e, CL_H1 + 3610, CL_H1 + 3610);
    C_CHECK(e.st.last_failure.phase == ST_RXP_TAMPON && pa_epochs(&e, PA_OBS) == 10 && pa_left(&e, ".attente-") == 1,
            "heure suivante : relecture arrêtée");
    pa_end(&e, true);
    pa_wall(&e, PA_JOUR "/.spool-1796227200.rtcm", false);
    pa_task(&e);
    cl_feed(&e, CL_H1 + 3611, CL_H1 + 3612);
    pa_end(&e, false);
    C_CHECK(pa_left(&e, "-2") == 0, "heure suivante : rien n'est relu deux fois");
    C_CHECK(pa_epochs(&e, PA_SUIV) == 13 && pa_total(&e) == 23, "heure suivante : aucune époque perdue ni coupée");
    cl_stop(&e);
}

/* Disque plein à divers endroits de la relecture, arrêt, relance à l'heure d'après : la reprise publie ce
 * que le tampon avait, la suite va dans une autre partie. */
static void c_relecture_partagee(void)
{
    for (int k = 0; k < 26; k++) {
        cl_env e;
        C_CHECK(pa_start(&e, "cr-partagee", nullptr, ST_HORLOGE_NON_SYNCHRO), "époque partagée : tâche démarrée");
        if (!e.t) return;
        char un[] = "ANT_UN          NONE", deux[] = "ANT_DEUX        NONE";
        st_station_rewrite a1 = {.antenna = un}, a2 = {.antenna = deux};
        if (k % 2) { /* antenne changée pendant l'attente : les limites tombent aussi autour de la coupure */
            pa_end(&e, true);
            e.c.station = &a1;
            pa_task(&e);
        }
        cl_feed(&e, CL_H1 + 10, CL_H1 + 13);
        if (k % 2) {
            pa_end(&e, true);
            e.c.station = &a2;
            pa_task(&e);
        }
        cl_feed(&e, CL_H1 + 14, CL_H1 + 16);
        pa_limit((rlim_t)(330 + 170 * k));
        pa_etat = ST_HORLOGE_SYNCHRO;
        st_rinex_task_retry_now(e.t);
        pa_eph_n(&e, GC_GPS, 1); /* perdue : l'attente est pleine aussi */
        cl_task_ms += 70000;
        pa_eph_n(&e, GC_GPS, 1); /* nouvel essai, disque toujours plein */
        pa_end(&e, true);
        pa_limit(0);
        st_rinex_status_free(&e.st);
        e.st = (st_rinex_status){.state = "waiting_data"};
        cl_task_ms = (CL_H1 + 3700) * 1000;
        pa_task(&e);
        pa_eph_n(&e, GC_GPS, 1); /* la relecture part à la première trame reçue */
        pa_end(&e, false);
        int n = pa_total(&e);
        if (n != 7) fprintf(stderr, "époque partagée, limite %d : %d époques\n", 330 + 170 * k, n);
        C_CHECK(n == 7, "époque partagée : chaque époque entière, dans un seul fichier");
        C_CHECK(!e.st.last_error && pa_left(&e, ".spool-") == 0, "époque partagée : aucune erreur, aucun tampon laissé");
        cl_stop(&e);
    }
}

/* Arrête la boucle après `cr_tours` passages de la tâche. */
static int cr_tours;
static struct event *cr_ev;
static void cr_compte(evutil_socket_t fd, short what, void *b)
{
    (void)fd;
    (void)what;
    if (--cr_tours)
        event_active(cr_ev, EV_TIMEOUT, 0);
    else
        event_base_loopbreak(b);
}

/* Arrêt du programme entre deux tours de relecture, disque sain ; relance à l'heure d'après. */
static void c_relecture_arretee(void)
{
    for (int tours = 1; tours <= 3; tours++) {
        cl_env e;
        C_CHECK(pa_start(&e, "cr-arret", nullptr, ST_HORLOGE_NON_SYNCHRO), "relecture arrêtée : tâche démarrée");
        if (!e.t) return;
        cl_feed(&e, CL_H1 + 10, CL_H1 + 409);
        pa_etat = ST_HORLOGE_SYNCHRO;
        pa_push(&e, 0, CL_H1 + 410, CL_H1 + 410);
        cr_tours = tours;
        cr_ev = event_new(e.b, -1, 0, cr_compte, e.b);
        event_active(cr_ev, EV_TIMEOUT, 0);
        event_base_dispatch(e.b);
        event_free(cr_ev);
        C_CHECK(pa_left(&e, ".attente-") == 1 && pa_left(&e, ".spool-") == 1, "relecture arrêtée : en cours");
        pa_end(&e, true);
        cl_task_ms = (CL_H1 + 3700) * 1000;
        pa_task(&e);
        pa_eph_n(&e, GC_GPS, 1); /* la relecture part à la première trame reçue */
        pa_end(&e, false);
        int n = pa_total(&e);
        if (n != 401) fprintf(stderr, "relecture arrêtée, %d tours : %d époques\n", tours, n);
        C_CHECK(n == 401 && !e.st.last_error, "relecture arrêtée : chaque époque entière, dans un seul fichier");
        cl_stop(&e);
    }
}

/* Relecture arrêtée, plus aucune trame reçue : elle repart au tour de la tâche. */
static void c_relecture_au_tour(void)
{
    cl_env e;
    C_CHECK(pa_start(&e, "cr-tour", nullptr, ST_HORLOGE_NON_SYNCHRO), "relecture au tour : tâche démarrée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 10, CL_H1 + 14);
    pa_wall(&e, PA_TAMPON, true);
    pa_etat = ST_HORLOGE_SYNCHRO;
    cl_feed(&e, CL_H1 + 15, CL_H1 + 16);
    pa_wall(&e, PA_TAMPON, false);
    cl_task_ms += 70000;
    cl_spin(&e, 20);
    C_CHECK(pa_left(&e, ".attente-") == 1, "relecture au tour : arrêtée");
    C_CHECK(st_rinex_task_retry_now(e.t), "relecture au tour : tour lancé"); /* le même qu'à l'échéance */
    cl_spin(&e, 20);
    C_CHECK(pa_left(&e, ".attente-") == 0 && !e.st.last_error, "relecture au tour : repartie sans trame reçue");
    pa_end(&e, false);
    C_CHECK(pa_total(&e) == 7, "relecture au tour : tout est publié");
    cl_stop(&e);
}

/* Partie 2 laissée par un arrêt avec des éphémérides seules : effacée sans erreur. Avec une trame de
 * mesures illisible, ou des octets qui ne sont pas une trame : gardée, et dit. */
static void c_partie_navigation(void)
{
    uint8_t b[128], buf[400], msm[64] = {1077 >> 4, (1077 & 15) << 4};
    size_t n = 0, nav = 0, mes = 0;
    ge_epoch at = ge_epoch_from_unix_utc((double)CL_H1, ge_leap_global());
    ge_kepler_eph k = {.sat = {GC_GPS, 3}, .sqrt_a = 5153.7, .e = 0.01, .i0 = 0.95, .toe = at, .toc = at};
    C_CHECK(ge_eph_to_rtcm(&k, b, sizeof b, &n) == GC_OK && gc_encode_frame(b, n, buf, sizeof buf, &nav) == GC_OK &&
                gc_encode_frame(msm, 8, buf + nav, sizeof buf - nav, &mes) == GC_OK,
            "partie, éphémérides : trames codées");
    const size_t len[] = {nav, nav + mes, nav - 5};
    for (int c = 0; c < 3; c++) {
        cl_env e;
        C_CHECK(pa_start(&e, "cr-nav", nullptr, ST_HORLOGE_SYNCHRO), "partie, éphémérides : tâche démarrée");
        if (!e.t) return;
        pa_end(&e, true);
        char p[1200];
        snprintf(p, sizeof p, "%s/" PA_JOUR, e.dir);
        srx_mkdir_p(p);
        snprintf(p, sizeof p, "%s/" PA_JOUR "/.spool-1796223600-2.rtcm", e.dir);
        C_CHECK(srx_write(p, buf, len[c]), "partie, éphémérides : tampon écrit");
        cl_task_ms = (CL_H1 + 3700) * 1000;
        pa_task(&e);
        cl_spin(&e, 20);
        if (!c)
            C_CHECK(pa_left(&e, ".spool-") == 0 && !e.st.last_error && !e.st.failed_recoveries,
                    "partie d'éphémérides seules : effacée sans erreur");
        else
            C_CHECK(pa_left(&e, ".spool-") == 1 && e.st.last_error, "partie aux mesures illisibles : gardée");
        cl_stop(&e);
    }
}

/* ---- Purge pendant une publication, une reprise ou un inventaire (sans dépôt réglé) ------------ */
/* Tient le fil de calcul tant que `cr_tenu` est vrai. */
static _Atomic bool cr_tenu, cr_arrive;
static int64_t cr_mono_tenu(void *arg)
{
    if (!pthread_equal(pthread_self(), cr_boucle)) {
        atomic_store(&cr_arrive, true);
        while (atomic_load(&cr_tenu)) (void)nanosleep(&(struct timespec){.tv_nsec = 1000000}, nullptr);
    }
    return st_rinex_mono_default(arg);
}

#define CR_VIEUX "20261028" /* 35 jours avant PA_JOUR : même heure dans la semaine */

/* Tampon d'un jour trop vieux, posé après le démarrage de la tâche (qui, sinon, le reprendrait déjà). */
static bool cr_vieux(cl_env *e, const char *nom)
{
    cl_keep = 30;
    bool ok = pa_start(e, nom, nullptr, ST_HORLOGE_SYNCHRO);
    cl_keep = 3650;
    if (!ok) return false;
    cl_feed(e, CL_H1 + 10, CL_H1 + 16);
    pa_end(e, true);
    char a[1200], b[1200];
    snprintf(a, sizeof a, "%s/" PA_TAMPON, e->dir);
    snprintf(b, sizeof b, "%s/tampon", e->racine);
    ok = rename(a, b) == 0;
    pa_task(e);
    snprintf(a, sizeof a, "%s/" CR_VIEUX, e->dir);
    srx_mkdir_p(a);
    snprintf(a, sizeof a, "%s/" CR_VIEUX "/.spool-%lld.rtcm", e->dir, CL_H1 - 35 * 86400LL);
    return ok && rename(b, a) == 0;
}

static void c_purge_pendant_reprise(void)
{
    cl_env e;
    cr_boucle = pthread_self();
    atomic_store(&cr_arrive, false);
    atomic_store(&cr_tenu, true);
    cl_mono = cr_mono_tenu;
    C_CHECK(cr_vieux(&e, "cr-reprise"), "purge, reprise : vieux tampon posé");
    C_CHECK(st_rinex_task_retry_now(e.t), "purge, reprise : lancée");
    for (int k = 0; k < 5000 && !atomic_load(&cr_arrive); k++) cl_turn(e.b);
    pa_push(&e, 0, CL_H1 + 20, CL_H1 + 22); /* premier fichier : purge demandée */
    for (int k = 0; k < 20; k++) cl_turn(e.b);
    C_CHECK(atomic_load(&cr_arrive) && pa_left(&e, ".spool-1796223600") == 1, "purge, reprise : purge demandée");
    C_CHECK(there("%s/%s", e.dir, CR_VIEUX), "jour trop vieux en cours de reprise : pas effacé pendant");
    atomic_store(&cr_tenu, false);
    cl_spin(&e, 20);
    C_CHECK(e.st.recoveries == 1 && !e.st.failed_recoveries && !e.st.last_error, "purge, reprise : finie sans erreur");
    C_CHECK(!there("%s/%s", e.dir, CR_VIEUX), "jour trop vieux : effacé après sa reprise");
    cl_mono = nullptr;
    cl_stop(&e);
}

static void c_purge_pendant_inventaire(void)
{
    cl_env e;
    C_CHECK(cr_vieux(&e, "cr-inventaire"), "purge, inventaire : vieux tampon posé");
    C_CHECK(st_rinex_task_retry_now(e.t), "purge, inventaire : reprise lancée");
    pa_push(&e, 0, CL_H1 + 20, CL_H1 + 22);
    /* Un seul passage : la reprise lance l'inventaire, puis les trames demandent la purge. */
    event_base_loop(e.b, EVLOOP_ONCE | EVLOOP_NONBLOCK);
    C_CHECK(pa_left(&e, ".spool-1796223600") == 1, "purge, inventaire : purge demandée");
    C_CHECK(there("%s/%s", e.dir, CR_VIEUX), "purge, inventaire : rien d'effacé pendant");
    cl_spin(&e, 20);
    C_CHECK(!there("%s/%s", e.dir, CR_VIEUX) && !e.st.last_error, "purge, inventaire : faite après");
    cl_stop(&e);
}

/* Jour fermé trop vieux (keep_days = 0), en cours de publication quand une seconde purge est demandée. */
static void c_purge_pendant_cloture(void)
{
    const int64_t minuit = 1796256000LL; /* 2026-12-03T00:00:00Z */
    cl_env e;
    cl_h1 = minuit;
    cl_keep = 0;
    bool ok = pa_start(&e, "cr-cloture", nullptr, ST_HORLOGE_SYNCHRO);
    cl_h1 = CL_H1;
    cl_keep = 3650;
    C_CHECK(ok, "purge, clôture : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    cr_boucle = pthread_self();
    atomic_store(&cr_arrive, false);
    atomic_store(&cr_tenu, true);
    cl_mono = cr_mono_tenu;
    cl_task_ms = (minuit + 5) * 1000;
    pa_task(&e);
    pa_wall(&e, "20261203/.spool-1796256000.rtcm", true);
    pa_push(&e, 0, minuit - 4, minuit + 2);
    for (int k = 0; k < 5000 && !atomic_load(&cr_arrive); k++) cl_turn(e.b);
    pa_wall(&e, "20261203/.spool-1796256000.rtcm", false);
    cl_task_ms += 70000;
    pa_push(&e, 0, minuit + 70, minuit + 72); /* tampon rouvert, après une purge */
    for (int k = 0; k < 20; k++) cl_turn(e.b);
    C_CHECK(pa_left(&e, ".spool-1796256000") == 1, "purge, clôture : seconde purge demandée");
    C_CHECK(there("%s/%s", e.dir, PA_JOUR), "jour fermé en cours de publication : pas effacé pendant");
    atomic_store(&cr_tenu, false);
    cl_spin(&e, 20);
    C_CHECK(e.st.closures == 1 && !e.st.failed_closures, "purge, clôture : publiée sans erreur");
    C_CHECK(!there("%s/%s", e.dir, PA_JOUR), "jour fermé : effacé après sa publication");
    cl_mono = nullptr;
    cl_stop(&e);
}

/* Jour supprimé pendant le calcul d'une partie 2 : ses fichiers à elle, que le calcul a recréés, sont retirés. */
static void c_reprise_suppression_partie(void)
{
    cl_env e;
    char p[1300];
    C_CHECK(pa_deux_parties(&e, "cr-partie", nullptr), "jour supprimé, partie 2 : deux tampons laissés");
    snprintf(cr_jour, sizeof cr_jour, "%s/" PA_JOUR, e.dir);
    snprintf(p, sizeof p, "%s/.spool-1796223600.rtcm", cr_jour);
    C_CHECK(unlink(p) == 0, "jour supprimé, partie 2 : seule la partie 2 reste");
    snprintf(p, sizeof p, "%s/.spool-1796223600.meta", cr_jour);
    C_CHECK(unlink(p) == 0, "jour supprimé, partie 2 : sans l'antenne de la partie 1");
    ge_ds_free(&cl_log);
    cr_boucle = pthread_self();
    atomic_store(&cr_releves, 0);
    cl_mono = cr_mono;
    pa_task(&e);
    cl_spin(&e, 20);
    cl_mono = nullptr;
    C_CHECK(atomic_load(&cr_releves) > 2, "jour supprimé, partie 2 : effacé en plein calcul");
    C_CHECK(!e.st.last_error && !e.st.failed_recoveries, "jour supprimé, partie 2 : aucune erreur");
    C_CHECK(has_text(&cl_log, "supprimé pendant sa reprise") && !there("%s/%s", e.dir, PA_JOUR),
            "jour supprimé, partie 2 : il ne revient pas");
    cl_stop(&e);
}

/* Base voisine en secours : chaque partie porte l'antenne et la position de la base qui l'a mesurée. */
#define SEC_A "4201000.0000   168000.0000  4780000.0000"
#define SEC_V "4205000.0000   170000.0000  4775500.0000"
static bool sec_est(const cl_env *e, const char *rel, int n, const char *ant, const char *pos)
{
    char *s = pa_read(e, rel);
    bool ok = s && pa_epochs(e, rel) == n && strstr(s, pos) && (ant ? strstr(s, ant) != nullptr : !strstr(s, "ANT_"));
    if (!ok) fprintf(stderr, "%s : %d époque(s) sur %d ; %.*s\n", rel, pa_epochs(e, rel), n, s ? 1200 : 0, s ? s : "");
    free(s);
    return ok;
}

/* La marque « base voisine » suit le fichier publié : le calcul de la position écarte ces journées. */
static bool sec_marque(const cl_env *e, const char *rel)
{
    char c[1024], v;
    snprintf(c, sizeof c, "%s/%s", e->dir, rel);
    return getxattr(c, "user.rtkc.voisine", &v, 1) == 1;
}

static void cl_feed_libre(cl_env *e, int64_t from, int64_t to);
static void sec_bascule(cl_env *e, const st_station_rewrite *v, uint16_t id)
{
    C_CHECK(st_rinex_task_station(e->t, v) == 0, "secours : changement de base");
    cl_id = id;
}

static void c_secours_rinex(void)
{
    char a1[] = "ANT_UN          NONE", a2[] = "ANT_DEUX        NONE";
    /* sans : la chaîne et la base voisine ne déclarent que leur position. */
    for (int k = 0; k < 6; k++) {
        const bool sans = k & 1, meme = k == 2, coupure = k == 3, attente = k >= 4;
        st_station_rewrite sa = {.has_ecef = true, .ecef = {4201000, 168000, 4780000}},
                           sv = {.has_ecef = true, .ecef = {4205000, 170000, 4775500}};
        if (!sans) {
            sa.antenna = a1;
            sv.antenna = a2;
        }
        const char *an = sans ? nullptr : "ANT_UN ", *vn = sans ? nullptr : "ANT_DEUX ";
        cl_env e;
        C_CHECK(pa_start(&e, "pa-secours", nullptr, ST_HORLOGE_SYNCHRO), "secours : tâche démarrée");
        if (!e.t) return;
        pa_end(&e, true);
        e.c.station = &sa;
        if (attente) pa_etat = ST_HORLOGE_NON_SYNCHRO;
        pa_task(&e);
        cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
        /* meme : la base voisine a le même numéro de station que la chaîne. */
        sec_bascule(&e, &sv, meme ? 0 : 1);
        cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
        if (coupure) {
            /* Relance pendant le secours : la partie 2 continue, avec la même base. */
            pa_end(&e, true);
            pa_task(&e);
            sec_bascule(&e, &sv, 1);
            cl_feed(&e, CL_H1 + 25, CL_H1 + 27);
        }
        sec_bascule(&e, nullptr, 0);
        cl_feed(&e, CL_H1 + 30, CL_H1 + 33);
        if (attente) {
            C_CHECK(pa_left(&e, ".spool-") == 0, "secours, attente : rien de daté");
            pa_etat = ST_HORLOGE_SYNCHRO;
            cl_feed(&e, CL_H1 + 34, CL_H1 + 35);
        }
        cl_task_ms = (CL_H1 + 3605) * 1000;
        cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
        (void)st_rinex_task_retry_now(e.t);
        cl_spin(&e, 20);
        C_CHECK(sec_est(&e, PA_OBS, 7, an, SEC_A), "secours : la partie d'avant porte la station de la chaîne");
        C_CHECK(sec_est(&e, PA_OBS2, coupure ? 8 : 5, vn, SEC_V), "secours : la partie 2 porte la base voisine");
        C_CHECK(sec_est(&e, PA_OBS3, attente ? 6 : 4, an, SEC_A), "secours : au retour, la station de la chaîne");
        C_CHECK(pa_left(&e, PA_BASE "-4_") == 0 && !e.st.last_error, "secours : trois parties, aucune erreur");
        C_CHECK(!sec_marque(&e, PA_OBS) && sec_marque(&e, PA_OBS2) && !sec_marque(&e, PA_OBS3),
                "secours : seule la partie de la base voisine est marquée");
        cl_stop(&e);
    }
    /* Envoi lent : les parties suivantes attendent la reprise, faite plus tard, pendant un secours. Celle de la
     * chaîne, qui ne déclare que sa position, garde quand même la sienne. */
    st_station_rewrite pa = {.has_ecef = true, .ecef = {4201000, 168000, 4780000}},
                       pv = {.has_ecef = true, .ecef = {4205000, 170000, 4775500}};
    cl_env l;
    C_CHECK(pa_start(&l, "pa-secours-lent", "depot:base", ST_HORLOGE_SYNCHRO), "secours, envoi lent : tâche démarrée");
    if (!l.t) return;
    /* L'envoi de la partie 1 est tenu par une porte, pas par une durée : une machine chargée peut mettre
     * plus d'une seconde à donner les parties suivantes. */
    char porte[700];
    snprintf(porte, sizeof porte, "%s/porte", l.racine);
    char *faux = st_strdup(getenv("ST_FAUX_RCLONE") ? getenv("ST_FAUX_RCLONE") : "faux-rclone");
    C_CHECK(faux && porte_ecrire(porte), "secours, envoi lent : doublure écrite");
    if (!faux) return;
    pa_end(&l, true);
    l.c.station = &pa;
    setenv("ST_FAUX_SUITE", faux, 1);
    setenv("ST_FAUX_RCLONE", porte, 1);
    pa_task(&l);
    setenv("ST_FAUX_RCLONE", faux, 1);
    free(faux);
    gate(&l, true);
    for (int k = 0; k < 4; k++) {
        sec_bascule(&l, k & 1 ? &pv : nullptr, k & 1);
        cl_task_ms += 5000;
        cl_feed_libre(&l, CL_H1 + 10 + 5 * k, CL_H1 + 12 + 5 * k);
        for (int i = 0; i < 20; i++) cl_turn(l.b);
    }
    for (int k = 0; k < 5000 && pa_left(&l, "_MO.rnx") == 0; k++) cl_turn(l.b); /* partie 1 publiée */
    C_CHECK(pa_left(&l, "_MO.rnx") == 1 && pa_left(&l, ".rtcm") >= 3 && !st_rinex_task_idle(l.t),
            "secours, envoi lent : trois parties en attente");
    gate(&l, false);
    cl_spin(&l, 20);
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed(&l, CL_H1 + 3600, CL_H1 + 3602);
    (void)st_rinex_task_retry_now(l.t);
    cl_spin(&l, 20);
    C_CHECK(sec_est(&l, PA_OBS, 3, nullptr, SEC_A) && sec_est(&l, PA_OBS2, 3, nullptr, SEC_V) &&
                sec_est(&l, PA_OBS3, 3, nullptr, SEC_A),
            "secours, envoi lent : chaque partie garde sa position");
    cl_stop(&l);
    /* Même modèle d'antenne et même numéro : relancée au retour de la chaîne, la partie du secours ne continue
     * pas avec ses mesures, et la reprise la publie avec la position de la base voisine. */
    pa.antenna = pv.antenna = a1;
    C_CHECK(pa_start(&l, "pa-secours-relance", nullptr, ST_HORLOGE_SYNCHRO), "secours, relance : tâche démarrée");
    if (!l.t) return;
    pa_end(&l, true);
    l.c.station = &pa;
    pa_task(&l);
    cl_feed(&l, CL_H1 + 10, CL_H1 + 16);
    sec_bascule(&l, &pv, 0);
    cl_feed(&l, CL_H1 + 20, CL_H1 + 24);
    pa_end(&l, true);
    pa_task(&l);
    cl_feed(&l, CL_H1 + 30, CL_H1 + 33);
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed(&l, CL_H1 + 3600, CL_H1 + 3602);
    (void)st_rinex_task_retry_now(l.t);
    cl_spin(&l, 20);
    C_CHECK(sec_est(&l, PA_OBS, 7, "ANT_UN ", SEC_A) && sec_est(&l, PA_OBS2, 5, "ANT_UN ", SEC_V) &&
                sec_est(&l, PA_OBS3, 4, "ANT_UN ", SEC_A),
            "secours, relance : trois parties, chacune avec sa position");
    cl_stop(&l);
    /* Relancée directement sur le secours : le tampon de la chaîne, sans antenne déclarée, n'est pas continué. */
    pa.antenna = nullptr;
    C_CHECK(pa_start(&l, "pa-secours-direct", nullptr, ST_HORLOGE_SYNCHRO), "relance en secours : tâche démarrée");
    if (!l.t) return;
    pa_end(&l, true);
    l.c.station = &pa;
    pa_task(&l);
    cl_feed(&l, CL_H1 + 10, CL_H1 + 16);
    pa_end(&l, true);
    pa_task(&l);
    sec_bascule(&l, &pv, 0);
    cl_feed(&l, CL_H1 + 20, CL_H1 + 24);
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed(&l, CL_H1 + 3600, CL_H1 + 3602);
    (void)st_rinex_task_retry_now(l.t);
    cl_spin(&l, 20);
    C_CHECK(sec_est(&l, PA_OBS, 7, nullptr, SEC_A) && sec_est(&l, PA_OBS2, 5, "ANT_UN ", SEC_V),
            "relance en secours : deux parties, chacune avec sa position");
    cl_stop(&l);
    /* Base voisine sans rien de déclaré : antenne et position vides, jamais celles de la chaîne ; l'heure
     * suivante, toujours en secours, aussi. Arrêt, puis reprise de la partie 2 au retour de la chaîne. */
    st_station_rewrite sa = {.antenna = a1, .has_ecef = true, .ecef = {4201000, 168000, 4780000}}, rien = {0};
    cl_env e;
    C_CHECK(pa_start(&e, "pa-secours-vide", nullptr, ST_HORLOGE_SYNCHRO), "secours non déclaré : tâche démarrée");
    if (!e.t) return;
    pa_end(&e, true);
    e.c.station = &sa;
    pa_task(&e);
    cl_feed(&e, CL_H1 + 10, CL_H1 + 16);
    sec_bascule(&e, &rien, 1);
    cl_feed(&e, CL_H1 + 20, CL_H1 + 24);
    pa_end(&e, true);
    cl_task_ms = (CL_H1 + 3605) * 1000;
    pa_task(&e);
    sec_bascule(&e, &rien, 1);
    cl_feed(&e, CL_H1 + 3600, CL_H1 + 3602);
    pa_end(&e, false);
    C_CHECK(sec_est(&e, PA_OBS, 7, "ANT_UN ", SEC_A), "secours non déclaré : la partie 1 garde sa station");
    C_CHECK(pa_epochs(&e, PA_OBS2) == 5 && !pa_has(&e, PA_OBS2, "ANT_") && !pa_has(&e, PA_OBS2, SEC_A),
            "secours non déclaré : partie reprise au démarrage, sans antenne ni position");
    C_CHECK(pa_epochs(&e, PA_SUIV) == 3 && !pa_has(&e, PA_SUIV, "ANT_") && !pa_has(&e, PA_SUIV, SEC_A),
            "secours non déclaré : heure suivante, sans antenne ni position");
    cl_stop(&e);
}

static void c_parties(void)
{
    c_secours_rinex();
    c_reprise_suppression_partie();
    c_relecture_heure_suivante();
    c_relecture_partagee();
    c_relecture_arretee();
    c_relecture_au_tour();
    c_partie_navigation();
    c_purge_pendant_reprise();
    c_purge_pendant_inventaire();
    c_purge_pendant_cloture();
    c_attente_disque_plein();
    c_attente_ecriture_coupee();
    c_attente_reserve();
    c_journal_borne();
    c_tampon_disparu();
    c_reouverture_partie();
    c_attente_purge();
    c_attente_purge_envoi();
    c_reprise_suppression();
    c_reprise_suppression_calcul();
    c_parties_en_panne();
    c_arret_enregistrement();
    c_arret_depot_muet();
    c_arret_sans_heure();
    c_arret_sans_place();
    c_arret_disque_parti();
    c_arret_disque_absent();
    c_partie_sans_attente();
    c_partie_jamais_envoyee();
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
    c_heure_sans_trame();
    c_heure_ephemerides();
    c_heure_inconnue();
    c_jamais_remplace();
    c_numero_flux();
    c_numero_reprise();
    c_numero_mele();
    c_antenne();
    cl_id = 0;
}

/* Trames `from` .. `to` données sans attendre le calme (un envoi lent est en cours). */
static void cl_feed_libre(cl_env *e, int64_t from, int64_t to)
{
    cl_frames v = {0};
    cl_epochs(&e->w, from, to, &v);
    for (size_t k = 0; k < v.count; k++) C_CHECK(st_rinex_task_frame(e->t, v.f[k], v.n[k]) == 0, "trame reçue");
    cl_frames_free(&v);
    for (int k = 0; k < 100; k++) cl_turn(e->b);
}

static size_t lignes_de(const char *path)
{
    FILE *f = fopen(path, "r");
    size_t n = 0;
    for (int c; f && (c = fgetc(f)) != EOF;) n += c == '\n';
    if (f) fclose(f);
    return n;
}

static bool tampon_la(const cl_env *e, int64_t periode)
{
    ge_ds sp = {0};
    st_rinex_spool_path(&e->c, periode, &sp);
    struct stat sb;
    bool r = sp.s && stat(sp.s, &sb) == 0 && sb.st_size > 0;
    ge_ds_free(&sp);
    return r;
}

static st_rinex_task *arret_relance(cl_env *e)
{
    const char *faux = getenv("ST_FAUX_RCLONE");
    st_rinex_task_opts o = {.base = e->b, .cfg = &e->c, .status = &e->st, .clock = cl_task_clock,
                            .rclone = faux ? faux : "faux-rclone", .label = "base/rinex"};
    st_rinex_task *t = st_rinex_task_start(&o);
    C_CHECK(t, "arrêt : tâche relancée");
    return t;
}

/* Arrêt demandé avant la clôture d'une heure : elle est encore écrite, son envoi ne part pas. */
static void c_arret_cloture(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "arret-cloture", "depot:rinex", false, nullptr), "arrêt, clôture : tâche démarrée");
    if (!e.t) return;
    char log[700];
    snprintf(log, sizeof log, "%s/rclone.log", e.depot);
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    cl_frames v = {0};
    cl_epochs(&e.w, CL_H1, CL_H1 + 2, &v);
    for (size_t k = 0; k < v.count; k++) C_CHECK(st_rinex_task_frame(e.t, v.f[k], v.n[k]) == 0, "trame reçue");
    cl_frames_free(&v);
    st_rinex_task_abandon(e.t); /* les trames en file sont lues pendant l'arrêt */
    e.t = nullptr;
    C_CHECK(e.st.last_closure.failed_phase == ST_RXP_ENVOI, "arrêt, clôture : heure écrite, envoi remis");
    C_CHECK(lignes_de(log) == 0, "arrêt, clôture : aucun envoi lancé");
    C_CHECK(tampon_la(&e, CL_H1 - 3600), "arrêt, clôture : tampon gardé");
    cl_stop(&e);
}

/* Arrêt pendant un envoi lent, une autre heure en retard : rclone est coupé, aucun autre ne part, les
 * tampons restent ; au démarrage suivant les deux heures sont envoyées. */
static void c_arret_envoi(void)
{
    cl_env e;
    C_CHECK(cl_start(&e, "arret-envoi", "depot:rinex", false, "sleep 15\n"), "arrêt : tâche démarrée");
    if (!e.t) return;
    char log[700];
    snprintf(log, sizeof log, "%s/rclone.log", e.depot);
    cl_feed(&e, CL_H1 - 4, CL_H1 - 1);
    cl_feed_libre(&e, CL_H1, CL_H1 + 2);
    for (int k = 0; k < 5000 && !lignes_de(log); k++) cl_turn(e.b);
    C_CHECK(lignes_de(log) == 1, "arrêt : envoi en cours");
    cl_task_ms = (CL_H1 + 3605) * 1000;
    cl_feed_libre(&e, CL_H1 + 3600, CL_H1 + 3602);
    C_CHECK(e.st.last_closure.failed_phase == ST_RXP_OCCUPEE, "arrêt : une autre heure attend");
    int64_t t0 = st_rinex_mono_default(nullptr);
    st_rinex_task_abandon(e.t);
    e.t = nullptr;
    int64_t ms = (st_rinex_mono_default(nullptr) - t0) / 1000000;
    if (ms >= 5000) fprintf(stderr, "arrêt pendant un envoi : %lld ms\n", (long long)ms);
    C_CHECK(ms < 5000, "arrêt : l'envoi rclone n'est pas attendu");
    C_CHECK(lignes_de(log) == 1, "arrêt : aucun autre envoi lancé");
    C_CHECK(tampon_la(&e, CL_H1 - 3600) && tampon_la(&e, CL_H1), "arrêt : tampons gardés");
    /* Démarrage suivant, arrêt pendant l'envoi d'une reprise : l'autre heure n'est pas entamée. */
    st_rinex_status_free(&e.st);
    e.st = (st_rinex_status){.state = "waiting_data"};
    e.t = arret_relance(&e);
    if (!e.t) return;
    for (int k = 0; k < 5000 && lignes_de(log) < 2; k++) cl_turn(e.b);
    t0 = st_rinex_mono_default(nullptr);
    st_rinex_task_abandon(e.t);
    e.t = nullptr;
    ms = (st_rinex_mono_default(nullptr) - t0) / 1000000;
    C_CHECK(ms < 5000, "arrêt pendant une reprise : l'envoi rclone n'est pas attendu");
    C_CHECK(lignes_de(log) == 2, "arrêt pendant une reprise : aucun autre envoi lancé");
    C_CHECK(e.st.failed_recoveries == 1, "arrêt pendant une reprise : l'autre heure n'est pas entamée");
    C_CHECK(tampon_la(&e, CL_H1 - 3600) && tampon_la(&e, CL_H1), "arrêt pendant une reprise : tampons gardés");
    /* Démarrage suivant, dépôt normal : reprise et envoi des deux heures. */
    st_rinex_status_free(&e.st);
    e.st = (st_rinex_status){.state = "waiting_data"};
    char p[1300];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    C_CHECK(srx_write(p, "", 0), "arrêt : dépôt normal");
    e.t = arret_relance(&e);
    cl_spin(&e, 20);
    C_CHECK(e.t && e.st.recoveries == 2 && e.st.failed_recoveries == 0, "arrêt : deux heures reprises");
    C_CHECK(!tampon_la(&e, CL_H1 - 3600) && !tampon_la(&e, CL_H1), "arrêt : tampons rendus après l'envoi");
    for (int k = 0; k < 2; k++) {
        ge_ds n = {0};
        st_rinex_obs_file_name(&e.c, CL_H1 - 3600 + 3600 * k, &n);
        snprintf(p, sizeof p, "%s/depot/rinex/20261202/%s", e.depot, n.s ? n.s : "");
        struct stat sb;
        C_CHECK(stat(p, &sb) == 0 && sb.st_size > 0, "arrêt : fichier au dépôt après la reprise");
        ge_ds_free(&n);
    }
    cl_stop(&e);
}

/* Arrêt pendant le renvoi de la partie 1 d'une heure, alors que la partie 2 attend son tour et que des trames
 * de l'heure suivante, gardées avant l'heure sûre, sont relues : la coupure tombe `tours` passages après.
 * Rien n'est perdu, doublé ni coupé au démarrage suivant, et chaque partie arrive au dépôt sous son nom. */
static void c_arret_parties(int tours)
{
    cl_env e;
    bool ok = pa_deux_parties(&e, "arret-parties", "depot:base");
    C_CHECK(ok, "arrêt, parties : deux parties jamais envoyées");
    if (!ok) return;
    char p[1300], log[700];
    snprintf(p, sizeof p, "%s/ctl", e.depot);
    snprintf(log, sizeof log, "%s/rclone.log", e.depot);
    C_CHECK(srx_write(p, "fail base\n", 10), "arrêt, parties : dépôt en panne");
    cl_task_ms = (CL_H1 + 4200) * 1000;
    pa_etat = ST_HORLOGE_NON_SYNCHRO;
    pa_task(&e);
    C_CHECK(e.t != nullptr, "arrêt, parties : tâche relancée");
    if (!e.t) return;
    cl_feed(&e, CL_H1 + 3610, CL_H1 + 4199);
    size_t avant = lignes_de(log);
    C_CHECK(pa_left(&e, ".attente-") == 1 && avant >= 2, "arrêt, parties : deux échecs, heure attendue");
    C_CHECK(srx_write(p, "sleep 15\n", 9), "arrêt, parties : dépôt lent");
    pa_etat = ST_HORLOGE_SYNCHRO;
    if (tours) { /* relecture entamée, puis coupée par le renvoi au milieu d'une époque */
        pa_push(&e, 0, CL_H1 + 4200, CL_H1 + 4200);
        cr_tours = tours;
        cr_ev = event_new(e.b, -1, 0, cr_compte, e.b);
        event_active(cr_ev, EV_TIMEOUT, 0);
        event_base_dispatch(e.b);
        event_free(cr_ev);
        C_CHECK(pa_left(&e, ".attente-") == 1 && pa_left(&e, ".spool-") == 5, "arrêt, parties : relecture en cours");
    }
    C_CHECK(st_rinex_task_retry_now(e.t), "arrêt, parties : renvoi demandé");
    for (int k = 0; k < 5000 && lignes_de(log) == avant; k++) cl_turn(e.b);
    C_CHECK(lignes_de(log) == avant + 1, "arrêt, parties : renvoi en cours");
    if (!tours) cl_feed_libre(&e, CL_H1 + 4200, CL_H1 + 4200);
    int64_t t0 = st_rinex_mono_default(nullptr);
    pa_end(&e, true);
    C_CHECK((st_rinex_mono_default(nullptr) - t0) / 1000000 < 5000, "arrêt, parties : l'envoi n'est pas attendu");
    C_CHECK(lignes_de(log) == avant + 1, "arrêt, parties : la partie 2 n'est pas entamée");
    C_CHECK(pa_left(&e, ".spool-1796223600") == 4, "arrêt, parties : les deux tampons et leurs antennes gardés");
    C_CHECK(srx_write(p, "", 0), "arrêt, parties : dépôt normal");
    pa_task(&e);
    cl_feed(&e, CL_H1 + 4201, CL_H1 + 4203);
    pa_end(&e, false);
    int n = pa_total(&e);
    if (n != 7 + 5 + 594) fprintf(stderr, "arrêt, parties, %d passage(s) : %d époque(s)\n", tours, n);
    C_CHECK(n == 7 + 5 + 594, "arrêt, parties : chaque époque une fois, entière");
    C_CHECK(!pa_left(&e, ".spool-") && !pa_left(&e, ".attente-"), "arrêt, parties : ni tampon ni attente");
    static const char *const NOM[] = {PA_OBS, PA_OBS2};
    for (size_t k = 0; k < 2; k++) {
        char *ici = pa_read(&e, NOM[k]);
        size_t dn = 0;
        snprintf(p, sizeof p, "%s/depot/base/%s", e.depot, NOM[k]);
        char *la = srx_slurp(p, &dn);
        C_CHECK(ici && la && strlen(ici) == dn && !memcmp(ici, la, dn), "arrêt, parties : chaque partie au dépôt");
        C_CHECK(ici && strstr(ici, k ? "ANT_DEUX" : "ANT_UN "), "arrêt, parties : chacune son antenne");
        free(ici);
        free(la);
    }
    cl_stop(&e);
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
    c_ouverture_impossible();
    c_journal_envois_plein();
    c_reprise_espacee();
    c_purge_jamais_envoye();
    c_purge_pendant_envoi();
    c_reprise_jour_efface();
    c_effacement_impossible();
    c_pause_conservation();
    c_fichier_remis();
    c_jour_jamais_envoye();
    c_ouverture_coupee();
    c_parties();
    c_arret_envoi();
    c_arret_cloture();
    for (int k = 0; k < 4; k++) c_arret_parties(k);
    st_rinex_set_logger(nullptr);
    ge_ds_free(&cl_log);
}

void c_contenu(void); /* c_contenu.c */

void run_c_specific(void)
{
    c_loops();
    c_rclone();
    c_texts();
    c_push();
    c_tick();
    c_cloture();
    c_contenu();
}
