/* Cœur réseau : port de crates/gnss-engine/src/netrtk.rs (lot 2d). */
#include "gnss_engine/ge_netrtk.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ge_rsx.h"
#include "ge_text.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_baseline.h"
#include "gnss_engine/ge_lambda.h"

#define SAT_RANGE_M 2.2e7
#define DD_FIXED_VAR 1e-4
#define AMB_SIGMA0 1.0e3

#define TRY(x)                                                                                 \
    do {                                                                                       \
        int rc_ = (x);                                                                         \
        if (rc_ != GC_OK) {                                                                    \
            rc = rc_;                                                                          \
            goto fin;                                                                          \
        }                                                                                      \
    } while (0)

static bool grow(void **p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return true;
    size_t nc = *cap ? *cap : 8;
    while (nc < need) nc *= 2;
    void *q = realloc(*p, nc * elem);
    if (!q) return false;
    *p = q;
    *cap = nc;
    return true;
}

static int sat_cmp(gc_sat a, gc_sat b) { return gc_sat_cmp(a, b); }
static bool sat_eq(gc_sat a, gc_sat b) { return a.sys == b.sys && a.prn == b.prn; }

/* ---- Réglages ------------------------------------------------------------------------------ */
void ge_net_config_default(ge_net_config *c)
{
    memset(c, 0, sizeof *c);
    c->systems[0] = GC_GPS;
    c->systems[1] = GC_GALILEO;
    c->n_systems = 2;
    ge_ar_config_default(&c->wl);
    c->wl.min_amb = 1;
    c->wl.max_var_cycles2 = 0.25;
    c->wl.max_exclusions = 2;
    c->wl.systems[0] = GC_GPS;
    c->wl.systems[1] = GC_GALILEO;
    c->wl.n_systems = 2;
    ge_ar_config_default(&c->nl);
    c->nl.min_amb = 3;
    c->nl.min_arc_epochs = 4;
    c->nl.min_elevation_deg = 15.0;
    c->nl.max_exclusions = 1;
    c->nl.hold = true;
    c->nl.hold_min_epochs = 3;
    c->nl.hold_sigma_cycles = 0.001;
    c->nl.systems[0] = GC_GPS;
    c->nl.systems[1] = GC_GALILEO;
    c->nl.n_systems = 2;
    c->elevation_mask_deg = 10.0;
    c->max_link_km = 100.0;
    c->sigma_phase_m = 0.003;
    c->sigma_code_m = 0.3;
    c->orbit_sigma_m = 1.0;
    c->corr_time_s = 30.0;
    c->wl_min_epochs = 6;
    c->wl_min_span_s = 120.0;
    c->nl_min_span_s = 90.0;
    c->nl_hold_span_s = 60.0;
    c->wl_monitor = true;
    c->zwd_sigma_m = 0.10;
    c->zwd_diff_sigma_m = 0.01;
    c->zwd_diff_per_m = 0.5e-6;
    c->zwd_diff_per_height_m = 2.0e-5;
    c->zwd_walk = 1.0e-4;
    c->gf_slip_m = 0.05;
    c->gf_slip_rate = 5.0e-4;
    c->max_gap_s = 120.0;
    c->nl_release_m = 0.03;
    c->l2_by_tracking = true;
}

bool ge_l2_code_has(ge_l2_code c, uint32_t attr)
{
    return c == GE_L2_PY ? attr == 'W' : (attr == 'L' || attr == 'S' || attr == 'X');
}

static bool any_phase(const ge_sat_obs *s, uint8_t band, bool has_code, ge_l2_code code)
{
    for (size_t i = 0; i < s->n_signals; i++) {
        const ge_obs_signal *x = &s->signals[i];
        if (x->has_phase && x->sig.band == band && (!has_code || ge_l2_code_has(code, x->sig.attr))) return true;
    }
    return false;
}

void ge_l2_tracked_add(ge_l2_tracked *t, const ge_epoch_obs *obs)
{
    for (size_t i = 0; i < obs->n_sats; i++) {
        const ge_sat_obs *s = &obs->sats[i];
        if (s->sat.sys != GC_GPS) continue;
        if (any_phase(s, 1, false, GE_L2_PY)) {
            t->l1 += 1;
            t->py += any_phase(s, 2, true, GE_L2_PY);
            t->civil += any_phase(s, 2, true, GE_L2_CIVIL);
        }
    }
}

void ge_net_station_new(ge_net_station *s, const char *name, size_t n, const double marker[3])
{
    memset(s, 0, sizeof *s);
    s->name = name;
    s->name_len = n;
    memcpy(s->marker, marker, sizeof s->marker);
    s->receiver = "";
}

/* ---- Validation des entiers ----------------------------------------------------------------- */
void ge_integer_fix_free(ge_integer_fix *f)
{
    if (!f) return;
    free(f->fixed);
    free(f->excluded);
    f->fixed = nullptr;
    f->excluded = nullptr;
    f->n_fixed = f->n_excluded = 0;
}

static int sym(cp_mat *m)
{
    cp_mat t = {0};
    int rc = cp_mat_transpose(&t, m);
    if (rc == GC_OK) rc = cp_mat_add(m, m, &t);
    if (rc == GC_OK) rc = cp_mat_scale(m, m, 0.5);
    cp_mat_free(&t);
    return rc;
}

/* `validate_block` : GC_OK, GC_ERR_DOMAIN (*rf), autre code d'erreur. */
static int validate_block(const double *a, size_t k, const cp_mat *q, const ge_ar_config *cfg, size_t min_amb,
                          ge_integer_fix *out, ge_ar_refusal *rf)
{
    int rc = GC_OK;
    ge_decorrelated dec = {0};
    bool has_dec = false, has_s = false;
    ge_lambda_search s = {0};
    cp_mat gb = {0}, q_tol = {0}, eye = {0}, gq = {0}, gbt = {0}, ch = {0}, rm = {0}, rs = {0}, qgt = {0}, gqg = {0},
           chol = {0}, sol = {0}, corr = {0}, qgtt = {0}, t = {0};
    double *resid = nullptr;
    *out = (ge_integer_fix){0};
    int r = ge_decorrelate(&dec, a, k, q);
    if (r == GC_NONE) {
        *rf = (ge_ar_refusal){.kind = GE_AR_NUMERICAL};
        rc = GC_ERR_DOMAIN;
        goto fin;
    }
    TRY(r);
    has_dec = true;
    size_t last_start = k - min_amb, start;
    r = ge_decorrelated_partial_start(&dec, cfg->min_success_rate, &start);
    if (r != GC_OK || start > last_start) {
        if (r != GC_OK && r != GC_NONE) TRY(r);
        *rf = (ge_ar_refusal){.kind = GE_AR_SUCCESS_RATE, .p = ge_decorrelated_success_rate(&dec, last_start),
                              .min = cfg->min_success_rate, .n = min_amb};
        rc = GC_ERR_DOMAIN;
        goto fin;
    }
    size_t kb = k - start;
    double success_rate = ge_decorrelated_success_rate(&dec, start);
    TRY(ge_decorrelated_search(&dec, start, 2, cfg->max_search_iter, &s));
    has_s = true;
    if (!s.complete) {
        *rf = (ge_ar_refusal){.kind = GE_AR_SEARCH_INCOMPLETE};
        rc = GC_ERR_DOMAIN;
        goto fin;
    }
    if (s.n_cands < 2) {
        *rf = (ge_ar_refusal){.kind = GE_AR_SINGLE_CANDIDATE};
        rc = GC_ERR_DOMAIN;
        goto fin;
    }
    double ratio = s.dists[1] / fmax(s.dists[0], 1e-12);
    resid = malloc((kb ? kb : 1) * sizeof *resid);
    if (!resid) TRY(GC_ERR_NOMEM);
    for (size_t i = 0; i < kb; i++) resid[i] = dec.zhat[start + i] - s.cands[i];
    TRY(ge_decorrelated_rows_of(&dec, start, &gb));
    double tol2 = cp_powi(cfg->consistency_tolerance_cycles, 2);
    TRY(cp_mat_identity(&eye, k, k));
    TRY(cp_mat_scale(&eye, &eye, tol2));
    TRY(cp_mat_add(&q_tol, q, &eye));
    if (cfg->consistency_alpha > 0.0) {
        double threshold = ge_chi2_quantile(kb, 1.0 - cfg->consistency_alpha);
        TRY(cp_mat_mul(&gq, &gb, &q_tol));
        TRY(cp_mat_transpose(&gbt, &gb));
        TRY(cp_mat_mul(&gq, &gq, &gbt));
        TRY(sym(&gq));
        double distance = 0.0;
        r = cp_cholesky(&ch, &gq);
        if (r == GC_OK) {
            TRY(cp_mat_from_col_slice(&rm, kb, 1, resid));
            TRY(cp_cholesky_solve(&rs, &ch, &rm));
            distance = cp_dot(resid, 1, rs.data, 1, kb);
        } else if (r == GC_NONE) {
            distance = s.dists[0];
        } else
            TRY(r);
        if (distance > threshold) {
            *rf = (ge_ar_refusal){.kind = GE_AR_INCONSISTENT, .ratio = distance, .threshold = threshold, .n = kb};
            rc = GC_ERR_DOMAIN;
            goto fin;
        }
    }
    if (ratio < cfg->ratio_threshold) {
        *rf = (ge_ar_refusal){.kind = GE_AR_RATIO, .ratio = ratio, .threshold = cfg->ratio_threshold};
        rc = GC_ERR_DOMAIN;
        goto fin;
    }
    TRY(cp_mat_transpose(&gbt, &gb));
    TRY(cp_mat_mul(&qgt, q, &gbt));
    TRY(cp_mat_mul(&gqg, &gb, &qgt));
    TRY(sym(&gqg));
    r = cp_cholesky(&chol, &gqg);
    if (r == GC_NONE) {
        *rf = (ge_ar_refusal){.kind = GE_AR_NUMERICAL};
        rc = GC_ERR_DOMAIN;
        goto fin;
    }
    TRY(r);
    TRY(cp_mat_from_col_slice(&rm, kb, 1, resid));
    TRY(cp_cholesky_solve(&sol, &chol, &rm));
    TRY(cp_mat_mul(&corr, &qgt, &sol));
    TRY(cp_mat_transpose(&qgtt, &qgt));
    TRY(cp_cholesky_solve(&t, &chol, &qgtt));
    out->fixed = malloc((k ? k : 1) * sizeof *out->fixed);
    if (!out->fixed) TRY(GC_ERR_NOMEM);
    for (size_t i = 0; i < k; i++) {
        double sum = -0.0;
        for (size_t c = 0; c < kb; c++) sum += CP_AT(&qgt, i, c) * CP_AT(&t, c, i);
        double var = CP_AT(q, i, i) - sum;
        double af = a[i] - corr.data[i];
        if (var < DD_FIXED_VAR && fabs(af - round(af)) < 0.05)
            out->fixed[out->n_fixed++] = (ge_int_fixed){i, gc_f64_as_i64(round(af))};
    }
    out->ratio = ratio;
    out->success_rate = success_rate;
fin:
    if (has_dec) ge_decorrelated_free(&dec);
    if (has_s) ge_lambda_search_free(&s);
    cp_mat *ms[] = {&gb, &q_tol, &eye, &gq, &gbt, &ch, &rm, &rs, &qgt, &gqg, &chol, &sol, &corr, &qgtt, &t};
    for (size_t i = 0; i < sizeof ms / sizeof *ms; i++) cp_mat_free(ms[i]);
    free(resid);
    if (rc != GC_OK) ge_integer_fix_free(out);
    return rc;
}

int ge_validate_integers(const double *a, size_t k, const cp_mat *q, const ge_ar_config *cfg, size_t min_amb,
                         ge_integer_fix *out, ge_ar_refusal *refusal)
{
    if ((!a && k) || !q || !cfg || !out || !refusal) return GC_ERR_NULL;
    if (q->nrows != k || q->ncols != k) return GC_ERR_ARG;
    *out = (ge_integer_fix){0};
    if (min_amb < 1) min_amb = 1;
    size_t *keep = malloc((k ? k : 1) * sizeof *keep), *excl = malloc((k ? k : 1) * sizeof *excl);
    double *ak = malloc((k ? k : 1) * sizeof *ak);
    cp_mat qk = {0};
    int rc = GC_OK;
    if (!keep || !excl || !ak) {
        rc = GC_ERR_NOMEM;
        goto fin;
    }
    size_t nk = k, ne = 0;
    for (size_t i = 0; i < k; i++) keep[i] = i;
    for (;;) {
        if (nk < min_amb) {
            *refusal = (ge_ar_refusal){.kind = GE_AR_TOO_FEW_CANDIDATES, .n = nk, .min_n = min_amb};
            rc = GC_ERR_DOMAIN;
            goto fin;
        }
        for (size_t r = 0; r < nk; r++) ak[r] = a[keep[r]];
        TRY(cp_mat_zeros(&qk, nk, nk));
        for (size_t c = 0; c < nk; c++)
            for (size_t r = 0; r < nk; r++) CP_AT(&qk, r, c) = CP_AT(q, keep[r], keep[c]);
        ge_integer_fix fix;
        ge_ar_refusal rf;
        int r = validate_block(ak, nk, &qk, cfg, min_amb, &fix, &rf);
        if (r == GC_OK) {
            for (size_t i = 0; i < fix.n_fixed; i++) fix.fixed[i].idx = keep[fix.fixed[i].idx];
            fix.excluded = excl;
            fix.n_excluded = ne;
            excl = nullptr;
            *out = fix;
            goto fin;
        }
        if (r != GC_ERR_DOMAIN) {
            rc = r;
            goto fin;
        }
        if ((rf.kind == GE_AR_INCONSISTENT || rf.kind == GE_AR_RATIO) && ne < cfg->max_exclusions && nk > min_amb) {
            double tol2 = cp_powi(cfg->consistency_tolerance_cycles, 2);
            size_t worst = 0;
            double ws = 0.0;
            for (size_t i = 0; i < nk; i++) {
                double sc = fabs(ak[i] - round(ak[i])) / sqrt(CP_AT(&qk, i, i) + tol2);
                if (i == 0 || gc_total_cmp(sc, ws) >= 0) {
                    worst = i;
                    ws = sc;
                }
            }
            excl[ne++] = keep[worst];
            memmove(keep + worst, keep + worst + 1, (nk - worst - 1) * sizeof *keep);
            nk--;
            continue;
        }
        *refusal = rf;
        rc = GC_ERR_DOMAIN;
        goto fin;
    }
fin:
    free(keep);
    free(excl);
    free(ak);
    cp_mat_free(&qk);
    return rc;
}

/* ---- Plans du réseau --------------------------------------------------------------------------- */
static void band_pairs(gc_constellation sys, const uint8_t (**pairs)[2], size_t *n)
{
    static const uint8_t GPS[2][2] = {{1, 2}, {1, 5}}, GAL[2][2] = {{1, 5}, {1, 7}}, BDS[2][2] = {{2, 6}, {2, 7}};
    switch (sys) {
    case GC_GPS:
    case GC_QZSS:
        *pairs = GPS;
        *n = 2;
        return;
    case GC_GALILEO:
        *pairs = GAL;
        *n = 2;
        return;
    case GC_BEIDOU:
        *pairs = BDS;
        *n = 2;
        return;
    default:
        *pairs = nullptr;
        *n = 0;
    }
}

