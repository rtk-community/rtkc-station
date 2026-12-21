/* Marées de la station : port de crates/gnss-engine/src/tides.rs. */
#include "gnss_engine/ge_tides.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "ge_rsx.h"
#include "ge_text.h"

#define RAPPORT_SOLEIL 332946.0482
#define RAPPORT_LUNE 0.0123000371
#define H2_0 0.6078
#define L2_0 0.0847
#define H3 0.292
#define L3 0.015

typedef struct {
    double sin_phi, cos_phi, sin_la, cos_la;
} local_t;

static bool local_new(const double st[3], local_t *loc, double *r_out)
{
    double r = ge_norm(st);
    if (!isfinite(r) || r < 1.0) return false;
    double rxy = hypot(st[0], st[1]);
    double sin_la, cos_la;
    if (rxy < 1e-6) {
        sin_la = 0.0;
        cos_la = 1.0;
    } else {
        sin_la = st[1] / rxy;
        cos_la = st[0] / rxy;
    }
    *loc = (local_t){st[2] / r, rxy / r, sin_la, cos_la};
    *r_out = r;
    return true;
}

static void local_ecef(const local_t *l, double dr, double de, double dn, double out[3])
{
    out[0] = dr * l->cos_la * l->cos_phi - de * l->sin_la - dn * l->sin_phi * l->cos_la;
    out[1] = dr * l->sin_la * l->cos_phi + de * l->cos_la - dn * l->sin_phi * l->sin_la;
    out[2] = dr * l->sin_phi + dn * l->cos_phi;
}

typedef struct {
    double x[3], r, fac2;
} astre_t;

static bool astre_new(const double x[3], double rapport, astre_t *a)
{
    double r = ge_norm(x);
    if (!isfinite(r) || r < GE_RE_IERS) return false;
    memcpy(a->x, x, 3 * sizeof *x);
    a->r = r;
    a->fac2 = rapport * GE_RE_IERS * cp_powi(GE_RE_IERS / r, 3);
    return true;
}

static void etape1_en_phase(const double st[3], double r_sta, const local_t *loc, const astre_t *a, double d[3])
{
    double p2 = (3.0 * loc->sin_phi * loc->sin_phi - 1.0) / 2.0;
    double h2 = H2_0 - 0.0006 * p2, l2 = L2_0 + 0.0002 * p2;
    double c = (st[0] * a->x[0] + st[1] * a->x[1] + st[2] * a->x[2]) / (r_sta * a->r);
    double fac3 = a->fac2 * (GE_RE_IERS / a->r);
    double p2c = 3.0 * (h2 / 2.0 - l2) * c * c - h2 / 2.0;
    double x2c = 3.0 * l2 * c;
    double p3c = 2.5 * (H3 - 3.0 * L3) * cp_powi(c, 3) + 1.5 * (L3 - H3) * c;
    double x3c = 1.5 * L3 * (5.0 * c * c - 1.0);
    for (int i = 0; i < 3; i++)
        d[i] = a->fac2 * (x2c * a->x[i] / a->r + p2c * st[i] / r_sta) +
               fac3 * (x3c * a->x[i] / a->r + p3c * st[i] / r_sta);
}

static void etape1_hors_phase(const local_t *loc, const astre_t *a, double *odr, double *ode, double *odn)
{
    double x = a->x[0], y = a->x[1], z = a->x[2];
    double k = a->fac2 / (a->r * a->r);
    double cos2phi = loc->cos_phi * loc->cos_phi - loc->sin_phi * loc->sin_phi;
    double dhi = -0.0025, dli = -0.0007;
    double a_sin = x * loc->sin_la - y * loc->cos_la;
    double a_cos = x * loc->cos_la + y * loc->sin_la;
    double dr = -3.0 * dhi * loc->sin_phi * loc->cos_phi * k * z * a_sin;
    double dn = -3.0 * dli * cos2phi * k * z * a_sin;
    double de = -3.0 * dli * loc->sin_phi * k * z * a_cos;
    dhi = -0.0022;
    dli = -0.0007;
    double cos2la = loc->cos_la * loc->cos_la - loc->sin_la * loc->sin_la;
    double sin2la = 2.0 * loc->cos_la * loc->sin_la;
    double b_sin = (x * x - y * y) * sin2la - 2.0 * x * y * cos2la;
    double b_cos = (x * x - y * y) * cos2la + 2.0 * x * y * sin2la;
    dr += -0.75 * dhi * loc->cos_phi * loc->cos_phi * k * b_sin;
    dn += 1.5 * dli * loc->sin_phi * loc->cos_phi * k * b_sin;
    de += -1.5 * dli * loc->cos_phi * k * b_cos;
    *odr = dr;
    *ode = de;
    *odn = dn;
}

