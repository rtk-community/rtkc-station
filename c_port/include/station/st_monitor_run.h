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
/* Dossier où retenir les chaînes déjà en service (C seulement), sous le dossier d'état ; sans lui, la
 * Station ne les connaît que depuis son démarrage. */
#define ST_MON_SERVICE_DIR "chaines-en-service"
[[nodiscard]] bool st_mon_service_dir(st_mon_state *s, const char *state_dir);
/* Ce que la surveillance a retenu d'une chaîne au démarrage précédent : rien (version qui ne le retenait
 * pas), muette (st_mon_pipe_muette, ou jamais vue diffuser), ou en service. Ce n'est plus changé tant qu'une
 * mise à jour attend sa confirmation : l'état d'avant la mise à jour reste lisible après une relance. */
typedef enum { ST_MON_SERVICE_INCONNU = 0, ST_MON_SERVICE_MUETTE, ST_MON_SERVICE_DIFFUSE } st_mon_service;
/* `date_ms` (nullptr permis) : instant où cet état a été noté (ms Unix), 0 si rien ne le date. */
st_mon_service st_mon_service_lire(const char *state_dir, const st_pipeline_status *p, int64_t *date_ms);
/* État du point de montage avant la mise à jour, inconnu avec les versions sans marqueur. */
st_mon_service st_mon_caster_lire(const char *state_dir, const st_pipeline_status *p, size_t i);
/* Note que cette chaîne diffuse, à cet instant. */
void st_mon_service_noter(const char *state_dir, const st_pipeline_status *p);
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