static bool st_bands_empty(const ge_net_station *s)
{
    for (int i = 0; i < GE_NET_MAX_SYS; i++)
        if (s->has_bands[i]) return false;
    return true;
}

void ge_band_plan_of(const ge_net_station *st, size_t n, const gc_constellation *systems, size_t ns, ge_band_plan *out)
{
    memset(out, 0, sizeof *out);
    for (size_t q = 0; q < ns; q++) {
        gc_constellation sys = systems[q];
        if ((int)sys < 0 || sys >= GE_NET_MAX_SYS) continue;
        const uint8_t (*pairs)[2];
        size_t np;
        band_pairs(sys, &pairs, &np);
        for (size_t k = 0; k < np; k++) {
            bool all = true;
            for (size_t i = 0; i < n && all; i++) {
                if (st_bands_empty(&st[i]) || !st[i].has_bands[sys]) continue;
                uint32_t m = st[i].bands[sys];
                if (!(m >> pairs[k][0] & 1) || !(m >> pairs[k][1] & 1)) all = false;
            }
            if (all) {
                out->has[sys] = true;
                out->b1[sys] = pairs[k][0];
                out->b2[sys] = pairs[k][1];
                break;
            }
        }
    }
}

static bool plan_gps_l1l2(const ge_band_plan *p) { return p->has[GC_GPS] && p->b1[GC_GPS] == 1 && p->b2[GC_GPS] == 2; }

static const ge_phase_codes *phase_codes_get(const ge_net_station *s, gc_constellation sys, uint8_t band)
{
    for (size_t i = 0; i < s->n_phase_codes; i++)
        if (s->phase_codes[i].sys == sys && s->phase_codes[i].band == band) return &s->phase_codes[i];
    return nullptr;
}

static bool codes_any(const ge_phase_codes *pc, ge_l2_code code)
{
    for (uint32_t c = 0; c < 128; c++)
        if ((pc->chars[c / 64] >> (c % 64) & 1) && ge_l2_code_has(code, c)) return true;
    return false;
}

static bool any_unreliable(const ge_net_station *st, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (ge_l2w_unreliable(st[i].receiver, st[i].receiver_len)) return true;
    return false;
}

int ge_l2_plan(const ge_net_station *st, size_t n, const ge_band_plan *plan, ge_l2_code *out)
{
    if (!plan_gps_l1l2(plan)) return GC_NONE;
    size_t known = 0;
    bool all_py = true, all_civil = true;
    for (size_t i = 0; i < n; i++) {
        if (st[i].n_phase_codes == 0) continue;
        const ge_phase_codes *pc = phase_codes_get(&st[i], GC_GPS, 2);
        if (!pc) continue;
        known++;
        if (!codes_any(pc, GE_L2_PY)) all_py = false;
        if (!codes_any(pc, GE_L2_CIVIL)) all_civil = false;
    }
    if (known == 0) return GC_NONE;
    if (all_py && !any_unreliable(st, n)) {
        *out = GE_L2_PY;
        return GC_OK;
    }
    if (all_civil) {
        *out = GE_L2_CIVIL;
        return GC_OK;
    }
    return GC_NONE;
}

void ge_l2_station_plan(const ge_net_station *st, size_t n, const ge_band_plan *plan, bool by_tracking, bool *has,
                        ge_l2_code *code)
{
    ge_l2_code net = GE_L2_PY;
    bool has_net = ge_l2_plan(st, n, plan, &net) == GC_OK;
    for (size_t i = 0; i < n; i++) {
        has[i] = has_net;
        code[i] = net;
    }
    if (!by_tracking || !plan_gps_l1l2(plan)) return;
    for (size_t i = 0; i < n; i++) {
        const ge_net_station *s = &st[i];
        const ge_phase_codes *declared = phase_codes_get(s, GC_GPS, 2);
        if (!(s->has_l2_tracked && s->l2_tracked.l1 > 0) || !declared) continue;
        bool unrel = ge_l2w_unreliable(s->receiver, s->receiver_len);
        ge_l2_code first = has_net && net == GE_L2_CIVIL ? GE_L2_CIVIL : GE_L2_PY;
        ge_l2_code other = first == GE_L2_CIVIL ? GE_L2_PY : GE_L2_CIVIL;
        bool uf = codes_any(declared, first) && !(first == GE_L2_PY && unrel);
        bool uo = codes_any(declared, other) && !(other == GE_L2_PY && unrel);
        uint64_t cf = first == GE_L2_PY ? s->l2_tracked.py : s->l2_tracked.civil;
        uint64_t co = other == GE_L2_PY ? s->l2_tracked.py : s->l2_tracked.civil;
        if (uf && uo && 2 * co >= 3 * cf) {
            has[i] = true;
            code[i] = other;
        } else if (uf) {
            has[i] = true;
            code[i] = first;
        } else if (uo) {
            has[i] = true;
            code[i] = other;
        } else {
            has[i] = has_net;
            code[i] = net;
        }
    }
}

/* ---- Réduction ---------------------------------------------------------------------------------- */
typedef struct {
    gc_signal sig;
    double code, phase;
    bool slip, has_lock;
    uint64_t lock_ms;
} sig_red;

typedef struct {
    gc_sat sat;
    double el, map_wet, tropo;
    sig_red *sigs;
    size_t n;
} sat_red;

typedef struct {
    sat_red *sats;
    size_t n;
} station_epoch;

static void station_epoch_free(station_epoch *e)
{
    for (size_t i = 0; i < e->n; i++) free(e->sats[i].sigs);
    free(e->sats);
    e->sats = nullptr;
    e->n = 0;
}

/* `binary_search_by` de la bibliothèque Rust (indice rendu identique avec des doublons). */
static const sat_red *st_sat(const station_epoch *e, gc_sat sat)
{
    size_t size = e->n;
    if (size == 0) return nullptr;
    size_t base = 0;
    while (size > 1) {
        size_t half = size / 2, mid = base + half;
        base = sat_cmp(e->sats[mid].sat, sat) > 0 ? base : mid;
        size -= half;
    }
    return sat_cmp(e->sats[base].sat, sat) == 0 ? &e->sats[base] : nullptr;
}

static bool sys_in(const ge_net_config *cfg, gc_constellation s)
{
    for (size_t i = 0; i < cfg->n_systems; i++)
        if (cfg->systems[i] == s) return true;
    return false;
}

/* Tri stable par satellite (insertion : époques de quelques dizaines de satellites). */
static void sort_sats(sat_red *v, size_t n)
{
    for (size_t i = 1; i < n; i++) {
        sat_red x = v[i];
        size_t j = i;
        while (j > 0 && sat_cmp(v[j - 1].sat, x.sat) > 0) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = x;
    }
}

static int reduce(const ge_net_station *st, const ge_net_config *cfg, const ge_epoch_obs *obs, ge_epoch t_sel,
                  const ge_nav_store *nav, station_epoch *out)
{
    *out = (station_epoch){0};
    ge_geodetic geo = ge_geodetic_from_ecef(st->marker);
    double tide[3], arp[3], r_ant[3], tmp[3];
    ge_solid_tide(st->marker, obs->t, tide);
    ge_add(st->marker, tide, tmp);
    ge_geodetic_from_enu(&geo, st->arp_enu, arp);
    ge_add(tmp, arp, r_ant);
    double zhd, zwd;
    ge_saastamoinen_zenith(&geo, 0.5, &zhd, &zwd);
    double doy = ge_day_of_year(obs->t);
    out->sats = calloc(obs->n_sats ? obs->n_sats : 1, sizeof *out->sats);
    if (!out->sats) return GC_ERR_NOMEM;
    for (size_t i = 0; i < obs->n_sats; i++) {
        const ge_sat_obs *so = &obs->sats[i];
        if (so->sat.sys == GC_GLONASS || !sys_in(cfg, so->sat.sys)) continue;
        const ge_ephemeris *eph = ge_nav_store_select(nav, so->sat, t_sel);
        if (!eph) continue;
        bool has_pr = false;
        double pr = 0.0;
        for (size_t k = 0; k < so->n_signals; k++)
            if (so->signals[k].has_code) {
                pr = so->signals[k].code;
                has_pr = true;
                break;
            }
        if (!has_pr) continue;
        ge_epoch t_tx = ge_epoch_add_secs(obs->t, -(pr / GC_C));
        t_tx = ge_epoch_add_secs(t_tx, -ge_eph_clock(eph, t_tx));
        ge_sat_state state = ge_eph_state(eph, t_tx);
        double e[3], sat_rot[3];
        double rho = ge_geometric_range(r_ant, state.pos, e, sat_rot);
        double az, el;
        ge_azimuth_elevation(&geo, r_ant, sat_rot, &az, &el);
        if (!(isfinite(el) && el > 0.0)) continue;
        double mh, mw;
        ge_niell_mapping(&geo, el, doy, &mh, &mw);
        double tropo = zhd * mh + zwd * mw;
        double model = rho - GC_C * state.clk + tropo;
        sig_red *sigs = malloc((so->n_signals ? so->n_signals : 1) * sizeof *sigs);
        if (!sigs) return GC_ERR_NOMEM;
        size_t ns = 0;
        for (size_t k = 0; k < so->n_signals; k++) {
            const ge_obs_signal *s = &so->signals[k];
            if (!s->has_code || !s->has_phase) continue;
            double f;
            if (gc_frequency(so->sat.sys, s->sig.band, so->has_glo_channel, so->glo_channel, &f) != GC_OK) continue;
            if (s->half_cycle) continue;
            double ant = st->antenna ? ge_antenna_receiver_correction(st->antenna, so->sat.sys, s->sig.band, az, el) : 0.0;
            sigs[ns++] = (sig_red){s->sig, s->code - model - ant, s->phase * GC_C / f - model - ant, s->slip, s->has_lock,
                                   s->lock_ms};
        }
        if (ns >= 2)
            out->sats[out->n++] = (sat_red){so->sat, el, mw, tropo, sigs, ns};
        else
            free(sigs);
    }
    sort_sats(out->sats, out->n);
    return GC_OK;
}

/* ---- Combinaisons ------------------------------------------------------------------------------- */
static ge_net_combo combo_new(double f1, double f2)
{
    double d = f1 * f1 - f2 * f2;
    return (ge_net_combo){f1, f2, GC_C / (f1 - f2), GC_C / (f1 + f2), f1 * f1 / d, f2 * f2 / d, GC_C * f2 / d,
                          cp_powi(f1 / f2, 2) - 1.0};
}

typedef struct {
    gc_signal a, b;
    size_t n;
} pair_cnt;

static int sig_cmp(gc_signal a, gc_signal b) { return gc_signal_cmp(a, b); }

static void count_pair(pair_cnt *v, size_t *n, gc_signal a, gc_signal b)
{
    for (size_t i = 0; i < *n; i++)
        if (gc_signal_eq(v[i].a, a) && gc_signal_eq(v[i].b, b)) {
            v[i].n++;
            return;
        }
    v[(*n)++] = (pair_cnt){a, b, 1};
}

/* `best_signal_pair` : GC_OK ou GC_NONE. */
static int best_signal_pair(gc_constellation sys, uint8_t band, const station_epoch *ea, const station_epoch *eb,
                            bool avoid_l2w, bool has_l2, ge_l2_code ca, ge_l2_code cb, gc_signal *pa, gc_signal *pb,
                            size_t *pn)
{
    bool l2 = has_l2 && sys == GC_GPS && band == 2;
    size_t cap = 0;
    for (size_t i = 0; i < ea->n; i++) cap += ea->sats[i].n;
    size_t capb = 0;
    for (size_t i = 0; i < eb->n; i++)
        if (eb->sats[i].n > capb) capb = eb->sats[i].n;
    cap = cap * (capb ? capb : 1) + 1;
    pair_cnt *v = malloc(cap * sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    size_t nv = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1 && !(nv == 0 && !l2 && (sys == GC_GPS || sys == GC_QZSS) && band == 2)) break;
        for (size_t i = 0; i < ea->n; i++) {
            const sat_red *sa = &ea->sats[i];
            if (sa->sat.sys != sys) continue;
            const sat_red *sb = st_sat(eb, sa->sat);
            if (!sb) continue;
            for (size_t p = 0; p < sa->n; p++) {
                if (sa->sigs[p].sig.band != band) continue;
                for (size_t q = 0; q < sb->n; q++) {
                    if (sb->sigs[q].sig.band != band) continue;
                    gc_signal x = sa->sigs[p].sig, y = sb->sigs[q].sig;
                    bool wanted;
                    if (pass == 0) {
                        bool l2w = sys == GC_GPS && band == 2 && (x.attr == 'W' || y.attr == 'W');
                        if (l2)
                            wanted = ge_l2_code_has(ca, x.attr) && ge_l2_code_has(cb, y.attr) &&
                                     (ca != cb || ge_same_signal(sys, x, y));
                        else
                            wanted = ge_same_signal(sys, x, y) && !(avoid_l2w && l2w);
                    } else {
                        bool l2w = x.attr == 'W' || y.attr == 'W';
                        wanted = !(avoid_l2w && l2w);
                    }
                    if (wanted) count_pair(v, &nv, x, y);
                }
            }
        }
    }
    if (nv == 0) {
        free(v);
        return GC_NONE;
    }
    /* max_by_key (n, a == b, Reverse((a, b))) : clés distinctes */
    size_t best = 0;
    for (size_t i = 1; i < nv; i++) {
        const pair_cnt *c = &v[i], *b = &v[best];
        int cmp = c->n > b->n ? 1 : c->n < b->n ? -1 : 0;
        if (cmp == 0) {
            bool cs = gc_signal_eq(c->a, c->b), bs = gc_signal_eq(b->a, b->b);
            cmp = cs > bs ? 1 : cs < bs ? -1 : 0;
        }
        if (cmp == 0) {
            int k = sig_cmp(c->a, b->a);
            if (k == 0) k = sig_cmp(c->b, b->b);
            cmp = -k;
        }
        if (cmp >= 0) best = i;
    }
    *pa = v[best].a;
    *pb = v[best].b;
    *pn = v[best].n;
    free(v);
    return GC_OK;
}

/* ---- Liaison ------------------------------------------------------------------------------------- */
const char *ge_refusal_kind_name(ge_ar_refusal_kind k)
{
    switch (k) {
    case GE_AR_NO_PHASE_BIAS: return "sans_biais";
    case GE_AR_TOO_FEW_CANDIDATES: return "trop_peu";
    case GE_AR_NUMERICAL: return "numerique";
    case GE_AR_SEARCH_INCOMPLETE: return "recherche_incomplete";
    case GE_AR_SINGLE_CANDIDATE: return "candidat_unique";
    case GE_AR_SUCCESS_RATE: return "taux_de_reussite";
    case GE_AR_RATIO: return "ratio";
    case GE_AR_INCONSISTENT: return "incoherent";
    case GE_AR_RESIDUAL: return "residu";
    case GE_AR_POSITION_NOT_FIXED: return "position_non_fixee";
    case GE_AR_POSITION_IMPRECISE: return "position_imprecise";
    case GE_AR_HOLD_RELEASED: return "maintien_relache";
    }
    return "?";
}

