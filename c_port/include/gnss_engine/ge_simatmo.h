/*
 * Atmosphère commune d'un réseau simulé (port de crates/gnss-engine/src/simatmo.rs) : champ
 * ionosphérique (plan, dérive, bosse mobile, onde) sur une couche mince, en rayons propres
 * (`Shell`) ou parallèles (`Parallel`), et champ troposphérique (Saastamoinen + écart de
 * pression, humidité plane variable, décroissance avec la hauteur, pentes en azimut).
 * Entièrement déterministe.
 */
#ifndef GE_SIMATMO_H
#define GE_SIMATMO_H

#include "gnss_engine/ge_models.h"

#define GE_PLANE_RADIUS_KM 6371.0

typedef enum { GE_IONO_RAYS_SHELL = 0, GE_IONO_RAYS_PARALLEL } ge_iono_rays;

typedef struct {
    double amplitude_tecu, east_km, north_km, radius_km, speed_east_kmh, speed_north_kmh;
} ge_iono_bump;

typedef struct {
    double amplitude_tecu, wavelength_km, period_s, azimuth_deg;
} ge_iono_wave;

typedef struct {
    double shell_km, vtec_tecu, grad_east, grad_north, drift_tecu_h;
    bool has_bump;
    ge_iono_bump bump;
    bool has_wave;
    ge_iono_wave wave;
    ge_iono_rays rays;
} ge_iono_field;

typedef struct {
    double zwd_m, grad_east, grad_north, zwd_amplitude, zwd_period_s, wet_scale_height_m;
    double pressure_hpa, pressure_east, pressure_north, gradient_north_m, gradient_east_m;
} ge_tropo_field;

typedef struct {
    double stec, vtec, mapping, pp_east_km, pp_north_km;
} ge_iono_sample;

typedef struct {
    ge_geodetic origin;
    ge_epoch t0;
    ge_iono_field iono;
    ge_tropo_field tropo;
} ge_atmosphere;

void ge_iono_field_default(ge_iono_field *f);
void ge_tropo_field_default(ge_tropo_field *f);
/* `Atmosphere::new(origin, t0)`. */
ge_atmosphere ge_atmosphere_new(ge_geodetic origin, ge_epoch t0);
void ge_atmosphere_plane_km(const ge_atmosphere *a, double lat, double lon, double *east, double *north);
ge_geodetic ge_atmosphere_geodetic_at(const ge_atmosphere *a, double east_km, double north_km, double h);
double ge_atmosphere_vtec(const ge_atmosphere *a, ge_epoch t, double east_km, double north_km);
ge_iono_sample ge_atmosphere_iono(const ge_atmosphere *a, ge_epoch t, const ge_geodetic *rcv, double az, double el,
                                  const double sat_ecef[3]);
double ge_atmosphere_zwd_reference(const ge_atmosphere *a, ge_epoch t, double east_km, double north_km);
double ge_atmosphere_wet_height_factor(const ge_atmosphere *a, double h);
void ge_atmosphere_zenith(const ge_atmosphere *a, ge_epoch t, const ge_geodetic *rcv, double *zhd, double *zwd);
double ge_atmosphere_tropo_gradient(const ge_atmosphere *a, double az, double el);
double ge_atmosphere_tropo(const ge_atmosphere *a, ge_epoch t, const ge_geodetic *rcv, double az, double el,
                           double doy);

#endif
