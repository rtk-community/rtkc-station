/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : settings.rs, settings/apply.rs, settings/view.rs (voir oracle-station/src/m_settings.rs). */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gc_test/harness.h"
#include "station/st_settings.h"
#include "st_th.h"
#include "st_th_dir.h"

static bool write_file(const char *path, const char *t, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (n) fwrite(t, 1, n, f);
    fclose(f);
    return true;
}

static void replace_all(ge_ds *o, const char *s, size_t n, const char *from, const char *to)
{
    size_t fl = strlen(from);
    ge_ds_catn(o, "", 0);
    for (size_t i = 0; i < n;) {
        if (fl && n - i >= fl && !memcmp(s + i, from, fl)) {
            ge_ds_cat(o, to);
            i += fl;
        } else {
            ge_ds_ch(o, s[i++]);
        }
    }
}

/* « -<32 hex> » → « -U » (suffixe aléatoire de renouvellement). */
static void norm_uuid(ge_ds *o, const char *s, size_t n)
{
    ge_ds_catn(o, "", 0);
    for (size_t i = 0; i < n;) {
        bool hex = s[i] == '-' && i + 33 <= n;
        for (size_t k = 1; hex && k <= 32; k++) {
            char c = s[i + k];
            hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }
        if (hex) {
            ge_ds_cat(o, "-U");
            i += 33;
        } else {
            ge_ds_ch(o, s[i++]);
        }
    }
}

static void put_norm(sb_t *out, const char *s, size_t n)
{
    ge_ds t = {0};
    norm_uuid(&t, s, n);
    sb_x(out, t.s ? t.s : "", t.len);
    ge_ds_free(&t);
}

static bool h_apply(tr_t *in, sb_t *out)
{
    size_t n, cn;
    const char *text = th_bytes(in, &n);
    const char *cj = th_bytes(in, &cn);
    sj *v = sj_parse(cj, cn);
    st_change c;
    if (!v || !st_change_from_json(v, &c)) {
        sj_free(v);
        return false;
    }
    sj_free(v);
    st_config cur;
    st_te_doc doc;
    if (!st_config_parse(text, n, &cur)) {
        st_change_free(&c);
        return false;
    }
    if (st_te_parse(text, n, &doc) != 0) {
        st_config_free(&cur);
        st_change_free(&c);
        return false;
    }
    st_applied a;
    ge_ds e = {0};
    int r = st_settings_apply(&doc, &c, &cur, &a, &e);
    bool ok = r == 0 || r == -1;
    if (r == 0) {
        sb_tok(out, "ok");
        sb_x(out, a.what.s ? a.what.s : "", a.what.len);
        sb_u(out, a.n);
        for (size_t i = 0; i < a.n; i++) {
            put_norm(out, a.rel[i], strlen(a.rel[i]));
            sb_xs(out, a.val[i]);
        }
        ge_ds t = {0};
        ok = st_te_display(&doc, &t);
        put_norm(out, t.s ? t.s : "", t.len);
        ge_ds_free(&t);
    } else if (r == -1) {
        sb_tok(out, "E");
        sb_x(out, e.s ? e.s : "", e.len);
    }
    st_applied_free(&a);
    ge_ds_free(&e);
    st_te_doc_free(&doc);
    st_config_free(&cur);
    st_change_free(&c);
    return ok;
}

static bool h_rewrite(tr_t *in, sb_t *out)
{
    size_t n, cn, kn = 0;
    const char *text = th_bytes(in, &n);
    bool master = tr_b(in);
    const char *cj = th_bytes(in, &cn);
    const char *copie = nullptr;
    if (!tr_none(in)) copie = th_bytes(in, &kn);
    char dir[256], path[512];
    th_fresh_dir(dir, sizeof dir, "set");
    snprintf(path, sizeof path, "%s/station.toml", dir);
    if (!write_file(path, text, n)) return false;
    if (copie) {
        char cp[512];
        snprintf(cp, sizeof cp, "%s/station.toml.copie", dir);
        if (!write_file(cp, copie, kn)) return false;
    }
    sj *v = sj_parse(cj, cn);
    st_change c;
    if (!v || !st_change_from_json(v, &c)) {
        sj_free(v);
        sb_tok(out, "parse-E");
        th_rm_rf(dir);
        return true;
    }
    sj_free(v);
    ge_ds b = {0}, w = {0}, e = {0};
    int r = st_settings_rewrite(path, master ? ST_MODE_PRO : ST_MODE_SIMPLE, &c, &b, &w, &e);
    st_change_free(&c);
    bool ok = r == 0 || r == -1;
    if (r == 0) {
        sb_tok(out, "ok");
        sb_x(out, w.s ? w.s : "", w.len);
        th_dir_state(out, dir, b.s, "reglage");
        char sp[512];
        snprintf(sp, sizeof sp, "%s/station.toml", dir);
        size_t tn = 0;
        char *tt = st_read_small(sp, 1u << 26, &tn);
        put_norm(out, tt ? tt : "", tt ? tn : 0);
        free(tt);
    } else if (r == -1) {
        ge_ds t = {0};
        replace_all(&t, e.s ? e.s : "", e.len, dir, "D");
        sb_tok(out, "E");
        sb_x(out, t.s ? t.s : "", t.len);
        ge_ds_free(&t);
        th_dir_state(out, dir, nullptr, "reglage");
    } else if (r == -3) {
        sb_tok(out, "hors-tranche");
    }
    ge_ds_free(&b);
    ge_ds_free(&w);
    ge_ds_free(&e);
    th_rm_rf(dir);
    return ok;
}