static int median(double *v, size_t n, double *out)
{
    if (n == 0) return GC_NONE;
    for (size_t i = 1; i < n; i++) {
        double x = v[i];
        size_t j = i;
        while (j > 0 && gc_total_cmp(v[j - 1], x) > 0) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = x;
    }
    *out = n % 2 == 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    return GC_OK;
}

static ge_sat_link *link_get(const ge_net_link *l, gc_sat sat)
{
    size_t lo = 0, hi = l->n_sats;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = sat_cmp(l->sats[mid].sat, sat);
        if (c == 0) return &l->sats[mid];
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return nullptr;
}

static ge_sat_link sat_link_new(gc_sat sat, ge_epoch t, double gf)
{
    return (ge_sat_link){.sat = sat, .last_t = t, .last_gf = gf, .mw_t0 = t, .nl_t0 = t, .mon_t0 = t};
}

/* `entry(sat).or_insert_with(...)`. */
static ge_sat_link *link_entry(ge_net_link *l, gc_sat sat, ge_epoch t, double gf)
{
    size_t lo = 0, hi = l->n_sats;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = sat_cmp(l->sats[mid].sat, sat);
        if (c == 0) return &l->sats[mid];
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!grow((void **)&l->sats, &l->cap_sats, l->n_sats + 1, sizeof *l->sats)) return nullptr;
    memmove(l->sats + lo + 1, l->sats + lo, (l->n_sats - lo) * sizeof *l->sats);
    l->sats[lo] = sat_link_new(sat, t, gf);
    l->n_sats++;
    return &l->sats[lo];
}

static void link_remove(ge_net_link *l, gc_sat sat)
{
    ge_sat_link *s = link_get(l, sat);
    if (!s) return;
    size_t i = (size_t)(s - l->sats);
    memmove(l->sats + i, l->sats + i + 1, (l->n_sats - i - 1) * sizeof *l->sats);
    l->n_sats--;
}

/* `duree_epoques` : n époques indépendantes, en secondes. */
static double duree_epoques(double n, double corr_s) { return n * fmax(corr_s, 1e-3); }

/* `seuil_relachement` : seuil (m) de la moyenne des résidus qui relâche un entier. */
static double seuil_relachement(double somme_var, double n, double span_s, double corr_s, double plancher)
{
    if (n < 1.0) return INFINITY;
    double n_eff = fmax(fmin(n, 1.0 + span_s / fmax(corr_s, 1e-3)), 1.0);
    return fmax(plancher, 4.0 * sqrt(somme_var / n) / sqrt(n_eff));
}

static int link_new(ge_net_link *l, size_t a, size_t b, const ge_net_station *st, const ge_net_config *cfg)
{
    memset(l, 0, sizeof *l);
    ge_geodetic ga = ge_geodetic_from_ecef(st[a].marker), gb = ge_geodetic_from_ecef(st[b].marker);
    double d[3];
    ge_sub(st[a].marker, st[b].marker, d);
    l->a = a;
    l->b = b;
    l->len_m = ge_norm(d);
    l->dh_m = gb.h - ga.h;
    double sc2 = cp_powi(cfg->zwd_sigma_m, 2);
    double sd = cfg->zwd_diff_sigma_m + cfg->zwd_diff_per_m * l->len_m + cfg->zwd_diff_per_height_m * fabs(l->dh_m);
    double sd2 = sd * sd / 4.0;
    int rc = cp_mat_zeros(&l->p, 2, 2);
    if (rc == GC_OK) rc = cp_mat_zeros(&l->x, 2, 1);
    if (rc != GC_OK) return rc;
    CP_AT(&l->p, 0, 0) = sc2 + sd2;
    CP_AT(&l->p, 1, 1) = sc2 + sd2;
    CP_AT(&l->p, 0, 1) = sc2 - sd2;
    CP_AT(&l->p, 1, 0) = sc2 - sd2;
    l->avoid_l2w = ge_l2w_unreliable(st[a].receiver, st[a].receiver_len) || ge_l2w_unreliable(st[b].receiver, st[b].receiver_len);
    return GC_OK;
}

static void link_free(ge_net_link *l)
{
    free(l->sel);
    free(l->sats);
    cp_mat_free(&l->x);
    cp_mat_free(&l->p);
    free(l->slot_used);
    free(l->slot_sat);
    memset(l, 0, sizeof *l);
}

static const ge_sys_sel *sel_of(const ge_net_link *l, gc_constellation sys)
{
    for (size_t i = 0; i < l->n_sel; i++)
        if (l->sel[i].sys == sys) return &l->sel[i];
    return nullptr;
}

int ge_net_link_signals(const ge_net_link *l, ge_string *out)
{
    if (!l || !out) return GC_ERR_NULL;
    *out = (ge_string){0};
    ge_ds d = {0};
    char b[16];
    for (size_t i = 0; i < l->n_sel; i++) {
        const ge_sys_sel *s = &l->sel[i];
        if (i) ge_ds_cat(&d, ", ");
        ge_ds_ch(&d, gc_sys_letter(s->sys));
        ge_ds_ch(&d, ' ');
        for (int side = 0; side < 2; side++) {
            const gc_signal *x = side == 0 ? s->sig_a : s->sig_b;
            if (side == 1) {
                if (gc_signal_eq(s->sig_a[0], s->sig_b[0]) && gc_signal_eq(s->sig_a[1], s->sig_b[1])) break;
                ge_ds_ch(&d, '/');
            }
            size_t n = gc_signal_format(x[0], b, sizeof b);
            ge_ds_catn(&d, b, n);
            ge_ds_ch(&d, '+');
            n = gc_signal_format(x[1], b, sizeof b);
            ge_ds_catn(&d, b, n);
        }
    }
    if (d.oom) {
        ge_ds_free(&d);
        return GC_ERR_NOMEM;
    }
    if (!d.s) {
        out->s = calloc(1, 1);
        return out->s ? GC_OK : GC_ERR_NOMEM;
    }
    out->s = d.s;
    out->len = d.len;
    return GC_OK;
}

int ge_net_link_band_pair(const ge_net_link *l, gc_constellation sys, uint8_t *b1, uint8_t *b2)
{
    const ge_sys_sel *s = sel_of(l, sys);
    if (!s) return GC_NONE;
    *b1 = s->b1;
    *b2 = s->b2;
    return GC_OK;
}

int ge_net_link_held(const ge_net_link *l, gc_sat sat, ge_stage stage, int64_t *n)
{
    const ge_sat_link *st = link_get(l, sat);
    if (!st || !st->active || !st->has_wl) return GC_NONE;
    if (stage == GE_STAGE_WIDE_LANE) {
        *n = st->wl;
        return GC_OK;
    }
    if (!st->has_nl) return GC_NONE;
    *n = st->nl;
    return GC_OK;
}

void ge_net_link_integers(const ge_net_link *l, gc_sat sat, bool *has_wl, int64_t *wl, bool *has_n1, int64_t *n1)
{
    const ge_sat_link *st = link_get(l, sat);
    *has_wl = st && st->has_wl;
    *wl = st ? st->wl : 0;
    *has_n1 = st && st->has_nl;
    *n1 = st ? st->nl : 0;
}

int ge_net_link_station_signals(const ge_net_link *l, gc_constellation sys, size_t station, gc_signal out[2])
{
    const ge_sys_sel *s = sel_of(l, sys);
    if (!s) return GC_NONE;
    if (station == l->a) {
        out[0] = s->sig_a[0];
        out[1] = s->sig_a[1];
        return GC_OK;
    }
    if (station == l->b) {
        out[0] = s->sig_b[0];
        out[1] = s->sig_b[1];
        return GC_OK;
    }
    return GC_NONE;
}

typedef struct {
    const ge_band_plan *bands;
    const bool *has_l2;
    const ge_l2_code *l2;
    size_t n_l2;
} plans_t;

static int select_signals(ge_net_link *l, const ge_net_config *cfg, plans_t plan, const station_epoch *ea,
                          const station_epoch *eb)
{
    for (size_t q = 0; q < cfg->n_systems; q++) {
        gc_constellation sys = cfg->systems[q];
        if (sel_of(l, sys)) continue;
        uint8_t one[1][2];
        const uint8_t (*pairs)[2];
        size_t np;
        if ((int)sys >= 0 && sys < GE_NET_MAX_SYS && plan.bands->has[sys]) {
            one[0][0] = plan.bands->b1[sys];
            one[0][1] = plan.bands->b2[sys];
            pairs = (const uint8_t (*)[2])one;
            np = 1;
        } else
            band_pairs(sys, &pairs, &np);
        bool ha = l->a < plan.n_l2 && plan.has_l2[l->a], hb = l->b < plan.n_l2 && plan.has_l2[l->b];
        bool has_l2 = ha && hb;
        ge_l2_code ca = ha ? plan.l2[l->a] : GE_L2_PY, cb = hb ? plan.l2[l->b] : GE_L2_PY;
        for (size_t k = 0; k < np; k++) {
            uint8_t b1 = pairs[k][0], b2 = pairs[k][1];
            gc_signal a1, bb1, a2, bb2;
            size_t n1, n2;
            int r = best_signal_pair(sys, b1, ea, eb, l->avoid_l2w, has_l2, ca, cb, &a1, &bb1, &n1);
            if (r == GC_ERR_NOMEM) return r;
            if (r != GC_OK) continue;
            r = best_signal_pair(sys, b2, ea, eb, l->avoid_l2w, has_l2, ca, cb, &a2, &bb2, &n2);
            if (r == GC_ERR_NOMEM) return r;
            if (r != GC_OK) continue;
            double f1, f2;
            if (gc_frequency(sys, b1, false, 0, &f1) != GC_OK || gc_frequency(sys, b2, false, 0, &f2) != GC_OK) continue;
            if (n1 >= 4 && n2 >= 4) {
                if (!grow((void **)&l->sel, &l->cap_sel, l->n_sel + 1, sizeof *l->sel)) return GC_ERR_NOMEM;
                l->sel[l->n_sel++] = (ge_sys_sel){sys, b1, b2, {a1, a2}, {bb1, bb2}, combo_new(f1, f2)};
                break;
            }
        }
    }
    return GC_OK;
}

typedef struct {
    gc_sat sat;
    gc_constellation sys;
    ge_net_combo c;
    double el, map_a, map_b, mw, var_mw, gf, lif, var_phase, tropo_model;
    bool slip;
    bool has_lock[4];
    uint64_t lock[4];
} sd_obs;

static double var_if(const sd_obs *o) { return (o->c.alpha * o->c.alpha + o->c.beta * o->c.beta) * o->var_phase; }

static const sig_red *find_sig(const sat_red *s, gc_signal sig)
{
    for (size_t i = 0; i < s->n; i++)
        if (gc_signal_eq(s->sigs[i].sig, sig)) return &s->sigs[i];
    return nullptr;
}

static int single_differences(const ge_net_link *l, const ge_net_config *cfg, const station_epoch *ea,
                              const station_epoch *eb, sd_obs **out, size_t *n)
{
    double mask = ge_rad(cfg->elevation_mask_deg);
    size_t cap = 0;
    *out = nullptr;
    *n = 0;
    for (size_t q = 0; q < l->n_sel; q++) {
        const ge_sys_sel *sel = &l->sel[q];
        ge_net_combo c = sel->combo;
        for (size_t i = 0; i < ea->n; i++) {
            const sat_red *sa = &ea->sats[i];
            if (sa->sat.sys != sel->sys) continue;
            const sat_red *sb = st_sat(eb, sa->sat);
            if (!sb) continue;
            double el = fmin(sa->el, sb->el);
            if (el < mask) continue;
            const sig_red *a1 = find_sig(sa, sel->sig_a[0]), *a2 = find_sig(sa, sel->sig_a[1]);
            const sig_red *b1 = find_sig(sb, sel->sig_b[0]), *b2 = find_sig(sb, sel->sig_b[1]);
            if (!a1 || !a2 || !b1 || !b2) continue;
            double l1 = b1->phase - a1->phase, l2 = b2->phase - a2->phase;
            double p1 = b1->code - a1->code, p2 = b2->code - a2->code;
            double k2 = (1.0 + 1.0 / cp_powi(sin(sa->el), 2)) / 2.0 + (1.0 + 1.0 / cp_powi(sin(sb->el), 2)) / 2.0;
            double var_phase = cp_powi(cfg->sigma_phase_m, 2) * k2;
            double var_code = cp_powi(cfg->sigma_code_m, 2) * k2;
            double f1 = c.f1, f2 = c.f2;
            double s2 = f1 * f1 + f2 * f2;
            double mw = ((f1 * l1 - f2 * l2) / (f1 - f2) - (f1 * p1 + f2 * p2) / (f1 + f2)) / c.l_wl;
            double var_mw = (s2 / cp_powi(f1 - f2, 2) * var_phase + s2 / cp_powi(f1 + f2, 2) * var_code) / (c.l_wl * c.l_wl);
            if (!grow((void **)out, &cap, *n + 1, sizeof **out)) return GC_ERR_NOMEM;
            sd_obs o = {.sat = sa->sat, .sys = sel->sys, .c = c, .el = el, .map_a = sa->map_wet, .map_b = sb->map_wet,
                        .mw = mw, .var_mw = var_mw, .gf = l1 - l2, .lif = c.alpha * l1 - c.beta * l2,
                        .var_phase = var_phase, .tropo_model = sb->tropo - sa->tropo,
                        .slip = a1->slip || a2->slip || b1->slip || b2->slip};
            const sig_red *ls[4] = {a1, a2, b1, b2};
            for (int z = 0; z < 4; z++) {
                o.has_lock[z] = ls[z]->has_lock;
                o.lock[z] = ls[z]->lock_ms;
            }
            (*out)[(*n)++] = o;
        }
    }
    return GC_OK;
}

static void reset_sat(ge_net_link *l, gc_sat sat, bool wl)
{
    ge_sat_link *st = link_get(l, sat);
    if (!st) return;
    if (st->has_slot) {
        st->has_slot = false;
        size_t slot = st->slot, i = 2 + slot;
        l->slot_used[slot] = false;
        for (size_t j = 0; j < l->x.nrows; j++) {
            CP_AT(&l->p, i, j) = 0.0;
            CP_AT(&l->p, j, i) = 0.0;
        }
        l->x.data[i] = 0.0;
    }
    st->has_nl = false;
    st->nl_epochs = 0;
    st->has_streak = false;
    st->mon0 = st->mon1 = 0.0;
    st->mon2 = 0;
    st->mon_t0 = st->last_t;
    if (wl) {
        st->has_wl = false;
        st->mw_n = 0;
        st->mw_mean = 0.0;
        st->mw_m2 = 0.0;
        st->mw_var_sum = 0.0;
        st->mw_t0 = st->last_t;
    }
}

