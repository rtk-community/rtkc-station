/* Atmosphère régionale PPP-RTK : port de crates/gnss-engine/src/atmo.rs. */
#include "gnss_engine/ge_atmo.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ge_rsx.h"
#include "gnss_codec/gc_rs.h"

void ge_station_atmo_free(ge_station_atmo *s)
{
    if (!s) return;
    free(s->station.s);
    free(s->slants);
    memset(s, 0, sizeof *s);
}

int ge_atmo_extract(const char *station, size_t n, const ge_ppp *ppp, const ge_ppp_solution *sol, ge_station_atmo *out)
{
    if (!ppp || !sol || !out || (n && !station)) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    out->slants = calloc(sol->n_sats + 1, sizeof *out->slants);
    if (!out->slants) return GC_ERR_NOMEM;
    if (n) {
        out->station.s = malloc(n + 1);
        if (!out->station.s) {
            ge_station_atmo_free(out);
            return GC_ERR_NOMEM;
        }
        memcpy(out->station.s, station, n);
        out->station.s[n] = 0;
        out->station.len = n;
    }
    ge_geodetic pos = ge_ppp_solution_geodetic(sol);
    for (size_t i = 0; i < sol->n_sats; i++) {
        const ge_sat_solution *s = &sol->sats[i];
        if (s->rejected || !s->has_iono) continue;
        const ge_sys_bands *b = nullptr;
        for (size_t k = 0; k < ppp->cfg.n_bands && !b; k++)
            if (ppp->cfg.bands[k].sys == s->sat.sys) b = &ppp->cfg.bands[k];
        if (!b || b->n == 0) continue;
        double f1;
        if (gc_frequency(s->sat.sys, b->bands[0], false, 0, &f1) != GC_OK) continue;
        double az = ge_rad(s->az_deg), el = ge_rad(s->el_deg), lat_pp, lon_pp, mf;
        ge_pierce_point(&pos, az, el, GE_H_IONO_KM, &lat_pp, &lon_pp, &mf);
        double to_tecu = f1 * f1 / 40.3e16, var;
        if (ge_ppp_variance(ppp, ge_sk_iono(s->sat), &var) != GC_OK) var = 1.0;
        out->slants[out->n_slants++] =
            (ge_slant_iono){s->sat, az, el, lat_pp, lon_pp, mf, s->iono_m * to_tecu, sqrt(fmax(var, 0.0)) * to_tecu};
    }
    out->pos = pos;
    out->t = sol->t;
    out->zhd = sol->zhd;
    out->zwd = sol->ztd_wet;
    out->zwd_sigma = sol->ztd_sigma;
    return GC_OK;
}

void ge_regional_model_free(ge_regional_model *m)
{
    if (!m) return;
    for (size_t i = 0; i < m->n_station_bias; i++) free(m->station_bias[i].station.s);
    free(m->station_bias);
    free(m->zwd_nodes);
    memset(m, 0, sizeof *m);
}

static void design(const ge_slant_iono *o, double lat0, double lon0, double h[4])
{
    double dlat = ge_deg(o->lat_pp - lat0), dlon = ge_deg(o->lon_pp - lon0);
    h[0] = o->mf;
    h[1] = o->mf * dlat;
    h[2] = o->mf * dlon;
    h[3] = o->mf * dlat * dlon;
}

/* Constellations présentes dans les obliques d'une station, triées. */
static size_t systems_of(const ge_station_atmo *s, gc_constellation out[GC_N_CONSTELLATIONS])
{
    size_t n = 0;
    for (int sy = 0; sy < GC_N_CONSTELLATIONS; sy++)
        for (size_t i = 0; i < s->n_slants; i++)
            if ((int)s->slants[i].sat.sys == sy) {
                out[n++] = (gc_constellation)sy;
                break;
            }
    return n;
}

double ge_regional_vtec_at(const ge_regional_model *m, double lat, double lon)
{
    double dlat = ge_deg(lat - m->lat0), dlon = ge_deg(lon - m->lon0);
    return m->a[0] + m->a[1] * dlat + m->a[2] * dlon + m->a[3] * dlat * dlon;
}

