/* LAMBDA : port de crates/gnss-engine/src/lambda.rs.
 *
 * ltdl, gauss, perm, reduction et search sont adaptées de RTKLIB, src/lambda.c (LD, gauss, perm,
 * reduction, search). Copyright (C) 2007-2008 by T.TAKASU, All rights reserved. Licence
 * BSD-2-Clause : texte complet dans THIRD_PARTY.md. */
#include "gnss_engine/ge_lambda.h"

#include <float.h>
#include <math.h>
#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"

#define L(m, i, j) CP_AT(m, i, j)

/* Q = Lᵀ D L ; false si Q n'est pas définie positive. l (n×n) et d (n) fournis. */
static int ltdl(const cp_mat *q, cp_mat *l, double *d)
{
    size_t n = q->nrows;
    cp_mat a = {0};
    int rc = cp_mat_copy(&a, q);
    if (rc) return rc;
    rc = cp_mat_zeros(l, n, n);
    if (rc) {
        cp_mat_free(&a);
        return rc;
    }
    for (size_t i = n; i-- > 0;) {
        d[i] = L(&a, i, i);
        if (d[i] <= 0.0) {
            cp_mat_free(&a);
            return GC_NONE;
        }
        double s = sqrt(d[i]);
        for (size_t j = 0; j <= i; j++) L(l, i, j) = L(&a, i, j) / s;
        for (size_t j = 0; j < i; j++)
            for (size_t k = 0; k <= j; k++) L(&a, j, k) -= L(l, i, k) * L(l, i, j);
        double lii = L(l, i, i);
        for (size_t j = 0; j <= i; j++) L(l, i, j) /= lii;
    }
    cp_mat_free(&a);
    return GC_OK;
}

static void gauss(cp_mat *l, cp_mat *z, size_t i, size_t j)
{
    size_t n = l->nrows;
    double mu = round(L(l, i, j));
    if (mu != 0.0) {
        for (size_t k = i; k < n; k++) {
            double v = L(l, k, i);
            L(l, k, j) -= mu * v;
        }
        for (size_t k = 0; k < n; k++) {
            double v = L(z, k, i);
            L(z, k, j) -= mu * v;
        }
    }
}

static void swapd(double *a, double *b)
{
    double t = *a;
    *a = *b;
    *b = t;
}

static void perm(cp_mat *l, double *d, size_t j, double del, cp_mat *z)
{
    size_t n = l->nrows;
    double eta = d[j] / del;
    double lam = d[j + 1] * L(l, j + 1, j) / del;
    d[j] = eta * d[j + 1];
    d[j + 1] = del;
    for (size_t k = 0; k < j; k++) {
        double a0 = L(l, j, k), a1 = L(l, j + 1, k);
        L(l, j, k) = -L(l, j + 1, j) * a0 + a1;
        L(l, j + 1, k) = eta * a0 + lam * a1;
    }
    L(l, j + 1, j) = lam;
    for (size_t k = j + 2; k < n; k++) swapd(&L(l, k, j), &L(l, k, j + 1));
    for (size_t k = 0; k < n; k++) swapd(&L(z, k, j), &L(z, k, j + 1));
}

static void reduction(cp_mat *l, double *d, cp_mat *z)
{
    size_t n = l->nrows;
    if (n < 2) return;
    long long j = (long long)n - 2, k = (long long)n - 2;
    while (j >= 0) {
        size_t ju = (size_t)j;
        if (j <= k)
            for (size_t i = ju + 1; i < n; i++) gauss(l, z, i, ju);
        double del = d[ju] + L(l, ju + 1, ju) * L(l, ju + 1, ju) * d[ju + 1];
        if (del + 1e-6 < d[ju + 1]) {
            perm(l, d, ju, del, z);
            k = j;
            j = (long long)n - 2;
        } else {
            j -= 1;
        }
    }
}

void ge_lambda_search_free(ge_lambda_search *s)
{
    if (!s) return;
    free(s->cands);
    free(s->dists);
    memset(s, 0, sizeof *s);
}

