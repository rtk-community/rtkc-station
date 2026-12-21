/* Identité des messages d'éphémérides RTCM 3. Port de `eph.rs`. */
#ifndef GC_EPH_H
#define GC_EPH_H

#include "gc_common.h"

/* `EPHEMERIS_TYPES`. */
extern const uint16_t GC_EPHEMERIS_TYPES[7];

bool gc_is_ephemeris(uint16_t msg_type);
/* `validity_s`. */
uint64_t gc_validity_s(uint16_t msg_type);

/* `EphId` (sys : lettre RINEX ASCII). */
typedef struct {
    uint16_t msg_type;
    char sys;
    uint8_t prn;
    uint32_t issue;
} gc_eph_id;

[[nodiscard]] int gc_ephemeris_id(const uint8_t *payload, size_t len, gc_eph_id *out);

#endif
