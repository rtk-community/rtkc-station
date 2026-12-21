/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : garde.rs (partie pure). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_garde.h"
#include "st_th.h"

#define MS 1000000ull

static char *opt(tr_t *in) { return tr_none(in) ? nullptr : th_str(in); }

static bool h_host(tr_t *in, sb_t *out)
{
    size_t n;
    const char *h = th_bytes(in, &n);
    char *env = th_str(in);
    char **d;
    size_t nd;
    st_declared_hosts(env, &d, &nd);
    ge_ds name = {0};
    st_host_name(&name, h, n);
    sb_x(out, name.s ? name.s : "", name.len);
    ge_ds_free(&name);
    sb_b(out, st_host_allowed(h, n, d, nd));
    sb_u(out, nd);
    for (size_t k = 0; k < nd; k++) {
        sb_xs(out, d[k]);
        free(d[k]);
    }
    free(d);
    return true;
}

static bool h_origin(tr_t *in, sb_t *out)
{
    char *o = opt(in);
    char *h = opt(in);
    char *s = opt(in);
    char *m = th_str(in);
    char *u = opt(in);
    sb_b(out, st_origin_allowed(o, h, s));
    sb_b(out, st_is_write(m, u));
    return true;
}

static bool h_per_address(tr_t *in, sb_t *out)
{
    st_per_address p;
    st_per_address_init(&p);
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        uint64_t op = tr_u(in);
        char *key = th_str(in);
        uint64_t now = tr_u(in) * MS + 1000000000000ull;
        uint64_t s = 0;
        if (op == 3) {
            st_per_address_success(&p, key);
            continue;
        }
        bool has = op == 0 ? st_per_address_locked(&p, key, now, &s) : st_per_address_fail(&p, key, now, &s);
        sb_ou(out, has, s);
    }
    st_per_address_free(&p);
    return true;
}

static bool h_oubli(tr_t *in, sb_t *out)
{
    st_oubli o = {0};
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        uint64_t op = tr_u(in);
        uint64_t now = tr_u(in) * MS + 1000000000000ull;
        if (op == 0) {
            st_oubli_issue_with(&o, now, th_str(in));
        } else if (op == 1) {
            st_oubli_cancel(&o);
        } else {
            size_t l;
            const char *t = th_bytes(in, &l);
            sb_b(out, st_oubli_consume(&o, t, l, now));
        }
    }
    return true;
}

static bool h_hash(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    char h[65];
    st_token_hash(t, n, h);
    sb_xs(out, h);
    return true;
}

const handler_t GARDE_HANDLERS[] = {
    {"st_garde_host", h_host},
    {"st_garde_origin", h_origin},
    {"st_garde_per_address", h_per_address},
    {"st_garde_oubli", h_oubli},
    {"st_token_hash", h_hash},
    {nullptr, nullptr},
};
