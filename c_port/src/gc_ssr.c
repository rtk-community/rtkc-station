/* Port de `ssr.rs`. */
#include "gnss_codec/gc_ssr.h"

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_codec/gc_sat.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *gc_ssr_kind_name(gc_ssr_kind k)
{
    static const char *const names[] = {"orbit", "clock", "code_bias", "orbit_clock",
                                        "ura", "high_rate_clock", "phase_bias", "vtec"};
    return ((int)k >= 0 && k <= GC_SSR_VTEC) ? names[k] : nullptr;
}

/* ------------------------------------------------------------------------------------------ */
/* Classement. */

int gc_rtcm_ssr_kind(uint16_t t, gc_constellation *c, gc_ssr_kind *k)
{
    static const gc_ssr_kind KINDS[6] = {GC_SSR_ORBIT,      GC_SSR_CLOCK, GC_SSR_CODE_BIAS,
                                         GC_SSR_ORBIT_CLOCK, GC_SSR_URA,   GC_SSR_HIGH_RATE_CLOCK};
    gc_constellation cc;
    gc_ssr_kind kk;
    unsigned base;
    if (t >= 1057 && t <= 1062) cc = GC_GPS, base = 1057;
    else if (t >= 1063 && t <= 1068) cc = GC_GLONASS, base = 1063;
    else if (t >= 1240 && t <= 1245) cc = GC_GALILEO, base = 1240;
    else if (t >= 1246 && t <= 1251) cc = GC_QZSS, base = 1246;
    else if (t >= 1252 && t <= 1257) cc = GC_SBAS, base = 1252;
    else if (t >= 1258 && t <= 1263) cc = GC_BEIDOU, base = 1258;
    else {
        static const gc_constellation PB[6] = {GC_GPS, GC_GLONASS, GC_GALILEO,
                                               GC_QZSS, GC_SBAS, GC_BEIDOU};
        if (t == 1264) {
            cc = GC_CONST_NONE;
            kk = GC_SSR_VTEC;
        } else if (t >= 1265 && t <= 1270) {
            cc = PB[t - 1265];
            kk = GC_SSR_PHASE_BIAS;
        } else {
            return GC_NONE;
        }
        if (c) *c = cc;
        if (k) *k = kk;
        return GC_OK;
    }
    if (c) *c = cc;
    if (k) *k = KINDS[t - base];
    return GC_OK;
}

int gc_rtcm_ssr_msg(gc_constellation c, gc_ssr_kind k, uint16_t *out)
{
    if (!out) return GC_ERR_NULL;
    if (c == GC_CONST_NONE) {
        if (k == GC_SSR_VTEC) {
            *out = 1264;
            return GC_OK;
        }
        return GC_NONE;
    }
    if (!gc_constellation_valid((int)c)) return GC_ERR_ARG;
    if (k == GC_SSR_PHASE_BIAS) {
        switch (c) {
        case GC_GPS: *out = 1265; return GC_OK;
        case GC_GLONASS: *out = 1266; return GC_OK;
        case GC_GALILEO: *out = 1267; return GC_OK;
        case GC_QZSS: *out = 1268; return GC_OK;
        case GC_SBAS: *out = 1269; return GC_OK;
        case GC_BEIDOU: *out = 1270; return GC_OK;
        default: return GC_NONE;
        }
    }
    uint16_t base;
    switch (c) {
    case GC_GPS: base = 1057; break;
    case GC_GLONASS: base = 1063; break;
    case GC_GALILEO: base = 1240; break;
    case GC_QZSS: base = 1246; break;
    case GC_SBAS: base = 1252; break;
    case GC_BEIDOU: base = 1258; break;
    default: return GC_NONE;
    }
    uint16_t off;
    switch (k) {
    case GC_SSR_ORBIT: off = 0; break;
    case GC_SSR_CLOCK: off = 1; break;
    case GC_SSR_CODE_BIAS: off = 2; break;
    case GC_SSR_ORBIT_CLOCK: off = 3; break;
    case GC_SSR_URA: off = 4; break;
    case GC_SSR_HIGH_RATE_CLOCK: off = 5; break;
    default: return GC_NONE;
    }
    *out = (uint16_t)(base + off);
    return GC_OK;
}

int gc_igs_ssr_kind(uint8_t subtype, gc_constellation *c, gc_ssr_kind *k)
{
    if (subtype == 201) {
        if (c) *c = GC_CONST_NONE;
        if (k) *k = GC_SSR_VTEC;
        return GC_OK;
    }
    gc_constellation cc;
    switch (subtype / 20) {
    case 1: cc = GC_GPS; break;
    case 2: cc = GC_GLONASS; break;
    case 3: cc = GC_GALILEO; break;
    case 4: cc = GC_QZSS; break;
    case 5: cc = GC_BEIDOU; break;
    case 6: cc = GC_SBAS; break;
    default: return GC_NONE;
    }
    gc_ssr_kind kk;
    switch (subtype % 20) {
    case 1: kk = GC_SSR_ORBIT; break;
    case 2: kk = GC_SSR_CLOCK; break;
    case 3: kk = GC_SSR_ORBIT_CLOCK; break;
    case 4: kk = GC_SSR_HIGH_RATE_CLOCK; break;
    case 5: kk = GC_SSR_CODE_BIAS; break;
    case 6: kk = GC_SSR_PHASE_BIAS; break;
    case 7: kk = GC_SSR_URA; break;
    default: return GC_NONE;
    }
    if (c) *c = cc;
    if (k) *k = kk;
    return GC_OK;
}

int gc_igs_ssr_subtype(gc_constellation c, gc_ssr_kind k, uint8_t *out)
{
    if (!out) return GC_ERR_NULL;
    if (k == GC_SSR_VTEC) {
        *out = 201;
        return GC_OK;
    }
    if (c == GC_CONST_NONE) return GC_NONE;
    uint8_t base;
    switch (c) {
    case GC_GPS: base = 20; break;
    case GC_GLONASS: base = 40; break;
    case GC_GALILEO: base = 60; break;
    case GC_QZSS: base = 80; break;
    case GC_BEIDOU: base = 100; break;
    case GC_SBAS: base = 120; break;
    case GC_NAVIC: return GC_NONE;
    default: return GC_ERR_ARG;
    }
    uint8_t off;
    switch (k) {
    case GC_SSR_ORBIT: off = 1; break;
    case GC_SSR_CLOCK: off = 2; break;
    case GC_SSR_ORBIT_CLOCK: off = 3; break;
    case GC_SSR_HIGH_RATE_CLOCK: off = 4; break;
    case GC_SSR_CODE_BIAS: off = 5; break;
    case GC_SSR_PHASE_BIAS: off = 6; break;
    case GC_SSR_URA: off = 7; break;
    default: return GC_ERR_ARG;
    }
    *out = (uint8_t)(base + off);
    return GC_OK;
}

double gc_update_interval_s(uint8_t index)
{
    static const double T[16] = {1.0,   2.0,   5.0,   10.0,   15.0,   30.0,   60.0,   120.0,
                                 240.0, 300.0, 600.0, 900.0, 1800.0, 3600.0, 7200.0, 10800.0};
    return T[index & 15];
}

uint8_t gc_update_interval_index(double secs)
{
    /* `min_by(total_cmp)` : le premier minimum l'emporte. */
    uint8_t best = 0;
    double bd = fabs(gc_update_interval_s(0) - secs);
    for (uint8_t i = 1; i < 16; i++) {
        double d = fabs(gc_update_interval_s(i) - secs);
        if (gc_total_cmp(d, bd) < 0) {
            best = i;
            bd = d;
        }
    }
    return best;
}

double gc_ssr_reference_offset_s(uint8_t index)
{
    return (index & 15) ? gc_update_interval_s(index) / 2.0 : 0.0;
}

size_t gc_igs_iod(gc_constellation c, uint32_t issue, double toe_s, uint32_t out[3])
{
    out[0] = issue & 0xff;
    if (c != GC_BEIDOU) return 1;
    if (!(toe_s >= 0.0 && toe_s < 604800.0) || fmod(toe_s, 720.0) != 0.0) return 0;
    out[0] = (uint32_t)(toe_s / 720.0) % 240u;
    return 1;
}

double gc_ssr_ura_m(uint8_t raw)
{
    unsigned cls = (raw >> 3) & 7u, value = raw & 7u;
    if (cls == 7 && value == 7) return 10.0;
    double p = 1.0;
    for (unsigned k = 0; k < cls; k++) p *= 3.0;
    return (p * (1.0 + (double)value / 4.0) - 1.0) * 1e-3;
}

uint8_t gc_ssr_ura_index(double ura_m)
{
    for (uint8_t raw = 0; raw < 63; raw++)
        if (gc_ssr_ura_m(raw) >= ura_m) return raw;
    return 63;
}

