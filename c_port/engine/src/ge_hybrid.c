/* Couplage RTK + PPP : port de crates/gnss-engine/src/hybrid.rs (lot 2d). */
#include "gnss_engine/ge_hybrid.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "c_port/linalg.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_lambda.h"
#include "gnss_engine/ge_models.h"

const char *ge_hy_point_name(ge_hy_point p)
{
    switch (p) {
    case GE_HY_POINT_ARP: return "Arp";
    case GE_HY_POINT_APC_L1: return "ApcL1";
    case GE_HY_POINT_MARKER: return "Marker";
    }
    return "?";
}

void ge_hy_policy_default(ge_hy_policy *p)
{
    *p = (ge_hy_policy){.frame = GE_FRAME_ETRF2000,
                        .point = GE_HY_POINT_ARP,
                        .epoch_tol_s = 0.05,
                        .max_age_s = 30.0,
                        .alpha = 1e-3,
                        .floor_m = 0.005,
                        .max_sigma_h = 0.02,
                        .max_sigma_u = 0.05,
                        .ppp_float_ok = false};
}

static size_t fmt_fixed(char *b, size_t cap, double v, int prec) { return gc_fmt_fixed(b, cap, v, prec, 0, false); }

size_t ge_hy_refusal_format(const ge_hy_refusal *r, char *out, size_t cap)
{
    if (!r) return 0;
    char a[400], b[400];
    int k = 0;
    switch (r->kind) {
    case GE_HY_NOT_FINITE: k = snprintf(out, cap, "valeurs non finies"); break;
    case GE_HY_NOT_POSITIVE_DEFINITE: k = snprintf(out, cap, "covariance non définie positive"); break;
    case GE_HY_FUTURE:
        fmt_fixed(a, sizeof a, r->a, 2);
        k = snprintf(out, cap, "époque dans le futur (%s s)", a);
        break;
    case GE_HY_TOO_OLD:
        fmt_fixed(a, sizeof a, r->a, 1);
        k = snprintf(out, cap, "trop ancienne (%s s)", a);
        break;
    case GE_HY_OLD_GENERATION:
        k = snprintf(out, cap, "génération %llu dépassée (en cours : %llu)", (unsigned long long)r->got,
                     (unsigned long long)r->current);
        break;
    case GE_HY_PARTIAL_FIX: k = snprintf(out, cap, "fixation partielle"); break;
    case GE_HY_FLOAT: k = snprintf(out, cap, "ambiguïtés flottantes"); break;
    case GE_HY_NOT_SOLID:
        fmt_fixed(a, sizeof a, r->a * 100.0, 1);
        fmt_fixed(b, sizeof b, r->b * 100.0, 1);
        k = snprintf(out, cap, "pas encore solide (σh %s cm, σu %s cm)", a, b);
        break;
    case GE_HY_POINT_UNKNOWN:
        k = snprintf(out, cap, "excentrements inconnus pour passer de %s à %s", ge_hy_point_name(r->from),
                     ge_hy_point_name(r->to));
        break;
    case GE_HY_EPOCH_MISMATCH:
        fmt_fixed(a, sizeof a, r->a, 2);
        k = snprintf(out, cap, "époques différentes (%s s)", a);
        break;
    case GE_HY_REVERSED: k = snprintf(out, cap, "époque déjà produite ou antérieure"); break;
    case GE_HY_NO_BRANCH: k = snprintf(out, cap, "aucune branche admissible"); break;
    case GE_HY_INCONSISTENT:
        fmt_fixed(a, sizeof a, r->a, 1);
        fmt_fixed(b, sizeof b, r->b, 1);
        k = snprintf(out, cap, "branches incohérentes (χ² %s > %s)", a, b);
        break;
    }
    return k < 0 ? 0 : (size_t)k;
}

void ge_coupler_new(ge_coupler *c, const ge_hy_policy *policy)
{
    c->policy = *policy;
    c->has_last = false;
    c->last = (ge_epoch){0, 0.0};
    c->generation = 0;
}

