/* Observations GNSS : port de crates/gnss-engine/src/obs.rs (décodage MSM4 à MSM7 et encodage
 * MSM7 tels que les fait rtcm-rs 0.11, assemblage des époques, décalages de phase). */
#include "gnss_engine/ge_obs.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_rs.h"

/* ---- Structures --------------------------------------------------------------------------- */
void ge_sat_obs_free(ge_sat_obs *s)
{
    if (!s) return;
    free(s->signals);
    s->signals = nullptr;
    s->n_signals = s->cap_signals = 0;
}

void ge_epoch_obs_free(ge_epoch_obs *e)
{
    if (!e) return;
    for (size_t i = 0; i < e->n_sats; i++) ge_sat_obs_free(&e->sats[i]);
    free(e->sats);
    e->sats = nullptr;
    e->n_sats = e->cap_sats = 0;
}

void ge_msm_block_free(ge_msm_block *b)
{
    if (b) ge_epoch_obs_free(&b->e);
}

static bool grow(void **p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return true;
    size_t nc = *cap ? *cap : 4, bytes;
    while (nc < need)
        if (ckd_mul(&nc, nc, (size_t)2)) return false;
    if (ckd_mul(&bytes, nc, elem)) return false;
    void *q = realloc(*p, bytes);
    if (!q) return false;
    *p = q;
    *cap = nc;
    return true;
}

int ge_sat_obs_push(ge_sat_obs *s, const ge_obs_signal *sig)
{
    if (!s || !sig) return GC_ERR_NULL;
    if (!grow((void **)&s->signals, &s->cap_signals, s->n_signals + 1, sizeof *s->signals)) return GC_ERR_NOMEM;
    s->signals[s->n_signals++] = *sig;
    return GC_OK;
}

/* Ajoute *s en le déplaçant (s est vidé). */
static int epoch_push_move(ge_epoch_obs *e, ge_sat_obs *s)
{
    if (!grow((void **)&e->sats, &e->cap_sats, e->n_sats + 1, sizeof *e->sats)) return GC_ERR_NOMEM;
    e->sats[e->n_sats++] = *s;
    memset(s, 0, sizeof *s);
    return GC_OK;
}

int ge_epoch_obs_push(ge_epoch_obs *e, const ge_sat_obs *s)
{
    if (!e || !s || (!s->signals && s->n_signals)) return GC_ERR_NULL;
    ge_sat_obs c = *s;
    c.signals = nullptr;
    c.n_signals = c.cap_signals = 0;
    for (size_t i = 0; i < s->n_signals; i++)
        if (ge_sat_obs_push(&c, &s->signals[i])) {
            ge_sat_obs_free(&c);
            return GC_ERR_NOMEM;
        }
    int rc = epoch_push_move(e, &c);
    if (rc) ge_sat_obs_free(&c);
    return rc;
}

const ge_obs_signal *ge_sat_obs_signal(const ge_sat_obs *s, gc_signal sig)
{
    if (!s) return nullptr;
    for (size_t i = 0; i < s->n_signals; i++)
        if (gc_signal_eq(s->signals[i].sig, sig)) return &s->signals[i];
    return nullptr;
}

const ge_sat_obs *ge_epoch_obs_sat(const ge_epoch_obs *e, gc_sat sat)
{
    if (!e) return nullptr;
    for (size_t i = 0; i < e->n_sats; i++)
        if (e->sats[i].sat.sys == sat.sys && e->sats[i].sat.prn == sat.prn) return &e->sats[i];
    return nullptr;
}

int ge_sat_obs_frequency(const ge_sat_obs *s, uint8_t band, double *out)
{
    if (!s || !out) return GC_ERR_NULL;
    return gc_frequency(s->sat.sys, band, s->has_glo_channel, s->glo_channel, out);
}

static bool sat_eq(gc_sat a, gc_sat b)
{
    return a.sys == b.sys && a.prn == b.prn;
}

/* ---- Verrouillage, époque ------------------------------------------------------------------- */
uint64_t ge_lock_ms_4bit(uint8_t i)
{
    if (i == 0) return 0;
    return (uint64_t)32 << ((i < 15 ? i : 15) - 1);
}

uint64_t ge_lock_ms_10bit(uint16_t n16)
{
    uint64_t n = n16;
    if (n < 64) return n;
    uint64_t k = n / 32 - 1;
    if (k > 21) k = 21;
    return ((uint64_t)1 << k) * (n - 32 * (n / 32 - 1));
}

uint16_t ge_lock_10bit_from_ms(uint64_t ms)
{
    uint16_t best = 0;
    for (uint16_t n = 0; n <= 704; n++) {
        if (ge_lock_ms_10bit(n) <= ms)
            best = n;
        else
            break;
    }
    return best;
}

static ge_epoch near_tow(double tow, ge_epoch near)
{
    int64_t week;
    ge_epoch_to_gps(near, &week, nullptr);
    ge_epoch e = ge_epoch_from_gps(week, tow);
    double d = ge_epoch_diff(e, near), w = (double)GE_WEEK_S;
    if (d > w / 2.0) return ge_epoch_from_gps(gc_wrap_sub(week, 1), tow);
    if (d < -w / 2.0) return ge_epoch_from_gps(gc_wrap_add(week, 1), tow);
    return e;
}

ge_epoch ge_msm_epoch(gc_constellation sys, uint32_t raw, ge_epoch near)
{
    if (sys == GC_GLONASS) return ge_epoch_from_glonass_tod((double)(raw % 86400000u) / 1e3, near, nullptr);
    if (sys == GC_BEIDOU) return near_tow((double)raw / 1e3 + (double)GE_BDT_GPS_OFFSET_S, near);
    return near_tow((double)raw / 1e3, near);
}

