/*
 * Déplacements de marée de la station (port de crates/gnss-engine/src/tides.rs, IERS 2010
 * chapitre 7) : marée terrestre solide complète (étapes 1 et 2), marée permanente, marée
 * polaire (pôle moyen 2018), surcharge océanique (fichier BLQ, arguments de Doodson,
 * corrections nodales).
 */
#ifndef GE_TIDES_H
#define GE_TIDES_H

#include <stddef.h>

#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_rinexqc.h"
#include "gnss_engine/ge_time.h"

#define GE_RE_IERS 6378136.6

/* `ArgumentsMaree` (degrés). */
typedef struct {
    double tau, s, s_date, h, p, n_prime, ps;
} ge_arguments_maree;

ge_arguments_maree ge_arguments_maree_new(double heure_ut, double t);
ge_arguments_maree ge_arguments_maree_from_epoch(ge_epoch t);

void ge_solid_tide_iers(const double station[3], const double sun[3], const double moon[3], double heure_ut,
                        double t_tt, double out[3]);
/* `tides::solid_tide`. */
void ge_tides_solid_tide(const double station[3], ge_epoch t, double out[3]);
void ge_permanent_tide_enu(double lat, double out[3]);
void ge_mean_pole_arcsec(double annee, double *xm, double *ym);
double ge_annee_decimale(ge_epoch t);
void ge_pole_tide_enu(double lat, double lon, double xp, double yp, double annee, double out[3]);

/* Ondes BLQ (« M2 », …, « SSA »). */
extern const char *const GE_ONDES_BLQ[11];
void ge_arguments_blq(ge_epoch t, double out[11]);
void ge_corrections_nodales(double n, double f[11], double u[11]);

/* `OceanLoading`. */
typedef struct {
    ge_string station;
    double amp[3][11];
    double phase_deg[3][11];
    bool nodal;
} ge_ocean_loading;

void ge_ocean_displacement_enu(const ge_ocean_loading *o, ge_epoch t, double out[3]);
void ge_ocean_displacement(const ge_ocean_loading *o, const ge_geodetic *geo, ge_epoch t, double out[3]);

/* `Blq` : stations retenues et rejets (textes UTF-8). */
typedef struct {
    ge_ocean_loading *stations;
    size_t n_stations, cap_stations;
    ge_string *rejets;
    size_t n_rejets, cap_rejets;
} ge_blq;

/* `parse_blq` (texte UTF-8 ; un octet invalide n'est jamais un espace) : GC_OK ou
 * GC_ERR_NOMEM. */
[[nodiscard]] int ge_parse_blq(const char *text, size_t n, ge_blq *out);
void ge_blq_free(ge_blq *b);
/* `Blq::station(nom)` : nullptr si absente. */
const ge_ocean_loading *ge_blq_station(const ge_blq *b, const char *nom, size_t n);

/* `StationTides` : surcharge (nullptr = None, non possédée) et pôle. */
typedef struct {
    const ge_ocean_loading *ocean;
    bool has_pole;
    double xp, yp;
} ge_station_tides;

void ge_station_tides_displacement(const ge_station_tides *s, const ge_geodetic *geo, ge_epoch t, double out[3]);

#endif
