/*
 * Algèbre linéaire : port pas à pas de nalgebra 0.33.3 (Apache-2.0) et du noyau dgemm de
 * matrixmultiply 0.3.11 (MIT ou Apache-2.0), pour des résultats identiques au bit près.
 * nalgebra : texte de la licence dans c_port/engine/LICENSE-nalgebra.txt. matrixmultiply, pris sous MIT :
 * Copyright (c) 2016 - 2023 Ulrik Sverdrup "bluss", (c) 2018 R. Janis Goldschmidt, (c) 2021 DutchGhost ;
 * texte complet dans THIRD_PARTY.md.
 * Voir include/c_port/linalg.h et c_port/README.md.
 */
#include "c_port/linalg.h"

#include <math.h>
#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

/* ---- Allocation ------------------------------------------------------------------------- */
void cp_mat_free(cp_mat *m)
{
    if (!m) return;
    free(m->data);
    m->data = nullptr;
    m->nrows = m->ncols = 0;
}

/* Nouvelle matrice de zéros dans *t (t ne contient rien). */
static int mk(cp_mat *t, size_t r, size_t c)
{
    size_t n;
    t->nrows = r;
    t->ncols = c;
    t->data = nullptr;
    if (ckd_mul(&n, r, c)) return GC_ERR_NOMEM;
    if (n == 0) return GC_OK;
    t->data = calloc(n, sizeof(double));
    return t->data ? GC_OK : GC_ERR_NOMEM;
}

/* Remplace *out par t (out peut être une entrée déjà lue). */
static int give(cp_mat *out, cp_mat *t)
{
    cp_mat_free(out);
    *out = *t;
    return GC_OK;
}

static inline size_t numel(const cp_mat *m) { return m->nrows * m->ncols; }

int cp_mat_zeros(cp_mat *out, size_t r, size_t c)
{
    if (!out) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, r, c);
    if (rc) return rc;
    return give(out, &t);
}

int cp_mat_identity(cp_mat *out, size_t r, size_t c)
{
    if (!out) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, r, c);
    if (rc) return rc;
    for (size_t i = 0; i < r && i < c; i++) CP_AT(&t, i, i) = 1.0;
    return give(out, &t);
}

int cp_mat_from_fn(cp_mat *out, size_t r, size_t c, double (*f)(size_t, size_t, void *), void *ctx)
{
    if (!out || !f) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, r, c);
    if (rc) return rc;
    for (size_t j = 0; j < c; j++)
        for (size_t i = 0; i < r; i++) CP_AT(&t, i, j) = f(i, j, ctx);
    return give(out, &t);
}

int cp_mat_from_row_slice(cp_mat *out, size_t r, size_t c, const double *v)
{
    if (!out || (!v && r && c)) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, r, c);
    if (rc) return rc;
    for (size_t i = 0; i < r; i++)
        for (size_t j = 0; j < c; j++) CP_AT(&t, i, j) = v[i * c + j];
    return give(out, &t);
}

int cp_mat_from_col_slice(cp_mat *out, size_t r, size_t c, const double *v)
{
    if (!out || (!v && r && c)) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, r, c);
    if (rc) return rc;
    if (numel(&t)) memcpy(t.data, v, numel(&t) * sizeof(double));
    return give(out, &t);
}

int cp_mat_from_diagonal(cp_mat *out, const double *v, size_t n)
{
    if (!out || (!v && n)) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, n, n);
    if (rc) return rc;
    for (size_t i = 0; i < n; i++) CP_AT(&t, i, i) = v[i];
    return give(out, &t);
}

int cp_mat_copy(cp_mat *out, const cp_mat *a)
{
    if (!out || !a) return GC_ERR_NULL;
    if (out == a) return GC_OK;
    return cp_mat_from_col_slice(out, a->nrows, a->ncols, a->data);
}

int cp_mat_sub(cp_mat *out, const cp_mat *a, size_t r0, size_t c0, size_t nr, size_t nc)
{
    if (!out || !a) return GC_ERR_NULL;
    size_t re, ce;
    if (ckd_add(&re, r0, nr) || ckd_add(&ce, c0, nc) || re > a->nrows || ce > a->ncols)
        return GC_ERR_ARG;
    cp_mat t;
    int rc = mk(&t, nr, nc);
    if (rc) return rc;
    for (size_t j = 0; j < nc; j++)
        for (size_t i = 0; i < nr; i++) CP_AT(&t, i, j) = CP_AT(a, r0 + i, c0 + j);
    return give(out, &t);
}

/* ---- Terme à terme ----------------------------------------------------------------------- */
int cp_mat_transpose(cp_mat *out, const cp_mat *a)
{
    if (!out || !a) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, a->ncols, a->nrows);
    if (rc) return rc;
    for (size_t j = 0; j < a->ncols; j++)
        for (size_t i = 0; i < a->nrows; i++) CP_AT(&t, j, i) = CP_AT(a, i, j);
    return give(out, &t);
}

static int binop(cp_mat *out, const cp_mat *a, const cp_mat *b, int op)
{
    if (!out || !a || !b) return GC_ERR_NULL;
    if (a->nrows != b->nrows || a->ncols != b->ncols) return GC_ERR_ARG;
    cp_mat t;
    int rc = mk(&t, a->nrows, a->ncols);
    if (rc) return rc;
    for (size_t k = 0; k < numel(a); k++) t.data[k] = op ? a->data[k] - b->data[k] : a->data[k] + b->data[k];
    return give(out, &t);
}
int cp_mat_add(cp_mat *out, const cp_mat *a, const cp_mat *b) { return binop(out, a, b, 0); }
int cp_mat_subm(cp_mat *out, const cp_mat *a, const cp_mat *b) { return binop(out, a, b, 1); }

static int scalop(cp_mat *out, const cp_mat *a, double s, int op)
{
    if (!out || !a) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, a->nrows, a->ncols);
    if (rc) return rc;
    for (size_t k = 0; k < numel(a); k++)
        t.data[k] = op == 0 ? a->data[k] * s : op == 1 ? a->data[k] / s : -a->data[k];
    return give(out, &t);
}
int cp_mat_scale(cp_mat *out, const cp_mat *a, double s) { return scalop(out, a, s, 0); }
int cp_mat_div(cp_mat *out, const cp_mat *a, double s) { return scalop(out, a, s, 1); }
int cp_mat_neg(cp_mat *out, const cp_mat *a) { return scalop(out, a, 0.0, 2); }

