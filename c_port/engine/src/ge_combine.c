/* Combinaison de flux SSR : port de crates/gnss-engine/src/combine.rs. */
#include "gnss_engine/ge_combine.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_rs.h"
#include "ge_rsx.h"
#include "gnss_engine/ge_models.h"

void ge_combine_config_default(ge_combine_config *c)
{
    if (!c) return;
    *c = (ge_combine_config){0};
    c->max_clock_dev_m = 0.3;
    c->max_orbit_dev_m = 0.5;
    c->min_providers = 1;
    c->update_interval_s = 5.0;
}

void ge_combine_result_free(ge_combine_result *r)
{
    if (!r) return;
    free(r->sats);
    for (size_t i = 0; i < r->n_providers; i++) {
        free(r->providers[i].name.s);
        free(r->providers[i].clock_offset_m);
    }
    free(r->providers);
    memset(r, 0, sizeof *r);
}

void ge_corrections_from_state(const ge_sat_state *brdc, const ge_sat_state *precise, double d[3], double *dc)
{
    double ea[3], ec[3], er[3], c[3], dd[3];
    ge_unit(brdc->vel, ea);
    ge_cross(brdc->pos, brdc->vel, c);
    ge_unit(c, ec);
    ge_cross(ea, ec, er);
    ge_sub(brdc->pos, precise->pos, dd);
    double r[3] = {ge_dot(er, dd), ge_dot(ea, dd), ge_dot(ec, dd)};
    double cc = (precise->clk - brdc->clk) * GC_C;
    memcpy(d, r, sizeof r);
    *dc = cc;
}

static int cmp_total(const void *a, const void *b) { return gc_total_cmp(*(const double *)a, *(const double *)b); }

static bool sat_eq(gc_sat a, gc_sat b) { return a.sys == b.sys && a.prn == b.prn; }

static int cmp_sat(const void *a, const void *b) { return gc_sat_cmp(*(const gc_sat *)a, *(const gc_sat *)b); }

typedef struct {
    bool has;
    ge_sat_state st;
} opt_state;

typedef struct {
    size_t pi;
    double pos[3];
    double clk;
    double w;
} member_t;

