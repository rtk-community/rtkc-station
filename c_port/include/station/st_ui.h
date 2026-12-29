/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Interface web servie par la Station (lot A, tranche 2) : pages et scripts de
 * crates/station-core/src/ui et la charte commune, à l'octet près, et `bibliotheques.json`
 * (crates/station-core/build.rs). Tableau engendré à la compilation par
 * station-reseau/gen_ui.py (jamais versionné). */
#ifndef ST_UI_H
#define ST_UI_H

#include <stddef.h>

#include "c_port/compat.h"

typedef struct {
    const char *name; /* station.html, station-master.html, setup.html, common.js… */
    const unsigned char *data;
    size_t len;
} st_ui_file;

extern const st_ui_file ST_UI_FILES[];

/* Vue valable jusqu’à la prochaine recherche sur ce fil (nullptr si absent). */
const st_ui_file *st_ui_find(const char *name);

#endif