gc_sat ge_msm_sat(gc_constellation sys, uint8_t id)
{
    return gc_sat_new(sys, sys == GC_SBAS ? (uint8_t)(id + 19) : id);
}

/* ---- Numéros de signal MSM (msm_mappings de rtcm-rs) ----------------------------------------- */
typedef struct {
    uint8_t id, band;
    char attr;
} sigmap_t;

static const sigmap_t MAP_GPS[] = {{2, 1, 'C'},  {3, 1, 'P'},  {4, 1, 'W'},  {8, 2, 'C'},  {9, 2, 'P'},
                                   {10, 2, 'W'}, {15, 2, 'S'}, {16, 2, 'L'}, {17, 2, 'X'}, {22, 5, 'I'},
                                   {23, 5, 'Q'}, {24, 5, 'X'}, {30, 1, 'S'}, {31, 1, 'L'}, {32, 1, 'X'}};
static const sigmap_t MAP_GLO[] = {{2, 1, 'C'}, {3, 1, 'P'}, {8, 2, 'C'}, {9, 2, 'P'}};
static const sigmap_t MAP_GAL[] = {{2, 1, 'C'},  {3, 1, 'A'},  {4, 1, 'B'},  {5, 1, 'X'},  {6, 1, 'Z'},
                                   {8, 6, 'C'},  {9, 6, 'A'},  {10, 6, 'B'}, {11, 6, 'X'}, {12, 6, 'Z'},
                                   {14, 7, 'I'}, {15, 7, 'Q'}, {16, 7, 'X'}, {18, 8, 'I'}, {19, 8, 'Q'},
                                   {20, 8, 'X'}, {22, 5, 'I'}, {23, 5, 'Q'}, {24, 5, 'X'}};
static const sigmap_t MAP_SBAS[] = {{2, 1, 'C'}, {22, 5, 'I'}, {23, 5, 'Q'}, {24, 5, 'X'}};
static const sigmap_t MAP_QZSS[] = {{2, 1, 'C'},  {9, 6, 'S'},  {10, 6, 'L'}, {11, 6, 'X'}, {15, 2, 'S'},
                                    {16, 2, 'L'}, {17, 2, 'X'}, {22, 5, 'I'}, {23, 5, 'Q'}, {24, 5, 'X'},
                                    {30, 1, 'S'}, {31, 1, 'L'}, {32, 1, 'X'}};
static const sigmap_t MAP_BDS[] = {{2, 2, 'I'},  {3, 2, 'Q'},  {4, 2, 'X'},  {8, 6, 'I'},  {9, 6, 'Q'},  {10, 6, 'X'},
                                   {14, 7, 'I'}, {15, 7, 'Q'}, {16, 7, 'X'}, {22, 5, 'D'}, {23, 5, 'P'}, {24, 5, 'X'},
                                   {25, 7, 'D'}, {30, 1, 'D'}, {31, 1, 'P'}, {32, 1, 'X'}};
static const sigmap_t MAP_NAVIC[] = {{8, 9, 'A'}, {22, 5, 'A'}};

static const sigmap_t *sigmap(gc_constellation sys, size_t *n)
{
#define M(t)                                                                                   \
    do {                                                                                       \
        *n = sizeof t / sizeof t[0];                                                           \
        return t;                                                                              \
    } while (0)
    switch (sys) {
    case GC_GPS: M(MAP_GPS);
    case GC_GLONASS: M(MAP_GLO);
    case GC_GALILEO: M(MAP_GAL);
    case GC_SBAS: M(MAP_SBAS);
    case GC_QZSS: M(MAP_QZSS);
    case GC_BEIDOU: M(MAP_BDS);
    case GC_NAVIC: M(MAP_NAVIC);
    default: *n = 0; return nullptr;
    }
#undef M
}

/* `to_id` : 0 si le signal n'a pas de numéro. */
static uint8_t to_id(gc_constellation sys, gc_signal sig)
{
    size_t n;
    const sigmap_t *m = sigmap(sys, &n);
    for (size_t i = 0; i < n; i++)
        if (m[i].band == sig.band && (uint32_t)(unsigned char)m[i].attr == sig.attr) return m[i].id;
    return 0;
}

static bool to_sig(gc_constellation sys, uint8_t id, gc_signal *out)
{
    size_t n;
    const sigmap_t *m = sigmap(sys, &n);
    for (size_t i = 0; i < n; i++)
        if (m[i].id == id) {
            *out = gc_signal_new(m[i].band, (uint32_t)(unsigned char)m[i].attr);
            return true;
        }
    return false;
}

bool ge_msm_signal_ok(gc_constellation sys, gc_signal sig)
{
    return sys != GC_NAVIC && to_id(sys, sig) != 0;
}

/* ---- Lecture des champs ------------------------------------------------------------------- */
typedef struct {
    gc_bitreader br;
    bool bad;
} rd_t;

static uint64_t gu(rd_t *r, unsigned len)
{
    uint64_t v = 0;
    if (r->bad || !gc_br_u(&r->br, len, &v)) {
        r->bad = true;
        return 0;
    }
    return v;
}

static int64_t gs(rd_t *r, unsigned len)
{
    int64_t v = 0;
    if (r->bad || !gc_br_i(&r->br, len, &v)) {
        r->bad = true;
        return 0;
    }
    return v;
}

static unsigned popcount64(uint64_t m)
{
    unsigned c = 0;
    for (; m; m &= m - 1) c++;
    return c;
}

/* Valeurs MSM décodées, par satellite et par cellule. */
typedef struct {
    uint8_t id;
    bool int_ok;
    uint8_t int_ms;
    double mod_ms;
    bool chan_ok;
    int8_t chan;
    bool rate_ok;
    int16_t rate;
} msat_t;

