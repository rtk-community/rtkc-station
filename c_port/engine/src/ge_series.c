/* Séries temporelles de positions journalières : port de crates/gnss-engine/src/series.rs. */
#include "gnss_engine/ge_series.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "gnss_codec/gc_rs.h"

#define DAYS_PER_YEAR 365.25

void ge_series_config_default(ge_series_config *c)
{
    if (!c) return;
    c->min_side = 5;
    c->step_sigma = 6.0;
    c->step_min_m = 0.003;
    c->outlier_sigma = 5.0;
    c->max_steps = 5;
}

void ge_series_analysis_free(ge_series_analysis *a)
{
    if (!a) return;
    free(a->steps);
    free(a->outliers);
    memset(a, 0, sizeof *a);
}

static int cmp_total(const void *a, const void *b)
{
    return gc_total_cmp(*(const double *)a, *(const double *)b);
}

/* `median` (tri par total_cmp : des éléments égaux pour total_cmp ont les mêmes bits, l'ordre
 * des ex æquo est donc sans effet). */
static double median(double *v, size_t n)
{
    if (n == 0) return 0.0;
    qsort(v, n, sizeof *v, cmp_total);
    return n % 2 == 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

/* `robust_sigma` ; tmp : n doubles. */
static double robust_sigma(const double *r, size_t n, double *tmp)
{
    memcpy(tmp, r, n * sizeof *tmp);
    double m = median(tmp, n);
    for (size_t i = 0; i < n; i++) tmp[i] = fabs(r[i] - m);
    return fmax(1.4826 * median(tmp, n), 1e-5);
}

typedef struct {
    double *x; /* k */
    cp_mat cov;
    double *resid; /* n */
    double scale;
    double *weights; /* n */
} fit_t;

static void fit_free(fit_t *f)
{
    free(f->x);
    cp_mat_free(&f->cov);
    free(f->resid);
    free(f->weights);
    memset(f, 0, sizeof *f);
}

typedef struct {
    const double *t;
    double t0;
    const size_t *seg;
    size_t n_seg;
    const double *w;
} afn_t;

static double a_fn(size_t i, size_t j, void *ctx)
{
    const afn_t *c = ctx;
    return j < c->n_seg ? (c->seg[i] == j ? 1.0 : 0.0) : (c->t[i] - c->t0) / DAYS_PER_YEAR;
}

static double aw_fn(size_t i, size_t j, void *ctx)
{
    const afn_t *c = ctx;
    return a_fn(i, j, ctx) * c->w[i];
}

/* `solve` : GC_OK (*f rempli), GC_NONE (Cholesky impossible), GC_ERR_NOMEM. */
static int solve(const double *t, double t0, const double *y, size_t n, const size_t *seg, size_t n_seg,
                 const double *w, double *tmp, fit_t *f)
{
    memset(f, 0, sizeof *f);
    size_t k = n_seg + 1;
    afn_t c = {t, t0, seg, n_seg, w};
    cp_mat a = {0}, aw = {0}, at = {0}, nm = {0}, ch = {0}, awt = {0}, yv = {0}, rhs = {0}, x = {0};
    int rc = cp_mat_from_fn(&a, n, k, a_fn, &c);
    if (!rc) rc = cp_mat_from_fn(&aw, n, k, aw_fn, &c);
    if (!rc) rc = cp_mat_transpose(&at, &a);
    if (!rc) rc = cp_mat_mul(&nm, &at, &aw);
    if (!rc) rc = cp_cholesky(&ch, &nm);
    if (!rc) rc = cp_mat_transpose(&awt, &aw);
    if (!rc) rc = cp_mat_from_col_slice(&yv, n, 1, y);
    if (!rc) rc = cp_mat_mul(&rhs, &awt, &yv);
    if (!rc) rc = cp_cholesky_solve(&x, &ch, &rhs);
    if (!rc) {
        f->x = malloc(k * sizeof *f->x);
        f->resid = malloc((n ? n : 1) * sizeof *f->resid);
        f->weights = malloc((n ? n : 1) * sizeof *f->weights);
        if (!f->x || !f->resid || !f->weights) rc = GC_ERR_NOMEM;
    }
    if (!rc) {
        memcpy(f->x, x.data, k * sizeof *f->x);
        for (size_t i = 0; i < n; i++) {
            /* (a.row(i) * x)[0] : gemv, chemin des petites dimensions. */
            double s = CP_AT(&a, i, 0) * x.data[0];
            for (size_t l = 1; l < k; l++) s = CP_AT(&a, i, l) * x.data[l] + s;
            f->resid[i] = y[i] - s;
        }
        rc = cp_cholesky_inverse(&f->cov, &ch);
    }
    if (!rc) {
        f->scale = robust_sigma(f->resid, n, tmp);
        memcpy(f->weights, w, n * sizeof *w);
    }
    cp_mat_free(&a);
    cp_mat_free(&aw);
    cp_mat_free(&at);
    cp_mat_free(&nm);
    cp_mat_free(&ch);
    cp_mat_free(&awt);
    cp_mat_free(&yv);
    cp_mat_free(&rhs);
    cp_mat_free(&x);
    if (rc) fit_free(f);
    return rc;
}

static int robust_fit(const double *t, double t0, const double *y, size_t n, const size_t *seg, size_t n_seg,
                      double *w, double *tmp, fit_t *f)
{
    for (size_t i = 0; i < n; i++) w[i] = 1.0;
    int rc = solve(t, t0, y, n, seg, n_seg, w, tmp, f);
    if (rc) return rc;
    for (int it = 0; it < 8; it++) {
        double c = 1.345 * f->scale;
        for (size_t i = 0; i < n; i++) {
            double r = f->resid[i];
            w[i] = fabs(r) <= c ? 1.0 : c / fabs(r);
        }
        fit_free(f);
        rc = solve(t, t0, y, n, seg, n_seg, w, tmp, f);
        if (rc) return rc;
    }
    return GC_OK;
}

static void segments(const size_t *cuts, size_t nc, size_t n, size_t *seg)
{
    size_t s = 0;
    for (size_t i = 0; i < n; i++) {
        while (s < nc && i >= cuts[s]) s++;
        seg[i] = s;
    }
}

static void sort_cuts(size_t *c, size_t n)
{
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && c[j - 1] > c[j]; j--) {
            size_t t = c[j];
            c[j] = c[j - 1];
            c[j - 1] = t;
        }
}

