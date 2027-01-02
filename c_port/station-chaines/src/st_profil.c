/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "st_profil.h"
#include "gnss_codec/gc_bits.h"
#include <string.h>

/* RTCM 10403. DF407 exprime une borne inférieure en ms par plages de 32
 * valeurs. DF402 est le rang du dernier seuil de 32, 64, ... ms atteint. */
static unsigned lock4(unsigned x)
{
    if (x < 32) return 0;
    if (x >= 480) return 15;
    return x / 32;
}

static bool shorten(gc_bitreader *in, gc_bitwriter *out, size_t cells, int width, int bits)
{
    int64_t scale = INT64_C(1) << (width - bits), limit = INT64_C(1) << (bits - 1);
    for (size_t j = 0; j < cells; j++) {
        int64_t x;
        if (!gc_br_i(in, width, &x)) return false;
        int64_t q = (x + (x < 0 ? -scale : scale) / 2) / scale;
        if (x == -limit * scale) q = -limit; /* mesure absente */
        else if (q <= -limit || q >= limit) return false;
        gc_bw_i(out, q, bits);
    }
    return true;
}

static bool transfer(gc_bitreader *in, gc_bitwriter *out, size_t bits)
{
    while (bits) {
        size_t k = bits > 32 ? 32 : bits;
        uint64_t x;
        if (!gc_br_u(in, k, &x)) return false;
        gc_bw_u(out, x, k);
        bits -= k;
    }
    return true;
}

bool st_to_msm4(const uint8_t *f, size_t n, gc_frame *out)
{
    gc_msm_header h;
    if (n < 28 || gc_frame_msg_type(f, n) % 10 != 7 || !st_fin_read(f, n).valid ||
        gc_decode_msm_header(f + 3, n - 6, &h) != GC_OK || h.level != 7) return false;
    size_t sat = h.n_satellites, cells = h.cells;
    uint8_t buf[GC_MAX_PAYLOAD] = {0};
    gc_bitreader in;
    gc_bitwriter w;
    gc_br_init(&in, f + 3, n - 6);
    gc_bw_init(&w, buf, sizeof buf);
    gc_bw_u(&w, h.msg_type - 3, 12);
    if (!gc_br_skip(&in, 12) || !transfer(&in, &w, 157 + sat * h.n_signals) ||
        !transfer(&in, &w, sat * 8) || !gc_br_skip(&in, sat * 4) ||
        !transfer(&in, &w, sat * 10) || !gc_br_skip(&in, sat * 14) ||
        !shorten(&in, &w, cells, 20, 15) || !shorten(&in, &w, cells, 24, 22)) return false;
    for (size_t j = 0; j < cells; j++) {
        uint64_t lock;
        if (!gc_br_u(&in, 10, &lock) || lock > 704) return false;
        gc_bw_u(&w, lock4((unsigned)lock), 4);
    }
    if (!transfer(&in, &w, cells)) return false;
    for (size_t j = 0; j < cells; j++) {
        uint64_t cnr;
        if (!gc_br_u(&in, 10, &cnr)) return false;
        gc_bw_u(&w, cnr >= 1008 ? 63 : (cnr + 8) / 16, 6);
    }
    if (w.overflow || !gc_br_skip(&in, 15 * cells) || gc_br_remaining(&in) > 7) return false;
    return gc_encode_frame(buf, gc_bw_len_bytes(&w), out->raw, sizeof out->raw, &out->len) == GC_OK && out->len;
}

void st_rate_flush(st_rate *r, st_rate_send send, void *arg)
{
    for (size_t i = 0; i < r->count; i++) send(arg, r->held[i].raw, r->held[i].len, r->source);
    r->count = 0;
    r->last.valid = false;
}

void st_rate_feed(st_rate *r, const uint8_t *p, size_t n, uint64_t now, const void *source,
                  st_rate_send send, void *arg)
{
    st_fin_key key = st_fin_read(p, n);
    if (source != r->source || (r->count && (now - r->since >= ST_FIN_MS ||
        !st_fin_same(r->candidate, key) || r->count == 16))) st_rate_flush(r, send, arg);
    r->source = source;
    if (key.valid && r->last.valid && key.station == r->last.station &&
        key.epoch > r->last.epoch && key.epoch / 1000 == r->last.epoch / 1000) {
        if (!key.more) {
            r->count = 0; /* époque supplémentaire complète */
            return;
        }
        if (!r->count) {
            r->candidate = key;
            r->since = now;
        }
        gc_frame *slot = &r->held[r->count++];
        memcpy(slot->raw, p, n);
        slot->len = n;
        return;
    }
    send(arg, p, n, source);
    if (key.valid && !key.more) r->last = key;
}
