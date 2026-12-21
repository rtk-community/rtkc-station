/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du moteur des chaînes (oracle-station-chaines), sans Rust
 * (sortie du Rust, étape 6 : c_port/station/gel-oracles/README.md). Refait, octet pour octet, la
 * colonne des entrées de l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de
 * tok.rs) : m_route.rs (localcaster, complete, route), m_rx.rs (receivers), m_sink.rs (hotplug,
 * sink). Les flux des récepteurs simulés passent par le simulateur du moteur C (même graine), les
 * profils des récepteurs par les fonctions de la Station C ; leur parité est celle de leurs oracles.
 *
 *   GC_GEL_GENERER=<entrées> test_station_chaines /dev/null
 *   ST_GEL_SEULS=lcaster,complete,route,receivers,hotplug,sink : seulement ces parties */
#define _POSIX_C_SOURCE 200809L
#include "st_test/sgel_json.h"

#include <math.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sbf.h"
#include "gnss_engine/ge_sim.h"
#include "gnss_engine/ge_ubx.h"
#include "station/st_receivers.h"

static sg_sortie O;

typedef struct {
    uint8_t *b;
    size_t n, cap;
} vb;
static void vb_add(vb *v, const void *p, size_t n)
{
    if (v->n + n + 1 > v->cap) {
        size_t c = v->cap ? v->cap : 256;
        while (c < v->n + n + 1) c *= 2;
        uint8_t *q = realloc(v->b, c);
        if (!q) sg_panne("mémoire");
        v->b = q;
        v->cap = c;
    }
    if (n) memcpy(v->b + v->n, p, n);
    v->n += n;
}
static void vb_rnd(vb *v, sg_rng *g, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        uint8_t c = (uint8_t)sg_next(g);
        vb_add(v, &c, 1);
    }
}
static void vb_frame(vb *v, const uint8_t *p, size_t n)
{
    uint8_t f[GC_MAX_FRAME];
    size_t fl = 0;
    if (gc_encode_frame(p, n, f, sizeof f, &fl) != GC_OK) sg_panne("encode_frame");
    vb_add(v, f, fl);
}
static const uint8_t *vb_p(const vb *v) { return v->b ? v->b : (const uint8_t *)""; }

/* ---- m_route.rs : générateurs ------------------------------------------------------------- */
typedef struct {
    vb b;
    size_t n;
} bits;
static void bits_u(bits *w, uint64_t v, size_t k)
{
    for (size_t i = k; i-- > 0;) {
        if (w->n % 8 == 0) vb_add(&w->b, "", 1);
        if ((v >> i) & 1) w->b.b[w->b.n - 1] |= (uint8_t)(0x80 >> (w->n % 8));
        w->n++;
    }
}

static void msm(sg_rng *g, uint16_t t, uint16_t station, uint32_t epoch, bool multiple, vb *out)
{
    bits w = {0};
    bits_u(&w, t, 12);
    bits_u(&w, station, 12);
    bits_u(&w, epoch & 0x3fffffffu, 30);
    bits_u(&w, multiple, 1);
    bits_u(&w, 0, 18);
    uint64_t sats = 0;
    uint64_t ns = sg_below(g, 6) + 1;
    for (uint64_t k = 0; k < ns; k++) sats |= 1ull << sg_below(g, 40);
    uint64_t sigs = 0;
    uint64_t ng = sg_below(g, 3) + 1;
    static const uint64_t SIG[] = {1, 2, 8, 14, 15, 21};
    for (uint64_t k = 0; k < ng; k++) sigs |= 1ull << SG_PICK(g, SIG);
    bits_u(&w, sats, 64);
    bits_u(&w, sigs, 32);
    size_t ncell = (size_t)__builtin_popcountll(sats) * (size_t)__builtin_popcountll(sigs);
    if (ncell <= 64) {
        uint64_t v = sg_next(g);
        bits_u(&w, v & (ncell == 64 ? UINT64_MAX : ((1ull << ncell) - 1)), ncell);
    }
    vb_add(out, vb_p(&w.b), w.b.n);
    free(w.b.b);
    vb_rnd(out, g, (size_t)sg_below(g, 40));
}

static void legacy(sg_rng *g, uint16_t station, vb *out)
{
    static const uint64_t T[] = {1004, 1002, 1012, 1010};
    bits w = {0};
    bits_u(&w, SG_PICK(g, T), 12);
    bits_u(&w, station, 12);
    bits_u(&w, sg_below(g, 1ull << 30), 30);
    bits_u(&w, sg_below(g, 2), 1);
    vb_add(out, vb_p(&w.b), w.b.n);
    free(w.b.b);
    vb_rnd(out, g, (size_t)sg_below(g, 20) + 2);
}

