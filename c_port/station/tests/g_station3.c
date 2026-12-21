/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_sky.rs, m_flux.rs,
 * m_sigqual.rs. Les flux RTCM viennent du monde simulé du moteur C (SimWorld, éphémérides,
 * MSM7), dont la parité est celle du moteur (lot 3 bis) ; les états des chaînes sont écrits par
 * st_pipeline_json. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sim.h"
#include "station/st_state.h"

typedef struct {
    uint8_t op;
    uint8_t *f;
    size_t n;
    int64_t now;
    uint64_t a, b;
} op_t;

typedef struct {
    op_t *v;
    size_t n, cap;
} ops_t;

static void ops_push(ops_t *o, uint8_t op, const uint8_t *f, size_t n, int64_t now, uint64_t a, uint64_t b)
{
    if (o->n == o->cap) {
        size_t c = o->cap ? o->cap * 2 : 1024;
        op_t *v = realloc(o->v, c * sizeof *v);
        if (!v) sg_panne("mémoire");
        o->v = v;
        o->cap = c;
    }
    uint8_t *x = nullptr;
    if (n) {
        x = malloc(n);
        if (!x) sg_panne("mémoire");
        memcpy(x, f, n);
    }
    o->v[o->n++] = (op_t){op, x, n, now, a, b};
}
static void ops_free(ops_t *o)
{
    for (size_t k = 0; k < o->n; k++) free(o->v[k].f);
    free(o->v);
    *o = (ops_t){0};
}

static size_t trame(const uint8_t *p, size_t n, uint8_t *out, size_t cap)
{
    size_t l = 0;
    if (gc_encode_frame(p, n, out, cap, &l) != GC_OK) sg_panne("encode_frame");
    return l;
}

/* Trames d'éphémérides de toutes les éphémérides Kepler du monde (nav.sats, nav.all). */
static void ephemerides(ge_sim_world *w, ops_t *o, int64_t now)
{
    size_t total = 0;
    (void)ge_nav_store_sats(&w->nav, nullptr, 0, &total);
    gc_sat *sats = calloc(total ? total : 1, sizeof *sats);
    if (!sats) sg_panne("mémoire");
    (void)ge_nav_store_sats(&w->nav, sats, total, &total);
    for (size_t s = 0; s < total; s++) {
        const ge_ephemeris *eph;
        for (size_t k = 0; (eph = ge_nav_store_all(&w->nav, sats[s], k)); k++) {
            if (eph->glonass) continue;
            uint8_t p[GC_MAX_PAYLOAD];
            size_t pl = 0;
            int r = ge_eph_to_rtcm(&eph->k, p, sizeof p, &pl);
            if (r == GC_OK) {
                uint8_t f[GC_MAX_FRAME];
                size_t n = trame(p, pl, f, sizeof f);
                ops_push(o, 0, f, n, now, 0, 0);
            } else if (r != GC_NONE) {
                sg_panne("to_rtcm");
            }
        }
    }
    free(sats);
}

static void ecrire_ops(sb_t *i, const ops_t *o, bool sky)
{
    sb_u(i, o->n);
    for (size_t k = 0; k < o->n; k++) {
        const op_t *x = &o->v[k];
        sb_u(i, x->op);
        switch (x->op) {
        case 0:
            sb_x(i, x->f, x->n);
            sb_i(i, x->now);
            break;
        case 1:
        case 2:
            sb_i(i, x->now);
            break;
        case 3:
            if (sky) {
                sb_u(i, x->a);
                sb_u(i, x->b);
            } else {
                sb_i(i, x->now);
            }
            break;
        default:
            break;
        }
    }
}

