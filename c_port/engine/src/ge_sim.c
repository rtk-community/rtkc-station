/* Simulateur d'observations : port de crates/gnss-engine/src/sim.rs. */
#include "gnss_engine/ge_sim.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "ge_rsx.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_models.h"

static bool grow(void **p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return true;
    size_t nc = *cap ? *cap : 8, bytes;
    while (nc < need)
        if (ckd_mul(&nc, nc, (size_t)2)) return false;
    if (ckd_mul(&bytes, nc, elem)) return false;
    void *q = realloc(*p, bytes);
    if (!q) return false;
    *p = q;
    *cap = nc;
    return true;
}

static bool sat_eq(gc_sat a, gc_sat b) { return a.sys == b.sys && a.prn == b.prn; }

void ge_sim_config_default(ge_sim_config *c)
{
    memset(c, 0, sizeof *c);
    c->start = ge_epoch_from_utc(2026, 10, 31, 10, 0, 0.0);
    c->duration_s = 3600.0;
    c->interval_s = 30.0;
    c->marker = (ge_geodetic){ge_rad(43.949317), ge_rad(4.805528), 87.3};
    c->motion.kind = GE_MOTION_STATIC;
    c->systems[0] = GC_GPS;
    c->systems[1] = GC_GALILEO;
    c->n_systems = 2;
    c->signals[0] = (ge_sim_signals){GC_GPS, {{1, 'C'}, {2, 'W'}, {5, 'Q'}}, 3};
    c->signals[1] = (ge_sim_signals){GC_GALILEO, {{1, 'C'}, {5, 'Q'}, {7, 'Q'}}, 3};
    c->n_signals = 2;
    c->noise_code = 0.3;
    c->noise_phase = 0.002;
    c->vtec_tecu = 15.0;
    c->vtec_amplitude = 8.0;
    c->zwd_m = 0.12;
    c->zwd_amplitude = 0.02;
    c->clk_rcv_s = 50e-6;
    c->clk_rcv_drift = 2e-9;
    c->tides = true;
    c->windup = true;
    c->ssr_offsets = true;
    c->sat_code_bias_m = 3.0;
    c->sat_phase_bias_m = 0.1;
    c->rcv_code_bias_m = 2.0;
    c->rcv_phase_bias_m = 0.05;
    c->has_slip_every = false;
    c->elevation_mask_deg = 5.0;
    c->seed = 1;
    c->receiver_seed = 0;
    c->has_atmosphere = false;
}

void ge_epoch_truth_free(ge_epoch_truth *t)
{
    if (!t) return;
    for (size_t i = 0; i < t->n_sats; i++) free(t->sats[i].ambiguities);
    free(t->sats);
    t->sats = nullptr;
    t->n_sats = 0;
}

/* `rng.gen_range(-amp..=amp)` (GC_ERR_ARG si rand panique). */
static int uniform(cp_stdrng *r, double amp, double *out) { return cp_rng_range_incl_f64(r, -amp, amp, out); }

/* ---- Éléments orbitaux ------------------------------------------------------------------------ */
ge_kepler_eph ge_sim_elements_at_toe(const ge_sim_elements *el, gc_sat sat, ge_epoch toe, uint32_t iode)
{
    double mu = sat.sys == GC_GALILEO ? GE_MU_GAL : GE_MU_GPS;
    double a = el->sqrt_a * el->sqrt_a;
    double n = sqrt(mu / (a * a * a));
    double dt = ge_epoch_diff(toe, el->t_ref);
    double omega_dot = -8.0e-9;
    ge_kepler_eph k;
    memset(&k, 0, sizeof k);
    k.sat = sat;
    k.source = sat.sys == GC_GALILEO ? GE_SRC_GAL_INAV : sat.sys == GC_BEIDOU ? GE_SRC_BDS_D1D2 : GE_SRC_GPS_LNAV;
    k.iode = iode;
    k.iodc = iode;
    k.toe = toe;
    k.toc = toe;
    k.sqrt_a = el->sqrt_a;
    k.e = el->e;
    k.i0 = el->i0;
    k.omega0 = el->omega0 + omega_dot * dt;
    k.omega = el->omega;
    k.m0 = ge_rem_euclid_f(el->m0 + n * dt, GE_TAU);
    k.omega_dot = omega_dot;
    k.af0 = el->af0 + el->af1 * dt;
    k.af1 = el->af1;
    k.healthy = true;
    return k;
}

ge_glo_eph ge_sim_elements_glonass_at(const ge_sim_elements *el, gc_sat sat, ge_epoch tb)
{
    ge_kepler_eph tmp = ge_sim_elements_at_toe(el, sat, tb, 0);
    ge_sat_state st = ge_kepler_state(&tmp, tb);
    double tod = ge_epoch_to_glonass_tod(tb, nullptr);
    ge_glo_eph g;
    memset(&g, 0, sizeof g);
    g.sat = sat;
    g.channel = (int8_t)(((int32_t)sat.prn - 1) % 14 - 7);
    g.iode = (gc_f64_as_u32(round(tod / 60.0)) / 15) & 0x7f;
    g.toe = tb;
    memcpy(g.pos, st.pos, sizeof g.pos);
    memcpy(g.vel, st.vel, sizeof g.vel);
    g.taun = -el->af0;
    g.gamn = el->af1;
    g.healthy = true;
    return g;
}

