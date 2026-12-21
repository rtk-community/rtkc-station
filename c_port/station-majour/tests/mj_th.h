/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc du point 5 de la tranche 2 (mises à jour) : scènes sur un vrai dossier et relevé
 * de l'arbre, comme oracle-station-majour/src/disque.rs. */
#ifndef MJ_TH_H
#define MJ_TH_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_json.h"
#include "../../station-miseenroute/src/sm_util.h"
#include "../../station/src/st_util.h"
#include "../../station/tests/st_th.h"

/* Contenu de l'exécutable en cours (lu une fois). */
const ge_ds *mj_exe(void);
/* Dossier de scène vide, propre au processus. */
void mj_racine(char *out, size_t cap, unsigned n);
/* Refait le script (voir disque.rs) sous root ; faux si une opération échoue. */
bool mj_scene(const char *root, const char *script, size_t n);
/* Relevé trié de l'arbre (UUID masqués). */
void mj_releve(ge_ds *d, const char *root);
/* `masque` : UUID remplacés par `*`. */
void mj_masque(ge_ds *d, const char *s, size_t n);
/* Résultat `Ok`/`Err(texte)` en jetons. */
static inline void mj_res(sb_t *out, bool ok, const ge_ds *err)
{
    sb_b(out, ok);
    if (!ok) sb_x(out, err->s ? err->s : "", err->len);
}

#endif
