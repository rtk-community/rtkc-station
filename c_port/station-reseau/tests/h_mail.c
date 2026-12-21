/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : courriel des alertes (lettre 0.11.24, email-encoding 0.4.3 : adresses, affichage,
 * message, réponses SMTP, lecture d'un flux, données du message). */
#include <stdlib.h>
#include <string.h>

#include "rd_mon.h"
#include "station/st_mail.h"

static void w_mbox(sb_t *out, const st_mailbox *m)
{
    if (m->name)
        sb_xs(out, m->name);
    else
        sb_none(out);
    sb_xs(out, m->email);
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    st_mailbox_display(&d, m);
    sb_ds(out, &d);
    ge_ds_free(&d);
}

static bool h_mbox(tr_t *in, sb_t *out)
{
    size_t n;
    char *s = (char *)tr_x(in, &n);
    st_mailbox m;
    st_addr_err e = st_mailbox_parse(s, n, &m);
    if (e == ST_ADDR_OK) {
        sb_u(out, 1);
        w_mbox(out, &m);
        st_mailbox_free(&m);
    } else {
        sb_u(out, 0);
        sb_xs(out, st_addr_err_text(e));
    }
    st_mailbox *v;
    size_t nv;
    e = st_mailboxes_parse(s, n, &v, &nv);
    if (e == ST_ADDR_OK) {
        sb_u(out, 1);
        sb_u(out, nv);
        for (size_t i = 0; i < nv; i++) w_mbox(out, &v[i]);
        st_mailboxes_free(v, nv);
    } else {
        sb_u(out, 0);
        sb_xs(out, st_addr_err_text(e));
    }
    return true;
}

static bool h_build(tr_t *in, sb_t *out)
{
    char *from = th_str(in), *to = th_str(in), *title = th_str(in), *body = th_str(in), *ev = th_str(in);
    char *lv = th_str(in), *key = th_str(in), *at = th_str(in);
    int64_t date = (int64_t)tr_u(in);
    st_mail_msg m;
    ge_ds e = {0};
    if (st_mail_build(from, to, title, body, ev, lv, key, at, date, &m, &e)) {
        sb_u(out, 1);
        ge_ds d = {0};
        ge_ds_catn(&d, "", 0);
        st_smtp_data(&d, m.data.s, m.data.len);
        sb_ds(out, &m.data);
        if (m.from)
            sb_xs(out, m.from);
        else
            sb_none(out);
        sb_u(out, m.n_to);
        for (size_t i = 0; i < m.n_to; i++) sb_xs(out, m.to[i]);
        sb_b(out, m.non_ascii_addr);
        sb_ds(out, &d);
        ge_ds_free(&d);
        st_mail_msg_free(&m);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

static void w_ext(sb_t *out, const st_smtp_info *si)
{
    sb_b(out, si->eight_bit_mime);
    sb_b(out, si->smtp_utf8);
    sb_b(out, si->starttls);
    sb_b(out, si->auth_plain);
    sb_b(out, si->auth_login);
    sb_b(out, si->auth_xoauth2);
}

static bool h_resp(tr_t *in, sb_t *out)
{
    size_t n;
    char *s = (char *)tr_x(in, &n);
    st_smtp_resp r;
    ge_ds e = {0};
    st_smtp_parse p = st_smtp_parse_response(s, n, &r, &e);
    if (p == ST_SMTP_PARSE_OK) {
        sb_u(out, 1);
        sb_u(out, r.code);
        sb_u(out, r.n);
        for (size_t i = 0; i < r.n; i++) sb_xs(out, r.lines[i]);
        ge_ds j = {0}, c = {0};
        ge_ds_catn(&j, "", 0);
        ge_ds_catn(&c, "", 0);
        st_smtp_message_joined(&j, &r);
        st_smtp_code_error(&c, &r);
        sb_ds(out, &j);
        sb_ds(out, &c);
        ge_ds_free(&j);
        ge_ds_free(&c);
        st_smtp_info si;
        int k = st_smtp_server_info(&r, &si);
        sb_u(out, (uint64_t)k);
        if (k == 0) w_ext(out, &si);
        st_smtp_resp_free(&r);
    } else if (p == ST_SMTP_PARSE_INCOMPLETE) {
        sb_u(out, 2);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

/* Réponse suivante du flux : 1 lue et positive (*r), 0 erreur écrite (texte de lettre). */
static int next_resp(st_smtp_reader *rd, const char *s, size_t n, size_t *pos, st_smtp_resp *r, sb_t *out)
{
    ge_ds e = {0};
    size_t used;
    st_smtp_parse p = st_smtp_read(rd, s + *pos, n - *pos, true, &used, r, &e);
    *pos += used;
    if (p != ST_SMTP_PARSE_OK) {
        sb_u(out, 0);
        sb_ds(out, &e);
        ge_ds_free(&e);
        return 0;
    }
    ge_ds_free(&e);
    if (r->code / 100 == 2 || r->code / 100 == 3) return 1;
    ge_ds_catn(&e, "", 0);
    st_smtp_code_error(&e, r);
    st_smtp_resp_free(r);
    sb_u(out, 0);
    sb_ds(out, &e);
    ge_ds_free(&e);
    return 0;
}

/* `connect_with_transport` (accueil, EHLO, `ServerInfo`) puis `read_response`, sur le flux
 * entier (fin du flux après lui). */
static bool h_read(tr_t *in, sb_t *out)
{
    size_t n, pos = 0;
    const char *s = (const char *)tr_x(in, &n);
    st_smtp_reader *rd = st_smtp_reader_new();
    if (!rd) return false;
    st_smtp_resp r;
    if (next_resp(rd, s, n, &pos, &r, out)) {
        st_smtp_resp_free(&r);
        if (next_resp(rd, s, n, &pos, &r, out)) {
            st_smtp_info si;
            int k = st_smtp_server_info(&r, &si);
            if (k != 0) {
                sb_u(out, 0);
                sb_xs(out, "response error: Could not read server name");
            } else {
                sb_u(out, 1);
                ge_sv w = st_smtp_first_word(&r);
                sb_x(out, w.p, w.n);
                w_ext(out, &si);
            }
            st_smtp_resp_free(&r);
            if (k == 0 && next_resp(rd, s, n, &pos, &r, out)) {
                sb_u(out, 1);
                sb_u(out, r.code);
                sb_u(out, r.n);
                for (size_t i = 0; i < r.n; i++) sb_xs(out, r.lines[i]);
                st_smtp_resp_free(&r);
            }
        }
    }
    st_smtp_reader_free(rd);
    return true;
}

static bool h_data(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = (const char *)tr_x(in, &n);
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    st_smtp_data(&d, s, n);
    sb_ds(out, &d);
    ge_ds_free(&d);
    return true;
}

/* `Mailbox::new(nom, adresse)` : affichage de la première boîte, des boîtes, en-tête To. */
static bool h_display(tr_t *in, sb_t *out)
{
    size_t k = (size_t)tr_u(in);
    st_mailbox *v = case_alloc((k + 1) * sizeof *v);
    for (size_t i = 0; i < k; i++) {
        v[i].name = tr_none(in) ? nullptr : th_str(in);
        v[i].email = th_str(in);
        const char *at = strrchr(v[i].email, '@');
        v[i].at = at ? (size_t)(at - v[i].email) : 0;
    }
    ge_ds a = {0}, b = {0}, h = {0};
    ge_ds_catn(&a, "", 0);
    ge_ds_catn(&b, "", 0);
    ge_ds_catn(&h, "", 0);
    st_mailbox_display(&a, &v[0]);
    st_mailboxes_display(&b, v, k);
    st_mailboxes_header(&h, "To", v, k);
    sb_ds(out, &a);
    sb_ds(out, &b);
    sb_ds(out, &h);
    ge_ds_free(&a);
    ge_ds_free(&b);
    ge_ds_free(&h);
    return true;
}

static bool h_login(tr_t *in, sb_t *out)
{
    size_t n;
    char *s = (char *)tr_x(in, &n);
    int k = st_smtp_login_answer(s, n);
    if (k < 0) {
        sb_i(out, -1);
        sb_xs(out, "internal client error: Unrecognized challenge");
    } else {
        sb_u(out, (uint64_t)k);
    }
    return true;
}

const handler_t MAIL_HANDLERS[] = {
    {"st_mail_mbox", h_mbox},
    {"st_mail_build", h_build},
    {"st_smtp_resp", h_resp},
    {"st_smtp_login", h_login},
    {"st_smtp_read", h_read},
    {"st_smtp_data", h_data},
    {"st_mail_display", h_display},
    {nullptr, nullptr},
};
