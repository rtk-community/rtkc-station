/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires du programme d'essai de station-core (lot A, tranche 1). */
#include "gc_test/harness.h"
#include "station/st_config.h"

/* Essais de parité : l'oracle Rust applique encore les limites simple/pro et l'ajout automatique
 * des récepteurs (écart voulu du 16/12/2026 : docs/migration-c/ecarts-station-tout-pro.md). Les
 * essais propres au C (c_*) remettent le comportement de production le temps de leur contrôle. */
__attribute__((constructor)) static void st_essai_mode_herite(void) { st_mode_herite_set(true); }

extern const handler_t BASE_HANDLERS[];
extern const handler_t TEXTE_HANDLERS[];
extern const handler_t RAPPORT_HANDLERS[];
extern const handler_t STATE_HANDLERS[];
extern const handler_t SKY_HANDLERS[];
extern const handler_t FLUX_HANDLERS[];
extern const handler_t SIGQUAL_HANDLERS[];
extern const handler_t ETATS_HANDLERS[];
extern const handler_t TOML_HANDLERS[];
extern const handler_t CONFIG_HANDLERS[];
extern const handler_t VALID_HANDLERS[];
extern const handler_t CORRECTION_HANDLERS[];
extern const handler_t RECORDS_HANDLERS[];
extern const handler_t SECRET_HANDLERS[];
extern const handler_t MODE_HANDLERS[];
extern const handler_t UBX_HANDLERS[];
extern const handler_t FILES_HANDLERS[];
extern const handler_t POSITION_HANDLERS[];
extern const handler_t GARDE_HANDLERS[];
extern const handler_t TEDIT_HANDLERS[];
extern const handler_t ADVICE_HANDLERS[];
extern const handler_t SETTINGS_HANDLERS[];
extern const handler_t URL_HANDLERS[];
extern const handler_t INTENT_HANDLERS[];
extern const handler_t KEYROT_HANDLERS[];
extern const handler_t RINEX_HANDLERS[];

const handler_t *const HANDLER_SETS[] = {BASE_HANDLERS, TEXTE_HANDLERS, RAPPORT_HANDLERS, STATE_HANDLERS, SKY_HANDLERS, FLUX_HANDLERS, SIGQUAL_HANDLERS, ETATS_HANDLERS, TOML_HANDLERS, CONFIG_HANDLERS, VALID_HANDLERS, GARDE_HANDLERS, POSITION_HANDLERS, FILES_HANDLERS, UBX_HANDLERS, MODE_HANDLERS, SECRET_HANDLERS, RECORDS_HANDLERS, CORRECTION_HANDLERS, TEDIT_HANDLERS, ADVICE_HANDLERS, SETTINGS_HANDLERS, URL_HANDLERS, INTENT_HANDLERS, KEYROT_HANDLERS, RINEX_HANDLERS, nullptr};
