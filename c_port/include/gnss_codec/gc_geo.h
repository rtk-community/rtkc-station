/* Conversions géodésiques WGS84/GRS80 et distances. Port de `geo.rs`. */
#ifndef GC_GEO_H
#define GC_GEO_H

#include "gc_common.h"

typedef struct {
    double x, y, z;
} gc_ecef;

typedef struct {
    /* Degrés, degrés, mètres (hauteur ellipsoïdale). */
    double lat, lon, h;
} gc_llh;

gc_llh gc_ecef_to_llh(gc_ecef p);
gc_ecef gc_llh_to_ecef(gc_llh p);
/* Distance 3D (m). */
double gc_ecef_distance(gc_ecef a, gc_ecef b);
/* Écart Est/Nord/Haut (m) de b par rapport à a. */
void gc_enu_delta(gc_ecef a, gc_ecef b, double *e, double *n, double *u);
/* Distance orthodromique (km). */
double gc_haversine_km(double lat1, double lon1, double lat2, double lon2);

/* `f64::to_degrees` / `to_radians` (mêmes constantes que la bibliothèque Rust). */
double gc_to_degrees(double x);
double gc_to_radians(double x);

#endif
