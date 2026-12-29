/* Positionnement ponctuel précis : port de crates/gnss-engine/src/ppp.rs. */
#include "gnss_engine/ge_ppp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ge_rsx.h"
#include "gnss_codec/gc_rs.h"

#define MAX_POSTFIT_ITER 8
#define VF_ALPHA 0.05
#define VF_MAX 25.0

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

/* ---- Configuration -------------------------------------------------------------------------- */
void ge_ppp_config_default(ge_ppp_config *c)
{
    memset(c, 0, sizeof *c);
    c->mode.kind = GE_POS_STATIC;
    c->systems[0] = GC_GPS;
    c->systems[1] = GC_GALILEO;
    c->n_systems = 2;
    c->bands[0] = (ge_sys_bands){GC_GPS, {1, 2, 5}, 3};
    c->bands[1] = (ge_sys_bands){GC_GALILEO, {1, 5, 7}, 3};
    c->bands[2] = (ge_sys_bands){GC_GLONASS, {1, 2}, 2};
    c->bands[3] = (ge_sys_bands){GC_BEIDOU, {2, 7, 6}, 3};
    c->bands[4] = (ge_sys_bands){GC_QZSS, {1, 2, 5}, 3};
    c->n_bands = 5;
    c->elevation_mask_deg = 10.0;
    c->sigma_code = 0.3;
    c->sigma_phase = 0.003;
    c->glonass_code_factor = 2.0;
    c->q_ztd = 3e-8;
    c->q_iono = 1e-3;
    c->sigma0_pos = 30.0;
    c->sigma0_ztd = 0.15;
    c->sigma0_iono = 10.0;
    c->sigma0_amb = 100.0;
    c->max_gap_s = 60.0;
    c->outlier_sigma = 4.0;
    c->gf_slip_m = 0.05;
    c->mw_slip_cycles = 2.0;
    c->noise_correlation_s = 5.0;
    c->tides = true;
    c->windup = true;
    c->humidity = 0.7;
    c->use_code_bias = true;
    c->use_phase_bias = false;
    c->has_ar = false;
    ge_ar_config_default(&c->ar);
    c->has_iono_gm = false;
}

double ge_iono_mapping(double el)
{
    double re = 6371000.0, h = 350000.0;
    double x = (re / (re + h)) * cos(fmax(el, 0.0));
    return 1.0 / sqrt(fmax(1.0 - x * x, 1e-6));
}

const uint32_t *ge_signal_priority(gc_constellation sys, uint8_t band, size_t *n)
{
    static const uint32_t G1[] = {'C', 'W', 'P', 'X', 'S', 'L', 'Y', 'M'};
    static const uint32_t G2[] = {'W', 'L', 'X', 'S', 'C', 'P', 'Y', 'M', 'D'};
    static const uint32_t QXI[] = {'Q', 'X', 'I'};
    static const uint32_t CP[] = {'C', 'P'};
    static const uint32_t E1[] = {'C', 'X', 'B', 'A', 'Z'};
    static const uint32_t IXQ[] = {'I', 'X', 'Q'};
    static const uint32_t PXD[] = {'P', 'X', 'D'};
    static const uint32_t J1[] = {'C', 'X', 'S', 'L'};
    static const uint32_t J2[] = {'L', 'X', 'S'};
    static const uint32_t J6[] = {'X', 'L', 'S'};
    static const uint32_t S1[] = {'C'};
#define R(a)                                                                                       \
    do {                                                                                           \
        *n = sizeof a / sizeof a[0];                                                               \
        return a;                                                                                  \
    } while (0)
    switch (sys) {
    case GC_GPS:
        if (band == 1) R(G1);
        if (band == 2) R(G2);
        if (band == 5) R(QXI);
        break;
    case GC_GLONASS:
        if (band == 1 || band == 2) R(CP);
        if (band == 3) R(QXI);
        break;
    case GC_GALILEO:
        if (band == 1 || band == 6) R(E1);
        if (band == 5 || band == 7 || band == 8) R(QXI);
        break;
    case GC_BEIDOU:
        if (band == 2 || band == 7 || band == 6) R(IXQ);
        if (band == 1 || band == 5) R(PXD);
        break;
    case GC_QZSS:
        if (band == 1) R(J1);
        if (band == 2) R(J2);
        if (band == 5) R(QXI);
        if (band == 6) R(J6);
        break;
    case GC_SBAS:
        if (band == 1) R(S1);
        if (band == 5) R(QXI);
        break;
    default: break;
    }
#undef R
    *n = 0;
    return nullptr;
}

/* ---- Clés d'état ---------------------------------------------------------------------------- */
bool ge_state_key_eq(ge_state_key a, ge_state_key b)
{
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case GE_SK_POS: return a.k == b.k;
    case GE_SK_CLK: return a.sys == b.sys;
    case GE_SK_ZTD: return true;
    case GE_SK_IONO: return sat_eq(a.sat, b.sat);
    case GE_SK_AMB: return sat_eq(a.sat, b.sat) && a.band == b.band;
    default: return a.sys == b.sys && a.band == b.band;
    }
}
ge_state_key ge_sk_pos(uint8_t k) { return (ge_state_key){GE_SK_POS, k, GC_GPS, {GC_GPS, 0}, 0}; }
ge_state_key ge_sk_clk(gc_constellation s) { return (ge_state_key){GE_SK_CLK, 0, s, {GC_GPS, 0}, 0}; }
ge_state_key ge_sk_ztd(void) { return (ge_state_key){GE_SK_ZTD, 0, GC_GPS, {GC_GPS, 0}, 0}; }
ge_state_key ge_sk_iono(gc_sat s) { return (ge_state_key){GE_SK_IONO, 0, GC_GPS, s, 0}; }
ge_state_key ge_sk_amb(gc_sat s, uint8_t b) { return (ge_state_key){GE_SK_AMB, 0, GC_GPS, s, b}; }
ge_state_key ge_sk_ifb(gc_constellation s, uint8_t b) { return (ge_state_key){GE_SK_IFB, 0, s, {GC_GPS, 0}, b}; }

size_t ge_ppp_index(const ge_ppp *p, ge_state_key key)
{
    for (size_t i = 0; i < p->n_keys; i++)
        if (ge_state_key_eq(p->keys[i], key)) return i;
    return SIZE_MAX;
}

#define X(i) (p->x.data[(i)])
#define PP(i, j) CP_AT(&p->p, (i), (j))

int ge_ppp_state(const ge_ppp *p, ge_state_key key, double *out)
{
    size_t i = ge_ppp_index(p, key);
    if (i == SIZE_MAX) return GC_NONE;
    *out = X(i);
    return GC_OK;
}

int ge_ppp_variance(const ge_ppp *p, ge_state_key key, double *out)
{
    size_t i = ge_ppp_index(p, key);
    if (i == SIZE_MAX) return GC_NONE;
    *out = PP(i, i);
    return GC_OK;
}

/* `add_state` : indice de l'état ; SIZE_MAX si la mémoire manque. */
static size_t add_state(ge_ppp *p, ge_state_key key, double value, double var)
{
    size_t i = ge_ppp_index(p, key);
    if (i != SIZE_MAX) {
        X(i) = value;
        size_t n = p->p.nrows;
        for (size_t j = 0; j < n; j++) {
            PP(i, j) = 0.0;
            PP(j, i) = 0.0;
        }
        PP(i, i) = var;
        return i;
    }
    size_t n = p->n_keys;
    if (!grow((void **)&p->keys, &p->cap_keys, n + 1, sizeof *p->keys)) return SIZE_MAX;
    cp_mat x = {0}, pm = {0};
    if (cp_mat_zeros(&x, n + 1, 1) || cp_mat_zeros(&pm, n + 1, n + 1)) {
        cp_mat_free(&x);
        cp_mat_free(&pm);
        return SIZE_MAX;
    }
    for (size_t r = 0; r < n; r++) x.data[r] = X(r);
    x.data[n] = value;
    for (size_t c = 0; c < n; c++)
        for (size_t r = 0; r < n; r++) CP_AT(&pm, r, c) = PP(r, c);
    CP_AT(&pm, n, n) = var;
    cp_mat_free(&p->x);
    cp_mat_free(&p->p);
    p->x = x;
    p->p = pm;
    p->keys[p->n_keys++] = key;
    return n;
}

static bool remove_state(ge_ppp *p, ge_state_key key)
{
    size_t i = ge_ppp_index(p, key);
    if (i == SIZE_MAX) return true;
    size_t n = p->n_keys;
    cp_mat x = {0}, pm = {0};
    if (cp_mat_zeros(&x, n - 1, 1) || cp_mat_zeros(&pm, n - 1, n - 1)) {
        cp_mat_free(&x);
        cp_mat_free(&pm);
        return false;
    }
    for (size_t r = 0, rr = 0; r < n; r++) {
        if (r == i) continue;
        x.data[rr] = X(r);
        for (size_t c = 0, cc = 0; c < n; c++) {
            if (c == i) continue;
            CP_AT(&pm, rr, cc) = PP(r, c);
            cc++;
        }
        rr++;
    }
    cp_mat_free(&p->x);
    cp_mat_free(&p->p);
    p->x = x;
    p->p = pm;
    memmove(&p->keys[i], &p->keys[i + 1], (n - i - 1) * sizeof *p->keys);
    p->n_keys--;
    return true;
}

