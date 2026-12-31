/*
 * Modèles physiques du positionnement précis (port de crates/gnss-engine/src/models.rs) :
 * géométrie récepteur–satellite (Sagnac, azimut/élévation), troposphère (Saastamoinen, Niell,
 * gradients), ionosphère (point de percée, Legendre normalisées, VTEC en harmoniques
 * sphériques), Soleil et Lune, marée solide (degrés 2 et 3 ; modèle complet : ge_tides.h),
 * enroulement de phase, antennes (PCO/PCV ANTEX, replis de bande journalisés).
 *
 * Vecteurs : `double[3]` (Rust `V3`). Les sorties peuvent recouvrir les entrées.
 */
#ifndef GE_MODELS_H
#define GE_MODELS_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_sat.h"
#include "gnss_codec/gc_ssr.h"
#include "gnss_engine/ge_rinexqc.h"
#include "gnss_engine/ge_time.h"

#define GE_OMEGA_E 7.2921151467e-5
#define GE_RE_WGS84 6378137.0
#define GE_RE_IONO 6371000.0
#define GE_AU 149597870691.0
#define GE_GM_EARTH 3.986004418e14
#define GE_GM_SUN 1.32712440018e20
#define GE_GM_MOON 4.902800066e12

/* ---- Vecteurs --------------------------------------------------------------------------------- */
double ge_dot(const double a[3], const double b[3]);
double ge_norm(const double a[3]);
void ge_cross(const double a[3], const double b[3], double out[3]);
void ge_sub(const double a[3], const double b[3], double out[3]);
void ge_add(const double a[3], const double b[3], double out[3]);
void ge_scale(const double a[3], double k, double out[3]);
void ge_unit(const double a[3], double out[3]);

/* ---- Position géodésique (radians, m) ----------------------------------------------------- */
typedef struct {
    double lat, lon, h;
} ge_geodetic;

ge_geodetic ge_geodetic_from_ecef(const double p[3]);
void ge_geodetic_to_ecef(ge_geodetic g, double out[3]);
void ge_geodetic_enu_axes(const ge_geodetic *g, double e[3], double n[3], double u[3]);
void ge_geodetic_to_enu(const ge_geodetic *g, const double v[3], double out[3]);
void ge_geodetic_from_enu(const ge_geodetic *g, const double d[3], double out[3]);

/* ---- Géométrie --------------------------------------------------------------------------------- */
void ge_azimuth_elevation(const ge_geodetic *rcv, const double rcv_ecef[3], const double sat[3], double *az,
                          double *el);
void ge_sagnac_rotate(const double sat[3], double tau, double out[3]);
/* Distance (rendue), vecteur unitaire `e` et position tournée `sat` (facultatifs). */
double ge_geometric_range(const double rcv[3], const double sat_tx[3], double e[3], double sat[3]);

/* ---- Troposphère --------------------------------------------------------------------------- */
void ge_saastamoinen_zenith(const ge_geodetic *g, double rh, double *zhd, double *zwd);
void ge_niell_mapping(const ge_geodetic *g, double el, double doy, double *mh, double *mw);
double ge_gradient_mapping(double el);
double ge_day_of_year(ge_epoch t);

/* ---- Ionosphère ----------------------------------------------------------------------------- */
void ge_pierce_point(const ge_geodetic *g, double az, double el, double h_km, double *lat_pp, double *lon_pp,
                     double *mf);
/* `legendre_normalized(nmax, x)` : tableau (nmax+1)² alloué, p[n·(nmax+1) + m] ; à libérer par
 * free. GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_legendre_normalized(size_t nmax, double x, double **out);
/* `vtec_eval` : GC_NONE sans couche, GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_vtec_eval(const gc_vtec *v, double lat_pp, double lon_pp, double sod, double *out);
double ge_iono_delay_m(double stec_tecu, double f_hz);

/* ---- Soleil, Lune, marées, enroulement ---------------------------------------------------- */
void ge_sun_moon_ecef(ge_epoch t, double sun[3], double moon[3]);
void ge_rotz(const double v[3], double theta, double out[3]);
void ge_solid_tide_body(const double station[3], const double body[3], double gm_body, double out[3]);
/* `models::solid_tide` (= `tides::solid_tide`). */
void ge_solid_tide(const double station[3], ge_epoch t, double out[3]);
void ge_satellite_axes(const double sat[3], const double sun[3], double ex[3], double ey[3], double ez[3]);
double ge_phase_windup(const double rcv[3], const ge_geodetic *rcv_geo, const double sat[3], const double sun[3],
                       bool has_prev, double prev);

/* ---- Antennes (ANTEX) ----------------------------------------------------------------------- */
/* Clé (système, bande) : système = caractère Unicode (point de code), tel que lu dans l'ANTEX. */
typedef struct {
    uint32_t sys;
    uint8_t band;
} ge_ant_key;

typedef struct {
    ge_ant_key key;
    double v[3];
} ge_ant_pco;

