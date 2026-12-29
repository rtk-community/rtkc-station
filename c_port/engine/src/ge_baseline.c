/* Ligne de base RTK : port de crates/gnss-engine/src/baseline.rs (lot 2d). */
#include "gnss_engine/ge_baseline.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ge_rsx.h"
#include "ge_text.h"
#include "gnss_codec/gc_rs.h"

/* ---- Fournisseur --------------------------------------------------------------------------- */
static int bp_sat_state(const void *ctx, gc_sat sat, ge_epoch t_tx, ge_sat_state *out)
{
    ge_sat_provider inner = {.kind = GE_PROVIDER_BROADCAST, .nav = ctx, .bias = GE_BIAS_NONE};
    return ge_provider_sat_state(&inner, sat, t_tx, out);
}

static int bp_code_bias(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    (void)ctx;
    (void)sat;
    (void)sig;
    (void)t;
    (void)out;
    return GC_NONE;
}

static int bp_phase_bias(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *bias, bool *integer)
{
    (void)ctx;
    (void)sat;
    (void)sig;
    (void)t;
    *bias = 0.0;
    *integer = true;
    return GC_OK;
}

static int bp_glo_channel(const void *ctx, gc_sat sat, int8_t *out)
{
    ge_sat_provider inner = {.kind = GE_PROVIDER_BROADCAST, .nav = ctx, .bias = GE_BIAS_NONE};
    return ge_provider_glo_channel(&inner, sat, out);
}

/* Pas de variation des antennes de satellite : les deux récepteurs voient le satellite presque sous le
 * même angle (0,3° d'écart au plus à 100 km) et la différence l'élimine, à 2 ou 3 mm près à cette distance
 * pour un satellite bas, moins que l'erreur des orbites radiodiffusées. */
static const ge_sat_provider_vt BASELINE_VT = {bp_sat_state, bp_code_bias,   bp_phase_bias,
                                               nullptr,      nullptr,        bp_glo_channel,
                                               "ligne de base (radiodiffusé)"};

ge_sat_provider ge_baseline_provider(const ge_nav_store *nav)
{
    return (ge_sat_provider){.kind = GE_PROVIDER_CUSTOM, .vt = &BASELINE_VT, .ctx = nav};
}

/* ---- Configuration ------------------------------------------------------------------------- */
#define SQRT_2 1.4142135623730951

void ge_baseline_config_default(ge_baseline_config *c)
{
    ge_ppp_config base;
    ge_ppp_config_default(&base);
    ge_ppp_config p = base;
    p.tides = false;
    p.windup = false;
    p.use_code_bias = false;
    p.use_phase_bias = true;
    p.sigma_code = base.sigma_code * SQRT_2;
    p.sigma_phase = base.sigma_phase * SQRT_2;
    p.sigma0_ztd = 0.05;
    p.q_ztd = 1e-9;
    p.sigma0_iono = 0.5;
    p.q_iono = 1e-5;
    p.has_ar = true;
    ge_ar_config_default(&p.ar);
    p.ar.max_pos_var_ratio = GE_MAX_POS_VAR_RATIO;
    p.ar.max_pos_sigma_h_m = GE_MAX_POS_SIGMA_H_M;
    p.ar.max_pos_sigma_u_m = GE_MAX_POS_SIGMA_U_M;
    *c = (ge_baseline_config){.ppp = p,
                              .iono_ppm = 2.0e-6,
                              .iono_min_m = 0.01,
                              .iono_tau_s = 600.0,
                              .ztd_ppm = GE_ZTD_PPM,
                              .ztd_height = GE_ZTD_HEIGHT,
                              .ztd_min_m = GE_ZTD_MIN_M,
                              .humidity = 0.7,
                              .ref_antenna = nullptr,
                              .avoid_gps_l2w_b = false,
                              .avoid_gps_l2w_a = false};
}

double ge_baseline_ztd_sigma(const ge_baseline_config *c, double len_m, double dh_m)
{
    return fmin(c->ztd_min_m + c->ztd_ppm * fabs(len_m) + c->ztd_height * fabs(dh_m), c->ppp.sigma0_ztd);
}

static bool contains_upper(const char *s, size_t n, const char *lit)
{
    size_t m = strlen(lit);
    for (size_t i = 0; i + m <= n; i++) {
        size_t k = 0;
        for (; k < m; k++) {
            char c = s[i + k];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (c != lit[k]) break;
        }
        if (k == m) return true;
    }
    return false;
}

