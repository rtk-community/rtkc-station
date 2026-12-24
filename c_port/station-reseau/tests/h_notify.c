/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : notify.rs (partie sans réseau). st_ntf_admit compare toujours la règle du silence du Rust ;
 * la Station C ne s'en sert plus pour envoyer (écart voulu, st_alertes.h, essayé par c_alertes.c). */
#include <stdlib.h>
#include <string.h>

#include "rd_mon.h"
#include "station/st_notify.h"
#include "station/st_valid.h"

static bool h_smtp(tr_t *in, sb_t *out)
{
    char *u = th_str(in);
    st_smtp_tls t;
    char *h;
    uint16_t p;
    ge_ds e = {0};
    if (st_parse_smtp(u, &t, &h, &p, &e)) {
        sb_u(out, 1);
        sb_u(out, (uint64_t)t);
        sb_xs(out, h);
        sb_u(out, p);
        free(h);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

static bool h_url(tr_t *in, sb_t *out)
{
    char *w = th_str(in), *u = th_str(in);
    ge_ds e = {0};
    if (st_notify_check_url(w, u, &e)) {
        sb_u(out, 1);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

static bool h_validate(tr_t *in, sb_t *out)
{
    st_notify_config c = {0};
    c.ntfy = rd_ostr(in);
    c.webhook = rd_ostr(in);
    c.telegram_chat_id = rd_ostr(in);
    c.email_to = rd_ostr(in);
    c.email_smtp = rd_ostr(in);
    c.email_user = rd_ostr(in);
    c.email_from = rd_ostr(in);
    c.ntfy_token_file = tr_b(in) ? "secrets/ntfy" : nullptr;
    c.webhook_token_file = tr_b(in) ? "secrets/hook" : nullptr;
    c.telegram_token_file = tr_b(in) ? "secrets/tg" : nullptr;
    c.email_password_file = tr_b(in) ? "secrets/smtp" : nullptr;
    c.min_level = th_str(in);
    c.quiet_s = tr_u(in);
    c.resolved = tr_b(in);
    sb_u(out, st_notify_channels(&c));
    const char *s = st_notify_email_sender(&c);
    if (s)
        sb_xs(out, s);
    else
        sb_none(out);
    ge_ds e = {0};
    if (st_notify_validate(&c, &e)) {
        sb_u(out, 1);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

static bool h_admit(tr_t *in, sb_t *out)
{
    st_notify_config c = {0};
    c.min_level = th_str(in);
    c.quiet_s = tr_u(in);
    c.resolved = tr_b(in);
    char *station = th_str(in);
    uint64_t n = tr_u(in);
    st_notify_quiet q = {0};
    for (uint64_t k = 0; k < n; k++) {
        uint64_t t = tr_u(in);
        st_note note = {th_str(in), th_str(in), th_str(in), th_str(in), "2026-11-21T08:00:00Z"};
        sb_b(out, st_notify_admit(&c, &q, &note, t));
        ge_ds a = {0}, b = {0};
        st_notify_texts(station, &note, &a, &b);
        sb_ds(out, &a);
        sb_ds(out, &b);
        bool big = tr_b(in);
        uint64_t ne = tr_u(in);
        char *msg = nullptr;
        if (big) {
            size_t l = (size_t)tr_u(in);
            msg = case_alloc(l + 1);
            memset(msg, 'x', l);
            msg[l] = 0;
            note.message = msg;
        }
        const char **errs = case_alloc((ne + 1) * sizeof *errs);
        for (uint64_t i = 0; i < ne; i++) errs[i] = th_str(in);
        ge_ds line = {0}, e = {0};
        if (st_notify_journal_line(&note, errs, ne, &line, &e)) {
            sb_ds(out, &line);
        } else {
            sb_none(out);
            sb_ds(out, &e);
        }
        ge_ds_free(&line);
        ge_ds_free(&e);
    }
    st_notify_quiet_free(&q);
    return true;
}

const handler_t NOTIFY_HANDLERS[] = {
    {"st_ntf_smtp", h_smtp},
    {"st_ntf_url", h_url},
    {"st_ntf_validate", h_validate},
    {"st_ntf_admit", h_admit},
    {nullptr, nullptr},
};
