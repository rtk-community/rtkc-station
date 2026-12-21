/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_rinex.rs. Les flux
 * RTCM viennent du monde simulé du moteur C (SimWorld, éphémérides Kepler, MSM7), comme dans
 * g_station3.c. Les tirages ne dépendent d'aucun fichier : rien n'est écrit sur le disque ; le
 * marqueur, le jour et le début de période viennent des fonctions C de la Station
 * (st_marker_from, st_rinex_day_of, st_rinex_period_start), dont la parité vient de l'oracle. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sim.h"
#include "station/st_config.h"
#include "station/st_rinex.h"

#include <math.h>

typedef struct {
    double version;
    bool daily;
    double interval_s;
    bool gzip, hatanaka, push;
    ge_ds marker;
    bool station;
    const char *receiver, *antenna, *serial; /* nullptr : None */
    bool has_height;
    double height;
    bool ecef;
} r_cfg;

static void r_marker(r_cfg *c, const char *id, size_t n)
{
    ge_ds_free(&c->marker);
    c->marker = (ge_ds){0};
    st_marker_from(&c->marker, id, n);
    if (c->marker.oom) sg_panne("mémoire");
}

static void r_settings(sg_rng *g, r_cfg *c)
{
    *c = (r_cfg){0};
    if (sg_chance(g, 2, 3)) {
        c->station = true;
        if (sg_chance(g, 1, 2)) {
            static const char *const R[] = {"SEPT MOSAIC-X5", "UNICORE UM980", ""};
            c->receiver = SG_PICK(g, R);
        }
        if (sg_chance(g, 1, 2)) {
            static const char *const A[] = {"TRM59800.00     NONE", "ADVNULLANTENNA", "HXCCGX601A      NONE"};
            c->antenna = SG_PICK(g, A);
        }
        if (sg_chance(g, 1, 3)) c->serial = "12345";
        if (sg_chance(g, 1, 2)) {
            static const double H[] = {0.0, 0.1234, 1.5};
            c->has_height = true;
            c->height = SG_PICK(g, H);
        }
        if (sg_chance(g, 1, 2)) c->ecef = true;
    }
    static const double V[] = {3.04, 3.05, 4.02, 3.0, 2.11};
    c->version = SG_PICK(g, V);
    c->daily = !sg_chance(g, 3, 4);
    static const double I[] = {1.0, 1.0, 5.0, 30.0, 0.0, 0.5, 2.5};
    c->interval_s = SG_PICK(g, I);
    c->gzip = sg_chance(g, 1, 3);
    c->hatanaka = sg_chance(g, 1, 3);
    c->push = sg_chance(g, 1, 3);
    static const char *const M[] = {"base", "maba", "x", "Ab-9_z", "été"};
    const char *m = SG_PICK(g, M);
    r_marker(c, m, strlen(m));
}

static st_rinex_period r_period(const r_cfg *c) { return c->daily ? ST_RINEX_DAILY : ST_RINEX_HOURLY; }

