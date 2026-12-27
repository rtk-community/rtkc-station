/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_FIN_H
#define ST_FIN_H
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_msm.h"

/* Une seule trame en attente par filtre. L'identité est celle d'avant réécriture. */
enum { ST_FIN_MS = 180 };
typedef struct {
    uint16_t station;
    int64_t epoch;
    bool valid, more, day_unknown;
} st_fin_key;

bool st_fin_filter(const uint16_t *drop, size_t nd, const uint16_t *keep, size_t nk);
st_fin_key st_fin_read(const uint8_t *f, size_t n);
bool st_fin_same(st_fin_key a, st_fin_key b);
void st_fin_close(uint8_t *f, size_t n);
#endif
