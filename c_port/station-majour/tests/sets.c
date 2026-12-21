/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires du programme d'essai du point 5 de la tranche 2 (mises à jour de la Station et
 * du récepteur). */
#include "gc_test/harness.h"

extern const handler_t UPDATE_HANDLERS[];
extern const handler_t MANUALUPD_HANDLERS[];
extern const handler_t FIRMWARE_HANDLERS[];
extern const handler_t UNICORE_HANDLERS[];
extern const handler_t RXJOB_HANDLERS[];

const handler_t *const HANDLER_SETS[] = {UPDATE_HANDLERS, MANUALUPD_HANDLERS, FIRMWARE_HANDLERS, UNICORE_HANDLERS, RXJOB_HANDLERS, nullptr};
