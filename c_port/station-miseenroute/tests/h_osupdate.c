/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité des parties pures d'osupdate.rs (voir oracle-station-miseenroute/src/m_osupdate.rs). */
#include "sm_th.h"

#include "station/st_osupdate.h"

static bool h_parse(tr_t *in, sb_t *out)
{
    size_t sn, pn;
    const char *s = th_bytes(in, &sn), *p = th_bytes(in, &pn);
    int64_t now = tr_i(in);
    st_os_progress pr;
    if (!st_os_parse(s, sn, p, pn, now, &pr)) return false;
    sj *j = st_os_progress_json(&pr);
    if (!j) return false;
    /* serde_json::to_string de la structure : ordre des champs de Progress */
    static const char *const ORDRE[] = {"phase", "action", "started_unix", "finished_unix", "pct",
                                        "step", "reboot_required", "failed_step", "log_tail"};
    ge_ds d = {0};
    ge_ds_ch(&d, '{');
    for (size_t k = 0; k < 9; k++) {
        if (k) ge_ds_ch(&d, ',');
        st_ds_printf(&d, "\"%s\":", ORDRE[k]);
        sj_write(&d, sj_get(j, ORDRE[k]));
    }
    ge_ds_ch(&d, '}');
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    sj_free(j);
    st_os_progress_free(&pr);
    return true;
}

static bool h_sim(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    char **v;
    size_t np;
    if (!st_os_parse_simulation(t, n, &v, &np)) return false;
    sb_u(out, np);
    for (size_t i = 0; i < 2 * np; i++) {
        sb_xs(out, v[i]);
        free(v[i]);
    }
    free(v);
    return true;
}

static bool h_kernel(tr_t *in, sb_t *out)
{
    const char *r = th_str(in);
    uint64_t n = tr_u(in);
    const char **v = case_alloc((n + 1) * sizeof *v);
    for (uint64_t k = 0; k < n; k++) v[k] = th_str(in);
    sb_b(out, st_os_newer_kernel(r, v, (size_t)n));
    return true;
}

const handler_t OSUPDATE_HANDLERS[] = {
    {"sm_os_parse", h_parse},
    {"sm_os_sim", h_sim},
    {"sm_os_kernel", h_kernel},
    {nullptr, nullptr},
};
