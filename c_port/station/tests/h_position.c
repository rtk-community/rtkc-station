/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : position.rs. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_position.h"
#include "st_th.h"

static bool h_view(tr_t *in, sb_t *out)
{
    size_t n, m;
    const char *t = th_bytes(in, &n);
    const char *s = th_bytes(in, &m);
    bool precise = tr_b(in);
    st_config c;
    if (!st_config_parse(t, n, &c)) return false;
    sj *st = sj_parse(s, m);
    sj *v = st ? st_position_view(&c, st, precise) : nullptr;
    bool ok = v != nullptr;
    if (ok) {
        ge_ds d = {0};
        sj_write(&d, v);
        sb_x(out, d.s, d.len);
        ge_ds_free(&d);
    }
    sj_free(v);
    sj_free(st);
    st_config_free(&c);
    return ok;
}

const handler_t POSITION_HANDLERS[] = {
    {"st_position_view", h_view},
    {nullptr, nullptr},
};