static void r_put(sb_t *i, const r_cfg *c)
{
    sb_f(i, c->version);
    sb_u(i, c->daily ? 1 : 0);
    sb_f(i, c->interval_s);
    sb_b(i, c->gzip);
    sb_b(i, c->hatanaka);
    if (c->push) {
        sb_xs(i, "depot:rinex");
    } else {
        sb_none(i);
    }
    sb_x(i, c->marker.s, c->marker.len);
    if (!c->station) {
        sb_none(i);
        return;
    }
    sb_tok(i, "st");
    const char *v[3] = {c->receiver, c->antenna, c->serial};
    for (int k = 0; k < 3; k++) {
        if (v[k]) {
            sb_xs(i, v[k]);
        } else {
            sb_none(i);
        }
    }
    sb_of(i, c->has_height, c->height);
    if (c->ecef) {
        sb_f(i, 4'201'000.123);
        sb_f(i, 177'000.456);
        sb_f(i, 4'779'000.789);
    } else {
        sb_none(i);
    }
}

/* ---- Trames ------------------------------------------------------------------------------- */
typedef struct {
    uint8_t *f;
    size_t n;
} r_trame;

typedef struct {
    r_trame *v;
    size_t n, cap;
} r_trames;

static void r_push(r_trames *t, const uint8_t *f, size_t n)
{
    if (t->n == t->cap) {
        size_t c = t->cap ? t->cap * 2 : 256;
        r_trame *v = realloc(t->v, c * sizeof *v);
        if (!v) sg_panne("mémoire");
        t->v = v;
        t->cap = c;
    }
    uint8_t *x = malloc(n ? n : 1);
    if (!x) sg_panne("mémoire");
    if (n) memcpy(x, f, n);
    t->v[t->n++] = (r_trame){x, n};
}

static void r_trames_free(r_trames *t)
{
    for (size_t k = 0; k < t->n; k++) free(t->v[k].f);
    free(t->v);
    *t = (r_trames){0};
}

static size_t r_frame(const uint8_t *p, size_t n, uint8_t *out, size_t cap)
{
    size_t l = 0;
    if (gc_encode_frame(p, n, out, cap, &l) != GC_OK) sg_panne("encode_frame");
    return l;
}

/* `flux(g, seed, start, n, pas, mix)`. */
static void r_flux(sg_rng *g, uint64_t seed, ge_epoch start, size_t n, double pas, bool mix, r_trames *out)
{
    ge_sim_config cfg;
    ge_sim_config_default(&cfg);
    cfg.seed = seed;
    cfg.start = start;
    ge_sim_world w;
    if (ge_sim_world_new(&w, &cfg) != GC_OK) sg_panne("SimWorld::new");
    uint16_t id = 7;
    for (size_t e = 0; e < n; e++) {
        ge_epoch t = ge_epoch_add_secs(start, (double)e * pas);
        if (e % 20 == 0) {
            size_t total = 0;
            (void)ge_nav_store_sats(&w.nav, nullptr, 0, &total);
            gc_sat *sats = calloc(total ? total : 1, sizeof *sats);
            if (!sats) sg_panne("mémoire");
            (void)ge_nav_store_sats(&w.nav, sats, total, &total);
            for (size_t s = 0; s < total; s++) {
                const ge_ephemeris *eph;
                for (size_t k = 0; (eph = ge_nav_store_all(&w.nav, sats[s], k)); k++) {
                    if (eph->glonass) continue;
                    uint8_t p[GC_MAX_PAYLOAD];
                    size_t pl = 0;
                    int r = ge_eph_to_rtcm(&eph->k, p, sizeof p, &pl);
                    if (r == GC_OK) {
                        uint8_t f[GC_MAX_FRAME];
                        size_t fl = r_frame(p, pl, f, sizeof f);
                        r_push(out, f, fl);
                    } else if (r != GC_NONE) {
                        sg_panne("to_rtcm");
                    }
                }
            }
            free(sats);
        }
        if (mix && e == n / 2) id = 9;
        ge_epoch_obs ob;
        if (ge_sim_next_epoch(&w, t, &ob, nullptr) != GC_OK) sg_panne("next_epoch");
        ge_payloads pls = {0};
        if (ge_encode_msm7(&ob, id, &pls) != GC_OK) sg_panne("encode_msm7");
        for (size_t q = 0; q < pls.n; q++) {
            uint8_t f[GC_MAX_FRAME];
            size_t fl = r_frame(pls.items[q].data, pls.items[q].len, f, sizeof f);
            if (sg_chance(g, 1, 200)) fl /= 2;
            r_push(out, f, fl);
        }
        ge_payloads_free(&pls);
        ge_epoch_obs_free(&ob);
        if (sg_chance(g, 1, 100)) {
            size_t nb = 1 + (size_t)sg_below(g, 40);
            uint8_t b[40];
            sg_bytes(g, b, nb);
            r_push(out, b, nb);
        }
    }
    ge_sim_world_free(&w);
}

static void r_put_frames(sb_t *i, const r_trames *t)
{
    sb_u(i, t->n);
    for (size_t k = 0; k < t->n; k++) sb_x(i, t->v[k].f, t->v[k].n);
}

/* ---- m_rinex.rs --------------------------------------------------------------------------- */
static void r_names(sg_rng *g)
{
    static const int64_t STARTS[] = {0,
                                     1'793'959'200,
                                     1'793'962'799,
                                     1'793'966'400,
                                     -1,
                                     -86'400,
                                     253'402'300'799,
                                     253'402'300'800,
                                     8'210'266'876'799,
                                     8'210'266'876'800,
                                     -8'334'601'228'800,
                                     -8'334'601'228'801,
                                     INT64_MAX,
                                     INT64_MIN,
                                     1'000'000'000'000};
    for (int k = 0; k < 6000; k++) {
        r_cfg c;
        r_settings(g, &c);
        size_t nb = (size_t)sg_below(g, 7);
        uint8_t b[8];
        sg_bytes(g, b, nb);
        sg_txt l = {0};
        sg_utf8_lossy(b, nb, &l);
        r_marker(&c, sg_str(&l), l.n);
        sg_free(&l);
        int64_t start;
        if (sg_chance(g, 1, 2)) {
            start = SG_PICK(g, STARTS);
        } else {
            start = sg_range(g, -100'000'000'000, 300'000'000'000);
        }
        bool nav = sg_chance(g, 1, 2);
        sb_t i = {0};
        r_put(&i, &c);
        sb_i(&i, start);
        sb_b(&i, nav);
        ge_ds day = {0};
        if (sg_chance(g, 1, 2)) {
            st_rinex_day_of(start, &day);
        } else {
            static const char *const D[] = {"20261105", "19700101", "x"};
            ge_ds_cat(&day, SG_PICK(g, D));
        }
        if (day.oom) sg_panne("mémoire");
        char name[96];
        int64_t r = start % 3600;
        if (r < 0) r += 3600;
        switch (sg_below(g, 6)) {
        case 0:
            snprintf(name, sizeof name, ".spool-%lld.rtcm", (long long)start);
            break;
        case 1:
            snprintf(name, sizeof name, ".spool-0%lld.rtcm", (long long)start);
            break;
        case 2:
            snprintf(name, sizeof name, ".spool-%lld.rtcm", (long long)(int64_t)((uint64_t)start + 3600u));
            break;
        case 3: {
            static const char *const N[] = {".spool-.rtcm", ".spool-99999999999999999999.rtcm", ".spool-+5.rtcm",
                                            "spool-0.rtcm", ".spool-3600.rtc"};
            snprintf(name, sizeof name, "%s", SG_PICK(g, N));
            break;
        }
        default:
            snprintf(name, sizeof name, ".spool-%lld.rtcm", (long long)(int64_t)((uint64_t)start - (uint64_t)r));
            break;
        }
        const int64_t NOW[] = {INT64_MAX, start, (int64_t)((uint64_t)start + 1u), 1'800'000'000};
        int64_t now = SG_PICK(g, NOW);
        sb_xs(&i, name);
        sb_x(&i, day.s, day.len);
        sb_i(&i, now);
        double u = sg_f64_in(g, 4e9);
        sb_f(&i, u);
        gs_cas("st_rinex_names", &i);
        sg_sb_free(&i);
        ge_ds_free(&day);
        ge_ds_free(&c.marker);
    }
}

static void r_frames_ef(sg_rng *g)
{
    for (int k = 0; k < 3000; k++) {
        uint64_t mb = sg_below(g, 200);
        uint64_t mf = sg_below(g, 6);
        sb_t i = {0};
        sb_u(&i, mb);
        sb_u(&i, mf);
        uint64_t n = sg_below(g, 30);
        sb_u(&i, n);
        for (uint64_t q = 0; q < n; q++) {
            if (sg_chance(g, 1, 4)) {
                sb_tok(&i, "r");
            } else {
                size_t nb = (size_t)sg_below(g, 80);
                uint8_t f[80];
                sg_bytes(g, f, nb);
                sb_tok(&i, "p");
                sb_x(&i, f, nb);
            }
        }
        gs_cas("st_rinex_frames", &i);
        sg_sb_free(&i);
    }
}

static void r_spool(sg_rng *g)
{
    for (uint64_t k = 0; k < 360; k++) {
        r_cfg c;
        r_settings(g, &c);
        static const double MS[] = {0.0, 30.0, 59.0, 59.5};
        double m = SG_PICK(g, MS);
        double s = (m - trunc(m)) * 60.0 + (double)sg_below(g, 2) * 0.5;
        ge_epoch st = ge_epoch_from_utc(2026, 10, 31, 10, (uint32_t)m, s);
        static const double PAS[] = {1.0, 5.0, 30.0, 0.5};
        double pas = SG_PICK(g, PAS);
        size_t n = 4 + (size_t)sg_below(g, 36);
        bool mix = sg_chance(g, 1, 10);
        r_trames fr = {0};
        r_flux(g, 300 + k, st, n, pas, mix, &fr);
        int64_t start = st_rinex_period_start(st, r_period(&c));
        if (sg_chance(g, 1, 12)) start += 3600;
        sb_t i = {0};
        r_put(&i, &c);
        sb_i(&i, start);
        r_put_frames(&i, &fr);
        uint64_t mode = sg_below(g, 4);
        sb_u(&i, mode);
        if (mode != 0) {
            static const int64_t D[] = {3600, 86'400, 0};
            int64_t now = start + SG_PICK(g, D);
            sb_i(&i, now);
        }
        gs_cas("st_rinex_spool", &i);
        sg_sb_free(&i);
        r_trames_free(&fr);
        ge_ds_free(&c.marker);
    }
}

static void r_period_cas(sg_rng *g)
{
    for (uint64_t k = 0; k < 200; k++) {
        r_cfg c;
        r_settings(g, &c);
        ge_epoch st = ge_epoch_from_utc(2026, 10, 31, 10, 0, 0.0);
        size_t n = 2 + (size_t)sg_below(g, 20);
        static const double PAS[] = {1.0, 30.0};
        double pas = SG_PICK(g, PAS);
        bool mix = sg_chance(g, 1, 8);
        r_trames fr = {0};
        r_flux(g, 900 + k, st, n, pas, mix, &fr);
        int64_t start = st_rinex_period_start(st, r_period(&c));
        sb_t i = {0};
        r_put(&i, &c);
        sb_i(&i, start);
        r_put_frames(&i, &fr);
        gs_cas("st_rinex_period", &i);
        sg_sb_free(&i);
        r_trames_free(&fr);
        ge_ds_free(&c.marker);
    }
}

static void r_inventory(sg_rng *g)
{
    for (int k = 0; k < 600; k++) {
        r_cfg c;
        r_settings(g, &c);
        sb_t i = {0};
        sb_u(&i, c.daily ? 1 : 0);
        uint64_t nd = sg_below(g, 4);
        if (nd < 1) nd = 1;
        sb_u(&i, nd);
        for (uint64_t d = 0; d < nd; d++) {
            static const char *const DAYS[] = {"20261106", "20261106", "20261106", "20261107",
                                               "2026110",  "x2026110", "19700101"};
            const char *day = SG_PICK(g, DAYS);
            uint64_t nf = 1 + sg_below(g, 5);
            sb_xs(&i, day);
            sb_u(&i, nf);
            for (uint64_t f = 0; f < nf; f++) {
                static const int64_t S[] = {1'793'959'200, 1'793'962'800, 1'793'966'400, 1'793'923'200,
                                            1'793'959'201, 0,             3600};
                int64_t s = SG_PICK(g, S);
                char name[64];
                switch (sg_below(g, 5)) {
                case 0:
                    snprintf(name, sizeof name, ".spool-0%lld.rtcm", (long long)s);
                    break;
                case 1:
                    snprintf(name, sizeof name, "autre.rnx");
                    break;
                default:
                    snprintf(name, sizeof name, ".spool-%lld.rtcm", (long long)s);
                    break;
                }
                bool dirent = sg_chance(g, 1, 10);
                sb_xs(&i, name);
                sb_b(&i, dirent);
            }
        }
        static const int64_t NOW[] = {1'793'966'400, 1'793'962'800, INT64_MAX};
        static const uint64_t E[] = {16'384, 16'384, 16'384, 5, 3, 1, 0};
        static const uint64_t C[] = {32, 32, 32, 2, 1, 0};
        static const int64_t A[] = {-1, 1'793'959'200};
        int64_t now = SG_PICK(g, NOW);
        uint64_t entries = SG_PICK(g, E);
        uint64_t cands = SG_PICK(g, C);
        int64_t after = SG_PICK(g, A);
        sb_i(&i, now);
        sb_u(&i, entries);
        sb_u(&i, cands);
        sb_i(&i, after);
        gs_cas("st_rinex_inventory", &i);
        sg_sb_free(&i);
        ge_ds_free(&c.marker);
    }
}

static void r_journal(sg_rng *g)
{
    for (int k = 0; k < 400; k++) {
        static const uint64_t PRE[] = {0, 0, 100, 8u * 1024 * 1024 - 50, 8u * 1024 * 1024 - 5000,
                                       8u * 1024 * 1024 + 1};
        uint64_t pre = SG_PICK(g, PRE);
        bool lien = sg_chance(g, 1, 15);
        sb_t i = {0};
        sb_u(&i, pre);
        sb_b(&i, lien);
        uint64_t n = 1 + sg_below(g, 4);
        sb_u(&i, n);
        for (uint64_t q = 0; q < n; q++) {
            static const size_t SZ[] = {10, 100, 16'000, 16'300, 20'000};
            size_t size = SG_PICK(g, SZ);
            bool ok = sg_chance(g, 1, 2);
            bool null = sg_chance(g, 1, 2);
            /* serde_json compact, clés triées (BTreeMap). */
            sg_txt l = {0};
            sg_cat(&l, "{\"at_utc\":\"2026-11-21T09:30:00Z\",\"error\":");
            if (null) {
                sg_cat(&l, "null");
            } else {
                sg_cat(&l, "\"");
                for (size_t e = 0; e < size / 2; e++) sg_cat(&l, "é");
                sg_cat(&l, "\"");
            }
            sg_cat(&l, ",\"file\":\"MABA00FRA_R_20263051000_01H_01S_MO.rnx.gz\",\"ok\":");
            sg_cat(&l, ok ? "true" : "false");
            sg_cat(&l, ",\"to\":\"depot:rinex/20261031/x\"}");
            sb_x(&i, sg_str(&l), l.n);
            sg_free(&l);
        }
        gs_cas("st_rinex_journal", &i);
        sg_sb_free(&i);
    }
}

void gs_rinex(void)
{
    sg_rng g = {0x41E3ull};
    r_names(&g);
    r_frames_ef(&g);
    r_spool(&g);
    r_period_cas(&g);
    r_inventory(&g);
    r_journal(&g);
}