/* ---- m_sky.rs ---------------------------------------------------------------------------- */
void gs_sky(void)
{
    sg_rng g = {0x5C1Eull};
    for (int k = 0; k < 48; k++) {
        ge_sim_config cfg;
        ge_sim_config_default(&cfg);
        cfg.seed = 100 + (uint64_t)k;
        if (k % 2 == 0) {
            cfg.noise_code = 0.;
            cfg.noise_phase = 0.;
            cfg.tides = false;
            cfg.windup = false;
            cfg.ssr_offsets = false;
            cfg.sat_code_bias_m = 0.;
            cfg.rcv_code_bias_m = 0.;
            cfg.zwd_amplitude = 0.;
            double zhd, zwd;
            ge_saastamoinen_zenith(&cfg.marker, 0.5, &zhd, &zwd);
            cfg.zwd_m = zwd;
        }
        double truth[3];
        ge_geodetic_to_ecef(cfg.marker, truth);
        ge_epoch start = cfg.start;
        bool has_decl = true;
        double decl[3] = {0, 0, 0};
        switch (k % 4) {
        case 0:
            memcpy(decl, truth, sizeof decl);
            break;
        case 1: {
            double enu[3];
            enu[0] = sg_f64_in(&g, 30.0);
            enu[1] = sg_f64_in(&g, 30.0);
            enu[2] = sg_f64_in(&g, 15.0);
            double d[3];
            ge_geodetic_from_enu(&cfg.marker, enu, d);
            for (int q = 0; q < 3; q++) decl[q] = truth[q] + d[q];
            break;
        }
        case 2:
            has_decl = false;
            break;
        default:
            break;
        }
        static const double PAS[] = {1.0, 5.0, 30.0, 31.0};
        double pas = SG_PICK(&g, PAS);
        int n_ep = pas >= 30.0 ? 64 : 30;
        ge_sim_world w;
        if (ge_sim_world_new(&w, &cfg) != GC_OK) sg_panne("SimWorld::new");
        sb_t i = {0};
        if (has_decl) {
            sb_f(&i, decl[0]);
            sb_f(&i, decl[1]);
            sb_f(&i, decl[2]);
        } else {
            sb_none(&i);
        }
        ops_t ops = {0};
        uint16_t id = 7;
        for (int e = 0; e < n_ep; e++) {
            ge_epoch t = ge_epoch_add_secs(start, (double)e * pas);
            int64_t now = (int64_t)(ge_epoch_to_unix_utc(t, nullptr) * 1000.) + sg_range(&g, 0, 900);
            if (sg_chance(&g, 1, 30)) now += 8000;
            if (e % 10 == 0 || sg_chance(&g, 1, 20)) ephemerides(&w, &ops, now);
            if (!has_decl && sg_chance(&g, 1, 3)) {
                static const uint16_t MT[] = {1005, 1006};
                gc_station_position p = {0};
                p.msg_type = SG_PICK(&g, MT);
                p.station_id = id;
                p.itrf_year = 0;
                p.gps = p.glonass = p.galileo = true;
                p.x = sg_chance(&g, 1, 8) ? 0.0 : truth[0] + sg_f64_in(&g, 10.0);
                p.y = truth[1];
                p.z = truth[2];
                p.has_antenna_height = true;
                p.antenna_height = 0.0;
                uint8_t pl[GC_1005_MAX_LEN];
                size_t n = 0;
                if (gc_encode_1005(&p, pl, sizeof pl, &n) != GC_OK) sg_panne("encode_1005");
                uint8_t f[GC_MAX_FRAME];
                size_t fl = trame(pl, n, f, sizeof f);
                ops_push(&ops, 0, f, fl, now, 0, 0);
            }
            if (k % 8 == 3 && e == n_ep / 2) id = 8;
            ge_epoch_obs ob;
            if (ge_sim_next_epoch(&w, t, &ob, nullptr) != GC_OK) sg_panne("next_epoch");
            ge_payloads pls = {0};
            if (ge_encode_msm7(&ob, id, &pls) != GC_OK) sg_panne("encode_msm7");
            for (size_t q = 0; q < pls.n; q++) {
                uint8_t f[GC_MAX_FRAME];
                size_t fl = trame(pls.items[q].data, pls.items[q].len, f, sizeof f);
                if (sg_chance(&g, 1, 60)) fl /= 2;
                ops_push(&ops, 0, f, fl, now, 0, 0);
            }
            ge_payloads_free(&pls);
            ge_epoch_obs_free(&ob);
            if (sg_chance(&g, 1, 25)) {
                uint64_t a = sg_below(&g, 2);
                uint64_t b = sg_below(&g, 3);
                ops_push(&ops, 3, nullptr, 0, now, a, b);
            }
            if (sg_chance(&g, 1, 40)) ops_push(&ops, 4, nullptr, 0, now, 0, 0);
            int64_t t1 = now + sg_range(&g, 0, 12000);
            ops_push(&ops, 1, nullptr, 0, t1, 0, 0);
            int64_t t2 = now + sg_range(&g, 0, 70000);
            ops_push(&ops, 2, nullptr, 0, t2, 0, 0);
        }
        ecrire_ops(&i, &ops, true);
        gs_cas("st_sky", &i);
        sg_sb_free(&i);
        ops_free(&ops);
        ge_sim_world_free(&w);
    }
}

