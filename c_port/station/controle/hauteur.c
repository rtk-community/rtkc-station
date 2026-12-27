/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../src/st_rinex.c"
#include "gnss_codec/gc_geo.h"

static int check(double lat, double lon, double height, bool ecef)
{
    gc_ecef arp = gc_llh_to_ecef((gc_llh){lat, lon, 100.0});
    gc_ecef mark = gc_llh_to_ecef((gc_llh){lat, lon, 100.0 - height});
    st_station_rewrite s = {.has_llh = !ecef, .llh = {lat, lon, 100.0}, .has_ecef = ecef,
                            .ecef = {arp.x, arp.y, arp.z}, .has_antenna_height = true, .antenna_height_m = height};
    st_rinex_settings c = {.station = &s, .marker = "DEMO"};
    ge_nav_store nav;
    ge_nav_store_new(&nav);
    ge_rinex_obs_header h = {0};
    double *p = h.approx_xyz;
    bool ok = header_for(&c, &nav, &h) && h.has_approx_xyz && h.antenna_delta_hen[0] == height &&
              gc_ecef_distance(mark, (gc_ecef){p[0], p[1], p[2]}) < 0.0001;
    printf("Hauteur %.2f %s\n", height, ok ? "OK" : "ECHEC");
    ge_rinex_obs_header_free(&h);
    ge_nav_store_free(&nav);
    return ok ? 0 : 1;
}
int main(void)
{
    return check(0, 0, 2, false) + check(45, 3, 0, true) + check(-45, -120, 1.6, true);
}
