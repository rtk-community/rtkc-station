/* SPDX-License-Identifier: MIT
 * Port C23 du compresseur deflate de miniz_oxide 0.9.1 et de sa conduite par flate2 1.1.11 :
 * mention de droits et licence dans g_mz_deflate.c (THIRD_PARTY.md, « à remplacer »). */
#ifndef G_MZ_DEFLATE_H
#define G_MZ_DEFLATE_H

#include <stddef.h>
#include <stdint.h>

/* Octets de `flate2::write::DeflateEncoder::new(Vec::new(), Compression::new(level))`, puis
 * `write_all(data)` et `finish()` (deflate brut, sans en-tête zlib), au bit près. Rend un tampon
 * alloué (free), sa longueur dans *n ; nullptr si la mémoire manque. */
uint8_t *g_mz_deflate(const uint8_t *data, size_t len, unsigned level, size_t *n);

#endif
