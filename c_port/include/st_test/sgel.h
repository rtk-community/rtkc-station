/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateurs des entrées des oracles de la Station, sans Rust (sortie du Rust, étape 5 :
 * c_port/station/gel-oracles/LISEZ-MOI.md). Outils communs, en fonctions `static inline` (un
 * seul en-tête, rien à ajouter aux Makefile des modules) : générateur pseudo-aléatoire des oracles
 * (splitmix64 de oracle-engine/src/tok.rs), texte extensible, écriture d'un cas
 * « nom<TAB>entrée<TAB> ».
 *
 * Règle d'écriture : en C, l'ordre d'évaluation des arguments d'une fonction n'est pas fixé ; en
 * Rust, il va de gauche à droite. Chaque tirage qui compte est donc fait dans une instruction à
 * part, dans l'ordre de l'oracle. */
#ifndef ST_TEST_SGEL_H
#define ST_TEST_SGEL_H

#include "gc_test/harness.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- splitmix64 (tok.rs, `Rng`) ---------------------------------------------------------- */
typedef struct {
    uint64_t s;
} sg_rng;

static inline uint64_t sg_next(sg_rng *g)
{
    g->s += 0x9E3779B97F4A7C15ull;
    uint64_t z = g->s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static inline uint64_t sg_below(sg_rng *g, uint64_t n) { return n == 0 ? 0 : sg_next(g) % n; }
static inline int64_t sg_range(sg_rng *g, int64_t lo, int64_t hi)
{
    return lo + (int64_t)sg_below(g, (uint64_t)(hi - lo + 1));
}
static inline bool sg_chance(sg_rng *g, uint64_t num, uint64_t den) { return sg_below(g, den) < num; }
static inline void sg_bytes(sg_rng *g, uint8_t *out, size_t n)
{
    for (size_t k = 0; k < n; k++) out[k] = (uint8_t)sg_next(g);
}
#define SG_N(tab) (sizeof(tab) / sizeof((tab)[0]))
#define SG_PICK(g, tab) ((tab)[sg_below((g), SG_N(tab))])

static inline double sg_bits(uint64_t b)
{
    double d;
    memcpy(&d, &b, sizeof d);
    return d;
}
/* `Rng::f64_any` de tok.rs (mêmes valeurs spéciales, même ordre). */
static inline double sg_f64_any(sg_rng *g)
{
    const double SPECIAL[22] = {
        0.0, -0.0, 1.0, -1.0, 0.5, 2.5, 1e-300, 5e-324, -5e-324, sg_bits(0x7fefffffffffffffull),
        sg_bits(0xffefffffffffffffull), sg_bits(0x0010000000000000ull), sg_bits(0x7ff0000000000000ull),
        sg_bits(0xfff0000000000000ull), sg_bits(0x7ff8000000000000ull), 1e20, -1e20, 9.223372036854775807e18,
        -9.223372036854775808e18, 4294967296.0, 123.456, 0.1,
    };
    switch (sg_below(g, 5)) {
    case 0:
        return SG_PICK(g, SPECIAL);
    case 1:
        return sg_bits(sg_next(g));
    case 2:
        return (double)(int64_t)sg_next(g) / 1e9;
    case 3: {
        int64_t e = sg_range(g, -12, 12);
        double v = (double)(int64_t)sg_next(g) / (double)INT64_MAX;
        /* 10f64.powi(e) : multiplications successives (__powidf2, comme LLVM). */
        return v * __builtin_powi(10.0, (int)e);
    }
    default:
        return (double)sg_range(g, -1000, 1000) * 0.25;
    }
}

/* ---- Texte extensible --------------------------------------------------------------------- */
typedef struct {
    char *s;
    size_t n, cap;
} sg_txt;

[[noreturn]] static inline void sg_panne(const char *quoi)
{
    fprintf(stderr, "générateur : %s\n", quoi);
    exit(3);
}
static inline void sg_cat_n(sg_txt *t, const void *p, size_t n)
{
    if (n > SIZE_MAX / 4 || t->n > SIZE_MAX / 4) sg_panne("texte trop long");
    if (t->n + n + 1 > t->cap) {
        size_t c = t->cap ? t->cap : 64;
        while (c < t->n + n + 1) c *= 2;
        char *q = realloc(t->s, c);
        if (!q) sg_panne("mémoire");
        t->s = q;
        t->cap = c;
    }
    if (n) memcpy(t->s + t->n, p, n);
    t->n += n;
    t->s[t->n] = 0;
}
static inline void sg_cat(sg_txt *t, const char *s) { sg_cat_n(t, s, strlen(s)); }
[[gnu::format(printf, 2, 3)]] static inline void sg_catf(sg_txt *t, const char *f, ...)
{
    va_list a, b;
    va_start(a, f);
    va_copy(b, a);
    int n = vsnprintf(nullptr, 0, f, a);
    va_end(a);
    if (n < 0) sg_panne("format");
    sg_cat_n(t, "", 0);
    if (t->n + (size_t)n + 1 > t->cap) {
        size_t c = t->cap;
        while (c < t->n + (size_t)n + 1) c *= 2;
        char *q = realloc(t->s, c);
        if (!q) sg_panne("mémoire");
        t->s = q;
        t->cap = c;
    }
    vsnprintf(t->s + t->n, (size_t)n + 1, f, b);
    va_end(b);
    t->n += (size_t)n;
}
static inline void sg_vide(sg_txt *t)
{
    t->n = 0;
    if (t->s) t->s[0] = 0;
}
static inline const char *sg_str(const sg_txt *t) { return t->s ? t->s : ""; }
static inline void sg_free(sg_txt *t)
{
    free(t->s);
    *t = (sg_txt){0};
}

/* ---- Écriture des cas --------------------------------------------------------------------- */
typedef struct {
    FILE *f;
    unsigned long long n;
    bool erreur;
} sg_sortie;

/* « nom<TAB>entrée<TAB>\n » ; vide l'entrée. */
static inline void sg_cas(sg_sortie *o, const char *nom, sb_t *in)
{
    if (fprintf(o->f, "%s\t%.*s\t\n", nom, (int)in->n, in->s ? in->s : "") < 0) o->erreur = true;
    o->n++;
    in->n = 0;
    if (in->s) in->s[0] = 0;
}
/* Partie « nom » demandée par la liste « a,b,c » (vide ou absente : toutes). */
static inline bool sg_veut(const char *seuls, const char *nom)
{
    if (!seuls || !*seuls) return true;
    size_t l = strlen(nom);
    for (const char *p = seuls; *p;) {
        const char *v = strchr(p, ',');
        size_t n = v ? (size_t)(v - p) : strlen(p);
        if (n == l && memcmp(p, nom, l) == 0) return true;
        if (!v) break;
        p = v + 1;
    }
    return false;
}
static inline void sg_sb_free(sb_t *b)
{
    free(b->s);
    *b = (sb_t){0};
}

#endif