int ge_combine(ge_epoch t, const ge_nav_store *nav, const ge_provider_input *in, size_t np,
               const ge_combine_config *cfg, ge_combine_result *out)
{
    if (!nav || !cfg || !out || (np && !in)) return GC_ERR_NULL;
    for (size_t p = 0; p < np; p++)
        if (!in[p].store) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    out->t = t;
    int rc = GC_ERR_NOMEM;
    /* 1. Satellites (triés, sans doublon) et états absolus. */
    size_t ns = 0, cap = 0;
    for (size_t p = 0; p < np; p++) cap += in[p].store->n_sats;
    gc_sat *sats = malloc((cap + 1) * sizeof *sats);
    opt_state *st = nullptr, *st2 = nullptr;
    double *off = nullptr, *resid = nullptr, *mean = nullptr;
    bool *has_off = nullptr, *has_mean = nullptr;
    size_t *n_resid = nullptr, *used = nullptr, *rejected = nullptr;
    member_t *mem = nullptr, *obs = nullptr;
    double *devs = nullptr;
    if (!sats) goto done;
    for (size_t p = 0; p < np; p++)
        for (size_t k = 0; k < in[p].store->n_sats; k++) {
            gc_sat s = in[p].store->sats[k].sat;
            bool dup = false;
            for (size_t j = 0; j < ns && !dup; j++) dup = sat_eq(sats[j], s);
            if (!dup) sats[ns++] = s;
        }
    qsort(sats, ns, sizeof *sats, cmp_sat);
    size_t cells = np * ns + 1;
    st = calloc(cells, sizeof *st);
    st2 = calloc(cells, sizeof *st2);
    off = calloc(np * 7 + 1, sizeof *off);
    has_off = calloc(np * 7 + 1, sizeof *has_off);
    mean = calloc(ns + 1, sizeof *mean);
    has_mean = calloc(ns + 1, sizeof *has_mean);
    resid = calloc(cells * 4, sizeof *resid);
    n_resid = calloc(np + 1, sizeof *n_resid);
    used = calloc(np + 1, sizeof *used);
    rejected = calloc(np + 1, sizeof *rejected);
    mem = calloc(np + 1, sizeof *mem);
    obs = calloc(np + 1, sizeof *obs);
    devs = calloc(ns + 1, sizeof *devs);
    if (!st || !st2 || !off || !has_off || !mean || !has_mean || !resid || !n_resid || !used || !rejected || !mem ||
        !obs || !devs)
        goto done;
    ge_epoch t2 = ge_epoch_add_secs(t, GE_RATE_DT);
    for (size_t p = 0; p < np; p++)
        for (size_t k = 0; k < ns; k++) {
            ge_sat_state a, b;
            if (ge_ssr_precise_state(in[p].store, nav, sats[k], t, &a) == GC_OK &&
                ge_ssr_precise_state(in[p].store, nav, sats[k], t2, &b) == GC_OK) {
                st[p * ns + k] = (opt_state){true, a};
                st2[p * ns + k] = (opt_state){true, b};
            }
        }
    /* Constellations présentes, triées. */
    bool sys_present[7] = {false};
    for (size_t k = 0; k < ns; k++)
        if (sats[k].sys >= 0 && sats[k].sys < 7) sys_present[sats[k].sys] = true;
#define OFF(p, s) off[(p) * 7 + (size_t)(s)]
#define HOFF(p, s) has_off[(p) * 7 + (size_t)(s)]
    /* 2. Alignement des datums d'horloge. */
    for (int pass = 0; pass < 3; pass++) {
        for (size_t k = 0; k < ns; k++) {
            double sum = 0.0, wsum = 0.0;
            for (size_t p = 0; p < np; p++) {
                const opt_state *o = &st[p * ns + k];
                if (!o->has) continue;
                double of = HOFF(p, sats[k].sys) ? OFF(p, sats[k].sys) : 0.0;
                sum += in[p].weight * (o->st.clk * GC_C - of);
                wsum += in[p].weight;
            }
            has_mean[k] = wsum > 0.0;
            if (has_mean[k]) mean[k] = sum / wsum;
        }
        for (int sy = 0; sy < 7; sy++) {
            if (!sys_present[sy]) continue;
            for (size_t p = 0; p < np; p++) {
                double of = HOFF(p, sy) ? OFF(p, sy) : 0.0;
                size_t nd = 0;
                for (size_t k = 0; k < ns; k++) {
                    if ((int)sats[k].sys != sy) continue;
                    const opt_state *o = &st[p * ns + k];
                    if (!o->has || !has_mean[k]) continue;
                    devs[nd++] = o->st.clk * GC_C - of - mean[k];
                }
                if (nd) {
                    qsort(devs, nd, sizeof *devs, cmp_total);
                    if (!HOFF(p, sy)) {
                        HOFF(p, sy) = true;
                        OFF(p, sy) = 0.0;
                    }
                    OFF(p, sy) += devs[nd / 2];
                }
            }
        }
        for (int sy = 0; sy < 7; sy++) {
            if (!sys_present[sy]) continue;
            double sum = 0.0, wsum = 0.0;
            for (size_t p = 0; p < np; p++)
                if (HOFF(p, sy)) {
                    sum += in[p].weight * OFF(p, sy);
                    wsum += in[p].weight;
                }
            if (wsum > 0.0) {
                double m = sum / wsum;
                for (size_t p = 0; p < np; p++)
                    if (HOFF(p, sy)) OFF(p, sy) -= m;
            }
        }
    }
    /* 3. Moyenne pondérée robuste par satellite. */
    out->sats = calloc(ns + 1, sizeof *out->sats);
    if (!out->sats) goto done;
    size_t min_p = cfg->min_providers > 1 ? cfg->min_providers : 1;
    for (size_t k = 0; k < ns; k++) {
        gc_sat s = sats[k];
        size_t nm = 0, no = 0;
        for (size_t p = 0; p < np; p++) {
            const opt_state *o = &st[p * ns + k];
            if (!o->has) continue;
            double of = HOFF(p, s.sys) ? OFF(p, s.sys) : 0.0;
            member_t m = {p, {o->st.pos[0], o->st.pos[1], o->st.pos[2]}, o->st.clk * GC_C - of, in[p].weight};
            if (m.w > 0.0)
                mem[nm++] = m;
            else
                obs[no++] = m;
        }
        if (nm < min_p) continue;
        for (;;) {
            double wsum = -0.0;
            for (size_t i = 0; i < nm; i++) wsum += mem[i].w;
            double mp[3] = {0.0, 0.0, 0.0}, t3[3];
            for (size_t i = 0; i < nm; i++) {
                ge_scale(mem[i].pos, mem[i].w / wsum, t3);
                ge_add(mp, t3, mp);
            }
            double mc = -0.0;
            for (size_t i = 0; i < nm; i++) mc += mem[i].clk * mem[i].w;
            mc /= wsum;
            if (nm < 3) break;
            size_t wi = 0;
            double wv = 0.0;
            for (size_t i = 0; i < nm; i++) {
                double d[3];
                ge_sub(mem[i].pos, mp, d);
                double v = fmax(ge_norm(d) / cfg->max_orbit_dev_m, fabs(mem[i].clk - mc) / cfg->max_clock_dev_m);
                if (i == 0 || gc_total_cmp(v, wv) >= 0) {
                    wi = i;
                    wv = v;
                }
            }
            if (wv > 1.0) {
                rejected[mem[wi].pi]++;
                memmove(&mem[wi], &mem[wi + 1], (nm - wi - 1) * sizeof *mem);
                nm--;
            } else {
                break;
            }
        }
        double wsum = -0.0;
        for (size_t i = 0; i < nm; i++) wsum += mem[i].w;
        double pos[3] = {0.0, 0.0, 0.0}, t3[3];
        for (size_t i = 0; i < nm; i++) {
            ge_scale(mem[i].pos, mem[i].w / wsum, t3);
            ge_add(pos, t3, pos);
        }
        double clk_m = -0.0;
        for (size_t i = 0; i < nm; i++) clk_m += mem[i].clk * mem[i].w;
        clk_m /= wsum;
        double pos2[3] = {0.0, 0.0, 0.0}, clk2 = 0.0;
        for (size_t i = 0; i < nm; i++) {
            const opt_state *o = &st2[mem[i].pi * ns + k];
            if (!o->has) continue;
            double of = HOFF(mem[i].pi, s.sys) ? OFF(mem[i].pi, s.sys) : 0.0;
            ge_scale(o->st.pos, mem[i].w / wsum, t3);
            ge_add(pos2, t3, pos2);
            clk2 += (o->st.clk * GC_C - of) * mem[i].w / wsum;
        }
        double so = 0.0, sc = 0.0;
        for (size_t i = 0; i < nm; i++) {
            double d[3];
            ge_sub(mem[i].pos, pos, d);
            so = fmax(so, ge_norm(d));
        }
        for (size_t i = 0; i < nm; i++) sc = fmax(sc, fabs(mem[i].clk - clk_m));
        double vel[3] = {0.0, 0.0, 0.0};
        if (nm) {
            const opt_state *o = &st[mem[0].pi * ns + k];
            if (o->has) memcpy(vel, o->st.vel, sizeof vel);
        }
        double ea[3], ec[3], er[3], c[3];
        ge_unit(vel, ea);
        ge_cross(pos, vel, c);
        ge_unit(c, ec);
        ge_cross(ea, ec, er);
        for (size_t i = 0; i < nm; i++) used[mem[i].pi]++;
        for (size_t i = 0; i < nm + no; i++) {
            const member_t *m = i < nm ? &mem[i] : &obs[i - nm];
            double d[3];
            ge_sub(m->pos, pos, d);
            double *r = &resid[(m->pi * ns + n_resid[m->pi]) * 4];
            r[0] = ge_dot(er, d);
            r[1] = ge_dot(ea, d);
            r[2] = ge_dot(ec, d);
            r[3] = m->clk - clk_m;
            n_resid[m->pi]++;
        }
        const ge_ephemeris *e = ge_nav_store_select(nav, s, t);
        ge_combined_sat *cs = &out->sats[out->n_sats++];
        cs->sat = s;
        memcpy(cs->pos, pos, sizeof pos);
        cs->clk = clk_m / GC_C;
        memcpy(cs->pos2, pos2, sizeof pos2);
        cs->clk2 = clk2 / GC_C;
        cs->n_providers = nm;
        cs->spread_orbit = so;
        cs->spread_clock = sc;
        cs->iode = e ? ge_eph_iode(e) : 0;
    }
    out->providers = calloc(np + 1, sizeof *out->providers);
    if (!out->providers) goto done;
    for (size_t p = 0; p < np; p++) {
        ge_provider_stat *ps = &out->providers[p];
        out->n_providers = p + 1;
        if (in[p].name_len) {
            ps->name.s = malloc(in[p].name_len + 1);
            if (!ps->name.s) goto done;
            memcpy(ps->name.s, in[p].name, in[p].name_len);
            ps->name.s[in[p].name_len] = 0;
            ps->name.len = in[p].name_len;
        }
        size_t nr = n_resid[p];
        if (nr)
            for (int k = 0; k < 4; k++) {
                double s = -0.0;
                for (size_t i = 0; i < nr; i++) {
                    double x = resid[(p * ns + i) * 4 + k];
                    s += x * x;
                }
                ps->rms[k] = sqrt(s / (double)nr);
            }
        for (size_t k = 0; k < ns; k++)
            if (st[p * ns + k].has) ps->n_sats++;
        ps->n_used = used[p];
        ps->n_rejected = rejected[p];
        ps->n_compared = nr;
        ps->clock_offset_m = calloc(8, sizeof *ps->clock_offset_m);
        if (!ps->clock_offset_m) goto done;
        for (int sy = 0; sy < 7; sy++)
            if (sys_present[sy] && HOFF(p, sy))
                ps->clock_offset_m[ps->n_clock_offset++] = (ge_sys_value){(gc_constellation)sy, OFF(p, sy)};
    }
#undef OFF
#undef HOFF
    rc = GC_OK;
done:
    free(sats);
    free(st);
    free(st2);
    free(off);
    free(has_off);
    free(mean);
    free(has_mean);
    free(resid);
    free(n_resid);
    free(used);
    free(rejected);
    free(mem);
    free(obs);
    free(devs);
    if (rc != GC_OK) ge_combine_result_free(out);
    return rc;
}

