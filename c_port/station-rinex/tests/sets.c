/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires du programme d'essai de la tranche 2 (rinex en réseau, boucles, déclaration). */
#include "gc_test/harness.h"

extern const handler_t RUN_HANDLERS[];
extern const handler_t LOOP_HANDLERS[];
extern const handler_t DECLARE_HANDLERS[];

const handler_t *const HANDLER_SETS[] = {RUN_HANDLERS, LOOP_HANDLERS, DECLARE_HANDLERS, nullptr};