static int mat_resize(cp_mat *m, size_t nr, size_t nc)
{
    cp_mat r = {0};
    int rc = cp_mat_zeros(&r, nr, nc);
    if (rc != GC_OK) return rc;
    for (size_t j = 0; j < nc && j < m->ncols; j++)
        for (size_t i = 0; i < nr && i < m->nrows; i++) CP_AT(&r, i, j) = CP_AT(m, i, j);
    cp_mat_free(m);
    *m = r;
    return GC_OK;
}

static int alloc_slot(ge_net_link *l, gc_sat sat, size_t *slot)
{
    for (size_t k = 0; k < l->n_slots; k++)
        if (!l->slot_used[k]) {
            l->slot_used[k] = true;
            l->slot_sat[k] = sat;
            *slot = k;
            return GC_OK;
        }
    size_t c1 = l->cap_slots, c2 = l->cap_slots;
    if (!grow((void **)&l->slot_used, &c1, l->n_slots + 1, sizeof *l->slot_used) ||
        !grow((void **)&l->slot_sat, &c2, l->n_slots + 1, sizeof *l->slot_sat))
        return GC_ERR_NOMEM;
    l->cap_slots = c1 < c2 ? c1 : c2;
    l->slot_used[l->n_slots] = true;
    l->slot_sat[l->n_slots] = sat;
    l->n_slots++;
    size_t n = l->x.nrows + 1;
    int rc = mat_resize(&l->x, n, 1);
    if (rc == GC_OK) rc = mat_resize(&l->p, n, n);
    if (rc != GC_OK) return rc;
    *slot = l->n_slots - 1;
    return GC_OK;
}

/* Variances de la moyenne de Melbourne-Wübbena. */
static double wl_var_any(const ge_sat_link *s, const ge_net_config *cfg)
{
    double n = (double)(s->mw_n > 1 ? s->mw_n : 1);
    double span = ge_epoch_diff(s->last_t, s->mw_t0);
    double n_eff = fmax(fmin(n, 1.0 + span / fmax(cfg->corr_time_s, 1e-3)), 1.0);
    double empirical = s->mw_n > 1 ? s->mw_m2 / (n - 1.0) : 0.0;
    return fmax(empirical, s->mw_var_sum / n) / n_eff;
}

static bool wl_var(const ge_sat_link *s, const ge_net_config *cfg, double *v)
{
    double span = ge_epoch_diff(s->last_t, s->mw_t0);
    uint32_t me = cfg->wl_min_epochs > 2 ? cfg->wl_min_epochs : 2;
    if (s->mw_n < me || span < cfg->wl_min_span_s) return false;
    *v = wl_var_any(s, cfg);
    return true;
}

typedef struct {
    gc_sat sat;
    double v, var;
} tri_t;

static int wide_lane(ge_net_link *l, const ge_net_config *cfg, gc_constellation sys, const sd_obs *obs, size_t no)
{
    tri_t *held = malloc((no ? no : 1) * sizeof *held), *cands = malloc((no ? no : 1) * sizeof *cands);
    double *tmp = malloc((no ? no : 1) * sizeof *tmp), *a = nullptr;
    cp_mat q = {0};
    ge_integer_fix fix = {0};
    int rc = GC_OK;
    if (!held || !cands || !tmp) TRY(GC_ERR_NOMEM);
    size_t nh = 0, nc = 0;
    for (size_t i = 0; i < no; i++) {
        if (obs[i].sys != sys) continue;
        const ge_sat_link *st = link_get(l, obs[i].sat);
        if (!st) continue;
        if (st->has_wl) {
            held[nh++] = (tri_t){obs[i].sat, st->mw_mean - (double)st->wl, wl_var_any(st, cfg)};
        } else {
            double v;
            if (wl_var(st, cfg, &v) && v <= cfg->wl.max_var_cycles2) cands[nc++] = (tri_t){obs[i].sat, st->mw_mean, v};
        }
    }
    if (cfg->wl_monitor && nh >= 3) {
        for (size_t i = 0; i < nh; i++) tmp[i] = held[i].v;
        double b = 0.0;
        if (median(tmp, nh, &b) != GC_OK) b = 0.0;
        gc_sat *bad = malloc(nh * sizeof *bad);
        if (!bad) TRY(GC_ERR_NOMEM);
        size_t nb = 0;
        for (size_t i = 0; i < nh; i++)
            if (fabs(held[i].v - b) > 0.4 && fabs(held[i].v - b) > 4.0 * sqrt(held[i].var)) bad[nb++] = held[i].sat;
        for (size_t k = 0; k < nb; k++) {
            l->stats.wl_released++;
            reset_sat(l, bad[k], true);
            size_t w = 0;
            for (size_t i = 0; i < nh; i++)
                if (!sat_eq(held[i].sat, bad[k])) held[w++] = held[i];
            nh = w;
        }
        free(bad);
    }
    if (nc == 0) goto fin;
    bool has_pivot = false;
    gc_sat pivot_sat = {0};
    int64_t pivot_n = 0;
    double b, var_b;
    if (nh == 0) {
        if (nc < 2) goto fin;
        size_t k = 0;
        for (size_t i = 1; i < nc; i++)
            if (gc_total_cmp(cands[i].var, cands[k].var) < 0) k = i;
        tri_t p = cands[k];
        memmove(cands + k, cands + k + 1, (nc - k - 1) * sizeof *cands);
        nc--;
        has_pivot = true;
        pivot_sat = p.sat;
        pivot_n = gc_f64_as_i64(round(p.v));
        b = p.v - round(p.v);
        var_b = p.var;
    } else {
        double w = -0.0, m = -0.0;
        for (size_t i = 0; i < nh; i++) w += 1.0 / fmax(held[i].var, 1e-9);
        for (size_t i = 0; i < nh; i++) m += held[i].v / fmax(held[i].var, 1e-9);
        b = m / w;
        var_b = 1.0 / w;
    }
    a = malloc((nc ? nc : 1) * sizeof *a);
    if (!a) TRY(GC_ERR_NOMEM);
    for (size_t i = 0; i < nc; i++) a[i] = cands[i].v - b;
    TRY(cp_mat_zeros(&q, nc, nc));
    for (size_t j = 0; j < nc; j++)
        for (size_t i = 0; i < nc; i++) CP_AT(&q, i, j) = var_b + (i == j ? cands[i].var : 0.0);
    ge_ar_refusal rf;
    int r = ge_validate_integers(a, nc, &q, &cfg->wl, 1, &fix, &rf);
    if (r == GC_ERR_DOMAIN) goto fin;
    TRY(r);
    if (fix.n_fixed == 0) goto fin;
    if (has_pivot) {
        ge_sat_link *st = link_get(l, pivot_sat);
        if (st) {
            st->has_wl = true;
            st->wl = pivot_n;
            l->stats.wl_fixed++;
        }
    }
    for (size_t i = 0; i < fix.n_fixed; i++) {
        ge_sat_link *st = link_get(l, cands[fix.fixed[i].idx].sat);
        if (st) {
            st->has_wl = true;
            st->wl = fix.fixed[i].n;
            l->stats.wl_fixed++;
        }
    }
fin:
    free(held);
    free(cands);
    free(tmp);
    free(a);
    cp_mat_free(&q);
    ge_integer_fix_free(&fix);
    return rc;
}

static double y_of(const sd_obs *o, int64_t wl) { return o->lif - o->c.k_wl * (double)wl; }
static double predict(const cp_mat *x, const sd_obs *o, size_t slot)
{
    return -o->map_a * x->data[0] + o->map_b * x->data[1] + o->c.l_nl * x->data[2 + slot];
}

typedef struct {
    size_t k, slot;
    double res;
    double age; /* secondes depuis l'entrée dans le filtre (nl_t0) */
} known_t;

typedef struct {
    size_t k, slot;
} row_t;

static int64_t wl_of(const ge_net_link *l, gc_sat sat)
{
    const ge_sat_link *s = link_get(l, sat);
    return s && s->has_wl ? s->wl : 0;
}

static int narrow_lane_filter(ge_net_link *l, const ge_net_config *cfg, ge_epoch t, const sd_obs *obs, size_t no)
{
    int rc = GC_OK;
    double inflate = 1.0;
    if (l->has_t_filter) {
        double dt = fmax(ge_epoch_diff(t, l->t_filter), 0.0);
        double q = cp_powi(cfg->zwd_walk, 2) * dt;
        CP_AT(&l->p, 0, 0) += q;
        CP_AT(&l->p, 1, 1) += q;
        if (dt > 0.0) inflate = fmax(cfg->corr_time_s / dt, 1.0);
    }
    l->has_t_filter = true;
    l->t_filter = t;
    known_t *known = malloc((no ? no : 1) * sizeof *known);
    size_t *fresh = malloc((no ? no : 1) * sizeof *fresh);
    row_t *rows = malloc((no ? no : 1) * sizeof *rows);
    double *tmp = malloc((no ? no : 1) * sizeof *tmp);
    gc_sat *jumped = malloc((no ? no : 1) * sizeof *jumped);
    size_t (*hcol)[4] = nullptr;
    double (*hval)[4] = nullptr, *v = nullptr, *r_diag = nullptr;
    struct blk {
        size_t start, len;
        double var_ref;
    } *blocks = nullptr;
    cp_mat h = {0}, rm = {0}, ht = {0}, pht = {0}, s = {0}, ch = {0}, vv = {0}, sol = {0}, dx = {0}, phtt = {0}, kh = {0};
    struct held3 {
        gc_sat sat;
        double res, var;
    } *hd = nullptr;
    if (!known || !fresh || !rows || !tmp || !jumped) TRY(GC_ERR_NOMEM);
    size_t nrows = 0;
    for (size_t q = 0; q < l->n_sel; q++) {
        gc_constellation sys = l->sel[q].sys;
        size_t nk = 0, nf = 0;
        for (size_t k = 0; k < no; k++) {
            if (obs[k].sys != sys) continue;
            const ge_sat_link *st = link_get(l, obs[k].sat);
            if (!st || !st->has_wl) continue;
            if (st->has_slot)
                known[nk++] = (known_t){k, st->slot, y_of(&obs[k], st->wl) - predict(&l->x, &obs[k], st->slot), ge_epoch_diff(t, st->nl_t0)};
            else
                fresh[nf++] = k;
        }
        /* Trois époques indépendantes dans le filtre avant de croire le résidu. */
        double age_min = duree_epoques(3.0, cfg->corr_time_s);
        size_t ns = 0;
        for (size_t i = 0; i < nk; i++)
            if (known[i].age >= age_min) tmp[ns++] = known[i].res;
        double clock = 0.0;
        bool has_clock = median(tmp, ns, &clock) == GC_OK;
        if (has_clock) {
            size_t nj = 0, w = 0;
            for (size_t i = 0; i < nk; i++) {
                const sd_obs *o = &obs[known[i].k];
                double limit = fmax(5.0 * sqrt(var_if(o)), 0.05);
                bool bad = known[i].age >= age_min && fabs(known[i].res - clock) > limit;
                if (bad)
                    jumped[nj++] = o->sat;
                else
                    known[w++] = known[i];
            }
            nk = w;
            for (size_t i = 0; i < nj; i++) {
                l->stats.slips++;
                reset_sat(l, jumped[i], true);
            }
        }
        if (!has_clock) {
            for (size_t i = 0; i < nk; i++) tmp[i] = known[i].res;
            has_clock = median(tmp, nk, &clock) == GC_OK;
        }
        for (size_t i = 0; i < nk; i++) rows[nrows++] = (row_t){known[i].k, known[i].slot};
        for (size_t f = 0; f < nf; f++) {
            const sd_obs *o = &obs[fresh[f]];
            const ge_sat_link *st0 = link_get(l, o->sat);
            if (!st0 || !st0->has_wl) continue;
            int64_t wl = st0->wl;
            size_t slot;
            TRY(alloc_slot(l, o->sat, &slot));
            size_t i = 2 + slot;
            double yk = y_of(o, wl);
            double c = has_clock ? clock : yk - (-o->map_a * l->x.data[0] + o->map_b * l->x.data[1]);
            l->x.data[i] = (yk - c + o->map_a * l->x.data[0] - o->map_b * l->x.data[1]) / o->c.l_nl;
            CP_AT(&l->p, i, i) = AMB_SIGMA0 * AMB_SIGMA0;
            ge_sat_link *st = link_get(l, o->sat);
            if (st) {
                st->has_slot = true;
                st->slot = slot;
                st->nl_epochs = 0;
                st->nl_t0 = t;
            }
            rows[nrows++] = (row_t){fresh[f], slot};
        }
    }
    /* doubles différences */
    size_t n = l->x.nrows;
    hcol = malloc((nrows ? nrows : 1) * sizeof *hcol);
    hval = malloc((nrows ? nrows : 1) * sizeof *hval);
    v = malloc((nrows ? nrows : 1) * sizeof *v);
    r_diag = malloc((nrows ? nrows : 1) * sizeof *r_diag);
    blocks = malloc((l->n_sel ? l->n_sel : 1) * sizeof *blocks);
    if (!hcol || !hval || !v || !r_diag || !blocks) TRY(GC_ERR_NOMEM);
    size_t m = 0, nb = 0;
    for (size_t q = 0; q < l->n_sel; q++) {
        gc_constellation sys = l->sel[q].sys;
        size_t cnt = 0, best = SIZE_MAX;
        for (size_t r = 0; r < nrows; r++) {
            if (obs[rows[r].k].sys != sys) continue;
            cnt++;
            if (best == SIZE_MAX || gc_total_cmp(obs[rows[r].k].el, obs[rows[best].k].el) >= 0) best = r;
        }
        if (cnt < 2) continue;
        size_t kr = rows[best].k, sr = rows[best].slot;
        const sd_obs *orr = &obs[kr];
        double res_r = y_of(orr, wl_of(l, orr->sat)) - predict(&l->x, orr, sr);
        size_t start = m;
        for (size_t r = 0; r < nrows; r++) {
            if (obs[rows[r].k].sys != sys || rows[r].k == kr) continue;
            const sd_obs *o = &obs[rows[r].k];
            size_t slot = rows[r].slot;
            hcol[m][0] = 0;
            hval[m][0] = -(o->map_a - orr->map_a);
            hcol[m][1] = 1;
            hval[m][1] = o->map_b - orr->map_b;
            hcol[m][2] = 2 + slot;
            hval[m][2] = o->c.l_nl;
            hcol[m][3] = 2 + sr;
            hval[m][3] = -orr->c.l_nl;
            v[m] = y_of(o, wl_of(l, o->sat)) - predict(&l->x, o, slot) - res_r;
            r_diag[m] = var_if(o) * inflate;
            m++;
        }
        blocks[nb++] = (struct blk){start, m - start, var_if(orr) * inflate};
    }
    if (m > 0) {
        TRY(cp_mat_zeros(&h, m, n));
        for (size_t r = 0; r < m; r++)
            for (int c = 0; c < 4; c++) CP_AT(&h, r, hcol[r][c]) += hval[r][c];
        TRY(cp_mat_zeros(&rm, m, m));
        for (size_t b = 0; b < nb; b++)
            for (size_t i = blocks[b].start; i < blocks[b].start + blocks[b].len; i++)
                for (size_t j = blocks[b].start; j < blocks[b].start + blocks[b].len; j++) CP_AT(&rm, i, j) = blocks[b].var_ref;
        for (size_t i = 0; i < m; i++) CP_AT(&rm, i, i) += r_diag[i];
        TRY(cp_mat_transpose(&ht, &h));
        TRY(cp_mat_mul(&pht, &l->p, &ht));
        TRY(cp_mat_mul(&s, &h, &pht));
        TRY(cp_mat_add(&s, &s, &rm));
        TRY(sym(&s));
        int r = cp_cholesky(&ch, &s);
        if (r == GC_OK) {
            TRY(cp_mat_from_col_slice(&vv, m, 1, v));
            TRY(cp_cholesky_solve(&sol, &ch, &vv));
            TRY(cp_mat_mul(&dx, &pht, &sol));
            TRY(cp_mat_add(&l->x, &l->x, &dx));
            TRY(cp_mat_transpose(&phtt, &pht));
            TRY(cp_cholesky_solve(&sol, &ch, &phtt));
            TRY(cp_mat_mul(&kh, &pht, &sol));
            TRY(cp_mat_subm(&l->p, &l->p, &kh));
            TRY(sym(&l->p));
        } else if (r != GC_NONE)
            TRY(r);
    }
    for (size_t r = 0; r < nrows; r++) {
        ge_sat_link *st = link_get(l, obs[rows[r].k].sat);
        if (st) st->nl_epochs++;
    }
    /* surveillance des entiers maintenus */
    hd = malloc((nrows ? nrows : 1) * sizeof *hd);
    if (!hd) TRY(GC_ERR_NOMEM);
    for (size_t q = 0; q < l->n_sel; q++) {
        gc_constellation sys = l->sel[q].sys;
        size_t nh = 0;
        for (size_t r = 0; r < nrows; r++) {
            const sd_obs *o = &obs[rows[r].k];
            if (o->sys != sys) continue;
            const ge_sat_link *st = link_get(l, o->sat);
            if (!st) continue;
            if (st->has_wl && st->has_nl)
                hd[nh++] = (struct held3){o->sat, y_of(o, st->wl) - predict(&l->x, o, rows[r].slot), var_if(o)};
        }
        if (nh < 3) continue;
        for (size_t i = 0; i < nh; i++) tmp[i] = hd[i].res;
        double c = 0.0;
        if (median(tmp, nh, &c) != GC_OK) c = 0.0;
        for (size_t i = 0; i < nh; i++) {
            ge_sat_link *st = link_get(l, hd[i].sat);
            if (!st) continue;
            /* Bloc d'une vingtaine de mesures indépendantes : il dure vingt fois la corrélation. */
            if (st->mon2 > 0 && ge_epoch_diff(t, st->mon_t0) >= duree_epoques(20.0, cfg->corr_time_s)) {
                st->mon0 = st->mon1 = 0.0;
                st->mon2 = 0;
                st->mon_t0 = t;
            }
            if (st->mon2 == 0) st->mon_t0 = t;
            st->mon0 = st->mon0 + hd[i].res - c;
            st->mon1 = st->mon1 + hd[i].var;
            st->mon2 = st->mon2 + 1;
            double nn = (double)st->mon2;
            double span = ge_epoch_diff(t, st->mon_t0);
            double limit = seuil_relachement(st->mon1, nn, span, cfg->corr_time_s, cfg->nl_release_m);
            if (span >= cfg->corr_time_s && nn >= 2.0 && fabs(st->mon0 / nn) > limit) {
                l->stats.nl_released++;
                reset_sat(l, hd[i].sat, true);
            }
        }
    }
fin:
    free(known);
    free(fresh);
    free(rows);
    free(tmp);
    free(jumped);
    free(hcol);
    free(hval);
    free(v);
    free(r_diag);
    free(blocks);
    free(hd);
    cp_mat *ms[] = {&h, &rm, &ht, &pht, &s, &ch, &vv, &sol, &dx, &phtt, &kh};
    for (size_t i = 0; i < sizeof ms / sizeof *ms; i++) cp_mat_free(ms[i]);
    return rc;
}