bool ge_l2w_unreliable(const char *receiver, size_t n)
{
    if (!receiver) return false;
    return contains_upper(receiver, n, "UM980") || contains_upper(receiver, n, "UM-980");
}

static bool in_group(const char *g, uint32_t a) { return a < 128 && a != 0 && strchr(g, (int)a) != nullptr; }

bool ge_same_signal(gc_constellation sys, gc_signal a, gc_signal b)
{
    if (a.band != b.band) return false;
    if (a.attr == b.attr) return true;
    const char *g1 = nullptr, *g2 = nullptr;
    switch (sys) {
    case GC_GPS:
    case GC_QZSS:
        if (a.band == 1 || a.band == 2) g1 = "SLX";
        else if (a.band == 5) g1 = "IQX";
        break;
    case GC_SBAS:
        if (a.band == 5) g1 = "IQX";
        break;
    case GC_GALILEO:
        if (a.band == 1 || a.band == 6) g1 = "BCX";
        else if (a.band == 5 || a.band == 7 || a.band == 8) g1 = "IQX";
        break;
    case GC_BEIDOU:
        if (a.band == 2 || a.band == 6) g1 = "IQX";
        else if (a.band == 7) {
            g1 = "IQX";
            g2 = "DPZ";
        } else if (a.band == 1 || a.band == 5 || a.band == 8)
            g1 = "DPX";
        break;
    default: break;
    }
    if (g1 && in_group(g1, a.attr) && in_group(g1, b.attr)) return true;
    if (g2 && in_group(g2, a.attr) && in_group(g2, b.attr)) return true;
    return false;
}

/* ---- Baseline ------------------------------------------------------------------------------- */
int ge_baseline_new(ge_baseline *b, const ge_baseline_config *cfg, const double ref_pos[3])
{
    if (!b || !cfg || !ref_pos) return GC_ERR_NULL;
    memset(b, 0, sizeof *b);
    b->cfg = *cfg;
    memcpy(b->ref_pos, ref_pos, sizeof b->ref_pos);
    b->ref_geo = ge_geodetic_from_ecef(ref_pos);
    return ge_ppp_new(&b->ppp, &cfg->ppp);
}

void ge_baseline_free(ge_baseline *b)
{
    if (!b) return;
    ge_ppp_free(&b->ppp);
    if (b->has_pending_ref) ge_epoch_obs_free(&b->pending_ref);
    b->has_pending_ref = false;
    free(b->signal_choice);
    b->signal_choice = nullptr;
    b->n_choice = b->cap_choice = 0;
}

static int fb_cmp(const void *x, const void *y)
{
    const ge_antenna_fallback *a = x, *b = y;
    if (a->sys != b->sys) return a->sys < b->sys ? -1 : 1;
    if (a->band != b->band) return a->band < b->band ? -1 : 1;
    if (a->used_sys != b->used_sys) return a->used_sys < b->used_sys ? -1 : 1;
    if (a->used_band != b->used_band) return a->used_band < b->used_band ? -1 : 1;
    return 0;
}

size_t ge_baseline_antenna_fallbacks(const ge_baseline *b, ge_antenna_fallback out[140])
{
    size_t n = 0;
    if (b->cfg.ref_antenna) n += ge_antenna_fallbacks_used(b->cfg.ref_antenna, out);
    if (b->ppp.cfg.rcv_antenna) n += ge_antenna_fallbacks_used(b->ppp.cfg.rcv_antenna, out + n);
    if (n > 1) qsort(out, n, sizeof *out, fb_cmp);
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (k == 0 || fb_cmp(&out[k - 1], &out[i]) != 0) out[k++] = out[i];
    return k;
}

int ge_baseline_reset(ge_baseline *b)
{
    int rc = ge_ppp_reset(&b->ppp);
    if (b->has_pending_ref) ge_epoch_obs_free(&b->pending_ref);
    b->has_pending_ref = false;
    b->n_choice = 0;
    b->has_ztd_sigma = false;
    return rc;
}

void ge_baseline_move_reference(ge_baseline *b, const double ref_pos[3])
{
    double d[3];
    ge_sub(ref_pos, b->ref_pos, d);
    memcpy(b->ref_pos, ref_pos, sizeof b->ref_pos);
    b->ref_geo = ge_geodetic_from_ecef(ref_pos);
    ge_ppp_shift_position(&b->ppp, d);
}