static void eph_msg(sg_rng *g, vb *out)
{
    static const uint64_t T[] = {1019, 1020, 1042, 1044, 1045, 1046, 1041};
    static const uint64_t V[] = {0, 1, 3, 7};
    static const uint8_t B[] = {0, 1, 0x55, 0xff};
    bits w = {0};
    bits_u(&w, SG_PICK(g, T), 12);
    for (int k = 0; k < 8; k++) bits_u(&w, SG_PICK(g, V), 8);
    vb_add(out, vb_p(&w.b), w.b.n);
    free(w.b.b);
    size_t k = (size_t)sg_below(g, 50) + 20;
    for (size_t q = 0; q < k; q++) {
        uint8_t c = SG_PICK(g, B);
        vb_add(out, &c, 1);
    }
}

typedef struct {
    uint16_t station;
    uint32_t epoch_ms;
    uint16_t types[8];
    size_t nt, k;
} rx_t;

static void frame_of(sg_rng *g, rx_t *rx, vb *out)
{
    vb p = {0};
    uint64_t c = sg_below(g, 20);
    if (c <= 13) {
        uint16_t t = rx->types[rx->k % rx->nt];
        rx->k++;
        bool last = rx->k % rx->nt == 0;
        uint32_t epoch;
        if (t >= 1081 && t <= 1087) {
            int64_t x = ((int64_t)rx->epoch_ms + 3 * 3600000 - 18000) % 86400000;
            if (x < 0) x += 86400000;
            uint32_t tod = (uint32_t)x;
            epoch = ((uint32_t)sg_below(g, 7)) << 27 | tod;
        } else if (t >= 1121 && t <= 1127) {
            epoch = rx->epoch_ms - 14000u;
        } else {
            epoch = rx->epoch_ms;
        }
        bool mm;
        if (sg_chance(g, 1, 30))
            mm = sg_chance(g, 1, 2);
        else
            mm = !last;
        msm(g, t, rx->station, epoch, mm, &p);
        if (last) {
            static const uint32_t A[] = {1000, 1000, 1000, 2000, 0, 500};
            rx->epoch_ms += SG_PICK(g, A);
        }
    } else if (c == 14) {
        static const double X[] = {4201000.5, 0.0};
        gc_station_position sp = {.msg_type = 1005, .station_id = rx->station, .gps = true};
        sp.x = SG_PICK(g, X);
        sp.y = 177000.25;
        sp.z = 4779000.75;
        uint8_t b[GC_1005_MAX_LEN];
        size_t n = 0;
        if (gc_encode_1005(&sp, b, sizeof b, &n) != GC_OK) sg_panne("encode_1005");
        vb_add(&p, b, n);
    } else if (c == 15) {
        gc_receiver_info ri = {.station_id = rx->station};
        gc_rtcm_str_set(&ri.antenna, "TRM59800.00     NONE", 20);
        gc_rtcm_str_set(&ri.receiver, "SEPT POLARX5", 12);
        uint8_t b[GC_1033_MAX_LEN];
        size_t n = 0;
        if (gc_encode_1033(&ri, b, sizeof b, &n) != GC_OK) sg_panne("encode_1033");
        vb_add(&p, b, n);
    } else if (c == 16 || c == 17) {
        eph_msg(g, &p);
    } else if (c == 18) {
        legacy(g, rx->station, &p);
    } else {
        vb_rnd(&p, g, (size_t)sg_below(g, 4));
    }
    vb_frame(out, vb_p(&p), p.n);
    free(p.b);
}

static void config(sg_rng *g, sg_txt *s)
{
    static const int FO[] = {0, 1, 2, 3, 5};
    sg_catf(s, "[[pipeline]]\nid = \"base\"\nfailover_after_s = %d\n", SG_PICK(g, FO));
    if (sg_chance(g, 1, 4)) sg_cat(s, "[pipeline.filter]\ndrop_types = [1033, 1019]\n");
    static const char *const GR[] = {"g1", "g2"};
    const char *groupe = SG_PICK(g, GR);
    if (sg_chance(g, 3, 4)) {
        static const int SI[] = {0, 7, 4095, 2003};
        sg_catf(s, "[pipeline.station]\nstation_id = %d\n", SG_PICK(g, SI));
        if (sg_chance(g, 2, 3)) sg_cat(s, "ecef = [4201000.5, 177000.25, 4779000.75]\n");
        if (sg_chance(g, 1, 2)) sg_catf(s, "antenna_group = \"%s\"\n", groupe);
        if (sg_chance(g, 1, 3)) sg_cat(s, "antenna = \"LEIAR25.R4      LEIT\"\n");
        if (sg_chance(g, 1, 3)) {
            static const int IN[] = {1, 5, 10};
            sg_catf(s, "inject_every_s = %d\n", SG_PICK(g, IN));
        }
    }
    if (sg_chance(g, 1, 3)) sg_cat(s, "[pipeline.complete]\nfrom = [\"autre\"]\n");
    uint64_t n = sg_below(g, 4) + 1;
    for (uint64_t k = 0; k < n; k++) {
        if (k > 0 && sg_chance(g, 1, 4)) {
            sg_cat(s, "[[pipeline.input]]\nkind = \"chain\"\nid = \"autre\"\n");
        } else {
            sg_catf(s, "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:%llu\"\n", (unsigned long long)(9 + k));
            if (k > 0 && sg_chance(g, 1, 4)) sg_cat(s, "role = \"ephemeris\"\n");
        }
    }
    sg_cat(s, "[[pipeline]]\nid = \"autre\"\n");
    if (sg_chance(g, 2, 3)) {
        sg_cat(s, "[pipeline.station]\nstation_id = 99\necef = [4201100.5, 177100.25, 4779100.75]\nantenna = "
                  "\"TRM59800.00     NONE\"\n");
        if (sg_chance(g, 1, 2)) sg_catf(s, "antenna_group = \"%s\"\n", SG_PICK(g, GR));
    }
    sg_cat(s, "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:20\"\n");
}

