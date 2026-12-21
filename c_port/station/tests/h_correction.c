/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : correction.rs, partie sans réécriture TOML (voir oracle-station/src/m_correction.rs). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_correction.h"
#include "st_th.h"
#include "st_th_dir.h"

static sj *json_in(tr_t *in)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    return sj_parse(p, n);
}

static bool h_local_peer(tr_t *in, sb_t *out)
{
    size_t n;
    const uint8_t *b = (const uint8_t *)th_bytes(in, &n);
    sb_b(out, n == 4 ? st_is_local_peer_v4(b) : st_is_local_peer_v6(b));
    return true;
}

static bool h_rfc3339(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    int64_t ms;
    int32_t off;
    if (st_parse_rfc3339(s, n, &ms, &off)) {
        sb_i(out, ms);
        sb_i(out, off);
    } else {
        sb_tok(out, "E");
    }
    return true;
}

static void err_out(sb_t *out, ge_ds *e)
{
    sb_tok(out, "E");
    sb_x(out, e->s ? e->s : "", e->len);
}

static bool h_observation_age(tr_t *in, sb_t *out)
{
    sj *pc = json_in(in);
    int64_t now = tr_i(in);
    ge_ds e = {0};
    if (st_check_observation_age(pc, now, &e))
        sb_tok(out, "ok");
    else
        err_out(out, &e);
    ge_ds_free(&e);
    sj_free(pc);
    return true;
}

static bool h_against_hub(tr_t *in, sb_t *out)
{
    sj *pc = json_in(in);
    int64_t f = tr_i(in), now = tr_i(in);
    double d[3] = {tr_f(in), tr_f(in), tr_f(in)};
    bool hr, hs;
    int64_t r = 0, s = 0;
    ge_ds e = {0};
    if (st_check_against_hub(pc, f, now, d, &hr, &r, &hs, &s, &e)) {
        sb_tok(out, "ok");
        if (hr)
            sb_i(out, r);
        else
            sb_none(out);
        if (hs)
            sb_i(out, s);
        else
            sb_none(out);
    } else {
        err_out(out, &e);
    }
    ge_ds_free(&e);
    sj_free(pc);
    return true;
}

static bool h_fmt_enu(tr_t *in, sb_t *out)
{
    double d[3] = {tr_f(in), tr_f(in), tr_f(in)};
    ge_ds s = {0};
    st_fmt_enu(&s, d);
    sb_x(out, s.s, s.len);
    ge_ds_free(&s);
    return true;
}

static bool h_check_declaration(tr_t *in, sb_t *out)
{
    sj *v = json_in(in);
    char *mp = th_str(in);
    int64_t rg = tr_i(in);
    ge_ds e = {0};
    if (st_check_declaration(v, mp, rg, &e))
        sb_tok(out, "ok");
    else
        err_out(out, &e);
    ge_ds_free(&e);
    sj_free(v);
    return true;
}

static bool h_shifted(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    double d[3] = {tr_f(in), tr_f(in), tr_f(in)};
    st_config cfg;
    if (!st_config_parse(t, n, &cfg)) {
        sb_tok(out, "config-refusee");
        return true;
    }
    bool e;
    double v[3];
    ge_ds er = {0};
    if (st_correction_shifted(&cfg.pipelines[0].station, d, &e, v, &er)) {
        sb_b(out, e);
        sb_fc(out, v[0]);
        sb_fc(out, v[1]);
        sb_fc(out, v[2]);
    } else {
        err_out(out, &er);
    }
    ge_ds_free(&er);
    st_config_free(&cfg);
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

static bool h_journal(tr_t *in, sb_t *out)
{
    char base[256];
    snprintf(base, sizeof base, "/tmp/essai-0/station-c-corr-%ld", (long)getpid());
    mkdir("/tmp/essai-0", 0700);
    mkdir(base, 0755);
    char p[512];
    snprintf(p, sizeof p, "%s/%s", base, ST_CORRECTION_JOURNAL);
    unlink(p);
    if (!tr_none(in)) {
        size_t n;
        const char *b = th_bytes(in, &n);
        FILE *f = fopen(p, "wb");
        if (f) {
            if (n) fwrite(b, 1, n, f);
            fclose(f);
        }
    }
    uint64_t nj = tr_u(in);
    for (uint64_t k = 0; k < nj; k++) {
        char *pipe = th_str(in);
        double d[3] = {tr_f(in), tr_f(in), tr_f(in)};
        sj *decl = json_in(in);
        char *backup = th_str(in);
        st_correction_journal(base, pipe, d, decl, backup);
        sj_free(decl);
    }
    size_t n = tr_u(in);
    sj *v = st_read_journal(base, ST_CORRECTION_JOURNAL, n);
    ge_ds t = {0}, r = {0};
    sj_write(&t, v);
    normalise_at(&r, t.s, t.len);
    sb_x(out, r.s, r.len);
    ge_ds_free(&t);
    ge_ds_free(&r);
    sj_free(v);
    unlink(p);
    rmdir(base);
    return true;
}


static bool h_rewrite(tr_t *in, sb_t *out)
{
    size_t n;
    const char *text = th_bytes(in, &n);
    char *pipe = th_str(in);
    st_station_rewrite nw = {0};
    nw.has_ecef = tr_b(in);
    for (int k = 0; k < 3; k++) nw.ecef[k] = tr_f(in);
    nw.has_llh = tr_b(in);
    for (int k = 0; k < 3; k++) nw.llh[k] = tr_f(in);
    char dir[256], p[512];
    th_fresh_dir(dir, sizeof dir, "rw");
    snprintf(p, sizeof p, "%s/station.toml", dir);
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    if (n) fwrite(text, 1, n, f);
    fclose(f);
    ge_ds b = {0}, e = {0};
    int r = st_correction_rewrite_config(p, pipe, &nw, &b, &e);
    if (r == -2) return false;
    if (r == 0) {
        sb_tok(out, "ok");
        th_dir_state(out, dir, b.s, "correction");
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s ? e.s : "", e.len);
        th_dir_state(out, dir, nullptr, "correction");
    }
    ge_ds_free(&b);
    ge_ds_free(&e);
    th_rm_rf(dir);
    return true;
}

const handler_t CORRECTION_HANDLERS[] = {
    {"st_local_peer", h_local_peer},
    {"st_rfc3339", h_rfc3339},
    {"st_observation_age", h_observation_age},
    {"st_against_hub", h_against_hub},
    {"st_fmt_enu", h_fmt_enu},
    {"st_check_declaration", h_check_declaration},
    {"st_shifted", h_shifted},
    {"st_correction_journal", h_journal},
    {"st_correction_rewrite", h_rewrite},
    {nullptr, nullptr},
};