void ge_baseline_reference(const ge_baseline *b, double out[3]) { memcpy(out, b->ref_pos, 3 * sizeof(double)); }

static int obs_clone(ge_epoch_obs *dst, const ge_epoch_obs *src)
{
    *dst = (ge_epoch_obs){.t = src->t, .station_id = src->station_id};
    for (size_t i = 0; i < src->n_sats; i++) {
        int rc = ge_epoch_obs_push(dst, &src->sats[i]);
        if (rc != GC_OK) {
            ge_epoch_obs_free(dst);
            return rc;
        }
    }
    return GC_OK;
}

int ge_baseline_push_reference(ge_baseline *b, const ge_epoch_obs *obs)
{
    if (!b || !obs) return GC_ERR_NULL;
    ge_epoch_obs c;
    int rc = obs_clone(&c, obs);
    if (rc != GC_OK) return rc;
    if (b->has_pending_ref) ge_epoch_obs_free(&b->pending_ref);
    b->pending_ref = c;
    b->has_pending_ref = true;
    return GC_OK;
}

int ge_baseline_push_rover(ge_baseline *b, const ge_epoch_obs *obs, const ge_nav_store *nav, ge_ppp_solution *sol,
                           ge_ppp_error *err)
{
    if (!b || !obs || !nav) return GC_ERR_NULL;
    if (!b->has_pending_ref) return GC_NONE;
    if (fabs(ge_epoch_diff(b->pending_ref.t, obs->t)) > 0.05) {
        b->n_skipped++;
        return GC_NONE;
    }
    ge_epoch_obs r = b->pending_ref;
    b->has_pending_ref = false;
    int rc = ge_baseline_process_pair(b, &r, obs, nav, sol, err);
    ge_epoch_obs_free(&r);
    return rc;
}

/* ---- Simples différences --------------------------------------------------------------------- */
typedef struct {
    const ge_sat_obs *sb, *sa;
    double corr_m, az, el, res;
} pre_t;

typedef struct {
    uint32_t *v;
    size_t n;
} pair_list;

static int dcmp(const void *a, const void *b) { return gc_total_cmp(*(const double *)a, *(const double *)b); }

