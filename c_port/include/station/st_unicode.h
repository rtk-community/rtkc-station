/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Propriétés Unicode de Rust utiles au port de station-core : `char::to_uppercase`,
 * `to_lowercase`, `is_alphabetic`, `is_numeric`, `is_alphanumeric`, et `str::to_uppercase` /
 * `to_lowercase` (sans le sigma final de `to_lowercase`). Tables tirées de la bibliothèque
 * standard de Rust (station/src/st_unicode_tables.h), vérifiées sur tous les points de code par
 * le corpus. */
#ifndef ST_UNICODE_H
#define ST_UNICODE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* Nombre de points de code écrits dans out[3] (1 à 3). */
size_t st_char_upper(uint32_t cp, uint32_t out[3]);
size_t st_char_lower(uint32_t cp, uint32_t out[3]);
bool st_is_alphabetic(uint32_t cp);
bool st_is_numeric(uint32_t cp);
bool st_is_alphanumeric(uint32_t cp);
/* `str::to_uppercase` (un octet hors UTF-8 valide est recopié tel quel). */
void st_str_upper(ge_ds *d, const char *s, size_t n);
/* `str::to_lowercase` sans la règle du sigma final (Σ en fin de mot) : chaque caractère par
 * `char::to_lowercase`. */
void st_str_lower_simple(ge_ds *d, const char *s, size_t n);

#endif
