/* Données brutes u-blox : port de crates/gnss-engine/src/ubx.rs (lot 2d). */
#include "gnss_engine/ge_ubx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_rs.h"

#define SC 3.141592653589793

static double p2(int n) { return cp_powi(2.0, n); }

/* ---- Bits ------------------------------------------------------------------------------------- */
uint64_t ge_getbitu(const uint8_t *b, size_t n, size_t pos, size_t len)
{
    uint64_t v = 0;
    for (size_t i = pos; i < pos + len; i++) {
        uint64_t bit = i / 8 < n ? (b[i / 8] >> (7 - i % 8)) & 1 : 0;
        v = (v << 1) | bit;
    }
    return v;
}

int64_t ge_getbits(const uint8_t *b, size_t n, size_t pos, size_t len)
{
    uint64_t u = ge_getbitu(b, n, pos, len);
    if (len > 0 && len < 64 && ((u >> (len - 1)) & 1)) return (int64_t)(u - ((uint64_t)1 << len)); /* repli comme le Rust */
    return (int64_t)u;
}

static int64_t getbitg(const uint8_t *b, size_t n, size_t pos, size_t len)
{
    uint64_t s = ge_getbitu(b, n, pos, 1);
    int64_t m = (int64_t)ge_getbitu(b, n, pos + 1, len - 1);
    return s == 1 ? -m : m;
}

static uint64_t getbitu2(const uint8_t *b, size_t n, size_t p1, size_t l1, size_t pp2, size_t l2)
{
    return (ge_getbitu(b, n, p1, l1) << l2) | ge_getbitu(b, n, pp2, l2);
}

static int64_t getbits2(const uint8_t *b, size_t n, size_t p1, size_t l1, size_t pp2, size_t l2)
{
    uint64_t u = getbitu2(b, n, p1, l1, pp2, l2);
    size_t len = l1 + l2;
    if ((u >> (len - 1)) & 1) return (int64_t)(u - ((uint64_t)1 << len));
    return (int64_t)u;
}

void ge_setbitu(uint8_t *b, size_t n, size_t pos, size_t len, uint64_t v)
{
    for (size_t i = 0; i < len; i++) {
        uint64_t bit = (v >> (len - 1 - i)) & 1;
        size_t k = pos + i;
        if (k / 8 < n) {
            if (bit)
                b[k / 8] |= (uint8_t)(1u << (7 - k % 8));
            else
                b[k / 8] &= (uint8_t)~(1u << (7 - k % 8));
        }
    }
}

static void setbits(uint8_t *b, size_t n, size_t pos, size_t len, int64_t v)
{
    uint64_t m = len >= 64 ? UINT64_MAX : ((uint64_t)1 << len) - 1;
    ge_setbitu(b, n, pos, len, (uint64_t)v & m);
}

static void setbitg(uint8_t *b, size_t n, size_t pos, size_t len, int64_t v)
{
    ge_setbitu(b, n, pos, 1, v < 0);
    uint64_t a = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    ge_setbitu(b, n, pos + 1, len - 1, a);
}

static void setbitu2(uint8_t *b, size_t n, size_t p1, size_t l1, size_t pp2, size_t l2, uint64_t v)
{
    ge_setbitu(b, n, p1, l1, v >> l2);
    ge_setbitu(b, n, pp2, l2, v & (((uint64_t)1 << l2) - 1));
}

static void setbits2(uint8_t *b, size_t n, size_t p1, size_t l1, size_t pp2, size_t l2, int64_t v)
{
    size_t len = l1 + l2;
    setbitu2(b, n, p1, l1, pp2, l2, (uint64_t)v & (((uint64_t)1 << len) - 1));
}

#define GU(b, p, l) ge_getbitu((b), sizeof(b), (p), (l))
#define GS(b, p, l) ge_getbits((b), sizeof(b), (p), (l))
#define SU(b, p, l, v) ge_setbitu((b), sizeof(b), (p), (l), (v))
#define SS(b, p, l, v) setbits((b), sizeof(b), (p), (l), (v))

/* ---- Divers ------------------------------------------------------------------------------------ */
static int32_t i4le(const uint8_t *p) { return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24); }
static uint32_t u4le(const uint8_t *p) { return (uint32_t)i4le(p); }
static double f8le(const uint8_t *p)
{
    uint64_t u = 0;
    for (int i = 7; i >= 0; i--) u = (u << 8) | p[i];
    double d;
    memcpy(&d, &u, 8);
    return d;
}
static void put_u32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void put_f64(uint8_t *p, double d)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(u >> (8 * i));
}

int ge_ubx_parse_nav_pvt(const uint8_t *p, size_t n, double *lat, double *lon, double *h)
{
    if (!p && n) return GC_ERR_NULL;
    if (n < 92 || !(p[21] & 1) || p[20] < 3 || p[20] > 5) return GC_NONE;
    double lo = (double)i4le(p + 24) * 1e-7, la = (double)i4le(p + 28) * 1e-7, hh = (double)i4le(p + 32) / 1000.0;
    if (!(fabs(la) <= 90.0 && fabs(lo) <= 180.0)) return GC_NONE;
    *lat = la;
    *lon = lo;
    *h = hh;
    return GC_OK;
}

void ge_bytes_free(ge_bytes *b)
{
    if (!b) return;
    free(b->b);
    *b = (ge_bytes){0};
}

void ge_bytes_list_free(ge_bytes *v, size_t n)
{
    if (!v) return;
    for (size_t i = 0; i < n; i++) free(v[i].b);
    free(v);
}

static bool bytes_reserve(ge_bytes *b, size_t need)
{
    if (need <= b->cap) return true;
    size_t nc = b->cap ? b->cap : 64;
    while (nc < need) {
        if (ckd_mul(&nc, nc, (size_t)2)) return false;
    }
    uint8_t *q = realloc(b->b, nc);
    if (!q) return false;
    b->b = q;
    b->cap = nc;
    return true;
}

static bool bytes_cat(ge_bytes *b, const void *p, size_t n)
{
    size_t need;
    if (ckd_add(&need, b->n, n) || !bytes_reserve(b, need)) return false;
    if (n) memcpy(b->b + b->n, p, n);
    b->n += n;
    return true;
}

static void bytes_drain(ge_bytes *b, size_t k)
{
    if (k > b->n) k = b->n;
    memmove(b->b, b->b + k, b->n - k);
    b->n -= k;
}

/* ---- Tramage ---------------------------------------------------------------------------------- */
static void fletcher(const uint8_t *d, size_t n, uint8_t *a, uint8_t *b)
{
    uint8_t x = 0, y = 0;
    for (size_t i = 0; i < n; i++) {
        x = (uint8_t)(x + d[i]);
        y = (uint8_t)(y + x);
    }
    *a = x;
    *b = y;
}

int ge_ubx_frame(uint8_t cls, uint8_t id, const uint8_t *payload, size_t n, uint8_t **out, size_t *len)
{
    if ((!payload && n) || !out || !len) return GC_ERR_NULL;
    size_t total;
    if (ckd_add(&total, n, (size_t)8)) return GC_ERR_NOMEM;
    uint8_t *f = malloc(total);
    if (!f) return GC_ERR_NOMEM;
    f[0] = 0xB5;
    f[1] = 0x62;
    f[2] = cls;
    f[3] = id;
    f[4] = (uint8_t)n;
    f[5] = (uint8_t)(n >> 8);
    if (n) memcpy(f + 6, payload, n);
    fletcher(f + 2, n + 4, &f[6 + n], &f[7 + n]);
    *out = f;
    *len = total;
    return GC_OK;
}

void ge_ubx_deframer_free(ge_ubx_deframer *d)
{
    if (d) ge_bytes_free(&d->buf);
}

int ge_ubx_deframer_push(ge_ubx_deframer *d, const uint8_t *data, size_t n)
{
    if (!d || (!data && n)) return GC_ERR_NULL;
    if (!bytes_cat(&d->buf, data, n)) return GC_ERR_NOMEM;
    if (d->buf.n > 4 * GE_UBX_MAX_PAYLOAD) bytes_drain(&d->buf, d->buf.n - 2 * GE_UBX_MAX_PAYLOAD);
    return GC_OK;
}

int ge_ubx_deframer_next(ge_ubx_deframer *d, uint8_t *cls, uint8_t *id, uint8_t **payload, size_t *plen)
{
    for (;;) {
        ge_bytes *b = &d->buf;
        size_t start = SIZE_MAX;
        for (size_t i = 0; i + 1 < b->n; i++)
            if (b->b[i] == 0xB5 && b->b[i + 1] == 0x62) {
                start = i;
                break;
            }
        if (start == SIZE_MAX) return GC_NONE;
        if (start > 0) bytes_drain(b, start);
        if (b->n < 6) return GC_NONE;
        size_t len = (size_t)b->b[4] | (size_t)b->b[5] << 8;
        if (len > GE_UBX_MAX_PAYLOAD) {
            bytes_drain(b, 2);
            continue;
        }
        if (b->n < len + 8) return GC_NONE;
        uint8_t x, y;
        fletcher(b->b + 2, len + 4, &x, &y);
        if (x != b->b[6 + len] || y != b->b[7 + len]) {
            d->checksum_errors++;
            bytes_drain(b, 2);
            continue;
        }
        uint8_t *p = malloc(len ? len : 1);
        if (!p) return GC_ERR_NOMEM;
        if (len) memcpy(p, b->b + 6, len);
        *cls = b->b[2];
        *id = b->b[3];
        *payload = p;
        *plen = len;
        bytes_drain(b, len + 8);
        d->frames++;
        return GC_OK;
    }
}