static int constrain(ge_net_link *l, size_t i, size_t j, double z, double sigma)
{
    size_t n = l->x.nrows;
    cp_mat ph = {0}, pht = {0}, outer = {0}, upd = {0};
    int rc = cp_mat_zeros(&ph, n, 1);
    if (rc != GC_OK) return rc;
    for (size_t r = 0; r < n; r++) ph.data[r] = CP_AT(&l->p, r, i) - CP_AT(&l->p, r, j);
    double s = ph.data[i] - ph.data[j] + sigma * sigma;
    if (!(isfinite(s) && s > 0.0)) goto fin;
    double innov = z - (l->x.data[i] - l->x.data[j]);
    TRY(cp_mat_scale(&upd, &ph, innov / s));
    TRY(cp_mat_add(&l->x, &l->x, &upd));
    TRY(cp_mat_transpose(&pht, &ph));
    TRY(cp_mat_mul(&outer, &ph, &pht));
    TRY(cp_mat_div(&outer, &outer, s));
    TRY(cp_mat_subm(&l->p, &l->p, &outer));
    TRY(sym(&l->p));
fin:
    cp_mat_free(&ph);
    cp_mat_free(&pht);
    cp_mat_free(&outer);
    cp_mat_free(&upd);
    return rc;
}

typedef struct {
    gc_sat sat;
    size_t slot;
    gc_sat pivot;
    size_t pivot_slot;
    bool has_pivot_n;
    int64_t pivot_n;
} cand_t;

static int narrow_lane_fix(ge_net_link *l, const ge_net_config *cfg, ge_epoch t, const sd_obs *obs, size_t no)
{
    int rc = GC_OK;
    double mask = ge_rad(cfg->nl.min_elevation_deg);
    cand_t *cands = malloc((no ? no : 1) * sizeof *cands);
    struct hf {
        gc_sat sat;
        size_t slot;
        double el;
        int64_t n;
    } *held = malloc((no ? no : 1) * sizeof *held), *fre = malloc((no ? no : 1) * sizeof *fre);
    struct val {
        gc_sat sat;
        int64_t n;
    } *validated = nullptr;
    struct th {
        size_t i;
        int64_t n;
    } *to_hold = nullptr;
    double *a = nullptr;
    cp_mat q = {0};
    ge_integer_fix fix = {0};
    size_t nvd = 0;
    if (!cands || !held || !fre) TRY(GC_ERR_NOMEM);
    size_t nc = 0;
    bool any_held = false;
    for (size_t s = 0; s < l->n_sel; s++) {
        gc_constellation sys = l->sel[s].sys;
        size_t nh = 0, nf = 0;
        for (size_t k = 0; k < no; k++) {
            const sd_obs *o = &obs[k];
            if (o->sys != sys) continue;
            const ge_sat_link *st = link_get(l, o->sat);
            if (!st || !st->has_slot) continue;
            if (st->has_nl)
                held[nh++] = (struct hf){o->sat, st->slot, o->el, st->nl};
            else if (o->el >= mask && st->nl_epochs >= cfg->nl.min_arc_epochs && ge_epoch_diff(t, st->nl_t0) >= cfg->nl_min_span_s)
                fre[nf++] = (struct hf){o->sat, st->slot, o->el, 0};
        }
        gc_sat pv;
        size_t ps;
        bool has_pn = false;
        int64_t pn = 0;
        if (nh > 0) {
            size_t b = 0;
            for (size_t i = 1; i < nh; i++)
                if (gc_total_cmp(held[i].el, held[b].el) >= 0) b = i;
            any_held = true;
            pv = held[b].sat;
            ps = held[b].slot;
            has_pn = true;
            pn = held[b].n;
        } else {
            if (nf == 0) continue;
            size_t b = 0;
            for (size_t i = 1; i < nf; i++)
                if (gc_total_cmp(fre[i].el, fre[b].el) >= 0) b = i;
            pv = fre[b].sat;
            ps = fre[b].slot;
            memmove(fre + b, fre + b + 1, (nf - b - 1) * sizeof *fre);
            nf--;
        }
        for (size_t i = 0; i < nf; i++) cands[nc++] = (cand_t){fre[i].sat, fre[i].slot, pv, ps, has_pn, pn};
    }
    validated = malloc((nc ? nc : 1) * sizeof *validated);
    to_hold = malloc((nc ? nc : 1) * sizeof *to_hold);
    if (!validated || !to_hold) TRY(GC_ERR_NOMEM);
    if (nc > 0) {
        a = malloc(nc * sizeof *a);
        if (!a) TRY(GC_ERR_NOMEM);
        for (size_t i = 0; i < nc; i++) a[i] = l->x.data[2 + cands[i].slot] - l->x.data[2 + cands[i].pivot_slot];
        double var_orbit = cp_powi(cfg->orbit_sigma_m * l->len_m / SAT_RANGE_M, 2);
        TRY(cp_mat_zeros(&q, nc, nc));
        for (size_t j = 0; j < nc; j++)
            for (size_t i = 0; i < nc; i++) {
                const cand_t *ci = &cands[i], *cj = &cands[j];
                size_t si = 2 + ci->slot, pi = 2 + ci->pivot_slot, sj = 2 + cj->slot, pj = 2 + cj->pivot_slot;
                double cov = CP_AT(&l->p, si, sj) - CP_AT(&l->p, si, pj) - CP_AT(&l->p, pi, sj) + CP_AT(&l->p, pi, pj);
                const ge_sys_sel *sel = sel_of(l, ci->sat.sys);
                double lam2 = sel ? cp_powi(sel->combo.l_nl, 2) : 0.0116;
                double orbit = sat_eq(ci->pivot, cj->pivot) ? var_orbit / lam2 * (i == j ? 2.0 : 1.0) : 0.0;
                CP_AT(&q, i, j) = cov + orbit;
            }
        TRY(sym(&q));
        size_t min_amb = any_held ? 1 : cfg->nl.min_amb;
        ge_ar_refusal rf;
        int r = ge_validate_integers(a, nc, &q, &cfg->nl, min_amb, &fix, &rf);
        if (r == GC_OK) {
            for (size_t i = 0; i < fix.n_fixed; i++) {
                gc_sat s = cands[fix.fixed[i].idx].sat;
                size_t z = 0;
                for (; z < nvd; z++)
                    if (sat_eq(validated[z].sat, s)) break;
                if (z == nvd) nvd++;
                validated[z] = (struct val){s, fix.fixed[i].n};
            }
        } else if (r == GC_ERR_DOMAIN) {
            if ((int)rf.kind >= 0 && rf.kind < GE_NET_N_REFUSAL_KINDS) l->stats.nl_refusals[rf.kind]++;
        } else
            TRY(r);
    }
    size_t nth = 0;
    for (size_t i = 0; i < nc; i++) {
        const cand_t *c = &cands[i];
        ge_sat_link *st = link_get(l, c->sat);
        if (!st) continue;
        size_t z = 0;
        for (; z < nvd; z++)
            if (sat_eq(validated[z].sat, c->sat)) break;
        if (z == nvd) {
            st->has_streak = false;
            continue;
        }
        int64_t dd = validated[z].n;
        bool has_key = !c->has_pivot_n;
        gc_sat key = c->pivot;
        int64_t n = c->has_pivot_n ? c->pivot_n + dd : dd;
        uint32_t count = 1;
        ge_epoch since = t;
        if (st->has_streak && st->streak_has_key == has_key && (!has_key || sat_eq(st->streak_key, key)) && st->streak_n == n) {
            count = st->streak_count + 1;
            since = st->streak_t0;
        }
        st->has_streak = true;
        st->streak_has_key = has_key;
        st->streak_key = key;
        st->streak_n = n;
        st->streak_count = count;
        st->streak_t0 = since;
        uint32_t hm = cfg->nl.hold_min_epochs > 1 ? cfg->nl.hold_min_epochs : 1;
        if (count >= hm && ge_epoch_diff(t, since) >= cfg->nl_hold_span_s) to_hold[nth++] = (struct th){i, n};
    }
    for (size_t h = 0; h < nth; h++) {
        const cand_t *c = &cands[to_hold[h].i];
        int64_t n = to_hold[h].n, pivot_n;
        ge_sat_link *ps = link_get(l, c->pivot);
        if (ps && ps->has_nl) {
            pivot_n = ps->nl;
        } else {
            if (ps) {
                ps->has_nl = true;
                ps->nl = 0;
                ps->has_streak = false;
            }
            for (size_t k = 0; k < l->n_sats; k++) {
                ge_sat_link *st = &l->sats[k];
                if (st->has_streak && st->streak_has_key && sat_eq(st->streak_key, c->pivot)) st->streak_has_key = false;
            }
            l->stats.nl_fixed++;
            pivot_n = 0;
        }
        ge_sat_link *st = link_get(l, c->sat);
        if (st) {
            st->has_nl = true;
            st->nl = n;
            st->has_streak = false;
            st->mon0 = st->mon1 = 0.0;
            st->mon2 = 0;
            l->stats.nl_fixed++;
        }
        TRY(constrain(l, 2 + c->slot, 2 + c->pivot_slot, (double)gc_wrap_sub(n, pivot_n), cfg->nl.hold_sigma_cycles));
    }
fin:
    free(cands);
    free(held);
    free(fre);
    free(validated);
    free(to_hold);
    free(a);
    cp_mat_free(&q);
    ge_integer_fix_free(&fix);
    return rc;
}

