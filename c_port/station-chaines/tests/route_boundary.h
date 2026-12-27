/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ROUTE_BOUNDARY_H
#define ROUTE_BOUNDARY_H
#include "gc_test/harness.h"
#include "route_replay.h"

/* Oracle du banc : garder la dernière observation brute par entrée.
 * Relire son bit DF393 directement à la réception de la suivante. */
typedef struct {
    uint64_t session;
    uint8_t payload[7];
    bool valid;
} prior_obs;
static prior_obs *prior;

static void model_begin(size_t count)
{
    prior = case_alloc(count * sizeof *prior);
    for (size_t i = 0; i < count; i++) prior[i] = (prior_obs){0};
}

static bool model_start(size_t rank, uint64_t session, const uint8_t *pl, size_t n, uint16_t t)
{
    if (!st_is_observation(t)) return false;
    prior_obs old = prior[rank];
    gc_msm_header h;
    if (n < 7 || gc_decode_msm_header(pl, n, &h) != GC_OK) {
        prior[rank] = (prior_obs){0};
        return false;
    }
    prior[rank] = (prior_obs){.session = session, .valid = true};
    for (size_t i = 0; i < 7; i++) prior[rank].payload[i] = pl[i];
    return old.valid && old.session == session && !(old.payload[6] & 2) &&
           (old.payload[1] & 15) == (pl[1] & 15) && old.payload[2] == pl[2];
}
#endif