/* ------------------------------------------------------------------------------------------ */
/* Signaux. */

static const char *const RTCM_GPS[] = {"1C", "1P", "1W", "1Y", "1M", "2C", "2D", "2S", "2L",
                                       "2X", "2P", "2W", "2Y", "2M", "5I", "5Q", "5X"};
static const char *const RTCM_GLO[] = {"1C", "1P", "2C", "2P", "4A", "4B",
                                       "6A", "6B", "3I", "3Q", "3X"};
static const char *const RTCM_GAL[] = {"1A", "1B", "1C", "1X", "1Z", "5I", "5Q",
                                       "5X", "7I", "7Q", "7X", "8I", "8Q", "8X",
                                       "6A", "6B", "6C", "6X", "6Z"};
static const char *const RTCM_QZS[] = {"1C", "1S", "1L", "2S", "2L", "2X", "5I",
                                       "5Q", "5X", "6S", "6L", "6X", "1X"};
static const char *const RTCM_SBS[] = {"1C", "5I", "5Q", "5X"};
static const char *const RTCM_BDS[] = {"2I", "2Q", "2X", "6I", "6Q", "6X", "7I", "7Q", "7X"};

/* IGS SSR v1.00, IDF024. « "" » : indice réservé par la norme, jamais lu ni écrit comme un signal. */
static const char *const IGS_GPS[] = {"1C", "1P", "1W", "1S", "1L", "2C", "2D", "2S", "2L",
                                      "",   "2P", "2W", "",   "",   "5I", "5Q"};
static const char *const IGS_GLO[] = {"1C", "1P", "2C", "2P", "4A", "4B", "6A", "6B", "3I", "3Q"};
static const char *const IGS_GAL[] = {"1A", "1B", "1C", "",   "",   "5I", "5Q", "",   "7I",
                                      "7Q", "",   "",   "",   "",   "6A", "6B", "6C"};
static const char *const IGS_QZS[] = {"1C", "1S", "1L", "2S", "2L", "",   "5I", "5Q", "",
                                      "6S", "6L", "",   "",   "",   "",   "",   "",   "6E"};
static const char *const IGS_SBS[] = {"1C", "5I", "5Q"};
static const char *const IGS_BDS[] = {"2I", "2Q", "",   "6I", "6Q", "",   "7I", "7Q", "",  "1D",
                                      "1P", "",   "5D", "5P", "",   "1A", "",   "",   "6A"};

#define TAB(a) a, sizeof(a) / sizeof(a[0])

static int lookup(const char *const *t, size_t n, uint8_t i, gc_signal *out)
{
    if (i >= n) return GC_NONE;
    gc_signal s;
    if (gc_signal_parse(t[i], strlen(t[i]), &s) != GC_OK) return GC_NONE;
    if (out) *out = s;
    return GC_OK;
}

int gc_rtcm_signal(gc_constellation c, uint8_t i, gc_signal *out)
{
    switch (c) {
    case GC_GPS: return lookup(TAB(RTCM_GPS), i, out);
    case GC_GLONASS: return lookup(TAB(RTCM_GLO), i, out);
    case GC_GALILEO: return lookup(TAB(RTCM_GAL), i, out);
    case GC_QZSS: return lookup(TAB(RTCM_QZS), i, out);
    case GC_SBAS: return lookup(TAB(RTCM_SBS), i, out);
    case GC_BEIDOU: return lookup(TAB(RTCM_BDS), i, out);
    case GC_NAVIC: return GC_NONE;
    default: return GC_ERR_ARG;
    }
}

int gc_igs_signal(gc_constellation c, uint8_t i, gc_signal *out)
{
    switch (c) {
    case GC_GPS: return lookup(TAB(IGS_GPS), i, out);
    case GC_GLONASS: return lookup(TAB(IGS_GLO), i, out);
    case GC_GALILEO: return lookup(TAB(IGS_GAL), i, out);
    case GC_QZSS: return lookup(TAB(IGS_QZS), i, out);
    case GC_SBAS: return lookup(TAB(IGS_SBS), i, out);
    case GC_BEIDOU: return lookup(TAB(IGS_BDS), i, out);
    case GC_NAVIC: return GC_NONE;
    default: return GC_ERR_ARG;
    }
}

int gc_rtcm_signal_indicator(gc_constellation c, gc_signal sig, uint8_t *out)
{
    if (!gc_constellation_valid((int)c)) return GC_ERR_ARG;
    for (uint8_t i = 0; i < 32; i++) {
        gc_signal s;
        if (gc_rtcm_signal(c, i, &s) == GC_OK && gc_signal_eq(s, sig)) {
            if (out) *out = i;
            return GC_OK;
        }
    }
    return GC_NONE;
}

int gc_igs_signal_indicator(gc_constellation c, gc_signal sig, uint8_t *out)
{
    if (!gc_constellation_valid((int)c)) return GC_ERR_ARG;
    for (uint8_t i = 0; i < 32; i++) {
        gc_signal s;
        if (gc_igs_signal(c, i, &s) == GC_OK && gc_signal_eq(s, sig)) {
            if (out) *out = i;
            return GC_OK;
        }
    }
    return GC_NONE;
}

double gc_ssr_header_update_interval_s(const gc_ssr_header *h)
{
    return h ? gc_update_interval_s(h->update_interval) : 0.0;
}

/* ------------------------------------------------------------------------------------------ */
/* Corps : accès, sélection, libération. */

gc_ssr_kind gc_ssr_body_kind(const gc_ssr_body *b) { return b ? b->kind : GC_SSR_VTEC; }

size_t gc_ssr_body_n_satellites(const gc_ssr_body *b)
{
    return (!b || b->kind == GC_SSR_VTEC) ? 0 : b->n;
}

int gc_ssr_body_prn_at(const gc_ssr_body *b, size_t i, uint8_t *out)
{
    if (!b || !out) return GC_ERR_NULL;
    if (b->kind == GC_SSR_VTEC || i >= b->n) return GC_NONE;
    switch (b->kind) {
    case GC_SSR_ORBIT: *out = b->v.orbit[i].prn; break;
    case GC_SSR_CLOCK: *out = b->v.clock[i].prn; break;
    case GC_SSR_ORBIT_CLOCK: *out = b->v.orbit_clock[i].orbit.prn; break;
    case GC_SSR_CODE_BIAS: *out = b->v.code_bias[i].prn; break;
    case GC_SSR_PHASE_BIAS: *out = b->v.phase_bias[i].prn; break;
    case GC_SSR_URA: *out = b->v.ura[i].prn; break;
    case GC_SSR_HIGH_RATE_CLOCK: *out = b->v.high_rate_clock[i].prn; break;
    default: return GC_ERR_ARG;
    }
    return GC_OK;
}

static void vtec_free(gc_vtec *v)
{
    for (size_t l = 0; l < v->n_layers; l++) {
        gc_vtec_layer *L = &v->layers[l];
        for (size_t k = 0; k < L->n_cos; k++) free(L->cos[k].v);
        for (size_t k = 0; k < L->n_sin; k++) free(L->sin[k].v);
        free(L->cos);
        free(L->sin);
    }
    free(v->layers);
    memset(v, 0, sizeof *v);
}

void gc_ssr_body_free(gc_ssr_body *b)
{
    if (!b) return;
    if (b->kind == GC_SSR_CODE_BIAS && b->v.code_bias)
        for (size_t i = 0; i < b->n; i++) free(b->v.code_bias[i].biases);
    if (b->kind == GC_SSR_PHASE_BIAS && b->v.phase_bias)
        for (size_t i = 0; i < b->n; i++) free(b->v.phase_bias[i].biases);
    switch (b->kind) {
    case GC_SSR_ORBIT: free(b->v.orbit); break;
    case GC_SSR_CLOCK: free(b->v.clock); break;
    case GC_SSR_ORBIT_CLOCK: free(b->v.orbit_clock); break;
    case GC_SSR_CODE_BIAS: free(b->v.code_bias); break;
    case GC_SSR_PHASE_BIAS: free(b->v.phase_bias); break;
    case GC_SSR_URA: free(b->v.ura); break;
    case GC_SSR_HIGH_RATE_CLOCK: free(b->v.high_rate_clock); break;
    default: break;
    }
    vtec_free(&b->vtec);
    gc_ssr_kind k = b->kind;
    memset(b, 0, sizeof *b);
    b->kind = k;
}

void gc_ssr_message_free(gc_ssr_message *m)
{
    if (m) gc_ssr_body_free(&m->body);
}

