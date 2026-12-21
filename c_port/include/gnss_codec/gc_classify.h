/* Famille fonctionnelle d'un numéro de message RTCM3. Port de `classify::family`.
 * `classify::decode_full_json` n'est pas porté (voir README : il sérialise en JSON les
 * structures de la crate rtcm-rs pour tous les messages RTCM 3.4). */
#ifndef GC_CLASSIFY_H
#define GC_CLASSIFY_H

#include "gc_common.h"

typedef enum {
    GC_FAMILY_MSM = 0,
    GC_FAMILY_LEGACY_OBS,
    GC_FAMILY_STATION,
    GC_FAMILY_EPHEMERIS,
    GC_FAMILY_GLONASS_BIAS,
    GC_FAMILY_SSR,
    GC_FAMILY_IGS_SSR,
    GC_FAMILY_NETWORK_RTK,
    GC_FAMILY_TRANSFORMATION,
    GC_FAMILY_PROPRIETARY,
    GC_FAMILY_OTHER
} gc_family;

gc_family gc_family_of(uint16_t msg_type);
/* Nom sérialisé (serde `snake_case`) : « msm », « legacy_obs »… */
const char *gc_family_name(gc_family f);

#endif
