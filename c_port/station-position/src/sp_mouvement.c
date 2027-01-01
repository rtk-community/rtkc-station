/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Mouvement lent d'une base (include/station/st_mouvement.h). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_geo.h"
#include "station/st_mouvement.h"

#define PI_ 3.14159265358979323846

/* ITRF2020-PMM : rotations en secondes d'arc par an (Altamimi et al., 2023, doi 10.1029/2023GL106373 ;
 * mêmes valeurs que le fichier « ITRF2020 » de PROJ). */
typedef enum { EURA, NOAM, SOAM, NUBI, INDI, ARAB, AUST, ANTA } plaque;
static const double ROTATION[][3] = {
    [EURA] = {-0.000085, -0.000519, 0.000753}, [NOAM] = {0.000045, -0.000666, -0.000098},
    [SOAM] = {-0.000261, -0.000282, -0.000157}, [NUBI] = {0.000090, -0.000585, 0.000717},
    [INDI] = {0.001137, 0.000013, 0.001444},    [ARAB] = {0.001129, -0.000146, 0.001438},
    [AUST] = {0.001487, 0.001175, 0.001223},    [ANTA] = {-0.000269, -0.000312, 0.000678},
};

/* Intérieurs stables, en degrés : lat min et max, lon min et max. Ni l'Italie, les Balkans, la Turquie, le
 * Caucase, l'Islande, ni l'ouest des États-Unis ou les Andes. Hors de ces boîtes : plaque inconnue. */
static const struct {
    plaque p;
    double lat0, lat1, lon0, lon1;
} BOITES[] = {
    {EURA, 43.5, 56, -6, 16},   {EURA, 36, 43.5, -10, 0},   {EURA, 49, 61, -11, 2},    {EURA, 54, 72, 4, 32},
    {EURA, 46.5, 57, 16, 33},   {EURA, 50, 70, 28, 60},     {NOAM, 41, 84, -115, -52}, {NOAM, 30, 49, -100, -70},
    {NOAM, 59, 84, -74, -11},   {SOAM, -34, 6, -63, -34},   {NUBI, -35, -16, 11, 33},  {NUBI, 4, 25, -18, 24},
    {INDI, 7, 28, 70, 88},      {ARAB, 16, 28, 40, 56},     {AUST, -44, -10, 112, 154}, {ANTA, -90, -60, -180, 180},
};

static bool plausible(const double x[3])
{
    const double r = sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    return isfinite(r) && r >= 6.3e6 && r <= 6.4e6;
}

bool st_mv_vitesse_plaque(const double xyz[3], double v[3])
{
    if (!plausible(xyz)) return false;
    const gc_llh l = gc_ecef_to_llh((gc_ecef){xyz[0], xyz[1], xyz[2]});
    for (size_t i = 0; i < sizeof BOITES / sizeof *BOITES; i++) {
        if (l.lat < BOITES[i].lat0 || l.lat > BOITES[i].lat1 || l.lon < BOITES[i].lon0 || l.lon > BOITES[i].lon1) continue;
        const double as = PI_ / 180.0 / 3600.0, *r = ROTATION[BOITES[i].p];
        const double w[3] = {r[0] * as, r[1] * as, r[2] * as};
        v[0] = w[1] * xyz[2] - w[2] * xyz[1];
        v[1] = w[2] * xyz[0] - w[0] * xyz[2];
        v[2] = w[0] * xyz[1] - w[1] * xyz[0];
        return true;
    }
    return false;
}