static int link_update(ge_net_link *l, const ge_net_config *cfg, plans_t plan, size_t index, ge_epoch t,
                       const station_epoch *ea, const station_epoch *eb, ge_link_epoch *out)
{
    *out = (ge_link_epoch){.link = index};
    int rc = select_signals(l, cfg, plan, ea, eb);
    if (rc != GC_OK) return rc;
    if (!l->has_t_first) {
        l->has_t_first = true;
        l->t_first = t;
    }
    ge_epoch t_first = l->t_first;
    sd_obs *obs = nullptr;
    size_t no = 0;
    rc = single_differences(l, cfg, ea, eb, &obs, &no);
    if (rc != GC_OK) {
        free(obs);
        return rc;
    }
    /* satellites partis depuis trop longtemps */
    for (size_t k = 0; k < l->n_sats;) {
        if (ge_epoch_diff(t, l->sats[k].last_t) > cfg->max_gap_s) {
            gc_sat s = l->sats[k].sat;
            reset_sat(l, s, true);
            link_remove(l, s);
        } else
            k++;
    }
    for (size_t k = 0; k < l->n_sats; k++) l->sats[k].active = false;
    for (size_t i = 0; i < no; i++) {
        const sd_obs *o = &obs[i];
        bool known = link_get(l, o->sat) != nullptr;
        ge_sat_link *st = link_entry(l, o->sat, t, o->gf);
        if (!st) {
            free(obs);
            return GC_ERR_NOMEM;
        }
        double dt = ge_epoch_diff(t, st->last_t);
        double gf_limit = fmax(cfg->gf_slip_m, 5.0 * sqrt(4.0 * o->var_phase));
        bool gf_jump = fabs(o->gf - st->last_gf) > gf_limit + cfg->gf_slip_rate * dt;
        /* Quatre époques indépendantes, pas quatre époques. */
        bool mw_jump = st->mw_n >= 4 && ge_epoch_diff(t, st->mw_t0) >= duree_epoques(4.0, cfg->corr_time_s) &&
                       fabs(o->mw - st->mw_mean) > fmax(6.0 * sqrt(o->var_mw), 3.0);
        bool unlocked = false;
        for (int z = 0; z < 4; z++)
            if (st->has_last_lock[z] && o->has_lock[z] && o->lock[z] < st->last_lock[z]) unlocked = true;
        st->last_t = t;
        st->last_gf = o->gf;
        for (int z = 0; z < 4; z++) {
            st->has_last_lock[z] = o->has_lock[z];
            st->last_lock[z] = o->lock[z];
        }
        if (known && (o->slip || unlocked || gf_jump || mw_jump)) {
            l->stats.slips++;
            reset_sat(l, o->sat, true);
        }
        st = link_get(l, o->sat);
        if (!st) continue;
        st->active = true;
        if (st->mw_n == 0) st->mw_t0 = t;
        st->mw_n++;
        double d = o->mw - st->mw_mean;
        st->mw_mean += d / (double)st->mw_n;
        st->mw_m2 += d * (o->mw - st->mw_mean);
        st->mw_var_sum += o->var_mw;
    }
    for (size_t q = 0; q < l->n_sel && rc == GC_OK; q++) rc = wide_lane(l, cfg, l->sel[q].sys, obs, no);
    if (rc == GC_OK) rc = narrow_lane_filter(l, cfg, t, obs, no);
    if (rc == GC_OK) rc = narrow_lane_fix(l, cfg, t, obs, no);
    if (rc != GC_OK) {
        free(obs);
        return rc;
    }
    out->n_sats = no;
    out->zwd_a_m = l->x.data[0];
    out->zwd_b_m = l->x.data[1];
    out->sats = malloc((no ? no : 1) * sizeof *out->sats);
    if (!out->sats) {
        free(obs);
        return GC_ERR_NOMEM;
    }
    for (size_t i = 0; i < no; i++) {
        const sd_obs *o = &obs[i];
        const ge_sat_link *st = link_get(l, o->sat);
        if (!st || !st->has_wl) continue;
        out->n_wl++;
        if (!st->has_nl) continue;
        out->n_nl++;
        int64_t wl = st->wl, n1 = st->nl;
        ge_net_combo c = o->c;
        double lam1 = GC_C / c.f1, lam2 = GC_C / c.f2;
        int64_t n2 = gc_wrap_sub(n1, wl);
        out->sats[out->n_corr++] = (ge_sat_correction){
            .sat = o->sat,
            .el_deg = ge_deg(o->el),
            .wl = wl,
            .n1 = n1,
            .iono_m = (o->gf - lam1 * (double)n1 + lam2 * (double)n2) / c.gamma1,
            .nondisp_m = o->lif - c.l_nl * (double)n1 - c.k_wl * (double)wl,
            .tropo_model_m = o->tropo_model,
            .sigma_iono_m = sqrt(2.0 * o->var_phase) / c.gamma1,
            .sigma_nondisp_m = sqrt((c.alpha * c.alpha + c.beta * c.beta) * o->var_phase),
            .closed = false};
    }
    ge_link_stats *s = &l->stats;
    s->epochs++;
    s->sat_epochs += out->n_sats;
    s->wl_sat_epochs += out->n_wl;
    s->nl_sat_epochs += out->n_nl;
    if (!s->has_first_wl_s && out->n_wl >= 2) {
        s->has_first_wl_s = true;
        s->first_wl_s = ge_epoch_diff(t, t_first);
    }
    if (!s->has_first_nl_s && out->n_nl >= 4) {
        s->has_first_nl_s = true;
        s->first_nl_s = ge_epoch_diff(t, t_first);
    }
    free(obs);
    return GC_OK;
}

int ge_link_epoch_double_differences(const ge_link_epoch *e, ge_dd_correction **out, size_t *n)
{
    if (!e || !out || !n) return GC_ERR_NULL;
    *out = nullptr;
    *n = 0;
    size_t cap = e->n_corr ? e->n_corr : 1;
    ge_dd_correction *v = malloc(cap * sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    /* constellations triées par lettre, sans doublon */
    char letters[GE_NET_MAX_SYS];
    gc_constellation syss[GE_NET_MAX_SYS];
    size_t ns = 0;
    for (size_t i = 0; i < e->n_corr; i++) {
        gc_constellation s = e->sats[i].sat.sys;
        char c = gc_sys_letter(s);
        size_t k = 0;
        for (; k < ns; k++)
            if (letters[k] == c) break;
        if (k < ns || ns == GE_NET_MAX_SYS) continue;
        size_t p = ns;
        while (p > 0 && letters[p - 1] > c) {
            letters[p] = letters[p - 1];
            syss[p] = syss[p - 1];
            p--;
        }
        letters[p] = c;
        syss[p] = s;
        ns++;
    }
    size_t m = 0;
    for (size_t q = 0; q < ns; q++) {
        gc_constellation sys = syss[q];
        const ge_sat_correction *r = nullptr;
        for (size_t i = 0; i < e->n_corr; i++)
            if (e->sats[i].sat.sys == sys && (!r || gc_total_cmp(e->sats[i].el_deg, r->el_deg) >= 0)) r = &e->sats[i];
        if (!r) continue;
        for (size_t i = 0; i < e->n_corr; i++) {
            const ge_sat_correction *s = &e->sats[i];
            if (s->sat.sys != sys || sat_eq(s->sat, r->sat)) continue;
            v[m++] = (ge_dd_correction){.sat = s->sat,
                                        .reference = r->sat,
                                        .wl = gc_wrap_sub(s->wl, r->wl),
                                        .n1 = gc_wrap_sub(s->n1, r->n1),
                                        .iono_m = s->iono_m - r->iono_m,
                                        .nondisp_m = s->nondisp_m + s->tropo_model_m - r->nondisp_m - r->tropo_model_m,
                                        .sigma_iono_m = hypot(s->sigma_iono_m, r->sigma_iono_m),
                                        .sigma_nondisp_m = hypot(s->sigma_nondisp_m, r->sigma_nondisp_m),
                                        .closed = s->closed && r->closed};
        }
    }
    *out = v;
    *n = m;
    return GC_OK;
}

/* ---- Maillage -------------------------------------------------------------------------------------- */
typedef struct {
    size_t v[3];
} tri3;

static int tri_cmp(const void *x, const void *y)
{
    const tri3 *a = x, *b = y;
    for (int i = 0; i < 3; i++)
        if (a->v[i] != b->v[i]) return a->v[i] < b->v[i] ? -1 : 1;
    return 0;
}

int ge_delaunay(const double *points, size_t n, size_t **tris_out, size_t *ntri)
{
    if ((!points && n) || !tris_out || !ntri) return GC_ERR_NULL;
    *tris_out = nullptr;
    *ntri = 0;
    if (n < 3) return GC_OK;
    double min_x = 1.7976931348623157e308, min_y = 1.7976931348623157e308, max_x = -1.7976931348623157e308,
           max_y = -1.7976931348623157e308;
    for (size_t i = 0; i < n; i++) {
        min_x = fmin(min_x, points[2 * i]);
        min_y = fmin(min_y, points[2 * i + 1]);
        max_x = fmax(max_x, points[2 * i]);
        max_y = fmax(max_y, points[2 * i + 1]);
    }
    double d = fmax(fmax(max_x - min_x, max_y - min_y), 1.0) * 20.0;
    double cx = (min_x + max_x) / 2.0, cy = (min_y + max_y) / 2.0;
    double *pts = malloc((n + 3) * 2 * sizeof *pts);
    tri3 *tris = nullptr, *good = nullptr;
    size_t (*edges)[2] = nullptr;
    size_t ntr = 0, captr = 0, capg = 0, cape = 0;
    int rc = GC_OK;
    if (!pts) return GC_ERR_NOMEM;
    memcpy(pts, points, n * 2 * sizeof *pts);
    pts[2 * n] = cx - 2.0 * d;
    pts[2 * n + 1] = cy - d;
    pts[2 * n + 2] = cx + 2.0 * d;
    pts[2 * n + 3] = cy - d;
    pts[2 * n + 4] = cx;
    pts[2 * n + 5] = cy + 2.0 * d;
    if (!grow((void **)&tris, &captr, 1, sizeof *tris)) TRY(GC_ERR_NOMEM);
    tris[ntr++] = (tri3){{n, n + 1, n + 2}};
    for (size_t k = 0; k < n; k++) {
        double px = points[2 * k], py = points[2 * k + 1];
        size_t ng = 0, ne = 0;
        if (!grow((void **)&good, &capg, ntr + 1, sizeof *good)) TRY(GC_ERR_NOMEM);
        if (!grow((void **)&edges, &cape, 3 * ntr + 1, sizeof *edges)) TRY(GC_ERR_NOMEM);
        for (size_t t = 0; t < ntr; t++) {
            const size_t *tv = tris[t].v;
            double a0 = pts[2 * tv[0]], a1 = pts[2 * tv[0] + 1], b0 = pts[2 * tv[1]], b1 = pts[2 * tv[1] + 1],
                   c0 = pts[2 * tv[2]], c1 = pts[2 * tv[2] + 1];
            double ax = a0 - px, ay = a1 - py, bx = b0 - px, by = b1 - py, ccx = c0 - px, ccy = c1 - py;
            double det = (ax * ax + ay * ay) * (bx * ccy - ccx * by) - (bx * bx + by * by) * (ax * ccy - ccx * ay) +
                         (ccx * ccx + ccy * ccy) * (ax * by - bx * ay);
            double orient = (b0 - a0) * (c1 - a1) - (b1 - a1) * (c0 - a0);
            bool bad = orient > 0.0 ? det > 0.0 : det < 0.0;
            if (!bad) {
                good[ng++] = tris[t];
                continue;
            }
            size_t es[3][2] = {{tv[0], tv[1]}, {tv[1], tv[2]}, {tv[2], tv[0]}};
            for (int z = 0; z < 3; z++) {
                size_t e0 = es[z][0] < es[z][1] ? es[z][0] : es[z][1], e1 = es[z][0] < es[z][1] ? es[z][1] : es[z][0];
                size_t pos = ne;
                for (size_t q = 0; q < ne; q++)
                    if (edges[q][0] == e0 && edges[q][1] == e1) {
                        pos = q;
                        break;
                    }
                if (pos < ne) {
                    /* swap_remove */
                    edges[pos][0] = edges[ne - 1][0];
                    edges[pos][1] = edges[ne - 1][1];
                    ne--;
                } else {
                    edges[ne][0] = e0;
                    edges[ne][1] = e1;
                    ne++;
                }
            }
        }
        if (!grow((void **)&tris, &captr, ng + ne + 1, sizeof *tris)) TRY(GC_ERR_NOMEM);
        memcpy(tris, good, ng * sizeof *tris);
        ntr = ng;
        for (size_t q = 0; q < ne; q++) tris[ntr++] = (tri3){{edges[q][0], edges[q][1], k}};
    }
    size_t m = 0;
    for (size_t t = 0; t < ntr; t++) {
        if (tris[t].v[0] >= n || tris[t].v[1] >= n || tris[t].v[2] >= n) continue;
        tri3 x = tris[t];
        for (int i = 1; i < 3; i++)
            for (int j = i; j > 0 && x.v[j - 1] > x.v[j]; j--) {
                size_t s = x.v[j];
                x.v[j] = x.v[j - 1];
                x.v[j - 1] = s;
            }
        tris[m++] = x;
    }
    if (m > 1) qsort(tris, m, sizeof *tris, tri_cmp);
    {
        size_t *o = malloc((m ? m : 1) * 3 * sizeof *o);
        if (!o) TRY(GC_ERR_NOMEM);
        for (size_t t = 0; t < m; t++) memcpy(o + 3 * t, tris[t].v, 3 * sizeof *o);
        *tris_out = o;
        *ntri = m;
    }
fin:
    free(pts);
    free(tris);
    free(good);
    free(edges);
    return rc;
}

uint64_t ge_closure_stats_no_majority_total(const ge_closure_stats *s, ge_stage stage)
{
    uint64_t t = 0;
    for (int i = 0; i < GE_NET_MAX_SYS; i++)
        if (s->has_no_majority[i]) t += s->no_majority[i][stage == GE_STAGE_NARROW_LANE];
    return t;
}

uint64_t ge_closure_stats_too_few_total(const ge_closure_stats *s, ge_stage stage)
{
    uint64_t t = 0;
    for (int i = 0; i < GE_NET_MAX_SYS; i++)
        if (s->has_too_few[i]) t += s->too_few[i][stage == GE_STAGE_NARROW_LANE];
    return t;
}

void ge_net_epoch_free(ge_net_epoch *e)
{
    if (!e) return;
    for (size_t i = 0; i < e->n_links; i++) free(e->links[i].sats);
    free(e->links);
    free(e->failures);
    memset(e, 0, sizeof *e);
}

/* ---- NetCore --------------------------------------------------------------------------------------- */
void ge_net_core_free(ge_net_core *c)
{
    if (!c) return;
    for (size_t i = 0; i < c->n_links; i++) link_free(&c->links[i]);
    free(c->links);
    free(c->stations);
    free(c->triangles);
    free(c->closures);
    free(c->has_l2_station);
    free(c->l2_station);
    memset(c, 0, sizeof *c);
}

static double st_dist(const ge_net_station *st, size_t i, size_t j)
{
    double d[3];
    ge_sub(st[i].marker, st[j].marker, d);
    return ge_norm(d);
}

static bool edge_has(size_t (*e)[2], size_t n, size_t a, size_t b)
{
    for (size_t i = 0; i < n; i++)
        if (e[i][0] == a && e[i][1] == b) return true;
    return false;
}

static bool name_eq(ge_name a, const char *s, size_t n)
{
    return a.n == n && (n == 0 || (a.s && s && memcmp(a.s, s, n) == 0));
}

static bool name_listed(const ge_name *v, size_t nv, const char *s, size_t n)
{
    for (size_t i = 0; i < nv; i++)
        if (name_eq(v[i], s, n)) return true;
    return false;
}

/* Premier rang de station portant ce nom, SIZE_MAX sinon. */
static size_t station_index(const ge_net_station *st, size_t n, ge_name nom)
{
    for (size_t i = 0; i < n; i++)
        if (name_eq(nom, st[i].name, st[i].name_len)) return i;
    return SIZE_MAX;
}

int ge_net_core_move_station(ge_net_core *c, size_t i, const double marker[3])
{
    if (!c || !marker) return GC_ERR_NULL;
    if (i >= c->n_stations) return GC_NONE;
    memcpy(c->stations[i].marker, marker, 3 * sizeof *marker);
    for (size_t k = 0; k < c->n_links; k++) {
        size_t a = c->links[k].a, b = c->links[k].b;
        if (a != i && b != i) continue;
        ge_link_stats stats = c->links[k].stats;
        link_free(&c->links[k]);
        /* Comme le Rust (`Link::new`) : la liaison repart neuve, `surveillance_only` compris. */
        int rc = link_new(&c->links[k], a, b, c->stations, &c->cfg);
        c->links[k].stats = stats;
        if (rc != GC_OK) return rc;
    }
    return GC_OK;
}

static int edge_cmp(const void *x, const void *y)
{
    const size_t *a = x, *b = y;
    if (a[0] != b[0]) return a[0] < b[0] ? -1 : 1;
    if (a[1] != b[1]) return a[1] < b[1] ? -1 : 1;
    return 0;
}

int ge_net_core_new(ge_net_core *c, const ge_net_config *cfg, const ge_net_station *stations, size_t n)
{
    if (!c || !cfg || (!stations && n)) return GC_ERR_NULL;
    memset(c, 0, sizeof *c);
    c->cfg = *cfg;
    int rc = GC_OK;
    size_t *tris = nullptr, ntri = 0;
    double *pts = nullptr;
    size_t (*edges)[2] = nullptr, (*surv)[2] = nullptr, *maillees = nullptr;
    size_t ne = 0, cape = 0;
    c->stations = malloc((n ? n : 1) * sizeof *c->stations);
    c->has_l2_station = malloc((n ? n : 1) * sizeof *c->has_l2_station);
    c->l2_station = malloc((n ? n : 1) * sizeof *c->l2_station);
    if (!c->stations || !c->has_l2_station || !c->l2_station) TRY(GC_ERR_NOMEM);
    if (n) memcpy(c->stations, stations, n * sizeof *stations);
    c->n_stations = n;
    ge_band_plan_of(stations, n, cfg->systems, cfg->n_systems, &c->band_plan);
    c->has_l2_plan = ge_l2_plan(stations, n, &c->band_plan, &c->l2_plan) == GC_OK;
    ge_l2_station_plan(stations, n, &c->band_plan, cfg->l2_by_tracking, c->has_l2_station, c->l2_station);
    if (n < 2) return GC_OK;
    double cen[3] = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < n; i++) {
        double s[3];
        ge_scale(stations[i].marker, 1.0 / (double)n, s);
        ge_add(cen, s, cen);
    }
    ge_geodetic g0 = ge_geodetic_from_ecef(cen);
    pts = malloc(2 * n * sizeof *pts);
    if (!pts) TRY(GC_ERR_NOMEM);
    for (size_t i = 0; i < n; i++) {
        double d[3], e[3];
        ge_sub(stations[i].marker, cen, d);
        ge_geodetic_to_enu(&g0, d, e);
        pts[2 * i] = e[0];
        pts[2 * i + 1] = e[1];
    }
    double max = cfg->max_link_km * 1e3;
    /* Les stations de surveillance seulement n'entrent pas dans le maillage. */
    maillees = malloc(n * sizeof *maillees);
    if (!maillees) TRY(GC_ERR_NOMEM);
    size_t nm = 0;
    for (size_t i = 0; i < n; i++) {
        if (name_listed(cfg->surveillance_only, cfg->n_surveillance_only, stations[i].name, stations[i].name_len)) continue;
        pts[2 * nm] = pts[2 * i];
        pts[2 * nm + 1] = pts[2 * i + 1];
        maillees[nm++] = i;
    }
    TRY(ge_delaunay(pts, nm, &tris, &ntri));
    for (size_t t = 0; t < 3 * ntri; t++) tris[t] = maillees[tris[t]];
    size_t nt = 0;
    for (size_t t = 0; t < ntri; t++) {
        size_t *v = tris + 3 * t;
        if (st_dist(stations, v[0], v[1]) <= max && st_dist(stations, v[1], v[2]) <= max && st_dist(stations, v[0], v[2]) <= max)
            memmove(tris + 3 * nt++, v, 3 * sizeof *tris);
    }
    for (size_t t = 0; t < nt; t++) {
        size_t *v = tris + 3 * t;
        size_t es[3][2] = {{v[0], v[1]}, {v[1], v[2]}, {v[0], v[2]}};
        for (int z = 0; z < 3; z++)
            if (!edge_has(edges, ne, es[z][0], es[z][1])) {
                if (!grow((void **)&edges, &cape, ne + 1, sizeof *edges)) TRY(GC_ERR_NOMEM);
                edges[ne][0] = es[z][0];
                edges[ne][1] = es[z][1];
                ne++;
            }
    }
    for (size_t mi = 0; mi < nm; mi++) {
        size_t i = maillees[mi];
        bool touched = false;
        for (size_t q = 0; q < ne; q++)
            if (edges[q][0] == i || edges[q][1] == i) touched = true;
        if (touched) continue;
        size_t near = SIZE_MAX;
        for (size_t mj = 0; mj < nm; mj++) {
            size_t j = maillees[mj];
            if (j == i) continue;
            if (near == SIZE_MAX || gc_total_cmp(st_dist(stations, i, j), st_dist(stations, i, near)) < 0) near = j;
        }
        if (near != SIZE_MAX && st_dist(stations, i, near) <= max) {
            size_t a = i < near ? i : near, b = i < near ? near : i;
            if (!edge_has(edges, ne, a, b)) {
                if (!grow((void **)&edges, &cape, ne + 1, sizeof *edges)) TRY(GC_ERR_NOMEM);
                edges[ne][0] = a;
                edges[ne][1] = b;
                ne++;
            }
        }
    }
    if (ne > 1) qsort(edges, ne, sizeof *edges, edge_cmp);
    /* Liaisons de surveillance seulement : après celles du maillage, hors des triangles. */
    surv = malloc((cfg->n_surveillance_links ? cfg->n_surveillance_links : 1) * sizeof *surv);
    if (!surv) TRY(GC_ERR_NOMEM);
    size_t nsv = 0;
    for (size_t q = 0; q < cfg->n_surveillance_links; q++) {
        const ge_name_pair *pr = &cfg->surveillance_links[q];
        size_t i = station_index(stations, n, pr->a), j = station_index(stations, n, pr->b);
        if (i == SIZE_MAX || j == SIZE_MAX || i == j) continue;
        size_t a = i < j ? i : j, b = i < j ? j : i;
        if (edge_has(edges, ne, a, b) || edge_has(surv, nsv, a, b)) continue;
        surv[nsv][0] = a;
        surv[nsv][1] = b;
        nsv++;
    }
    c->links = calloc(ne + nsv ? ne + nsv : 1, sizeof *c->links);
    if (!c->links) TRY(GC_ERR_NOMEM);
    for (size_t k = 0; k < ne; k++) {
        TRY(link_new(&c->links[k], edges[k][0], edges[k][1], stations, cfg));
        c->n_links++;
    }
    for (size_t k = 0; k < nsv; k++) {
        TRY(link_new(&c->links[ne + k], surv[k][0], surv[k][1], stations, cfg));
        c->links[ne + k].surveillance_only = true;
        c->n_links++;
    }
    c->triangles = malloc((nt ? nt : 1) * sizeof *c->triangles);
    if (!c->triangles) TRY(GC_ERR_NOMEM);
    for (size_t t = 0; t < nt; t++) {
        size_t *v = tris + 3 * t;
        size_t pairs[3][2] = {{v[0], v[1]}, {v[1], v[2]}, {v[2], v[0]}};
        ge_triangle tr = {.stations = {v[0], v[1], v[2]}};
        bool all = true;
        for (int z = 0; z < 3 && all; z++) {
            size_t a = pairs[z][0], b = pairs[z][1];
            size_t e0 = a < b ? a : b, e1 = a < b ? b : a, pos = SIZE_MAX;
            for (size_t q = 0; q < ne; q++)
                if (edges[q][0] == e0 && edges[q][1] == e1) {
                    pos = q;
                    break;
                }
            if (pos == SIZE_MAX)
                all = false;
            else {
                tr.link[z] = pos;
                tr.sign[z] = a < b ? 1 : -1;
            }
        }
        if (all) c->triangles[c->n_triangles++] = tr;
    }
    c->closures = calloc(c->n_triangles ? c->n_triangles : 1, sizeof *c->closures);
    if (!c->closures) TRY(GC_ERR_NOMEM);
fin:
    free(tris);
    free(pts);
    free(edges);
    free(surv);
    free(maillees);
    if (rc != GC_OK) ge_net_core_free(c);
    return rc;
}