int ge_ppp_position(const ge_ppp *p, double out[3])
{
    double v[3];
    for (uint8_t k = 0; k < 3; k++)
        if (ge_ppp_state(p, ge_sk_pos(k), &v[k]) != GC_OK) return GC_NONE;
    memcpy(out, v, sizeof v);
    return GC_OK;
}

int ge_ppp_new(ge_ppp *p, const ge_ppp_config *cfg)
{
    if (!p || !cfg) return GC_ERR_NULL;
    memset(p, 0, sizeof *p);
    p->cfg = *cfg;
    p->vf_code = 1.0;
    p->vf_phase = 1.0;
    if (cfg->mode.kind == GE_POS_FIXED)
        for (uint8_t k = 0; k < 3; k++)
            if (add_state(p, ge_sk_pos(k), cfg->mode.fixed[k], 1e-12) == SIZE_MAX) {
                ge_ppp_free(p);
                return GC_ERR_NOMEM;
            }
    return GC_OK;
}

void ge_ppp_free(ge_ppp *p)
{
    if (!p) return;
    cp_mat_free(&p->x);
    cp_mat_free(&p->p);
    free(p->keys);
    free(p->tracks);
    if (p->has_solution) ge_ppp_solution_free(&p->solution);
    ge_ar_memory_free(&p->ar_mem);
    memset(p, 0, sizeof *p);
}

int ge_ppp_reset(ge_ppp *p)
{
    if (!p) return GC_ERR_NULL;
    ge_ppp_config cfg = p->cfg;
    ge_ppp_free(p);
    return ge_ppp_new(p, &cfg);
}

/* ---- Solution ------------------------------------------------------------------------------- */
void ge_ppp_solution_free(ge_ppp_solution *s)
{
    if (!s) return;
    free(s->clk);
    for (size_t i = 0; i < s->n_sats; i++) free(s->sats[i].residuals);
    free(s->sats);
    if (s->has_ar) ge_ar_summary_free(&s->ar);
    memset(s, 0, sizeof *s);
}

int ge_ppp_solution_clone(ge_ppp_solution *dst, const ge_ppp_solution *src)
{
    if (!dst || !src) return GC_ERR_NULL;
    ge_ppp_solution s = *src;
    s.clk = nullptr;
    s.sats = nullptr;
    s.n_sats = 0;
    s.has_ar = false;
    s.clk = malloc((src->n_clk + 1) * sizeof *s.clk);
    s.sats = calloc(src->n_sats + 1, sizeof *s.sats);
    if (!s.clk || !s.sats) goto nomem;
    if (src->n_clk) memcpy(s.clk, src->clk, src->n_clk * sizeof *s.clk);
    for (size_t i = 0; i < src->n_sats; i++) {
        s.sats[i] = src->sats[i];
        s.sats[i].residuals = malloc((src->sats[i].n_residuals + 1) * sizeof *s.sats[i].residuals);
        s.n_sats = i + 1;
        if (!s.sats[i].residuals) goto nomem;
        if (src->sats[i].n_residuals)
            memcpy(s.sats[i].residuals, src->sats[i].residuals, src->sats[i].n_residuals * sizeof *s.sats[i].residuals);
    }
    if (src->has_ar) {
        if (ge_ar_summary_clone(&s.ar, &src->ar) != GC_OK) goto nomem;
        s.has_ar = true;
    }
    *dst = s;
    return GC_OK;
nomem:
    ge_ppp_solution_free(&s);
    return GC_ERR_NOMEM;
}

ge_geodetic ge_ppp_solution_geodetic(const ge_ppp_solution *s) { return ge_geodetic_from_ecef(s->pos); }

/* ---- Préparation ------------------------------------------------------------------------------- */
typedef struct {
    uint8_t band;
    gc_signal sig;
    bool has_code, has_phase;
    double code, phase, lambda, gamma;
    bool has_lock;
    uint64_t lock_ms;
    bool slip_flag, half_cycle;
} band_obs;

typedef struct {
    gc_sat sat;
    gc_constellation sys;
    band_obs bands[GE_PPP_MAX_BANDS];
    size_t nb;
    ge_sat_state state;
    ge_epoch t_tx;
} prepared;

static const ge_sys_bands *bands_of(const ge_ppp *p, gc_constellation sys)
{
    for (size_t i = 0; i < p->cfg.n_bands; i++)
        if (p->cfg.bands[i].sys == sys) return &p->cfg.bands[i];
    return nullptr;
}

static bool sys_in(const gc_constellation *v, size_t n, gc_constellation s)
{
    for (size_t i = 0; i < n; i++)
        if (v[i] == s) return true;
    return false;
}

static size_t select_bands(const ge_ppp *p, const ge_sat_obs *so, bool has_ch, int8_t ch, band_obs *out)
{
    const ge_sys_bands *bs = bands_of(p, so->sat.sys);
    if (!bs || bs->n == 0) return 0;
    double f_ref;
    if (gc_frequency(so->sat.sys, bs->bands[0], has_ch, ch, &f_ref) != GC_OK) return 0;
    size_t n = 0;
    for (size_t i = 0; i < bs->n; i++) {
        uint8_t band = bs->bands[i];
        double f;
        if (gc_frequency(so->sat.sys, band, has_ch, ch, &f) != GC_OK) continue;
        size_t np;
        const uint32_t *prio = ge_signal_priority(so->sat.sys, band, &np);
        const ge_obs_signal *best = nullptr;
        for (size_t a = 0; a < np && !best; a++)
            for (size_t k = 0; k < so->n_signals && !best; k++) {
                const ge_obs_signal *s = &so->signals[k];
                if (s->sig.band == band && s->sig.attr == prio[a] && s->has_code && s->has_phase) best = s;
            }
        for (size_t k = 0; k < so->n_signals && !best; k++)
            if (so->signals[k].sig.band == band && so->signals[k].has_code) best = &so->signals[k];
        if (!best) continue;
        out[n++] = (band_obs){band,           best->sig,     best->has_code, best->has_phase, best->code,
                              best->phase,    GC_C / f,      (f_ref / f) * (f_ref / f),       best->has_lock,
                              best->lock_ms,  best->slip,    best->half_cycle};
    }
    return n;
}

static bool sat_state_tx(const ge_sat_provider *prov, gc_sat sat, ge_epoch t, double code, ge_epoch *t_tx_out,
                         ge_sat_state *out)
{
    ge_epoch t_tx = ge_epoch_add_secs(t, -(code / GC_C));
    ge_sat_state s0, s;
    if (ge_provider_sat_state(prov, sat, t_tx, &s0) != GC_OK) return false;
    t_tx = ge_epoch_add_secs(t_tx, -s0.clk);
    if (ge_provider_sat_state(prov, sat, t_tx, &s) != GC_OK) return false;
    t_tx = ge_epoch_add_secs(ge_epoch_add_secs(t, -(code / GC_C)), -s.clk);
    if (ge_provider_sat_state(prov, sat, t_tx, out) != GC_OK) return false;
    *t_tx_out = t_tx;
    return true;
}

static size_t prepare(const ge_ppp *p, const ge_epoch_obs *obs, const ge_sat_provider *prov, prepared *out)
{
    size_t n = 0;
    for (size_t i = 0; i < obs->n_sats; i++) {
        const ge_sat_obs *so = &obs->sats[i];
        if (!sys_in(p->cfg.systems, p->cfg.n_systems, so->sat.sys)) continue;
        bool has_ch = so->has_glo_channel;
        int8_t ch = so->glo_channel;
        if (!has_ch) has_ch = ge_provider_glo_channel(prov, so->sat, &ch) == GC_OK;
        prepared q;
        memset(&q, 0, sizeof q);
        q.nb = select_bands(p, so, has_ch, ch, q.bands);
        if (q.nb == 0 || !q.bands[0].has_code) continue;
        if (!sat_state_tx(prov, so->sat, obs->t, q.bands[0].code, &q.t_tx, &q.state)) continue;
        if (!isfinite(q.state.pos[0]) || !isfinite(q.state.pos[1]) || !isfinite(q.state.pos[2])) continue;
        q.sat = so->sat;
        q.sys = so->sat.sys;
        out[n++] = q;
    }
    return n;
}

static void set_err(ge_ppp_error *err, ge_ppp_error_kind kind, size_t n, const char *detail)
{
    if (!err) return;
    err->kind = kind;
    err->n = n;
    switch (kind) {
    case GE_PPP_NOT_ENOUGH_SATS:
        snprintf(err->msg, sizeof err->msg, "pas assez de satellites utilisables (%zu)", n);
        break;
    case GE_PPP_INIT: snprintf(err->msg, sizeof err->msg, "initialisation impossible : %s", detail); break;
    default: snprintf(err->msg, sizeof err->msg, "mise \xc3\xa0 jour impossible : %s", detail); break;
    }
}

