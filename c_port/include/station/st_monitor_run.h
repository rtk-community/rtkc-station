/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Surveillance en marche (lot A, tranche 2) : relevé de la machine et des chaînes toutes les
 * 10 s (`monitor::tick`), état de `GET /api/monitor` (`current`) et historique
 * (`history(minutes, max_points)`). Port de station-core/src/monitor.rs. */
#ifndef ST_MONITOR_RUN_H
#define ST_MONITOR_RUN_H

#include <stdint.h>

#include "station/st_monitor.h"
#include "station/st_state.h"

typedef struct st_mon_state st_mon_state;

[[nodiscard]] st_mon_state *st_mon_state_new(void);
void st_mon_state_free(st_mon_state *s);
/* Un pas : `now` en ms Unix, `mono_ns` horloge monotone (débits). `extra` : conditions venues
 * d'ailleurs (`pilier::conditions`), placées comme dans `conditions` (empruntées). */
void st_mon_tick(st_mon_state *s, const st_pipeline_status *pipes, size_t np, int64_t started_ms, const char *base,
                 int64_t now, uint64_t mono_ns, const st_mon_cond *extra, size_t nextra);
[[nodiscard]] sj *st_mon_current(const st_mon_state *s);
/* Événement d'horloge (C seulement) dans le journal de la surveillance (« events » de
 * /api/monitor), le journal de la page et le rapport au hub, par ex. `clock_step` (heure corrigée
 * de N s). Clé « horloge » (l'alerte « clock », heure non synchronisée, existe déjà), niveau
 * « warning » ; pas une alerte active (rien à résoudre). */
bool st_mon_clock_event(st_mon_state *s, int64_t now, const char *event, const char *message);
/* État du dernier relevé (emprunté ; hôte nullptr avant le premier), pour l'agent SNMP. */
void st_mon_view(const st_mon_state *s, const st_mon_host **host, const st_mon_pipe **pipes, size_t *np,
                 const st_mon_alerts **alerts);
[[nodiscard]] sj *st_mon_history(const st_mon_state *s, int64_t now, uint64_t minutes, size_t max_points);

#endif
