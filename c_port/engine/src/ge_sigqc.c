/* Contrôle qualité par signal : port de crates/gnss-engine/src/sigqc.rs. */
#include "gnss_engine/ge_sigqc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "gnss_codec/gc_rs.h"

#define GF_JUMP_M 0.08
#define MIN_SEGMENT 5
#define C_LIGHT 299792458.0

static bool grow(void **p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return true;
    size_t nc = *cap ? *cap : 8, bytes;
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

void ge_signal_qc_init(ge_signal_qc *q)
{
    if (q) memset(q, 0, sizeof *q);
}

void ge_signal_qc_free(ge_signal_qc *q)
{
    if (!q) return;
    for (size_t i = 0; i < q->n_series; i++) free(q->series[i].pts);
    free(q->series);
    free(q->epochs);
    free(q->sats);
    memset(q, 0, sizeof *q);
}

void ge_sigqc_window_free(ge_sigqc_window *w)
{
    if (!w) return;
    free(w->mp_rms_m);
    free(w->mp_rms_sys_m);
    memset(w, 0, sizeof *w);
}

static ge_sigqc_sat *sat_entry(ge_signal_qc *q, gc_sat sat, bool create)
{
    for (size_t i = 0; i < q->n_sats; i++)
        if (sat_eq(q->sats[i].sat, sat)) return &q->sats[i];
    if (!create || !grow((void **)&q->sats, &q->cap_sats, q->n_sats + 1, sizeof *q->sats)) return nullptr;
    ge_sigqc_sat *s = &q->sats[q->n_sats++];
    memset(s, 0, sizeof *s);
    s->sat = sat;
    return s;
}

static ge_sigqc_series *series_entry(ge_signal_qc *q, gc_sat sat, uint8_t band, bool create)
{
    for (size_t i = 0; i < q->n_series; i++)
        if (sat_eq(q->series[i].sat, sat) && q->series[i].band == band) return &q->series[i];
    if (!create || !grow((void **)&q->series, &q->cap_series, q->n_series + 1, sizeof *q->series)) return nullptr;
    ge_sigqc_series *s = &q->series[q->n_series++];
    memset(s, 0, sizeof *s);
    s->sat = sat;
    s->band = band;
    return s;
}

int ge_signal_qc_push(ge_signal_qc *q, const ge_epoch_obs *e)
{
    if (!q || !e || (!e->sats && e->n_sats)) return GC_ERR_NULL;
    double t = ge_epoch_diff(e->t, ge_epoch_new(0, 0.0));
    if (q->n_epochs == 0 || fabs(q->epochs[q->n_epochs - 1] - t) > 1e-3) {
        if (!grow((void **)&q->epochs, &q->cap_epochs, q->n_epochs + 1, sizeof *q->epochs)) return GC_ERR_NOMEM;
        q->epochs[q->n_epochs++] = t;
    }
    for (size_t i = 0; i < e->n_sats; i++) {
        const ge_sat_obs *so = &e->sats[i];
        if (so->has_glo_channel) {
            ge_sigqc_sat *st = sat_entry(q, so->sat, true);
            if (!st) return GC_ERR_NOMEM;
            st->has_ch = true;
            st->ch = so->glo_channel;
        }
        const ge_sigqc_sat *ls = sat_entry(q, so->sat, false);
        bool counted = ls && ls->has_seen && fabs(ls->seen - t) <= 1e-3;
        for (size_t k = 0; k < so->n_signals; k++) {
            const ge_obs_signal *sig = &so->signals[k];
            if (!sig->has_code || !sig->has_phase) continue;
            if (!counted) {
                ge_sigqc_sat *st = sat_entry(q, so->sat, true);
                if (!st) return GC_ERR_NOMEM;
                st->n++;
                st->has_seen = true;
                st->seen = t;
                counted = true;
            }
            q->phases++;
            if (sig->slip) q->slips_flagged++;
            double f;
            if (gc_frequency(so->sat.sys, sig->sig.band, so->has_glo_channel, so->glo_channel, &f) != GC_OK) continue;
            double lambda = C_LIGHT / f;
            ge_sigqc_series *s = series_entry(q, so->sat, sig->sig.band, true);
            if (!s) return GC_ERR_NOMEM;
            if (s->n > 0 && s->pts[s->n - 1].t == t) continue;
            if (!grow((void **)&s->pts, &s->cap, s->n + 1, sizeof *s->pts)) return GC_ERR_NOMEM;
            s->pts[s->n++] = (ge_sigqc_pt){t, sig->code, sig->phase * lambda, sig->has_lock, sig->lock_ms};
        }
    }
    return GC_OK;
}

/* Accumulateur de multitrajet par clé (« G1 »…), dans l'ordre d'apparition. */
typedef struct {
    char key[8];
    double ss;
    size_t n;
} acc_t;

typedef struct {
    acc_t *v;
    size_t n, cap;
} accs_t;

static acc_t *acc_get(accs_t *a, const char *key)
{
    for (size_t i = 0; i < a->n; i++)
        if (strcmp(a->v[i].key, key) == 0) return &a->v[i];
    if (!grow((void **)&a->v, &a->cap, a->n + 1, sizeof *a->v)) return nullptr;
    acc_t *e = &a->v[a->n++];
    memset(e, 0, sizeof *e);
    snprintf(e->key, sizeof e->key, "%s", key);
    return e;
}

static int cmp_acc(const void *x, const void *y)
{
    return strcmp(((const acc_t *)x)->key, ((const acc_t *)y)->key);
}

static double fr(gc_sat sat, uint8_t b, bool has_ch, int8_t ch)
{
    double f;
    return gc_frequency(sat.sys, b, has_ch, ch, &f) == GC_OK ? f : 1.0;
}

/* Segment de multitrajet : écart quadratique ajouté à l'accumulateur de la clé. */
static int flush_seg(accs_t *acc, const char *key, double *seg, size_t *n)
{
    if (*n >= MIN_SEGMENT) {
        double sum = -0.0;
        for (size_t i = 0; i < *n; i++) sum += seg[i];
        double mean = sum / (double)*n, ss = -0.0;
        for (size_t i = 0; i < *n; i++) ss += cp_powi(seg[i] - mean, 2);
        acc_t *e = acc_get(acc, key);
        if (!e) return GC_ERR_NOMEM;
        e->ss += ss;
        e->n += *n;
    }
    *n = 0;
    return GC_OK;
}

static int cmp_sat(const void *a, const void *b)
{
    return gc_sat_cmp(*(const gc_sat *)a, *(const gc_sat *)b);
}

int ge_signal_qc_close(ge_signal_qc *q, ge_elevation_fn elev, void *ctx, ge_sigqc_window *out)
{
    if (!q || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    out->epochs = (uint32_t)q->n_epochs;
    out->phases = q->phases;
    uint64_t slips = q->slips_flagged;
    accs_t acc = {0};
    gc_sat *sats = nullptr;
    uint8_t bands[256];
    double *seg = nullptr;
    int rc = GC_ERR_NOMEM;
    sats = malloc((q->n_series ? q->n_series : 1) * sizeof *sats);
    if (!sats) goto fin;
    size_t ns = 0;
    for (size_t i = 0; i < q->n_series; i++) {
        bool dup = false;
        for (size_t k = 0; k < ns && !dup; k++) dup = sat_eq(sats[k], q->series[i].sat);
        if (!dup) sats[ns++] = q->series[i].sat;
    }
    if (ns > 1) qsort(sats, ns, sizeof *sats, cmp_sat);
    for (size_t si = 0; si < ns; si++) {
        gc_sat sat = sats[si];
        const ge_sigqc_sat *st = sat_entry(q, sat, false);
        bool has_ch = st && st->has_ch;
        int8_t ch = has_ch ? st->ch : 0;
        size_t nb = 0;
        for (size_t i = 0; i < q->n_series; i++) {
            double f;
            if (sat_eq(q->series[i].sat, sat) &&
                gc_frequency(sat.sys, q->series[i].band, has_ch, ch, &f) == GC_OK)
                bands[nb++] = q->series[i].band;
        }
        for (size_t i = 1; i < nb; i++)
            for (size_t j = i; j > 0 && bands[j - 1] > bands[j]; j--) {
                uint8_t t = bands[j];
                bands[j] = bands[j - 1];
                bands[j - 1] = t;
            }
        if (nb < 2) continue;
        for (size_t bi = 0; bi < nb; bi++) {
            uint8_t b = bands[bi];
            /* max_by : le dernier maximum. */
            bool have = false;
            uint8_t r = 0;
            for (size_t k = 0; k < nb; k++) {
                if (bands[k] == b) continue;
                if (!have || fabs(fr(sat, bands[k], has_ch, ch) - fr(sat, b, has_ch, ch)) >=
                                 fabs(fr(sat, r, has_ch, ch) - fr(sat, b, has_ch, ch))) {
                    r = bands[k];
                    have = true;
                }
            }
            const ge_sigqc_series *sb = series_entry(q, sat, b, false), *sr = series_entry(q, sat, r, false);
            double alpha = cp_powi(fr(sat, b, has_ch, ch) / fr(sat, r, has_ch, ch), 2);
            if (fabs(alpha - 1.0) < 1e-6) continue;
            double k1 = (alpha + 1.0) / (alpha - 1.0), k2 = 2.0 / (alpha - 1.0);
            char key[8];
            snprintf(key, sizeof key, "%c%u", gc_sys_letter(sat.sys), (unsigned)b);
            free(seg);
            seg = malloc((sb->n ? sb->n : 1) * sizeof *seg);
            if (!seg) goto fin;
            size_t nseg = 0;
            bool has_prev = false;
            double gf0 = 0.0;
            bool hb0 = false, hr0 = false;
            uint64_t lb0 = 0, lr0 = 0;
            for (size_t pi = 0; pi < sb->n; pi++) {
                const ge_sigqc_pt *p = &sb->pts[pi];
                int64_t key_t = gc_f64_as_i64(round(p->t * 1000.0));
                const ge_sigqc_pt *pr = nullptr; /* HashMap::collect : la dernière valeur gagne */
                for (size_t k = sr->n; k-- > 0;)
                    if (gc_f64_as_i64(round(sr->pts[k].t * 1000.0)) == key_t) {
                        pr = &sr->pts[k];
                        break;
                    }
                if (!pr) continue;
                double gf = p->phase_m - pr->phase_m;
                bool slip = false;
                if (has_prev) {
                    if (fabs(gf - gf0) > GF_JUMP_M) slip = true;
                    if (p->has_lock && hb0 && p->lock < lb0) slip = true;
                    if (pr->has_lock && hr0 && pr->lock < lr0) slip = true;
                }
                if (slip) {
                    if (b < r) slips++;
                    if ((rc = flush_seg(&acc, key, seg, &nseg))) goto fin;
                    rc = GC_ERR_NOMEM;
                }
                seg[nseg++] = p->code - k1 * p->phase_m + k2 * pr->phase_m;
                has_prev = true;
                gf0 = gf;
                hb0 = p->has_lock;
                lb0 = p->lock;
                hr0 = pr->has_lock;
                lr0 = pr->lock;
            }
            if ((rc = flush_seg(&acc, key, seg, &nseg))) goto fin;
            rc = GC_ERR_NOMEM;
        }
    }
    out->slips = slips > q->slips_flagged ? slips : q->slips_flagged;
    if (q->phases > 0) {
        out->has_slips_per_1000 = true;
        out->slips_per_1000 = (double)out->slips * 1000.0 / (double)q->phases;
    }
    /* BTreeMap : clés triées. Les sommes par système suivent l'ordre des clés (en Rust, celui
     * d'un HashMap : voir le README). */
    if (acc.n > 1) qsort(acc.v, acc.n, sizeof *acc.v, cmp_acc);
    out->mp_rms_m = malloc((acc.n ? acc.n : 1) * sizeof *out->mp_rms_m);
    out->mp_rms_sys_m = malloc((acc.n ? acc.n : 1) * sizeof *out->mp_rms_sys_m);
    if (!out->mp_rms_m || !out->mp_rms_sys_m) goto fin;
    acc_t bysys[8];
    size_t nsys = 0;
    for (size_t i = 0; i < acc.n; i++) {
        out->mp_rms_m[i].value = round(sqrt(acc.v[i].ss / (double)acc.v[i].n) * 1000.0) / 1000.0;
        memcpy(out->mp_rms_m[i].key, acc.v[i].key, sizeof acc.v[i].key);
        size_t k = 0;
        while (k < nsys && bysys[k].key[0] != acc.v[i].key[0]) k++;
        if (k == nsys) {
            memset(&bysys[nsys], 0, sizeof bysys[nsys]);
            bysys[nsys].key[0] = acc.v[i].key[0];
            nsys++;
        }
        bysys[k].ss += acc.v[i].ss;
        bysys[k].n += acc.v[i].n;
    }
    out->n_mp_rms_m = acc.n;
    if (nsys > 1) qsort(bysys, nsys, sizeof *bysys, cmp_acc);
    for (size_t k = 0; k < nsys; k++) {
        memcpy(out->mp_rms_sys_m[k].key, bysys[k].key, sizeof bysys[k].key);
        out->mp_rms_sys_m[k].value = round(sqrt(bysys[k].ss / (double)bysys[k].n) * 1000.0) / 1000.0;
    }
    out->n_mp_rms_sys_m = nsys;
    uint32_t n_epochs = (uint32_t)q->n_epochs;
    if (n_epochs > 0) {
        uint32_t expected = 0, observed = 0;
        for (size_t i = 0; i < q->n_sats; i++) {
            if (q->sats[i].n == 0 && !q->sats[i].has_seen) continue; /* absent de obs_by_sat */
            double el;
            if (elev && elev(q->sats[i].sat, ctx, &el) && el >= GE_COMPLETENESS_MASK_DEG) {
                expected += n_epochs;
                observed += q->sats[i].n < n_epochs ? q->sats[i].n : n_epochs;
            }
        }
        if (expected > 0) {
            out->expected = expected;
            out->observed = observed;
            out->has_completeness = true;
            out->completeness = round(((double)observed / (double)expected) * 10000.0) / 10000.0;
        }
    }
    bool has_worst = false;
    double worst = 0.0;
    for (size_t k = 0; k < nsys; k++) {
        worst = has_worst ? fmax(worst, out->mp_rms_sys_m[k].value) : out->mp_rms_sys_m[k].value;
        has_worst = true;
    }
    if (has_worst && out->has_slips_per_1000 && out->has_completeness) {
        out->has_igs_ok = true;
        out->igs_ok = worst < GE_MP_MAX_M && out->slips_per_1000 < GE_SLIPS_PER_1000_MAX &&
                      out->completeness > GE_COMPLETENESS_MIN;
    }
    rc = GC_OK;
fin:
    free(acc.v);
    free(sats);
    free(seg);
    if (rc) ge_sigqc_window_free(out);
    ge_signal_qc_free(q);
    return rc;
}