/* ---- Matrices 3 × 3 (nalgebra Matrix3 / Vector3 par linalg.h) --------------------------- */
static int m3(cp_mat *m, const double c[3][3])
{
    int rc = cp_mat_zeros(m, 3, 3);
    if (rc != GC_OK) return rc;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) CP_AT(m, i, j) = c[i][j];
    return GC_OK;
}

static int v3m(cp_mat *m, const double v[3]) { return cp_mat_from_col_slice(m, 3, 1, v); }

/* (vᵀ · c · v)[(0, 0)]. */
static int quad(const cp_mat *v, const cp_mat *c, double *out)
{
    cp_mat vt = {0}, t = {0}, r = {0};
    int rc = cp_mat_transpose(&vt, v);
    if (rc == GC_OK) rc = cp_mat_mul(&t, &vt, c);
    if (rc == GC_OK) rc = cp_mat_mul(&r, &t, v);
    if (rc == GC_OK) *out = r.data[0];
    cp_mat_free(&vt);
    cp_mat_free(&t);
    cp_mat_free(&r);
    return rc;
}

int ge_sigma_hu(const double p[3], const double cov[3][3], double *h, double *u)
{
    if (!p || !cov || !h || !u) return GC_ERR_NULL;
    ge_geodetic g = ge_geodetic_from_ecef(p);
    double e[3], n[3], up[3];
    ge_geodetic_enu_axes(&g, e, n, up);
    cp_mat c = {0}, ve = {0}, vn = {0}, vu = {0};
    double qe = 0, qn = 0, qu = 0;
    int rc = m3(&c, cov);
    if (rc == GC_OK) rc = v3m(&ve, e);
    if (rc == GC_OK) rc = v3m(&vn, n);
    if (rc == GC_OK) rc = v3m(&vu, up);
    if (rc == GC_OK) rc = quad(&ve, &c, &qe);
    if (rc == GC_OK) rc = quad(&vn, &c, &qn);
    if (rc == GC_OK) rc = quad(&vu, &c, &qu);
    cp_mat_free(&c);
    cp_mat_free(&ve);
    cp_mat_free(&vn);
    cp_mat_free(&vu);
    if (rc != GC_OK) return rc;
    *h = sqrt(fmax(qe + qn, 0.0));
    *u = sqrt(fmax(qu, 0.0));
    return GC_OK;
}

/* `intersect` : GC_OK (x, p), GC_NONE (inverse impossible). */
static int intersect(const cp_mat *a, const cp_mat *ia, const cp_mat *b, const cp_mat *ib, double w, cp_mat *x,
                     cp_mat *p)
{
    cp_mat s1 = {0}, s2 = {0}, d = {0}, t = {0};
    int rc = cp_mat_scale(&s1, ia, w);
    if (rc == GC_OK) rc = cp_mat_scale(&s2, ib, 1.0 - w);
    if (rc == GC_OK) rc = cp_mat_add(&s1, &s1, &s2);
    if (rc == GC_OK) rc = cp_mat_try_inverse(p, &s1);
    if (rc == GC_OK) rc = cp_mat_subm(&d, b, a);
    if (rc == GC_OK) rc = cp_mat_mul(&t, ib, &d);
    if (rc == GC_OK) rc = cp_mat_mul(&t, p, &t);
    if (rc == GC_OK) rc = cp_mat_scale(&t, &t, 1.0 - w);
    if (rc == GC_OK) rc = cp_mat_add(x, a, &t);
    cp_mat_free(&s1);
    cp_mat_free(&s2);
    cp_mat_free(&d);
    cp_mat_free(&t);
    return rc;
}

