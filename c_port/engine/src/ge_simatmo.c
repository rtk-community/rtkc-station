/* Atmosphère commune d'un réseau simulé : port de crates/gnss-engine/src/simatmo.rs. */
#include "gnss_engine/ge_simatmo.h"

#include <math.h>

#include "ge_rsx.h"

#define P0_HPA 1013.25

void ge_iono_field_default(ge_iono_field *f)
{
    *f = (ge_iono_field){0};
    f->shell_km = 450.0;
    f->vtec_tecu = 15.0;
    f->grad_east = 0.5;
    f->grad_north = -1.0;
    f->drift_tecu_h = 1.0;
    f->rays = GE_IONO_RAYS_SHELL;
}

void ge_tropo_field_default(ge_tropo_field *f)
{
    *f = (ge_tropo_field){0};
    f->zwd_m = 0.12;
    f->grad_east = 0.005;
    f->grad_north = 0.003;
    f->zwd_amplitude = 0.02;
    f->zwd_period_s = 21600.0;
    f->wet_scale_height_m = 2000.0;
}

ge_atmosphere ge_atmosphere_new(ge_geodetic origin, ge_epoch t0)
{
    ge_atmosphere a;
    a.origin = origin;
    a.t0 = t0;
    ge_iono_field_default(&a.iono);
    ge_tropo_field_default(&a.tropo);
    return a;
}

void ge_atmosphere_plane_km(const ge_atmosphere *a, double lat, double lon, double *east, double *north)
{
    double dlon = ge_rem_euclid_f(lon - a->origin.lon + GE_PI, GE_TAU) - GE_PI;
    *east = GE_PLANE_RADIUS_KM * cos(a->origin.lat) * dlon;
    *north = GE_PLANE_RADIUS_KM * (lat - a->origin.lat);
}

ge_geodetic ge_atmosphere_geodetic_at(const ge_atmosphere *a, double east_km, double north_km, double h)
{
    return (ge_geodetic){a->origin.lat + north_km / GE_PLANE_RADIUS_KM,
                         a->origin.lon + east_km / (GE_PLANE_RADIUS_KM * cos(a->origin.lat)), h};
}

double ge_atmosphere_vtec(const ge_atmosphere *a, ge_epoch t, double east_km, double north_km)
{
    const ge_iono_field *f = &a->iono;
    double dt = ge_epoch_diff(t, a->t0);
    double v = f->vtec_tecu + (f->grad_east * east_km + f->grad_north * north_km) / 100.0 + f->drift_tecu_h * dt / 3600.0;
    if (f->has_bump) {
        const ge_iono_bump *b = &f->bump;
        double de = east_km - (b->east_km + b->speed_east_kmh * dt / 3600.0);
        double dn = north_km - (b->north_km + b->speed_north_kmh * dt / 3600.0);
        double r2 = b->radius_km * b->radius_km;
        if (r2 > 0.0) v += b->amplitude_tecu * exp(-(de * de + dn * dn) / (2.0 * r2));
    }
    if (f->has_wave) {
        const ge_iono_wave *w = &f->wave;
        if (w->wavelength_km > 0.0 && w->period_s > 0.0) {
            double az = ge_rad(w->azimuth_deg);
            double s = sin(az), c = cos(az);
            double along = east_km * s + north_km * c;
            v += w->amplitude_tecu * sin(GE_TAU * (along / w->wavelength_km - dt / w->period_s));
        }
    }
    return v;
}

ge_iono_sample ge_atmosphere_iono(const ge_atmosphere *a, ge_epoch t, const ge_geodetic *rcv, double az, double el,
                                  const double sat_ecef[3])
{
    double e, n, mapping;
    if (a->iono.rays == GE_IONO_RAYS_SHELL) {
        double lat_pp, lon_pp;
        ge_pierce_point(rcv, az, el, a->iono.shell_km, &lat_pp, &lon_pp, &mapping);
        ge_atmosphere_plane_km(a, lat_pp, lon_pp, &e, &n);
    } else {
        const ge_geodetic *o = &a->origin;
        double oe[3], az0, el0, lat_pp, lon_pp, e0, n0, er, nr;
        ge_geodetic_to_ecef(*o, oe);
        ge_azimuth_elevation(o, oe, sat_ecef, &az0, &el0);
        ge_pierce_point(o, az0, el0, a->iono.shell_km, &lat_pp, &lon_pp, &mapping);
        ge_atmosphere_plane_km(a, lat_pp, lon_pp, &e0, &n0);
        ge_atmosphere_plane_km(a, rcv->lat, rcv->lon, &er, &nr);
        e = e0 + er;
        n = n0 + nr;
    }
    double vtec = ge_atmosphere_vtec(a, t, e, n);
    return (ge_iono_sample){vtec * mapping, vtec, mapping, e, n};
}

double ge_atmosphere_zwd_reference(const ge_atmosphere *a, ge_epoch t, double east_km, double north_km)
{
    const ge_tropo_field *f = &a->tropo;
    double z = f->zwd_m + (f->grad_east * east_km + f->grad_north * north_km) / 100.0;
    if (f->zwd_period_s > 0.0) z += f->zwd_amplitude * sin(GE_TAU * ge_epoch_diff(t, a->t0) / f->zwd_period_s);
    return z;
}

double ge_atmosphere_wet_height_factor(const ge_atmosphere *a, double h)
{
    double scale = a->tropo.wet_scale_height_m;
    if (scale > 0.0) return exp(-(h - a->origin.h) / scale);
    return 1.0;
}

void ge_atmosphere_zenith(const ge_atmosphere *a, ge_epoch t, const ge_geodetic *rcv, double *zhd, double *zwd)
{
    const ge_tropo_field *f = &a->tropo;
    double e, n;
    ge_atmosphere_plane_km(a, rcv->lat, rcv->lon, &e, &n);
    double dp = f->pressure_hpa + (f->pressure_east * e + f->pressure_north * n) / 100.0;
    double h0;
    ge_saastamoinen_zenith(rcv, 0.7, &h0, nullptr);
    if (zhd) *zhd = h0 * (1.0 + dp / P0_HPA);
    if (zwd) *zwd = ge_atmosphere_zwd_reference(a, t, e, n) * ge_atmosphere_wet_height_factor(a, rcv->h);
}

double ge_atmosphere_tropo_gradient(const ge_atmosphere *a, double az, double el)
{
    const ge_tropo_field *f = &a->tropo;
    if (f->gradient_north_m == 0.0 && f->gradient_east_m == 0.0) return 0.0;
    return ge_gradient_mapping(el) * (f->gradient_north_m * cos(az) + f->gradient_east_m * sin(az));
}

double ge_atmosphere_tropo(const ge_atmosphere *a, ge_epoch t, const ge_geodetic *rcv, double az, double el,
                           double doy)
{
    double zhd, zwd, mh, mw;
    ge_atmosphere_zenith(a, t, rcv, &zhd, &zwd);
    ge_niell_mapping(rcv, el, doy, &mh, &mw);
    return zhd * mh + zwd * mw + ge_atmosphere_tropo_gradient(a, az, el);
}
