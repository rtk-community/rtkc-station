/* En-têtes MSM (1071–1137). Port de `msm.rs`. */
#ifndef GC_MSM_H
#define GC_MSM_H

#include "gc_common.h"

/* `Constellation::code()` : « G », « R »… ; NULL pour une valeur invalide. */
const char *gc_constellation_code(gc_constellation c);

/* `msm_kind` : GC_OK (constellation et niveau 1..7), GC_NONE si ce n'est pas un MSM. */
[[nodiscard]] int gc_msm_kind(uint16_t msg_type, gc_constellation *c, uint8_t *level);

/* `signal_band` : libellé statique de la bande, NULL si inconnue. */
const char *gc_signal_band(gc_constellation c, uint8_t sig);

typedef enum { GC_EPOCH_GPS_TOW = 0, GC_EPOCH_BDS_TOW = 1, GC_EPOCH_GLONASS = 2 } gc_epoch_kind;

/* `MsmEpoch`. GpsTow/BdsTow : `tow` ; Glonass : `day` et `tod_ms`. */
typedef struct {
    gc_epoch_kind kind;
    uint32_t tow;
    uint8_t day;
    uint32_t tod_ms;
} gc_msm_epoch;

/* `MsmHeader` (les vecteurs Rust sont des tableaux bornés : 64 satellites, 32 signaux). */
typedef struct {
    uint16_t msg_type;
    gc_constellation constellation;
    uint8_t level;
    uint16_t station_id;
    gc_msm_epoch epoch;
    bool multiple_message;
    uint8_t satellites[64];
    size_t n_satellites;
    uint8_t signals[32];
    size_t n_signals;
    uint32_t cells;
} gc_msm_header;

/* `decode_msm_header`. */
[[nodiscard]] int gc_decode_msm_header(const uint8_t *payload, size_t len, gc_msm_header *out);

/* MSM complet. Ne conserver que les satellites et signaux ayant une mesure non réservée.
 * Les fins vides restent lisibles par gc_decode_msm_header. */
[[nodiscard]] int gc_msm_observations(const uint8_t *payload, size_t len, gc_msm_header *out);

/* `MsmHeader::bands()` : bandes distinctes triées (ordre des octets) ; *n reçoit leur nombre
 * (32 au plus : `out` doit en contenir au moins 32). */
[[nodiscard]] int gc_msm_bands(const gc_msm_header *h, const char *out[32], size_t *n);

#endif