typedef struct {
    uint8_t sat_id;
    gc_signal sig;
    bool pr_ok, ph_ok, cnr_ok, rate_ok;
    double pr, ph, cnr, rate;
    uint64_t lock_ms;
    bool half;
} mcell_t;

static bool channel_lookup(const ge_glo_channel *ch, size_t n, gc_sat sat, int8_t *out)
{
    for (size_t i = 0; i < n; i++)
        if (sat_eq(ch[i].sat, sat)) {
            *out = ch[i].channel;
            return true;
        }
    return false;
}

int ge_msm_from_rtcm(const uint8_t *payload, size_t len, ge_epoch near, const ge_glo_channel *channels,
                     size_t n_channels, ge_msm_block *out)
{
    if (!out || (!payload && len) || (!channels && n_channels)) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    if (len < 2) return GC_NONE;
    unsigned num = (unsigned)payload[0] << 4 | (unsigned)payload[1] >> 4;
    if (num < 1074 || num > 1137) return GC_NONE;
    unsigned kind = num % 10, base = num - kind;
    if (kind < 4 || kind > 7) return GC_NONE;
    gc_constellation sys;
    switch (base) {
    case 1070: sys = GC_GPS; break;
    case 1080: sys = GC_GLONASS; break;
    case 1090: sys = GC_GALILEO; break;
    case 1100: sys = GC_SBAS; break;
    case 1110: sys = GC_QZSS; break;
    case 1120: sys = GC_BEIDOU; break;
    case 1130: sys = GC_NAVIC; break;
    default: return GC_NONE;
    }
    bool ext = kind >= 6, with_rate = kind == 5 || kind == 7, glo = sys == GC_GLONASS;
    rd_t r;
    gc_br_init(&r.br, payload, len);
    r.bad = false;
    (void)gu(&r, 12);
    uint16_t station = (uint16_t)gu(&r, 12);
    uint32_t raw;
    if (glo) {
        (void)gu(&r, 3);
        raw = (uint32_t)gu(&r, 27);
    } else {
        raw = (uint32_t)gu(&r, 30);
    }
    bool more = gu(&r, 1) != 0;
    (void)gu(&r, 3);
    (void)gu(&r, 7);
    (void)gu(&r, 2);
    (void)gu(&r, 2);
    (void)gu(&r, 1);
    (void)gu(&r, 3);
    uint64_t sat_mask = gu(&r, 64);
    uint32_t sig_mask = (uint32_t)gu(&r, 32);
    if (r.bad) return GC_NONE;
    unsigned nsat = popcount64(sat_mask), nsig = popcount64(sig_mask), ncell = nsat * nsig;
    if (ncell == 0 || ncell > 64) return GC_NONE;
    uint64_t cell_mask = gu(&r, ncell);
    uint8_t sat_ids[64], sig_ids[32];
    unsigned k = 0;
    for (unsigned i = 0; i < 64; i++)
        if ((sat_mask >> (63 - i)) & 1) sat_ids[k++] = (uint8_t)(i + 1);
    k = 0;
    for (unsigned i = 0; i < 32; i++)
        if ((sig_mask >> (31 - i)) & 1) sig_ids[k++] = (uint8_t)(i + 1);
    msat_t sats[64];
    mcell_t cells[64];
    unsigned nc = 0;
    for (unsigned i = 0; i < ncell; i++)
        if ((cell_mask >> (ncell - 1 - i)) & 1) {
            memset(&cells[nc], 0, sizeof cells[nc]);
            cells[nc].sat_id = sat_ids[i / nsig];
            if (!to_sig(sys, sig_ids[i % nsig], &cells[nc].sig)) return GC_NONE;
            nc++;
        }
    memset(sats, 0, sizeof sats);
    for (unsigned i = 0; i < nsat; i++) {
        sats[i].id = sat_ids[i];
        uint8_t v = (uint8_t)gu(&r, 8);
        sats[i].int_ok = v != 255;
        sats[i].int_ms = v;
    }
    if (with_rate)
        for (unsigned i = 0; i < nsat; i++) {
            uint8_t v = (uint8_t)gu(&r, 4);
            if (glo && v != 15) {
                sats[i].chan_ok = true;
                sats[i].chan = (int8_t)((int)v - 7);
            }
        }
    for (unsigned i = 0; i < nsat; i++) sats[i].mod_ms = (double)gu(&r, 10) * (1.0 / 1024.0);
    if (with_rate)
        for (unsigned i = 0; i < nsat; i++) {
            int64_t v = gs(&r, 14);
            sats[i].rate_ok = v != -0x2000;
            sats[i].rate = (int16_t)v;
        }
    unsigned lpr = ext ? 20 : 15, lph = ext ? 24 : 22;
    int64_t ipr = ext ? -0x80000 : -0x4000, iph = ext ? -0x800000 : -0x200000;
    double rpr = ext ? 0x1p-29 : 0x1p-24, rph = ext ? 0x1p-31 : 0x1p-29;
    for (unsigned i = 0; i < nc; i++) {
        int64_t v = gs(&r, lpr);
        cells[i].pr_ok = v != ipr;
        cells[i].pr = (double)v * rpr;
    }
    for (unsigned i = 0; i < nc; i++) {
        int64_t v = gs(&r, lph);
        cells[i].ph_ok = v != iph;
        cells[i].ph = (double)v * rph;
    }
    for (unsigned i = 0; i < nc; i++)
        cells[i].lock_ms = ext ? ge_lock_ms_10bit((uint16_t)gu(&r, 10)) : ge_lock_ms_4bit((uint8_t)gu(&r, 4));
    for (unsigned i = 0; i < nc; i++) cells[i].half = gu(&r, 1) != 0;
    for (unsigned i = 0; i < nc; i++) {
        uint64_t v = gu(&r, ext ? 10 : 6);
        cells[i].cnr_ok = v != 0;
        cells[i].cnr = ext ? (double)v * (1.0 / 16.0) : (double)(uint8_t)v;
    }
    if (with_rate)
        for (unsigned i = 0; i < nc; i++) {
            int64_t v = gs(&r, 15);
            cells[i].rate_ok = v != -0x4000;
            cells[i].rate = (double)v * 0.0001;
        }
    if (r.bad) return GC_NONE;

    /* convert */
    ge_msm_block b;
    memset(&b, 0, sizeof b);
    b.e.t = ge_msm_epoch(sys, raw, near);
    b.e.station_id = station;
    b.more = more;
    for (unsigned i = 0; i < nsat; i++) {
        if (!sats[i].int_ok) continue;
        ge_sat_obs so;
        memset(&so, 0, sizeof so);
        so.sat = ge_msm_sat(sys, sats[i].id);
        if (sats[i].chan_ok) {
            so.has_glo_channel = true;
            so.glo_channel = sats[i].chan;
        } else if (glo) {
            so.has_glo_channel = channel_lookup(channels, n_channels, so.sat, &so.glo_channel);
        }
        double rr = (double)sats[i].int_ms + sats[i].mod_ms;
        for (unsigned c = 0; c < nc; c++) {
            const mcell_t *ce = &cells[c];
            if (ce->sat_id != sats[i].id) continue;
            double f;
            bool f_ok = gc_frequency(sys, ce->sig.band, so.has_glo_channel, so.glo_channel, &f) == GC_OK;
            ge_obs_signal s;
            memset(&s, 0, sizeof s);
            s.sig = ce->sig;
            if (ce->pr_ok) {
                s.has_code = true;
                s.code = (rr + ce->pr) * GC_C / 1e3;
            }
            if (ce->ph_ok && f_ok) {
                s.has_phase = true;
                s.phase = (rr + ce->ph) * GC_C / 1e3 * f / GC_C;
            }
            if (sats[i].rate_ok && ce->rate_ok && f_ok) {
                s.has_doppler = true;
                s.doppler = -((double)sats[i].rate + ce->rate) * f / GC_C;
            }
            s.has_cnr = ce->cnr_ok;
            s.cnr = ce->cnr_ok ? ce->cnr : 0.0;
            s.has_lock = true;
            s.lock_ms = ce->lock_ms;
            s.half_cycle = ce->half;
            if (ge_sat_obs_push(&so, &s)) {
                ge_sat_obs_free(&so);
                ge_msm_block_free(&b);
                return GC_ERR_NOMEM;
            }
        }
        if (so.n_signals == 0) continue;
        if (epoch_push_move(&b.e, &so)) {
            ge_sat_obs_free(&so);
            ge_msm_block_free(&b);
            return GC_ERR_NOMEM;
        }
    }
    *out = b;
    return GC_OK;
}

