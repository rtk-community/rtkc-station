/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/setup.rs (lot A, tranche 2, point 4), parties servies par la station
 * en service : code de mise en route (forme comparée, tirage), moyenne de position (Welford). */
#ifndef ST_SETUP_H
#define ST_SETUP_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* `Accum` : moyenne et covariance ECEF tenues au fil de l'eau. */
typedef struct {
    uint64_t n;
    double mean[3];
    double m2[3][3];
} st_accum;

void st_accum_push(st_accum *a, const double p[3]);
/* `result()` : faux si vide ; sinon lat, lon (degrés), h et écarts types est, nord, haut. */
bool st_accum_result(const st_accum *a, double llh[3], double std_enu[3]);

/* `normalize_code(s)` : majuscules ASCII, sans tiret ni espace (U+0020), ajouté à d. */
void st_setup_normalize_code(ge_ds *d, const char *s, size_t n);
/* `new_setup_code()` : « ABCDE-FGHJK » (alphabet sans I, O, 0, 1 ; tirage RAND_bytes). Faux si
 * le tirage échoue. out : 12 octets au moins. */
[[nodiscard]] bool st_setup_new_code(char out[12]);

#endif