/* ---- Produits ---------------------------------------------------------------------------- */
/* `dotx` de nalgebra, chemin dynamique : 8 accumulateurs, puis la queue. */
double cp_dot(const double *x, size_t sx, const double *y, size_t sy, size_t n)
{
    double res = 0.0;
    double acc0 = 0.0, acc1 = 0.0, acc2 = 0.0, acc3 = 0.0, acc4 = 0.0, acc5 = 0.0, acc6 = 0.0,
           acc7 = 0.0;
    size_t i = 0;
    while (n - i >= 8) {
        acc0 += x[i * sx] * y[i * sy];
        acc1 += x[(i + 1) * sx] * y[(i + 1) * sy];
        acc2 += x[(i + 2) * sx] * y[(i + 2) * sy];
        acc3 += x[(i + 3) * sx] * y[(i + 3) * sy];
        acc4 += x[(i + 4) * sx] * y[(i + 4) * sy];
        acc5 += x[(i + 5) * sx] * y[(i + 5) * sy];
        acc6 += x[(i + 6) * sx] * y[(i + 6) * sy];
        acc7 += x[(i + 7) * sx] * y[(i + 7) * sy];
        i += 8;
    }
    res += acc0 + acc4;
    res += acc1 + acc5;
    res += acc2 + acc6;
    res += acc3 + acc7;
    for (size_t k = i; k < n; k++) res += x[k * sx] * y[k * sy];
    return res;
}

double cp_dot_static(const double *x, const double *y, size_t n)
{
    if (n == 2) return x[0] * y[0] + x[1] * y[1];
    if (n == 3) return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
    if (n == 4) {
        double a = x[0] * y[0], b = x[1] * y[1], c = x[2] * y[2], d = x[3] * y[3];
        a += c;
        b += d;
        return a + b;
    }
    return cp_dot(x, 1, y, 1, n);
}

/* Seule la chaîne ci-dessous peut émettre une instruction absente du processeur
 * de base. Le reste du binaire doit rester utilisable sur ARMv7 sans VFPv4. */
#if defined(__arm__) && defined(__linux__)
#include <sys/auxv.h>
double cp_fma_arm(const double *x, size_t pas, const double *y, size_t n);
#define chaine_fma cp_fma_arm
#define CP_FMA_ARM
static bool fma_disponible(void) { return (getauxval(AT_HWCAP) & (1UL << 16)) != 0; }
#elif defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define CP_FMA __attribute__((target("fma"), noinline))
static bool fma_disponible(void) { return __builtin_cpu_supports("fma") != 0; }
#endif

#ifdef CP_FMA
CP_FMA static double chaine_fma(const double *x, size_t pas, const double *y, size_t n)
{
    double s = 0.0;
    for (size_t i = 0; i < n; ++i) s = __builtin_fma(x[i * pas], y[i], s);
    return s;
}
#endif

/* Bloc KC du noyau dgemm de matrixmultiply. */
#define CP_GEMM_KC 256

int cp_mat_mul(cp_mat *out, const cp_mat *a, const cp_mat *b)
{
    if (!out || !a || !b) return GC_ERR_NULL;
    if (a->ncols != b->nrows) return GC_ERR_ARG;
    size_t m = a->nrows, k = a->ncols, n = b->ncols;
    cp_mat t;
    int rc = mk(&t, m, n);
    if (rc) return rc;
    if (m > 5 && n > 5 && k > 5) {
#if defined(CP_FMA) || defined(CP_FMA_ARM)
        const bool materiel = fma_disponible();
#endif
        /* matrixmultiply::dgemm (noyaux FMA : AVX2+FMA, AVX-512, NEON) : par élément, une
         * chaîne s = fma(a, b, s) depuis +0 sur chaque bloc de KC termes, les blocs s'ajoutant
         * à C (β = 1 après le premier). */
        for (size_t j = 0; j < n; j++)
            for (size_t i = 0; i < m; i++) {
                double c = 0.0;
                for (size_t l0 = 0; l0 < k; l0 += CP_GEMM_KC) {
                    size_t l1 = l0 + CP_GEMM_KC < k ? l0 + CP_GEMM_KC : k;
                    double s = 0.0;
#if defined(CP_FMA) || defined(CP_FMA_ARM)
                    if (materiel)
                        s = chaine_fma(&CP_AT(a, i, l0), m, &CP_AT(b, l0, j), l1 - l0);
                    else
#endif
                        for (size_t l = l0; l < l1; l++) s = fma(CP_AT(a, i, l), CP_AT(b, l, j), s);
                    c = l0 == 0 ? s : c + s;
                }
                CP_AT(&t, i, j) = c;
            }
    } else if (k > 0) {
        /* gemv colonne par colonne : y = A[:,0] b0, puis y = A[:,l] bl + y. */
        for (size_t j = 0; j < n; j++) {
            for (size_t i = 0; i < m; i++) CP_AT(&t, i, j) = CP_AT(a, i, 0) * CP_AT(b, 0, j);
            for (size_t l = 1; l < k; l++)
                for (size_t i = 0; i < m; i++)
                    CP_AT(&t, i, j) = CP_AT(a, i, l) * CP_AT(b, l, j) + CP_AT(&t, i, j);
        }
    }
    return give(out, &t);
}

int cp_mat_tr_mul(cp_mat *out, const cp_mat *a, const cp_mat *b)
{
    if (!out || !a || !b) return GC_ERR_NULL;
    if (a->nrows != b->nrows) return GC_ERR_ARG;
    cp_mat t;
    int rc = mk(&t, a->ncols, b->ncols);
    if (rc) return rc;
    for (size_t i = 0; i < a->ncols; i++)
        for (size_t j = 0; j < b->ncols; j++)
            CP_AT(&t, i, j) = cp_dot(&CP_AT(a, 0, i), 1, &CP_AT(b, 0, j), 1, a->nrows);
    return give(out, &t);
}

/* ---- Rust ---------------------------------------------------------------------------------- */
double cp_powi(double x, int n)
{
    bool recip = n < 0;
    double r = 1.0;
    long long b = n;
    if (b < 0) b = -b;
    for (;;) {
        if (b & 1) r *= x;
        b /= 2;
        if (b == 0) break;
        x *= x;
    }
    return recip ? 1.0 / r : r;
}

double cp_signum(double x)
{
    if (isnan(x)) return x;
    return signbit(x) ? -1.0 : 1.0;
}

/* `ComplexField::to_exp` pour un réel : (module, signe). */
static inline void to_exp(double x, double *mod, double *sign)
{
    if (x >= 0.0) {
        *mod = x;
        *sign = 1.0;
    } else {
        *mod = -x;
        *sign = -1.0;
    }
}

/* ---- Cholesky ----------------------------------------------------------------------------- */
int cp_cholesky(cp_mat *chol, const cp_mat *a)
{
    if (!chol || !a) return GC_ERR_NULL;
    if (a->nrows != a->ncols) return GC_ERR_ARG;
    size_t n = a->nrows;
    cp_mat m = {0};
    int rc = cp_mat_copy(&m, a);
    if (rc) return rc;
    for (size_t j = 0; j < n; j++) {
        for (size_t k = 0; k < j; k++) {
            double factor = -CP_AT(&m, j, k);
            for (size_t i = j; i < n; i++) CP_AT(&m, i, j) = factor * CP_AT(&m, i, k) + CP_AT(&m, i, j);
        }
        double diag = CP_AT(&m, j, j);
        if (diag == 0.0 || !(diag >= 0.0)) {
            cp_mat_free(&m);
            return GC_NONE;
        }
        double denom = sqrt(diag);
        CP_AT(&m, j, j) = denom;
        for (size_t i = j + 1; i < n; i++) CP_AT(&m, i, j) /= denom;
    }
    return give(chol, &m);
}

