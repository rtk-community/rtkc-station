/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : correction_intent.rs (voir oracle-station/src/m_intent.rs). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_intent.h"
#include "st_th.h"
#include "st_th_dir.h"

static bool read_intent(tr_t *in, st_intent *a)
{
    *a = (st_intent){0};
    a->key = st_strdup(th_str(in));
    a->pipeline = st_strdup(th_str(in));
    a->hub = st_strdup(th_str(in));
    a->instance = st_strdup(th_str(in));
    a->mountpoint = st_strdup(th_str(in));
    a->source_generation = tr_i(in);
    a->reference_generation = tr_i(in);
    a->created_ms = tr_i(in);
    a->config_sha256 = st_strdup(th_str(in));
    for (int k = 0; k < 3; k++) a->delta[k] = tr_f(in);
    size_t n;
    const char *b = th_bytes(in, &n);
    a->body = sj_parse(b, n);
    return a->key && a->pipeline && a->hub && a->instance && a->mountpoint && a->config_sha256 && a->body;
}

static void err_out(sb_t *out, const char *tag, int r, ge_ds *e)
{
    sb_tok(out, tag);
    if (r == ST_I_IO)
        sb_xs(out, "E-io");
    else
        sb_x(out, e->s ? e->s : "", e->len);
}

static int scmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void state(sb_t *out, const char *dir)
{
    char d[512];
    snprintf(d, sizeof d, "%s/correction-intents", dir);
    struct stat st;
    if (lstat(d, &st) != 0) {
        sb_tok(out, "nodir");
        return;
    }
    sb_tok(out, "dir");
    sb_u(out, st.st_mode & 07777);
    char *names[64];
    size_t n = 0;
    DIR *dd = opendir(d);
    if (dd) {
        struct dirent *e;
        while ((e = readdir(dd)) && n < 64) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            names[n++] = st_strdup(e->d_name);
        }
        closedir(dd);
    }
    qsort(names, n, sizeof *names, scmp);
    sb_u(out, n);
    for (size_t i = 0; i < n; i++) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", d, names[i]);
        struct stat fs;
        sb_xs(out, names[i]);
        sb_u(out, lstat(p, &fs) == 0 ? fs.st_mode & 07777 : 0);
        th_put_file(out, p);
        free(names[i]);
    }
}

static bool write_mode(const char *p, const char *t, size_t n, mode_t m)
{
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    if (n) fwrite(t, 1, n, f);
    fclose(f);
    return chmod(p, m) == 0;
}

