/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/fluxhist.rs et agents::cn0_by_band (voir st_fluxhist.h). */
#include "station/st_fluxhist.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "st_util.h"

void st_flux_point_free(st_flux_point *p)
{
    free(p->types);
    free(p->sats);
    free(p->cn0);
    memset(p, 0, sizeof *p);
}

void st_flux_chain_init(st_flux_chain *c) { memset(c, 0, sizeof *c); }
void st_flux_chain_free(st_flux_chain *c)
{
    free(c->prev_type);
    free(c->prev_count);
    memset(c, 0, sizeof *c);
}

static uint32_t first_char(const char *s, bool *has)
{
    uint32_t cp = 0;
    size_t n = strlen(s);
    *has = n > 0;
    if (!n) return 0;
    if (!gc_utf8_decode((const uint8_t *)s, n, &cp)) cp = (unsigned char)s[0];
    return cp;
}

/* ---- cn0_by_band ------------------------------------------------------------------------- */
typedef struct {
    char band[8];
    double v;
    uint32_t n;
} acc_t;

static size_t band_key(const char *sig, char out[8])
{
    size_t n = strlen(sig), l = 0;
    if (n) {
        uint32_t cp;
        l = gc_utf8_decode((const uint8_t *)sig, n, &cp);
        if (!l) l = 1;
    }
    memcpy(out, sig, l);
    out[l] = 0;
    return l;
}

static size_t find_acc(acc_t *a, size_t n, const char *k)
{
    for (size_t i = 0; i < n; i++)
        if (strcmp(a[i].band, k) == 0) return i;
    return SIZE_MAX;
}

static int cmp_acc(const void *x, const void *y) { return strcmp(((const acc_t *)x)->band, ((const acc_t *)y)->band); }

bool st_cn0_by_band(const st_sat_view *sky, size_t n, st_band_cn0 **out, size_t *nout)
{
    size_t total = 0;
    for (size_t i = 0; i < n; i++) total += sky[i].n_cnr;
    acc_t *acc = calloc(total + 1, sizeof *acc), *best = calloc(total + 1, sizeof *best);
    if (!acc || !best) {
        free(acc);
        free(best);
        return false;
    }
    size_t na = 0;
    for (size_t i = 0; i < n; i++) {
        const st_sat_view *s = &sky[i];
        if (s->has_el && s->el < 15.0) continue;
        size_t nb = 0;
        for (size_t k = 0; k < s->n_cnr; k++) {
            char key[8];
            band_key(s->cnr[k].sig, key);
            size_t at = find_acc(best, nb, key);
            if (at == SIZE_MAX) {
                at = nb++;
                memcpy(best[at].band, key, sizeof key);
                best[at].v = -1.7976931348623157e308; /* f64::MIN */
            }
            if (s->cnr[k].cnr > best[at].v) best[at].v = s->cnr[k].cnr;
        }
        if (nb) qsort(best, nb, sizeof *best, cmp_acc);
        for (size_t b = 0; b < nb; b++) {
            if (!(best[b].v > 0.0)) continue;
            size_t at = find_acc(acc, na, best[b].band);
            if (at == SIZE_MAX) {
                at = na++;
                memcpy(acc[at].band, best[b].band, sizeof acc[at].band);
                acc[at].v = 0.0;
                acc[at].n = 0;
            }
            acc[at].v += best[b].v;
            acc[at].n++;
        }
    }
    free(best);
    if (na) qsort(acc, na, sizeof *acc, cmp_acc);
    st_band_cn0 *r = malloc((na + 1) * sizeof *r);
    if (!r) {
        free(acc);
        return false;
    }
    size_t k = 0;
    for (size_t i = 0; i < na; i++) {
        if (acc[i].n < 3) continue;
        memcpy(r[k].band, acc[i].band, sizeof r[k].band);
        r[k].v = round(acc[i].v / (double)acc[i].n * 10.0) / 10.0;
        k++;
    }
    free(acc);
    *out = r;
    *nout = k;
    return true;
}

/* ---- sample ------------------------------------------------------------------------------ */
static bool prev_get(const st_flux_chain *c, uint16_t ty, uint64_t *out)
{
    for (size_t i = 0; i < c->n_prev; i++)
        if (c->prev_type[i] == ty) {
            *out = c->prev_count[i];
            return true;
        }
    return false;
}

