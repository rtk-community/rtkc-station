/* Position autonome en code : port de crates/gnss-engine/src/spp.rs. */
#include "gnss_engine/ge_spp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "ge_rsx.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_ppp.h"

/* `code(so)` : pseudodistance sans ionosphère (GPS L1/L2|L5, Galileo E1/E5|E7). */
static bool iono_free_code(const ge_sat_obs *so, double *out)
{
    static const uint8_t GB[2] = {2, 5}, EB[2] = {5, 7};
    const uint8_t *bands;
    if (so->sat.sys == GC_GPS)
        bands = GB;
    else if (so->sat.sys == GC_GALILEO)
        bands = EB;
    else
        return false;
    double p1, p2;
    bool h1 = false;
    for (int pass = 0; pass < 3; pass++) {
        uint8_t band = pass == 0 ? 1 : bands[pass - 1];
        size_t np;
        const uint32_t *prio = ge_signal_priority(so->sat.sys, band, &np);
        bool found = false;
        double p = 0.0;
        for (size_t a = 0; a < np && !found; a++) {
            const ge_obs_signal *s = nullptr;
            for (size_t k = 0; k < so->n_signals && !s; k++)
                if (so->signals[k].sig.band == band && so->signals[k].sig.attr == prio[a]) s = &so->signals[k];
            if (s && s->has_code && isfinite(s->code) && s->code > 1e6 && s->code < 1e8) {
                found = true;
                p = s->code;
            }
        }
        if (pass == 0) {
            if (!found) return false;
            p1 = p;
            h1 = true;
            continue;
        }
        if (!found || !h1) continue;
        p2 = p;
        double f1, f2;
        if (ge_sat_obs_frequency(so, 1, &f1) != GC_OK) return false;
        if (ge_sat_obs_frequency(so, band, &f2) != GC_OK) return false;
        *out = (f1 * f1 * p1 - f2 * f2 * p2) / (f1 * f1 - f2 * f2);
        return true;
    }
    return false;
}

typedef struct {
    gc_constellation sys;
    double p;
    double sat[3];
} sobs;