/* ---- EpochAssembler ------------------------------------------------------------------------ */
void ge_epoch_assembler_init(ge_epoch_assembler *a)
{
    if (a) memset(a, 0, sizeof *a);
}

void ge_epoch_assembler_free(ge_epoch_assembler *a)
{
    if (!a) return;
    for (size_t i = 0; i < a->n_open; i++) ge_epoch_obs_free(&a->open[i]);
    for (size_t i = 0; i < a->n_ready; i++) ge_epoch_obs_free(&a->ready[a->head + i]);
    free(a->ready);
    memset(a, 0, sizeof *a);
}

static void sort_sats(ge_epoch_obs *e)
{
    for (size_t i = 1; i < e->n_sats; i++)
        for (size_t j = i; j > 0 && gc_sat_cmp(e->sats[j - 1].sat, e->sats[j].sat) > 0; j--) {
            ge_sat_obs t = e->sats[j];
            e->sats[j] = e->sats[j - 1];
            e->sats[j - 1] = t;
        }
}

static int close_open(ge_epoch_assembler *a, size_t i)
{
    if (a->head > 0 && a->head + a->n_ready + 1 > a->cap_ready) {
        memmove(a->ready, a->ready + a->head, a->n_ready * sizeof *a->ready);
        a->head = 0;
    }
    if (!grow((void **)&a->ready, &a->cap_ready, a->head + a->n_ready + 1, sizeof *a->ready)) return GC_ERR_NOMEM;
    ge_epoch_obs e = a->open[i];
    memmove(&a->open[i], &a->open[i + 1], (a->n_open - i - 1) * sizeof a->open[0]);
    a->n_open--;
    sort_sats(&e);
    a->has_last_closed = true;
    a->last_t = e.t;
    a->last_id = e.station_id;
    a->ready[a->head + a->n_ready++] = e;
    return GC_OK;
}

bool ge_epoch_assembler_pop(ge_epoch_assembler *a, ge_epoch_obs *out)
{
    if (!a || !out || a->n_ready == 0) return false;
    *out = a->ready[a->head++];
    a->n_ready--;
    if (a->n_ready == 0) a->head = 0;
    return true;
}

static bool same_t(ge_epoch a, ge_epoch b)
{
    return fabs(ge_epoch_diff(a, b)) <= 1e-3;
}

