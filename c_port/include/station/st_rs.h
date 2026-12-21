/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Sémantique Rust utile au port de station-core (lot A, tranche 1) : `Duration`
 * (`from_secs_f64` arrondi au plus près, égalités au pair, sur la nanoseconde). */
#ifndef ST_RS_H
#define ST_RS_H

#include <stdint.h>

#include "c_port/compat.h"

typedef struct {
    uint64_t secs;
    uint32_t nanos; /* < 1e9 */
} st_dur;

/* `Duration::from_secs_f64` pour une valeur finie, positive ou nulle et représentable (les
 * autres font paniquer le Rust : rend faux). */
[[nodiscard]] bool st_dur_from_secs_f64(double s, st_dur *out);
/* `a + b` (faux en cas de débordement : le Rust panique). */
[[nodiscard]] bool st_dur_add(st_dur a, st_dur b, st_dur *out);
int st_dur_cmp(st_dur a, st_dur b);
double st_dur_as_secs_f64(st_dur d);

#endif
