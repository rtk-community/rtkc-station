/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de rxlogin.rs (voir oracle-station-miseenroute/src/m_rxlogin.rs). */
#define _POSIX_C_SOURCE 200809L
#include "sm_th.h"

#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_rxlogin.h"

static void out_login(sb_t *out, const st_rxlogin *l)
{
    ge_ds a = {0}, b = {0}, c = {0};
    st_rxlogin_command_line(l, &a);
    st_rxlogin_label(l, &b);
    st_rxlogin_file_text(l, &c);
    sb_b(out, true);
    sb_xs(out, l->user);
    sb_x(out, a.s ? a.s : "", a.len);
    sb_x(out, b.s ? b.s : "", b.len);
    sb_x(out, c.s ? c.s : "", c.len);
    ge_ds_free(&a);
    ge_ds_free(&b);
    ge_ds_free(&c);
}

static bool h_new(tr_t *in, sb_t *out)
{
    size_t un, pn, tn;
    const char *u = th_bytes(in, &un), *p = th_bytes(in, &pn), *t = th_bytes(in, &tn);
    st_rxlogin l;
    ge_ds e = {0};
    if (st_rxlogin_new(&l, u, un, p, pn, &e)) {
        out_login(out, &l);
        ge_ds m = {0};
        st_rxlogin_mask(&l, t, tn, &m);
        sb_x(out, m.s ? m.s : "", m.len);
        ge_ds_free(&m);
        st_rxlogin_free(&l);
    } else {
        sb_b(out, false);
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    return true;
}

static bool h_parse(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_rxlogin l;
    ge_ds e = {0};
    if (st_rxlogin_parse(&l, t, n, &e)) {
        out_login(out, &l);
        st_rxlogin_free(&l);
    } else {
        sb_b(out, false);
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    if (st_rxlogin_from_command_file(&l, t, n)) {
        out_login(out, &l);
        st_rxlogin_free(&l);
    } else {
        sb_none(out);
    }
    return true;
}

static bool login_of_file(tr_t *in, st_rxlogin *l)
{
    size_t n;
    const char *ft = th_bytes(in, &n);
    ge_ds e = {0};
    bool ok = st_rxlogin_parse(l, ft, n, &e);
    ge_ds_free(&e);
    return ok;
}

static bool h_reply(tr_t *in, sb_t *out)
{
    st_rxlogin l;
    if (!login_of_file(in, &l)) return false;
    size_t n;
    const char *rx = th_bytes(in, &n);
    ge_ds why = {0};
    int r = st_rxlogin_reply(&l, rx, n, &why);
    sb_i(out, r);
    if (r < 0) sb_x(out, why.s ? why.s : "", why.len);
    ge_ds_free(&why);
    st_rxlogin_free(&l);
    return true;
}

static void masked(sb_t *out, const ge_ds *t, const char *dir)
{
    ge_ds m = {0};
    sm_replace(&m, t->s ? t->s : "", t->len, dir, strlen(dir), "@");
    sb_x(out, m.s ? m.s : "", m.len);
    ge_ds_free(&m);
}

static bool h_fichier(tr_t *in, sb_t *out)
{
    uint64_t kind = tr_u(in), mode = tr_u(in);
    size_t bn;
    const char *body = th_bytes(in, &bn);
    char dir[96];
    snprintf(dir, sizeof dir, "/tmp/essai-0/sm-c-rxl-%ld", (long)getpid());
    sm_th_rm_rf(dir);
    char sec[128], f[192];
    snprintf(sec, sizeof sec, "%s/secrets", dir);
    snprintf(f, sizeof f, "%s/septentrio-login", sec);
    if (sm_create_dir_all(sec)) return false;
    if (kind == 1) {
        if (sm_write_file(f, body, bn) || chmod(f, (mode_t)mode)) return false;
    } else if (kind == 2) {
        if (mkdir(f, 0777) || chmod(f, (mode_t)mode)) return false;
    } else if (kind == 3) {
        if (symlink("/nulle-part/absent", f)) return false;
    }
    st_rxlogin l;
    ge_ds e = {0};
    int r = st_rxlogin_load(&l, dir, &e);
    sb_i(out, r);
    if (r == 1) {
        out_login(out, &l);
        st_rxlogin_free(&l);
    } else if (r < 0) {
        masked(out, &e, dir);
    }
    ge_ds_free(&e);
    sm_th_rm_rf(dir);
    if (sm_create_dir_all(dir)) return false;
    bool bloque = tr_b(in);
    if (bloque && sm_write_file(sec, "x", 1)) return false;
    if (!login_of_file(in, &l)) return false;
    ge_ds p = {0};
    if (st_rxlogin_save(&l, dir, &p, &e)) {
        struct stat st, sd;
        if (stat(p.s, &st) || stat(sec, &sd)) return false;
        sb_b(out, true);
        masked(out, &p, dir);
        sb_u(out, st.st_mode & 0777);
        sb_u(out, sd.st_mode & 0777);
        ge_ds c = {0};
        if (sm_read(p.s, &c)) return false;
        sb_x(out, c.s ? c.s : "", c.len);
        ge_ds_free(&c);
        st_rxlogin r2;
        ge_ds e2 = {0};
        bool same = st_rxlogin_load(&r2, dir, &e2) == 1 && !strcmp(r2.user, l.user) && !strcmp(r2.password, l.password);
        if (r2.user) st_rxlogin_free(&r2);
        ge_ds_free(&e2);
        sb_b(out, same);
    } else {
        sb_b(out, false);
        masked(out, &e, dir);
    }
    ge_ds_free(&p);
    ge_ds_free(&e);
    st_rxlogin_free(&l);
    sm_th_rm_rf(dir);
    return true;
}

const handler_t RXLOGIN_HANDLERS[] = {
    {"sm_rxl_new", h_new},
    {"sm_rxl_parse", h_parse},
    {"sm_rxl_reply", h_reply},
    {"sm_rxl_fichier", h_fichier},
    {nullptr, nullptr},
};
