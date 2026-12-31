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

int gc_msm_observations(const uint8_t *payload, size_t len, gc_msm_header *out)
{
    if (!payload || !out) return GC_ERR_NULL;
    gc_msm_header h;
    if (gc_decode_msm_header(payload, len, &h) != GC_OK || !h.cells) return GC_NONE;
    if (h.epoch.kind == GC_EPOCH_GLONASS ? h.epoch.tod_ms >= 86400000 : h.epoch.tow >= 604800000)
        return GC_NONE;
    static const unsigned sat_bits[] = {0, 10, 10, 10, 18, 36, 18, 36};
    static const unsigned cell_bits[] = {0, 15, 27, 42, 48, 63, 65, 80};
    const size_t ns = h.n_satellites, ng = h.n_signals, mask = ns * ng;
    const unsigned lv = h.level;
    const size_t bits = 169 + mask + ns * sat_bits[lv] + h.cells * cell_bits[lv];
    /* Trop court : refusé. Un bourrage en trop après les cellules ne change rien. */
    if ((bits + 7) / 8 > len) return GC_NONE;

    gc_bitreader r;
    gc_br_init(&r, payload, len);
    uint64_t active;
    if (!gc_br_skip(&r, 169) || !gc_br_u(&r, mask, &active)) return GC_NONE;
    bool valid_range[64] = {0}, sats[64] = {0}, sigs[32] = {0};
    for (size_t i = 0; i < ns; i++) {
        uint64_t whole = 0;
        if (lv >= 4 && !gc_br_u(&r, 8, &whole)) return GC_NONE;
        valid_range[i] = whole != 255; /* DF397 */
    }
    if (!gc_br_skip(&r, ns * (sat_bits[lv] - (lv >= 4 ? 8u : 0u)))) return GC_NONE;
    /* Les mesures fines sont groupées par champ, dans l'ordre des cellules actives. */
    const unsigned widths[] = {lv == 2 ? 0u : (lv >= 6 ? 20u : 15u),
                               lv == 1 ? 0u : (lv >= 6 ? 24u : 22u)};
    bool measured[64] = {0};
    for (size_t j = 0; j < 2; j++) {
        unsigned w = widths[j];
        if (!w) continue;
        for (size_t i = 0; i < h.cells; i++) {
            uint64_t v;
            if (!gc_br_u(&r, w, &v)) return GC_NONE;
            if (v != (UINT64_C(1) << (w - 1))) measured[i] = true;
        }
    }
    size_t cell = 0;
    h.cells = 0;
    for (size_t k = 0; k < mask; k++) {
        if (!(active & (UINT64_C(1) << (mask - 1 - k)))) continue;
        if (!measured[cell++] || !valid_range[k / ng]) continue;
        sats[k / ng] = sigs[k % ng] = true;
        h.cells++;
    }
    if (!h.cells) return GC_NONE;
    h.n_satellites = h.n_signals = 0;
    for (size_t i = 0; i < ns; i++)
        if (sats[i]) h.satellites[h.n_satellites++] = h.satellites[i];
    for (size_t i = 0; i < ng; i++)
        if (sigs[i]) h.signals[h.n_signals++] = h.signals[i];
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