/* Trace de l'intersection au poids w, f64::MAX si elle n'existe pas. */
static int trace_at(const cp_mat *a, const cp_mat *ia, const cp_mat *b, const cp_mat *ib, double w, double *tr)
{
    cp_mat x = {0}, p = {0};
    int rc = intersect(a, ia, b, ib, w, &x, &p);
    if (rc == GC_OK) {
        double s = 0.0;
        for (size_t i = 0; i < 3; i++) s += CP_AT(&p, i, i);
        *tr = s;
    } else if (rc == GC_NONE) {
        *tr = DBL_MAX;
        rc = GC_OK;
    }
    cp_mat_free(&x);
    cp_mat_free(&p);
    return rc;
}

static void point_of(const ge_hy_offsets *o, ge_hy_point p, double out[3])
{
    switch (p) {
    case GE_HY_POINT_MARKER: out[0] = out[1] = out[2] = 0.0; return;
    case GE_HY_POINT_ARP: memcpy(out, o->arp_from_marker, 3 * sizeof(double)); return;
    case GE_HY_POINT_APC_L1:
        for (int i = 0; i < 3; i++) out[i] = o->arp_from_marker[i] + o->pco_l1[i];
        return;
    }
}

/* `admit` : GC_OK (*nb), GC_ERR_DOMAIN (*r). */
static int admit(const ge_coupler *c, ge_epoch now, const ge_hy_branch *b, const ge_hy_offsets *off, ge_hy_branch *nb,
                 ge_hy_refusal *r)
{
    const ge_hy_policy *p = &c->policy;
    bool finite = isfinite(b->t.frac) && isfinite(now.frac);
    for (int i = 0; i < 3; i++) finite = finite && isfinite(b->pos[i]);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) finite = finite && isfinite(b->cov[i][j]);
    if (!finite) {
        *r = (ge_hy_refusal){.kind = GE_HY_NOT_FINITE};
        return GC_ERR_DOMAIN;
    }
    cp_mat cm = {0}, ch = {0};
    int rc = m3(&cm, b->cov);
    if (rc == GC_OK) rc = cp_cholesky(&ch, &cm);
    cp_mat_free(&cm);
    cp_mat_free(&ch);
    if (rc == GC_NONE) {
        *r = (ge_hy_refusal){.kind = GE_HY_NOT_POSITIVE_DEFINITE};
        return GC_ERR_DOMAIN;
    }
    if (rc != GC_OK) return rc;
    if (b->generation < c->generation) {
        *r = (ge_hy_refusal){.kind = GE_HY_OLD_GENERATION, .got = b->generation, .current = c->generation};
        return GC_ERR_DOMAIN;
    }
    double age = ge_epoch_diff(now, b->t);
    if (age < -p->epoch_tol_s) {
        *r = (ge_hy_refusal){.kind = GE_HY_FUTURE, .a = -age};
        return GC_ERR_DOMAIN;
    }
    if (age > p->max_age_s) {
        *r = (ge_hy_refusal){.kind = GE_HY_TOO_OLD, .a = age};
        return GC_ERR_DOMAIN;
    }
    if (b->partial) {
        *r = (ge_hy_refusal){.kind = GE_HY_PARTIAL_FIX};
        return GC_ERR_DOMAIN;
    }
    if (!b->fixed && !(b->kind == GE_HY_PPP && p->ppp_float_ok)) {
        *r = (ge_hy_refusal){.kind = GE_HY_FLOAT};
        return GC_ERR_DOMAIN;
    }
    double sh, su;
    rc = ge_sigma_hu(b->pos, b->cov, &sh, &su);
    if (rc != GC_OK) return rc;
    if (sh >= p->max_sigma_h || su >= p->max_sigma_u) {
        *r = (ge_hy_refusal){.kind = GE_HY_NOT_SOLID, .a = sh, .b = su};
        return GC_ERR_DOMAIN;
    }
    double itrf[3], pos[3];
    ge_ref_frame_to_itrf2020(b->frame, b->pos, b->t, itrf);
    ge_ref_frame_from_itrf2020(p->frame, itrf, b->t, pos);
    if (b->point != p->point) {
        if (!off) {
            *r = (ge_hy_refusal){.kind = GE_HY_POINT_UNKNOWN, .from = b->point, .to = p->point};
            return GC_ERR_DOMAIN;
        }
        double from[3], to[3], d[3], shift[3];
        point_of(off, b->point, from);
        point_of(off, p->point, to);
        for (int i = 0; i < 3; i++) d[i] = to[i] - from[i];
        ge_geodetic g = ge_geodetic_from_ecef(pos);
        ge_geodetic_from_enu(&g, d, shift);
        for (int i = 0; i < 3; i++) pos[i] += shift[i];
    }
    *nb = *b;
    memcpy(nb->pos, pos, sizeof pos);
    nb->frame = p->frame;
    nb->point = p->point;
    return GC_OK;
}