static int single_differences(const ge_baseline *bl, const ge_epoch_obs *a, const ge_epoch_obs *b,
                              const ge_sat_provider *prov, ge_epoch_obs *sd, pair_list **pairs_out)
{
    double zhd_a, zwd_a;
    ge_saastamoinen_zenith(&bl->ref_geo, bl->cfg.humidity, &zhd_a, &zwd_a);
    double doy = ge_day_of_year(b->t);
    double mask = ge_rad(bl->cfg.ppp.elevation_mask_deg);
    pre_t *pre = calloc(b->n_sats ? b->n_sats : 1, sizeof *pre);
    if (!pre) return GC_ERR_NOMEM;
    size_t np = 0;
    int rc = GC_OK;
    for (size_t i = 0; i < b->n_sats && rc == GC_OK; i++) {
        const ge_sat_obs *sb = &b->sats[i];
        const ge_sat_obs *sa = ge_epoch_obs_sat(a, sb->sat);
        if (!sa) continue;
        bool has_code = false;
        double code_a = 0.0;
        for (size_t k = 0; k < sa->n_signals; k++)
            if (sa->signals[k].has_code) {
                code_a = sa->signals[k].code;
                has_code = true;
                break;
            }
        if (!has_code) continue;
        ge_epoch t_tx = ge_epoch_add_secs(a->t, -(code_a / GC_C));
        ge_sat_state s0, st;
        int r = ge_provider_sat_state(prov, sb->sat, t_tx, &s0);
        if (r == GC_NONE) continue;
        if (r != GC_OK) {
            rc = r;
            break;
        }
        t_tx = ge_epoch_add_secs(t_tx, -s0.clk);
        r = ge_provider_sat_state(prov, sb->sat, t_tx, &st);
        if (r == GC_NONE) continue;
        if (r != GC_OK) {
            rc = r;
            break;
        }
        double e[3], sat_rot[3];
        double rho_a = ge_geometric_range(bl->ref_pos, st.pos, e, sat_rot);
        double az, el;
        ge_azimuth_elevation(&bl->ref_geo, bl->ref_pos, sat_rot, &az, &el);
        if (el < mask) continue;
        double mh, mw;
        ge_niell_mapping(&bl->ref_geo, el, doy, &mh, &mw);
        double corr_m = rho_a - GC_C * st.clk + mh * zhd_a + mw * zwd_a;
        pre[np++] = (pre_t){sb, sa, corr_m, az, el, code_a - corr_m};
    }
    /* horloge de A par constellation : médiane des résidus de code */
    bool has_clk[8] = {false};
    double clk_a[8] = {0};
    double *r = calloc(np ? np : 1, sizeof *r);
    if (!r) rc = GC_ERR_NOMEM;
    for (int sys = 0; rc == GC_OK && sys < 8; sys++) {
        size_t m = 0;
        for (size_t i = 0; i < np; i++)
            if ((int)pre[i].sb->sat.sys == sys) r[m++] = pre[i].res;
        if (m == 0) continue;
        qsort(r, m, sizeof *r, dcmp);
        clk_a[sys] = r[m / 2];
        has_clk[sys] = true;
    }
    free(r);
    *sd = (ge_epoch_obs){.t = b->t, .station_id = b->station_id};
    pair_list *pairs = calloc(np ? np : 1, sizeof *pairs);
    if (!pairs) rc = GC_ERR_NOMEM;
    size_t npairs = 0;
    ge_obs_signal *sigs = nullptr;
    uint32_t *pa = nullptr;
    for (size_t i = 0; rc == GC_OK && i < np; i++) {
        const pre_t *p = &pre[i];
        const ge_sat_obs *sb = p->sb, *sa = p->sa;
        gc_constellation sys = sb->sat.sys;
        double corr_m = p->corr_m + (has_clk[sys] ? clk_a[sys] : 0.0);
        bool has_chan = sb->has_glo_channel || sa->has_glo_channel;
        int8_t chan = sb->has_glo_channel ? sb->glo_channel : sa->glo_channel;
        sigs = calloc(sb->n_signals ? sb->n_signals : 1, sizeof *sigs);
        pa = calloc(sb->n_signals ? sb->n_signals : 1, sizeof *pa);
        if (!sigs || !pa) {
            rc = GC_ERR_NOMEM;
            break;
        }
        size_t ns = 0;
        for (size_t k = 0; k < sb->n_signals; k++) {
            const ge_obs_signal *xb = &sb->signals[k];
            const ge_obs_signal *xa = nullptr;
            for (size_t q = 0; q < sa->n_signals; q++)
                if (gc_signal_eq(sa->signals[q].sig, xb->sig)) {
                    xa = &sa->signals[q];
                    break;
                }
            if (!xa) {
                /* tri stable par code : le premier au plus petit code */
                for (size_t q = 0; q < sa->n_signals; q++) {
                    const ge_obs_signal *x = &sa->signals[q];
                    if (!ge_same_signal(sys, xb->sig, x->sig)) continue;
                    if (!xa || x->sig.attr < xa->sig.attr) xa = x;
                }
            }
            if (!xa) continue;
            double lambda = 0.0;
            bool has_l = gc_wavelength(sys, xb->sig.band, has_chan, chan, &lambda) == GC_OK;
            double ant = bl->cfg.ref_antenna ? ge_antenna_receiver_correction(bl->cfg.ref_antenna, sys, xb->sig.band, p->az, p->el) : 0.0;
            ge_obs_signal o = {.sig = xb->sig};
            if (xb->has_code && xa->has_code) {
                o.has_code = true;
                o.code = xb->code - xa->code + corr_m + ant;
            }
            if (xb->has_phase && xa->has_phase && has_l) {
                o.has_phase = true;
                o.phase = xb->phase - xa->phase + (corr_m + ant) / lambda;
            }
            if (!o.has_code && !o.has_phase) continue;
            if (xb->has_cnr && xa->has_cnr) {
                o.has_cnr = true;
                o.cnr = fmin(xb->cnr, xa->cnr);
            } else if (xb->has_cnr || xa->has_cnr) {
                o.has_cnr = true;
                o.cnr = xb->has_cnr ? xb->cnr : xa->cnr;
            }
            if (xb->has_lock && xa->has_lock) {
                o.has_lock = true;
                o.lock_ms = xb->lock_ms < xa->lock_ms ? xb->lock_ms : xa->lock_ms;
            } else if (xb->has_lock || xa->has_lock) {
                o.has_lock = true;
                o.lock_ms = xb->has_lock ? xb->lock_ms : xa->lock_ms;
            }
            o.slip = xb->slip || xa->slip;
            o.half_cycle = xb->half_cycle || xa->half_cycle;
            sigs[ns] = o;
            pa[ns] = xa->sig.attr;
            ns++;
        }
        if (ns > 0) {
            ge_sat_obs so = {.sat = sb->sat, .has_glo_channel = has_chan, .glo_channel = has_chan ? chan : 0,
                             .signals = sigs, .n_signals = ns, .cap_signals = ns};
            rc = ge_epoch_obs_push(sd, &so);
            if (rc == GC_OK) {
                pairs[npairs].v = pa;
                pairs[npairs].n = ns;
                npairs++;
                pa = nullptr;
            }
        }
        free(sigs);
        free(pa);
        sigs = nullptr;
        pa = nullptr;
    }
    free(pre);
    if (rc != GC_OK) {
        for (size_t i = 0; i < npairs; i++) free(pairs[i].v);
        free(pairs);
        ge_epoch_obs_free(sd);
        return rc;
    }
    *pairs_out = pairs;
    return GC_OK;
}