int ge_spp_solve(const ge_epoch_obs *e, const ge_nav_store *nav, const double *approx, ge_spp_solution *out)
{
    if (!e || !nav || !out) return GC_ERR_NULL;
    sobs *obs = malloc((e->n_sats + 1) * sizeof *obs);
    double *rows = nullptr, *resid = nullptr;
    size_t *ridx = nullptr;
    cp_mat x = {0}, a = {0}, v = {0}, delta = {0};
    cp_svd svd = {0};
    bool has_svd = false;
    int rc = GC_ERR_NOMEM;
    if (!obs) return GC_ERR_NOMEM;
    size_t nobs = 0;
    for (size_t i = 0; i < e->n_sats; i++) {
        const ge_sat_obs *s = &e->sats[i];
        bool dup = false;
        for (size_t k = 0; k < i && !dup; k++)
            dup = e->sats[k].sat.sys == s->sat.sys && e->sats[k].sat.prn == s->sat.prn;
        if (dup) continue;
        double p;
        if (!iono_free_code(s, &p)) continue;
        ge_epoch tx = ge_epoch_add_secs(e->t, -(p / GC_C));
        const ge_ephemeris *eph = ge_nav_store_select(nav, s->sat, tx);
        if (!eph) continue;
        ge_sat_state st0 = ge_eph_state(eph, tx);
        ge_sat_state st = ge_eph_state(eph, ge_epoch_add_secs(tx, -st0.clk));
        if (!(isfinite(st.pos[0]) && isfinite(st.pos[1]) && isfinite(st.pos[2]) && isfinite(st.clk))) continue;
        obs[nobs++] = (sobs){s->sat.sys, p + GC_C * st.clk, {st.pos[0], st.pos[1], st.pos[2]}};
    }
    double start[3] = {0.0, 0.0, 0.0};
    if (approx && isfinite(approx[0]) && isfinite(approx[1]) && isfinite(approx[2]) && ge_norm(approx) > 5e6 &&
        ge_norm(approx) < 8e6)
        memcpy(start, approx, sizeof start);
    rows = malloc((nobs + 1) * 5 * sizeof *rows);
    resid = malloc((nobs + 1) * sizeof *resid);
    ridx = malloc((nobs + 1) * sizeof *ridx);
    if (!rows || !resid || !ridx) goto done;
    const double el_min = ge_rad(10.0);
    for (int outer = 0; outer < 8; outer++) {
        gc_constellation systems[2];
        size_t ns = 0;
        for (int q = 0; q < 2; q++) {
            gc_constellation sy = q == 0 ? GC_GPS : GC_GALILEO;
            for (size_t i = 0; i < nobs; i++)
                if (obs[i].sys == sy) {
                    systems[ns++] = sy;
                    break;
                }
        }
        size_t n = 3 + ns;
        if (nobs <= n) {
            rc = GC_NONE;
            goto done;
        }
        if (cp_mat_zeros(&x, n, 1)) goto done;
        for (int i = 0; i < 3; i++) x.data[i] = start[i];
        bool converged = false;
        for (int it = 0; it < 15; it++) {
            double pos[3] = {x.data[0], x.data[1], x.data[2]};
            bool surface = ge_norm(pos) > 5e6;
            ge_geodetic geo = ge_geodetic_from_ecef(pos);
            size_t nr = 0;
            for (size_t i = 0; i < nobs; i++) {
                double los[3], rot[3];
                double range = ge_geometric_range(pos, obs[i].sat, los, rot);
                double trop = 0.0;
                if (surface) {
                    double el;
                    ge_azimuth_elevation(&geo, pos, rot, nullptr, &el);
                    if (el < el_min) continue;
                    double dry, wet;
                    ge_saastamoinen_zenith(&geo, 0.5, &dry, &wet);
                    trop = (dry + wet) / sin(el);
                }
                size_t clock = 3 + (systems[0] == obs[i].sys ? 0 : 1);
                double *row = &rows[nr * n];
                for (size_t k = 0; k < n; k++) row[k] = 0.0;
                for (int k = 0; k < 3; k++) row[k] = -los[k];
                row[clock] = 1.0;
                resid[nr++] = obs[i].p - range - trop - x.data[clock];
            }
            if (nr <= n) {
                rc = GC_NONE;
                goto done;
            }
            if (cp_mat_from_row_slice(&a, nr, n, rows) || cp_mat_from_col_slice(&v, nr, 1, resid)) goto done;
            if (has_svd) cp_svd_free(&svd);
            has_svd = false;
            int r = cp_svd_new(&svd, &a);
            if (r == GC_ERR_ARG) {
                /* nalgebra panique (valeur singulière NaN) : pas de solution. */
                rc = GC_NONE;
                goto done;
            }
            if (r) goto done;
            has_svd = true;
            size_t rank = 0;
            for (size_t k = 0; k < svd.n; k++)
                if (svd.sv[k] > 1e-8) rank++;
            if (rank != n) {
                rc = GC_NONE;
                goto done;
            }
            r = cp_svd_solve(&delta, &svd, &v, 1e-8);
            if (r == GC_ERR_ARG || r == GC_NONE) {
                rc = GC_NONE;
                goto done;
            }
            if (r) goto done;
            for (size_t k = 0; k < n; k++)
                if (!isfinite(delta.data[k])) {
                    rc = GC_NONE;
                    goto done;
                }
            if (cp_mat_add(&x, &x, &delta)) goto done;
            if (sqrt(cp_dot(delta.data, 1, delta.data, 1, n)) < 1e-4) {
                converged = true;
                break;
            }
        }
        if (!converged) {
            rc = GC_NONE;
            goto done;
        }
        double pos[3] = {x.data[0], x.data[1], x.data[2]};
        double nn = ge_norm(pos);
        if (!(nn >= 5e6 && nn < 8e6)) {
            rc = GC_NONE;
            goto done;
        }
        ge_geodetic geo = ge_geodetic_from_ecef(pos);
        size_t nr = 0;
        for (size_t i = 0; i < nobs; i++) {
            double rot[3];
            double range = ge_geometric_range(pos, obs[i].sat, nullptr, rot);
            double el;
            ge_azimuth_elevation(&geo, pos, rot, nullptr, &el);
            if (el < el_min) continue;
            double dry, wet;
            ge_saastamoinen_zenith(&geo, 0.5, &dry, &wet);
            size_t clock = 3 + (systems[0] == obs[i].sys ? 0 : 1);
            ridx[nr] = i;
            resid[nr++] = obs[i].p - range - (dry + wet) / sin(el) - x.data[clock];
        }
        if (nr <= n) {
            rc = GC_NONE;
            goto done;
        }
        double s2 = -0.0;
        for (size_t k = 0; k < nr; k++) s2 += resid[k] * resid[k];
        double rms = sqrt(s2 / (double)nr);
        if (rms <= 10.0) {
            memcpy(out->pos, pos, sizeof pos);
            out->n_sats = nr;
            out->rms_m = rms;
            out->iono_free = true;
            rc = GC_OK;
            goto done;
        }
        size_t w = 0;
        for (size_t k = 1; k < nr; k++)
            if (gc_total_cmp(fabs(resid[k]), fabs(resid[w])) >= 0) w = k;
        size_t worst = ridx[w];
        memmove(&obs[worst], &obs[worst + 1], (nobs - worst - 1) * sizeof *obs);
        nobs--;
    }
    rc = GC_NONE;
done:
    free(obs);
    free(rows);
    free(resid);
    free(ridx);
    cp_mat_free(&x);
    cp_mat_free(&a);
    cp_mat_free(&v);
    cp_mat_free(&delta);
    if (has_svd) cp_svd_free(&svd);
    return rc;
}