/* ---- Systèmes et signaux ------------------------------------------------------------------------ */
static bool sys_of(uint8_t g, gc_constellation *s)
{
    switch (g) {
    case 0: *s = GC_GPS; return true;
    case 1: *s = GC_SBAS; return true;
    case 2: *s = GC_GALILEO; return true;
    case 3: *s = GC_BEIDOU; return true;
    case 5: *s = GC_QZSS; return true;
    case 6: *s = GC_GLONASS; return true;
    case 7: *s = GC_NAVIC; return true;
    default: return false;
    }
}

static uint8_t gnss_id_of(gc_constellation s)
{
    switch (s) {
    case GC_GPS: return 0;
    case GC_SBAS: return 1;
    case GC_GALILEO: return 2;
    case GC_BEIDOU: return 3;
    case GC_QZSS: return 5;
    case GC_GLONASS: return 6;
    default: return 7;
    }
}

int ge_ubx_signal_of(gc_constellation sys, uint8_t id, gc_signal *out)
{
    uint8_t b = 0;
    char a = 0;
#define S(bb, aa)                                                                                  \
    do {                                                                                           \
        b = (bb);                                                                                  \
        a = (aa);                                                                                  \
    } while (0)
    switch (sys) {
    case GC_GPS:
        if (id == 0) S(1, 'C');
        else if (id == 3) S(2, 'L');
        else if (id == 4) S(2, 'S');
        else if (id == 6) S(5, 'I');
        else if (id == 7) S(5, 'Q');
        break;
    case GC_SBAS:
        if (id == 0) S(1, 'C');
        break;
    case GC_GALILEO:
        if (id == 0) S(1, 'C');
        else if (id == 1) S(1, 'B');
        else if (id == 3) S(5, 'I');
        else if (id == 4) S(5, 'Q');
        else if (id == 5) S(7, 'I');
        else if (id == 6) S(7, 'Q');
        else if (id == 8) S(6, 'B');
        else if (id == 9) S(6, 'C');
        break;
    case GC_BEIDOU:
        if (id == 0 || id == 1) S(2, 'I');
        else if (id == 2 || id == 3) S(7, 'I');
        else if (id == 5) S(1, 'P');
        else if (id == 6) S(1, 'D');
        else if (id == 7) S(5, 'P');
        else if (id == 8) S(5, 'D');
        break;
    case GC_QZSS:
        if (id == 0) S(1, 'C');
        else if (id == 4) S(2, 'S');
        else if (id == 5) S(2, 'L');
        else if (id == 8) S(5, 'I');
        else if (id == 9) S(5, 'Q');
        break;
    case GC_GLONASS:
        if (id == 0) S(1, 'C');
        else if (id == 2) S(2, 'C');
        break;
    case GC_NAVIC:
        if (id == 0) S(5, 'A');
        break;
    default: break;
    }
#undef S
    if (!a) return GC_NONE;
    *out = (gc_signal){b, (uint32_t)a};
    return GC_OK;
}

static bool is_bds_geo(uint8_t prn) { return prn <= 5 || prn >= 59; }

static bool sig_id_of(gc_constellation sys, gc_signal sig, uint8_t prn, uint8_t *out)
{
    for (uint8_t i = 0; i < 12; i++) {
        gc_signal s;
        if (ge_ubx_signal_of(sys, i, &s) != GC_OK || !gc_signal_eq(s, sig)) continue;
        if (sys != GC_BEIDOU || i > 3 || ((i % 2 == 1) == is_bds_geo(prn))) {
            *out = i;
            return true;
        }
    }
    return false;
}

static bool prn_of(gc_constellation sys, uint8_t sv, uint8_t *prn)
{
    if (sys == GC_SBAS) {
        if (sv >= 120 && sv <= 158) {
            *prn = (uint8_t)(sv - 100);
            return true;
        }
        return false;
    }
    if (sys == GC_GLONASS && (sv == 255 || sv == 0 || sv > 32)) return false;
    if (sv == 0) return false;
    *prn = sv;
    return true;
}

static uint8_t sv_id_of(gc_sat s) { return s.sys == GC_SBAS ? (uint8_t)(s.prn + 100) : s.prn; }

/* ---- Verrouillages et sorties -------------------------------------------------------------------- */
void ge_lock_map_free(ge_lock_map *m)
{
    if (!m) return;
    free(m->v);
    *m = (ge_lock_map){0};
}

int ge_lock_map_insert(ge_lock_map *m, gc_sat sat, gc_signal sig, uint32_t v, bool *had, uint32_t *prev)
{
    for (size_t i = 0; i < m->n; i++)
        if (m->v[i].sat.sys == sat.sys && m->v[i].sat.prn == sat.prn && gc_signal_eq(m->v[i].sig, sig)) {
            *had = true;
            *prev = m->v[i].v;
            m->v[i].v = v;
            return GC_OK;
        }
    *had = false;
    if (m->n == m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 32;
        ge_lock_entry *q = realloc(m->v, nc * sizeof *q);
        if (!q) return GC_ERR_NOMEM;
        m->v = q;
        m->cap = nc;
    }
    m->v[m->n++] = (ge_lock_entry){sat, sig, v};
    return GC_OK;
}

void ge_rx_output_free(ge_rx_output *o)
{
    if (!o) return;
    for (size_t i = 0; i < o->n_epochs; i++) ge_epoch_obs_free(&o->epochs[i]);
    free(o->epochs);
    free(o->ephs);
    *o = (ge_rx_output){0};
}

int ge_rx_output_push_epoch(ge_rx_output *o, const ge_epoch_obs *e)
{
    if (o->n_epochs == o->cap_epochs) {
        size_t nc = o->cap_epochs ? o->cap_epochs * 2 : 4;
        ge_epoch_obs *q = realloc(o->epochs, nc * sizeof *q);
        if (!q) return GC_ERR_NOMEM;
        o->epochs = q;
        o->cap_epochs = nc;
    }
    o->epochs[o->n_epochs++] = *e;
    return GC_OK;
}

int ge_rx_output_push_eph(ge_rx_output *o, const ge_ephemeris *e)
{
    if (o->n_ephs == o->cap_ephs) {
        size_t nc = o->cap_ephs ? o->cap_ephs * 2 : 4;
        ge_ephemeris *q = realloc(o->ephs, nc * sizeof *q);
        if (!q) return GC_ERR_NOMEM;
        o->ephs = q;
        o->cap_ephs = nc;
    }
    o->ephs[o->n_ephs++] = *e;
    return GC_OK;
}

/* Tri stable des satellites et des signaux d'une époque. */
static void sort_epoch(ge_epoch_obs *e)
{
    for (size_t i = 1; i < e->n_sats; i++) {
        ge_sat_obs x = e->sats[i];
        size_t j = i;
        while (j > 0 && gc_sat_cmp(e->sats[j - 1].sat, x.sat) > 0) {
            e->sats[j] = e->sats[j - 1];
            j--;
        }
        e->sats[j] = x;
    }
    for (size_t s = 0; s < e->n_sats; s++) {
        ge_sat_obs *so = &e->sats[s];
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
    }
}