/* ---- Harmonisation des codes ------------------------------------------------------------------ */
typedef struct {
    gc_constellation sys;
    uint8_t band;
    uint32_t cb, ca;
    size_t n;
} pair_count;

static ge_signal_choice *choice_get(ge_baseline *b, gc_constellation sys, uint8_t band)
{
    for (size_t i = 0; i < b->n_choice; i++)
        if (b->signal_choice[i].sys == sys && b->signal_choice[i].band == band) return &b->signal_choice[i];
    return nullptr;
}

static int choice_set(ge_baseline *b, gc_constellation sys, uint8_t band, uint32_t cb, uint32_t ca)
{
    ge_signal_choice *c = choice_get(b, sys, band);
    if (!c) {
        if (b->n_choice == b->cap_choice) {
            size_t nc = b->cap_choice ? b->cap_choice * 2 : 8;
            ge_signal_choice *q = realloc(b->signal_choice, nc * sizeof *q);
            if (!q) return GC_ERR_NOMEM;
            b->signal_choice = q;
            b->cap_choice = nc;
        }
        c = &b->signal_choice[b->n_choice++];
        c->sys = sys;
        c->band = band;
    }
    c->code_b = cb;
    c->code_a = ca;
    return GC_OK;
}

static int harmonize(ge_baseline *b, ge_epoch_obs *sd, const pair_list *pairs)
{
    size_t total = 0;
    for (size_t i = 0; i < sd->n_sats; i++) total += sd->sats[i].n_signals;
    pair_count *pc = calloc(total ? total : 1, sizeof *pc);
    struct {
        gc_constellation sys;
        uint8_t band;
    } *keys = calloc(total ? total : 1, sizeof *keys), *switched = calloc(total ? total : 1, sizeof *switched);
    if (!pc || !keys || !switched) {
        free(pc);
        free(keys);
        free(switched);
        return GC_ERR_NOMEM;
    }
    size_t npc = 0, nk = 0, nsw = 0;
    for (size_t i = 0; i < sd->n_sats; i++) {
        const ge_sat_obs *so = &sd->sats[i];
        for (size_t k = 0; k < so->n_signals && k < pairs[i].n; k++) {
            const ge_obs_signal *x = &so->signals[k];
            if (!x->has_phase) continue;
            uint32_t ca = pairs[i].v[k];
            size_t q = 0;
            for (; q < npc; q++)
                if (pc[q].sys == so->sat.sys && pc[q].band == x->sig.band && pc[q].cb == x->sig.attr && pc[q].ca == ca) break;
            if (q == npc) {
                pc[npc++] = (pair_count){so->sat.sys, x->sig.band, x->sig.attr, ca, 0};
                size_t z = 0;
                for (; z < nk; z++)
                    if (keys[z].sys == so->sat.sys && keys[z].band == x->sig.band) break;
                if (z == nk) {
                    keys[nk].sys = so->sat.sys;
                    keys[nk].band = x->sig.band;
                    nk++;
                }
            }
            pc[q].n++;
        }
    }
    bool avoid_b = b->cfg.avoid_gps_l2w_b, avoid_a = b->cfg.avoid_gps_l2w_a;
#define AVOIDED(sy, bd, cb, ca) ((sy) == GC_GPS && (bd) == 2 && ((avoid_b && (cb) == 'W') || (avoid_a && (ca) == 'W')))
    int rc = GC_OK;
    for (size_t z = 0; z < nk && rc == GC_OK; z++) {
        gc_constellation sys = keys[z].sys;
        uint8_t band = keys[z].band;
        bool any_pref = false;
        for (size_t q = 0; q < npc; q++)
            if (pc[q].sys == sys && pc[q].band == band && !AVOIDED(sys, band, pc[q].cb, pc[q].ca)) any_pref = true;
        const pair_count *best = nullptr;
        for (size_t q = 0; q < npc; q++) {
            const pair_count *c = &pc[q];
            if (c->sys != sys || c->band != band) continue;
            if (any_pref && AVOIDED(sys, band, c->cb, c->ca)) continue;
            if (!best) {
                best = c;
                continue;
            }
            /* plus fréquent ; puis même code des deux côtés ; puis la plus petite paire */
            int cmp = c->n > best->n ? 1 : c->n < best->n ? -1 : 0;
            if (cmp == 0) {
                bool cs = c->cb == c->ca, bs = best->cb == best->ca;
                cmp = cs > bs ? 1 : cs < bs ? -1 : 0;
            }
            if (cmp == 0) {
                /* ordre inverse : la plus petite paire l'emporte */
                cmp = c->cb < best->cb ? 1 : c->cb > best->cb ? -1 : c->ca < best->ca ? 1 : c->ca > best->ca ? -1 : 0;
            }
            if (cmp >= 0) best = c;
        }
        if (!best) continue;
        ge_signal_choice *cur = choice_get(b, sys, band);
        if (cur) {
            size_t n_cur = 0;
            for (size_t q = 0; q < npc; q++)
                if (pc[q].sys == sys && pc[q].band == band && pc[q].cb == cur->code_b && pc[q].ca == cur->code_a) n_cur = pc[q].n;
            bool back = AVOIDED(sys, band, cur->code_b, cur->code_a) && !AVOIDED(sys, band, best->cb, best->ca) && best->n >= 4;
            bool differ = cur->code_b != best->cb || cur->code_a != best->ca;
            if (differ && (n_cur == 0 || back || best->n >= 2 * n_cur + 2)) {
                rc = choice_set(b, sys, band, best->cb, best->ca);
                switched[nsw].sys = sys;
                switched[nsw].band = band;
                nsw++;
            }
        } else {
            rc = choice_set(b, sys, band, best->cb, best->ca);
        }
    }
#undef AVOIDED
    for (size_t i = 0; rc == GC_OK && i < sd->n_sats; i++) {
        ge_sat_obs *so = &sd->sats[i];
        gc_constellation sys = so->sat.sys;
        size_t keep = 0;
        for (size_t k = 0; k < so->n_signals; k++) {
            ge_obs_signal *x = &so->signals[k];
            uint32_t ca = k < pairs[i].n ? pairs[i].v[k] : x->sig.attr;
            ge_signal_choice *c = choice_get(b, sys, x->sig.band);
            bool ok = !c || (c->code_b == x->sig.attr && c->code_a == ca);
            if (ok) so->signals[keep++] = *x;
        }
        so->n_signals = keep;
        for (size_t k = 0; k < so->n_signals; k++)
            for (size_t q = 0; q < nsw; q++)
                if (switched[q].sys == sys && switched[q].band == so->signals[k].sig.band) so->signals[k].slip = true;
    }
    if (rc == GC_OK) {
        size_t keep = 0;
        for (size_t i = 0; i < sd->n_sats; i++) {
            if (sd->sats[i].n_signals == 0)
                ge_sat_obs_free(&sd->sats[i]);
            else
                sd->sats[keep++] = sd->sats[i];
        }
        sd->n_sats = keep;
    }
    free(pc);
    free(keys);
    free(switched);
    return rc;
}