static int cmp(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double mediane(double *v, size_t n)
{
    qsort(v, n, sizeof *v, cmp);
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

/* Écart (est, nord, haut) en mètres de `x` à `o`, repère local de `o`. */
static void ecart(const double x[3], const double o[3], double enu[3])
{
    const gc_llh l = gc_ecef_to_llh((gc_ecef){o[0], o[1], o[2]});
    const double la = l.lat * PI_ / 180.0, lo = l.lon * PI_ / 180.0, d[3] = {x[0] - o[0], x[1] - o[1], x[2] - o[2]};
    enu[0] = -sin(lo) * d[0] + cos(lo) * d[1];
    enu[1] = -sin(la) * cos(lo) * d[0] - sin(la) * sin(lo) * d[1] + cos(la) * d[2];
    enu[2] = cos(la) * cos(lo) * d[0] + cos(la) * sin(lo) * d[1] + sin(la) * d[2];
}

const char *st_mv_etat_code(st_mv_etat e)
{
    static const char *const C[] = {"pas_assez", "stable", "mouvement", "plaque_inconnue"};
    return (unsigned)e < 4 ? C[e] : "pas_assez";
}

st_mv_avis st_mv_evaluer(const st_mv_jour *j, size_t n, const st_mv_seuils *s, const st_mv_diffusee *d, long change)
{
    st_mv_avis a = {.etat = ST_MV_PAS_ASSEZ};
    if (!j || !s || s->jours < 1 || s->jours > ST_MV_JOURS_MAX) return a;
    /* Les 14 premières journées retenues, et les D dernières. */
    const st_mv_jour *ref[ST_MV_REFERENCE], *der[ST_MV_JOURS_MAX];
    unsigned nr = 0, k = 0;
    for (size_t i = 0; i < n; i++) {
        if (i && j[i].jour <= j[i - 1].jour) return a;
        if (!j[i].retenu || (change && j[i].jour <= change)) continue;
        if (!plausible(j[i].europe ? j[i].etrf : j[i].itrf)) continue;
        if (nr && j[i].europe != ref[0]->europe) return a; /* deux repères ne se comparent pas */
        a.retenus++;
        if (nr < ST_MV_REFERENCE) ref[nr++] = &j[i];
        der[k++ % s->jours] = &j[i];
    }
    if (a.retenus < ST_MV_REFERENCE + s->jours) return a;
    const bool europe = ref[0]->europe;
    const double *o = europe ? ref[0]->etrf : ref[0]->itrf;
    double v[3] = {0.0, 0.0, 0.0};
    if (!europe && !st_mv_vitesse_plaque(o, v)) {
        a.etat = ST_MV_PLAQUE_INCONNUE;
        return a;
    }
    const long t0 = ref[0]->jour;
    double base[3], recent[3], t[3][ST_MV_JOURS_MAX > ST_MV_REFERENCE ? ST_MV_JOURS_MAX : ST_MV_REFERENCE];
    for (int passe = 0; passe < 2; passe++) {
        const st_mv_jour *const *l = passe ? der : ref;
        const unsigned m = passe ? s->jours : ST_MV_REFERENCE;
        for (unsigned i = 0; i < m; i++) {
            const double *x = europe ? l[i]->etrf : l[i]->itrf, an = (double)(l[i]->jour - t0) / 365.25;
            const double p[3] = {x[0] - v[0] * an, x[1] - v[1] * an, x[2] - v[2] * an};
            double enu[3];
            ecart(p, o, enu);
            for (int q = 0; q < 3; q++) t[q][i] = enu[q];
        }
        for (int q = 0; q < 3; q++) (passe ? recent : base)[q] = mediane(t[q], m);
    }
    a.reference_m[0] = hypot(recent[0] - base[0], recent[1] - base[1]);
    a.reference_m[1] = recent[2] - base[2];
    a.contre_reference = a.reference_m[0] > s->relatif_m[0] || fabs(a.reference_m[1]) > s->relatif_m[1];
    if (d && d->presente && plausible(d->xyz)) {
        const double an = (double)(d->jour - t0) / 365.25;
        const double p[3] = {d->xyz[0] - v[0] * an, d->xyz[1] - v[1] * an, d->xyz[2] - v[2] * an};
        double enu[3];
        ecart(p, o, enu);
        a.diffusee_m[0] = hypot(recent[0] - enu[0], recent[1] - enu[1]);
        a.diffusee_m[1] = recent[2] - enu[2];
        a.contre_diffusee = a.diffusee_m[0] > s->diffusee_m[0] || fabs(a.diffusee_m[1]) > s->diffusee_m[1];
    }
    a.etat = a.contre_reference || a.contre_diffusee ? ST_MV_MOUVEMENT : ST_MV_STABLE;
    return a;
}