int ge_epoch_assembler_push(ge_epoch_assembler *a, ge_msm_block *block, ge_epoch_obs *out, bool *has_out)
{
    if (!a || !block || !out || !has_out) return GC_ERR_NULL;
    *has_out = false;
    int rc = GC_OK;
    ge_epoch bt = block->e.t;
    uint16_t bid = block->e.station_id;
    bool mixed = false;
    for (size_t i = 0; i < a->n_open; i++) mixed |= same_t(a->open[i].t, bt) && a->open[i].station_id != bid;
    if (mixed || (a->has_last_closed && same_t(a->last_t, bt) && a->last_id != bid)) a->mixed_station_ids++;
    size_t i = 0;
    while (i < a->n_open) {
        const ge_epoch_obs *e = &a->open[i];
        if (!same_t(e->t, bt) && (e->station_id == bid || ge_epoch_diff(e->t, bt) < 0.0)) {
            if ((rc = close_open(a, i))) goto fin;
        } else {
            i++;
        }
    }
    size_t idx = a->n_open;
    for (size_t k = 0; k < a->n_open; k++)
        if (a->open[k].station_id == bid) {
            idx = k;
            break;
        }
    if (idx == a->n_open) {
        if (a->n_open >= GE_ASSEMBLER_MAX_OPEN && (rc = close_open(a, 0))) goto fin;
        memset(&a->open[a->n_open], 0, sizeof a->open[0]);
        a->open[a->n_open].t = bt;
        a->open[a->n_open].station_id = bid;
        idx = a->n_open++;
    }
    ge_epoch_obs *cur = &a->open[idx];
    for (size_t s = 0; s < block->e.n_sats; s++) {
        ge_sat_obs *so = &block->e.sats[s];
        ge_sat_obs *ex = nullptr;
        for (size_t k = 0; k < cur->n_sats; k++)
            if (sat_eq(cur->sats[k].sat, so->sat)) {
                ex = &cur->sats[k];
                break;
            }
        if (ex) {
            for (size_t g = 0; g < so->n_signals; g++)
                if (!ge_sat_obs_signal(ex, so->signals[g].sig) && (rc = ge_sat_obs_push(ex, &so->signals[g])))
                    goto fin;
            if (!ex->has_glo_channel) {
                ex->has_glo_channel = so->has_glo_channel;
                ex->glo_channel = so->glo_channel;
            }
        } else if ((rc = epoch_push_move(cur, so))) {
            goto fin;
        }
    }
    if (!block->more && (rc = close_open(a, idx))) goto fin;
    *has_out = ge_epoch_assembler_pop(a, out);
fin:
    ge_msm_block_free(block);
    return rc;
}

bool ge_epoch_assembler_flush(ge_epoch_assembler *a, ge_epoch_obs *out)
{
    if (!a || !out) return false;
    if (ge_epoch_assembler_pop(a, out)) return true;
    if (a->n_open == 0) return false;
    /* min_by : le premier minimum (ordre partiel sur les écarts, NaN = égal). */
    size_t best = 0;
    for (size_t i = 1; i < a->n_open; i++)
        if (ge_epoch_diff(a->open[best].t, a->open[i].t) > 0.0) best = i;
    if (close_open(a, best)) return false;
    return ge_epoch_assembler_pop(a, out);
}

/* ---- Encodage MSM7 ------------------------------------------------------------------------- */
#define FINE_PHASE_LIMIT_MS (1.0 / 256.0)

void ge_msm7_encoder_init(ge_msm7_encoder *e)
{
    if (e) memset(e, 0, sizeof *e);
}

void ge_msm7_encoder_free(ge_msm7_encoder *e)
{
    if (!e) return;
    free(e->offsets);
    memset(e, 0, sizeof *e);
}

void ge_payloads_free(ge_payloads *p)
{
    if (!p) return;
    free(p->items);
    p->items = nullptr;
    p->n = 0;
}

static ge_phase_offset *find_offset(const ge_msm7_encoder *e, gc_sat sat, gc_signal sig)
{
    for (size_t i = 0; i < e->n; i++)
        if (sat_eq(e->offsets[i].sat, sat) && gc_signal_eq(e->offsets[i].sig, sig)) return &e->offsets[i];
    return nullptr;
}

int ge_msm7_phase_offset_cycles(const ge_msm7_encoder *e, gc_sat sat, gc_signal sig, int64_t *out)
{
    if (!e || !out) return GC_ERR_NULL;
    const ge_phase_offset *o = find_offset(e, sat, sig);
    if (!o) return GC_NONE;
    *out = o->cycles;
    return GC_OK;
}

/* `phase_field` : GC_OK, *has_v et *v (phase fine, ms), *lock (DF407) ; GC_ERR_NOMEM. */
static int phase_field(ge_msm7_encoder *enc, ge_epoch t, gc_sat sat, const ge_obs_signal *sig, double f,
                       double rough_ms, bool *has_v, double *v, uint16_t *lock10)
{
    uint64_t lock_in = sig->has_lock ? sig->lock_ms : 0;
    *has_v = false;
    *v = 0.0;
    if (!sig->has_phase || !isfinite(sig->phase)) {
        *lock10 = ge_lock_10bit_from_ms(lock_in);
        return GC_OK;
    }
    double phase = sig->phase;
    ge_phase_offset *st = find_offset(enc, sat, sig->sig);
    if (!st) {
        if (!grow((void **)&enc->offsets, &enc->cap, enc->n + 1, sizeof *enc->offsets)) return GC_ERR_NOMEM;
        st = &enc->offsets[enc->n++];
        memset(st, 0, sizeof *st);
        st->sat = sat;
        st->sig = sig->sig;
    }
#define FINE(n) ((phase - (double)(n)) / f * 1e3 - rough_ms)
    if (fabs(FINE(st->cycles)) >= FINE_PHASE_LIMIT_MS) {
        double n = round(phase - rough_ms * f / 1e3);
        if (!isfinite(n) || fabs(n) > 9.0e15) {
            *lock10 = ge_lock_10bit_from_ms(lock_in);
            return GC_OK;
        }
        st->cycles = (int64_t)n;
        st->has_since = true;
        st->since = t;
    }
    uint64_t lock = lock_in;
    if (st->has_since) {
        uint64_t el = gc_f64_as_u64(fmax(ge_epoch_diff(t, st->since), 0.0) * 1e3);
        lock = lock_in < el ? lock_in : el;
    }
    double val = FINE(st->cycles);
#undef FINE
    if (fabs(val) < FINE_PHASE_LIMIT_MS) {
        *has_v = true;
        *v = val;
    }
    *lock10 = ge_lock_10bit_from_ms(lock);
    return GC_OK;
}

