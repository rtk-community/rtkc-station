/*
 * Données brutes u-blox (UBX) → observations et éphémérides (port de
 * crates/gnss-engine/src/ubx.rs, lot 2d) : RXM-RAWX, RXM-SFRBX (GPS/QZSS LNAV, Galileo I/NAV,
 * BeiDou D1, GLONASS), NAV-PVT, tramage, décodeur de navigation commun à UBX et SBF
 * (`NavDecoder`), encodeurs inverses (essais, doublure de récepteur).
 *
 * Tables Rust → tableaux : verrouillages par (satellite, signal), pages par satellite, canaux
 * GLONASS par numéro. `ephemerides()` rend les éphémérides dans l'ordre des satellites (l'ordre
 * d'un HashMap en Rust).
 */
#ifndef GE_UBX_H
#define GE_UBX_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_rxhealth.h"

#define GE_UBX_RXM 0x02
#define GE_UBX_RAWX 0x15
#define GE_UBX_SFRBX 0x13
#define GE_UBX_NAV 0x01
#define GE_UBX_PVT 0x07
#define GE_UBX_MAX_PAYLOAD 8192

/* Bits (MSB d'abord). */
uint64_t ge_getbitu(const uint8_t *b, size_t n, size_t pos, size_t len);
int64_t ge_getbits(const uint8_t *b, size_t n, size_t pos, size_t len);
void ge_setbitu(uint8_t *b, size_t n, size_t pos, size_t len, uint64_t v);

/* `parse_nav_pvt` : GC_OK (lat, lon en degrés, h) ou GC_NONE. */
[[nodiscard]] int ge_ubx_parse_nav_pvt(const uint8_t *p, size_t n, double *lat, double *lon, double *h);

/* `frame` : trame complète allouée. */
[[nodiscard]] int ge_ubx_frame(uint8_t cls, uint8_t id, const uint8_t *payload, size_t n, uint8_t **out, size_t *len);

/* Tampon d'octets dynamique. */
typedef struct {
    uint8_t *b;
    size_t n, cap;
} ge_bytes;
void ge_bytes_free(ge_bytes *b);

/* `Deframer` UBX. */
typedef struct {
    ge_bytes buf;
    uint64_t frames, checksum_errors;
} ge_ubx_deframer;
[[nodiscard]] int ge_ubx_deframer_push(ge_ubx_deframer *d, const uint8_t *data, size_t n);
/* GC_OK (classe, id, charge utile allouée), GC_NONE. */
[[nodiscard]] int ge_ubx_deframer_next(ge_ubx_deframer *d, uint8_t *cls, uint8_t *id, uint8_t **payload, size_t *n);
void ge_ubx_deframer_free(ge_ubx_deframer *d);

/* `signal_of` (UBX) : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_ubx_signal_of(gc_constellation sys, uint8_t sig_id, gc_signal *out);

/* Verrouillages par (satellite, signal). */
typedef struct {
    gc_sat sat;
    gc_signal sig;
    uint32_t v;
} ge_lock_entry;
typedef struct {
    ge_lock_entry *v;
    size_t n, cap;
} ge_lock_map;
void ge_lock_map_free(ge_lock_map *m);

/* `parse_rawx` : GC_OK (*out), GC_NONE. */
[[nodiscard]] int ge_ubx_parse_rawx(const uint8_t *p, size_t n, uint16_t station_id, ge_lock_map *lock, ge_epoch_obs *out);
[[nodiscard]] int ge_ubx_rawx_leap(const uint8_t *p, size_t n, int64_t *leap_s, bool *valid);
[[nodiscard]] int ge_ubx_encode_rawx(const ge_epoch_obs *e, uint8_t **out, size_t *len);

/* `parse_sfrbx` : GC_OK (système, numéro, canal, mots alloués) ou GC_NONE. */
[[nodiscard]] int ge_ubx_parse_sfrbx(const uint8_t *p, size_t n, gc_constellation *sys, uint8_t *prn, bool *has_chan,
                                     int8_t *chan, uint32_t **words, size_t *nw);