static void p_route(void)
{
    sg_rng g = {0x5CA07Eull};
    sb_t i = {0};
    sg_txt toml = {0};
    for (int cas = 0; cas < 2500; cas++) {
        sg_vide(&toml);
        config(&g, &toml);
        /* Config::parse (attendu sans erreur) : une entrée par [[pipeline.input]] de la première chaîne. */
        size_t n_in = 0;
        const char *fin = strstr(sg_str(&toml), "[[pipeline]]\nid = \"autre\"");
        for (const char *q = sg_str(&toml); (q = strstr(q, "[[pipeline.input]]")) && q < fin; q++) n_in++;
        sb_x(&i, toml.s, toml.n);
        uint32_t base_epoch = (uint32_t)(sg_below(&g, 86400) * 1000);
        base_epoch += 3600000u * 24u * (uint32_t)sg_below(&g, 6);
        rx_t rxs[8] = {0};
        for (size_t k = 0; k < n_in + 1; k++) {
            static const uint16_t T0[] = {1077, 1087, 1097, 1127, 1117};
            rx_t *r = &rxs[k];
            r->nt = (size_t)sg_below(&g, 4) + 1;
            memcpy(r->types, T0, r->nt * sizeof *T0);
            if (k == n_in || sg_chance(&g, 1, 3)) {
                static const uint16_t A[] = {1087, 1127, 1097};
                static const uint16_t B[] = {1117, 1137};
                r->types[0] = SG_PICK(&g, A);
                r->types[1] = SG_PICK(&g, B);
                r->nt = 2;
            }
            static const uint16_t ST[] = {7, 99, 4095};
            r->station = SG_PICK(&g, ST);
            r->epoch_ms = base_epoch + (uint32_t)(k % 2) * 1000u;
        }
        int64_t now = 1763700000000 + (int64_t)sg_below(&g, 1ull << 30);
        uint64_t n = sg_below(&g, 150) + 10;
        sb_u(&i, n);
        for (uint64_t e = 0; e < n; e++) {
            static const int64_t D[] = {0, 0, 1, 50, 120, 299, 300, 301, 500, 1000, 1000, 2500, 3001, 6000, 20000};
            now += SG_PICK(&g, D);
            uint64_t c = sg_below(&g, 14);
            if (c <= 8) {
                size_t idx = (size_t)sg_below(&g, n_in);
                if (sg_chance(&g, 2, 3)) idx = 0;
                static const uint64_t CO[] = {1, 1, 1, 2};
                uint64_t conn = SG_PICK(&g, CO);
                vb raw = {0};
                frame_of(&g, &rxs[idx], &raw);
                sb_tok(&i, "i");
                sb_i(&i, now);
                sb_u(&i, idx);
                sb_u(&i, conn);
                sb_x(&i, vb_p(&raw), raw.n);
                free(raw.b);
            } else if (c <= 10) {
                vb raw = {0};
                frame_of(&g, &rxs[n_in], &raw);
                sb_tok(&i, "o");
                sb_i(&i, now);
                sb_x(&i, vb_p(&raw), raw.n);
                free(raw.b);
            } else if (c == 11) {
                sb_tok(&i, "d");
                sb_i(&i, now);
            } else {
                sb_tok(&i, "t");
                sb_i(&i, now);
            }
        }
        sg_cas(&O, "sc_route", &i);
    }
    sg_free(&toml);
    sg_sb_free(&i);
}

