/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : key_rotation.rs, key_rotation_state.rs, key_rotation_journal.rs et l'analyse de
 * `DateTime<Utc>` de chrono (voir oracle-station/src/m_keyrot.rs). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gc_test/harness.h"
#include "station/st_keyrot.h"
#include "st_th.h"
#include "st_th_dir.h"

/* Classe d'erreur comparée : serde_json (« E-json »), système (« E-io »), sinon le texte. */
static void err_class(sb_t *out, int r, const ge_ds *e)
{
    if (r == ST_K_JSON)
        sb_xs(out, "E-json");
    else if (r == -3)
        sb_xs(out, "E-io");
    else
        sb_x(out, e->s ? e->s : "", e->len);
}

static st_utc rd_utc(tr_t *in)
{
    st_utc t;
    t.secs = tr_i(in);
    t.nanos = (uint32_t)tr_u(in);
    return t;
}

static bool h_chrono(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_utc t;
    const char *e = st_chrono_parse_utc(s, n, &t);
    if (e) {
        sb_tok(out, "E");
        sb_xs(out, e);
    } else {
        sb_tok(out, "ok");
        sb_i(out, t.secs);
        sb_u(out, t.nanos);
    }
    return true;
}

static sj *rd_json(tr_t *in)
{
    size_t n;
    const char *b = th_bytes(in, &n);
    return sj_parse(b, n);
}

static bool h_audit(tr_t *in, sb_t *out)
{
    char *pinned = th_str(in);
    uint64_t seq = tr_u(in);
    sj *chain = rd_json(in);
    st_utc now = rd_utc(in);
    if (!chain) return false;
    st_candidate c = {0};
    ge_ds err = {0};
    int r = st_key_audit(pinned, seq, chain, now, &c, &err);
    bool ok = r != -2;
    if (r == 0) {
        sb_tok(out, "ok");
        sb_xs(out, c.key);
        sb_u(out, c.seq);
        sb_u(out, c.steps);
    } else {
        sb_tok(out, "E");
        err_class(out, r, &err);
    }
    st_candidate_free(&c);
    ge_ds_free(&err);
    sj_free(chain);
    return ok;
}

static bool h_state(tr_t *in, sb_t *out)
{
    st_hub_config h = {0};
    h.url = th_str(in);
    h.token_file = (char *)"secrets/t";
    if (!tr_none(in)) h.update_signing_key = th_str(in);
    if (!tr_none(in)) h.update_key_history = th_str(in);
    st_utc now = rd_utc(in);
    bool ok = true;
    ge_ds err = {0};
    int r = st_keyrot_validate(&h, now, &err);
    if (r == -2) ok = false;
    if (r == 0) {
        sb_tok(out, "ok");
    } else {
        sb_tok(out, "E");
        err_class(out, r, &err);
    }
    ge_ds_free(&err);
    sj *remote = rd_json(in);
    if (!remote) return false;
    bool has;
    ge_ds key = {0}, text = {0};
    err = (ge_ds){0};
    r = st_keyrot_advance(&h, remote, now, &has, &key, &text, &err);
    if (r == -2) ok = false;
    if (r) {
        sb_tok(out, "E");
        err_class(out, r, &err);
    } else if (!has) {
        sb_tok(out, "none");
    } else {
        sb_tok(out, "some");
        sb_x(out, key.s ? key.s : "", key.len);
        sb_x(out, text.s ? text.s : "", text.len);
    }
    ge_ds_free(&key);
    ge_ds_free(&text);
    ge_ds_free(&err);
    sj_free(remote);
    return ok;
}

static void out_cp(sb_t *out, const char *tag, const st_checkpoint *c)
{
    sb_tok(out, tag);
    sb_u(out, c->seq);
    sb_xs(out, c->digest);
}

static bool h_journal(tr_t *in, sb_t *out)
{
    char *url = th_str(in), *anchor = th_str(in);
    sj *full = rd_json(in);
    st_utc now = rd_utc(in);
    if (!full) return false;
    bool ok = true;
    ge_ds err = {0};
    st_binding b = {0};
    int r = st_binding_new(url, anchor, &b, &err);
    if (r) {
        sb_tok(out, "Eb");
        err_class(out, r, &err);
        ge_ds_free(&err);
        sj_free(full);
        return r != -2;
    }
    char dir[256], path[320];
    th_fresh_dir(dir, sizeof dir, "kj");
    snprintf(path, sizeof path, "%s/trust/journal.json", dir);
    bool raw = tr_b(in);
    st_binding b2 = b;
    if (raw) b2 = (st_binding){url, anchor};
    st_checkpoint cp;
    r = st_kjournal_initialize(path, &b2, now, &cp, &err);
    if (r) {
        if (r == -2) ok = false;
        sb_tok(out, "E");
        err_class(out, r, &err);
        goto fin;
    }
    out_cp(out, "ok", &cp);
    uint64_t alter = tr_u(in);
    if (alter == 0) {
        FILE *f = fopen(path, "w");
        if (f) {
            fputs("{\"schema\":1", f);
            fclose(f);
        }
    } else if (alter == 1) {
        chmod(path, 0644);
    }
    uint64_t k = tr_u(in);
    size_t total = sj_len(full);
    sj *part = sj_arr();
    for (size_t q = 0; q < k && q < total; q++) { if (!sj_push(part, sj_clone(sj_at(full, q)))) ok = false; }
    for (int round = 0; round < 2; round++) {
        ge_ds_free(&err);
        st_kjournal j;
        r = st_kjournal_open(&j, path, &b, &cp, now, &err);
        if (r) {
            if (r == -2) ok = false;
            sb_tok(out, "E");
            err_class(out, r, &err);
            continue;
        }
        sb_tok(out, "open");
        st_kprepared p;
        r = st_kjournal_prepare(&j, round == 0 ? part : full, now, &p, &err);
        if (r) {
            if (r == -2) ok = false;
            sb_tok(out, "E");
            err_class(out, r, &err);
            st_kjournal_close(&j);
            continue;
        }
        out_cp(out, "prep", &p.checkpoint);
        st_checkpoint c2;
        r = st_kjournal_commit(&j, &p, &c2, &err);
        if (r) {
            if (r == -2) ok = false;
            sb_tok(out, "E");
            err_class(out, r, &err);
        } else {
            out_cp(out, "commit", &c2);
        }
    }
    sj_free(part);
    {
        FILE *f = fopen(path, "rb");
        ge_ds t = {0};
        if (f) {
            char buf[4096];
            size_t m;
            while ((m = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&t, buf, m);
            fclose(f);
        }
        sb_x(out, t.s ? t.s : "", t.len);
        ge_ds_free(&t);
    }
fin:
    th_rm_rf(dir);
    st_binding_free(&b);
    ge_ds_free(&err);
    sj_free(full);
    return ok;
}

const handler_t KEYROT_HANDLERS[] = {
    {"st_chrono_utc", h_chrono},
    {"st_key_audit", h_audit},
    {"st_keyrot_state", h_state},
    {"st_kjournal", h_journal},
    {nullptr, nullptr},
};