static size_t elem_size(gc_ssr_kind k)
{
    switch (k) {
    case GC_SSR_ORBIT: return sizeof(gc_orbit_corr);
    case GC_SSR_CLOCK: return sizeof(gc_clock_corr);
    case GC_SSR_ORBIT_CLOCK: return sizeof(gc_orbit_clock);
    case GC_SSR_CODE_BIAS: return sizeof(gc_code_bias_entry);
    case GC_SSR_PHASE_BIAS: return sizeof(gc_phase_bias_entry);
    case GC_SSR_URA: return sizeof(gc_ura_entry);
    case GC_SSR_HIGH_RATE_CLOCK: return sizeof(gc_high_rate_clock);
    default: return 0;
    }
}

static void *elem_ptr(const gc_ssr_body *b, size_t i)
{
    switch (b->kind) {
    case GC_SSR_ORBIT: return &b->v.orbit[i];
    case GC_SSR_CLOCK: return &b->v.clock[i];
    case GC_SSR_ORBIT_CLOCK: return &b->v.orbit_clock[i];
    case GC_SSR_CODE_BIAS: return &b->v.code_bias[i];
    case GC_SSR_PHASE_BIAS: return &b->v.phase_bias[i];
    case GC_SSR_URA: return &b->v.ura[i];
    case GC_SSR_HIGH_RATE_CLOCK: return &b->v.high_rate_clock[i];
    default: return nullptr;
    }
}

static void *dup_mem(const void *p, size_t n)
{
    if (!n) return nullptr;
    void *q = malloc(n);
    if (q) memcpy(q, p, n);
    return q;
}

static int vtec_clone(const gc_vtec *src, gc_vtec *dst)
{
    memset(dst, 0, sizeof *dst);
    dst->quality_tecu = src->quality_tecu;
    if (!src->n_layers) return GC_OK;
    dst->layers = calloc(src->n_layers, sizeof *dst->layers);
    if (!dst->layers) return GC_ERR_NOMEM;
    dst->n_layers = src->n_layers;
    for (size_t l = 0; l < src->n_layers; l++) {
        const gc_vtec_layer *S = &src->layers[l];
        gc_vtec_layer *D = &dst->layers[l];
        D->height_km = S->height_km;
        D->degree = S->degree;
        D->order = S->order;
        if (S->n_cos) {
            D->cos = calloc(S->n_cos, sizeof *D->cos);
            if (!D->cos) return GC_ERR_NOMEM;
            D->n_cos = S->n_cos;
            for (size_t k = 0; k < S->n_cos; k++) {
                D->cos[k].n = S->cos[k].n;
                D->cos[k].v = dup_mem(S->cos[k].v, S->cos[k].n * sizeof(double));
                if (S->cos[k].n && !D->cos[k].v) return GC_ERR_NOMEM;
            }
        }
        if (S->n_sin) {
            D->sin = calloc(S->n_sin, sizeof *D->sin);
            if (!D->sin) return GC_ERR_NOMEM;
            D->n_sin = S->n_sin;
            for (size_t k = 0; k < S->n_sin; k++) {
                D->sin[k].n = S->sin[k].n;
                D->sin[k].v = dup_mem(S->sin[k].v, S->sin[k].n * sizeof(double));
                if (S->sin[k].n && !D->sin[k].v) return GC_ERR_NOMEM;
            }
        }
    }
    return GC_OK;
}

int gc_ssr_body_select(const gc_ssr_body *b, const size_t *idx, size_t n_idx, gc_ssr_body *out)
{
    if (!b || !out || (!idx && n_idx)) return GC_ERR_NULL;
    gc_ssr_body r;
    memset(&r, 0, sizeof r);
    r.kind = b->kind;
    if (b->kind == GC_SSR_VTEC) {
        int rc = vtec_clone(&b->vtec, &r.vtec);
        if (rc != GC_OK) {
            gc_ssr_body_free(&r);
            return rc;
        }
        *out = r;
        return GC_OK;
    }
    size_t es = elem_size(b->kind);
    if (!es) return GC_ERR_ARG;
    void *arr = n_idx ? calloc(n_idx, es) : nullptr;
    if (n_idx && !arr) return GC_ERR_NOMEM;
    r.v.orbit = arr; /* membre quelconque de l'union : même pointeur */
    switch (b->kind) {
    case GC_SSR_CLOCK: r.v.clock = arr; break;
    case GC_SSR_ORBIT_CLOCK: r.v.orbit_clock = arr; break;
    case GC_SSR_CODE_BIAS: r.v.code_bias = arr; break;
    case GC_SSR_PHASE_BIAS: r.v.phase_bias = arr; break;
    case GC_SSR_URA: r.v.ura = arr; break;
    case GC_SSR_HIGH_RATE_CLOCK: r.v.high_rate_clock = arr; break;
    default: break;
    }
    for (size_t j = 0; j < n_idx; j++) {
        if (idx[j] >= b->n) continue; /* `v.get(i)` : indice absent ignoré */
        size_t k = r.n++;
        memcpy((char *)arr + k * es, elem_ptr(b, idx[j]), es);
        if (b->kind == GC_SSR_CODE_BIAS) {
            gc_code_bias_entry *e = &r.v.code_bias[k];
            const gc_code_bias *src = e->biases;
            e->biases = dup_mem(src, e->n_biases * sizeof *src);
            if (e->n_biases && !e->biases) {
                e->n_biases = 0;
                gc_ssr_body_free(&r);
                return GC_ERR_NOMEM;
            }
        } else if (b->kind == GC_SSR_PHASE_BIAS) {
            gc_phase_bias_entry *e = &r.v.phase_bias[k];
            const gc_phase_bias *src = e->biases;
            e->biases = dup_mem(src, e->n_biases * sizeof *src);
            if (e->n_biases && !e->biases) {
                e->n_biases = 0;
                gc_ssr_body_free(&r);
                return GC_ERR_NOMEM;
            }
        }
    }
    *out = r;
    return GC_OK;
}

/* ------------------------------------------------------------------------------------------ */
/* Largeurs des identifiants. */

static size_t rtcm_nsat_bits(gc_constellation c) { return c == GC_QZSS ? 4 : 6; }

static void rtcm_sat_widths(gc_constellation c, size_t *id, size_t *iod, size_t *extra)
{
    switch (c) {
    case GC_GLONASS: *id = 5, *iod = 8, *extra = 0; break;
    case GC_GALILEO: *id = 6, *iod = 10, *extra = 0; break;
    case GC_QZSS: *id = 4, *iod = 8, *extra = 0; break;
    case GC_SBAS: *id = 6, *iod = 9, *extra = 24; break;
    case GC_BEIDOU: *id = 6, *iod = 10, *extra = 24; break;
    default: *id = 6, *iod = 8, *extra = 0; break; /* GPS, NavIC */
    }
}

static uint8_t prn_from_id(bool igs, gc_constellation c, uint32_t id)
{
    if (c == GC_SBAS) return (uint8_t)(id + (igs ? 19u : 20u));
    return (uint8_t)id;
}

static uint32_t id_from_prn(bool igs, gc_constellation c, uint8_t prn)
{
    if (c == GC_SBAS) {
        unsigned off = igs ? 19u : 20u;
        return prn > off ? prn - off : 0;
    }
    return prn;
}

static int sig_lookup(bool igs, gc_constellation c, uint8_t i, gc_signal *s)
{
    return igs ? gc_igs_signal(c, i, s) : gc_rtcm_signal(c, i, s);
}

/* ------------------------------------------------------------------------------------------ */
/* Décodage. */

#define RU(n, dst)                                                                             \
    do {                                                                                       \
        uint64_t v_;                                                                           \
        if (!gc_br_u(r, (n), &v_)) return GC_NONE;                                             \
        (dst) = v_;                                                                            \
    } while (0)
#define RI(n, dst)                                                                             \
    do {                                                                                       \
        int64_t v_;                                                                            \
        if (!gc_br_i(r, (n), &v_)) return GC_NONE;                                             \
        (dst) = v_;                                                                            \
    } while (0)

static int read_orbit_fields(gc_bitreader *r, gc_orbit_corr *o)
{
    int64_t v;
    RI(22, v);
    o->radial = (double)v * 1e-4;
    RI(20, v);
    o->along = (double)v * 4e-4;
    RI(20, v);
    o->cross = (double)v * 4e-4;
    RI(21, v);
    o->dot_radial = (double)v * 1e-6;
    RI(19, v);
    o->dot_along = (double)v * 4e-6;
    RI(19, v);
    o->dot_cross = (double)v * 4e-6;
    return GC_OK;
}

static int read_clock_fields(gc_bitreader *r, gc_clock_corr *c)
{
    int64_t v;
    RI(22, v);
    c->c0 = (double)v * 1e-4;
    RI(21, v);
    c->c1 = (double)v * 1e-6;
    RI(27, v);
    c->c2 = (double)v * 2e-8;
    return GC_OK;
}

