/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : position_report.rs, table Unicode. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_position_report.h"
#include "station/st_unicode.h"
#include "st_th.h"

static bool h_report(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_pr_parsed p;
    const char *err;
    st_pr_status r = st_pr_parse(t, n, &p, &err);
    if (r == ST_PR_NOMEM) return false;
    if (r == ST_PR_PANIC) {
        sb_tok(out, "P");
        return true;
    }
    if (r == ST_PR_ERR) {
        sb_tok(out, "E");
        sb_x(out, err, strlen(err));
        return true;
    }
    ge_ds d = {0};
    st_pr_json(&d, &p);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    st_pr_free(&p);
    return true;
}

static bool h_unicode(tr_t *in, sb_t *out)
{
    (void)tr_u(in);
    size_t n;
    const char *s = th_bytes(in, &n);
    ge_ds up = {0}, low = {0};
    st_str_upper(&up, s, n);
    st_str_lower_simple(&low, s, n);
    uint8_t *props = case_alloc(n + 1);
    size_t k = 0, i = 0;
    while (i < n) {
        uint32_t cp;
        size_t l = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (!l) return false;
        props[k++] = (uint8_t)(st_is_alphabetic(cp) | (st_is_numeric(cp) << 1));
        i += l;
    }
    sb_x(out, up.s, up.len);
    sb_x(out, props, k);
    sb_x(out, low.s, low.len);
    ge_ds_free(&up);
    ge_ds_free(&low);
    return true;
}

const handler_t RAPPORT_HANDLERS[] = {
    {"st_position_report", h_report},
    {"st_unicode", h_unicode},
    {nullptr, nullptr},
};
