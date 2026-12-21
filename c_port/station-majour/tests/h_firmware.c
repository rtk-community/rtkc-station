/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de firmware.rs (voir oracle-station-majour/src/m_firmware.rs). */
#include "mj_th.h"

#include <unistd.h>

#include "station/st_firmware.h"
#include "station/st_update.h"
#include "../src/mj_rxlink.h"

/* ---- masques communs (m_firmware.rs : masque_ms, masque_date) ---------------------------- */
void mj_masque_ms(ge_ds *out, const char *s, size_t n)
{
    static const char *const K[] = {"\"ready_ms\":", "\"send_ms\":", "\"restart_ms\":", "\"menu_ms\":"};
    ge_ds cur = {0};
    ge_ds_catn(&cur, s, n);
    for (int k = 0; k < 4; k++) {
        size_t kl = strlen(K[k]), from = 0;
        for (;;) {
            const char *p = sm_memmem(cur.s + from, cur.len - from, K[k], kl);
            if (!p) break;
            size_t a = (size_t)(p - cur.s) + kl, e = a;
            while (e < cur.len && cur.s[e] >= '0' && cur.s[e] <= '9') e++;
            if (e > a) {
                ge_ds nx = {0};
                ge_ds_catn(&nx, cur.s, a);
                ge_ds_ch(&nx, '@');
                ge_ds_catn(&nx, cur.s + e, cur.len - e);
                ge_ds_free(&cur);
                cur = nx;
            }
            from = a;
        }
    }
    ge_ds_catn(out, cur.s ? cur.s : "", cur.len);
    ge_ds_free(&cur);
}

void mj_masque_date(ge_ds *out, const char *s, size_t n)
{
    static const char K[] = "\"at_utc\":\"";
    const char *p = sm_memmem(s, n, K, sizeof K - 1);
    if (!p) {
        ge_ds_catn(out, s, n);
        return;
    }
    size_t a = (size_t)(p - s) + sizeof K - 1;
    const char *q = memchr(s + a, '"', n - a);
    size_t e = q ? (size_t)(q - s) : a;
    ge_ds_catn(out, s, a);
    ge_ds_ch(out, '@');
    ge_ds_catn(out, s + e, n - e);
}

static void ident_out(sb_t *out, bool some, const st_fw_ident *id)
{
    sb_b(out, some);
    if (!some) return;
    ge_ds d = {0};
    st_fw_ident_json(&d, id);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}

static bool h_parse(tr_t *in, sb_t *out)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    ge_ds t = {0};
    mj_lossy(&t, p, n);
    st_fw_ident id;
    bool some = st_fw_ident_parse(t.s ? t.s : "", t.len, &id);
    ident_out(out, some, &id);
    st_fw_ident_free(&id);
    ge_ds_free(&t);
    return true;
}

/* ---- rapport relu depuis le JSON de l'oracle ---------------------------------------------- */
static bool s_of(const sj *v, st_fw_s *d)
{
    const char *p;
    size_t n;
    if (!v || sj_is_null(v)) return true;
    if (!sj_as_str(v, &p, &n)) return false;
    d->p = malloc(n + 1);
    if (!d->p) return false;
    memcpy(d->p, p, n);
    d->p[n] = 0;
    d->n = n;
    return true;
}

static bool ident_of(const sj *v, st_fw_ident *id)
{
    *id = (st_fw_ident){0};
    if (!s_of(sj_get(v, "product"), &id->product) || !s_of(sj_get(v, "firmware"), &id->firmware) ||
        !s_of(sj_get(v, "serial"), &id->serial))
        return false;
    const sj *f = sj_get(v, "fields");
    size_t n = sj_len(f);
    id->keys = calloc(n + 1, sizeof *id->keys);
    id->values = calloc(n + 1, sizeof *id->values);
    if (!id->keys || !id->values) return false;
    id->cap = n + 1;
    for (size_t i = 0; i < n; i++) {
        const sj_member *m = &f->o.m[i];
        id->keys[i].p = malloc(m->kn + 1);
        if (!id->keys[i].p) return false;
        memcpy(id->keys[i].p, m->k, m->kn);
        id->keys[i].p[m->kn] = 0;
        id->keys[i].n = m->kn;
        id->n = i + 1;
        if (!s_of(m->v, &id->values[i])) return false;
    }
    return true;
}

static bool u_of(const sj *v, bool *has, uint64_t *u)
{
    if (!v || sj_is_null(v)) {
        if (has) *has = false;
        return has != nullptr;
    }
    if (has) *has = true;
    return sj_as_u64(v, u);
}

