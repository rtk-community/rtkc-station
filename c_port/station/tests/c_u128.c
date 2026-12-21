/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : entiers de 128 bits portables (st_u128.h), qui remplacent
 * `unsigned __int128` pour que la Station se construise sur armv7 (Raspberry Pi 32 bits).
 * 1. Bornes des entiers du lecteur TOML (i64 min et max, u64, i128, u128, dépassements, arrondi
 *    des conversions en flottant) : valeurs attendues écrites à la main.
 * 2. Là où le compilateur a `__int128` (machines 64 bits), chaque opération de st_u128.h est
 *    comparée au calcul natif sur des valeurs choisies (bornes, puissances de 2 ± 1) et un million
 *    de valeurs tirées au hasard (graine fixe). */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_rs.h"
#include "station/st_toml.h"
#include "station/st_u128.h"

/* Valeur de `x` dans le texte TOML `x = <t>` ; nullptr si le texte est refusé. */
static st_tv *lire(const char *t, st_tv **racine)
{
    char buf[256];
    size_t n = (size_t)snprintf(buf, sizeof buf, "x = %s\n", t);
    *racine = st_toml_parse(buf, n);
    return *racine ? (st_tv *)st_tv_get(*racine, "x") : nullptr;
}

enum { I64_OK = 1, U64_OK = 2, F64_OK = 4 };
typedef struct {
    const char *texte;
    int ok;         /* conversions qui réussissent */
    int64_t i;      /* si I64_OK */
    uint64_t u;     /* si U64_OK */
    double f;       /* si F64_OK */
} borne;

static void c_bornes(void)
{
    static const borne B[] = {
        {"0", I64_OK | U64_OK | F64_OK, 0, 0, 0.0},
        {"-0", I64_OK | U64_OK | F64_OK, 0, 0, 0.0},
        {"+0", I64_OK | U64_OK | F64_OK, 0, 0, 0.0},
        {"9223372036854775807", I64_OK | U64_OK | F64_OK, INT64_MAX, INT64_MAX, 0x1p63},
        {"-9223372036854775808", I64_OK | F64_OK, INT64_MIN, 0, -0x1p63},
        {"9223372036854775808", U64_OK | F64_OK, 0, 0x8000000000000000u, 0x1p63},
        {"-9223372036854775809", F64_OK, 0, 0, -0x1p63},
        {"18446744073709551615", U64_OK | F64_OK, 0, UINT64_MAX, 0x1p64},
        {"0xffffffffffffffff", U64_OK | F64_OK, 0, UINT64_MAX, 0x1p64},
        {"0x7fffffffffffffff", I64_OK | U64_OK | F64_OK, INT64_MAX, INT64_MAX, 0x1p63},
        {"18446744073709551616", F64_OK, 0, 0, 0x1p64},
        {"-18446744073709551615", F64_OK, 0, 0, -0x1p64},
        /* 2^64 + 2^11 : à égale distance de 2^64 et de 2^64 + 2^12, arrondi au pair */
        {"18446744073709553664", F64_OK, 0, 0, 0x1p64},
        {"18446744073709553665", F64_OK, 0, 0, 0x1p64 + 0x1p12},
        /* 2^127 + 2^74 (égalité, au pair), puis un de plus */
        {"170141183460469250621153235194464960512", F64_OK, 0, 0, 0x1p127},
        {"170141183460469250621153235194464960513", F64_OK, 0, 0, 0x1p127 + 0x1p75},
        /* i128 : min, min − 1 (refusé en flottant), max */
        {"-170141183460469231731687303715884105728", F64_OK, 0, 0, -0x1p127},
        {"-170141183460469231731687303715884105729", 0, 0, 0, 0.0},
        {"170141183460469231731687303715884105727", F64_OK, 0, 0, 0x1p127},
        /* u128 : max ; 2^128 et au-delà : hors de tout (big) */
        {"340282366920938463463374607431768211455", F64_OK, 0, 0, 0x1p128},
        {"0xffffffffffffffffffffffffffffffff", F64_OK, 0, 0, 0x1p128},
        {"340282366920938463463374607431768211456", 0, 0, 0, 0.0},
        {"340282366920938463463374607431768211465", 0, 0, 0, 0.0},
        {"0x100000000000000000000000000000000", 0, 0, 0, 0.0},
        {"0o3777777777777777777777777777777777777777777", F64_OK, 0, 0, 0x1p128},
        {"0o4000000000000000000000000000000000000000000", 0, 0, 0, 0.0},
        {"0b11111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111111",
         F64_OK, 0, 0, 0x1p128},
        {"0b100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000",
         0, 0, 0, 0.0},
        {"999999999999999999999999999999999999999999999999", 0, 0, 0, 0.0},
    };
    for (size_t k = 0; k < sizeof B / sizeof B[0]; k++) {
        st_tv *r;
        const st_tv *v = lire(B[k].texte, &r);
        if (!v) {
            C_CHECK(false, B[k].texte);
            st_tv_free(r);
            continue;
        }
        int64_t i = 0;
        uint64_t u = 0;
        double f = 0.0;
        bool oi = st_tv_as_i64(v, &i), ou = st_tv_as_u64(v, &u), of = st_tv_as_f64(v, &f);
        bool bon = oi == !!(B[k].ok & I64_OK) && ou == !!(B[k].ok & U64_OK) && of == !!(B[k].ok & F64_OK) &&
                   (!oi || i == B[k].i) && (!ou || u == B[k].u) &&
                   (!of || memcmp(&f, &B[k].f, sizeof f) == 0);
        C_CHECK(bon, B[k].texte);
        C_CHECK(st_tv_all_i64(r) == oi, "st_tv_all_i64 suit st_tv_as_i64");
        st_tv_free(r);
    }
    /* -0 : signe effacé (comme i128 / u128 en Rust) */
    st_tv *r;
    const st_tv *v = lire("-0", &r);
    C_CHECK(v && !v->neg, "-0 : pas de signe");
    st_tv_free(r);
}

