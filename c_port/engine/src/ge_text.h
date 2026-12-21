/* Texte à la manière de Rust (en-tête interne du lot 2c) : tranches de chaîne, `lines()`,
 * `trim`, `split_whitespace` (espaces Unicode), champs à colonnes fixes, lecture des nombres
 * (`str::parse`), et chaîne dynamique avec les formats `{:w}`, `{:<w}`, `{:w.p}`, `{:.pE}`. */
#ifndef GE_TEXT_H
#define GE_TEXT_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"

typedef struct {
    const char *p;
    size_t n;
} ge_sv;

static inline ge_sv ge_sv_of(const char *p, size_t n) { return (ge_sv){p, n}; }
ge_sv ge_sv_cstr(const char *s);

/* `str::lines()` : '\n', et "\r\n" (un '\r' seul reste dans la ligne). */
typedef struct {
    const char *text;
    size_t n, pos;
} ge_lines;
void ge_lines_init(ge_lines *l, const char *text, size_t n);
bool ge_lines_next(ge_lines *l, ge_sv *line);

ge_sv ge_sv_trim(ge_sv s);
ge_sv ge_sv_trim_start(ge_sv s);
ge_sv ge_sv_trim_end(ge_sv s);
bool ge_sv_eq(ge_sv s, const char *lit);
bool ge_sv_eq_sv(ge_sv a, ge_sv b);
int ge_sv_cmp(ge_sv a, ge_sv b);
bool ge_sv_starts_with(ge_sv s, const char *lit);
/* `eq_ignore_ascii_case`. */
bool ge_sv_eq_ignore_ascii_case(ge_sv a, ge_sv b);

/* `split_whitespace` (espaces Unicode ; un octet hors UTF-8 valide n'est jamais un espace). */
typedef struct {
    ge_sv s;
    size_t pos;
} ge_ws_iter;
static inline ge_ws_iter ge_ws(ge_sv s) { return (ge_ws_iter){s, 0}; }
bool ge_ws_next(ge_ws_iter *it, ge_sv *tok);

/* `field(line, start, len)` de products.rs : octets [start, min(start+len, n)) s'ils forment de
 * l'UTF-8 valide, sinon "". */
ge_sv ge_field(ge_sv line, size_t start, size_t len);
/* `line.get(a..)` : None (rendu faux) si `a` n'est pas une limite de caractère. */
bool ge_sv_get_from(ge_sv s, size_t a, ge_sv *out);

/* Premier caractère (point de code) ; faux si vide. *len = sa longueur en octets. */
bool ge_sv_first_char(ge_sv s, uint32_t *cp, size_t *len);
/* Nombre de caractères (un octet invalide compte pour un). */
size_t ge_sv_chars(ge_sv s);
/* Les k premiers caractères. */
ge_sv ge_sv_take_chars(ge_sv s, size_t k);
bool ge_utf8_valid(const char *p, size_t n);

/* `str::parse` : f64 (grammaire Rust), entiers signés [min, max], non signés [0, max]. */
bool ge_parse_f64(ge_sv s, double *out);
bool ge_parse_int(ge_sv s, int64_t min, int64_t max, int64_t *out);
bool ge_parse_uint(ge_sv s, uint64_t max, uint64_t *out);

/* ---- Chaîne dynamique --------------------------------------------------------------------- */
typedef struct {
    char *s; /* terminée par un NUL */
    size_t len, cap;
    bool oom;
} ge_ds;

void ge_ds_free(ge_ds *d);
void ge_ds_catn(ge_ds *d, const char *p, size_t n);
void ge_ds_cat(ge_ds *d, const char *s);
void ge_ds_sv(ge_ds *d, ge_sv s);
void ge_ds_ch(ge_ds *d, char c);
void ge_ds_rep(ge_ds *d, char c, size_t n);
/* `{:<w.m}` (left) ou `{:>w.m}` (right) d'une chaîne : largeur et troncature en caractères
 * (max = SIZE_MAX : pas de troncature). */
void ge_ds_pad(ge_ds *d, ge_sv s, size_t width, bool right, size_t max_chars);
/* `{:w}` / `{:0w}` d'un entier (signe compris dans la largeur). */
void ge_ds_int(ge_ds *d, int64_t v, size_t width, bool zero);
void ge_ds_uint(ge_ds *d, uint64_t v, size_t width, bool zero);
/* `{:w.p}` d'un f64 (alignement à droite). */
void ge_ds_fixed(ge_ds *d, double v, int width, int prec);
/* `{:w.pE}` d'un f64 : mantisse à p décimales, « E », exposant sans zéros ni « + ». */
void ge_ds_sci(ge_ds *d, double v, int width, int prec);
/* `{}` d'un f64 (représentation la plus courte). */
void ge_ds_disp(ge_ds *d, double v);
/* `{}` d'un point de code. */
void ge_ds_cp(ge_ds *d, uint32_t cp);
/* Supprime les espaces Unicode de fin (`trim_end`) à partir de l'octet `from`. */
void ge_ds_trim_end_from(ge_ds *d, size_t from);

#endif
