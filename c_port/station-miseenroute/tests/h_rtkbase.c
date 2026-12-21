/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de rtkbase.rs (voir oracle-station-miseenroute/src/m_rtkbase.rs). */
#include "sm_th.h"

#include "station/st_rtkbase.h"

static bool h_enabled(tr_t *in, sb_t *out)
{
    size_t n;
    const char *l = th_bytes(in, &n);
    st_rtk_enabled e;
    ge_ds err = {0};
    if (st_rtk_enabled_parse(&e, l, n, &err)) {
        sb_b(out, true);
        for (size_t k = 0; k < 6; k++) sb_b(out, e.ntrip[k]);
        sb_b(out, e.local_caster);
        sb_b(out, e.rtcm_server);
        sb_b(out, e.file);
    } else {
        sb_b(out, false);
        sb_x(out, err.s ? err.s : "", err.len);
    }
    ge_ds_free(&err);
    return true;
}

static bool h_import(tr_t *in, sb_t *out)
{
    size_t tn;
    const char *text = th_bytes(in, &tn);
    st_rtk_options o = {0};
    o.has_enabled = tr_b(in);
    if (o.has_enabled) {
        for (size_t k = 0; k < 6; k++) o.enabled.ntrip[k] = tr_b(in);
        o.enabled.local_caster = tr_b(in);
        o.enabled.rtcm_server = tr_b(in);
        o.enabled.file = tr_b(in);
    }
    o.n_devices = (size_t)tr_u(in);
    st_rtk_device *dv = case_alloc((o.n_devices + 1) * sizeof *dv);
    for (size_t k = 0; k < o.n_devices; k++) {
        dv[k].id = th_str(in);
        dv[k].path = th_str(in);
    }
    o.devices = dv;
    o.n_rtcm_ready = (size_t)tr_u(in);
    const char **rr = case_alloc((o.n_rtcm_ready + 1) * sizeof *rr);
    for (size_t k = 0; k < o.n_rtcm_ready; k++) rr[k] = th_str(in);
    o.rtcm_ready = rr;
    o.master = tr_b(in);
    if (!tr_none(in)) o.receiver_cfg = th_bytes(in, &o.receiver_cfg_n);

    st_rtk_settings s;
    if (!st_rtk_parse_settings(&s, text, tn)) return false;
    ge_ds d = {0};
    for (size_t i = 0; i < s.n; i++) {
        st_ds_printf(&d, "[%s]\n", s.s[i].name);
        /* clés dans l'ordre de BTreeMap */
        size_t m = s.s[i].n;
        const st_rtk_kv **kv = case_alloc((m + 1) * sizeof *kv);
        for (size_t j = 0; j < m; j++) kv[j] = &s.s[i].kv[j];
        for (size_t a = 1; a < m; a++)
            for (size_t b = a; b > 0 && strcmp(kv[b - 1]->k, kv[b]->k) > 0; b--) {
                const st_rtk_kv *x = kv[b];
                kv[b] = kv[b - 1];
                kv[b - 1] = x;
            }
        for (size_t j = 0; j < m; j++) st_ds_printf(&d, "%s=%s\n", kv[j]->k, kv[j]->v);
    }
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    st_rtk_import imp;
    ge_ds err = {0};
    if (st_rtk_import_run(&s, &o, &imp, &err)) {
        sb_b(out, true);
        sb_x(out, imp.toml.s ? imp.toml.s : "", imp.toml.len);
        sb_u(out, imp.n_secrets);
        for (size_t k = 0; k < imp.n_secrets; k++) {
            sb_xs(out, imp.secrets[k].name);
            sb_xs(out, imp.secrets[k].content);
        }
        sb_u(out, imp.n_warnings);
        for (size_t k = 0; k < imp.n_warnings; k++) sb_xs(out, imp.warnings[k]);
        sb_u(out, imp.n_blocking);
        for (size_t k = 0; k < imp.n_blocking; k++) sb_xs(out, imp.blocking[k]);
        st_rtk_import_free(&imp);
    } else {
        sb_b(out, false);
        sb_x(out, err.s ? err.s : "", err.len);
    }
    ge_ds_free(&err);
    st_rtk_settings_free(&s);
    return true;
}

const handler_t RTKBASE_HANDLERS[] = {
    {"sm_rtk_enabled", h_enabled},
    {"sm_rtk_import", h_import},
    {nullptr, nullptr},
};