static int read_code_biases(gc_bitreader *r, bool igs, gc_constellation c,
                            gc_code_bias_entry *e)
{
    uint64_t n;
    RU(5, n);
    e->biases = n ? calloc((size_t)n, sizeof *e->biases) : nullptr;
    if (n && !e->biases) return GC_ERR_NOMEM;
    for (uint64_t k = 0; k < n; k++) {
        gc_code_bias *b = &e->biases[k];
        uint64_t ind;
        int64_t v;
        RU(5, ind);
        RI(14, v);
        b->indicator = (uint8_t)ind;
        b->has_signal = sig_lookup(igs, c, b->indicator, &b->signal) == GC_OK;
        b->bias = (double)v * 0.01;
        e->n_biases = (size_t)k + 1;
    }
    return GC_OK;
}

static int read_phase_biases(gc_bitreader *r, bool igs, gc_constellation c,
                             gc_phase_bias_entry *e)
{
    uint64_t n, yaw;
    int64_t rate;
    RU(5, n);
    RU(9, yaw);
    RI(8, rate);
    e->yaw_deg = (double)yaw / 256.0 * 180.0;
    e->yaw_rate_deg_s = (double)rate / 8192.0 * 180.0;
    e->biases = n ? calloc((size_t)n, sizeof *e->biases) : nullptr;
    if (n && !e->biases) return GC_ERR_NOMEM;
    for (uint64_t k = 0; k < n; k++) {
        gc_phase_bias *b = &e->biases[k];
        uint64_t ind, wl, disc;
        int64_t v;
        RU(5, ind);
        if (!gc_br_bool(r, &b->integer_indicator)) return GC_NONE;
        RU(2, wl);
        RU(4, disc);
        RI(20, v);
        b->indicator = (uint8_t)ind;
        b->has_signal = sig_lookup(igs, c, b->indicator, &b->signal) == GC_OK;
        b->wl_integer_indicator = (uint8_t)wl;
        b->discontinuity_counter = (uint8_t)disc;
        b->bias = (double)v * 1e-4;
        e->n_biases = (size_t)k + 1;
    }
    return GC_OK;
}

static int alloc_rows(gc_f64_row **rows, size_t nrows, size_t ncols)
{
    *rows = calloc(nrows, sizeof **rows);
    if (!*rows) return GC_ERR_NOMEM;
    for (size_t k = 0; k < nrows; k++) {
        (*rows)[k].v = calloc(ncols, sizeof(double));
        if (!(*rows)[k].v) return GC_ERR_NOMEM;
        (*rows)[k].n = ncols;
    }
    return GC_OK;
}

static int read_vtec(gc_bitreader *r, gc_vtec *out)
{
    uint64_t q, nl;
    RU(9, q);
    out->quality_tecu = (double)q * 0.05;
    RU(2, nl);
    size_t n_layers = (size_t)nl + 1;
    out->layers = calloc(n_layers, sizeof *out->layers);
    if (!out->layers) return GC_ERR_NOMEM;
    for (size_t l = 0; l < n_layers; l++) {
        gc_vtec_layer *L = &out->layers[l];
        uint64_t h, deg, ord;
        RU(8, h);
        RU(4, deg);
        RU(4, ord);
        L->height_km = (double)h * 10.0;
        L->degree = (uint8_t)(deg + 1);
        L->order = (uint8_t)(ord + 1);
        size_t n = L->degree, m = L->order;
        /* Les rangées sont comptées dès leur allocation pour être libérées en cas d'échec. */
        out->n_layers = l + 1;
        int rc = alloc_rows(&L->cos, n + 1, m + 1);
        if (L->cos) L->n_cos = n + 1;
        if (rc != GC_OK) return rc;
        rc = alloc_rows(&L->sin, n + 1, m + 1);
        if (L->sin) L->n_sin = n + 1;
        if (rc != GC_OK) return rc;
        int64_t v;
        for (size_t ni = 0; ni <= n; ni++)
            for (size_t mi = 0; mi <= (ni < m ? ni : m); mi++) {
                RI(16, v);
                L->cos[ni].v[mi] = (double)v * 0.005;
            }
        for (size_t ni = 1; ni <= n; ni++)
            for (size_t mi = 1; mi <= (ni < m ? ni : m); mi++) {
                RI(16, v);
                L->sin[ni].v[mi] = (double)v * 0.005;
            }
    }
    return GC_OK;
}

static int read_body(gc_bitreader *r, gc_ssr_body *b, size_t n_sat, size_t id_bits,
                     size_t iod_bits, size_t extra_bits, bool igs, gc_constellation c)
{
    size_t es = elem_size(b->kind);
    void *arr = n_sat ? calloc(n_sat, es) : nullptr;
    if (n_sat && !arr) return GC_ERR_NOMEM;
    switch (b->kind) {
    case GC_SSR_ORBIT: b->v.orbit = arr; break;
    case GC_SSR_CLOCK: b->v.clock = arr; break;
    case GC_SSR_ORBIT_CLOCK: b->v.orbit_clock = arr; break;
    case GC_SSR_CODE_BIAS: b->v.code_bias = arr; break;
    case GC_SSR_PHASE_BIAS: b->v.phase_bias = arr; break;
    case GC_SSR_URA: b->v.ura = arr; break;
    case GC_SSR_HIGH_RATE_CLOCK: b->v.high_rate_clock = arr; break;
    default: free(arr); return GC_ERR_ARG;
    }
    for (size_t s = 0; s < n_sat; s++) {
        uint64_t id;
        RU(id_bits, id);
        uint8_t prn = prn_from_id(igs, c, (uint32_t)id);
        /* L'élément est compté avant d'être rempli : un échec laisse un corps libérable. */
        b->n = s + 1;
        int rc = GC_OK;
        switch (b->kind) {
        case GC_SSR_ORBIT:
        case GC_SSR_ORBIT_CLOCK: {
            gc_orbit_corr *o =
                b->kind == GC_SSR_ORBIT ? &b->v.orbit[s] : &b->v.orbit_clock[s].orbit;
            uint64_t iod, ex;
            RU(iod_bits, iod);
            o->prn = prn;
            o->iod = (uint32_t)iod;
            if (extra_bits > 0) {
                RU(extra_bits, ex);
                o->has_iod_extra = true;
                o->iod_extra = (uint32_t)ex;
            }
            rc = read_orbit_fields(r, o);
            if (rc == GC_OK && b->kind == GC_SSR_ORBIT_CLOCK) {
                b->v.orbit_clock[s].clock.prn = prn;
                rc = read_clock_fields(r, &b->v.orbit_clock[s].clock);
            }
            break;
        }
        case GC_SSR_CLOCK:
            b->v.clock[s].prn = prn;
            rc = read_clock_fields(r, &b->v.clock[s]);
            break;
        case GC_SSR_CODE_BIAS:
            b->v.code_bias[s].prn = prn;
            rc = read_code_biases(r, igs, c, &b->v.code_bias[s]);
            break;
        case GC_SSR_PHASE_BIAS:
            b->v.phase_bias[s].prn = prn;
            rc = read_phase_biases(r, igs, c, &b->v.phase_bias[s]);
            break;
        case GC_SSR_URA: {
            uint64_t u;
            RU(6, u);
            b->v.ura[s].prn = prn;
            b->v.ura[s].ura_raw = (uint8_t)u;
            b->v.ura[s].ura_m = gc_ssr_ura_m((uint8_t)u);
            break;
        }
        case GC_SSR_HIGH_RATE_CLOCK: {
            int64_t v;
            RI(22, v);
            b->v.high_rate_clock[s].prn = prn;
            b->v.high_rate_clock[s].dclk = (double)v * 1e-4;
            break;
        }
        default: rc = GC_ERR_ARG; break;
        }
        if (rc != GC_OK) return rc;
    }
    return GC_OK;
}

/* En-tête commun après le numéro (RTCM) ou le sous-type (IGS). */
/* Fin de l'en-tête. L'indicateur de repère régional des orbites est avant l'IOD SSR en RTCM (1057…), après
 * l'identifiant de solution en IGS SSR (v1.00, tableaux 8 et 12). */
