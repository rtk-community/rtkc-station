/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outils internes du port de station-core (lot A, tranche 1) : chaînes possédées, format,
 * lecture bornée d'un petit fichier. */
#ifndef ST_UTIL_H
#define ST_UTIL_H

#include <stddef.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

char *st_strdup(const char *s);
char *st_strndup(const char *s, size_t n);
/* Rend la chaîne de d (possédée par l'appelant ; "" si vide) et remet d à zéro ; nullptr si
 * mémoire épuisée. */
char *st_ds_take(ge_ds *d);
/* Ajout formaté (printf). */
[[gnu::format(printf, 2, 3)]] void st_ds_printf(ge_ds *d, const char *fmt, ...);
/* Fichier entier (au plus `limit` octets ; nullptr au-delà, si absent ou illisible), terminé
 * par un NUL ; *n = longueur (facultatif). */
char *st_read_small(const char *path, size_t limit, size_t *n);
/* `s.contains(lit)` sur une tranche. */
bool st_sv_contains(ge_sv s, const char *lit);
/* `{}` d'un u64 / i64. */
void st_ds_u(ge_ds *d, unsigned long long v);
void st_ds_i(ge_ds *d, long long v);

#endif