/* ---- Corrections relatives à l'éphéméride de référence -------------------------------------- */
static double glonass_relativity_m(gc_sat sat, const ge_sat_state *brdc)
{
    if (sat.sys == GC_GLONASS) return 2.0 * ge_dot(brdc->pos, brdc->vel) / GC_C;
    return 0.0;
}

static void rates(const ge_ephemeris *eph, ge_epoch t, const ge_combined_sat *s, const double d[3], double dc,
                  double dot[3], double *c1)
{
    ge_sat_state brdc2 = ge_eph_state(eph, ge_epoch_add_secs(t, GE_RATE_DT));
    ge_sat_state p2 = brdc2;
    memcpy(p2.pos, s->pos2, sizeof p2.pos);
    p2.clk = s->clk2;
    p2.var = 0.0;
    p2.iode = s->iode;
    double d2[3], dc2;
    ge_corrections_from_state(&brdc2, &p2, d2, &dc2);
    dc2 += glonass_relativity_m(s->sat, &brdc2);
    for (int k = 0; k < 3; k++) dot[k] = (d2[k] - d[k]) / GE_RATE_DT;
    *c1 = (dc2 - dc) / GE_RATE_DT;
}

static void precise_of(const ge_sat_state *brdc, const ge_combined_sat *s, ge_sat_state *p)
{
    *p = *brdc;
    memcpy(p->pos, s->pos, sizeof p->pos);
    p->clk = s->clk;
    p->var = 0.0;
    p->iode = s->iode;
}

