/*
 * Atmosphère régionale PPP-RTK (port de crates/gnss-engine/src/atmo.rs) : extraction de
 * l'ionosphère oblique et du ZWD d'une base, modèle régional (VTEC plan en latitude/longitude,
 * ZWD interpolé), contraintes pour un filtre PPP (`IonoModel`), message VTEC en harmoniques
 * sphériques et modèle lu dans un magasin SSR.
 */
#ifndef GE_ATMO_H
#define GE_ATMO_H

#include "gnss_engine/ge_ppp.h"
#include "gnss_engine/ge_ssr.h"

#define GE_H_IONO_KM 450.0
#define GE_ZWD_SCALE_HEIGHT_M 2000.0
#define GE_ZWD_NODE_SIGMA_MAX 0.03

typedef struct {
    gc_sat sat;
    double az, el, lat_pp, lon_pp, mf, stec_tecu, sigma_tecu;
} ge_slant_iono;

typedef struct {
    ge_string station;
    ge_geodetic pos;
    ge_epoch t;
    double zhd, zwd, zwd_sigma;
    ge_slant_iono *slants;
    size_t n_slants;
} ge_station_atmo;

void ge_station_atmo_free(ge_station_atmo *s);
/* `extract(station, ppp, sol)`. */
[[nodiscard]] int ge_atmo_extract(const char *station, size_t n, const ge_ppp *ppp, const ge_ppp_solution *sol,
                                  ge_station_atmo *out);

typedef struct {
    ge_string station;
    gc_constellation sys;
    double bias;
} ge_station_bias;

typedef struct {
    double lat, lon, h, zwd, sigma;
} ge_zwd_node;

typedef struct {
    ge_epoch t;
    double lat0, lon0;
    double a[4];
    double sigma_vtec;
    double cov_diag[4];
    ge_station_bias *station_bias;
    size_t n_station_bias;
    ge_zwd_node *zwd_nodes;
    size_t n_zwd_nodes;
    double h0;
    size_t n_obs;
    bool zwd_constraint;
} ge_regional_model;

void ge_regional_model_free(ge_regional_model *m);
/* `fit(stations, sigma_bias_tecu)` : GC_OK, GC_NONE, GC_ERR_NOMEM ; GC_ERR_ARG si
 * sigma_bias_tecu < 0 ou NaN (`clamp` panique en Rust). */
[[nodiscard]] int ge_atmo_fit(const ge_station_atmo *st, size_t n, double sigma_bias_tecu, ge_regional_model *out);
double ge_regional_vtec_at(const ge_regional_model *m, double lat, double lon);
double ge_regional_sigma_at(const ge_regional_model *m, double lat, double lon);
[[nodiscard]] int ge_regional_zwd_at(const ge_regional_model *m, double lat, double lon, double h, double *out);
/* `IonoModel` du modèle régional, et `Unbiased` (même comportement). */
ge_iono_model ge_regional_iono_model(const ge_regional_model *m);
/* `to_vtec(model, degree, half_span_deg)` : couches allouées (gc_vtec, à libérer par
 * ge_vtec_free). */
[[nodiscard]] int ge_atmo_to_vtec(const ge_regional_model *m, uint8_t degree, double half_span_deg, gc_vtec *out);
void ge_vtec_free(gc_vtec *v);
/* `to_message(model, cfg, iod_ssr)` (corps alloué : gc_ssr_message_free). */
[[nodiscard]] int ge_atmo_to_message(const ge_regional_model *m, const ge_combine_config *cfg, uint8_t iod_ssr,
                                     gc_ssr_message *out);

/* `SsrVtec { store, max_age_s }`. */
typedef struct {
    const ge_ssr_store *store;
    double max_age_s;
} ge_ssr_vtec;
ge_iono_model ge_ssr_vtec_model(const ge_ssr_vtec *v);

#endif