int cp_cholesky_solve(cp_mat *out, const cp_mat *chol, const cp_mat *b)
{
    if (!out || !chol || !b) return GC_ERR_NULL;
    size_t n = chol->nrows;
    if (chol->ncols != n || b->nrows != n) return GC_ERR_ARG;
    cp_mat x = {0};
    int rc = cp_mat_copy(&x, b);
    if (rc) return rc;
    /* Système vide : la copie est le résultat. data est nul, on n'en prend pas l'adresse. */
    if (n == 0) return give(out, &x);
    for (size_t c = 0; c < x.ncols; c++) {
        double *v = &CP_AT(&x, 0, c);
        for (size_t i = 0; i < n; i++) {
            double coeff = v[i] / CP_AT(chol, i, i);
            v[i] = coeff;
            for (size_t r = i + 1; r < n; r++) v[r] = -coeff * CP_AT(chol, r, i) + v[r];
        }
        for (size_t i = n; i-- > 0;) {
            double dot = cp_dot(&CP_AT(chol, i + 1 < n ? i + 1 : i, i), 1, &v[i + 1 < n ? i + 1 : i], 1,
                                n - i - 1);
            v[i] = (v[i] - dot) / CP_AT(chol, i, i);
        }
    }
    return give(out, &x);
}

int cp_cholesky_l(cp_mat *out, const cp_mat *chol)
{
    if (!out || !chol) return GC_ERR_NULL;
    cp_mat t;
    int rc = mk(&t, chol->nrows, chol->ncols);
    if (rc) return rc;
    for (size_t j = 0; j < chol->ncols; j++)
        for (size_t i = j; i < chol->nrows; i++) CP_AT(&t, i, j) = CP_AT(chol, i, j);
    return give(out, &t);
}

/* ---- LU ------------------------------------------------------------------------------------ */
static size_t icamax_col(const cp_mat *m, size_t r0, size_t j)
{
    double best = fabs(CP_AT(m, r0, j));
    size_t bi = 0;
    for (size_t i = r0 + 1; i < m->nrows; i++) {
        double v = fabs(CP_AT(m, i, j));
        if (v > best) {
            best = v;
            bi = i - r0;
        }
    }
    return bi;
}

static void swap_rows_cols(cp_mat *m, size_t r1, size_t r2, size_t c0, size_t c1)
{
    for (size_t j = c0; j < c1; j++) {
        double t = CP_AT(m, r1, j);
        CP_AT(m, r1, j) = CP_AT(m, r2, j);
        CP_AT(m, r2, j) = t;
    }
}

/* `gauss_step` (piv == i) ou `gauss_step_swap`. */
static void gauss_step(cp_mat *m, double diag, size_t i, size_t piv)
{
    size_t nr = m->nrows, nc = m->ncols;
    double inv_diag = 1.0 / diag;
    if (piv != i) {
        double t = CP_AT(m, i, i);
        CP_AT(m, i, i) = CP_AT(m, piv, i);
        CP_AT(m, piv, i) = t;
    }
    for (size_t r = i + 1; r < nr; r++) CP_AT(m, r, i) *= inv_diag;
    for (size_t c = i + 1; c < nc; c++) {
        if (piv != i) {
            double t = CP_AT(m, i, c);
            CP_AT(m, i, c) = CP_AT(m, piv, c);
            CP_AT(m, piv, c) = t;
        }
        double f = -CP_AT(m, i, c);
        for (size_t r = i + 1; r < nr; r++) CP_AT(m, r, c) = f * CP_AT(m, r, i) + CP_AT(m, r, c);
    }
}

void cp_lu_free(cp_lu *f)
{
    if (!f) return;
    cp_mat_free(&f->lu);
    free(f->perm);
    f->perm = nullptr;
    f->nperm = 0;
}

int cp_lu_new(cp_lu *f, const cp_mat *a)
{
    if (!f || !a) return GC_ERR_NULL;
    cp_lu t = {0};
    int rc = cp_mat_copy(&t.lu, a);
    if (rc) return rc;
    size_t mn = a->nrows < a->ncols ? a->nrows : a->ncols;
    if (mn) {
        t.perm = malloc(2 * mn * sizeof(size_t));
        if (!t.perm) {
            cp_lu_free(&t);
            return GC_ERR_NOMEM;
        }
    }
    for (size_t i = 0; i < mn; i++) {
        size_t piv = icamax_col(&t.lu, i, i) + i;
        double diag = CP_AT(&t.lu, piv, i);
        if (diag == 0.0) continue;
        if (piv != i) {
            t.perm[2 * t.nperm] = i;
            t.perm[2 * t.nperm + 1] = piv;
            t.nperm++;
            swap_rows_cols(&t.lu, i, piv, 0, i);
        }
        gauss_step(&t.lu, diag, i, piv);
    }
    cp_lu_free(f);
    *f = t;
    return GC_OK;
}

/* Résolutions triangulaires sur la factorisation (colonne par colonne). */
static void lower_unit_solve(const cp_mat *lu, cp_mat *b)
{
    size_t n = lu->nrows;
    for (size_t c = 0; c < b->ncols; c++) {
        double *v = &CP_AT(b, 0, c);
        for (size_t i = 0; i + 1 < n; i++) {
            double coeff = v[i] / 1.0;
            for (size_t r = i + 1; r < n; r++) v[r] = -coeff * CP_AT(lu, r, i) + v[r];
        }
    }
}

static bool upper_solve(const cp_mat *lu, cp_mat *b)
{
    size_t n = lu->nrows;
    for (size_t c = 0; c < b->ncols; c++) {
        double *v = &CP_AT(b, 0, c);
        for (size_t i = n; i-- > 0;) {
            double diag = CP_AT(lu, i, i);
            if (diag == 0.0) return false;
            double coeff = v[i] / diag;
            v[i] = coeff;
            for (size_t r = 0; r < i; r++) v[r] = -coeff * CP_AT(lu, r, i) + v[r];
        }
    }
    return true;
}