static bool prev_set(st_flux_chain *c, uint16_t ty, uint64_t v)
{
    for (size_t i = 0; i < c->n_prev; i++)
        if (c->prev_type[i] == ty) {
            c->prev_count[i] = v;
            return true;
        }
    if (c->n_prev == c->cap_prev) {
        size_t nc = c->cap_prev ? c->cap_prev * 2 : 16;
        uint16_t *a = realloc(c->prev_type, nc * sizeof *a);
        if (!a) return false;
        c->prev_type = a;
        uint64_t *b = realloc(c->prev_count, nc * sizeof *b);
        if (!b) return false;
        c->prev_count = b;
        c->cap_prev = nc;
    }
    c->prev_type[c->n_prev] = ty;
    c->prev_count[c->n_prev] = v;
    c->n_prev++;
    return true;
}

static uint64_t sat_subu(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }

bool st_flux_sample(st_flux_chain *c, const st_pipeline_status *p, int64_t t, st_flux_point *out, bool *oom)
{
    *oom = false;
    memset(out, 0, sizeof *out);
    uint64_t bytes = 0;
    for (size_t i = 0; i < p->n_inputs; i++) bytes += p->inputs[i].bytes; /* repli (version optimisée) */
    float dt = (float)gc_wrap_sub(t, c->prev_t) / 1000.0f;
    bool first = c->prev_t == 0;
    st_flux_type *types = malloc((p->n_types + 1) * sizeof *types);
    if (!types) {
        *oom = true;
        return false;
    }
    size_t nt = 0;
    for (size_t k = 0; k < p->n_types; k++) {
        uint64_t prev;
        if (!prev_get(c, p->types[k].type, &prev)) prev = p->types[k].count;
        if (!first && dt > 0.0f) {
            float r = (float)sat_subu(p->types[k].count, prev) / dt;
            types[nt++] = (st_flux_type){p->types[k].type, roundf(r * 100.0f) / 100.0f};
        }
        if (!prev_set(c, p->types[k].type, p->types[k].count)) {
            free(types);
            *oom = true;
            return false;
        }
    }
    float in_bps = (first || dt <= 0.0f) ? 0.0f : (float)sat_subu(bytes, c->prev_bytes) / dt;
    c->prev_bytes = bytes;
    c->prev_t = t;
    if (first) {
        free(types);
        return false;
    }
    st_flux_sats *sats = malloc((p->obs.n_satellites + 1) * sizeof *sats);
    st_band_cn0 *bands = nullptr;
    size_t nb = 0;
    if (!sats || !st_cn0_by_band(p->sky, p->n_sky, &bands, &nb)) {
        free(types);
        free(sats);
        *oom = true;
        return false;
    }
    size_t ns = 0;
    for (size_t k = 0; k < p->obs.n_satellites; k++) {
        bool has;
        uint32_t ch = first_char(p->obs.satellites[k].key, &has);
        if (!has) continue;
        size_t v = p->obs.satellites[k].n;
        sats[ns++] = (st_flux_sats){ch, (uint16_t)(v < 65535 ? v : 65535)};
    }
    st_flux_cn0 *cn0 = malloc((nb + 1) * sizeof *cn0);
    if (!cn0) {
        free(types);
        free(sats);
        free(bands);
        *oom = true;
        return false;
    }
    size_t nc = 0;
    for (size_t k = 0; k < nb; k++) {
        bool has;
        uint32_t ch = first_char(bands[k].band, &has);
        if (has) cn0[nc++] = (st_flux_cn0){ch, (float)bands[k].v};
    }
    free(bands);
    out->t = t;
    out->in_bps = roundf(in_bps * 10.0f) / 10.0f;
    out->has_latency = p->obs.has_latency_ms;
    out->latency_ms = (float)p->obs.latency_ms;
    out->types = types;
    out->n_types = nt;
    out->sats = sats;
    out->n_sats = ns;
    out->cn0 = cn0;
    out->n_cn0 = nc;
    return true;
}

/* ---- columns ----------------------------------------------------------------------------- */
static int cmp_u16(const void *a, const void *b)
{
    uint16_t x = *(const uint16_t *)a, y = *(const uint16_t *)b;
    return x < y ? -1 : x > y;
}
static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* Clés distinctes triées. */
static size_t uniq_u16(uint16_t *v, size_t n)
{
    if (!n) return 0;
    qsort(v, n, sizeof *v, cmp_u16);
    size_t k = 1;
    for (size_t i = 1; i < n; i++)
        if (v[i] != v[k - 1]) v[k++] = v[i];
    return k;
}
static size_t uniq_u32(uint32_t *v, size_t n)
{
    if (!n) return 0;
    qsort(v, n, sizeof *v, cmp_u32);
    size_t k = 1;
    for (size_t i = 1; i < n; i++)
        if (v[i] != v[k - 1]) v[k++] = v[i];
    return k;
}