static void p_complete(void)
{
    sg_rng g = {0xC031E7Eull};
    sb_t i = {0};
    for (int cas = 0; cas < 3000; cas++) {
        uint32_t base_epoch = (uint32_t)(sg_below(&g, 86400) * 1000);
        rx_t own = {.station = 7, .epoch_ms = base_epoch, .types = {1077, 1097}, .nt = 2};
        if (sg_chance(&g, 1, 2)) own.types[own.nt++] = 1087;
        static const uint16_t A[] = {1087, 1127};
        rx_t other = {.station = 99, .epoch_ms = base_epoch, .nt = 2};
        other.types[0] = SG_PICK(&g, A);
        other.types[1] = 1117;
        int64_t now = 1763700000000 + (int64_t)sg_below(&g, 1ull << 30);
        uint64_t n = sg_below(&g, 80) + 5;
        sb_u(&i, n);
        for (uint64_t e = 0; e < n; e++) {
            static const int64_t D[] = {0, 1, 100, 299, 300, 301, 1000, 2001, 5001, 300001};
            now += SG_PICK(&g, D);
            uint64_t c = sg_below(&g, 7);
            if (c <= 5) {
                vb raw = {0};
                frame_of(&g, c <= 2 ? &own : &other, &raw);
                sb_tok(&i, c <= 2 ? "m" : "a");
                sb_i(&i, now);
                sb_x(&i, vb_p(&raw), raw.n);
                free(raw.b);
            } else {
                sb_tok(&i, "d");
                sb_i(&i, now);
            }
        }
        sg_cas(&O, "sc_complete", &i);
    }
    sg_sb_free(&i);
}

static void p_lcaster(void)
{
    sg_rng g = {0x10CA1ull};
    static const char *const MORCEAUX[] = {
        "GET", "GET ", "POST", "get", "/", "/MP", "/MP2", " ", "\t", "\xc2\xa0", "\xe2\x80\x83", "\r\n", "\n",
        "Ntrip-Version", "ntrip-version", ": ", ":", "Ntrip/2.0", "NTRIP/2.0", "Ntrip/1.0", "Authorization",
        "authorization", "Basic ", "basic ", "BASIC ", "dTpw", "dTpwdw==", "dXNlcjpwYXNz", "dXNlcjpwYXNz=", "!!",
        "HTTP/1.1", "User-Agent: NTRIP x", "\xc3\xa9", "\xef\xbf\xbd", ";",
    };
    static const char *const DEBUTS[] = {"GET /MP HTTP/1.1\r\n", "GET / HTTP/1.0\r\n", "GET\r\n",
                                         "GET  /MP2  HTTP/1.1\r\n", "POST /MP HTTP/1.1\r\n"};
    sb_t i = {0};
    sg_txt head = {0};
    for (int cas = 0; cas < 6000; cas++) {
        sg_vide(&head);
        if (sg_chance(&g, 4, 5)) sg_cat(&head, SG_PICK(&g, DEBUTS));
        uint64_t n = sg_below(&g, 10);
        for (uint64_t k = 0; k < n; k++) sg_cat(&head, SG_PICK(&g, MORCEAUX));
        if (sg_chance(&g, 1, 2)) sg_cat(&head, "\r\n\r\n");
        sb_x(&i, head.s, head.n);
        bool has_auth = !sg_chance(&g, 1, 5);
        const char *u = nullptr, *p = nullptr;
        if (has_auth) {
            static const char *const U[] = {"u", "user", "", "\xc3\xa9"};
            static const char *const P[] = {"p", "pass", "", "w"};
            u = SG_PICK(&g, U);
            p = SG_PICK(&g, P);
        }
        sg_txt h = {0};
        bool has_hdr = !sg_chance(&g, 1, 6);
        if (has_hdr) {
            static const char *const H1[] = {"Basic ", "basic ", "BASIC ", "Bearer ", "Basic  ", ""};
            static const char *const H2[] = {"dTpw", "dXNlcjpwYXNz", "OnA=", "w6k6dw==", "dTpw ",
                                             " dTpw", "dTp", "dTpw=", "Og==", "!!"};
            sg_cat(&h, SG_PICK(&g, H1));
            sg_cat(&h, SG_PICK(&g, H2));
        }
        if (has_auth) {
            sb_xs(&i, u);
            sb_xs(&i, p);
        } else {
            sb_none(&i);
        }
        if (has_hdr)
            sb_x(&i, sg_str(&h), h.n);
        else
            sb_none(&i);
        sg_free(&h);
        static const char *const NM[] = {"base", "a;b", "x\r\ny", "\xc3\xa9"};
        static const char *const MP[] = {"MP", "M;P", "M\nP"};
        const char *name = SG_PICK(&g, NM);
        const char *mp = SG_PICK(&g, MP);
        bool has_ap = !sg_chance(&g, 1, 4);
        double la = 0, lo = 0;
        if (has_ap) {
            la = round((sg_f64_in(&g, 180.0) - 90.0) * 10.0) / 10.0;
            lo = round((sg_f64_in(&g, 360.0) - 180.0) * 10.0) / 10.0;
        }
        sb_xs(&i, name);
        sb_xs(&i, mp);
        if (has_ap) {
            sb_f(&i, la);
            sb_f(&i, lo);
        } else {
            sb_none(&i);
        }
        sb_b(&i, sg_chance(&g, 1, 2));
        sg_cas(&O, "sc_lcaster", &i);
    }
    sg_free(&head);
    sg_sb_free(&i);
}

