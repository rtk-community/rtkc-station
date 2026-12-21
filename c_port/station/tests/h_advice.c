/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : advice.rs (voir oracle-station/src/m_reecriture.rs, `advice`). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_advice.h"
#include "station/st_correction.h"
#include "st_th.h"
#include "st_th_dir.h"

static sj *json_in(tr_t *in)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    return sj_parse(p, n);
}

static void patch_out(sb_t *out, bool have, const st_patch *p, const char *mp)
{
    if (!have) {
        sb_tok(out, "none");
        return;
    }
    if (p->glonass) {
        sb_tok(out, "glo");
        sb_xs(out, p->value);
    } else {
        sb_tok(out, "drop");
        sb_u(out, p->n);
        for (size_t i = 0; i < p->n; i++) sb_u(out, p->types[i]);
    }
    ge_ds e = {0}, d = {0};
    if (st_patch_check(p, &e)) {
        sb_tok(out, "ok");
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s ? e.s : "", e.len);
    }
    st_patch_describe(&d, p, mp);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&e);
    ge_ds_free(&d);
}

static bool h_find(tr_t *in, sb_t *out)
{
    sj *v = json_in(in);
    char *code = th_str(in);
    char *mp = th_str(in);
    if (!v) return false;
    st_patch p;
    bool have = st_advice_find_patch(v, code, &p);
    patch_out(out, have, &p, mp);
    if (have) st_patch_free(&p);
    sj_free(v);
    return true;
}

/* Remplace chaque occurrence de `from` par `to`. */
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

static bool h_rewrite(tr_t *in, sb_t *out)
{
    size_t n;
    const char *text = th_bytes(in, &n);
    bool master = tr_b(in);
    char *pipe = th_str(in);
    char *mp = th_str(in);
    sj *pj = json_in(in);
    st_patch p;
    if (!pj || !st_patch_from_json(pj, &p)) {
        sj_free(pj);
        return false;
    }
    sj_free(pj);
    char dir[256], path[512];
    th_fresh_dir(dir, sizeof dir, "adv");
    snprintf(path, sizeof path, "%s/station.toml", dir);
    FILE *f = fopen(path, "wb");
    if (!f) {
        st_patch_free(&p);
        return false;
    }
    if (n) fwrite(text, 1, n, f);
    fclose(f);
    ge_ds b = {0}, e = {0};
    int r = st_advice_rewrite_config(path, master ? ST_MODE_PRO : ST_MODE_SIMPLE, pipe, mp, &p, &b, &e);
    st_patch_free(&p);
    bool ok = r == 0 || r == -1;
    if (r == 0) {
        sb_tok(out, "ok");
        th_dir_state(out, dir, b.s, "conseil");
    } else if (r == -1) {
        ge_ds t = {0};
        replace_all(&t, e.s ? e.s : "", e.len, dir, "D");
        sb_tok(out, "E");
        sb_x(out, t.s ? t.s : "", t.len);
        ge_ds_free(&t);
        th_dir_state(out, dir, nullptr, "conseil");
    }
    ge_ds_free(&b);
    ge_ds_free(&e);
    th_rm_rf(dir);
    return ok;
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

static bool h_journal(tr_t *in, sb_t *out)
{
    char dir[256], path[512];
    th_fresh_dir(dir, sizeof dir, "advj");
    snprintf(path, sizeof path, "%s/%s", dir, ST_ADVICE_JOURNAL);
    if (tr_b(in)) {
        FILE *f = fopen(path, "wb");
        if (!f) return false;
        fputs("{\"a\":1}\nnon\n\xff\n", f);
        fclose(f);
    }
    uint64_t nj = tr_u(in);
    for (uint64_t k = 0; k < nj; k++) {
        char *pipe = th_str(in);
        char *code = th_str(in);
        sj *pj = json_in(in);
        char *what = th_str(in);
        char *backup = th_str(in);
        st_patch p;
        if (!pj || !st_patch_from_json(pj, &p)) {
            sj_free(pj);
            return false;
        }
        sj_free(pj);
        st_advice_journal(dir, pipe, code, &p, what, backup);
        st_patch_free(&p);
    }
    size_t n = tr_u(in);
    sj *v = st_read_journal(dir, ST_ADVICE_JOURNAL, n);
    ge_ds t = {0}, r = {0};
    sj_write(&t, v);
    normalise_at(&r, t.s, t.len);
    sb_x(out, r.s, r.len);
    ge_ds_free(&t);
    ge_ds_free(&r);
    sj_free(v);
    th_rm_rf(dir);
    return true;
}

const handler_t ADVICE_HANDLERS[] = {
    {"st_advice_find", h_find},
    {"st_advice_rewrite", h_rewrite},
    {"st_advice_journal", h_journal},
    {nullptr, nullptr},
};
