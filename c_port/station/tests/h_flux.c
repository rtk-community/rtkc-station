/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : fluxhist.rs (sample, columns, report_of) et agents::cn0_by_band. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_fluxhist.h"
#include "st_th.h"
#include "st_th_state.h"

static void out_json(sb_t *out, sj *v)
{
    ge_ds d = {0};
    sj_write(&d, v);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    sj_free(v);
}

static bool finish(tr_t *in, sb_t *out, st_flux_point *pts, size_t np)
{
    uint64_t mp = tr_u(in);
    int64_t from = tr_i(in);
    int64_t to = tr_i(in);
    const st_flux_point **refs = case_alloc((np + 1) * sizeof *refs);
    for (size_t k = 0; k < np; k++) refs[k] = &pts[k];
    sj *c = st_flux_columns(refs, np, (size_t)mp);
    sj *r = st_flux_report_of(refs, np, from, to);
    if (!c || !r) {
        sj_free(c);
        sj_free(r);
        return false;
    }
    out_json(out, c);
    out_json(out, r);
    return true;
}

static bool h_flux(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    st_flux_chain ch;
    st_flux_chain_init(&ch);
    st_flux_point *pts = calloc(n + 1, sizeof *pts);
    size_t np = 0;
    bool ok = pts != nullptr;
    for (uint64_t k = 0; ok && k < n; k++) {
        size_t l;
        const char *t = th_bytes(in, &l);
        int64_t now = tr_i(in);
        sj *v = sj_parse(t, l);
        if (!v) {
            ok = false;
            break;
        }
        st_pipeline_status p;
        th_pipe_of(v, &p);
        bool oom;
        bool some = st_flux_sample(&ch, &p, now, &pts[np], &oom);
        sj_free(v);
        if (oom) ok = false;
        sb_u(out, some);
        if (some) np++;
    }
    if (ok) ok = finish(in, out, pts, np);
    for (size_t k = 0; k < np; k++) st_flux_point_free(&pts[k]);
    free(pts);
    st_flux_chain_free(&ch);
    return ok;
}

static bool h_flux_points(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    st_flux_point *pts = case_alloc((n + 1) * sizeof *pts);
    for (uint64_t k = 0; k < n; k++) {
        st_flux_point *p = &pts[k];
        memset(p, 0, sizeof *p);
        p->t = tr_i(in);
        p->in_bps = (float)tr_f(in);
        p->has_latency = true;
        p->latency_ms = (float)tr_f(in);
        p->n_types = (size_t)tr_u(in);
        p->types = case_alloc((p->n_types + 1) * sizeof *p->types);
        for (size_t z = 0; z < p->n_types; z++) {
            p->types[z].type = (uint16_t)tr_u(in);
            p->types[z].rate = (float)tr_f(in);
        }
        p->n_sats = (size_t)tr_u(in);
        p->sats = case_alloc((p->n_sats + 1) * sizeof *p->sats);
        for (size_t z = 0; z < p->n_sats; z++) {
            p->sats[z].ch = (uint32_t)tr_u(in);
            p->sats[z].n = (uint16_t)tr_u(in);
        }
        p->n_cn0 = (size_t)tr_u(in);
        p->cn0 = case_alloc((p->n_cn0 + 1) * sizeof *p->cn0);
        for (size_t z = 0; z < p->n_cn0; z++) {
            p->cn0[z].ch = (uint32_t)tr_u(in);
            p->cn0[z].v = (float)tr_f(in);
        }
    }
    int64_t from = tr_i(in);
    int64_t to = tr_i(in);
    const st_flux_point **refs = case_alloc((n + 1) * sizeof *refs);
    for (size_t k = 0; k < n; k++) refs[k] = &pts[k];
    sj *c = st_flux_columns(refs, (size_t)n, 1);
    sj *r = st_flux_report_of(refs, (size_t)n, from, to);
    if (!c || !r) return false;
    out_json(out, c);
    out_json(out, r);
    return true;
}

const handler_t FLUX_HANDLERS[] = {
    {"st_fluxhist", h_flux},
    {"st_fluxhist_points", h_flux_points},
    {nullptr, nullptr},
};
