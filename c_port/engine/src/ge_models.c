/* Modèles physiques : port de crates/gnss-engine/src/models.rs. */
#include "gnss_engine/ge_models.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "ge_rsx.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_tides.h"

/* ---- Vecteurs ------------------------------------------------------------------------------ */
double ge_dot(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double ge_norm(const double a[3]) { return sqrt(ge_dot(a, a)); }
void ge_cross(const double a[3], const double b[3], double out[3])
{
    double r[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    memcpy(out, r, sizeof r);
}
void ge_sub(const double a[3], const double b[3], double out[3])
{
    double r[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    memcpy(out, r, sizeof r);
}
void ge_add(const double a[3], const double b[3], double out[3])
{
    double r[3] = {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
    memcpy(out, r, sizeof r);
}
void ge_scale(const double a[3], double k, double out[3])
{
    double r[3] = {a[0] * k, a[1] * k, a[2] * k};
    memcpy(out, r, sizeof r);
}
void ge_unit(const double a[3], double out[3])
{
    double n = ge_norm(a);
    if (n == 0.0) {
        out[0] = out[1] = out[2] = 0.0;
        return;
    }
    ge_scale(a, 1.0 / n, out);
}

/* ---- Géodésie ------------------------------------------------------------------------------- */
ge_geodetic ge_geodetic_from_ecef(const double p[3])
{
    gc_llh l = gc_ecef_to_llh((gc_ecef){p[0], p[1], p[2]});
    return (ge_geodetic){ge_rad(l.lat), ge_rad(l.lon), l.h};
}

void ge_geodetic_to_ecef(ge_geodetic g, double out[3])
{
    gc_ecef e = gc_llh_to_ecef((gc_llh){ge_deg(g.lat), ge_deg(g.lon), g.h});
    out[0] = e.x;
    out[1] = e.y;
    out[2] = e.z;
}

void ge_geodetic_enu_axes(const ge_geodetic *g, double e[3], double n[3], double u[3])
{
    double sl = sin(g->lat), cl = cos(g->lat), so = sin(g->lon), co = cos(g->lon);
    double E[3] = {-so, co, 0.0}, N[3] = {-sl * co, -sl * so, cl}, U[3] = {cl * co, cl * so, sl};
    if (e) memcpy(e, E, sizeof E);
    if (n) memcpy(n, N, sizeof N);
    if (u) memcpy(u, U, sizeof U);
}

void ge_geodetic_to_enu(const ge_geodetic *g, const double v[3], double out[3])
{
    double e[3], n[3], u[3];
    ge_geodetic_enu_axes(g, e, n, u);
    double r[3] = {ge_dot(e, v), ge_dot(n, v), ge_dot(u, v)};
    memcpy(out, r, sizeof r);
}

void ge_geodetic_from_enu(const ge_geodetic *g, const double d[3], double out[3])
{
    double e[3], n[3], u[3];
    ge_geodetic_enu_axes(g, e, n, u);
    double r[3] = {e[0] * d[0] + n[0] * d[1] + u[0] * d[2], e[1] * d[0] + n[1] * d[1] + u[1] * d[2],
                   e[2] * d[0] + n[2] * d[1] + u[2] * d[2]};
    memcpy(out, r, sizeof r);
}

void ge_azimuth_elevation(const ge_geodetic *rcv, const double rcv_ecef[3], const double sat[3], double *az,
                          double *el)
{
    double s[3], d[3];
    ge_sub(sat, rcv_ecef, s);
    ge_geodetic_to_enu(rcv, s, d);
    double horiz = sqrt(d[0] * d[0] + d[1] * d[1]);
    double a = ge_rem_euclid_f(atan2(d[0], d[1]), GE_TAU);
    double e = atan2(d[2], horiz);
    if (az) *az = a;
    if (el) *el = e;
}

void ge_sagnac_rotate(const double sat[3], double tau, double out[3])
{
    double s = sin(GE_OMEGA_E * tau), c = cos(GE_OMEGA_E * tau);
    double r[3] = {c * sat[0] + s * sat[1], -s * sat[0] + c * sat[1], sat[2]};
    memcpy(out, r, sizeof r);
}

double ge_geometric_range(const double rcv[3], const double sat_tx[3], double e[3], double sat[3])
{
    double d0[3];
    ge_sub(sat_tx, rcv, d0);
    double tau = ge_norm(d0) / GC_C;
    double s[3], d[3];
    ge_sagnac_rotate(sat_tx, tau, s);
    ge_sub(s, rcv, d);
    double r = ge_norm(d);
    if (e) ge_scale(d, 1.0 / r, e);
    if (sat) memcpy(sat, s, sizeof s);
    return r;
}

/* ---- Troposphère ---------------------------------------------------------------------------- */
void ge_saastamoinen_zenith(const ge_geodetic *g, double rh, double *zhd, double *zwd)
{
    double h = ge_clampf(g->h, -500.0, 10000.0);
    double p = 1013.25 * pow(1.0 - 2.2557e-5 * h, 5.2568);
    double t = 15.0 - 6.5e-3 * h + 273.16;
    double e = 6.108 * rh * exp((17.15 * t - 4684.0) / (t - 38.45));
    double denom = 1.0 - 0.00266 * cos(2.0 * g->lat) - 0.00028 * h / 1e3;
    if (zhd) *zhd = 0.0022768 * p / denom;
    if (zwd) *zwd = 0.002277 * (1255.0 / t + 0.05) * e;
}

static double nmf_interp(const double coef[5], double lat_deg)
{
    static const double LATS[5] = {15.0, 30.0, 45.0, 60.0, 75.0};
    double l = fabs(lat_deg);
    if (l <= LATS[0]) return coef[0];
    if (l >= LATS[4]) return coef[4];
    size_t i = (size_t)gc_f64_as_u64(floor((l - 15.0) / 15.0));
    double f = (l - LATS[i]) / 15.0;
    return coef[i] + (coef[i + 1] - coef[i]) * f;
}

static double marini(double el, double a, double b, double c)
{
    double s = sin(el);
    return (1.0 + a / (1.0 + b / (1.0 + c))) / (s + a / (s + b / (s + c)));
}

void ge_niell_mapping(const ge_geodetic *g, double el, double doy, double *mh, double *mw)
{
    static const double ABC_AVG[3][5] = {
        {1.2769934e-3, 1.2683230e-3, 1.2465397e-3, 1.2196049e-3, 1.2045996e-3},
        {2.9153695e-3, 2.9152299e-3, 2.9288445e-3, 2.9022565e-3, 2.9024912e-3},
        {62.610505e-3, 62.837393e-3, 63.721774e-3, 63.824265e-3, 64.258455e-3}};
    static const double ABC_AMP[3][5] = {{0.0, 1.2709626e-5, 2.6523662e-5, 3.4000452e-5, 4.1202191e-5},
                                         {0.0, 2.1414979e-5, 3.0160779e-5, 7.2562722e-5, 11.723375e-5},
                                         {0.0, 9.0128400e-5, 4.3497037e-5, 84.795348e-5, 170.37206e-5}};
    static const double ABC_W[3][5] = {{5.8021897e-4, 5.6794847e-4, 5.8118019e-4, 5.9727542e-4, 6.1641693e-4},
                                       {1.4275268e-3, 1.5138625e-3, 1.4572752e-3, 1.5007428e-3, 1.7599082e-3},
                                       {4.3472961e-2, 4.6729510e-2, 4.3908931e-2, 4.4626982e-2, 5.4736038e-2}};
    const double A_HT = 2.53e-5, B_HT = 5.49e-3, C_HT = 1.14e-3;
    double lat_deg = ge_deg(g->lat);
    double y = (doy - 28.0) / 365.25;
    if (lat_deg < 0.0) y += 0.5;
    double cosy = cos(GE_TAU * y);
    double abc[3];
    for (int k = 0; k < 3; k++) abc[k] = nmf_interp(ABC_AVG[k], lat_deg) - nmf_interp(ABC_AMP[k], lat_deg) * cosy;
    double h = marini(el, abc[0], abc[1], abc[2]);
    double dm = (1.0 / sin(el) - marini(el, A_HT, B_HT, C_HT)) * fmax(g->h, 0.0) / 1e3;
    double w = marini(el, nmf_interp(ABC_W[0], lat_deg), nmf_interp(ABC_W[1], lat_deg), nmf_interp(ABC_W[2], lat_deg));
    if (mh) *mh = h + dm;
    if (mw) *mw = w;
}

double ge_gradient_mapping(double el) { return 1.0 / (sin(el) * tan(el) + 0.0032); }

double ge_day_of_year(ge_epoch t)
{
    ge_civil c = ge_epoch_to_utc(t, nullptr);
    int64_t d0 = ge_days_from_civil(c.y, 1, 1);
    int64_t dn = ge_days_from_civil(c.y, c.m, c.d);
    return (double)gc_wrap_sub(dn, d0) + 1.0 + ((double)c.h * 3600.0 + (double)c.min * 60.0 + c.s) / 86400.0;
}

/* ---- Ionosphère ----------------------------------------------------------------------------- */
void ge_pierce_point(const ge_geodetic *g, double az, double el, double h_km, double *lat_pp, double *lon_pp,
                     double *mf)
{
    double re = GE_RE_IONO, h = h_km * 1e3;
    double psi = GE_PI / 2.0 - el - asin((re / (re + h)) * cos(el));
    double lat_r = g->lat;
    double la = asin(sin(lat_r) * cos(psi) + cos(lat_r) * sin(psi) * cos(az));
    double lo = g->lon + atan2(sin(psi) * sin(az), cos(lat_r) * cos(psi) - sin(lat_r) * sin(psi) * cos(az));
    double m = 1.0 / sqrt(1.0 - cp_powi((re / (re + h)) * cos(el), 2));
    if (lat_pp) *lat_pp = la;
    if (lon_pp) *lon_pp = lo;
    if (mf) *mf = m;
}

int ge_legendre_normalized(size_t nmax, double x, double **out)
{
    if (!out) return GC_ERR_NULL;
    size_t w, cells, bytes;
    if (ckd_add(&w, nmax, (size_t)1) || ckd_mul(&cells, w, w) || ckd_mul(&bytes, cells, sizeof(double)))
        return GC_ERR_NOMEM;
    double *p = calloc(cells, sizeof *p);
    if (!p) return GC_ERR_NOMEM;
#define P(n, m) p[(n) * w + (m)]
    double u = sqrt(fmax(1.0 - x * x, 0.0));
    P(0, 0) = 1.0;
    for (size_t m = 1; m <= nmax; m++) P(m, m) = (double)(2 * m - 1) * u * P(m - 1, m - 1);
    for (size_t m = 0; m < nmax; m++) P(m + 1, m) = (double)(2 * m + 1) * x * P(m, m);
    for (size_t m = 0; m <= nmax; m++)
        for (size_t n = m + 2; n <= nmax; n++)
            P(n, m) = ((double)(2 * n - 1) * x * P(n - 1, m) - (double)(n + m - 1) * P(n - 2, m)) / (double)(n - m);
    for (size_t n = 0; n <= nmax; n++)
        for (size_t m = 0; m <= n; m++) {
            double f = (double)(2 * n + 1) * (m == 0 ? 1.0 : 2.0);
            for (size_t k = n - m + 1; k <= n + m; k++) f /= (double)k;
            P(n, m) *= sqrt(f);
        }
#undef P
    *out = p;
    return GC_OK;
}

int ge_vtec_eval(const gc_vtec *v, double lat_pp, double lon_pp, double sod, double *out)
{
    if (!v || !out) return GC_ERR_NULL;
    if (v->n_layers == 0 || !v->layers) return GC_NONE;
    const gc_vtec_layer *layer = &v->layers[0];
    double lon_s = lon_pp + (sod - 50400.0) * GE_PI / 43200.0;
    size_t deg = layer->degree, w = deg + 1;
    double *p;
    int rc = ge_legendre_normalized(deg, sin(lat_pp), &p);
    if (rc) return rc;
    double vtec = 0.0;
    for (size_t n = 0; n <= deg; n++) {
        size_t mmax = n < layer->order ? n : layer->order;
        for (size_t m = 0; m <= mmax; m++) {
            double c = (n < layer->n_cos && m < layer->cos[n].n) ? layer->cos[n].v[m] : 0.0;
            double s = (n < layer->n_sin && m < layer->sin[n].n) ? layer->sin[n].v[m] : 0.0;
            double ml = (double)m * lon_s;
            vtec += (c * cos(ml) + s * sin(ml)) * p[n * w + m];
        }
    }
    free(p);
    *out = vtec;
    return GC_OK;
}

double ge_iono_delay_m(double stec_tecu, double f_hz) { return 40.3e16 * stec_tecu / (f_hz * f_hz); }

/* ---- Soleil et Lune -------------------------------------------------------------------------- */
void ge_rotz(const double v[3], double theta, double out[3])
{
    double s = sin(theta), c = cos(theta);
    double r[3] = {c * v[0] + s * v[1], -s * v[0] + c * v[1], v[2]};
    memcpy(out, r, sizeof r);
}

void ge_sun_moon_ecef(ge_epoch t, double sun[3], double moon[3])
{
    double tt = ge_epoch_julian_centuries_tt(t);
    double d2r = GE_PI / 180.0;
    double f[5] = {134.96340251 + 1717915923.2178 / 3600.0 * tt, 357.52910918 + 129596581.0481 / 3600.0 * tt,
                   93.27209062 + 1739527262.8478 / 3600.0 * tt, 297.85019547 + 1602961601.2090 / 3600.0 * tt,
                   125.04455501 - 6962890.2665 / 3600.0 * tt};
    for (int k = 0; k < 5; k++) f[k] = f[k] * d2r;
    double eps = (23.439291 - 0.0130042 * tt) * d2r;
    double sin_eps = sin(eps), cos_eps = cos(eps);

    double ms = (357.5277233 + 35999.05034 * tt) * d2r;
    double ls = (280.460 + 36000.770 * tt) * d2r + 1.914666471 * d2r * sin(ms) + 0.019994643 * d2r * sin(2.0 * ms);
    double rs = GE_AU * (1.000140612 - 0.016708617 * cos(ms) - 0.000139589 * cos(2.0 * ms));
    double sin_ls = sin(ls), cos_ls = cos(ls);
    double sun_eci[3] = {rs * cos_ls, rs * cos_eps * sin_ls, rs * sin_eps * sin_ls};

    double lm = (218.32 + 481267.883 * tt) * d2r +
                (6.29 * sin(f[0]) - 1.27 * sin(f[0] - 2.0 * f[3]) + 0.66 * sin(2.0 * f[3]) + 0.21 * sin(2.0 * f[0]) -
                 0.19 * sin(f[1]) - 0.11 * sin(2.0 * f[2])) *
                    d2r;
    double pm = (5.13 * sin(f[2]) + 0.28 * sin(f[0] + f[2]) - 0.28 * sin(f[2] - f[0]) - 0.17 * sin(f[2] - 2.0 * f[3])) *
                d2r;
    double rm = GE_RE_WGS84 / sin((0.9508 + 0.0518 * cos(f[0]) + 0.0095 * cos(f[0] - 2.0 * f[3]) +
                                   0.0078 * cos(2.0 * f[3]) + 0.0028 * cos(2.0 * f[0])) *
                                  d2r);
    double sin_lm = sin(lm), cos_lm = cos(lm), sin_pm = sin(pm), cos_pm = cos(pm);
    double moon_eci[3] = {rm * cos_pm * cos_lm, rm * (cos_eps * cos_pm * sin_lm - sin_eps * sin_pm),
                          rm * (sin_eps * cos_pm * sin_lm + cos_eps * sin_pm)};
    double gmst = ge_epoch_gmst(t);
    double s[3], m[3];
    ge_rotz(sun_eci, gmst, s);
    ge_rotz(moon_eci, gmst, m);
    if (sun) memcpy(sun, s, sizeof s);
    if (moon) memcpy(moon, m, sizeof m);
}

/* ---- Marées ------------------------------------------------------------------------------------- */
void ge_solid_tide_body(const double station[3], const double body[3], double gm_body, double out[3])
{
    double r = ge_norm(station), rb = ge_norm(body);
    double er[3], eb[3];
    ge_unit(station, er);
    ge_unit(body, eb);
    double dp = ge_dot(er, eb);
    double lat = asin(er[2]);
    double s2 = cp_powi(sin(lat), 2);
    double h2 = 0.6078 - 0.0006 * (3.0 * s2 - 1.0) / 2.0;
    double l2 = 0.0847 + 0.0002 * (3.0 * s2 - 1.0) / 2.0;
    double h3 = 0.292, l3 = 0.015;
    double k2 = gm_body / GE_GM_EARTH * cp_powi(r, 4) / cp_powi(rb, 3);
    double k3 = k2 * r / rb;
    double tang[3], t[3], d[3];
    ge_scale(er, dp, t);
    ge_sub(eb, t, tang);
    ge_scale(er, k2 * h2 * (3.0 * dp * dp - 1.0) / 2.0, d);
    ge_scale(tang, k2 * 3.0 * l2 * dp, t);
    ge_add(d, t, d);
    ge_scale(er, k3 * h3 * (5.0 * cp_powi(dp, 3) - 3.0 * dp) / 2.0, t);
    ge_add(d, t, d);
    ge_scale(tang, k3 * l3 * (7.5 * dp * dp - 1.5), t);
    ge_add(d, t, d);
    memcpy(out, d, sizeof d);
}

void ge_solid_tide(const double station[3], ge_epoch t, double out[3]) { ge_tides_solid_tide(station, t, out); }

/* ---- Enroulement de phase ------------------------------------------------------------------- */
void ge_satellite_axes(const double sat[3], const double sun[3], double ex[3], double ey[3], double ez[3])
{
    double a[3], z[3], s[3], es[3], y[3], c[3], x[3];
    ge_scale(sat, -1.0, a);
    ge_unit(a, z);
    ge_sub(sun, sat, s);
    ge_unit(s, es);
    ge_cross(z, es, c);
    ge_unit(c, y);
    ge_cross(y, z, x);
    if (ex) memcpy(ex, x, sizeof x);
    if (ey) memcpy(ey, y, sizeof y);
    if (ez) memcpy(ez, z, sizeof z);
}

double ge_phase_windup(const double rcv[3], const ge_geodetic *rcv_geo, const double sat[3], const double sun[3],
                       bool has_prev, double prev)
{
    double exs[3], eys[3], east[3], north[3];
    ge_satellite_axes(sat, sun, exs, eys, nullptr);
    ge_geodetic_enu_axes(rcv_geo, east, north, nullptr);
    double exr[3], eyr[3], d[3], ek[3], eks[3], ekr[3], t[3], ds[3], dr[3];
    memcpy(exr, north, sizeof exr);
    ge_scale(east, -1.0, eyr);
    ge_sub(rcv, sat, d);
    ge_unit(d, ek);
    ge_cross(ek, eys, eks);
    ge_cross(ek, eyr, ekr);
    ge_scale(ek, ge_dot(ek, exs), t);
    ge_sub(exs, t, ds);
    ge_sub(ds, eks, ds);
    ge_scale(ek, ge_dot(ek, exr), t);
    ge_sub(exr, t, dr);
    ge_add(dr, ekr, dr);
    double cosp = gc_clamp(ge_dot(ds, dr) / (ge_norm(ds) * ge_norm(dr)), -1.0, 1.0);
    double ph = acos(cosp) / GE_TAU;
    double c[3];
    ge_cross(ds, dr, c);
    if (ge_dot(ek, c) < 0.0) ph = -ph;
    if (has_prev) return ph + floor(prev - ph + 0.5);
    return ph;
}

/* ---- Antennes -------------------------------------------------------------------------------- */
static const uint32_t FALLBACK_SYS[7] = {'G', 'R', 'E', 'C', 'J', 'S', 'I'};

static bool grow(void **p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return true;
    size_t nc = *cap ? *cap : 4, bytes;
    while (nc < need)
        if (ckd_mul(&nc, nc, (size_t)2)) return false;
    if (ckd_mul(&bytes, nc, elem)) return false;
    void *q = realloc(*p, bytes);
    if (!q) return false;
    *p = q;
    *cap = nc;
    return true;
}

static bool key_eq(ge_ant_key a, ge_ant_key b) { return a.sys == b.sys && a.band == b.band; }

int ge_antenna_model_init(ge_antenna_model *a)
{
    if (!a) return GC_ERR_NULL;
    memset(a, 0, sizeof *a);
    a->log = calloc(1, sizeof *a->log);
    if (!a->log) return GC_ERR_NOMEM;
    a->log->refs = 1;
    return GC_OK;
}

static void vec_free(ge_f64_vec *v)
{
    free(v->v);
    v->v = nullptr;
    v->n = 0;
}

static void pcv_free(ge_ant_pcv *p)
{
    vec_free(&p->noazi);
    for (size_t i = 0; i < p->n_azi; i++) vec_free(&p->azi[i]);
    free(p->azi);
    p->azi = nullptr;
    p->n_azi = p->cap_azi = 0;
}

void ge_antenna_model_free(ge_antenna_model *a)
{
    if (!a) return;
    free(a->name.s);
    free(a->pco);
    for (size_t i = 0; i < a->n_pcv; i++) pcv_free(&a->pcv[i]);
    free(a->pcv);
    if (a->log && --a->log->refs == 0) free(a->log);
    memset(a, 0, sizeof *a);
}

static bool vec_copy(ge_f64_vec *d, const double *v, size_t n)
{
    d->v = nullptr;
    d->n = 0;
    if (n == 0) return true;
    d->v = malloc(n * sizeof *v);
    if (!d->v) return false;
    memcpy(d->v, v, n * sizeof *v);
    d->n = n;
    return true;
}

int ge_antenna_model_clone(ge_antenna_model *dst, const ge_antenna_model *src)
{
    if (!dst || !src) return GC_ERR_NULL;
    ge_antenna_model a;
    memset(&a, 0, sizeof a);
    a.zen[0] = src->zen[0];
    a.zen[1] = src->zen[1];
    a.zen[2] = src->zen[2];
    a.dazi = src->dazi;
    a.log = src->log;
    if (a.log) a.log->refs++;
    bool ok = true;
    if (src->name.len) {
        a.name.s = malloc(src->name.len + 1);
        if (a.name.s) {
            memcpy(a.name.s, src->name.s, src->name.len);
            a.name.s[src->name.len] = 0;
            a.name.len = src->name.len;
        } else {
            ok = false;
        }
    }
    if (ok && src->n_pco) {
        a.pco = malloc(src->n_pco * sizeof *a.pco);
        if (a.pco) {
            memcpy(a.pco, src->pco, src->n_pco * sizeof *a.pco);
            a.n_pco = a.cap_pco = src->n_pco;
        } else {
            ok = false;
        }
    }
    if (ok && src->n_pcv) {
        a.pcv = calloc(src->n_pcv, sizeof *a.pcv);
        if (a.pcv) {
            a.cap_pcv = src->n_pcv;
            for (size_t i = 0; ok && i < src->n_pcv; i++) {
                const ge_ant_pcv *s = &src->pcv[i];
                ge_ant_pcv *d = &a.pcv[i];
                a.n_pcv = i + 1;
                d->key = s->key;
                ok = vec_copy(&d->noazi, s->noazi.v, s->noazi.n);
                if (ok && s->n_azi) {
                    d->azi = calloc(s->n_azi, sizeof *d->azi);
                    if (!d->azi) {
                        ok = false;
                        break;
                    }
                    d->cap_azi = s->n_azi;
                    for (size_t k = 0; ok && k < s->n_azi; k++) {
                        ok = vec_copy(&d->azi[k], s->azi[k].v, s->azi[k].n);
                        d->n_azi = k + 1;
                    }
                }
            }
        } else {
            ok = false;
        }
    }
    if (!ok) {
        ge_antenna_model_free(&a);
        return GC_ERR_NOMEM;
    }
    *dst = a;
    return GC_OK;
}

int ge_antenna_set_pco(ge_antenna_model *a, ge_ant_key key, const double v[3])
{
    if (!a || !v) return GC_ERR_NULL;
    for (size_t i = 0; i < a->n_pco; i++)
        if (key_eq(a->pco[i].key, key)) {
            memcpy(a->pco[i].v, v, 3 * sizeof *v);
            return GC_OK;
        }
    if (!grow((void **)&a->pco, &a->cap_pco, a->n_pco + 1, sizeof *a->pco)) return GC_ERR_NOMEM;
    a->pco[a->n_pco].key = key;
    memcpy(a->pco[a->n_pco].v, v, 3 * sizeof *v);
    a->n_pco++;
    return GC_OK;
}

ge_ant_pcv *ge_antenna_pcv_entry(ge_antenna_model *a, ge_ant_key key)
{
    if (!a) return nullptr;
    for (size_t i = 0; i < a->n_pcv; i++)
        if (key_eq(a->pcv[i].key, key)) return &a->pcv[i];
    if (!grow((void **)&a->pcv, &a->cap_pcv, a->n_pcv + 1, sizeof *a->pcv)) return nullptr;
    ge_ant_pcv *p = &a->pcv[a->n_pcv++];
    memset(p, 0, sizeof *p);
    p->key = key;
    return p;
}

int ge_ant_pcv_set_noazi(ge_ant_pcv *p, const double *v, size_t n)
{
    if (!p || (n && !v)) return GC_ERR_NULL;
    ge_f64_vec nv;
    if (!vec_copy(&nv, v, n)) return GC_ERR_NOMEM;
    vec_free(&p->noazi);
    p->noazi = nv;
    return GC_OK;
}

int ge_ant_pcv_push_azi(ge_ant_pcv *p, const double *v, size_t n)
{
    if (!p || (n && !v)) return GC_ERR_NULL;
    if (!grow((void **)&p->azi, &p->cap_azi, p->n_azi + 1, sizeof *p->azi)) return GC_ERR_NOMEM;
    if (!vec_copy(&p->azi[p->n_azi], v, n)) return GC_ERR_NOMEM;
    p->n_azi++;
    return GC_OK;
}

const ge_ant_pco *ge_antenna_pco(const ge_antenna_model *a, ge_ant_key key)
{
    if (!a) return nullptr;
    for (size_t i = 0; i < a->n_pco; i++)
        if (key_eq(a->pco[i].key, key)) return &a->pco[i];
    return nullptr;
}

const ge_ant_pcv *ge_antenna_pcv(const ge_antenna_model *a, ge_ant_key key)
{
    if (!a) return nullptr;
    for (size_t i = 0; i < a->n_pcv; i++)
        if (key_eq(a->pcv[i].key, key)) return &a->pcv[i];
    return nullptr;
}

static bool vec_eq(const ge_f64_vec *a, const ge_f64_vec *b)
{
    if (a->n != b->n) return false;
    for (size_t i = 0; i < a->n; i++)
        if (!(a->v[i] == b->v[i])) return false;
    return true;
}

bool ge_antenna_model_eq(const ge_antenna_model *a, const ge_antenna_model *b)
{
    if (!a || !b) return false;
    if (a->name.len != b->name.len || (a->name.len && memcmp(a->name.s, b->name.s, a->name.len))) return false;
    if (a->n_pco != b->n_pco || a->n_pcv != b->n_pcv) return false;
    for (int k = 0; k < 3; k++)
        if (!(a->zen[k] == b->zen[k])) return false;
    if (!(a->dazi == b->dazi)) return false;
    for (size_t i = 0; i < a->n_pco; i++) {
        const ge_ant_pco *o = ge_antenna_pco(b, a->pco[i].key);
        if (!o) return false;
        for (int k = 0; k < 3; k++)
            if (!(o->v[k] == a->pco[i].v[k])) return false;
    }
    for (size_t i = 0; i < a->n_pcv; i++) {
        const ge_ant_pcv *o = ge_antenna_pcv(b, a->pcv[i].key);
        if (!o || !vec_eq(&o->noazi, &a->pcv[i].noazi) || o->n_azi != a->pcv[i].n_azi) return false;
        for (size_t k = 0; k < o->n_azi; k++)
            if (!vec_eq(&o->azi[k], &a->pcv[i].azi[k])) return false;
    }
    return true;
}

static bool has_key(const ge_antenna_model *a, ge_ant_key k)
{
    return ge_antenna_pco(a, k) || ge_antenna_pcv(a, k);
}

static int lookup_key(const ge_antenna_model *a, gc_constellation sys, uint8_t band, ge_ant_key *out)
{
    uint32_t s = (uint32_t)(unsigned char)gc_sys_letter(sys);
    ge_ant_key own = {s, band};
    if (has_key(a, own)) {
        *out = own;
        return GC_OK;
    }
    double f;
    bool has_f = gc_frequency(sys, band, true, 0, &f) == GC_OK;
    if (!has_f) has_f = gc_frequency(GC_GPS, band <= 1 ? 1 : 2, false, 0, &f) == GC_OK;
    static const uint8_t GB[3] = {1, 2, 5};
    bool found = false;
    uint8_t best_b = 0;
    double best_d = 0.0;
    for (int i = 0; i < 3; i++) {
        ge_ant_key k = {'G', GB[i]};
        if (!has_key(a, k)) continue;
        double fg;
        if (gc_frequency(GC_GPS, GB[i], false, 0, &fg) != GC_OK) continue;
        double d = has_f ? fabs(f - fg) : 0.0;
        /* Tri stable par total_cmp puis premier : le plus petit, le premier à égalité. */
        if (!found || gc_total_cmp(d, best_d) < 0) {
            found = true;
            best_b = GB[i];
            best_d = d;
        }
    }
    if (!found) return GC_NONE;
    *out = (ge_ant_key){'G', best_b};
    return GC_OK;
}

int ge_antenna_lookup(const ge_antenna_model *a, gc_constellation sys, uint8_t band, ge_ant_key *key, bool *fallback)
{
    if (!a || !key || !fallback) return GC_ERR_NULL;
    ge_ant_key k;
    int rc = lookup_key(a, sys, band, &k);
    if (rc) return rc;
    uint32_t s = (uint32_t)(unsigned char)gc_sys_letter(sys);
    *key = k;
    *fallback = !(k.sys == s && k.band == band);
    return GC_OK;
}

int ge_antenna_fallback_for(const ge_antenna_model *a, gc_constellation sys, uint8_t band, ge_antenna_fallback *out)
{
    if (!a || !out) return GC_ERR_NULL;
    ge_ant_key k;
    bool fb;
    int rc = ge_antenna_lookup(a, sys, band, &k, &fb);
    if (rc) return rc;
    if (!fb) return GC_NONE;
    *out = (ge_antenna_fallback){(uint32_t)(unsigned char)gc_sys_letter(sys), band, k.sys, k.band};
    return GC_OK;
}

static void log_record(const ge_antenna_model *a, uint32_t sys, uint8_t band)
{
    if (!a->log) return;
    for (size_t i = 0; i < 7; i++)
        if (FALLBACK_SYS[i] == sys) {
            if (band > 9) return;
            size_t b = i * 10 + band;
            a->log->words[b / 64] |= (uint64_t)1 << (b % 64);
            return;
        }
}

size_t ge_fallback_log_entries(const ge_antenna_model *a, ge_ant_key out[70])
{
    if (!a || !a->log || !out) return 0;
    size_t n = 0;
    for (size_t b = 0; b < 70; b++)
        if ((a->log->words[b / 64] >> (b % 64)) & 1) out[n++] = (ge_ant_key){FALLBACK_SYS[b / 10], (uint8_t)(b % 10)};
    return n;
}

void ge_fallback_log_clear(const ge_antenna_model *a)
{
    if (a && a->log) a->log->words[0] = a->log->words[1] = 0;
}

size_t ge_antenna_fallbacks_used(const ge_antenna_model *a, ge_antenna_fallback out[70])
{
    if (!a || !out) return 0;
    ge_ant_key e[70];
    size_t ne = ge_fallback_log_entries(a, e), n = 0;
    for (size_t i = 0; i < ne; i++) {
        gc_constellation sys;
        if (gc_sys_from_letter(e[i].sys, &sys) != GC_OK) continue;
        if (ge_antenna_fallback_for(a, sys, e[i].band, &out[n]) == GC_OK) n++;
    }
    return n;
}

/* `key()` : clé servie, avec journalisation du repli. */
static bool served_key(const ge_antenna_model *a, gc_constellation sys, uint8_t band, ge_ant_key *k)
{
    bool fb;
    if (ge_antenna_lookup(a, sys, band, k, &fb) != GC_OK) return false;
    if (fb) log_record(a, (uint32_t)(unsigned char)gc_sys_letter(sys), band);
    return true;
}

static double interp_row(const ge_f64_vec *row, size_t i, double f)
{
    if (row->n < 2) return row->n ? row->v[0] : 0.0;
    if (i > row->n - 2) i = row->n - 2;
    return row->v[i] + (row->v[i + 1] - row->v[i]) * f;
}

static double pcv_at(const ge_antenna_model *a, ge_ant_key key, double zen_deg, double azi_deg)
{
    const ge_ant_pcv *p = ge_antenna_pcv(a, key);
    if (!p) return 0.0;
    double z0 = a->zen[0], z1 = a->zen[1], dz = a->zen[2];
    bool grid_ok = dz > 0.0 && z0 <= z1;
    if (p->noazi.n == 0 || !grid_ok) return 0.0;
    double z = ge_clampf(zen_deg, z0, z1);
    double fi = (z - z0) / dz;
    uint64_t i = gc_f64_as_u64(floor(fi));
    uint64_t lim = p->noazi.n >= 2 ? p->noazi.n - 2 : 0;
    if (i > lim) i = lim;
    double f = ge_clampf(fi - (double)i, 0.0, 1.0);
    if (a->dazi > 0.0 && p->n_azi > 0) {
        double fa = ge_rem_euclid_f(azi_deg, 360.0) / a->dazi;
        uint64_t ai = gc_f64_as_u64(floor(fa));
        double g = fa - (double)ai;
        size_t a0 = (size_t)(ai % p->n_azi), a1 = (size_t)((ai + 1) % p->n_azi);
        return interp_row(&p->azi[a0], (size_t)i, f) * (1.0 - g) + interp_row(&p->azi[a1], (size_t)i, f) * g;
    }
    return interp_row(&p->noazi, (size_t)i, f);
}

double ge_antenna_receiver_correction(const ge_antenna_model *a, gc_constellation sys, uint8_t band, double az,
                                      double el)
{
    if (!a) return 0.0;
    ge_ant_key key;
    if (!served_key(a, sys, band, &key)) return 0.0;
    double e[3] = {sin(az) * cos(el), cos(az) * cos(el), sin(el)};
    const ge_ant_pco *pc = ge_antenna_pco(a, key);
    double pco[3] = {0.0, 0.0, 0.0};
    if (pc) memcpy(pco, pc->v, sizeof pco);
    double pco_dot = pco[0] * e[1] + pco[1] * e[0] + pco[2] * e[2];
    double zen = ge_deg(GE_PI / 2.0 - el);
    return -pco_dot + pcv_at(a, key, zen, ge_deg(az));
}

double ge_antenna_satellite_correction(const ge_antenna_model *a, gc_constellation sys, uint8_t band,
                                       const double sat[3], const double rcv[3], const double sun[3])
{
    if (!a) return 0.0;
    ge_ant_key key;
    if (!served_key(a, sys, band, &key)) return 0.0;
    double ex[3], ey[3], ez[3], d[3], los[3];
    ge_satellite_axes(sat, sun, ex, ey, ez);
    ge_sub(rcv, sat, d);
    ge_unit(d, los);
    double e[3] = {ge_dot(ex, los), ge_dot(ey, los), ge_dot(ez, los)};
    const ge_ant_pco *pc = ge_antenna_pco(a, key);
    double pco[3] = {0.0, 0.0, 0.0};
    if (pc) memcpy(pco, pc->v, sizeof pco);
    double nadir = ge_deg(acos(gc_clamp(e[2], -1.0, 1.0)));
    return -ge_dot(pco, e) + pcv_at(a, key, nadir, 0.0);
}

bool ge_antenna_satellite_variation_complete(const ge_antenna_model *a)
{
    if (!a || !a->n_pco || !(a->zen[2] > 0.0 && a->zen[0] <= a->zen[1])) return false;
    for (size_t i = 0; i < a->n_pco; i++) {
        const ge_ant_pcv *p = ge_antenna_pcv(a, a->pco[i].key);
        if (!p || !p->noazi.n) return false;
    }
    return true;
}

double ge_antenna_satellite_variation(const ge_antenna_model *a, ge_ant_key key, const double sat[3],
                                      const double rcv[3], const double sun[3])
{
    const ge_ant_pcv *p = ge_antenna_pcv(a, key);
    if (!p) return 0.0;
    double d[3], los[3], z[3], down[3];
    ge_sub(rcv, sat, d);
    ge_unit(d, los);
    ge_scale(sat, -1.0, z);
    ge_unit(z, down);
    double nadir = ge_deg(acos(gc_clamp(ge_dot(down, los), -1.0, 1.0))), azi = 0.0;
    if (a->dazi > 0.0 && p->n_azi > 0) {
        double ex[3], ey[3];
        ge_satellite_axes(sat, sun, ex, ey, nullptr);
        azi = ge_deg(atan2(ge_dot(ex, los), ge_dot(ey, los)));
    }
    return pcv_at(a, key, nadir, azi);
}