typedef struct {
    double *v;
    size_t n;
} ge_f64_vec;

typedef struct {
    ge_ant_key key;
    ge_f64_vec noazi;
    ge_f64_vec *azi;
    size_t n_azi, cap_azi;
} ge_ant_pcv;

/* Journal des replis (`FallbackLog`) : partagé par les copies d'un modèle (compteur de
 * références). */
typedef struct {
    uint64_t words[2];
    size_t refs;
} ge_fallback_log;

typedef struct {
    ge_string name;
    ge_ant_pco *pco; /* clés distinctes, dans l'ordre d'insertion */
    size_t n_pco, cap_pco;
    double zen[3]; /* début, fin, pas (deg) */
    double dazi;
    ge_ant_pcv *pcv;
    size_t n_pcv, cap_pcv;
    ge_fallback_log *log; /* journal partagé (créé par ge_antenna_model_init) */
} ge_antenna_model;

typedef struct {
    uint32_t sys;
    uint8_t band;
    uint32_t used_sys;
    uint8_t used_band;
} ge_antenna_fallback;

/* Modèle vide (`AntennaModel::default()`, avec son journal) : GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_antenna_model_init(ge_antenna_model *a);
void ge_antenna_model_free(ge_antenna_model *a);
/* `clone()` : copie profonde des données, journal partagé. GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_antenna_model_clone(ge_antenna_model *dst, const ge_antenna_model *src);
/* `pco.insert(key, v)` (remplace une valeur existante). */
[[nodiscard]] int ge_antenna_set_pco(ge_antenna_model *a, ge_ant_key key, const double v[3]);
/* `pcv.entry(key).or_default()` : entrée existante ou nouvelle (nullptr si mémoire épuisée). */
ge_ant_pcv *ge_antenna_pcv_entry(ge_antenna_model *a, ge_ant_key key);
/* Remplace `noazi` / ajoute une ligne `azi` (le tableau `v` est copié). */
[[nodiscard]] int ge_ant_pcv_set_noazi(ge_ant_pcv *p, const double *v, size_t n);
[[nodiscard]] int ge_ant_pcv_push_azi(ge_ant_pcv *p, const double *v, size_t n);
const ge_ant_pco *ge_antenna_pco(const ge_antenna_model *a, ge_ant_key key);
const ge_ant_pcv *ge_antenna_pcv(const ge_antenna_model *a, ge_ant_key key);
/* `PartialEq` (journal ignoré, NaN différent de lui-même). */
bool ge_antenna_model_eq(const ge_antenna_model *a, const ge_antenna_model *b);

/* `lookup(sys, band)` : GC_OK (*key, *fallback) ou GC_NONE. */
[[nodiscard]] int ge_antenna_lookup(const ge_antenna_model *a, gc_constellation sys, uint8_t band, ge_ant_key *key,
                                    bool *fallback);
[[nodiscard]] int ge_antenna_fallback_for(const ge_antenna_model *a, gc_constellation sys, uint8_t band,
                                          ge_antenna_fallback *out);
/* `fallbacks_used()` : au plus 70 entrées (7 systèmes × 10 bandes) ; rend leur nombre. */
size_t ge_antenna_fallbacks_used(const ge_antenna_model *a, ge_antenna_fallback out[70]);
/* `fallback_log.entries()` : (système, bande) journalisés ; rend leur nombre (≤ 70). */
size_t ge_fallback_log_entries(const ge_antenna_model *a, ge_ant_key out[70]);
void ge_fallback_log_clear(const ge_antenna_model *a);
/* Corrections (m). Journalisent un repli dans le journal partagé (le modèle reste logiquement
 * constant, comme en Rust où le journal est fait d'atomiques). */
double ge_antenna_receiver_correction(const ge_antenna_model *a, gc_constellation sys, uint8_t band, double az,
                                      double el);
double ge_antenna_satellite_correction(const ge_antenna_model *a, gc_constellation sys, uint8_t band,
                                       const double sat[3], const double rcv[3], const double sun[3]);
/* Variation SEULE du centre de phase d'une antenne de satellite (m, à AJOUTER à la distance calculée),
 * pour la fréquence `key`, sans le décalage fixe. ANTEX 1.4 § 3 : distance observée = distance au centre
 * de phase moyen + variation(nadir, azimut). Nadir : angle entre la direction du centre de la Terre et
 * celle du récepteur. Azimut (motif qui en dépend seulement) : de l'axe y vers l'axe x du satellite. 0 si
 * la table n'a pas de motif pour `key`. `sun` : position du Soleil (m, repère terrestre). */
double ge_antenna_satellite_variation(const ge_antenna_model *a, ge_ant_key key, const double sat[3],
                                      const double rcv[3], const double sun[3]);
/* Chaque bande de l'antenne qui a un décalage a aussi sa variation. Sinon, corriger une bande et pas l'autre
 * serait amplifié par l'élimination de l'ionosphère. */
bool ge_antenna_satellite_variation_complete(const ge_antenna_model *a);

#endif