static int read_header_tail(gc_bitreader *r, gc_ssr_header *h, size_t epoch_bits)
{
    uint64_t v;
    RU(epoch_bits, v);
    h->epoch_s = (uint32_t)v;
    RU(4, v);
    h->update_interval = (uint8_t)v;
    if (!gc_br_bool(r, &h->multiple_message)) return GC_NONE;
    h->has_regional_crs = h->kind == GC_SSR_ORBIT || h->kind == GC_SSR_ORBIT_CLOCK;
    if (h->has_regional_crs && !h->format.igs && !gc_br_bool(r, &h->regional_crs)) return GC_NONE;
    RU(4, v);
    h->iod_ssr = (uint8_t)v;
    RU(16, v);
    h->provider_id = (uint16_t)v;
    RU(4, v);
    h->solution_id = (uint8_t)v;
    if (h->has_regional_crs && h->format.igs && !gc_br_bool(r, &h->regional_crs)) return GC_NONE;
    if (h->kind == GC_SSR_PHASE_BIAS) {
        if (!gc_br_bool(r, &h->dispersive_bias_consistency)) return GC_NONE;
        if (!gc_br_bool(r, &h->mw_consistency)) return GC_NONE;
        h->has_dispersive_bias_consistency = true;
        h->has_mw_consistency = true;
    }
    return GC_OK;
}

static int decode_inner(gc_bitreader *r, gc_ssr_message *m)
{
    uint64_t t;
    RU(12, t);
    gc_ssr_header *h = &m->header;
    bool igs = (uint16_t)t == GC_IGS_SSR_MSG;
    if (igs) {
        uint64_t version, subtype;
        RU(3, version);
        RU(8, subtype);
        if (version == GC_IGS_SSR_VERSION_EXTENSION ||
            gc_igs_ssr_kind((uint8_t)subtype, &h->constellation, &h->kind) != GC_OK)
            return GC_NONE;
        h->format.igs = true;
        h->format.version = (uint8_t)version;
        h->epoch_is_tod = false;
        int rc = read_header_tail(r, h, 20);
        if (rc != GC_OK) return rc;
        if (h->epoch_s > GC_IGS_SSR_MAX_EPOCH_S) return GC_NONE;
    } else {
        if (gc_rtcm_ssr_kind((uint16_t)t, &h->constellation, &h->kind) != GC_OK) return GC_NONE;
        h->epoch_is_tod = h->constellation == GC_GLONASS;
        int rc = read_header_tail(r, h, h->epoch_is_tod ? 17 : 20);
        if (rc != GC_OK) return rc;
    }
    m->body.kind = h->kind;
    if (h->kind == GC_SSR_VTEC) return read_vtec(r, &m->body.vtec);
    gc_constellation c = h->constellation;
    if (c == GC_CONST_NONE) return GC_NONE;
    uint64_t n_sat;
    if (igs) {
        RU(6, n_sat);
        return read_body(r, &m->body, (size_t)n_sat, 6, 8, 0, true, c);
    }
    RU(rtcm_nsat_bits(c), n_sat);
    size_t id_bits, iod_bits, extra;
    rtcm_sat_widths(c, &id_bits, &iod_bits, &extra);
    return read_body(r, &m->body, (size_t)n_sat, id_bits, iod_bits, extra, false, c);
}

int gc_decode_ssr(const uint8_t *payload, size_t len, gc_ssr_message *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    gc_ssr_message m;
    memset(&m, 0, sizeof m);
    m.header.constellation = GC_CONST_NONE;
    int rc = decode_inner(&r, &m);
    if (rc != GC_OK) {
        gc_ssr_message_free(&m);
        return rc;
    }
    *out = m;
    return GC_OK;
}

#undef RU
#undef RI

/* ------------------------------------------------------------------------------------------ */
/* Encodage. */

int gc_ssr_encode_error_satellite(const gc_ssr_encode_error *e, uint8_t *out)
{
    if (!e || !out) return GC_ERR_NULL;
    if (e->kind == GC_SSR_ENC_OUT_OF_RANGE || e->kind == GC_SSR_ENC_TOO_LONG) {
        *out = e->prn;
        return GC_OK;
    }
    return GC_NONE;
}

size_t gc_ssr_encode_error_format(const gc_ssr_encode_error *e, char *out, size_t cap)
{
    char v[400];
    int n;
    if (!e) return 0;
    switch (e->kind) {
    case GC_SSR_ENC_UNSUPPORTED: n = snprintf(out, cap, "type SSR non encodable dans ce format"); break;
    case GC_SSR_ENC_HEADER:
        gc_fmt_display(v, sizeof v, e->value);
        n = snprintf(out, cap, "champ « %s » hors plage : %s", e->field, v);
        break;
    case GC_SSR_ENC_OUT_OF_RANGE:
        gc_fmt_display(v, sizeof v, e->value);
        n = snprintf(out, cap, "satellite %u : champ « %s » hors plage : %s", (unsigned)e->prn,
                     e->field, v);
        break;
    case GC_SSR_ENC_TOO_MANY_SATS:
        n = snprintf(out, cap, "%llu satellites pour un compteur de %llu au plus",
                     (unsigned long long)e->n, (unsigned long long)e->max);
        break;
    case GC_SSR_ENC_TOO_LONG:
        n = snprintf(out, cap, "satellite %u : message de %llu octets, trop long pour une trame",
                     (unsigned)e->prn, (unsigned long long)e->len);
        break;
    default: n = snprintf(out, cap, "erreur inconnue"); break;
    }
    return n < 0 ? 0 : (size_t)n;
}

/* Vue d'un message à encoder : corps éventuellement restreint à des indices, indicateur
 * « d'autres messages suivent » éventuellement remplacé (équivalent de `part(idx, more)`). */
typedef struct {
    const gc_ssr_message *m;
    const size_t *idx; /* NULL : tous les satellites */
    size_t n_idx;
    int more; /* -1 : indicateur d'origine */
} view_t;

typedef struct {
    gc_bitwriter w;
    gc_ssr_encode_error err;
    bool igs;
    gc_constellation c;
    size_t id_bits, iod_bits, iod_extra_bits;
} enc_t;

static int fail_hdr(enc_t *e, const char *field, double value)
{
    memset(&e->err, 0, sizeof e->err);
    e->err.kind = GC_SSR_ENC_HEADER;
    e->err.field = field;
    e->err.value = value;
    return GC_ERR_DOMAIN;
}

static int fail_sat(enc_t *e, uint8_t prn, const char *field, double value)
{
    memset(&e->err, 0, sizeof e->err);
    e->err.kind = GC_SSR_ENC_OUT_OF_RANGE;
    e->err.prn = prn;
    e->err.field = field;
    e->err.value = value;
    return GC_ERR_DOMAIN;
}

static bool fits(uint64_t v, size_t n) { return !(n < 64 && (v >> n) != 0); }

static int put_scaled(enc_t *e, double x, double lsb, size_t n, uint8_t prn, const char *field)
{
    double q = round(x / lsb);
    double lim = (double)((INT64_C(1) << (n - 1)) - 1);
    if (!isfinite(q) || fabs(q) > lim) return fail_sat(e, prn, field, x);
    gc_bw_i(&e->w, gc_f64_as_i64(q), n);
    return GC_OK;
}

#define TRY(x)                                                                                 \
    do {                                                                                       \
        int rc_ = (x);                                                                         \
        if (rc_ != GC_OK) return rc_;                                                          \
    } while (0)

static int write_orbit_fields(enc_t *e, const gc_orbit_corr *o)
{
    TRY(put_scaled(e, o->radial, 1e-4, 22, o->prn, "radial"));
    TRY(put_scaled(e, o->along, 4e-4, 20, o->prn, "tangentiel"));
    TRY(put_scaled(e, o->cross, 4e-4, 20, o->prn, "normal"));
    TRY(put_scaled(e, o->dot_radial, 1e-6, 21, o->prn, "vitesse radiale"));
    TRY(put_scaled(e, o->dot_along, 4e-6, 19, o->prn, "vitesse tangentielle"));
    return put_scaled(e, o->dot_cross, 4e-6, 19, o->prn, "vitesse normale");
}

static int write_clock_fields(enc_t *e, const gc_clock_corr *c)
{
    TRY(put_scaled(e, c->c0, 1e-4, 22, c->prn, "horloge C0"));
    TRY(put_scaled(e, c->c1, 1e-6, 21, c->prn, "horloge C1"));
    return put_scaled(e, c->c2, 2e-8, 27, c->prn, "horloge C2");
}

static double coef(const gc_f64_row *t, size_t nrows, size_t ni, size_t mi)
{
    if (!t || ni >= nrows || mi >= t[ni].n || !t[ni].v) return 0.0;
    return t[ni].v[mi];
}

static int put_vtec_coef(enc_t *e, double c)
{
    double q = round(c / 0.005);
    if (!isfinite(q) || fabs(q) > 32767.0) return fail_hdr(e, "coefficient VTEC", c);
    gc_bw_i(&e->w, gc_f64_as_i64(q), 16);
    return GC_OK;
}