static void etape1_l1(const local_t *loc, const astre_t *a, double *ode, double *odn)
{
    double x = a->x[0], y = a->x[1], z = a->x[2];
    double k = a->fac2 / (a->r * a->r);
    double cos2phi = loc->cos_phi * loc->cos_phi - loc->sin_phi * loc->sin_phi;
    double l1 = 0.0012;
    double dn = -l1 * loc->sin_phi * loc->sin_phi * k * z * (x * loc->cos_la + y * loc->sin_la);
    double de = l1 * loc->sin_phi * cos2phi * k * z * (x * loc->sin_la - y * loc->cos_la);
    l1 = 0.0024;
    double cos2la = loc->cos_la * loc->cos_la - loc->sin_la * loc->sin_la;
    double sin2la = 2.0 * loc->cos_la * loc->sin_la;
    double b_sin = (x * x - y * y) * sin2la - 2.0 * x * y * cos2la;
    double b_cos = (x * x - y * y) * cos2la + 2.0 * x * y * sin2la;
    dn += -l1 / 2.0 * loc->sin_phi * loc->cos_phi * k * b_cos;
    de += -l1 / 2.0 * loc->sin_phi * loc->sin_phi * loc->cos_phi * k * b_sin;
    *ode = 3.0 * de;
    *odn = 3.0 * dn;
}

ge_arguments_maree ge_arguments_maree_new(double heure_ut, double t)
{
    double t2 = t * t, t3 = t2 * t, t4 = t3 * t;
    double s0 = 218.31664563 + 481267.88194 * t - 0.0014663889 * t2 + 0.00000185139 * t3;
    double tau = heure_ut * 15.0 + 280.4606184 + 36000.7700536 * t + 0.00038793 * t2 - 0.0000000258 * t3 - s0;
    double pr = 1.396971278 * t + 0.000308889 * t2 + 0.000000021 * t3 + 0.000000007 * t4;
    double s = s0 + pr;
    double h = 280.46645 + 36000.7697489 * t + 0.00030322222 * t2 + 0.000000020 * t3 - 0.00000000654 * t4;
    double p = 83.35324312 + 4069.01363525 * t - 0.01032172222 * t2 - 0.0000124991 * t3 + 0.00000005263 * t4;
    double n_prime =
        234.95544499 + 1934.13626197 * t - 0.00207561111 * t2 - 0.00000213944 * t3 + 0.00000001650 * t4;
    double ps = 282.93734098 + 1.71945766667 * t + 0.00045688889 * t2 - 0.00000001778 * t3 - 0.00000000334 * t4;
    return (ge_arguments_maree){ge_rem_euclid_f(tau, 360.0), ge_rem_euclid_f(s, 360.0), ge_rem_euclid_f(s0, 360.0),
                                ge_rem_euclid_f(h, 360.0),   ge_rem_euclid_f(p, 360.0), ge_rem_euclid_f(n_prime, 360.0),
                                ge_rem_euclid_f(ps, 360.0)};
}

static double heure_ut(ge_epoch t)
{
    ge_civil c = ge_epoch_to_utc(t, nullptr);
    return (double)c.h + (double)c.min / 60.0 + c.s / 3600.0;
}

ge_arguments_maree ge_arguments_maree_from_epoch(ge_epoch t)
{
    return ge_arguments_maree_new(heure_ut(t), ge_epoch_julian_centuries_tt(t));
}