/* Recherche des m meilleurs candidats sur le bloc (l k×k, d, zs). */
static int search(const cp_mat *l, const double *d, const double *zs, size_t m, size_t max_iter,
                  ge_lambda_search *out)
{
    size_t n = l->nrows;
    int rc = GC_ERR_NOMEM;
    bool complete = false;
    cp_mat s = {0};
    double *dist = calloc(n, sizeof *dist), *zb = calloc(n, sizeof *zb), *z = calloc(n, sizeof *z),
           *step = calloc(n, sizeof *step);
    double *cands = nullptr, *dists = nullptr;
    size_t nc = 0, capc = 0;
    if (!dist || !zb || !z || !step || cp_mat_zeros(&s, n, n)) goto done;
    size_t k = n - 1;
    double maxdist = DBL_MAX;
    size_t imax = 0;
    zb[k] = zs[k];
    z[k] = round(zb[k]);
    double y = zb[k] - z[k];
    step[k] = y >= 0.0 ? 1.0 : -1.0;
    for (size_t it = 0; it < max_iter; it++) {
        double newdist = dist[k] + y * y / d[k];
        if (newdist < maxdist) {
            if (k != 0) {
                k -= 1;
                dist[k] = newdist;
                for (size_t i = 0; i <= k; i++)
                    L(&s, k, i) = L(&s, k + 1, i) + (z[k + 1] - zb[k + 1]) * L(l, k + 1, i);
                zb[k] = zs[k] + L(&s, k, k);
                z[k] = round(zb[k]);
                y = zb[k] - z[k];
                step[k] = y >= 0.0 ? 1.0 : -1.0;
            } else {
                if (nc < m) {
                    if (nc == 0 || newdist > dists[imax]) imax = nc;
                    if (nc == capc) {
                        size_t ncap = capc ? capc * 2 : 4, bytes;
                        if (ncap > m) ncap = m;
                        if (ckd_mul(&bytes, ncap * sizeof(double), n ? n : 1)) goto done;
                        double *nca = realloc(cands, bytes);
                        if (!nca) goto done;
                        cands = nca;
                        double *nd = realloc(dists, ncap * sizeof *nd);
                        if (!nd) goto done;
                        dists = nd;
                        capc = ncap;
                    }
                    memcpy(&cands[nc * n], z, n * sizeof *z);
                    dists[nc] = newdist;
                    nc++;
                } else {
                    if (newdist < dists[imax]) {
                        memcpy(&cands[imax * n], z, n * sizeof *z);
                        dists[imax] = newdist;
                        size_t a = 0;
                        for (size_t i = 0; i < m; i++)
                            if (dists[i] > dists[a]) a = i;
                        imax = a;
                    }
                    maxdist = dists[imax];
                }
                z[0] += step[0];
                y = zb[0] - z[0];
                double sg = step[0] > 0.0 ? 1.0 : step[0] < 0.0 ? -1.0 : 0.0;
                step[0] = -step[0] - sg;
            }
        } else {
            if (k == n - 1) {
                complete = true;
                break;
            }
            k += 1;
            z[k] += step[k];
            y = zb[k] - z[k];
            double sg = step[k] > 0.0 ? 1.0 : step[k] < 0.0 ? -1.0 : 0.0;
            step[k] = -step[k] - sg;
        }
    }
    /* ordre par distance croissante (tri stable, total_cmp) */
    {
        size_t *order = malloc((nc ? nc : 1) * sizeof *order);
        double *oc = malloc((nc ? nc : 1) * (n ? n : 1) * sizeof *oc), *od = malloc((nc ? nc : 1) * sizeof *od);
        if (!order || !oc || !od) {
            free(order);
            free(oc);
            free(od);
            goto done;
        }
        for (size_t i = 0; i < nc; i++) {
            size_t v = i, j = i;
            while (j > 0 && gc_total_cmp(dists[order[j - 1]], dists[v]) > 0) {
                order[j] = order[j - 1];
                j--;
            }
            order[j] = v;
        }
        for (size_t i = 0; i < nc; i++) {
            memcpy(&oc[i * n], &cands[order[i] * n], n * sizeof *oc);
            od[i] = dists[order[i]];
        }
        free(order);
        ge_lambda_search_free(out);
        out->n_cands = nc;
        out->dim = n;
        out->cands = oc;
        out->dists = od;
        out->complete = complete;
    }
    rc = GC_OK;
done:
    cp_mat_free(&s);
    free(dist);
    free(zb);
    free(z);
    free(step);
    free(cands);
    free(dists);
    return rc;
}