int cp_lu_solve(cp_mat *out, const cp_lu *f, const cp_mat *b)
{
    if (!out || !f || !b) return GC_ERR_NULL;
    size_t n = f->lu.nrows;
    if (n == 0 || f->lu.ncols != n || b->nrows != n) return GC_ERR_ARG;
    cp_mat x = {0};
    int rc = cp_mat_copy(&x, b);
    if (rc) return rc;
    for (size_t k = 0; k < f->nperm; k++) swap_rows_cols(&x, f->perm[2 * k], f->perm[2 * k + 1], 0, x.ncols);
    lower_unit_solve(&f->lu, &x);
    if (!upper_solve(&f->lu, &x)) {
        cp_mat_free(&x);
        return GC_NONE;
    }
    return give(out, &x);
}

/* ---- Inverse ------------------------------------------------------------------------------- */
static bool inverse4(const double *m, cp_mat *out)
{
    double cofactor00 = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] +
                        m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    double cofactor01 = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] -
                        m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    double cofactor02 = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] +
                        m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    double cofactor03 = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] -
                        m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    double det = m[0] * cofactor00 + m[1] * cofactor01 + m[2] * cofactor02 + m[3] * cofactor03;
    if (det == 0.0) return false;
#define O(i, j) CP_AT(out, i, j)
    O(0, 0) = cofactor00;
    O(1, 0) = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] -
              m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    O(2, 0) = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] +
              m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    O(3, 0) = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] -
              m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    O(0, 1) = cofactor01;
    O(1, 1) = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] +
              m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    O(2, 1) = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] -
              m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    O(3, 1) = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] +
              m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    O(0, 2) = cofactor02;
    O(1, 2) = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] -
              m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    O(2, 2) = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] +
              m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    O(0, 3) = cofactor03;
    O(3, 2) = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] -
              m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    O(1, 3) = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] +
              m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    O(2, 3) = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] -
              m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    O(3, 3) = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] +
              m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
#undef O
    double inv_det = 1.0 / det;
    for (size_t j = 0; j < 4; j++)
        for (size_t i = 0; i < 4; i++) CP_AT(out, i, j) *= inv_det;
    return true;
}

/* `lu::try_invert_to` (dimension 5 et plus). */
static bool invert_lu(cp_mat *mat, cp_mat *out)
{
    size_t n = mat->nrows;
    for (size_t i = 0; i < n; i++) {
        size_t piv = icamax_col(mat, i, i) + i;
        double diag = CP_AT(mat, piv, i);
        if (diag == 0.0) return false;
        if (piv != i) {
            swap_rows_cols(out, i, piv, 0, out->ncols);
            swap_rows_cols(mat, i, piv, 0, i);
        }
        gauss_step(mat, diag, i, piv);
    }
    lower_unit_solve(mat, out);
    return upper_solve(mat, out);
}

int cp_mat_try_inverse(cp_mat *out, const cp_mat *a)
{
    if (!out || !a) return GC_ERR_NULL;
    if (a->nrows != a->ncols) return GC_ERR_ARG;
    size_t n = a->nrows;
    cp_mat t = {0};
    int rc = cp_mat_copy(&t, a);
    if (rc) return rc;
    bool ok = true;
    if (n == 1) {
        double d = t.data[0];
        if (d == 0.0)
            ok = false;
        else
            t.data[0] = 1.0 / d;
    } else if (n == 2) {
        double m11 = CP_AT(a, 0, 0), m12 = CP_AT(a, 0, 1), m21 = CP_AT(a, 1, 0), m22 = CP_AT(a, 1, 1);
        double det = m11 * m22 - m21 * m12;
        if (det == 0.0)
            ok = false;
        else {
            CP_AT(&t, 0, 0) = m22 / det;
            CP_AT(&t, 0, 1) = -m12 / det;
            CP_AT(&t, 1, 0) = -m21 / det;
            CP_AT(&t, 1, 1) = m11 / det;
        }
    } else if (n == 3) {
        double m11 = CP_AT(a, 0, 0), m12 = CP_AT(a, 0, 1), m13 = CP_AT(a, 0, 2);
        double m21 = CP_AT(a, 1, 0), m22 = CP_AT(a, 1, 1), m23 = CP_AT(a, 1, 2);
        double m31 = CP_AT(a, 2, 0), m32 = CP_AT(a, 2, 1), m33 = CP_AT(a, 2, 2);
        double minor_m12_m23 = m22 * m33 - m32 * m23;
        double minor_m11_m23 = m21 * m33 - m31 * m23;
        double minor_m11_m22 = m21 * m32 - m31 * m22;
        double det = m11 * minor_m12_m23 - m12 * minor_m11_m23 + m13 * minor_m11_m22;
        if (det == 0.0)
            ok = false;
        else {
            CP_AT(&t, 0, 0) = minor_m12_m23 / det;
            CP_AT(&t, 0, 1) = (m13 * m32 - m33 * m12) / det;
            CP_AT(&t, 0, 2) = (m12 * m23 - m22 * m13) / det;
            CP_AT(&t, 1, 0) = -minor_m11_m23 / det;
            CP_AT(&t, 1, 1) = (m11 * m33 - m31 * m13) / det;
            CP_AT(&t, 1, 2) = (m13 * m21 - m23 * m11) / det;
            CP_AT(&t, 2, 0) = minor_m11_m22 / det;
            CP_AT(&t, 2, 1) = (m12 * m31 - m32 * m11) / det;
            CP_AT(&t, 2, 2) = (m11 * m22 - m21 * m12) / det;
        }
    } else if (n == 4) {
        ok = inverse4(a->data, &t);
    } else if (n >= 5) {
        cp_mat o = {0};
        rc = cp_mat_identity(&o, n, n);
        if (rc) {
            cp_mat_free(&t);
            return rc;
        }
        ok = invert_lu(&t, &o);
        cp_mat_free(&t);
        t = o;
    }
    if (!ok) {
        cp_mat_free(&t);
        return GC_NONE;
    }
    return give(out, &t);
}

/* `camax()` : pli de `simd_max` (simba : `if a >= b { a } else { b }`), qui n'est pas fmax : un
 * NaN rencontré devient l'accumulateur, puis le terme suivant le remplace. */
static double camax(const cp_mat *m)
{
    double a = fabs(m->data[0]);
    for (size_t k = 1; k < numel(m); k++) {
        double b = fabs(m->data[k]);
        a = a >= b ? a : b;
    }
    return a;
}

/* ---- SVD ----------------------------------------------------------------------------------- */
/* `norm_squared` d'un vecteur contigu. */
static double norm_sq(const double *x, size_t n)
{
    double res = 0.0;
    res += cp_dot(x, 1, x, 1, n);
    return res;
}