int ge_combine_result_to_store(const ge_combine_result *r, const ge_nav_store *nav, const ge_combine_config *cfg,
                               ge_ssr_store *out)
{
    if (!r || !nav || !cfg || !out) return GC_ERR_NULL;
    ge_ssr_store_init(out, nullptr);
    ge_ssr_stamp stamp = {r->t, r->t, cfg->update_interval_s, 0, r->t, 0, 0, false};
    for (size_t i = 0; i < r->n_sats; i++) {
        const ge_combined_sat *s = &r->sats[i];
        const ge_ephemeris *eph = ge_nav_store_select_iode(nav, s->sat, s->iode, r->t);
        if (!eph) continue;
        ge_sat_state brdc = ge_eph_state(eph, r->t), precise;
        precise_of(&brdc, s, &precise);
        double d[3], dc, dot[3], c1;
        ge_corrections_from_state(&brdc, &precise, d, &dc);
        rates(eph, r->t, s, d, dc, dot, &c1);
        ge_ssr_sat *e = ge_ssr_store_entry(out, s->sat);
        if (!e) {
            ge_ssr_store_free(out);
            return GC_ERR_NOMEM;
        }
        e->orbit.has = true;
        e->orbit.s = stamp;
        e->orbit.v = (gc_orbit_corr){s->sat.prn, s->iode, false, 0, d[0], d[1], d[2], dot[0], dot[1], dot[2]};
        e->clock.has = true;
        e->clock.s = stamp;
        e->clock.v = (gc_clock_corr){s->sat.prn, dc, c1, 0.0};
    }
    return GC_OK;
}

/* ---- Biais ---------------------------------------------------------------------------------- */
void ge_code_biases_free(ge_code_biases *c)
{
    if (!c) return;
    free(c->v);
    c->v = nullptr;
    c->n = 0;
}