/* ---- m_rx.rs (receivers) ------------------------------------------------------------------ */
static const char *port_name(st_rx_port p)
{
    switch (p) {
    case ST_RXP_UART1:
        return "uart1";
    case ST_RXP_UART2:
        return "uart2";
    case ST_RXP_USB:
        return "usb";
    default:
        return "usb2";
    }
}

typedef struct {
    char **v;
    size_t n;
} mots_t;
static void mots_push(mots_t *m, const char *s, size_t n)
{
    char **q = realloc(m->v, (m->n + 1) * sizeof *q);
    if (!q) sg_panne("mémoire");
    m->v = q;
    char *c = malloc(n + 1);
    if (!c) sg_panne("mémoire");
    memcpy(c, s, n);
    c[n] = 0;
    m->v[m->n++] = c;
}

static void alterer(sg_rng *g, const char *l, size_t ln, sg_txt *out)
{
    static const char *const MOTS[] = {"COM1", "COM9", "USB1", "USB2", "RTCM", "RTCM99999", "MSM8", "MSM0", "x", "0",
                                       "-1", "1e9", "nan", "inf", "Stream11", "Stream0", "sec7", "Bogus", "RTCMv2",
                                       "NMEA", "", " ", "+", ",", "TIME", "BASE", "91.0", "\xc3\xa9"};
    bool virg = memchr(l, ',', ln) != nullptr;
    char sep = virg ? ',' : ' ';
    mots_t v = {0};
    size_t a = 0;
    for (size_t k = 0; k <= ln; k++)
        if (k == ln || l[k] == sep) {
            mots_push(&v, l + a, k - a);
            a = k + 1;
        }
    uint64_t c = sg_below(g, 4);
    if (c == 0 && v.n > 0) {
        size_t k = (size_t)sg_below(g, v.n);
        const char *m = SG_PICK(g, MOTS);
        size_t ml = strlen(m);
        char *q = realloc(v.v[k], ml + 1);
        if (!q) sg_panne("mémoire");
        memcpy(q, m, ml + 1);
        v.v[k] = q;
    } else if (c == 1 && v.n > 1) {
        free(v.v[--v.n]);
    } else if (c == 2) {
        const char *m = SG_PICK(g, MOTS);
        mots_push(&v, m, strlen(m));
    } else {
        size_t k = (size_t)sg_below(g, v.n > 1 ? v.n : 1);
        if (k < v.n) {
            const char *m = SG_PICK(g, MOTS);
            size_t a2 = strlen(v.v[k]), b2 = strlen(m);
            char *q = realloc(v.v[k], a2 + b2 + 1);
            if (!q) sg_panne("mémoire");
            memcpy(q + a2, m, b2 + 1);
            v.v[k] = q;
        }
    }
    for (size_t k = 0; k < v.n; k++) {
        if (k) sg_cat_n(out, &sep, 1);
        sg_cat(out, v.v[k]);
        free(v.v[k]);
    }
    free(v.v);
}