/* ---- Position par les codes ------------------------------------------------------------------ */
static int cmp_sys(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static int spp(const ge_ppp *p, const prepared *prep, size_t np, ge_epoch t, double pos_out[3],
               gc_constellation *sys_out, double *clk_out, size_t *n_sys, ge_ppp_error *err)
{
    int sys[GC_N_CONSTELLATIONS + 1];
    size_t ns = 0;
    for (size_t i = 0; i < np; i++) {
        bool dup = false;
        for (size_t k = 0; k < ns; k++) dup |= sys[k] == (int)prep[i].sys;
        if (!dup) sys[ns++] = (int)prep[i].sys;
    }
    qsort(sys, ns, sizeof *sys, cmp_sys);
    size_t nx = 3 + ns;
    cp_mat x = {0}, ata = {0}, atb = {0}, h = {0}, ht = {0}, hh = {0}, dx = {0};
    cp_lu lu = {0};
    int rc = GC_ERR_NOMEM;
    if (cp_mat_zeros(&x, nx, 1)) goto done;
    double p0[3];
    if (ge_ppp_position(p, p0) == GC_OK) memcpy(x.data, p0, sizeof p0);
    double mask = ge_rad(p->cfg.elevation_mask_deg);
    for (int iter = 0; iter < 12; iter++) {
        double pos[3] = {x.data[0], x.data[1], x.data[2]};
        bool near_earth = ge_norm(pos) > 6.0e6;
        ge_geodetic geo = {0};
        if (near_earth) geo = ge_geodetic_from_ecef(pos);
        if (cp_mat_zeros(&ata, nx, nx) || cp_mat_zeros(&atb, nx, 1)) goto done;
        size_t nrows = 0;
        for (size_t i = 0; i < np; i++) {
            const prepared *q = &prep[i];
            double e[3];
            double rho = ge_geometric_range(pos, q->state.pos, e, nullptr);
            double el = GE_FRAC_PI_2, trop = 0.0;
            if (near_earth) {
                ge_azimuth_elevation(&geo, pos, q->state.pos, nullptr, &el);
                if (el < mask) continue;
                double zhd, zwd, mh, mw;
                ge_saastamoinen_zenith(&geo, p->cfg.humidity, &zhd, &zwd);
                ge_niell_mapping(&geo, el, ge_day_of_year(t), &mh, &mw);
                trop = zhd * mh + zwd * mw;
            }
            const band_obs *b0 = &q->bands[0];
            if (!b0->has_code) continue;
            double p0c = b0->code, f0;
            if (gc_frequency(q->sys, b0->band, false, 0, &f0) != GC_OK) f0 = GC_C / b0->lambda;
            double code = p0c;
            if (q->nb > 1 && q->bands[1].has_code) {
                double p1 = q->bands[1].code, f1 = GC_C / q->bands[1].lambda;
                code = (f0 * f0 * p0c - f1 * f1 * p1) / (f0 * f0 - f1 * f1);
            }
            size_t si = 0;
            while (sys[si] != (int)q->sys) si++;
            if (cp_mat_zeros(&h, nx, 1)) goto done;
            h.data[0] = -e[0];
            h.data[1] = -e[1];
            h.data[2] = -e[2];
            h.data[3 + si] = 1.0;
            double v = code - (rho - GC_C * q->state.clk + x.data[3 + si] + trop);
            double w = cp_powi(fmax(sin(el), 0.1), 2);
            if (cp_mat_transpose(&ht, &h) || cp_mat_mul(&hh, &h, &ht) || cp_mat_scale(&hh, &hh, w) ||
                cp_mat_add(&ata, &ata, &hh) || cp_mat_scale(&h, &h, v * w) || cp_mat_add(&atb, &atb, &h))
                goto done;
            nrows++;
        }
        if (nrows < nx) {
            set_err(err, GE_PPP_NOT_ENOUGH_SATS, nrows, "");
            rc = GC_ERR_DOMAIN;
            goto done;
        }
        cp_lu_free(&lu);
        if (cp_lu_new(&lu, &ata)) goto done;
        int r = cp_lu_solve(&dx, &lu, &atb);
        if (r == GC_NONE) {
            set_err(err, GE_PPP_INIT, 0, "syst\xc3\xa8me singulier");
            rc = GC_ERR_DOMAIN;
            goto done;
        }
        if (r != GC_OK) goto done;
        if (cp_mat_add(&x, &x, &dx)) goto done;
        if (sqrt(cp_dot(dx.data, 1, dx.data, 1, 3)) < 1e-4 && iter > 0) break;
    }
    double pos[3] = {x.data[0], x.data[1], x.data[2]};
    if (ge_norm(pos) < 6.0e6 || ge_norm(pos) > 7.0e6) {
        char b[96], d[128];
        gc_fmt_fixed(b, sizeof b, ge_norm(pos), 0, 0, false);
        snprintf(d, sizeof d, "position aberrante (%s m)", b);
        set_err(err, GE_PPP_INIT, 0, d);
        rc = GC_ERR_DOMAIN;
        goto done;
    }
    memcpy(pos_out, pos, sizeof pos);
    for (size_t i = 0; i < ns; i++) {
        sys_out[i] = (gc_constellation)sys[i];
        clk_out[i] = x.data[3 + i];
    }
    *n_sys = ns;
    rc = GC_OK;
done:
    cp_mat_free(&x);
    cp_mat_free(&ata);
    cp_mat_free(&atb);
    cp_mat_free(&h);
    cp_mat_free(&ht);
    cp_mat_free(&hh);
    cp_mat_free(&dx);
    cp_lu_free(&lu);
    return rc;
}

/* ---- Suivi et sauts de cycle -------------------------------------------------------------------- */
static ge_sat_track *track_of(ge_ppp *p, gc_sat sat, bool create)
{
    for (size_t i = 0; i < p->n_tracks; i++)
        if (sat_eq(p->tracks[i].sat, sat)) return &p->tracks[i];
    if (!create || !grow((void **)&p->tracks, &p->cap_tracks, p->n_tracks + 1, sizeof *p->tracks)) return nullptr;
    ge_sat_track *t = &p->tracks[p->n_tracks++];
    memset(t, 0, sizeof *t);
    t->sat = sat;
    return t;
}

static ge_track_band *tb_of(ge_sat_track *t, uint8_t band, bool create)
{
    for (size_t i = 0; i < t->nb; i++)
        if (t->b[i].band == band) return &t->b[i];
    if (!create || t->nb == GE_TRACK_MAX_BANDS) return nullptr;
    ge_track_band *b = &t->b[t->nb++];
    memset(b, 0, sizeof *b);
    b->band = band;
    return b;
}

static bool u8_in(const uint8_t *v, size_t n, uint8_t x)
{
    for (size_t i = 0; i < n; i++)
        if (v[i] == x) return true;
    return false;
}

/* `detect_slips` : bandes touchées dans slipped (rend leur nombre) ; -1 si la mémoire manque. */
static int detect_slips(ge_ppp *p, const prepared *q, ge_epoch t, uint8_t *slipped)
{
    ge_sat_track *tr = track_of(p, q->sat, true);
    if (!tr) return -1;
    size_t ns = 0;
    double dt = tr->has_last_t ? ge_epoch_diff(t, tr->last_t) : INFINITY;
    bool gap = dt > p->cfg.max_gap_s;
    uint8_t forced[GE_TRACK_MAX_BANDS];
    size_t nf = tr->n_force_slip;
    memcpy(forced, tr->force_slip, nf);
    tr->n_force_slip = 0;
    for (size_t i = 0; i < q->nb; i++) {
        const band_obs *b = &q->bands[i];
        bool slip = gap || b->slip_flag || u8_in(forced, nf, b->band);
        ge_track_band *tb = tb_of(tr, b->band, true);
        if (!tb) return -1;
        if (tb->has_half && tb->half != b->half_cycle) slip = true;
        tb->has_half = true;
        tb->half = b->half_cycle;
        if (b->has_lock && tb->has_lock) {
            if (b->lock_ms < tb->lock_ms || (double)b->lock_ms < dt * 1e3 * 0.9) slip = true;
        } else if (b->has_lock) {
            if (isfinite(dt) && (double)b->lock_ms < dt * 1e3 * 0.9) slip = true;
        }
        if (b->has_lock) {
            tb->has_lock = true;
            tb->lock_ms = b->lock_ms;
        }
        if (slip) slipped[ns++] = b->band;
    }
    if (q->nb >= 2) {
        const band_obs *b0 = &q->bands[0], *b1 = &q->bands[1];
        if (b0->has_phase && b1->has_phase) {
            double l0 = b0->phase, l1 = b1->phase;
            double gf = l0 * b0->lambda - l1 * b1->lambda;
            if (tr->has_gf) {
                /* Coefficient d'une époque de 30 s, gardé à cadence plus rapide. */
                double dt_eff = fmax(dt, 30.0);
                double thr = p->cfg.gf_slip_m * fmin(1.0 + dt_eff / 30.0, 10.0);
                if (fabs(gf - tr->gf) > thr && !gap) {
                    if (!u8_in(slipped, ns, b0->band)) slipped[ns++] = b0->band;
                    if (!u8_in(slipped, ns, b1->band)) slipped[ns++] = b1->band;
                }
            }
            tr->has_gf = true;
            tr->gf = gf;
            if (b0->has_code && b1->has_code) {
                double p0 = b0->code, p1 = b1->code;
                double f0 = GC_C / b0->lambda, f1 = GC_C / b1->lambda;
                double lam_wl = GC_C / (f0 - f1);
                double mw = (f0 * l0 * b0->lambda - f1 * l1 * b1->lambda) / (f0 - f1) - (f0 * p0 + f1 * p1) / (f0 + f1);
                double mw_cyc = mw / lam_wl;
                if (tr->has_mw && !gap && tr->mw_n >= 2 && ge_epoch_diff(t, tr->mw_t0) >= p->cfg.noise_correlation_s) {
                    double mean = tr->mw_mean, var = tr->mw_var;
                    size_t n = tr->mw_n;
                    double sd = fmax(sqrt(var), 0.5);
                    if (fabs(mw_cyc - mean) > fmax(p->cfg.mw_slip_cycles, 4.0 * sd)) {
                        if (!u8_in(slipped, ns, b0->band)) slipped[ns++] = b0->band;
                        if (!u8_in(slipped, ns, b1->band)) slipped[ns++] = b1->band;
                        tr->mw_mean = mw_cyc;
                        tr->mw_var = 1.0;
                        tr->mw_n = 1;
                        tr->mw_t0 = t;
                    } else {
                        double n1 = (double)(n + 1);
                        double mean1 = mean + (mw_cyc - mean) / n1;
                        double var1 = var + ((mw_cyc - mean) * (mw_cyc - mean1) - var) / n1;
                        tr->mw_mean = mean1;
                        tr->mw_var = fmax(var1, 0.01);
                        tr->mw_n = n + 1;
                    }
                } else if (tr->has_mw && !gap) {
                    double mean = tr->mw_mean, var = tr->mw_var;
                    size_t n = tr->mw_n;
                    double n1 = (double)(n + 1);
                    double mean1 = mean + (mw_cyc - mean) / n1;
                    double var1 = var + ((mw_cyc - mean) * (mw_cyc - mean1) - var) / n1;
                    tr->mw_mean = mean1;
                    tr->mw_var = fmax(var1, 0.01);
                    tr->mw_n = n + 1;
                } else {
                    tr->has_mw = true;
                    tr->mw_mean = mw_cyc;
                    tr->mw_var = 1.0;
                    tr->mw_n = 1;
                    tr->mw_t0 = t;
                }
            }
        }
    }
    if (ns) {
        tr->has_mw = false;
        if (ns >= 2) tr->has_gf = false;
        for (size_t i = 0; i < ns; i++) {
            ge_track_band *tb = tb_of(tr, slipped[i], true);
            if (!tb) return -1;
            if (!tb->has_arc) {
                tb->has_arc = true;
                tb->arc = 0;
            }
            tb->arc++;
            tb->has_arc_epochs = true;
            tb->arc_epochs = 0;
            tb->has_arc_t0 = true;
            tb->arc_t0 = t;
        }
    }
    for (size_t i = 0; i < q->nb; i++) {
        ge_track_band *tb = tb_of(tr, q->bands[i].band, true);
        if (!tb) return -1;
        if (!tb->has_arc_t0) {
            tb->has_arc_t0 = true;
            tb->arc_t0 = t;
        }
        if (!tb->has_arc_epochs) {
            tb->has_arc_epochs = true;
            tb->arc_epochs = 0;
        }
        tb->arc_epochs++;
    }
    tr->has_last_t = true;
    tr->last_t = t;
    return (int)ns;
}

static bool drop_sat(ge_ppp *p, gc_sat sat)
{
    for (size_t i = 0; i < p->n_keys;) {
        ge_state_key k = p->keys[i];
        if ((k.kind == GE_SK_IONO || k.kind == GE_SK_AMB) && sat_eq(k.sat, sat)) {
            if (!remove_state(p, k)) return false;
        } else {
            i++;
        }
    }
    for (size_t i = 0; i < p->n_tracks; i++)
        if (sat_eq(p->tracks[i].sat, sat)) {
            memmove(&p->tracks[i], &p->tracks[i + 1], (p->n_tracks - i - 1) * sizeof *p->tracks);
            p->n_tracks--;
            break;
        }
    return true;
}

/* ---- Époque ------------------------------------------------------------------------------------- */
typedef struct {
    gc_sat key_sat;
    uint8_t band;
    bool is_phase;
    ge_hcoef h[8];
    size_t nh;
    double v, r;
    bool fresh;
} row_t;

typedef struct {
    double az, el, e[3], rho, mh, mw;
} geom_t;

/* Lignes laissées hors du test a posteriori : une phase dont l'ambiguïté vient d'être créée (son
 * résidu y passe tout entier) et les pseudo-observations externes (bande 0). Un code neuf, lui,
 * est testé : l'ionosphère neuve n'absorbe que l'écart entre ses deux bandes. */
static bool postfit_exempt(const row_t *rw) { return rw->fresh && (rw->is_phase || rw->band == 0); }

int ge_ppp_process(ge_ppp *p, const ge_epoch_obs *obs, const ge_sat_provider *prov, ge_ppp_solution *sol,
                   ge_ppp_error *err)
{
    return ge_ppp_process_with(p, obs, prov, nullptr, sol, err);
}

static double hph_of(const ge_ppp *p, const row_t *row)
{
    double hph = 0.0;
    for (size_t a = 0; a < row->nh; a++)
        for (size_t b = 0; b < row->nh; b++) hph += row->h[a].h * PP(row->h[a].i, row->h[b].i) * row->h[b].h;
    return hph;
}

int ge_ppp_process_with(ge_ppp *p, const ge_epoch_obs *obs, const ge_sat_provider *prov, const ge_iono_model *iono,
                        ge_ppp_solution *sol, ge_ppp_error *err)
{
    if (!p || !obs || !prov || !sol) return GC_ERR_NULL;
    memset(sol, 0, sizeof *sol);
    ge_epoch t = obs->t;
    int rc = GC_ERR_NOMEM;
    prepared *prep = malloc((obs->n_sats + 1) * sizeof *prep);
    geom_t *geom = malloc((obs->n_sats + 1) * sizeof *geom);
    size_t *usable = malloc((obs->n_sats + 1) * sizeof *usable);
    uint8_t(*slips)[GE_TRACK_MAX_BANDS + 2] = calloc(obs->n_sats + 1, sizeof *slips);
    size_t *n_slips = calloc(obs->n_sats + 1, sizeof *n_slips);
    size_t max_rows = obs->n_sats * 2 * GE_PPP_MAX_BANDS + obs->n_sats * 2 + 4;
    row_t *rows = malloc(max_rows * sizeof *rows);
    bool *active = nullptr;
    double *post = nullptr;
    size_t *m_idx = nullptr;
    cp_mat x0 = {0}, p0 = {0}, hm = {0}, v = {0}, r = {0}, hmt = {0}, pht = {0}, s = {0}, ch = {0}, phtt = {0},
           kx = {0}, kg = {0}, dx = {0}, ikh = {0}, t1 = {0}, t2 = {0}, kgt = {0}, ikht = {0}, sinv = {0};
    ge_ar_result ar;
    bool has_ar = false;
    memset(&ar, 0, sizeof ar);
    if (!prep || !geom || !usable || !slips || !n_slips || !rows) goto done;
    size_t np = prepare(p, obs, prov, prep);
    if (np < 4) {
        set_err(err, GE_PPP_NOT_ENOUGH_SATS, np, "");
        rc = GC_ERR_DOMAIN;
        goto done;
    }
    double tmp3[3];
    if (ge_ppp_position(p, tmp3) != GC_OK) {
        double pos[3], clks[GC_N_CONSTELLATIONS];
        gc_constellation syss[GC_N_CONSTELLATIONS];
        size_t nsys = 0;
        rc = spp(p, prep, np, t, pos, syss, clks, &nsys, err);
        if (rc != GC_OK) goto done;
        rc = GC_ERR_NOMEM;
        for (uint8_t k = 0; k < 3; k++)
            if (add_state(p, ge_sk_pos(k), pos[k], cp_powi(p->cfg.sigma0_pos, 2)) == SIZE_MAX) goto done;
        for (size_t i = 0; i < nsys; i++)
            if (add_state(p, ge_sk_clk(syss[i]), clks[i], 1e8) == SIZE_MAX) goto done;
    }
    double dt = fmax(p->has_last_t ? ge_epoch_diff(t, p->last_t) : 0.0, 0.0);
    double infl = (dt > 0.0 && p->cfg.noise_correlation_s > 0.0) ? fmax(p->cfg.noise_correlation_s / dt, 1.0) : 1.0;
    if (p->cfg.mode.kind == GE_POS_KINEMATIC)
        for (uint8_t k = 0; k < 3; k++) {
            size_t i = ge_ppp_index(p, ge_sk_pos(k));
            PP(i, i) += p->cfg.mode.q * dt;
        }
    size_t iz = ge_ppp_index(p, ge_sk_ztd());
    if (iz != SIZE_MAX) PP(iz, iz) += p->cfg.q_ztd * dt;
    for (size_t i = 0; i < p->n_keys; i++) {
        if (p->keys[i].kind != GE_SK_IONO) continue;
        if (p->cfg.has_iono_gm && p->cfg.iono_gm_tau > 0.0) {
            double sz = p->cfg.iono_gm_sz, tau = p->cfg.iono_gm_tau;
            double phi = exp(-fmax(dt, 0.0) / tau);
            ge_sat_track *tr = track_of(p, p->keys[i].sat, false);
            double el = tr ? ge_rad(tr->el_deg) : 0.5;
            double sd = sz * ge_iono_mapping(el);
            X(i) *= phi;
            for (size_t j = 0; j < p->p.nrows; j++) {
                PP(i, j) *= phi;
                PP(j, i) *= phi;
            }
            PP(i, i) += sd * sd * (1.0 - phi * phi);
        } else {
            PP(i, i) += p->cfg.q_iono * dt;
        }
    }
    for (size_t i = 0; i < p->n_keys; i++) {
        if (p->keys[i].kind != GE_SK_CLK) continue;
        for (size_t j = 0; j < p->p.nrows; j++) {
            PP(i, j) = 0.0;
            PP(j, i) = 0.0;
        }
        PP(i, i) = 1e8;
    }
    for (size_t ti = 0; ti < p->n_tracks;) {
        const ge_sat_track *tr = &p->tracks[ti];
        bool present = false;
        for (size_t i = 0; i < np && !present; i++) present = sat_eq(prep[i].sat, tr->sat);
        if (!present && tr->has_last_t && ge_epoch_diff(t, tr->last_t) > p->cfg.max_gap_s) {
            if (!drop_sat(p, tr->sat)) goto done;
        } else {
            ti++;
        }
    }
    double pos[3];
    (void)ge_ppp_position(p, pos);
    ge_geodetic geo = ge_geodetic_from_ecef(pos);
    double sun[3], tide[3] = {0.0, 0.0, 0.0}, arp[3], r_ant[3];
    ge_sun_moon_ecef(t, sun, nullptr);
    if (p->cfg.tides) {
        double st[3], dd[3];
        ge_solid_tide(pos, t, st);
        ge_station_tides_displacement(&p->cfg.station_tides, &geo, t, dd);
        ge_add(st, dd, tide);
    }
    ge_geodetic_from_enu(&geo, p->cfg.arp_offset_enu, arp);
    ge_add(pos, tide, r_ant);
    ge_add(r_ant, arp, r_ant);
    double zhd, zwd0;
    ge_saastamoinen_zenith(&geo, p->cfg.humidity, &zhd, &zwd0);
    double doy = ge_day_of_year(t);
    if (ge_ppp_index(p, ge_sk_ztd()) == SIZE_MAX)
        if (add_state(p, ge_sk_ztd(), zwd0, cp_powi(p->cfg.sigma0_ztd, 2)) == SIZE_MAX) goto done;
    double mask = ge_rad(p->cfg.elevation_mask_deg);
    size_t nu = 0;
    for (size_t i = 0; i < np; i++) {
        const prepared *q = &prep[i];
        double az0, el;
        ge_azimuth_elevation(&geo, r_ant, q->state.pos, &az0, &el);
        if (el < mask) {
            geom[i] = (geom_t){0.0, el, {0.0, 0.0, 0.0}, 0.0, 0.0, 0.0};
            continue;
        }
        double e[3], sat_rot[3], az, mh, mw;
        double rho = ge_geometric_range(r_ant, q->state.pos, e, sat_rot);
        ge_azimuth_elevation(&geo, r_ant, sat_rot, &az, &el);
        ge_niell_mapping(&geo, el, doy, &mh, &mw);
        geom[i] = (geom_t){az, el, {e[0], e[1], e[2]}, rho, mh, mw};
        usable[nu++] = i;
        int ns = detect_slips(p, q, t, slips[i]);
        if (ns < 0) goto done;
        n_slips[i] = (size_t)ns;
        if (!sys_in(p->cfg.systems, p->cfg.n_systems, q->sys)) continue;
        if (ge_ppp_index(p, ge_sk_clk(q->sys)) == SIZE_MAX)
            if (add_state(p, ge_sk_clk(q->sys), 0.0, 1e8) == SIZE_MAX) goto done;
    }
    if (nu < 4) {
        set_err(err, GE_PPP_NOT_ENOUGH_SATS, nu, "");
        rc = GC_ERR_DOMAIN;
        goto done;
    }
    /* Horloges : médiane des résidus de code de référence. */
    {
        double *res = malloc((nu + 1) * sizeof *res);
        if (!res) goto done;
        for (size_t si = 0; si < p->cfg.n_systems; si++) {
            gc_constellation sys = p->cfg.systems[si];
            size_t nr = 0;
            for (size_t k = 0; k < nu; k++) {
                const prepared *q = &prep[usable[k]];
                if (q->sys != sys) continue;
                const geom_t *g = &geom[usable[k]];
                const band_obs *b0 = &q->bands[0];
                if (!b0->has_code) continue;
                double io = 0.0, ztd = zwd0, bias = 0.0;
                (void)ge_ppp_state(p, ge_sk_iono(q->sat), &io);
                (void)ge_ppp_state(p, ge_sk_ztd(), &ztd);
                if (p->cfg.use_code_bias && ge_provider_code_bias(prov, q->sat, b0->sig, t, &bias) != GC_OK) bias = 0.0;
                res[nr++] = b0->code - (g->rho - GC_C * q->state.clk + g->mh * zhd + g->mw * ztd + b0->gamma * io - bias);
            }
            if (nr) {
                for (size_t a = 1; a < nr; a++)
                    for (size_t b = a; b > 0 && gc_total_cmp(res[b - 1], res[b]) > 0; b--) {
                        double xx = res[b];
                        res[b] = res[b - 1];
                        res[b - 1] = xx;
                    }
                size_t ic = ge_ppp_index(p, ge_sk_clk(sys));
                if (ic != SIZE_MAX) X(ic) = res[nr / 2];
            }
        }
        free(res);
    }
    /* Observations. */
    size_t nrows = 0;
    typedef struct {
        gc_sat sat;
        double az, el;
        bool slip;
    } sinfo_t;
    sinfo_t *sinfo = malloc((nu + 1) * sizeof *sinfo);
    if (!sinfo) goto done;
    for (size_t k = 0; k < nu; k++) {
        size_t pi = usable[k];
        const prepared *q = &prep[pi];
        const geom_t *g = &geom[pi];
        sinfo[k] = (sinfo_t){q->sat, g->az, g->el, n_slips[pi] > 0};
        ge_sat_track *tr = track_of(p, q->sat, false);
        if (tr) tr->el_deg = ge_deg(g->el);
        size_t clk_i = ge_ppp_index(p, ge_sk_clk(q->sys)), ztd_i = ge_ppp_index(p, ge_sk_ztd());
        size_t pos_i[3] = {ge_ppp_index(p, ge_sk_pos(0)), ge_ppp_index(p, ge_sk_pos(1)), ge_ppp_index(p, ge_sk_pos(2))};
        if (clk_i == SIZE_MAX) {
            /* Rust : `self.index[&StateKey::Clk(sys)]` panique (système hors configuration). */
            free(sinfo);
            rc = GC_ERR_ARG;
            goto done;
        }
        double w_el = (1.0 + 1.0 / cp_powi(sin(g->el), 2)) / 2.0;
        double code_fact = q->sys == GC_GLONASS ? p->cfg.glonass_code_factor : 1.0;
        double windup = 0.0;
        if (p->cfg.windup) {
            tr = track_of(p, q->sat, false);
            windup = ge_phase_windup(r_ant, &geo, q->state.pos, sun, tr && tr->has_windup, tr ? tr->windup : 0.0);
            if (tr) {
                tr->has_windup = true;
                tr->windup = windup;
            }
        }
        ge_state_key iono_key = ge_sk_iono(q->sat);
        bool fresh_iono = false;
        if (ge_ppp_index(p, iono_key) == SIZE_MAX) {
            double init, var;
            if (p->cfg.has_iono_gm) {
                init = 0.0;
                var = cp_powi(p->cfg.iono_gm_sz * ge_iono_mapping(g->el), 2);
            } else {
                init = (q->nb >= 2 && q->bands[0].has_code && q->bands[1].has_code)
                           ? (q->bands[1].code - q->bands[0].code) / (q->bands[1].gamma - 1.0)
                           : 0.0;
                var = cp_powi(p->cfg.sigma0_iono, 2);
            }
            if (add_state(p, iono_key, gc_clamp(init, -100.0, 100.0), var) == SIZE_MAX) {
                free(sinfo);
                goto done;
            }
            fresh_iono = true;
        }
        size_t iono_i = ge_ppp_index(p, iono_key);
        double base = g->rho - GC_C * q->state.clk + X(clk_i) + g->mh * zhd + g->mw * X(ztd_i);
        double tmpb;
        bool tmpi;
        bool ref_code_bias =
            p->cfg.use_code_bias && q->nb > 0 && ge_provider_code_bias(prov, q->sat, q->bands[0].sig, t, &tmpb) == GC_OK;
        bool ref_phase_bias = p->cfg.use_phase_bias && q->nb > 0 &&
                              ge_provider_phase_bias(prov, q->sat, q->bands[0].sig, t, &tmpb, &tmpi) == GC_OK;
        for (size_t bi = 0; bi < q->nb; bi++) {
            const band_obs *b = &q->bands[bi];
            if (ref_phase_bias && bi > 0 && ge_provider_phase_bias(prov, q->sat, b->sig, t, &tmpb, &tmpi) != GC_OK)
                continue;
            double a_rcv = p->cfg.rcv_antenna
                               ? ge_antenna_receiver_correction(p->cfg.rcv_antenna, q->sys, b->band, g->az, g->el)
                               : 0.0;
            ge_state_key ifb_key = ge_sk_ifb(q->sys, b->band);
            size_t ifb_i = SIZE_MAX;
            if (bi >= 2 || (bi == 1 && p->cfg.has_iono_gm)) {
                ifb_i = ge_ppp_index(p, ifb_key);
                if (ifb_i == SIZE_MAX) ifb_i = add_state(p, ifb_key, 0.0, 100.0);
                if (ifb_i == SIZE_MAX) {
                    free(sinfo);
                    goto done;
                }
            }
            double ifb = ifb_i != SIZE_MAX ? X(ifb_i) : 0.0;
            double d3[3], d_pco = 0.0;
            if (ge_provider_sat_pco_delta(prov, q->sat, b->band, q->t_tx, d3) == GC_OK)
                d_pco = g->e[0] * d3[0] + g->e[1] * d3[1] + g->e[2] * d3[2];
            /* Variation du centre de phase du satellite, en plus du décalage fixe déjà dans `state.pos`
             * (bande 1) et `d_pco` (écart des autres bandes). */
            double pcv_sat;
            if (ge_provider_sat_pcv(prov, q->sat, b->band, q->t_tx, q->state.pos, r_ant, &pcv_sat) == GC_OK)
                d_pco += pcv_sat;
            double r_code =
                cp_powi(p->cfg.sigma_code, 2) * w_el * code_fact * code_fact * infl * p->vf_code;
            double r_phase = cp_powi(p->cfg.sigma_phase, 2) * w_el * infl * p->vf_phase;
            double cbias = 0.0;
            bool has_cbias = p->cfg.use_code_bias && ge_provider_code_bias(prov, q->sat, b->sig, t, &cbias) == GC_OK;
            bool code_usable = !(ref_code_bias && bi > 0 && !has_cbias);
            if (b->has_code && code_usable) {
                double bias = has_cbias ? cbias : 0.0;
                double hval = base + d_pco + b->gamma * X(iono_i) + a_rcv - bias + ifb;
                row_t *rw = &rows[nrows++];
                *rw = (row_t){q->sat, b->band, false, {{pos_i[0], -g->e[0]}, {pos_i[1], -g->e[1]}, {pos_i[2], -g->e[2]},
                              {clk_i, 1.0}, {ztd_i, g->mw}, {iono_i, b->gamma}}, 6, b->code - hval, r_code, fresh_iono};
                if (ifb_i != SIZE_MAX) rw->h[rw->nh++] = (ge_hcoef){ifb_i, 1.0};
            }
            if (b->has_phase) {
                ge_state_key amb_key = ge_sk_amb(q->sat, b->band);
                double pbv = 0.0;
                bool pint = false;
                bool has_pb = p->cfg.use_phase_bias && ge_provider_phase_bias(prov, q->sat, b->sig, t, &pbv, &pint) == GC_OK;
                double bias = has_pb ? pbv : 0.0;
                tr = track_of(p, q->sat, false);
                if (tr) {
                    ge_track_band *tb = tb_of(tr, b->band, true);
                    if (tb) {
                        tb->has_pb_ok = true;
                        tb->pb_ok = has_pb && pint && !b->half_cycle;
                    }
                }
                double h0 = base + d_pco - b->gamma * X(iono_i) + a_rcv + b->lambda * windup - bias;
                double y = b->phase * b->lambda;
                bool fresh = false;
                bool need_init = ge_ppp_index(p, amb_key) == SIZE_MAX || u8_in(slips[pi], n_slips[pi], b->band);
                size_t amb_i;
                if (need_init) {
                    double n0 = (y - h0) / b->lambda;
                    fresh = true;
                    amb_i = add_state(p, amb_key, n0, cp_powi(p->cfg.sigma0_amb, 2));
                    if (amb_i == SIZE_MAX) {
                        free(sinfo);
                        goto done;
                    }
                } else {
                    amb_i = ge_ppp_index(p, amb_key);
                }
                double hval = h0 + b->lambda * X(amb_i);
                rows[nrows++] = (row_t){q->sat, b->band, true, {{pos_i[0], -g->e[0]}, {pos_i[1], -g->e[1]},
                                        {pos_i[2], -g->e[2]}, {clk_i, 1.0}, {ztd_i, g->mw}, {iono_i, -b->gamma},
                                        {amb_i, b->lambda}}, 7, y - hval, r_phase, fresh || fresh_iono};
            }
        }
    }
    /* Contrainte ionosphérique externe. */
    if (iono && iono->vt) {
        double zwd, sg;
        if (iono->vt->zwd_m && iono->vt->zwd_m(iono->ctx, geo.lat, geo.lon, geo.h, t, &zwd, &sg) == GC_OK) {
            size_t zi = ge_ppp_index(p, ge_sk_ztd());
            rows[nrows++] = (row_t){prep[usable[0]].sat, 0, false, {{zi, 1.0}}, 1, zwd - X(zi), cp_powi(fmax(sg, 0.001), 2), true};
        }
        typedef struct {
            size_t i;
            double el, val, sig;
        } ic_t;
        ic_t *ic = malloc((nu + 1) * sizeof *ic);
        int *ics = malloc((nu + 1) * sizeof *ics);
        if (!ic || !ics) {
            free(ic);
            free(ics);
            free(sinfo);
            goto done;
        }
        size_t nic = 0;
        for (size_t k = 0; k < nu; k++) {
            const prepared *q = &prep[usable[k]];
            const geom_t *g = &geom[usable[k]];
            if (q->nb == 0) continue;
            double f1 = GC_C / q->bands[0].lambda;
            double lat_pp, lon_pp, mf, stec, sig;
            ge_pierce_point(&geo, g->az, g->el, 450.0, &lat_pp, &lon_pp, &mf);
            if (iono->vt->stec_tecu(iono->ctx, q->sat, lat_pp, lon_pp, mf, t, &stec, &sig) != GC_OK) continue;
            size_t ii = ge_ppp_index(p, ge_sk_iono(q->sat));
            if (ii == SIZE_MAX) continue;
            ics[nic] = (int)q->sys;
            ic[nic++] = (ic_t){ii, g->el, ge_iono_delay_m(stec, f1), fmax(ge_iono_delay_m(sig, f1), 0.005)};
        }
        /* Par constellation (ordre des clés : voir README, le Rust suit l'ordre d'une table de
         * hachage) : référence = le plus haut (dernier maximum). */
        for (int sy = 0; sy < GC_N_CONSTELLATIONS; sy++) {
            size_t ri = SIZE_MAX;
            for (size_t k = 0; k < nic; k++)
                if (ics[k] == sy && (ri == SIZE_MAX || gc_total_cmp(ic[k].el, ic[ri].el) >= 0)) ri = k;
            if (ri == SIZE_MAX) continue;
            for (size_t k = 0; k < nic; k++) {
                if (ics[k] != sy || ic[k].i == ic[ri].i) continue;
                rows[nrows++] = (row_t){prep[usable[0]].sat, 0, false, {{ic[k].i, 1.0}, {ic[ri].i, -1.0}}, 2,
                                        (ic[k].val - ic[ri].val) - (X(ic[k].i) - X(ic[ri].i)),
                                        ic[k].sig * ic[k].sig + ic[ri].sig * ic[ri].sig, true};
            }
        }
        free(ic);
        free(ics);
    }
    size_t n = p->n_keys;
    active = malloc((nrows + 1) * sizeof *active);
    post = calloc(nrows + 1, sizeof *post);
    m_idx = malloc((nrows + 1) * sizeof *m_idx);
    if (!active || !post || !m_idx) {
        free(sinfo);
        goto done;
    }
    for (size_t k = 0; k < nrows; k++) active[k] = true;
    size_t rejected = 0;
    for (;;) {
        bool has_w = false;
        size_t wk = 0;
        double wz = 0.0;
        for (size_t k = 0; k < nrows; k++) {
            if (!active[k] || rows[k].fresh) continue;
            double sd = sqrt(hph_of(p, &rows[k]) + rows[k].r);
            double z = fabs(rows[k].v) / sd;
            if (z > p->cfg.outlier_sigma && (!has_w || z > wz)) {
                has_w = true;
                wk = k;
                wz = z;
            }
        }
        if (!has_w) break;
        active[wk] = false;
        rejected++;
        if (rejected > nrows / 3) break;
    }
    if (cp_mat_copy(&x0, &p->x) || cp_mat_copy(&p0, &p->p)) {
        free(sinfo);
        goto done;
    }
    size_t postfit_iter = 0, m = 0;
    for (;;) {
        m = 0;
        for (size_t k = 0; k < nrows; k++)
            if (active[k]) m_idx[m++] = k;
        if (m < 4) {
            char d[64];
            snprintf(d, sizeof d, "%zu observations restantes", m);
            set_err(err, GE_PPP_UPDATE, m, d);
            free(sinfo);
            rc = GC_ERR_DOMAIN;
            goto done;
        }
        if (cp_mat_zeros(&hm, m, n) || cp_mat_zeros(&v, m, 1) || cp_mat_zeros(&r, m, m)) {
            free(sinfo);
            goto done;
        }
        for (size_t ri = 0; ri < m; ri++) {
            const row_t *rw = &rows[m_idx[ri]];
            for (size_t a = 0; a < rw->nh; a++) CP_AT(&hm, ri, rw->h[a].i) += rw->h[a].h;
            v.data[ri] = rw->v;
            CP_AT(&r, ri, ri) = rw->r;
        }
        if (cp_mat_transpose(&hmt, &hm) || cp_mat_mul(&pht, &p0, &hmt) || cp_mat_mul(&s, &hm, &pht) ||
            cp_mat_add(&s, &s, &r)) {
            free(sinfo);
            goto done;
        }
        int crc = cp_cholesky(&ch, &s);
        if (crc == GC_NONE) {
            set_err(err, GE_PPP_UPDATE, 0, "covariance d'innovation non d\xc3\xa9" "finie positive");
            free(sinfo);
            rc = GC_ERR_DOMAIN;
            goto done;
        }
        if (crc != GC_OK || cp_mat_transpose(&phtt, &pht) || cp_cholesky_solve(&kx, &ch, &phtt) ||
            cp_mat_transpose(&kg, &kx) || cp_mat_mul(&dx, &kg, &v)) {
            free(sinfo);
            goto done;
        }
        for (size_t k = 0; k < nrows; k++) {
            double hdx = 0.0;
            for (size_t a = 0; a < rows[k].nh; a++) hdx += rows[k].h[a].h * dx.data[rows[k].h[a].i];
            post[k] = rows[k].v - hdx;
        }
        /* Test a posteriori : détection, puis désignation de la ligne fautive. */
        bool has_w = false;
        size_t wk = 0;
        double wz = 0.0;
        if (postfit_iter < MAX_POSTFIT_ITER && rejected < nrows / 3) {
            bool detected = false;
            for (size_t k = 0; k < nrows; k++) {
                if (!active[k] || postfit_exempt(&rows[k])) continue;
                if (fabs(post[k]) / sqrt(rows[k].r) > p->cfg.outlier_sigma) detected = true;
            }
            if (detected) {
                if (cp_cholesky_inverse(&sinv, &ch)) {
                    free(sinfo);
                    goto done;
                }
                for (size_t ri = 0; ri < m; ri++) {
                    size_t k = m_idx[ri];
                    if (postfit_exempt(&rows[k])) continue;
                    double qv = rows[k].r * rows[k].r * CP_AT(&sinv, ri, ri);
                    double wv = fabs(post[k]) / sqrt(fmax(qv, 1e-30));
                    if (!has_w || wv > wz) {
                        has_w = true;
                        wk = k;
                        wz = wv;
                    }
                }
            }
        }
        if (!has_w) break;
        active[wk] = false;
        rejected++;
        postfit_iter++;
        /* Un code neuf rejeté : son satellite vient (re)naître et ses mesures se contredisent. Ses
         * autres lignes neuves qui touchent son ionosphère neuve (code de la bande 0, phases) sont
         * écartées pour cette époque : sinon le code de la bande 0, exempté, fixe seul l'ionosphère
         * neuve avec l'erreur, et les bons codes des époques suivantes sont ensuite rejetés sans fin
         * (#177). L'état garde sa valeur initiale et sa variance, et se règle à l'époque suivante. */
        if (rows[wk].fresh && !rows[wk].is_phase) {
            size_t ii = ge_ppp_index(p, ge_sk_iono(rows[wk].key_sat));
            for (size_t k = 0; ii != SIZE_MAX && k < nrows; k++) {
                if (!active[k] || !rows[k].fresh || !sat_eq(rows[k].key_sat, rows[wk].key_sat)) continue;
                bool touche = false;
                for (size_t a = 0; a < rows[k].nh; a++) touche = touche || rows[k].h[a].i == ii;
                if (touche) {
                    active[k] = false;
                    rejected++;
                }
            }
        }
    }
    if (cp_mat_add(&p->x, &x0, &dx) || cp_mat_identity(&ikh, n, n) || cp_mat_mul(&t1, &kg, &hm) ||
        cp_mat_subm(&ikh, &ikh, &t1) || cp_mat_mul(&t1, &ikh, &p0) || cp_mat_transpose(&ikht, &ikh) ||
        cp_mat_mul(&t1, &t1, &ikht) || cp_mat_mul(&t2, &kg, &r) || cp_mat_transpose(&kgt, &kg) ||
        cp_mat_mul(&t2, &t2, &kgt) || cp_mat_add(&p->p, &t1, &t2) || cp_mat_transpose(&t1, &p->p) ||
        cp_mat_add(&p->p, &p->p, &t1) || cp_mat_scale(&p->p, &p->p, 0.5)) {
        free(sinfo);
        goto done;
    }
    /* Facteurs de variance. */
    {
        double sv[2] = {0.0, 0.0}, sr[2] = {0.0, 0.0};
        size_t cnt[2] = {0, 0};
        for (size_t mi = 0; mi < m; mi++) {
            const row_t *rw = &rows[m_idx[mi]];
            if (rw->fresh || rw->band == 0) continue;
            double red = rw->r - hph_of(p, rw);
            if (red > 0.0) {
                int a = rw->is_phase ? 1 : 0;
                sv[a] += post[m_idx[mi]] * post[m_idx[mi]];
                sr[a] += red;
                cnt[a]++;
            }
        }
        double *vf[2] = {&p->vf_code, &p->vf_phase};
        for (int i = 0; i < 2; i++)
            if (cnt[i] >= 4 && sr[i] > 0.0) {
                double u = sv[i] / sr[i] * *vf[i];
                *vf[i] = gc_clamp(*vf[i] + VF_ALPHA * (u - *vf[i]), 1.0, VF_MAX);
            }
    }
    for (size_t k = 0; k < nrows; k++) {
        const row_t *rw = &rows[k];
        if (!rw->is_phase || rw->band == 0) continue;
        ge_sat_track *tr = track_of(p, rw->key_sat, false);
        if (!tr) continue;
        ge_track_band *tb = tb_of(tr, rw->band, !active[k]);
        if (active[k]) {
            if (tb) tb->has_rejects = false;
        } else if (tb) {
            /* Deux rejets qui durent au moins le temps de corrélation : saut non détecté. */
            if (!tb->has_rejects) {
                tb->has_rejects = true;
                tb->rejects = 0;
                tb->rejects_t0 = t;
            }
            tb->rejects++;
            if (tb->rejects >= 2 && ge_epoch_diff(t, tb->rejects_t0) >= p->cfg.noise_correlation_s) {
                tb->has_rejects = false;
                if (!u8_in(tr->force_slip, tr->n_force_slip, rw->band) && tr->n_force_slip < GE_TRACK_MAX_BANDS)
                    tr->force_slip[tr->n_force_slip++] = rw->band;
            }
        }
    }
    double sc = 0.0, sp = 0.0;
    size_t nc = 0, npp = 0;
    for (size_t k = 0; k < nrows; k++) {
        if (!active[k]) continue;
        if (rows[k].is_phase) {
            sp += post[k] * post[k];
            npp++;
        } else {
            sc += post[k] * post[k];
            nc++;
        }
    }
    /* Résolution des ambiguïtés. */
    if (p->cfg.has_ar && p->cfg.ar.enabled) {
        ge_amb_info *infos = nullptr;
        size_t ninfo = 0;
        if (ge_ppp_amb_infos(p, &infos, &ninfo) != GC_OK) {
            free(sinfo);
            goto done;
        }
        size_t npr = 0;
        ge_phase_row *pr = malloc((nrows + 1) * sizeof *pr);
        if (!pr) {
            free(infos);
            free(sinfo);
            goto done;
        }
        for (size_t k = 0; k < nrows; k++) {
            if (!rows[k].is_phase || rows[k].band == 0) continue;
            pr[npr++] = (ge_phase_row){rows[k].key_sat, rows[k].band, rows[k].h, rows[k].nh, post[k], rows[k].r, active[k]};
        }
        ge_ar_config arcfg = p->cfg.ar;
        int arc = ge_ar_resolve(p, &arcfg, infos, ninfo, pr, npr, &ar);
        free(pr);
        free(infos);
        if (arc != GC_OK) {
            free(sinfo);
            goto done;
        }
        has_ar = true;
    }
    p->fixed = has_ar && ar.fixed;
    p->ratio = has_ar ? ar.ratio : 0.0;
    double spos[3], cov[3][3];
    (void)ge_ppp_position(p, spos);
    size_t idx[3] = {ge_ppp_index(p, ge_sk_pos(0)), ge_ppp_index(p, ge_sk_pos(1)), ge_ppp_index(p, ge_sk_pos(2))};
    for (int a = 0; a < 3; a++)
        for (int b = 0; b < 3; b++) cov[a][b] = PP(idx[a], idx[b]);
    if (has_ar && ar.constrained) {
        memcpy(spos, ar.pos, sizeof spos);
        memcpy(cov, ar.cov, sizeof cov);
    }
    ge_geodetic sgeo = ge_geodetic_from_ecef(spos);
    double ee[3], nn[3], uu[3];
    ge_geodetic_enu_axes(&sgeo, ee, nn, uu);
    const double *dirs[3] = {ee, nn, uu};
    size_t ztd_i = ge_ppp_index(p, ge_sk_ztd());
    sol->sats = calloc(nu + 1, sizeof *sol->sats);
    sol->clk = calloc(GC_N_CONSTELLATIONS + p->n_keys + 1, sizeof *sol->clk);
    if (!sol->sats || !sol->clk) {
        free(sinfo);
        goto done;
    }
    for (size_t k = 0; k < nu; k++) {
        ge_sat_solution *ss = &sol->sats[sol->n_sats++];
        ss->sat = sinfo[k].sat;
        ss->az_deg = ge_deg(sinfo[k].az);
        ss->el_deg = ge_deg(sinfo[k].el);
        ss->slip = sinfo[k].slip;
        ss->residuals = calloc(GE_PPP_MAX_BANDS * 2 + 2, sizeof *ss->residuals);
        if (!ss->residuals) {
            free(sinfo);
            goto done;
        }
        bool rej = false;
        for (size_t q = 0; q < nrows; q++) {
            if (!sat_eq(rows[q].key_sat, ss->sat)) continue;
            if (!active[q]) rej = true;
            ge_band_residual *e = nullptr;
            for (size_t j = 0; j < ss->n_residuals && !e; j++)
                if (ss->residuals[j].band == rows[q].band) e = &ss->residuals[j];
            if (!e) {
                e = &ss->residuals[ss->n_residuals++];
                *e = (ge_band_residual){rows[q].band, false, 0.0, false, 0.0};
            }
            if (active[q]) {
                if (rows[q].is_phase) {
                    e->has_phase = true;
                    e->phase = post[q];
                } else {
                    e->has_code = true;
                    e->code = post[q];
                }
            }
        }
        ss->rejected = rej;
        ss->has_iono = ge_ppp_state(p, ge_sk_iono(ss->sat), &ss->iono_m) == GC_OK;
    }
    free(sinfo);
    p->epochs++;
    p->has_last_t = true;
    p->last_t = t;
    sol->t = t;
    memcpy(sol->pos, spos, sizeof spos);
    memcpy(sol->cov, cov, sizeof cov);
    for (int d = 0; d < 3; d++) {
        double sacc = 0.0;
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++) sacc += dirs[d][a] * cov[a][b] * dirs[d][b];
        sol->sigma_enu[d] = sqrt(fmax(sacc, 0.0));
    }
    sol->ztd_wet = X(ztd_i);
    sol->ztd_sigma = sqrt(fmax(PP(ztd_i, ztd_i), 0.0));
    sol->zhd = zhd;
    for (size_t i = 0; i < p->n_keys; i++)
        if (p->keys[i].kind == GE_SK_CLK) sol->clk[sol->n_clk++] = (ge_sys_value){p->keys[i].sys, X(i)};
    sol->n_sat = nu;
    sol->n_obs = 0;
    for (size_t k = 0; k < nrows; k++) sol->n_obs += active[k];
    sol->n_rejected = rejected;
    sol->rms_code = nc ? sqrt(sc / (double)nc) : 0.0;
    sol->rms_phase = npp ? sqrt(sp / (double)npp) : 0.0;
    sol->epochs = p->epochs;
    sol->fixed = p->fixed;
    sol->ratio = p->ratio;
    if (has_ar) {
        if (ge_ar_result_summary(&ar, &sol->ar) != GC_OK) goto done;
        sol->has_ar = true;
    }
    if (p->has_solution) ge_ppp_solution_free(&p->solution);
    p->has_solution = false;
    if (ge_ppp_solution_clone(&p->solution, sol) != GC_OK) goto done;
    p->has_solution = true;
    rc = GC_OK;
done:
    if (rc != GC_OK) ge_ppp_solution_free(sol);
    if (has_ar) ge_ar_result_free(&ar);
    free(prep);
    free(geom);
    free(usable);
    free(slips);
    free(n_slips);
    free(rows);
    free(active);
    free(post);
    free(m_idx);
    cp_mat *ms[] = {&x0, &p0, &hm, &v, &r, &hmt, &pht, &s, &ch, &phtt, &kx, &kg, &dx, &ikh, &t1, &t2, &kgt, &ikht, &sinv};
    for (size_t i = 0; i < sizeof ms / sizeof ms[0]; i++) cp_mat_free(ms[i]);
    return rc;
}

