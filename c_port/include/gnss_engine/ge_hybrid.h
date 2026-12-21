/*
 * Couplage RTK + PPP au niveau des positions (port de crates/gnss-engine/src/hybrid.rs,
 * lot 2d) : repères, points, époques et générations strictes, test de cohérence χ² puis
 * intersection de covariances au poids qui minimise la trace.
 */
#ifndef GE_HYBRID_H
#define GE_HYBRID_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_frames.h"
#include "gnss_engine/ge_time.h"

/* `Point`. */
typedef enum { GE_HY_POINT_ARP = 0, GE_HY_POINT_APC_L1, GE_HY_POINT_MARKER } ge_hy_point;
/* Nom `Debug` (« Arp », « ApcL1 », « Marker »). */
const char *ge_hy_point_name(ge_hy_point p);

/* `Kind`. */
typedef enum { GE_HY_RTK = 0, GE_HY_PPP } ge_hy_kind;

/* `Branch`. */
typedef struct {
    ge_hy_kind kind;
    ge_epoch t;
    double pos[3];
    double cov[3][3];
    ge_ref_frame frame;
    ge_hy_point point;
    bool fixed, partial;
    uint64_t generation;
} ge_hy_branch;

/* `Offsets` (Est, Nord, Haut, m). */
typedef struct {
    double arp_from_marker[3];
    double pco_l1[3];
} ge_hy_offsets;

/* `Policy` (+ `Default`). */
typedef struct {
    ge_ref_frame frame;
    ge_hy_point point;
    double epoch_tol_s, max_age_s, alpha, floor_m, max_sigma_h, max_sigma_u;
    bool ppp_float_ok;
} ge_hy_policy;
void ge_hy_policy_default(ge_hy_policy *p);

/* `Refusal` (+ `Display` : ge_hy_refusal_format). Champs selon la variante : `a` (ahead_s,
 * age_s, sigma_h, dt_s, score), `b` (sigma_u, threshold), `got`/`current`, `from`/`to`. */
typedef enum {
    GE_HY_NOT_FINITE = 0,
    GE_HY_NOT_POSITIVE_DEFINITE,
    GE_HY_FUTURE,
    GE_HY_TOO_OLD,
    GE_HY_OLD_GENERATION,
    GE_HY_PARTIAL_FIX,
    GE_HY_FLOAT,
    GE_HY_NOT_SOLID,
    GE_HY_POINT_UNKNOWN,
    GE_HY_EPOCH_MISMATCH,
    GE_HY_REVERSED,
    GE_HY_NO_BRANCH,
    GE_HY_INCONSISTENT
} ge_hy_refusal_kind;
typedef struct {
    ge_hy_refusal_kind kind;
    double a, b;
    uint64_t got, current;
    ge_hy_point from, to;
} ge_hy_refusal;
size_t ge_hy_refusal_format(const ge_hy_refusal *r, char *out, size_t cap);

/* `Mode`. */
typedef enum { GE_HY_FUSED = 0, GE_HY_RTK_ONLY, GE_HY_PPP_ONLY } ge_hy_mode;

typedef struct {
    ge_hy_kind kind;
    ge_hy_refusal why;
} ge_hy_dropped;

/* `Output` : `dropped` a trois entrées au plus (RTK, PPP, époques différentes). */
typedef struct {
    ge_epoch t;
    double pos[3];
    double cov[3][3];
    const char *frame;
    ge_hy_point point;
    ge_hy_mode mode;
    bool has_omega_rtk, has_score;
    double omega_rtk, score, threshold;
    ge_hy_dropped dropped[3];
    size_t n_dropped;
} ge_hy_output;

/* `Coupler`. */
typedef struct {
    ge_hy_policy policy;
    bool has_last;
    ge_epoch last;
    uint64_t generation;
} ge_coupler;
void ge_coupler_new(ge_coupler *c, const ge_hy_policy *policy);
/* `step` : GC_OK (*out), GC_ERR_DOMAIN (*refusal), GC_ERR_NOMEM, GC_ERR_NULL. `rtk`, `ppp`,
 * `offsets` peuvent être nuls (`None`). */
[[nodiscard]] int ge_coupler_step(ge_coupler *c, ge_epoch now, const ge_hy_branch *rtk, const ge_hy_branch *ppp,
                                  const ge_hy_offsets *offsets, ge_hy_output *out, ge_hy_refusal *refusal);

/* `sigma_hu` : écarts-types horizontal et vertical d'une covariance ECEF au point p. */
[[nodiscard]] int ge_sigma_hu(const double p[3], const double cov[3][3], double *h, double *u);

#endif