int ge_sim_constellation(gc_constellation sys, const ge_sim_config *cfg, cp_stdrng *rng, gc_sat **sats,
                         ge_sim_elements **els, size_t *n)
{
    if (!cfg || !rng || !sats || !els || !n) return GC_ERR_NULL;
    size_t planes, per_plane;
    double inc, sqrt_a;
    switch (sys) {
    case GC_GALILEO:
        planes = 3, per_plane = 8, inc = ge_rad(56.0), sqrt_a = sqrt(29600000.0);
        break;
    case GC_BEIDOU:
        planes = 3, per_plane = 8, inc = ge_rad(55.0), sqrt_a = sqrt(27906000.0);
        break;
    case GC_GLONASS:
        planes = 3, per_plane = 8, inc = ge_rad(64.8), sqrt_a = sqrt(25508000.0);
        break;
    default: planes = 6, per_plane = 4, inc = ge_rad(55.0), sqrt_a = sqrt(26559700.0); break;
    }
    size_t total = planes * per_plane;
    *sats = malloc(total * sizeof **sats);
    *els = malloc(total * sizeof **els);
    *n = 0;
    if (!*sats || !*els) {
        free(*sats);
        free(*els);
        *sats = nullptr;
        *els = nullptr;
        return GC_ERR_NOMEM;
    }
    uint8_t prn = 1;
    for (size_t p = 0; p < planes; p++) {
        double r;
        if (cp_rng_range_f64(rng, -0.05, 0.05, &r)) return GC_ERR_ARG;
        double raan = GE_TAU * (double)p / (double)planes + r;
        for (size_t k = 0; k < per_plane; k++) {
            double u = GE_TAU * (double)k / (double)per_plane + GE_TAU * (double)p / (double)(planes * per_plane);
            double omega, e, di, af0, af1;
            if (cp_rng_range_f64(rng, 0.0, GE_TAU, &omega) || cp_rng_range_f64(rng, 0.002, 0.015, &e) ||
                cp_rng_range_f64(rng, -0.02, 0.02, &di) || cp_rng_range_f64(rng, -1e-4, 1e-4, &af0) ||
                cp_rng_range_f64(rng, -1e-12, 1e-12, &af1))
                return GC_ERR_ARG;
            (*sats)[*n] = gc_sat_new(sys, prn);
            (*els)[*n] = (ge_sim_elements){sqrt_a, e, inc + di, raan, cfg->start, omega,
                                           ge_rem_euclid_f(u - omega, GE_TAU), af0, af1};
            (*n)++;
            prn++;
        }
    }
    return GC_OK;
}

/* ---- Monde --------------------------------------------------------------------------------------- */
static ge_sim_sat *sim_sat(ge_sim_world *w, gc_sat sat, bool create)
{
    for (size_t i = 0; i < w->n_sats; i++)
        if (sat_eq(w->sats[i].sat, sat)) return &w->sats[i];
    if (!create || !grow((void **)&w->sats, &w->cap_sats, w->n_sats + 1, sizeof *w->sats)) return nullptr;
    ge_sim_sat *s = &w->sats[w->n_sats++];
    memset(s, 0, sizeof *s);
    s->sat = sat;
    return s;
}

static const ge_sim_sat *sim_sat_c(const ge_sim_world *w, gc_sat sat)
{
    for (size_t i = 0; i < w->n_sats; i++)
        if (sat_eq(w->sats[i].sat, sat)) return &w->sats[i];
    return nullptr;
}

/* Quantification par le message radiodiffusé (to_rtcm puis from_rtcm), sinon l'éphéméride
 * d'origine. */
static ge_ephemeris quantize_glo(const ge_glo_eph *g, ge_epoch toe)
{
    uint8_t p[GE_EPH_RTCM_MAX_LEN];
    size_t n;
    ge_ephemeris e;
    if (ge_eph_to_rtcm_glonass(g, p, sizeof p, &n) == GC_OK && ge_eph_from_rtcm(p, n, toe, &e) == GC_OK) return e;
    memset(&e, 0, sizeof e);
    e.glonass = true;
    e.g = *g;
    return e;
}

static ge_ephemeris quantize_kep(const ge_kepler_eph *k, ge_epoch toe)
{
    uint8_t p[GE_EPH_RTCM_MAX_LEN];
    size_t n;
    ge_ephemeris e;
    if (ge_eph_to_rtcm(k, p, sizeof p, &n) == GC_OK && ge_eph_from_rtcm(p, n, toe, &e) == GC_OK) return e;
    memset(&e, 0, sizeof e);
    e.glonass = false;
    e.k = *k;
    return e;
}

static ge_epoch kep_toe(gc_constellation sys, ge_epoch t)
{
    int64_t w;
    double tow;
    ge_epoch_to_gps(t, &w, &tow);
    if (sys == GC_BEIDOU) return ge_epoch_from_gps(w, round((tow - 14.0) / 8.0) * 8.0 + 14.0);
    return ge_epoch_from_gps(w, round(tow / 60.0) * 60.0);
}

static int sat_bias_put(ge_sim_sat_bias **v, size_t *n, size_t *cap, gc_sat sat, gc_signal sig, double x)
{
    for (size_t i = 0; i < *n; i++)
        if (sat_eq((*v)[i].sat, sat) && gc_signal_eq((*v)[i].sig, sig)) {
            (*v)[i].v = x;
            return GC_OK;
        }
    if (!grow((void **)v, cap, *n + 1, sizeof **v)) return GC_ERR_NOMEM;
    (*v)[(*n)++] = (ge_sim_sat_bias){sat, sig, x};
    return GC_OK;
}

static int rcv_bias_put(ge_sim_rcv_bias **v, size_t *n, size_t *cap, gc_constellation sys, uint8_t band, double x)
{
    size_t i = 0;
    while (i < *n && ((*v)[i].sys < sys || ((*v)[i].sys == sys && (*v)[i].band < band))) i++;
    if (i < *n && (*v)[i].sys == sys && (*v)[i].band == band) {
        (*v)[i].v = x;
        return GC_OK;
    }
    if (!grow((void **)v, cap, *n + 1, sizeof **v)) return GC_ERR_NOMEM;
    memmove(&(*v)[i + 1], &(*v)[i], (*n - i) * sizeof **v);
    (*v)[i] = (ge_sim_rcv_bias){sys, band, x};
    (*n)++;
    return GC_OK;
}