/* ---- RXM-RAWX ------------------------------------------------------------------------------------ */
int ge_ubx_parse_rawx(const uint8_t *p, size_t n, uint16_t station_id, ge_lock_map *lock, ge_epoch_obs *out)
{
    if ((!p && n) || !lock || !out) return GC_ERR_NULL;
    if (n < 16) return GC_NONE;
    double tow = f8le(p);
    int64_t week = (int64_t)((uint16_t)p[8] | (uint16_t)p[9] << 8);
    size_t nm = p[11];
    if (n < 16 + 32 * nm || !(tow >= 0.0 && tow < 604800.5)) return GC_NONE;
    ge_epoch_obs e = {.t = ge_epoch_from_gps(week, tow), .station_id = station_id};
    for (size_t k = 0; k < nm; k++) {
        const uint8_t *m = p + 16 + 32 * k;
        double pr = f8le(m), cp = f8le(m + 8);
        float dopf;
        uint32_t du = u4le(m + 16);
        memcpy(&dopf, &du, 4);
        double dop = (double)dopf;
        uint8_t gnss = m[20], sv = m[21], sig_id = m[22], freq_id = m[23];
        uint16_t locktime = (uint16_t)(m[24] | m[25] << 8);
        uint8_t cno = m[26], trk = m[30];
        gc_constellation sys;
        uint8_t prn;
        gc_signal sig;
        if (!sys_of(gnss, &sys) || !prn_of(sys, sv, &prn) || ge_ubx_signal_of(sys, sig_id, &sig) != GC_OK) continue;
        gc_sat sat = {sys, prn};
        bool pr_valid = trk & 1, cp_valid = (trk & 2) == 2, half_ok = (trk & 4) == 4;
        bool had;
        uint32_t prev = 0;
        if (ge_lock_map_insert(lock, sat, sig, locktime, &had, &prev) != GC_OK) {
            ge_epoch_obs_free(&e);
            return GC_ERR_NOMEM;
        }
        ge_obs_signal o = {.sig = sig};
        o.slip = cp_valid && had && locktime < prev;
        if (pr_valid && isfinite(pr) && pr > 1.0e6) {
            o.has_code = true;
            o.code = pr;
        }
        if (cp_valid && isfinite(cp) && cp != 0.0) {
            o.has_phase = true;
            o.phase = cp;
        }
        if (isfinite(dop)) {
            o.has_doppler = true;
            o.doppler = dop;
        }
        if (cno > 0) {
            o.has_cnr = true;
            o.cnr = (double)cno;
        }
        if (cp_valid) {
            o.has_lock = true;
            o.lock_ms = locktime;
        }
        o.half_cycle = cp_valid && !half_ok;
        if (!o.has_code && !o.has_phase) continue;
        bool has_ch = sys == GC_GLONASS && freq_id <= 13;
        int8_t ch = has_ch ? (int8_t)((int)freq_id - 7) : 0;
        ge_sat_obs *s = nullptr;
        for (size_t i = 0; i < e.n_sats; i++)
            if (e.sats[i].sat.sys == sat.sys && e.sats[i].sat.prn == sat.prn) {
                s = &e.sats[i];
                break;
            }
        int rc = GC_OK;
        if (s) {
            bool dup = false;
            for (size_t i = 0; i < s->n_signals; i++)
                if (gc_signal_eq(s->signals[i].sig, sig)) dup = true;
            if (!dup) rc = ge_sat_obs_push(s, &o);
            if (!s->has_glo_channel && has_ch) {
                s->has_glo_channel = true;
                s->glo_channel = ch;
            }
        } else {
            ge_sat_obs ns = {.sat = sat, .has_glo_channel = has_ch, .glo_channel = ch, .signals = &o, .n_signals = 1,
                             .cap_signals = 1};
            rc = ge_epoch_obs_push(&e, &ns);
        }
        if (rc != GC_OK) {
            ge_epoch_obs_free(&e);
            return rc;
        }
    }
    sort_epoch(&e);
    *out = e;
    return GC_OK;
}

int ge_ubx_rawx_leap(const uint8_t *p, size_t n, int64_t *leap_s, bool *valid)
{
    if (!p || n < 16) return GC_NONE;
    *leap_s = (int8_t)p[10];
    *valid = (p[12] & 1) == 1;
    return GC_OK;
}

int ge_ubx_encode_rawx(const ge_epoch_obs *e, uint8_t **out, size_t *len)
{
    if (!e || !out || !len) return GC_ERR_NULL;
    int64_t week;
    double tow;
    ge_epoch_to_gps(e->t, &week, &tow);
    ge_bytes p = {0};
    uint8_t head[16] = {0};
    put_f64(head, tow);
    head[8] = (uint8_t)week;
    head[9] = (uint8_t)((uint64_t)week >> 8);
    int64_t ls = ge_leap_seconds(e->t.sec);
    head[10] = (uint8_t)(int8_t)(ls < -128 ? -128 : ls > 127 ? 127 : ls);
    head[12] = 0x01;
    head[13] = 1;
    if (!bytes_cat(&p, head, 16)) return GC_ERR_NOMEM;
    size_t cells = 0;
    for (size_t s = 0; s < e->n_sats; s++) {
        const ge_sat_obs *so = &e->sats[s];
        for (size_t q = 0; q < so->n_signals; q++) {
            const ge_obs_signal *o = &so->signals[q];
            uint8_t sig_id;
            if (!sig_id_of(so->sat.sys, o->sig, so->sat.prn, &sig_id)) continue;
            uint8_t m[32] = {0};
            put_f64(m, o->has_code ? o->code : 0.0);
            put_f64(m + 8, o->has_phase ? o->phase : 0.0);
            float df = (float)(o->has_doppler ? o->doppler : 0.0);
            uint32_t du;
            memcpy(&du, &df, 4);
            put_u32(m + 16, du);
            m[20] = gnss_id_of(so->sat.sys);
            m[21] = sv_id_of(so->sat);
            m[22] = sig_id;
            m[23] = so->has_glo_channel ? (uint8_t)(so->glo_channel + 7) : 0;
            uint64_t lk = o->has_lock ? o->lock_ms : 0;
            uint16_t lock = (uint16_t)(lk < 64500 ? lk : 64500);
            m[24] = (uint8_t)lock;
            m[25] = (uint8_t)(lock >> 8);
            m[26] = gc_f64_as_u8(gc_clamp(round(o->has_cnr ? o->cnr : 0.0), 0.0, 255.0));
            m[27] = 5;
            m[28] = 2;
            m[29] = 5;
            m[30] = (uint8_t)(o->has_code | o->has_phase << 1 | (o->has_phase && !o->half_cycle) << 2);
            if (!bytes_cat(&p, m, 32)) {
                ge_bytes_free(&p);
                return GC_ERR_NOMEM;
            }
            cells++;
        }
    }
    p.b[11] = (uint8_t)cells;
    int rc = ge_ubx_frame(GE_UBX_RXM, GE_UBX_RAWX, p.b, p.n, out, len);
    ge_bytes_free(&p);
    return rc;
}

/* ---- RXM-SFRBX ----------------------------------------------------------------------------------- */
int ge_ubx_parse_sfrbx(const uint8_t *p, size_t n, gc_constellation *sys, uint8_t *prn, bool *has_chan, int8_t *chan,
                       uint32_t **words, size_t *nw)
{
    if (!p || n < 8) return GC_NONE;
    if (!sys_of(p[0], sys) || !prn_of(*sys, p[1], prn)) return GC_NONE;
    size_t k = p[4];
    if (n < 8 + 4 * k) return GC_NONE;
    uint32_t *w = malloc((k ? k : 1) * sizeof *w);
    if (!w) return GC_ERR_NOMEM;
    for (size_t i = 0; i < k; i++) w[i] = u4le(p + 8 + 4 * i);
    *has_chan = *sys == GC_GLONASS && p[3] <= 13;
    *chan = *has_chan ? (int8_t)((int)p[3] - 7) : 0;
    *words = w;
    *nw = k;
    return GC_OK;
}

static int sfrbx(gc_sat sat, uint8_t sig_id, uint8_t freq_id, const uint32_t *w, size_t nw, ge_bytes *out)
{
    uint8_t *pl = malloc(8 + 4 * nw);
    if (!pl) return GC_ERR_NOMEM;
    uint8_t h[8] = {gnss_id_of(sat.sys), sv_id_of(sat), sig_id, freq_id, (uint8_t)nw, 0, 2, 0};
    memcpy(pl, h, 8);
    for (size_t i = 0; i < nw; i++) put_u32(pl + 8 + 4 * i, w[i]);
    uint8_t *f;
    size_t len;
    int rc = ge_ubx_frame(GE_UBX_RXM, GE_UBX_SFRBX, pl, 8 + 4 * nw, &f, &len);
    free(pl);
    if (rc == GC_OK) *out = (ge_bytes){f, len, len};
    return rc;
}

static bool plausible(const ge_kepler_eph *e, ge_epoch near)
{
    double a = e->sqrt_a * e->sqrt_a, lo, hi;
    switch (e->sat.sys) {
    case GC_GPS:
    case GC_QZSS:
        lo = 2.5e7;
        hi = 4.4e7;
        break;
    case GC_GALILEO:
        lo = 2.8e7;
        hi = 3.1e7;
        break;
    case GC_BEIDOU:
        lo = 2.6e7;
        hi = 4.3e7;
        break;
    default: return false;
    }
    return a > lo && a < hi && e->e >= 0.0 && e->e < 0.1 && fabs(ge_epoch_diff(e->toe, near)) < 4.0 * 86400.0 &&
           fabs(ge_epoch_diff(e->toc, near)) < 4.0 * 86400.0;
}

static bool plausible_glo(const ge_glo_eph *g)
{
    double r = sqrt(cp_powi(g->pos[0], 2) + cp_powi(g->pos[1], 2) + cp_powi(g->pos[2], 2));
    double v = sqrt(cp_powi(g->vel[0], 2) + cp_powi(g->vel[1], 2) + cp_powi(g->vel[2], 2));
    return r >= 2.4e7 && r < 2.65e7 && v >= 3000.0 && v < 4500.0 && fabs(g->taun) < 1e-2;
}

static int64_t rnd(double x, double scale) { return gc_f64_as_i64(round(x / scale)); }

/* GPS / QZSS LNAV. */
static bool lnav_bits(const uint32_t *w, size_t n, uint8_t b[30])
{
    if (n < 10) return false;
    memset(b, 0, 30);
    for (size_t i = 0; i < 10; i++) ge_setbitu(b, 30, 24 * i, 24, (w[i] >> 6) & 0xFFFFFF);
    return ge_getbitu(b, 30, 0, 8) == 0x8B;
}

