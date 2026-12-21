/* Port de `bits.rs`. */
#include "gnss_codec/gc_bits.h"

void gc_br_init(gc_bitreader *r, const uint8_t *data, size_t len)
{
    r->data = data;
    r->len = data ? len : 0;
    r->pos = 0;
}

size_t gc_br_pos(const gc_bitreader *r) { return r->pos; }

size_t gc_br_remaining(const gc_bitreader *r)
{
    size_t total;
    if (ckd_mul(&total, r->len, (size_t)8)) total = SIZE_MAX;
    return total > r->pos ? total - r->pos : 0;
}

bool gc_br_skip(gc_bitreader *r, size_t n)
{
    if (gc_br_remaining(r) < n) return false;
    r->pos += n;
    return true;
}

bool gc_br_u(gc_bitreader *r, size_t n, uint64_t *out)
{
    if (n > 64 || gc_br_remaining(r) < n) return false;
    uint64_t v = 0;
    for (size_t k = 0; k < n; k++) {
        uint8_t byte = r->data[r->pos / 8];
        unsigned bit = (byte >> (7 - (r->pos % 8))) & 1u;
        v = (v << 1) | bit;
        r->pos++;
    }
    if (out) *out = v;
    return true;
}

bool gc_br_i(gc_bitreader *r, size_t n, int64_t *out)
{
    uint64_t v;
    if (!gc_br_u(r, n, &v)) return false;
    int64_t s;
    if (n == 0) {
        s = 0;
    } else if (n == 64) {
        s = (v >> 63) ? -(int64_t)(~v) - 1 : (int64_t)v;
    } else {
        uint64_t sign = UINT64_C(1) << (n - 1);
        if (v & sign) {
            /* Extension de signe puis conversion modulo 2^64 sans débordement signé. */
            uint64_t ext = v | ~((UINT64_C(1) << n) - 1);
            s = -(int64_t)(~ext) - 1;
        } else {
            s = (int64_t)v;
        }
    }
    if (out) *out = s;
    return true;
}

bool gc_br_bool(gc_bitreader *r, bool *out)
{
    uint64_t v;
    if (!gc_br_u(r, 1, &v)) return false;
    if (out) *out = v == 1;
    return true;
}

bool gc_br_bytes(gc_bitreader *r, size_t len, uint8_t *out)
{
    for (size_t k = 0; k < len; k++) {
        uint64_t b;
        if (!gc_br_u(r, 8, &b)) return false;
        if (out) out[k] = (uint8_t)b;
    }
    return true;
}

void gc_bw_init(gc_bitwriter *w, uint8_t *buf, size_t cap)
{
    w->buf = buf;
    w->cap = buf ? cap : 0;
    w->nbits = 0;
    w->overflow = false;
}

static void put_bit(gc_bitwriter *w, unsigned bit)
{
    size_t idx = w->nbits / 8;
    if (w->nbits % 8 == 0) {
        if (idx < w->cap)
            w->buf[idx] = 0;
        else
            w->overflow = true;
    }
    if (bit && idx < w->cap) w->buf[idx] |= (uint8_t)(1u << (7 - (w->nbits % 8)));
    w->nbits++;
}

void gc_bw_u(gc_bitwriter *w, uint64_t v, size_t n)
{
    for (size_t k = n; k-- > 0;) put_bit(w, k < 64 ? (unsigned)((v >> k) & 1u) : 0u);
}

void gc_bw_i(gc_bitwriter *w, int64_t v, size_t n)
{
    uint64_t mask = n >= 64 ? UINT64_MAX : (UINT64_C(1) << n) - 1;
    gc_bw_u(w, (uint64_t)v & mask, n);
}

void gc_bw_bool(gc_bitwriter *w, bool b) { gc_bw_u(w, b ? 1u : 0u, 1); }

size_t gc_bw_len_bits(const gc_bitwriter *w) { return w->nbits; }

size_t gc_bw_len_bytes(const gc_bitwriter *w) { return (w->nbits + 7) / 8; }