int ge_atmo_fit(const ge_station_atmo *st, size_t ns, double sb, ge_regional_model *out)
{
    if (!out || (ns && !st)) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    if (ns == 0) return GC_NONE;
    double lat0 = -0.0, lon0 = -0.0;
    for (size_t i = 0; i < ns; i++) lat0 += st[i].pos.lat;
    lat0 /= (double)ns;
    for (size_t i = 0; i < ns; i++) lon0 += st[i].pos.lon;
    lon0 /= (double)ns;
    cp_mat ata = {0}, atb = {0}, h = {0}, ht = {0}, hh = {0}, cov = {0}, x = {0};
    int rc = GC_ERR_NOMEM;
    if (cp_mat_zeros(&ata, 4, 4) || cp_mat_zeros(&atb, 4, 1) || cp_mat_zeros(&h, 4, 1)) goto done;
    size_t n_obs = 0;
    for (size_t si = 0; si < ns; si++) {
        const ge_station_atmo *s = &st[si];
        gc_constellation sys[GC_N_CONSTELLATIONS];
        size_t nsys = systems_of(s, sys);
        for (size_t q = 0; q < nsys; q++) {
            const ge_slant_iono *r = nullptr;
            for (size_t i = 0; i < s->n_slants; i++)
                if (s->slants[i].sat.sys == sys[q] && (!r || gc_total_cmp(s->slants[i].el, r->el) >= 0)) r = &s->slants[i];
            if (!r) continue;
            double hr[4], ho[4];
            design(r, lat0, lon0, hr);
            for (size_t i = 0; i < s->n_slants; i++) {
                const ge_slant_iono *o = &s->slants[i];
                if (o->sat.sys != sys[q] || o == r) continue;
                design(o, lat0, lon0, ho);
                for (int k = 0; k < 4; k++) h.data[k] = ho[k] - hr[k];
                double y = o->stec_tecu - r->stec_tecu;
                double sigma = fmax(sqrt(cp_powi(o->sigma_tecu, 2) + cp_powi(r->sigma_tecu, 2)), 0.05) / fmax(sin(o->el), 0.1);
                double w = 1.0 / (sigma * sigma);
                if (cp_mat_transpose(&ht, &h) || cp_mat_mul(&hh, &h, &ht) || cp_mat_scale(&hh, &hh, w) ||
                    cp_mat_add(&ata, &ata, &hh) || cp_mat_scale(&hh, &h, y * w) || cp_mat_add(&atb, &atb, &hh))
                    goto done;
                n_obs++;
            }
        }
    }
    if (n_obs < 8) {
        rc = GC_NONE;
        goto done;
    }
    int r = cp_mat_try_inverse(&cov, &ata);
    if (r == GC_NONE) {
        rc = GC_NONE;
        goto done;
    }
    if (r || cp_mat_mul(&x, &cov, &atb)) goto done;
    if (!(sb >= -sb)) {
        rc = GC_ERR_ARG;
        goto done;
    }
    out->t = st[0].t;
    out->lat0 = lat0;
    out->lon0 = lon0;
    for (int k = 0; k < 4; k++) out->a[k] = x.data[k];
    size_t nb = 0;
    for (size_t i = 0; i < ns; i++) nb += GC_N_CONSTELLATIONS;
    out->station_bias = calloc(nb + 1, sizeof *out->station_bias);
    out->zwd_nodes = calloc(ns + 1, sizeof *out->zwd_nodes);
    if (!out->station_bias || !out->zwd_nodes) goto done;
    for (size_t si = 0; si < ns; si++) {
        const ge_station_atmo *s = &st[si];
        gc_constellation sys[GC_N_CONSTELLATIONS];
        size_t nsys = systems_of(s, sys);
        for (size_t q = 0; q < nsys; q++) {
            double sum = -0.0;
            size_t cnt = 0;
            for (size_t i = 0; i < s->n_slants; i++) {
                const ge_slant_iono *o = &s->slants[i];
                if (o->sat.sys != sys[q]) continue;
                sum += o->stec_tecu - ge_regional_vtec_at(out, o->lat_pp, o->lon_pp) * o->mf;
                cnt++;
            }
            double b = sum / (double)(cnt > 1 ? cnt : 1);
            ge_station_bias *e = &out->station_bias[out->n_station_bias];
            if (s->station.len) {
                e->station.s = malloc(s->station.len + 1);
                if (!e->station.s) goto done;
                memcpy(e->station.s, s->station.s, s->station.len + 1);
                e->station.len = s->station.len;
            }
            e->sys = sys[q];
            e->bias = gc_clamp(b, -sb, sb);
            out->n_station_bias++;
        }
    }
    double h0 = -0.0;
    for (size_t i = 0; i < ns; i++) h0 += st[i].pos.h;
    h0 /= (double)ns;
    for (size_t i = 0; i < ns; i++) {
        const ge_station_atmo *s = &st[i];
        if (!(isfinite(s->zwd) && s->zwd_sigma <= GE_ZWD_NODE_SIGMA_MAX)) continue;
        double reduced = s->zwd * exp((s->pos.h - h0) / GE_ZWD_SCALE_HEIGHT_M);
        out->zwd_nodes[out->n_zwd_nodes++] = (ge_zwd_node){s->pos.lat, s->pos.lon, s->pos.h, reduced, s->zwd_sigma};
    }
    out->h0 = h0;
    out->n_obs = n_obs;
    out->sigma_vtec = sqrt(fmax(CP_AT(&cov, 0, 0), 0.0));
    for (int k = 0; k < 4; k++) out->cov_diag[k] = fmax(CP_AT(&cov, k, k), 0.0);
    out->zwd_constraint = false;
    rc = GC_OK;
done:
    cp_mat_free(&ata);
    cp_mat_free(&atb);
    cp_mat_free(&h);
    cp_mat_free(&ht);
    cp_mat_free(&hh);
    cp_mat_free(&cov);
    cp_mat_free(&x);
    if (rc != GC_OK) ge_regional_model_free(out);
    return rc;
}