static const double TABLE_DIURNE[31][9] = {
    {-3.0, 0.0, 2.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0},    {-3.0, 2.0, 0.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0},
    {-2.0, 0.0, 1.0, -1.0, 0.0, -0.02, 0.0, 0.0, 0.0},   {-2.0, 0.0, 1.0, 0.0, 0.0, -0.08, 0.0, -0.01, 0.01},
    {-2.0, 2.0, -1.0, 0.0, 0.0, -0.02, 0.0, 0.0, 0.0},   {-1.0, 0.0, 0.0, -1.0, 0.0, -0.10, 0.0, 0.0, 0.0},
    {-1.0, 0.0, 0.0, 0.0, 0.0, -0.51, 0.0, -0.02, 0.03}, {-1.0, 2.0, 0.0, 0.0, 0.0, 0.01, 0.0, 0.0, 0.0},
    {0.0, -2.0, 1.0, 0.0, 0.0, 0.01, 0.0, 0.0, 0.0},     {0.0, 0.0, -1.0, 0.0, 0.0, 0.02, 0.0, 0.0, 0.0},
    {0.0, 0.0, 1.0, 0.0, 0.0, 0.06, 0.0, 0.0, 0.0},      {0.0, 0.0, 1.0, 1.0, 0.0, 0.01, 0.0, 0.0, 0.0},
    {0.0, 2.0, -1.0, 0.0, 0.0, 0.01, 0.0, 0.0, 0.0},     {1.0, -3.0, 0.0, 0.0, 1.0, -0.06, 0.0, 0.0, 0.0},
    {1.0, -2.0, 0.0, -1.0, 0.0, 0.01, 0.0, 0.0, 0.0},    {1.0, -2.0, 0.0, 0.0, 0.0, -1.23, -0.07, 0.06, 0.01},
    {1.0, -1.0, 0.0, 0.0, -1.0, 0.02, 0.0, 0.0, 0.0},    {1.0, -1.0, 0.0, 0.0, 1.0, 0.04, 0.0, 0.0, 0.0},
    {1.0, 0.0, 0.0, -1.0, 0.0, -0.22, 0.01, 0.01, 0.0},  {1.0, 0.0, 0.0, 0.0, 0.0, 12.00, -0.80, -0.67, -0.03},
    {1.0, 0.0, 0.0, 1.0, 0.0, 1.73, -0.12, -0.10, 0.0},  {1.0, 0.0, 0.0, 2.0, 0.0, -0.04, 0.0, 0.0, 0.0},
    {1.0, 1.0, 0.0, 0.0, -1.0, -0.50, -0.01, 0.03, 0.0}, {1.0, 1.0, 0.0, 0.0, 1.0, 0.01, 0.0, 0.0, 0.0},
    {0.0, 1.0, 0.0, 1.0, -1.0, -0.01, 0.0, 0.0, 0.0},    {1.0, 2.0, -2.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0},
    {1.0, 2.0, 0.0, 0.0, 0.0, -0.11, 0.01, 0.01, 0.0},   {2.0, -2.0, 1.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0},
    {2.0, 0.0, -1.0, 0.0, 0.0, -0.02, 0.0, 0.0, 0.0},    {3.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0},
    {3.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0},
};

static const double TABLE_LONGUE[5][9] = {
    {0.0, 0.0, 0.0, 1.0, 0.0, 0.47, 0.23, 0.16, 0.07},     {0.0, 2.0, 0.0, 0.0, 0.0, -0.20, -0.12, -0.11, -0.05},
    {1.0, 0.0, -1.0, 0.0, 0.0, -0.11, -0.08, -0.09, -0.04}, {2.0, 0.0, 0.0, 0.0, 0.0, -0.13, -0.11, -0.15, -0.07},
    {2.0, 0.0, 0.0, 1.0, 0.0, -0.05, -0.05, -0.06, -0.03},
};

static void etape2_diurne(const local_t *loc, const ge_arguments_maree *arg, double o[3])
{
    double la = atan2(loc->sin_la, loc->cos_la);
    double sin2phi = 2.0 * loc->sin_phi * loc->cos_phi;
    double cos2phi = loc->cos_phi * loc->cos_phi - loc->sin_phi * loc->sin_phi;
    double dr = 0.0, de = 0.0, dn = 0.0;
    for (int k = 0; k < 31; k++) {
        const double *l = TABLE_DIURNE[k];
        double theta = ge_rad(arg->tau + l[0] * arg->s + l[1] * arg->h + l[2] * arg->p + l[3] * arg->n_prime +
                              l[4] * arg->ps);
        double s = sin(theta + la), c = cos(theta + la);
        dr += sin2phi * (l[5] * s + l[6] * c);
        dn += cos2phi * (l[7] * s + l[8] * c);
        de += loc->sin_phi * (l[7] * c - l[8] * s);
    }
    o[0] = dr * 1e-3;
    o[1] = de * 1e-3;
    o[2] = dn * 1e-3;
}

