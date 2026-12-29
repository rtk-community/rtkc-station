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

/* Également utilisé par les lecteurs de tables qui ne lient pas le décodeur. */
static inline bool gc_type_msm(unsigned t)
{
    return t >= 1071 && t <= 1137 && t % 10 >= 1 && t % 10 <= 7;
}

static inline bool gc_type_legacy_obs(unsigned t)
{
    return (t >= 1001 && t <= 1004) || (t >= 1009 && t <= 1012);
}

static inline bool gc_type_observation(unsigned t)
{
    return gc_type_legacy_obs(t) || gc_type_msm(t);
}

static inline bool gc_type_ssr_ou_igs(unsigned t)
{
    return (t >= 1057 && t <= 1068) || (t >= 1240 && t <= 1270) || t == 4076;
}

gc_family gc_family_of(uint16_t msg_type);
/* Nom sérialisé (serde `snake_case`) : « msm », « legacy_obs »… */
const char *gc_family_name(gc_family f);

#endif
