/* Outils de texte communs (UTF-8 valide supposé, sauf mention). */
#ifndef MH_TEXT_H
#define MH_TEXT_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"
#include "compat.h"

/* char::is_whitespace de Rust (propriété Unicode White_Space, 25 caractères). */
bool mh_uni_space(uint32_t c);
/* str::trim de Rust : *start et *len désignent la partie gardée de s[0..n). */
/* Display de f64 (Rust) : plus court aller-retour, sans exposant. */
void mh_f64_display(double v, mh_buf *out);
/* String::from_utf8_lossy : U+FFFD par sous-suite maximale invalide, ajouté à `out`. */
void mh_utf8_lossy(const char *p, size_t len, mh_buf *out);
void mh_trim_unicode(const char *s, size_t n, size_t *start, size_t *len);
/* Nombre de caractères (scalaires Unicode) d'un texte UTF-8 valide. */
size_t mh_utf8_chars(const char *s, size_t n);
/* Scalaire Unicode en s[0..n) (n ≥ 1, UTF-8 valide) ; rend sa longueur en octets. */
size_t mh_utf8_dec(const unsigned char *s, size_t n, uint32_t *cp);
/* str::split_whitespace : mot suivant à partir de *pos (début *ws, longueur *wl) ; faux s'il n'y
 * en a plus. */
NODISCARD bool mh_next_word(const char *s, size_t n, size_t *pos, size_t *ws, size_t *wl);
NODISCARD bool mh_utf8_valid(const char *s, size_t n);
/* f64::from_str : nullptr et la valeur, ou le message de ParseFloatError. */
NODISCARD const char *mh_parse_f64(const char *s, size_t n, double *out);
/* Encodage application/x-www-form-urlencoded (form_urlencoded de Rust : espace → « + »).
 * Erreur collante dans `out`. */
void mh_form_encode(const char *s, size_t n, mh_buf *out);

/* Horodatage texte de PostgreSQL en UTC (« AAAA-MM-JJ HH:MM:SS[.f]+00 ») au format de chrono :
 * to_rfc3339() (« +00:00 ») si !z ; sérialisation serde de DateTime<Utc> (« Z ») si z.
 * Fraction comme SecondsFormat::AutoSi (0, 3 ou 6 chiffres). */
NODISCARD int mh_pg_ts_rfc3339(const char *pg, bool z, char out[64]);

#endif