double ge_erfc(double x)
{
    double z = fabs(x);
    double t = 1.0 / (1.0 + 0.5 * z);
    double poly =
        -z * z - 1.26551223 +
        t * (1.00002368 +
             t * (0.37409196 +
                  t * (0.09678418 +
                       t * (-0.18628806 +
                            t * (0.27886807 +
                                 t * (-1.13520398 + t * (1.48851587 + t * (-0.82215223 + t * 0.17087277))))))));
    double r = t * exp(poly);
    return x >= 0.0 ? r : 2.0 - r;
}

static const double QA[6] = {-3.969683028665376e1, 2.209460984245205e2, -2.759285104469687e2,
                             1.383577518672690e2, -3.066479806614716e1, 2.506628277459239};
static const double QB[5] = {-5.447609879822406e1, 1.615858368580409e2, -1.556989798598866e2,
                             6.680131188771972e1, -1.328068155288572e1};
static const double QC[6] = {-7.784894002430293e-3, -3.223964580411365e-1, -2.400758277161838,
                             -2.549732539343734,    4.374664141464968,     2.938163982698783};
static const double QD[4] = {7.784695709041462e-3, 3.224671290700398e-1, 2.445134137142996, 3.754408661907416};

static double tail(double q)
{
    return (((((QC[0] * q + QC[1]) * q + QC[2]) * q + QC[3]) * q + QC[4]) * q + QC[5]) /
           ((((QD[0] * q + QD[1]) * q + QD[2]) * q + QD[3]) * q + 1.0);
}

double ge_norm_quantile(double p)
{
    if (!(p > 0.0 && p < 1.0)) return p <= 0.0 ? -INFINITY : INFINITY;
    if (p < 0.02425) return tail(sqrt(-2.0 * log(p)));
    if (p > 1.0 - 0.02425) return -tail(sqrt(-2.0 * log(1.0 - p)));
    double q = p - 0.5;
    double r = q * q;
    return (((((QA[0] * r + QA[1]) * r + QA[2]) * r + QA[3]) * r + QA[4]) * r + QA[5]) * q /
           (((((QB[0] * r + QB[1]) * r + QB[2]) * r + QB[3]) * r + QB[4]) * r + 1.0);
}

double ge_chi2_quantile(size_t k, double p)
{
    switch (k) {
    case 0: return 0.0;
    case 1: return cp_powi(ge_norm_quantile(0.5 + p / 2.0), 2);
    case 2: return -2.0 * log(1.0 - p);
    default: {
        double kf = (double)k;
        double a = 2.0 / (9.0 * kf);
        return kf * cp_powi(1.0 - a + ge_norm_quantile(p) * sqrt(a), 3);
    }
    }
}

static double bootstrap_failure(double d)
{
    if (d <= 0.0) return 0.0;
    return ge_erfc(1.0 / (2.0 * sqrt(2.0 * d)));
}

void ge_decorrelated_free(ge_decorrelated *dc)
{
    if (!dc) return;
    cp_mat_free(&dc->l);
    cp_mat_free(&dc->z);
    free(dc->d);
    free(dc->zhat);
    memset(dc, 0, sizeof *dc);
}

int ge_decorrelate(ge_decorrelated *out, const double *a, size_t n, const cp_mat *q)
{
    if (!out || (!a && n) || !q) return GC_ERR_NULL;
    if (n == 0 || q->nrows != n || q->ncols != n) return GC_NONE;
    for (size_t i = 0; i < n; i++)
        if (!isfinite(a[i])) return GC_NONE;
    ge_decorrelated t = {0};
    t.n = n;
    t.d = calloc(n, sizeof *t.d);
    if (!t.d) return GC_ERR_NOMEM;
    int rc = ltdl(q, &t.l, t.d);
    if (rc) goto fail;
    rc = cp_mat_identity(&t.z, n, n);
    if (rc) goto fail;
    reduction(&t.l, t.d, &t.z);
    for (size_t i = 0; i < n; i++)
        if (!(isfinite(t.d[i]) && t.d[i] > 0.0)) {
            rc = GC_NONE;
            goto fail;
        }
    {
        cp_mat zt = {0}, av = {0}, zh = {0};
        rc = cp_mat_transpose(&zt, &t.z);
        if (!rc) rc = cp_mat_from_col_slice(&av, n, 1, a);
        if (!rc) rc = cp_mat_mul(&zh, &zt, &av);
        cp_mat_free(&zt);
        cp_mat_free(&av);
        if (rc) {
            cp_mat_free(&zh);
            goto fail;
        }
        t.zhat = zh.data; /* n × 1 : le tableau de données est le vecteur */
    }
    ge_decorrelated_free(out);
    *out = t;
    return GC_OK;
fail:
    ge_decorrelated_free(&t);
    return rc;
}

