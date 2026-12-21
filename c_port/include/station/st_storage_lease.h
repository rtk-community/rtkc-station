/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de crates/storage_lease.rs (`ProducerLeases`) : baux d'écriture partagés pris au début de
 * `main` (crates/station/src/lib.rs) quand RTKC_STORAGE_LOCK_DIR et RTKC_STORAGE_DATASETS sont
 * données (anciens noms RTKC_* acceptés, avec un avertissement : docs/renommage-rtkc.md). Dossier privé (0700, à l'utilisateur effectif) ouvert
 * composant par composant sans suivre de lien ; porte `maintenance-gate.lock` tenue en partage le
 * temps d'entrer ; un verrou partagé (flock LOCK_SH) par jeu de données, gardé jusqu'à la fin du
 * processus et hérité par les fils (FD_CLOEXEC retiré), comme en Rust. Linux seulement. */
#ifndef ST_STORAGE_LEASE_H
#define ST_STORAGE_LEASE_H

#include <stddef.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* `ProducerLeases::from_environment()` sur les deux valeurs données (nullptr : variable absente ;
 * `ids_utf8` : faux si la liste n'est pas de l'UTF-8). 0 : aucun bail demandé ; 1 : baux pris
 * (gardés jusqu'à st_storage_leases_release ou la fin du processus) ; -1 : refus, texte
 * `{:?}` de l'erreur anyhow dans err. */
[[nodiscard]] int st_storage_leases_from(const char *dir, const char *ids, bool ids_utf8, ge_ds *err);
/* Même chose, valeurs lues dans l'environnement. */
[[nodiscard]] int st_storage_leases_from_environment(ge_ds *err);
/* `ProducerLeases::acquire(directory, list)` : 1, ou -1 et err. */
[[nodiscard]] int st_storage_leases_acquire(const char *dir, const char *list, ge_ds *err);
/* Vrai si fd est un bail tenu : les fils qui ferment leurs descripteurs hérités le gardent. */
bool st_storage_lease_fd(int fd);
/* Rend les baux (fin de `ProducerLeases`) ; essais seulement. */
void st_storage_leases_release(void);

#endif
