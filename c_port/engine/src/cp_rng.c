/* Générateur reproductible : port de rand 0.8 / rand_chacha 0.3 / rand_core 0.6 /
 * rand_distr 0.4 (Apache-2.0 ou MIT, projet Rand). Voir include/c_port/rng.h.
 * Copyright 2018 Developers of the Rand project, Copyright (c) 2014 The Rust Project Developers.
 * Pris sous licence MIT : texte complet dans THIRD_PARTY.md. */
#include "c_port/rng.h"

#include <math.h>
#include <string.h>

#include "cp_zig_tables.h"

/* ---- ChaCha12 ------------------------------------------------------------------------------ */
static inline uint32_t rotl32(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }

#define QR(a, b, c, d)                                                                         \
    do {                                                                                       \
        a += b; d ^= a; d = rotl32(d, 16);                                                     \
        c += d; b ^= c; b = rotl32(b, 12);                                                     \
        a += b; d ^= a; d = rotl32(d, 8);                                                      \
        c += d; b ^= c; b = rotl32(b, 7);                                                      \
    } while (0)

static void chacha_block(const uint32_t key[8], uint64_t counter, uint32_t out[16])
{
    uint32_t in[16] = {0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u};
    for (int k = 0; k < 8; k++) in[4 + k] = key[k];
    in[12] = (uint32_t)counter;
    in[13] = (uint32_t)(counter >> 32);
    in[14] = 0; /* flux 0 */
    in[15] = 0;
    uint32_t x[16];
    memcpy(x, in, sizeof x);
    for (int r = 0; r < 6; r++) { /* 12 tours = 6 doubles tours */
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (int k = 0; k < 16; k++) out[k] = x[k] + in[k];
}

/* `BlockRng::generate_and_set(index)` : 4 blocs consécutifs. */
static void generate(cp_stdrng *r, size_t index)
{
    for (int b = 0; b < 4; b++) chacha_block(r->key, r->block + (uint64_t)b, &r->results[16 * b]);
    r->block += 4;
    r->index = index;
}

void cp_stdrng_from_seed(cp_stdrng *r, const uint8_t seed[32])
{
    if (!r || !seed) return;
    for (int k = 0; k < 8; k++)
        r->key[k] = (uint32_t)seed[4 * k] | (uint32_t)seed[4 * k + 1] << 8 |
                    (uint32_t)seed[4 * k + 2] << 16 | (uint32_t)seed[4 * k + 3] << 24;
    r->block = 0;
    memset(r->results, 0, sizeof r->results);
    r->index = 64;
}

void cp_stdrng_seed_from_u64(cp_stdrng *r, uint64_t state)
{
    if (!r) return;
    const uint64_t MUL = 6364136223846793005u, INC = 11634580027462260723u;
    uint8_t seed[32];
    for (int k = 0; k < 8; k++) {
        state = state * MUL + INC;
        uint32_t xs = (uint32_t)(((state >> 18) ^ state) >> 27);
        uint32_t rot = (uint32_t)(state >> 59);
        uint32_t x = (xs >> rot) | (xs << ((32 - rot) & 31));
        seed[4 * k] = (uint8_t)x;
        seed[4 * k + 1] = (uint8_t)(x >> 8);
        seed[4 * k + 2] = (uint8_t)(x >> 16);
        seed[4 * k + 3] = (uint8_t)(x >> 24);
    }
    cp_stdrng_from_seed(r, seed);
}

uint32_t cp_rng_next_u32(cp_stdrng *r)
{
    if (r->index >= 64) generate(r, 0);
    return r->results[r->index++];
}

uint64_t cp_rng_next_u64(cp_stdrng *r)
{
    size_t i = r->index;
    if (i < 63) {
        r->index += 2;
        return (uint64_t)r->results[i + 1] << 32 | r->results[i];
    }
    if (i >= 64) {
        generate(r, 2);
        return (uint64_t)r->results[1] << 32 | r->results[0];
    }
    uint64_t x = r->results[63];
    generate(r, 1);
    uint64_t y = r->results[0];
    return y << 32 | x;
}

/* ---- Flottants --------------------------------------------------------------------------- */
static inline double from_bits(uint64_t b)
{
    double d;
    memcpy(&d, &b, sizeof d);
    return d;
}
static inline uint64_t to_bits(double d)
{
    uint64_t b;
    memcpy(&b, &d, sizeof b);
    return b;
}
/* `IntoFloat::into_float_with_exponent` : mantisse `x` (52 bits) et exposant `e`. */
static inline double into_float(uint64_t x, int e) { return from_bits(x | (uint64_t)(1023 + e) << 52); }

double cp_rng_gen_f64(cp_stdrng *r)
{
    uint64_t v = cp_rng_next_u64(r) >> 11;
    return (1.0 / 9007199254740992.0) * (double)v;
}

double cp_rng_open01(cp_stdrng *r)
{
    uint64_t v = cp_rng_next_u64(r) >> 12;
    return into_float(v, 0) - (1.0 - 2.220446049250313e-16 / 2.0);
}

int cp_rng_range_f64(cp_stdrng *r, double low, double high, double *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (!(low < high)) return GC_ERR_ARG;
    double scale = high - low;
    if (!isfinite(scale)) return GC_ERR_ARG; /* « range overflow » */
    for (;;) {
        double v12 = into_float(cp_rng_next_u64(r) >> 12, 0);
        double res = (v12 - 1.0) * scale + low;
        if (res < high) {
            *out = res;
            return GC_OK;
        }
        if (!isfinite(scale)) scale = from_bits(to_bits(scale) - 1);
    }
}

int cp_rng_range_incl_f64(cp_stdrng *r, double low, double high, double *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (!(low <= high)) return GC_ERR_ARG;
    const double max_rand = into_float(UINT64_MAX >> 12, 0) - 1.0;
    double scale = (high - low) / max_rand;
    if (!isfinite(scale)) return GC_ERR_ARG;
    while (scale * max_rand + low > high) scale = from_bits(to_bits(scale) - 1);
    double v12 = into_float(cp_rng_next_u64(r) >> 12, 0);
    *out = (v12 - 1.0) * scale + low;
    return GC_OK;
}

/* ---- Entiers ----------------------------------------------------------------------------- */
static inline int clz32(uint32_t x)
{
    int n = 0;
    if (!x) return 32;
    while (!(x & 0x80000000u)) {
        x <<= 1;
        n++;
    }
    return n;
}
static inline int clz64(uint64_t x)
{
    int n = 0;
    if (!x) return 64;
    while (!(x & 0x8000000000000000u)) {
        x <<= 1;
        n++;
    }
    return n;
}
static inline void wmul64(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
    uint64_t a0 = a & 0xffffffffu, a1 = a >> 32, b0 = b & 0xffffffffu, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & 0xffffffffu) + (p10 & 0xffffffffu);
    *lo = (mid << 32) | (p00 & 0xffffffffu);
    *hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

/* `UniformInt::<u32 large>::sample_single_inclusive`, en arithmétique non signée : rend le
 * décalage à ajouter à `low` (repli modulo 2^32). */
static uint32_t incl32(cp_stdrng *r, uint32_t low, uint32_t high)
{
    uint32_t range = high - low + 1u;
    if (range == 0) return cp_rng_next_u32(r) - low; /* tout l'intervalle : low + v - low = v */
    uint32_t zone = (range << clz32(range)) - 1u;
    for (;;) {
        uint64_t m = (uint64_t)cp_rng_next_u32(r) * range;
        if ((uint32_t)m <= zone) return (uint32_t)(m >> 32);
    }
}
static uint64_t incl64(cp_stdrng *r, uint64_t low, uint64_t high)
{
    uint64_t range = high - low + 1u;
    if (range == 0) return cp_rng_next_u64(r) - low;
    uint64_t zone = (range << clz64(range)) - 1u;
    for (;;) {
        uint64_t hi, lo;
        wmul64(cp_rng_next_u64(r), range, &hi, &lo);
        if (lo <= zone) return hi;
    }
}

int cp_rng_range_incl_u32(cp_stdrng *r, uint32_t low, uint32_t high, uint32_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (low > high) return GC_ERR_ARG;
    *out = low + incl32(r, low, high);
    return GC_OK;
}
int cp_rng_range_u32(cp_stdrng *r, uint32_t low, uint32_t high, uint32_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (!(low < high)) return GC_ERR_ARG;
    return cp_rng_range_incl_u32(r, low, high - 1, out);
}
int cp_rng_range_incl_i32(cp_stdrng *r, int32_t low, int32_t high, int32_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (low > high) return GC_ERR_ARG;
    uint32_t ul = (uint32_t)low, uh = (uint32_t)high;
    uint32_t v = ul + incl32(r, ul, uh);
    *out = (int32_t)v;
    return GC_OK;
}
int cp_rng_range_i32(cp_stdrng *r, int32_t low, int32_t high, int32_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (!(low < high)) return GC_ERR_ARG;
    return cp_rng_range_incl_i32(r, low, high - 1, out);
}
int cp_rng_range_incl_u64(cp_stdrng *r, uint64_t low, uint64_t high, uint64_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (low > high) return GC_ERR_ARG;
    *out = low + incl64(r, low, high);
    return GC_OK;
}
int cp_rng_range_u64(cp_stdrng *r, uint64_t low, uint64_t high, uint64_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (!(low < high)) return GC_ERR_ARG;
    return cp_rng_range_incl_u64(r, low, high - 1, out);
}
int cp_rng_range_incl_i64(cp_stdrng *r, int64_t low, int64_t high, int64_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (low > high) return GC_ERR_ARG;
    uint64_t ul = (uint64_t)low, uh = (uint64_t)high;
    *out = (int64_t)(ul + incl64(r, ul, uh));
    return GC_OK;
}
int cp_rng_range_i64(cp_stdrng *r, int64_t low, int64_t high, int64_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (!(low < high)) return GC_ERR_ARG;
    return cp_rng_range_incl_i64(r, low, high - 1, out);
}

int cp_rng_gen_bool(cp_stdrng *r, double p, bool *out)
{
    if (!r || !out) return GC_ERR_NULL;
    uint64_t p_int;
    if (!(p >= 0.0 && p < 1.0)) {
        if (p != 1.0) return GC_ERR_ARG;
        *out = true; /* ALWAYS_TRUE : aucun tirage */
        return GC_OK;
    }
    /* (p * 2^64) as u64 : p < 1, le produit est < 2^64 (sauf arrondi à 2^64, saturé). */
    double scaled = p * 18446744073709551616.0;
    p_int = scaled >= 18446744073709551616.0 ? UINT64_MAX : (uint64_t)scaled;
    if (p_int == UINT64_MAX) {
        *out = true;
        return GC_OK;
    }
    *out = cp_rng_next_u64(r) < p_int;
    return GC_OK;
}

int cp_rng_choose_index(cp_stdrng *r, size_t len, size_t *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (len == 0) return GC_NONE;
    /* toujours vrai sur une cible 32 bits (armv7) : passer par une variable de 64 bits évite
     * l'avertissement de gcc (-Wtype-limits) sans changer le calcul */
    const uint64_t len64 = len;
    if (len64 <= UINT32_MAX) {
        uint32_t v;
        int rc = cp_rng_range_u32(r, 0, (uint32_t)len, &v);
        if (rc) return rc;
        *out = v;
    } else {
        uint64_t v;
        int rc = cp_rng_range_u64(r, 0, (uint64_t)len, &v);
        if (rc) return rc;
        *out = (size_t)v;
    }
    return GC_OK;
}

/* ---- Loi normale (ziggurat) -------------------------------------------------------------- */
static double zero_case(cp_stdrng *r, double u)
{
    double x = 1.0, y = 0.0;
    while (-2.0 * y < x * x) {
        double x_ = cp_rng_open01(r);
        double y_ = cp_rng_open01(r);
        x = log(x_) / CP_ZIG_NORM_R;
        y = log(y_);
    }
    return u < 0.0 ? x - CP_ZIG_NORM_R : CP_ZIG_NORM_R - x;
}

double cp_rng_standard_normal(cp_stdrng *r)
{
    for (;;) {
        uint64_t bits = cp_rng_next_u64(r);
        size_t i = (size_t)(bits & 0xff);
        double u = into_float(bits >> 12, 1) - 3.0;
        double x = u * CP_ZIG_NORM_X[i];
        if (fabs(x) < CP_ZIG_NORM_X[i + 1]) return x;
        if (i == 0) return zero_case(r, u);
        double f = CP_ZIG_NORM_F[i + 1] + (CP_ZIG_NORM_F[i] - CP_ZIG_NORM_F[i + 1]) * cp_rng_gen_f64(r);
        if (f < exp(-x * x / 2.0)) return x;
    }
}

int cp_rng_normal(cp_stdrng *r, double mean, double std_dev, double *out)
{
    if (!r || !out) return GC_ERR_NULL;
    if (!isfinite(std_dev)) return GC_ERR_ARG;
    *out = mean + std_dev * cp_rng_standard_normal(r);
    return GC_OK;
}