void ge_sim_world_free(ge_sim_world *w)
{
    if (!w) return;
    ge_nav_store_free(&w->nav);
    ge_ssr_store_free(&w->ssr);
    free(w->sat_code_bias);
    free(w->sat_phase_bias);
    free(w->rcv_code_bias);
    free(w->rcv_phase_bias);
    free(w->arcs);
    free(w->windup);
    free(w->injected_slips);
    free(w->sats);
    memset(w, 0, sizeof *w);
}

int ge_sim_world_new(ge_sim_world *w, const ge_sim_config *cfg)
{
    if (!w || !cfg) return GC_ERR_NULL;
    memset(w, 0, sizeof *w);
    w->cfg = *cfg;
    cp_stdrng_seed_from_u64(&w->rng, cfg->seed);
    ge_nav_store_new(&w->nav);
    w->nav.retention_s = fmax(cfg->duration_s, 0.0) + GE_RETENTION_FLUX_S;
    ge_ssr_options opts;
    ge_ssr_options_default(&opts);
    opts.max_age_orbit_s = opts.max_age_clock_s = opts.max_age_hr_clock_s = opts.max_age_bias_s = 1e12;
    ge_ssr_store_init(&w->ssr, &opts);
    ge_ssr_stamp st = {cfg->start, cfg->start, 1.0, 1, cfg->start, 0, 0, false};
    int rc = GC_OK;
    for (size_t si = 0; si < cfg->n_systems && rc == GC_OK; si++) {
        gc_constellation sys = cfg->systems[si];
        gc_sat *sats = nullptr;
        ge_sim_elements *els = nullptr;
        size_t ns = 0;
        rc = ge_sim_constellation(sys, cfg, &w->rng, &sats, &els, &ns);
        for (size_t q = 0; q < ns && rc == GC_OK; q++) {
            gc_sat sat = sats[q];
            const ge_sim_elements *el = &els[q];
            ge_sim_sat *ss = sim_sat(w, sat, true);
            if (!ss) {
                rc = GC_ERR_NOMEM;
                break;
            }
            uint32_t first_iode = 10 + (uint32_t)sat.prn % 50;
            if (sys == GC_GLONASS) {
                size_t n_eph = (size_t)gc_f64_as_u64(ceil(cfg->duration_s / 1800.0));
                if (n_eph < 1) n_eph = 1;
                n_eph += 1;
                bool has_g0 = false;
                ge_glo_eph g0;
                for (size_t k = 0; k < n_eph && rc == GC_OK; k++) {
                    ge_epoch t = ge_epoch_add_secs(cfg->start, 900.0 + (double)k * 1800.0);
                    double tb = round(ge_epoch_to_glonass_tod(t, nullptr) / 900.0) * 900.0;
                    ge_epoch toe = ge_epoch_from_glonass_tod(tb, t, nullptr);
                    ge_glo_eph g = ge_sim_elements_glonass_at(el, sat, toe);
                    if (has_g0) {
                        double x[6];
                        ge_glo_integrate(&g0, toe, x);
                        memcpy(g.pos, x, 3 * sizeof *x);
                        memcpy(g.vel, x + 3, 3 * sizeof *x);
                    } else {
                        g0 = g;
                        has_g0 = true;
                        ss->has_glo_truth = true;
                        ss->glo_truth = g;
                    }
                    ge_ephemeris e = quantize_glo(&g, toe);
                    if (k == 0) first_iode = ge_eph_iode(&e);
                    ss->has_last_toe = true;
                    ss->last_toe = ge_eph_toe(&e);
                    bool added;
                    rc = ge_nav_store_insert(&w->nav, &e, &added);
                }
            }
            size_t n_eph = 0;
            if (sys != GC_GLONASS) {
                n_eph = (size_t)gc_f64_as_u64(ceil(cfg->duration_s / 7200.0));
                if (n_eph < 1) n_eph = 1;
            }
            for (size_t k = 0; k < n_eph && rc == GC_OK; k++) {
                ge_epoch toe = kep_toe(sys, ge_epoch_add_secs(cfg->start, 3600.0 + (double)k * 7200.0));
                ge_kepler_eph ke = ge_sim_elements_at_toe(el, sat, toe, first_iode + (uint32_t)k);
                ge_ephemeris e = quantize_kep(&ke, toe);
                ss->has_last_toe = true;
                ss->last_toe = ge_eph_toe(&e);
                bool added;
                rc = ge_nav_store_insert(&w->nav, &e, &added);
            }
            if (rc != GC_OK) break;
            ss->el = *el;
            ss->first_iode = first_iode;
            ge_ssr_sat *entry = ge_ssr_store_entry(&w->ssr, sat);
            if (!entry) {
                rc = GC_ERR_NOMEM;
                break;
            }
            double dr = 0.0, da = 0.0, dc = 0.0, c0 = 0.0, c1 = 0.0;
            if (cfg->ssr_offsets &&
                (uniform(&w->rng, 2.0, &dr) || uniform(&w->rng, 3.0, &da) || uniform(&w->rng, 1.0, &dc) ||
                 uniform(&w->rng, 1.0, &c0) || uniform(&w->rng, 1e-3, &c1))) {
                rc = GC_ERR_ARG;
                break;
            }
            double k = cfg->ssr_offsets ? 1.0 : 0.0, u1, u2, u3;
            if (uniform(&w->rng, 1e-4, &u1) || uniform(&w->rng, 1e-4, &u2) || uniform(&w->rng, 1e-4, &u3)) {
                rc = GC_ERR_ARG;
                break;
            }
            entry->orbit.has = true;
            entry->orbit.s = st;
            entry->orbit.v = (gc_orbit_corr){sat.prn, first_iode, false, 0, dr, da, dc, u1 * k, u2 * k, u3 * k};
            entry->clock.has = true;
            entry->clock.s = st;
            entry->clock.v = (gc_clock_corr){sat.prn, c0, c1, 0.0};
            for (size_t gi = 0; gi < cfg->n_signals && rc == GC_OK; gi++) {
                if (cfg->signals[gi].sys != sys) continue;
                for (size_t j = 0; j < cfg->signals[gi].n && rc == GC_OK; j++) {
                    gc_signal sig = cfg->signals[gi].sigs[j];
                    double bc, bp;
                    if (uniform(&w->rng, cfg->sat_code_bias_m, &bc) || uniform(&w->rng, cfg->sat_phase_bias_m, &bp)) {
                        rc = GC_ERR_ARG;
                        break;
                    }
                    rc = sat_bias_put(&w->sat_code_bias, &w->n_sat_code_bias, &w->cap_sat_code_bias, sat, sig, bc);
                    if (rc == GC_OK)
                        rc = sat_bias_put(&w->sat_phase_bias, &w->n_sat_phase_bias, &w->cap_sat_phase_bias, sat,
                                          sig, bp);
                    if (rc == GC_OK) rc = ge_ssr_sat_put_code_bias(entry, sig, &st, -bc);
                    gc_phase_bias pb = {0, true, sig, true, 0, 0, -bp};
                    if (rc == GC_OK) rc = ge_ssr_sat_put_phase_bias(entry, sig, &st, &pb);
                }
            }
        }
        free(sats);
        free(els);
        for (size_t gi = 0; gi < cfg->n_signals && rc == GC_OK; gi++) {
            if (cfg->signals[gi].sys != sys) continue;
            for (size_t j = 0; j < cfg->signals[gi].n && rc == GC_OK; j++) {
                uint8_t band = cfg->signals[gi].sigs[j].band;
                double a, b;
                if (uniform(&w->rng, cfg->rcv_code_bias_m, &a)) {
                    rc = GC_ERR_ARG;
                    break;
                }
                rc = rcv_bias_put(&w->rcv_code_bias, &w->n_rcv_code_bias, &w->cap_rcv_code_bias, sys, band, a);
                if (rc == GC_OK && uniform(&w->rng, cfg->rcv_phase_bias_m, &b)) rc = GC_ERR_ARG;
                if (rc == GC_OK)
                    rc = rcv_bias_put(&w->rcv_phase_bias, &w->n_rcv_phase_bias, &w->cap_rcv_phase_bias, sys, band, b);
            }
        }
    }
    if (rc == GC_OK && cfg->receiver_seed != 0) {
        cp_stdrng_seed_from_u64(&w->rng, cfg->seed ^ (cfg->receiver_seed * UINT64_C(0x9E3779B97F4A7C15)));
        for (size_t i = 0; i < w->n_rcv_code_bias && rc == GC_OK; i++)
            if (uniform(&w->rng, cfg->rcv_code_bias_m, &w->rcv_code_bias[i].v)) rc = GC_ERR_ARG;
        for (size_t i = 0; i < w->n_rcv_phase_bias && rc == GC_OK; i++)
            if (uniform(&w->rng, cfg->rcv_phase_bias_m, &w->rcv_phase_bias[i].v)) rc = GC_ERR_ARG;
    }
    if (rc != GC_OK) ge_sim_world_free(w);
    return rc;
}

