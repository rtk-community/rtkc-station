/*
 * Algèbre linéaire dense en C pur (bibliothèque standard et libm), limitée à ce que
 * gnss-engine utilise de nalgebra 0.33 : matrices et vecteurs dynamiques (`DMatrix`,
 * `DVector`), construction (zéros, identité, from_fn, from_row_slice, diagonale), transposée,
 * opérations terme à terme, produit, produit transposé (`tr_mul`/`ad_mul`), produit scalaire,
 * inverse (`try_inverse`), Cholesky (`new`, `solve`, `l`), LU (`new`, `solve`) et SVD
 * (`svd(true, true)`, `solve`).
 *
 * Chaque algorithme reproduit pas à pas celui de nalgebra 0.33.3 (et, pour les grands
 * produits, le noyau de matrixmultiply 0.3 que nalgebra appelle), de sorte que les résultats
 * sont identiques au bit près : même ordre des opérations, mêmes cas particuliers (inverses
 * explicites 1×1 à 4×4, LU au-delà, produit scalaire déroulé par 8, produits « petits » colonne
 * par colonne et « grands » par chaîne de FMA). Les écarts possibles sont documentés dans
 * c_port/README.md (NaN, valeurs singulières exactement égales, processeurs sans FMA).
 *
 * Stockage : par colonnes, comme nalgebra : élément (i, j) en data[i + j * nrows].
 * Toute fonction qui produit une matrice l'écrit dans `*out`, libéré puis remplacé (l'ancien
 * contenu est rendu à malloc) ; `*out` peut être l'une des entrées. Une structure nulle
 * (`cp_mat m = {0};`) est une matrice 0 × 0 valide.
 *
 * Codes de retour : GC_OK, GC_NONE (Rust `None`), GC_ERR_NULL, GC_ERR_NOMEM, GC_ERR_ARG
 * (dimensions incompatibles : là où nalgebra panique).
 */
#ifndef C_PORT_LINALG_H
#define C_PORT_LINALG_H

#include <stddef.h>

#include "gnss_codec/gc_common.h"

typedef struct {
    size_t nrows, ncols;
    double *data; /* nrows * ncols, par colonnes ; nullptr si vide */
} cp_mat;

#define CP_AT(m, i, j) ((m)->data[(i) + (j) * (m)->nrows])

/* ---- Construction ---------------------------------------------------------------------- */
void cp_mat_free(cp_mat *m);
/* `DMatrix::zeros(r, c)`. */
[[nodiscard]] int cp_mat_zeros(cp_mat *out, size_t r, size_t c);
/* `DMatrix::identity(r, c)` (rectangulaire admise). */
[[nodiscard]] int cp_mat_identity(cp_mat *out, size_t r, size_t c);
/* `DMatrix::from_fn(r, c, f)` : f appelée colonne par colonne, ligne par ligne (ordre nalgebra). */
[[nodiscard]] int cp_mat_from_fn(cp_mat *out, size_t r, size_t c,
                                 double (*f)(size_t i, size_t j, void *ctx), void *ctx);
/* `DMatrix::from_row_slice` / `from_column_slice` (`from_vec` pour un vecteur). */
[[nodiscard]] int cp_mat_from_row_slice(cp_mat *out, size_t r, size_t c, const double *v);
[[nodiscard]] int cp_mat_from_col_slice(cp_mat *out, size_t r, size_t c, const double *v);
/* `DMatrix::from_diagonal(&v)`. */
[[nodiscard]] int cp_mat_from_diagonal(cp_mat *out, const double *v, size_t n);
[[nodiscard]] int cp_mat_copy(cp_mat *out, const cp_mat *a);
/* Sous-matrice (`view((r0, c0), (nr, nc)).clone_owned()`, `columns(c0, nc)`, `rows(r0, nr)`). */
[[nodiscard]] int cp_mat_sub(cp_mat *out, const cp_mat *a, size_t r0, size_t c0, size_t nr,
                             size_t nc);

/* ---- Opérations terme à terme ------------------------------------------------------------ */
[[nodiscard]] int cp_mat_transpose(cp_mat *out, const cp_mat *a);
[[nodiscard]] int cp_mat_add(cp_mat *out, const cp_mat *a, const cp_mat *b);   /* a + b */
[[nodiscard]] int cp_mat_subm(cp_mat *out, const cp_mat *a, const cp_mat *b);  /* a − b */
[[nodiscard]] int cp_mat_scale(cp_mat *out, const cp_mat *a, double s);        /* a * s */
[[nodiscard]] int cp_mat_div(cp_mat *out, const cp_mat *a, double s);          /* a / s */
[[nodiscard]] int cp_mat_neg(cp_mat *out, const cp_mat *a);                    /* −a */