/* avg(v, d) sur des f32 : somme f32 depuis −0, puis f64. */
static sj *avg(const float *v, size_t n, double d)
{
    if (!n) return sj_null();
    float s = -0.0f;
    for (size_t i = 0; i < n; i++) s += v[i];
    return sj_f64(round((double)s / (double)n * d) / d);
}

static void ch_key(uint32_t ch, char out[8])
{
    uint8_t b[4];
    size_t l = gc_utf8_encode(ch, b);
    memcpy(out, b, l);
    out[l] = 0;
}

sj *st_flux_columns(const st_flux_point *const *pts, size_t n, size_t max_points)
{
    if (max_points < 10) max_points = 10;
    size_t chunk = n / max_points + (n % max_points != 0);
    if (chunk < 1) chunk = 1;
    size_t tt = 0, ts = 0, tc = 0;
    for (size_t i = 0; i < n; i++) {
        tt += pts[i]->n_types;
        ts += pts[i]->n_sats;
        tc += pts[i]->n_cn0;
    }
    uint16_t *kt = malloc((tt + 1) * sizeof *kt);
    uint32_t *ks = malloc((ts + 1) * sizeof *ks), *kc = malloc((tc + 1) * sizeof *kc);
    float *buf = malloc((chunk + 1) * sizeof *buf);
    sj *o = sj_obj(), *t = sj_arr(), *ib = sj_arr(), *lat = sj_arr(), *types = sj_obj(), *sats = sj_obj(),
       *cn0 = sj_obj();
    bool ok = kt && ks && kc && buf && o && t && ib && lat && types && sats && cn0;
    size_t nt = 0, ns = 0, nc = 0;
    if (ok) {
        for (size_t i = 0; i < n; i++) {
            for (size_t k = 0; k < pts[i]->n_types; k++) kt[nt++] = pts[i]->types[k].type;
            for (size_t k = 0; k < pts[i]->n_sats; k++) ks[ns++] = pts[i]->sats[k].ch;
            for (size_t k = 0; k < pts[i]->n_cn0; k++) kc[nc++] = pts[i]->cn0[k].ch;
        }
        nt = uniq_u16(kt, nt);
        ns = uniq_u32(ks, ns);
        nc = uniq_u32(kc, nc);
        sj **ct = calloc(nt + 1, sizeof *ct), **cs = calloc(ns + 1, sizeof *cs), **cc = calloc(nc + 1, sizeof *cc);
        ok = ct && cs && cc;
        for (size_t k = 0; ok && k < nt; k++) ok = (ct[k] = sj_arr()) != nullptr;
        for (size_t k = 0; ok && k < ns; k++) ok = (cs[k] = sj_arr()) != nullptr;
        for (size_t k = 0; ok && k < nc; k++) ok = (cc[k] = sj_arr()) != nullptr;
        for (size_t a = 0; ok && a < n; a += chunk) {
            size_t m = n - a < chunk ? n - a : chunk;
            const st_flux_point *const *c = pts + a;
            ok &= sj_push(t, sj_i64(c[m / 2]->t));
            size_t q = 0;
            for (size_t i = 0; i < m; i++) buf[q++] = c[i]->in_bps;
            ok &= sj_push(ib, avg(buf, q, 1.0));
            q = 0;
            for (size_t i = 0; i < m; i++)
                if (c[i]->has_latency) buf[q++] = c[i]->latency_ms;
            ok &= sj_push(lat, avg(buf, q, 1.0));
            for (size_t k = 0; k < nt; k++) {
                q = 0;
                for (size_t i = 0; i < m; i++)
                    for (size_t z = 0; z < c[i]->n_types; z++)
                        if (c[i]->types[z].type == kt[k]) {
                            buf[q++] = c[i]->types[z].rate;
                            break;
                        }
                ok &= sj_push(ct[k], avg(buf, q, 100.0));
            }
            for (size_t k = 0; k < ns; k++) {
                q = 0;
                for (size_t i = 0; i < m; i++)
                    for (size_t z = 0; z < c[i]->n_sats; z++)
                        if (c[i]->sats[z].ch == ks[k]) {
                            buf[q++] = (float)c[i]->sats[z].n;
                            break;
                        }
                ok &= sj_push(cs[k], avg(buf, q, 10.0));
            }
            for (size_t k = 0; k < nc; k++) {
                q = 0;
                for (size_t i = 0; i < m; i++)
                    for (size_t z = 0; z < c[i]->n_cn0; z++)
                        if (c[i]->cn0[z].ch == kc[k]) {
                            buf[q++] = c[i]->cn0[z].v;
                            break;
                        }
                ok &= sj_push(cc[k], avg(buf, q, 10.0));
            }
        }
        for (size_t k = 0; k < nt; k++) {
            char key[8];
            snprintf(key, sizeof key, "%u", (unsigned)kt[k]);
            if (ok)
                ok = sj_set(types, key, ct[k]);
            else
                sj_free(ct[k]);
        }
        for (size_t k = 0; k < ns; k++) {
            char key[8];
            ch_key(ks[k], key);
            if (ok)
                ok = sj_set(sats, key, cs[k]);
            else
                sj_free(cs[k]);
        }
        for (size_t k = 0; k < nc; k++) {
            char key[8];
            ch_key(kc[k], key);
            if (ok)
                ok = sj_set(cn0, key, cc[k]);
            else
                sj_free(cc[k]);
        }
        free(ct);
        free(cs);
        free(cc);
    }
    free(kt);
    free(ks);
    free(kc);
    free(buf);
    if (ok) {
        /* chaque valeur est remise à l'objet (ou libérée) : tous les appels sont faits */
        bool a1 = sj_set(o, "t", t), a2 = sj_set(o, "in_bps", ib), a3 = sj_set(o, "latency_ms", lat);
        bool a4 = sj_set(o, "types", types), a5 = sj_set(o, "sats", sats), a6 = sj_set(o, "cn0", cn0);
        ok = a1 && a2 && a3 && a4 && a5 && a6;
        if (ok) return o;
        sj_free(o);
        return nullptr;
    }
    sj_free(o);
    sj_free(t);
    sj_free(ib);
    sj_free(lat);
    sj_free(types);
    sj_free(sats);
    sj_free(cn0);
    return nullptr;
}

