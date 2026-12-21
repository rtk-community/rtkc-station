/* Éphémérides radiodiffusées : port de crates/gnss-engine/src/eph.rs (partie calcul). */
#include "gnss_engine/ge_eph.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_rs.h"

double ge_ura_variance(uint8_t index)
{
    static const double URA[15] = {2.4, 3.4, 4.85, 6.85, 9.65, 13.65, 24.0, 48.0,
                                   96.0, 192.0, 384.0, 768.0, 1536.0, 3072.0, 6144.0};
    double u = index < 15 ? URA[index] : 8192.0;
    return u * u;
}

double ge_sisa_variance(uint8_t index)
{
    double i = (double)index, s;
    if (index <= 49)
        s = i * 0.01;
    else if (index <= 74)
        s = 0.5 + (i - 50.0) * 0.02;
    else if (index <= 99)
        s = 1.0 + (i - 75.0) * 0.04;
    else if (index <= 125)
        s = 2.0 + (i - 100.0) * 0.16;
    else
        s = 100.0;
    return s * s;
}

static void mu_omega(gc_constellation sys, double *mu, double *om)
{
    if (sys == GC_GALILEO) {
        *mu = GE_MU_GAL;
        *om = GE_OMEGA_E_GPS;
    } else if (sys == GC_BEIDOU) {
        *mu = GE_MU_BDS;
        *om = GE_OMEGA_E_BDS;
    } else {
        *mu = GE_MU_GPS;
        *om = GE_OMEGA_E_GPS;
    }
}

double ge_kepler_e(double m, double e)
{
    double ek = e < 0.8 ? m : 3.141592653589793;
    for (int k = 0; k < 30; k++) {
        double f = ek - e * sin(ek) - m;
        double d = f / (1.0 - e * cos(ek));
        ek -= d;
        if (fabs(d) < 1e-14) break;
    }
    return ek;
}

static bool is_bds_geo(const ge_kepler_eph *k)
{
    return k->sat.sys == GC_BEIDOU && (k->sat.prn <= 5 || (k->sat.prn >= 59 && k->sat.prn <= 63));
}

static double toe_sow(const ge_kepler_eph *k)
{
    double s;
    if (k->sat.sys == GC_BEIDOU)
        ge_epoch_to_bdt(k->toe, nullptr, &s);
    else
        ge_epoch_to_gps(k->toe, nullptr, &s);
    return s;
}

void ge_kepler_position(const ge_kepler_eph *k, ge_epoch t, double pos[3], double *ek_out)
{
    double mu, omega_e;
    mu_omega(k->sat.sys, &mu, &omega_e);
    double a = k->sqrt_a * k->sqrt_a;
    double tk = ge_fold_week(ge_epoch_diff(t, k->toe));
    double n = sqrt(mu / (a * a * a)) + k->delta_n;
    double mk = k->m0 + n * tk;
    double ek = ge_kepler_e(mk, k->e);
    double sin_e = sin(ek), cos_e = cos(ek);
    double nu = atan2(sqrt(1.0 - k->e * k->e) * sin_e, cos_e - k->e);
    double phi = nu + k->omega;
    double sin_2p = sin(2.0 * phi), cos_2p = cos(2.0 * phi);
    double du = k->cus * sin_2p + k->cuc * cos_2p;
    double dr = k->crs * sin_2p + k->crc * cos_2p;
    double di = k->cis * sin_2p + k->cic * cos_2p;
    double u = phi + du;
    double r = a * (1.0 - k->e * cos_e) + dr;
    double i = k->i0 + di + k->idot * tk;
    double sin_u = sin(u), cos_u = cos(u);
    double xp = r * cos_u, yp = r * sin_u;
    double sin_i = sin(i), cos_i = cos(i);
    if (is_bds_geo(k)) {
        double omega_k = k->omega0 + k->omega_dot * tk - omega_e * toe_sow(k);
        double sin_o = sin(omega_k), cos_o = cos(omega_k);
        double xg = xp * cos_o - yp * cos_i * sin_o;
        double yg = xp * sin_o + yp * cos_i * cos_o;
        double zg = yp * sin_i;
        double sin_w = sin(omega_e * tk), cos_w = cos(omega_e * tk);
        double m5 = gc_to_radians(-5.0);
        double sin5 = sin(m5), cos5 = cos(m5);
        pos[0] = xg * cos_w + yg * sin_w * cos5 + zg * sin_w * sin5;
        pos[1] = -xg * sin_w + yg * cos_w * cos5 + zg * cos_w * sin5;
        pos[2] = -yg * sin5 + zg * cos5;
    } else {
        double omega_k = k->omega0 + (k->omega_dot - omega_e) * tk - omega_e * toe_sow(k);
        double sin_o = sin(omega_k), cos_o = cos(omega_k);
        pos[0] = xp * cos_o - yp * cos_i * sin_o;
        pos[1] = xp * sin_o + yp * cos_i * cos_o;
        pos[2] = yp * sin_i;
    }
    if (ek_out) *ek_out = ek;
}

