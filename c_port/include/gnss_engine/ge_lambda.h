/*
 * LAMBDA : résolution d'ambiguïtés entières (port de crates/gnss-engine/src/lambda.rs) :
 * décorrélation Q = Lᵀ D L, réduction entière Z, recherche des m meilleurs candidats, taux de
 * réussite par bootstrapping, fixation partielle, et fonctions de loi (erfc, quantiles).
 */
#ifndef GE_LAMBDA_H
#define GE_LAMBDA_H

#include <stddef.h>

#include "c_port/linalg.h"

#define GE_MAX_SEARCH_ITER 100000

/* `Decorrelated` : l (n×n), d (n), z (n×n), zhat (n). */
typedef struct {
    size_t n;
    cp_mat l;
    double *d;
    cp_mat z;
    double *zhat;
} ge_decorrelated;

/* Résultat d'une recherche (`Search`) ou de `lambda_with` : n_cands candidats de `dim`
 * composantes (cands[c * dim + i]), par distance croissante. */
typedef struct {
    size_t n_cands, dim;
    double *cands;
    double *dists;
    bool complete;
} ge_lambda_search;

/* `decorrelate(a, q)` : GC_NONE si Q n'est pas définie positive, si les dimensions diffèrent,
 * si n = 0 ou si â n'est pas fini. */
[[nodiscard]] int ge_decorrelate(ge_decorrelated *out, const double *a, size_t n, const cp_mat *q);
void ge_decorrelated_free(ge_decorrelated *dc);
double ge_decorrelated_success_rate(const ge_decorrelated *dc, size_t start);
/* `partial_start(p0)` : GC_OK (*out), GC_NONE. */
[[nodiscard]] int ge_decorrelated_partial_start(const ge_decorrelated *dc, double p0, size_t *out);
/* `search(start, m, max_iter)` (toujours GC_OK hors erreur d'usage ou de mémoire). */
[[nodiscard]] int ge_decorrelated_search(const ge_decorrelated *dc, size_t start, size_t m, size_t max_iter,
                                         ge_lambda_search *out);
/* `rows_of(start)` : GC_ERR_ARG si start > n (le Rust panique). */
[[nodiscard]] int ge_decorrelated_rows_of(const ge_decorrelated *dc, size_t start, cp_mat *out);
void ge_lambda_search_free(ge_lambda_search *s);

/* `lambda(a, q, m)` : GC_NONE si m = 0, décorrélation impossible, aucun candidat, système
 * singulier ou recherche interrompue. */
[[nodiscard]] int ge_lambda(const double *a, size_t n, const cp_mat *q, size_t m, ge_lambda_search *out);
/* `lambda_with(a, q, m, max_iter)` (complete indique une recherche menée au bout). */
[[nodiscard]] int ge_lambda_with(const double *a, size_t n, const cp_mat *q, size_t m, size_t max_iter,
                                 ge_lambda_search *out);

double ge_erfc(double x);
double ge_norm_quantile(double p);
double ge_chi2_quantile(size_t k, double p);

#endif
