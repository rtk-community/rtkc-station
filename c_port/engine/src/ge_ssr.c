/* Corrections SSR : port de crates/gnss-engine/src/ssr.rs et provider.rs. */
#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_provider.h"
#include "gnss_engine/ge_ssr.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"

#define MAX_FUTURE_S 300.0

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

static bool sat_eq(gc_sat a, gc_sat b)
{
    return a.sys == b.sys && a.prn == b.prn;
}

void ge_ssr_options_default(ge_ssr_options *o)
{
    if (!o) return;
    o->half_interval = true;
    o->bds_epoch_is_bdt = true;
    o->max_age_orbit_s = 120.0;
    o->max_age_clock_s = 60.0;
    o->max_age_hr_clock_s = 10.0;
    o->max_age_bias_s = 1800.0;
    o->glonass_relativity = true;
}

static void vtec_free(gc_vtec *v)
{
    for (size_t l = 0; l < v->n_layers; l++) {
        gc_vtec_layer *y = &v->layers[l];
        for (size_t i = 0; i < y->n_cos; i++) free(y->cos[i].v);
        for (size_t i = 0; i < y->n_sin; i++) free(y->sin[i].v);
        free(y->cos);
        free(y->sin);
    }
    free(v->layers);
    memset(v, 0, sizeof *v);
}

static bool rows_copy(gc_f64_row **dst, size_t *dn, const gc_f64_row *src, size_t n)
{
    *dst = calloc(n ? n : 1, sizeof **dst);
    if (!*dst) return false;
    *dn = n; /* lignes à zéro (v nul) : libérables même si la copie échoue en route */
    for (size_t i = 0; i < n; i++) {
        (*dst)[i].v = malloc((src[i].n ? src[i].n : 1) * sizeof(double));
        if (!(*dst)[i].v) return false;
        (*dst)[i].n = src[i].n;
        if (src[i].n) memcpy((*dst)[i].v, src[i].v, src[i].n * sizeof(double));
    }
    return true;
}

/* Copie profonde ; en cas d'échec, *dst est libérable. */
static bool vtec_copy(gc_vtec *dst, const gc_vtec *src)
{
    memset(dst, 0, sizeof *dst);
    dst->quality_tecu = src->quality_tecu;
    dst->layers = calloc(src->n_layers ? src->n_layers : 1, sizeof *dst->layers);
    if (!dst->layers) return false;
    dst->n_layers = src->n_layers;
    for (size_t l = 0; l < src->n_layers; l++) {
        const gc_vtec_layer *a = &src->layers[l];
        gc_vtec_layer *b = &dst->layers[l];
        b->height_km = a->height_km;
        b->degree = a->degree;
        b->order = a->order;
        if (!rows_copy(&b->cos, &b->n_cos, a->cos, a->n_cos)) return false;
        if (!rows_copy(&b->sin, &b->n_sin, a->sin, a->n_sin)) return false;
    }
    return true;
}

void ge_ssr_store_init(ge_ssr_store *s, const ge_ssr_options *opts)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    if (opts)
        s->opts = *opts;
    else
        ge_ssr_options_default(&s->opts);
}

void ge_ssr_store_free(ge_ssr_store *s)
{
    if (!s) return;
    for (size_t i = 0; i < s->n_sats; i++) {
        free(s->sats[i].code_bias);
        free(s->sats[i].phase_bias);
    }
    free(s->sats);
    vtec_free(&s->vtec);
    ge_ssr_options o = s->opts;
    memset(s, 0, sizeof *s);
    s->opts = o;
}

const ge_ssr_sat *ge_ssr_store_sat(const ge_ssr_store *s, gc_sat sat)
{
    if (!s) return nullptr;
    for (size_t i = 0; i < s->n_sats; i++)
        if (sat_eq(s->sats[i].sat, sat)) return &s->sats[i];
    return nullptr;
}

static ge_ssr_sat *sat_entry(ge_ssr_store *s, gc_sat sat)
{
    for (size_t i = 0; i < s->n_sats; i++)
        if (sat_eq(s->sats[i].sat, sat)) return &s->sats[i];
    if (!grow((void **)&s->sats, &s->cap_sats, s->n_sats + 1, sizeof *s->sats)) return nullptr;
    ge_ssr_sat *e = &s->sats[s->n_sats++];
    memset(e, 0, sizeof *e);
    e->sat = sat;
    return e;
}