double ge_kepler_clock(const ge_kepler_eph *k, ge_epoch t)
{
    double dt = ge_fold_week(ge_epoch_diff(t, k->toc));
    return k->af0 + k->af1 * dt + k->af2 * dt * dt;
}

ge_sat_state ge_kepler_state(const ge_kepler_eph *k, ge_epoch t)
{
    const double H = 0.05;
    ge_sat_state s;
    double m2[3], m1[3], p1[3], p2[3];
    ge_kepler_position(k, t, s.pos, nullptr);
    ge_kepler_position(k, ge_epoch_add_secs(t, -2.0 * H), m2, nullptr);
    ge_kepler_position(k, ge_epoch_add_secs(t, -H), m1, nullptr);
    ge_kepler_position(k, ge_epoch_add_secs(t, H), p1, nullptr);
    ge_kepler_position(k, ge_epoch_add_secs(t, 2.0 * H), p2, nullptr);
    for (int i = 0; i < 3; i++) s.vel[i] = (m2[i] - 8.0 * m1[i] + 8.0 * p1[i] - p2[i]) / (12.0 * H);
    double rel = -2.0 * (s.pos[0] * s.vel[0] + s.pos[1] * s.vel[1] + s.pos[2] * s.vel[2]) / (GC_C * GC_C);
    double dt = ge_fold_week(ge_epoch_diff(t, k->toc));
    s.var = k->sat.sys == GC_GALILEO ? ge_sisa_variance(k->ura_index) : ge_ura_variance(k->ura_index);
    s.clk = ge_kepler_clock(k, t) + rel;
    s.clk_drift = k->af1 + 2.0 * k->af2 * dt;
    s.iode = k->iode;
    return s;
}

static void glo_deriv(const double x[6], const double acc[3], double out[6])
{
    double r2 = x[0] * x[0] + x[1] * x[1] + x[2] * x[2];
    double r = sqrt(r2);
    double r3 = r2 * r;
    double a = 1.5 * GE_J2_GLO * GE_MU_GLO * GE_RE_GLO * GE_RE_GLO / (r2 * r3);
    double b = 5.0 * x[2] * x[2] / r2;
    double c = -GE_MU_GLO / r3 - a * (1.0 - b);
    double w = GE_OMEGA_E_BDS;
    out[0] = x[3];
    out[1] = x[4];
    out[2] = x[5];
    out[3] = (c + w * w) * x[0] + 2.0 * w * x[4] + acc[0];
    out[4] = (c + w * w) * x[1] - 2.0 * w * x[3] + acc[1];
    out[5] = (c - 2.0 * a) * x[2] + acc[2];
}

static void rk4(double x[6], const double acc[3], double h)
{
    double k1[6], k2[6], k3[6], k4[6], x2[6];
    glo_deriv(x, acc, k1);
    for (int i = 0; i < 6; i++) x2[i] = x[i] + k1[i] * h / 2.0;
    glo_deriv(x2, acc, k2);
    for (int i = 0; i < 6; i++) x2[i] = x[i] + k2[i] * h / 2.0;
    glo_deriv(x2, acc, k3);
    for (int i = 0; i < 6; i++) x2[i] = x[i] + k3[i] * h;
    glo_deriv(x2, acc, k4);
    for (int i = 0; i < 6; i++) x[i] += (k1[i] + 2.0 * k2[i] + 2.0 * k3[i] + k4[i]) * h / 6.0;
}

void ge_glo_integrate(const ge_glo_eph *g, ge_epoch t, double x[6])
{
    for (int i = 0; i < 3; i++) {
        x[i] = g->pos[i];
        x[3 + i] = g->vel[i];
    }
    double dt = ge_epoch_diff(t, g->toe);
    if (fabs(dt) > GE_GLO_MAX_SPAN) {
        for (int i = 0; i < 6; i++) x[i] = NAN;
        return;
    }
    double step = copysign(GE_GLO_STEP, dt);
    while (fabs(dt) > 1e-9) {
        double h = fabs(dt) > GE_GLO_STEP ? step : dt;
        rk4(x, g->acc, h);
        dt -= h;
    }
}