void ge_phase_entries_free(ge_phase_entries *p)
{
    if (!p) return;
    for (size_t i = 0; i < p->n; i++) free(p->v[i].e.biases);
    free(p->v);
    p->v = nullptr;
    p->n = 0;
}

typedef struct {
    gc_sat sat;
    gc_signal sig;
    size_t ord;
    double v, w;
} cb_t;

static int cmp_key(gc_sat a, gc_signal as, gc_sat b, gc_signal bs)
{
    int c = gc_sat_cmp(a, b);
    return c ? c : gc_signal_cmp(as, bs);
}

static int cmp_cb(const void *pa, const void *pb)
{
    const cb_t *a = pa, *b = pb;
    int c = cmp_key(a->sat, a->sig, b->sat, b->sig);
    if (c) return c;
    return a->ord < b->ord ? -1 : a->ord > b->ord;
}

typedef struct {
    gc_signal sig;
    gc_phase_bias b;
} pbv_t;

static int cmp_pbv(const void *pa, const void *pb)
{
    const pbv_t *a = pa, *b = pb;
    return gc_signal_cmp(a->sig, b->sig);
}

int ge_combine_biases(ge_epoch t, const ge_provider_input *in, size_t np, const ge_combine_config *cfg,
                      double max_dev_m, ge_code_biases *code, ge_phase_entries *phase)
{
    if (!cfg || !code || !phase || (np && !in)) return GC_ERR_NULL;
    for (size_t p = 0; p < np; p++)
        if (!in[p].store) return GC_ERR_NULL;
    memset(code, 0, sizeof *code);
    memset(phase, 0, sizeof *phase);
    size_t total = 0;
    for (size_t p = 0; p < np; p++)
        for (size_t k = 0; k < in[p].store->n_sats; k++) total += in[p].store->sats[k].n_code_bias;
    cb_t *acc = malloc((total + 1) * sizeof *acc);
    code->v = malloc((total + 1) * sizeof *code->v);
    if (!acc || !code->v) goto nomem;
    size_t na = 0;
    for (size_t p = 0; p < np; p++) {
        const ge_ssr_store *s = in[p].store;
        for (size_t k = 0; k < s->n_sats; k++)
            for (size_t j = 0; j < s->sats[k].n_code_bias; j++) {
                const ge_timed_code_bias *b = &s->sats[k].code_bias[j];
                if (in[p].weight > 0.0 && fabs(ge_epoch_diff(t, b->s.epoch)) <= s->opts.max_age_bias_s) {
                    acc[na] = (cb_t){s->sats[k].sat, b->sig, na, b->v, in[p].weight};
                    na++;
                }
            }
    }
    qsort(acc, na, sizeof *acc, cmp_cb);
    for (size_t a = 0; a < na;) {
        size_t b = a + 1;
        while (b < na && cmp_key(acc[a].sat, acc[a].sig, acc[b].sat, acc[b].sig) == 0) b++;
        size_t n = b - a;
        cb_t *v = &acc[a];
        for (;;) {
            double w = -0.0, m = -0.0;
            for (size_t i = 0; i < n; i++) w += v[i].w;
            for (size_t i = 0; i < n; i++) m += v[i].v * v[i].w;
            m /= w;
            if (n < 3) {
                code->v[code->n++] = (ge_code_bias_value){v[0].sat, v[0].sig, m};
                break;
            }
            size_t wi = 0;
            double wd = 0.0;
            for (size_t i = 0; i < n; i++) {
                double d = fabs(v[i].v - m);
                if (i == 0 || gc_total_cmp(d, wd) >= 0) {
                    wi = i;
                    wd = d;
                }
            }
            if (wd > max_dev_m) {
                memmove(&v[wi], &v[wi + 1], (n - wi - 1) * sizeof *v);
                n--;
            } else {
                code->v[code->n++] = (ge_code_bias_value){v[0].sat, v[0].sig, m};
                break;
            }
        }
        a = b;
    }
    free(acc);
    acc = nullptr;
    if (cfg->has_phase_bias_from && cfg->phase_bias_from < np) {
        const ge_ssr_store *s = in[cfg->phase_bias_from].store;
        size_t *ord = malloc((s->n_sats + 1) * sizeof *ord);
        phase->v = calloc(s->n_sats + 1, sizeof *phase->v);
        if (!ord || !phase->v) {
            free(ord);
            goto nomem;
        }
        for (size_t k = 0; k < s->n_sats; k++) ord[k] = k;
        /* Tri des satellites (clés distinctes). */
        for (size_t i = 1; i < s->n_sats; i++)
            for (size_t j = i; j > 0 && gc_sat_cmp(s->sats[ord[j - 1]].sat, s->sats[ord[j]].sat) > 0; j--) {
                size_t x = ord[j];
                ord[j] = ord[j - 1];
                ord[j - 1] = x;
            }
        for (size_t q = 0; q < s->n_sats; q++) {
            const ge_ssr_sat *e = &s->sats[ord[q]];
            pbv_t *bv = malloc((e->n_phase_bias + 1) * sizeof *bv);
            if (!bv) {
                free(ord);
                goto nomem;
            }
            size_t nb = 0;
            for (size_t j = 0; j < e->n_phase_bias; j++)
                if (fabs(ge_epoch_diff(t, e->phase_bias[j].s.epoch)) <= s->opts.max_age_bias_s)
                    bv[nb++] = (pbv_t){e->phase_bias[j].sig, e->phase_bias[j].v};
            qsort(bv, nb, sizeof *bv, cmp_pbv);
            if (nb) {
                gc_phase_bias *bs = malloc(nb * sizeof *bs);
                if (!bs) {
                    free(bv);
                    free(ord);
                    goto nomem;
                }
                for (size_t j = 0; j < nb; j++) bs[j] = bv[j].b;
                ge_sat_phase_entry *pe = &phase->v[phase->n++];
                pe->sat = e->sat;
                pe->e.prn = e->sat.prn;
                pe->e.yaw_deg = e->yaw.has ? e->yaw.yaw_deg : 0.0;
                pe->e.yaw_rate_deg_s = e->yaw.has ? e->yaw.yaw_rate_deg_s : 0.0;
                pe->e.biases = bs;
                pe->e.n_biases = nb;
            }
            free(bv);
        }
        free(ord);
    }
    return GC_OK;
nomem:
    free(acc);
    ge_code_biases_free(code);
    ge_phase_entries_free(phase);
    return GC_ERR_NOMEM;
}

