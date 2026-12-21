/* Suivi du mouvement d'une antenne : port de crates/gnss-engine/src/motion.rs. */
#include "gnss_engine/ge_motion.h"

#include <math.h>
#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"

#define BEFORE_MAX_MS INT64_C(600000)

static inline int64_t sat_sub(int64_t a, int64_t b)
{
    int64_t r;
    if (ckd_sub(&r, a, b)) return b < 0 ? INT64_MAX : INT64_MIN;
    return r;
}

void ge_track_init(ge_track *tr, int64_t window_ms)
{
    if (!tr) return;
    memset(tr, 0, sizeof *tr);
    tr->window_ms = window_ms > 10000 ? window_ms : 10000;
}

void ge_track_free(ge_track *tr)
{
    if (!tr) return;
    free(tr->fixes);
    free(tr->epochs);
    int64_t w = tr->window_ms;
    memset(tr, 0, sizeof *tr);
    tr->window_ms = w;
}

const ge_fix *ge_track_fix(const ge_track *tr, size_t k)
{
    if (!tr || k >= tr->fix_len) return nullptr;
    return &tr->fixes[(tr->fix_head + k) % tr->fix_cap];
}

const ge_epoch_mark *ge_track_epoch(const ge_track *tr, size_t k)
{
    if (!tr || k >= tr->ep_len) return nullptr;
    return &tr->epochs[(tr->ep_head + k) % tr->ep_cap];
}

/* Agrandit un tampon circulaire (éléments de taille sz) en le remettant à plat. */
static bool grow(void **buf, size_t *head, size_t len, size_t *cap, size_t sz)
{
    if (len < *cap) return true;
    size_t nc = *cap ? *cap * 2 : 64, bytes;
    if (ckd_mul(&bytes, nc, sz)) return false;
    unsigned char *nb = malloc(bytes);
    if (!nb) return false;
    for (size_t k = 0; k < len; k++) memcpy(nb + k * sz, (unsigned char *)*buf + ((*head + k) % *cap) * sz, sz);
    free(*buf);
    *buf = nb;
    *head = 0;
    *cap = nc;
    return true;
}

static int cmp_total(const void *a, const void *b) { return gc_total_cmp(*(const double *)a, *(const double *)b); }

