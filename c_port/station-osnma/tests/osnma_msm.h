/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Fabricant de messages RTCM MSM (Galileo, MSM1 à MSM7) INVENTÉS, pour les essais du blocage OSNMA : les
 * valeurs sont une fonction de (niveau, champ, satellite, signal), jamais des mesures. Ce code est
 * indépendant de celui qui est testé (station/src/st_osnma_bloc.c). */
#ifndef OSNMA_MSM_H
#define OSNMA_MSM_H

#include <stdlib.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_frame.h"

/* ---- Fabricant de MSM (indépendant du code testé) ----------------------------------------------- */
static const unsigned SATW[8][4] = {{0}, {10}, {10}, {10}, {8, 10}, {8, 4, 10, 14}, {8, 10}, {8, 4, 10, 14}};
static const unsigned NSATW[8] = {0, 1, 1, 1, 2, 4, 2, 4};
static const unsigned CELLW[8][6] = {{0}, {15}, {22, 4, 1}, {15, 22, 4, 1}, {15, 22, 4, 1, 6}, {15, 22, 4, 1, 6, 15},
                                     {20, 24, 10, 1, 10}, {20, 24, 10, 1, 10, 15}};
static const unsigned NCELLW[8] = {0, 1, 3, 4, 5, 6, 5, 6};

static inline uint64_t valeur(unsigned level, int champ, unsigned sat, unsigned sig, unsigned w)
{
    uint64_t x = (uint64_t)level * 0x9E3779B97F4A7C15ull + (uint64_t)(champ + 1) * 0xBF58476D1CE4E5B9ull +
                 (uint64_t)sat * 0x94D049BB133111EBull + (uint64_t)sig * 0x2545F4914F6CDD1Dull;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 32;
    return w >= 64 ? x : x & ((UINT64_C(1) << w) - 1);
}

static inline bool cellule(unsigned sat, unsigned sig) { return (sat * 7 + sig * 3) % 5 != 0 || sig == 2; }

/* Trame MSM `level` (type 1090 + level) pour les satellites `sats` (croissants, 1..36) et signaux `sigs`. */
static inline uint8_t *fabrique(unsigned level, const unsigned *sats, unsigned ns, const unsigned *sigs, unsigned ng, size_t *fn)
{
    uint8_t pay[GC_MAX_PAYLOAD + 8];
    gc_bitwriter w;
    gc_bw_init(&w, pay, sizeof pay);
    gc_bw_u(&w, 1090 + level, 12);
    gc_bw_u(&w, 1234, 12);
    gc_bw_u(&w, 123456, 30);
    gc_bw_u(&w, 1, 1);
    gc_bw_u(&w, 3, 3);
    gc_bw_u(&w, 0, 7);
    gc_bw_u(&w, 1, 2);
    gc_bw_u(&w, 2, 2);
    gc_bw_u(&w, 1, 1);
    gc_bw_u(&w, 5, 3);
    uint64_t sm = 0;
    for (unsigned i = 0; i < ns; i++) sm |= UINT64_C(1) << (64 - sats[i]);
    uint32_t gm = 0;
    for (unsigned j = 0; j < ng; j++) gm |= UINT32_C(1) << (32 - sigs[j]);
    gc_bw_u(&w, sm, 64);
    gc_bw_u(&w, gm, 32);
    for (unsigned i = 0; i < ns; i++)
        for (unsigned j = 0; j < ng; j++) gc_bw_bool(&w, cellule(sats[i], sigs[j]));
    for (unsigned f = 0; f < NSATW[level]; f++)
        for (unsigned i = 0; i < ns; i++) gc_bw_u(&w, valeur(level, (int)f, sats[i], 0, SATW[level][f]), SATW[level][f]);
    for (unsigned f = 0; f < NCELLW[level]; f++)
        for (unsigned i = 0; i < ns; i++)
            for (unsigned j = 0; j < ng; j++)
                if (cellule(sats[i], sigs[j]))
                    gc_bw_u(&w, valeur(level, 100 + (int)f, sats[i], sigs[j], CELLW[level][f]), CELLW[level][f]);
    size_t pn = gc_bw_len_bytes(&w);
    uint8_t *fr = malloc(pn + 6);
    gc_frame_error fe;
    if (!fr || gc_try_encode_frame(pay, pn, fr, pn + 6, fn, &fe) != GC_OK) abort();
    return fr;
}


#endif
