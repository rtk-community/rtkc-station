/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de l'envoi d'un profil (`apply::apply`, voir oracle-station-cli/src/m_rx.rs) : le
 * récepteur scripté de l'oracle (tokio::io::duplex) est rejoué par une liaison en mémoire. Après
 * l'écriture de la commande k, sa réponse rejoint le flux à lire (ou la liaison se ferme) ;
 * lectures de 4 096 octets au plus ; flux vide : délai dépassé, sauf après la dernière commande
 * (la sortie tirée est alors ajoutée, puis la fin). */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "../src/cli_int.h"

typedef struct {
    uint8_t **chunk;
    size_t *clen;
    bool *close_at;
    size_t n_cmds, written;
    uint8_t *verif;
    size_t vlen;
    uint8_t *pend;
    size_t pn, pos;
    bool closed, verif_done;
} script;

static void push(script *s, const uint8_t *p, size_t n)
{
    uint8_t *np = realloc(s->pend, s->pn + n + 1);
    if (!np) return;
    s->pend = np;
    if (n) memcpy(s->pend + s->pn, p, n);
    s->pn += n;
}

static ssize_t sc_read(void *ctx, uint8_t *b, size_t n, int64_t ms)
{
    (void)ms;
    script *s = ctx;
    if (s->pos == s->pn && !s->closed && s->written == s->n_cmds && !s->verif_done) {
        s->verif_done = true;
        push(s, s->verif, s->vlen);
        s->closed = true;
    }
    if (s->pos < s->pn) {
        size_t k = s->pn - s->pos < n ? s->pn - s->pos : n;
        memcpy(b, s->pend + s->pos, k);
        s->pos += k;
        return (ssize_t)k;
    }
    return s->closed ? 0 : -2;
}

static int sc_write(void *ctx, const uint8_t *p, size_t n)
{
    (void)p;
    (void)n;
    script *s = ctx;
    if (s->closed) return EPIPE;
    size_t k = s->written++;
    if (k >= s->n_cmds) return 0;
    if (s->close_at[k])
        s->closed = true;
    else
        push(s, s->chunk[k], s->clen[k]);
    return 0;
}

static const char *MODELS[4] = {"x20p", "ublox_brut", "um980", "mosaic"};
static const st_rx_port PORTS[4] = {ST_RXP_UART1, ST_RXP_UART2, ST_RXP_USB, ST_RXP_USB2};

static bool h_apply(tr_t *in, sb_t *out)
{
    size_t mi = (size_t)tr_u(in), pi = (size_t)tr_u(in);
    bool has_ecef = tr_b(in), persist = tr_b(in), login = tr_b(in);
    st_rx_model model;
    ge_ds e = {0};
    if (mi > 3 || pi > 3 || st_rx_model_parse(MODELS[mi], &model, &e)) return false;
    uint32_t systems[] = {'G', 'R', 'E', 'C'};
    st_base_setup s = {.port = PORTS[pi],
                       .rate_hz = 1,
                       .msm = 7,
                       .systems = systems,
                       .n_systems = 4,
                       .has_ecef = has_ecef,
                       .ecef = {4597000.123, 403000.5, 4381000.25},
                       .survey_s = 300,
                       .position_every_s = 10,
                       .ephemeris_every_s = 10,
                       .persist = persist};
    st_rxlogin l = {0};
    if (login && !st_rxlogin_new(&l, "base", 4, "motdepasse-1", 12, &e)) return false;
    st_rxcmds cmds;
    if (st_rx_commands(model, &s, login ? &l : nullptr, &cmds, &e)) {
        sb_tok(out, "B");
        ge_ds_free(&e);
        if (login) st_rxlogin_free(&l);
        return true;
    }
    script sc = {.n_cmds = cmds.n};
    sc.chunk = calloc(cmds.n + 1, sizeof *sc.chunk);
    sc.clen = calloc(cmds.n + 1, sizeof *sc.clen);
    sc.close_at = calloc(cmds.n + 1, sizeof *sc.close_at);
    for (size_t k = 0; k < cmds.n; k++) {
        if (tr_b(in))
            sc.chunk[k] = tr_x(in, &sc.clen[k]);
        else
            sc.close_at[k] = true;
    }
    sc.verif = tr_x(in, &sc.vlen);
    uint16_t expected[64];
    size_t ne = st_rx_expected_for(model, &s, expected);
    st_rxlink_ms lm;
    st_rxlink_ms_init(&lm, &sc, sc_read, sc_write);
    st_rxreport r;
    int err = 0;
    if (st_rx_apply(&lm.link, model, cmds.v, cmds.n, expected, ne, 300, 5000, &r, &err)) {
        sb_tok(out, "E");
    } else {
        sb_u(out, r.n_steps);
        for (size_t k = 0; k < r.n_steps; k++) {
            sb_u(out, r.steps[k].index);
            sb_x(out, r.steps[k].command.s ? r.steps[k].command.s : "", r.steps[k].command.len);
            if (r.steps[k].reply == ST_REPLY_ACK) {
                sb_tok(out, "A");
            } else if (r.steps[k].reply == ST_REPLY_REFUSED) {
                sb_tok(out, "R");
                sb_x(out, r.steps[k].detail.s ? r.steps[k].detail.s : "", r.steps[k].detail.len);
            } else {
                sb_tok(out, "T");
            }
        }
        sb_b(out, r.completed);
        sb_b(out, r.has_verification);
        if (r.has_verification) {
            sb_u(out, r.frames);
            size_t nt = 0;
            for (size_t t = 0; t < 4096; t++) nt += r.types[t] != 0;
            sb_u(out, nt);
            for (size_t t = 0; t < 4096; t++)
                if (r.types[t]) {
                    sb_u(out, t);
                    sb_u(out, r.types[t]);
                }
            sb_u(out, r.n_missing);
            for (size_t k = 0; k < r.n_missing; k++) sb_u(out, r.missing[k]);
            sb_u(out, r.rawx);
            sb_u(out, r.sfrbx);
            sb_b(out, r.ok);
        }
    }
    st_rxreport_free(&r);
    free(sc.pend);
    free(sc.chunk);
    free(sc.clen);
    free(sc.close_at);
    st_rxcmds_free(&cmds);
    if (login) st_rxlogin_free(&l);
    ge_ds_free(&e);
    return true;
}

const handler_t RX_HANDLERS[] = {
    {"scl_apply", h_apply},
    {nullptr, nullptr},
};
