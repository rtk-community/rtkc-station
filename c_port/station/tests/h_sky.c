/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : sky.rs (flux RTCM simulés). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_sky.h"
#include "st_th.h"

static bool h_sky(tr_t *in, sb_t *out)
{
    st_sky s;
    if (tr_none(in)) {
        st_sky_new(&s, nullptr);
    } else {
        double d[3];
        for (int z = 0; z < 3; z++) d[z] = tr_f(in);
        st_sky_new(&s, d);
    }
    uint64_t n = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; k < n && ok; k++) {
        uint64_t op = tr_u(in);
        if (op == 0) {
            size_t l;
            uint8_t *f = tr_x(in, &l);
            int64_t now = tr_i(in);
            ok = st_sky_push(&s, f, l, now);
        } else if (op == 1) {
            int64_t now = tr_i(in);
            const st_sat_view *v;
            size_t nv;
            ok = st_sky_view(&s, now, &v, &nv);
            ge_ds d = {0};
            ge_ds_ch(&d, '[');
            for (size_t j = 0; ok && j < nv; j++) {
                if (j) ge_ds_ch(&d, ',');
                st_sat_view_json(&d, &v[j]);
            }
            ge_ds_ch(&d, ']');
            sb_x(out, d.s, d.len);
            ge_ds_free(&d);
            const char *ps = st_sky_position_source(&s);
            if (ps)
                sb_tok(out, ps);
            else
                sb_none(out);
        } else if (op == 2) {
            int64_t now = tr_i(in);
            st_auto_view v;
            if (st_sky_autonomous_view(&s, now, &v)) {
                for (int z = 0; z < 3; z++) sb_f(out, v.median_enu_m[z]);
                sb_u(out, v.n_solutions);
                sb_i(out, v.last_solution_ms);
            } else {
                sb_none(out);
            }
        } else if (op == 3) {
            uint64_t a = tr_u(in);
            uint64_t b = tr_u(in);
            sb_b(out, st_sky_begin_source(&s, (size_t)a, b));
        } else {
            st_sky_reset_source(&s);
        }
    }
    st_sky_free(&s);
    return ok;
}

const handler_t SKY_HANDLERS[] = {
    {"st_sky", h_sky},
    {nullptr, nullptr},
};