static bool h_journal(tr_t *in, sb_t *out)
{
    char dir[256];
    th_fresh_dir(dir, sizeof dir, "intent");
    char d[512], name[65], p[700];
    snprintf(d, sizeof d, "%s/correction-intents", dir);
    st_digest_hex("base", 4, name);
    uint64_t prep = tr_u(in);
    if (prep >= 1) {
        mkdir(d, 0700);
        chmod(d, prep == 1 ? 0755 : 0700);
    }
    if (prep >= 3) {
        st_intent skip;
        bool ok = read_intent(in, &skip);
        st_intent_free(&skip);
        if (!ok) return false;
        size_t n;
        const char *t = th_bytes(in, &n);
        int64_t mode = tr_i(in);
        snprintf(p, sizeof p, "%s/%s.json", d, name);
        if (!write_mode(p, t, n, (mode_t)mode)) return false;
        size_t ln;
        const char *lk = th_bytes(in, &ln);
        snprintf(p, sizeof p, "%s/%s.lock", d, name);
        if (!write_mode(p, lk, ln, 0600)) return false;
    } else if (prep == 2) {
        if (tr_b(in)) {
            snprintf(p, sizeof p, "%s/%s.lock", d, name);
            if (!write_mode(p, "1", 1, 0600)) return false;
        }
    }
    uint64_t nop = tr_u(in);
    st_ijournal j = {.lock = -1, .dir = -1};
    bool have = false;
    bool ok = true;
    for (uint64_t k = 0; ok && k < nop; k++) {
        uint64_t op = tr_u(in);
        ge_ds e = {0};
        int r;
        switch (op) {
        case 0:
        case 5: {
            if (have) st_ijournal_close(&j);
            have = false;
            char *pipe = th_str(in);
            r = st_ijournal_open(&j, dir, pipe, &e);
            if (r == -2) ok = false;
            if (r == 0) {
                sb_tok(out, "ok");
                sb_b(out, j.has_record);
                have = true;
            } else {
                err_out(out, "E", r, &e);
            }
            break;
        }
        case 1: {
            st_intent a;
            if (!read_intent(in, &a)) {
                st_intent_free(&a);
                ok = false;
                break;
            }
            if (!have) {
                sb_tok(out, "nj");
            } else {
                r = st_ijournal_begin(&j, &a, &e);
                if (r == -2) ok = false;
                if (r == 0)
                    sb_tok(out, "ok");
                else
                    err_out(out, "E", r, &e);
            }
            st_intent_free(&a);
            break;
        }
        case 2: {
            size_t n;
            const char *t = th_bytes(in, &n);
            sj *a = sj_parse(t, n);
            if (!a) {
                ok = false;
                break;
            }
            if (!have) {
                sb_tok(out, "nj");
            } else {
                r = st_ijournal_acknowledge(&j, a, &e);
                if (r == -2) ok = false;
                if (r == 0)
                    sb_tok(out, "ok");
                else
                    err_out(out, "E", r, &e);
            }
            sj_free(a);
            break;
        }
        case 3:
            if (!have) {
                sb_tok(out, "nj");
            } else {
                r = st_ijournal_applied(&j, &e);
                if (r == -2) ok = false;
                if (r == 0)
                    sb_tok(out, "ok");
                else
                    err_out(out, "E", r, &e);
            }
            break;
        default: {
            st_ijournal j2;
            r = st_ijournal_open(&j2, dir, "base", &e);
            if (r == -2) ok = false;
            if (r == 0) {
                sb_tok(out, "ok2");
                sb_b(out, j2.has_record);
                st_ijournal_close(&j2);
            } else {
                err_out(out, "E2", r, &e);
            }
            break;
        }
        }
        ge_ds_free(&e);
    }
    if (have) st_ijournal_close(&j);
    if (ok) state(out, dir);
    th_rm_rf(dir);
    return ok;
}

static bool h_pure(tr_t *in, sb_t *out)
{
    st_intent a, b;
    bool oka = read_intent(in, &a);
    bool okb = read_intent(in, &b);
    bool ok = oka && okb;
    int64_t now = tr_i(in);
    char *lookup = th_str(in);
    size_t rn;
    const char *rt = th_bytes(in, &rn);
    int64_t rnow = tr_i(in);
    sj *reply = sj_parse(rt, rn);
    if (ok && reply) {
        ge_ds e = {0}, lp = {0};
        if (st_intent_check_resume(&a, &b, now, &e)) {
            sb_tok(out, "ok");
        } else {
            sb_tok(out, "E");
            sb_x(out, e.s, e.len);
        }
        ge_ds_free(&e);
        st_intent_lookup_path(&lp, &a, lookup);
        sb_x(out, lp.s, lp.len);
        ge_ds_free(&lp);
        sj *ack = st_intent_check_lookup(&a, reply, lookup, rnow, &e);
        if (ack) {
            ge_ds t = {0};
            sj_write(&t, ack);
            sb_tok(out, "ok");
            sb_x(out, t.s, t.len);
            ge_ds_free(&t);
            sj_free(ack);
        } else {
            sb_tok(out, "E");
            sb_x(out, e.s ? e.s : "", e.len);
        }
        ge_ds_free(&e);
    } else {
        ok = false;
    }
    sj_free(reply);
    st_intent_free(&a);
    st_intent_free(&b);
    return ok;
}

static bool h_digest(tr_t *in, sb_t *out)
{
    size_t n;
    const char *b = th_bytes(in, &n);
    char h[65];
    st_digest_hex(b, n, h);
    sb_xs(out, h);
    return true;
}

const handler_t INTENT_HANDLERS[] = {
    {"st_intent_journal", h_journal},
    {"st_intent_pure", h_pure},
    {"st_digest", h_digest},
    {nullptr, nullptr},
};