/* ---- Messages ---------------------------------------------------------------------------------- */
void ge_combine_header(gc_ssr_kind kind, gc_constellation c, ge_epoch t, const ge_combine_config *cfg,
                       uint8_t iod_ssr, gc_ssr_header *out)
{
    double tow;
    ge_epoch_to_gps(t, nullptr, &tow);
    *out = (gc_ssr_header){0};
    out->format.igs = true;
    out->format.version = 1;
    out->kind = kind;
    out->constellation = c;
    out->epoch_s = gc_f64_as_u32(floor(tow));
    out->epoch_is_tod = false;
    out->update_interval = gc_update_interval_index(cfg->update_interval_s);
    out->multiple_message = false;
    out->has_regional_crs = kind == GC_SSR_ORBIT || kind == GC_SSR_ORBIT_CLOCK;
    out->regional_crs = false;
    out->iod_ssr = iod_ssr;
    out->provider_id = cfg->provider_id;
    out->solution_id = cfg->solution_id;
    out->has_dispersive_bias_consistency = kind == GC_SSR_PHASE_BIAS;
    out->dispersive_bias_consistency = false;
    out->has_mw_consistency = kind == GC_SSR_PHASE_BIAS;
    out->mw_consistency = false;
}

void ge_ssr_messages_free(ge_ssr_messages *m)
{
    if (!m) return;
    for (size_t i = 0; i < m->n; i++) gc_ssr_message_free(&m->v[i]);
    free(m->v);
    memset(m, 0, sizeof *m);
}

static bool msgs_push(ge_ssr_messages *m, const gc_ssr_message *msg)
{
    if (m->n == m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 8;
        gc_ssr_message *q = realloc(m->v, nc * sizeof *q);
        if (!q) return false;
        m->v = q;
        m->cap = nc;
    }
    m->v[m->n++] = *msg;
    return true;
}

static size_t item_size(gc_ssr_kind k)
{
    switch (k) {
    case GC_SSR_ORBIT_CLOCK: return sizeof(gc_orbit_clock);
    case GC_SSR_CODE_BIAS: return sizeof(gc_code_bias_entry);
    default: return sizeof(gc_phase_bias_entry);
    }
}

static void body_view(gc_ssr_body *b, gc_ssr_kind kind, const void *items, size_t n)
{
    memset(b, 0, sizeof *b);
    b->kind = kind;
    b->n = n;
    switch (kind) {
    case GC_SSR_ORBIT_CLOCK: b->v.orbit_clock = (gc_orbit_clock *)items; break;
    case GC_SSR_CODE_BIAS: b->v.code_bias = (gc_code_bias_entry *)items; break;
    default: b->v.phase_bias = (gc_phase_bias_entry *)items; break;
    }
}