/* Tri stable des points par total_cmp des MJD (`sort_by`, tri fusion). */
static void stable_sort(ge_daily_point *p, ge_daily_point *tmp, size_t n)
{
    for (size_t w = 1; w < n; w *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * w) {
            size_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = gc_total_cmp(p[j].mjd, p[i].mjd) < 0 ? p[j++] : p[i++];
            while (i < mid) tmp[k++] = p[i++];
            while (j < hi) tmp[k++] = p[j++];
        }
        memcpy(p, tmp, n * sizeof *p);
    }
}

static double step_var(const fit_t *f, size_t j)
{
    return (CP_AT(&f->cov, j, j) + CP_AT(&f->cov, j + 1, j + 1) - 2.0 * CP_AT(&f->cov, j, j + 1)) *
           cp_powi(f->scale, 2);
}

int ge_series_analyse(const ge_daily_point *points, size_t np, const ge_series_config *cfg, ge_series_analysis *out)
{
    if (!cfg || !out || (!points && np)) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    size_t cap = np ? np : 1;
    ge_daily_point *pts = malloc(cap * sizeof *pts), *ptmp = malloc(cap * sizeof *ptmp);
    double *t = malloc(cap * sizeof *t), *ys = malloc(3 * cap * sizeof *ys), *w = malloc(cap * sizeof *w),
           *tmp = malloc(cap * sizeof *tmp);
    size_t *seg = malloc(cap * sizeof *seg), *seg2 = malloc(cap * sizeof *seg2);
    /* Au plus une coupure par point : la liste des coupures est bornée par min(max_steps, n). */
    size_t ncap = (cfg->max_steps < cap ? cfg->max_steps : cap) + 2;
    size_t *cuts = malloc(ncap * sizeof *cuts), *with = malloc(ncap * sizeof *with);
    fit_t fits[3] = {0}, f2 = {0};
    int rc = GC_ERR_NOMEM;
    if (!pts || !ptmp || !t || !ys || !w || !tmp || !seg || !seg2 || !cuts || !with) goto fin;

    size_t n = 0;
    for (size_t i = 0; i < np; i++)
        if (isfinite(points[i].enu[0]) && isfinite(points[i].enu[1]) && isfinite(points[i].enu[2]))
            pts[n++] = points[i];
    if (n < 3) {
        rc = GC_NONE;
        goto fin;
    }
    stable_sort(pts, ptmp, n);
    double sum = -0.0;
    for (size_t i = 0; i < n; i++) {
        t[i] = pts[i].mjd;
        sum += t[i];
    }
    double t0 = sum / (double)n;
    for (int c = 0; c < 3; c++)
        for (size_t i = 0; i < n; i++) ys[c * n + i] = pts[i].enu[c];
    size_t min_side = cfg->min_side > 2 ? cfg->min_side : 2;
    size_t nc = 0, n_seg;
    for (;;) {
        segments(cuts, nc, n, seg);
        n_seg = nc + 1;
        for (int c = 0; c < 3; c++) fit_free(&fits[c]);
        for (int c = 0; c < 3; c++) {
            rc = robust_fit(t, t0, ys + c * n, n, seg, n_seg, w, tmp, &fits[c]);
            if (rc) goto fin;
        }
        if (nc >= cfg->max_steps) break;
        bool have = false;
        size_t bk = 0;
        double bsig = 0.0, bsize = 0.0;
        size_t hi = n > min_side ? n - min_side : 0;
        for (size_t k = min_side; k <= hi; k++) {
            if (k >= n) continue;
            bool dup = false;
            for (size_t q = 0; q < nc; q++) dup |= cuts[q] == k;
            if (dup) continue;
            size_t s = seg[k], left = 0, right = 0;
            for (size_t i = 0; i < k; i++) left += seg[i] == s;
            for (size_t i = k; i < n; i++) right += seg[i] == s;
            if (left < min_side || right < min_side) continue;
            memcpy(with, cuts, nc * sizeof *with);
            with[nc] = k;
            sort_cuts(with, nc + 1);
            segments(with, nc + 1, n, seg2);
            size_t n_seg2 = nc + 2, j = seg2[k - 1];
            double chi2 = 0.0, size2 = 0.0;
            for (int c = 0; c < 3; c++) {
                rc = solve(t, t0, ys + c * n, n, seg2, n_seg2, fits[c].weights, tmp, &f2);
                if (rc == GC_NONE) continue;
                if (rc) goto fin;
                double d = f2.x[j + 1] - f2.x[j];
                double var = (CP_AT(&f2.cov, j, j) + CP_AT(&f2.cov, j + 1, j + 1) - 2.0 * CP_AT(&f2.cov, j, j + 1)) *
                             cp_powi(fits[c].scale, 2);
                chi2 += d * d / fmax(var, 1e-12);
                size2 += d * d;
                fit_free(&f2);
            }
            double sig = sqrt(chi2 / 3.0);
            if (!have || sig > bsig) {
                have = true;
                bk = k;
                bsig = sig;
                bsize = sqrt(size2);
            }
        }
        if (have && bsig > cfg->step_sigma && bsize > cfg->step_min_m) {
            cuts[nc++] = bk;
            sort_cuts(cuts, nc);
        } else {
            break;
        }
    }
    rc = GC_ERR_NOMEM;
    out->steps = malloc((nc ? nc : 1) * sizeof *out->steps);
    out->outliers = malloc(n * sizeof *out->outliers);
    if (!out->steps || !out->outliers) goto fin;
    for (size_t j = 0; j < nc; j++) {
        ge_step *st = &out->steps[j];
        double chi2 = 0.0;
        for (int c = 0; c < 3; c++) {
            const fit_t *f = &fits[c];
            st->delta_enu[c] = f->x[j + 1] - f->x[j];
            chi2 += st->delta_enu[c] * st->delta_enu[c] / fmax(step_var(f, j), 1e-12);
        }
        st->mjd = t[cuts[j]];
        st->significance = sqrt(chi2 / 3.0);
    }
    out->n_steps = nc;
    for (size_t i = 0; i < n; i++) {
        bool o = false;
        for (int c = 0; c < 3 && !o; c++) o = fabs(fits[c].resid[i]) > cfg->outlier_sigma * fits[c].scale;
        if (o) out->outliers[out->n_outliers++] = t[i];
    }
    out->n = n;
    out->span_days = t[n - 1] - t[0];
    size_t last = n_seg - 1;
    for (int c = 0; c < 3; c++) {
        double v = fits[c].x[n_seg];
        out->velocity[c] = v;
        out->velocity_sigma[c] = sqrt(CP_AT(&fits[c].cov, n_seg, n_seg)) * fits[c].scale;
        out->scatter[c] = fits[c].scale;
        out->last_level[c] = fits[c].x[last] + v * (t[n - 1] - t0) / DAYS_PER_YEAR;
    }
    rc = GC_OK;
fin:
    if (rc != GC_OK) ge_series_analysis_free(out);
    for (int c = 0; c < 3; c++) fit_free(&fits[c]);
    fit_free(&f2);
    free(pts);
    free(ptmp);
    free(t);
    free(ys);
    free(w);
    free(tmp);
    free(seg);
    free(seg2);
    free(cuts);
    free(with);
    return rc;
}
