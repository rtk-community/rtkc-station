/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : receivers.rs (voir oracle-station-chaines/src/m_rx.rs). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_receivers.h"

static char *cstr(tr_t *in)
{
    size_t n;
    uint8_t *p = tr_x(in, &n);
    char *s = case_alloc(n + 1);
    if (p && n) memcpy(s, p, n);
    s[n] = 0;
    return s;
}

static void state(sb_t *o, const st_sim_state *s)
{
    sb_u(o, s->n_rtcm);
    for (size_t k = 0; k < s->n_rtcm; k++) {
        sb_u(o, s->rtcm_t[k]);
        sb_f(o, s->rtcm_v[k]);
    }
    sb_xs(o, s->mode);
    if (s->has_ecef)
        for (int j = 0; j < 3; j++) sb_f(o, s->ecef[j]);
    else
        sb_none(o);
    if (s->has_llh)
        for (int j = 0; j < 3; j++) sb_f(o, s->llh[j]);
    else
        sb_none(o);
    sb_of(o, s->has_rate, s->rate_hz);
    sb_b(o, s->saved);
    sb_u(o, s->n_ubx);
    for (size_t k = 0; k < s->n_ubx; k++) {
        sb_xs(o, s->ubx[k].key);
        sb_f(o, s->ubx[k].v);
    }
    sb_ob(o, s->has_ubx_out, s->ubx_out);
    if (s->has_dynmodel)
        sb_i(o, s->dynmodel);
    else
        sb_none(o);
    sb_u(o, s->n_sbf);
    for (size_t k = 0; k < s->n_sbf; k++) {
        sb_xs(o, s->sbf[k].key);
        sb_xs(o, s->sbf[k].s);
    }
}

static void res(sb_t *o, int r, const st_sim_state *s, const ge_ds *e)
{
    if (r == -2) {
        sb_tok(o, "P");
    } else if (r) {
        sb_tok(o, "E");
        sb_x(o, e->s ? e->s : "", e->len);
    } else {
        sb_tok(o, "O");
        state(o, s);
    }
}

static void err_tok(sb_t *o, ge_ds *e)
{
    sb_tok(o, "E");
    sb_x(o, e->s ? e->s : "", e->len);
    ge_ds_free(e);
}

