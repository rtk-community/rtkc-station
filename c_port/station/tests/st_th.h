/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc d'essai de station-core. */
#ifndef ST_TH_H
#define ST_TH_H

#include <string.h>

#include "gc_test/harness.h"

/* Jeton `x…` en chaîne terminée par un NUL (libérée à la fin du cas). */
static inline char *th_str(tr_t *in)
{
    size_t n;
    uint8_t *b = tr_x(in, &n);
    char *s = case_alloc(n + 1);
    if (n) memcpy(s, b, n);
    s[n] = 0;
    return s;
}

/* Jeton `x…` en tranche (libérée à la fin du cas). */
static inline const char *th_bytes(tr_t *in, size_t *n)
{
    uint8_t *b = tr_x(in, n);
    return b ? (const char *)b : "";
}

#endif