ge_ssr_sat *ge_ssr_store_entry(ge_ssr_store *s, gc_sat sat) { return s ? sat_entry(s, sat) : nullptr; }

int ge_ssr_sat_put_code_bias(ge_ssr_sat *e, gc_signal sig, const ge_ssr_stamp *st, double v)
{
    if (!e || !st) return GC_ERR_NULL;
    for (size_t i = 0; i < e->n_code_bias; i++)
        if (gc_signal_eq(e->code_bias[i].sig, sig)) {
            e->code_bias[i].s = *st;
            e->code_bias[i].v = v;
            return GC_OK;
        }
    if (!grow((void **)&e->code_bias, &e->cap_code_bias, e->n_code_bias + 1, sizeof *e->code_bias))
        return GC_ERR_NOMEM;
    e->code_bias[e->n_code_bias++] = (ge_timed_code_bias){sig, *st, v};
    return GC_OK;
}

int ge_ssr_sat_put_phase_bias(ge_ssr_sat *e, gc_signal sig, const ge_ssr_stamp *st, const gc_phase_bias *v)
{
    if (!e || !st || !v) return GC_ERR_NULL;
    for (size_t i = 0; i < e->n_phase_bias; i++)
        if (gc_signal_eq(e->phase_bias[i].sig, sig)) {
            e->phase_bias[i].s = *st;
            e->phase_bias[i].v = *v;
            return GC_OK;
        }
    if (!grow((void **)&e->phase_bias, &e->cap_phase_bias, e->n_phase_bias + 1, sizeof *e->phase_bias))
        return GC_ERR_NOMEM;
    e->phase_bias[e->n_phase_bias++] = (ge_timed_phase_bias){sig, *st, *v};
    return GC_OK;
}

ge_epoch ge_ssr_epoch_of(const ge_ssr_store *s, const gc_ssr_header *h, ge_epoch received)
{
    if (h->epoch_is_tod) return ge_epoch_from_glonass_tod((double)h->epoch_s, received, nullptr);
    double tow = (double)h->epoch_s;
    if (!h->format.igs && h->constellation == GC_BEIDOU && s->opts.bds_epoch_is_bdt) tow += (double)GE_BDT_GPS_OFFSET_S;
    int64_t week;
    ge_epoch_to_gps(received, &week, nullptr);
    ge_epoch e = ge_epoch_from_gps(week, tow);
    double d = ge_epoch_diff(e, received);
    if (d > (double)GE_WEEK_S / 2.0) return ge_epoch_from_gps(gc_wrap_sub(week, 1), tow);
    if (d < -(double)GE_WEEK_S / 2.0) return ge_epoch_from_gps(gc_wrap_add(week, 1), tow);
    return e;
}

/* ---- update ---------------------------------------------------------------------------- */
typedef enum { UP_REPLACED, UP_DUPLICATE, UP_OLDER, UP_CONTRADICTION } up_t;

/* Partie commune de `update` : UP_REPLACED = à remplacer par l'appelant. */
static up_t up_check(bool has, ge_ssr_stamp *cur, const ge_ssr_stamp *nw, bool value_eq)
{
    if (!has) return UP_REPLACED;
    double dt = ge_epoch_diff(nw->epoch, cur->epoch);
    if (dt < -1e-6) return UP_OLDER;
    if (fabs(dt) <= 1e-6) {
        if (value_eq && cur->provider == nw->provider && cur->solution == nw->solution && cur->iod_ssr == nw->iod_ssr)
            return UP_DUPLICATE;
        cur->contradicted = true;
        return UP_CONTRADICTION;
    }
    return UP_REPLACED;
}

static bool orbit_eq(const gc_orbit_corr *a, const gc_orbit_corr *b)
{
    return a->prn == b->prn && a->iod == b->iod && a->has_iod_extra == b->has_iod_extra &&
           (!a->has_iod_extra || a->iod_extra == b->iod_extra) && a->radial == b->radial && a->along == b->along &&
           a->cross == b->cross && a->dot_radial == b->dot_radial && a->dot_along == b->dot_along &&
           a->dot_cross == b->dot_cross;
}

