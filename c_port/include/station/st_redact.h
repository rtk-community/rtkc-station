/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag/redact.rs (masquage des secrets du diagnostic) et de la partie
 * pure de system.rs qu'il appelle (`system::redact` : codes `ABCDE-FGHJK`). Entrées et sorties
 * en UTF-8 valide (`&str`). Les chaînes rendues (terminées par un NUL, longueur dans *out_n si
 * non NULL) sont à libérer par free(). */
#ifndef ST_REDACT_H
#define ST_REDACT_H

#include <stddef.h>

#include "station/st_json.h"

#define ST_REDACT_MASK "•••"

/* `system::redact`. */
[[nodiscard]] char *st_system_redact(const char *s, size_t n, size_t *out_n);
/* `diag::redact::text`. */
[[nodiscard]] char *st_redact_text(const char *s, size_t n, size_t *out_n);
/* `diag::redact::json` (sur place) ; faux si mémoire épuisée. */
[[nodiscard]] bool st_redact_json(sj *v);
/* `secret_name` (privée en Rust). */
bool st_redact_secret_name(const char *name, size_t n);

#endif