static int write_vtec(enc_t *e, const gc_vtec *v)
{
    gc_bw_u(&e->w, gc_f64_as_u64(gc_clamp(round(v->quality_tecu / 0.05), 0.0, 511.0)), 9);
    if (v->n_layers < 1 || v->n_layers > 4)
        return fail_hdr(e, "couches VTEC", (double)v->n_layers);
    if (!v->layers) return GC_ERR_NULL;
    gc_bw_u(&e->w, v->n_layers - 1, 2);
    for (size_t l = 0; l < v->n_layers; l++) {
        const gc_vtec_layer *L = &v->layers[l];
        double h = round(L->height_km / 10.0);
        if (!(h >= 0.0 && h <= 255.0)) return fail_hdr(e, "hauteur VTEC", L->height_km);
        gc_bw_u(&e->w, gc_f64_as_u64(h), 8);
        if (L->degree < 1 || L->degree > 16) return fail_hdr(e, "degré VTEC", L->degree);
        gc_bw_u(&e->w, (uint64_t)(L->degree - 1), 4);
        if (L->order < 1 || L->order > 16) return fail_hdr(e, "ordre VTEC", L->order);
        gc_bw_u(&e->w, (uint64_t)(L->order - 1), 4);
        size_t n = L->degree, m = L->order;
        for (size_t ni = 0; ni <= n; ni++)
            for (size_t mi = 0; mi <= (ni < m ? ni : m); mi++)
                TRY(put_vtec_coef(e, coef(L->cos, L->n_cos, ni, mi)));
        for (size_t ni = 1; ni <= n; ni++)
            for (size_t mi = 1; mi <= (ni < m ? ni : m); mi++)
                TRY(put_vtec_coef(e, coef(L->sin, L->n_sin, ni, mi)));
    }
    return GC_OK;
}

static int sat_id(enc_t *e, uint8_t prn)
{
    uint32_t id = id_from_prn(e->igs, e->c, prn);
    if (!fits(id, e->id_bits)) return fail_sat(e, prn, "identifiant", prn);
    gc_bw_u(&e->w, id, e->id_bits);
    return GC_OK;
}

static int sat_iod(enc_t *e, const gc_orbit_corr *o)
{
    if (!fits(o->iod, e->iod_bits)) return fail_sat(e, o->prn, "IOD", (double)o->iod);
    gc_bw_u(&e->w, o->iod, e->iod_bits);
    if (e->iod_extra_bits > 0) {
        uint32_t x = o->has_iod_extra ? o->iod_extra : 0;
        if (!fits(x, e->iod_extra_bits))
            return fail_sat(e, o->prn, "IOD supplémentaire", (double)x);
        gc_bw_u(&e->w, x, e->iod_extra_bits);
    }
    return GC_OK;
}

static int sat_signal(enc_t *e, uint8_t prn, uint8_t indicator, bool has_signal, gc_signal sig)
{
    uint8_t i = indicator, found;
    if (has_signal) {
        int rc = e->igs ? gc_igs_signal_indicator(e->c, sig, &found)
                        : gc_rtcm_signal_indicator(e->c, sig, &found);
        if (rc == GC_OK) i = found;
    }
    if (!fits(i, 5)) return fail_sat(e, prn, "signal", i);
    gc_bw_u(&e->w, i, 5);
    return GC_OK;
}

static int sat_n_biases(enc_t *e, uint8_t prn, size_t n)
{
    if (!fits(n, 5)) return fail_sat(e, prn, "nombre de biais", (double)n);
    gc_bw_u(&e->w, n, 5);
    return GC_OK;
}

/* Corps restreint à la vue : satellites d'indices valides, dans l'ordre. */
static size_t view_count(const view_t *v)
{
    const gc_ssr_body *b = &v->m->body;
    if (b->kind == GC_SSR_VTEC) return 0;
    if (!v->idx) return b->n;
    size_t k = 0;
    for (size_t j = 0; j < v->n_idx; j++)
        if (v->idx[j] < b->n) k++;
    return k;
}

static int write_sat(enc_t *e, const gc_ssr_body *b, size_t i)
{
    switch (b->kind) {
    case GC_SSR_ORBIT: {
        const gc_orbit_corr *o = &b->v.orbit[i];
        TRY(sat_id(e, o->prn));
        TRY(sat_iod(e, o));
        return write_orbit_fields(e, o);
    }
    case GC_SSR_ORBIT_CLOCK: {
        const gc_orbit_clock *oc = &b->v.orbit_clock[i];
        TRY(sat_id(e, oc->orbit.prn));
        TRY(sat_iod(e, &oc->orbit));
        TRY(write_orbit_fields(e, &oc->orbit));
        return write_clock_fields(e, &oc->clock);
    }
    case GC_SSR_CLOCK: {
        const gc_clock_corr *c = &b->v.clock[i];
        TRY(sat_id(e, c->prn));
        return write_clock_fields(e, c);
    }
    case GC_SSR_CODE_BIAS: {
        const gc_code_bias_entry *en = &b->v.code_bias[i];
        TRY(sat_id(e, en->prn));
        TRY(sat_n_biases(e, en->prn, en->n_biases));
        if (en->n_biases && !en->biases) return GC_ERR_NULL;
        for (size_t k = 0; k < en->n_biases; k++) {
            const gc_code_bias *cb = &en->biases[k];
            TRY(sat_signal(e, en->prn, cb->indicator, cb->has_signal, cb->signal));
            TRY(put_scaled(e, cb->bias, 0.01, 14, en->prn, "biais de code"));
        }
        return GC_OK;
    }
    case GC_SSR_PHASE_BIAS: {
        const gc_phase_bias_entry *en = &b->v.phase_bias[i];
        TRY(sat_id(e, en->prn));
        TRY(sat_n_biases(e, en->prn, en->n_biases));
        double yaw = round(en->yaw_deg / 180.0 * 256.0);
        if (!isfinite(yaw)) return fail_sat(e, en->prn, "lacet", en->yaw_deg);
        gc_bw_u(&e->w, (uint64_t)gc_rem_euclid(gc_f64_as_i64(yaw), 512), 9);
        TRY(put_scaled(e, en->yaw_rate_deg_s, 180.0 / 8192.0, 8, en->prn, "vitesse de lacet"));
        if (en->n_biases && !en->biases) return GC_ERR_NULL;
        for (size_t k = 0; k < en->n_biases; k++) {
            const gc_phase_bias *pb = &en->biases[k];
            TRY(sat_signal(e, en->prn, pb->indicator, pb->has_signal, pb->signal));
            gc_bw_bool(&e->w, pb->integer_indicator);
            if (!fits(pb->wl_integer_indicator, 2))
                return fail_sat(e, en->prn, "indicateur entier large voie",
                                pb->wl_integer_indicator);
            gc_bw_u(&e->w, pb->wl_integer_indicator, 2);
            gc_bw_u(&e->w, pb->discontinuity_counter & 15u, 4);
            TRY(put_scaled(e, pb->bias, 1e-4, 20, en->prn, "biais de phase"));
        }
        return GC_OK;
    }
    case GC_SSR_URA: {
        const gc_ura_entry *u = &b->v.ura[i];
        TRY(sat_id(e, u->prn));
        if (!fits(u->ura_raw, 6)) return fail_sat(e, u->prn, "URA", u->ura_raw);
        gc_bw_u(&e->w, u->ura_raw, 6);
        return GC_OK;
    }
    case GC_SSR_HIGH_RATE_CLOCK: {
        const gc_high_rate_clock *h = &b->v.high_rate_clock[i];
        TRY(sat_id(e, h->prn));
        return put_scaled(e, h->dclk, 1e-4, 22, h->prn, "horloge haute cadence");
    }
    default: return GC_ERR_ARG;
    }
}

static int header_u(enc_t *e, uint64_t v, size_t n, const char *field)
{
    if (!fits(v, n)) return fail_hdr(e, field, (double)v);
    gc_bw_u(&e->w, v, n);
    return GC_OK;
}

static int write_header_tail(enc_t *e, const gc_ssr_header *h, bool more, gc_ssr_kind kind,
                             size_t epoch_bits)
{
    TRY(header_u(e, h->epoch_s, epoch_bits, "époque"));
    TRY(header_u(e, h->update_interval, 4, "intervalle de mise à jour"));
    gc_bw_bool(&e->w, more);
    bool repere = kind == GC_SSR_ORBIT || kind == GC_SSR_ORBIT_CLOCK;
    if (repere && !e->igs) gc_bw_bool(&e->w, h->has_regional_crs && h->regional_crs);
    TRY(header_u(e, h->iod_ssr, 4, "IOD SSR"));
    gc_bw_u(&e->w, h->provider_id, 16);
    TRY(header_u(e, h->solution_id, 4, "identifiant de solution"));
    if (repere && e->igs) gc_bw_bool(&e->w, h->has_regional_crs && h->regional_crs);
    if (kind == GC_SSR_PHASE_BIAS) {
        gc_bw_bool(&e->w, h->has_dispersive_bias_consistency && h->dispersive_bias_consistency);
        gc_bw_bool(&e->w, h->has_mw_consistency && h->mw_consistency);
    }
    return GC_OK;
}

