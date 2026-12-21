/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/osupdate.rs (lot A, tranche 2, point 5) : mise à jour du système
 * d'exploitation depuis la page Système. La station dépose une demande (`<état>/os/request`) que
 * le service système exécute ; elle lit l'état et l'avancement qu'il écrit, et compte les mises
 * à jour en attente par une simulation `apt-get -s` (sans privilège, gardée dix minutes, lancée
 * en tâche de fond sur la boucle libevent). */
#ifndef ST_OSUPDATE_H
#define ST_OSUPDATE_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_json.h"
#include "../../engine/src/ge_text.h"

typedef struct {
    char *phase; /* idle, running, done, failed */
    char *action, *step, *failed_step;
    bool has_started, has_finished;
    int64_t started_unix, finished_unix;
    double pct;
    bool reboot_required;
    char **log_tail;
    size_t n_log_tail;
} st_os_progress;

void st_os_progress_free(st_os_progress *p);
/* `parse(state, progress, now)`. Faux si mémoire épuisée. */
[[nodiscard]] bool st_os_parse(const char *state, size_t sn, const char *prog, size_t pn, int64_t now, st_os_progress *p);
/* `progress(dir, now)` : fichiers state, progress, log du dossier du service, redémarrage requis. */
[[nodiscard]] bool st_os_progress_read(const char *dir, int64_t now, st_os_progress *p);
[[nodiscard]] sj *st_os_progress_json(const st_os_progress *p);
/* `parse_simulation(out)` : paires (nom, version) allouées dans *v (2 × n chaînes). */
[[nodiscard]] bool st_os_parse_simulation(const char *out, size_t n, char ***v, size_t *np);
/* `newer_kernel(running, installed)`. */
bool st_os_newer_kernel(const char *running, const char *const *installed, size_t n);
/* `status_dir(state_dir)` ajouté à d ; `helper_installed()`. */
void st_os_status_dir(ge_ds *d, const char *state_dir);
bool st_os_helper_installed(void);
/* `request(state_dir, action)` : faux et err (texte anyhow) si refusée. */
[[nodiscard]] bool st_os_request(const char *state_dir, const char *action, size_t an, ge_ds *err);
/* `pending(fresh_after)` : rappel avec le JSON (possédé, nullptr si mémoire épuisée) ; tout de
 * suite si le résultat gardé vaut encore, sinon à la fin de la simulation. */
typedef void (*st_os_pending_cb)(void *arg, sj *pending);
void st_os_pending(struct event_base *base, bool has_fresh_after, int64_t fresh_after, st_os_pending_cb cb, void *arg);

#endif
