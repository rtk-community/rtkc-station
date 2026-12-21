/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : ubxcfg.rs. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_ubxcfg.h"
#include "st_th.h"

static bool h_key(tr_t *in, sb_t *out)
{
    uint32_t k = (uint32_t)tr_u(in);
    sb_u(out, st_ubx_key_size(k));
    ge_ds d = {0};
    st_ubx_key_name(&d, k);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    return true;
}

static bool h_frames(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    st_ubx_kv *it = case_alloc((n + 1) * sizeof *it);
    for (uint64_t k = 0; k < n; k++) {
        it[k].key = (uint32_t)tr_u(in);
        it[k].value = tr_i(in);
    }
    bool persist = tr_b(in);
    uint8_t **f;
    size_t *l, nf;
    bool ok = st_ubx_valset_frames(it, (size_t)n, persist, &f, &l, &nf);
    if (ok) {
        sb_u(out, nf);
        for (size_t k = 0; k < nf; k++) sb_x(out, f[k], l[k]);
    }
    for (size_t k = 0; f && k < nf; k++) free(f[k]);
    free(f);
    free(l);
    return ok;
}

static bool h_items(tr_t *in, sb_t *out)
{
    size_t n;
    uint8_t *f = tr_x(in, &n);
    st_ubx_kv *v;
    size_t nv;
    ge_ds e = {0};
    if (st_ubx_valset_items(f, n, &v, &nv, &e) == 0) {
        sb_u(out, nv);
        for (size_t k = 0; k < nv; k++) {
            sb_u(out, v[k].key);
            sb_i(out, v[k].value);
        }
        free(v);
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s, e.len);
    }
    ge_ds_free(&e);
    return true;
}

static uint8_t *exchange(void *ctx, const uint8_t *req, size_t n, size_t *rn)
{
    uint8_t *r = st_ubx_sim_handle(ctx, req, n, rn);
    if (r && *rn == 0) { /* pas de réponse : délai dépassé */
        free(r);
        return nullptr;
    }
    return r;
}

static bool h_diff(tr_t *in, sb_t *out)
{
    st_ubx_sim s;
    memset(&s, 0, sizeof s);
    uint64_t nv = tr_u(in);
    for (uint64_t k = 0; k < nv; k++) {
        uint32_t key = (uint32_t)tr_u(in);
        if (!st_ubx_sim_set(&s, key, tr_i(in))) return false;
    }
    s.n_unknown = (size_t)tr_u(in);
    s.unknown = malloc((s.n_unknown + 1) * sizeof *s.unknown);
    for (size_t k = 0; k < s.n_unknown; k++) s.unknown[k] = (uint32_t)tr_u(in);
    uint64_t nf = tr_u(in);
    const uint8_t **fr = case_alloc((nf + 1) * sizeof *fr);
    size_t *ln = case_alloc((nf + 1) * sizeof *ln);
    for (uint64_t k = 0; k < nf; k++) fr[k] = tr_x(in, &ln[k]);
    st_ubx_diff d;
    ge_ds e = {0};
    if (st_ubx_diff_run(fr, ln, (size_t)nf, exchange, &s, &d, &e) == 0) {
        ge_ds j = {0}, r = {0}, b = {0};
        st_ubx_diff_json(&j, &d);
        st_ubx_render(&r, &d);
        st_ubx_backup bk;
        if (st_ubx_backup_from_diff(&d, "/dev/ttyACM0", "2026-11-21T00:00:00Z", &bk)) {
            st_ubx_backup_json(&b, &bk);
            st_ubx_backup_free(&bk);
        }
        sb_x(out, j.s, j.len);
        sb_x(out, r.s, r.len);
        sb_x(out, b.s, b.len);
        ge_ds_free(&j);
        ge_ds_free(&r);
        ge_ds_free(&b);
        st_ubx_diff_free(&d);
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s, e.len);
    }
    ge_ds_free(&e);
    st_ubx_sim_free(&s);
    return true;
}

static bool h_load(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    char *path = th_str(in);
    st_ubx_backup b;
    ge_ds e = {0};
    int r = st_ubx_backup_load(t, n, path, &b, &e);
    if (r == 0) {
        ge_ds j = {0};
        st_ubx_backup_json(&j, &b);
        sb_x(out, j.s, j.len);
        ge_ds_free(&j);
        st_ubx_backup_free(&b);
    } else if (r == -1) {
        sb_tok(out, "E");
        sb_x(out, e.s, e.len);
    } else {
        sb_tok(out, "S");
    }
    ge_ds_free(&e);
    return true;
}

static bool h_find(tr_t *in, sb_t *out)
{
    size_t n;
    uint8_t *rx = tr_x(in, &n);
    st_ubx_kv *v;
    size_t nv;
    st_seen s = st_ubx_find_valget_reply(rx, n, &v, &nv);
    if (s == ST_SEEN_NONE) {
        sb_none(out);
    } else if (s == ST_SEEN_NAK) {
        sb_tok(out, "NAK");
    } else {
        sb_u(out, nv);
        for (size_t k = 0; k < nv; k++) {
            sb_u(out, v[k].key);
            sb_i(out, v[k].value);
        }
        free(v);
    }
    return true;
}

const handler_t UBX_HANDLERS[] = {
    {"st_ubx_key", h_key},
    {"st_ubx_valset_frames", h_frames},
    {"st_ubx_valset_items", h_items},
    {"st_ubx_diff", h_diff},
    {"st_ubx_backup_load", h_load},
    {"st_ubx_find_valget", h_find},
    {nullptr, nullptr},
};
