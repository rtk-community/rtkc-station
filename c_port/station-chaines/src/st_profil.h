/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_PROFIL_H
#define ST_PROFIL_H
#include "st_fin.h"

/* Faux signifie transmettre la trame d'origine. */
bool st_to_msm4(const uint8_t *f, size_t n, gc_frame *out);

/* Seule une époque candidate à la suppression attend sa dernière trame. */
typedef struct {
    st_fin_key last, candidate;
    gc_frame held[16];
    size_t count;
    uint64_t since;
    const void *source;
} st_rate;
typedef void (*st_rate_send)(void *, const uint8_t *, size_t, const void *);
void st_rate_feed(st_rate *r, const uint8_t *p, size_t n, uint64_t now, const void *source,
                  st_rate_send send, void *arg);
void st_rate_flush(st_rate *r, st_rate_send send, void *arg);
#endif