static bool decode_lnav(gc_sat sat, uint8_t s1[30], uint8_t s2[30], uint8_t s3[30], ge_epoch near, ge_kepler_eph *out)
{
#define G1(p, l) ge_getbitu(s1, 30, p, l)
#define S1(p, l) ge_getbits(s1, 30, p, l)
#define G2(p, l) ge_getbitu(s2, 30, p, l)
#define S2(p, l) ge_getbits(s2, 30, p, l)
#define G3(p, l) ge_getbitu(s3, 30, p, l)
#define S3(p, l) ge_getbits(s3, 30, p, l)
    double tow = (double)G1(24, 17) * 6.0;
    int64_t week10 = (int64_t)G1(48, 10);
    uint8_t ura = (uint8_t)G1(60, 4);
    uint32_t svh = (uint32_t)G1(64, 6);
    uint32_t iodc = (uint32_t)(G1(70, 2) << 8 | G1(168, 8));
    double tgd = (double)S1(160, 8) * p2(-31);
    double toc = (double)G1(176, 16) * 16.0;
    double af2 = (double)S1(192, 8) * p2(-55);
    double af1 = (double)S1(200, 16) * p2(-43);
    double af0 = (double)S1(216, 22) * p2(-31);
    uint32_t iode2 = (uint32_t)G2(48, 8);
    double crs = (double)S2(56, 16) * p2(-5);
    double deln = (double)S2(72, 16) * p2(-43) * SC;
    double m0 = (double)S2(88, 32) * p2(-31) * SC;
    double cuc = (double)S2(120, 16) * p2(-29);
    double e = (double)G2(136, 32) * p2(-33);
    double cus = (double)S2(168, 16) * p2(-29);
    double sqrt_a = (double)G2(184, 32) * p2(-19);
    double toe = (double)G2(216, 16) * 16.0;
    double cic = (double)S3(48, 16) * p2(-29);
    double omega0 = (double)S3(64, 32) * p2(-31) * SC;
    double cis = (double)S3(96, 16) * p2(-29);
    double i0 = (double)S3(112, 32) * p2(-31) * SC;
    double crc = (double)S3(144, 16) * p2(-5);
    double omega = (double)S3(160, 32) * p2(-31) * SC;
    double omega_dot = (double)S3(192, 24) * p2(-43) * SC;
    uint32_t iode3 = (uint32_t)G3(216, 8);
    double idot = (double)S3(224, 14) * p2(-43) * SC;
#undef G1
#undef S1
#undef G2
#undef S2
#undef G3
#undef S3
    if (iode2 != iode3 || iode2 != (iodc & 0xFF)) return false;
    int64_t week = ge_eph_resolve_week(week10, 10, near);
    ge_epoch tof = ge_epoch_from_gps(week, tow);
    *out = (ge_kepler_eph){.sat = sat,
                           .source = sat.sys == GC_QZSS ? GE_SRC_QZSS_LNAV : GE_SRC_GPS_LNAV,
                           .iode = iode2,
                           .iodc = iodc,
                           .toe = ge_eph_near_week(week, toe, tof),
                           .toc = ge_eph_near_week(week, toc, tof),
                           .sqrt_a = sqrt_a,
                           .e = e,
                           .i0 = i0,
                           .omega0 = omega0,
                           .omega = omega,
                           .m0 = m0,
                           .delta_n = deln,
                           .omega_dot = omega_dot,
                           .idot = idot,
                           .cuc = cuc,
                           .cus = cus,
                           .crc = crc,
                           .crs = crs,
                           .cic = cic,
                           .cis = cis,
                           .af0 = af0,
                           .af1 = af1,
                           .af2 = af2,
                           .tgd = {tgd, 0.0},
                           .ura_index = ura,
                           .health = svh,
                           .healthy = svh == 0};
    return plausible(out, near);
}

/* Semaine de la sous-trame 1 : celle de l'émission `t`, pas celle de toe (dernière heure de la
 * semaine : toe 0 de la semaine suivante, émise avec la semaine en cours). */
void ge_encode_lnav(const ge_kepler_eph *e, ge_epoch t, uint32_t out[3][10])
{
    int64_t week;
    double tow, toe, toc;
    ge_epoch_to_gps(t, &week, &tow);
    ge_epoch_to_gps(e->toe, nullptr, &toe);
    int64_t w2;
    ge_epoch_to_gps(e->toc, &w2, &toc);
    uint8_t subs[3][30];
    memset(subs, 0, sizeof subs);
    for (int k = 0; k < 3; k++) {
        SU(subs[k], 0, 8, 0x8B);
        uint64_t how = (gc_f64_as_u64(floor(tow / 6.0)) + (uint64_t)k + 1) % 100800;
        SU(subs[k], 24, 17, how);
        SU(subs[k], 43, 3, (uint64_t)k + 1);
    }
    uint8_t *s1 = subs[0], *s2 = subs[1], *s3 = subs[2];
    ge_setbitu(s1, 30, 48, 10, (uint64_t)(week % 1024));
    ge_setbitu(s1, 30, 60, 4, e->ura_index);
    ge_setbitu(s1, 30, 64, 6, e->health);
    ge_setbitu(s1, 30, 70, 2, e->iodc >> 8);
    setbits(s1, 30, 160, 8, rnd(e->tgd[0], p2(-31)));
    ge_setbitu(s1, 30, 168, 8, e->iodc & 0xFF);
    ge_setbitu(s1, 30, 176, 16, gc_f64_as_u64(round(toc / 16.0)));
    setbits(s1, 30, 192, 8, rnd(e->af2, p2(-55)));
    setbits(s1, 30, 200, 16, rnd(e->af1, p2(-43)));
    setbits(s1, 30, 216, 22, rnd(e->af0, p2(-31)));
    ge_setbitu(s2, 30, 48, 8, e->iode);
    setbits(s2, 30, 56, 16, rnd(e->crs, p2(-5)));
    setbits(s2, 30, 72, 16, rnd(e->delta_n / SC, p2(-43)));
    setbits(s2, 30, 88, 32, rnd(e->m0 / SC, p2(-31)));
    setbits(s2, 30, 120, 16, rnd(e->cuc, p2(-29)));
    ge_setbitu(s2, 30, 136, 32, (uint64_t)rnd(e->e, p2(-33)));
    setbits(s2, 30, 168, 16, rnd(e->cus, p2(-29)));
    ge_setbitu(s2, 30, 184, 32, (uint64_t)rnd(e->sqrt_a, p2(-19)));
    ge_setbitu(s2, 30, 216, 16, gc_f64_as_u64(round(toe / 16.0)));
    setbits(s3, 30, 48, 16, rnd(e->cic, p2(-29)));
    setbits(s3, 30, 64, 32, rnd(e->omega0 / SC, p2(-31)));
    setbits(s3, 30, 96, 16, rnd(e->cis, p2(-29)));
    setbits(s3, 30, 112, 32, rnd(e->i0 / SC, p2(-31)));
    setbits(s3, 30, 144, 16, rnd(e->crc, p2(-5)));
    setbits(s3, 30, 160, 32, rnd(e->omega / SC, p2(-31)));
    setbits(s3, 30, 192, 24, rnd(e->omega_dot / SC, p2(-43)));
    ge_setbitu(s3, 30, 216, 8, e->iode);
    setbits(s3, 30, 224, 14, rnd(e->idot / SC, p2(-43)));
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 10; i++) out[k][i] = (uint32_t)ge_getbitu(subs[k], 30, 24 * (size_t)i, 24) << 6;
}

/* Galileo I/NAV. */
static uint32_t inav_crc(const uint8_t *even, const uint8_t *odd)
{
    uint8_t crc_buf[26] = {0};
    for (size_t i = 0; i < 15; i++) ge_setbitu(crc_buf, 26, 4 + 8 * i, 8, ge_getbitu(even, 16, 8 * i, 8));
    for (size_t i = 0; i < 11; i++) ge_setbitu(crc_buf, 26, 118 + 8 * i, 8, ge_getbitu(odd, 16, 8 * i, 8));
    return gc_crc24q(crc_buf, 25);
}

static bool inav_word(const uint32_t *words, size_t n, uint8_t *t, uint8_t w[16])
{
    if (n < 8) return false;
    uint8_t b[32] = {0};
    for (size_t i = 0; i < 8; i++) ge_setbitu(b, 32, 32 * i, 32, words[i]);
    const uint8_t *even = b, *odd = b + 16;
    if (ge_getbitu(even, 16, 0, 1) != 0 || ge_getbitu(odd, 16, 0, 1) != 1) return false;
    if (ge_getbitu(even, 16, 1, 1) == 1 || ge_getbitu(odd, 16, 1, 1) == 1) return false;
    if (inav_crc(even, odd) != (uint32_t)ge_getbitu(odd, 16, 82, 24)) return false;
    memset(w, 0, 16);
    for (size_t i = 0; i < 14; i++) w[i] = (uint8_t)ge_getbitu(even, 16, 2 + 8 * i, 8);
    for (size_t i = 0; i < 2; i++) w[14 + i] = (uint8_t)ge_getbitu(odd, 16, 2 + 8 * i, 8);
    *t = (uint8_t)ge_getbitu(w, 16, 0, 6);
    return true;
}