double ge_regional_sigma_at(const ge_regional_model *m, double lat, double lon)
{
    double dlat = ge_deg(lat - m->lat0), dlon = ge_deg(lon - m->lon0);
    double d = sqrt(dlat * dlat + dlon * dlon);
    return sqrt(m->cov_diag[0] + m->cov_diag[1] * dlat * dlat + m->cov_diag[2] * dlon * dlon +
                m->cov_diag[3] * cp_powi(dlat * dlon, 2) + cp_powi(0.3 * d, 2));
}

int ge_regional_zwd_at(const ge_regional_model *m, double lat, double lon, double h, double *out)
{
    if (!m || !out) return GC_ERR_NULL;
    if (m->n_zwd_nodes == 0) return GC_NONE;
    double num = 0.0, den = 0.0;
    for (size_t i = 0; i < m->n_zwd_nodes; i++) {
        const ge_zwd_node *z = &m->zwd_nodes[i];
        double d = GE_RE_IONO * sqrt(cp_powi(lat - z->lat, 2) + cp_powi((lon - z->lon) * cos(lat), 2));
        double w = 1.0 / (d * d + 1.0e6);
        num += w * z->zwd;
        den += w;
    }
    *out = num / den * exp(-(h - m->h0) / GE_ZWD_SCALE_HEIGHT_M);
    return GC_OK;
}

static int reg_zwd(const void *ctx, double lat, double lon, double h, ge_epoch t, double *zwd, double *sigma)
{
    (void)t;
    const ge_regional_model *m = ctx;
    double z;
    int rc = ge_regional_zwd_at(m, lat, lon, h, &z);
    if (rc) return rc;
    double scale = exp(-(h - m->h0) / GE_ZWD_SCALE_HEIGHT_M), spread = 0.0, formal = 0.0;
    for (size_t i = 0; i < m->n_zwd_nodes; i++) spread = fmax(spread, fabs(m->zwd_nodes[i].zwd * scale - z));
    for (size_t i = 0; i < m->n_zwd_nodes; i++) formal = fmax(formal, m->zwd_nodes[i].sigma);
    double s = fmax(fmax(spread, formal), 0.005);
    if (!(m->zwd_constraint && s <= 0.02)) return GC_NONE;
    *zwd = z;
    *sigma = s;
    return GC_OK;
}