double ge_decorrelated_success_rate(const ge_decorrelated *dc, size_t start)
{
    if (!dc) return NAN;
    double ln = -0.0; /* neutre de Sum pour f64 (Rust) */
    for (size_t i = start < dc->n ? start : dc->n; i < dc->n; i++) ln += log1p(-bootstrap_failure(dc->d[i]));
    return exp(ln);
}

int ge_decorrelated_partial_start(const ge_decorrelated *dc, double p0, size_t *out)
{
    if (!dc || !out) return GC_ERR_NULL;
    double ln = 0.0;
    double ln_p0 = log(gc_clamp(p0, 0.0, 1.0));
    bool found = false;
    for (size_t j = dc->n; j-- > 0;) {
        ln += log1p(-bootstrap_failure(dc->d[j]));
        if (ln >= ln_p0) {
            *out = j;
            found = true;
        } else {
            break;
        }
    }
    return found ? GC_OK : GC_NONE;
}

int ge_decorrelated_search(const ge_decorrelated *dc, size_t start, size_t m, size_t max_iter,
                           ge_lambda_search *out)
{
    if (!dc || !out) return GC_ERR_NULL;
    size_t n = dc->n;
    if (start >= n || m == 0) {
        ge_lambda_search_free(out);
        return GC_OK;
    }
    size_t k = n - start;
    cp_mat l = {0};
    int rc = cp_mat_sub(&l, &dc->l, start, start, k, k);
    if (rc) return rc;
    rc = search(&l, &dc->d[start], &dc->zhat[start], m, max_iter, out);
    cp_mat_free(&l);
    return rc;
}

int ge_decorrelated_rows_of(const ge_decorrelated *dc, size_t start, cp_mat *out)
{
    if (!dc || !out) return GC_ERR_NULL;
    if (start > dc->n) return GC_ERR_ARG;
    cp_mat c = {0};
    int rc = cp_mat_sub(&c, &dc->z, 0, start, dc->n, dc->n - start);
    if (!rc) rc = cp_mat_transpose(out, &c);
    cp_mat_free(&c);
    return rc;
}

int ge_lambda_with(const double *a, size_t n, const cp_mat *q, size_t m, size_t max_iter, ge_lambda_search *out)
{
    if (!out || (!a && n) || !q) return GC_ERR_NULL;
    if (m == 0) return GC_NONE;
    ge_decorrelated dc = {0};
    int rc = ge_decorrelate(&dc, a, n, q);
    if (rc) return rc;
    ge_lambda_search s = {0};
    rc = ge_decorrelated_search(&dc, 0, m, max_iter, &s);
    if (rc) goto done;
    if (s.n_cands == 0) {
        rc = GC_NONE;
        goto done;
    }
    {
        cp_mat zt = {0}, c = {0}, f = {0};
        cp_lu lu = {0};
        rc = cp_mat_transpose(&zt, &dc.z);
        if (!rc) rc = cp_lu_new(&lu, &zt);
        for (size_t i = 0; !rc && i < s.n_cands; i++) {
            rc = cp_mat_from_col_slice(&c, n, 1, &s.cands[i * n]);
            if (!rc) rc = cp_lu_solve(&f, &lu, &c);
            if (!rc)
                for (size_t r = 0; r < n; r++) s.cands[i * n + r] = round(f.data[r]);
        }
        cp_mat_free(&zt);
        cp_mat_free(&c);
        cp_mat_free(&f);
        cp_lu_free(&lu);
    }
    if (rc) goto done;
    ge_lambda_search_free(out);
    *out = s;
    s = (ge_lambda_search){0};
done:
    ge_lambda_search_free(&s);
    ge_decorrelated_free(&dc);
    return rc;
}

int ge_lambda(const double *a, size_t n, const cp_mat *q, size_t m, ge_lambda_search *out)
{
    if (!out) return GC_ERR_NULL;
    ge_lambda_search s = {0};
    int rc = ge_lambda_with(a, n, q, m, GE_MAX_SEARCH_ITER, &s);
    if (rc) return rc;
    if (!s.complete) {
        ge_lambda_search_free(&s);
        return GC_NONE;
    }
    ge_lambda_search_free(out);
    *out = s;
    return GC_OK;
}
