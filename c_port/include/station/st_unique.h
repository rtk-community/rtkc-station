/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Une seule Station en marche par configuration (propre au C). La garde est une adresse locale du noyau : elle
 * ne laisse aucun fichier et disparaît avec le programme, même coupé net. */
#ifndef ST_UNIQUE_H
#define ST_UNIQUE_H

/* Prend la garde de `path` (le fichier peut manquer). Au plus cinq secondes d'attente : la Station précédente
 * peut finir de s'arrêter. Rend le descripteur à garder ouvert, ou -1 ; `*deja` : une autre Station tourne avec
 * cette configuration. -1 sans `*deja` : garde impossible, la Station peut continuer sans elle. */
[[nodiscard]] int st_unique_prendre(const char *path, bool *deja);
/* Vide les demandes reçues sur la garde (à appeler quand elle est lisible). */
void st_unique_repondre(int garde);

#endif