static bool decode_inav(gc_sat sat, uint8_t w[5][16], ge_epoch near, ge_kepler_eph *out)
{
    for (int k = 0; k < 5; k++)
        if (ge_getbitu(w[k], 16, 0, 6) != (uint64_t)(k + 1)) return false;
    uint64_t iod0 = ge_getbitu(w[0], 16, 6, 10);
    for (int k = 1; k < 4; k++)
        if (ge_getbitu(w[k], 16, 6, 10) != iod0) return false;
#define U(k, p, l) ge_getbitu(w[k], 16, p, l)
#define I(k, p, l) ge_getbits(w[k], 16, p, l)
    double toe = (double)U(0, 16, 14) * 60.0;
    double m0 = (double)I(0, 30, 32) * p2(-31) * SC;
    double e = (double)U(0, 62, 32) * p2(-33);
    double sqrt_a = (double)U(0, 94, 32) * p2(-19);
    double omega0 = (double)I(1, 16, 32) * p2(-31) * SC;
    double i0 = (double)I(1, 48, 32) * p2(-31) * SC;
    double omega = (double)I(1, 80, 32) * p2(-31) * SC;
    double idot = (double)I(1, 112, 14) * p2(-43) * SC;
    double omega_dot = (double)I(2, 16, 24) * p2(-43) * SC;
    double deln = (double)I(2, 40, 16) * p2(-43) * SC;
    double cuc = (double)I(2, 56, 16) * p2(-29);
    double cus = (double)I(2, 72, 16) * p2(-29);
    double crc = (double)I(2, 88, 16) * p2(-5);
    double crs = (double)I(2, 104, 16) * p2(-5);
    uint8_t sisa = (uint8_t)U(2, 120, 8);
    uint8_t svid = (uint8_t)U(3, 16, 6);
    double cic = (double)I(3, 22, 16) * p2(-29);
    double cis = (double)I(3, 38, 16) * p2(-29);
    double toc = (double)U(3, 54, 14) * 60.0;
    double af0 = (double)I(3, 68, 31) * p2(-34);
    double af1 = (double)I(3, 99, 21) * p2(-46);
    double af2 = (double)I(3, 120, 6) * p2(-59);
    size_t i = 6 + 11 + 11 + 14 + 5;
    double bgd_a = (double)I(4, i, 10) * p2(-32);
    i += 10;
    double bgd_b = (double)I(4, i, 10) * p2(-32);
    i += 10;
    uint32_t e5b_hs = (uint32_t)U(4, i, 2), e1b_hs = (uint32_t)U(4, i + 2, 2), e5b_dvs = (uint32_t)U(4, i + 4, 1),
             e1b_dvs = (uint32_t)U(4, i + 5, 1);
    int64_t wn = (int64_t)U(4, i + 6, 12);
    double tow = (double)U(4, i + 18, 20);
#undef U
#undef I
    if (svid != sat.prn) return false;
    int64_t week = wn + GE_GST_WEEK0_GPS;
    ge_epoch tof = ge_epoch_from_gps(week, tow);
    uint32_t health = e5b_hs << 4 | e5b_dvs << 3 | e1b_hs << 1 | e1b_dvs;
    *out = (ge_kepler_eph){.sat = sat,
                           .source = GE_SRC_GAL_INAV,
                           .iode = (uint32_t)iod0,
                           .iodc = (uint32_t)iod0,
                           .toe = ge_eph_near_week(week, toe, tof),
                           .toc = ge_eph_near_week(week, toc, tof),
                           .sqrt_a = sqrt_a,
                           .e = e,
                           .i0 = i0,
                           .omega0 = omega0,
                           .omega = omega,
                           .m0 = m0,
                           .delta_n = deln,
                           .omega_dot = omega_dot,
                           .idot = idot,
                           .cuc = cuc,
                           .cus = cus,
                           .crc = crc,
                           .crs = crs,
                           .cic = cic,
                           .cis = cis,
                           .af0 = af0,
                           .af1 = af1,
                           .af2 = af2,
                           .tgd = {bgd_a, bgd_b},
                           .ura_index = sisa,
                           .health = health,
                           .healthy = health == 0};
    return plausible(out, near);
}

static void inav_pages(const uint8_t w[16], uint32_t out[8])
{
    uint8_t b[32] = {0};
    uint8_t *even = b, *odd = b + 16;
    ge_setbitu(even, 16, 0, 1, 0);
    ge_setbitu(odd, 16, 0, 1, 1);
    for (size_t i = 0; i < 14; i++) ge_setbitu(even, 16, 2 + 8 * i, 8, w[i]);
    for (size_t i = 0; i < 2; i++) ge_setbitu(odd, 16, 2 + 8 * i, 8, w[14 + i]);
    ge_setbitu(odd, 16, 82, 24, inav_crc(even, odd));
    for (size_t k = 0; k < 8; k++) out[k] = (uint32_t)ge_getbitu(b, 32, 32 * k, 32);
}

/* Semaine et temps du mot 5 : ceux de l'émission `t` (comme ge_encode_lnav). */
void ge_encode_inav(const ge_kepler_eph *e, ge_epoch t, uint32_t out[5][8])
{
    int64_t week, w2;
    double tow, toe, toc;
    ge_epoch_to_gps(t, &week, &tow);
    ge_epoch_to_gps(e->toe, nullptr, &toe);
    ge_epoch_to_gps(e->toc, &w2, &toc);
    uint8_t words[5][16];
    memset(words, 0, sizeof words);
    for (int k = 0; k < 5; k++) {
        SU(words[k], 0, 6, (uint64_t)k + 1);
        if (k < 4) SU(words[k], 6, 10, e->iode);
    }
    SU(words[0], 16, 14, gc_f64_as_u64(round(toe / 60.0)));
    SS(words[0], 30, 32, rnd(e->m0 / SC, p2(-31)));
    SU(words[0], 62, 32, (uint64_t)rnd(e->e, p2(-33)));
    SU(words[0], 94, 32, (uint64_t)rnd(e->sqrt_a, p2(-19)));
    SS(words[1], 16, 32, rnd(e->omega0 / SC, p2(-31)));
    SS(words[1], 48, 32, rnd(e->i0 / SC, p2(-31)));
    SS(words[1], 80, 32, rnd(e->omega / SC, p2(-31)));
    SS(words[1], 112, 14, rnd(e->idot / SC, p2(-43)));
    SS(words[2], 16, 24, rnd(e->omega_dot / SC, p2(-43)));
    SS(words[2], 40, 16, rnd(e->delta_n / SC, p2(-43)));
    SS(words[2], 56, 16, rnd(e->cuc, p2(-29)));
    SS(words[2], 72, 16, rnd(e->cus, p2(-29)));
    SS(words[2], 88, 16, rnd(e->crc, p2(-5)));
    SS(words[2], 104, 16, rnd(e->crs, p2(-5)));
    SU(words[2], 120, 8, e->ura_index);
    SU(words[3], 16, 6, e->sat.prn);
    SS(words[3], 22, 16, rnd(e->cic, p2(-29)));
    SS(words[3], 38, 16, rnd(e->cis, p2(-29)));
    SU(words[3], 54, 14, gc_f64_as_u64(round(toc / 60.0)));
    SS(words[3], 68, 31, rnd(e->af0, p2(-34)));
    SS(words[3], 99, 21, rnd(e->af1, p2(-46)));
    SS(words[3], 120, 6, rnd(e->af2, p2(-59)));
    size_t i = 6 + 11 + 11 + 14 + 5;
    SS(words[4], i, 10, rnd(e->tgd[0], p2(-32)));
    i += 10;
    SS(words[4], i, 10, rnd(e->tgd[1], p2(-32)));
    i += 10;
    SU(words[4], i, 2, (e->health >> 4) & 3);
    SU(words[4], i + 2, 2, (e->health >> 1) & 3);
    SU(words[4], i + 4, 1, (e->health >> 3) & 1);
    SU(words[4], i + 5, 1, e->health & 1);
    SU(words[4], i + 6, 12, (uint64_t)(week - GE_GST_WEEK0_GPS));
    SU(words[4], i + 18, 20, gc_f64_as_u64(floor(tow)) % 604800);
    for (int k = 0; k < 5; k++) inav_pages(words[k], out[k]);
}

/* BeiDou D1. */
static bool bds_bits(const uint32_t *words, size_t n, uint8_t b[38])
{
    if (n < 10) return false;
    memset(b, 0, 38);
    for (size_t i = 0; i < 10; i++) ge_setbitu(b, 38, 30 * i, 30, words[i] & 0x3FFFFFFF);
    return ge_getbitu(b, 38, 0, 11) == 0x712;
}

