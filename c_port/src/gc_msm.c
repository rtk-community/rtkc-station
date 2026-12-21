/* Port de `msm.rs`. */
#include "gnss_codec/gc_msm.h"

#include "gnss_codec/gc_bits.h"

#include <string.h>

const char *gc_constellation_code(gc_constellation c)
{
    static const char *const codes[] = {"G", "R", "E", "S", "J", "C", "I"};
    return gc_constellation_valid((int)c) ? codes[c] : nullptr;
}

int gc_msm_kind(uint16_t msg_type, gc_constellation *c, uint8_t *level)
{
    if (msg_type < 1071 || msg_type > 1137) return GC_NONE;
    uint8_t lv = (uint8_t)(msg_type % 10);
    if (lv < 1 || lv > 7) return GC_NONE;
    gc_constellation k;
    switch (msg_type / 10) {
    case 107: k = GC_GPS; break;
    case 108: k = GC_GLONASS; break;
    case 109: k = GC_GALILEO; break;
    case 110: k = GC_SBAS; break;
    case 111: k = GC_QZSS; break;
    case 112: k = GC_BEIDOU; break;
    case 113: k = GC_NAVIC; break;
    default: return GC_NONE;
    }
    if (c) *c = k;
    if (level) *level = lv;
    return GC_OK;
}

#define IN(a, b) (sig >= (a) && sig <= (b))

const char *gc_signal_band(gc_constellation c, uint8_t sig)
{
    switch (c) {
    case GC_GPS:
        if (IN(2, 4) || IN(30, 32)) return "L1";
        if (IN(8, 17)) return "L2";
        if (IN(22, 24)) return "L5";
        return nullptr;
    case GC_GLONASS:
        if (IN(2, 3)) return "G1";
        if (IN(8, 9)) return "G2";
        return nullptr;
    case GC_GALILEO:
        if (IN(2, 6)) return "E1";
        if (IN(8, 12)) return "E6";
        if (IN(14, 16)) return "E5b";
        if (IN(18, 20)) return "E5";
        if (IN(22, 24)) return "E5a";
        return nullptr;
    case GC_BEIDOU:
        if (IN(2, 4)) return "B1I";
        if (IN(8, 10)) return "B3";
        if (IN(14, 16)) return "B2I";
        if (sig == 25) return "B2b";
        if (IN(22, 24)) return "B2a";
        if (IN(30, 32)) return "B1C";
        return nullptr;
    case GC_QZSS:
        if (sig == 2 || IN(30, 32)) return "L1";
        if (IN(9, 11)) return "L6";
        if (IN(15, 17)) return "L2";
        if (IN(22, 24)) return "L5";
        return nullptr;
    case GC_SBAS:
        if (sig == 2) return "L1";
        if (IN(22, 24)) return "L5";
        return nullptr;
    case GC_NAVIC:
        if (sig == 22) return "L5";
        if (sig == 8) return "S";
        return nullptr;
    default: return nullptr;
    }
}

#undef IN

int gc_decode_msm_header(const uint8_t *payload, size_t len, gc_msm_header *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    uint64_t v;
    gc_msm_header h;
    memset(&h, 0, sizeof h);
    if (!gc_br_u(&r, 12, &v)) return GC_NONE;
    h.msg_type = (uint16_t)v;
    if (gc_msm_kind(h.msg_type, &h.constellation, &h.level) != GC_OK) return GC_NONE;
    if (!gc_br_u(&r, 12, &v)) return GC_NONE;
    h.station_id = (uint16_t)v;
    if (h.constellation == GC_GLONASS) {
        h.epoch.kind = GC_EPOCH_GLONASS;
        if (!gc_br_u(&r, 3, &v)) return GC_NONE;
        h.epoch.day = (uint8_t)v;
        if (!gc_br_u(&r, 27, &v)) return GC_NONE;
        h.epoch.tod_ms = (uint32_t)v;
    } else {
        h.epoch.kind = h.constellation == GC_BEIDOU ? GC_EPOCH_BDS_TOW : GC_EPOCH_GPS_TOW;
        if (!gc_br_u(&r, 30, &v)) return GC_NONE;
        h.epoch.tow = (uint32_t)v;
    }
    if (!gc_br_bool(&r, &h.multiple_message)) return GC_NONE;
    if (!gc_br_skip(&r, 3 + 7 + 2 + 2 + 1 + 3)) return GC_NONE;
    uint64_t sat_mask, sig_mask, cell_mask;
    if (!gc_br_u(&r, 64, &sat_mask)) return GC_NONE;
    if (!gc_br_u(&r, 32, &sig_mask)) return GC_NONE;
    for (unsigned i = 0; i < 64; i++)
        if (sat_mask & (UINT64_C(1) << (63 - i))) h.satellites[h.n_satellites++] = (uint8_t)(i + 1);
    for (unsigned i = 0; i < 32; i++)
        if (sig_mask & (UINT64_C(1) << (31 - i))) h.signals[h.n_signals++] = (uint8_t)(i + 1);
    size_t ncell;
    if (ckd_mul(&ncell, h.n_satellites, h.n_signals) || ncell > 64) return GC_NONE;
    if (!gc_br_u(&r, ncell, &cell_mask)) return GC_NONE;
    uint32_t cnt = 0;
    while (cell_mask) {
        cell_mask &= cell_mask - 1;
        cnt++;
    }
    h.cells = cnt;
    *out = h;
    return GC_OK;
}

int gc_msm_bands(const gc_msm_header *h, const char *out[32], size_t *n)
{
    if (!h || !out || !n) return GC_ERR_NULL;
    size_t k = 0;
    for (size_t i = 0; i < h->n_signals && i < 32; i++) {
        const char *b = gc_signal_band(h->constellation, h->signals[i]);
        if (!b) continue;
        /* Insertion triée (ordre des octets, comme `sort_unstable` sur &str) sans doublon. */
        size_t j = 0;
        while (j < k && strcmp(out[j], b) < 0) j++;
        if (j < k && strcmp(out[j], b) == 0) continue;
        memmove(out + j + 1, out + j, (k - j) * sizeof *out);
        out[j] = b;
        k++;
    }
    *n = k;
    return GC_OK;
}
