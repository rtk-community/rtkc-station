/* Port de `station.rs`. */
#include "gnss_codec/gc_station.h"

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_rs.h"

#include <math.h>
#include <string.h>

static int64_t to_units(double v) { return gc_f64_as_i64(round(v * 10000.0)); }

/* Fin commune des encodeurs à tampon fourni. */
static int finish(const gc_bitwriter *w, size_t *out_len)
{
    if (out_len) *out_len = gc_bw_len_bytes(w);
    return w->overflow ? GC_ERR_BUF : GC_OK;
}

#define RD_U(n, dst)                                                                           \
    do {                                                                                       \
        uint64_t v_;                                                                           \
        if (!gc_br_u(&r, (n), &v_)) return GC_NONE;                                            \
        (dst) = v_;                                                                            \
    } while (0)
#define RD_I(n, dst)                                                                           \
    do {                                                                                       \
        int64_t v_;                                                                            \
        if (!gc_br_i(&r, (n), &v_)) return GC_NONE;                                            \
        (dst) = v_;                                                                            \
    } while (0)
#define RD_B(dst)                                                                              \
    do {                                                                                       \
        if (!gc_br_bool(&r, &(dst))) return GC_NONE;                                           \
    } while (0)

int gc_decode_1005(const uint8_t *payload, size_t len, gc_station_position *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    gc_station_position p;
    memset(&p, 0, sizeof p);
    uint64_t u;
    int64_t i;
    RD_U(12, u);
    p.msg_type = (uint16_t)u;
    if (p.msg_type != 1005 && p.msg_type != 1006) return GC_NONE;
    RD_U(12, u);
    p.station_id = (uint16_t)u;
    RD_U(6, u);
    p.itrf_year = (uint8_t)u;
    RD_B(p.gps);
    RD_B(p.glonass);
    RD_B(p.galileo);
    RD_B(p.non_physical);
    RD_I(38, i);
    p.x = (double)i * 1e-4;
    RD_B(p.single_oscillator);
    if (!gc_br_skip(&r, 1)) return GC_NONE;
    RD_I(38, i);
    p.y = (double)i * 1e-4;
    RD_U(2, u);
    p.quarter_cycle = (uint8_t)u;
    RD_I(38, i);
    p.z = (double)i * 1e-4;
    if (p.msg_type == 1006) {
        RD_U(16, u);
        p.has_antenna_height = true;
        p.antenna_height = (double)u * 1e-4;
    }
    *out = p;
    return GC_OK;
}

int gc_encode_1005(const gc_station_position *p, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!p || (!out && cap)) return GC_ERR_NULL;
    gc_bitwriter w;
    gc_bw_init(&w, out, cap);
    gc_bw_u(&w, p->has_antenna_height ? 1006 : 1005, 12);
    gc_bw_u(&w, p->station_id, 12);
    gc_bw_u(&w, p->itrf_year, 6);
    gc_bw_bool(&w, p->gps);
    gc_bw_bool(&w, p->glonass);
    gc_bw_bool(&w, p->galileo);
    gc_bw_bool(&w, p->non_physical);
    gc_bw_i(&w, to_units(p->x), 38);
    gc_bw_bool(&w, p->single_oscillator);
    gc_bw_u(&w, 0, 1);
    gc_bw_i(&w, to_units(p->y), 38);
    gc_bw_u(&w, p->quarter_cycle & 0x03u, 2);
    gc_bw_i(&w, to_units(p->z), 38);
    if (p->has_antenna_height) {
        int64_t h = to_units(p->antenna_height);
        if (h < 0) h = 0;
        if (h > 0xFFFF) h = 0xFFFF;
        gc_bw_u(&w, (uint64_t)h, 16);
    }
    return finish(&w, out_len);
}

int gc_rewrite_1005(const uint8_t *payload, size_t len, double x, double y, double z,
                    uint8_t *out, size_t cap, size_t *out_len)
{
    gc_station_position p;
    int rc = gc_decode_1005(payload, len, &p);
    if (rc != GC_OK) return rc;
    p.x = x;
    p.y = y;
    p.z = z;
    return gc_encode_1005(&p, out, cap, out_len);
}

void gc_rtcm_str_set(gc_rtcm_str *dst, const char *s, size_t len)
{
    if (!dst) return;
    if (!s) len = 0;
    if (len > GC_RTCM_STR_CAP - 1) len = GC_RTCM_STR_CAP - 1;
    if (len) memmove(dst->s, s, len);
    dst->s[len] = 0;
    dst->len = len;
}