int ge_sim_extend_nav(ge_sim_world *w, ge_epoch t, size_t *added)
{
    if (!w || !added) return GC_ERR_NULL;
    *added = 0;
    for (size_t i = 0; i < w->n_sats; i++) {
        ge_sim_sat *ss = &w->sats[i];
        gc_sat sat = ss->sat;
        ge_sim_elements el = ss->el;
        uint32_t first_iode = ss->first_iode;
        for (;;) {
            ge_epoch last = ss->has_last_toe ? ss->last_toe : w->cfg.start;
            ge_ephemeris e;
            if (sat.sys == GC_GLONASS) {
                if (ge_epoch_diff(last, t) > 1800.0) break;
                ge_epoch t_next = ge_epoch_add_secs(last, 1800.0);
                double tb = round(ge_epoch_to_glonass_tod(t_next, nullptr) / 900.0) * 900.0;
                ge_epoch toe = ge_epoch_from_glonass_tod(tb, t_next, nullptr);
                ge_glo_eph g = ge_sim_elements_glonass_at(&el, sat, toe);
                if (ss->has_glo_truth) {
                    double x[6];
                    ge_glo_integrate(&ss->glo_truth, toe, x);
                    memcpy(g.pos, x, 3 * sizeof *x);
                    memcpy(g.vel, x + 3, 3 * sizeof *x);
                    ss->glo_truth = g;
                }
                e = quantize_glo(&g, toe);
            } else {
                if (ge_epoch_diff(last, t) > 3.0 * 3600.0) break;
                ge_epoch t_next = ge_epoch_add_secs(last, 7200.0);
                ge_epoch toe = kep_toe(sat.sys, t_next);
                int64_t kk = gc_f64_as_i64(round(ge_epoch_diff(toe, w->cfg.start) / 7200.0));
                uint32_t k = (uint32_t)(kk > 0 ? kk : 0);
                ge_kepler_eph ke = ge_sim_elements_at_toe(&el, sat, toe, first_iode + k);
                e = quantize_kep(&ke, toe);
            }
            ss->has_last_toe = true;
            ss->last_toe = ge_eph_toe(&e);
            bool a;
            int rc = ge_nav_store_insert(&w->nav, &e, &a);
            if (rc) return rc;
            (*added)++;
        }
    }
    return GC_OK;
}