int ge_net_core_station(const ge_net_core *c, const char *name, size_t n, size_t *k)
{
    if (!c || (!name && n) || !k) return GC_ERR_NULL;
    for (size_t i = 0; i < c->n_stations; i++)
        if (c->stations[i].name_len == n && (n == 0 || memcmp(c->stations[i].name, name, n) == 0)) {
            *k = i;
            return GC_OK;
        }
    return GC_NONE;
}

int ge_net_core_link_between(const ge_net_core *c, size_t a, size_t b, size_t *link, int8_t *sign)
{
    if (!c || !link || !sign) return GC_ERR_NULL;
    for (size_t k = 0; k < c->n_links; k++) {
        if (c->links[k].a == a && c->links[k].b == b) {
            *link = k;
            *sign = 1;
            return GC_OK;
        }
        if (c->links[k].a == b && c->links[k].b == a) {
            *link = k;
            *sign = -1;
            return GC_OK;
        }
    }
    return GC_NONE;
}

bool ge_net_core_inject_integer_error(ge_net_core *c, size_t link, gc_sat sat, ge_stage stage, int64_t delta)
{
    if (!c || link >= c->n_links) return false;
    ge_sat_link *st = link_get(&c->links[link], sat);
    if (!st) return false;
    bool *has = stage == GE_STAGE_WIDE_LANE ? &st->has_wl : &st->has_nl;
    int64_t *v = stage == GE_STAGE_WIDE_LANE ? &st->wl : &st->nl;
    if (!*has) return false;
    *v = gc_wrap_add(*v, delta);
    return true;
}

/* (liaison, satellite) contrôlés et fermés : petit ensemble trié. */
typedef struct {
    size_t link;
    gc_sat sat;
} ls_key;

typedef struct {
    ls_key *v;
    size_t n, cap;
} ls_set;

static bool ls_has(const ls_set *s, size_t link, gc_sat sat)
{
    for (size_t i = 0; i < s->n; i++)
        if (s->v[i].link == link && sat_eq(s->v[i].sat, sat)) return true;
    return false;
}

static bool ls_add(ls_set *s, size_t link, gc_sat sat)
{
    if (ls_has(s, link, sat)) return true;
    if (!grow((void **)&s->v, &s->cap, s->n + 1, sizeof *s->v)) return false;
    s->v[s->n++] = (ls_key){link, sat};
    return true;
}

static bool comparable(const ge_net_core *c, const ge_triangle *tri, gc_constellation sys)
{
    uint8_t a0 = 0, b0 = 0;
    bool h0 = ge_net_link_band_pair(&c->links[tri->link[0]], sys, &a0, &b0) == GC_OK;
    for (int z = 0; z < 3; z++) {
        uint8_t a = 0, b = 0;
        bool h = ge_net_link_band_pair(&c->links[tri->link[z]], sys, &a, &b) == GC_OK;
        if (h != h0 || (h && (a != a0 || b != b0))) return false;
    }
    for (int s = 0; s < 3; s++) {
        bool has_first = false;
        gc_signal first[2];
        for (int z = 0; z < 3; z++) {
            gc_signal x[2];
            if (ge_net_link_station_signals(&c->links[tri->link[z]], sys, tri->stations[s], x) != GC_OK) continue;
            if (!has_first) {
                has_first = true;
                first[0] = x[0];
                first[1] = x[1];
            } else if (!gc_signal_eq(x[0], first[0]) || !gc_signal_eq(x[1], first[1]))
                return false;
        }
    }
    return true;
}

typedef struct {
    gc_sat sat;
    int64_t sum;
} sat_sum;

