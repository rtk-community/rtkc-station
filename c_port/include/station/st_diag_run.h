/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Tâche du diagnostic (diag.rs : `run`, `report`, `logs`, `report_text`), lot A, tranche 2,
 * point 6. Les fonctions pures sont dans st_diag.h. */
#ifndef ST_DIAG_RUN_H
#define ST_DIAG_RUN_H

#include "station/st_diag.h"
#include "station/st_monitor_run.h"
#include "station/st_shared.h"

typedef struct st_dg_task st_dg_task;
/* `run(shared, base, cfg)` sur la boucle : `dir` dossier de la configuration, `state_dir` celui
 * de l'état (diag-demarrages.json). Configuration, état partagé et surveillance empruntés. */
[[nodiscard]] st_dg_task *st_diag_start(struct event_base *base, const st_config *cfg, const char *dir,
                                        const char *state_dir, st_shared *shared, const st_mon_state *mon,
                                        int64_t started_ms);
void st_diag_stop(st_dg_task *t);
/* Propre au C (pages Vigie) : `POST /api/diagnostics/run`, bilan complet demandé au prochain pas de la
 * tâche ; faux si la tâche ne tourne pas. */
bool st_diag_request(void);
/* `GET /api/diagnostics`. */
[[nodiscard]] sj *st_diag_report(void);
/* `logs(source, n, level, q, all)` (commandes attendues sur place). */
[[nodiscard]] sj *st_diag_logs(const char *source, size_t n, const char *level, const char *q, size_t qn, bool all);
/* `report_text(cfg, system_info)` : `config` = `api::redacted(cfg)` (masqué ici par redact::json). */
[[nodiscard]] char *st_diag_report_text(const st_mon_state *mon, const sj *system_info, const sj *config, size_t *len);

#endif