double ge_glo_clock(const ge_glo_eph *g, ge_epoch t)
{
    double dt = ge_epoch_diff(t, g->toe);
    return -g->taun + g->gamn * dt;
}

ge_sat_state ge_glo_state(const ge_glo_eph *g, ge_epoch t)
{
    double x[6];
    ge_glo_integrate(g, t, x);
    ge_sat_state s;
    for (int i = 0; i < 3; i++) {
        s.pos[i] = x[i];
        s.vel[i] = x[3 + i];
    }
    s.clk = ge_glo_clock(g, t);
    s.clk_drift = g->gamn;
    s.var = 5.0 * 5.0;
    s.iode = g->iode;
    return s;
}

gc_sat ge_eph_sat(const ge_ephemeris *e) { return e->glonass ? e->g.sat : e->k.sat; }
ge_epoch ge_eph_toe(const ge_ephemeris *e) { return e->glonass ? e->g.toe : e->k.toe; }
uint32_t ge_eph_iode(const ge_ephemeris *e) { return e->glonass ? e->g.iode : e->k.iode; }
bool ge_eph_healthy(const ge_ephemeris *e) { return e->glonass ? e->g.healthy : e->k.healthy; }
ge_eph_source ge_eph_source_of(const ge_ephemeris *e) { return e->glonass ? GE_SRC_GLONASS : e->k.source; }

double ge_eph_max_age(const ge_ephemeris *e)
{
    if (e->glonass) return 1800.0;
    return e->k.sat.sys == GC_BEIDOU ? 21600.0 : 7200.0;
}

ge_sat_state ge_eph_state(const ge_ephemeris *e, ge_epoch t)
{
    return e->glonass ? ge_glo_state(&e->g, t) : ge_kepler_state(&e->k, t);
}

double ge_eph_clock(const ge_ephemeris *e, ge_epoch t)
{
    return e->glonass ? ge_glo_clock(&e->g, t) : ge_kepler_clock(&e->k, t);
}

static bool ep_eq(ge_epoch a, ge_epoch b) { return a.sec == b.sec && a.frac == b.frac; }
static bool sat_eq(gc_sat a, gc_sat b) { return a.sys == b.sys && a.prn == b.prn; }

bool ge_eph_eq(const ge_ephemeris *a, const ge_ephemeris *b)
{
    if (a->glonass != b->glonass) return false;
    if (a->glonass) {
        const ge_glo_eph *x = &a->g, *y = &b->g;
        bool v = sat_eq(x->sat, y->sat) && x->channel == y->channel && x->iode == y->iode && ep_eq(x->toe, y->toe);
        for (int i = 0; i < 3; i++) v = v && x->pos[i] == y->pos[i];
        for (int i = 0; i < 3; i++) v = v && x->vel[i] == y->vel[i];
        for (int i = 0; i < 3; i++) v = v && x->acc[i] == y->acc[i];
        return v && x->taun == y->taun && x->gamn == y->gamn && x->dtaun == y->dtaun && x->age_days == y->age_days &&
               x->healthy == y->healthy;
    }
    const ge_kepler_eph *x = &a->k, *y = &b->k;
    return sat_eq(x->sat, y->sat) && x->source == y->source && x->iode == y->iode && x->iodc == y->iodc &&
           ep_eq(x->toe, y->toe) && ep_eq(x->toc, y->toc) && x->sqrt_a == y->sqrt_a && x->e == y->e && x->i0 == y->i0 &&
           x->omega0 == y->omega0 && x->omega == y->omega && x->m0 == y->m0 && x->delta_n == y->delta_n &&
           x->omega_dot == y->omega_dot && x->idot == y->idot && x->cuc == y->cuc && x->cus == y->cus &&
           x->crc == y->crc && x->crs == y->crs && x->cic == y->cic && x->cis == y->cis && x->af0 == y->af0 &&
           x->af1 == y->af1 && x->af2 == y->af2 && x->tgd[0] == y->tgd[0] && x->tgd[1] == y->tgd[1] &&
           x->ura_index == y->ura_index && x->health == y->health && x->healthy == y->healthy;
}

int64_t ge_eph_resolve_week(int64_t raw, uint32_t bits, ge_epoch near)
{
    int64_t m = (int64_t)((uint64_t)1 << (bits & 63));
    int64_t near_week;
    ge_epoch_to_gps(near, &near_week, nullptr);
    int64_t w = gc_wrap_sub(near_week, gc_rem_euclid(gc_wrap_sub(near_week, raw), m));
    if (gc_wrap_sub(near_week, w) > m / 2) w = gc_wrap_add(w, m);
    return w;
}

