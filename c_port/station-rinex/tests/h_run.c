/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité dans le temps : la tâche de sortie RINEX (rinex.rs `run`) rejouée sur libevent avec la
 * doublure de rclone (voir oracle-station-rinex/src/m_run.rs). */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <time.h>

#include <event2/event.h>

#include "srx_th.h"
#include "station/st_rinex_run.h"

typedef struct {
    st_rinex_settings c;
    st_station_rewrite st;
} rd_settings;

static bool read_settings(tr_t *in, rd_settings *s, const char *dir)
{
    *s = (rd_settings){0};
    s->c.dir = dir;
    s->c.version = tr_f(in);
    s->c.period = tr_u(in) ? ST_RINEX_DAILY : ST_RINEX_HOURLY;
    s->c.interval_s = tr_f(in);
    s->c.keep_days = (uint32_t)tr_u(in);
    s->c.gzip = tr_b(in);
    s->c.hatanaka = tr_b(in);
    if (!tr_none(in)) s->c.push = th_str(in);
    s->c.marker = th_str(in);
    if (tr_none(in)) return true;
    if (!tr_is(in, "st")) return false;
    char **f[3] = {&s->st.receiver, &s->st.antenna, &s->st.antenna_serial};
    for (int k = 0; k < 3; k++)
        if (!tr_none(in)) *f[k] = th_str(in);
    if (!tr_none(in)) {
        s->st.has_antenna_height = true;
        s->st.antenna_height_m = tr_f(in);
    }
    if (!tr_none(in)) {
        s->st.has_ecef = true;
        for (int k = 0; k < 3; k++) s->st.ecef[k] = tr_f(in);
    }
    s->c.station = &s->st;
    return true;
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Horloge calée sur celle de l'oracle au début du scénario. */
typedef struct {
    int64_t t0_ms, mono0;
} clk;

static int64_t clock_cb(void *arg)
{
    clk *c = arg;
    return c->t0_ms + (mono_ms() - c->mono0);
}

/* Tourne la boucle au moins `min_ms` ; si `idle`, jusqu'au calme de la tâche. */
static void run_until(struct event_base *b, st_rinex_task *t, int64_t min_ms, bool idle)
{
    int64_t start = mono_ms();
    for (;;) {
        int64_t el = mono_ms() - start;
        if (el >= min_ms && (!idle || st_rinex_task_idle(t))) return;
        struct timeval tv = {0, 2000};
        event_base_loopexit(b, &tv);
        event_base_dispatch(b);
    }
}

static void status_out(sb_t *out, const st_rinex_status *s, bool gzip)
{
    sb_tok(out, "st");
    sb_xs(out, s->state);
    if (s->last_error)
        sb_xs(out, s->last_error);
    else
        sb_none(out);
    if (gzip)
        sb_b(out, s->bytes_sent > 0);
    else
        sb_u(out, s->bytes_sent);
    sb_u(out, s->frames_sent);
    sb_u(out, s->lagged_frames);
}

static bool h_run(tr_t *in, sb_t *out)
{
    int64_t t0 = tr_i(in);
    char racine[512], dir[600], depot[600], p[1200];
    srx_base(racine, sizeof racine, "run");
    srx_rm_rf(racine);
    snprintf(dir, sizeof dir, "%s/rinex", racine);
    snprintf(depot, sizeof depot, "%s/faux", racine);
    srx_mkdir_p(depot);
    rd_settings s;
    if (!read_settings(in, &s, dir)) return false;
    char *rclone = th_str(in);
    size_t ctl_n;
    const char *ctl0 = th_bytes(in, &ctl_n);
    uint64_t nr = tr_u(in);
    for (uint64_t k = 0; k < nr; k++) {
        char *day = th_str(in), *nm = th_str(in);
        size_t bn;
        const char *b = th_bytes(in, &bn);
        snprintf(p, sizeof p, "%s/%s", dir, day);
        srx_mkdir_p(p);
        snprintf(p, sizeof p, "%s/%s/%s", dir, day, nm);
        if (!srx_write(p, b, bn)) return false;
    }
    uint64_t nf = tr_u(in);
    ge_sv *frames = case_alloc((nf ? nf : 1) * sizeof *frames);
    for (uint64_t k = 0; k < nf; k++) {
        size_t m;
        frames[k].p = th_bytes(in, &m);
        frames[k].n = m;
    }
    snprintf(p, sizeof p, "%s/ctl", depot);
    if (!srx_write(p, ctl0, ctl_n)) return false;
    setenv("FAUX_RCLONE_DIR", depot, 1);
    const char *faux = getenv("ST_FAUX_RCLONE");
    const char *bin = strcmp(rclone, "faux") ? rclone : (faux ? faux : "faux-rclone");

    struct event_base *base = event_base_new();
    if (!base) return false;
    st_rinex_status status = {.state = "waiting_data"};
    clk ck = {t0 * 1000 + 0, mono_ms()};
    /* L'oracle lit t0 en secondes au début du scénario : même seconde, millisecondes nulles. */
    st_rinex_task_opts o = {.base = base, .cfg = &s.c, .rclone = bin, .status = &status, .clock = clock_cb,
                            .clock_arg = &ck};
    st_rinex_task *t = st_rinex_task_start(&o);
    if (!t) {
        event_base_free(base);
        return false;
    }
    uint64_t ns = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; k < ns && ok; k++) {
        if (tr_is(in, "f")) {
            uint64_t a = tr_u(in), b = tr_u(in);
            for (uint64_t q = a; q < b && q < nf; q++)
                if (st_rinex_task_frame(t, (const uint8_t *)frames[q].p, frames[q].n)) ok = false;
        } else if (tr_is(in, "w")) {
            (void)tr_u(in);
            int64_t cmin = tr_i(in);
            run_until(base, t, cmin, true);
            status_out(out, &status, s.c.gzip);
        } else if (tr_is(in, "wn")) {
            run_until(base, t, tr_i(in), false);
        } else if (tr_is(in, "c")) {
            size_t cn;
            const char *c = th_bytes(in, &cn);
            snprintf(p, sizeof p, "%s/ctl", depot);
            if (!srx_write(p, c, cn)) ok = false;
        } else {
            ok = false;
        }
    }
    st_rinex_task_close(t);
    while (!st_rinex_task_finished(t)) {
        struct timeval tv = {0, 2000};
        event_base_loopexit(base, &tv);
        event_base_dispatch(base);
    }
    st_rinex_task_free(t);
    event_base_free(base);
    status_out(out, &status, s.c.gzip);
    st_rinex_status_free(&status);
    snprintf(p, sizeof p, "%s/ctl", depot);
    unlink(p);
    sb_tok(out, "rinex");
    srx_arbre(out, dir, s.c.station);
    sb_tok(out, "depot");
    srx_arbre(out, depot, s.c.station);
    srx_rm_rf(racine);
    return ok;
}

const handler_t RUN_HANDLERS[] = {
    {"srx_run", h_run},
    {"srx_run_long", h_run},
    {nullptr, nullptr},
};
