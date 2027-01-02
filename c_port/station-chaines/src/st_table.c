/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "st_table.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_msm.h"
#include "gnss_codec/gc_station.h"
#include "../../station/src/st_util.h"
#include <math.h>
#include <string.h>

/* Statistiques bornées, après adaptation du flux local. Une cadence n'est
 * indiquée que si elle est représentable en secondes entières. */
static unsigned carriers(const gc_msm_header *h)
{
    const char *names[32];
    size_t count;
    if (gc_msm_bands(h, names, &count) != GC_OK) return 0;
    return count > 1 ? 2 : (unsigned)count;
}

void st_table_note(st_table *s, const uint8_t *f, size_t n, uint64_t now, const void *source)
{
    if (n < 8 || n > GC_MAX_FRAME || f[0] != GC_PREAMBLE || n != 6u + (f[1] & 3u) * 256 + f[2] ||
        gc_crc24q(f, n)) return;
    uint16_t t = gc_frame_msg_type(f, n);
    gc_msm_header h;
    gc_station_position pos;
    bool msm = gc_decode_msm_header(f + 3, n - 6, &h) == GC_OK;
    bool position = (t == 1005 || t == 1006) && gc_decode_1005(f + 3, n - 6, &pos) == GC_OK;
    bool identified = msm || position;
    uint16_t id = msm ? h.station_id : position ? pos.station_id : 0;
    if (!s->count || s->source != source || now - s->last >= 120000 ||
        (identified && s->identified && id != s->id)) *s = (st_table){.source = source, .start = now};
    if (identified) {
        s->identified = true;
        s->id = id;
    }
    if (position && hypot(hypot(pos.x, pos.y), pos.z) > 1000000) {
        gc_llh llh = gc_ecef_to_llh((gc_ecef){pos.x, pos.y, pos.z});
        s->lat = round(llh.lat * 10) / 10;
        s->lon = round(llh.lon * 10) / 10;
        s->position_at = now;
        s->positioned = true;
    }
    s->last = now;
    uint64_t sec = now / 1000;
    size_t bin = sec % 31;
    if (s->bins[bin].second != sec) {
        s->bins[bin].second = sec;
        s->bins[bin].bytes = 0;
    }
    s->bins[bin].bytes += n;
    size_t live = 0;
    for (size_t j = 0; j < s->count; j++)
        if (now - s->details[j].last < 120000) s->details[live++] = s->details[j];
    s->count = live;
    size_t i = 0;
    while (i < live && s->details[i].type < t) i++;
    if (i == live || s->details[i].type != t) {
        if (live == 64) return;
        memmove(s->details + i + 1, s->details + i, (live - i) * sizeof *s->details);
        s->details[i] = (st_detail){.type = t, .last = now};
        s->count++;
    }
    st_detail *d = s->details + i;
    if (now - d->last >= 50) {
        d->period = now - d->last;
        d->last = now;
    }
    if (msm) d->carriers = carriers(&h);
    if ((t >= 1001 && t <= 1004) || (t >= 1009 && t <= 1012))
        d->carriers = t == 1003 || t == 1004 || t >= 1011 ? 2 : 1;
}

static unsigned system_of(uint16_t t)
{
    if (t >= 1071 && t <= 1137 && t % 10 >= 1 && t % 10 <= 7) return 1u << (t / 10 - 107);
    if (t >= 1001 && t <= 1004) return 1;
    if (t >= 1009 && t <= 1012) return 2;
    return 0;
}

void st_table_describe(ge_ds *d, const st_lc_settings *s, const st_table *table, uint64_t now)
{
    static const char *const names[] = {"GPS", "GLO", "GAL", "SBAS", "QZS", "BDS", "IRNSS"};
    unsigned systems = 0, bands = 0;
    bool first = true;
    ge_ds_cat(d, ";RTCM 3;");
    for (size_t i = 0; i < table->count; i++) {
        const st_detail *item = table->details + i;
        if (now - item->last >= 120000) continue;
        systems |= system_of(item->type);
        if (item->carriers > bands) bands = item->carriers;
        if (!first) ge_ds_ch(d, ',');
        first = false;
        st_ds_printf(d, "%u", (unsigned)item->type);
        unsigned period = (unsigned)((item->period + 500) / 1000);
        if (period && item->period >= period * 1000 - 150 && item->period <= period * 1000 + 150)
            st_ds_printf(d, "(%u)", period);
    }
    st_ds_printf(d, ";%u;", bands);
    first = true;
    for (size_t i = 0; i < 7; i++) {
        if (!(systems & (1u << i))) continue;
        if (!first) ge_ds_ch(d, '+');
        ge_ds_cat(d, names[i]);
        first = false;
    }
    bool pos = table->positioned && now - table->position_at < 120000;
    ge_ds_cat(d, ";RTKC;;");
    ge_ds_fixed(d, pos ? table->lat : s->has_approx ? s->lat : 0, 0, 1);
    ge_ds_ch(d, ';');
    ge_ds_fixed(d, pos ? table->lon : s->has_approx ? s->lon : 0, 0, 1);
    uint64_t sec = now / 1000, elapsed = sec - table->start / 1000, bytes = 0;
    if (elapsed > 30) elapsed = 30;
    for (size_t i = 0; i < 31; i++) {
        uint64_t age = sec - table->bins[i].second;
        if (age && age <= elapsed) bytes += table->bins[i].bytes;
    }
    st_ds_printf(d, ";0;0;RTKC Station;none;%s;N;%llu;\r\nENDSOURCETABLE\r\n",
                 s->user ? "B" : "N", (unsigned long long)(elapsed ? bytes * 8 / elapsed : 0));
}