/* ---- NavStore ------------------------------------------------------------------------------- */
#define PLANCHER_PURGE 12

void ge_nav_store_default(ge_nav_store *s)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->gal_prefer_inav = false;
    s->retention_s = GE_RETENTION_FLUX_S;
}

void ge_nav_store_new(ge_nav_store *s)
{
    if (!s) return;
    ge_nav_store_default(s);
    s->gal_prefer_inav = true;
}

void ge_nav_store_unbounded(ge_nav_store *s)
{
    if (!s) return;
    ge_nav_store_new(s);
    s->retention_s = INFINITY;
}

void ge_nav_store_free(ge_nav_store *s)
{
    if (!s) return;
    for (size_t k = 0; k < s->n_lists; k++) free(s->lists[k].list);
    free(s->lists);
    s->lists = nullptr;
    s->n_lists = s->cap_lists = 0;
}

static ge_nav_list *find_list(const ge_nav_store *s, gc_sat sat, ge_eph_source src)
{
    for (size_t k = 0; k < s->n_lists; k++)
        if (sat_eq(s->lists[k].sat, sat) && s->lists[k].src == src) return &s->lists[k];
    return nullptr;
}

int ge_nav_store_insert(ge_nav_store *s, const ge_ephemeris *eph, bool *added)
{
    if (added) *added = false;
    if (!s || !eph) return GC_ERR_NULL;
    ge_epoch toe = ge_eph_toe(eph);
    if (!isfinite(toe.frac)) return GC_OK;
    gc_sat sat = ge_eph_sat(eph);
    ge_eph_source src = ge_eph_source_of(eph);
    ge_nav_list *l = find_list(s, sat, src);
    if (!l) {
        if (s->n_lists == s->cap_lists) {
            size_t nc = s->cap_lists ? s->cap_lists * 2 : 16;
            ge_nav_list *q = realloc(s->lists, nc * sizeof *q);
            if (!q) return GC_ERR_NOMEM;
            s->lists = q;
            s->cap_lists = nc;
        }
        l = &s->lists[s->n_lists++];
        *l = (ge_nav_list){sat, src, nullptr, 0, 0};
    }
    for (size_t k = 0; k < l->n; k++) {
        ge_ephemeris *old = &l->list[k];
        if (ep_eq(ge_eph_toe(old), toe) && ge_eph_iode(old) == ge_eph_iode(eph)) {
            if (ge_eph_eq(old, eph)) return GC_OK;
            *old = *eph;
            if (added) *added = true;
            return GC_OK;
        }
    }
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 8;
        ge_ephemeris *q = realloc(l->list, nc * sizeof *q);
        if (!q) return GC_ERR_NOMEM;
        l->list = q;
        l->cap = nc;
    }
    l->list[l->n++] = *eph;
    /* tri stable par toe (diff total_cmp 0) */
    for (size_t k = 1; k < l->n; k++) {
        ge_ephemeris v = l->list[k];
        size_t j = k;
        while (j > 0 && gc_total_cmp(ge_epoch_diff(ge_eph_toe(&l->list[j - 1]), ge_eph_toe(&v)), 0.0) > 0) {
            l->list[j] = l->list[j - 1];
            j--;
        }
        l->list[j] = v;
    }
    if (isfinite(s->retention_s)) {
        ge_epoch limite = ge_epoch_add_secs(ge_eph_toe(&l->list[l->n - 1]), -s->retention_s);
        size_t drop = 0;
        while (l->n - drop > PLANCHER_PURGE && ge_epoch_diff(ge_eph_toe(&l->list[drop]), limite) < 0.0) drop++;
        if (drop) {
            memmove(l->list, l->list + drop, (l->n - drop) * sizeof *l->list);
            l->n -= drop;
        }
    }
    if (added) *added = true;
    return GC_OK;
}

int ge_nav_store_merge(ge_nav_store *s, const ge_nav_store *other)
{
    if (!s || !other) return GC_ERR_NULL;
    s->retention_s = fmax(s->retention_s, other->retention_s);
    for (size_t k = 0; k < other->n_lists; k++)
        for (size_t j = 0; j < other->lists[k].n; j++) {
            bool a;
            int rc = ge_nav_store_insert(s, &other->lists[k].list[j], &a);
            if (rc) return rc;
        }
    return GC_OK;
}

size_t ge_nav_store_len(const ge_nav_store *s)
{
    size_t n = 0;
    if (s)
        for (size_t k = 0; k < s->n_lists; k++) n += s->lists[k].n;
    return n;
}