static bool clock_eq(const gc_clock_corr *a, const gc_clock_corr *b)
{
    return a->prn == b->prn && a->c0 == b->c0 && a->c1 == b->c1 && a->c2 == b->c2;
}

static bool osig_eq(bool ha, gc_signal a, bool hb, gc_signal b)
{
    return ha == hb && (!ha || gc_signal_eq(a, b));
}

static bool pbias_eq(const gc_phase_bias *a, const gc_phase_bias *b)
{
    return a->indicator == b->indicator && osig_eq(a->has_signal, a->signal, b->has_signal, b->signal) &&
           a->integer_indicator == b->integer_indicator && a->wl_integer_indicator == b->wl_integer_indicator &&
           a->discontinuity_counter == b->discontinuity_counter && a->bias == b->bias;
}

static up_t up_orbit(ge_timed_orbit *c, const ge_ssr_stamp *st, const gc_orbit_corr *v, bool igs)
{
    up_t r = up_check(c->has, &c->s, st, c->has && orbit_eq(&c->v, v));
    if (r == UP_REPLACED) *c = (ge_timed_orbit){true, *st, *v, igs};
    return r;
}

static up_t up_clock(ge_timed_clock *c, const ge_ssr_stamp *st, const gc_clock_corr *v)
{
    up_t r = up_check(c->has, &c->s, st, c->has && clock_eq(&c->v, v));
    if (r == UP_REPLACED) *c = (ge_timed_clock){true, *st, *v};
    return r;
}

static up_t up_f64(ge_timed_f64 *c, const ge_ssr_stamp *st, double v)
{
    up_t r = up_check(c->has, &c->s, st, c->has && c->v == v);
    if (r == UP_REPLACED) *c = (ge_timed_f64){true, *st, v};
    return r;
}

static up_t up_yaw(ge_timed_yaw *c, const ge_ssr_stamp *st, double yaw, double rate)
{
    up_t r = up_check(c->has, &c->s, st, c->has && c->yaw_deg == yaw && c->yaw_rate_deg_s == rate);
    if (r == UP_REPLACED) *c = (ge_timed_yaw){true, *st, yaw, rate};
    return r;
}

/* `update_map` : *nomem levé si l'insertion échoue. */
static up_t up_code_bias(ge_ssr_sat *e, gc_signal sig, const ge_ssr_stamp *st, double v, bool *nomem)
{
    for (size_t i = 0; i < e->n_code_bias; i++)
        if (gc_signal_eq(e->code_bias[i].sig, sig)) {
            up_t r = up_check(true, &e->code_bias[i].s, st, e->code_bias[i].v == v);
            if (r == UP_REPLACED) e->code_bias[i] = (ge_timed_code_bias){sig, *st, v};
            return r;
        }
    if (!grow((void **)&e->code_bias, &e->cap_code_bias, e->n_code_bias + 1, sizeof *e->code_bias)) {
        *nomem = true;
        return UP_DUPLICATE;
    }
    e->code_bias[e->n_code_bias++] = (ge_timed_code_bias){sig, *st, v};
    return UP_REPLACED;
}

static up_t up_phase_bias(ge_ssr_sat *e, gc_signal sig, const ge_ssr_stamp *st, const gc_phase_bias *v, bool *nomem)
{
    for (size_t i = 0; i < e->n_phase_bias; i++)
        if (gc_signal_eq(e->phase_bias[i].sig, sig)) {
            up_t r = up_check(true, &e->phase_bias[i].s, st, pbias_eq(&e->phase_bias[i].v, v));
            if (r == UP_REPLACED) e->phase_bias[i] = (ge_timed_phase_bias){sig, *st, *v};
            return r;
        }
    if (!grow((void **)&e->phase_bias, &e->cap_phase_bias, e->n_phase_bias + 1, sizeof *e->phase_bias)) {
        *nomem = true;
        return UP_DUPLICATE;
    }
    e->phase_bias[e->n_phase_bias++] = (ge_timed_phase_bias){sig, *st, *v};
    return UP_REPLACED;
}