/* ---- Outils pour la résolution ------------------------------------------------------------------ */
int ge_ppp_amb_infos(const ge_ppp *p, ge_amb_info **out, size_t *n)
{
    if (!p || !out || !n) return GC_ERR_NULL;
    *out = malloc((p->n_keys + 1) * sizeof **out);
    *n = 0;
    if (!*out) return GC_ERR_NOMEM;
    for (size_t i = 0; i < p->n_keys; i++) {
        if (p->keys[i].kind != GE_SK_AMB) continue;
        const ge_sat_track *tr = nullptr;
        for (size_t k = 0; k < p->n_tracks && !tr; k++)
            if (sat_eq(p->tracks[k].sat, p->keys[i].sat)) tr = &p->tracks[k];
        if (!tr) continue;
        const ge_track_band *tb = nullptr;
        for (size_t k = 0; k < tr->nb && !tb; k++)
            if (tr->b[k].band == p->keys[i].band) tb = &tr->b[k];
        (*out)[(*n)++] = (ge_amb_info){p->keys[i].sat,
                                       p->keys[i].band,
                                       i,
                                       tr->el_deg,
                                       (tb && tb->has_arc_epochs) ? tb->arc_epochs : 0,
                                       (tb && tb->has_arc_t0 && tr->has_last_t) ? ge_epoch_diff(tr->last_t, tb->arc_t0) : 0.0,
                                       (tb && tb->has_arc) ? tb->arc : 0,
                                       (tb && tb->has_pb_ok) ? tb->pb_ok : false};
    }
    return GC_OK;
}

