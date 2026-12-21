/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires du programme d'essai du moteur des chaînes. */
#include "gc_test/harness.h"
#include "station/st_config.h"

/* Essais de parité : l'oracle Rust applique encore les limites simple/pro et l'ajout automatique
 * des récepteurs (écart voulu du 16/12/2026 : docs/migration-c/ecarts-station-tout-pro.md). Les
 * essais propres au C (c_*) remettent le comportement de production le temps de leur contrôle. */
__attribute__((constructor)) static void st_essai_mode_herite(void) { st_mode_herite_set(true); }

extern const handler_t CHAINES_HANDLERS[];
extern const handler_t RX_HANDLERS[];

const handler_t *const HANDLER_SETS[] = {CHAINES_HANDLERS, RX_HANDLERS, nullptr};
