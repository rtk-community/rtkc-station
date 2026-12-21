/* Tramage RTCM3 : préambule 0xD3, longueur sur 10 bits, charge utile, CRC-24Q. Port de
 * `frame.rs`. */
#ifndef GC_FRAME_H
#define GC_FRAME_H

#include "gc_common.h"

#define GC_PREAMBLE 0xD3u
#define GC_MAX_PAYLOAD 1023u
/* Trame la plus longue : en-tête 3 octets + 1 023 + CRC 3 octets. */
#define GC_MAX_FRAME (GC_MAX_PAYLOAD + 6u)

/* `crc24q` (valeur initiale 0). `data` peut être NULL si `len` vaut 0. */
uint32_t gc_crc24q(const uint8_t *data, size_t len);

/* `msg_type(payload)` : 12 premiers bits, 0 si moins de 2 octets. */
uint16_t gc_msg_type(const uint8_t *payload, size_t len);

/* `FrameError::PayloadTooLong(n)`. */
typedef struct {
    size_t payload_len;
} gc_frame_error;

/* `try_encode_frame` : écrit la trame dans out[0..cap]. GC_ERR_DOMAIN (erreur dans *err) si la
 * charge dépasse 1 023 octets ; GC_ERR_BUF si cap < len + 6 (longueur nécessaire dans
 * *out_len). */
[[nodiscard]] int gc_try_encode_frame(const uint8_t *payload, size_t len, uint8_t *out, size_t cap,
                        size_t *out_len, gc_frame_error *err);

/* `encode_frame` : comme gc_try_encode_frame, mais une charge trop longue rend une trame vide
 * (*out_len = 0, GC_OK). */
[[nodiscard]] int gc_encode_frame(const uint8_t *payload, size_t len, uint8_t *out, size_t cap,
                    size_t *out_len);

/* Une trame complète (`Frame`), recopiée dans un tableau de taille fixe. */
typedef struct {
    uint8_t raw[GC_MAX_FRAME];
    size_t len;
} gc_frame;

/* `Frame::payload()` sur une trame brute quelconque : décalage et longueur de la charge (vide
 * pour une trame tronquée de moins de 6 octets). */
void gc_frame_payload(const uint8_t *raw, size_t len, size_t *offset, size_t *payload_len);
/* `Frame::msg_type()`. */
uint16_t gc_frame_msg_type(const uint8_t *raw, size_t len);

/* `Framer` : extracteur incrémental de trames. */
typedef struct {
    uint8_t *buf;
    size_t buf_len, buf_cap, pos;
    gc_frame *ready;
    size_t ready_head, ready_len, ready_cap;
    /* Octets écartés hors trame ou à CRC faux. */
    uint64_t discarded;
    /* Trames rejetées pour CRC invalide. */
    uint64_t crc_errors;
} gc_framer;

void gc_framer_init(gc_framer *f);
/* Libère la mémoire du Framer (réutilisable après gc_framer_init). */
void gc_framer_free(gc_framer *f);
/* `push` : GC_OK, GC_ERR_NULL, ou GC_ERR_NOMEM (les octets non ajoutés sont perdus). */
[[nodiscard]] int gc_framer_push(gc_framer *f, const uint8_t *data, size_t len);
/* `next_frame` : GC_OK (trame dans *out), GC_NONE s'il faut plus d'octets, GC_ERR_NULL. */
[[nodiscard]] int gc_framer_next_frame(gc_framer *f, gc_frame *out);
/* Octets en attente non encore examinés (pour les essais de mémoire bornée). */
size_t gc_framer_pending(const gc_framer *f);

#endif
