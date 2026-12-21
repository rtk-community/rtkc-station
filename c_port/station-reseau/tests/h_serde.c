/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : extracteur Json<T> d'axum (st_serde). */
#include <stdlib.h>
#include <string.h>

#include "rd_mon.h"
#include "station/st_serde.h"

static bool run(tr_t *in, sb_t *out, const char *name, const sf_field *f, size_t nf)
{
    size_t n;
    const char *b = th_bytes(in, &n);
    sf_value v[4];
    ge_ds m = {0};
    int r = st_serde_struct(b, n, name, f, nf, v, &m);
    if (r < 0) return false;
    sb_u(out, (uint64_t)r);
    if (r) {
        sb_ds(out, &m);
        return true;
    }
    for (size_t i = 0; i < nf; i++) {
        if (f[i].kind == SF_USIZE)
            sb_u(out, v[i].u);
        else
            sb_x(out, v[i].s ? v[i].s : "", v[i].s ? v[i].sn : 0);
    }
    st_serde_values_free(v, nf);
    ge_ds_free(&m);
    return true;
}

static bool h_login(tr_t *in, sb_t *out)
{
    static const sf_field F[] = {{"password", SF_STRING, true}};
    return run(in, out, "LoginRequest", F, 1);
}

static bool h_report(tr_t *in, sb_t *out)
{
    static const sf_field F[] = {{"text", SF_STRING, false}};
    return run(in, out, "ReportText", F, 1);
}

static bool h_delete(tr_t *in, sb_t *out)
{
    static const sf_field F[] = {{"pipeline", SF_STRING, false}, {"index", SF_USIZE, false}, {"path", SF_STRING, false}};
    return run(in, out, "RecordsDelete", F, 3);
}

static bool h_logout(tr_t *in, sb_t *out)
{
    static const sf_field F[] = {{"id", SF_OPT_STRING, true}, {"all", SF_BOOL, true}};
    size_t n;
    const char *b = th_bytes(in, &n);
    sf_value v[2];
    ge_ds m = {0};
    int r = st_serde_struct(b, n, "SessionLogout", F, 2, v, &m);
    ge_ds_free(&m);
    if (r < 0) return false;
    if (r) {
        sb_u(out, 1);
        return true;
    }
    sb_u(out, 0);
    if (v[0].present && !v[0].is_null)
        sb_x(out, v[0].s, v[0].sn);
    else
        sb_none(out);
    sb_b(out, v[1].present && v[1].b);
    st_serde_values_free(v, 2);
    return true;
}

static bool h_ssr(tr_t *in, sb_t *out)
{
    static const sf_field F[] = {{"in_service", SF_BOOL, false}, {"level", SF_OPT_STRING, true},
                                 {"title", SF_OPT_STRING, true},     {"reason", SF_OPT_STRING, true},
                                 {"cause", SF_OPT_STRING, true},     {"todo", SF_OPT_STRING, true}};
    size_t n;
    const char *b = th_bytes(in, &n);
    sf_value v[6];
    ge_ds m = {0};
    int r = st_serde_struct_deny(b, n, "SsrState", F, 6, v, &m);
    if (r < 0) return false;
    sb_u(out, (uint64_t)r);
    if (r) {
        sb_ds(out, &m);
        return true;
    }
    sb_b(out, v[0].b);
    st_serde_values_free(v, 6);
    ge_ds_free(&m);
    return true;
}

#include "station/st_pairing.h"

static bool h_pair(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    ge_ds v = {0}, e = {0};
    if (st_pair_normalize(s, n, &v, &e)) {
        sb_u(out, 1);
        sb_ds(out, &v);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&v);
    ge_ds_free(&e);
    return true;
}

const handler_t SERDE_HANDLERS[] = {
    {"st_serde_ssr", h_ssr},
    {"st_pair_norm", h_pair},
    {"st_serde_login", h_login},
    {"st_serde_report", h_report},
    {"st_serde_delete", h_delete},
    {"st_serde_logout", h_logout},
    {nullptr, nullptr},
};