int ge_ssr_ingest(ge_ssr_store *s, const gc_ssr_message *m, ge_epoch received, size_t *n_updated)
{
    if (!s || !m || !n_updated) return GC_ERR_NULL;
    *n_updated = 0;
    const gc_ssr_header *h = &m->header;
    s->messages++;
    s->has_provider_id = s->has_solution_id = true;
    s->provider_id = h->provider_id;
    s->solution_id = h->solution_id;
    ge_epoch epoch = ge_ssr_epoch_of(s, h, received);
    double udi = gc_ssr_header_update_interval_s(h);
    ge_epoch t0 = s->opts.half_interval ? ge_epoch_add_secs(epoch, gc_ssr_reference_offset_s(h->update_interval)) : epoch;
    double max_age;
    switch (m->body.kind) {
    case GC_SSR_ORBIT: max_age = s->opts.max_age_orbit_s; break;
    case GC_SSR_CLOCK:
    case GC_SSR_ORBIT_CLOCK: max_age = s->opts.max_age_clock_s; break;
    case GC_SSR_HIGH_RATE_CLOCK: max_age = s->opts.max_age_hr_clock_s; break;
    default: max_age = s->opts.max_age_bias_s; break;
    }
    if (ge_epoch_diff(received, epoch) > max_age) {
        s->stale_rejected++;
        return GC_OK;
    }
    if (ge_epoch_diff(epoch, received) > fmax(max_age, MAX_FUTURE_S)) {
        s->future_rejected++;
        return GC_OK;
    }
    ge_ssr_stamp st = {t0, epoch, udi, h->iod_ssr, received, h->provider_id, h->solution_id, false};
    const gc_ssr_body *b = &m->body;
    /* VTEC (avec ou sans constellation) : remplacé tel quel, une entrée. */
    if (b->kind == GC_SSR_VTEC) {
        gc_vtec cp;
        if (!vtec_copy(&cp, &b->vtec)) {
            vtec_free(&cp);
            return GC_ERR_NOMEM;
        }
        vtec_free(&s->vtec);
        s->vtec = cp;
        s->has_vtec = true;
        s->vtec_stamp = st;
        *n_updated = 1;
        return GC_OK;
    }
    if (h->constellation == GC_CONST_NONE) return GC_OK;
    gc_constellation sys = h->constellation;
    size_t n = 0;
    uint64_t older = 0, contra = 0;
    bool nomem = false;
#define COUNT(r)                                                                               \
    do {                                                                                       \
        up_t r_ = (r);                                                                         \
        if (r_ == UP_REPLACED)                                                                 \
            n++;                                                                               \
        else if (r_ == UP_OLDER)                                                               \
            older++;                                                                           \
        else if (r_ == UP_CONTRADICTION)                                                       \
            contra++;                                                                          \
    } while (0)
    for (size_t i = 0; i < b->n && !nomem; i++) {
        uint8_t prn = 0;
        switch (b->kind) {
        case GC_SSR_ORBIT: prn = b->v.orbit[i].prn; break;
        case GC_SSR_CLOCK: prn = b->v.clock[i].prn; break;
        case GC_SSR_ORBIT_CLOCK: prn = b->v.orbit_clock[i].orbit.prn; break;
        case GC_SSR_HIGH_RATE_CLOCK: prn = b->v.high_rate_clock[i].prn; break;
        case GC_SSR_CODE_BIAS: prn = b->v.code_bias[i].prn; break;
        case GC_SSR_PHASE_BIAS: prn = b->v.phase_bias[i].prn; break;
        case GC_SSR_URA: prn = b->v.ura[i].prn; break;
        default: break;
        }
        ge_ssr_sat *e = sat_entry(s, gc_sat_new(sys, prn));
        if (!e) {
            nomem = true;
            break;
        }
        switch (b->kind) {
        case GC_SSR_ORBIT: COUNT(up_orbit(&e->orbit, &st, &b->v.orbit[i], h->format.igs)); break;
        case GC_SSR_CLOCK: COUNT(up_clock(&e->clock, &st, &b->v.clock[i])); break;
        case GC_SSR_ORBIT_CLOCK: {
            up_t ro = up_orbit(&e->orbit, &st, &b->v.orbit_clock[i].orbit, h->format.igs);
            up_t rc = up_clock(&e->clock, &st, &b->v.orbit_clock[i].clock);
            up_t r = (ro == UP_CONTRADICTION || rc == UP_CONTRADICTION) ? UP_CONTRADICTION
                     : (ro == UP_REPLACED || rc == UP_REPLACED)         ? UP_REPLACED
                     : (ro == UP_OLDER || rc == UP_OLDER)               ? UP_OLDER
                                                                        : UP_DUPLICATE;
            COUNT(r);
            break;
        }
        case GC_SSR_HIGH_RATE_CLOCK: COUNT(up_f64(&e->hr_clock, &st, b->v.high_rate_clock[i].dclk)); break;
        case GC_SSR_CODE_BIAS: {
            const gc_code_bias_entry *ce = &b->v.code_bias[i];
            for (size_t k = 0; k < ce->n_biases && !nomem; k++)
                if (ce->biases[k].has_signal)
                    COUNT(up_code_bias(e, ce->biases[k].signal, &st, ce->biases[k].bias, &nomem));
            break;
        }
        case GC_SSR_PHASE_BIAS: {
            const gc_phase_bias_entry *pe = &b->v.phase_bias[i];
            if (up_yaw(&e->yaw, &st, pe->yaw_deg, pe->yaw_rate_deg_s) == UP_OLDER) {
                COUNT(UP_OLDER);
                break;
            }
            for (size_t k = 0; k < pe->n_biases && !nomem; k++)
                if (pe->biases[k].has_signal)
                    COUNT(up_phase_bias(e, pe->biases[k].signal, &st, &pe->biases[k], &nomem));
            break;
        }
        case GC_SSR_URA: COUNT(up_f64(&e->ura_m, &st, b->v.ura[i].ura_m)); break;
        default: break;
        }
    }
#undef COUNT
    s->older_ignored += older;
    s->contradictions += contra;
    *n_updated = n;
    return nomem ? GC_ERR_NOMEM : GC_OK;
}