static int fused(ge_coupler *c, const ge_hy_branch *a, const ge_hy_branch *b, double threshold, ge_hy_output *out,
                 ge_hy_refusal *refusal)
{
    cp_mat pa = {0}, pb = {0}, xa = {0}, xb = {0}, d = {0}, s = {0}, id = {0}, ia = {0}, ib = {0}, x = {0}, p = {0};
    int rc = m3(&pa, a->cov);
    if (rc == GC_OK) rc = m3(&pb, b->cov);
    if (rc == GC_OK) rc = v3m(&xa, a->pos);
    if (rc == GC_OK) rc = v3m(&xb, b->pos);
    if (rc == GC_OK) rc = cp_mat_subm(&d, &xb, &xa);
    double f = cp_powi(c->policy.floor_m, 2);
    if (rc == GC_OK) rc = cp_mat_add(&s, &pa, &pb);
    if (rc == GC_OK) rc = cp_mat_identity(&id, 3, 3);
    if (rc == GC_OK) rc = cp_mat_scale(&id, &id, f);
    if (rc == GC_OK) rc = cp_mat_add(&s, &s, &id);
    if (rc == GC_OK) {
        rc = cp_mat_try_inverse(&s, &s);
        if (rc == GC_NONE) {
            *refusal = (ge_hy_refusal){.kind = GE_HY_NOT_POSITIVE_DEFINITE};
            rc = GC_ERR_DOMAIN;
        }
    }
    double score = 0.0;
    if (rc == GC_OK) rc = quad(&d, &s, &score);
    if (rc == GC_OK && score > threshold) {
        *refusal = (ge_hy_refusal){.kind = GE_HY_INCONSISTENT, .a = score, .b = threshold};
        rc = GC_ERR_DOMAIN;
    }
    if (rc == GC_OK) {
        rc = cp_mat_try_inverse(&ia, &pa);
        if (rc == GC_NONE) {
            *refusal = (ge_hy_refusal){.kind = GE_HY_NOT_POSITIVE_DEFINITE};
            rc = GC_ERR_DOMAIN;
        }
    }
    if (rc == GC_OK) {
        rc = cp_mat_try_inverse(&ib, &pb);
        if (rc == GC_NONE) {
            *refusal = (ge_hy_refusal){.kind = GE_HY_NOT_POSITIVE_DEFINITE};
            rc = GC_ERR_DOMAIN;
        }
    }
    double w = 0.0;
    if (rc == GC_OK) {
        double g = 0.5 * (sqrt(5.0) - 1.0);
        double lo = 0.0, hi = 1.0;
        for (int it = 0; it < 60 && rc == GC_OK; it++) {
            double c1 = hi - g * (hi - lo), c2 = lo + g * (hi - lo), t1 = 0, t2 = 0;
            rc = trace_at(&xa, &ia, &xb, &ib, c1, &t1);
            if (rc == GC_OK) rc = trace_at(&xa, &ia, &xb, &ib, c2, &t2);
            if (t1 <= t2)
                hi = c2;
            else
                lo = c1;
        }
        w = 0.5 * (lo + hi);
    }
    if (rc == GC_OK) {
        rc = intersect(&xa, &ia, &xb, &ib, w, &x, &p);
        if (rc == GC_NONE) {
            *refusal = (ge_hy_refusal){.kind = GE_HY_NOT_POSITIVE_DEFINITE};
            rc = GC_ERR_DOMAIN;
        }
    }
    if (rc == GC_OK) {
        for (int i = 0; i < 3; i++) out->pos[i] = x.data[i];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) out->cov[i][j] = 0.5 * (CP_AT(&p, i, j) + CP_AT(&p, j, i));
        out->mode = GE_HY_FUSED;
        out->has_omega_rtk = true;
        out->omega_rtk = w;
        out->has_score = true;
        out->score = score;
    }
    cp_mat *all[] = {&pa, &pb, &xa, &xb, &d, &s, &id, &ia, &ib, &x, &p};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) cp_mat_free(all[i]);
    return rc;
}