/* ---- m_flux.rs --------------------------------------------------------------------------- */
typedef struct {
    st_sat_view v[12];
    st_cnr cnr[12][4];
    char sat[12][8];
    size_t n;
} fciel;

static void fciel_tirer(sg_rng *g, fciel *c)
{
    c->n = (size_t)sg_below(g, 12);
    for (size_t q = 0; q < c->n; q++) {
        size_t nc = 0;
        uint64_t m = sg_below(g, 4);
        for (uint64_t k = 0; k < m; k++) {
            static const char *const S[] = {"1C", "2W", "5Q", "1X", "7Q", "", "\xc3\2511"};
            const char *sig = SG_PICK(g, S);
            double x = (double)sg_range(g, -10, 520) / 10.0;
            size_t p = 0;
            while (p < nc && strcmp(c->cnr[q][p].sig, sig) < 0) p++;
            if (p < nc && strcmp(c->cnr[q][p].sig, sig) == 0) {
                c->cnr[q][p].cnr = x;
            } else {
                memmove(&c->cnr[q][p + 1], &c->cnr[q][p], (nc - p) * sizeof(st_cnr));
                c->cnr[q][p] = (st_cnr){sig, x};
                nc++;
            }
        }
        snprintf(c->sat[q], sizeof c->sat[q], "G%02lld", (long long)sg_range(g, 1, 32));
        st_sat_view *s = &c->v[q];
        *s = (st_sat_view){0};
        s->sat = c->sat[q];
        s->sys = "G";
        s->has_el = !sg_chance(g, 1, 4);
        if (s->has_el) s->el = (double)sg_range(g, 0, 900) / 10.0;
        s->cnr = c->cnr[q];
        s->n_cnr = nc;
    }
}