/* Copie profonde d'un corps (tranche d'éléments). */
static bool body_copy(gc_ssr_body *dst, gc_ssr_kind kind, const void *items, size_t n)
{
    size_t es = item_size(kind);
    void *v = malloc(n * es + 1);
    if (!v) return false;
    memcpy(v, items, n * es);
    body_view(dst, kind, v, n);
    if (kind == GC_SSR_CODE_BIAS) {
        gc_code_bias_entry *e = v;
        for (size_t i = 0; i < n; i++) {
            const gc_code_bias *src = e[i].biases;
            e[i].biases = malloc(e[i].n_biases * sizeof *src + 1);
            if (!e[i].biases) {
                for (size_t j = i; j < n; j++) e[j].biases = nullptr;
                gc_ssr_body_free(dst);
                return false;
            }
            memcpy(e[i].biases, src, e[i].n_biases * sizeof *src);
        }
    } else if (kind == GC_SSR_PHASE_BIAS) {
        gc_phase_bias_entry *e = v;
        for (size_t i = 0; i < n; i++) {
            const gc_phase_bias *src = e[i].biases;
            e[i].biases = malloc(e[i].n_biases * sizeof *src + 1);
            if (!e[i].biases) {
                for (size_t j = i; j < n; j++) e[j].biases = nullptr;
                gc_ssr_body_free(dst);
                return false;
            }
            memcpy(e[i].biases, src, e[i].n_biases * sizeof *src);
        }
    }
    return true;
}

static bool push_split(ge_ssr_messages *out, const gc_ssr_header *h, gc_ssr_kind kind, const void *items,
                       size_t n_items, uint8_t *buf)
{
    size_t first = out->n, start = 0, es = item_size(kind);
    while (start < n_items) {
        size_t n = n_items - start < 63 ? n_items - start : 63;
        for (;;) {
            gc_ssr_message m;
            m.header = *h;
            body_view(&m.body, kind, (const char *)items + start * es, n);
            size_t len = 0;
            gc_ssr_encode_error err;
            int rc = gc_encode_ssr_igs(&m, buf, GC_SSR_MAX_LEN, &len, &err);
            bool fits = rc == GC_ERR_DOMAIN || (rc == GC_OK && len <= GC_MAX_PAYLOAD);
            if (fits || n == 1) break;
            n = ge_div_ceil(n, 2);
        }
        gc_ssr_message m;
        m.header = *h;
        if (!body_copy(&m.body, kind, (const char *)items + start * es, n)) return false;
        if (!msgs_push(out, &m)) {
            gc_ssr_message_free(&m);
            return false;
        }
        start += n;
    }
    size_t last = out->n ? out->n - 1 : 0;
    if (last < first) last = first;
    for (size_t i = first; i < last; i++) out->v[i].header.multiple_message = true;
    return true;
}

typedef struct {
    gc_sat sat;
    gc_signal sig;
    double bias;
} cbs_t;

static int cmp_cbs(const void *pa, const void *pb)
{
    const cbs_t *a = pa, *b = pb;
    return cmp_key(a->sat, a->sig, b->sat, b->sig);
}

/* Un signal sans indice dans la norme IGS SSR n'est pas publié : l'écrire sous un autre indice donnerait son biais à un
 * autre signal. */
static bool publiable(gc_constellation sys, gc_signal sig)
{
    uint8_t ind;
    return gc_igs_signal_indicator(sys, sig, &ind) == GC_OK;
}