/* Opérations seules, sur des valeurs écrites à la main (valables aussi sur armv7). */
static void c_ops(void)
{
    st_u128 m = st_u128_max(), r;
    C_CHECK(st_u128_ckd_add(&r, m, 1) && r.hi == 0 && r.lo == 0, "max + 1 déborde");
    C_CHECK(!st_u128_ckd_add(&r, (st_u128){0, UINT64_MAX}, 1) && r.hi == 1 && r.lo == 0, "retenue");
    C_CHECK(st_u128_ckd_mul(&r, st_u128_pow2(127), 2), "2^127 × 2 déborde");
    C_CHECK(!st_u128_ckd_mul(&r, (st_u128){0, UINT64_MAX}, UINT64_MAX) && r.hi == UINT64_MAX - 1 && r.lo == 1,
            "(2^64 − 1)^2");
    C_CHECK(st_u128_ckd_mul(&r, (st_u128){1, 0}, 0x8000000000000000u) == false && r.hi == 0x8000000000000000u,
            "2^64 × 2^63");
    C_CHECK(!st_u128_ckd_mul(&r, (st_u128){1, 1}, UINT64_MAX) && st_u128_eq(r, m), "(2^64 + 1)(2^64 − 1) = 2^128 − 1");
    C_CHECK(st_u128_ckd_mul(&r, (st_u128){1, 2}, UINT64_MAX), "(2^64 + 2)(2^64 − 1) déborde");
    r = st_u128_div_u32((st_u128){UINT64_MAX, UINT64_MAX}, 1000000000u);
    C_CHECK(r.hi == 18446744073u && r.lo == 13088917067439035463u, "(2^128 − 1) / 10^9");
    C_CHECK(st_u128_to_double(m) == 0x1p128 && st_u128_to_double(st_u128_pow2(64)) == 0x1p64, "en flottant");
    C_CHECK(st_u128_cmp(st_u128_pow2(64), (st_u128){0, UINT64_MAX}) > 0 && st_u128_cmp(m, m) == 0, "comparaison");
    st_u128 s = st_u128_sub(st_u128_of(0), st_u128_of(1));
    C_CHECK(st_u128_eq(s, m), "0 − 1 modulo 2^128");
    /* Duration::from_secs_f64 : plus grande fraction (p proche de 2^83) */
    st_dur d;
    C_CHECK(st_dur_from_secs_f64(0x1.fffffffffffffp-1, &d) && d.secs == 1 && d.nanos == 0, "1 − 2^-53");
    C_CHECK(st_dur_from_secs_f64(0x1p-30, &d) && d.secs == 0 && d.nanos == 1, "2^-30 s -> 1 ns");
    C_CHECK(st_dur_from_secs_f64(0x1.fffffffffffffp+63, &d) && d.secs == 0xfffffffffffff800u && d.nanos == 0,
            "plus grand double < 2^64");
}