int ge_coupler_step(ge_coupler *c, ge_epoch now, const ge_hy_branch *rtk, const ge_hy_branch *ppp,
                    const ge_hy_offsets *offsets, ge_hy_output *out, ge_hy_refusal *refusal)
{
    if (!c || !out || !refusal) return GC_ERR_NULL;
    double threshold = ge_chi2_quantile(3, 1.0 - c->policy.alpha);
    ge_hy_dropped dropped[3];
    size_t nd = 0;
    ge_hy_branch r, q;
    bool has_r = false, has_q = false;
    const ge_hy_branch *in[2] = {rtk, ppp};
    for (int k = 0; k < 2; k++) {
        if (!in[k]) continue;
        ge_hy_branch nb;
        ge_hy_refusal why;
        int rc = admit(c, now, in[k], offsets, &nb, &why);
        if (rc == GC_OK) {
            if (k == 0) {
                r = nb;
                has_r = true;
            } else {
                q = nb;
                has_q = true;
            }
        } else if (rc == GC_ERR_DOMAIN) {
            dropped[nd++] = (ge_hy_dropped){k == 0 ? GE_HY_RTK : GE_HY_PPP, why};
        } else
            return rc;
    }
    if (has_r && has_q) {
        double dt = ge_epoch_diff(q.t, r.t);
        if (fabs(dt) > c->policy.epoch_tol_s) {
            dropped[nd++] = (ge_hy_dropped){GE_HY_PPP, {.kind = GE_HY_EPOCH_MISMATCH, .a = dt}};
            has_q = false;
        }
    }
    ge_epoch t;
    if (has_r)
        t = r.t;
    else if (has_q)
        t = q.t;
    else {
        *refusal = nd ? dropped[0].why : (ge_hy_refusal){.kind = GE_HY_NO_BRANCH};
        return GC_ERR_DOMAIN;
    }
    if (c->has_last && ge_epoch_diff(t, c->last) <= 0.0) {
        *refusal = (ge_hy_refusal){.kind = GE_HY_REVERSED};
        return GC_ERR_DOMAIN;
    }
    uint64_t generation = c->generation;
    bool any = false;
    if (has_r) {
        generation = r.generation;
        any = true;
    }
    if (has_q) generation = any && generation > q.generation ? generation : q.generation;
    memset(out, 0, sizeof *out);
    out->t = t;
    out->frame = ge_ref_frame_name(c->policy.frame);
    out->point = c->policy.point;
    out->threshold = threshold;
    memcpy(out->dropped, dropped, nd * sizeof *dropped);
    out->n_dropped = nd;
    if (has_r && has_q) {
        int rc = fused(c, &r, &q, threshold, out, refusal);
        if (rc != GC_OK) return rc;
    } else {
        const ge_hy_branch *one = has_r ? &r : &q;
        memcpy(out->pos, one->pos, sizeof out->pos);
        memcpy(out->cov, one->cov, sizeof out->cov);
        out->mode = one->kind == GE_HY_RTK ? GE_HY_RTK_ONLY : GE_HY_PPP_ONLY;
    }
    c->has_last = true;
    c->last = t;
    c->generation = generation;
    return GC_OK;
}