/* ---- Vérité ------------------------------------------------------------------------------------- */
int ge_sim_truth_state(const ge_sim_world *w, gc_sat sat, ge_epoch t_tx, ge_sat_state *out)
{
    if (!w || !out) return GC_ERR_NULL;
    const ge_sim_sat *ss = sim_sat_c(w, sat);
    ge_sat_state st;
    if (ss && ss->has_glo_truth) {
        ge_ephemeris e;
        memset(&e, 0, sizeof e);
        e.glonass = true;
        e.g = ss->glo_truth;
        st = ge_eph_state(&e, t_tx);
        st.clk -= 2.0 * ge_dot(st.pos, st.vel) / (GC_C * GC_C);
    } else {
        const ge_ephemeris *e = ge_nav_store_select(&w->nav, sat, t_tx);
        if (!e) return GC_NONE;
        st = ge_eph_state(e, t_tx);
    }
    const ge_ssr_sat *s = ge_ssr_store_sat(&w->ssr, sat);
    if (!s || !s->orbit.has || !s->clock.has) return GC_NONE;
    const gc_orbit_corr *o = &s->orbit.v;
    double ea[3], ec[3], er[3], c[3];
    ge_unit(st.vel, ea);
    ge_cross(st.pos, st.vel, c);
    ge_unit(c, ec);
    ge_cross(ea, ec, er);
    double dt = ge_epoch_diff(t_tx, s->orbit.s.t0);
    double d[3] = {o->radial + o->dot_radial * dt, o->along + o->dot_along * dt, o->cross + o->dot_cross * dt};
    for (int k = 0; k < 3; k++) st.pos[k] -= er[k] * d[0] + ea[k] * d[1] + ec[k] * d[2];
    double dtc = ge_epoch_diff(t_tx, s->clock.s.t0);
    st.clk += (s->clock.v.c0 + s->clock.v.c1 * dtc) / GC_C;
    *out = st;
    return GC_OK;
}

void ge_sim_truth_position(const ge_sim_world *w, ge_epoch t, double out[3])
{
    const ge_sim_config *c = &w->cfg;
    double base[3], d[3];
    ge_geodetic_to_ecef(c->marker, base);
    switch (c->motion.kind) {
    case GE_MOTION_CIRCLE: {
        double a = GE_TAU * ge_epoch_diff(t, c->start) / c->motion.period_s;
        double r = c->motion.radius_m;
        double e[3] = {r * cos(a) - r, r * sin(a), 0.0};
        ge_geodetic_from_enu(&c->marker, e, d);
        ge_add(base, d, out);
        return;
    }
    case GE_MOTION_STEP:
        if (ge_epoch_diff(t, c->start) >= c->motion.at_s) {
            ge_geodetic_from_enu(&c->marker, c->motion.enu, d);
            ge_add(base, d, out);
            return;
        }
        memcpy(out, base, sizeof base);
        return;
    case GE_MOTION_LINE: {
        double s = c->motion.speed_mps * ge_epoch_diff(t, c->start), L = c->motion.length_m;
        if (L > 0.0) {
            s = ge_rem_euclid_f(s, 2.0 * L);
            if (s > L) s = 2.0 * L - s;
        }
        const double A = GE_RE_WGS84, E2 = 6.6943799901413e-3;
        ge_geodetic g = c->marker;
        double wv = sqrt(1.0 - E2 * cp_powi(sin(g.lat), 2));
        double rm = A * (1.0 - E2) / (wv * wv * wv), rn = A / wv;
        ge_geodetic p = {g.lat + s * cos(c->motion.azimuth) / (rm + g.h),
                         g.lon + s * sin(c->motion.azimuth) / ((rn + g.h) * cos(g.lat)), g.h};
        ge_geodetic_to_ecef(p, out);
        return;
    }
    default: memcpy(out, base, sizeof base); return;
    }
}

static double receiver_clock(const ge_sim_world *w, ge_epoch t)
{
    return w->cfg.clk_rcv_s + w->cfg.clk_rcv_drift * ge_epoch_diff(t, w->cfg.start);
}

double ge_sim_truth_zwd(const ge_sim_world *w, ge_epoch t)
{
    return w->cfg.zwd_m + w->cfg.zwd_amplitude * sin(GE_TAU * ge_epoch_diff(t, w->cfg.start) / 21600.0);
}

double ge_sim_truth_vtec(const ge_sim_world *w, ge_epoch t, double lon_pp)
{
    double tow;
    ge_epoch_to_gps(t, nullptr, &tow);
    double sod = ge_rem_euclid_f(tow, 86400.0);
    double lt = ge_rem_euclid_f(sod + ge_deg(lon_pp) * 240.0, 86400.0);
    return w->cfg.vtec_tecu + w->cfg.vtec_amplitude * cos(GE_TAU * (lt - 50400.0) / 86400.0);
}

void ge_sim_truth_sat_bias(const ge_sim_world *w, gc_sat sat, gc_signal sig, double *code, double *phase)
{
    double c = 0.0, p = 0.0;
    for (size_t i = 0; i < w->n_sat_code_bias; i++)
        if (sat_eq(w->sat_code_bias[i].sat, sat) && gc_signal_eq(w->sat_code_bias[i].sig, sig)) c = w->sat_code_bias[i].v;
    for (size_t i = 0; i < w->n_sat_phase_bias; i++)
        if (sat_eq(w->sat_phase_bias[i].sat, sat) && gc_signal_eq(w->sat_phase_bias[i].sig, sig))
            p = w->sat_phase_bias[i].v;
    if (code) *code = c;
    if (phase) *phase = p;
}

static double rcv_bias(const ge_sim_rcv_bias *v, size_t n, gc_constellation sys, uint8_t band)
{
    for (size_t i = 0; i < n; i++)
        if (v[i].sys == sys && v[i].band == band) return v[i].v;
    return 0.0;
}

/* ---- Fournisseurs ------------------------------------------------------------------------------ */
static int tp_state(const void *ctx, gc_sat sat, ge_epoch t, ge_sat_state *out)
{
    return ge_sim_truth_state(ctx, sat, t, out);
}
static int tp_code(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    return ge_ssr_code_bias(&((const ge_sim_world *)ctx)->ssr, sat, sig, t, out);
}
static int tp_phase(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *bias, bool *integer)
{
    const gc_phase_bias *b;
    int rc = ge_ssr_phase_bias(&((const ge_sim_world *)ctx)->ssr, sat, sig, t, &b);
    if (rc) return rc;
    *bias = b->bias;
    *integer = b->integer_indicator;
    return GC_OK;
}
static int tp_glo(const void *ctx, gc_sat sat, int8_t *out)
{
    return ge_nav_store_glo_channel(&((const ge_sim_world *)ctx)->nav, sat, out);
}
static const ge_sat_provider_vt TRUTH_VT = {tp_state, tp_code, tp_phase, nullptr, nullptr, tp_glo, "v\xc3\xa9rit\xc3\xa9"};

