/*
 * Hatanaka : Compact RINEX 3.0 (port de crates/gnss-engine/src/crinex.rs, lot 2d).
 *
 * Compression et décompression sans perte des fichiers d'observations RINEX 3.x et 4.x, même
 * résultat octet pour octet que le Rust. Textes : octets UTF-8 avec longueur (un `&str` en
 * Rust ; une entrée qui n'est pas de l'UTF-8 valide est lue sans débordement, les octets
 * invalides devenant U+FFFD là où le Rust fait `from_utf8_lossy`). Erreurs `CrxError` :
 * GC_ERR_DOMAIN, numéro de ligne et message dans *err (texte `Display` par
 * ge_crx_error_format) ; GC_ERR_NOMEM, GC_ERR_NULL propres au C.
 */
#ifndef GE_CRINEX_H
#define GE_CRINEX_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_products.h" /* ge_string, ge_string_free */

/* `CrxError` : ligne (0 : aucune) et message. */
typedef struct {
    size_t line;
    ge_string msg;
} ge_crx_error;

void ge_crx_error_free(ge_crx_error *e);
/* « Hatanaka, ligne {line} : {msg} » (convention snprintf). */
size_t ge_crx_error_format(const ge_crx_error *e, char *out, size_t cap);

/* `compress(rnx, program, date)` : *out à libérer par ge_string_free. */
[[nodiscard]] int ge_crx_compress(const char *rnx, size_t n, const char *program, size_t program_len, const char *date,
                                  size_t date_len, ge_string *out, ge_crx_error *err);
/* `decompress` et `decompress_limited` (limite d'octets de sortie). */
[[nodiscard]] int ge_crx_decompress(const char *crx, size_t n, ge_string *out, ge_crx_error *err);
[[nodiscard]] int ge_crx_decompress_limited(const char *crx, size_t n, size_t limit, ge_string *out,
                                            ge_crx_error *err);

/* `Compressor` (compression ligne à ligne). Objet opaque alloué. */
typedef struct ge_crx_compressor ge_crx_compressor;
[[nodiscard]] int ge_crx_compressor_new(const char *program, size_t program_len, const char *date, size_t date_len,
                                        ge_crx_compressor **out);
void ge_crx_compressor_free(ge_crx_compressor *c);
/* `push_line` (une ligne, sans « \n »). */
[[nodiscard]] int ge_crx_compressor_push_line(ge_crx_compressor *c, const char *line, size_t n, ge_crx_error *err);
/* `take` : texte produit jusqu'ici (vidé). */
[[nodiscard]] int ge_crx_compressor_take(ge_crx_compressor *c, ge_string *out);
/* `finish` : rend le reste (le compresseur reste à libérer par l'appelant, même en cas
 * d'erreur ; en Rust il est consommé). */
[[nodiscard]] int ge_crx_compressor_finish(ge_crx_compressor *c, ge_string *out, ge_crx_error *err);

/* `CrxWriter<W>` : l'écrivain intérieur est une fonction (0 : succès) et son contexte. */
typedef int (*ge_crx_sink)(void *ctx, const char *p, size_t n);
typedef struct ge_crx_writer ge_crx_writer;
[[nodiscard]] int ge_crx_writer_new(ge_crx_sink sink, void *ctx, const char *program, size_t program_len,
                                    const char *date, size_t date_len, ge_crx_writer **out);
void ge_crx_writer_free(ge_crx_writer *w);
/* `Write::write` : tout `buf` est accepté sauf erreur ; erreur de compression : GC_ERR_DOMAIN
 * (*err rempli) ; erreur de l'écrivain : GC_ERR_ARG. */
[[nodiscard]] int ge_crx_writer_write(ge_crx_writer *w, const void *buf, size_t n, ge_crx_error *err);
/* `finish` : dernière ligne, reste du texte. L'écrivain reste à libérer. */
[[nodiscard]] int ge_crx_writer_finish(ge_crx_writer *w, ge_crx_error *err);

#endif
