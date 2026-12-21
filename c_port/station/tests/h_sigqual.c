/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : sigqual.rs (machine à états de `run`, `of`, `window_ms`). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_sigqual.h"
#include "st_th.h"

static bool h_window_ms(tr_t *in, sb_t *out)
{
    if (tr_none(in)) {
        sb_i(out, st_sigqual_window_ms(nullptr));
    } else {
        char *s = th_str(in);
        sb_i(out, st_sigqual_window_ms(s));
    }
    return true;
}

static bool h_sigqual(tr_t *in, sb_t *out)
{
    double d[3];
    bool has = !tr_none(in);
    if (has)
        for (int z = 0; z < 3; z++) d[z] = tr_f(in);
    int64_t t0 = tr_i(in);
    int64_t window = tr_i(in);
    st_sigqual *s = malloc(sizeof *s);
    if (!s) return false;
    st_sigqual_init(s, has ? d : nullptr, t0);
    uint64_t n = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; k < n && ok; k++) {
        uint64_t op = tr_u(in);
        if (op == 0) {
            size_t l;
            uint8_t *f = tr_x(in, &l);
            int64_t now = tr_i(in);
            ok = st_sigqual_frame(s, f, l, now);
        } else if (op == 1) {
            ok = st_sigqual_tick(s, tr_i(in), window);
        } else {
            sj *v = st_sigqual_of(s, tr_i(in));
            if (!v) {
                ok = false;
                break;
            }
            ge_ds dd = {0};
            sj_write(&dd, v);
            sb_x(out, dd.s, dd.len);
            ge_ds_free(&dd);
            sj_free(v);
        }
    }
    st_sigqual_free(s);
    free(s);
    return ok;
}

const handler_t SIGQUAL_HANDLERS[] = {
    {"st_sigqual_window_ms", h_window_ms},
    {"st_sigqual", h_sigqual},
    {nullptr, nullptr},
};