ge_sat_provider ge_sim_provider(const ge_sim_world *w)
{
    ge_sat_provider p;
    memset(&p, 0, sizeof p);
    p.kind = GE_PROVIDER_CUSTOM;
    p.vt = &TRUTH_VT;
    p.ctx = w;
    return p;
}

ge_sat_provider ge_sim_ssr_provider(const ge_sim_world *w)
{
    ge_sat_provider p;
    memset(&p, 0, sizeof p);
    p.kind = GE_PROVIDER_SSR;
    p.nav = &w->nav;
    p.ssr = &w->ssr;
    p.fallback_broadcast = false;
    return p;
}

/* ---- Époques -------------------------------------------------------------------------------------- */
static ge_sim_arc *arc_find(ge_sim_world *w, gc_sat sat, uint8_t band)
{
    for (size_t i = 0; i < w->n_arcs; i++)
        if (sat_eq(w->arcs[i].sat, sat) && w->arcs[i].band == band) return &w->arcs[i];
    return nullptr;
}

static bool sat_has_arc(const ge_sim_world *w, gc_sat sat)
{
    for (size_t i = 0; i < w->n_arcs; i++)
        if (sat_eq(w->arcs[i].sat, sat)) return true;
    return false;
}

static void drop_arcs(ge_sim_world *w, gc_sat sat)
{
    size_t k = 0;
    for (size_t i = 0; i < w->n_arcs; i++)
        if (!sat_eq(w->arcs[i].sat, sat)) w->arcs[k++] = w->arcs[i];
    w->n_arcs = k;
    k = 0;
    for (size_t i = 0; i < w->n_windup; i++)
        if (!sat_eq(w->windup[i].sat, sat)) w->windup[k++] = w->windup[i];
    w->n_windup = k;
}

