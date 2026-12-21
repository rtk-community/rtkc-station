/*
 * Sémantique Rust reproduite en C, utilisée par tout le port et exposée pour les essais :
 * conversions saturantes `f64 as iN/uN`, division euclidienne, `f64::clamp`, `total_cmp`,
 * UTF-8 (`String::from_utf8_lossy`, `str::trim`), lecture des nombres (`u8::from_str`,
 * `f64::from_str`) et écriture des flottants (`{:.p}`, `{:0w.p}`, `{}`).
 */
#ifndef GC_RS_H
#define GC_RS_H

#include "gc_common.h"

/* `x as i64` / `as u64` / `as u32` / `as u16` / `as u8` : saturant, NaN -> 0, troncature. */
int64_t gc_f64_as_i64(double x);
uint64_t gc_f64_as_u64(double x);
uint32_t gc_f64_as_u32(double x);
uint16_t gc_f64_as_u16(double x);
uint8_t gc_f64_as_u8(double x);

/* Arithmétique entière à repli (sémantique Rust en profil release, sans comportement indéfini
 * en C). */
int64_t gc_wrap_add(int64_t a, int64_t b);
int64_t gc_wrap_sub(int64_t a, int64_t b);
int64_t gc_wrap_mul(int64_t a, int64_t b);

/* `i64::div_euclid` / `rem_euclid` pour un diviseur strictement positif. */
int64_t gc_div_euclid(int64_t a, int64_t b);
int64_t gc_rem_euclid(int64_t a, int64_t b);

/* `f64::clamp` (NaN reste NaN). */
double gc_clamp(double x, double lo, double hi);

/* `f64::total_cmp` : -1, 0 ou 1. */
[[nodiscard]] int gc_total_cmp(double a, double b);

/* Décode un point de code UTF-8 strict à `s[0..n]`. Rend le nombre d'octets consommés (1 à 4)
 * et écrit le point de code, ou 0 si la séquence est invalide ou tronquée. */
[[nodiscard]] size_t gc_utf8_decode(const uint8_t *s, size_t n, uint32_t *cp);

/* Encode un point de code en UTF-8 (1 à 4 octets) dans `out` (au moins 4 octets) ; rend la
 * longueur, 0 si le point de code n'est pas un scalaire Unicode. */
size_t gc_utf8_encode(uint32_t cp, uint8_t out[4]);

/* `char::is_whitespace` (propriété Unicode White_Space). */
bool gc_is_unicode_whitespace(uint32_t cp);

/* `str::trim` : bornes [*start, *end) de la sous-chaîne sans espaces Unicode de bord.
 * Un octet qui n'entame pas une séquence UTF-8 valide n'est jamais un espace. */
void gc_str_trim(const char *s, size_t n, size_t *start, size_t *end);

/* `String::from_utf8_lossy` : écrit au plus `cap` octets dans `out`, rend la longueur complète
 * dans `*out_len` ; GC_ERR_BUF si `cap` ne suffit pas (3 × n suffit toujours). */
[[nodiscard]] int gc_utf8_lossy(const uint8_t *in, size_t n, char *out, size_t cap, size_t *out_len);

/* `str::parse::<u8>()` (signe « + » admis, pas d'espace). */
[[nodiscard]] bool gc_parse_u8(const char *s, size_t n, uint8_t *out);
/* `str::parse::<f64>()` (grammaire Rust : signe, chiffres, point, exposant, inf, infinity,
 * nan, sans espace ni hexadécimal). */
[[nodiscard]] bool gc_parse_f64(const char *s, size_t n, double *out);

/* Écrit `v` comme `format!("{:.prec$}")` (zero_pad faux, width 0) ou `{:0width$.prec$}`
 * (zero_pad vrai). Rend la longueur complète ; écrit au plus cap-1 octets puis un NUL
 * (comme snprintf). */
size_t gc_fmt_fixed(char *out, size_t cap, double v, int prec, int width, bool zero_pad);

/* Écrit `v` comme `format!("{}")` (représentation la plus courte qui se relit à l'identique,
 * sans exposant). Même convention de retour que gc_fmt_fixed. */
size_t gc_fmt_display(char *out, size_t cap, double v);

#endif
