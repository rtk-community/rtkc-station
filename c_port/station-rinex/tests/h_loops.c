/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : boucles de fond (voir oracle-station-rinex/src/m_loops.rs) : fluxhist (corps de
 * `run`, `history`, `report`), etats (corps de `run`), sigqual (vraie boucle libevent, fenêtre
 * de 10 s, plusieurs chaînes à la fois). */
#define _POSIX_C_SOURCE 200809L
#include <time.h>

#include <event2/event.h>

#include "srx_th.h"
#include "../../station/tests/st_th_state.h"
#include "station/st_etats.h"
#include "station/st_loops.h"

static void out_json(sb_t *out, const sj *v)
{
    ge_ds d = {0};
    sj_write(&d, v);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}

static sj *no_signal(void *arg, const char *id, int64_t from)
{
    (void)arg;
    (void)id;
    (void)from;
    return sj_null();
}

static bool h_fluxhist(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    st_fluxhist *h = st_fluxhist_new();
    if (!h) return false;
    bool ok = true;
    sj **docs = nullptr;
    st_pipeline_status *ps = nullptr;
    size_t np = 0;
    for (uint64_t s = 0; ok && s < n; s++) {
        if (!tr_is(in, "=")) {
            for (size_t k = 0; k < np; k++) sj_free(docs[k]);
            free(docs);
            free(ps);
            np = (size_t)tr_u(in);
            docs = calloc(np + 1, sizeof *docs);
            ps = calloc(np + 1, sizeof *ps);
            if (!docs || !ps) {
                ok = false;
                np = 0;
                break;
            }
            for (size_t k = 0; k < np; k++) {
                size_t l;
                const char *t = th_bytes(in, &l);
                docs[k] = sj_parse(t, l);
                if (!docs[k]) {
                    ok = false;
                    break;
                }
                th_pipe_of(docs[k], &ps[k]);
            }
        }
        int64_t t = tr_i(in);
        if (ok) ok = st_fluxhist_tick(h, ps, np, t);
    }
    for (size_t k = 0; k < np; k++) sj_free(docs[k]);
    free(docs);
    free(ps);
    int64_t now = tr_i(in);
    uint64_t minutes = tr_u(in), mp = tr_u(in), hours = tr_u(in);
    if (ok) {
        sj *hi = st_fluxhist_history(h, now, minutes, (size_t)mp);
        sj *re = st_fluxhist_report(h, now, hours, no_signal, nullptr);
        ok = hi && re;
        if (ok) {
            out_json(out, hi);
            out_json(out, re);
        }
        sj_free(hi);
        sj_free(re);
    }
    st_fluxhist_free(h);
    return ok;
}

/* `journal-etats.jsonl` relu : identifiant et horodatage masqués (comme l'oracle). */
static void masque_etats(sb_t *out, const char *p, size_t n)
{
    ge_ds d = {0};
    ge_lines it;
    ge_lines_init(&it, p, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        sj *v = sj_parse(l.p, l.n);
        if (v && sj_get(v, "id") == nullptr && sj_get(v, "at_utc") == nullptr) {
            sj_write(&d, v);
        } else if (v) {
            if (sj_get(v, "id")) sj_set(v, "id", sj_str("#"));
            if (sj_get(v, "at_utc")) sj_set(v, "at_utc", sj_str("#"));
            sj_write(&d, v);
        } else {
            ge_ds_catn(&d, l.p, l.n);
        }
        sj_free(v);
        ge_ds_ch(&d, '\n');
    }
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}

static bool h_etats(tr_t *in, sb_t *out)
{
    char dir[512], p[700];
    srx_base(dir, sizeof dir, "etats");
    srx_rm_rf(dir);
    srx_mkdir_p(dir);
    uint64_t n = tr_u(in);
    bool ok = true;
    st_etats_mem mem = {0};
    for (uint64_t k = 0; ok && k < n; k++) {
        size_t l;
        const char *t = th_bytes(in, &l);
        int64_t now = tr_i(in);
        sj *v = sj_parse(t, l);
        if (!v) {
            ok = false;
            break;
        }
        sb_b(out, st_etats_tick(dir, v, now, &mem));
        if (mem.has_since)
            sb_i(out, mem.since_ms);
        else
            sb_none(out);
        sb_xs(out, mem.reason ? mem.reason : "");
        sb_xs(out, mem.cause ? mem.cause : "");
        sb_b(out, mem.open);
        sj_free(v);
    }
    st_etats_mem_free(&mem);
    snprintf(p, sizeof p, "%s/%s", dir, ST_ETATS_FILE);
    size_t fl;
    char *f = srx_slurp(p, &fl);
    masque_etats(out, f ? f : "", fl);
    free(f);
    srx_rm_rf(dir);
    return ok;
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void of_masque(sb_t *out, const char *id, int64_t since)
{
    sj *v = st_sigqual_of_id(id, since);
    if (v && sj_get(v, "at_ms")) sj_set(v, "at_ms", sj_u64(0));
    if (v) out_json(out, v);
    sj_free(v);
}

static bool h_sigqual(tr_t *in, sb_t *out)
{
    setenv("STATION_SIGQC_WINDOW_S", "10", 1);
    uint64_t n = tr_u(in);
    struct event_base *b = event_base_new();
    st_sigqual_task **t = case_alloc((n + 1) * sizeof *t);
    char **ids = case_alloc((n + 1) * sizeof *ids);
    bool ok = b != nullptr;
    for (uint64_t k = 0; k < n; k++) {
        ids[k] = th_str(in);
        double e[3];
        bool has = !tr_none(in);
        if (has)
            for (int q = 0; q < 3; q++) e[q] = tr_f(in);
        t[k] = ok ? st_sigqual_task_start(b, ids[k], has ? e : nullptr, nullptr, nullptr, 0) : nullptr;
        if (!t[k]) ok = false;
        uint64_t nf = tr_u(in);
        for (uint64_t f = 0; f < nf; f++) {
            size_t l;
            const char *fr = th_bytes(in, &l);
            if (t[k] && !st_sigqual_task_frame(t[k], (const uint8_t *)fr, l)) ok = false;
        }
    }
    int64_t start = mono_ms();
    while (ok && mono_ms() - start < 16500) {
        struct timeval tv = {0, 20000};
        event_base_loopexit(b, &tv);
        event_base_dispatch(b);
    }
    for (uint64_t k = 0; ok && k < n; k++) {
        of_masque(out, ids[k], 0);
        of_masque(out, ids[k], INT64_MAX);
    }
    for (uint64_t k = 0; k < n; k++)
        if (t[k]) {
            st_sigqual_task_close(t[k]);
            st_sigqual_task_free(t[k]);
        }
    if (b) event_base_free(b);
    return ok;
}

const handler_t LOOP_HANDLERS[] = {
    {"srx_fluxhist", h_fluxhist},
    {"srx_etats", h_etats},
    {"srx_sigqual", h_sigqual},
    {nullptr, nullptr},
};
