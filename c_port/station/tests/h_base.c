/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : JSON (serde_json::Value), backoff.rs, capacity.rs. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_backoff.h"
#include "station/st_capacity.h"
#include "station/st_json.h"
#include "st_th.h"

static bool h_sj_parse(tr_t *in, sb_t *out)
{
    size_t n;
    uint8_t *t = tr_x(in, &n);
    sj *v = sj_parse((const char *)t, n);
    if (!v) {
        sb_tok(out, "E");
        return true;
    }
    ge_ds a = {0}, b = {0};
    sj_write(&a, v);
    sj_write_pretty(&b, v);
    sb_x(out, a.s, a.len);
    sb_x(out, b.s, b.len);
    /* clone et égalité */
    sj *c = sj_clone(v);
    C_CHECK(c && sj_eq(c, v), "sj_clone == original");
    sj_free(c);
    ge_ds_free(&a);
    ge_ds_free(&b);
    sj_free(v);
    return true;
}

static bool h_backoff(tr_t *in, sb_t *out)
{
    st_backoff b;
    st_backoff_init(&b);
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        uint64_t op = tr_u(in);
        if (op == 1) {
            st_dur d = {tr_u(in), (uint32_t)tr_u(in)};
            st_backoff_session_ended(&b, d);
            sb_u(out, st_backoff_attempts(&b));
        } else {
            st_cause c = (st_cause)tr_u(in);
            double j = tr_f(in);
            st_backoff_decision d = st_backoff_next(&b, c, j);
            sb_u(out, d.wait.secs);
            sb_u(out, d.wait.nanos);
            sb_b(out, d.conflict_hint);
            sb_u(out, st_backoff_attempts(&b));
        }
    }
    return true;
}

static size_t taille(tr_t *in)
{
    uint64_t v = tr_u(in);
    if (v > SIZE_MAX) {
        in->err = true;
        return 0;
    }
    return (size_t)v;
}

static void read_inputs(tr_t *in, st_cap_inputs *m)
{
    memset(m, 0, sizeof *m);
    if (!tr_none(in)) m->model = th_str(in);
    m->has_model = m->model != nullptr;
    m->arch = th_str(in);
    /* Cœurs et récepteurs : `usize` du Rust, `size_t` ici. L'oracle (64 bits) en tire jusqu'à
     * 2^64 − 1 ; sur une machine 32 bits, une valeur au-delà de SIZE_MAX n'est pas représentable :
     * l'entrée est refusée (le cas compte comme écart, « entrée mal lue »), jamais tronquée en
     * silence. Écart d'architecture déclaré : c_port/docs/station-calculs-musl.md ; comportement
     * 32 bits vérifié par c_capacite32.c. */
    m->cores = taille(in);
    if (!tr_none(in)) {
        m->has_mem_total = true;
        m->mem_total_mb = tr_u(in);
    }
    if (!tr_none(in)) {
        m->has_mem_available = true;
        m->mem_available_mb = tr_u(in);
    }
    if (!tr_none(in)) {
        m->has_load1 = true;
        m->load1 = tr_f(in);
    }
    m->receivers = taille(in);
    m->ssr = tr_b(in);
    if (!tr_none(in)) {
        m->has_max_latency = true;
        m->max_latency_ms = tr_i(in);
    }
    m->lagged_frames = tr_u(in);
}

static void out_verdict(sb_t *out, st_cap_verdict *v)
{
    ge_ds d = {0};
    st_cap_verdict_json(&d, v);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    st_cap_verdict_free(v);
}

static bool h_cap_evaluate(tr_t *in, sb_t *out)
{
    st_cap_inputs m;
    read_inputs(in, &m);
    st_cap_verdict v;
    if (!st_cap_evaluate(&m, &v)) return false;
    out_verdict(out, &v);
    return true;
}

static bool h_cap_current(tr_t *in, sb_t *out)
{
    st_cap_inputs m;
    read_inputs(in, &m);
    size_t n;
    uint8_t *t = tr_x(in, &n);
    bool ssr = tr_b(in);
    sj *s = sj_parse((const char *)t, n);
    if (!s) return false;
    st_cap_verdict v;
    bool ok = st_cap_current_with(&m, s, ssr, &v);
    sj_free(s);
    if (!ok) return false;
    out_verdict(out, &v);
    return true;
}

static bool h_cap_meminfo(tr_t *in, sb_t *out)
{
    char *key = th_str(in);
    size_t n;
    uint8_t *t = tr_x(in, &n);
    uint64_t mb;
    if (st_cap_meminfo(key, (const char *)t, n, &mb))
        sb_u(out, mb);
    else
        sb_none(out);
    return true;
}

const handler_t BASE_HANDLERS[] = {
    {"sj_parse", h_sj_parse},
    {"st_backoff", h_backoff},
    {"st_capacity_evaluate", h_cap_evaluate},
    {"st_capacity_current", h_cap_current},
    {"st_capacity_meminfo", h_cap_meminfo},
    {nullptr, nullptr},
};
