/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Agent SNMP en marche (lot A, tranche 2) : `snmp::run` sur libevent (UDP). */
#ifndef ST_SNMP_RUN_H
#define ST_SNMP_RUN_H

#include <event2/event.h>

#include "station/st_config.h"
#include "station/st_monitor_run.h"

typedef struct st_snmp_agent st_snmp_agent;

/* Démarre l'agent (communauté lue dans son secret, relatif à `dir`) : nullptr et err (texte de
 * l'erreur que le Rust journalise, « agent SNMP : … ») s'il ne démarre pas. `mon` emprunté. */
[[nodiscard]] st_snmp_agent *st_snmp_agent_start(struct event_base *base, const st_snmp_config *cfg, const char *dir,
                                                 const char *edition, const st_mon_state *mon, ge_ds *err);
void st_snmp_agent_free(st_snmp_agent *a);

#endif
