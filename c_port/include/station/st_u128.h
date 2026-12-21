/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Entier non signé de 128 bits fait de deux entiers de 64 bits, pour les cibles 32 bits (armv7)
 * où `unsigned __int128` n'existe pas. Seules les opérations dont la Station a besoin (lecture TOML,
 * réglages, `Duration::from_secs_f64`) ; chacune rend exactement ce que rendait le calcul sur
 * `unsigned __int128` (essai : station/tests/c_u128.c, comparé à `__int128` là où il existe). */
#ifndef ST_U128_H
#define ST_U128_H

#include <math.h>
#include <stdckdint.h>
#include <stdint.h>

typedef struct {
    uint64_t hi, lo;
} st_u128;

static inline st_u128 st_u128_of(uint64_t v)
{
    return (st_u128){0, v};
}

/* 2^k, k < 128 */
static inline st_u128 st_u128_pow2(unsigned k)
{
    return k < 64 ? (st_u128){0, (uint64_t)1 << k} : (st_u128){(uint64_t)1 << (k - 64), 0};
}

static inline st_u128 st_u128_max(void)
{
    return (st_u128){UINT64_MAX, UINT64_MAX};
}

/* -1, 0 ou 1 */
static inline int st_u128_cmp(st_u128 a, st_u128 b)
{
    if (a.hi != b.hi) return a.hi < b.hi ? -1 : 1;
    if (a.lo != b.lo) return a.lo < b.lo ? -1 : 1;
    return 0;
}

static inline bool st_u128_eq(st_u128 a, st_u128 b)
{
    return a.hi == b.hi && a.lo == b.lo;
}

/* Produit complet de deux entiers de 64 bits (par moitiés de 32 bits). */
static inline st_u128 st_u128_mul64(uint64_t a, uint64_t b)
{
    const uint64_t M = 0xffffffffu;
    uint64_t a0 = a & M, a1 = a >> 32, b0 = b & M, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & M) + (p10 & M); /* < 3 × 2^32 */
    return (st_u128){p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32), (mid << 32) | (p00 & M)};
}

/* *out = a × b ; vrai si le résultat dépasse 128 bits (comme ckd_mul), *out alors indéfini. */
static inline bool st_u128_ckd_mul(st_u128 *out, st_u128 a, uint64_t b)
{
    st_u128 lo = st_u128_mul64(a.lo, b), hi = st_u128_mul64(a.hi, b);
    uint64_t h;
    bool c = ckd_add(&h, hi.lo, lo.hi);
    *out = (st_u128){h, lo.lo};
    return c || hi.hi != 0;
}

/* *out = a + b ; vrai si le résultat dépasse 128 bits (comme ckd_add). */
static inline bool st_u128_ckd_add(st_u128 *out, st_u128 a, uint64_t b)
{
    uint64_t lo, hi;
    bool c = ckd_add(&lo, a.lo, b);
    bool over = ckd_add(&hi, a.hi, (uint64_t)c);
    *out = (st_u128){hi, lo};
    return over;
}

/* a − b, modulo 2^128 */
static inline st_u128 st_u128_sub(st_u128 a, st_u128 b)
{
    return (st_u128){a.hi - b.hi - (a.lo < b.lo), a.lo - b.lo};
}

/* a << k et a >> k, k < 128 */
static inline st_u128 st_u128_shl(st_u128 a, unsigned k)
{
    if (k == 0) return a;
    if (k >= 64) return (st_u128){a.lo << (k - 64), 0};
    return (st_u128){(a.hi << k) | (a.lo >> (64 - k)), a.lo << k};
}
static inline st_u128 st_u128_shr(st_u128 a, unsigned k)
{
    if (k == 0) return a;
    if (k >= 64) return (st_u128){0, a.hi >> (k - 64)};
    return (st_u128){a.hi >> k, (a.lo >> k) | (a.hi << (64 - k))};
}

/* a / d (quotient entier), d non nul et < 2^32 : division par mots de 32 bits. */
static inline st_u128 st_u128_div_u32(st_u128 a, uint32_t d)
{
    const uint64_t w[4] = {a.hi >> 32, a.hi & 0xffffffffu, a.lo >> 32, a.lo & 0xffffffffu};
    uint64_t q[4], r = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t x = (r << 32) | w[i]; /* r < d < 2^32 */
        q[i] = x / d;
        r = x % d;
    }
    return (st_u128){(q[0] << 32) | q[1], (q[2] << 32) | q[3]};
}

/* (double)a, arrondi au plus près (pair en cas d'égalité) comme la conversion de
 * `unsigned __int128` : les 64 bits de tête, plus un bit « collant » si un bit plus bas est à 1
 * (il se trouve sous le bit d'arrondi du double, 53 bits sur 64), puis mise à l'échelle exacte. */
static inline double st_u128_to_double(st_u128 a)
{
    if (a.hi == 0) return (double)a.lo;
    unsigned n = 64; /* nombre de bits de a.hi */
    while (!(a.hi >> (n - 1))) n--;
    uint64_t m, perdu;
    if (n == 64) {
        m = a.hi;
        perdu = a.lo;
    } else {
        m = (a.hi << (64 - n)) | (a.lo >> n);
        perdu = a.lo & (((uint64_t)1 << n) - 1);
    }
    if (perdu) m |= 1;
    return ldexp((double)m, (int)n);
}

#endif
