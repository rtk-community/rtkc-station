/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité des parties pures de setup.rs (voir oracle-station-miseenroute/src/m_setup.rs). */
#include "sm_th.h"

#include "station/st_setup.h"

static bool h_mean_std(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    st_accum a = {0};
    for (uint64_t k = 0; k < n; k++) {
        double p[3];
        for (size_t j = 0; j < 3; j++) p[j] = tr_f(in);
        st_accum_push(&a, p);
    }
    sb_u(out, a.n);
    sb_b(out, a.n == 0);
    double l[3], s[3];
    if (!st_accum_result(&a, l, s)) {
        sb_none(out);
        return true;
    }
    for (size_t k = 0; k < 3; k++) sb_fc(out, l[k]);
    for (size_t k = 0; k < 3; k++) sb_fc(out, s[k]);
    return true;
}

const handler_t SETUP_HANDLERS[] = {
    {"sm_mean_std", h_mean_std},
    {nullptr, nullptr},
};
