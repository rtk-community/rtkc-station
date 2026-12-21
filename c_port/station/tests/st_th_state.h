/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Relecture des structures d'état (PipelineStatus, SatView) depuis leur JSON serde, pour le banc
 * d'essai (h_state.c). Mémoire du cas courant. */
#ifndef ST_TH_STATE_H
#define ST_TH_STATE_H

#include "station/st_json.h"
#include "station/st_state.h"

void th_sky_of(const sj *a, const st_sat_view **out, size_t *n);
void th_pipe_of(const sj *j, st_pipeline_status *p);

#endif
