/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité d'update.rs (voir oracle-station-majour/src/m_update.rs). */
#include "mj_th.h"

#include "station/st_system.h"
#include "station/st_update.h"

static sj *json_in(tr_t *in)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    return sj_parse(p, n);
}

static bool h_identity(tr_t *in, sb_t *out)
{
    char arch[32];
    const char *e = st_upd_identity(tr_b(in), arch);
    sb_xs(out, e);
    sb_xs(out, arch);
    return true;
}

static bool h_canonical(tr_t *in, sb_t *out)
{
    sj *v = json_in(in);
    if (!v) return false;
    ge_ds d = {0};
    st_update_canonical(&d, v);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    sj_free(v);
    return true;
}

static bool h_keyvalid(tr_t *in, sb_t *out)
{
    size_t n;
    const char *k = th_bytes(in, &n);
    sb_b(out, st_upd_public_key_valid(k, n));
    return true;
}

static bool h_verify(tr_t *in, sb_t *out)
{
    size_t pn, sn;
    const char *p = th_bytes(in, &pn);
    sj *m = json_in(in);
    const char *s = th_bytes(in, &sn);
    if (!m) return false;
    sb_b(out, st_update_verify(p, pn, m, s, sn));
    sj_free(m);
    return true;
}

static bool h_announce(tr_t *in, sb_t *out)
{
    sj *b = json_in(in);
    char *key = th_str(in), *ed = th_str(in), *ar = th_str(in), *inst = th_str(in);
    if (!b) return false;
    ge_ds e = {0};
    bool ok = st_upd_check_announce(b, key, ed, ar, inst, &e);
    mj_res(out, ok, &e);
    ge_ds_free(&e);
    sj_free(b);
    return true;
}

static bool h_binary(tr_t *in, sb_t *out)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    sj *m = json_in(in);
    if (!m) return false;
    ge_ds e = {0};
    bool ok = st_upd_check_binary((const uint8_t *)p, n, m, &e);
    mj_res(out, ok, &e);
    ge_ds_free(&e);
    sj_free(m);
    return true;
}

static unsigned NUM;

static bool h_apply(tr_t *in, sb_t *out)
{
    size_t sn, vn, bn;
    const char *sc = th_bytes(in, &sn), *v = th_bytes(in, &vn), *b = th_bytes(in, &bn);
    sj *p = json_in(in);
    if (!p) return false;
    char root[256], base[300];
    mj_racine(root, sizeof root, NUM++);
    bool ok = mj_scene(root, sc, sn);
    snprintf(base, sizeof base, "%s/base", root);
    ge_ds e = {0}, r = {0};
    if (ok) {
        bool a = st_upd_apply(base, v, vn, (const uint8_t *)b, bn, p, nullptr, nullptr, &e);
        mj_res(out, a, &e);
        mj_releve(&r, root);
        sb_x(out, r.s ? r.s : "", r.len);
    }
    ge_ds_free(&e);
    ge_ds_free(&r);
    sj_free(p);
    sm_rm_rf(root);
    return ok;
}

static bool h_start(tr_t *in, sb_t *out)
{
    size_t sn;
    const char *sc = th_bytes(in, &sn);
    char ours[65];
    if (!st_upd_self_sha256(ours)) return false;
    /* « @sha » (hex 40736861) remplacé par le SHA-256 de l'exécutable en cours */
    ge_ds hx = {0}, reel = {0};
    for (int i = 0; i < 64; i++) st_ds_printf(&hx, "%02x", (uint8_t)ours[i]);
    sm_replace(&reel, sc, sn, "40736861", 8, hx.s);
    char root[256], base[300];
    mj_racine(root, sizeof root, NUM++);
    bool ok = mj_scene(root, reel.s ? reel.s : "", reel.len);
    snprintf(base, sizeof base, "%s/base", root);
    if (ok) {
        sj *pd, *rb;
        st_upd_start_state(base, ours, &pd, &rb);
        sj *v[2] = {pd, rb};
        for (int k = 0; k < 2; k++) {
            sb_b(out, v[k] != nullptr);
            ge_ds d = {0}, m = {0};
            if (v[k]) sj_write(&d, v[k]);
            sm_replace(&m, d.s ? d.s : "", d.len, ours, 64, "@sha");
            sb_x(out, m.s ? m.s : "", m.len);
            ge_ds_free(&d);
            ge_ds_free(&m);
            sj_free(v[k]);
        }
    }
    ge_ds_free(&hx);
    ge_ds_free(&reel);
    sm_rm_rf(root);
    st_log_clear(); /* journal et filtre RUST_LOG (globaux) rendus à chaque cas */
    return ok;
}

const handler_t UPDATE_HANDLERS[] = {
    {"smj_upd_identity", h_identity},
    {"smj_upd_canonical", h_canonical},
    {"smj_upd_keyvalid", h_keyvalid},
    {"smj_upd_verify", h_verify},
    {"smj_upd_announce", h_announce},
    {"smj_upd_binary", h_binary},
    {"smj_upd_apply", h_apply},
    {"smj_upd_start", h_start},
    {nullptr, nullptr},
};