static bool h_receivers(tr_t *in, sb_t *out)
{
    const char *m = cstr(in), *p = cstr(in);
    ge_ds e = {0};
    st_rx_model model;
    bool has_model = st_rx_model_parse(m, &model, &e) == 0;
    if (has_model) {
        sb_tok(out, "O");
        sb_xs(out, st_rx_model_name(model));
        sb_b(out, st_rx_model_is_ublox(model));
    } else {
        err_tok(out, &e);
    }
    st_rx_port port;
    if (st_rx_port_parse(p, &port, &e) == 0) {
        sb_tok(out, "O");
        static const char *const names[4] = {"uart1", "uart2", "usb", "usb2"};
        sb_xs(out, names[port]);
    } else {
        err_tok(out, &e);
    }
    const char *pn;
    size_t pl;
    if (!tr_tok(in, &pn, &pl)) return false;
    port = pl == 5 && !memcmp(pn, "uart1", 5) ? ST_RXP_UART1 : pl == 5 && !memcmp(pn, "uart2", 5) ? ST_RXP_UART2
           : pl == 3                                                                          ? ST_RXP_USB
                                                                                              : ST_RXP_USB2;
    st_base_setup s = {.port = port};
    s.rate_hz = (uint32_t)tr_u(in);
    s.msm = (uint8_t)tr_u(in);
    s.n_systems = (size_t)tr_u(in);
    s.systems = case_alloc((s.n_systems + 1) * sizeof *s.systems);
    for (size_t k = 0; k < s.n_systems; k++) s.systems[k] = (uint32_t)tr_u(in);
    if (!tr_none(in)) {
        s.has_ecef = true;
        for (int j = 0; j < 3; j++) s.ecef[j] = tr_f(in);
    }
    s.survey_s = (uint32_t)tr_u(in);
    s.position_every_s = (uint32_t)tr_u(in);
    s.ephemeris_every_s = (uint32_t)tr_u(in);
    s.persist = tr_b(in);
    if (st_base_setup_validate(&s, &e) == 0) {
        sb_tok(out, "O");
        uint16_t t[16];
        uint32_t ev[16];
        size_t n = st_base_setup_messages(&s, t, ev);
        for (size_t k = 0; k < n; k++) {
            sb_u(out, t[k]);
            sb_u(out, ev[k]);
        }
    } else {
        err_tok(out, &e);
    }
    bool alt = tr_b(in);
    st_sim_state st;
    st_rx_list l = {0};
    if (st_rx_ublox_x20p(&s, &l, &e) == 0) {
        sb_tok(out, "O");
        sb_u(out, l.n);
        for (size_t k = 0; k < l.n; k++) sb_x(out, l.v[k].s ? l.v[k].s : "", l.v[k].len);
        if (alt && l.n) {
            size_t n;
            uint8_t *f = tr_x(in, &n);
            size_t j = (size_t)tr_u(in);
            if (!f || j >= l.n) return false;
            ge_ds_free(&l.v[j]);
            ge_ds_catn(&l.v[j], (const char *)f, n);
        }
        int r = st_rx_sim_ublox(&l, port, &st, &e);
        res(out, r, &st, &e);
        ge_ds_free(&e);
    } else {
        err_tok(out, &e);
    }
    st_rx_list_free(&l);
    if (st_rx_ublox_raw(&s, &l, &e) == 0) {
        sb_tok(out, "O");
        sb_u(out, l.n);
        for (size_t k = 0; k < l.n; k++) sb_x(out, l.v[k].s ? l.v[k].s : "", l.v[k].len);
        int r = st_rx_sim_ublox(&l, port, &st, &e);
        res(out, r, &st, &e);
        ge_ds_free(&e);
    } else {
        err_tok(out, &e);
    }
    st_rx_list_free(&l);
    uint32_t baud = (uint32_t)tr_u(in);
    if (st_rx_ublox_uart_baud(port, baud, s.persist, &l, &e) == 0) {
        sb_tok(out, "O");
        sb_x(out, l.v[0].s ? l.v[0].s : "", l.v[0].len);
    } else {
        err_tok(out, &e);
    }
    st_rx_list_free(&l);
    for (int w = 0; w < 2; w++) {
        int r = w ? st_rx_septentrio_mosaic(&s, &l, &e) : st_rx_unicore_um980(&s, &l, &e);
        if (r == 0) {
            sb_tok(out, "O");
            sb_u(out, l.n);
            for (size_t k = 0; k < l.n; k++) sb_x(out, l.v[k].s ? l.v[k].s : "", l.v[k].len);
            if (alt && l.n) {
                size_t n;
                uint8_t *f = tr_x(in, &n);
                size_t j = (size_t)tr_u(in);
                if (!f || j >= l.n) return false;
                ge_ds_free(&l.v[j]);
                ge_ds_catn(&l.v[j], (const char *)f, n);
                if (!l.v[j].s) ge_ds_cat(&l.v[j], "");
            }
            r = w ? st_rx_sim_septentrio(&l, &st, &e) : st_rx_sim_unicore(&l, &st, &e);
            res(out, r, &st, &e);
            ge_ds_free(&e);
        } else {
            err_tok(out, &e);
        }
        st_rx_list_free(&l);
    }
    if (has_model) {
        ge_ds d = {0};
        if (st_rx_render(model, &s, &d, &e) == 0) {
            sb_tok(out, "O");
            sb_x(out, d.s ? d.s : "", d.len);
        } else {
            err_tok(out, &e);
        }
        ge_ds_free(&d);
    }
    ge_ds_free(&e);
    return true;
}

const handler_t RX_HANDLERS[] = {
    {"sc_receivers", h_receivers},
    {nullptr, nullptr},
};