/* ---- Produits ----------------------------------------------------------------------------- */
/* `a * b` (gemm de nalgebra : chaîne de produits colonne par colonne, ou noyau FMA de
 * matrixmultiply quand les trois dimensions dépassent 5). */
[[nodiscard]] int cp_mat_mul(cp_mat *out, const cp_mat *a, const cp_mat *b);
/* `a.tr_mul(b)` = aᵀ b (chaque terme est un produit scalaire de colonnes). */
[[nodiscard]] int cp_mat_tr_mul(cp_mat *out, const cp_mat *a, const cp_mat *b);
/* `x.dot(y)` de deux vecteurs dynamiques de longueur n (pas sx, sy). */
double cp_dot(const double *x, size_t sx, const double *y, size_t sy, size_t n);
/* `dot` de vecteurs statiques 2, 3 ou 4 (`Vector3::dot`…), sinon comme cp_dot. */
double cp_dot_static(const double *x, const double *y, size_t n);

/* ---- Inverse ------------------------------------------------------------------------------- */
/* `a.clone().try_inverse()` : GC_NONE si nalgebra rend None. */
[[nodiscard]] int cp_mat_try_inverse(cp_mat *out, const cp_mat *a);

/* ---- Cholesky ------------------------------------------------------------------------------ */
/* `Cholesky::new(a)` : facteur brut (triangle supérieur non nettoyé, comme nalgebra) dans
 * *chol ; GC_NONE si la matrice n'est pas définie positive (pivot nul, négatif ou NaN). */
[[nodiscard]] int cp_cholesky(cp_mat *chol, const cp_mat *a);
/* `ch.solve(b)`. */
[[nodiscard]] int cp_cholesky_solve(cp_mat *out, const cp_mat *chol, const cp_mat *b);
/* `ch.l()` : triangle inférieur. */
[[nodiscard]] int cp_cholesky_l(cp_mat *out, const cp_mat *chol);

/* `ch.inverse()` (identité résolue par le facteur, lot 2b). */
[[nodiscard]] int cp_cholesky_inverse(cp_mat *out, const cp_mat *chol);

/* ---- Valeurs propres symétriques (lot 2b) ------------------------------------------------ */
/* `a.symmetric_eigenvalues()` (nalgebra : tridiagonalisation de Householder sur le triangle
 * inférieur, puis QR implicite à décalage de Wilkinson, sans tri) : vecteur dim × 1 dans *out.
 * GC_ERR_ARG pour une matrice vide ou non carrée (nalgebra panique), un bloc 2 × 2 de
 * discriminant NaN (panique de `unwrap`), ou au-delà de 10⁶ tours (boucle sans borne en
 * nalgebra). */
[[nodiscard]] int cp_symmetric_eigenvalues(cp_mat *out, const cp_mat *a);

/* ---- LU (pivot partiel) ------------------------------------------------------------------- */
typedef struct {
    cp_mat lu;
    size_t *perm; /* paires (i, j) des permutations, dans l'ordre */
    size_t nperm;
} cp_lu;
/* `a.lu()` (carrée ou non). */
[[nodiscard]] int cp_lu_new(cp_lu *f, const cp_mat *a);
/* `lu.solve(b)` : GC_NONE si un pivot est nul ; GC_ERR_ARG si la matrice n'est pas carrée,
 * est vide, ou si les dimensions diffèrent. */
[[nodiscard]] int cp_lu_solve(cp_mat *out, const cp_lu *f, const cp_mat *b);
void cp_lu_free(cp_lu *f);

/* ---- SVD ------------------------------------------------------------------------------------ */
typedef struct {
    cp_mat u;    /* nrows × min */
    cp_mat v_t;  /* min × ncols */
    double *sv;  /* min valeurs singulières, décroissantes */
    size_t n;
} cp_svd;
/* `a.svd(true, true)` (`SVD::new`) : GC_ERR_ARG pour une matrice vide (nalgebra panique), et
 * pour une valeur singulière NaN (nalgebra panique au tri). */
[[nodiscard]] int cp_svd_new(cp_svd *s, const cp_mat *a);
/* `svd.solve(b, eps)` : GC_ERR_ARG si eps < 0 (Err de nalgebra) ou dimensions incompatibles. */
[[nodiscard]] int cp_svd_solve(cp_mat *out, const cp_svd *s, const cp_mat *b, double eps);
void cp_svd_free(cp_svd *s);

/* ---- Utilitaires de la sémantique Rust -------------------------------------------------- */
/* `f64::powi(x, n)` (développement binaire de LLVM / compiler-rt, identique au bit près). */
double cp_powi(double x, int n);
/* `f64::signum`. */
double cp_signum(double x);

#endif