/* `rough_rate(s, glo_channel)`. */
static bool rough_rate(const ge_sat_obs *s, bool has_ch, int8_t ch, double *out)
{
    for (size_t i = 0; i < s->n_signals; i++) {
        const ge_obs_signal *x = &s->signals[i];
        double f;
        if (gc_frequency(s->sat.sys, x->sig.band, has_ch, ch, &f) != GC_OK) continue;
        if (!x->has_doppler) continue;
        double r = round(-x->doppler * GC_C / f);
        if (isfinite(r) && fabs(r) < 8191.0) {
            *out = r;
            return true;
        }
        return false;
    }
    return false;
}

/* Satellite et cellule d'un MSM7 à écrire (types Msm57Sat/Msm57GloSat et Msg10x7Sig). */
typedef struct {
    uint8_t id;
    uint8_t int_ms;
    double mod_ms;
    bool has_rate;
    int16_t rate;
    bool has_chan;
    int8_t chan;
} wsat_t;

typedef struct {
    uint8_t sat_id, sig_id;
    bool has_pr, has_ph, has_cnr, has_rate;
    double pr, ph, cnr, rate;
    uint16_t lock;
    uint8_t half;
} wcell_t;

/* Champ f64 facultatif (inv) : None → inv ; sinon valeur / résolution, arrondi, `as` saturant
 * vers l'entier signé de wbits bits, puis les len bits de poids faible. */
static void put_opt_s(gc_bitwriter *w, bool has, double x, double res, unsigned wbits, unsigned len, int64_t inv)
{
    if (!has) {
        gc_bw_u(w, (uint64_t)inv, len);
        return;
    }
    double v = x / res;
    v += v >= 0.0 ? 0.5 : -0.5;
    int64_t hi = (int64_t)(((uint64_t)1 << (wbits - 1)) - 1), lo = -hi - 1, iv = gc_f64_as_i64(v);
    gc_bw_u(w, (uint64_t)(iv < lo ? lo : iv > hi ? hi : iv), len);
}

static void put_u16_res(gc_bitwriter *w, double x, double res, unsigned len)
{
    double v = x / res;
    v += v >= 0.0 ? 0.5 : -0.5;
    gc_bw_u(w, gc_f64_as_u16(v), len);
}

/* Construit le message (rtcm-rs : encode du data segment et MessageBuilder) ; faux si rtcm-rs
 * rend une erreur (identifiant hors 1..64, doublon, signal sans numéro, satellite sans cellule,
 * canal GLONASS < −7) ou paniquerait (plus de 64 cellules). */
static bool write_msm7(gc_constellation sys, unsigned num, uint16_t station, uint32_t epoch_ms, bool glo,
                       uint8_t dow, uint8_t more, wsat_t *sats, size_t ns, wcell_t *cells, size_t nc,
                       ge_payload *out)
{
    uint64_t sat_mask = 0, sat_sig_mask = 0;
    uint32_t sig_mask = 0;
    for (size_t i = 0; i < ns; i++) {
        if (sats[i].id == 0 || sats[i].id > 64) return false;
        uint64_t b = (uint64_t)1 << (64 - sats[i].id);
        if (b & sat_mask) return false;
        sat_mask |= b;
    }
    if (nc > 64) return false;
    for (size_t i = 0; i < nc; i++) {
        if (cells[i].sat_id == 0 || cells[i].sat_id > 64) return false;
        if (cells[i].sig_id == 0) return false;
        sat_sig_mask |= (uint64_t)1 << (64 - cells[i].sat_id);
        sig_mask |= (uint32_t)1 << (32 - cells[i].sig_id);
    }
    if (sat_mask != sat_sig_mask) return false;
    size_t sat_indx[64] = {0}, sig_indx[32] = {0}, c = 0;
    for (unsigned i = 0; i < 64; i++)
        if ((sat_mask >> (63 - i)) & 1) sat_indx[i] = c++;
    c = 0;
    for (unsigned i = 0; i < 32; i++)
        if ((sig_mask >> (31 - i)) & 1) sig_indx[i] = c++;
    size_t sig_len = popcount64(sig_mask), cell_len = sig_len * ns;
    uint64_t cell_mask = 0;
    for (size_t i = 0; i < nc; i++) {
        size_t ci = sat_indx[cells[i].sat_id - 1] * sig_len + sig_indx[cells[i].sig_id - 1];
        uint64_t b = (uint64_t)1 << (cell_len - 1 - ci);
        if (b & cell_mask) return false;
        cell_mask |= b;
    }
    if (glo)
        for (size_t i = 0; i < ns; i++)
            if (sats[i].has_chan && sats[i].chan < -7) return false;
    /* Tri par identifiant (satellites), puis (satellite, signal) : clés distinctes. */
    for (size_t i = 1; i < ns; i++)
        for (size_t j = i; j > 0 && sats[j - 1].id > sats[j].id; j--) {
            wsat_t t = sats[j];
            sats[j] = sats[j - 1];
            sats[j - 1] = t;
        }
    for (size_t i = 1; i < nc; i++)
        for (size_t j = i; j > 0 &&
                           (cells[j - 1].sat_id > cells[j].sat_id ||
                            (cells[j - 1].sat_id == cells[j].sat_id && cells[j - 1].sig_id > cells[j].sig_id));
             j--) {
            wcell_t t = cells[j];
            cells[j] = cells[j - 1];
            cells[j - 1] = t;
        }
    memset(out->data, 0, sizeof out->data);
    gc_bitwriter w;
    gc_bw_init(&w, out->data, sizeof out->data);
    gc_bw_u(&w, num, 12);
    gc_bw_u(&w, station, 12);
    if (glo) {
        gc_bw_u(&w, dow, 3);
        gc_bw_u(&w, epoch_ms, 27);
    } else {
        gc_bw_u(&w, epoch_ms, 30);
    }
    gc_bw_u(&w, more, 1);
    gc_bw_u(&w, 0, 3 + 7 + 2 + 2 + 1 + 3);
    gc_bw_u(&w, sat_mask, 64);
    gc_bw_u(&w, sig_mask, 32);
    gc_bw_u(&w, cell_mask, cell_len);
    for (size_t i = 0; i < ns; i++) gc_bw_u(&w, sats[i].int_ms, 8);
    for (size_t i = 0; i < ns; i++)
        gc_bw_u(&w, glo ? (sats[i].has_chan ? (uint8_t)((uint8_t)sats[i].chan + 7u) : 15u) : 0u, 4);
    for (size_t i = 0; i < ns; i++) put_u16_res(&w, sats[i].mod_ms, 1.0 / 1024.0, 10);
    for (size_t i = 0; i < ns; i++) gc_bw_u(&w, sats[i].has_rate ? (uint64_t)(int64_t)sats[i].rate : (uint64_t)-0x2000, 14);
    for (size_t i = 0; i < nc; i++) put_opt_s(&w, cells[i].has_pr, cells[i].pr, 0x1p-29, 32, 20, -0x80000);
    for (size_t i = 0; i < nc; i++) put_opt_s(&w, cells[i].has_ph, cells[i].ph, 0x1p-31, 32, 24, -0x800000);
    for (size_t i = 0; i < nc; i++) gc_bw_u(&w, cells[i].lock, 10);
    for (size_t i = 0; i < nc; i++) gc_bw_u(&w, cells[i].half, 1);
    for (size_t i = 0; i < nc; i++) {
        if (cells[i].has_cnr)
            put_u16_res(&w, cells[i].cnr, 1.0 / 16.0, 10);
        else
            gc_bw_u(&w, 0, 10);
    }
    for (size_t i = 0; i < nc; i++) put_opt_s(&w, cells[i].has_rate, cells[i].rate, 0.0001, 16, 15, -0x4000);
    out->len = gc_bw_len_bytes(&w);
    (void)sys;
    return true;
}

