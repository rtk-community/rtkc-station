/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires du programme d'essai du point 6 de la tranche 2 (pilier, system, backup,
 * agents, diag). */
#include "gc_test/harness.h"

extern const handler_t PILIER_HANDLERS[];
extern const handler_t SYSTEM_HANDLERS[];
extern const handler_t BACKUP_HANDLERS[];
extern const handler_t AGENTS_HANDLERS[];
extern const handler_t DIAG_HANDLERS[];

const handler_t *const HANDLER_SETS[] = {PILIER_HANDLERS, SYSTEM_HANDLERS, BACKUP_HANDLERS, AGENTS_HANDLERS, DIAG_HANDLERS, nullptr};