static unsigned NUM;

static bool h_report(tr_t *in, sb_t *out)
{
    size_t jn;
    const char *jp = th_bytes(in, &jn);
    char *device = th_str(in);
    sj *j = sj_parse(jp, jn);
    if (!j) return false;
    st_fw_report r = {0};
    const char *p;
    size_t n;
    bool ok = sj_as_str(sj_get(j, "file"), &p, &n) && (r.file = st_strndup(p, n)) &&
              sj_as_str(sj_get(j, "sha256"), &p, &n) && n < sizeof r.sha256;
    if (ok) memcpy(r.sha256, p, n);
    ok = ok && u_of(sj_get(j, "size"), nullptr, &r.size) && ident_of(sj_get(j, "before"), &r.before) &&
         u_of(sj_get(j, "ready_ms"), &r.has_ready, &r.ready_ms) && u_of(sj_get(j, "bytes_sent"), nullptr, &r.bytes_sent) &&
         u_of(sj_get(j, "send_ms"), nullptr, &r.send_ms) && u_of(sj_get(j, "restart_ms"), &r.has_restart, &r.restart_ms) &&
         sj_as_bool(sj_get(j, "ok"), &r.ok) && s_of(sj_get(j, "message"), &r.message);
    const sj *af = sj_get(j, "after");
    r.has_after = af && !sj_is_null(af);
    if (ok && r.has_after) ok = ident_of(af, &r.after);
    if (ok) {
        ge_ds d = {0};
        st_fw_report_json(&d, &r);
        sb_x(out, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        char root[256];
        mj_racine(root, sizeof root, 50000 + NUM++);
        st_fw_journal(root, device ? device : "", &r, -1);
        st_fw_journal(root, device ? device : "", &r, -1);
        char path[300];
        snprintf(path, sizeof path, "%s/%s", root, ST_FW_JOURNAL_FILE);
        ge_ds f = {0}, m = {0};
        if (sm_read(path, &f) != 0) ok = false;
        ge_lines it;
        ge_lines_init(&it, f.s ? f.s : "", f.len);
        ge_sv l;
        while (ge_lines_next(&it, &l)) {
            mj_masque_date(&m, l.p, l.n);
            ge_ds_ch(&m, '\n');
        }
        sb_x(out, m.s ? m.s : "", m.len);
        ge_ds_free(&f);
        ge_ds_free(&m);
        sm_rm_rf(root);
    }
    st_fw_report_free(&r);
    sj_free(j);
    return ok;
}

/* ---- load_suf ---------------------------------------------------------------------------- */
static bool h_suf(tr_t *in, sb_t *out)
{
    size_t sn;
    const char *sc = th_bytes(in, &sn);
    char *path = th_str(in);
    char root[256];
    mj_racine(root, sizeof root, 60000 + NUM++);
    bool ok = mj_scene(root, sc, sn);
    if (ok) {
        ge_ds full = {0};
        st_ds_printf(&full, "%s/%s", root, path);
        st_suf s;
        ge_ds e = {0};
        if (st_fw_load_suf(full.s, &s, &e)) {
            sb_b(out, true);
            sb_xs(out, s.name);
            sb_u(out, s.size);
            sb_xs(out, s.sha256);
            sb_b(out, true);
            st_suf_free(&s);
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

/* ---- liaison simulée ---------------------------------------------------------------------- */
typedef struct mj_mock {
    st_rxlink l;
    char **chunks;
    size_t *lens, n, i, off;
    ge_ds written;
    uint32_t writes;
    bool has_fail;
    uint32_t fail_at;
} mock_t;

static int mk_read(st_rxlink *l, uint8_t *buf, size_t cap, int64_t deadline_ns, int *e)
{
    (void)deadline_ns;
    (void)e;
    mock_t *m = l->ctx;
    if (m->i >= m->n) return 0;
    size_t left = m->lens[m->i] - m->off, k = left < cap ? left : cap;
    memcpy(buf, m->chunks[m->i] + m->off, k);
    m->off += k;
    if (m->off == m->lens[m->i]) {
        m->i++;
        m->off = 0;
    }
    return (int)k;
}

static int mk_write(st_rxlink *l, const void *p, size_t n, int *e)
{
    mock_t *m = l->ctx;
    m->writes++;
    if (m->has_fail && m->fail_at == m->writes) {
        *e = 32;
        return ST_LK_ERR;
    }
    ge_ds_catn(&m->written, p, n);
    return 0;
}

static int mk_sleep(st_rxlink *l, uint64_t ms)
{
    (void)l;
    (void)ms;
    return 0;
}

static char *opt_str_in(tr_t *in)
{
    if (!tr_b(in)) return nullptr;
    return th_str(in);
}

/* Liaison simulée lue dans l'entrée (morceaux, écriture n° k en échec) ; partagée avec h_unicore.c. */
mock_t *mj_mock_new(tr_t *in)
{
    mock_t *m = calloc(1, sizeof *m);
    if (!m) return nullptr;
    m->l = (st_rxlink){.read = mk_read, .write = mk_write, .sleep = mk_sleep, .ctx = m, .fd = -1, .cancel_fd = -1};
    m->n = (size_t)tr_u(in);
    m->chunks = calloc(m->n + 1, sizeof *m->chunks);
    m->lens = calloc(m->n + 1, sizeof *m->lens);
    if (!m->chunks || !m->lens) abort();
    for (size_t i = 0; i < m->n; i++) {
        size_t k;
        const char *p = th_bytes(in, &k);
        m->chunks[i] = malloc(k + 1);
        if (!m->chunks[i]) abort();
        if (k) memcpy(m->chunks[i], p, k);
        m->lens[i] = k;
    }
    if (!tr_none(in)) {
        m->has_fail = true;
        m->fail_at = (uint32_t)tr_u(in);
    }
    return m;
}

st_rxlink *mj_mock_link(mock_t *m) { return &m->l; }

/* Octets écrits et morceaux restants, puis libération. */
void mj_mock_end(mock_t *m, sb_t *out)
{
    sb_x(out, m->written.s ? m->written.s : "", m->written.len);
    sb_u(out, m->n - m->i);
    ge_ds_free(&m->written);
    for (size_t i = 0; i < m->n; i++) free(m->chunks[i]);
    free(m->chunks);
    free(m->lens);
    free(m);
}

static bool h_proc(tr_t *in, sb_t *out)
{
    mock_t *m = mj_mock_new(in);
    if (!m) return false;
    uint64_t kind = tr_u(in);
    bool ok = true;
    ge_ds err = {0};
    if (kind == 0) {
        uint64_t to = tr_u(in);
        st_fw_ident id;
        int rc = st_fw_identify(&m->l, to, &id, &err);
        if (rc >= 0) {
            sb_b(out, true);
            ident_out(out, rc == 1, &id);
            st_fw_ident_free(&id);
        } else {
            sb_b(out, false);
            sb_x(out, err.s ? err.s : "", err.len);
        }
    } else {
        st_fw_options o = st_fw_options_default();
        o.identify_ms = tr_u(in);
        o.ready_ms = tr_u(in);
        o.chunk = (size_t)tr_u(in);
        o.restart_ms = 0;
        st_suf suf = {0};
        suf.name = st_strdup(th_str(in));
        size_t bn;
        const char *b = th_bytes(in, &bn);
        suf.bytes = malloc(bn + 1);
        if (bn) memcpy(suf.bytes, b, bn);
        suf.size = bn;
        st_upd_sha256_hex(suf.bytes, bn, suf.sha256);
        char *ev = opt_str_in(in), *ep = opt_str_in(in);
        o.expect_version = ev;
        o.expect_product = ep;
        st_rxlogin lg = {0};
        bool has_login = tr_b(in);
        if (has_login) {
            char *u = th_str(in), *pw = th_str(in);
            ge_ds e2 = {0};
            ok = st_rxlogin_new(&lg, u, strlen(u), pw, strlen(pw), &e2);
            ge_ds_free(&e2);
            o.login = &lg;
        }
        if (ok) {
            st_fw_report r;
            int rc = st_fw_upgrade(&m->l, &suf, &o, &r, &err);
            if (rc == 0) {
                ge_ds d = {0}, mk = {0};
                st_fw_report_json(&d, &r);
                mj_masque_ms(&mk, d.s ? d.s : "", d.len);
                sb_b(out, true);
                sb_x(out, mk.s ? mk.s : "", mk.len);
                ge_ds_free(&d);
                ge_ds_free(&mk);
                st_fw_report_free(&r);
            } else {
                sb_b(out, false);
                sb_x(out, err.s ? err.s : "", err.len);
            }
        }
        if (has_login) st_rxlogin_free(&lg);
        st_suf_free(&suf);
    }
    mj_mock_end(m, out);
    ge_ds_free(&err);
    return ok;
}

const handler_t FIRMWARE_HANDLERS[] = {
    {"smj_fw_parse", h_parse},
    {"smj_fw_report", h_report},
    {"smj_fw_suf", h_suf},
    {"smj_fw_proc", h_proc},
    {nullptr, nullptr},
};
