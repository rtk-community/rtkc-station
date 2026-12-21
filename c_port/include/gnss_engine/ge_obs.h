/*
 * Observations GNSS par satellite et par signal (port de crates/gnss-engine/src/obs.rs) :
 * décodage des MSM4 à MSM7 des sept constellations (champs, masques et numéros de signal de
 * rtcm-rs 0.11 reproduits), assemblage des époques, encodage MSM7 avec suivi des décalages
 * entiers de phase.
 *
 * Mémoire : les tableaux de satellites et de signaux sont alloués ; chaque structure a sa
 * fonction de libération (idempotente). `HashMap<Sat, i8>` des canaux GLONASS : tableau de
 * paires (`ge_glo_channel`), clés supposées distinctes (la première trouvée sert).
 */
#ifndef GE_OBS_H
#define GE_OBS_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_sat.h"
#include "gnss_engine/ge_time.h"

/* Plus longue charge utile RTCM (10 bits de longueur). */
#define GE_RTCM_MAX_PAYLOAD 1023

typedef struct {
    gc_signal sig;
    bool has_code, has_phase, has_doppler, has_cnr, has_lock;
    double code;    /* m */
    double phase;   /* cycles */
    double doppler; /* Hz */
    double cnr;     /* dB-Hz */
    uint64_t lock_ms;
    bool slip, half_cycle;
} ge_obs_signal;

typedef struct {
    gc_sat sat;
    bool has_glo_channel;
    int8_t glo_channel;
    ge_obs_signal *signals;
    size_t n_signals, cap_signals;
} ge_sat_obs;

typedef struct {
    ge_epoch t;
    uint16_t station_id;
    ge_sat_obs *sats;
    size_t n_sats, cap_sats;
} ge_epoch_obs;

/* `MsmBlock` : une époque partielle et le drapeau « d'autres messages suivent ». */
typedef struct {
    ge_epoch_obs e;
    bool more;
} ge_msm_block;

typedef struct {
    gc_sat sat;
    int8_t channel;
} ge_glo_channel;

void ge_sat_obs_free(ge_sat_obs *s);
void ge_epoch_obs_free(ge_epoch_obs *e);
void ge_msm_block_free(ge_msm_block *b);
/* Ajoute un signal (copie) / un satellite (copie profonde). GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_sat_obs_push(ge_sat_obs *s, const ge_obs_signal *sig);
[[nodiscard]] int ge_epoch_obs_push(ge_epoch_obs *e, const ge_sat_obs *s);
/* `SatObs::signal`, `EpochObs::sat` : nullptr si absent. */
const ge_obs_signal *ge_sat_obs_signal(const ge_sat_obs *s, gc_signal sig);
const ge_sat_obs *ge_epoch_obs_sat(const ge_epoch_obs *e, gc_sat sat);
/* `SatObs::frequency(band)`. */
[[nodiscard]] int ge_sat_obs_frequency(const ge_sat_obs *s, uint8_t band, double *out);

uint64_t ge_lock_ms_4bit(uint8_t i);
uint64_t ge_lock_ms_10bit(uint16_t n);
uint16_t ge_lock_10bit_from_ms(uint64_t ms);
/* `msm_epoch(sys, raw, glo_dow, near)` (le jour GLONASS est ignoré, comme en Rust). */
ge_epoch ge_msm_epoch(gc_constellation sys, uint32_t raw, ge_epoch near);
gc_sat ge_msm_sat(gc_constellation sys, uint8_t id);
bool ge_msm_signal_ok(gc_constellation sys, gc_signal sig);

/* `msm_from_rtcm` sur la charge utile d'une trame : GC_OK et *out pour un MSM4 à MSM7 complet
 * (messages 1074…1137), GC_NONE sinon (autre message, tronqué, masques invalides, numéro de
 * signal inconnu), GC_ERR_NOMEM. */
[[nodiscard]] int ge_msm_from_rtcm(const uint8_t *payload, size_t len, ge_epoch near, const ge_glo_channel *channels,
                                   size_t n_channels, ge_msm_block *out);

/* ---- EpochAssembler ------------------------------------------------------------------------ */
#define GE_ASSEMBLER_MAX_OPEN 4
typedef struct {
    ge_epoch_obs open[GE_ASSEMBLER_MAX_OPEN];
    size_t n_open;
    ge_epoch_obs *ready; /* file : [head, head + n_ready) */
    size_t head, n_ready, cap_ready;
    bool has_last_closed;
    ge_epoch last_t;
    uint16_t last_id;
    uint64_t mixed_station_ids;
} ge_epoch_assembler;

void ge_epoch_assembler_init(ge_epoch_assembler *a);
void ge_epoch_assembler_free(ge_epoch_assembler *a);
/* `push(block)` : le bloc est consommé (vidé, même en cas d'erreur). *has_out vrai si une
 * époque est rendue dans *out (à libérer par l'appelant). */
[[nodiscard]] int ge_epoch_assembler_push(ge_epoch_assembler *a, ge_msm_block *block, ge_epoch_obs *out,
                                          bool *has_out);
/* `pop()` / `flush()` : vrai si une époque est rendue dans *out. */
bool ge_epoch_assembler_pop(ge_epoch_assembler *a, ge_epoch_obs *out);
bool ge_epoch_assembler_flush(ge_epoch_assembler *a, ge_epoch_obs *out);

/* ---- Encodage MSM7 ------------------------------------------------------------------------- */
typedef struct {
    gc_sat sat;
    gc_signal sig;
    int64_t cycles;
    bool has_since;
    ge_epoch since;
} ge_phase_offset;

typedef struct {
    ge_phase_offset *offsets;
    size_t n, cap;
} ge_msm7_encoder;

typedef struct {
    uint8_t data[GE_RTCM_MAX_PAYLOAD];
    size_t len;
} ge_payload;

typedef struct {
    ge_payload *items;
    size_t n;
} ge_payloads;

void ge_msm7_encoder_init(ge_msm7_encoder *e);
void ge_msm7_encoder_free(ge_msm7_encoder *e);
void ge_payloads_free(ge_payloads *p);
/* `phase_offset_cycles(sat, sig)` : GC_OK (*out) ou GC_NONE. */
[[nodiscard]] int ge_msm7_phase_offset_cycles(const ge_msm7_encoder *e, gc_sat sat, gc_signal sig, int64_t *out);
/* `Msm7Encoder::encode(epoch, station_id)` : charges utiles MSM7 (un message que rtcm-rs refuse
 * est omis, comme en Rust). GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_msm7_encode(ge_msm7_encoder *e, const ge_epoch_obs *epoch, uint16_t station_id, ge_payloads *out);
/* `encode_msm7(epoch, station_id)` (encodeur sans mémoire). */
[[nodiscard]] int ge_encode_msm7(const ge_epoch_obs *epoch, uint16_t station_id, ge_payloads *out);

#endif