int ge_baseline_process_pair(ge_baseline *b, const ge_epoch_obs *a, const ge_epoch_obs *bo, const ge_nav_store *nav,
                             ge_ppp_solution *sol, ge_ppp_error *err)
{
    if (!b || !a || !bo || !nav || !sol) return GC_ERR_NULL;
    ge_sat_provider prov = ge_baseline_provider(nav);
    ge_epoch_obs sd;
    pair_list *pairs = nullptr;
    int rc = single_differences(b, a, bo, &prov, &sd, &pairs);
    if (rc != GC_OK) return rc;
    size_t npairs = sd.n_sats;
    rc = harmonize(b, &sd, pairs);
    for (size_t i = 0; i < npairs; i++) free(pairs[i].v);
    free(pairs);
    if (rc != GC_OK) {
        ge_epoch_obs_free(&sd);
        return rc;
    }
    if (sd.n_sats < 4) {
        if (err) {
            err->kind = GE_PPP_NOT_ENOUGH_SATS;
            err->n = sd.n_sats;
            snprintf(err->msg, sizeof err->msg, "pas assez de satellites utilisables (%zu)", sd.n_sats);
        }
        ge_epoch_obs_free(&sd);
        return GC_ERR_DOMAIN;
    }
    double pos_b[3];
    if (ge_ppp_position(&b->ppp, pos_b) != GC_OK) memcpy(pos_b, b->ref_pos, sizeof pos_b);
    double d[3];
    ge_sub(pos_b, b->ref_pos, d);
    double len_km = ge_norm(d) / 1000.0;
    double sigma_m = fmax(b->cfg.iono_ppm * len_km * 1000.0, b->cfg.iono_min_m);
    b->ppp.cfg.has_iono_gm = true;
    b->ppp.cfg.iono_gm_sz = sigma_m;
    b->ppp.cfg.iono_gm_tau = b->cfg.iono_tau_s;
    double dh = ge_geodetic_from_ecef(pos_b).h - b->ref_geo.h;
    double sigma_ztd = ge_baseline_ztd_sigma(&b->cfg, len_km * 1000.0, dh);
    double granted = b->has_ztd_sigma ? b->ztd_sigma : 0.0;
    if (sigma_ztd > granted) {
        if (b->has_ztd_sigma) ge_ppp_inflate_ztd(&b->ppp, sigma_ztd * sigma_ztd - granted * granted);
        b->ppp.cfg.sigma0_ztd = sigma_ztd;
        b->has_ztd_sigma = true;
        b->ztd_sigma = sigma_ztd;
    }
    b->n_epochs++;
    rc = ge_ppp_process_with(&b->ppp, &sd, &prov, nullptr, sol, err);
    ge_epoch_obs_free(&sd);
    return rc;
}

