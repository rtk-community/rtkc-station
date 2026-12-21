/* Port de `geo.rs`. Les fonctions transcendantes sont celles de la libm C, que la bibliothèque
 * standard Rust appelle aussi sous Linux : résultats identiques au bit près. */
#include "gnss_codec/gc_geo.h"

#include <math.h>

#define GC_PI 3.14159265358979323846264338327950288

static const double A = 6378137.0;
static const double F = 1.0 / 298.257223563;

static double e2(void) { return F * (2.0 - F); }

double gc_to_degrees(double x) { return x * (180.0 / GC_PI); }
double gc_to_radians(double x) { return x * (GC_PI / 180.0); }

gc_llh gc_ecef_to_llh(gc_ecef p)
{
    const double E2 = e2();
    double lon = atan2(p.y, p.x);
    double r = sqrt(p.x * p.x + p.y * p.y);
    double lat = atan2(p.z, r * (1.0 - E2));
    double h = 0.0;
    for (int k = 0; k < 10; k++) {
        double s = sin(lat);
        double n = A / sqrt(1.0 - E2 * s * s);
        h = r / cos(lat) - n;
        double new_lat = atan2(p.z, r * (1.0 - E2 * n / (n + h)));
        if (fabs(new_lat - lat) < 1e-13) {
            lat = new_lat;
            break;
        }
        lat = new_lat;
    }
    gc_llh out = {gc_to_degrees(lat), gc_to_degrees(lon), h};
    return out;
}

gc_ecef gc_llh_to_ecef(gc_llh p)
{
    const double E2 = e2();
    double lat = gc_to_radians(p.lat), lon = gc_to_radians(p.lon);
    double sl = sin(lat);
    double n = A / sqrt(1.0 - E2 * (sl * sl));
    gc_ecef out = {
        (n + p.h) * cos(lat) * cos(lon),
        (n + p.h) * cos(lat) * sin(lon),
        (n * (1.0 - E2) + p.h) * sin(lat),
    };
    return out;
}

double gc_ecef_distance(gc_ecef a, gc_ecef b)
{
    double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return sqrt(dx * dx + dy * dy + dz * dz);
}

void gc_enu_delta(gc_ecef a, gc_ecef b, double *e, double *n, double *u)
{
    gc_llh ref = gc_ecef_to_llh(a);
    double lat = gc_to_radians(ref.lat), lon = gc_to_radians(ref.lon);
    double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    double ee = -sin(lon) * dx + cos(lon) * dy;
    double nn = -sin(lat) * cos(lon) * dx - sin(lat) * sin(lon) * dy + cos(lat) * dz;
    double uu = cos(lat) * cos(lon) * dx + cos(lat) * sin(lon) * dy + sin(lat) * dz;
    if (e) *e = ee;
    if (n) *n = nn;
    if (u) *u = uu;
}

double gc_haversine_km(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = gc_to_radians(lat1), p2 = gc_to_radians(lat2);
    double dp = p2 - p1;
    double dl = gc_to_radians(lon2 - lon1);
    double s1 = sin(dp / 2.0), s2 = sin(dl / 2.0);
    double a = s1 * s1 + cos(p1) * cos(p2) * (s2 * s2);
    return 2.0 * 6371.0088 * asin(sqrt(a));
}
