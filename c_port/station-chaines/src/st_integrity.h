/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_INTEGRITY_H
#define ST_INTEGRITY_H
#include "gnss_codec/gc_station.h"
#include "station/st_route.h"
#include "station/st_json.h"

/* Récepteur sélectionné, avant toute réécriture. Aucun compteur n'intervient
 * dans le choix d'une source ni dans la décision de transmettre. */
typedef struct {
    int64_t last[GC_N_CONSTELLATIONS], start, first_offset_ms, last_offset_ms;
    bool confirmed;
    unsigned seen, series;
    uint16_t station, ref_station;
    uint8_t itrf;
    bool reference, displaced;
    double x, y, z;
    uint64_t msm, backwards, mixed, changes, frames, positions;
} st_integrity;

static_assert(sizeof(st_integrity) <= 192);

static inline void st_integrity_msm(st_integrity *v, const gc_msm_header *h)
{
    if (!gc_constellation_valid(h->constellation)) return;
    if (h->epoch.kind == GC_EPOCH_GLONASS ? h->epoch.tod_ms >= 86400000 || h->epoch.day > 6 :
        h->epoch.tow >= 604800000) {
        v->series = 0;
        return;
    }
    if (v->station != h->station_id) {
        v->series = v->seen = 0;
        v->station = h->station_id;
    }
    v->msm++;
    unsigned bit = 1u << h->constellation;
    int64_t ms = st_complete_epoch_key(&h->epoch);
    int64_t *prev = &v->last[h->constellation];
    if (v->seen & bit) {
        int64_t d = (ms - *prev + 86400000) % 86400000;
        /* Ne relever que les petits retours. Sans date, les grands sauts
         * restent ambigus. Le passage de minuit est ordinaire. */
        if (d >= 86400000 - 60000) v->backwards++;
    }
    *prev = ms;
    v->seen |= bit;
    if (!v->series) v->start = ms;
    int64_t d = (ms - v->start + 86400000) % 86400000;
    if ((v->series & ~bit) && d > 5 && d < 86400000 - 5) {
        v->mixed++;
        v->series = 0;
        v->start = ms;
    }
    v->series = h->multiple_message ? v->series | bit : 0;
}

static inline void st_integrity_position(st_integrity *v, const gc_station_position *p, int64_t now)
{
    v->positions++;
    if (!v->reference || v->ref_station != p->station_id) {
        v->reference = true;
        v->ref_station = p->station_id;
        v->itrf = p->itrf_year;
        v->x = p->x;
        v->y = p->y;
        v->z = p->z;
        v->confirmed = v->displaced = false;
        return;
    }
    if (p->itrf_year != v->itrf) v->frames++;
    v->itrf = p->itrf_year;
    double x = p->x - v->x, y = p->y - v->y, z = p->z - v->z;
    /* Deux annonces consécutives à plus de 5 cm de la référence initiale.
     * Ceci décrit les coordonnées déclarées, pas un mouvement physique. */
    bool outside = x*x + y*y + z*z > 0.05 * 0.05;
    /* Durée entre deux annonces constatées, sans extrapoler pendant un silence. */
    v->confirmed = outside && v->displaced && now >= 0 && v->first_offset_ms >= 0 &&
                   now >= v->last_offset_ms;
    if (v->confirmed) v->changes++;
    else v->first_offset_ms = now;
    v->last_offset_ms = now;
    v->displaced = outside;
}

sj *st_integrity_json(const st_router *r);
#endif
