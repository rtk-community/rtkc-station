/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/position.rs : vue de `GET /api/position` (position déclarée, repère,
 * origine, convention d'antenne, contrôle de position du hub et position qui en découle). */
#ifndef ST_POSITION_H
#define ST_POSITION_H

#include "station/st_config.h"
#include "station/st_json.h"

/* `view(cfg, status, precise)` : valeur JSON possédée (nullptr si mémoire épuisée). */
[[nodiscard]] sj *st_position_view(const st_config *cfg, const sj *status, bool precise);

#endif