int ge_baseline_signal_codes(const ge_baseline *b, ge_string *out)
{
    if (!b || !out) return GC_ERR_NULL;
    *out = (ge_string){0};
    size_t n = b->n_choice;
    size_t *idx = malloc((n ? n : 1) * sizeof *idx);
    if (!idx) return GC_ERR_NOMEM;
    for (size_t i = 0; i < n; i++) idx[i] = i;
    /* tri par (constellation, bande) : clés distinctes */
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0; j--) {
            const ge_signal_choice *x = &b->signal_choice[idx[j - 1]], *y = &b->signal_choice[idx[j]];
            if (x->sys > y->sys || (x->sys == y->sys && x->band > y->band)) {
                size_t t = idx[j];
                idx[j] = idx[j - 1];
                idx[j - 1] = t;
            } else
                break;
        }
    ge_ds d = {0};
    for (size_t i = 0; i < n; i++) {
        const ge_signal_choice *c = &b->signal_choice[idx[i]];
        if (i) ge_ds_ch(&d, ' ');
        ge_ds_ch(&d, gc_sys_letter(c->sys));
        ge_ds_uint(&d, c->band, 0, false);
        ge_ds_cp(&d, c->code_b);
        if (c->code_b != c->code_a) {
            ge_ds_ch(&d, '/');
            ge_ds_cp(&d, c->code_a);
        }
    }
    free(idx);
    if (d.oom) {
        ge_ds_free(&d);
        return GC_ERR_NOMEM;
    }
    if (!d.s) {
        out->s = calloc(1, 1);
        if (!out->s) return GC_ERR_NOMEM;
        return GC_OK;
    }
    out->s = d.s;
    out->len = d.len;
    return GC_OK;
}
