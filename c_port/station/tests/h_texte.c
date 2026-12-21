/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : diag/redact.rs (+ system::redact), reports.rs (partie pure). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_json.h"
#include "station/st_redact.h"
#include "station/st_reports.h"
#include "st_th.h"

static void out_owned(sb_t *out, char *s, size_t n)
{
    sb_x(out, s, n);
    free(s);
}

static bool h_redact_text(tr_t *in, sb_t *out)
{
    size_t n, a, b;
    const char *s = th_bytes(in, &n);
    char *x = st_system_redact(s, n, &a);
    char *y = st_redact_text(s, n, &b);
    if (!x || !y) {
        free(x);
        free(y);
        return false;
    }
    out_owned(out, x, a);
    out_owned(out, y, b);
    return true;
}

static bool h_secret_name(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    sb_b(out, st_redact_secret_name(s, n));
    return true;
}

static bool h_redact_json(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    sj *v = sj_parse(s, n);
    if (!v || !st_redact_json(v)) {
        sj_free(v);
        return false;
    }
    ge_ds d = {0};
    sj_write(&d, v);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    sj_free(v);
    return true;
}

static bool h_scrub(tr_t *in, sb_t *out)
{
    size_t n, m;
    const char *s = th_bytes(in, &n);
    char *r = st_reports_scrub(s, n, &m);
    if (!r) return false;
    out_owned(out, r, m);
    return true;
}

static bool h_fingerprint(tr_t *in, sb_t *out)
{
    size_t cn, mn, r;
    const char *c = th_bytes(in, &cn);
    const char *m = th_bytes(in, &mn);
    char *f = st_reports_fingerprint(c, cn, m, mn, &r);
    if (!f) return false;
    out_owned(out, f, r);
    return true;
}

static bool h_hour_filter(tr_t *in, sb_t *out)
{
    st_hour_filter f;
    st_hour_filter_init(&f);
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        int64_t t = tr_i(in);
        size_t l;
        const char *fp = th_bytes(in, &l);
        sb_b(out, st_hour_filter_admit(&f, t, fp, l));
    }
    st_hour_filter_free(&f);
    return true;
}

static bool h_body(tr_t *in, sb_t *out)
{
    char *lv = th_str(in), *code = th_str(in), *msg = th_str(in);
    st_report r = {lv, code, msg};
    char *sw = th_str(in), *id = th_str(in), *when = th_str(in);
    sj *v = st_reports_body(&r, sw, id, "linux-x86_64", when);
    if (!v) return false;
    ge_ds d = {0};
    sj_write(&d, v);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    sj_free(v);
    return true;
}

const handler_t TEXTE_HANDLERS[] = {
    {"st_redact_text", h_redact_text},
    {"st_redact_secret_name", h_secret_name},
    {"st_redact_json", h_redact_json},
    {"st_reports_scrub", h_scrub},
    {"st_reports_fingerprint", h_fingerprint},
    {"st_reports_hour_filter", h_hour_filter},
    {"st_reports_body", h_body},
    {nullptr, nullptr},
};
