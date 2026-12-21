/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires du programme d'essai des points 4 et 5 de la tranche 2 (mise en route,
 * maintenance, identifiant du récepteur, reprise RTKBase, mises à jour). */
#include "gc_test/harness.h"

extern const handler_t RXLOGIN_HANDLERS[];
extern const handler_t RTKBASE_HANDLERS[];
extern const handler_t SETUP_HANDLERS[];
extern const handler_t OSUPDATE_HANDLERS[];

const handler_t *const HANDLER_SETS[] = {RXLOGIN_HANDLERS, RTKBASE_HANDLERS, SETUP_HANDLERS, OSUPDATE_HANDLERS, nullptr};