int ge_combine_to_messages(const ge_combine_result *res, const ge_nav_store *nav, const ge_code_biases *code,
                           const ge_phase_entries *phase, const ge_combine_config *cfg, uint8_t iod_ssr,
                           ge_ssr_messages *out)
{
    if (!res || !nav || !code || !phase || !cfg || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    uint8_t *buf = malloc(GC_SSR_MAX_LEN);
    gc_orbit_clock *oc = malloc((res->n_sats + 1) * sizeof *oc);
    cbs_t *cb = malloc((code->n + 1) * sizeof *cb);
    gc_code_bias_entry *ce = malloc((code->n + 1) * sizeof *ce);
    gc_code_bias *cbv = malloc((code->n + 1) * sizeof *cbv);
    gc_phase_bias_entry *pe = malloc((phase->n + 1) * sizeof *pe);
    size_t n_phase = 1;
    for (size_t i = 0; i < phase->n; i++) n_phase += phase->v[i].e.n_biases;
    gc_phase_bias *pbv = malloc(n_phase * sizeof *pbv);
    int rc = GC_ERR_NOMEM;
    if (!buf || !oc || !cb || !ce || !cbv || !pe || !pbv) goto done;
    for (int sy = 0; sy < 7; sy++) {
        size_t n = 0;
        for (size_t i = 0; i < res->n_sats; i++) {
            const ge_combined_sat *s = &res->sats[i];
            if ((int)s->sat.sys != sy) continue;
            const ge_ephemeris *eph = ge_nav_store_select_iode(nav, s->sat, s->iode, res->t);
            uint32_t iod[3];
            if (!eph || !ge_ssr_igs_iod(eph, iod)) continue;
            ge_sat_state brdc = ge_eph_state(eph, res->t), precise;
            precise_of(&brdc, s, &precise);
            double d[3], dc, dot[3], c1;
            ge_corrections_from_state(&brdc, &precise, d, &dc);
            dc += glonass_relativity_m(s->sat, &brdc);
            rates(eph, res->t, s, d, dc, dot, &c1);
            /* Le récepteur ne connaît que l'intervalle annoncé, pas la cadence réglée. */
            double half = gc_ssr_reference_offset_s(gc_update_interval_index(cfg->update_interval_s));
            double dd[3] = {d[0] + dot[0] * half, d[1] + dot[1] * half, d[2] + dot[2] * half};
            double dcc = dc + c1 * half;
            oc[n].orbit = (gc_orbit_corr){s->sat.prn, iod[0], false, 0, dd[0], dd[1], dd[2], dot[0], dot[1], dot[2]};
            oc[n].clock = (gc_clock_corr){s->sat.prn, dcc, c1, 0.0};
            n++;
        }
        if (!n) continue;
        gc_ssr_header h;
        ge_combine_header(GC_SSR_ORBIT_CLOCK, (gc_constellation)sy, res->t, cfg, iod_ssr, &h);
        if (!push_split(out, &h, GC_SSR_ORBIT_CLOCK, oc, n, buf)) goto done;
    }
    /* Biais de code : par constellation, par numéro, par signal. */
    for (size_t i = 0; i < code->n; i++) cb[i] = (cbs_t){code->v[i].sat, code->v[i].sig, code->v[i].bias};
    qsort(cb, code->n, sizeof *cb, cmp_cbs);
    for (int sy = 0; sy < 7; sy++) {
        size_t ne = 0, nb = 0;
        for (size_t i = 0; i < code->n; i++) {
            if ((int)cb[i].sat.sys != sy || !publiable(cb[i].sat.sys, cb[i].sig)) continue;
            if (ne == 0 || ce[ne - 1].prn != cb[i].sat.prn) {
                ce[ne].prn = cb[i].sat.prn;
                ce[ne].biases = &cbv[nb];
                ce[ne].n_biases = 0;
                ne++;
            }
            cbv[nb++] = (gc_code_bias){0, true, cb[i].sig, cb[i].bias};
            ce[ne - 1].n_biases++;
        }
        if (!ne) continue;
        gc_ssr_header h;
        ge_combine_header(GC_SSR_CODE_BIAS, (gc_constellation)sy, res->t, cfg, iod_ssr, &h);
        if (!push_split(out, &h, GC_SSR_CODE_BIAS, ce, ne, buf)) goto done;
    }
    for (int sy = 0; sy < 7; sy++) {
        size_t n = 0, nb = 0;
        for (size_t i = 0; i < phase->n; i++) {
            if ((int)phase->v[i].sat.sys != sy) continue;
            const gc_phase_bias_entry *src = &phase->v[i].e;
            size_t debut = nb;
            for (size_t j = 0; j < src->n_biases; j++)
                if (src->biases[j].has_signal && publiable((gc_constellation)sy, src->biases[j].signal))
                    pbv[nb++] = src->biases[j];
            if (nb == debut) continue;
            pe[n] = *src;
            pe[n].biases = &pbv[debut];
            pe[n++].n_biases = nb - debut;
        }
        if (!n) continue;
        gc_ssr_header h;
        ge_combine_header(GC_SSR_PHASE_BIAS, (gc_constellation)sy, res->t, cfg, iod_ssr, &h);
        if (!push_split(out, &h, GC_SSR_PHASE_BIAS, pe, n, buf)) goto done;
    }
    rc = GC_OK;
done:
    free(buf);
    free(oc);
    free(cb);
    free(ce);
    free(cbv);
    free(pe);
    free(pbv);
    if (rc != GC_OK) ge_ssr_messages_free(out);
    return rc;
}