static void etape2_longue(const local_t *loc, const ge_arguments_maree *arg, double o[3])
{
    double p2 = (3.0 * loc->sin_phi * loc->sin_phi - 1.0) / 2.0;
    double sin2phi = 2.0 * loc->sin_phi * loc->cos_phi;
    double dr = 0.0, dn = 0.0;
    for (int k = 0; k < 5; k++) {
        const double *l = TABLE_LONGUE[k];
        double theta = ge_rad(l[0] * arg->s + l[1] * arg->h + l[2] * arg->p + l[3] * arg->n_prime + l[4] * arg->ps);
        double s = sin(theta), c = cos(theta);
        dr += p2 * (l[5] * c + l[7] * s);
        dn += sin2phi * (l[6] * c + l[8] * s);
    }
    o[0] = dr * 1e-3;
    o[1] = 0.0;
    o[2] = dn * 1e-3;
}

void ge_solid_tide_iers(const double station[3], const double sun[3], const double moon[3], double hut, double t_tt,
                        double out[3])
{
    local_t loc;
    double r_sta;
    astre_t soleil, lune;
    if (!local_new(station, &loc, &r_sta) || !astre_new(sun, RAPPORT_SOLEIL, &soleil) ||
        !astre_new(moon, RAPPORT_LUNE, &lune) || !isfinite(hut) || !isfinite(t_tt)) {
        out[0] = out[1] = out[2] = 0.0;
        return;
    }
    double d[3] = {0.0, 0.0, 0.0};
    double dr = 0.0, de = 0.0, dn = 0.0;
    const astre_t *as[2] = {&soleil, &lune};
    for (int k = 0; k < 2; k++) {
        double e1[3];
        etape1_en_phase(station, r_sta, &loc, as[k], e1);
        ge_add(d, e1, d);
        double r, e, n, el1, nl1;
        etape1_hors_phase(&loc, as[k], &r, &e, &n);
        etape1_l1(&loc, as[k], &el1, &nl1);
        dr += r;
        de += e + el1;
        dn += n + nl1;
    }
    ge_arguments_maree arg = ge_arguments_maree_new(hut, t_tt);
    double w[2][3];
    etape2_diurne(&loc, &arg, w[0]);
    etape2_longue(&loc, &arg, w[1]);
    for (int k = 0; k < 2; k++) {
        dr += w[k][0];
        de += w[k][1];
        dn += w[k][2];
    }
    double l[3];
    local_ecef(&loc, dr, de, dn, l);
    ge_add(d, l, out);
}

void ge_tides_solid_tide(const double station[3], ge_epoch t, double out[3])
{
    double sun[3], moon[3];
    ge_sun_moon_ecef(t, sun, moon);
    ge_solid_tide_iers(station, sun, moon, heure_ut(t), ge_epoch_julian_centuries_tt(t), out);
}

void ge_permanent_tide_enu(double lat, double out[3])
{
    double s = sin(lat), c = cos(lat);
    double p2 = (3.0 * s * s - 1.0) / 2.0;
    double up = (-0.1206 + 0.0001 * p2) * p2;
    double north = (-0.0252 - 0.0001 * p2) * 2.0 * s * c;
    out[0] = 0.0;
    out[1] = north;
    out[2] = up;
}

void ge_mean_pole_arcsec(double annee, double *xm, double *ym)
{
    double dt = annee - 2000.0;
    if (xm) *xm = (55.0 + 1.677 * dt) * 1e-3;
    if (ym) *ym = (320.5 + 3.460 * dt) * 1e-3;
}

double ge_annee_decimale(ge_epoch t) { return 2000.0 + (ge_epoch_mjd_utc(t) - 51544.5) / 365.25; }

