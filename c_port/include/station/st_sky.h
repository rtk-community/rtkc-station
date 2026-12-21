/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/sky.rs : le ciel vu par l'antenne (azimut, élévation, C/N0) calculé
 * depuis le flux RTCM (Feeder de gnss-engine), et le contrôle autonome (SPP toutes les 30 s,
 * médiane ENU par rapport à la position déclarée). */
#ifndef ST_SKY_H
#define ST_SKY_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_stream.h"
#include "station/st_state.h"

#define ST_SKY_KEEP_MS 10000

typedef struct {
    gc_sat sat;
    char sat_s[8], sys_s[4];
    bool has_az, has_el;
    double az, el;
    st_cnr *cnr; /* possédé ; `sig` pointe dans sigs */
    char (*sigs)[12];
    size_t n_cnr;
    int64_t t;
} st_sky_entry;

typedef struct {
    ge_feeder feeder;
    bool has_declared, has_receiver;
    double declared[3], receiver[3];
    ge_geodetic declared_g, receiver_g;
    st_sky_entry *sats;
    size_t n_sats, cap_sats;
    st_auto_window autonomous;
    bool has_last_epoch;
    double last_epoch;
    bool has_session;
    size_t session_input;
    uint64_t session_conn;
    bool has_msm_station_id;
    uint16_t msm_station_id;
    bool mixed_station_ids;
    st_sat_view *view_buf; /* vue rendue par st_sky_view (valable jusqu'au prochain appel) */
    size_t cap_view;
} st_sky;

void st_sky_new(st_sky *s, const double *declared_ecef /* nullptr : None */);
void st_sky_free(st_sky *s);
/* `push(frame, now_ms)` : trame RTCM complète (raw). Faux si mémoire épuisée. */
[[nodiscard]] bool st_sky_push(st_sky *s, const uint8_t *raw, size_t n, int64_t now_ms);
bool st_sky_autonomous_view(st_sky *s, int64_t now_ms, st_auto_view *out);
void st_sky_reset_source(st_sky *s);
bool st_sky_begin_source(st_sky *s, size_t input, uint64_t connection);
/* Satellites vus dans les dix dernières secondes, triés (tableau interne). */
[[nodiscard]] bool st_sky_view(st_sky *s, int64_t now_ms, const st_sat_view **out, size_t *n);
/* "declared", "receiver" ou nullptr. */
const char *st_sky_position_source(const st_sky *s);
bool st_sky_mixed_station_ids(const st_sky *s);

#endif
