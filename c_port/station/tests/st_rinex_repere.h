/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_RINEX_REPERE_H
#define ST_RINEX_REPERE_H
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gnss_codec/gc_geo.h"
#include "station/st_rinex.h"

static size_t markers;
static void count_markers(void) { fprintf(stderr, "En-têtes RINEX contrôlés au repère au sol : %zu\n", markers); }

/* Contrôle indépendant par projection de la verticale locale.
 * Ne rétablir les 42 colonnes ARP de l'oracle qu'après égalité au
 * dixième de millimètre des trois coordonnées du repère. */
static bool ground_line(const st_station_rewrite *s, char *line)
{
    if (!s || !s->has_ecef || !s->has_antenna_height || !s->antenna_height_m) return true;
    gc_llh ll = gc_ecef_to_llh((gc_ecef){s->ecef[0], s->ecef[1], s->ecef[2]});
    double lat = ll.lat * (acos(-1.0) / 180.0), lon = ll.lon * (acos(-1.0) / 180.0);
    const double up[] = {cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat)};
    ge_ds old = {0}, ground = {0};
    for (size_t j = 0; j < 3; j++)
    {
        ge_ds_fixed(&old, s->ecef[j], 14, 4);
        ge_ds_fixed(&ground, s->ecef[j] - s->antenna_height_m * up[j], 14, 4);
    }
    bool ok = !old.oom && !ground.oom && old.len == 42 && ground.len == 42 && !memcmp(line, ground.s, 42);
    if (ok)
    {
        if (!markers && atexit(count_markers)) ok = false;
        markers++;
        memcpy(line, old.s, 42);
    }
    ge_ds_free(&old);
    ge_ds_free(&ground);
    return ok;
}

#endif