static int write_counted_body(enc_t *e, const view_t *v, size_t bits)
{
    const gc_ssr_body *b = &v->m->body;
    size_t n = view_count(v);
    size_t max = ((size_t)1 << bits) - 1;
    if (n > max) {
        memset(&e->err, 0, sizeof e->err);
        e->err.kind = GC_SSR_ENC_TOO_MANY_SATS;
        e->err.n = n;
        e->err.max = max;
        return GC_ERR_DOMAIN;
    }
    gc_bw_u(&e->w, n, bits);
    if (n && !b->v.orbit) return GC_ERR_NULL;
    if (!v->idx) {
        for (size_t i = 0; i < b->n; i++) TRY(write_sat(e, b, i));
    } else {
        for (size_t j = 0; j < v->n_idx; j++)
            if (v->idx[j] < b->n) TRY(write_sat(e, b, v->idx[j]));
    }
    return GC_OK;
}

static int unsupported(enc_t *e)
{
    memset(&e->err, 0, sizeof e->err);
    e->err.kind = GC_SSR_ENC_UNSUPPORTED;
    return GC_ERR_DOMAIN;
}

/* Encodage d'une vue dans e->w (format choisi par `igs`). */
static int encode_view(enc_t *e, const view_t *v, bool igs)
{
    const gc_ssr_header *h = &v->m->header;
    gc_ssr_kind kind = v->m->body.kind;
    bool more = v->more < 0 ? h->multiple_message : v->more != 0;
    e->igs = igs;
    e->c = h->constellation;
    if (!igs) {
        uint16_t msg;
        if (gc_rtcm_ssr_msg(h->constellation, kind, &msg) != GC_OK) return unsupported(e);
        gc_bw_u(&e->w, msg, 12);
        bool tod = h->constellation == GC_GLONASS;
        TRY(write_header_tail(e, h, more, kind, tod ? 17 : 20));
        if (kind == GC_SSR_VTEC) return write_vtec(e, &v->m->body.vtec);
        if (h->constellation == GC_CONST_NONE) return unsupported(e);
        rtcm_sat_widths(h->constellation, &e->id_bits, &e->iod_bits, &e->iod_extra_bits);
        return write_counted_body(e, v, rtcm_nsat_bits(h->constellation));
    }
    uint8_t subtype;
    if (gc_igs_ssr_subtype(h->constellation, kind, &subtype) != GC_OK) return unsupported(e);
    uint8_t version = h->format.igs ? h->format.version : 1;
    if (version == GC_IGS_SSR_VERSION_EXTENSION) return fail_hdr(e, "version IGS SSR", version);
    if (h->epoch_s > GC_IGS_SSR_MAX_EPOCH_S) return fail_hdr(e, "époque", h->epoch_s);
    gc_bw_u(&e->w, GC_IGS_SSR_MSG, 12);
    TRY(header_u(e, version, 3, "version IGS SSR"));
    gc_bw_u(&e->w, subtype, 8);
    TRY(write_header_tail(e, h, more, kind, 20));
    if (kind == GC_SSR_VTEC) return write_vtec(e, &v->m->body.vtec);
    if (h->constellation == GC_CONST_NONE) return unsupported(e);
    e->id_bits = 6;
    e->iod_bits = 8;
    e->iod_extra_bits = 0;
    return write_counted_body(e, v, 6);
}

static int encode_public(const gc_ssr_message *m, bool igs, uint8_t *out, size_t cap,
                         size_t *out_len, gc_ssr_encode_error *err)
{
    if (!m || (!out && cap)) return GC_ERR_NULL;
    enc_t e;
    memset(&e, 0, sizeof e);
    gc_bw_init(&e.w, out, cap);
    view_t v = {m, nullptr, 0, -1};
    int rc = encode_view(&e, &v, igs);
    if (rc == GC_ERR_DOMAIN) {
        if (err) *err = e.err;
        return rc;
    }
    if (rc != GC_OK) return rc;
    if (out_len) *out_len = gc_bw_len_bytes(&e.w);
    return e.w.overflow ? GC_ERR_BUF : GC_OK;
}

int gc_encode_ssr_rtcm(const gc_ssr_message *m, uint8_t *out, size_t cap, size_t *out_len,
                       gc_ssr_encode_error *err)
{
    return encode_public(m, false, out, cap, out_len, err);
}

int gc_encode_ssr_igs(const gc_ssr_message *m, uint8_t *out, size_t cap, size_t *out_len,
                      gc_ssr_encode_error *err)
{
    return encode_public(m, true, out, cap, out_len, err);
}

/* ------------------------------------------------------------------------------------------ */
/* Encodage découpé. */

void gc_ssr_encoded_free(gc_ssr_encoded *e)
{
    if (!e) return;
    for (size_t k = 0; k < e->n_payloads; k++) free(e->payloads[k]);
    free(e->payloads);
    free(e->payload_lens);
    free(e->skipped);
    memset(e, 0, sizeof *e);
}

static int push_payload(gc_ssr_encoded *o, const uint8_t *p, size_t n)
{
    size_t cnt, bytes_p, bytes_l;
    if (ckd_add(&cnt, o->n_payloads, (size_t)1) || ckd_mul(&bytes_p, cnt, sizeof(uint8_t *)) ||
        ckd_mul(&bytes_l, cnt, sizeof(size_t)))
        return GC_ERR_NOMEM;
    uint8_t **np = realloc(o->payloads, bytes_p);
    if (!np) return GC_ERR_NOMEM;
    o->payloads = np;
    size_t *nl = realloc(o->payload_lens, bytes_l);
    if (!nl) return GC_ERR_NOMEM;
    o->payload_lens = nl;
    uint8_t *c = malloc(n ? n : 1);
    if (!c) return GC_ERR_NOMEM;
    memcpy(c, p, n);
    o->payloads[o->n_payloads] = c;
    o->payload_lens[o->n_payloads] = n;
    o->n_payloads++;
    return GC_OK;
}

static int push_skipped(gc_ssr_encoded *o, const gc_ssr_encode_error *e)
{
    size_t cnt, bytes;
    if (ckd_add(&cnt, o->n_skipped, (size_t)1) || ckd_mul(&bytes, cnt, sizeof(gc_ssr_encode_error)))
        return GC_ERR_NOMEM;
    gc_ssr_encode_error *ns = realloc(o->skipped, bytes);
    if (!ns) return GC_ERR_NOMEM;
    o->skipped = ns;
    o->skipped[o->n_skipped++] = *e;
    return GC_OK;
}

/* Encode une vue dans un tampon interne ; rend GC_OK / GC_ERR_DOMAIN (erreur dans *err). */
static int enc_tmp(const view_t *v, bool igs, uint8_t *buf, size_t *len, gc_ssr_encode_error *err)
{
    enc_t e;
    memset(&e, 0, sizeof e);
    gc_bw_init(&e.w, buf, GC_SSR_MAX_LEN);
    int rc = encode_view(&e, v, igs);
    if (rc == GC_ERR_DOMAIN) *err = e.err;
    if (rc != GC_OK) return rc;
    if (e.w.overflow) return GC_ERR_BUF; /* impossible : GC_SSR_MAX_LEN est un majorant */
    *len = gc_bw_len_bytes(&e.w);
    return GC_OK;
}

