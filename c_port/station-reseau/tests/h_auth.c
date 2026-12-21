/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : uiauth.rs et actionsession.rs. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rd_mon.h"
#include "station/st_uiauth.h"

static bool h_verify(tr_t *in, sb_t *out)
{
    size_t ln, pn;
    const char *l = th_bytes(in, &ln);
    const char *p = th_bytes(in, &pn);
    ge_ds e = {0};
    int r = st_verify_hash(l, ln, p, pn, &e);
    if (r >= 0) {
        sb_u(out, 1);
        sb_b(out, r == 1);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

static bool h_basic(tr_t *in, sb_t *out)
{
    size_t n;
    const char *h = th_bytes(in, &n);
    char *u, *p;
    size_t un, pn;
    if (st_parse_basic(h, n, &u, &un, &p, &pn)) {
        sb_u(out, 1);
        sb_x(out, u, un);
        sb_x(out, p, pn);
        free(u);
        free(p);
    } else {
        sb_u(out, 0);
    }
    return true;
}

static bool h_hash(tr_t *in, sb_t *out)
{
    size_t n;
    const char *p = th_bytes(in, &n);
    ge_ds l = {0}, e = {0};
    if (st_hash_password(p, n, &l, &e)) {
        ge_ds e2 = {0};
        sb_u(out, 1);
        sb_b(out, st_verify_hash(l.s, l.len, p, n, &e2) == 1);
        sb_u(out, l.len);
        ge_ds_free(&e2);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&l);
    ge_ds_free(&e);
    return true;
}

static bool h_cookie(tr_t *in, sb_t *out)
{
    char *line = rd_ostr(in);
    size_t cn;
    const char *c = th_bytes(in, &cn);
    char *tok = th_str(in);
    bool https = tr_b(in);
    char fp[65];
    st_sess_fingerprint(line, fp);
    sb_xs(out, fp);
    char *t;
    if (st_sess_cookie_token(c, cn, &t)) {
        sb_xs(out, t);
        free(t);
    } else {
        sb_none(out);
    }
    ge_ds d = {0};
    st_sess_set_cookie(&d, tok, https);
    sb_ds(out, &d);
    return true;
}

static bool h_check(tr_t *in, sb_t *out)
{
    char *stored = rd_ostr(in);
    st_login *l = st_login_new("/nonexistent", stored, false);
    if (!l) return false;
    uint64_t n = tr_u(in);
    sb_b(out, st_login_configured(l));
    const uint64_t t0 = 1000000000000ull;
    for (uint64_t k = 0; k < n; k++) {
        uint64_t t = tr_u(in);
        size_t pn;
        const char *p = th_bytes(in, &pn);
        sb_u(out, st_login_check_at(l, p, pn, t0 + t * 1000000ull));
    }
    st_login_free(l);
    return true;
}

static void file_out(sb_t *out, const char *path)
{
    size_t n;
    char *t = st_read_small(path, (size_t)1 << 24, &n);
    if (t)
        sb_x(out, t, n);
    else
        sb_none(out);
    free(t);
}

static int k_dir;

static bool h_sessions(tr_t *in, sb_t *out)
{
    char base[256], sec[300], f[340];
    snprintf(base, sizeof base, "/tmp/essai-0/station-reseau-c-%d-%d", (int)getpid(), k_dir++);
    snprintf(sec, sizeof sec, "%s/secrets", base);
    snprintf(f, sizeof f, "%s/sessions.json", sec);
    mkdir("/tmp/essai-0", 0700);
    if (mkdir(base, 0700) || mkdir(sec, 0700)) return false;
    char *fp = th_str(in);
    bool present = tr_b(in);
    size_t cn;
    const char *contenu = th_bytes(in, &cn);
    if (present) {
        int fd = open(f, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) return false;
        bool w = cn == 0 || write(fd, contenu, cn) == (ssize_t)cn;
        close(fd);
        if (!w) return false;
    }
    st_sessions s;
    if (!st_sessions_load(&s, base, fp)) return false;
    sb_u(out, s.n);
    file_out(out, f);
    uint64_t nops = tr_u(in);
    for (uint64_t k = 0; k < nops; k++) {
        uint64_t op = tr_u(in);
        if (op == 0 || op == 1) {
            size_t tn;
            const char *t = th_bytes(in, &tn);
            if (op == 0) {
                const char *id = st_sessions_validate(&s, t, tn);
                if (id)
                    sb_xs(out, id);
                else
                    sb_none(out);
            } else {
                sb_b(out, st_sessions_revoke_token(&s, t, tn));
            }
        } else if (op == 2) {
            sb_b(out, st_sessions_revoke_id(&s, th_str(in)));
        } else if (op == 3) {
            sb_u(out, st_sessions_revoke_all(&s));
        } else if (op == 4) {
            sb_u(out, st_sessions_rekey(&s, th_str(in)));
        } else {
            char *cur = rd_ostr(in);
            sj *l = st_sessions_list(&s, cur);
            if (!l) {
                st_sessions_free(&s);
                return false;
            }
            sb_json(out, l);
            sj_free(l);
        }
        file_out(out, f);
    }
    st_sessions_free(&s);
    unlink(f);
    char tmp[400];
    /* fichiers temporaires éventuels du remplacement atomique */
    snprintf(tmp, sizeof tmp, "%s/sessions.json.tmp", sec);
    unlink(tmp);
    rmdir(sec);
    rmdir(base);
    return true;
}

const handler_t AUTH_HANDLERS[] = {
    {"st_auth_verify", h_verify}, {"st_auth_basic", h_basic},       {"st_auth_hash", h_hash},
    {"st_auth_cookie", h_cookie}, {"st_auth_check", h_check},       {"st_auth_sessions", h_sessions},
    {nullptr, nullptr},
};