#ifdef __SIZEOF_INT128__
__extension__ typedef unsigned __int128 natif;

static natif vers_natif(st_u128 a)
{
    return ((natif)a.hi << 64) | a.lo;
}
static bool egal(st_u128 a, natif b)
{
    return a.hi == (uint64_t)(b >> 64) && a.lo == (uint64_t)b;
}
static uint64_t g_x = 0x9e3779b97f4a7c15u;
static uint64_t alea(void)
{
    /* xorshift64*, graine fixe */
    g_x ^= g_x >> 12;
    g_x ^= g_x << 25;
    g_x ^= g_x >> 27;
    return g_x * 0x2545f4914f6cdd1du;
}
static uint64_t mot(void)
{
    static const uint64_t S[] = {0, 1, 2, 3, 9, 10, 16, 1000000000u, 0x7fffffffffffffffu, 0x8000000000000000u,
                                 0xfffffffffffffffeu, UINT64_MAX, 0xffffffffu, 0x100000000u, 0x1fffffffffffffu,
                                 0x20000000000000u, 0x20000000000001u};
    uint64_t t = alea();
    switch (t & 7) {
    case 0:
        return S[(t >> 3) % (sizeof S / sizeof S[0])];
    case 1:
        return alea() >> (t >> 3) % 64;
    case 2: {
        uint64_t p = (uint64_t)1 << ((t >> 3) % 64);
        return (t >> 9) & 1 ? p - 1 : p + ((t >> 10) & 1);
    }
    default:
        return alea();
    }
}

static void c_natif(void)
{
    size_t faux = 0;
    for (long n = 0; n < 1000000; n++) {
        st_u128 a = {mot(), mot()}, b = {mot(), mot()};
        if (alea() & 1) a.hi = alea() & 1 ? 0 : a.hi >> (alea() % 64);
        uint64_t c = mot();
        unsigned k = (unsigned)(alea() % 128);
        uint32_t dv = (uint32_t)(alea() & 0xffffffffu);
        if (!dv) dv = 1000000000u;
        natif na = vers_natif(a), nb = vers_natif(b);
        st_u128 r;
        natif nr;
        bool o = st_u128_ckd_mul(&r, a, c), no = __builtin_mul_overflow(na, (natif)c, &nr);
        if (o != no || (!o && !egal(r, nr))) faux++;
        o = st_u128_ckd_add(&r, a, c);
        no = __builtin_add_overflow(na, (natif)c, &nr);
        if (o != no || !egal(r, nr)) faux++;
        if (!egal(st_u128_mul64(a.lo, c), (natif)a.lo * c)) faux++;
        if (!egal(st_u128_sub(a, b), na - nb)) faux++;
        if (!egal(st_u128_shl(a, k), na << k) || !egal(st_u128_shr(a, k), na >> k)) faux++;
        if (!egal(st_u128_div_u32(a, dv), na / dv)) faux++;
        if (!egal(st_u128_pow2(k), (natif)1 << k)) faux++;
        int cm = st_u128_cmp(a, b);
        if (cm != (na < nb ? -1 : na > nb ? 1 : 0) || st_u128_eq(a, b) != (na == nb)) faux++;
        double f = st_u128_to_double(a), nf = (double)na;
        if (memcmp(&f, &nf, sizeof f) != 0) faux++;
    }
    C_CHECK(faux == 0, "st_u128.h égal à unsigned __int128 sur 10^6 tirages");
}
#endif

void run_c_u128(void);
void run_c_u128(void)
{
    c_bornes();
    c_ops();
#ifdef __SIZEOF_INT128__
    c_natif();
#endif
}
