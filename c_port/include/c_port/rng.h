/*
 * Porté du projet Rand : Copyright 2018 Developers of the Rand project, Copyright (c) 2014 The Rust
 * Project Developers. Pris sous licence MIT : texte complet dans THIRD_PARTY.md.
 *
 * Générateur aléatoire reproductible identique, au bit près, à celui de gnss-engine :
 * `rand 0.8` (`StdRng` = ChaCha12 de `rand_chacha 0.3`, tampon de 4 blocs de `rand_core 0.6`),
 * `SeedableRng::seed_from_u64` (PCG32), et les lois utilisées : `gen::<u32/u64/f64>()`,
 * `gen_range` (entiers et flottants, bornes exclue ou incluse), `gen_bool`,
 * `SliceRandom::choose` (indice), `Open01`, et `rand_distr 0.4` `StandardNormal` (ziggurat)
 * et `Normal`.
 *
 * Préconditions : là où rand panique (intervalle vide, probabilité hors [0, 1], bornes non
 * finies), les fonctions C rendent GC_ERR_ARG sans tirer de nombre.
 */
#ifndef C_PORT_RNG_H
#define C_PORT_RNG_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_common.h"

typedef struct {
    uint32_t key[8];     /* graine (32 octets, petit-boutiste) */
    uint64_t block;      /* compteur de blocs du prochain remplissage */
    uint32_t results[64];
    size_t index;        /* 64 : tampon vide */
} cp_stdrng;

/* `StdRng::from_seed` (32 octets). */
void cp_stdrng_from_seed(cp_stdrng *r, const uint8_t seed[32]);
/* `StdRng::seed_from_u64` (graine tirée par PCG32, comme rand_core 0.6). */
void cp_stdrng_seed_from_u64(cp_stdrng *r, uint64_t state);

uint32_t cp_rng_next_u32(cp_stdrng *r);
uint64_t cp_rng_next_u64(cp_stdrng *r);
/* `rng.gen::<f64>()` (Standard : 53 bits, [0, 1)). */
double cp_rng_gen_f64(cp_stdrng *r);
/* `rng.sample(Open01)` : ]0, 1[. */
double cp_rng_open01(cp_stdrng *r);

/* `rng.gen_range(low..high)` / `gen_range(low..=high)` pour f64. */
[[nodiscard]] int cp_rng_range_f64(cp_stdrng *r, double low, double high, double *out);
[[nodiscard]] int cp_rng_range_incl_f64(cp_stdrng *r, double low, double high, double *out);

/* `gen_range` entiers (types i32, u32, i64, u64, usize = u64 sur 64 bits). */
[[nodiscard]] int cp_rng_range_i32(cp_stdrng *r, int32_t low, int32_t high, int32_t *out);
[[nodiscard]] int cp_rng_range_incl_i32(cp_stdrng *r, int32_t low, int32_t high, int32_t *out);
[[nodiscard]] int cp_rng_range_u32(cp_stdrng *r, uint32_t low, uint32_t high, uint32_t *out);
[[nodiscard]] int cp_rng_range_incl_u32(cp_stdrng *r, uint32_t low, uint32_t high, uint32_t *out);
[[nodiscard]] int cp_rng_range_i64(cp_stdrng *r, int64_t low, int64_t high, int64_t *out);
[[nodiscard]] int cp_rng_range_incl_i64(cp_stdrng *r, int64_t low, int64_t high, int64_t *out);
[[nodiscard]] int cp_rng_range_u64(cp_stdrng *r, uint64_t low, uint64_t high, uint64_t *out);
[[nodiscard]] int cp_rng_range_incl_u64(cp_stdrng *r, uint64_t low, uint64_t high, uint64_t *out);

/* `rng.gen_bool(p)` (Bernoulli) : GC_ERR_ARG si p n'est pas dans [0, 1]. */
[[nodiscard]] int cp_rng_gen_bool(cp_stdrng *r, double p, bool *out);
/* Indice tiré par `slice.choose(rng)` pour une tranche de longueur `len` : GC_NONE si len = 0
 * (rien n'est tiré, comme en Rust). */
[[nodiscard]] int cp_rng_choose_index(cp_stdrng *r, size_t len, size_t *out);

/* `rng.sample(StandardNormal)` (ziggurat de rand_distr 0.4). */
double cp_rng_standard_normal(cp_stdrng *r);
/* `Normal::new(mean, std_dev)?.sample(rng)` : GC_ERR_ARG si std_dev n'est pas fini (seul cas
 * refusé par rand_distr 0.4 ; un écart type négatif est admis). */
[[nodiscard]] int cp_rng_normal(cp_stdrng *r, double mean, double std_dev, double *out);

#endif