/* ---- report_of --------------------------------------------------------------------------- */
static int total_cmp_f(const void *a, const void *b)
{
    int32_t x, y;
    memcpy(&x, a, 4);
    memcpy(&y, b, 4);
    x ^= (int32_t)((uint32_t)(x >> 31) >> 1);
    y ^= (int32_t)((uint32_t)(y >> 31) >> 1);
    return x < y ? -1 : x > y;
}

typedef struct {
    char key[8];
    float s;
    uint32_t n;
} macc;

static int cmp_macc(const void *a, const void *b) { return strcmp(((const macc *)a)->key, ((const macc *)b)->key); }

static void macc_add(macc *a, size_t *n, const char *k, float v)
{
    for (size_t i = 0; i < *n; i++)
        if (strcmp(a[i].key, k) == 0) {
            a[i].s += v;
            a[i].n++;
            return;
        }
    snprintf(a[*n].key, sizeof a[*n].key, "%s", k);
    a[*n].s = 0.0f + v;
    a[*n].n = 1;
    (*n)++;
}

static sj *macc_obj(macc *a, size_t n)
{
    if (n) qsort(a, n, sizeof *a, cmp_macc);
    sj *o = sj_obj();
    for (size_t i = 0; o && i < n; i++)
        if (!sj_set(o, a[i].key, sj_f64(round((double)a[i].s / (double)(a[i].n ? a[i].n : 1) * 10.0) / 10.0))) {
            sj_free(o);
            return nullptr;
        }
    return o;
}

static sj *opt_f32(bool has, float v) { return has ? sj_f64((double)v) : sj_null(); }