static bool decode_bds_d1(gc_sat sat, uint8_t s1[38], uint8_t s2[38], uint8_t s3[38], ge_epoch near, ge_kepler_eph *out)
{
    if (ge_getbitu(s1, 38, 15, 3) != 1 || ge_getbitu(s2, 38, 15, 3) != 2 || ge_getbitu(s3, 38, 15, 3) != 3) return false;
#define U(s, p, l) ge_getbitu(s, 38, p, l)
#define I(s, p, l) ge_getbits(s, 38, p, l)
#define U2(s, a, b, c, d) getbitu2(s, 38, a, b, c, d)
#define I2(s, a, b, c, d) getbits2(s, 38, a, b, c, d)
    uint32_t sat_h1 = (uint32_t)U(s1, 42, 1), aodc = (uint32_t)U(s1, 43, 5);
    uint8_t urai = (uint8_t)U(s1, 48, 4);
    int64_t week = (int64_t)U(s1, 60, 13);
    double toc = (double)U2(s1, 73, 9, 90, 8) * 8.0;
    double tgd1 = (double)I(s1, 98, 10) * 0.1e-9;
    double tgd2 = (double)I2(s1, 108, 4, 120, 6) * 0.1e-9;
    double af2 = (double)I(s1, 214, 11) * p2(-66);
    double af0 = (double)I2(s1, 225, 7, 240, 17) * p2(-33);
    double af1 = (double)I2(s1, 257, 5, 270, 17) * p2(-50);
    uint32_t aode = (uint32_t)U(s1, 287, 5);
    double deln = (double)I2(s2, 42, 10, 60, 6) * p2(-43) * SC;
    double cuc = (double)I2(s2, 66, 16, 90, 2) * p2(-31);
    double m0 = (double)I2(s2, 92, 20, 120, 12) * p2(-31) * SC;
    double e = (double)U2(s2, 132, 10, 150, 22) * p2(-33);
    double cus = (double)I(s2, 180, 18) * p2(-31);
    double crc = (double)I2(s2, 198, 4, 210, 14) * p2(-6);
    double crs = (double)I2(s2, 224, 8, 240, 10) * p2(-6);
    double sqrt_a = (double)U2(s2, 250, 12, 270, 20) * p2(-19);
    uint64_t toe1 = U(s2, 290, 2);
    uint64_t toe2 = U2(s3, 42, 10, 60, 5);
    double i0 = (double)I2(s3, 65, 17, 90, 15) * p2(-31) * SC;
    double cic = (double)I2(s3, 105, 7, 120, 11) * p2(-31);
    double omega_dot = (double)I2(s3, 131, 11, 150, 13) * p2(-43) * SC;
    double cis = (double)I2(s3, 163, 9, 180, 9) * p2(-31);
    double idot = (double)I2(s3, 189, 13, 210, 1) * p2(-43) * SC;
    double omega0 = (double)I2(s3, 211, 21, 240, 11) * p2(-31) * SC;
    double omega = (double)I2(s3, 251, 11, 270, 21) * p2(-31) * SC;
#undef U
#undef I
#undef U2
#undef I2
    double toe = (double)((toe1 << 15) | toe2) * 8.0;
    *out = (ge_kepler_eph){.sat = sat,
                           .source = GE_SRC_BDS_D1D2,
                           .iode = aode,
                           .iodc = aodc,
                           /* Semaine d'émission : toe et toc ramenées près de la réception. */
                           .toe = ge_eph_near_week_bdt(week, toe, near),
                           .toc = ge_eph_near_week_bdt(week, toc, near),
                           .sqrt_a = sqrt_a,
                           .e = e,
                           .i0 = i0,
                           .omega0 = omega0,
                           .omega = omega,
                           .m0 = m0,
                           .delta_n = deln,
                           .omega_dot = omega_dot,
                           .idot = idot,
                           .cuc = cuc,
                           .cus = cus,
                           .crc = crc,
                           .crs = crs,
                           .cic = cic,
                           .cis = cis,
                           .af0 = af0,
                           .af1 = af1,
                           .af2 = af2,
                           .tgd = {tgd1, tgd2},
                           .ura_index = urai,
                           .health = sat_h1,
                           .healthy = sat_h1 == 0};
    return plausible(out, near);
}

/* Semaine et SOW de la sous-trame 1 : ceux de l'émission `t` (BDT), pas ceux de toe. */
void ge_encode_bds_d1(const ge_kepler_eph *e, ge_epoch t, uint32_t out[3][10])
{
    int64_t week, w2;
    double sow, toe, toc;
    ge_epoch_to_bdt(t, &week, &sow);
    ge_epoch_to_bdt(e->toe, nullptr, &toe);
    ge_epoch_to_bdt(e->toc, &w2, &toc);
    uint8_t subs[3][38];
    memset(subs, 0, sizeof subs);
    for (int k = 0; k < 3; k++) {
        SU(subs[k], 0, 11, 0x712);
        SU(subs[k], 15, 3, (uint64_t)k + 1);
        setbitu2(subs[k], 38, 18, 8, 30, 12, (gc_f64_as_u64(sow) + 6 * (uint64_t)k) % 604800);
    }
    uint8_t *s1 = subs[0], *s2 = subs[1], *s3 = subs[2];
    ge_setbitu(s1, 38, 42, 1, (uint64_t)e->health & 1);
    ge_setbitu(s1, 38, 43, 5, e->iodc);
    ge_setbitu(s1, 38, 48, 4, e->ura_index);
    ge_setbitu(s1, 38, 60, 13, (uint64_t)week);
    setbitu2(s1, 38, 73, 9, 90, 8, gc_f64_as_u64(round(toc / 8.0)));
    setbits(s1, 38, 98, 10, rnd(e->tgd[0], 0.1e-9));
    setbits2(s1, 38, 108, 4, 120, 6, rnd(e->tgd[1], 0.1e-9));
    setbits(s1, 38, 214, 11, rnd(e->af2, p2(-66)));
    setbits2(s1, 38, 225, 7, 240, 17, rnd(e->af0, p2(-33)));
    setbits2(s1, 38, 257, 5, 270, 17, rnd(e->af1, p2(-50)));
    ge_setbitu(s1, 38, 287, 5, e->iode);
    setbits2(s2, 38, 42, 10, 60, 6, rnd(e->delta_n / SC, p2(-43)));
    setbits2(s2, 38, 66, 16, 90, 2, rnd(e->cuc, p2(-31)));
    setbits2(s2, 38, 92, 20, 120, 12, rnd(e->m0 / SC, p2(-31)));
    setbitu2(s2, 38, 132, 10, 150, 22, (uint64_t)rnd(e->e, p2(-33)));
    setbits(s2, 38, 180, 18, rnd(e->cus, p2(-31)));
    setbits2(s2, 38, 198, 4, 210, 14, rnd(e->crc, p2(-6)));
    setbits2(s2, 38, 224, 8, 240, 10, rnd(e->crs, p2(-6)));
    setbitu2(s2, 38, 250, 12, 270, 20, (uint64_t)rnd(e->sqrt_a, p2(-19)));
    uint64_t toe8 = gc_f64_as_u64(round(toe / 8.0));
    ge_setbitu(s2, 38, 290, 2, toe8 >> 15);
    setbitu2(s3, 38, 42, 10, 60, 5, toe8 & 0x7FFF);
    setbits2(s3, 38, 65, 17, 90, 15, rnd(e->i0 / SC, p2(-31)));
    setbits2(s3, 38, 105, 7, 120, 11, rnd(e->cic, p2(-31)));
    setbits2(s3, 38, 131, 11, 150, 13, rnd(e->omega_dot / SC, p2(-43)));
    setbits2(s3, 38, 163, 9, 180, 9, rnd(e->cis, p2(-31)));
    setbits2(s3, 38, 189, 13, 210, 1, rnd(e->idot / SC, p2(-43)));
    setbits2(s3, 38, 211, 21, 240, 11, rnd(e->omega0 / SC, p2(-31)));
    setbits2(s3, 38, 251, 11, 270, 21, rnd(e->omega / SC, p2(-31)));
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 10; i++) out[k][i] = (uint32_t)ge_getbitu(subs[k], 38, 30 * (size_t)i, 30);
}

/* GLONASS. */
static bool glo_string(const uint32_t *words, size_t n, uint8_t s[10], uint8_t fid[2])
{
    if (n < 4) return false;
    uint8_t b[16];
    for (size_t i = 0; i < 4; i++) {
        b[4 * i] = (uint8_t)(words[i] >> 24);
        b[4 * i + 1] = (uint8_t)(words[i] >> 16);
        b[4 * i + 2] = (uint8_t)(words[i] >> 8);
        b[4 * i + 3] = (uint8_t)words[i];
    }
    uint64_t m = ge_getbitu(b, 16, 1, 4);
    if (m < 1 || m > 15) return false;
    memcpy(s, b, 10);
    fid[0] = b[12];
    fid[1] = b[13];
    return true;
}

static bool decode_glo(uint8_t strings[4][10], int8_t channel, ge_epoch near, ge_glo_eph *out)
{
    uint8_t b[40];
    for (int k = 0; k < 4; k++) memcpy(b + 10 * k, strings[k], 10);
#define U(p, l) ge_getbitu(b, 40, p, l)
#define G(p, l) getbitg(b, 40, p, l)
    uint64_t frn1 = U(1, 4);
    double vx = (double)G(21, 24) * p2(-20) * 1e3, ax = (double)G(45, 5) * p2(-30) * 1e3, x = (double)G(50, 27) * p2(-11) * 1e3;
    uint64_t frn2 = U(81, 4), bn = U(85, 3), tb = U(89, 7);
    double vy = (double)G(101, 24) * p2(-20) * 1e3, ay = (double)G(125, 5) * p2(-30) * 1e3, y = (double)G(130, 27) * p2(-11) * 1e3;
    uint64_t frn3 = U(161, 4);
    double gamn = (double)G(166, 11) * p2(-40);
    double vz = (double)G(181, 24) * p2(-20) * 1e3, az = (double)G(205, 5) * p2(-30) * 1e3, z = (double)G(210, 27) * p2(-11) * 1e3;
    uint64_t frn4 = U(241, 4);
    double taun = (double)G(245, 22) * p2(-30), dtaun = (double)G(267, 5) * p2(-30);
    uint64_t en = U(272, 5);
    uint8_t slot = (uint8_t)U(310, 5);
#undef U
#undef G
    if (frn1 != 1 || frn2 != 2 || frn3 != 3 || frn4 != 4 || slot == 0) return false;
    ge_epoch toe = ge_epoch_from_glonass_tod((double)tb * 900.0, near, nullptr);
    *out = (ge_glo_eph){.sat = {GC_GLONASS, slot},
                        .channel = channel,
                        .iode = (uint32_t)(tb & 0x7F),
                        .toe = toe,
                        .pos = {x, y, z},
                        .vel = {vx, vy, vz},
                        .acc = {ax, ay, az},
                        .taun = taun,
                        .gamn = gamn,
                        .dtaun = dtaun,
                        .age_days = (uint32_t)en,
                        .healthy = (bn & 4) == 0};
    return plausible_glo(out);
}