/* `householder::reflection_axis_mut` sur x[0..n] (pas sx). */
static double reflection_axis(double *x, size_t sx, size_t n, bool *not_zero)
{
    double sq = 0.0;
    sq += cp_dot(x, sx, x, sx, n);
    double norm = sqrt(sq);
    double mod, sign;
    to_exp(x[0], &mod, &sign);
    double signed_norm = sign * norm;
    double factor = (sq + mod * norm) * 2.0;
    x[0] += signed_norm;
    if (factor != 0.0) {
        double f = sqrt(factor);
        for (size_t k = 0; k < n; k++) x[k * sx] /= f;
        double nn = 0.0;
        nn += cp_dot(x, sx, x, sx, n);
        nn = sqrt(nn);
        for (size_t k = 0; k < n; k++) x[k * sx] /= nn;
        *not_zero = true;
        return -signed_norm;
    }
    *not_zero = false;
    return signed_norm;
}

/* `Reflection::reflect_with_sign` sur les colonnes c0..c1 de m, lignes r0..r0+n, axe ax. */
static void reflect_cols(cp_mat *m, size_t r0, size_t c0, size_t c1, const double *ax, size_t n,
                         double sign)
{
    for (size_t c = c0; c < c1; c++) {
        double m_two = sign * -2.0;
        double *col = &CP_AT(m, r0, c);
        double factor = (cp_dot(ax, 1, col, 1, n) - 0.0) * m_two;
        for (size_t k = 0; k < n; k++) col[k] = factor * ax[k] + sign * col[k];
    }
}

/* `Reflection::reflect_rows_with_sign` sur le bloc lignes r0..r1, colonnes c0..c0+n de m. */
static void reflect_rows(cp_mat *m, size_t r0, size_t r1, size_t c0, const double *ax, size_t n,
                         double *work, double sign)
{
    size_t nr = r1 - r0;
    /* work = lhs * axis (gemv, chemin « petit ») */
    for (size_t i = 0; i < nr; i++) work[i] = CP_AT(m, r0 + i, c0) * ax[0];
    for (size_t j = 1; j < n; j++)
        for (size_t i = 0; i < nr; i++) work[i] = CP_AT(m, r0 + i, c0 + j) * ax[j] + work[i];
    double m_two = sign * -2.0;
    for (size_t j = 0; j < n; j++) {
        double a = m_two * ax[j];
        for (size_t i = 0; i < nr; i++)
            CP_AT(m, r0 + i, c0 + j) = a * work[i] + sign * CP_AT(m, r0 + i, c0 + j);
    }
}

typedef struct {
    double c, s;
} givens;

static bool cancel_y(double v0, double v1, givens *g, double *r)
{
    if (v1 == 0.0) return false;
    double mod0, sign0;
    to_exp(v0, &mod0, &sign0);
    double denom = sqrt(mod0 * mod0 + v1 * v1);
    g->c = mod0 / denom;
    g->s = -v1 / (sign0 * denom);
    *r = sign0 * denom;
    return true;
}

static bool cancel_x(double v0, double v1, givens *g, double *r)
{
    if (v0 == 0.0) return false;
    double mod1, sign1;
    to_exp(v1, &mod1, &sign1);
    double denom = sqrt(mod1 * mod1 + v0 * v0);
    g->c = mod1 / denom;
    g->s = (v0 * sign1) / denom;
    *r = sign1 * denom;
    return true;
}

/* `GivensRotation::new(c, s)` : rotation et norme (identité, 0 si le dénominateur est nul). */
static givens givens_new(double c, double s, double *norm)
{
    double mod0, sign0;
    to_exp(c, &mod0, &sign0);
    double denom = sqrt(mod0 * mod0 + s * s);
    if (denom > 0.0) {
        double nrm = sign0 * denom;
        *norm = nrm;
        return (givens){mod0 / denom, s / nrm};
    }
    *norm = 0.0;
    return (givens){1.0, 0.0};
}

static givens ginv(givens g) { return (givens){g.c, -g.s}; }

/* `rotate` sur les lignes r1, r2 de m (toutes les colonnes). */
static void rot_rows(givens g, cp_mat *m, size_t r1, size_t r2)
{
    for (size_t j = 0; j < m->ncols; j++) {
        double a = CP_AT(m, r1, j), b = CP_AT(m, r2, j);
        CP_AT(m, r1, j) = a * g.c - g.s * b;
        CP_AT(m, r2, j) = g.s * a + b * g.c;
    }
}

/* `rotate_rows` sur les colonnes c1, c2 de m (toutes les lignes). */
static void rot_cols(givens g, cp_mat *m, size_t c1, size_t c2)
{
    for (size_t j = 0; j < m->nrows; j++) {
        double a = CP_AT(m, j, c1), b = CP_AT(m, j, c2);
        CP_AT(m, j, c1) = a * g.c + g.s * b;
        CP_AT(m, j, c2) = -g.s * a + b * g.c;
    }
}

typedef struct {
    double *d, *f; /* diagonale, sur-diagonale */
    cp_mat *u, *vt;
    bool upper;
} svd_ctx;

static void cancel_horizontal(svd_ctx *x, size_t i, size_t end)
{
    double v0 = x->f[i], v1 = x->d[i + 1];
    x->f[i] = 0.0;
    for (size_t k = i; k < end; k++) {
        givens g;
        double norm;
        if (!cancel_x(v0, v1, &g, &norm)) break;
        x->d[k + 1] = norm;
        if (x->upper)
            rot_cols(ginv(g), x->u, i, k + 1);
        else
            rot_rows(g, x->vt, i, k + 1);
        if (k + 1 != end) {
            v0 = -g.s * x->f[k + 1];
            v1 = x->d[k + 2];
            x->f[k + 1] *= g.c;
        }
    }
}

static void cancel_vertical(svd_ctx *x, size_t i)
{
    double v0 = x->d[i], v1 = x->f[i];
    x->f[i] = 0.0;
    for (size_t k = i + 1; k-- > 0;) {
        givens g;
        double norm;
        if (!cancel_y(v0, v1, &g, &norm)) break;
        x->d[k] = norm;
        if (x->upper)
            rot_rows(g, x->vt, k, i + 1);
        else
            rot_cols(ginv(g), x->u, k, i + 1);
        if (k > 0) {
            v0 = x->d[k - 1];
            v1 = g.s * x->f[k - 1];
            x->f[k - 1] *= g.c;
        }
    }
}

static void delimit(svd_ctx *x, size_t end, double eps, size_t *ostart, size_t *oend)
{
    size_t n = end;
    while (n > 0) {
        size_t m = n - 1;
        if (x->f[m] == 0.0 || fabs(x->f[m]) <= eps * (fabs(x->d[n]) + fabs(x->d[m]))) {
            x->f[m] = 0.0;
        } else if (fabs(x->d[m]) <= eps) {
            x->d[m] = 0.0;
            cancel_horizontal(x, m, m + 1);
            if (m != 0) cancel_vertical(x, m - 1);
        } else if (fabs(x->d[n]) <= eps) {
            x->d[n] = 0.0;
            cancel_vertical(x, m);
        } else {
            break;
        }
        n -= 1;
    }
    if (n == 0) {
        *ostart = *oend = 0;
        return;
    }
    size_t new_start = n - 1;
    while (new_start > 0) {
        size_t m = new_start - 1;
        if (fabs(x->f[m]) <= eps * (fabs(x->d[new_start]) + fabs(x->d[m]))) {
            x->f[m] = 0.0;
            break;
        } else if (fabs(x->d[m]) <= eps) {
            x->d[m] = 0.0;
            cancel_horizontal(x, m, n);
            if (m != 0) cancel_vertical(x, m - 1);
            break;
        }
        new_start -= 1;
    }
    *ostart = new_start;
    *oend = n;
}