int ge_ppp_ambiguities(const ge_ppp *p, ge_ppp_ambiguity **out, size_t *n)
{
    if (!p || !out || !n) return GC_ERR_NULL;
    *out = malloc((p->n_keys + 1) * sizeof **out);
    *n = 0;
    if (!*out) return GC_ERR_NOMEM;
    for (size_t i = 0; i < p->n_keys; i++)
        if (p->keys[i].kind == GE_SK_AMB) (*out)[(*n)++] = (ge_ppp_ambiguity){p->keys[i].sat, p->keys[i].band, X(i), i};
    return GC_OK;
}

int ge_ppp_apply_update(ge_ppp *p, const cp_mat *dx, const cp_mat *pm)
{
    if (!p || !dx || !pm) return GC_ERR_NULL;
    cp_mat c = {0};
    if (cp_mat_copy(&c, pm)) return GC_ERR_NOMEM;
    int rc = cp_mat_add(&p->x, &p->x, dx);
    if (rc) {
        cp_mat_free(&c);
        return rc;
    }
    cp_mat_free(&p->p);
    p->p = c;
    return GC_OK;
}

int ge_ppp_reset_ambiguities(ge_ppp *p)
{
    double var = cp_powi(p->cfg.sigma0_amb, 2);
    for (size_t i = 0; i < p->n_keys; i++) {
        if (p->keys[i].kind != GE_SK_AMB) continue;
        if (add_state(p, p->keys[i], X(i), var) == SIZE_MAX) return GC_ERR_NOMEM;
    }
    return GC_OK;
}

void ge_ppp_inflate_position(ge_ppp *p, double var)
{
    if (p->cfg.mode.kind == GE_POS_FIXED) return;
    for (uint8_t k = 0; k < 3; k++) {
        size_t i = ge_ppp_index(p, ge_sk_pos(k));
        if (i != SIZE_MAX) PP(i, i) += var;
    }
}

void ge_ppp_inflate_ztd(ge_ppp *p, double var)
{
    size_t i = ge_ppp_index(p, ge_sk_ztd());
    if (i != SIZE_MAX) PP(i, i) += var;
}

void ge_ppp_variance_factors(const ge_ppp *p, double *code, double *phase)
{
    if (code) *code = p->vf_code;
    if (phase) *phase = p->vf_phase;
}

void ge_ppp_shift_position(ge_ppp *p, const double d[3])
{
    for (uint8_t k = 0; k < 3; k++) {
        size_t i = ge_ppp_index(p, ge_sk_pos(k));
        if (i != SIZE_MAX) X(i) += d[k];
    }
}