size_t ge_nav_store_sats(const ge_nav_store *s, gc_sat *out, size_t cap, size_t *total)
{
    size_t n = 0;
    gc_sat *tmp = nullptr;
    if (s && s->n_lists) tmp = malloc(s->n_lists * sizeof *tmp);
    if (tmp) {
        for (size_t k = 0; k < s->n_lists; k++) {
            gc_sat v = s->lists[k].sat;
            size_t j = n;
            bool dup = false;
            for (size_t q = 0; q < n; q++) dup = dup || sat_eq(tmp[q], v);
            if (dup) continue;
            while (j > 0 && gc_sat_cmp(tmp[j - 1], v) > 0) {
                tmp[j] = tmp[j - 1];
                j--;
            }
            tmp[j] = v;
            n++;
        }
    }
    size_t w = n < cap ? n : cap;
    if (out && w) memcpy(out, tmp, w * sizeof *out);
    free(tmp);
    if (total) *total = n;
    return out ? w : 0;
}

/* Ordre des sources d'un satellite (`source_order` / `candidates`). */
static size_t sources(const ge_nav_store *s, gc_sat sat, ge_eph_source out[2])
{
    switch (sat.sys) {
    case GC_GALILEO:
        out[0] = s->gal_prefer_inav ? GE_SRC_GAL_INAV : GE_SRC_GAL_FNAV;
        out[1] = s->gal_prefer_inav ? GE_SRC_GAL_FNAV : GE_SRC_GAL_INAV;
        return 2;
    case GC_GPS: out[0] = GE_SRC_GPS_LNAV; return 1;
    case GC_BEIDOU: out[0] = GE_SRC_BDS_D1D2; return 1;
    case GC_QZSS: out[0] = GE_SRC_QZSS_LNAV; return 1;
    case GC_GLONASS: out[0] = GE_SRC_GLONASS; return 1;
    default: return 0;
    }
}

const ge_ephemeris *ge_nav_store_all(const ge_nav_store *s, gc_sat sat, size_t k)
{
    if (!s) return nullptr;
    ge_eph_source src[2];
    size_t ns = sources(s, sat, src);
    for (size_t i = 0; i < ns; i++) {
        const ge_nav_list *l = find_list(s, sat, src[i]);
        if (!l) continue;
        if (k < l->n) return &l->list[k];
        k -= l->n;
    }
    return nullptr;
}

const ge_ephemeris *ge_nav_store_select(const ge_nav_store *s, gc_sat sat, ge_epoch t)
{
    if (!s) return nullptr;
    ge_eph_source src[2];
    size_t ns = sources(s, sat, src);
    const ge_ephemeris *best = nullptr;
    double best_score = 0.0;
    for (size_t rank = 0; rank < ns; rank++) {
        const ge_nav_list *l = find_list(s, sat, src[rank]);
        if (!l) continue;
        for (size_t k = 0; k < l->n; k++) {
            const ge_ephemeris *e = &l->list[k];
            if (!ge_eph_healthy(e)) continue;
            double age = fabs(ge_epoch_diff(t, ge_eph_toe(e)));
            if (age > ge_eph_max_age(e)) continue;
            double score = age + (double)rank * 1e6;
            if (!best || score < best_score) {
                best = e;
                best_score = score;
            }
        }
    }
    return best;
}

const ge_ephemeris *ge_nav_store_select_iode(const ge_nav_store *s, gc_sat sat, uint32_t iode, ge_epoch t)
{
    if (!s) return nullptr;
    const ge_ephemeris *best = nullptr;
    for (size_t k = 0;; k++) {
        const ge_ephemeris *e = ge_nav_store_all(s, sat, k);
        if (!e) break;
        if (ge_eph_iode(e) != iode || !ge_eph_healthy(e)) continue;
        if (fabs(ge_epoch_diff(t, ge_eph_toe(e))) > 1.5 * ge_eph_max_age(e)) continue;
        if (!best || fabs(ge_epoch_diff(t, ge_eph_toe(e))) < fabs(ge_epoch_diff(t, ge_eph_toe(best)))) best = e;
    }
    return best;
}

int ge_nav_store_glo_channel(const ge_nav_store *s, gc_sat sat, int8_t *out)
{
    if (!s || !out) return GC_ERR_NULL;
    const ge_nav_list *l = find_list(s, sat, GE_SRC_GLONASS);
    if (!l || l->n == 0) return GC_NONE;
    const ge_ephemeris *e = &l->list[l->n - 1];
    if (!e->glonass) return GC_NONE;
    *out = e->g.channel;
    return GC_OK;
}
