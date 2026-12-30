/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de pilier.rs (voir oracle-station-diag/src/m_pilier.rs). */
#include "sd_th.h"

#include "station/st_pilier.h"

static bool h_window(tr_t *in, sb_t *out)
{
    const char *env = sd_opt_str(in);
    sb_i(out, st_pilier_window_of(env));
    return true;
}

static bool sortie(sb_t *out, const st_pilier *p, int64_t now, int64_t window_ms)
{
    sj *s = st_pilier_status(p, now, window_ms);
    if (!s) return false;
    sd_json(out, s);
    sj_free(s);
    st_pilier_cond *c;
    size_t n;
    if (!st_pilier_conditions(p, now, window_ms, &c, &n)) return false;
    sb_u(out, n);
    for (size_t k = 0; k < n; k++) {
        sb_xs(out, c[k].key);
        sb_tok(out, c[k].level);
        sb_xs(out, c[k].message);
        /* Propre au C : l'écart dit à la cloche suit la même règle. */
        double enu[3];
        const char *ref;
        if (st_pilier_ecart(p, c[k].key + strlen("pilier:"), now, enu, &ref) != (strcmp(c[k].level, "critical") ? 1 : 2)) return false;
    }
    st_pilier_conds_free(c, n);
    return true;
}

static bool h_pilier(tr_t *in, sb_t *out)
{
    const char *id = th_str(in), *ref = th_str(in);
    double exp[3], rp[3];
    bool has_exp = !tr_none(in);
    if (has_exp)
        for (int k = 0; k < 3; k++) exp[k] = tr_f(in);
    bool has_rp = !tr_none(in);
    if (has_rp)
        for (int k = 0; k < 3; k++) rp[k] = tr_f(in);
    int64_t window_ms = tr_i(in);
    bool other = tr_b(in);
    st_pilier *p = st_pilier_new();
    if (!p) return false;
    bool ok = true;
    if (other) {
        /* Une autre chaîne déjà suivie, créée comme une tâche puis remplie, comme l'oracle. */
        int64_t t_o = tr_i(in);
        double o[3] = {0, 0, 0};
        st_pilier_task *t0 = nullptr;
        ok = st_pilier_task_new(p, "autre", "x", o, nullptr, window_ms, &t0);
        st_pilier_task_free(t0);
        ge_track *tr = ok ? st_pilier_track(p, "autre") : nullptr;
        for (int64_t k = 0; tr && ok && k < 150; k++) {
            double v[3] = {0.05 * (double)(k >= 120), 0.0, 0.0};
            ok = ge_track_push(tr, t_o + k * 1000, v, nullptr) == GC_OK;
        }
    }
    st_pilier_task *t = nullptr;
    if (ok) ok = st_pilier_task_new(p, id, ref, has_exp ? exp : nullptr, has_rp ? rp : nullptr, window_ms, &t);
    uint64_t n = tr_u(in);
    uint64_t every = 1 + n / 12;
    int64_t last = 0;
    for (uint64_t k = 0; ok && k < n; k++) {
        bool r = tr_b(in);
        size_t len;
        const uint8_t *f = tr_x(in, &len);
        int64_t now = tr_i(in);
        last = now;
        if (t) ok = st_pilier_task_frame(t, r, f, len, now);
        if (ok && k % every == every - 1) ok = sortie(out, p, now, window_ms);
    }
    (void)last;
    int64_t fin = tr_i(in);
    if (ok) ok = sortie(out, p, fin, window_ms);
    st_pilier_task_free(t);
    st_pilier_free(p);
    return ok;
}

const handler_t PILIER_HANDLERS[] = {
    {"sd_pilier_window", h_window},
    {"sd_pilier", h_pilier},
    {nullptr, nullptr},
};