/* `rtcm_string` : compteur 8 bits, octets, UTF-8 tolérant puis `trim`. */
static bool rtcm_string(gc_bitreader *r, gc_rtcm_str *dst)
{
    uint64_t n;
    uint8_t raw[255];
    if (!gc_br_u(r, 8, &n)) return false;
    if (!gc_br_bytes(r, (size_t)n, raw)) return false;
    char tmp[GC_RTCM_STR_CAP];
    size_t l;
    if (gc_utf8_lossy(raw, (size_t)n, tmp, sizeof tmp, &l) != GC_OK) return false;
    size_t a, e;
    gc_str_trim(tmp, l, &a, &e);
    gc_rtcm_str_set(dst, tmp + a, e - a);
    return true;
}

int gc_decode_1033(const uint8_t *payload, size_t len, gc_receiver_info *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    uint64_t u;
    RD_U(12, u);
    if (u != 1033) return GC_NONE;
    gc_receiver_info i;
    RD_U(12, u);
    i.station_id = (uint16_t)u;
    if (!rtcm_string(&r, &i.antenna)) return GC_NONE;
    RD_U(8, u);
    i.antenna_setup_id = (uint8_t)u;
    if (!rtcm_string(&r, &i.antenna_serial)) return GC_NONE;
    if (!rtcm_string(&r, &i.receiver)) return GC_NONE;
    if (!rtcm_string(&r, &i.firmware)) return GC_NONE;
    if (!rtcm_string(&r, &i.receiver_serial)) return GC_NONE;
    *out = i;
    return GC_OK;
}

static void put_str(gc_bitwriter *w, const gc_rtcm_str *s)
{
    size_t n = s->len < 31 ? s->len : 31;
    gc_bw_u(w, n, 8);
    for (size_t k = 0; k < n; k++) gc_bw_u(w, (uint8_t)s->s[k], 8);
}

int gc_encode_1033(const gc_receiver_info *i, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!i || (!out && cap)) return GC_ERR_NULL;
    gc_bitwriter w;
    gc_bw_init(&w, out, cap);
    gc_bw_u(&w, 1033, 12);
    gc_bw_u(&w, i->station_id, 12);
    put_str(&w, &i->antenna);
    gc_bw_u(&w, i->antenna_setup_id, 8);
    put_str(&w, &i->antenna_serial);
    put_str(&w, &i->receiver);
    put_str(&w, &i->firmware);
    put_str(&w, &i->receiver_serial);
    return finish(&w, out_len);
}

int gc_decode_1230(const uint8_t *payload, size_t len, gc_glonass_bias *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    uint64_t u, mask;
    RD_U(12, u);
    if (u != 1230) return GC_NONE;
    gc_glonass_bias b;
    memset(&b, 0, sizeof b);
    RD_U(12, u);
    b.station_id = (uint16_t)u;
    RD_B(b.aligned);
    RD_U(3, u);
    RD_U(4, mask);
    bool *has[4] = {&b.has_l1ca, &b.has_l1p, &b.has_l2ca, &b.has_l2p};
    double *val[4] = {&b.l1ca, &b.l1p, &b.l2ca, &b.l2p};
    for (int bit = 0; bit < 4; bit++) {
        if (mask & (1u << bit)) {
            int64_t i;
            RD_I(16, i);
            *has[bit] = true;
            *val[bit] = (double)i * 0.02;
        }
    }
    *out = b;
    return GC_OK;
}

int gc_encode_1230(const gc_glonass_bias *b, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!b || (!out && cap)) return GC_ERR_NULL;
    gc_bitwriter w;
    gc_bw_init(&w, out, cap);
    gc_bw_u(&w, 1230, 12);
    gc_bw_u(&w, b->station_id, 12);
    gc_bw_bool(&w, b->aligned);
    gc_bw_u(&w, 0, 3);
    const bool has[4] = {b->has_l1ca, b->has_l1p, b->has_l2ca, b->has_l2p};
    const double val[4] = {b->l1ca, b->l1p, b->l2ca, b->l2p};
    uint64_t mask = 0;
    for (int k = 0; k < 4; k++)
        if (has[k]) mask |= UINT64_C(1) << k;
    gc_bw_u(&w, mask, 4);
    for (int k = 0; k < 4; k++)
        if (has[k]) gc_bw_i(&w, gc_f64_as_i64(gc_clamp(round(val[k] / 0.02), -32768.0, 32767.0)), 16);
    return finish(&w, out_len);
}