/* `Timed::goes_with(clock)`. */
static bool goes_with(const ge_ssr_stamp *a, const ge_ssr_stamp *clock)
{
    return !a->contradicted && a->iod_ssr == clock->iod_ssr && a->provider == clock->provider &&
           a->solution == clock->solution;
}

int ge_ssr_code_bias(const ge_ssr_store *s, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    if (!s || !out) return GC_ERR_NULL;
    const ge_ssr_sat *e = ge_ssr_store_sat(s, sat);
    if (!e) return GC_NONE;
    for (size_t i = 0; i < e->n_code_bias; i++) {
        const ge_timed_code_bias *b = &e->code_bias[i];
        if (!gc_signal_eq(b->sig, sig)) continue;
        if (b->s.contradicted || (e->clock.has && !goes_with(&b->s, &e->clock.s))) return GC_NONE;
        if (!(fabs(ge_epoch_diff(t, b->s.epoch)) <= s->opts.max_age_bias_s)) return GC_NONE;
        *out = b->v;
        return GC_OK;
    }
    return GC_NONE;
}

int ge_ssr_phase_bias(const ge_ssr_store *s, gc_sat sat, gc_signal sig, ge_epoch t, const gc_phase_bias **out)
{
    if (!s || !out) return GC_ERR_NULL;
    const ge_ssr_sat *e = ge_ssr_store_sat(s, sat);
    if (!e) return GC_NONE;
    for (size_t i = 0; i < e->n_phase_bias; i++) {
        const ge_timed_phase_bias *b = &e->phase_bias[i];
        if (!gc_signal_eq(b->sig, sig)) continue;
        if (b->s.contradicted || (e->clock.has && !goes_with(&b->s, &e->clock.s))) return GC_NONE;
        if (!(fabs(ge_epoch_diff(t, b->s.epoch)) <= s->opts.max_age_bias_s)) return GC_NONE;
        *out = &b->v;
        return GC_OK;
    }
    return GC_NONE;
}