void ge_pole_tide_enu(double lat, double lon, double xp, double yp, double annee, double out[3])
{
    if (!(isfinite(lat) && isfinite(lon) && isfinite(xp) && isfinite(yp))) {
        out[0] = out[1] = out[2] = 0.0;
        return;
    }
    double xm, ym;
    ge_mean_pole_arcsec(annee, &xm, &ym);
    double m1 = xp - xm, m2 = -(yp - ym);
    double sl = sin(lon), cl = cos(lon);
    double up = -33.0 * sin(2.0 * lat) * (m1 * cl + m2 * sl);
    double south = 9.0 * cos(2.0 * lat) * (m1 * cl + m2 * sl);
    double east = 9.0 * sin(lat) * (m1 * sl - m2 * cl);
    out[0] = east * 1e-3;
    out[1] = -south * 1e-3;
    out[2] = up * 1e-3;
}

const char *const GE_ONDES_BLQ[11] = {"M2", "S2", "N2", "K2", "K1", "O1", "P1", "Q1", "MF", "MM", "SSA"};

static const double DOODSON_BLQ[11][5] = {
    {2.0, 0.0, 0.0, 0.0, 0.0},   {2.0, 2.0, -2.0, 0.0, 0.0},  {2.0, -1.0, 0.0, 1.0, 0.0},  {2.0, 2.0, 0.0, 0.0, 0.0},
    {1.0, 1.0, 0.0, 0.0, 90.0},  {1.0, -1.0, 0.0, 0.0, -90.0}, {1.0, 1.0, -2.0, 0.0, -90.0}, {1.0, -2.0, 0.0, 1.0, -90.0},
    {0.0, 2.0, 0.0, 0.0, 0.0},   {0.0, 1.0, 0.0, -1.0, 0.0},  {0.0, 0.0, 2.0, 0.0, 0.0},
};

void ge_arguments_blq(ge_epoch t, double out[11])
{
    ge_arguments_maree a = ge_arguments_maree_from_epoch(t);
    for (int i = 0; i < 11; i++) {
        const double *m = DOODSON_BLQ[i];
        out[i] = ge_rad(ge_rem_euclid_f(m[0] * a.tau + m[1] * a.s_date + m[2] * a.h + m[3] * a.p + m[4], 360.0));
    }
}

void ge_corrections_nodales(double n, double f[11], double u[11])
{
    double s1 = sin(n), c1 = cos(n), s2 = sin(2.0 * n), c2 = cos(2.0 * n), s3 = sin(3.0 * n), c3 = cos(3.0 * n);
    double m2f = 1.0004 - 0.0373 * c1 + 0.0002 * c2, m2u = ge_rad(-2.14 * s1);
    double k2f = 1.0241 + 0.2863 * c1 + 0.0083 * c2 - 0.0015 * c3, k2u = ge_rad(-17.74 * s1 + 0.68 * s2 - 0.04 * s3);
    double k1f = 1.0060 + 0.1150 * c1 - 0.0088 * c2 + 0.0006 * c3, k1u = ge_rad(-8.86 * s1 + 0.68 * s2 - 0.07 * s3);
    double o1f = 1.0089 + 0.1871 * c1 - 0.0147 * c2 + 0.0014 * c3, o1u = ge_rad(10.80 * s1 - 1.34 * s2 + 0.19 * s3);
    double mff = 1.0429 + 0.4135 * c1 - 0.0040 * c2, mfu = ge_rad(-23.74 * s1 + 2.68 * s2 - 0.38 * s3);
    double mmf = 1.0000 - 0.1300 * c1 + 0.0013 * c2, mmu = 0.0;
    double F[11] = {m2f, 1.0, m2f, k2f, k1f, o1f, 1.0, o1f, mff, mmf, 1.0};
    double U[11] = {m2u, 0.0, m2u, k2u, k1u, o1u, 0.0, o1u, mfu, mmu, 0.0};
    memcpy(f, F, sizeof F);
    memcpy(u, U, sizeof U);
}

void ge_ocean_displacement_enu(const ge_ocean_loading *o, ge_epoch t, double out[3])
{
    double args[11], f[11], u[11];
    ge_arguments_blq(t, args);
    if (o->nodal) {
        double n = -ge_rad(ge_arguments_maree_from_epoch(t).n_prime);
        ge_corrections_nodales(n, f, u);
    } else {
        for (int j = 0; j < 11; j++) {
            f[j] = 1.0;
            u[j] = 0.0;
        }
    }
    double d[3] = {0.0, 0.0, 0.0};
    for (int c = 0; c < 3; c++)
        for (int j = 0; j < 11; j++) d[c] += f[j] * o->amp[c][j] * cos(args[j] + u[j] - ge_rad(o->phase_deg[c][j]));
    double enu[3] = {-d[1], -d[2], d[0]};
    if (isfinite(enu[0]) && isfinite(enu[1]) && isfinite(enu[2]))
        memcpy(out, enu, sizeof enu);
    else
        out[0] = out[1] = out[2] = 0.0;
}

