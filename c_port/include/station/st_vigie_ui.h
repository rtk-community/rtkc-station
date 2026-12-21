/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Interface Vigie de la Station C : fichiers intégrés au programme (pages, feuille de style,
 * scripts, polices), table produite à la construction par c_port/vigie/embarquer.c depuis
 * station-reseau/vigie/ et c_port/vigie/polices/ (liste fermée : station-reseau/reseau.mk). Servis
 * par GET /vigie/{nom} (st_api.c), propre à la Station C (la Station Rust répond 404). Rien n'est
 * lu sur le disque à l'exécution, rien ne vient de crates/. */
#ifndef ST_VIGIE_UI_H
#define ST_VIGIE_UI_H

#include "../../vigie/vigie_fichiers.h"

extern const vg_fichier st_vigie_ui[];
extern const size_t st_vigie_ui_n;

#endif