static void p_receivers(void)
{
    sg_rng g = {0x2ECE17Eull};
    static const char *const MODELES[] = {"ublox_x20p", "x20p", "ublox_brut", "f9p_brut", "um980", "unicore_um982",
                                          "mosaic", "mosaic_g5", "septentrio_mosaic_x5", "UM980", "", "trimble"};
    static const char *const PORTS[] = {"uart1", "COM1", " Uart2 ", "usb", "usb1", "USB2", "com3", ""};
    static const uint32_t SYS[7][4] = {{'G', 'R', 'E', 'C'}, {'G'}, {'R', 'G'}, {'E', 'C', 'G'}, {0}, {'G', 'X'}, {'C', 'C'}};
    static const size_t NSYS[7] = {4, 1, 2, 3, 0, 2, 2};
    sb_t i = {0};
    for (size_t k = 0; k < 6000; k++) {
        const char *m = SG_PICK(&g, MODELES);
        const char *p = SG_PICK(&g, PORTS);
        sb_xs(&i, m);
        sb_xs(&i, p);
        ge_ds e = {0};
        st_rx_port port;
        if (st_rx_port_parse(p, &port, &e) != 0) port = ST_RXP_USB;
        ge_ds_free(&e);
        static const uint32_t RATE[] = {1, 1, 2, 5, 10, 20, 0, 21, 3};
        static const uint8_t MSM[] = {7, 7, 4, 5};
        uint32_t systems[4];
        st_base_setup s = {.port = port};
        s.rate_hz = SG_PICK(&g, RATE);
        s.msm = SG_PICK(&g, MSM);
        size_t si = (size_t)sg_below(&g, 7);
        memcpy(systems, SYS[si], sizeof systems);
        s.systems = systems;
        s.n_systems = NSYS[si];
        switch (sg_below(&g, 5)) {
        case 0:
            s.has_ecef = false;
            break;
        case 1:
            s.has_ecef = true;
            s.ecef[0] = 1.0;
            s.ecef[1] = 2.0;
            s.ecef[2] = 3.0;
            break;
        case 2: {
            s.has_ecef = true;
            double a = sg_f64_in(&g, 1.0);
            double b = sg_f64_in(&g, 1.0);
            s.ecef[0] = 4201000.5 + a;
            s.ecef[1] = 177000.25;
            s.ecef[2] = 4779000.75 - b;
            break;
        }
        case 3:
            s.has_ecef = true;
            s.ecef[0] = -2700000.123456;
            s.ecef[1] = -4290000.9876;
            s.ecef[2] = 3850000.5;
            break;
        default:
            s.has_ecef = true;
            s.ecef[0] = 6378137.0;
            s.ecef[1] = 0.0;
            s.ecef[2] = 0.0;
        }
        static const uint32_t SU[] = {300, 0, 60, 4000000000u};
        static const uint32_t PE[] = {10, 1, 5, 300, 0x80000000u};
        static const uint32_t EE[] = {10, 1, 60, 120};
        s.survey_s = SG_PICK(&g, SU);
        s.position_every_s = SG_PICK(&g, PE);
        s.ephemeris_every_s = SG_PICK(&g, EE);
        s.persist = sg_chance(&g, 1, 3);
        sb_tok(&i, port_name(port));
        sb_u(&i, s.rate_hz);
        sb_u(&i, s.msm);
        sb_u(&i, s.n_systems);
        for (size_t c = 0; c < s.n_systems; c++) sb_u(&i, systems[c]);
        if (s.has_ecef) {
            sb_f(&i, s.ecef[0]);
            sb_f(&i, s.ecef[1]);
            sb_f(&i, s.ecef[2]);
        } else {
            sb_none(&i);
        }
        sb_u(&i, s.survey_s);
        sb_u(&i, s.position_every_s);
        sb_u(&i, s.ephemeris_every_s);
        sb_b(&i, s.persist);
        bool alt = k % 2 == 1;
        sb_b(&i, alt);
        st_rx_list fr = {0};
        if (st_rx_ublox_x20p(&s, &fr, &e) == 0) {
            if (alt && fr.n > 0) {
                size_t j = (size_t)sg_below(&g, fr.n);
                ge_ds *f = &fr.v[j];
                switch (sg_below(&g, 3)) {
                case 0:
                    f->len = (size_t)sg_below(&g, f->len);
                    break;
                case 1: {
                    size_t n = (size_t)sg_below(&g, f->len);
                    f->s[n] ^= 0x10;
                    break;
                }
                default: {
                    size_t pl = f->len - 8;
                    size_t cut = (size_t)sg_below(&g, pl);
                    vb nf = {0};
                    uint8_t h[6] = {0xB5, 0x62, 0x06, 0x8A, (uint8_t)cut, (uint8_t)(cut >> 8)};
                    vb_add(&nf, h, 6);
                    vb_add(&nf, f->s + 6, cut);
                    uint8_t a = 0, b = 0;
                    for (size_t q = 2; q < nf.n; q++) {
                        a = (uint8_t)(a + nf.b[q]);
                        b = (uint8_t)(b + a);
                    }
                    vb_add(&nf, &a, 1);
                    vb_add(&nf, &b, 1);
                    ge_ds_free(f);
                    ge_ds_catn(f, (const char *)nf.b, nf.n);
                    free(nf.b);
                }
                }
                sb_x(&i, f->s ? f->s : "", f->len);
                sb_u(&i, j);
            }
        }
        st_rx_list_free(&fr);
        ge_ds_free(&e);
        static const uint32_t BAUD[] = {38400, 115200, 921600, 9600, 0};
        sb_u(&i, SG_PICK(&g, BAUD));
        for (int w = 0; w < 2; w++) {
            st_rx_list l = {0};
            int r = w == 0 ? st_rx_unicore_um980(&s, &l, &e) : st_rx_septentrio_mosaic(&s, &l, &e);
            if (r == 0 && alt && l.n > 0) {
                size_t j = (size_t)sg_below(&g, l.n);
                sg_txt t = {0};
                alterer(&g, l.v[j].s ? l.v[j].s : "", l.v[j].len, &t);
                sb_x(&i, sg_str(&t), t.n);
                sb_u(&i, j);
                sg_free(&t);
            }
            st_rx_list_free(&l);
            ge_ds_free(&e);
        }
        sg_cas(&O, "sc_receivers", &i);
    }
    sg_sb_free(&i);
}