int ge_ssr_orbit_age(const ge_ssr_store *s, gc_sat sat, ge_epoch t, double *out)
{
    if (!s || !out) return GC_ERR_NULL;
    const ge_ssr_sat *e = ge_ssr_store_sat(s, sat);
    if (!e || !e->orbit.has) return GC_NONE;
    *out = ge_epoch_diff(t, e->orbit.s.epoch);
    return GC_OK;
}

size_t ge_ssr_iod_candidates(const ge_ephemeris *e, uint32_t out[3])
{
    if (e->glonass) {
        out[0] = e->g.iode;
        return 1;
    }
    const ge_kepler_eph *k = &e->k;
    if (k->sat.sys == GC_GALILEO) {
        out[0] = k->iode;
        out[1] = k->iode & 0xff;
        return 2;
    }
    if (k->sat.sys == GC_BEIDOU) {
        double sow;
        ge_epoch_to_bdt(k->toe, nullptr, &sow);
        out[0] = k->iode;
        out[1] = gc_f64_as_u32(round(sow / 720.0)) % 240;
        out[2] = gc_f64_as_u32(round(sow / 8.0)) & 0x3ff;
        return 3;
    }
    out[0] = k->iode;
    return 1;
}

size_t ge_ssr_igs_iod(const ge_ephemeris *e, uint32_t out[3])
{
    gc_constellation sys = e->glonass ? GC_GLONASS : e->k.sat.sys;
    double sow = 0.0;
    if (sys == GC_BEIDOU) ge_epoch_to_bdt(e->k.toe, nullptr, &sow);
    return gc_igs_iod(sys, ge_eph_iode(e), sow, out);
}

const ge_ephemeris *ge_ssr_matching_eph(const ge_nav_store *nav, gc_sat sat, uint32_t iod, bool igs, ge_epoch t)
{
    if (!nav) return nullptr;
    const ge_ephemeris *best = nullptr, *e;
    for (size_t k = 0; (e = ge_nav_store_all(nav, sat, k)); k++) {
        uint32_t c[3];
        bool in = false;
        size_t nc = igs ? ge_ssr_igs_iod(e, c) : ge_ssr_iod_candidates(e, c);
        for (size_t q = 0; q < nc; q++) in |= c[q] == iod;
        if (!ge_eph_healthy(e) || !in) continue;
        if (fabs(ge_epoch_diff(t, ge_eph_toe(e))) > 1.5 * ge_eph_max_age(e)) continue;
        if (!best || fabs(ge_epoch_diff(t, ge_eph_toe(e))) < fabs(ge_epoch_diff(t, ge_eph_toe(best)))) best = e;
    }
    return best;
}