static int split_encode(const gc_ssr_message *m, bool igs, size_t max_sats, gc_ssr_encoded *out)
{
    if (!m || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    static const size_t none[1] = {0};
    uint8_t *buf = malloc(GC_SSR_MAX_LEN);
    if (!buf) return GC_ERR_NOMEM;
    size_t *keep = nullptr;
    size_t plen;
    gc_ssr_encode_error err;
    int rc = GC_OK;
    size_t n = gc_ssr_body_n_satellites(&m->body);
    if (n == 0) {
        view_t v = {m, nullptr, 0, -1};
        rc = enc_tmp(&v, igs, buf, &plen, &err);
        if (rc == GC_OK && plen <= GC_MAX_PAYLOAD) {
            rc = push_payload(out, buf, plen);
        } else if (rc == GC_OK) {
            memset(&out->error, 0, sizeof out->error);
            out->error.kind = GC_SSR_ENC_HEADER;
            out->error.field = "longueur";
            out->error.value = (double)plen;
            out->has_error = true;
        } else if (rc == GC_ERR_DOMAIN) {
            out->error = err;
            out->has_error = true;
            rc = GC_OK;
        }
        goto done;
    }
    {
        view_t v = {m, none, 0, 0};
        rc = enc_tmp(&v, igs, buf, &plen, &err);
        if (rc == GC_ERR_DOMAIN) {
            out->error = err;
            out->has_error = true;
            rc = GC_OK;
            goto done;
        }
        if (rc != GC_OK) goto done;
    }
    size_t keep_bytes;
    keep = ckd_mul(&keep_bytes, n, sizeof(size_t)) ? nullptr : malloc(keep_bytes);
    if (!keep) {
        rc = GC_ERR_NOMEM;
        goto done;
    }
    size_t nkeep = 0;
    for (size_t i = 0; i < n; i++) {
        view_t v = {m, &i, 1, 0};
        rc = enc_tmp(&v, igs, buf, &plen, &err);
        if (rc == GC_OK && plen <= GC_MAX_PAYLOAD) {
            keep[nkeep++] = i;
        } else if (rc == GC_OK) {
            gc_ssr_encode_error tl;
            memset(&tl, 0, sizeof tl);
            tl.kind = GC_SSR_ENC_TOO_LONG;
            uint8_t prn = 0;
            if (gc_ssr_body_prn_at(&m->body, i, &prn) != GC_OK) prn = 0;
            tl.prn = prn;
            tl.len = plen;
            rc = push_skipped(out, &tl);
            if (rc != GC_OK) goto done;
        } else if (rc == GC_ERR_DOMAIN) {
            rc = push_skipped(out, &err);
            if (rc != GC_OK) goto done;
        } else {
            goto done;
        }
        rc = GC_OK;
    }
    /* Découpe en morceaux (début, longueur) dans keep. */
    size_t starts[64 * 2], lens[64 * 2];
    size_t nchunks = 0;
    /* Le nombre de morceaux est au plus nkeep : on le garde dans un tableau dynamique. */
    size_t *cst = starts, *cln = lens, ccap = sizeof starts / sizeof starts[0];
    size_t pos = 0;
    while (pos < nkeep) {
        size_t rest = nkeep - pos;
        size_t k = rest < max_sats ? rest : max_sats;
        while (k > 1) {
            view_t v = {m, keep + pos, k, 1};
            int r2 = enc_tmp(&v, igs, buf, &plen, &err);
            if (r2 != GC_OK && r2 != GC_ERR_DOMAIN) {
                rc = r2;
                goto chunks_done;
            }
            if (r2 == GC_OK && plen <= GC_MAX_PAYLOAD) break;
            k = (k + 1) / 2;
        }
        if (nchunks == ccap) {
            size_t nc, nb;
            if (ckd_mul(&nc, ccap, (size_t)2) || ckd_mul(&nb, nc, sizeof(size_t))) {
                rc = GC_ERR_NOMEM;
                goto chunks_done;
            }
            size_t *a = malloc(nb), *b = malloc(nb);
            if (!a || !b) {
                free(a);
                free(b);
                rc = GC_ERR_NOMEM;
                goto chunks_done;
            }
            memcpy(a, cst, nchunks * sizeof *a);
            memcpy(b, cln, nchunks * sizeof *b);
            if (cst != starts) free(cst);
            if (cln != lens) free(cln);
            cst = a;
            cln = b;
            ccap = nc;
        }
        cst[nchunks] = pos;
        cln[nchunks] = k;
        nchunks++;
        pos += k;
    }
    {
        size_t last = nchunks ? nchunks - 1 : 0;
        for (size_t j = 0; j < nchunks; j++) {
            bool more = j < last || m->header.multiple_message;
            view_t v = {m, keep + cst[j], cln[j], more ? 1 : 0};
            int r2 = enc_tmp(&v, igs, buf, &plen, &err);
            if (r2 == GC_OK)
                r2 = push_payload(out, buf, plen);
            else if (r2 == GC_ERR_DOMAIN)
                r2 = push_skipped(out, &err);
            if (r2 != GC_OK) {
                rc = r2;
                goto chunks_done;
            }
        }
    }
chunks_done:
    if (cst != starts) free(cst);
    if (cln != lens) free(cln);
done:
    free(keep);
    free(buf);
    if (rc != GC_OK) gc_ssr_encoded_free(out);
    return rc;
}

int gc_encode_ssr_rtcm_split(const gc_ssr_message *m, gc_ssr_encoded *out)
{
    if (!m || !out) return GC_ERR_NULL;
    size_t max = m->header.constellation == GC_CONST_NONE
                     ? 63
                     : ((size_t)1 << rtcm_nsat_bits(m->header.constellation)) - 1;
    return split_encode(m, false, max, out);
}

int gc_encode_ssr_igs_split(const gc_ssr_message *m, gc_ssr_encoded *out)
{
    return split_encode(m, true, 63, out);
}

int gc_ssr_encoded_frames(const gc_ssr_encoded *e, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!e || (!out && cap)) return GC_ERR_NULL;
    size_t total = 0;
    bool overflow = false;
    for (size_t k = 0; k < e->n_payloads; k++) {
        size_t n = e->payload_lens[k];
        if (n > GC_MAX_PAYLOAD) continue; /* `try_encode_frame(..).ok()` */
        size_t fl;
        size_t end;
        fl = n + 6; /* n <= 1 023 */
        if (ckd_add(&end, total, fl)) return GC_ERR_BUF;
        if (!overflow && end <= cap) {
            int rc = gc_try_encode_frame(e->payloads[k], n, out + total, cap - total, &fl, nullptr);
            if (rc != GC_OK) return rc;
        } else {
            overflow = true;
        }
        total = end;
    }
    if (out_len) *out_len = total;
    return overflow ? GC_ERR_BUF : GC_OK;
}

size_t gc_ssr_encoded_n_problems(const gc_ssr_encoded *e)
{
    return e ? (e->has_error ? 1 : 0) + e->n_skipped : 0;
}

const gc_ssr_encode_error *gc_ssr_encoded_problem(const gc_ssr_encoded *e, size_t i)
{
    if (!e) return nullptr;
    if (e->has_error) {
        if (i == 0) return &e->error;
        i--;
    }
    return i < e->n_skipped ? &e->skipped[i] : nullptr;
}

/* ------------------------------------------------------------------------------------------ */

int gc_decode_igs_ssr_header(const uint8_t *payload, size_t len, gc_igs_ssr_header *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader rd;
    gc_bitreader *r = &rd;
    gc_br_init(r, payload, len);
    gc_igs_ssr_header h;
    memset(&h, 0, sizeof h);
    uint64_t v;
#define RU(n, dst)                                                                             \
    do {                                                                                       \
        if (!gc_br_u(r, (n), &v)) return GC_NONE;                                              \
        (dst) = v;                                                                             \
    } while (0)
    uint64_t t;
    RU(12, t);
    if ((uint16_t)t != GC_IGS_SSR_MSG) return GC_NONE;
    RU(3, v);
    if (v == GC_IGS_SSR_VERSION_EXTENSION) return GC_NONE;
    h.version = (uint8_t)v;
    RU(8, v);
    h.subtype = (uint8_t)v;
    if (gc_igs_ssr_kind(h.subtype, &h.constellation, &h.kind) != GC_OK) return GC_NONE;
    RU(20, v);
    if (v > GC_IGS_SSR_MAX_EPOCH_S) return GC_NONE;
    h.epoch_s = (uint32_t)v;
    RU(4, v);
    h.update_interval = (uint8_t)v;
    if (!gc_br_bool(r, &h.multiple_message)) return GC_NONE;
    RU(4, v);
    h.iod_ssr = (uint8_t)v;
    RU(16, v);
    h.provider_id = (uint16_t)v;
    RU(4, v);
    h.solution_id = (uint8_t)v;
    if (h.kind == GC_SSR_ORBIT || h.kind == GC_SSR_ORBIT_CLOCK) {
        if (!gc_br_bool(r, &h.regional_crs)) return GC_NONE;
        h.has_regional_crs = true;
    }
    if (h.kind == GC_SSR_PHASE_BIAS) {
        if (!gc_br_bool(r, &h.dispersive_bias_consistency)) return GC_NONE;
        if (!gc_br_bool(r, &h.mw_consistency)) return GC_NONE;
        h.has_dispersive_bias_consistency = true;
        h.has_mw_consistency = true;
    }
    if (h.kind != GC_SSR_VTEC) {
        RU(6, v);
        h.has_n_satellites = true;
        h.n_satellites = (uint8_t)v;
    }
#undef RU
    *out = h;
    return GC_OK;
}