/* Encodeurs des messages de navigation. */
/* `t` : temps d'émission ; sa semaine est écrite dans la sous-trame 1 (LNAV) ou le mot 5 (I/NAV). */
void ge_encode_lnav(const ge_kepler_eph *e, ge_epoch t, uint32_t out[3][10]);
/* 5 mots I/NAV, 8 mots u-blox chacun. */
void ge_encode_inav(const ge_kepler_eph *e, ge_epoch t, uint32_t out[5][8]);
/* `t` : instant d'émission ; semaine et SOW BDT de la sous-trame 1. */
void ge_encode_bds_d1(const ge_kepler_eph *e, ge_epoch t, uint32_t out[3][10]);
void ge_encode_glo(const ge_glo_eph *g, uint16_t frame_id, uint32_t out[4][4]);
/* `encode_sfrbx` : trames allouées (tableau de ge_bytes). */
[[nodiscard]] int ge_ubx_encode_sfrbx(const ge_ephemeris *e, ge_epoch t, ge_bytes **out, size_t *n);
void ge_bytes_list_free(ge_bytes *v, size_t n);

/* `NavDecoder`. `leap` : source GPS − UTC nourrie (nullptr : source globale). */
typedef struct {
    gc_sat sat;
    bool has_lnav[3], has_inav[5], has_d1[3], has_glo[4];
    uint8_t lnav[3][30], inav[5][16], d1[3][38], glo[4][10];
    uint64_t glo_frame;
    bool has_pending, has_last;
    ge_ephemeris pending, last;
} ge_sat_nav;
typedef struct {
    ge_sat_nav *nav; /* triés par satellite */
    size_t n_nav, cap_nav;
    bool has_glo_channel[256];
    int8_t glo_channel[256];
    ge_leap_source *leap;
    bool has_lnav_utc_pending;
    int64_t lnav_utc_pending[4];
} ge_nav_decoder;
void ge_nav_decoder_free(ge_nav_decoder *d);
ge_leap_source *ge_nav_decoder_leap_source(const ge_nav_decoder *d);
/* Décodeurs : GC_OK (*out, nouvelle éphéméride) ou GC_NONE ; GC_ERR_NOMEM. */
[[nodiscard]] int ge_nav_lnav(ge_nav_decoder *d, gc_sat sat, const uint8_t b[30], ge_epoch near, ge_ephemeris *out);
[[nodiscard]] int ge_nav_inav(ge_nav_decoder *d, gc_sat sat, uint8_t t, const uint8_t w[16], ge_epoch near,
                              ge_ephemeris *out);
[[nodiscard]] int ge_nav_bds_d1(ge_nav_decoder *d, gc_sat sat, const uint8_t b[38], ge_epoch near, ge_ephemeris *out);
[[nodiscard]] int ge_nav_glo(ge_nav_decoder *d, gc_sat sat, const uint8_t s[10], uint64_t frame, ge_epoch near,
                             ge_ephemeris *out);
/* `ephemerides()` : pointeurs vers les dernières éphémérides (ordre des satellites), tableau
 * alloué. */
[[nodiscard]] int ge_nav_decoder_ephemerides(const ge_nav_decoder *d, const ge_ephemeris ***out, size_t *n);

/* `Output`. */
typedef struct {
    ge_epoch_obs *epochs;
    size_t n_epochs, cap_epochs;
    ge_ephemeris *ephs;
    size_t n_ephs, cap_ephs;
} ge_rx_output;
void ge_rx_output_free(ge_rx_output *o);

/* `Converter` UBX. */
typedef struct {
    ge_ubx_deframer deframer;
    uint16_t station_id;
    ge_lock_map lock;
    ge_nav_decoder nav;
    bool has_last_epoch, has_time_hint, has_health;
    ge_epoch last_epoch, time_hint;
    uint64_t rawx, sfrbx;
    ge_rx_health health;
} ge_ubx_converter;
void ge_ubx_converter_new(ge_ubx_converter *c, uint16_t station_id);
void ge_ubx_converter_free(ge_ubx_converter *c);
[[nodiscard]] int ge_ubx_converter_push(ge_ubx_converter *c, const uint8_t *data, size_t n, ge_rx_output *out);

/* Interne (partagé avec sbf) : `setbitu`, `getbitu` sur des tampons fixes. */
int ge_lock_map_insert(ge_lock_map *m, gc_sat sat, gc_signal sig, uint32_t v, bool *had, uint32_t *prev);
[[nodiscard]] int ge_rx_output_push_epoch(ge_rx_output *o, const ge_epoch_obs *e);
[[nodiscard]] int ge_rx_output_push_eph(ge_rx_output *o, const ge_ephemeris *e);

#endif