static double wilkinson_shift(double tmm, double tnn, double tmn)
{
    double sq_tmn = tmn * tmn;
    if (sq_tmn != 0.0) {
        double d = (tmm - tnn) * 0.5;
        return tnn - sq_tmn / (d + cp_signum(d) * sqrt(d * d + sq_tmn));
    }
    return tnn;
}

void cp_svd_free(cp_svd *s)
{
    if (!s) return;
    cp_mat_free(&s->u);
    cp_mat_free(&s->v_t);
    free(s->sv);
    s->sv = nullptr;
    s->n = 0;
}

/* Garde-fou propre au C : nalgebra (max_niter = 0) boucle sans fin sur une entrée NaN. */
#define CP_SVD_MAX_ITER 1000000u

int cp_svd_new(cp_svd *out, const cp_mat *a)
{
    if (!out || !a) return GC_ERR_NULL;
    size_t nr = a->nrows, nc = a->ncols;
    if (nr == 0 || nc == 0) return GC_ERR_ARG;
    size_t dim = nr < nc ? nr : nc;
    const double eps = 2.220446049250313e-16 * 5.0;
    cp_mat m = {0}, u = {0}, vt = {0};
    double *d = nullptr, *f = nullptr, *work = nullptr, *axp = nullptr, *raw_d = nullptr,
           *raw_f = nullptr;
    size_t *idx = nullptr;
    int rc = cp_mat_copy(&m, a);
    if (rc) goto fail;
    rc = GC_ERR_NOMEM;
    d = calloc(dim, sizeof *d);
    f = calloc(dim, sizeof *f);
    raw_d = calloc(dim, sizeof *raw_d);
    raw_f = calloc(dim, sizeof *raw_f);
    work = calloc(nr > nc ? nr : nc, sizeof *work);
    axp = calloc(nc, sizeof *axp);
    idx = calloc(dim, sizeof *idx);
    if (!d || !f || !raw_d || !raw_f || !work || !axp || !idx) goto fail;

    /* m_amax = camax() */
    double amax = camax(&m);
    if (amax != 0.0)
        for (size_t k = 0; k < numel(&m); k++) m.data[k] /= amax;

    /* Bidiagonal::new */
    bool upper = nr >= nc;
    {
        /* clear_column(icol, shift) / clear_row(irow, shift) */
#define CLEAR_COL(icol, shift, dst)                                                            \
    do {                                                                                       \
        size_t r0_ = (icol) + (shift);                                                         \
        bool nz_;                                                                              \
        double rn_ = reflection_axis(&CP_AT(&m, r0_, icol), 1, nr - r0_, &nz_);              \
        if (nz_) reflect_cols(&m, r0_, (icol) + 1, nc, &CP_AT(&m, r0_, icol), nr - r0_,       \
                              cp_signum(rn_));                                                 \
        (dst) = rn_;                                                                           \
    } while (0)
#define CLEAR_ROW(irow, shift, dst)                                                            \
    do {                                                                                       \
        size_t c0_ = (irow) + (shift), n_ = nc - c0_;                                          \
        for (size_t k_ = 0; k_ < n_; k_++) axp[c0_ + k_] = CP_AT(&m, irow, c0_ + k_);           \
        bool nz_;                                                                              \
        double rn_ = reflection_axis(&axp[c0_], 1, n_, &nz_);                                  \
        if (nz_) reflect_rows(&m, (irow) + 1, nr, c0_, &axp[c0_], n_, &work[(irow) + 1],       \
                              cp_signum(rn_));                                                 \
        for (size_t k_ = 0; k_ < n_; k_++) CP_AT(&m, irow, c0_ + k_) = axp[c0_ + k_];           \
        (dst) = rn_;                                                                           \
    } while (0)
        if (upper) {
            for (size_t ite = 0; ite + 1 < dim; ite++) {
                CLEAR_COL(ite, 0, raw_d[ite]);
                CLEAR_ROW(ite, 1, raw_f[ite]);
            }
            CLEAR_COL(dim - 1, 0, raw_d[dim - 1]);
        } else {
            for (size_t ite = 0; ite + 1 < dim; ite++) {
                CLEAR_ROW(ite, 0, raw_d[ite]);
                CLEAR_COL(ite, 1, raw_f[ite]);
            }
            CLEAR_ROW(dim - 1, 0, raw_d[dim - 1]);
        }
#undef CLEAR_COL
#undef CLEAR_ROW
    }

    /* u() */
    rc = cp_mat_identity(&u, nr, dim);
    if (rc) goto fail;
    {
        size_t shift = upper ? 0 : 1;
        for (size_t i = dim - shift; i-- > 0;) {
            const double *ax = &CP_AT(&m, i + shift, i);
            size_t n = nr - i - shift;
            if (norm_sq(ax, n) == 0.0) continue;
            double sign = upper ? cp_signum(raw_d[i]) : cp_signum(raw_f[i]);
            reflect_cols(&u, i + shift, i, dim, ax, n, sign);
        }
    }
    /* v_t() */
    rc = cp_mat_identity(&vt, dim, nc);
    if (rc) goto fail;
    {
        size_t shift = upper ? 1 : 0;
        double *w = calloc(dim, sizeof *w);
        double *ap = calloc(nc, sizeof *ap);
        if (!w || !ap) {
            free(w);
            free(ap);
            rc = GC_ERR_NOMEM;
            goto fail;
        }
        for (size_t i = dim - shift; i-- > 0;) {
            size_t c0 = i + shift, n = nc - c0;
            for (size_t k = 0; k < n; k++) ap[c0 + k] = CP_AT(&m, i, c0 + k);
            if (norm_sq(&ap[c0], n) == 0.0) continue;
            double sign = upper ? cp_signum(raw_f[i]) : cp_signum(raw_d[i]);
            reflect_rows(&vt, i, dim, c0, &ap[c0], n, &w[i], sign);
        }
        free(w);
        free(ap);
    }
    for (size_t k = 0; k < dim; k++) d[k] = fabs(raw_d[k]);
    for (size_t k = 0; k + 1 < dim; k++) f[k] = fabs(raw_f[k]);

    svd_ctx x = {d, f, &u, &vt, upper};
    size_t start, end;
    delimit(&x, dim - 1, eps, &start, &end);
    unsigned long niter = 0;
    while (end != start) {
        size_t subdim = end - start + 1;
        if (subdim > 2) {
            size_t mm = end - 1, n = end;
            double dm = d[mm], dn = d[n], fm = f[mm];
            double tmm = dm * dm + f[mm - 1] * f[mm - 1];
            double tmn = dm * fm;
            double tnn = dn * dn + fm * fm;
            double shift = wilkinson_shift(tmm, tnn, tmn);
            double vx = d[start] * d[start] - shift, vy = d[start] * f[start];
            for (size_t k = start; k < n; k++) {
                double m12 = k == n - 1 ? 0.0 : f[k + 1];
                double s[2][3] = {{d[k], f[k], 0.0}, {0.0, d[k + 1], m12}};
                givens r1, r2;
                double norm1, norm2;
                if (!cancel_y(vx, vy, &r1, &norm1)) break;
                {
                    givens g = ginv(r1);
                    for (int j = 0; j < 2; j++) {
                        double a0 = s[j][0], b0 = s[j][1];
                        s[j][0] = a0 * g.c + g.s * b0;
                        s[j][1] = -g.s * a0 + b0 * g.c;
                    }
                }
                if (k > start) f[k - 1] = norm1;
                if (!cancel_y(s[0][0], s[1][0], &r2, &norm2)) {
                    r2 = (givens){1.0, 0.0};
                    norm2 = s[0][0];
                }
                for (int j = 1; j < 3; j++) {
                    double a0 = s[0][j], b0 = s[1][j];
                    s[0][j] = a0 * r2.c - r2.s * b0;
                    s[1][j] = r2.s * a0 + b0 * r2.c;
                }
                s[0][0] = norm2;
                rot_rows(upper ? r1 : r2, &vt, k, k + 1);
                rot_cols(ginv(upper ? r2 : r1), &u, k, k + 1);
                d[k] = s[0][0];
                d[k + 1] = s[1][1];
                f[k] = s[0][1];
                if (k != n - 1) f[k + 1] = s[1][2];
                vx = s[0][1];
                vy = s[0][2];
            }
        } else if (subdim == 2) {
            double m11 = d[start], m12 = f[start], m22 = d[start + 1];
            double denom = hypot(m11 + m22, m12) + hypot(m11 - m22, m12);
            double v1 = m11 * m22 * 2.0 / denom;
            double v2 = 0.5 * denom;
            double sgn_v, sgn_u;
            givens csv = givens_new(m11 * m12, v1 * v1 - m11 * m11, &sgn_v);
            v1 *= sgn_v;
            v2 *= sgn_v;
            double cu = (m11 * csv.c + m12 * csv.s) / v1;
            double su = (m22 * csv.s) / v1;
            givens csu = givens_new(cu, su, &sgn_u);
            v1 *= sgn_u;
            v2 *= sgn_u;
            d[start] = v1;
            d[start + 1] = v2;
            f[start] = 0.0;
            rot_cols(upper ? csu : csv, &u, start, start + 1);
            rot_rows(ginv(upper ? csv : csu), &vt, start, start + 1);
            end -= 1;
        }
        delimit(&x, end, eps, &start, &end);
        if (++niter >= CP_SVD_MAX_ITER) {
            rc = GC_ERR_ARG;
            goto fail;
        }
    }
    for (size_t k = 0; k < dim; k++) d[k] *= amax;
    for (size_t i = 0; i < dim; i++)
        if (d[i] < 0.0) {
            d[i] = -d[i];
            for (size_t r = 0; r < nr; r++) CP_AT(&u, r, i) = -CP_AT(&u, r, i);
        }

    /* sort_by_singular_values : décroissant ; une valeur NaN fait paniquer nalgebra. */
    for (size_t k = 0; k < dim; k++) {
        if (isnan(d[k])) {
            rc = GC_ERR_ARG;
            goto fail;
        }
        idx[k] = k;
    }
    for (size_t k = 1; k < dim; k++) { /* insertion, stable */
        size_t v = idx[k], j = k;
        while (j > 0 && d[idx[j - 1]] < d[v]) {
            idx[j] = idx[j - 1];
            j--;
        }
        idx[j] = v;
    }
    {
        cp_svd s = {0};
        rc = mk(&s.u, nr, dim);
        if (!rc) rc = mk(&s.v_t, dim, nc);
        s.sv = calloc(dim, sizeof *s.sv);
        if (rc || !s.sv) {
            cp_svd_free(&s);
            rc = rc ? rc : GC_ERR_NOMEM;
            goto fail;
        }
        s.n = dim;
        for (size_t k = 0; k < dim; k++) {
            s.sv[k] = d[idx[k]];
            for (size_t r = 0; r < nr; r++) CP_AT(&s.u, r, k) = CP_AT(&u, r, idx[k]);
            for (size_t c = 0; c < nc; c++) CP_AT(&s.v_t, k, c) = CP_AT(&vt, idx[k], c);
        }
        cp_svd_free(out);
        *out = s;
    }
    rc = GC_OK;
fail:
    cp_mat_free(&m);
    cp_mat_free(&u);
    cp_mat_free(&vt);
    free(d);
    free(f);
    free(raw_d);
    free(raw_f);
    free(work);
    free(axp);
    free(idx);
    return rc;
}