static int epoch_gen(ge_sim_world *w, ge_epoch t_obs, bool inject_slip, bool with_truth, ge_epoch_obs *obs,
                     ge_epoch_truth *truth)
{
    const ge_sim_config *cfg = &w->cfg;
    memset(obs, 0, sizeof *obs);
    ge_epoch_truth tr;
    memset(&tr, 0, sizeof tr);
    double dt_r = receiver_clock(w, t_obs);
    ge_epoch t_r = ge_epoch_add_secs(t_obs, -dt_r);
    double marker[3], tide[3] = {0.0, 0.0, 0.0}, arp[3], r_ant[3], sun[3];
    ge_sim_truth_position(w, t_r, marker);
    ge_geodetic geo = ge_geodetic_from_ecef(marker);
    if (cfg->tides) ge_solid_tide(marker, t_r, tide);
    ge_geodetic_from_enu(&geo, cfg->arp_offset_enu, arp);
    ge_add(marker, tide, r_ant);
    ge_add(r_ant, arp, r_ant);
    ge_sun_moon_ecef(t_r, sun, nullptr);
    double zhd, zwd;
    if (cfg->has_atmosphere) {
        ge_atmosphere_zenith(&cfg->atmosphere, t_obs, &geo, &zhd, &zwd);
    } else {
        ge_saastamoinen_zenith(&geo, 0.7, &zhd, nullptr);
        zwd = ge_sim_truth_zwd(w, t_r);
    }
    double doy = ge_day_of_year(t_r);
    double mask = ge_rad(cfg->elevation_mask_deg);
    size_t total = 0;
    (void)ge_nav_store_sats(&w->nav, nullptr, 0, &total);
    gc_sat *sats = malloc((total + 1) * sizeof *sats);
    if (!sats) return GC_ERR_NOMEM;
    size_t ns = ge_nav_store_sats(&w->nav, sats, total, &total);
    int rc = GC_OK;
    bool has_target = false;
    gc_sat target = {GC_GPS, 0};
    if (inject_slip) {
        gc_sat *v = malloc((ns + 1) * sizeof *v);
        if (!v) {
            free(sats);
            return GC_ERR_NOMEM;
        }
        size_t nv = 0;
        for (size_t i = 0; i < ns; i++)
            if (sat_has_arc(w, sats[i])) v[nv++] = sats[i];
        size_t idx;
        if (cp_rng_choose_index(&w->rng, nv, &idx) == GC_OK) {
            has_target = true;
            target = v[idx];
        }
        free(v);
    }
    tr.t = t_obs;
    memcpy(tr.pos, marker, sizeof marker);
    tr.clock_s = dt_r;
    tr.zhd = zhd;
    tr.zwd = zwd;
    if (with_truth) {
        tr.sats = calloc(ns + 1, sizeof *tr.sats);
        if (!tr.sats) {
            free(sats);
            return GC_ERR_NOMEM;
        }
    }
    obs->t = t_obs;
    obs->station_id = 1;
    for (size_t q = 0; q < ns && rc == GC_OK; q++) {
        gc_sat sat = sats[q];
        double tau = 0.075, rho = 0.0, sat_rot[3] = {0.0, 0.0, 0.0};
        bool has_state = false;
        ge_sat_state state;
        ge_epoch t_tx = t_r;
        for (int it = 0; it < 4; it++) {
            t_tx = ge_epoch_add_secs(t_r, -tau);
            ge_sat_state s;
            if (ge_sim_truth_state(w, sat, t_tx, &s) != GC_OK) break;
            double sr[3];
            double r = ge_geometric_range(r_ant, s.pos, nullptr, sr);
            rho = r;
            memcpy(sat_rot, sr, sizeof sr);
            tau = r / GC_C;
            state = s;
            has_state = true;
        }
        if (!has_state) continue;
        double az, el;
        ge_azimuth_elevation(&geo, r_ant, sat_rot, &az, &el);
        if (el < mask) {
            drop_arcs(w, sat);
            continue;
        }
        double mh, mw, trop, stec, vtec;
        ge_niell_mapping(&geo, el, doy, &mh, &mw);
        if (cfg->has_atmosphere) {
            const ge_atmosphere *atm = &cfg->atmosphere;
            double sat_ref[3];
            memcpy(sat_ref, sat_rot, sizeof sat_ref);
            if (atm->iono.rays == GE_IONO_RAYS_PARALLEL) {
                ge_sat_state s0;
                if (ge_sim_truth_state(w, sat, t_obs, &s0) == GC_OK) memcpy(sat_ref, s0.pos, sizeof sat_ref);
            }
            ge_iono_sample is = ge_atmosphere_iono(atm, t_obs, &geo, az, el, sat_ref);
            trop = zhd * mh + zwd * mw + ge_atmosphere_tropo_gradient(atm, az, el);
            stec = is.stec;
            vtec = is.vtec;
        } else {
            double lon_pp, mf;
            ge_pierce_point(&geo, az, el, 450.0, nullptr, &lon_pp, &mf);
            vtec = ge_sim_truth_vtec(w, t_r, lon_pp);
            trop = zhd * mh + zwd * mw;
            stec = vtec * mf;
        }
        double wu = 0.0;
        if (cfg->windup) {
            ge_sim_windup *wp = nullptr;
            for (size_t i = 0; i < w->n_windup; i++)
                if (sat_eq(w->windup[i].sat, sat)) wp = &w->windup[i];
            wu = ge_phase_windup(r_ant, &geo, state.pos, sun, wp != nullptr, wp ? wp->w : 0.0);
            if (wp)
                wp->w = wu;
            else if (grow((void **)&w->windup, &w->cap_windup, w->n_windup + 1, sizeof *w->windup))
                w->windup[w->n_windup++] = (ge_sim_windup){sat, wu};
            else
                rc = GC_ERR_NOMEM;
        }
        double common = rho + GC_C * dt_r - GC_C * state.clk + trop;
        const ge_sim_signals *sl = nullptr;
        for (size_t i = 0; i < cfg->n_signals && !sl; i++)
            if (cfg->signals[i].sys == sat.sys) sl = &cfg->signals[i];
        double k_el = sqrt((1.0 + 1.0 / cp_powi(sin(el), 2)) / 2.0);
        int8_t ch = 0;
        bool has_ch = ge_nav_store_glo_channel(&w->nav, sat, &ch) == GC_OK;
        ge_sat_obs so;
        memset(&so, 0, sizeof so);
        so.sat = sat;
        so.has_glo_channel = has_ch;
        so.glo_channel = ch;
        ge_sat_truth st;
        memset(&st, 0, sizeof st);
        if (with_truth && sl) {
            st.ambiguities = calloc(sl->n + 1, sizeof *st.ambiguities);
            if (!st.ambiguities) rc = GC_ERR_NOMEM;
        }
        bool slip = has_target && sat_eq(target, sat);
        for (size_t j = 0; sl && j < sl->n && rc == GC_OK; j++) {
            gc_signal sig = sl->sigs[j];
            double f;
            if (gc_frequency(sat.sys, sig.band, has_ch, ch, &f) != GC_OK) continue;
            double lambda = GC_C / f;
            double iono = ge_iono_delay_m(stec, f);
            double sc, sp;
            ge_sim_truth_sat_bias(w, sat, sig, &sc, &sp);
            double bc = sc + rcv_bias(w->rcv_code_bias, w->n_rcv_code_bias, sat.sys, sig.band);
            double bp = sp + rcv_bias(w->rcv_phase_bias, w->n_rcv_phase_bias, sat.sys, sig.band);
            uint64_t interval_ms = gc_f64_as_u64(cfg->interval_s * 1e3);
            ge_sim_arc *arc = arc_find(w, sat, sig.band);
            if (!arc) {
                int64_t n0;
                if (cp_rng_range_i64(&w->rng, -3000, 3000, &n0)) {
                    rc = GC_ERR_ARG;
                    break;
                }
                if (!grow((void **)&w->arcs, &w->cap_arcs, w->n_arcs + 1, sizeof *w->arcs)) {
                    rc = GC_ERR_NOMEM;
                    break;
                }
                w->arcs[w->n_arcs] = (ge_sim_arc){sat, sig.band, n0, 0};
                arc = &w->arcs[w->n_arcs++];
            }
            if (slip) {
                int64_t dn;
                bool sgn;
                if (cp_rng_range_i64(&w->rng, 1, 50, &dn) || cp_rng_gen_bool(&w->rng, 0.5, &sgn)) {
                    rc = GC_ERR_ARG;
                    break;
                }
                arc->n = gc_wrap_add(arc->n, sgn ? dn : -dn);
                arc->lock_ms = 0;
            } else {
                arc->lock_ms += interval_ms;
            }
            double code = common + iono + bc + cfg->noise_code * k_el * cp_rng_standard_normal(&w->rng);
            double phase_m = common - iono + lambda * ((double)arc->n + wu) + bp +
                             cfg->noise_phase * k_el * cp_rng_standard_normal(&w->rng);
            if (with_truth) st.ambiguities[st.n_ambiguities++] = (ge_sig_ambiguity){sig, arc->n};
            ge_obs_signal x;
            memset(&x, 0, sizeof x);
            x.sig = sig;
            x.has_code = true;
            x.code = code;
            x.has_phase = true;
            x.phase = phase_m / lambda;
            x.has_cnr = true;
            x.cnr = 45.0;
            x.has_lock = true;
            x.lock_ms = arc->lock_ms;
            if (ge_sat_obs_push(&so, &x) != GC_OK) rc = GC_ERR_NOMEM;
        }
        if (rc == GC_OK && slip) {
            if (grow((void **)&w->injected_slips, &w->cap_injected_slips, w->n_injected_slips + 1,
                     sizeof *w->injected_slips))
                w->injected_slips[w->n_injected_slips++] = (ge_sim_slip){t_obs, sat};
            else
                rc = GC_ERR_NOMEM;
        }
        if (rc == GC_OK && with_truth) {
            double orbit = 0.0;
            const ge_ephemeris *e = ge_nav_store_select(&w->nav, sat, t_tx);
            if (e) {
                ge_sat_state bs = ge_eph_state(e, t_tx);
                orbit = rho - ge_geometric_range(r_ant, bs.pos, nullptr, nullptr);
            }
            st.sat = sat;
            st.az = az;
            st.el = el;
            st.stec = stec;
            st.vtec = vtec;
            st.tropo = trop;
            st.range = rho;
            st.sat_clock = GC_C * state.clk;
            st.orbit = orbit;
            st.windup = wu;
            tr.sats[tr.n_sats++] = st;
            st.ambiguities = nullptr;
        }
        free(st.ambiguities);
        if (rc == GC_OK && ge_epoch_obs_push(obs, &so) != GC_OK) rc = GC_ERR_NOMEM;
        ge_sat_obs_free(&so);
    }
    free(sats);
    if (rc != GC_OK) {
        ge_epoch_obs_free(obs);
        ge_epoch_truth_free(&tr);
        return rc;
    }
    if (truth)
        *truth = tr;
    else
        ge_epoch_truth_free(&tr);
    return GC_OK;
}

