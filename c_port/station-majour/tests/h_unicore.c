/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de firmware_unicore.rs (voir oracle-station-majour/src/m_unicore.rs). */
#include "mj_th.h"

#include <unistd.h>

#include "station/st_firmware_unicore.h"
#include "station/st_update.h"
#include "../src/mj_rxlink.h"

/* h_firmware.c */
void mj_masque_ms(ge_ds *out, const char *s, size_t n);
void mj_masque_date(ge_ds *out, const char *s, size_t n);
typedef struct mj_mock mj_mock;
mj_mock *mj_mock_new(tr_t *in);
st_rxlink *mj_mock_link(mj_mock *m);
void mj_mock_end(mj_mock *m, sb_t *out);

static bool h_product(tr_t *in, sb_t *out)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    char *s = st_fwu_pkg_product((const uint8_t *)p, n);
    sb_b(out, s != nullptr);
    if (s) sb_xs(out, s);
    free(s);
    return true;
}

static bool h_version(tr_t *in, sb_t *out)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    ge_ds t = {0};
    mj_lossy(&t, p, n);
    st_fwu_version v;
    if (st_fwu_version_parse(t.s ? t.s : "", t.len, &v)) {
        uint64_t b;
        bool hb = st_fwu_version_build(&v, &b);
        sb_b(out, true);
        sb_x(out, v.model.p, v.model.n);
        sb_x(out, v.firmware.p, v.firmware.n);
        sb_ou(out, hb, b);
        st_fwu_version_free(&v);
    } else {
        sb_b(out, false);
    }
    ge_ds_free(&t);
    return true;
}

static bool h_packet(tr_t *in, sb_t *out)
{
    uint8_t seq = (uint8_t)tr_u(in);
    size_t n, on;
    const char *p = th_bytes(in, &n);
    uint8_t *k = st_fwu_packet(seq, (const uint8_t *)p, n, &on);
    if (!k) return false;
    sb_x(out, k, on);
    free(k);
    return true;
}

static bool s_of(const sj *v, st_fw_s *d)
{
    const char *p;
    size_t n;
    if (!sj_as_str(v, &p, &n)) return false;
    d->p = malloc(n + 1);
    if (!d->p) return false;
    memcpy(d->p, p, n);
    d->p[n] = 0;
    d->n = n;
    return true;
}

static bool ver_of(const sj *v, bool *has, st_fwu_version *out)
{
    *has = v && !sj_is_null(v);
    if (!*has) return true;
    return s_of(sj_get(v, "model"), &out->model) && s_of(sj_get(v, "firmware"), &out->firmware);
}

