/*
 * Données brutes Septentrio (SBF) → observations et éphémérides (port de
 * crates/gnss-engine/src/sbf.rs, lot 2d) : MeasEpoch, trames de navigation brutes (GPS, QZSS,
 * Galileo I/NAV, GLONASS, BeiDou D1) par le décodeur commun de ge_ubx.h, PVTGeodetic,
 * ReceiverStatus, tramage et CRC-16, encodeurs inverses.
 */
#ifndef GE_SBF_H
#define GE_SBF_H

#include "gnss_engine/ge_ubx.h"

#define GE_SBF_MEAS_EPOCH 4027
#define GE_SBF_GPS_RAW_CA 4017
#define GE_SBF_GAL_RAW_INAV 4023
#define GE_SBF_GLO_RAW_CA 4026
#define GE_SBF_BDS_RAW 4047
#define GE_SBF_QZS_RAW_L1CA 4066
#define GE_SBF_PVT_GEODETIC 4007
#define GE_SBF_MAX_BLOCK 65532

uint16_t ge_sbf_crc16(const uint8_t *d, size_t n);
/* `block(id, rev, body)` : bloc complet alloué. */
[[nodiscard]] int ge_sbf_block(uint16_t id, uint8_t rev, const uint8_t *body, size_t n, ge_bytes *out);
uint16_t ge_sbf_block_id(const uint8_t *b, size_t n);
/* `block_time` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_sbf_block_time(const uint8_t *b, size_t n, ge_epoch *t);
[[nodiscard]] int ge_sbf_parse_pvt_geodetic(const uint8_t *b, size_t n, double *lat, double *lon, double *h);
/* `sat_of` (GC_OK, GC_NONE) et `signal_of`. */
[[nodiscard]] int ge_sbf_sat_of(uint8_t svid, gc_sat *out);
[[nodiscard]] int ge_sbf_signal_of(uint8_t sig, gc_constellation *sys, gc_signal *out);

typedef struct {
    ge_bytes buf;
    uint64_t blocks, crc_errors;
} ge_sbf_deframer;
[[nodiscard]] int ge_sbf_deframer_push(ge_sbf_deframer *d, const uint8_t *data, size_t n);
/* GC_OK (*out alloué) ou GC_NONE. */
[[nodiscard]] int ge_sbf_deframer_next(ge_sbf_deframer *d, ge_bytes *out);
void ge_sbf_deframer_free(ge_sbf_deframer *d);

[[nodiscard]] int ge_sbf_parse_meas_epoch(const uint8_t *b, size_t n, uint16_t station_id, ge_lock_map *lock,
                                          ge_epoch_obs *out);
[[nodiscard]] int ge_sbf_encode_meas_epoch(const ge_epoch_obs *e, ge_bytes *out);
/* `encode_raw_nav` : blocs alloués. */
[[nodiscard]] int ge_sbf_encode_raw_nav(const ge_ephemeris *e, ge_epoch t, ge_bytes **out, size_t *n);

typedef struct {
    ge_sbf_deframer deframer;
    uint16_t station_id;
    ge_lock_map lock;
    ge_nav_decoder nav;
    bool has_last_epoch, has_health;
    ge_epoch last_epoch;
    uint64_t meas, raw_nav;
    ge_rx_health health;
} ge_sbf_converter;
void ge_sbf_converter_new(ge_sbf_converter *c, uint16_t station_id);
void ge_sbf_converter_free(ge_sbf_converter *c);
[[nodiscard]] int ge_sbf_converter_push(ge_sbf_converter *c, const uint8_t *data, size_t n, ge_rx_output *out);

#endif