static double dot3(const double a[3], const double b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void cross3(const double a[3], const double b[3], double o[3])
{
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}

int ge_ssr_precise_state(const ge_ssr_store *s, const ge_nav_store *nav, gc_sat sat, ge_epoch t, ge_sat_state *out)
{
    if (!s || !nav || !out) return GC_ERR_NULL;
    const ge_ssr_sat *e = ge_ssr_store_sat(s, sat);
    if (!e || !e->orbit.has || !e->clock.has) return GC_NONE;
    const ge_timed_orbit *orbit = &e->orbit;
    const ge_timed_clock *clock = &e->clock;
    if (fabs(ge_epoch_diff(t, orbit->s.epoch)) > s->opts.max_age_orbit_s ||
        fabs(ge_epoch_diff(t, clock->s.epoch)) > s->opts.max_age_clock_s)
        return GC_NONE;
    if (clock->s.contradicted || !goes_with(&orbit->s, &clock->s)) return GC_NONE;
    const ge_ephemeris *eph = ge_ssr_matching_eph(nav, sat, orbit->v.iod, orbit->igs, t);
    if (!eph) return GC_NONE;
    ge_sat_state st = ge_eph_state(eph, t);
    double r[3], v[3];
    memcpy(r, st.pos, sizeof r);
    memcpy(v, st.vel, sizeof v);
    double vn = sqrt(dot3(v, v));
    double ea[3] = {v[0] / vn, v[1] / vn, v[2] / vn}, rc[3];
    cross3(r, v, rc);
    double rcn = sqrt(dot3(rc, rc));
    if (vn == 0.0 || rcn == 0.0) return GC_NONE;
    double ec[3] = {rc[0] / rcn, rc[1] / rcn, rc[2] / rcn}, er[3];
    cross3(ea, ec, er);
    double dt = ge_epoch_diff(t, orbit->s.t0);
    const gc_orbit_corr *o = &orbit->v;
    double d[3] = {o->radial + o->dot_radial * dt, o->along + o->dot_along * dt, o->cross + o->dot_cross * dt};
    for (int k = 0; k < 3; k++) st.pos[k] -= er[k] * d[0] + ea[k] * d[1] + ec[k] * d[2];
    double dtc = ge_epoch_diff(t, clock->s.t0);
    const gc_clock_corr *c = &clock->v;
    double dclk = c->c0 + c->c1 * dtc + c->c2 * dtc * dtc;
    if (e->hr_clock.has && fabs(ge_epoch_diff(t, e->hr_clock.s.epoch)) <= s->opts.max_age_hr_clock_s &&
        goes_with(&e->hr_clock.s, &clock->s))
        dclk += e->hr_clock.v;
    st.clk += dclk / GC_C;
    st.clk_drift += c->c1 / GC_C;
    if (sat.sys == GC_GLONASS && s->opts.glonass_relativity) st.clk -= 2.0 * dot3(st.pos, st.vel) / (GC_C * GC_C);
    if (e->ura_m.has && fabs(ge_epoch_diff(t, e->ura_m.s.epoch)) <= s->opts.max_age_bias_s)
        st.var = e->ura_m.v * e->ura_m.v;
    else
        st.var = 0.03 * 0.03;
    *out = st;
    return GC_OK;
}

/* ---- provider.rs ---------------------------------------------------------------------------- */
static int broadcast_group_delay(const ge_nav_store *nav, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    const ge_ephemeris *e = ge_nav_store_select(nav, sat, t);
    if (!e) return GC_NONE;
    if (e->glonass) {
        *out = 0.0;
        return GC_OK;
    }
    const ge_kepler_eph *k = &e->k;
    const double c = GC_C;
    double f1, fj;
    if (gc_frequency(sat.sys, 1, false, 0, &f1) != GC_OK) f1 = 1.0;
    if (gc_frequency(sat.sys, sig.band, false, 0, &fj) != GC_OK) return GC_NONE;
    double gamma = (f1 / fj) * (f1 / fj), v = 0.0;
    switch (sat.sys) {
    case GC_GPS:
    case GC_QZSS:
        if (sig.band == 1)
            v = -c * k->tgd[0];
        else if (sig.band == 2)
            v = -c * gamma * k->tgd[0];
        break;
    case GC_GALILEO:
        if (k->source == GE_SRC_GAL_INAV && sig.band == 1)
            v = -c * k->tgd[1];
        else if (k->source == GE_SRC_GAL_INAV && sig.band == 7)
            v = -c * gamma * k->tgd[1];
        else if (k->source == GE_SRC_GAL_INAV && sig.band == 5)
            v = -c * gamma * k->tgd[0];
        else if (k->source == GE_SRC_GAL_FNAV && sig.band == 1)
            v = -c * k->tgd[0];
        else if (k->source == GE_SRC_GAL_FNAV && sig.band == 5)
            v = -c * gamma * k->tgd[0];
        break;
    case GC_BEIDOU:
        if (sig.band == 2)
            v = -c * k->tgd[0];
        else if (sig.band == 7)
            v = -c * k->tgd[1];
        break;
    default: break;
    }
    *out = v;
    return GC_OK;
}

static int broadcast_state(const ge_nav_store *nav, gc_sat sat, ge_epoch t, ge_sat_state *out)
{
    const ge_ephemeris *e = ge_nav_store_select(nav, sat, t);
    if (!e) return GC_NONE;
    *out = ge_eph_state(e, t);
    return GC_OK;
}

int ge_provider_sat_state(const ge_sat_provider *p, gc_sat sat, ge_epoch t_tx, ge_sat_state *out)
{
    if (p && p->kind == GE_PROVIDER_CUSTOM) return (p->vt && out) ? p->vt->sat_state(p->ctx, sat, t_tx, out) : GC_ERR_NULL;
    if (!p || !p->nav || !out || (p->kind == GE_PROVIDER_SSR && !p->ssr)) return GC_ERR_NULL;
    if (p->kind == GE_PROVIDER_BROADCAST) return broadcast_state(p->nav, sat, t_tx, out);
    int rc = ge_ssr_precise_state(p->ssr, p->nav, sat, t_tx, out);
    if (rc == GC_NONE && p->fallback_broadcast) return broadcast_state(p->nav, sat, t_tx, out);
    return rc;
}

int ge_provider_code_bias(const ge_sat_provider *p, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    if (p && p->kind == GE_PROVIDER_CUSTOM) return (p->vt && out) ? p->vt->code_bias(p->ctx, sat, sig, t, out) : GC_ERR_NULL;
    if (!p || !p->nav || !out || (p->kind == GE_PROVIDER_SSR && !p->ssr)) return GC_ERR_NULL;
    if (p->kind == GE_PROVIDER_SSR) return ge_ssr_code_bias(p->ssr, sat, sig, t, out);
    if (p->bias == GE_BIAS_BROADCAST) return broadcast_group_delay(p->nav, sat, sig, t, out);
    return GC_NONE;
}

int ge_provider_phase_bias(const ge_sat_provider *p, gc_sat sat, gc_signal sig, ge_epoch t, double *bias,
                           bool *integer)
{
    if (p && p->kind == GE_PROVIDER_CUSTOM)
        return (p->vt && bias && integer) ? p->vt->phase_bias(p->ctx, sat, sig, t, bias, integer) : GC_ERR_NULL;
    if (!p || !p->nav || !bias || !integer || (p->kind == GE_PROVIDER_SSR && !p->ssr)) return GC_ERR_NULL;
    if (p->kind == GE_PROVIDER_BROADCAST) return GC_NONE;
    const gc_phase_bias *b;
    int rc = ge_ssr_phase_bias(p->ssr, sat, sig, t, &b);
    if (rc) return rc;
    *bias = b->bias;
    *integer = b->integer_indicator;
    return GC_OK;
}

int ge_provider_sat_pco_delta(const ge_sat_provider *p, gc_sat sat, uint8_t band, ge_epoch t_tx, double out[3])
{
    if (!p || !out) return GC_ERR_NULL;
    if (p->kind == GE_PROVIDER_CUSTOM) {
        if (!p->vt) return GC_ERR_NULL;
        return p->vt->sat_pco_delta ? p->vt->sat_pco_delta(p->ctx, sat, band, t_tx, out) : GC_NONE;
    }
    return GC_NONE;
}

int ge_provider_sat_pcv(const ge_sat_provider *p, gc_sat sat, uint8_t band, ge_epoch t_tx, const double sat_pos[3],
                        const double rcv_pos[3], double *out)
{
    if (!p || !sat_pos || !rcv_pos || !out) return GC_ERR_NULL;
    if (p->kind == GE_PROVIDER_CUSTOM) {
        if (!p->vt) return GC_ERR_NULL;
        return p->vt->sat_pcv ? p->vt->sat_pcv(p->ctx, sat, band, t_tx, sat_pos, rcv_pos, out) : GC_NONE;
    }
    if (p->kind == GE_PROVIDER_SSR)
        return ge_antex_satellite_variation(p->sat_antex, sat, band, t_tx, sat_pos, rcv_pos, out);
    return GC_NONE;
}

int ge_provider_glo_channel(const ge_sat_provider *p, gc_sat sat, int8_t *out)
{
    if (p && p->kind == GE_PROVIDER_CUSTOM) return (p->vt && out) ? p->vt->glo_channel(p->ctx, sat, out) : GC_ERR_NULL;
    if (!p || !p->nav || !out) return GC_ERR_NULL;
    return ge_nav_store_glo_channel(p->nav, sat, out);
}

const char *ge_provider_name(const ge_sat_provider *p)
{
    if (!p) return nullptr;
    if (p->kind == GE_PROVIDER_CUSTOM) return p->vt ? p->vt->name : nullptr;
    return p->kind == GE_PROVIDER_SSR ? "SSR" : "radiodiffus\xc3\xa9";
}
