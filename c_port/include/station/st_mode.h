/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/mode.rs : chargement de `station.toml` au démarrage sans le réécrire
 * (lecture extérieure bornée), mode effectif (simple/pro) et mémoire de l'édition d'origine
 * (`mode-transition/legacy-edition`, secret créé une fois). */
#ifndef ST_MODE_H
#define ST_MODE_H

#include "station/st_config.h"
#include "station/st_valid.h"

/* `Mode::code`. */
const char *st_mode_code(st_mode m);
/* `remember_edition(base, edition)` : 0, ou -1 et err (`edition_mode` : Station → simple). */
int st_mode_remember_edition(const char *base, st_mode edition_mode, ge_ds *err);
/* `load(path, base, edition)` : ST_VALID_OK et *out, ST_VALID_ERR (err), ou ST_VALID_TRANCHE2
 * (sections [hub]/[backup]/[notify]/[snmp] présentes : validation de la tranche 2). */
[[nodiscard]] st_valid st_mode_load(const char *path, const char *base, st_mode edition_mode, st_config *out,
                                    ge_ds *err);

#endif
