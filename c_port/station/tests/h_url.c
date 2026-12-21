/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : url 2.5.8, idna 1.1.0, hub::check_url (voir oracle-station/src/m_url.rs). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_url.h"
#include "st_th.h"

static bool h_map(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    ge_ds a = {0}, b = {0}, c = {0};
    bool ok = st_idna_map_normalize(s, n, &a) && st_idna_normalize_validate(s, n, &b) && st_nfc(s, n, &c);
    if (ok) {
        sb_x(out, a.s ? a.s : "", a.len);
        sb_x(out, b.s ? b.s : "", b.len);
        sb_x(out, c.s ? c.s : "", c.len);
    }
    ge_ds_free(&a);
    ge_ds_free(&b);
    ge_ds_free(&c);
    return ok;
}

static bool h_idna(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    ge_ds o = {0};
    int r = st_idna_to_ascii((const uint8_t *)s, n, &o);
    if (r < 0) {
        ge_ds_free(&o);
        return false;
    }
    if (r == 0) {
        sb_tok(out, "ok");
        sb_x(out, o.s ? o.s : "", o.len);
    } else {
        sb_tok(out, "E");
    }
    ge_ds_free(&o);
    return true;
}

static void opt(sb_t *out, bool has, ge_sv v)
{
    if (has)
        sb_x(out, v.p, v.n);
    else
        sb_none(out);
}

static bool h_url(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_url u;
    st_url_err e = st_url_parse(s, n, &u);
    if (e == ST_URL_OOM) return false;
    if (e) {
        sb_tok(out, "E");
        sb_xs(out, st_url_err_text(e));
        return true;
    }
    sb_tok(out, "ok");
    sb_x(out, u.ser.s, u.ser.len);
    ge_sv v = st_url_scheme(&u);
    sb_x(out, v.p, v.n);
    v = st_url_username(&u);
    sb_x(out, v.p, v.n);
    bool h = st_url_password(&u, &v);
    opt(out, h, v);
    h = st_url_host_str(&u, &v);
    opt(out, h, v);
    sb_ou(out, u.has_port, u.port);
    v = st_url_path(&u);
    sb_x(out, v.p, v.n);
    h = st_url_query(&u, &v);
    opt(out, h, v);
    h = st_url_fragment(&u, &v);
    opt(out, h, v);
    sb_b(out, st_url_cannot_be_a_base(&u));
    st_url_free(&u);
    return true;
}

static bool h_check(tr_t *in, sb_t *out)
{
    size_t sn;
    const char *s = th_bytes(in, &sn);
    bool tls = false;
    ge_ds n = {0}, e = {0};
    if (st_hub_check_url(s, sn, &tls, &n, &e) == 0) {
        sb_tok(out, "ok");
        sb_b(out, tls);
        sb_x(out, n.s ? n.s : "", n.len);
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&n);
    ge_ds_free(&e);
    return true;
}

const handler_t URL_HANDLERS[] = {
    {"st_idna_map", h_map},
    {"st_idna", h_idna},
    {"st_url", h_url},
    {"st_check_url", h_check},
    {nullptr, nullptr},
};
