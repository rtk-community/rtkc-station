/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Commande lancée en tâche de fond sur la boucle libevent (`tokio::process::Command::output()`
 * avec `kill_on_drop` et un délai) : sorties lues sans bloquer, processus tué au délai. */
#ifndef SM_PROC_H
#define SM_PROC_H

#include <event2/event.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

typedef struct {
    int spawn_errno; /* ≠ 0 : lancement impossible (errno d'execvp, ENOENT : absent) */
    bool timed_out;
    bool success; /* sortie normale de code 0 */
    ge_ds out, err;
} sm_proc_result;

typedef void (*sm_proc_cb)(void *arg, sm_proc_result *r);

/* Lance argv (cherché dans PATH) avec LANG=C et LC_ALL=C si `c_locale`. Le rappel reçoit le
 * résultat (sorties libérées après le rappel). Faux si rien n'a pu être préparé. */
[[nodiscard]] bool sm_proc_run(struct event_base *base, const char *const *argv, bool c_locale, int timeout_s,
                               sm_proc_cb cb, void *arg);

#endif
