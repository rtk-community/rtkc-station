/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires du programme d'essai de la tranche 2 (station-core : réseau, API, interface). */
#include "gc_test/harness.h"

extern const handler_t MONITOR_HANDLERS[];
extern const handler_t SNMP_HANDLERS[];
extern const handler_t AUTH_HANDLERS[];
extern const handler_t SERDE_HANDLERS[];
extern const handler_t NOTIFY_HANDLERS[];
extern const handler_t PIPELINE_HANDLERS[];
extern const handler_t MAIL_HANDLERS[];
extern const handler_t HUB_HANDLERS[];

const handler_t *const HANDLER_SETS[] = {MONITOR_HANDLERS, SNMP_HANDLERS, AUTH_HANDLERS, SERDE_HANDLERS, NOTIFY_HANDLERS, PIPELINE_HANDLERS, MAIL_HANDLERS, HUB_HANDLERS, nullptr};