static bool sig_in(const gc_signal *v, size_t n, gc_signal s)
{
    for (size_t i = 0; i < n; i++)
        if (gc_signal_eq(v[i], s)) return true;
    return false;
}

int ge_msm7_encode(ge_msm7_encoder *enc, const ge_epoch_obs *epoch, uint16_t station_id, ge_payloads *out)
{
    if (!enc || !epoch || !out || (!epoch->sats && epoch->n_sats)) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    size_t ns = epoch->n_sats;
    int rc = GC_ERR_NOMEM;
    /* Copie filtrée (signaux ayant un numéro MSM), groupes par constellation, découpage. */
    ge_sat_obs *sats = calloc(ns ? ns : 1, sizeof *sats);
    size_t *order = calloc(ns ? ns : 1, sizeof *order), *chunk_end = calloc(ns ? ns : 1, sizeof *chunk_end);
    wsat_t *ws = malloc(64 * sizeof *ws);
    wcell_t *wc = malloc(64 * sizeof *wc);
    if (!sats || !order || !chunk_end || !ws || !wc) goto fin;
    for (size_t i = 0; i < ns; i++) {
        const ge_sat_obs *s = &epoch->sats[i];
        sats[i] = *s;
        sats[i].signals = nullptr;
        sats[i].n_signals = sats[i].cap_signals = 0;
        for (size_t g = 0; g < s->n_signals; g++)
            if (ge_msm_signal_ok(s->sat.sys, s->signals[g].sig) && ge_sat_obs_push(&sats[i], &s->signals[g]))
                goto fin;
    }
    /* order : satellites regroupés par constellation (ordre de première apparition) ;
     * chunk_end[k] : fin (exclue, dans order) du k-ième message ; chunk_sys déduit. */
    size_t no = 0, nchunks = 0;
    {
        bool *done = calloc(ns ? ns : 1, sizeof *done);
        if (!done) goto fin;
        for (size_t i = 0; i < ns; i++) {
            if (done[i]) continue;
            gc_constellation sys = sats[i].sat.sys;
            size_t cur_start = no, cur_n = 0;
            gc_signal sigs[96], with[96];
            size_t nsig = 0;
            for (size_t j = i; j < ns; j++) {
                if (done[j] || sats[j].sat.sys != sys) continue;
                done[j] = true;
                size_t n = sats[j].n_signals;
                if (n == 0 || n > 32) continue;
                size_t nw = nsig;
                memcpy(with, sigs, nsig * sizeof *sigs);
                for (size_t g = 0; g < n && nw < 96; g++)
                    if (!sig_in(with, nw, sats[j].signals[g].sig)) with[nw++] = sats[j].signals[g].sig;
                if (cur_n > 0 && (cur_n + 1) * nw > 64) {
                    chunk_end[nchunks++] = no;
                    cur_start = no;
                    cur_n = 0;
                    nw = 0;
                    for (size_t g = 0; g < n; g++)
                        if (!sig_in(with, nw, sats[j].signals[g].sig)) with[nw++] = sats[j].signals[g].sig;
                }
                memcpy(sigs, with, nw * sizeof *with);
                nsig = nw;
                order[no++] = j;
                cur_n++;
            }
            if (cur_n > 0) chunk_end[nchunks++] = no;
            (void)cur_start;
        }
        free(done);
    }
    if (nchunks) {
        out->items = calloc(nchunks, sizeof *out->items);
        if (!out->items) goto fin;
    }
    int64_t week;
    double tow;
    ge_epoch_to_gps(epoch->t, &week, &tow);
    uint32_t gps_ms = gc_f64_as_u32(round(tow * 1e3));
    size_t start = 0;
    for (size_t k = 0; k < nchunks; start = chunk_end[k], k++) {
        uint8_t more = k + 1 < nchunks ? 1 : 0;
        gc_constellation sys = sats[order[start]].sat.sys;
        if (sys == GC_NAVIC) continue;
        bool glo = sys == GC_GLONASS;
        unsigned num;
        uint32_t ems = gps_ms;
        uint8_t dow = 0;
        switch (sys) {
        case GC_GPS: num = 1077; break;
        case GC_GALILEO: num = 1097; break;
        case GC_QZSS: num = 1117; break;
        case GC_SBAS: num = 1107; break;
        case GC_BEIDOU: {
            double r = fmod(tow - (double)GE_BDT_GPS_OFFSET_S, (double)GE_WEEK_S);
            if (r < 0.0) r += (double)GE_WEEK_S;
            ems = gc_f64_as_u32(round(r * 1e3));
            num = 1127;
            break;
        }
        default: {
            num = 1087;
            ems = gc_f64_as_u32(round(ge_epoch_to_glonass_tod(epoch->t, nullptr) * 1e3));
            int64_t d = gc_f64_as_i64(floor((ge_epoch_to_unix_utc(epoch->t, nullptr) + 3.0 * 3600.0) / 86400.0));
            dow = (uint8_t)gc_rem_euclid(gc_wrap_add(d, 4), 7);
            break;
        }
        }
        size_t nws = 0, nwc = 0;
        bool overflow = false;
        for (size_t q = start; q < chunk_end[k]; q++) {
            const ge_sat_obs *s = &sats[order[q]];
            const ge_obs_signal *first = nullptr;
            for (size_t g = 0; g < s->n_signals && !first; g++)
                if (s->signals[g].has_code) first = &s->signals[g];
            if (!first) continue;
            /* Distance grossière arrondie au plus près (rough_range_ms du Rust). */
            double pas = round(first->code / GC_C * 1e3 * 1024.0);
            double int_ms = floor(pas / 1024.0);
            double mod_ms = (pas - int_ms * 1024.0) / 1024.0;
            uint8_t id = s->sat.prn;
            if (sys == GC_SBAS) id = id > 19 ? (uint8_t)(id - 19) : 0;
            double rate0 = 0.0;
            bool has_rate0 = rough_rate(s, glo && s->has_glo_channel, s->glo_channel, &rate0);
            if (nws < 64) {
                wsat_t *w = &ws[nws++];
                w->id = id;
                w->int_ms = gc_f64_as_u8(int_ms);
                w->mod_ms = mod_ms;
                w->has_rate = has_rate0;
                w->rate = has_rate0 ? (int16_t)gc_f64_as_i64(rate0) : 0;
                w->has_chan = s->has_glo_channel;
                w->chan = s->glo_channel;
            } else {
                overflow = true;
            }
            for (size_t g = 0; g < s->n_signals; g++) {
                const ge_obs_signal *sig = &s->signals[g];
                double f;
                if (gc_frequency(sys, sig->sig.band, glo && s->has_glo_channel, s->glo_channel, &f) != GC_OK) continue;
                bool has_pr = false, has_ph;
                double pr = 0.0, ph;
                if (sig->has_code) {
                    pr = sig->code / GC_C * 1e3 - int_ms - mod_ms;
                    has_pr = fabs(pr) < 0x1p-10;
                }
                uint16_t lock;
                if ((rc = phase_field(enc, epoch->t, s->sat, sig, f, int_ms + mod_ms, &has_ph, &ph, &lock)))
                    goto fin;
                bool has_fr = false;
                double fr = 0.0;
                if (sig->has_doppler && has_rate0) {
                    fr = -sig->doppler * GC_C / f - rate0;
                    has_fr = fabs(fr) < 1.638;
                }
                if (nwc >= 64) {
                    overflow = true;
                    continue;
                }
                wcell_t *c = &wc[nwc++];
                c->sat_id = id;
                c->sig_id = to_id(sys, sig->sig);
                c->has_pr = has_pr;
                c->pr = pr;
                c->has_ph = has_ph;
                c->ph = ph;
                c->lock = lock;
                c->half = sig->half_cycle ? 1 : 0;
                c->has_cnr = sig->has_cnr;
                c->cnr = sig->cnr;
                c->has_rate = has_fr;
                c->rate = fr;
            }
        }
        if (!overflow &&
            write_msm7(sys, num, station_id, ems, glo, dow, more, ws, nws, wc, nwc, &out->items[out->n]))
            out->n++;
    }
    /* « D'autres messages suivent » d'après les messages réellement émis (octet 6, 0x02). */
    for (size_t k = 0; k < out->n; k++)
        if (out->items[k].len > 6) {
            if (k + 1 < out->n)
                out->items[k].data[6] |= 0x02;
            else
                out->items[k].data[6] &= (uint8_t)~0x02;
        }
    rc = GC_OK;
fin:
    if (sats)
        for (size_t i = 0; i < ns; i++) ge_sat_obs_free(&sats[i]);
    free(sats);
    free(order);
    free(chunk_end);
    free(ws);
    free(wc);
    if (rc) ge_payloads_free(out);
    return rc;
}

int ge_encode_msm7(const ge_epoch_obs *epoch, uint16_t station_id, ge_payloads *out)
{
    ge_msm7_encoder e;
    ge_msm7_encoder_init(&e);
    int rc = ge_msm7_encode(&e, epoch, station_id, out);
    ge_msm7_encoder_free(&e);
    return rc;
}