int ge_sim_next_epoch(ge_sim_world *w, ge_epoch t_obs, ge_epoch_obs *out, ge_epoch_truth *truth)
{
    if (!w || !out) return GC_ERR_NULL;
    return epoch_gen(w, t_obs, false, truth != nullptr, out, truth);
}

int ge_sim_generate(ge_sim_world *w, ge_epoch_obs **epochs, ge_epoch_truth **truths, size_t *n_out)
{
    if (!w || !epochs || !n_out) return GC_ERR_NULL;
    *epochs = nullptr;
    *n_out = 0;
    if (truths) *truths = nullptr;
    size_t n = (size_t)gc_f64_as_u64(floor(w->cfg.duration_s / w->cfg.interval_s)) + 1;
    if (n == 0) n = SIZE_MAX;
    ge_epoch_obs *e = calloc(n < 1000000 ? n : 1, sizeof *e);
    ge_epoch_truth *t = truths ? calloc(n < 1000000 ? n : 1, sizeof *t) : nullptr;
    if (!e || (truths && !t) || n >= 1000000) {
        free(e);
        free(t);
        return GC_ERR_NOMEM;
    }
    bool has_next = w->cfg.has_slip_every;
    ge_epoch next_slip = has_next ? ge_epoch_add_secs(w->cfg.start, w->cfg.slip_every_s) : w->cfg.start;
    int rc = GC_OK;
    size_t k = 0;
    for (; k < n; k++) {
        ge_epoch t_obs = ge_epoch_add_secs(w->cfg.start, (double)k * w->cfg.interval_s);
        bool inject = false;
        if (has_next && ge_epoch_diff(t_obs, next_slip) >= 0.0) {
            next_slip = ge_epoch_add_secs(next_slip, w->cfg.slip_every_s);
            inject = true;
        }
        rc = epoch_gen(w, t_obs, inject, truths != nullptr, &e[k], t ? &t[k] : nullptr);
        if (rc != GC_OK) break;
    }
    if (rc != GC_OK) {
        for (size_t i = 0; i < k; i++) {
            ge_epoch_obs_free(&e[i]);
            if (t) ge_epoch_truth_free(&t[i]);
        }
        free(e);
        free(t);
        return rc;
    }
    *epochs = e;
    if (truths) *truths = t;
    *n_out = n;
    return GC_OK;
}

int ge_sim_truth_ssr_messages(const ge_sim_world *w, ge_epoch t, const ge_combine_config *cfg, uint8_t iod_ssr,
                              ge_ssr_messages *out)
{
    if (!w || !cfg || !out) return GC_ERR_NULL;
    size_t total = 0;
    (void)ge_nav_store_sats(&w->nav, nullptr, 0, &total);
    gc_sat *sats = malloc((total + 1) * sizeof *sats);
    ge_combined_sat *cs = calloc(total + 1, sizeof *cs);
    if (!sats || !cs) {
        free(sats);
        free(cs);
        return GC_ERR_NOMEM;
    }
    size_t ns = ge_nav_store_sats(&w->nav, sats, total, &total), n = 0;
    ge_epoch t2 = ge_epoch_add_secs(t, GE_RATE_DT);
    for (size_t i = 0; i < ns; i++) {
        ge_sat_state a, b;
        if (ge_sim_truth_state(w, sats[i], t, &a) != GC_OK || ge_sim_truth_state(w, sats[i], t2, &b) != GC_OK) continue;
        ge_combined_sat *c = &cs[n++];
        c->sat = sats[i];
        memcpy(c->pos, a.pos, sizeof c->pos);
        c->clk = a.clk;
        memcpy(c->pos2, b.pos, sizeof c->pos2);
        c->clk2 = b.clk;
        c->n_providers = 1;
        c->iode = a.iode;
    }
    free(sats);
    ge_combine_result res = {t, cs, n, nullptr, 0};
    ge_provider_input in = {"v\xc3\xa9rit\xc3\xa9", 7, &w->ssr, 1.0};
    ge_combine_config c2 = *cfg;
    c2.has_phase_bias_from = true;
    c2.phase_bias_from = 0;
    ge_code_biases code;
    ge_phase_entries phase;
    int rc = ge_combine_biases(t, &in, 1, &c2, 1.0, &code, &phase);
    if (rc == GC_OK) {
        rc = ge_combine_to_messages(&res, &w->nav, &code, &phase, &c2, iod_ssr, out);
        ge_code_biases_free(&code);
        ge_phase_entries_free(&phase);
    }
    free(cs);
    return rc;
}
