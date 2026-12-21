/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/pairing.rs (lot A, tranche 2), partie sans réseau : adresse du hub
 * saisie (`normalize_address`, analyse WHATWG de la tranche 1) et adresses proposées (`hint`). La
 * demande d'appairage au hub (HTTPS, AC épinglée, codes) reste à porter. */
#ifndef ST_PAIRING_H
#define ST_PAIRING_H

#include "station/st_config.h"
#include "station/st_json.h"

#define ST_PAIR_LAST_HUB "hub-derniere-adresse.txt"

/* `normalize_address(input)` : vrai et l'adresse (« https://hôte[:port] »), faux et le message. */
[[nodiscard]] bool st_pair_normalize(const char *input, size_t n, ge_ds *out, ge_ds *err);
/* `hint(base, cfg)` : {"known": […], "last": …}. */
[[nodiscard]] sj *st_pair_hint(const char *base, const st_config *cfg);

#endif