static int close_epoch(ge_net_core *c, ge_net_epoch *out)
{
    int rc = GC_OK;
    ls_set ok[2] = {{0}, {0}}, bad = {0};
    ge_closure_failure *failed = nullptr;
    size_t nf = 0, capf = 0;
    sat_sum *group = nullptr;
    for (size_t ti = 0; ti < c->n_triangles; ti++) {
        const ge_triangle *tri = &c->triangles[ti];
        const ge_net_link *l0 = &c->links[tri->link[0]];
        for (int si = 0; si < 2; si++) {
            ge_stage stage = si == 0 ? GE_STAGE_WIDE_LANE : GE_STAGE_NARROW_LANE;
            free(group);
            group = malloc((l0->n_sats ? l0->n_sats : 1) * sizeof *group);
            if (!group) TRY(GC_ERR_NOMEM);
            uint64_t incomparable = 0;
            /* sommes par satellite, groupées ensuite par constellation (ordre des clés) */
            size_t ng = 0;
            for (size_t k = 0; k < l0->n_sats; k++) {
                gc_sat sat = l0->sats[k].sat;
                int64_t sum = 0;
                bool all = true;
                for (int z = 0; z < 3; z++) {
                    int64_t v;
                    if (ge_net_link_held(&c->links[tri->link[z]], sat, stage, &v) == GC_OK)
                        sum = gc_wrap_add(sum, gc_wrap_mul(v, (int64_t)tri->sign[z]));
                    else
                        all = false;
                }
                if (all && !comparable(c, tri, sat.sys))
                    incomparable++;
                else if (all)
                    group[ng++] = (sat_sum){sat, sum};
            }
            if (si == 0)
                c->closures[ti].wl_incomparable += incomparable;
            else
                c->closures[ti].nl_incomparable += incomparable;
            for (int sys = 0; sys < GE_NET_MAX_SYS; sys++) {
                /* le groupe de la constellation, dans l'ordre des satellites */
                size_t gn = 0;
                for (size_t i = 0; i < ng; i++)
                    if ((int)group[i].sat.sys == sys) gn++;
                if (gn == 0) continue;
                /* mode : valeur la plus fréquente, la plus petite à égalité */
                int64_t mode = 0;
                size_t n_mode = 0;
                bool any = false;
                for (size_t i = 0; i < ng; i++) {
                    if ((int)group[i].sat.sys != sys) continue;
                    int64_t val = group[i].sum;
                    size_t cnt = 0;
                    for (size_t j = 0; j < ng; j++)
                        if ((int)group[j].sat.sys == sys && group[j].sum == val) cnt++;
                    int64_t nv = gc_wrap_sub(0, val), nm = gc_wrap_sub(0, mode);
                    if (!any || cnt > n_mode || (cnt == n_mode && nv > nm)) {
                        mode = val;
                        n_mode = cnt;
                        any = true;
                    }
                }
                ge_closure_stats *cs = &c->closures[ti];
                if (gn < 3 || n_mode < 2 || 2 * n_mode <= gn) {
                    if (gn < 3) {
                        cs->has_too_few[sys] = true;
                        cs->too_few[sys][si] += gn;
                    } else {
                        cs->has_no_majority[sys] = true;
                        cs->no_majority[sys][si] += gn;
                        for (size_t i = 0; i < ng; i++) {
                            if ((int)group[i].sat.sys != sys) continue;
                            if (!grow((void **)&failed, &capf, nf + 1, sizeof *failed)) TRY(GC_ERR_NOMEM);
                            failed[nf++] = (ge_closure_failure){ti, group[i].sat, stage, gc_wrap_sub(group[i].sum, mode)};
                        }
                    }
                    continue;
                }
                for (size_t i = 0; i < ng; i++) {
                    if ((int)group[i].sat.sys != sys) continue;
                    if (si == 0)
                        cs->wl_checked++;
                    else
                        cs->nl_checked++;
                    if (group[i].sum == mode) {
                        for (int z = 0; z < 3; z++)
                            if (!ls_add(&ok[si], tri->link[z], group[i].sat)) TRY(GC_ERR_NOMEM);
                    } else {
                        if (si == 0)
                            cs->wl_failed++;
                        else
                            cs->nl_failed++;
                        if (!grow((void **)&failed, &capf, nf + 1, sizeof *failed)) TRY(GC_ERR_NOMEM);
                        failed[nf++] = (ge_closure_failure){ti, group[i].sat, stage, gc_wrap_sub(group[i].sum, mode)};
                    }
                }
            }
        }
    }
    for (size_t f = 0; f < nf; f++) {
        int si = failed[f].stage == GE_STAGE_NARROW_LANE;
        const ge_triangle *tri = &c->triangles[failed[f].triangle];
        bool any = false;
        for (int z = 0; z < 3; z++)
            if (!ls_has(&ok[si], tri->link[z], failed[f].sat)) {
                any = true;
                if (!ls_add(&bad, tri->link[z], failed[f].sat)) TRY(GC_ERR_NOMEM);
            }
        if (!any)
            for (int z = 0; z < 3; z++)
                if (!ls_add(&bad, tri->link[z], failed[f].sat)) TRY(GC_ERR_NOMEM);
    }
    for (size_t i = 0; i < bad.n; i++) {
        c->links[bad.v[i].link].stats.closure_resets++;
        reset_sat(&c->links[bad.v[i].link], bad.v[i].sat, true);
    }
    for (size_t k = 0; k < out->n_links; k++) {
        ge_link_epoch *le = &out->links[k];
        size_t w = 0;
        for (size_t i = 0; i < le->n_corr; i++)
            if (!ls_has(&bad, le->link, le->sats[i].sat)) le->sats[w++] = le->sats[i];
        le->n_corr = w;
        uint64_t nclosed = 0;
        for (size_t i = 0; i < le->n_corr; i++) {
            le->sats[i].closed = ls_has(&ok[1], le->link, le->sats[i].sat);
            nclosed += le->sats[i].closed;
        }
        c->links[le->link].stats.closed_sat_epochs += nclosed;
    }
    out->failures = failed;
    out->n_failures = nf;
    failed = nullptr;
fin:
    free(group);
    free(failed);
    free(ok[0].v);
    free(ok[1].v);
    free(bad.v);
    return rc;
}

int ge_net_core_process(ge_net_core *c, ge_epoch t, const ge_epoch_obs *const *obs, size_t n_obs, const ge_nav_store *nav,
                        ge_net_epoch *out)
{
    if (!c || (!obs && n_obs) || !nav || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    int rc = GC_OK;
    station_epoch *red = calloc(c->n_stations ? c->n_stations : 1, sizeof *red);
    bool *has = calloc(c->n_stations ? c->n_stations : 1, sizeof *has);
    if (!red || !has) TRY(GC_ERR_NOMEM);
    for (size_t k = 0; k < c->n_stations; k++) {
        if (k >= n_obs || !obs[k]) continue;
        TRY(reduce(&c->stations[k], &c->cfg, obs[k], t, nav, &red[k]));
        has[k] = true;
    }
    out->links = calloc(c->n_links ? c->n_links : 1, sizeof *out->links);
    if (!out->links) TRY(GC_ERR_NOMEM);
    plans_t plans = {&c->band_plan, c->has_l2_station, c->l2_station, c->n_stations};
    for (size_t k = 0; k < c->n_links; k++) {
        ge_net_link *l = &c->links[k];
        if (!has[l->a] || !has[l->b]) {
            out->links[out->n_links++] = (ge_link_epoch){.link = k};
            continue;
        }
        TRY(link_update(l, &c->cfg, plans, k, t, &red[l->a], &red[l->b], &out->links[out->n_links]));
        out->n_links++;
    }
    TRY(close_epoch(c, out));
    c->epochs++;
fin:
    if (red)
        for (size_t k = 0; k < c->n_stations; k++) station_epoch_free(&red[k]);
    free(red);
    free(has);
    if (rc != GC_OK) ge_net_epoch_free(out);
    return rc;
}

/* ---- Corrections par base ----------------------------------------------------------------------------- */
void ge_base_corrections_free(ge_base_corrections *v, size_t n)
{
    if (!v) return;
    for (size_t i = 0; i < n; i++) free(v[i].sats);
    free(v);
}

int ge_net_core_corrections_from(const ge_net_core *c, size_t master, const ge_net_epoch *e, bool closed_only,
                                 ge_base_corrections **out, size_t *nout)
{
    if (!c || !e || !out || !nout) return GC_ERR_NULL;
    *out = nullptr;
    *nout = 0;
    size_t ns = c->n_stations > master + 1 ? c->n_stations : master + 1;
    ge_base_corrections *done = calloc(ns, sizeof *done);
    bool *is_done = calloc(ns, sizeof *is_done);
    size_t *queue = malloc(ns * sizeof *queue), *order = malloc(ns * sizeof *order);
    int rc = GC_OK;
    if (!done || !is_done || !queue || !order) TRY(GC_ERR_NOMEM);
    done[master] = (ge_base_corrections){.station = master};
    is_done[master] = true;
    size_t qh = 0, qt = 0, no = 0;
    queue[qt++] = master;
    while (qh < qt) {
        size_t cur = queue[qh++];
        for (size_t k = 0; k < e->n_links; k++) {
            const ge_link_epoch *le = &e->links[k];
            const ge_net_link *link = &c->links[le->link];
            size_t next;
            double sign;
            if (link->a == cur) {
                next = link->b;
                sign = 1.0;
            } else if (link->b == cur) {
                next = link->a;
                sign = -1.0;
            } else
                continue;
            if (next >= ns || is_done[next]) continue;
            const ge_base_corrections *from = &done[cur];
            ge_sat_correction *sats = malloc((le->n_corr ? le->n_corr : 1) * sizeof *sats);
            if (!sats) TRY(GC_ERR_NOMEM);
            size_t m = 0;
            int64_t isign = sign > 0 ? 1 : -1;
            for (size_t i = 0; i < le->n_corr; i++) {
                const ge_sat_correction *s = &le->sats[i];
                if (!(s->closed || !closed_only)) continue;
                ge_sat_correction p = {.sat = s->sat, .el_deg = s->el_deg, .closed = true};
                if (from->hops != 0) {
                    const ge_sat_correction *f = nullptr;
                    for (size_t q = 0; q < from->n_sats; q++)
                        if (sat_eq(from->sats[q].sat, s->sat)) {
                            f = &from->sats[q];
                            break;
                        }
                    if (!f) continue;
                    p = *f;
                }
                sats[m++] = (ge_sat_correction){.sat = s->sat,
                                                .el_deg = fmin(s->el_deg, p.el_deg),
                                                .wl = gc_wrap_add(p.wl, gc_wrap_mul(isign, s->wl)),
                                                .n1 = gc_wrap_add(p.n1, gc_wrap_mul(isign, s->n1)),
                                                .iono_m = p.iono_m + sign * s->iono_m,
                                                .nondisp_m = p.nondisp_m + sign * s->nondisp_m,
                                                .tropo_model_m = p.tropo_model_m + sign * s->tropo_model_m,
                                                .sigma_iono_m = hypot(p.sigma_iono_m, s->sigma_iono_m),
                                                .sigma_nondisp_m = hypot(p.sigma_nondisp_m, s->sigma_nondisp_m),
                                                .closed = p.closed && s->closed};
            }
            if (m == 0) {
                free(sats);
                continue;
            }
            done[next] = (ge_base_corrections){next, from->hops + 1, sats, m};
            is_done[next] = true;
            order[no++] = next;
            queue[qt++] = next;
        }
    }
    {
        ge_base_corrections *r = malloc((no ? no : 1) * sizeof *r);
        if (!r) TRY(GC_ERR_NOMEM);
        for (size_t i = 0; i < no; i++) {
            r[i] = done[order[i]];
            done[order[i]].sats = nullptr;
        }
        *out = r;
        *nout = no;
    }
fin:
    if (done)
        for (size_t i = 0; i < ns; i++) free(done[i].sats);
    free(done);
    free(is_done);
    free(queue);
    free(order);
    return rc;
}

/* ---- Comparaison à la vérité ---------------------------------------------------------------------------- */
typedef struct {
    double n1, n2, windup, iono, nd;
} sd_truth;

static bool amb_get(const ge_sat_record *r, gc_signal sig, double *v)
{
    char b[16];
    size_t n = gc_signal_format(sig, b, sizeof b);
    for (size_t i = 0; i < r->n_amb; i++)
        if (r->amb[i].sig.len == n && memcmp(r->amb[i].sig.s, b, n) == 0) {
            *v = (double)r->amb[i].n;
            return true;
        }
    return false;
}

static bool sd_true(const ge_epoch_record *ea, const ge_epoch_record *eb, const ge_sys_sel *sel, gc_sat sat, sd_truth *out)
{
    char id[16];
    size_t n = gc_sat_format(sat, id, sizeof id);
    const ge_sat_record *a = ge_epoch_record_sat(ea, id, n), *b = ge_epoch_record_sat(eb, id, n);
    if (!a || !b) return false;
    double nb1, na1, nb2, na2;
    if (!amb_get(b, sel->sig_b[0], &nb1) || !amb_get(a, sel->sig_a[0], &na1)) return false;
    if (!amb_get(b, sel->sig_b[1], &nb2) || !amb_get(a, sel->sig_a[1], &na2)) return false;
    out->n1 = nb1 - na1;
    out->n2 = nb2 - na2;
    out->windup = b->windup_cycles - a->windup_cycles;
    out->iono = ge_sat_record_iono_m(b, sel->combo.f1) - ge_sat_record_iono_m(a, sel->combo.f1);
    out->nd = b->tropo_m + b->orbit_m - a->tropo_m - a->orbit_m;
    return true;
}

void ge_truth_stats_compare(ge_truth_stats *s, const ge_net_core *core, const ge_net_epoch *e, const ge_network_truth *truth,
                            size_t k)
{
    if (!s || !core || !e || !truth) return;
    for (size_t li = 0; li < e->n_links; li++) {
        const ge_link_epoch *le = &e->links[li];
        const ge_net_link *link = &core->links[le->link];
        const ge_net_station *sa = &core->stations[link->a], *sb = &core->stations[link->b];
        const ge_receiver_truth *ta = ge_network_truth_receiver(truth, sa->name, sa->name_len);
        const ge_receiver_truth *tb = ge_network_truth_receiver(truth, sb->name, sb->name_len);
        if (!ta || !tb || k >= ta->n_epochs || k >= tb->n_epochs) continue;
        const ge_epoch_record *ea = &ta->epochs[k], *eb = &tb->epochs[k];
        for (size_t q = 0; q < link->n_sel; q++) {
            const ge_sys_sel *sel = &link->sel[q];
            const ge_sat_correction *r = nullptr;
            for (size_t i = 0; i < le->n_corr; i++)
                if (le->sats[i].sat.sys == sel->sys && (!r || gc_total_cmp(le->sats[i].el_deg, r->el_deg) >= 0)) r = &le->sats[i];
            if (!r) continue;
            sd_truth tr;
            if (!sd_true(ea, eb, sel, r->sat, &tr)) continue;
            for (size_t i = 0; i < le->n_corr; i++) {
                const ge_sat_correction *x = &le->sats[i];
                if (x->sat.sys != sel->sys || sat_eq(x->sat, r->sat)) continue;
                sd_truth ts;
                if (!sd_true(ea, eb, sel, x->sat, &ts)) continue;
                double turn = round(ts.windup - tr.windup);
                int64_t wl_true = gc_f64_as_i64(round((ts.n1 - ts.n2) - (tr.n1 - tr.n2)));
                int64_t n1_true = gc_f64_as_i64(round((ts.n1 - tr.n1) + turn));
                s->wl_checked++;
                s->nl_checked++;
                bool wl_ok = gc_wrap_sub(x->wl, r->wl) == wl_true;
                bool nl_ok = gc_wrap_sub(x->n1, r->n1) == n1_true;
                if (!wl_ok) s->wl_wrong++;
                if (!nl_ok) {
                    s->nl_wrong++;
                    if (x->closed && r->closed) s->nl_wrong_closed++;
                }
                if (!(wl_ok && nl_ok)) continue;
                double iono_t = ts.iono - tr.iono, nd_t = ts.nd - tr.nd;
                double d_iono = (x->iono_m - r->iono_m) - iono_t;
                double d_nd = (x->nondisp_m + x->tropo_model_m - r->nondisp_m - r->tropo_model_m) - nd_t;
                s->corrections++;
                s->sums[0] += d_iono * d_iono;
                s->sums[1] += d_nd * d_nd;
                s->sums[2] += iono_t * iono_t;
                s->sums[3] += nd_t * nd_t;
                double n = (double)s->corrections;
                s->iono_rms_m = sqrt(s->sums[0] / n);
                s->nondisp_rms_m = sqrt(s->sums[1] / n);
                s->iono_truth_rms_m = sqrt(s->sums[2] / n);
                s->nondisp_truth_rms_m = sqrt(s->sums[3] / n);
                s->iono_max_m = fmax(s->iono_max_m, fabs(d_iono));
                s->nondisp_max_m = fmax(s->nondisp_max_m, fabs(d_nd));
                double si = fmax(hypot(x->sigma_iono_m, r->sigma_iono_m), 1e-9);
                double sn = fmax(hypot(x->sigma_nondisp_m, r->sigma_nondisp_m), 1e-9);
                s->iono_max_sigma = fmax(s->iono_max_sigma, fabs(d_iono) / si);
                s->nondisp_max_sigma = fmax(s->nondisp_max_sigma, fabs(d_nd) / sn);
                s->sums[4] += cp_powi(d_iono / si, 2);
                s->sums[5] += cp_powi(d_nd / sn, 2);
                s->iono_chi2 = s->sums[4] / n;
                s->nondisp_chi2 = s->sums[5] / n;
            }
        }
    }
}