sj *st_flux_report_of(const st_flux_point *const *pts, size_t n, int64_t from, int64_t to)
{
    const int64_t step = ST_FLUX_STEP_S * 1000;
    int64_t expected = (to - from) / step;
    if (expected < 1) expected = 1;
    size_t alive = 0;
    float alive_sum = -0.0f;
    for (size_t i = 0; i < n; i++)
        if (pts[i]->in_bps > 0.0f) {
            alive++;
            alive_sum += pts[i]->in_bps;
        }
    sj *gaps = sj_arr();
    int64_t last_ok = from, down_s = 0;
    bool ok = gaps != nullptr;
    for (size_t i = 0; ok && i <= n; i++) {
        int64_t a = 0, b = 0;
        bool gap = false;
        if (i < n) {
            if (!(pts[i]->in_bps > 0.0f)) continue;
            if (pts[i]->t - last_ok > 30000 + step) {
                gap = true;
                a = last_ok;
                b = pts[i]->t;
            }
            last_ok = pts[i]->t;
        } else if (to - last_ok > 30000 + step) {
            gap = true;
            a = last_ok;
            b = to;
        }
        if (gap) {
            sj *g = sj_obj();
            ok = g && sj_set(g, "from_ms", sj_i64(a)) && sj_set(g, "to_ms", sj_i64(b)) &&
                 sj_set(g, "s", sj_i64((b - a) / 1000)) && sj_push(gaps, g);
            down_s += (b - a) / 1000;
        }
    }
    float *lat = malloc((n + 1) * sizeof *lat);
    size_t total_s = 0, total_c = 0, total_t = 0;
    for (size_t i = 0; i < n; i++) {
        total_s += pts[i]->n_sats;
        total_c += pts[i]->n_cn0;
        total_t += pts[i]->n_types;
    }
    macc *ms = malloc((total_s + 1) * sizeof *ms), *mc = malloc((total_c + 1) * sizeof *mc),
         *mt = malloc((total_t + 1) * sizeof *mt);
    ok &= lat && ms && mc && mt;
    size_t nl = 0, nms = 0, nmc = 0, nmt = 0;
    sj *o = nullptr;
    if (ok) {
        for (size_t i = 0; i < n; i++)
            if (pts[i]->has_latency && isfinite(pts[i]->latency_ms) && pts[i]->latency_ms >= 0.0f)
                lat[nl++] = pts[i]->latency_ms;
        if (nl) qsort(lat, nl, sizeof *lat, total_cmp_f);
        for (size_t i = 0; i < n; i++) {
            const st_flux_point *p = pts[i];
            if (!(p->in_bps > 0.0f)) continue;
            char key[8];
            for (size_t k = 0; k < p->n_sats; k++) {
                ch_key(p->sats[k].ch, key);
                macc_add(ms, &nms, key, (float)p->sats[k].n);
            }
            for (size_t k = 0; k < p->n_cn0; k++) {
                ch_key(p->cn0[k].ch, key);
                macc_add(mc, &nmc, key, p->cn0[k].v);
            }
            for (size_t k = 0; k < p->n_types; k++) {
                snprintf(key, sizeof key, "%u", (unsigned)p->types[k].type);
                macc_add(mt, &nmt, key, p->types[k].rate);
            }
        }
        size_t i50 = nl ? (size_t)roundf((float)(nl - 1) * 0.5f) : 0;
        size_t i95 = nl ? (size_t)roundf((float)(nl - 1) * 0.95f) : 0;
        sj *l = sj_obj();
        bool lok = l && sj_set(l, "p50", opt_f32(nl > 0, nl ? lat[i50] : 0)) &&
                   sj_set(l, "p95", opt_f32(nl > 0, nl ? lat[i95] : 0)) &&
                   sj_set(l, "max", opt_f32(nl > 0, nl ? lat[nl - 1] : 0));
        o = sj_obj();
        double avail = round((double)alive / (double)expected * 1000.0) / 10.0;
        if (avail > 100.0) avail = 100.0; /* f64::min (pas de NaN ici) */
        float inb = alive ? roundf(alive_sum / (float)alive) : 0.0f;
        ok = lok && o && sj_set(o, "from_ms", sj_i64(from)) && sj_set(o, "to_ms", sj_i64(to)) &&
             sj_set(o, "availability_pct", sj_f64(avail)) && sj_set(o, "gaps", gaps) &&
             sj_set(o, "down_s", sj_i64(down_s)) && sj_set(o, "latency_ms", l) &&
             sj_set(o, "sats", macc_obj(ms, nms)) && sj_set(o, "cn0", macc_obj(mc, nmc)) &&
             sj_set(o, "types", macc_obj(mt, nmt)) && sj_set(o, "in_bps", sj_f64((double)inb));
        gaps = nullptr;
        if (!lok) sj_free(l);
    }
    free(lat);
    free(ms);
    free(mc);
    free(mt);
    sj_free(gaps);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}