double ge_median(double *v, size_t n)
{
    if (!v || n == 0) return 0.0;
    /* tri par insertion (stable) : même ordre que sort_by(total_cmp) pour des clés totales */
    for (size_t k = 1; k < n; k++) {
        double x = v[k];
        size_t j = k;
        while (j > 0 && cmp_total(&v[j - 1], &x) > 0) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = x;
    }
    if (n % 2 == 1) return v[n / 2];
    return (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

/* med3 sur pts[0..n] */
static void med3(const double (*pts)[3], size_t n, double out[3], double *tmp)
{
    for (int k = 0; k < 3; k++) {
        for (size_t i = 0; i < n; i++) tmp[i] = pts[i][k];
        out[k] = ge_median(tmp, n);
    }
}

bool ge_track_settled(const ge_track *tr)
{
    if (!tr || tr->fix_len == 0) return false;
    const ge_fix *a = ge_track_fix(tr, 0), *b = ge_track_fix(tr, tr->fix_len - 1);
    int64_t lim = tr->window_ms / 2 < GE_SETTLE_MAX_MS ? tr->window_ms / 2 : GE_SETTLE_MAX_MS;
    return gc_wrap_sub(b->t, a->t) >= lim;
}

int ge_track_push(ge_track *tr, int64_t t, const double *enu, bool *jumped)
{
    if (jumped) *jumped = false;
    if (!tr) return GC_ERR_NULL;
    int64_t w = tr->window_ms;
    bool fixed = enu && isfinite(enu[0]) && isfinite(enu[1]) && isfinite(enu[2]);
    if (!grow((void **)&tr->epochs, &tr->ep_head, tr->ep_len, &tr->ep_cap, sizeof *tr->epochs)) return GC_ERR_NOMEM;
    tr->epochs[(tr->ep_head + tr->ep_len) % tr->ep_cap] = (ge_epoch_mark){t, fixed};
    tr->ep_len++;
    while (tr->ep_len > GE_MOTION_MAX_KEPT || (tr->ep_len && sat_sub(t, ge_track_epoch(tr, 0)->t) > w)) {
        tr->ep_head = (tr->ep_head + 1) % tr->ep_cap;
        tr->ep_len--;
    }
    if (!fixed) return GC_OK;
    /* before : 60 solutions au plus, hors les 2 dernières, sur 10 min */
    double before[60][3];
    size_t nb = 0;
    for (size_t k = tr->fix_len; k-- > 0 && nb < 60;) {
        if (tr->fix_len - 1 - k < GE_JUMP_EPOCHS - 1) continue;
        const ge_fix *f = ge_track_fix(tr, k);
        if (!(sat_sub(t, f->t) <= BEFORE_MAX_MS)) break;
        memcpy(before[nb++], f->p, sizeof f->p);
    }
    if (!grow((void **)&tr->fixes, &tr->fix_head, tr->fix_len, &tr->fix_cap, sizeof *tr->fixes)) return GC_ERR_NOMEM;
    ge_fix *nf = &tr->fixes[(tr->fix_head + tr->fix_len) % tr->fix_cap];
    nf->t = t;
    memcpy(nf->p, enu, sizeof nf->p);
    tr->fix_len++;
    while (tr->fix_len > GE_MOTION_MAX_KEPT || (tr->fix_len && sat_sub(t, ge_track_fix(tr, 0)->t) > w)) {
        tr->fix_head = (tr->fix_head + 1) % tr->fix_cap;
        tr->fix_len--;
    }
    if (nb < 20 || tr->fix_len < GE_JUMP_EPOCHS || !ge_track_settled(tr)) return GC_OK;
    double m[3], tmp[60];
    med3((const double (*)[3])before, nb, m, tmp);
    double recent[GE_JUMP_EPOCHS][3];
    for (size_t k = 0; k < GE_JUMP_EPOCHS; k++) memcpy(recent[k], ge_track_fix(tr, tr->fix_len - 1 - k)->p, sizeof recent[k]);
    bool all = true;
    for (size_t k = 0; k < GE_JUMP_EPOCHS && all; k++) {
        const double *p = recent[k];
        double dh = sqrt((p[0] - m[0]) * (p[0] - m[0]) + (p[1] - m[1]) * (p[1] - m[1]));
        all = dh > GE_JUMP_M || fabs(p[2] - m[2]) > GE_JUMP_M * 1.5;
    }
    if (all && (!tr->has_jump_at || gc_wrap_sub(t, tr->jump_at) > 60000)) {
        double r[3];
        med3((const double (*)[3])recent, GE_JUMP_EPOCHS, r, tmp);
        tr->jump[0] = r[0] - m[0];
        tr->jump[1] = r[1] - m[1];
        tr->jump[2] = r[2] - m[2];
        tr->has_jump = true;
        tr->jump_at = t;
        tr->has_jump_at = true;
        if (jumped) *jumped = true;
    }
    return GC_OK;
}

bool ge_track_median(const ge_track *tr, double out[3])
{
    if (!tr || tr->fix_len < 30) return false;
    double *tmp = malloc(tr->fix_len * sizeof *tmp);
    if (!tmp) return false;
    for (int k = 0; k < 3; k++) {
        for (size_t i = 0; i < tr->fix_len; i++) tmp[i] = ge_track_fix(tr, i)->p[k];
        out[k] = ge_median(tmp, tr->fix_len);
    }
    free(tmp);
    return true;
}

double ge_track_fixed_pct(const ge_track *tr)
{
    if (!tr || tr->ep_len == 0) return 0.0;
    size_t f = 0;
    for (size_t k = 0; k < tr->ep_len; k++) f += ge_track_epoch(tr, k)->fixed;
    return round((double)f / (double)tr->ep_len * 1000.0) / 10.0;
}

bool ge_track_moved(const ge_track *tr, int64_t now)
{
    return tr && tr->has_jump_at && gc_wrap_sub(now, tr->jump_at) < GE_JUMP_HOLD_MS;
}

const char *ge_track_state(const ge_track *tr, int64_t now)
{
    if (!tr) return "waiting";
    if (ge_track_moved(tr, now)) return "moved";
    double m[3];
    if (!ge_track_median(tr, m)) return tr->ep_len == 0 ? "waiting" : "converging";
    if (!ge_track_settled(tr)) return "converging";
    if (sqrt(m[0] * m[0] + m[1] * m[1]) > GE_DRIFT_H_M || fabs(m[2]) > GE_DRIFT_V_M) return "drift";
    return "ok";
}

bool ge_same_jump(const double a[3], const double b[3])
{
    double d = sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
    double n = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    return d <= fmax(0.3 * n, 0.015);
}

static bool streq(const char *a, size_t an, const char *b, size_t bn)
{
    return an == bn && (an == 0 || memcmp(a, b, an) == 0);
}

int ge_culprit(const ge_jump *jumps, size_t n, const char *base, size_t base_len, const char *reference,
               size_t reference_len, int64_t t, const double d[3], int64_t tol_ms, ge_culprit_kind *out)
{
    if ((!jumps && n) || (!base && base_len) || (!reference && reference_len) || !d || !out) return GC_ERR_NULL;
    double neg[3] = {-d[0], -d[1], -d[2]};
    for (size_t k = 0; k < n; k++) {
        const ge_jump *j = &jumps[k];
        int64_t dt = gc_wrap_sub(j->t, t);
        bool near = (dt < 0 ? gc_wrap_sub(0, dt) : dt) <= tol_ms;
        if (streq(j->base, j->base_len, base, base_len) && !streq(j->reference, j->reference_len, reference, reference_len) &&
            near && ge_same_jump(j->v, d)) {
            *out = GE_CULPRIT_BASE;
            return GC_OK;
        }
    }
    for (size_t k = 0; k < n; k++) {
        const ge_jump *j = &jumps[k];
        int64_t dt = gc_wrap_sub(j->t, t);
        bool near = (dt < 0 ? gc_wrap_sub(0, dt) : dt) <= tol_ms;
        if (near && ((streq(j->reference, j->reference_len, reference, reference_len) &&
                      !streq(j->base, j->base_len, base, base_len) && ge_same_jump(j->v, d)) ||
                     (streq(j->base, j->base_len, reference, reference_len) &&
                      !streq(j->reference, j->reference_len, base, base_len) && ge_same_jump(j->v, neg)))) {
            *out = GE_CULPRIT_REFERENCE;
            return GC_OK;
        }
    }
    *out = GE_CULPRIT_EITHER;
    return GC_OK;
}