void ge_ocean_displacement(const ge_ocean_loading *o, const ge_geodetic *geo, ge_epoch t, double out[3])
{
    double enu[3];
    ge_ocean_displacement_enu(o, t, enu);
    ge_geodetic_from_enu(geo, enu, out);
}

/* ---- BLQ ------------------------------------------------------------------------------------------ */
#define AMPLITUDE_MAX_M 1.0
#define NOM_MAX 64

static bool ligne_blq(ge_sv l, double v[11])
{
    ge_ws_iter it = ge_ws(l);
    ge_sv tok;
    size_t n = 0;
    while (ge_ws_next(&it, &tok)) {
        if (n >= 11) return false;
        double x;
        if (!ge_parse_f64(tok, &x) || !isfinite(x)) return false;
        v[n++] = x;
    }
    return n == 11;
}

/* Ligne filtrée suivante : sans '\r' final, coupée au premier « $$ » (commentaire jusqu'à la fin
 * de la ligne, en tête comme après les nombres, #174), et non vide. */
static bool next_kept(ge_lines *it, ge_sv *out)
{
    ge_sv l;
    while (ge_lines_next(it, &l)) {
        while (l.n && l.p[l.n - 1] == '\r') l.n--;
        for (size_t i = 0; i + 1 < l.n; i++)
            if (l.p[i] == '$' && l.p[i + 1] == '$') {
                l.n = i;
                break;
            }
        ge_sv t = ge_sv_trim_start(l);
        if (t.n == 0) continue;
        *out = l;
        return true;
    }
    return false;
}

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

static ge_string take(ge_ds *d)
{
    ge_string s = {d->s, d->len};
    if (s.len == 0) {
        free(d->s);
        s.s = nullptr;
    }
    d->s = nullptr;
    d->len = d->cap = 0;
    return s;
}

static bool push_rejet(ge_blq *b, ge_sv nom, const char *why)
{
    ge_ds d = {0};
    ge_ds_sv(&d, nom);
    ge_ds_cat(&d, " : ");
    ge_ds_cat(&d, why);
    if (d.oom || !grow((void **)&b->rejets, &b->cap_rejets, b->n_rejets + 1, sizeof *b->rejets)) {
        ge_ds_free(&d);
        return false;
    }
    b->rejets[b->n_rejets++] = take(&d);
    return true;
}

void ge_blq_free(ge_blq *b)
{
    if (!b) return;
    for (size_t i = 0; i < b->n_stations; i++) free(b->stations[i].station.s);
    free(b->stations);
    for (size_t i = 0; i < b->n_rejets; i++) free(b->rejets[i].s);
    free(b->rejets);
    memset(b, 0, sizeof *b);
}