int cp_svd_solve(cp_mat *out, const cp_svd *s, const cp_mat *b, double eps)
{
    if (!out || !s || !b) return GC_ERR_NULL;
    if (eps < 0.0) return GC_ERR_ARG;
    if (b->nrows != s->u.nrows) return GC_ERR_ARG;
    cp_mat utb = {0};
    int rc = cp_mat_tr_mul(&utb, &s->u, b);
    if (rc) return rc;
    for (size_t j = 0; j < utb.ncols; j++)
        for (size_t i = 0; i < s->n; i++) {
            double val = s->sv[i];
            CP_AT(&utb, i, j) = val > eps ? CP_AT(&utb, i, j) / val : 0.0;
        }
    rc = cp_mat_tr_mul(out, &s->v_t, &utb);
    cp_mat_free(&utb);
    return rc;
}

/* ---- Cholesky::inverse (lot 2b) ------------------------------------------------------------ */
int cp_cholesky_inverse(cp_mat *out, const cp_mat *chol)
{
    if (!out || !chol) return GC_ERR_NULL;
    if (chol->nrows != chol->ncols) return GC_ERR_ARG;
    cp_mat id = {0};
    int rc = cp_mat_identity(&id, chol->nrows, chol->ncols);
    if (rc) return rc;
    rc = cp_cholesky_solve(out, chol, &id);
    cp_mat_free(&id);
    return rc;
}

/* ---- Valeurs propres symétriques (lot 2b) ------------------------------------------------- */
/* Garde-fou propre au C : nalgebra (max_niter = 0) ne borne pas la boucle. */
#define CP_EIG_MAX_ITER 1000000u

