/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Hatanaka (CRINEX 3) décompressé ligne à ligne, en mémoire fixe. Le décompresseur du moteur
 * (ge_crinex.h, copié du hub) travaille d'un bloc : une journée à 1 s dépasse des centaines de mégaoctets.
 * Même résultat que lui, octet pour octet (station-position/banc/extrait.py le compare). */
#ifndef SP_CRX_H
#define SP_CRX_H

#include <stddef.h>

#define SP_CRX_LIGNE 4096 /* plus longue ligne lue ou rendue */

/* Une ligne sans sa fin : 1 ; fin : 0 ; illisible : -1. */
typedef int (*sp_crx_source)(void *ctx, char *ligne, size_t cap, size_t *n);
typedef struct sp_crx sp_crx;

[[nodiscard]] sp_crx *sp_crx_new(sp_crx_source source, void *ctx);
void sp_crx_free(sp_crx *c);
/* La ligne RINEX suivante (cap au moins SP_CRX_LIGNE) : 1 ; fin : 0 ; fichier refusé : -1. */
[[nodiscard]] int sp_crx_ligne(sp_crx *c, char *ligne, size_t cap, size_t *n);

#endif