static bool h_report(tr_t *in, sb_t *out)
{
    size_t jn;
    const char *jp = th_bytes(in, &jn);
    char *device = th_str(in);
    sj *j = sj_parse(jp, jn);
    if (!j) return false;
    st_fwu_report r = {0};
    const char *p;
    size_t n;
    uint64_t u;
    bool ok = sj_as_str(sj_get(j, "file"), &p, &n) && (r.file = st_strndup(p, n)) &&
              sj_as_str(sj_get(j, "product"), &p, &n) && (r.product = st_strndup(p, n)) &&
              sj_as_str(sj_get(j, "sha256"), &p, &n) && n < sizeof r.sha256;
    if (ok) memcpy(r.sha256, p, n);
    const sj *mm = sj_get(j, "menu_ms");
    r.has_menu = mm && !sj_is_null(mm);
    ok = ok && sj_as_u64(sj_get(j, "size"), &r.size) && ver_of(sj_get(j, "before"), &r.has_before, &r.before) &&
         (!r.has_menu || sj_as_u64(mm, &r.menu_ms)) && sj_as_u64(sj_get(j, "packets"), &u) && (r.packets = (uint32_t)u, true) &&
         sj_as_u64(sj_get(j, "resent"), &u) && (r.resent = (uint32_t)u, true) &&
         sj_as_u64(sj_get(j, "bytes_sent"), &r.bytes_sent) && sj_as_u64(sj_get(j, "send_ms"), &r.send_ms) &&
         sj_as_bool(sj_get(j, "verified"), &r.verified) && ver_of(sj_get(j, "after"), &r.has_after, &r.after) &&
         sj_as_bool(sj_get(j, "ok"), &r.ok) && s_of(sj_get(j, "message"), &r.message);
    if (ok) {
        ge_ds d = {0};
        st_fwu_report_json(&d, &r);
        sb_x(out, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        char root[256], path[300];
        static unsigned num;
        mj_racine(root, sizeof root, 70000 + num++);
        st_fwu_journal(root, device, &r, -1);
        snprintf(path, sizeof path, "%s/%s", root, ST_FW_JOURNAL_FILE);
        ge_ds f = {0}, m = {0};
        if (sm_read(path, &f) != 0 || f.len == 0) ok = false;
        if (ok) mj_masque_date(&m, f.s, f.len - 1); /* sans la fin de ligne */
        sb_x(out, m.s ? m.s : "", m.len);
        ge_ds_free(&f);
        ge_ds_free(&m);
        sm_rm_rf(root);
    }
    st_fwu_report_free(&r);
    sj_free(j);
    return ok;
}

static bool h_pkg(tr_t *in, sb_t *out)
{
    size_t sn;
    const char *sc = th_bytes(in, &sn);
    char *path = th_str(in);
    char root[256];
    static unsigned num;
    mj_racine(root, sizeof root, 80000 + num++);
    bool ok = mj_scene(root, sc, sn);
    if (ok) {
        ge_ds full = {0};
        st_ds_printf(&full, "%s/%s", root, path);
        st_pkg s;
        ge_ds e = {0};
        if (st_fwu_load_pkg(full.s, &s, &e)) {
            sb_b(out, true);
            sb_xs(out, s.name);
            sb_u(out, s.size);
            sb_xs(out, s.sha256);
            sb_xs(out, s.product);
            st_pkg_free(&s);
        } else {
            ge_ds m = {0};
            sm_replace(&m, e.s ? e.s : "", e.len, root, strlen(root), "@");
            sb_b(out, false);
            sb_x(out, m.s ? m.s : "", m.len);
            ge_ds_free(&m);
        }
        ge_ds_free(&e);
        ge_ds_free(&full);
    }
    sm_rm_rf(root);
    return ok;
}

static bool h_proc(tr_t *in, sb_t *out)
{
    mj_mock *m = mj_mock_new(in);
    if (!m) return false;
    st_rxlink *l = mj_mock_link(m);
    uint64_t kind = tr_u(in);
    ge_ds err = {0};
    bool ok = true;
    if (kind == 0) {
        uint64_t to = tr_u(in);
        st_fwu_version v;
        int rc = st_fwu_version_query(l, to, &v, &err);
        if (rc >= 0) {
            sb_b(out, true);
            sb_b(out, rc == 1);
            if (rc == 1) {
                sb_x(out, v.model.p, v.model.n);
                sb_x(out, v.firmware.p, v.firmware.n);
                st_fwu_version_free(&v);
            }
        } else {
            sb_b(out, false);
            sb_x(out, err.s ? err.s : "", err.len);
        }
    } else {
        st_fwu_options o = st_fwu_options_default();
        o.version_ms = tr_u(in);
        o.menu_ms = tr_u(in);
        o.ack_ms = tr_u(in);
        o.verify_ms = tr_u(in);
        o.restart_ms = 0;
        if (!tr_none(in)) {
            o.has_build = true;
            o.expect_build = tr_u(in);
        }
        char *prod = th_str(in);
        size_t pn;
        const char *pl = th_bytes(in, &pn);
        st_pkg pkg = {0};
        size_t tot = 0xC0 + pn;
        pkg.bytes = calloc(1, tot);
        if (!pkg.bytes) return false;
        static const uint8_t MAG[4] = {0xA5, 0xA4, 0xA3, 0xA2};
        memcpy(pkg.bytes, MAG, 4);
        memcpy(pkg.bytes + 0x9C, prod, strlen(prod));
        if (pn) memcpy(pkg.bytes + 0xC0, pl, pn);
        pkg.size = tot;
        pkg.name = st_strdup("UM980_R4.10Build20739.pkg");
        pkg.product = st_fwu_pkg_product(pkg.bytes, tot);
        st_upd_sha256_hex(pkg.bytes, tot, pkg.sha256);
        st_fwu_report r;
        int rc = st_fwu_upgrade(l, &pkg, &o, &r, &err);
        if (rc == 0) {
            ge_ds d = {0}, mk = {0};
            st_fwu_report_json(&d, &r);
            mj_masque_ms(&mk, d.s ? d.s : "", d.len);
            sb_b(out, true);
            sb_x(out, mk.s ? mk.s : "", mk.len);
            ge_ds_free(&d);
            ge_ds_free(&mk);
            st_fwu_report_free(&r);
        } else {
            sb_b(out, false);
            sb_x(out, err.s ? err.s : "", err.len);
        }
        st_pkg_free(&pkg);
    }
    mj_mock_end(m, out);
    ge_ds_free(&err);
    return ok;
}

const handler_t UNICORE_HANDLERS[] = {
    {"smj_fwu_product", h_product},
    {"smj_fwu_version", h_version},
    {"smj_fwu_packet", h_packet},
    {"smj_fwu_report", h_report},
    {"smj_fwu_pkg", h_pkg},
    {"smj_fwu_proc", h_proc},
    {nullptr, nullptr},
};