/* `SymmetricTridiagonal::new` sur m (n × n, triangle inférieur), puis `unpack_tridiagonal` :
 * diagonale dans diag[0..n), |hors-diagonale| dans off[0..n-1). p : n-1 doubles de travail. */
static void sym_tridiagonal(cp_mat *m, double *diag, double *off, double *p)
{
    size_t n = m->nrows;
    for (size_t i = 0; i + 1 < n; i++) {
        size_t r0 = i + 1, k = n - r0;
        double *axis = &CP_AT(m, r0, i);
        bool not_zero;
        off[i] = reflection_axis(axis, 1, k, &not_zero);
        if (!not_zero) continue;
        double *q = p + i; /* p.rows_range_mut(i..), longueur k */
#define SUB(r, c) CP_AT(m, r0 + (r), r0 + (c))
        /* q.hegemv(2, M, axis, 0) : seul le triangle inférieur de M est lu. */
        for (size_t r = 0; r < k; r++) q[r] = (2.0 * axis[0]) * SUB(r, 0);
        q[0] += 2.0 * cp_dot(k > 1 ? &SUB(1, 0) : &SUB(0, 0), 1, k > 1 ? &axis[1] : axis, 1, k - 1);
        for (size_t j = 1; j < k; j++) {
            double d = cp_dot(&SUB(j, j), 1, &axis[j], 1, k - j);
            double val = axis[j];
            q[j] += 2.0 * d;
            for (size_t r = j + 1; r < k; r++) q[r] = (2.0 * val) * SUB(r, j) + q[r];
        }
        double dot = cp_dot(axis, 1, q, 1, k);
        /* M.hegerc(−1, q, axis, 1) ; M.hegerc(−1, axis, q, 1) ; M.hegerc(2 dot, axis, axis, 1). */
        for (size_t j = 0; j < k; j++) {
            double a = -1.0 * axis[j];
            for (size_t r = j; r < k; r++) SUB(r, j) = a * q[r] + SUB(r, j);
        }
        for (size_t j = 0; j < k; j++) {
            double a = -1.0 * q[j];
            for (size_t r = j; r < k; r++) SUB(r, j) = a * axis[r] + SUB(r, j);
        }
        double two_dot = dot * 2.0;
        for (size_t j = 0; j < k; j++) {
            double a = two_dot * axis[j];
            for (size_t r = j; r < k; r++) SUB(r, j) = a * axis[r] + SUB(r, j);
        }
#undef SUB
    }
    for (size_t i = 0; i < n; i++) diag[i] = CP_AT(m, i, i);
    for (size_t i = 0; i + 1 < n; i++) off[i] = fabs(off[i]);
}

/* `SymmetricEigen::delimit_subproblem`. */
static void eig_delimit(const double *diag, double *off, size_t end, double eps, size_t *ostart, size_t *oend)
{
    size_t n = end;
    while (n > 0) {
        size_t m = n - 1;
        if (fabs(off[m]) > eps * (fabs(diag[n]) + fabs(diag[m]))) break;
        n--;
    }
    if (n == 0) {
        *ostart = 0;
        *oend = 0;
        return;
    }
    size_t new_start = n - 1;
    while (new_start > 0) {
        size_t m = new_start - 1;
        if (off[m] == 0.0 || fabs(off[m]) <= eps * (fabs(diag[new_start]) + fabs(diag[m]))) {
            off[m] = 0.0;
            break;
        }
        new_start--;
    }
    *ostart = new_start;
    *oend = n;
}

int cp_symmetric_eigenvalues(cp_mat *out, const cp_mat *a)
{
    if (!out || !a) return GC_ERR_NULL;
    size_t dim = a->nrows;
    if (dim == 0 || a->ncols != dim) return GC_ERR_ARG;
    const double eps = 2.220446049250313e-16;
    cp_mat m = {0}, res = {0};
    double *off = nullptr, *p = nullptr;
    int rc = cp_mat_copy(&m, a);
    if (rc) return rc;
    rc = mk(&res, dim, 1);
    if (rc) goto fin;
    rc = GC_ERR_NOMEM;
    off = calloc(dim, sizeof *off);
    p = calloc(dim, sizeof *p);
    if (!off || !p) goto fin;
    double *diag = res.data;

    double amax = camax(&m);
    if (amax != 0.0)
        for (size_t k = 0; k < numel(&m); k++) m.data[k] /= amax;
    sym_tridiagonal(&m, diag, off, p);

    if (dim > 1) {
        size_t start, end, niter = 0;
        eig_delimit(diag, off, dim - 1, eps, &start, &end);
        while (end != start) {
            size_t subdim = end - start + 1;
            if (subdim > 2) {
                size_t mm = end - 1, n = end;
                double vx = diag[start] - wilkinson_shift(diag[mm], diag[n], off[mm]), vy = off[start];
                for (size_t i = start; i < n; i++) {
                    size_t j = i + 1;
                    givens rot;
                    double norm;
                    if (!cancel_y(vx, vy, &rot, &norm)) break;
                    if (i > start) off[i - 1] = norm;
                    double mii = diag[i], mjj = diag[j], mij = off[i];
                    double cc = rot.c * rot.c, ss = rot.s * rot.s, cs = rot.c * rot.s;
                    double b = cs * 2.0 * mij;
                    diag[i] = (cc * mii + ss * mjj) - b;
                    diag[j] = (ss * mii + cc * mjj) + b;
                    off[i] = cs * (mii - mjj) + mij * (cc - ss);
                    if (i != n - 1) {
                        vx = off[i];
                        vy = -rot.s * off[i + 1];
                        off[i + 1] *= rot.c;
                    }
                }
                if (fabs(off[mm]) <= eps * (fabs(diag[mm]) + fabs(diag[n]))) end--;
            } else {
                /* Matrix2::eigenvalues (compute_2x2_eigvals) ; nalgebra panique (unwrap) si le
                 * discriminant n'est pas >= 0 (NaN). */
                double h00 = diag[start], h01 = off[start], h10 = off[start], h11 = diag[start + 1];
                double val = (h00 - h11) * 0.5;
                double discr = h10 * h01 + val * val;
                if (!(discr >= 0.0)) {
                    rc = GC_ERR_ARG;
                    goto fin;
                }
                double sq = sqrt(discr), half_tra = (h00 + h11) * 0.5;
                diag[start] = half_tra + sq;
                diag[start + 1] = half_tra - sq;
                end--;
            }
            eig_delimit(diag, off, end, eps, &start, &end);
            if (++niter >= CP_EIG_MAX_ITER) {
                rc = GC_ERR_ARG;
                goto fin;
            }
        }
    }
    for (size_t i = 0; i < dim; i++) diag[i] *= amax;
    rc = give(out, &res);
    res = (cp_mat){0};
fin:
    cp_mat_free(&m);
    cp_mat_free(&res);
    free(off);
    free(p);
    return rc;
}
