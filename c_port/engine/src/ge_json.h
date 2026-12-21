/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Écriture JSON au format de serde_json 1.0.154 (en-tête interne) : chaînes échappées, nombres
 * f64 au format zmij (le plus court, `null` si non fini), clés d'objet. Extrait de ge_simnet.c
 * (lot 2d) pour être partagé avec gnss-vrs (état du moteur, contrat 22). */
#ifndef GE_JSON_H
#define GE_JSON_H

#include <stddef.h>

#include "ge_text.h"

void ge_json_str(ge_ds *d, const char *p, size_t n);
void ge_json_f64(ge_ds *d, double v);
/* `,` (sauf premier) puis `"clé":`. */
void ge_json_key(ge_ds *d, const char *k, bool first);

#endif