void gs_flux(void)
{
    sg_rng g = {0xF10Cull};
    for (int c = 0; c < 1500; c++) {
        st_input_status ins[3];
        size_t n_in = (size_t)sg_below(&g, 3);
        for (size_t k = 0; k < n_in; k++) ins[k] = (st_input_status){.label = "i", .state = "connecting"};
        st_type_stat types[5];
        size_t nty = 0;
        int64_t n = sg_range(&g, 1, 120);
        static const int64_t T0[] = {0, 10000, 1700000000000ll};
        int64_t t = SG_PICK(&g, T0);
        sb_t i = {0};
        sb_i(&i, n);
        int64_t st_switch[256];
        for (int64_t q = 0; q < n; q++) {
            static const int64_t D[] = {10000, 10000, 10000, 9999, 0, -10000, 40000, 70000, 1};
            t += SG_PICK(&g, D);
            for (size_t k = 0; k < n_in; k++) {
                switch (sg_below(&g, 6)) {
                case 0:
                    break;
                case 1:
                    ins[k].bytes /= 2;
                    break;
                default:
                    ins[k].bytes += sg_below(&g, 20000);
                    break;
                }
            }
            uint64_t m = sg_below(&g, 3);
            for (uint64_t z = 0; z < m; z++) {
                static const uint16_t TY[] = {1005, 1077, 1087, 1230, 4094};
                uint16_t ty = SG_PICK(&g, TY);
                size_t p = 0;
                while (p < nty && types[p].type < ty) p++;
                if (p == nty || types[p].type != ty) {
                    memmove(&types[p + 1], &types[p], (nty - p) * sizeof types[0]);
                    types[p] = (st_type_stat){.type = ty};
                    nty++;
                }
                if (sg_chance(&g, 1, 10))
                    types[p].count /= 2;
                else
                    types[p].count += sg_below(&g, 200);
            }
            st_count_entry sats[4];
            size_t nsats = 0;
            m = sg_below(&g, 4);
            for (uint64_t z = 0; z < m; z++) {
                static const char *const K[] = {"G", "R", "E", "Gx", "", "\xc3\xa9", "C"};
                const char *key = SG_PICK(&g, K);
                size_t v = (size_t)sg_below(&g, 40);
                const size_t V[] = {v, v, 70000, 65535};
                v = SG_PICK(&g, V);
                size_t p = 0;
                while (p < nsats && strcmp(sats[p].key, key) < 0) p++;
                if (p < nsats && strcmp(sats[p].key, key) == 0) {
                    sats[p].n = v;
                } else {
                    memmove(&sats[p + 1], &sats[p], (nsats - p) * sizeof sats[0]);
                    sats[p] = (st_count_entry){key, v};
                    nsats++;
                }
            }
            st_pipeline_status ps = {0};
            ps.id = "base";
            ps.has_active_input = true;
            ps.active_input = 0;
            ps.inputs = ins;
            ps.n_inputs = n_in;
            ps.types = types;
            ps.n_types = nty;
            ps.switch_times_ms = st_switch;
            ps.obs.satellites = sats;
            ps.obs.n_satellites = nsats;
            switch (sg_below(&g, 4)) {
            case 0:
                break;
            case 1:
                ps.obs.has_latency_ms = true;
                ps.obs.latency_ms = sg_range(&g, -500, 50000);
                break;
            default:
                ps.obs.has_latency_ms = true;
                ps.obs.latency_ms = sg_range(&g, 0, 3000);
                break;
            }
            fciel sky;
            fciel_tirer(&g, &sky);
            ps.sky = sky.v;
            ps.n_sky = sky.n;
            ge_ds d = {0};
            st_pipeline_json(&d, &ps);
            sb_x(&i, d.s, d.len);
            ge_ds_free(&d);
            sb_i(&i, t);
        }
        static const uint64_t MP[] = {0, 1, 10, 11, 360, 3};
        uint64_t mp = SG_PICK(&g, MP);
        int64_t from = t - sg_range(&g, 0, 1500000);
        int64_t to = t + sg_range(&g, -20000, 100000);
        sb_u(&i, mp);
        sb_i(&i, from);
        sb_i(&i, to);
        gs_cas("st_fluxhist", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 2; k++) {
        sb_t i = {0};
        int npts = k == 0 ? 60 : 3;
        sb_u(&i, (uint64_t)npts);
        for (int q = 1; q <= npts; q++) {
            sb_i(&i, (int64_t)q * 10000);
            if (k == 0) {
                sb_f(&i, (q >= 25 && q < 37) ? 0.0 : 800.0);
                sb_f(&i, (double)(100.0f + (float)q));
            } else {
                sb_f(&i, 800.0);
                sb_f(&i, 100.0);
            }
            sb_u(&i, 1);
            sb_u(&i, 1077);
            sb_f(&i, 1.0);
            sb_u(&i, 1);
            sb_u(&i, k == 0 ? 'G' : 'C');
            sb_u(&i, k == 0 ? 9 : (q == 1 ? 10 : 9));
            sb_u(&i, 1);
            sb_u(&i, '1');
            sb_f(&i, k == 0 ? 44.0 : (double)45.2f);
        }
        sb_i(&i, 0);
        sb_i(&i, k == 0 ? 600000 : 30000);
        gs_cas("st_fluxhist_points", &i);
        sg_sb_free(&i);
    }
}

/* ---- m_sigqual.rs ------------------------------------------------------------------------ */
void gs_sigqual(void)
{
    sg_rng g = {0x5160ull};
    static const char *const V[] = {"", "5", "10", "60", "-3", "x", "9223372036854775807", " 60", "+20"};
    for (size_t k = 0; k < SG_N(V); k++) {
        sb_t i = {0};
        if (!*V[k])
            sb_none(&i);
        else
            sb_xs(&i, V[k]);
        gs_cas("st_sigqual_window_ms", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 16; k++) {
        ge_sim_config cfg;
        ge_sim_config_default(&cfg);
        cfg.seed = 500 + (uint64_t)k;
        if (k % 3 == 0) {
            cfg.has_slip_every = true;
            cfg.slip_every_s = 40.0;
        } else {
            cfg.has_slip_every = false;
        }
        double truth[3];
        ge_geodetic_to_ecef(cfg.marker, truth);
        ge_epoch start = cfg.start;
        ge_sim_world w;
        if (ge_sim_world_new(&w, &cfg) != GC_OK) sg_panne("SimWorld::new");
        bool has_decl = k % 2 == 0;
        int64_t t0 = (int64_t)(ge_epoch_to_unix_utc(start, nullptr) * 1000.0);
        static const int64_t WIN[] = {30000, 60000, 120000};
        int64_t window = SG_PICK(&g, WIN);
        sb_t i = {0};
        if (has_decl) {
            sb_f(&i, truth[0]);
            sb_f(&i, truth[1]);
            sb_f(&i, truth[2]);
        } else {
            sb_none(&i);
        }
        sb_i(&i, t0);
        sb_i(&i, window);
        ops_t ops = {0};
        for (int e = 0; e < 300; e++) {
            ge_epoch t = ge_epoch_add_secs(start, (double)e);
            int64_t now = (int64_t)(ge_epoch_to_unix_utc(t, nullptr) * 1000.) + 300;
            if (e % 60 == 0) {
                ephemerides(&w, &ops, now);
                if (!has_decl && e >= 60) {
                    gc_station_position p = {0};
                    p.msg_type = 1005;
                    p.station_id = 1;
                    p.gps = true;
                    p.galileo = true;
                    p.x = truth[0];
                    p.y = truth[1];
                    p.z = truth[2];
                    uint8_t pl[GC_1005_MAX_LEN];
                    size_t n = 0;
                    if (gc_encode_1005(&p, pl, sizeof pl, &n) != GC_OK) sg_panne("encode_1005");
                    uint8_t f[GC_MAX_FRAME];
                    size_t fl = trame(pl, n, f, sizeof f);
                    ops_push(&ops, 0, f, fl, now, 0, 0);
                }
            }
            ge_epoch_obs ob;
            if (ge_sim_next_epoch(&w, t, &ob, nullptr) != GC_OK) sg_panne("next_epoch");
            ge_payloads pls = {0};
            if (ge_encode_msm7(&ob, 1, &pls) != GC_OK) sg_panne("encode_msm7");
            for (size_t q = 0; q < pls.n; q++) {
                uint8_t f[GC_MAX_FRAME];
                size_t fl = trame(pls.items[q].data, pls.items[q].len, f, sizeof f);
                ops_push(&ops, 0, f, fl, now, 0, 0);
            }
            ge_payloads_free(&pls);
            ge_epoch_obs_free(&ob);
            if (e % 5 == 4) ops_push(&ops, 1, nullptr, 0, now, 0, 0);
            if (e % 50 == 49) ops_push(&ops, 2, nullptr, 0, now - sg_range(&g, 0, 200000), 0, 0);
        }
        ecrire_ops(&i, &ops, false);
        gs_cas("st_sigqual", &i);
        sg_sb_free(&i);
        ops_free(&ops);
        ge_sim_world_free(&w);
    }
}
