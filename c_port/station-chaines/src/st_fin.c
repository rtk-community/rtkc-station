/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "st_fin.h"
#include "gnss_codec/gc_time.h"
#include "station/st_config.h"

bool st_fin_filter(const uint16_t *drop, size_t nd, const uint16_t *keep, size_t nk)
{
    if (!nd && !nk) return false;
    for (uint16_t t = 1071; t <= 1137; t++)
        if (gc_msm_kind(t, nullptr, nullptr) == GC_OK && !st_filter_passes(drop, nd, keep, nk, t)) return true;
    return false;
}

st_fin_key st_fin_read(const uint8_t *f, size_t n)
{
    gc_msm_header h;
    if (n < 28 || n > GC_MAX_FRAME || f[0] != GC_PREAMBLE ||
        n != 6u + ((f[1] & 3u) << 8) + f[2] ||
        gc_decode_msm_header(f + 3, n - 6, &h) != GC_OK) return (st_fin_key){0};
    /* RTCM 10403, longueurs en bits par satellite et par cellule active. */
    static const unsigned sat[] = {0, 10, 10, 10, 18, 36, 18, 36};
    static const unsigned cell[] = {0, 15, 27, 42, 48, 63, 65, 80};
    size_t bits = 169 + h.n_satellites * (h.n_signals + sat[h.level]) + h.cells * cell[h.level];
    if ((bits + 7) / 8 != n - 6 || gc_crc24q(f, n)) return (st_fin_key){0};
    int64_t t = h.epoch.tow;
    if (h.epoch.kind == GC_EPOCH_GLONASS) {
        if (h.epoch.tod_ms >= 86400000) return (st_fin_key){0};
        t = h.epoch.day * 86400000LL + h.epoch.tod_ms - 10800000 + 1000 * gc_current_gps_utc_leap_s();
    } else {
        if (t >= 604800000) return (st_fin_key){0};
        if (h.epoch.kind == GC_EPOCH_BDS_TOW) t += 14000;
    }
    return (st_fin_key){.station = h.station_id, .epoch = (t + 604800000) % 604800000,
                        .valid = true, .more = h.multiple_message,
                        .day_unknown = h.epoch.kind == GC_EPOCH_GLONASS && h.epoch.day == 7};
}

bool st_fin_same(st_fin_key a, st_fin_key b)
{
    if (!a.valid || !b.valid || a.station != b.station) return false;
    /* Jour GLONASS 7 : comparer les heures après conversion en temps GPS. */
    if (a.day_unknown || b.day_unknown) return a.epoch % 86400000 == b.epoch % 86400000;
    return a.epoch == b.epoch;
}

void st_fin_close(uint8_t *f, size_t n)
{
    if (n < 28) return;
    f[9] &= 0xfd; /* DF393, bit 54 de la charge */
    uint32_t crc = gc_crc24q(f, n - 3);
    f[n - 3] = (uint8_t)(crc >> 16);
    f[n - 2] = (uint8_t)(crc >> 8);
    f[n - 1] = (uint8_t)crc;
}