/* ---- m_sink.rs ---------------------------------------------------------------------------- */
static void eph_frame(const ge_ephemeris *eph, vb *out)
{
    uint8_t p[GC_MAX_PAYLOAD];
    size_t pl = 0;
    int r = eph->glonass ? ge_eph_to_rtcm_glonass(&eph->g, p, sizeof p, &pl) : ge_eph_to_rtcm(&eph->k, p, sizeof p, &pl);
    if (r == GC_OK)
        vb_frame(out, p, pl);
    else if (r != GC_NONE)
        sg_panne("to_rtcm");
}
static void add_list(vb *out, ge_bytes *l, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        vb_add(out, l[k].b, l[k].n);
        ge_bytes_free(&l[k]);
    }
    free(l);
}
static void add_rawx(vb *out, const ge_epoch_obs *ep)
{
    uint8_t *b = nullptr;
    size_t n = 0;
    if (ge_ubx_encode_rawx(ep, &b, &n) != GC_OK) sg_panne("encode_rawx");
    vb_add(out, b, n);
    free(b);
}
static void add_meas(vb *out, const ge_epoch_obs *ep)
{
    ge_bytes b = {0};
    if (ge_sbf_encode_meas_epoch(ep, &b) != GC_OK) sg_panne("encode_meas_epoch");
    vb_add(out, b.b, b.n);
    ge_bytes_free(&b);
}

static void flux(sg_rng *g, vb *out)
{
    int64_t wk = 2390 + (int64_t)sg_below(g, 3);
    double tow = floor((double)sg_below(g, 600000));
    ge_epoch start = ge_epoch_from_gps(wk, tow);
    ge_sim_config cfg;
    ge_sim_config_default(&cfg);
    cfg.seed = sg_next(g);
    cfg.start = start;
    ge_sim_world w;
    if (ge_sim_world_new(&w, &cfg) != GC_OK) sg_panne("SimWorld::new");
    uint64_t mode = sg_below(g, 5);
    uint64_t n = sg_below(g, 6) + 1;
    for (uint64_t e = 0; e < n; e++) {
        ge_epoch t = ge_epoch_add_secs(start, (double)e);
        ge_epoch_obs ep;
        if (ge_sim_next_epoch(&w, t, &ep, nullptr) != GC_OK) sg_panne("next_epoch");
        if (e == 0 || sg_chance(g, 1, 4)) {
            size_t total = 0;
            (void)ge_nav_store_sats(&w.nav, nullptr, 0, &total);
            gc_sat *sats = calloc(total ? total : 1, sizeof *sats);
            if (!sats) sg_panne("mémoire");
            (void)ge_nav_store_sats(&w.nav, sats, total, &total);
            for (size_t s = 0; s < total && s < 6; s++) {
                const ge_ephemeris *eph = ge_nav_store_all(&w.nav, sats[s], 0);
                if (!eph) continue;
                if (mode == 0 || mode == 3) {
                    ge_bytes *l = nullptr;
                    size_t nl = 0;
                    if (ge_ubx_encode_sfrbx(eph, t, &l, &nl) != GC_OK) sg_panne("encode_sfrbx");
                    add_list(out, l, nl);
                } else if (mode == 1) {
                    ge_bytes *l = nullptr;
                    size_t nl = 0;
                    if (ge_sbf_encode_raw_nav(eph, t, &l, &nl) != GC_OK) sg_panne("encode_raw_nav");
                    add_list(out, l, nl);
                } else {
                    eph_frame(eph, out);
                }
            }
            free(sats);
        }
        if (mode == 0) {
            add_rawx(out, &ep);
        } else if (mode == 1) {
            add_meas(out, &ep);
        } else if (mode == 2 || mode == 3) {
            if (mode == 3) add_rawx(out, &ep);
            ge_payloads pls = {0};
            if (ge_encode_msm7(&ep, 3, &pls) != GC_OK) sg_panne("encode_msm7");
            for (size_t q = 0; q < pls.n && (mode == 2 || q < 1); q++) vb_frame(out, pls.items[q].data, pls.items[q].len);
            ge_payloads_free(&pls);
        } else {
            add_meas(out, &ep);
            add_rawx(out, &ep);
        }
        ge_epoch_obs_free(&ep);
        if (sg_chance(g, 1, 5)) vb_rnd(out, g, (size_t)sg_below(g, 30));
    }
    ge_sim_world_free(&w);
    if (sg_chance(g, 1, 6) && out->n > 0) {
        size_t k = (size_t)sg_below(g, out->n);
        out->b[k] ^= 0x40;
    }
}