void ge_encode_glo(const ge_glo_eph *g, uint16_t frame_id, uint32_t out[4][4])
{
    uint8_t b[40] = {0};
    double tod = ge_epoch_to_glonass_tod(g->toe, nullptr);
    uint64_t tb = gc_f64_as_u64(round(tod / 900.0)) & 0x7F;
    double tk = tod - 30.0;
#define PU(p, l, v) ge_setbitu(b, 40, p, l, v)
#define PG(p, l, v) setbitg(b, 40, p, l, v)
    PU(1, 4, 1);
    PU(9, 5, gc_f64_as_u64(floor(tk / 3600.0)) % 24);
    PU(14, 6, gc_f64_as_u64(floor(fmod(tk, 3600.0) / 60.0)));
    PU(20, 1, fmod(tk, 60.0) >= 30.0);
    PG(21, 24, rnd(g->vel[0] / 1e3, p2(-20)));
    PG(45, 5, rnd(g->acc[0] / 1e3, p2(-30)));
    PG(50, 27, rnd(g->pos[0] / 1e3, p2(-11)));
    PU(81, 4, 2);
    PU(85, 3, g->healthy ? 0 : 4);
    PU(89, 7, tb);
    PG(101, 24, rnd(g->vel[1] / 1e3, p2(-20)));
    PG(125, 5, rnd(g->acc[1] / 1e3, p2(-30)));
    PG(130, 27, rnd(g->pos[1] / 1e3, p2(-11)));
    PU(161, 4, 3);
    PG(166, 11, rnd(g->gamn, p2(-40)));
    PG(181, 24, rnd(g->vel[2] / 1e3, p2(-20)));
    PG(205, 5, rnd(g->acc[2] / 1e3, p2(-30)));
    PG(210, 27, rnd(g->pos[2] / 1e3, p2(-11)));
    PU(241, 4, 4);
    PG(245, 22, rnd(g->taun, p2(-30)));
    PG(267, 5, rnd(g->dtaun, p2(-30)));
    PU(272, 5, g->age_days);
    PU(310, 5, g->sat.prn);
#undef PU
#undef PG
    for (int k = 0; k < 4; k++) {
        uint8_t s[16] = {0};
        memcpy(s, b + 10 * k, 10);
        s[12] = (uint8_t)(frame_id >> 8);
        s[13] = (uint8_t)frame_id;
        for (int w = 0; w < 4; w++)
            out[k][w] = (uint32_t)s[4 * w] << 24 | (uint32_t)s[4 * w + 1] << 16 | (uint32_t)s[4 * w + 2] << 8 | s[4 * w + 3];
    }
}

