/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Profils de récepteurs et récepteurs simulés (lot A, tranche 2). Voir st_receivers.h. */
#include "station/st_receivers.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_geo.h"
#include "../../station/src/st_util.h"

static int fail(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return -1;
}

static bool sv_is(ge_sv s, const char *lit) { return ge_sv_eq(s, lit); }

static void lower_trim(ge_ds *d, const char *s)
{
    ge_sv t = ge_sv_trim(ge_sv_cstr(s));
    for (size_t i = 0; i < t.n; i++) ge_ds_ch(d, (char)(t.p[i] >= 'A' && t.p[i] <= 'Z' ? t.p[i] + 32 : t.p[i]));
}

int st_rx_model_parse(const char *s, st_rx_model *out, ge_ds *err)
{
    static const struct {
        const char *n;
        st_rx_model m;
    } t[] = {{"ublox_x20p", ST_RX_UBLOX_X20P},       {"x20p", ST_RX_UBLOX_X20P},
             {"ublox_brut", ST_RX_UBLOX_RAW},        {"ublox_raw", ST_RX_UBLOX_RAW},
             {"f9p_brut", ST_RX_UBLOX_RAW},          {"x20p_brut", ST_RX_UBLOX_RAW},
             {"unicore_um980", ST_RX_UNICORE_UM980}, {"um980", ST_RX_UNICORE_UM980},
             {"unicore_um982", ST_RX_UNICORE_UM980}, {"um982", ST_RX_UNICORE_UM980},
             {"septentrio_mosaic", ST_RX_SEPTENTRIO_MOSAIC}, {"mosaic", ST_RX_SEPTENTRIO_MOSAIC},
             {"mosaic_x5", ST_RX_SEPTENTRIO_MOSAIC},  {"mosaic_g5", ST_RX_SEPTENTRIO_MOSAIC},
             {"septentrio_mosaic_x5", ST_RX_SEPTENTRIO_MOSAIC}, {"septentrio_mosaic_g5", ST_RX_SEPTENTRIO_MOSAIC}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (strcmp(s, t[i].n) == 0) {
            *out = t[i].m;
            return 0;
        }
    st_ds_printf(err,
                 "récepteur « %s » inconnu (ublox_x20p, ublox_brut, unicore_um980, unicore_um982, septentrio_mosaic)",
                 s);
    return -1;
}

const char *st_rx_model_name(st_rx_model m)
{
    switch (m) {
    case ST_RX_UBLOX_X20P: return "ublox_x20p";
    case ST_RX_UBLOX_RAW: return "ublox_brut";
    case ST_RX_UNICORE_UM980: return "unicore_um980";
    default: return "septentrio_mosaic";
    }
}

bool st_rx_model_is_ublox(st_rx_model m) { return m == ST_RX_UBLOX_X20P || m == ST_RX_UBLOX_RAW; }

int st_rx_port_parse(const char *s, st_rx_port *out, ge_ds *err)
{
    ge_ds l = {0};
    lower_trim(&l, s);
    const char *x = l.s ? l.s : "";
    int r = 0;
    if (!strcmp(x, "uart1") || !strcmp(x, "com1"))
        *out = ST_RXP_UART1;
    else if (!strcmp(x, "uart2") || !strcmp(x, "com2"))
        *out = ST_RXP_UART2;
    else if (!strcmp(x, "usb") || !strcmp(x, "usb1"))
        *out = ST_RXP_USB;
    else if (!strcmp(x, "usb2"))
        *out = ST_RXP_USB2;
    else {
        st_ds_printf(err, "port « %s » inconnu (uart1, uart2, usb, usb2)", x);
        r = -1;
    }
    ge_ds_free(&l);
    return r;
}

int st_base_setup_validate(const st_base_setup *s, ge_ds *err)
{
    if (s->rate_hz < 1 || s->rate_hz > 20) return fail(err, "rate_hz : 1 à 20");
    if (s->msm != 4 && s->msm != 7) return fail(err, "msm : 4 ou 7");
    bool bad = s->n_systems == 0;
    for (size_t i = 0; i < s->n_systems; i++) {
        uint32_t c = s->systems[i];
        bad |= !(c == 'G' || c == 'R' || c == 'E' || c == 'C');
    }
    if (bad) return fail(err, "systems : G, R, E, C");
    if (s->has_ecef) {
        double r = sqrt(s->ecef[0] * s->ecef[0] + s->ecef[1] * s->ecef[1] + s->ecef[2] * s->ecef[2]);
        if (!(r >= 6.3e6 && r < 6.4e6)) return fail(err, "ecef : position hors de la surface terrestre");
    }
    return 0;
}

size_t st_base_setup_messages(const st_base_setup *s, uint16_t *t, uint32_t *every)
{
    size_t n = 0;
    t[n] = 1005;
    every[n++] = s->position_every_s;
    bool glo = false;
    for (size_t i = 0; i < s->n_systems; i++) {
        uint32_t c = s->systems[i];
        uint16_t m, e;
        if (c == 'G') {
            m = 1070;
            e = 1019;
        } else if (c == 'R') {
            m = 1080;
            e = 1020;
            glo = true;
        } else if (c == 'E') {
            m = 1090;
            e = 1046;
        } else {
            m = 1120;
            e = 1042;
        }
        t[n] = (uint16_t)(m + s->msm);
        every[n++] = 1;
        t[n] = e;
        every[n++] = s->ephemeris_every_s;
    }
    if (glo) {
        t[n] = 1230;
        every[n++] = s->position_every_s;
    }
    return n;
}

void st_rx_list_free(st_rx_list *l)
{
    for (size_t i = 0; i < l->n; i++) ge_ds_free(&l->v[i]);
    free(l->v);
    *l = (st_rx_list){0};
}

static ge_ds *list_add(st_rx_list *l)
{
    ge_ds *v = realloc(l->v, (l->n + 1) * sizeof *v);
    if (!v) return nullptr;
    l->v = v;
    l->v[l->n] = (ge_ds){0};
    return &l->v[l->n++];
}

/* ---- u-blox ------------------------------------------------------------------------------ */

#define CFG_RATE_MEAS 0x30210001u
#define TMODE_MODE 0x20030001u
#define TMODE_POS_TYPE 0x20030002u
#define TMODE_SVIN_MIN_DUR 0x40030010u
#define TMODE_SVIN_ACC_LIMIT 0x40030011u
static const uint32_t TMODE_ECEF[3] = {0x40030003u, 0x40030004u, 0x40030005u};
static const uint32_t TMODE_ECEF_HP[3] = {0x20030006u, 0x20030007u, 0x20030008u};
#define UBX_RXM_RAWX_UART1 0x209102A5u
#define UBX_RXM_SFRBX_UART1 0x20910232u
#define UBX_NAV_PVT_UART1 0x20910007u
#define UBX_MON_RF_UART1 0x2091035Au
static const uint32_t OUTPROT[3] = {0x10740001u, 0x10760001u, 0x10780001u};
#define NAVSPG_DYNMODEL 0x20110021u
#define UART1_BAUDRATE 0x40520001u
#define UART2_BAUDRATE 0x40530001u

static uint32_t msgout_uart1(uint16_t t)
{
    switch (t) {
    case 1005: return 0x209102BE;
    case 1074: return 0x2091035F;
    case 1077: return 0x209102CD;
    case 1084: return 0x20910364;
    case 1087: return 0x209102D2;
    case 1094: return 0x20910369;
    case 1097: return 0x20910319;
    case 1124: return 0x2091036E;
    case 1127: return 0x209102D7;
    case 1230: return 0x20910304;
    default: return 0;
    }
}

static size_t key_size(uint32_t k)
{
    switch ((k >> 28) & 7) {
    case 1:
    case 2: return 1;
    case 3: return 2;
    case 4: return 4;
    case 5: return 8;
    default: return 0;
    }
}

static void ubx_frame(ge_ds *f, uint8_t cl, uint8_t id, const uint8_t *p, size_t n)
{
    uint8_t h[6] = {0xB5, 0x62, cl, id, (uint8_t)(n & 0xff), (uint8_t)((n >> 8) & 0xff)};
    ge_ds_catn(f, (const char *)h, 6);
    ge_ds_catn(f, (const char *)p, n);
    uint8_t a = 0, b = 0;
    for (size_t i = 2; i < f->len; i++) {
        a = (uint8_t)(a + (uint8_t)f->s[i]);
        b = (uint8_t)(b + a);
    }
    ge_ds_ch(f, (char)a);
    ge_ds_ch(f, (char)b);
}

typedef struct {
    uint32_t k;
    int64_t v;
} item;

static void valset(ge_ds *f, const item *it, size_t n, bool persist)
{
    uint8_t *p = malloc(4 + n * 12);
    if (!p) {
        f->oom = true;
        return;
    }
    size_t m = 0;
    p[m++] = 0;
    p[m++] = persist ? 0x07 : 0x01;
    p[m++] = 0;
    p[m++] = 0;
    for (size_t i = 0; i < n; i++) {
        for (int b = 0; b < 4; b++) p[m++] = (uint8_t)(it[i].k >> (8 * b));
        uint64_t v = (uint64_t)it[i].v;
        for (size_t b = 0; b < key_size(it[i].k); b++) p[m++] = (uint8_t)(v >> (8 * b));
    }
    ubx_frame(f, 0x06, 0x8A, p, m);
    free(p);
}

static int valsets(const item *it, size_t n, bool persist, st_rx_list *out)
{
    for (size_t i = 0; i < n; i += 64) {
        ge_ds *f = list_add(out);
        if (!f) return -2;
        valset(f, it + i, n - i < 64 ? n - i : 64, persist);
    }
    return 0;
}

static int64_t sat_i64(double x)
{
    if (isnan(x)) return 0;
    if (x >= 9223372036854775807.0) return INT64_MAX;
    if (x <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)x;
}

int st_rx_ublox_x20p(const st_base_setup *s, st_rx_list *out, ge_ds *err)
{
    if (st_base_setup_validate(s, err)) return -1;
    uint32_t off;
    switch (s->port) {
    case ST_RXP_UART1: off = 0; break;
    case ST_RXP_UART2: off = 1; break;
    case ST_RXP_USB: off = 2; break;
    default: return fail(err, "le X20P n'a qu'un port USB (usb)");
    }
    item it[64];
    size_t n = 0;
    it[n++] = (item){CFG_RATE_MEAS, (int64_t)(1000 / s->rate_hz)};
    uint16_t t[16];
    uint32_t ev[16];
    size_t nm = st_base_setup_messages(s, t, ev);
    for (size_t i = 0; i < nm; i++) {
        uint32_t k = msgout_uart1(t[i]);
        if (!k) continue;
        uint32_t per = ev[i] * s->rate_hz; /* u32, replié comme le Rust optimisé */
        it[n++] = (item){k + off, (int64_t)(per < 255 ? per : 255)};
    }
    if (s->has_ecef) {
        it[n++] = (item){TMODE_MODE, 2};
        it[n++] = (item){TMODE_POS_TYPE, 0};
        for (int i = 0; i < 3; i++) {
            int64_t tenth = sat_i64(round(s->ecef[i] * 10000.0));
            int64_t cm = tenth / 100;
            it[n++] = (item){TMODE_ECEF[i], cm};
            it[n++] = (item){TMODE_ECEF_HP[i], tenth - cm * 100};
        }
    } else {
        it[n++] = (item){TMODE_MODE, 1};
        it[n++] = (item){TMODE_SVIN_MIN_DUR, (int64_t)s->survey_s};
        it[n++] = (item){TMODE_SVIN_ACC_LIMIT, 20000};
    }
    return valsets(it, n, s->persist, out);
}

int st_rx_ublox_raw(const st_base_setup *s, st_rx_list *out, ge_ds *err)
{
    if (st_base_setup_validate(s, err)) return -1;
    if (s->rate_hz > 10) return fail(err, "sortie brute : 10 Hz au plus (RAWX de quatre constellations)");
    if (s->port == ST_RXP_USB2) return fail(err, "le récepteur u-blox n'a qu'un port USB (usb)");
    uint32_t off = (uint32_t)s->port;
    item it[7] = {{CFG_RATE_MEAS, (int64_t)(1000 / s->rate_hz)},
                  {NAVSPG_DYNMODEL, 2},
                  {OUTPROT[off], 1},
                  {UBX_RXM_RAWX_UART1 + off, 1},
                  {UBX_RXM_SFRBX_UART1 + off, 1},
                  {UBX_NAV_PVT_UART1 + off, 1},
                  {UBX_MON_RF_UART1 + off, 10 * (int64_t)s->rate_hz}};
    return valsets(it, 7, s->persist, out);
}

int st_rx_ublox_uart_baud(st_rx_port port, uint32_t baud, bool persist, st_rx_list *out, ge_ds *err)
{
    uint32_t key;
    if (port == ST_RXP_UART1)
        key = UART1_BAUDRATE;
    else if (port == ST_RXP_UART2)
        key = UART2_BAUDRATE;
    else
        return fail(err, "débit : port série UART1 ou UART2 seulement");
    static const uint32_t ok[6] = {38400, 57600, 115200, 230400, 460800, 921600};
    bool good = false;
    for (int i = 0; i < 6; i++) good |= ok[i] == baud;
    if (!good) {
        st_ds_printf(err, "débit %u : 38 400, 57 600, 115 200, 230 400, 460 800 ou 921 600 bauds", (unsigned)baud);
        return -1;
    }
    item it = {key, (int64_t)baud};
    return valsets(&it, 1, persist, out);
}

/* ---- Unicore ----------------------------------------------------------------------------- */

static ge_ds *line(st_rx_list *l)
{
    ge_ds *d = list_add(l);
    return d;
}

int st_rx_unicore_um980(const st_base_setup *s, st_rx_list *out, ge_ds *err)
{
    if (st_base_setup_validate(s, err)) return -1;
    const char *port;
    switch (s->port) {
    case ST_RXP_UART1: port = "COM1"; break;
    case ST_RXP_UART2: port = "COM2"; break;
    case ST_RXP_USB: port = "COM3"; break;
    default: return fail(err, "le UM980 n'a qu'un port USB (usb)");
    }
    ge_ds *d = line(out);
    if (!d) return -2;
    st_ds_printf(d, "UNLOG %s", port);
    if (!(d = line(out))) return -2;
    if (s->has_ecef) {
        gc_llh g = gc_ecef_to_llh((gc_ecef){s->ecef[0], s->ecef[1], s->ecef[2]});
        ge_ds_cat(d, "MODE BASE ");
        ge_ds_fixed(d, g.lat, 0, 10);
        ge_ds_ch(d, ' ');
        ge_ds_fixed(d, g.lon, 0, 10);
        ge_ds_ch(d, ' ');
        ge_ds_fixed(d, g.h, 0, 4);
    } else {
        st_ds_printf(d, "MODE BASE TIME %u 2", (unsigned)s->survey_s);
    }
    uint16_t t[16];
    uint32_t ev[16];
    size_t nm = st_base_setup_messages(s, t, ev);
    for (size_t i = 0; i < nm; i++) {
        if (!(d = line(out))) return -2;
        st_ds_printf(d, "RTCM%u %s ", (unsigned)t[i], port);
        if (ev[i] == 1 && s->rate_hz > 1)
            ge_ds_disp(d, 1.0 / (double)s->rate_hz);
        else
            st_ds_printf(d, "%u", (unsigned)ev[i]);
    }
    if (!(d = line(out))) return -2;
    st_ds_printf(d, "RTCM1033 %s 10", port);
    if (s->persist) {
        if (!(d = line(out))) return -2;
        ge_ds_cat(d, "SAVECONFIG");
    }
    return 0;
}

/* ---- Septentrio -------------------------------------------------------------------------- */

static void interval_group(ge_ds *d, uint16_t t)
{
    if (t >= 1071 && t <= 1137)
        st_ds_printf(d, "MSM%u", (unsigned)(t % 10));
    else if (t == 1005 || t == 1006)
        ge_ds_cat(d, "RTCM1005|6");
    else
        st_ds_printf(d, "RTCM%u", (unsigned)t);
}

static void fmt_period(ge_ds *d, double p)
{
    if (fabs(p - round(p)) < 1e-9)
        st_ds_printf(d, "%lld", (long long)sat_i64(round(p)));
    else
        ge_ds_disp(d, p);
}

typedef struct {
    char g[24];
    double per;
} group;

static int group_cmp(const void *a, const void *b) { return strcmp(((const group *)a)->g, ((const group *)b)->g); }

int st_rx_septentrio_mosaic(const st_base_setup *s, st_rx_list *out, ge_ds *err)
{
    if (st_base_setup_validate(s, err)) return -1;
    static const char *const ports[4] = {"COM1", "COM2", "USB1", "USB2"};
    const char *port = ports[s->port];
    double obs_s = 1.0 / (double)s->rate_hz;
    ge_ds *d;
    if (s->has_ecef) {
        if (!(d = line(out))) return -2;
        ge_ds_cat(d, "setStaticPosCartesian, Cartesian1, ");
        ge_ds_fixed(d, s->ecef[0], 0, 4);
        ge_ds_cat(d, ", ");
        ge_ds_fixed(d, s->ecef[1], 0, 4);
        ge_ds_cat(d, ", ");
        ge_ds_fixed(d, s->ecef[2], 0, 4);
        if (!(d = line(out))) return -2;
        ge_ds_cat(d, "setPVTMode, Static, , Cartesian1");
    } else {
        if (!(d = line(out))) return -2;
        ge_ds_cat(d, "setPVTMode, Static, , auto");
    }
    uint16_t t[16];
    uint32_t ev[16];
    size_t nm = st_base_setup_messages(s, t, ev);
    t[nm] = 1033;
    ev[nm++] = 10;
    if (!(d = line(out))) return -2;
    st_ds_printf(d, "setDataInOut, %s, , RTCMv3+SBF", port);
    if (!(d = line(out))) return -2;
    st_ds_printf(d, "setRTCMv3Output, %s, ", port);
    for (size_t i = 0; i < nm; i++) st_ds_printf(d, "%sRTCM%u", i ? "+" : "", (unsigned)t[i]);
    group g[16];
    size_t ng = 0;
    for (size_t i = 0; i < nm; i++) {
        ge_ds name = {0};
        interval_group(&name, t[i]);
        double per = ev[i] == 1 ? obs_s : (double)ev[i];
        size_t k = 0;
        while (k < ng && strcmp(g[k].g, name.s ? name.s : "")) k++;
        if (k == ng) snprintf(g[ng++].g, sizeof g[0].g, "%s", name.s ? name.s : "");
        g[k].per = per;
        ge_ds_free(&name);
    }
    qsort(g, ng, sizeof *g, group_cmp);
    for (size_t i = 0; i < ng; i++) {
        if (!(d = line(out))) return -2;
        st_ds_printf(d, "setRTCMv3Interval, %s, ", g[i].g);
        fmt_period(d, g[i].per);
    }
    if (!(d = line(out))) return -2;
    st_ds_printf(d, "setSBFOutput, Stream10, %s, ReceiverStatus, sec10", port);
    if (s->persist) {
        if (!(d = line(out))) return -2;
        ge_ds_cat(d, "exeCopyConfigFile, Current, Boot");
    }
    return 0;
}

int st_rx_render(st_rx_model m, const st_base_setup *s, ge_ds *out, ge_ds *err)
{
    st_rx_list l = {0};
    int r;
    switch (m) {
    case ST_RX_UBLOX_RAW: r = st_rx_ublox_raw(s, &l, err); break;
    case ST_RX_UBLOX_X20P: r = st_rx_ublox_x20p(s, &l, err); break;
    case ST_RX_UNICORE_UM980: r = st_rx_unicore_um980(s, &l, err); break;
    default: r = st_rx_septentrio_mosaic(s, &l, err); break;
    }
    for (size_t i = 0; r == 0 && i < l.n; i++) {
        if (i) ge_ds_ch(out, '\n');
        if (st_rx_model_is_ublox(m)) {
            for (size_t k = 0; k < l.v[i].len; k++)
                st_ds_printf(out, "%s%02X", k ? " " : "", (unsigned)(uint8_t)l.v[i].s[k]);
        } else {
            ge_ds_catn(out, l.v[i].s ? l.v[i].s : "", l.v[i].len);
        }
    }
    st_rx_list_free(&l);
    return r;
}

/* ---- récepteurs simulés ------------------------------------------------------------------ */

static void rtcm_set(st_sim_state *st, uint16_t t, double v)
{
    size_t k = 0;
    while (k < st->n_rtcm && st->rtcm_t[k] < t) k++;
    if (k < st->n_rtcm && st->rtcm_t[k] == t) {
        st->rtcm_v[k] = v;
        return;
    }
    if (st->n_rtcm == 64) return;
    memmove(&st->rtcm_t[k + 1], &st->rtcm_t[k], (st->n_rtcm - k) * sizeof *st->rtcm_t);
    memmove(&st->rtcm_v[k + 1], &st->rtcm_v[k], (st->n_rtcm - k) * sizeof *st->rtcm_v);
    st->rtcm_t[k] = t;
    st->rtcm_v[k] = v;
    st->n_rtcm++;
}

static void rtcm_del(st_sim_state *st, uint16_t t)
{
    for (size_t k = 0; k < st->n_rtcm; k++)
        if (st->rtcm_t[k] == t) {
            memmove(&st->rtcm_t[k], &st->rtcm_t[k + 1], (st->n_rtcm - k - 1) * sizeof *st->rtcm_t);
            memmove(&st->rtcm_v[k], &st->rtcm_v[k + 1], (st->n_rtcm - k - 1) * sizeof *st->rtcm_v);
            st->n_rtcm--;
            return;
        }
}

/* Table rangée par clé texte (BTreeMap<String, _>). */
static void map_set(st_rx_entry *m, size_t *n, size_t cap, const char *key, double v, const char *s)
{
    size_t k = 0;
    while (k < *n && strcmp(m[k].key, key) < 0) k++;
    if (k < *n && strcmp(m[k].key, key) == 0) {
        m[k].v = v;
        snprintf(m[k].s, sizeof m[k].s, "%s", s ? s : "");
        return;
    }
    if (*n == cap) return;
    memmove(&m[k + 1], &m[k], (*n - k) * sizeof *m);
    m[k] = (st_rx_entry){.v = v};
    snprintf(m[k].key, sizeof m[k].key, "%s", key);
    snprintf(m[k].s, sizeof m[k].s, "%s", s ? s : "");
    (*n)++;
}

static void map_del(st_rx_entry *m, size_t *n, const char *key)
{
    for (size_t k = 0; k < *n; k++)
        if (strcmp(m[k].key, key) == 0) {
            memmove(&m[k], &m[k + 1], (*n - k - 1) * sizeof *m);
            (*n)--;
            return;
        }
}

int st_rx_sim_ublox(const st_rx_list *frames, st_rx_port port, st_sim_state *st, ge_ds *err)
{
    *st = (st_sim_state){0};
    if (port == ST_RXP_USB2) return fail(err, "le X20P n'a qu'un port USB");
    uint32_t off = (uint32_t)port;
    static const uint16_t types[10] = {1005, 1074, 1077, 1084, 1087, 1094, 1097, 1124, 1127, 1230};
    static const struct {
        uint32_t k;
        const char *n;
    } ubx[4] = {{UBX_RXM_RAWX_UART1, "RXM-RAWX"},
                {UBX_RXM_SFRBX_UART1, "RXM-SFRBX"},
                {UBX_NAV_PVT_UART1, "NAV-PVT"},
                {UBX_MON_RF_UART1, "MON-RF"}};
    int64_t ecef[3] = {0}, hp[3] = {0};
    for (size_t fi = 0; fi < frames->n; fi++) {
        const uint8_t *f = (const uint8_t *)frames->v[fi].s;
        size_t fl = frames->v[fi].len;
        if (fl < 8 || f[0] != 0xB5 || f[1] != 0x62) return fail(err, "trame UBX sans synchronisation");
        size_t len = (size_t)f[4] | (size_t)f[5] << 8;
        if (fl != len + 8) return fail(err, "longueur UBX incohérente");
        uint8_t a = 0, b = 0;
        for (size_t i = 2; i < 6 + len; i++) {
            a = (uint8_t)(a + f[i]);
            b = (uint8_t)(b + a);
        }
        if (a != f[6 + len] || b != f[7 + len]) return fail(err, "somme de contrôle UBX fausse");
        if (f[2] != 0x06 || f[3] != 0x8A) return fail(err, "seul UBX-CFG-VALSET est attendu");
        const uint8_t *p = f + 6;
        /* Le Rust lit p[0] et p[1] sans contrôle : une charge vide ou d'un octet le fait paniquer. */
        if (len < 2) return -2;
        if (p[0] != 0 || (p[1] & 0x01) == 0) return fail(err, "VALSET : version 0, couche RAM attendues");
        if (p[1] & 0x06) st->saved = true;
        size_t i = 4;
        while (i < len) {
            if (i + 4 > len) return -2; /* `p[i..i + 4]` hors bornes : panique en Rust */
            uint32_t k = (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24;
            size_t n = key_size(k);
            if (n == 0 || i + 4 + n > len) {
                st_ds_printf(err, "clé %#010x : taille invalide", (unsigned)k);
                if (k == 0) {
                    ge_ds_free(err);
                    ge_ds_cat(err, "clé 0x00000000 : taille invalide");
                }
                return -1;
            }
            uint64_t raw = 0;
            for (size_t j = 0; j < n; j++) raw |= (uint64_t)p[i + 4 + j] << (8 * j);
            int64_t v = (int64_t)raw;
            unsigned sh = 64 - 8 * (unsigned)n;
            int64_t sg = sh >= 64 ? v : (int64_t)((uint64_t)v << sh) >> sh;
            bool done = false;
            for (int q = 0; q < 10 && !done; q++)
                if (msgout_uart1(types[q]) + off == k) {
                    done = true;
                    if (v > 0)
                        rtcm_set(st, types[q], (double)v);
                    else
                        rtcm_del(st, types[q]);
                }
            for (int q = 0; q < 4 && !done; q++)
                if (ubx[q].k + off == k) {
                    done = true;
                    if (v > 0)
                        map_set(st->ubx, &st->n_ubx, 8, ubx[q].n, (double)v, nullptr);
                    else
                        map_del(st->ubx, &st->n_ubx, ubx[q].n);
                }
            if (!done) {
                if (k == OUTPROT[off]) {
                    st->has_ubx_out = true;
                    st->ubx_out = v != 0;
                } else if (k == NAVSPG_DYNMODEL) {
                    st->has_dynmodel = true;
                    st->dynmodel = v;
                } else if (k == CFG_RATE_MEAS) {
                    st->has_rate = true;
                    st->rate_hz = 1000.0 / (double)v;
                } else if (k == TMODE_MODE) {
                    snprintf(st->mode, sizeof st->mode, "%s", v == 1 ? "survey" : v == 2 ? "fixed" : "");
                } else {
                    for (int j = 0; j < 3; j++) {
                        if (k == TMODE_ECEF[j]) ecef[j] = (int64_t)((uint64_t)v << 32) >> 32;
                        if (k == TMODE_ECEF_HP[j]) hp[j] = (int64_t)((uint64_t)v << 56) >> 56;
                    }
                }
            }
            (void)sg;
            i += 4 + n;
        }
    }
    if (st->has_rate) {
        for (size_t k = 0; k < st->n_rtcm; k++) st->rtcm_v[k] /= st->rate_hz;
        for (size_t k = 0; k < st->n_ubx; k++) st->ubx[k].v /= st->rate_hz;
    }
    if (strcmp(st->mode, "fixed") == 0) {
        st->has_ecef = true;
        for (int j = 0; j < 3; j++) st->ecef[j] = (double)(ecef[j] * 100 + hp[j]) / 10000.0;
    }
    return 0;
}

/* `str::parse::<u16>()` / `u32` et le texte de ParseIntError. */
static const char *parse_uint(ge_sv s, uint64_t max, uint64_t *out)
{
    if (!s.n) return "cannot parse integer from empty string";
    size_t i = s.p[0] == '+' ? 1 : 0;
    if (i == s.n) return "invalid digit found in string";
    uint64_t v = 0;
    bool over = false;
    for (; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return "invalid digit found in string";
        if (!over) {
            v = v * 10 + (uint64_t)(s.p[i] - '0');
            if (v > max) return "number too large to fit in target type";
        }
    }
    if (over) return "number too large to fit in target type";
    *out = v;
    return nullptr;
}

static const char *parse_f64(ge_sv s, double *out)
{
    if (!s.n) return "cannot parse float from empty string";
    return ge_parse_f64(s, out) ? nullptr : "invalid float literal";
}

int st_rx_sim_unicore(const st_rx_list *lines, st_sim_state *st, ge_ds *err)
{
    *st = (st_sim_state){0};
    for (size_t li = 0; li < lines->n; li++) {
        ge_sv w[8];
        size_t n = 0;
        ge_ws_iter it = ge_ws(ge_sv_of(lines->v[li].s ? lines->v[li].s : "", lines->v[li].len));
        ge_sv tok;
        while (ge_ws_next(&it, &tok)) {
            if (n < 8) w[n] = tok;
            n++;
        }
        uint64_t u;
        if (n == 2 && sv_is(w[0], "UNLOG") && ge_sv_starts_with(w[1], "COM")) {
            st->n_rtcm = 0;
        } else if (n == 5 && sv_is(w[0], "MODE") && sv_is(w[1], "BASE") && sv_is(w[2], "TIME") &&
                   !parse_uint(w[3], UINT32_MAX, &u)) {
            snprintf(st->mode, sizeof st->mode, "survey");
        } else if (n == 5 && sv_is(w[0], "MODE") && sv_is(w[1], "BASE")) {
            double v[3];
            for (int j = 0; j < 3; j++) {
                const char *e = parse_f64(w[2 + j], &v[j]);
                if (e) return fail(err, e);
            }
            if (!(v[0] >= -90.0 && v[0] <= 90.0) || !(v[1] >= -180.0 && v[1] <= 180.0))
                return fail(err, "MODE BASE : latitude ou longitude hors domaine");
            snprintf(st->mode, sizeof st->mode, "fixed");
            st->has_llh = true;
            memcpy(st->llh, v, sizeof v);
        } else if (n == 3 && ge_sv_starts_with(w[0], "RTCM") && ge_sv_starts_with(w[1], "COM")) {
            const char *e = parse_uint(ge_sv_of(w[0].p + 4, w[0].n - 4), UINT16_MAX, &u);
            if (e) return fail(err, e);
            double per;
            if ((e = parse_f64(w[2], &per)) != nullptr) return fail(err, e);
            if (per <= 0.0) {
                ge_ds_catn(err, w[0].p, w[0].n);
                ge_ds_cat(err, " : période nulle");
                return -1;
            }
            rtcm_set(st, (uint16_t)u, per);
        } else if (n == 1 && sv_is(w[0], "SAVECONFIG")) {
            st->saved = true;
        } else {
            st_ds_printf(err, "commande Unicore inattendue : « %s »", lines->v[li].s ? lines->v[li].s : "");
            return -1;
        }
    }
    return 0;
}

static const char *const SBF_IV[21] = {"OnChange", "msec10", "msec20", "msec40", "msec50", "msec100", "msec200",
                                       "msec500",  "sec1",   "sec2",   "sec5",   "sec10",  "sec15",   "sec30",
                                       "sec60",    "min2",   "min5",   "min10",  "min15",  "min30",   "min60"};
static const char *const SBF_BLOCKS[10] = {"ReceiverStatus", "MeasEpoch",  "MeasExtra",  "EndOfMeas", "PVTGeodetic",
                                           "GPSRawCA",       "GALRawINAV", "GLORawCA",   "BDSRaw",    "RFStatus"};

static bool in_list(ge_sv s, const char *const *l, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (ge_sv_eq(s, l[i])) return true;
    return false;
}

static void sv_dup(char *out, size_t cap, ge_sv s) { snprintf(out, cap, "%.*s", (int)s.n, s.p); }

int st_rx_sim_septentrio(const st_rx_list *lines, st_sim_state *st, ge_ds *err)
{
    *st = (st_sim_state){0};
    char rtcm_port[64] = "", sbf_port[64] = "";
    bool has_rtcm_port = false, has_sbf_port = false, has_cart = false;
    uint16_t selected[64];
    size_t n_sel = 0;
    group iv[64];
    size_t n_iv = 0;
    double cart[3] = {0};
    for (size_t li = 0; li < lines->n; li++) {
        const char *l = lines->v[li].s ? lines->v[li].s : "";
        size_t ln = lines->v[li].len;
        ge_sv a[8];
        size_t n = 0, s0 = 0;
        for (size_t i = 0; i <= ln; i++) {
            if (i < ln && l[i] != ',') continue;
            if (n < 8) a[n] = ge_sv_trim(ge_sv_of(l + s0, i - s0));
            n++;
            s0 = i + 1;
        }
        if (n == 5 && sv_is(a[0], "setStaticPosCartesian") && sv_is(a[1], "Cartesian1")) {
            double p[3];
            for (int j = 0; j < 3; j++) {
                const char *e = parse_f64(a[2 + j], &p[j]);
                if (e) return fail(err, e);
            }
            double r = sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            if (!(r >= 6.3e6 && r < 6.4e6)) return fail(err, "setStaticPosCartesian : position hors de la surface terrestre");
            memcpy(cart, p, sizeof p);
            has_cart = true;
        } else if (n == 4 && sv_is(a[0], "setPVTMode") && sv_is(a[1], "Static") && sv_is(a[2], "") &&
                   sv_is(a[3], "Cartesian1")) {
            if (!has_cart) return fail(err, "setPVTMode Cartesian1 avant setStaticPosCartesian");
            snprintf(st->mode, sizeof st->mode, "fixed");
            st->has_ecef = true;
            memcpy(st->ecef, cart, sizeof cart);
        } else if (n == 4 && sv_is(a[0], "setPVTMode") && sv_is(a[1], "Static") && sv_is(a[2], "") &&
                   sv_is(a[3], "auto")) {
            snprintf(st->mode, sizeof st->mode, "survey");
        } else if (n == 4 && sv_is(a[0], "setDataInOut") && (ge_sv_starts_with(a[1], "COM") || ge_sv_starts_with(a[1], "USB")) &&
                   sv_is(a[2], "")) {
            bool rt = false, sb = false;
            size_t q0 = 0;
            for (size_t i = 0; i <= a[3].n; i++) {
                if (i < a[3].n && a[3].p[i] != '+') continue;
                ge_sv x = ge_sv_of(a[3].p + q0, i - q0);
                if (!sv_is(x, "RTCMv3") && !sv_is(x, "SBF") && !sv_is(x, "NMEA")) {
                    ge_ds_cat(err, "setDataInOut : protocole de sortie inconnu « ");
                    ge_ds_catn(err, x.p, x.n);
                    ge_ds_cat(err, " »");
                    return -1;
                }
                rt |= sv_is(x, "RTCMv3");
                sb |= sv_is(x, "SBF");
                q0 = i + 1;
            }
            if (rt) {
                sv_dup(rtcm_port, sizeof rtcm_port, a[1]);
                has_rtcm_port = true;
            }
            if (sb) {
                sv_dup(sbf_port, sizeof sbf_port, a[1]);
                has_sbf_port = true;
            }
        } else if (n == 5 && sv_is(a[0], "setSBFOutput")) {
            uint64_t num = 0;
            bool ok = ge_sv_starts_with(a[1], "Stream") &&
                      !parse_uint(ge_sv_of(a[1].p + 6, a[1].n - 6), UINT8_MAX, &num) && num >= 1 && num <= 10;
            if (!ok) {
                ge_ds_cat(err, "setSBFOutput : flux « ");
                ge_ds_catn(err, a[1].p, a[1].n);
                ge_ds_cat(err, " » inconnu (Stream1 à Stream10)");
                return -1;
            }
            char p[64];
            sv_dup(p, sizeof p, a[2]);
            if (!has_sbf_port || strcmp(sbf_port, p) || a[2].n >= sizeof p) {
                st_ds_printf(err, "setSBFOutput sur %s, port non configuré en sortie SBF", p);
                return -1;
            }
            if (!in_list(a[4], SBF_IV, 21)) {
                ge_ds_cat(err, "setSBFOutput : intervalle « ");
                ge_ds_catn(err, a[4].p, a[4].n);
                ge_ds_cat(err, " » inconnu");
                return -1;
            }
            size_t q0 = 0;
            for (size_t i = 0; i <= a[3].n; i++) {
                if (i < a[3].n && a[3].p[i] != '+') continue;
                ge_sv b = ge_sv_of(a[3].p + q0, i - q0);
                if (!in_list(b, SBF_BLOCKS, 10)) {
                    ge_ds_cat(err, "setSBFOutput : bloc « ");
                    ge_ds_catn(err, b.p, b.n);
                    ge_ds_cat(err, " » inconnu");
                    return -1;
                }
                char key[24], ivs[16];
                sv_dup(key, sizeof key, b);
                sv_dup(ivs, sizeof ivs, a[4]);
                map_set(st->sbf, &st->n_sbf, 16, key, 0, ivs);
                q0 = i + 1;
            }
        } else if (n == 3 && sv_is(a[0], "setRTCMv3Output")) {
            char p[64];
            sv_dup(p, sizeof p, a[1]);
            if (!has_rtcm_port || strcmp(rtcm_port, p) || a[1].n >= sizeof p) {
                st_ds_printf(err, "setRTCMv3Output sur %s, port non configuré en sortie RTCMv3", p);
                return -1;
            }
            n_sel = 0;
            size_t q0 = 0;
            for (size_t i = 0; i <= a[2].n; i++) {
                if (i < a[2].n && a[2].p[i] != '+') continue;
                ge_sv m = ge_sv_of(a[2].p + q0, i - q0);
                uint64_t t;
                if (!ge_sv_starts_with(m, "RTCM") || parse_uint(ge_sv_of(m.p + 4, m.n - 4), UINT16_MAX, &t)) {
                    ge_ds_cat(err, "message RTCM inconnu « ");
                    ge_ds_catn(err, m.p, m.n);
                    ge_ds_cat(err, " »");
                    return -1;
                }
                if (n_sel < 64) selected[n_sel++] = (uint16_t)t;
                q0 = i + 1;
            }
        } else if (n == 3 && sv_is(a[0], "setRTCMv3Interval")) {
            ge_sv g = a[1];
            uint64_t x;
            bool ok = (ge_sv_starts_with(g, "MSM") && !parse_uint(ge_sv_of(g.p + 3, g.n - 3), UINT8_MAX, &x) && x >= 1 &&
                       x <= 7) ||
                      sv_is(g, "RTCM1005|6") ||
                      (ge_sv_starts_with(g, "RTCM") && !parse_uint(ge_sv_of(g.p + 4, g.n - 4), UINT16_MAX, &x));
            if (!ok) {
                ge_ds_cat(err, "groupe d'intervalle inconnu « ");
                ge_ds_catn(err, g.p, g.n);
                ge_ds_cat(err, " »");
                return -1;
            }
            double per;
            const char *e = parse_f64(a[2], &per);
            if (e) return fail(err, e);
            if (!(per >= 0.05 && per <= 3600.0)) {
                ge_ds_catn(err, g.p, g.n);
                ge_ds_cat(err, " : intervalle hors domaine");
                return -1;
            }
            char key[24];
            sv_dup(key, sizeof key, g);
            size_t k = 0;
            while (k < n_iv && strcmp(iv[k].g, key)) k++;
            if (k == n_iv && n_iv < 64) snprintf(iv[n_iv++].g, sizeof iv[0].g, "%s", key);
            if (k < n_iv) iv[k].per = per;
        } else if (n == 3 && sv_is(a[0], "exeCopyConfigFile") && sv_is(a[1], "Current") && sv_is(a[2], "Boot")) {
            st->saved = true;
        } else {
            st_ds_printf(err, "commande Septentrio inattendue : « %s »", l);
            return -1;
        }
    }
    for (size_t i = 0; i < n_sel; i++) {
        ge_ds g = {0};
        interval_group(&g, selected[i]);
        size_t k = 0;
        while (k < n_iv && strcmp(iv[k].g, g.s ? g.s : "")) k++;
        if (k == n_iv) {
            st_ds_printf(err, "RTCM%u sélectionné sans intervalle (%s)", (unsigned)selected[i], g.s ? g.s : "");
            ge_ds_free(&g);
            return -1;
        }
        ge_ds_free(&g);
        rtcm_set(st, selected[i], iv[k].per);
    }
    bool has_min = false;
    double min = 0;
    for (size_t k = 0; k < st->n_rtcm; k++)
        if (st->rtcm_t[k] >= 1071 && st->rtcm_t[k] <= 1137) {
            min = has_min ? fmin(min, st->rtcm_v[k]) : st->rtcm_v[k];
            has_min = true;
        }
    if (has_min) {
        st->has_rate = true;
        st->rate_hz = 1.0 / min;
    }
    return 0;
}
