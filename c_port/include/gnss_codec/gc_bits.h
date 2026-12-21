/* Lecture et écriture de champs binaires big-endian (convention RTCM3) : port de `bits.rs`. */
#ifndef GC_BITS_H
#define GC_BITS_H

#include "gc_common.h"

/* `BitReader` : lecteur sur un tableau d'octets (non possédé). */
typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
} gc_bitreader;

/* `BitReader::new`. `data` peut être NULL si `len` vaut 0. */
void gc_br_init(gc_bitreader *r, const uint8_t *data, size_t len);
/* `pos()` : position courante en bits. */
size_t gc_br_pos(const gc_bitreader *r);
/* `remaining()` : bits restants. */
size_t gc_br_remaining(const gc_bitreader *r);
/* `skip(n)` : faux (rien n'avance) s'il reste moins de `n` bits. */
[[nodiscard]] bool gc_br_skip(gc_bitreader *r, size_t n);
/* `u(n)` : entier non signé sur n bits (n <= 64) ; faux si n > 64 ou s'il manque des bits,
 * sans avancer. */
[[nodiscard]] bool gc_br_u(gc_bitreader *r, size_t n, uint64_t *out);
/* `i(n)` : entier signé en complément à deux sur n bits. */
[[nodiscard]] bool gc_br_i(gc_bitreader *r, size_t n, int64_t *out);
/* `bool()`. */
[[nodiscard]] bool gc_br_bool(gc_bitreader *r, bool *out);
/* `bytes(len)` : `len` octets dans `out` (au moins `len` octets). En cas d'échec, comme en
 * Rust, les octets entiers déjà lus restent consommés. */
[[nodiscard]] bool gc_br_bytes(gc_bitreader *r, size_t len, uint8_t *out);

/* `BitWriter` : écrit dans un tampon fourni de capacité `cap` octets. Un dépassement ne
 * provoque aucune écriture hors tampon : le drapeau `overflow` est levé et le compte de bits
 * continue (longueur nécessaire connue). */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t nbits;
    bool overflow;
} gc_bitwriter;

void gc_bw_init(gc_bitwriter *w, uint8_t *buf, size_t cap);
/* `u(v, n)` : les n bits de poids faible de v (n <= 64 : précondition, la version Rust panique
 * en profil debug au-delà ; ici les bits de rang >= 64 valent 0). */
void gc_bw_u(gc_bitwriter *w, uint64_t v, size_t n);
/* `i(v, n)` : v masqué sur n bits (n <= 64). */
void gc_bw_i(gc_bitwriter *w, int64_t v, size_t n);
void gc_bw_bool(gc_bitwriter *w, bool b);
/* `len_bits()`. */
size_t gc_bw_len_bits(const gc_bitwriter *w);
/* Longueur en octets de `into_bytes()` (dernier octet complété par des zéros). */
size_t gc_bw_len_bytes(const gc_bitwriter *w);

#endif