int ge_ubx_encode_sfrbx(const ge_ephemeris *e, ge_epoch t, ge_bytes **out, size_t *n)
{
    if (!e || !out || !n) return GC_ERR_NULL;
    *out = nullptr;
    *n = 0;
    uint32_t w10[3][10], w8[5][8], w4[4][4];
    size_t cnt = 0, nw = 0;
    const uint32_t *rows[5];
    gc_sat sat;
    uint8_t sig_id = 0, freq = 0;
    if (!e->glonass) {
        const ge_kepler_eph *k = &e->k;
        sat = k->sat;
        if (k->sat.sys == GC_GPS || k->sat.sys == GC_QZSS) {
            ge_encode_lnav(k, t, w10);
            cnt = 3;
            nw = 10;
            for (int i = 0; i < 3; i++) rows[i] = w10[i];
        } else if (k->sat.sys == GC_GALILEO) {
            ge_encode_inav(k, t, w8);
            cnt = 5;
            nw = 8;
            sig_id = 1;
            for (int i = 0; i < 5; i++) rows[i] = w8[i];
        } else if (k->sat.sys == GC_BEIDOU && !is_bds_geo(k->sat.prn)) {
            ge_encode_bds_d1(k, t, w10);
            cnt = 3;
            nw = 10;
            for (int i = 0; i < 3; i++) rows[i] = w10[i];
        } else
            return GC_OK;
    } else {
        sat = e->g.sat;
        uint16_t fid = (uint16_t)gc_f64_as_u64(floor(ge_epoch_to_glonass_tod(t, nullptr) / 30.0));
        ge_encode_glo(&e->g, fid, w4);
        cnt = 4;
        nw = 4;
        freq = (uint8_t)(e->g.channel + 7);
        for (int i = 0; i < 4; i++) rows[i] = w4[i];
    }
    ge_bytes *v = calloc(cnt, sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    for (size_t i = 0; i < cnt; i++) {
        int rc = sfrbx(sat, sig_id, freq, rows[i], nw, &v[i]);
        if (rc != GC_OK) {
            ge_bytes_list_free(v, cnt);
            return rc;
        }
    }
    *out = v;
    *n = cnt;
    return GC_OK;
}

/* ---- NavDecoder -------------------------------------------------------------------------------------- */
void ge_nav_decoder_free(ge_nav_decoder *d)
{
    if (!d) return;
    free(d->nav);
    d->nav = nullptr;
    d->n_nav = d->cap_nav = 0;
}

ge_leap_source *ge_nav_decoder_leap_source(const ge_nav_decoder *d) { return d->leap ? d->leap : ge_leap_global(); }

static ge_sat_nav *nav_get(const ge_nav_decoder *d, gc_sat sat)
{
    for (size_t i = 0; i < d->n_nav; i++)
        if (d->nav[i].sat.sys == sat.sys && d->nav[i].sat.prn == sat.prn) return &d->nav[i];
    return nullptr;
}

static ge_sat_nav *nav_entry(ge_nav_decoder *d, gc_sat sat)
{
    ge_sat_nav *s = nav_get(d, sat);
    if (s) return s;
    size_t lo = 0;
    while (lo < d->n_nav && gc_sat_cmp(d->nav[lo].sat, sat) < 0) lo++;
    if (d->n_nav == d->cap_nav) {
        size_t nc = d->cap_nav ? d->cap_nav * 2 : 16;
        ge_sat_nav *q = realloc(d->nav, nc * sizeof *q);
        if (!q) return nullptr;
        d->nav = q;
        d->cap_nav = nc;
    }
    memmove(d->nav + lo + 1, d->nav + lo, (d->n_nav - lo) * sizeof *d->nav);
    memset(&d->nav[lo], 0, sizeof d->nav[lo]);
    d->nav[lo].sat = sat;
    d->n_nav++;
    return &d->nav[lo];
}

static int emit(ge_nav_decoder *d, gc_sat sat, const ge_ephemeris *e, bool checked, ge_ephemeris *out)
{
    ge_sat_nav *st = nav_get(d, sat);
    if (!st) return GC_NONE;
    if (!checked && !(st->has_pending && ge_eph_eq(&st->pending, e))) {
        st->has_pending = true;
        st->pending = *e;
        return GC_NONE;
    }
    st->has_pending = false;
    if (st->has_last && ge_eph_eq(&st->last, e)) return GC_NONE;
    st->has_last = true;
    st->last = *e;
    *out = *e;
    return GC_OK;
}

static void utc_observe(ge_nav_decoder *d, ge_leap_origin origin, const int64_t u[4], ge_epoch near, int64_t offset)
{
    int64_t dt_ls = u[0], wn_lsf = u[1], dn = u[2], dt_lsf = u[3];
    if (dn < 1 || dn > 7) return;
    int64_t nw;
    double tow;
    ge_epoch_to_gps(near, &nw, &tow);
    int64_t week = ge_resolve_week(wn_lsf, 8, nw - offset) + offset;
    ge_leap_observation o = {.origin = origin, .validated = true, .at = near, .current_s = dt_ls};
    if (dt_lsf != dt_ls) {
        o.has_next = true;
        o.next = ge_leap_announcement_from_week_day(week, dn, dt_lsf);
    }
    (void)ge_leap_observe(ge_nav_decoder_leap_source(d), &o);
}

int ge_nav_lnav(ge_nav_decoder *d, gc_sat sat, const uint8_t bin[30], ge_epoch near, ge_ephemeris *out)
{
    uint8_t b[30];
    memcpy(b, bin, 30);
    if (GU(b, 0, 8) != 0x8B) return GC_NONE;
    size_t id = (size_t)GU(b, 43, 3);
    if (GU(b, 43, 3) == 4 && GU(b, 50, 6) == 56) {
        int64_t u[4] = {GS(b, 192, 8), (int64_t)GU(b, 200, 8), (int64_t)GU(b, 208, 8), GS(b, 216, 8)};
        if (d->has_lnav_utc_pending && memcmp(d->lnav_utc_pending, u, sizeof u) == 0)
            utc_observe(d, GE_LEAP_GPS_LNAV, u, near, 0);
        d->has_lnav_utc_pending = true;
        memcpy(d->lnav_utc_pending, u, sizeof u);
        return GC_NONE;
    }
    if (id < 1 || id > 3) return GC_NONE;
    ge_sat_nav *st = nav_entry(d, sat);
    if (!st) return GC_ERR_NOMEM;
    memcpy(st->lnav[id - 1], b, 30);
    st->has_lnav[id - 1] = true;
    if (id != 3) return GC_NONE;
    if (!st->has_lnav[0] || !st->has_lnav[1] || !st->has_lnav[2]) return GC_NONE;
    ge_ephemeris e = {.glonass = false};
    if (!decode_lnav(sat, st->lnav[0], st->lnav[1], st->lnav[2], near, &e.k)) return GC_NONE;
    return emit(d, sat, &e, false, out);
}

int ge_nav_inav(ge_nav_decoder *d, gc_sat sat, uint8_t t, const uint8_t win[16], ge_epoch near, ge_ephemeris *out)
{
    uint8_t w[16];
    memcpy(w, win, 16);
    if (GU(w, 0, 6) == 6) {
        int64_t u[4] = {GS(w, 62, 8), (int64_t)GU(w, 86, 8), (int64_t)GU(w, 94, 3), GS(w, 97, 8)};
        utc_observe(d, GE_LEAP_GALILEO_INAV, u, near, GE_GST_WEEK0_GPS);
        return GC_NONE;
    }
    if (t < 1 || t > 5) return GC_NONE;
    ge_sat_nav *st = nav_entry(d, sat);
    if (!st) return GC_ERR_NOMEM;
    memcpy(st->inav[t - 1], w, 16);
    st->has_inav[t - 1] = true;
    if (t != 5) return GC_NONE;
    for (int k = 0; k < 5; k++)
        if (!st->has_inav[k]) return GC_NONE;
    ge_ephemeris e = {.glonass = false};
    if (!decode_inav(sat, st->inav, near, &e.k)) return GC_NONE;
    return emit(d, sat, &e, true, out);
}

int ge_nav_bds_d1(ge_nav_decoder *d, gc_sat sat, const uint8_t bin[38], ge_epoch near, ge_ephemeris *out)
{
    uint8_t b[38];
    memcpy(b, bin, 38);
    if (is_bds_geo(sat.prn) || GU(b, 0, 11) != 0x712) return GC_NONE;
    size_t id = (size_t)GU(b, 15, 3);
    if (id < 1 || id > 5) return GC_NONE;
    ge_sat_nav *st = nav_entry(d, sat);
    if (!st) return GC_ERR_NOMEM;
    if (id <= 3) {
        memcpy(st->d1[id - 1], b, 38);
        st->has_d1[id - 1] = true;
    }
    if (id != 3) return GC_NONE;
    if (!st->has_d1[0] || !st->has_d1[1] || !st->has_d1[2]) return GC_NONE;
    ge_ephemeris e = {.glonass = false};
    if (!decode_bds_d1(sat, st->d1[0], st->d1[1], st->d1[2], near, &e.k)) return GC_NONE;
    return emit(d, sat, &e, false, out);
}

int ge_nav_glo(ge_nav_decoder *d, gc_sat sat, const uint8_t sin[10], uint64_t frame, ge_epoch near, ge_ephemeris *out)
{
    uint8_t s[10];
    memcpy(s, sin, 10);
    size_t m = (size_t)GU(s, 1, 4);
    if (m < 1 || m > 15) return GC_NONE;
    bool has_chan = d->has_glo_channel[sat.prn];
    int8_t chan = d->glo_channel[sat.prn];
    ge_sat_nav *st = nav_entry(d, sat);
    if (!st) return GC_ERR_NOMEM;
    if (frame != st->glo_frame) {
        memset(st->has_glo, 0, sizeof st->has_glo);
        st->glo_frame = frame;
    }
    if (m <= 4) {
        memcpy(st->glo[m - 1], s, 10);
        st->has_glo[m - 1] = true;
    }
    if (m != 4) return GC_NONE;
    for (int k = 0; k < 4; k++)
        if (!st->has_glo[k]) return GC_NONE;
    if (!has_chan) return GC_NONE;
    ge_ephemeris e = {.glonass = true};
    if (!decode_glo(st->glo, chan, near, &e.g)) return GC_NONE;
    if (e.g.sat.sys != sat.sys || e.g.sat.prn != sat.prn) return GC_NONE;
    return emit(d, sat, &e, false, out);
}

int ge_nav_decoder_ephemerides(const ge_nav_decoder *d, const ge_ephemeris ***out, size_t *n)
{
    const ge_ephemeris **v = malloc((d->n_nav ? d->n_nav : 1) * sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    size_t k = 0;
    for (size_t i = 0; i < d->n_nav; i++)
        if (d->nav[i].has_last) v[k++] = &d->nav[i].last;
    *out = v;
    *n = k;
    return GC_OK;
}

/* ---- Converter ----------------------------------------------------------------------------------------- */
void ge_ubx_converter_new(ge_ubx_converter *c, uint16_t station_id)
{
    memset(c, 0, sizeof *c);
    c->station_id = station_id;
}

void ge_ubx_converter_free(ge_ubx_converter *c)
{
    if (!c) return;
    ge_ubx_deframer_free(&c->deframer);
    ge_lock_map_free(&c->lock);
    ge_nav_decoder_free(&c->nav);
}

static int navigation(ge_ubx_converter *c, const uint8_t *p, size_t n, ge_ephemeris *out)
{
    if (!c->has_last_epoch && !c->has_time_hint) return GC_NONE;
    ge_epoch near = c->has_last_epoch ? c->last_epoch : c->time_hint;
    gc_constellation sys;
    uint8_t prn;
    bool has_chan;
    int8_t chan;
    uint32_t *w;
    size_t nw;
    int rc = ge_ubx_parse_sfrbx(p, n, &sys, &prn, &has_chan, &chan, &w, &nw);
    if (rc != GC_OK) return rc;
    gc_sat sat = {sys, prn};
    if (sys == GC_GLONASS && has_chan) {
        c->nav.has_glo_channel[prn] = true;
        c->nav.glo_channel[prn] = chan;
    }
    rc = GC_NONE;
    if (sys == GC_GPS || sys == GC_QZSS) {
        uint8_t b[30];
        if (lnav_bits(w, nw, b)) rc = ge_nav_lnav(&c->nav, sat, b, near, out);
    } else if (sys == GC_GALILEO) {
        uint8_t t, b[16];
        if (inav_word(w, nw, &t, b)) rc = ge_nav_inav(&c->nav, sat, t, b, near, out);
    } else if (sys == GC_BEIDOU) {
        uint8_t b[38];
        if (bds_bits(w, nw, b)) rc = ge_nav_bds_d1(&c->nav, sat, b, near, out);
    } else if (sys == GC_GLONASS) {
        uint8_t s[10], fid[2];
        if (glo_string(w, nw, s, fid)) rc = ge_nav_glo(&c->nav, sat, s, (uint64_t)fid[0] << 8 | fid[1], near, out);
    }
    free(w);
    return rc;
}

int ge_ubx_converter_push(ge_ubx_converter *c, const uint8_t *data, size_t n, ge_rx_output *out)
{
    if (!c || (!data && n) || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    int rc = ge_ubx_deframer_push(&c->deframer, data, n);
    if (rc != GC_OK) return rc;
    for (;;) {
        uint8_t cls, id, *p;
        size_t len;
        rc = ge_ubx_deframer_next(&c->deframer, &cls, &id, &p, &len);
        if (rc == GC_NONE) break;
        if (rc != GC_OK) {
            ge_rx_output_free(out);
            return rc;
        }
        int r = GC_OK;
        if (cls == GE_UBX_RXM && id == GE_UBX_RAWX) {
            ge_epoch_obs e;
            r = ge_ubx_parse_rawx(p, len, c->station_id, &c->lock, &e);
            if (r == GC_OK) {
                c->rawx++;
                int64_t ls;
                bool valid;
                if (ge_ubx_rawx_leap(p, len, &ls, &valid) == GC_OK) {
                    ge_leap_observation o = {.origin = GE_LEAP_UBX_RAWX, .validated = valid, .at = e.t, .current_s = ls};
                    (void)ge_leap_observe(ge_nav_decoder_leap_source(&c->nav), &o);
                }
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
        } else if (cls == GE_UBX_RXM && id == GE_UBX_SFRBX) {
            c->sfrbx++;
            ge_ephemeris e;
            r = navigation(c, p, len, &e);
            if (r == GC_OK)
                r = ge_rx_output_push_eph(out, &e);
            else if (r == GC_NONE)
                r = GC_OK;
        } else if (cls == GE_UBX_MON && id == GE_UBX_MON_RF) {
            ge_rx_health h;
            if (ge_rx_health_from_ubx_mon_rf(p, len, &h) == GC_OK) {
                c->has_health = true;
                c->health = h;
            }
        }
        free(p);
        if (r != GC_OK) {
            ge_rx_output_free(out);
            return r;
        }
    }
    return GC_OK;
}