static bool h_ssr(tr_t *in, sb_t *out)
{
    size_t n;
    const char *text = th_bytes(in, &n);
    char *b = th_str(in);
    st_config cfg;
    if (!st_config_parse(text, n, &cfg)) return false;
    sj *w = st_settings_ssr_hub_checks(&cfg, b);
    st_config_free(&cfg);
    if (!w) return false;
    sb_u(out, w->a.n);
    for (size_t i = 0; i < w->a.n; i++) sb_x(out, w->a.v[i]->s.p, w->a.v[i]->s.n);
    sj_free(w);
    return true;
}

static void normalise_at(ge_ds *o, const char *s, size_t n)
{
    static const char k[] = "\"at_utc\":\"";
    ge_ds_catn(o, "", 0);
    for (size_t i = 0; i < n;) {
        if (n - i >= sizeof k - 1 && !memcmp(s + i, k, sizeof k - 1)) {
            ge_ds_catn(o, k, sizeof k - 1);
            i += sizeof k - 1;
            while (i < n && s[i] != '"') i++;
            ge_ds_ch(o, 'S');
        } else {
            ge_ds_ch(o, s[i++]);
        }
    }
}

static sj *json_in(tr_t *in)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    return sj_parse(p, n);
}

static bool h_files(tr_t *in, sb_t *out)
{
    size_t n;
    const char *text = th_bytes(in, &n);
    char dir[256], path[512];
    th_fresh_dir(dir, sizeof dir, "setf");
    snprintf(path, sizeof path, "%s/station.toml", dir);
    if (!write_file(path, text, n)) return false;
    uint64_t nc = tr_u(in);
    for (uint64_t j = 0; j < nc; j++) {
        char *name = th_str(in);
        size_t tn;
        const char *t = th_bytes(in, &tn);
        int64_t secs = tr_i(in);
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, name);
        if (!write_file(p, t, tn)) return false;
        struct timespec ts[2] = {{secs, 0}, {secs, 0}};
        if (utimensat(AT_FDCWD, p, ts, 0) != 0) return false;
    }
    uint64_t nj = tr_u(in);
    for (uint64_t j = 0; j < nj; j++) {
        char *what = th_str(in);
        char *backup = th_str(in);
        st_settings_journal_at(dir, what, backup, -1);
    }
    char *name = th_str(in);
    sj *d = nullptr;
    ge_ds e = {0};
    int r = st_settings_copy_diff(path, name, &d, &e);
    if (r == -2) return false;
    if (r == 0) {
        sb_tok(out, "ok");
        sb_u(out, d->a.n);
        for (size_t i = 0; i < d->a.n; i++) {
            const sj *pp = d->a.v[i];
            sb_tok(out, pp->a.v[0]->s.p);
            sb_x(out, pp->a.v[1]->s.p, pp->a.v[1]->s.n);
        }
        sj_free(d);
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    bool ok = true;
    if (tr_b(in)) {
        bool master = tr_b(in);
        sj *ports = json_in(in), *det = json_in(in), *dev = json_in(in), *nst = json_in(in);
        st_config cfg;
        ok = ports && det && dev && nst && st_config_parse(text, n, &cfg);
        if (ok) {
            sj *v = st_settings_view(&cfg, master ? ST_MODE_PRO : ST_MODE_SIMPLE, master, dir, ports, det, dev, nst);
            st_config_free(&cfg);
            ok = v != nullptr;
            if (ok) {
                ge_ds t = {0}, r = {0};
                sj_write(&t, v);
                normalise_at(&r, t.s ? t.s : "", t.len);
                sb_x(out, r.s ? r.s : "", r.len);
                ge_ds_free(&t);
                ge_ds_free(&r);
                sj_free(v);
            }
        }
        sj_free(ports);
        sj_free(det);
        sj_free(dev);
        sj_free(nst);
    }
    th_rm_rf(dir);
    return ok;
}

const handler_t SETTINGS_HANDLERS[] = {
    {"st_settings_rewrite", h_rewrite},
    {"st_settings_apply", h_apply},
    {"st_settings_ssr", h_ssr},
    {"st_settings_files", h_files},
    {nullptr, nullptr},
};