int ge_parse_blq(const char *text, size_t n, ge_blq *out)
{
    if (!out || (n && !text)) return GC_ERR_NULL;
    ge_blq b;
    memset(&b, 0, sizeof b);
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv l;
    bool have_peek = false;
    ge_sv peek = {nullptr, 0};
    for (;;) {
        if (have_peek) {
            l = peek;
            have_peek = false;
        } else if (!next_kept(&it, &l)) {
            break;
        }
        /* Nombres seuls (reste d'un bloc rejeté) : sautés. */
        ge_ws_iter wi = ge_ws(l);
        ge_sv tok;
        bool all_num = true;
        while (ge_ws_next(&wi, &tok)) {
            double x;
            if (!ge_parse_f64(tok, &x)) {
                all_num = false;
                break;
            }
        }
        if (all_num) continue;
        ge_sv nom = ge_sv_take_chars(ge_sv_trim(l), NOM_MAX);
        double bloc[6][11];
        bool complet = true;
        for (int k = 0; k < 6; k++) {
            if (!have_peek) have_peek = next_kept(&it, &peek);
            if (have_peek && ligne_blq(peek, bloc[k])) {
                have_peek = false;
                continue;
            }
            complet = false;
            break;
        }
        if (!complet) {
            if (!push_rejet(&b, nom, "bloc incomplet")) goto nomem;
            continue;
        }
        bool amp_bad = false, ph_bad = false;
        for (int k = 0; k < 3; k++)
            for (int j = 0; j < 11; j++)
                if (!(bloc[k][j] >= 0.0 && bloc[k][j] <= AMPLITUDE_MAX_M)) amp_bad = true;
        if (amp_bad) {
            if (!push_rejet(&b, nom, "amplitude hors limites")) goto nomem;
            continue;
        }
        for (int k = 3; k < 6; k++)
            for (int j = 0; j < 11; j++)
                if (fabs(bloc[k][j]) > 360.0) ph_bad = true;
        if (ph_bad) {
            if (!push_rejet(&b, nom, "phase hors limites")) goto nomem;
            continue;
        }
        if (!grow((void **)&b.stations, &b.cap_stations, b.n_stations + 1, sizeof *b.stations)) goto nomem;
        ge_ocean_loading *o = &b.stations[b.n_stations];
        memset(o, 0, sizeof *o);
        if (nom.n) {
            o->station.s = malloc(nom.n + 1);
            if (!o->station.s) goto nomem;
            memcpy(o->station.s, nom.p, nom.n);
            o->station.s[nom.n] = 0;
            o->station.len = nom.n;
        }
        for (int k = 0; k < 3; k++) {
            memcpy(o->amp[k], bloc[k], sizeof bloc[k]);
            memcpy(o->phase_deg[k], bloc[k + 3], sizeof bloc[k]);
        }
        o->nodal = true;
        b.n_stations++;
    }
    *out = b;
    return GC_OK;
nomem:
    ge_blq_free(&b);
    return GC_ERR_NOMEM;
}

/* Code d'une station : premier mot de sa ligne de nom (« ALIC » dans « ALIC 50137M001 »). */
static ge_sv code_station(const ge_ocean_loading *o)
{
    ge_ws_iter it = ge_ws((ge_sv){o->station.s, o->station.len});
    ge_sv tok = {o->station.s, 0};
    (void)ge_ws_next(&it, &tok);
    return tok;
}

const ge_ocean_loading *ge_blq_station(const ge_blq *b, const char *nom, size_t n)
{
    if (!b || (n && !nom)) return nullptr;
    ge_sv q = ge_sv_trim((ge_sv){nom, n});
    if (q.n == 0) return nullptr;
    for (size_t i = 0; i < b->n_stations; i++)
        if (ge_sv_eq_ignore_ascii_case((ge_sv){b->stations[i].station.s, b->stations[i].station.len}, q))
            return &b->stations[i];
    /* Puis par le code : `nom` lui-même, puis ses 4 premiers caractères (marqueur RINEX long).
     * Le raccourci ne vaut que pour un marqueur sans espace : un nom complet (code puis numéro
     * DOMES, « ALIC 50137M002 ») est trouvé exactement ou pas du tout, jamais par une autre
     * station de même code. */
    bool espace = false;
    for (size_t i = 0; i < q.n; i++) {
        char c = q.p[i];
        espace = espace || c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
    }
    ge_sv court = ge_sv_take_chars(q, 4);
    ge_sv cles[2] = {q, court};
    size_t n_cles = !espace && ge_sv_chars(court) == 4 && court.n < q.n ? 2 : 1;
    for (size_t c = 0; c < n_cles; c++)
        for (size_t i = 0; i < b->n_stations; i++)
            if (ge_sv_eq_ignore_ascii_case(code_station(&b->stations[i]), cles[c])) return &b->stations[i];
    return nullptr;
}

void ge_station_tides_displacement(const ge_station_tides *s, const ge_geodetic *geo, ge_epoch t, double out[3])
{
    double enu[3] = {0.0, 0.0, 0.0};
    if (s->ocean) {
        double o[3];
        ge_ocean_displacement_enu(s->ocean, t, o);
        ge_add(enu, o, enu);
    }
    if (s->has_pole) {
        double p[3];
        ge_pole_tide_enu(geo->lat, geo->lon, s->xp, s->yp, ge_annee_decimale(t), p);
        ge_add(enu, p, enu);
    }
    ge_geodetic_from_enu(geo, enu, out);
}
