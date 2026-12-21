/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/fluxhist.rs (historique des flux RTCM, toutes les 10 s) et de
 * `agents::cn0_by_band` (C/N0 moyen par bande au-dessus de 15°) : relevé d'une chaîne (`sample`,
 * fonction privée), colonnes réduites (`columns`) et rapport de qualité (`report_of`). Calculs en
 * f32 comme le Rust. La boucle tokio (`run`) et les vues globales `history`/`report` (horloge,
 * état partagé) sont à la tranche 2 ; elles ne font qu'appeler ces fonctions. */
#ifndef ST_FLUXHIST_H
#define ST_FLUXHIST_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_json.h"
#include "station/st_state.h"

#define ST_FLUX_STEP_S 10
#define ST_FLUX_KEEP 8640

typedef struct {
    uint16_t type;
    float rate;
} st_flux_type;
typedef struct {
    uint32_t ch;
    uint16_t n;
} st_flux_sats;
typedef struct {
    uint32_t ch;
    float v;
} st_flux_cn0;

typedef struct {
    int64_t t;
    float in_bps;
    bool has_latency;
    float latency_ms;
    st_flux_type *types;
    size_t n_types;
    st_flux_sats *sats;
    size_t n_sats;
    st_flux_cn0 *cn0;
    size_t n_cn0;
} st_flux_point;

void st_flux_point_free(st_flux_point *p);

typedef struct {
    uint16_t *prev_type;
    uint64_t *prev_count;
    size_t n_prev, cap_prev;
    uint64_t prev_bytes;
    int64_t prev_t;
} st_flux_chain;

void st_flux_chain_init(st_flux_chain *c);
void st_flux_chain_free(st_flux_chain *c);
/* `sample(c, p, t)` : vrai et *out (à libérer) pour Some ; faux pour None. *oom en cas d'échec
 * d'allocation. */
bool st_flux_sample(st_flux_chain *c, const st_pipeline_status *p, int64_t t, st_flux_point *out, bool *oom);

/* `cn0_by_band(sky)` : bandes (premier caractère du signal, chaîne UTF-8) triées. */
typedef struct {
    char band[8];
    double v;
} st_band_cn0;
[[nodiscard]] bool st_cn0_by_band(const st_sat_view *sky, size_t n, st_band_cn0 **out, size_t *nout);

/* `columns(points, max_points)` et `report_of(points, from, to)` : valeurs JSON possédées. */
[[nodiscard]] sj *st_flux_columns(const st_flux_point *const *pts, size_t n, size_t max_points);
[[nodiscard]] sj *st_flux_report_of(const st_flux_point *const *pts, size_t n, int64_t from, int64_t to);

#endif
