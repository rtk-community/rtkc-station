/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de receiver_job.rs (voir oracle-station-majour/src/m_rxjob.rs). */
#include "mj_th.h"

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include "station/st_rxjob.h"
#include "station/st_system.h"
#include "station/st_update.h"

static unsigned NUM;

static sj *json_in(tr_t *in)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    return sj_parse(p, n);
}

static void res2(sb_t *out, bool ok, const ge_ds *e, const ge_ds *top)
{
    sb_b(out, ok);
    if (!ok) {
        sb_x(out, e->s ? e->s : "", e->len);
        sb_x(out, top->s ? top->s : "", top->len);
    }
}

static bool h_name(tr_t *in, sb_t *out)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    sb_b(out, st_rxj_file_name_ok(p, n));
    return true;
}

static bool h_order(tr_t *in, sb_t *out)
{
    sj *b = json_in(in);
    char *key = th_str(in);
    if (!b) return false;
    st_rxj_order o;
    ge_ds e = {0};
    if (st_rxj_check_order(b, key, &o, &e)) {
        sb_b(out, true);
        sb_x(out, o.brand.p, o.brand.n);
        sb_x(out, o.product.p, o.product.n);
        sb_x(out, o.version.p, o.version.n);
        sb_x(out, o.name.p, o.name.n);
        sb_u(out, o.size);
        sb_x(out, o.sha.p, o.sha.n);
        st_rxj_order_free(&o);
    } else {
        sb_b(out, false);
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    sj_free(b);
    return true;
}

static bool h_job(tr_t *in, sb_t *out)
{
    sj *v = json_in(in);
    if (!v) return false;
    st_rxj_job j;
    ge_ds e = {0};
    if (st_rxj_job_from_value(v, &j, &e)) {
        ge_ds t = {0};
        st_rxj_job_pretty(&t, &j);
        sb_b(out, true);
        sb_x(out, t.s, t.len);
        ge_ds_free(&t);
        st_rxj_job_free(&j);
    } else {
        sb_b(out, false);
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    sj_free(v);
    return true;
}

static bool h_result(tr_t *in, sb_t *out)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    st_rxj_result r;
    if (st_rxj_result_from_slice(p, n, &r)) {
        ge_ds t = {0};
        st_rxj_result_pretty(&t, &r);
        sb_b(out, true);
        sb_x(out, t.s, t.len);
        ge_ds_free(&t);
        st_rxj_result_free(&r);
    } else {
        sb_b(out, false);
    }
    return true;
}

static bool job_of(const char *text, size_t n, st_rxj_job *j)
{
    sj *v = sj_parse(text, n);
    ge_ds e = {0};
    bool ok = v && st_rxj_job_from_value(v, j, &e);
    ge_ds_free(&e);
    sj_free(v);
    return ok;
}

static bool h_auth(tr_t *in, sb_t *out)
{
    size_t jn, tn, nn;
    const char *jt = th_bytes(in, &jn), *toml = th_bytes(in, &tn), *now = th_bytes(in, &nn);
    st_rxj_job j;
    if (!job_of(jt, jn, &j)) return false;
    st_config cfg;
    st_utc t;
    if (!st_config_parse(toml, tn, &cfg)) {
        st_rxj_job_free(&j);
        return false;
    }
    bool ok = st_chrono_parse_utc(now, nn, &t) == nullptr;
    if (ok) {
        ge_ds e = {0};
        bool a = st_rxj_authorize_restart(&j, &cfg, t, &e);
        res2(out, a, &e, &e);
        ge_ds_free(&e);
    }
    st_config_free(&cfg);
    st_rxj_job_free(&j);
    return ok;
}

static bool h_managed(tr_t *in, sb_t *out)
{
    size_t jn;
    const char *jt = th_bytes(in, &jn);
    char *dir = th_str(in);
    st_rxj_job j;
    if (!job_of(jt, jn, &j)) return false;
    ge_ds e = {0};
    char *p = st_rxj_managed_firmware(&j, dir, &e);
    sb_b(out, p != nullptr);
    if (p) sb_xs(out, p);
    else sb_x(out, e.s ? e.s : "", e.len);
    free(p);
    ge_ds_free(&e);
    st_rxj_job_free(&j);
    return true;
}

static void releve(sb_t *out, const char *root)
{
    ge_ds r = {0}, m = {0};
    mj_releve(&r, root);
    mj_masque(&m, r.s ? r.s : "", r.len);
    sb_x(out, m.s ? m.s : "", m.len);
    ge_ds_free(&r);
    ge_ds_free(&m);
}

static void hex_of(ge_ds *d, const char *s, size_t n);

/* Relevé, l'hexadécimal du dossier de la scène remplacé par `@R`. */
static void releve_r(sb_t *out, const char *root)
{
    ge_ds rl = {0}, ms = {0}, hr = {0}, fin = {0};
    mj_releve(&rl, root);
    mj_masque(&ms, rl.s ? rl.s : "", rl.len);
    hex_of(&hr, root, strlen(root));
    sm_replace(&fin, ms.s ? ms.s : "", ms.len, hr.s, hr.len, "@R");
    sb_x(out, fin.s ? fin.s : "", fin.len);
    ge_ds_free(&rl);
    ge_ds_free(&ms);
    ge_ds_free(&hr);
    ge_ds_free(&fin);
}

static bool h_queue(tr_t *in, sb_t *out)
{
    size_t sn, jn, bn;
    const char *sc = th_bytes(in, &sn), *jt = th_bytes(in, &jn), *b = th_bytes(in, &bn);
    bool held = tr_b(in);
    char root[256], dir[300];
    mj_racine(root, sizeof root, NUM++);
    snprintf(dir, sizeof dir, "%s/receiver", root);
    bool ok = mj_scene(root, sc, sn);
    ge_ds real = {0};
    sm_replace(&real, jt, jn, "@D", 2, dir);
    st_rxj_job j;
    ok = ok && job_of(real.s ? real.s : "", real.len, &j);
    ge_ds_free(&real);
    if (ok) {
        st_rxj_guard g = {-1, -1};
        ge_ds e = {0}, top = {0};
        bool gok = held && st_rxj_job_lock(dir, &g, &e, &top);
        sb_b(out, gok);
        ge_ds_free(&e);
        ge_ds_free(&top);
        bool q = st_rxj_queue_job(dir, &j, (const uint8_t *)b, bn, &e, &top);
        res2(out, q, &e, &top);
        st_rxj_guard_release(&g);
        ge_ds_free(&e);
        ge_ds_free(&top);
        releve_r(out, root);
        st_rxj_job_free(&j);
    }
    sm_rm_rf(root);
    return ok;
}

static bool h_readfw(tr_t *in, sb_t *out)
{
    size_t sn;
    const char *sc = th_bytes(in, &sn);
    uint64_t exp = tr_u(in);
    char root[256], fw[300];
    mj_racine(root, sizeof root, NUM++);
    snprintf(fw, sizeof fw, "%s/fw", root);
    bool ok = mj_scene(root, sc, sn);
    if (ok) {
        uint8_t *b;
        size_t n;
        ge_ds e = {0};
        if (st_rxj_read_firmware(AT_FDCWD, fw, exp, &b, &n, &e)) {
            sb_b(out, true);
            char h[65];
            st_upd_sha256_hex(b, n, h);
            sb_u(out, n);
            sb_xs(out, h);
            free(b);
        } else {
            sb_b(out, false);
            sb_x(out, e.s ? e.s : "", e.len);
        }
        ge_ds_free(&e);
    }
    sm_rm_rf(root);
    return ok;
}

static bool h_results(tr_t *in, sb_t *out)
{
    size_t sn;
    const char *sc = th_bytes(in, &sn);
    uint64_t el = tr_u(in), rl = tr_u(in);
    sj *body = json_in(in);
    int64_t ids[3];
    for (int k = 0; k < 3; k++) ids[k] = tr_i(in);
    char root[256], dir[300];
    mj_racine(root, sizeof root, NUM++);
    snprintf(dir, sizeof dir, "%s/receiver", root);
    bool ok = body && mj_scene(root, sc, sn);
    if (ok) {
        st_rxj_results d;
        ge_ds e = {0};
        if (!st_rxj_results_create(dir, &d, &e)) {
            sb_b(out, false);
            sb_x(out, e.s ? e.s : "", e.len);
        } else {
            sb_b(out, true);
            for (int k = 0; k < 3; k++) {
                ge_ds a = {0};
                bool r = st_rxj_admit_order(&d, ids[k], body, &a);
                sb_b(out, r);
                if (!r) sb_x(out, a.s ? a.s : "", a.len);
                ge_ds_free(&a);
            }
            st_rxj_pitem *v;
            size_t n;
            ge_ds pe = {0};
            if (!st_rxj_pending(&d, "base", (size_t)el, (size_t)rl, &v, &n, &pe)) {
                sb_b(out, false);
                sb_x(out, pe.s ? pe.s : "", pe.len);
            } else {
                sb_b(out, true);
                sb_u(out, n);
                for (size_t i = 0; i < n; i++) {
                    sb_xs(out, v[i].snap.name);
                    ge_ds t = {0}, a = {0};
                    st_rxj_result_pretty(&t, &v[i].r);
                    sb_x(out, t.s, t.len);
                    bool r = st_rxj_archive(&d, &v[i].snap, &a);
                    sb_b(out, r);
                    if (!r) sb_x(out, a.s ? a.s : "", a.len);
                    ge_ds_free(&t);
                    ge_ds_free(&a);
                }
                st_rxj_pending_free(v, n);
            }
            ge_ds_free(&pe);
            st_rxj_results_close(&d);
        }
        ge_ds_free(&e);
        releve(out, root);
    }
    sj_free(body);
    sm_rm_rf(root);
    return ok;
}

static int hexv(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

static void hex_of(ge_ds *d, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) st_ds_printf(d, "%02x", (unsigned char)s[i]);
}

/* `reel` : `@D` et `@R` remplacés. */
static void reel(ge_ds *d, const char *s, size_t n, const char *root, const char *dir)
{
    ge_ds a = {0};
    sm_replace(&a, s, n, "@D", 2, dir);
    sm_replace(d, a.s ? a.s : "", a.len, "@R", 2, root);
    ge_ds_free(&a);
}

/* `masque_at` : valeur de `"at_utc": "…"` remplacée par `@`. */
static void masque_at(ge_ds *d, const char *s, size_t n)
{
    static const char K[] = "\"at_utc\": \"";
    size_t kn = sizeof K - 1;
    for (size_t i = 0; i < n;) {
        if (n - i >= kn && !memcmp(s + i, K, kn)) {
            ge_ds_catn(d, K, kn);
            i += kn;
            while (i < n && s[i] != '"') i++;
            ge_ds_ch(d, '@');
        } else {
            ge_ds_ch(d, s[i++]);
        }
    }
}

static void masque_resultats(const char *dir)
{
    DIR *dd = opendir(dir);
    if (!dd) return;
    struct dirent *de;
    while ((de = readdir(dd))) {
        if (strncmp(de->d_name, "result-", 7) || de->d_type != DT_REG) continue;
        ge_ds p = {0}, m = {0};
        st_ds_printf(&p, "%s/%s", dir, de->d_name);
        size_t n;
        char *b = st_read_small(p.s, 1 << 20, &n);
        if (b) {
            masque_at(&m, b, n);
            (void)sm_write_file(p.s, m.s ? m.s : "", m.len);
        }
        free(b);
        ge_ds_free(&p);
        ge_ds_free(&m);
    }
    closedir(dd);
}

static bool h_pending(tr_t *in, sb_t *out)
{
    size_t sn, tn, jn;
    const char *sc = th_bytes(in, &sn), *toml = th_bytes(in, &tn);
    (void)th_bytes(in, &jn);
    char root[256], dir[300];
    mj_racine(root, sizeof root, NUM++);
    snprintf(dir, sizeof dir, "%s/receiver", root);
    /* contenu hexadécimal des fichiers .json de la scène : @D et @R remplacés */
    ge_ds s2 = {0};
    char *scc = st_strndup(sc, sn);
    for (char *l = scc, *nx; l && *l; l = nx) {
        nx = strchr(l, '\n');
        if (nx) *nx++ = 0;
        char *a = strchr(l, ' '), *b = a ? strchr(a + 1, ' ') : nullptr, *c = b ? strchr(b + 1, ' ') : nullptr;
        if (s2.len) ge_ds_ch(&s2, '\n');
        if (l[0] == 'f' && a && b && c && (size_t)(b - a) > 5 && !strncmp(b - 5, ".json", 5)) {
            ge_ds raw = {0}, r = {0};
            for (char *h = c + 1; h[0] && h[1]; h += 2) ge_ds_ch(&raw, (char)(hexv(h[0]) * 16 + hexv(h[1])));
            reel(&r, raw.s ? raw.s : "", raw.len, root, dir);
            ge_ds_catn(&s2, l, (size_t)(c - l) + 1);
            hex_of(&s2, r.s ? r.s : "", r.len);
            ge_ds_free(&raw);
            ge_ds_free(&r);
        } else {
            ge_ds_cat(&s2, l);
        }
    }
    free(scc);
    bool ok = mj_scene(root, s2.s ? s2.s : "", s2.len);
    ge_ds_free(&s2);
    ge_ds tr = {0};
    reel(&tr, toml, tn, root, dir);
    st_config cfg;
    ok = ok && st_config_parse(tr.s, tr.len, &cfg);
    ge_ds_free(&tr);
    if (ok) {
        st_rxj_result r;
        if (st_rxj_run_pending(root, root, &cfg, &r)) {
            ge_ds t = {0}, m = {0}, x = {0};
            st_rxj_result_pretty(&t, &r);
            masque_at(&m, t.s, t.len);
            sm_replace(&x, m.s, m.len, root, strlen(root), "@R");
            sb_b(out, true);
            sb_x(out, x.s ? x.s : "", x.len);
            ge_ds_free(&t);
            ge_ds_free(&m);
            ge_ds_free(&x);
            st_rxj_result_free(&r);
        } else {
            sb_b(out, false);
        }
        masque_resultats(dir);
        releve_r(out, root);
        st_config_free(&cfg);
    }
    sm_rm_rf(root);
    st_log_clear();
    return ok;
}

const handler_t RXJOB_HANDLERS[] = {
    {"smj_rx_name", h_name},       {"smj_rx_order", h_order},     {"smj_rx_job", h_job},
    {"smj_rx_result", h_result},   {"smj_rx_auth", h_auth},       {"smj_rx_managed", h_managed},
    {"smj_rx_queue", h_queue},     {"smj_rx_readfw", h_readfw},   {"smj_rx_results", h_results},
    {"smj_rx_pending", h_pending}, {nullptr, nullptr},
};
