/* Données brutes Septentrio : port de crates/gnss-engine/src/sbf.rs et rxhealth.rs (lot 2d). */
#include "gnss_engine/ge_sbf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_rs.h"

static uint16_t u2le(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u4le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static double f8le(const uint8_t *p)
{
    uint64_t u = 0;
    for (int i = 7; i >= 0; i--) u = (u << 8) | p[i];
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static bool cat(ge_bytes *b, const void *p, size_t n)
{
    size_t need = b->n + n;
    if (need > b->cap) {
        size_t nc = b->cap ? b->cap : 64;
        while (nc < need) nc *= 2;
        uint8_t *q = realloc(b->b, nc);
        if (!q) return false;
        b->b = q;
        b->cap = nc;
    }
    if (n) memcpy(b->b + b->n, p, n);
    b->n += n;
    return true;
}

static void drain(ge_bytes *b, size_t k)
{
    if (k > b->n) k = b->n;
    memmove(b->b, b->b + k, b->n - k);
    b->n -= k;
}

uint16_t ge_sbf_crc16(const uint8_t *d, size_t n)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint16_t)(d[i] << 8);
        for (int k = 0; k < 8; k++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

int ge_sbf_block(uint16_t id, uint8_t rev, const uint8_t *body, size_t n, ge_bytes *out)
{
    if ((!body && n) || !out) return GC_ERR_NULL;
    size_t len = (8 + n + 3) / 4 * 4;
    uint8_t *b = calloc(len, 1);
    if (!b) return GC_ERR_NOMEM;
    b[0] = '$';
    b[1] = '@';
    uint16_t h = (uint16_t)((id & 0x1FFF) | (uint16_t)rev << 13);
    b[4] = (uint8_t)h;
    b[5] = (uint8_t)(h >> 8);
    b[6] = (uint8_t)len;
    b[7] = (uint8_t)(len >> 8);
    if (n) memcpy(b + 8, body, n);
    uint16_t crc = ge_sbf_crc16(b + 4, len - 4);
    b[2] = (uint8_t)crc;
    b[3] = (uint8_t)(crc >> 8);
    *out = (ge_bytes){b, len, len};
    return GC_OK;
}

uint16_t ge_sbf_block_id(const uint8_t *b, size_t n) { return b && n >= 6 ? u2le(b + 4) & 0x1FFF : 0; }

int ge_sbf_block_time(const uint8_t *b, size_t n, ge_epoch *t)
{
    if (!b || n < 14) return GC_NONE;
    uint32_t tow = u4le(b + 8);
    uint16_t wn = u2le(b + 12);
    if (tow == UINT32_MAX || wn == UINT16_MAX) return GC_NONE;
    *t = ge_epoch_from_gps(wn, (double)tow / 1000.0);
    return GC_OK;
}

int ge_sbf_parse_pvt_geodetic(const uint8_t *b, size_t n, double *lat, double *lon, double *h)
{
    if (ge_sbf_block_id(b, n) != GE_SBF_PVT_GEODETIC || n < 40) return GC_NONE;
    if ((b[14] & 0x0F) == 0) return GC_NONE;
    double la = f8le(b + 16), lo = f8le(b + 24), hh = f8le(b + 32);
#define OKV(v) (isfinite(v) && (v) > -1e10)
    if (!(OKV(la) && OKV(lo) && OKV(hh) && fabs(hh) < 1e5)) return GC_NONE;
#undef OKV
    *lat = la * (180.0 / 3.141592653589793);
    *lon = lo * (180.0 / 3.141592653589793);
    *h = hh;
    return GC_OK;
}

int ge_sbf_sat_of(uint8_t v, gc_sat *s)
{
    int sys = -1, prn = 0;
    if (v >= 1 && v <= 37) sys = GC_GPS, prn = v;
    else if (v >= 38 && v <= 61) sys = GC_GLONASS, prn = v - 37;
    else if (v >= 63 && v <= 68) sys = GC_GLONASS, prn = v - 38;
    else if (v >= 71 && v <= 106) sys = GC_GALILEO, prn = v - 70;
    else if (v >= 120 && v <= 140) sys = GC_SBAS, prn = v - 100;
    else if (v >= 141 && v <= 180) sys = GC_BEIDOU, prn = v - 140;
    else if (v >= 181 && v <= 190) sys = GC_QZSS, prn = v - 180;
    else if (v >= 191 && v <= 197) sys = GC_NAVIC, prn = v - 190;
    else if (v >= 198 && v <= 215) sys = GC_SBAS, prn = v - 157;
    else if (v >= 216 && v <= 222) sys = GC_NAVIC, prn = v - 208;
    else if (v >= 223 && v <= 245) sys = GC_BEIDOU, prn = v - 182;
    if (sys < 0) return GC_NONE;
    *s = (gc_sat){(gc_constellation)sys, (uint8_t)prn};
    return GC_OK;
}

static uint8_t sat_add(uint8_t a, unsigned b) { return a + b > 255 ? 255 : (uint8_t)(a + b); }

static uint8_t svid_of(gc_sat s)
{
    switch (s.sys) {
    case GC_GPS: return s.prn;
    case GC_GLONASS: return sat_add(s.prn, 37);
    case GC_GALILEO: return sat_add(s.prn, 70);
    case GC_SBAS: return sat_add(s.prn, 100);
    case GC_BEIDOU: return s.prn <= 40 ? sat_add(s.prn, 140) : sat_add(s.prn, 182);
    case GC_QZSS: return sat_add(s.prn, 180);
    default: return sat_add(s.prn, 190);
    }
}

int ge_sbf_signal_of(uint8_t sig, gc_constellation *sys, gc_signal *out)
{
    static const struct {
        int8_t sys;
        uint8_t band;
        char attr;
    } T[35] = {{GC_GPS, 1, 'C'},     {GC_GPS, 1, 'W'},     {GC_GPS, 2, 'W'},     {GC_GPS, 2, 'L'},     {GC_GPS, 5, 'Q'},
               {GC_GPS, 1, 'L'},     {GC_QZSS, 1, 'C'},    {GC_QZSS, 2, 'L'},    {GC_GLONASS, 1, 'C'}, {GC_GLONASS, 1, 'P'},
               {GC_GLONASS, 2, 'P'}, {GC_GLONASS, 2, 'C'}, {GC_GLONASS, 3, 'Q'}, {GC_BEIDOU, 1, 'P'},  {GC_BEIDOU, 5, 'P'},
               {GC_NAVIC, 5, 'A'},   {-1, 0, 0},           {GC_GALILEO, 1, 'C'}, {-1, 0, 0},           {GC_GALILEO, 6, 'C'},
               {GC_GALILEO, 5, 'Q'}, {GC_GALILEO, 7, 'Q'}, {GC_GALILEO, 8, 'Q'}, {-1, 0, 0},           {GC_SBAS, 1, 'C'},
               {GC_SBAS, 5, 'I'},    {GC_QZSS, 5, 'Q'},    {GC_QZSS, 6, 'L'},    {GC_BEIDOU, 2, 'I'},  {GC_BEIDOU, 7, 'I'},
               {GC_BEIDOU, 6, 'I'},  {-1, 0, 0},           {GC_QZSS, 1, 'L'},    {GC_QZSS, 1, 'Z'},    {GC_BEIDOU, 7, 'D'}};
    if (sig >= 35 || T[sig].sys < 0) return GC_NONE;
    *sys = (gc_constellation)T[sig].sys;
    *out = (gc_signal){T[sig].band, (uint32_t)T[sig].attr};
    return GC_OK;
}

static bool sig_of(gc_constellation sys, gc_signal sig, uint8_t *out)
{
    for (uint8_t i = 0; i < 40; i++) {
        gc_constellation s;
        gc_signal g;
        if (ge_sbf_signal_of(i, &s, &g) == GC_OK && s == sys && gc_signal_eq(g, sig)) {
            *out = i;
            return true;
        }
    }
    return false;
}

static int64_t sext(uint8_t v, unsigned n)
{
    int64_t x = (int64_t)v & (((int64_t)1 << n) - 1);
    return (x >> (n - 1)) == 1 ? x - ((int64_t)1 << n) : x;
}

static bool cn0(uint8_t raw, uint8_t sig, double *v)
{
    if (raw == 255) return false;
    *v = (double)raw * 0.25 + ((sig == 1 || sig == 2) ? 0.0 : 10.0);
    return true;
}

/* ---- Tramage ------------------------------------------------------------------------------------ */
void ge_sbf_deframer_free(ge_sbf_deframer *d)
{
    if (d) ge_bytes_free(&d->buf);
}

int ge_sbf_deframer_push(ge_sbf_deframer *d, const uint8_t *data, size_t n)
{
    if (!d || (!data && n)) return GC_ERR_NULL;
    if (!cat(&d->buf, data, n)) return GC_ERR_NOMEM;
    if (d->buf.n > 4 * (size_t)GE_SBF_MAX_BLOCK) drain(&d->buf, d->buf.n - 2 * (size_t)GE_SBF_MAX_BLOCK);
    return GC_OK;
}

int ge_sbf_deframer_next(ge_sbf_deframer *d, ge_bytes *out)
{
    for (;;) {
        ge_bytes *b = &d->buf;
        size_t start = SIZE_MAX;
        for (size_t i = 0; i + 1 < b->n; i++)
            if (b->b[i] == '$' && b->b[i + 1] == '@') {
                start = i;
                break;
            }
        if (start == SIZE_MAX) {
            bool keep = b->n > 0 && b->b[b->n - 1] == '$';
            b->n = 0;
            if (keep) {
                b->b[0] = '$';
                b->n = 1;
            }
            return GC_NONE;
        }
        if (start > 0) drain(b, start);
        if (b->n < 8) return GC_NONE;
        size_t len = u2le(b->b + 6);
        if (len < 8 || len % 4 != 0) {
            drain(b, 2);
            continue;
        }
        if (b->n < len) return GC_NONE;
        if (ge_sbf_crc16(b->b + 4, len - 4) != u2le(b->b + 2)) {
            d->crc_errors++;
            drain(b, 2);
            continue;
        }
        uint8_t *p = malloc(len);
        if (!p) return GC_ERR_NOMEM;
        memcpy(p, b->b, len);
        drain(b, len);
        d->blocks++;
        *out = (ge_bytes){p, len, len};
        return GC_OK;
    }
}

/* ---- MeasEpoch -------------------------------------------------------------------------------------- */
typedef struct {
    ge_obs_signal *v;
    size_t n;
} sigs_t;

static int push_sig(sigs_t *s, ge_lock_map *lock, gc_sat sat, gc_signal sig, bool hc, double code, bool hp, double phase,
                    bool hd, double dop, bool hn, double cnr, bool hl, uint32_t lk, bool half)
{
    bool slip = false;
    if (hp && hl) {
        bool had;
        uint32_t prev;
        if (ge_lock_map_insert(lock, sat, sig, lk, &had, &prev) != GC_OK) return GC_ERR_NOMEM;
        slip = had && lk < prev;
    }
    if (!hc && !hp) return GC_OK;
    ge_obs_signal o = {.sig = sig, .has_code = hc, .code = code, .has_phase = hp, .phase = phase, .has_doppler = hd,
                       .doppler = dop, .has_cnr = hn, .cnr = cnr, .slip = slip, .half_cycle = hp && half};
    if (hp && hl) {
        o.has_lock = true;
        o.lock_ms = (uint64_t)lk * 1000;
    }
    ge_obs_signal *q = realloc(s->v, (s->n + 1) * sizeof *q);
    if (!q) return GC_ERR_NOMEM;
    s->v = q;
    s->v[s->n++] = o;
    return GC_OK;
}

static int sat_block(const uint8_t *t1, size_t len1, const uint8_t *t2s, size_t t2n, size_t len2, size_t n2,
                     ge_lock_map *lock, ge_epoch_obs *e)
{
    (void)len1;
    uint8_t typ = t1[1], ant = typ >> 5, sig = typ & 0x1F, info = t1[18];
    if (sig == 31) sig = (uint8_t)((info >> 3) + 32);
    if (ant != 0) return GC_OK;
    gc_sat sat;
    gc_constellation sys;
    gc_signal s1;
    if (ge_sbf_sat_of(t1[2], &sat) != GC_OK || ge_sbf_signal_of(sig, &sys, &s1) != GC_OK || sys != sat.sys) return GC_OK;
    bool has_fcn = sig >= 8 && sig <= 11;
    int8_t fcn = has_fcn ? (int8_t)((int8_t)(info >> 3) - 8) : 0;
    double f1 = 0, f2 = 0;
    bool hf1 = gc_frequency(sys, s1.band, has_fcn, fcn, &f1) == GC_OK;
    uint64_t code_msb = t1[3] & 0x0F, code_lsb = u4le(t1 + 4);
    int32_t dop = (int32_t)u4le(t1 + 8);
    uint16_t car_lsb = u2le(t1 + 12);
    int8_t car_msb = (int8_t)t1[14];
    uint16_t lk = u2le(t1 + 16);
    bool hp1 = code_msb != 0 || code_lsb != 0;
    double p1 = (double)code_msb * 4294967.296 + (double)code_lsb * 0.001;
    bool hd1 = dop != INT32_MIN;
    double d1 = (double)dop * 1e-4;
    bool hl1 = hp1 && hf1 && (car_msb != -128 || car_lsb != 0);
    double l1 = hl1 ? p1 * f1 / GC_C + (double)car_msb * 65.536 + (double)car_lsb * 0.001 : 0.0;
    sigs_t sv = {0};
    double cn = 0.0;
    bool hcn = cn0(t1[15], sig, &cn);
    int rc = push_sig(&sv, lock, sat, s1, hp1, p1, hl1, l1, hd1, d1, hcn, cn, lk != 65535, lk, (info & 4) != 0);
    for (size_t j = 0; rc == GC_OK && j < n2; j++) {
        if (j * len2 + len2 > t2n || len2 < 12) break;
        const uint8_t *t2 = t2s + j * len2;
        uint8_t typ2 = t2[0], ant2 = typ2 >> 5, sig2 = typ2 & 0x1F, info2 = t2[5];
        if (sig2 == 31) sig2 = (uint8_t)((info2 >> 3) + 32);
        if (ant2 != 0) continue;
        gc_constellation sys2;
        gc_signal s2;
        if (ge_sbf_signal_of(sig2, &sys2, &s2) != GC_OK || sys2 != sys) continue;
        bool hf2 = gc_frequency(sys, s2.band, has_fcn, fcn, &f2) == GC_OK;
        uint8_t offs = t2[3];
        int64_t code_off_msb = sext(offs, 3), dop_off_msb = sext(offs >> 3, 5);
        int8_t car_msb2 = (int8_t)t2[4];
        double code_off_lsb = (double)u2le(t2 + 6);
        uint16_t car_lsb2 = u2le(t2 + 8);
        double dop_off_lsb = (double)u2le(t2 + 10);
        bool hp2 = hp1 && (code_off_msb != -4 || code_off_lsb != 0.0);
        double pp2 = hp2 ? p1 + (double)code_off_msb * 65.536 + code_off_lsb * 0.001 : 0.0;
        bool hl2 = hp2 && hf2 && (car_msb2 != -128 || car_lsb2 != 0);
        double l2 = hl2 ? pp2 * f2 / GC_C + (double)car_msb2 * 65.536 + (double)car_lsb2 * 0.001 : 0.0;
        bool hd2 = hd1 && hf1 && hf2 && (dop_off_msb != -16 || dop_off_lsb != 0.0);
        double d2 = hd2 ? d1 * f2 / f1 + (double)dop_off_msb * 6.5536 + dop_off_lsb * 1e-4 : 0.0;
        double cn2 = 0.0;
        bool hcn2 = cn0(t2[2], sig2, &cn2);
        rc = push_sig(&sv, lock, sat, s2, hp2, pp2, hl2, l2, hd2, d2, hcn2, cn2, t2[1] != 255, t2[1], (info2 & 4) != 0);
    }
    if (rc != GC_OK || sv.n == 0) {
        free(sv.v);
        return rc;
    }
    for (size_t i = 0; i < e->n_sats; i++)
        if (e->sats[i].sat.sys == sat.sys && e->sats[i].sat.prn == sat.prn) {
            for (size_t k = 0; k < sv.n && rc == GC_OK; k++) rc = ge_sat_obs_push(&e->sats[i], &sv.v[k]);
            free(sv.v);
            return rc;
        }
    ge_sat_obs so = {.sat = sat, .has_glo_channel = has_fcn, .glo_channel = fcn, .signals = sv.v, .n_signals = sv.n,
                     .cap_signals = sv.n};
    rc = ge_epoch_obs_push(e, &so);
    free(sv.v);
    return rc;
}

int ge_sbf_parse_meas_epoch(const uint8_t *b, size_t n, uint16_t station_id, ge_lock_map *lock, ge_epoch_obs *out)
{
    if ((!b && n) || !lock || !out) return GC_ERR_NULL;
    ge_epoch t;
    if (ge_sbf_block_time(b, n, &t) != GC_OK || n < 20) return GC_NONE;
    size_t n1 = b[14], len1 = b[15], len2 = b[16];
    uint8_t flags = b[17];
    if ((flags & 0x80) || len1 < 20 || (len2 > 0 && len2 < 12)) return GC_NONE;
    ge_epoch_obs e = {.t = t, .station_id = station_id};
    size_t p = 20;
    for (size_t k = 0; k < n1; k++) {
        if (p + len1 > n) break;
        const uint8_t *t1 = b + p;
        size_t n2 = t1[19];
        size_t next = p + len1 + len2 * n2;
        size_t s = p + len1 < n ? p + len1 : n, en = next < n ? next : n;
        int rc = sat_block(t1, len1, b + s, en > s ? en - s : 0, len2, n2, lock, &e);
        if (rc != GC_OK) {
            ge_epoch_obs_free(&e);
            return rc;
        }
        p = next;
    }
    /* tri stable des satellites, signaux par (bande, code), doublons consécutifs retirés */
    for (size_t i = 1; i < e.n_sats; i++) {
        ge_sat_obs x = e.sats[i];
        size_t j = i;
        while (j > 0 && gc_sat_cmp(e.sats[j - 1].sat, x.sat) > 0) {
            e.sats[j] = e.sats[j - 1];
            j--;
        }
        e.sats[j] = x;
    }
    for (size_t s = 0; s < e.n_sats; s++) {
        ge_sat_obs *so = &e.sats[s];
        for (size_t i = 1; i < so->n_signals; i++) {
            ge_obs_signal x = so->signals[i];
            size_t j = i;
            while (j > 0 && (so->signals[j - 1].sig.band > x.sig.band ||
                             (so->signals[j - 1].sig.band == x.sig.band && so->signals[j - 1].sig.attr > x.sig.attr))) {
                so->signals[j] = so->signals[j - 1];
                j--;
            }
            so->signals[j] = x;
        }
        size_t w = 0;
        for (size_t i = 0; i < so->n_signals; i++)
            if (w == 0 || !gc_signal_eq(so->signals[w - 1].sig, so->signals[i].sig)) so->signals[w++] = so->signals[i];
        so->n_signals = w;
    }
    *out = e;
    return GC_OK;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static double freq_or1(gc_constellation sys, uint8_t band, const ge_sat_obs *s)
{
    double f;
    return gc_frequency(sys, band, s->has_glo_channel, s->glo_channel, &f) == GC_OK ? f : 1.0;
}

static uint8_t cnr_byte(const ge_obs_signal *o, uint8_t sig)
{
    if (!o->has_cnr) return 255;
    double off = (sig == 1 || sig == 2) ? 0.0 : 10.0;
    return gc_f64_as_u8(gc_clamp(round((o->cnr - off) / 0.25), 0.0, 254.0));
}

int ge_sbf_encode_meas_epoch(const ge_epoch_obs *e, ge_bytes *out)
{
    if (!e || !out) return GC_ERR_NULL;
    int64_t wn;
    double tow;
    ge_epoch_to_gps(e->t, &wn, &tow);
    ge_bytes body = {0}, subs = {0};
    uint8_t h[12] = {0};
    put32(h, gc_f64_as_u32(round(tow * 1000.0)));
    put16(h + 4, (uint16_t)wn);
    uint8_t n1 = 0;
    int rc = GC_OK;
    uint8_t *ids = nullptr;
    const ge_obs_signal **sel = nullptr;
    for (size_t ch = 0; ch < e->n_sats && rc == GC_OK; ch++) {
        const ge_sat_obs *s = &e->sats[ch];
        free(ids);
        free(sel);
        ids = malloc(s->n_signals + 1);
        sel = malloc((s->n_signals + 1) * sizeof *sel);
        if (!ids || !sel) {
            rc = GC_ERR_NOMEM;
            break;
        }
        size_t ns = 0;
        for (size_t q = 0; q < s->n_signals; q++) {
            uint8_t id;
            if (!sig_of(s->sat.sys, s->signals[q].sig, &id) || !s->signals[q].has_code) continue;
            ids[ns] = id;
            sel[ns++] = &s->signals[q];
        }
        if (ns == 0) continue;
        const ge_obs_signal *o1 = sel[0];
        uint8_t sig1 = ids[0];
        double p1 = o1->code;
        double f1 = freq_or1(s->sat.sys, o1->sig.band, s);
        uint8_t t1[20] = {0};
        t1[0] = (uint8_t)ch;
        t1[1] = sig1 < 31 ? sig1 : 31;
        t1[2] = svid_of(s->sat);
        uint64_t mm = gc_f64_as_u64(round(p1 / 0.001));
        double p1q = (double)mm * 0.001;
        t1[3] = (uint8_t)((mm >> 32) & 0x0F);
        put32(t1 + 4, (uint32_t)(mm & 0xFFFFFFFF));
        int32_t dop = o1->has_doppler ? (int32_t)gc_f64_as_i64(round(o1->doppler / 1e-4)) : INT32_MIN;
        if (o1->has_doppler) {
            double r = round(o1->doppler / 1e-4);
            dop = r != r ? 0 : r >= 2147483647.0 ? INT32_MAX : r <= -2147483648.0 ? INT32_MIN : (int32_t)r;
        }
        put32(t1 + 8, (uint32_t)dop);
        int8_t cm = -128;
        uint16_t cl = 0;
        if (o1->has_phase) {
            int64_t off = gc_f64_as_i64(round((o1->phase - p1q * f1 / GC_C) / 0.001));
            cm = (int8_t)(uint8_t)(off >> 16);
            cl = (uint16_t)(off & 0xFFFF);
        }
        put16(t1 + 12, cl);
        t1[14] = (uint8_t)cm;
        t1[15] = cnr_byte(o1, sig1);
        uint16_t lock_s = o1->has_lock ? (uint16_t)(o1->lock_ms / 1000 < 65534 ? o1->lock_ms / 1000 : 65534) : 65535;
        put16(t1 + 16, lock_s);
        uint8_t info = (uint8_t)(o1->half_cycle << 2);
        if (s->sat.sys == GC_GLONASS) {
            info |= (uint8_t)((uint8_t)((s->has_glo_channel ? s->glo_channel : 0) + 8) << 3);
        } else if (sig1 >= 32) {
            t1[1] = 31;
            info |= (uint8_t)((sig1 - 32) << 3);
        }
        t1[18] = info;
        t1[19] = (uint8_t)(ns - 1);
        if (!cat(&subs, t1, 20)) {
            rc = GC_ERR_NOMEM;
            break;
        }
        for (size_t k = 1; k < ns; k++) {
            const ge_obs_signal *o = sel[k];
            uint8_t sig = ids[k];
            uint8_t t2[12] = {0};
            t2[0] = sig < 31 ? sig : 31;
            t2[1] = o->has_lock ? (uint8_t)(o->lock_ms / 1000 < 254 ? o->lock_ms / 1000 : 254) : 255;
            t2[2] = cnr_byte(o, sig);
            double fo = freq_or1(s->sat.sys, o->sig.band, s);
            int64_t co = gc_f64_as_i64(round((o->code - p1) / 0.001));
            double dd1 = o1->has_doppler ? o1->doppler : 0.0;
            int64_t dof = o->has_doppler ? gc_f64_as_i64(round((o->doppler - dd1 * fo / f1) / 1e-4)) : -(16 << 16);
            t2[3] = (uint8_t)(((uint8_t)(co >> 16) & 0x07) | (uint8_t)(((uint8_t)(dof >> 16) & 0x1F) << 3));
            int8_t cm2 = -128;
            uint16_t cl2 = 0;
            if (o->has_phase) {
                double p2q = p1q + (double)co * 0.001;
                int64_t off = gc_f64_as_i64(round((o->phase - p2q * fo / GC_C) / 0.001));
                cm2 = (int8_t)(uint8_t)(off >> 16);
                cl2 = (uint16_t)(off & 0xFFFF);
            }
            t2[4] = (uint8_t)cm2;
            uint8_t info2 = (uint8_t)(o->half_cycle << 2);
            if (sig >= 32) {
                t2[0] = 31;
                info2 |= (uint8_t)((sig - 32) << 3);
            }
            t2[5] = info2;
            put16(t2 + 6, (uint16_t)(co & 0xFFFF));
            put16(t2 + 8, cl2);
            put16(t2 + 10, (uint16_t)(dof & 0xFFFF));
            if (!cat(&subs, t2, 12)) {
                rc = GC_ERR_NOMEM;
                break;
            }
        }
        n1++;
    }
    free(ids);
    free(sel);
    if (rc == GC_OK) {
        h[6] = n1;
        h[7] = 20;
        h[8] = 12;
        if (!cat(&body, h, 12) || !cat(&body, subs.b, subs.n)) rc = GC_ERR_NOMEM;
    }
    if (rc == GC_OK) rc = ge_sbf_block(GE_SBF_MEAS_EPOCH, 1, body.b, body.n, out);
    ge_bytes_free(&body);
    ge_bytes_free(&subs);
    return rc;
}

/* ---- Navigation brute ----------------------------------------------------------------------------------- */
static bool words(const uint8_t *b, size_t n, size_t k, uint32_t *w)
{
    for (size_t i = 0; i < k; i++) {
        if (24 + 4 * i > n) return false;
        w[i] = u4le(b + 20 + 4 * i);
    }
    return true;
}

static void packed(const uint32_t *w, size_t nw, uint8_t *out, size_t bytes)
{
    size_t m = bytes > 4 * nw ? bytes : 4 * nw;
    uint8_t tmp[64] = {0};
    for (size_t i = 0; i < nw; i++) ge_setbitu(tmp, m, 32 * i, 32, w[i]);
    memcpy(out, tmp, bytes);
}

static int navigation(ge_nav_decoder *nav, const uint8_t *b, size_t n, ge_ephemeris *out)
{
    ge_epoch near;
    if (ge_sbf_block_time(b, n, &near) != GC_OK || n < 15) return GC_NONE;
    gc_sat sat;
    if (ge_sbf_sat_of(b[14], &sat) != GC_OK) return GC_NONE;
    if (n < 16 || b[15] == 0) return GC_NONE;
    uint32_t w[10];
    switch (ge_sbf_block_id(b, n)) {
    case GE_SBF_GPS_RAW_CA:
    case GE_SBF_QZS_RAW_L1CA: {
        if (!words(b, n, 10, w)) return GC_NONE;
        uint8_t bits[30] = {0};
        for (size_t i = 0; i < 10; i++) ge_setbitu(bits, 30, 24 * i, 24, (w[i] >> 6) & 0xFFFFFF);
        return ge_nav_lnav(nav, sat, bits, near, out);
    }
    case GE_SBF_GAL_RAW_INAV: {
        if (n < 18) return GC_NONE;
        uint8_t src = b[17] & 0x1F;
        if (src != 17 && src != 21 && src != 22) return GC_NONE;
        if (!words(b, n, 8, w)) return GC_NONE;
        uint8_t buf[32];
        packed(w, 8, buf, 32);
        if (ge_getbitu(buf, 32, 0, 1) != 0 || ge_getbitu(buf, 32, 114, 1) != 1) return GC_NONE;
        if (ge_getbitu(buf, 32, 1, 1) == 1 || ge_getbitu(buf, 32, 115, 1) == 1) return GC_NONE;
        uint8_t crc_buf[25] = {0};
        for (size_t i = 0; i < 196; i++) ge_setbitu(crc_buf, 25, 4 + i, 1, ge_getbitu(buf, 32, i, 1));
        if (gc_crc24q(crc_buf, 25) != (uint32_t)ge_getbitu(buf, 32, 196, 24)) return GC_NONE;
        uint8_t ww[16] = {0};
        for (size_t i = 0; i < 14; i++) ww[i] = (uint8_t)ge_getbitu(buf, 32, 2 + 8 * i, 8);
        for (size_t i = 0; i < 2; i++) ww[14 + i] = (uint8_t)ge_getbitu(buf, 32, 116 + 8 * i, 8);
        return ge_nav_inav(nav, sat, (uint8_t)ge_getbitu(ww, 16, 0, 6), ww, near, out);
    }
    case GE_SBF_GLO_RAW_CA: {
        if (sat.sys != GC_GLONASS) return GC_NONE;
        if (n > 18 && b[18] >= 1 && b[18] <= 14) {
            nav->has_glo_channel[sat.prn] = true;
            nav->glo_channel[sat.prn] = (int8_t)((int8_t)b[18] - 8);
        }
        if (!words(b, n, 3, w)) return GC_NONE;
        uint8_t buf[12];
        packed(w, 3, buf, 12);
        uint64_t frame = gc_f64_as_u64(floor((double)(near.sec - 18) / 30.0));
        return ge_nav_glo(nav, sat, buf, frame, near, out);
    }
    case GE_SBF_BDS_RAW: {
        if (sat.sys != GC_BEIDOU) return GC_NONE;
        if (!words(b, n, 10, w)) return GC_NONE;
        uint8_t buf[40];
        packed(w, 10, buf, 40);
        return ge_nav_bds_d1(nav, sat, buf, near, out);
    }
    default: return GC_NONE;
    }
}

static int raw_block(uint16_t id, double tow, int64_t wn, uint8_t svid, uint8_t src, uint8_t freq, const uint32_t *w,
                     size_t nw, ge_bytes *out)
{
    uint8_t body[12 + 4 * 10];
    put32(body, gc_f64_as_u32(round(tow * 1000.0)));
    put16(body + 4, (uint16_t)wn);
    uint8_t h[6] = {svid, 1, 0, src, freq, 0};
    memcpy(body + 6, h, 6);
    for (size_t i = 0; i < nw; i++) put32(body + 12 + 4 * i, w[i]);
    return ge_sbf_block(id, 0, body, 12 + 4 * nw, out);
}

int ge_sbf_encode_raw_nav(const ge_ephemeris *e, ge_epoch t, ge_bytes **out, size_t *n)
{
    if (!e || !out || !n) return GC_ERR_NULL;
    *out = nullptr;
    *n = 0;
    int64_t wn;
    double tow;
    ge_epoch_to_gps(t, &wn, &tow);
    ge_bytes *v = calloc(5, sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    size_t cnt = 0;
    int rc = GC_OK;
    if (!e->glonass) {
        const ge_kepler_eph *k = &e->k;
        uint8_t sv = svid_of(k->sat);
        if (k->sat.sys == GC_GPS || k->sat.sys == GC_QZSS) {
            uint32_t w[3][10];
            ge_encode_lnav(k, t, w);
            uint16_t id = k->sat.sys == GC_GPS ? GE_SBF_GPS_RAW_CA : GE_SBF_QZS_RAW_L1CA;
            for (int i = 0; i < 3 && rc == GC_OK; i++, cnt++) rc = raw_block(id, tow, wn, sv, 0, 0, w[i], 10, &v[cnt]);
        } else if (k->sat.sys == GC_GALILEO) {
            uint32_t w[5][8];
            ge_encode_inav(k, t, w);
            for (int p = 0; p < 5 && rc == GC_OK; p++, cnt++) {
                uint8_t ub[32] = {0}, sb[32] = {0};
                for (size_t i = 0; i < 8; i++) ge_setbitu(ub, 32, 32 * i, 32, w[p][i]);
                for (size_t i = 0; i < 114; i++) ge_setbitu(sb, 32, i, 1, ge_getbitu(ub, 32, i, 1));
                for (size_t i = 0; i < 120; i++) ge_setbitu(sb, 32, 114 + i, 1, ge_getbitu(ub, 32, 128 + i, 1));
                uint32_t fw[8];
                for (size_t i = 0; i < 8; i++) fw[i] = (uint32_t)ge_getbitu(sb, 32, 32 * i, 32);
                rc = raw_block(GE_SBF_GAL_RAW_INAV, tow, wn, sv, 17, 0, fw, 8, &v[cnt]);
            }
        } else if (k->sat.sys == GC_BEIDOU) {
            uint32_t w[3][10];
            ge_encode_bds_d1(k, t, w);
            for (int p = 0; p < 3 && rc == GC_OK; p++, cnt++) {
                uint8_t bits[40] = {0};
                for (size_t i = 0; i < 10; i++) ge_setbitu(bits, 40, 30 * i, 30, w[p][i]);
                uint32_t fw[10];
                for (size_t i = 0; i < 10; i++) fw[i] = (uint32_t)ge_getbitu(bits, 40, 32 * i, 32);
                rc = raw_block(GE_SBF_BDS_RAW, tow, wn, sv, 28, 0, fw, 10, &v[cnt]);
            }
        }
    } else {
        uint32_t w[4][4];
        ge_encode_glo(&e->g, 0, w);
        for (int p = 0; p < 4 && rc == GC_OK; p++, cnt++) {
            uint8_t bits[16];
            for (int i = 0; i < 4; i++) {
                bits[4 * i] = (uint8_t)(w[p][i] >> 24);
                bits[4 * i + 1] = (uint8_t)(w[p][i] >> 16);
                bits[4 * i + 2] = (uint8_t)(w[p][i] >> 8);
                bits[4 * i + 3] = (uint8_t)w[p][i];
            }
            uint32_t fw[3];
            for (size_t i = 0; i < 3; i++) fw[i] = (uint32_t)ge_getbitu(bits, 16, 32 * i, 32);
            rc = raw_block(GE_SBF_GLO_RAW_CA, tow, wn, svid_of(e->g.sat), 8, (uint8_t)(e->g.channel + 8), fw, 3, &v[cnt]);
        }
    }
    if (rc != GC_OK) {
        ge_bytes_list_free(v, cnt);
        return rc;
    }
    *out = v;
    *n = cnt;
    return GC_OK;
}

/* ---- Converter ----------------------------------------------------------------------------------------- */
void ge_sbf_converter_new(ge_sbf_converter *c, uint16_t station_id)
{
    memset(c, 0, sizeof *c);
    c->station_id = station_id;
}

void ge_sbf_converter_free(ge_sbf_converter *c)
{
    if (!c) return;
    ge_sbf_deframer_free(&c->deframer);
    ge_lock_map_free(&c->lock);
    ge_nav_decoder_free(&c->nav);
}

int ge_sbf_converter_push(ge_sbf_converter *c, const uint8_t *data, size_t n, ge_rx_output *out)
{
    if (!c || (!data && n) || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    int rc = ge_sbf_deframer_push(&c->deframer, data, n);
    if (rc != GC_OK) return rc;
    for (;;) {
        ge_bytes b;
        rc = ge_sbf_deframer_next(&c->deframer, &b);
        if (rc == GC_NONE) break;
        if (rc != GC_OK) {
            ge_rx_output_free(out);
            return rc;
        }
        int r = GC_OK;
        uint16_t id = ge_sbf_block_id(b.b, b.n);
        if (id == GE_SBF_MEAS_EPOCH) {
            ge_epoch_obs e;
            r = ge_sbf_parse_meas_epoch(b.b, b.n, c->station_id, &c->lock, &e);
            if (r == GC_OK) {
                c->meas++;
                for (size_t i = 0; i < e.n_sats; i++)
                    if (e.sats[i].sat.sys == GC_GLONASS && e.sats[i].has_glo_channel) {
                        c->nav.has_glo_channel[e.sats[i].sat.prn] = true;
                        c->nav.glo_channel[e.sats[i].sat.prn] = e.sats[i].glo_channel;
                    }
                c->has_last_epoch = true;
                c->last_epoch = e.t;
                r = ge_rx_output_push_epoch(out, &e);
                if (r != GC_OK) ge_epoch_obs_free(&e);
            } else if (r == GC_NONE)
                r = GC_OK;
        } else if (id == GE_SBF_GPS_RAW_CA || id == GE_SBF_QZS_RAW_L1CA || id == GE_SBF_GAL_RAW_INAV ||
                   id == GE_SBF_GLO_RAW_CA || id == GE_SBF_BDS_RAW) {
            c->raw_nav++;
            ge_ephemeris e;
            r = navigation(&c->nav, b.b, b.n, &e);
            if (r == GC_OK)
                r = ge_rx_output_push_eph(out, &e);
            else if (r == GC_NONE)
                r = GC_OK;
        } else if (id == GE_SBF_RECEIVER_STATUS) {
            ge_rx_health h;
            if (ge_rx_health_from_sbf(b.b, b.n, &h) == GC_OK) {
                c->has_health = true;
                c->health = h;
            }
        }
        ge_bytes_free(&b);
        if (r != GC_OK) {
            ge_rx_output_free(out);
            return r;
        }
    }
    return GC_OK;
}

/* ---- rxhealth -------------------------------------------------------------------------------------------- */
int ge_rx_health_from_sbf(const uint8_t *b, size_t n, ge_rx_health *out)
{
    if (!b || !out || n < 32 || ge_sbf_block_id(b, n) != GE_SBF_RECEIVER_STATUS) return GC_NONE;
    uint8_t cpu = b[14], temp = b[31];
    uint32_t rx_state = u4le(b + 20), rx_error = u4le(b + 24);
    ge_rx_health h = {0};
    h.antenna = (rx_error & (1u << 5)) ? GE_ANT_SHORT : (rx_state & (1u << 1)) ? GE_ANT_OK : GE_ANT_NO_CURRENT;
    h.has_temperature = temp != 0;
    h.temperature_c = (double)temp - 100.0;
    h.has_cpu_load = cpu <= 100;
    h.cpu_load_pct = cpu;
    h.cpu_overload = (rx_error & (1u << 9)) != 0;
    h.has_uptime = true;
    h.uptime_s = u4le(b + 16);
    *out = h;
    return GC_OK;
}

static int rank(ge_antenna_state a)
{
    switch (a) {
    case GE_ANT_SHORT: return 4;
    case GE_ANT_OPEN: return 3;
    case GE_ANT_NO_CURRENT: return 2;
    case GE_ANT_OK: return 1;
    default: return 0;
    }
}

int ge_rx_health_from_ubx_mon_rf(const uint8_t *p, size_t n, ge_rx_health *out)
{
    if (!p || !out || n < 4) return GC_NONE;
    size_t nb = p[1];
    if (nb == 0 || n < 4 + 24 * nb) return GC_NONE;
    ge_antenna_state ant = GE_ANT_UNKNOWN;
    uint8_t jam = 0;
    for (size_t k = 0; k < nb; k++) {
        const uint8_t *r = p + 4 + 24 * k;
        ge_antenna_state a = r[2] == 3 ? GE_ANT_SHORT : r[2] == 4 ? GE_ANT_OPEN : r[3] == 0 ? GE_ANT_NO_CURRENT
                                                       : r[2] == 2 ? GE_ANT_OK : GE_ANT_UNKNOWN;
        if (rank(a) > rank(ant)) ant = a;
        if ((r[1] & 3) > jam) jam = r[1] & 3;
    }
    *out = (ge_rx_health){.antenna = ant, .has_jamming = true, .jamming = jam};
    return GC_OK;
}

int ge_encode_sbf_receiver_status(uint8_t cpu, uint32_t rx_state, uint32_t rx_error, bool has_temp, double temperature_c,
                                  uint8_t **out, size_t *n)
{
    if (!out || !n) return GC_ERR_NULL;
    uint8_t body[24] = {0};
    put32(body, UINT32_MAX);
    put16(body + 4, UINT16_MAX);
    body[6] = cpu;
    put32(body + 12, rx_state);
    put32(body + 16, rx_error);
    body[21] = 4;
    body[23] = has_temp ? gc_f64_as_u8(gc_clamp(round(temperature_c + 100.0), 1.0, 255.0)) : 0;
    ge_bytes b;
    int rc = ge_sbf_block(GE_SBF_RECEIVER_STATUS, 1, body, 24, &b);
    if (rc == GC_OK) {
        *out = b.b;
        *n = b.n;
    }
    return rc;
}

int ge_encode_ubx_mon_rf(const uint8_t (*blocks)[3], size_t nb, uint8_t **out, size_t *n)
{
    if ((!blocks && nb) || !out || !n) return GC_ERR_NULL;
    uint8_t *p = calloc(4 + 24 * nb, 1);
    if (!p) return GC_ERR_NOMEM;
    p[1] = (uint8_t)nb;
    for (size_t k = 0; k < nb; k++) {
        uint8_t *r = p + 4 + 24 * k;
        r[0] = (uint8_t)k;
        r[1] = blocks[k][2] & 3;
        r[2] = blocks[k][0];
        r[3] = blocks[k][1];
    }
    *out = p;
    *n = 4 + 24 * nb;
    return GC_OK;
}