static void p_sink(void)
{
    sg_rng g = {0x514EC0ull};
    sb_t i = {0};
    for (int cas = 0; cas < 500; cas++) {
        vb data = {0};
        flux(&g, &data);
        int64_t now = 1763700000000 + (int64_t)sg_below(&g, 1ull << 30);
        size_t pos = 0, np = 0;
        sb_t parts = {0};
        while (pos < data.n) {
            static const size_t K[] = {1, 7, 64, 256, 1000, 8192};
            size_t k = SG_PICK(&g, K);
            if (k > data.n - pos) k = data.n - pos;
            static const int64_t D[] = {0, 1, 200, 1000, 5001, 60000, 120001};
            now += SG_PICK(&g, D);
            sb_i(&parts, now);
            sb_x(&parts, data.b + pos, k);
            pos += k;
            np++;
        }
        sb_u(&i, np);
        if (parts.n) sb_tok(&i, parts.s);
        free(data.b);
        sg_sb_free(&parts);
        sg_cas(&O, "sc_sink", &i);
    }
    sg_sb_free(&i);
}

static void p_hotplug(void)
{
    sg_rng g = {0x4079106ull};
    static const char *const LABELS[] = {
        "usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00",
        "usb-Septentrio_Septentrio_USB_Device_3011-if02",
        "usb-FTDI_FT230X_Basic_UART_FX000001-if00-port0",
        "usb-Silicon_Labs_CP2102_USB_to_UART_0001-if00-port0",
        "usb-1a86_USB_Serial-if00-port0",
        "usb-Prolific_Technology_Inc._USB-Serial_Controller-if00-port0",
        "usb-UNICORE_UM980_SN-9-if00",
        "usb-Trimble_R10-if01",
        "usb-Inconnu_X-if-if03",
        "usb-__-if00",
        "PL2303",
        "um982",
        "usb-ab_CD-ef!gh-if00",
        "",
    };
    vb cache[40] = {0};
    for (int k = 0; k < 40; k++) flux(&g, &cache[k]);
    sb_t i = {0};
    for (size_t k = 0; k < 4000; k++) {
        const char *label = SG_PICK(&g, LABELS);
        const char *target = nullptr;
        if (sg_chance(&g, 1, 2)) {
            static const char *const T[] = {"/dev/ttyACM0", "/dev/ttyUSB1", "/dev/pts/3"};
            target = SG_PICK(&g, T);
        }
        const char *ex[4];
        uint64_t ne = sg_below(&g, 4);
        for (uint64_t q = 0; q < ne; q++) {
            static const char *const E[] = {"ublox", "ublox2", "septentrio", "rx-fx000001", "recepteur", "rx-0001", "base"};
            ex[q] = SG_PICK(&g, E);
        }
        vb buf = {0};
        if (k % 3 == 0) vb_add(&buf, vb_p(&cache[k % 40]), cache[k % 40].n);
        if (sg_chance(&g, 1, 3)) {
            static const struct {
                const char *s;
                size_t n;
            } B[] = {{"$GPGGA,1,2*47\r\n", 15}, {"$GNRMC*00\n", 10}, {"  $X*\r", 6}, {"$GGA*", 5}, {"\xc3\xa9$GPGSV,1*2\n", 13}};
            uint64_t nb = sg_below(&g, 5);
            for (uint64_t q = 0; q < nb; q++) {
                size_t j = (size_t)sg_below(&g, SG_N(B));
                vb_add(&buf, B[j].s, B[j].n);
            }
        }
        if (sg_chance(&g, 1, 4)) vb_rnd(&buf, &g, (size_t)sg_below(&g, 300));
        sb_xs(&i, label);
        if (target)
            sb_xs(&i, target);
        else
            sb_none(&i);
        sb_u(&i, ne);
        for (uint64_t q = 0; q < ne; q++) sb_xs(&i, ex[q]);
        sb_x(&i, vb_p(&buf), buf.n);
        free(buf.b);
        sg_cas(&O, "sc_hotplug", &i);
    }
    for (int k = 0; k < 40; k++) free(cache[k].b);
    sg_sb_free(&i);
}

int gel_generer(FILE *f)
{
    O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    if (sg_veut(seuls, "lcaster")) p_lcaster();
    if (sg_veut(seuls, "complete")) p_complete();
    if (sg_veut(seuls, "route")) p_route();
    if (sg_veut(seuls, "receivers")) p_receivers();
    if (sg_veut(seuls, "hotplug")) p_hotplug();
    if (sg_veut(seuls, "sink")) p_sink();
    fprintf(stderr, "générateur du moteur des chaînes : %llu cas écrits\n", O.n);
    return O.erreur ? 1 : 0;
}
