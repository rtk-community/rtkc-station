/* Port de `classify.rs` (fonction `family`). */
#include "gnss_codec/gc_classify.h"

#include "gnss_codec/gc_msm.h"
#include "gnss_codec/gc_ssr.h"

gc_family gc_family_of(uint16_t t)
{
    if (gc_msm_kind(t, nullptr, nullptr) == GC_OK) return GC_FAMILY_MSM;
    if (gc_rtcm_ssr_kind(t, nullptr, nullptr) == GC_OK) return GC_FAMILY_SSR;
    if ((t >= 1001 && t <= 1004) || (t >= 1009 && t <= 1012)) return GC_FAMILY_LEGACY_OBS;
    if ((t >= 1005 && t <= 1008) || t == 1033) return GC_FAMILY_STATION;
    if (t == 1019 || t == 1020 || t == 1041 || t == 1042 || t == 1044 || t == 1045 || t == 1046)
        return GC_FAMILY_EPHEMERIS;
    if (t == 1230) return GC_FAMILY_GLONASS_BIAS;
    if ((t >= 1014 && t <= 1017) || t == 1030 || t == 1031 || t == 1034 || t == 1035 ||
        (t >= 1037 && t <= 1039))
        return GC_FAMILY_NETWORK_RTK;
    if (t >= 1021 && t <= 1027) return GC_FAMILY_TRANSFORMATION;
    if (t == GC_IGS_SSR_MSG) return GC_FAMILY_IGS_SSR;
    if (t >= 4001 && t <= 4095) return GC_FAMILY_PROPRIETARY;
    return GC_FAMILY_OTHER;
}

const char *gc_family_name(gc_family f)
{
    static const char *const names[] = {
        "msm", "legacy_obs", "station", "ephemeris", "glonass_bias", "ssr",
        "igs_ssr", "network_rtk", "transformation", "proprietary", "other",
    };
    return ((int)f >= 0 && f <= GC_FAMILY_OTHER) ? names[f] : nullptr;
}