static int reg_stec(const void *ctx, gc_sat sat, double lat_pp, double lon_pp, double mf, ge_epoch t, double *stec,
                    double *sigma)
{
    (void)sat;
    (void)t;
    const ge_regional_model *m = ctx;
    *stec = ge_regional_vtec_at(m, lat_pp, lon_pp) * mf;
    *sigma = ge_regional_sigma_at(m, lat_pp, lon_pp) * mf;
    return GC_OK;
}

static const ge_iono_model_vt REG_VT = {reg_stec, reg_zwd};

ge_iono_model ge_regional_iono_model(const ge_regional_model *m) { return (ge_iono_model){&REG_VT, m}; }

void ge_vtec_free(gc_vtec *v)
{
    if (!v) return;
    for (size_t l = 0; l < v->n_layers; l++) {
        gc_vtec_layer *L = &v->layers[l];
        for (size_t i = 0; i < L->n_cos; i++) free(L->cos[i].v);
        for (size_t i = 0; i < L->n_sin; i++) free(L->sin[i].v);
        free(L->cos);
        free(L->sin);
    }
    free(v->layers);
    memset(v, 0, sizeof *v);
}

int ge_atmo_to_vtec(const ge_regional_model *m, uint8_t degree, double half, gc_vtec *out)
{
    if (!m || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    double tow;
    ge_epoch_to_gps(m->t, nullptr, &tow);
    double sod = ge_rem_euclid_f(tow, 86400.0);
    size_t n = degree, nc = 0, nsn = 0;
    size_t (*ic)[2] = malloc((n + 1) * (n + 1) * sizeof *ic);
    size_t (*is)[2] = malloc((n + 1) * (n + 1) * sizeof *is);
    cp_mat ata = {0}, atb = {0}, h = {0}, ht = {0}, hh = {0}, inv = {0}, x = {0};
    double *p = nullptr;
    int rc = GC_ERR_NOMEM;
    if (!ic || !is) goto done;
    for (size_t ni = 0; ni <= n; ni++)
        for (size_t mi = 0; mi <= ni; mi++) {
            ic[nc][0] = ni;
            ic[nc++][1] = mi;
            if (mi > 0) {
                is[nsn][0] = ni;
                is[nsn++][1] = mi;
            }
        }
    size_t nx = nc + nsn;
    if (cp_mat_zeros(&ata, nx, nx) || cp_mat_zeros(&atb, nx, 1)) goto done;
    const int steps = 9;
    for (int i = 0; i < steps; i++)
        for (int j = 0; j < steps; j++) {
            double dlat = -half + 2.0 * half * (double)i / (double)(steps - 1);
            double dlon = -half + 2.0 * half * (double)j / (double)(steps - 1);
            double lat = m->lat0 + ge_rad(dlat), lon = m->lon0 + ge_rad(dlon);
            double y = ge_regional_vtec_at(m, lat, lon);
            double lon_s = lon + (sod - 50400.0) * GE_PI / 43200.0;
            free(p);
            p = nullptr;
            if (ge_legendre_normalized(n, sin(lat), &p)) goto done;
            if (cp_mat_zeros(&h, nx, 1)) goto done;
            for (size_t k = 0; k < nc; k++) h.data[k] = p[ic[k][0] * (n + 1) + ic[k][1]] * cos((double)ic[k][1] * lon_s);
            for (size_t k = 0; k < nsn; k++)
                h.data[nc + k] = p[is[k][0] * (n + 1) + is[k][1]] * sin((double)is[k][1] * lon_s);
            if (cp_mat_transpose(&ht, &h) || cp_mat_mul(&hh, &h, &ht) || cp_mat_add(&ata, &ata, &hh) ||
                cp_mat_scale(&hh, &h, y) || cp_mat_add(&atb, &atb, &hh))
                goto done;
        }
    for (size_t k = 0; k < nx; k++) CP_AT(&ata, k, k) += 1e-3;
    int r = cp_mat_try_inverse(&inv, &ata);
    if (r == GC_OK) {
        if (cp_mat_mul(&x, &inv, &atb)) goto done;
    } else if (r == GC_NONE) {
        if (cp_mat_zeros(&x, nx, 1)) goto done;
    } else {
        goto done;
    }
    out->layers = calloc(1, sizeof *out->layers);
    if (!out->layers) goto done;
    out->n_layers = 1;
    gc_vtec_layer *L = &out->layers[0];
    L->height_km = GE_H_IONO_KM;
    L->degree = degree;
    L->order = degree;
    L->cos = calloc(n + 1, sizeof *L->cos);
    L->sin = calloc(n + 1, sizeof *L->sin);
    if (!L->cos || !L->sin) goto done;
    L->n_cos = L->n_sin = n + 1;
    for (size_t i = 0; i <= n; i++) {
        L->cos[i].v = calloc(n + 1, sizeof(double));
        L->sin[i].v = calloc(n + 1, sizeof(double));
        if (!L->cos[i].v || !L->sin[i].v) goto done;
        L->cos[i].n = L->sin[i].n = n + 1;
    }
    for (size_t k = 0; k < nc; k++) L->cos[ic[k][0]].v[ic[k][1]] = x.data[k];
    for (size_t k = 0; k < nsn; k++) L->sin[is[k][0]].v[is[k][1]] = x.data[nc + k];
    out->quality_tecu = gc_clamp(ge_regional_sigma_at(m, m->lat0 + ge_rad(half), m->lon0), 0.05, 25.0);
    rc = GC_OK;
done:
    free(ic);
    free(is);
    free(p);
    cp_mat_free(&ata);
    cp_mat_free(&atb);
    cp_mat_free(&h);
    cp_mat_free(&ht);
    cp_mat_free(&hh);
    cp_mat_free(&inv);
    cp_mat_free(&x);
    if (rc != GC_OK) ge_vtec_free(out);
    return rc;
}

int ge_atmo_to_message(const ge_regional_model *m, const ge_combine_config *cfg, uint8_t iod_ssr, gc_ssr_message *out)
{
    if (!m || !cfg || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    ge_combine_header(GC_SSR_VTEC, GC_CONST_NONE, m->t, cfg, iod_ssr, &out->header);
    out->body.kind = GC_SSR_VTEC;
    return ge_atmo_to_vtec(m, 2, 4.0, &out->body.vtec);
}

static int ssr_vtec_stec(const void *ctx, gc_sat sat, double lat_pp, double lon_pp, double mf, ge_epoch t,
                         double *stec, double *sigma)
{
    (void)sat;
    const ge_ssr_vtec *v = ctx;
    if (!v->store || !v->store->has_vtec) return GC_NONE;
    if (fabs(ge_epoch_diff(t, v->store->vtec_stamp.epoch)) > v->max_age_s) return GC_NONE;
    double tow;
    ge_epoch_to_gps(t, nullptr, &tow);
    double sod = ge_rem_euclid_f(tow, 86400.0), vt;
    int rc = ge_vtec_eval(&v->store->vtec, lat_pp, lon_pp, sod, &vt);
    if (rc) return rc;
    *stec = vt * mf;
    *sigma = fmax(v->store->vtec.quality_tecu, 0.05) * mf;
    return GC_OK;
}

static const ge_iono_model_vt SSR_VTEC_VT = {ssr_vtec_stec, nullptr};

ge_iono_model ge_ssr_vtec_model(const ge_ssr_vtec *v) { return (ge_iono_model){&SSR_VTEC_VT, v}; }
