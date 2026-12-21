/* Résolution des ambiguïtés : port de crates/gnss-engine/src/ar.rs. */
#include "gnss_engine/ge_ar.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "ge_rsx.h"
#include "ge_text.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_lambda.h"
#include "gnss_engine/ge_ppp.h"

#define HOLD_MAX_DRIFT_CYCLES 0.25
#define ROLLBACK_POS_SIGMA_M 0.10
#define SD_FIXED_VAR 1e-4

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

static bool sat_eq(gc_sat a, gc_sat b) { return a.sys == b.sys && a.prn == b.prn; }
static uint8_t sys_rank(gc_constellation s) { return (uint8_t)gc_sys_letter(s); }

void ge_ar_config_default(ge_ar_config *c)
{
    memset(c, 0, sizeof *c);
    c->enabled = true;
    c->ratio_threshold = 3.0;
    c->min_success_rate = 0.999;
    c->consistency_alpha = 1e-3;
    c->consistency_tolerance_cycles = 0.05;
    c->max_resid_sigma = 4.0;
    c->max_exclusions = 3;
    c->max_search_iter = GE_MAX_SEARCH_ITER;
    c->min_elevation_deg = 15.0;
    c->min_arc_epochs = 5;
    c->min_amb = 4;
    c->max_var_cycles2 = 0.25;
    c->hold = false;
    c->hold_min_epochs = 10;
    c->hold_sigma_cycles = 0.01;
    c->systems[0] = GC_GPS;
    c->systems[1] = GC_GALILEO;
    c->systems[2] = GC_BEIDOU;
    c->systems[3] = GC_QZSS;
    c->n_systems = 4;
}

/* ---- Textes -------------------------------------------------------------------------------- */
/* `fr(x, d)` : `{x:.d}` avec une virgule décimale. */
static void ds_fr(ge_ds *d, double x, int dec)
{
    size_t start = d->len;
    ge_ds_fixed(d, x, 0, dec);
    if (d->oom) return;
    for (size_t i = start; i < d->len; i++)
        if (d->s[i] == '.') d->s[i] = ',';
}

static void ds_sat(ge_ds *d, gc_sat s)
{
    char b[16];
    size_t n = gc_sat_format(s, b, sizeof b);
    ge_ds_catn(d, b, n < sizeof b ? n : sizeof b - 1);
}

size_t ge_band_label(gc_constellation sys, uint8_t band, char *out, size_t cap)
{
    char p = sys == GC_GALILEO ? 'E' : sys == GC_BEIDOU ? 'B' : sys == GC_GLONASS ? 'G' : 'L';
    return (size_t)snprintf(out, cap, "%c%u", p, (unsigned)band);
}

static void ds_band(ge_ds *d, gc_constellation sys, uint8_t band)
{
    char b[16];
    size_t n = ge_band_label(sys, band, b, sizeof b);
    ge_ds_catn(d, b, n);
}

static void refusal_ds(ge_ds *d, const ge_ar_refusal *r)
{
    switch (r->kind) {
    case GE_AR_NO_PHASE_BIAS: ge_ds_cat(d, "pas de biais de phase entiers (corrections sans biais de phase ?)"); break;
    case GE_AR_TOO_FEW_CANDIDATES:
        ge_ds_cat(d, "trop peu d'ambigu\xc3\xaft\xc3\xa9s \xc3\xa9ligibles (");
        ge_ds_uint(d, r->n, 0, false);
        ge_ds_cat(d, " < ");
        ge_ds_uint(d, r->min_n, 0, false);
        ge_ds_ch(d, ')');
        break;
    case GE_AR_NUMERICAL: ge_ds_cat(d, "covariance des ambigu\xc3\xaft\xc3\xa9s non d\xc3\xa9" "finie positive"); break;
    case GE_AR_SEARCH_INCOMPLETE: ge_ds_cat(d, "recherche LAMBDA interrompue (flottant trop impr\xc3\xa9" "cis)"); break;
    case GE_AR_SINGLE_CANDIDATE: ge_ds_cat(d, "un seul candidat entier : test du ratio impossible"); break;
    case GE_AR_SUCCESS_RATE:
        ge_ds_cat(d, "taux de r\xc3\xa9ussite ");
        ds_fr(d, r->p, r->p > 0.99 ? 5 : 3);
        ge_ds_cat(d, " < ");
        ds_fr(d, r->min, 4);
        ge_ds_cat(d, " (");
        ge_ds_uint(d, r->n, 0, false);
        ge_ds_cat(d, " ambigu\xc3\xaft\xc3\xa9s) : flottant encore trop impr\xc3\xa9" "cis");
        break;
    case GE_AR_RATIO:
        ge_ds_cat(d, "ratio ");
        ds_fr(d, r->ratio, 1);
        ge_ds_cat(d, " < ");
        ds_fr(d, r->threshold, 1);
        break;
    case GE_AR_INCONSISTENT:
        ge_ds_cat(d, "flottant incoh\xc3\xa9rent avec l'entier le plus proche (\xcf\x87\xc2\xb2 ");
        ds_fr(d, r->ratio, 1);
        ge_ds_cat(d, " > ");
        ds_fr(d, r->threshold, 1);
        ge_ds_cat(d, " pour ");
        ge_ds_uint(d, r->n, 0, false);
        ge_ds_cat(d, " ambigu\xc3\xaft\xc3\xa9s)");
        if (r->has_sat) {
            ge_ds_cat(d, " : ");
            ds_sat(d, r->sat);
            ge_ds_cat(d, " en cause (biais de phase ou saut ?)");
        } else {
            ge_ds_cat(d, " : biais de phase ou mod\xc3\xa8le faux ?");
        }
        break;
    case GE_AR_RESIDUAL:
        ge_ds_cat(d, "r\xc3\xa9sidu de phase apr\xc3\xa8s fixation : ");
        ds_sat(d, r->sat);
        ge_ds_ch(d, ' ');
        ds_band(d, r->sat.sys, r->band);
        ge_ds_cat(d, " \xc3\xa0 ");
        ds_fr(d, r->sigma, 1);
        ge_ds_cat(d, " \xcf\x83 (biais de phase ou entier faux)");
        break;
    case GE_AR_POSITION_NOT_FIXED:
        ge_ds_cat(d, "fixation partielle (");
        ge_ds_uint(d, r->n_fixed, 0, false);
        ge_ds_cat(d, " combinaisons enti\xc3\xa8res sur ");
        ge_ds_uint(d, r->n, 0, false);
        ge_ds_cat(d, ") : position pas encore fix\xc3\xa9" "e (variance ");
        ds_fr(d, r->ratio, 1);
        ge_ds_cat(d, " fois celle d'une fixation compl\xc3\xa8te, seuil ");
        ds_fr(d, r->min, 1);
        ge_ds_ch(d, ')');
        break;
    case GE_AR_POSITION_IMPRECISE:
        ge_ds_cat(d, "ambigu\xc3\xaft\xc3\xa9s fix\xc3\xa9" "es (");
        ge_ds_uint(d, r->n_fixed, 0, false);
        ge_ds_cat(d, " combinaisons enti\xc3\xa8res sur ");
        ge_ds_uint(d, r->n, 0, false);
        ge_ds_cat(d, "), mais g\xc3\xa9om\xc3\xa9trie trop faible : position connue \xc3\xa0 ");
        ds_fr(d, r->sigma_h_m, 2);
        ge_ds_cat(d, " m en plan et ");
        ds_fr(d, r->sigma_u_m, 2);
        ge_ds_cat(d, " m en hauteur seulement (\xc3\xa9" "carts-types ; seuils ");
        ds_fr(d, r->max_h_m, 2);
        ge_ds_cat(d, " et ");
        ds_fr(d, r->max_u_m, 2);
        ge_ds_cat(d, " m)");
        break;
    default:
        ge_ds_cat(d, "maintien contredit (");
        ds_sat(d, r->sat);
        ge_ds_ch(d, ' ');
        ds_band(d, r->sat.sys, r->band);
        ge_ds_cat(d, " : ");
        ge_ds_cat(d, r->detail);
        ge_ds_cat(d, ") : ambigu\xc3\xaft\xc3\xa9s r\xc3\xa9initialis\xc3\xa9" "es");
        break;
    }
}

size_t ge_ar_refusal_format(const ge_ar_refusal *r, char *out, size_t cap)
{
    ge_ds d = {0};
    refusal_ds(&d, r);
    size_t n = d.oom ? 0 : d.len;
    if (cap) {
        size_t k = n < cap - 1 ? n : cap - 1;
        if (k) memcpy(out, d.s, k);
        out[k] = 0;
    }
    ge_ds_free(&d);
    return n;
}

/* ---- Résultats ------------------------------------------------------------------------------ */
static void excluded_free(ge_ar_excluded *e, size_t n)
{
    for (size_t i = 0; i < n; i++) free(e[i].why.s);
    free(e);
}

void ge_ar_summary_free(ge_ar_summary *s)
{
    if (!s) return;
    excluded_free(s->excluded, s->n_excluded);
    free(s->reason.s);
    memset(s, 0, sizeof *s);
}

static bool excluded_copy(ge_ar_excluded **dst, const ge_ar_excluded *src, size_t n)
{
    *dst = calloc(n + 1, sizeof **dst);
    if (!*dst) return false;
    for (size_t i = 0; i < n; i++) {
        (*dst)[i].sat = src[i].sat;
        if (src[i].why.len) {
            (*dst)[i].why.s = malloc(src[i].why.len + 1);
            if (!(*dst)[i].why.s) {
                excluded_free(*dst, i);
                *dst = nullptr;
                return false;
            }
            memcpy((*dst)[i].why.s, src[i].why.s, src[i].why.len + 1);
            (*dst)[i].why.len = src[i].why.len;
        }
    }
    return true;
}

int ge_ar_summary_clone(ge_ar_summary *dst, const ge_ar_summary *src)
{
    ge_ar_summary s = *src;
    s.excluded = nullptr;
    s.reason = (ge_string){0};
    if (!excluded_copy(&s.excluded, src->excluded, src->n_excluded)) return GC_ERR_NOMEM;
    if (src->reason.len) {
        s.reason.s = malloc(src->reason.len + 1);
        if (!s.reason.s) {
            excluded_free(s.excluded, s.n_excluded);
            return GC_ERR_NOMEM;
        }
        memcpy(s.reason.s, src->reason.s, src->reason.len + 1);
    }
    *dst = s;
    return GC_OK;
}

void ge_ar_result_free(ge_ar_result *r)
{
    if (!r) return;
    free(r->fixed_sd);
    excluded_free(r->excluded, r->n_excluded);
    memset(r, 0, sizeof *r);
}

int ge_ar_result_summary(const ge_ar_result *r, ge_ar_summary *out)
{
    ge_ar_summary s;
    memset(&s, 0, sizeof s);
    s.fixed = r->fixed;
    s.ratio = r->ratio;
    s.success_rate = r->success_rate;
    s.n_candidates = r->n_candidates;
    s.n_fixed = r->n_fixed;
    s.n_held = r->n_held;
    s.max_resid_sigma = r->max_resid_sigma;
    s.consistency = r->consistency;
    s.pos_var_ratio = r->pos_var_ratio;
    if (!excluded_copy(&s.excluded, r->excluded, r->n_excluded)) return GC_ERR_NOMEM;
    s.n_excluded = r->n_excluded;
    s.has_refusal = r->has_refusal;
    s.refusal = r->refusal;
    if (r->has_refusal) {
        ge_ds d = {0};
        refusal_ds(&d, &r->refusal);
        if (d.oom) {
            ge_ds_free(&d);
            excluded_free(s.excluded, s.n_excluded);
            return GC_ERR_NOMEM;
        }
        s.reason = (ge_string){d.s, d.len};
    }
    *out = s;
    return GC_OK;
}

/* ---- Mémoire ----------------------------------------------------------------------------------- */
void ge_ar_memory_free(ge_ar_memory *m)
{
    if (!m) return;
    free(m->refs);
    free(m->streak);
    free(m->held);
    memset(m, 0, sizeof *m);
}

static ge_ar_sd_entry *sd_find(ge_ar_sd_entry *v, size_t n, gc_sat s, uint8_t b, gc_sat r)
{
    for (size_t i = 0; i < n; i++)
        if (sat_eq(v[i].sat, s) && v[i].band == b && sat_eq(v[i].ref, r)) return &v[i];
    return nullptr;
}

static int cmp_held(const ge_ar_sd_entry *a, const ge_ar_sd_entry *b)
{
    int ka[4] = {sys_rank(a->sat.sys), a->band, a->sat.prn, a->ref.prn};
    int kb[4] = {sys_rank(b->sat.sys), b->band, b->sat.prn, b->ref.prn};
    for (int i = 0; i < 4; i++)
        if (ka[i] != kb[i]) return ka[i] < kb[i] ? -1 : 1;
    return 0;
}

int ge_ar_memory_held(const ge_ar_memory *m, ge_fixed_sd **out, size_t *n)
{
    if (!m || !out || !n) return GC_ERR_NULL;
    ge_ar_sd_entry *v = malloc((m->n_held + 1) * sizeof *v);
    *out = malloc((m->n_held + 1) * sizeof **out);
    if (!v || !*out) {
        free(v);
        free(*out);
        return GC_ERR_NOMEM;
    }
    if (m->n_held) memcpy(v, m->held, m->n_held * sizeof *v);
    for (size_t i = 1; i < m->n_held; i++)
        for (size_t j = i; j > 0 && cmp_held(&v[j - 1], &v[j]) > 0; j--) {
            ge_ar_sd_entry x = v[j];
            v[j] = v[j - 1];
            v[j - 1] = x;
        }
    for (size_t i = 0; i < m->n_held; i++) (*out)[i] = (ge_fixed_sd){v[i].sat, v[i].band, v[i].ref, v[i].n};
    *n = m->n_held;
    free(v);
    return GC_OK;
}

/* ---- Sélection des simples différences ------------------------------------------------------- */
typedef struct {
    size_t i, r;
    gc_sat sat;
    uint8_t band;
    gc_sat ref_sat;
} sd_t;

static bool sys_allowed(const ge_ar_config *cfg, gc_constellation s)
{
    for (size_t i = 0; i < cfg->n_systems; i++)
        if (cfg->systems[i] == s) return true;
    return false;
}

static bool sat_in(const gc_sat *v, size_t n, gc_sat s)
{
    for (size_t i = 0; i < n; i++)
        if (sat_eq(v[i], s)) return true;
    return false;
}

/* `select` : simples différences dans sds (capacité n_ambs), *eligible, *with_bias. */
static int select_sds(const ge_ar_config *cfg, const ge_amb_info *ambs, size_t na, const cp_mat *p,
                      const gc_sat *excl, size_t nex, ge_ar_memory *mem, sd_t *sds, size_t *nsd, size_t *eligible,
                      size_t *with_bias)
{
    *eligible = *with_bias = 0;
    *nsd = 0;
    const ge_amb_info **g = malloc((na + 1) * sizeof *g);
    if (!g) return GC_ERR_NOMEM;
    size_t ng = 0;
    for (size_t k = 0; k < na; k++) {
        const ge_amb_info *a = &ambs[k];
        if (a->sat.sys == GC_GLONASS || !sys_allowed(cfg, a->sat.sys)) continue;
        double v = CP_AT(p, a->idx, a->idx);
        double span_min = (double)(cfg->min_arc_epochs > 0 ? cfg->min_arc_epochs - 1 : 0) * fmax(cfg->min_arc_step_s, 0.0);
        if (a->el_deg < cfg->min_elevation_deg || a->arc_epochs < cfg->min_arc_epochs || a->arc_span_s + 1e-6 < span_min || isnan(v) ||
            v > cfg->max_var_cycles2 || sat_in(excl, nex, a->sat))
            continue;
        (*eligible)++;
        if (!a->bias_ok) continue;
        (*with_bias)++;
        g[ng++] = a;
    }
    /* Groupes (système, bande), dans l'ordre (rang du système, bande). */
    bool *done = calloc(ng + 1, sizeof *done);
    const ge_amb_info **grp = malloc((ng + 1) * sizeof *grp);
    if (!done || !grp) {
        free(g);
        free(done);
        free(grp);
        return GC_ERR_NOMEM;
    }
    for (;;) {
        /* Plus petite clé restante. */
        size_t best = SIZE_MAX;
        for (size_t k = 0; k < ng; k++) {
            if (done[k]) continue;
            if (best == SIZE_MAX) {
                best = k;
                continue;
            }
            uint8_t rk = sys_rank(g[k]->sat.sys), rb = sys_rank(g[best]->sat.sys);
            if (rk < rb || (rk == rb && g[k]->band < g[best]->band)) best = k;
        }
        if (best == SIZE_MAX) break;
        gc_constellation ks = g[best]->sat.sys;
        uint8_t kb = g[best]->band;
        size_t n = 0;
        for (size_t k = 0; k < ng; k++)
            if (!done[k] && g[k]->sat.sys == ks && g[k]->band == kb) {
                grp[n++] = g[k];
                done[k] = true;
            }
        for (size_t a = 1; a < n; a++)
            for (size_t b = a; b > 0 && grp[b - 1]->sat.prn > grp[b]->sat.prn; b--) {
                const ge_amb_info *x = grp[b];
                grp[b] = grp[b - 1];
                grp[b - 1] = x;
            }
        if (n < 2) continue;
        const ge_amb_info *r = nullptr;
        ge_ar_ref *ref = nullptr;
        for (size_t q = 0; q < mem->n_refs; q++)
            if (mem->refs[q].sys == ks && mem->refs[q].band == kb) ref = &mem->refs[q];
        if (ref)
            for (size_t q = 0; q < n && !r; q++)
                if (sat_eq(grp[q]->sat, ref->sat)) r = grp[q];
        if (!r) {
            r = grp[0];
            for (size_t q = 1; q < n; q++) {
                int c = gc_total_cmp(grp[q]->el_deg, r->el_deg);
                if (c == 0) c = grp[q]->arc_epochs < r->arc_epochs ? -1 : grp[q]->arc_epochs > r->arc_epochs;
                if (c >= 0) r = grp[q];
            }
        }
        if (!ref) {
            if (!grow((void **)&mem->refs, &mem->cap_refs, mem->n_refs + 1, sizeof *mem->refs)) {
                free(g);
                free(done);
                free(grp);
                return GC_ERR_NOMEM;
            }
            ref = &mem->refs[mem->n_refs++];
            ref->sys = ks;
            ref->band = kb;
        }
        ref->sat = r->sat;
        for (size_t q = 0; q < n; q++)
            if (grp[q]->idx != r->idx) sds[(*nsd)++] = (sd_t){grp[q]->idx, r->idx, grp[q]->sat, grp[q]->band, r->sat};
    }
    free(g);
    free(done);
    free(grp);
    return GC_OK;
}

/* `sym(m)` = (m + mᵀ) · 0,5, en place. */
static int sym(cp_mat *m)
{
    cp_mat t = {0};
    int rc = cp_mat_transpose(&t, m);
    if (!rc) rc = cp_mat_add(m, m, &t);
    if (!rc) rc = cp_mat_scale(m, m, 0.5);
    cp_mat_free(&t);
    return rc;
}

/* `fixed_residuals` : *has_worst et (sat, bande, σ), plus grand résidu normalisé. */
static double fixed_residuals(const ge_phase_row *rows, size_t nr, const cp_mat *dx, double thr, bool *has_worst,
                              gc_sat *ws, uint8_t *wb, double *wz)
{
    *has_worst = false;
    double mx = 0.0;
    for (size_t k = 0; k < nr; k++) {
        const ge_phase_row *row = &rows[k];
        if (!row->active) continue;
        double sigma = sqrt(row->r);
        if (isnan(sigma) || sigma <= 0.0) continue;
        double hdx = -0.0;
        for (size_t a = 0; a < row->n_h; a++)
            hdx += row->h[a].h * (row->h[a].i < dx->nrows ? dx->data[row->h[a].i] : 0.0);
        double fixed = row->post - hdx;
        double z = fabs(row->post) / sigma > thr ? (fabs(fixed) - fabs(row->post)) / sigma : fabs(fixed) / sigma;
        mx = fmax(mx, z);
        if (z > thr && (!*has_worst || z > *wz)) {
            *has_worst = true;
            *ws = row->sat;
            *wb = row->band;
            *wz = z;
        }
    }
    return mx;
}

/* `ils_distance` : GC_OK (*out) ou GC_NONE. */
static int ils_distance(const double *a, size_t n, const cp_mat *q, size_t max_iter, double *out)
{
    ge_decorrelated dec = {0};
    int rc = ge_decorrelate(&dec, a, n, q);
    if (rc) return rc;
    ge_lambda_search s = {0};
    rc = ge_decorrelated_search(&dec, 0, 1, max_iter, &s);
    ge_decorrelated_free(&dec);
    if (rc) return rc;
    rc = (s.complete && s.n_cands > 0) ? GC_OK : GC_NONE;
    if (rc == GC_OK) *out = s.dists[0];
    ge_lambda_search_free(&s);
    return rc;
}

/* `identify` : GC_OK (*sat, *t), GC_NONE, ou erreur de mémoire. */
static int identify(const ge_ar_config *cfg, const sd_t *sds, size_t nsd, const double *a_sd, const cp_mat *q_sd,
                    gc_sat *out_sat, double *out_t)
{
    double full;
    int rc = ils_distance(a_sd, nsd, q_sd, cfg->max_search_iter, &full);
    if (rc) return rc;
    gc_sat *sats = malloc((2 * nsd + 1) * sizeof *sats);
    size_t *keep = malloc((nsd + 1) * sizeof *keep);
    double *a = malloc((nsd + 1) * sizeof *a);
    typedef struct {
        gc_sat sat;
        double norm;
        bool *removed;
        size_t n_removed;
    } cand_t;
    cand_t *cands = calloc(2 * nsd + 1, sizeof *cands);
    cp_mat q = {0};
    size_t nc = 0;
    rc = GC_ERR_NOMEM;
    if (!sats || !keep || !a || !cands) goto done;
    size_t ns = 0;
    for (size_t i = 0; i < nsd; i++) {
        sats[ns++] = sds[i].sat;
        sats[ns++] = sds[i].ref_sat;
    }
    for (size_t i = 1; i < ns; i++)
        for (size_t j = i; j > 0; j--) {
            uint8_t r1 = sys_rank(sats[j - 1].sys), r2 = sys_rank(sats[j].sys);
            if (r1 < r2 || (r1 == r2 && sats[j - 1].prn <= sats[j].prn)) break;
            gc_sat x = sats[j];
            sats[j] = sats[j - 1];
            sats[j - 1] = x;
        }
    size_t u = 0;
    for (size_t i = 0; i < ns; i++)
        if (u == 0 || !sat_eq(sats[u - 1], sats[i])) sats[u++] = sats[i];
    ns = u;
    double pq = 1.0 - cfg->consistency_alpha;
    for (size_t si = 0; si < ns; si++) {
        gc_sat sat = sats[si];
        size_t nk = 0;
        for (size_t i = 0; i < nsd; i++)
            if (!sat_eq(sds[i].sat, sat) && !sat_eq(sds[i].ref_sat, sat)) keep[nk++] = i;
        size_t m = nsd - nk;
        if (nk == 0 || m == 0) continue;
        for (size_t r = 0; r < nk; r++) a[r] = a_sd[keep[r]];
        if (cp_mat_zeros(&q, nk, nk)) goto done;
        for (size_t c = 0; c < nk; c++)
            for (size_t r = 0; r < nk; r++) CP_AT(&q, r, c) = CP_AT(q_sd, keep[r], keep[c]);
        double rest;
        int r2 = ils_distance(a, nk, &q, cfg->max_search_iter, &rest);
        if (r2 == GC_ERR_NOMEM) goto done;
        if (r2 != GC_OK) continue;
        if (rest > ge_chi2_quantile(nk, pq)) continue;
        double norm = (full - rest) / ge_chi2_quantile(m, pq);
        if (norm > 1.0) {
            bool *rem = calloc(nsd + 1, sizeof *rem);
            if (!rem) goto done;
            size_t k2 = 0;
            for (size_t i = 0; i < nsd; i++) {
                bool kept = k2 < nk && keep[k2] == i;
                if (kept)
                    k2++;
                else
                    rem[i] = true;
            }
            cands[nc++] = (cand_t){sat, norm, rem, m};
        }
    }
    /* Candidats minimaux. */
    typedef struct {
        gc_sat sat;
        double norm;
    } min_t;
    min_t *mins = malloc((nc + 1) * sizeof *mins);
    if (!mins) goto done;
    size_t nm = 0;
    for (size_t c = 0; c < nc; c++) {
        bool sup = false;
        for (size_t o = 0; o < nc && !sup; o++) {
            if (cands[o].n_removed >= cands[c].n_removed) continue;
            bool all = true;
            for (size_t i = 0; i < nsd && all; i++)
                if (cands[o].removed[i] && !cands[c].removed[i]) all = false;
            sup = all;
        }
        if (!sup) mins[nm++] = (min_t){cands[c].sat, cands[c].norm};
    }
    /* Tri décroissant stable. */
    for (size_t i = 1; i < nm; i++)
        for (size_t j = i; j > 0 && gc_total_cmp(mins[j].norm, mins[j - 1].norm) > 0; j--) {
            min_t x = mins[j];
            mins[j] = mins[j - 1];
            mins[j - 1] = x;
        }
    rc = GC_NONE;
    if (nm == 1 || (nm >= 2 && mins[0].norm >= 2.0 * mins[1].norm)) {
        *out_sat = mins[0].sat;
        *out_t = mins[0].norm;
        rc = GC_OK;
    }
    free(mins);
done:
    for (size_t c = 0; c < nc; c++) free(cands[c].removed);
    free(cands);
    free(sats);
    free(keep);
    free(a);
    cp_mat_free(&q);
    return rc;
}

/* ---- Position déterminée -------------------------------------------------------------------- */
static void position_sigmas(const double pos[3], const double cov[3][3], double *sh, double *su)
{
    ge_geodetic g = ge_geodetic_from_ecef(pos);
    double e[3], n[3], u[3];
    ge_geodetic_enu_axes(&g, e, n, u);
    const double *d[3] = {e, n, u};
    double v[3];
    for (int k = 0; k < 3; k++) {
        double s = 0.0;
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++) s += d[k][a] * cov[a][b] * d[k][b];
        v[k] = fmax(s, 0.0);
    }
    *sh = sqrt(v[0] + v[1]);
    *su = sqrt(v[2]);
}

static int fixable_single_differences(const ge_ar_config *cfg, const ge_amb_info *ambs, size_t na, const cp_mat *p,
                                      const gc_sat *excl, size_t nex, cp_mat *d)
{
    typedef struct {
        uint8_t r, b;
        size_t first;
    } key_t;
    key_t *keys = malloc((na + 1) * sizeof *keys);
    size_t *gid = malloc((na + 1) * sizeof *gid);
    size_t *ord = malloc((na + 1) * sizeof *ord);
    if (!keys || !gid || !ord) {
        free(keys);
        free(gid);
        free(ord);
        return GC_ERR_NOMEM;
    }
    size_t nk = 0, nsel = 0;
    for (size_t k = 0; k < na; k++) {
        const ge_amb_info *a = &ambs[k];
        if (a->sat.sys == GC_GLONASS || !sys_allowed(cfg, a->sat.sys) || !a->bias_ok ||
            a->el_deg < cfg->min_elevation_deg || !isfinite(CP_AT(p, a->idx, a->idx)) || sat_in(excl, nex, a->sat))
            continue;
        uint8_t r = sys_rank(a->sat.sys);
        size_t g = SIZE_MAX;
        for (size_t q = 0; q < nk && g == SIZE_MAX; q++)
            if (keys[q].r == r && keys[q].b == a->band) g = q;
        if (g == SIZE_MAX) {
            keys[nk] = (key_t){r, a->band, a->idx};
            g = nk++;
        }
        gid[nsel] = g;
        ord[nsel++] = a->idx;
    }
    /* Groupes triés par clé (tri stable). */
    size_t *gorder = malloc((nk + 1) * sizeof *gorder);
    if (!gorder) {
        free(keys);
        free(gid);
        free(ord);
        return GC_ERR_NOMEM;
    }
    for (size_t q = 0; q < nk; q++) gorder[q] = q;
    for (size_t i = 1; i < nk; i++)
        for (size_t j = i; j > 0; j--) {
            key_t *x = &keys[gorder[j - 1]], *y = &keys[gorder[j]];
            if (x->r < y->r || (x->r == y->r && x->b <= y->b)) break;
            size_t t = gorder[j];
            gorder[j] = gorder[j - 1];
            gorder[j - 1] = t;
        }
    size_t nrows = nsel - nk;
    int rc = cp_mat_zeros(d, nrows, p->nrows);
    size_t row = 0;
    for (size_t q = 0; rc == GC_OK && q < nk; q++) {
        size_t g = gorder[q];
        bool first = true;
        for (size_t s = 0; s < nsel; s++) {
            if (gid[s] != g) continue;
            if (first) {
                first = false;
                continue;
            }
            CP_AT(d, row, ord[s]) = 1.0;
            CP_AT(d, row, keys[g].first) = -1.0;
            row++;
        }
    }
    free(keys);
    free(gid);
    free(ord);
    free(gorder);
    return rc;
}

/* `position_variance_ratio` : GC_OK (*out) ou GC_NONE. */
static int position_variance_ratio(const cp_mat *p, const cp_mat *d_all, const size_t pos_idx[3],
                                   const double cov[3][3], double *out)
{
    size_t m = d_all->nrows;
    cp_mat dt = {0}, pdt = {0}, q_all = {0}, pd_p = {0}, pd_pt = {0}, ch = {0}, sol = {0}, corr = {0}, full = {0},
           fs = {0}, chf = {0}, l = {0}, l_inv = {0}, part = {0}, t1 = {0}, l_invt = {0}, ev = {0};
    int rc = GC_ERR_NOMEM;
    if (cp_mat_transpose(&dt, d_all) || cp_mat_mul(&pdt, p, &dt) || cp_mat_mul(&q_all, d_all, &pdt) || sym(&q_all))
        goto done;
    if (cp_mat_zeros(&pd_p, 3, m)) goto done;
    for (size_t c = 0; c < m; c++)
        for (size_t a = 0; a < 3; a++) CP_AT(&pd_p, a, c) = CP_AT(&pdt, pos_idx[a], c);
    int r = cp_cholesky(&ch, &q_all);
    if (r == GC_NONE) {
        rc = GC_NONE;
        goto done;
    }
    if (r || cp_mat_transpose(&pd_pt, &pd_p) || cp_cholesky_solve(&sol, &ch, &pd_pt) || cp_mat_mul(&corr, &pd_p, &sol))
        goto done;
    if (cp_mat_zeros(&full, 3, 3)) goto done;
    for (size_t b = 0; b < 3; b++)
        for (size_t a = 0; a < 3; a++) CP_AT(&full, a, b) = CP_AT(p, pos_idx[a], pos_idx[b]) - CP_AT(&corr, a, b);
    if (sym(&full)) goto done;
    double scale = 0.0;
    for (size_t i = 0; i < 3; i++) scale += CP_AT(&full, i, i);
    scale /= 3.0;
    if (!(isfinite(scale) && scale > 0.0)) {
        rc = GC_NONE;
        goto done;
    }
    if (cp_mat_div(&fs, &full, scale)) goto done;
    r = cp_cholesky(&chf, &fs);
    if (r == GC_NONE) {
        rc = GC_NONE;
        goto done;
    }
    if (r || cp_cholesky_l(&l, &chf)) goto done;
    r = cp_mat_try_inverse(&l_inv, &l);
    if (r == GC_NONE) {
        rc = GC_NONE;
        goto done;
    }
    if (r || cp_mat_zeros(&part, 3, 3)) goto done;
    for (size_t b = 0; b < 3; b++)
        for (size_t a = 0; a < 3; a++) CP_AT(&part, a, b) = cov[a][b] / scale;
    if (cp_mat_mul(&t1, &l_inv, &part) || cp_mat_transpose(&l_invt, &l_inv) || cp_mat_mul(&t1, &t1, &l_invt) ||
        sym(&t1))
        goto done;
    r = cp_symmetric_eigenvalues(&ev, &t1);
    if (r == GC_ERR_ARG) {
        /* nalgebra panique (discriminant NaN) : pas de rapport. */
        rc = GC_NONE;
        goto done;
    }
    if (r) goto done;
    double ratio = 0.0;
    for (size_t i = 0; i < ev.nrows; i++) ratio = fmax(ratio, ev.data[i]);
    rc = isfinite(ratio) ? GC_OK : GC_NONE;
    if (rc == GC_OK) *out = ratio;
done:;
    cp_mat *ms[] = {&dt, &pdt, &q_all, &pd_p, &pd_pt, &ch, &sol, &corr, &full, &fs, &chf, &l, &l_inv, &part, &t1, &l_invt, &ev};
    for (size_t i = 0; i < sizeof ms / sizeof ms[0]; i++) cp_mat_free(ms[i]);
    return rc;
}

/* ---- Maintien ---------------------------------------------------------------------------------- */
static const ge_amb_info *find_amb(const ge_amb_info *ambs, size_t na, gc_sat s, uint8_t b)
{
    for (size_t i = 0; i < na; i++)
        if (sat_eq(ambs[i].sat, s) && ambs[i].band == b) return &ambs[i];
    return nullptr;
}

static int rollback(ge_ppp *ppp, const ge_ar_config *cfg, ge_ar_memory *mem)
{
    int rc = ge_ppp_reset_ambiguities(ppp);
    ge_ppp_inflate_position(ppp, ROLLBACK_POS_SIGMA_M * ROLLBACK_POS_SIGMA_M);
    mem->n_held = 0;
    mem->n_streak = 0;
    uint32_t c = cfg->hold_min_epochs > UINT32_MAX / 2 ? UINT32_MAX : cfg->hold_min_epochs * 2;
    mem->cooldown = c > 1 ? c : 1;
    mem->releases++;
    return rc;
}

static void hold_fault(ge_ar_refusal *f, gc_sat s, uint8_t b, const char *detail)
{
    memset(f, 0, sizeof *f);
    f->kind = GE_AR_HOLD_RELEASED;
    f->sat = s;
    f->band = b;
    snprintf(f->detail, sizeof f->detail, "%s", detail);
}

/* `check_hold` : *has_fault et *fault ; erreur de mémoire possible. */
static int check_hold(ge_ppp *ppp, const ge_ar_config *cfg, const ge_amb_info *ambs, size_t na,
                      const ge_phase_row *rows, size_t nr, ge_ar_memory *mem, bool *has_fault, ge_ar_refusal *fault)
{
    *has_fault = false;
    if (mem->n_held == 0) return GC_OK;
    size_t k = 0;
    for (size_t i = 0; i < mem->n_held; i++) {
        const ge_ar_sd_entry *h = &mem->held[i];
        const ge_amb_info *a = find_amb(ambs, na, h->sat, h->band), *c = find_amb(ambs, na, h->ref, h->band);
        if (a && c && a->arc_id == h->arc_sat && c->arc_id == h->arc_ref) mem->held[k++] = *h;
    }
    mem->n_held = k;
    if (k == 0) return GC_OK;
    ge_ar_sd_entry *keys = malloc(k * sizeof *keys);
    if (!keys) return GC_ERR_NOMEM;
    memcpy(keys, mem->held, k * sizeof *keys);
    for (size_t i = 1; i < k; i++)
        for (size_t j = i; j > 0 && cmp_held(&keys[j - 1], &keys[j]) > 0; j--) {
            ge_ar_sd_entry x = keys[j];
            keys[j] = keys[j - 1];
            keys[j - 1] = x;
        }
    const double *x = ppp->x.data;
    for (size_t i = 0; i < k && !*has_fault; i++) {
        const ge_amb_info *a = find_amb(ambs, na, keys[i].sat, keys[i].band), *c = find_amb(ambs, na, keys[i].ref, keys[i].band);
        if (!a || !c) continue;
        double dev = x[a->idx] - x[c->idx] - (double)keys[i].n;
        if (fabs(dev) > HOLD_MAX_DRIFT_CYCLES) {
            ge_ds d = {0};
            ge_ds_cat(&d, "le flottant s'\xc3\xa9" "carte de ");
            ds_fr(&d, dev, 2);
            ge_ds_cat(&d, " cycle");
            hold_fault(fault, keys[i].sat, keys[i].band, d.oom ? "" : d.s);
            ge_ds_free(&d);
            *has_fault = true;
        }
    }
    gc_sat *sats = malloc((2 * k + 1) * sizeof *sats);
    if (!sats) {
        free(keys);
        return GC_ERR_NOMEM;
    }
    size_t ns = 0;
    for (size_t i = 0; i < k; i++) {
        if (!sat_in(sats, ns, keys[i].sat)) sats[ns++] = keys[i].sat;
        if (!sat_in(sats, ns, keys[i].ref)) sats[ns++] = keys[i].ref;
    }
    free(keys);
    if (!*has_fault) {
        double thr = 1.5 * cfg->max_resid_sigma, wz = 0.0;
        bool hw = false;
        gc_sat ws = {GC_GPS, 0};
        uint8_t wb = 0;
        for (size_t i = 0; i < nr; i++) {
            if (!rows[i].active || !sat_in(sats, ns, rows[i].sat)) continue;
            double z = fabs(rows[i].post) / sqrt(rows[i].r);
            if (z > thr && (!hw || z > wz)) {
                hw = true;
                ws = rows[i].sat;
                wb = rows[i].band;
                wz = z;
            }
        }
        if (hw) {
            ge_ds d = {0};
            ge_ds_cat(&d, "r\xc3\xa9sidu de phase ");
            ds_fr(&d, wz, 1);
            ge_ds_cat(&d, " \xcf\x83");
            hold_fault(fault, ws, wb, d.oom ? "" : d.s);
            ge_ds_free(&d);
            *has_fault = true;
        }
    }
    if (!*has_fault) {
        typedef struct {
            gc_sat s;
            uint8_t b;
        } rj_t;
        rj_t *rj = malloc((nr + 1) * sizeof *rj);
        if (!rj) {
            free(sats);
            return GC_ERR_NOMEM;
        }
        size_t nj = 0;
        for (size_t i = 0; i < nr; i++)
            if (!rows[i].active && sat_in(sats, ns, rows[i].sat)) rj[nj++] = (rj_t){rows[i].sat, rows[i].band};
        for (size_t i = 1; i < nj; i++)
            for (size_t j = i; j > 0; j--) {
                int a1[3] = {sys_rank(rj[j - 1].s.sys), rj[j - 1].s.prn, rj[j - 1].b};
                int a2[3] = {sys_rank(rj[j].s.sys), rj[j].s.prn, rj[j].b};
                int c = 0;
                for (int q = 0; q < 3 && !c; q++) c = a1[q] < a2[q] ? -1 : a1[q] > a2[q];
                if (c <= 0) break;
                rj_t t = rj[j];
                rj[j] = rj[j - 1];
                rj[j - 1] = t;
            }
        size_t n_sats = 0;
        gc_sat *u = malloc((nj + 1) * sizeof *u);
        if (!u) {
            free(rj);
            free(sats);
            return GC_ERR_NOMEM;
        }
        for (size_t i = 0; i < nj; i++)
            if (!sat_in(u, n_sats, rj[i].s)) u[n_sats++] = rj[i].s;
        free(u);
        if (n_sats >= 2) {
            char d[96];
            snprintf(d, sizeof d, "phases rejet\xc3\xa9" "es sur %zu satellites maintenus", n_sats);
            hold_fault(fault, rj[0].s, rj[0].b, d);
            *has_fault = true;
        }
        free(rj);
    }
    free(sats);
    if (*has_fault) return rollback(ppp, cfg, mem);
    return GC_OK;
}

static int apply_hold(ge_ppp *ppp, const size_t (*cons)[2], const int64_t *vals, size_t m, double sigma)
{
    size_t n = ppp->x.nrows;
    cp_mat h = {0}, v = {0}, rm = {0}, ht = {0}, pht = {0}, s = {0}, ch = {0}, phtt = {0}, kx = {0}, kg = {0},
           dx = {0}, ikh = {0}, t1 = {0}, t2 = {0}, ikht = {0}, kgt = {0};
    int rc = GC_ERR_NOMEM;
    if (cp_mat_zeros(&h, m, n) || cp_mat_zeros(&v, m, 1)) goto done;
    for (size_t row = 0; row < m; row++) {
        CP_AT(&h, row, cons[row][0]) = 1.0;
        CP_AT(&h, row, cons[row][1]) = -1.0;
        v.data[row] = (double)vals[row] - (ppp->x.data[cons[row][0]] - ppp->x.data[cons[row][1]]);
    }
    if (cp_mat_identity(&rm, m, m) || cp_mat_scale(&rm, &rm, cp_powi(fmax(sigma, 1e-4), 2)) ||
        cp_mat_transpose(&ht, &h) || cp_mat_mul(&pht, &ppp->p, &ht) || cp_mat_mul(&s, &h, &pht) ||
        cp_mat_add(&s, &s, &rm) || sym(&s))
        goto done;
    int r = cp_cholesky(&ch, &s);
    if (r == GC_NONE) {
        rc = GC_OK;
        goto done;
    }
    if (r || cp_mat_transpose(&phtt, &pht) || cp_cholesky_solve(&kx, &ch, &phtt) || cp_mat_transpose(&kg, &kx) ||
        cp_mat_mul(&dx, &kg, &v) || cp_mat_identity(&ikh, n, n) || cp_mat_mul(&t1, &kg, &h) ||
        cp_mat_subm(&ikh, &ikh, &t1) || cp_mat_mul(&t1, &ikh, &ppp->p) || cp_mat_transpose(&ikht, &ikh) ||
        cp_mat_mul(&t1, &t1, &ikht) || cp_mat_mul(&t2, &kg, &rm) || cp_mat_transpose(&kgt, &kg) ||
        cp_mat_mul(&t2, &t2, &kgt) || cp_mat_add(&t1, &t1, &t2) || sym(&t1))
        goto done;
    rc = ge_ppp_apply_update(ppp, &dx, &t1);
done:;
    cp_mat *ms[] = {&h, &v, &rm, &ht, &pht, &s, &ch, &phtt, &kx, &kg, &dx, &ikh, &t1, &t2, &ikht, &kgt};
    for (size_t i = 0; i < sizeof ms / sizeof ms[0]; i++) cp_mat_free(ms[i]);
    return rc;
}

/* `hold_update` : *has_fault si le maintien est contredit (retour arrière fait). */
static int hold_update(ge_ppp *ppp, const ge_ar_config *cfg, const ge_amb_info *ambs, size_t na, ge_ar_memory *mem,
                       const ge_fixed_sd *fsd, size_t nf, bool *has_fault, ge_ar_refusal *fault)
{
    *has_fault = false;
    for (size_t i = 0; i < nf; i++) {
        const ge_ar_sd_entry *h = sd_find(mem->held, mem->n_held, fsd[i].sat, fsd[i].band, fsd[i].ref);
        if (h && h->n != fsd[i].n) {
            int64_t hn = h->n;
            int rc = rollback(ppp, cfg, mem);
            char d[96];
            snprintf(d, sizeof d, "entier fix\xc3\xa9 %lld au lieu de %lld", (long long)fsd[i].n, (long long)hn);
            hold_fault(fault, fsd[i].sat, fsd[i].band, d);
            *has_fault = true;
            return rc;
        }
    }
    ge_ar_sd_entry *ns = malloc((nf + 1) * sizeof *ns);
    if (!ns) return GC_ERR_NOMEM;
    size_t nns = 0;
    for (size_t i = 0; i < nf; i++) {
        const ge_ar_sd_entry *o = sd_find(mem->streak, mem->n_streak, fsd[i].sat, fsd[i].band, fsd[i].ref);
        uint32_t count = (o && o->n == fsd[i].n) ? o->count + 1 : 1;
        ge_ar_sd_entry *e = sd_find(ns, nns, fsd[i].sat, fsd[i].band, fsd[i].ref);
        if (!e) e = &ns[nns++];
        *e = (ge_ar_sd_entry){fsd[i].sat, fsd[i].band, fsd[i].ref, fsd[i].n, count, 0, 0};
    }
    free(mem->streak);
    mem->streak = ns;
    mem->n_streak = nns;
    mem->cap_streak = nf + 1;
    if (!cfg->hold) return GC_OK;
    if (mem->cooldown == 0)
        for (size_t i = 0; i < mem->n_streak; i++) {
            const ge_ar_sd_entry *s = &mem->streak[i];
            if (s->count < cfg->hold_min_epochs || sd_find(mem->held, mem->n_held, s->sat, s->band, s->ref)) continue;
            const ge_amb_info *a = find_amb(ambs, na, s->sat, s->band), *c = find_amb(ambs, na, s->ref, s->band);
            if (!a || !c) continue;
            if (!grow((void **)&mem->held, &mem->cap_held, mem->n_held + 1, sizeof *mem->held)) return GC_ERR_NOMEM;
            mem->held[mem->n_held++] = (ge_ar_sd_entry){s->sat, s->band, s->ref, s->n, 0, a->arc_id, c->arc_id};
        }
    size_t (*cons)[2] = malloc((nf + 1) * sizeof *cons);
    int64_t *vals = malloc((nf + 1) * sizeof *vals);
    if (!cons || !vals) {
        free(cons);
        free(vals);
        return GC_ERR_NOMEM;
    }
    size_t m = 0;
    for (size_t i = 0; i < nf; i++) {
        if (!sd_find(mem->held, mem->n_held, fsd[i].sat, fsd[i].band, fsd[i].ref)) continue;
        const ge_amb_info *a = find_amb(ambs, na, fsd[i].sat, fsd[i].band), *c = find_amb(ambs, na, fsd[i].ref, fsd[i].band);
        if (!a || !c) continue;
        cons[m][0] = a->idx;
        cons[m][1] = c->idx;
        vals[m++] = fsd[i].n;
    }
    int rc = m ? apply_hold(ppp, (const size_t(*)[2])cons, vals, m, cfg->hold_sigma_cycles) : GC_OK;
    free(cons);
    free(vals);
    return rc;
}

/* ---- Résolution ----------------------------------------------------------------------------------- */
static void refused(ge_ar_result *r, const ge_ar_refusal *f)
{
    memset(r, 0, sizeof *r);
    r->has_refusal = true;
    r->refusal = *f;
}

static bool push_excluded(ge_ar_excluded **v, size_t *n, size_t *cap, gc_sat sat, ge_ds *why)
{
    if (why->oom || !grow((void **)v, cap, *n + 1, sizeof **v)) {
        ge_ds_free(why);
        return false;
    }
    (*v)[(*n)++] = (ge_ar_excluded){sat, {why->s, why->len}};
    why->s = nullptr;
    return true;
}

typedef struct {
    ge_ar_excluded *v;
    size_t n, cap;
} excl_t;

/* Refus final avec ratio, taux, candidats et exclus (copiés). */
static int refuse(ge_ar_result *out, const ge_ar_refusal *f, double ratio, double success, size_t n_cand,
                  const excl_t *ex)
{
    refused(out, f);
    out->ratio = ratio;
    out->success_rate = success;
    out->n_candidates = n_cand;
    if (!excluded_copy(&out->excluded, ex->v, ex->n)) return GC_ERR_NOMEM;
    out->n_excluded = ex->n;
    return GC_OK;
}

static int resolve_with(ge_ppp *ppp, const ge_ar_config *cfg, const ge_amb_info *ambs, size_t na,
                        const ge_phase_row *rows, size_t nr, ge_ar_memory *mem, ge_ar_result *out)
{
    memset(out, 0, sizeof *out);
    if (mem->cooldown) mem->cooldown--;
    bool hf;
    ge_ar_refusal f;
    int rc = check_hold(ppp, cfg, ambs, na, rows, nr, mem, &hf, &f);
    if (rc) return rc;
    if (hf) {
        refused(out, &f);
        return GC_OK;
    }
    cp_mat x = {0}, p = {0};
    if (cp_mat_copy(&x, &ppp->x) || cp_mat_copy(&p, &ppp->p)) {
        cp_mat_free(&x);
        return GC_ERR_NOMEM;
    }
    size_t n = x.nrows;
    size_t pos_idx[3];
    for (uint8_t k = 0; k < 3; k++) pos_idx[k] = ge_ppp_index(ppp, ge_sk_pos(k));
    if (pos_idx[0] == SIZE_MAX || pos_idx[1] == SIZE_MAX || pos_idx[2] == SIZE_MAX) {
        ge_ar_refusal nf = {.kind = GE_AR_NUMERICAL};
        refused(out, &nf);
        cp_mat_free(&x);
        cp_mat_free(&p);
        return GC_OK;
    }
    excl_t ex = {0};
    bool has_ncand = false, has_suspect = false;
    size_t n_cand = 0;
    ge_ar_refusal suspect;
    sd_t *sds = malloc((na + 1) * sizeof *sds);
    gc_sat *excl = malloc((cfg->max_exclusions + na + 2) * sizeof *excl);
    double *a_sd = nullptr, *resid = nullptr;
    cp_mat d = {0}, dt = {0}, asd = {0}, dp = {0}, q_sd = {0}, q_tol = {0}, eye = {0}, gb = {0}, gbt = {0}, gq = {0},
           chd = {0}, rs = {0}, g = {0}, gt = {0}, pgt = {0}, gpg = {0}, chol = {0}, w = {0}, dx = {0}, pg_p = {0},
           pg_pt = {0}, cs = {0}, corr = {0}, dpg = {0}, ddx = {0}, a_fix = {0}, dpgt = {0}, tt = {0}, d_all = {0},
           resid_m = {0};
    ge_decorrelated dec = {0};
    ge_lambda_search srch = {0};
    bool has_dec = false, has_srch = false;
    rc = GC_ERR_NOMEM;
    if (!sds || !excl) goto done;
    for (;;) {
        if (has_dec) ge_decorrelated_free(&dec);
        if (has_srch) ge_lambda_search_free(&srch);
        has_dec = has_srch = false;
        size_t nex = ex.n;
        for (size_t i = 0; i < ex.n; i++) excl[i] = ex.v[i].sat;
        size_t k, eligible, with_bias;
        if (select_sds(cfg, ambs, na, &p, excl, nex, mem, sds, &k, &eligible, &with_bias)) goto done;
        if (!has_ncand) {
            has_ncand = true;
            n_cand = k;
        }
        size_t min_amb = cfg->min_amb > 1 ? cfg->min_amb : 1;
        if (k < min_amb) {
            ge_ar_refusal rf;
            if (has_suspect)
                rf = suspect;
            else if (eligible > 0 && with_bias == 0)
                rf = (ge_ar_refusal){.kind = GE_AR_NO_PHASE_BIAS};
            else
                rf = (ge_ar_refusal){.kind = GE_AR_TOO_FEW_CANDIDATES, .n = k, .min_n = min_amb};
            rc = refuse(out, &rf, 0.0, 0.0, n_cand, &ex);
            goto done;
        }
        if (cp_mat_zeros(&d, k, n)) goto done;
        for (size_t row = 0; row < k; row++) {
            CP_AT(&d, row, sds[row].i) = 1.0;
            CP_AT(&d, row, sds[row].r) = -1.0;
        }
        if (cp_mat_mul(&asd, &d, &x) || cp_mat_mul(&dp, &d, &p) || cp_mat_transpose(&dt, &d) ||
            cp_mat_mul(&q_sd, &dp, &dt) || sym(&q_sd))
            goto done;
        free(a_sd);
        a_sd = malloc(k * sizeof *a_sd);
        if (!a_sd) goto done;
        memcpy(a_sd, asd.data, k * sizeof *a_sd);
        int r = ge_decorrelate(&dec, a_sd, k, &q_sd);
        if (r == GC_NONE) {
            ge_ar_refusal rf = {.kind = GE_AR_NUMERICAL};
            rc = refuse(out, &rf, 0.0, 0.0, n_cand, &ex);
            goto done;
        }
        if (r) goto done;
        has_dec = true;
        size_t last_start = k - min_amb, first_start;
        r = ge_decorrelated_partial_start(&dec, cfg->min_success_rate, &first_start);
        if (r != GC_OK || first_start > last_start) {
            double ps = ge_decorrelated_success_rate(&dec, last_start);
            ge_ar_refusal rf = {.kind = GE_AR_SUCCESS_RATE, .p = ps, .min = cfg->min_success_rate, .n = min_amb};
            rc = refuse(out, &rf, 0.0, ps, n_cand, &ex);
            goto done;
        }
        size_t start = first_start, kb = k - start;
        double p_block = ge_decorrelated_success_rate(&dec, start);
        double tol2 = cp_powi(cfg->consistency_tolerance_cycles, 2);
        if (cp_mat_identity(&eye, k, k) || cp_mat_scale(&eye, &eye, tol2) || cp_mat_add(&q_tol, &q_sd, &eye)) goto done;
        if (ge_decorrelated_search(&dec, start, 2, cfg->max_search_iter, &srch)) goto done;
        has_srch = true;
        if (!srch.complete) {
            ge_ar_refusal rf = {.kind = GE_AR_SEARCH_INCOMPLETE};
            rc = refuse(out, &rf, 0.0, p_block, n_cand, &ex);
            goto done;
        }
        if (srch.n_cands < 2) {
            ge_ar_refusal rf = {.kind = GE_AR_SINGLE_CANDIDATE};
            rc = refuse(out, &rf, 0.0, p_block, n_cand, &ex);
            goto done;
        }
        double ratio = srch.dists[1] / fmax(srch.dists[0], 1e-12);
        free(resid);
        resid = malloc((kb + 1) * sizeof *resid);
        if (!resid) goto done;
        for (size_t i = 0; i < kb; i++) resid[i] = dec.zhat[start + i] - srch.cands[i];
        if (ge_decorrelated_rows_of(&dec, start, &gb)) goto done;
        double chi2_max = cfg->consistency_alpha > 0.0 ? ge_chi2_quantile(kb, 1.0 - cfg->consistency_alpha) : INFINITY;
        if (cp_mat_mul(&gq, &gb, &q_tol) || cp_mat_transpose(&gbt, &gb) || cp_mat_mul(&gq, &gq, &gbt) || sym(&gq))
            goto done;
        double dist;
        r = cp_cholesky(&chd, &gq);
        if (r == GC_OK) {
            if (cp_mat_from_col_slice(&resid_m, kb, 1, resid) || cp_cholesky_solve(&rs, &chd, &resid_m)) goto done;
            dist = cp_dot(resid, 1, rs.data, 1, kb);
        } else if (r == GC_NONE) {
            dist = srch.dists[0];
        } else {
            goto done;
        }
        /* Ratio insuffisant ou flottant incohérent : identification, ou refus. */
        bool test_inc = dist > chi2_max, test_ratio = !test_inc && ratio < cfg->ratio_threshold;
        if (test_inc || test_ratio) {
            ge_ar_refusal rf;
            if (test_inc)
                rf = (ge_ar_refusal){.kind = GE_AR_INCONSISTENT, .ratio = dist, .threshold = chi2_max, .n = kb};
            else
                rf = (ge_ar_refusal){.kind = GE_AR_RATIO, .ratio = ratio, .threshold = cfg->ratio_threshold};
            gc_sat isat;
            double it;
            int ir = identify(cfg, sds, k, a_sd, &q_tol, &isat, &it);
            if (ir == GC_ERR_NOMEM) goto done;
            if (ir == GC_OK && ex.n < cfg->max_exclusions) {
                if (rf.kind == GE_AR_INCONSISTENT) {
                    rf.has_sat = true;
                    rf.sat = isat;
                }
                ge_ds why = {0};
                refusal_ds(&why, &rf);
                ge_ds_cat(&why, " ; part du satellite ");
                ds_fr(&why, it, 1);
                if (!push_excluded(&ex.v, &ex.n, &ex.cap, isat, &why)) goto done;
                suspect = rf;
                has_suspect = true;
                continue;
            }
            rc = refuse(out, &rf, ratio, p_block, n_cand, &ex);
            goto done;
        }
        /* Contrainte G x = ž. */
        if (cp_mat_mul(&g, &gb, &d) || cp_mat_transpose(&gt, &g) || cp_mat_mul(&pgt, &p, &gt) ||
            cp_mat_mul(&gpg, &g, &pgt) || sym(&gpg))
            goto done;
        r = cp_cholesky(&chol, &gpg);
        if (r == GC_NONE) {
            ge_ar_refusal rf = {.kind = GE_AR_NUMERICAL};
            rc = refuse(out, &rf, ratio, p_block, n_cand, &ex);
            goto done;
        }
        if (r || cp_mat_from_col_slice(&resid_m, kb, 1, resid) || cp_cholesky_solve(&w, &chol, &resid_m) ||
            cp_mat_mul(&dx, &pgt, &w) || cp_mat_neg(&dx, &dx))
            goto done;
        bool hw;
        gc_sat ws = {GC_GPS, 0};
        uint8_t wb = 0;
        double wz = 0.0;
        double max_sig = fixed_residuals(rows, nr, &dx, cfg->max_resid_sigma, &hw, &ws, &wb, &wz);
        if (hw) {
            ge_ar_refusal rf = {.kind = GE_AR_RESIDUAL, .sat = ws, .band = wb, .sigma = wz};
            if (ex.n >= cfg->max_exclusions) {
                rc = refuse(out, &rf, ratio, p_block, n_cand, &ex);
                goto done;
            }
            ge_ds why = {0};
            ge_ds_cat(&why, "r\xc3\xa9sidu ");
            ds_fr(&why, wz, 1);
            ge_ds_cat(&why, " \xcf\x83");
            if (!push_excluded(&ex.v, &ex.n, &ex.cap, ws, &why)) goto done;
            suspect = rf;
            has_suspect = true;
            continue;
        }
        if (kb < k) {
            gc_sat isat;
            double it;
            int ir = identify(cfg, sds, k, a_sd, &q_tol, &isat, &it);
            if (ir == GC_ERR_NOMEM) goto done;
            if (ir == GC_OK) {
                ge_ar_refusal rf = {.kind = GE_AR_INCONSISTENT, .ratio = dist, .threshold = chi2_max, .n = kb,
                                    .has_sat = true, .sat = isat};
                if (ex.n >= cfg->max_exclusions) {
                    rc = refuse(out, &rf, ratio, p_block, n_cand, &ex);
                    goto done;
                }
                ge_ds why = {0};
                ge_ds_cat(&why, "\xc3\xa9" "cart propre au satellite ");
                ds_fr(&why, it, 1);
                if (!push_excluded(&ex.v, &ex.n, &ex.cap, isat, &why)) goto done;
                suspect = rf;
                has_suspect = true;
                continue;
            }
        }
        /* Validée. */
        double pos[3], cov[3][3];
        for (int a = 0; a < 3; a++) pos[a] = x.data[pos_idx[a]] + dx.data[pos_idx[a]];
        if (cp_mat_zeros(&pg_p, 3, kb)) goto done;
        for (size_t c = 0; c < kb; c++)
            for (size_t a = 0; a < 3; a++) CP_AT(&pg_p, a, c) = CP_AT(&pgt, pos_idx[a], c);
        if (cp_mat_transpose(&pg_pt, &pg_p) || cp_cholesky_solve(&cs, &chol, &pg_pt) || cp_mat_mul(&corr, &pg_p, &cs))
            goto done;
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++) cov[a][b] = CP_AT(&p, pos_idx[a], pos_idx[b]) - CP_AT(&corr, a, b);
        if (cp_mat_mul(&dpg, &d, &pgt) || cp_mat_mul(&ddx, &d, &dx) || cp_mat_add(&a_fix, &asd, &ddx) ||
            cp_mat_transpose(&dpgt, &dpg) || cp_cholesky_solve(&tt, &chol, &dpgt))
            goto done;
        ge_fixed_sd *fsd = malloc((k + 1) * sizeof *fsd);
        if (!fsd) goto done;
        size_t nf = 0;
        for (size_t i = 0; i < k; i++) {
            double s = -0.0;
            for (size_t c = 0; c < kb; c++) s += CP_AT(&dpg, i, c) * CP_AT(&tt, c, i);
            double var = CP_AT(&q_sd, i, i) - s;
            double v = a_fix.data[i];
            if (var < SD_FIXED_VAR && fabs(v - round(v)) < 0.05)
                fsd[nf++] = (ge_fixed_sd){sds[i].sat, sds[i].band, sds[i].ref_sat, gc_f64_as_i64(round(v))};
        }
        ge_ar_refusal hfr;
        bool hfault;
        rc = hold_update(ppp, cfg, ambs, na, mem, fsd, nf, &hfault, &hfr);
        if (rc) {
            free(fsd);
            goto done;
        }
        if (hfault) {
            free(fsd);
            rc = refuse(out, &hfr, ratio, p_block, n_cand, &ex);
            goto done;
        }
        double pos_var_ratio = 0.0;
        bool has_rf = false;
        ge_ar_refusal rf;
        if (cfg->max_pos_var_ratio > 0.0 && ppp->cfg.mode.kind != GE_POS_FIXED) {
            if (fixable_single_differences(cfg, ambs, na, &p, excl, nex, &d_all)) {
                free(fsd);
                goto done;
            }
            double rr;
            int pr = position_variance_ratio(&p, &d_all, pos_idx, cov, &rr);
            if (pr == GC_NONE) {
                free(fsd);
                ge_ar_refusal nfr = {.kind = GE_AR_NUMERICAL};
                rc = refuse(out, &nfr, ratio, p_block, n_cand, &ex);
                goto done;
            }
            if (pr) {
                free(fsd);
                goto done;
            }
            pos_var_ratio = rr;
            if (rr > cfg->max_pos_var_ratio) {
                rf = (ge_ar_refusal){.kind = GE_AR_POSITION_NOT_FIXED, .ratio = rr, .min = cfg->max_pos_var_ratio,
                                     .n_fixed = kb, .n = k};
                has_rf = true;
            }
        }
        double max_h = cfg->max_pos_sigma_h_m, max_u = cfg->max_pos_sigma_u_m;
        if (!has_rf && (max_h > 0.0 || max_u > 0.0) && ppp->cfg.mode.kind != GE_POS_FIXED) {
            double sh, su;
            position_sigmas(pos, (const double(*)[3])cov, &sh, &su);
            bool bh = max_h > 0.0 && (isnan(sh) || sh > max_h), bu = max_u > 0.0 && (isnan(su) || su > max_u);
            if (bh || bu) {
                rf = (ge_ar_refusal){.kind = GE_AR_POSITION_IMPRECISE, .sigma_h_m = sh, .sigma_u_m = su,
                                     .max_h_m = max_h, .max_u_m = max_u, .n_fixed = kb, .n = k};
                has_rf = true;
            }
        }
        out->fixed = !has_rf;
        out->constrained = true;
        out->ratio = ratio;
        out->success_rate = p_block;
        out->n_fixed = kb;
        out->n_candidates = n_cand;
        memcpy(out->pos, pos, sizeof pos);
        memcpy(out->cov, cov, sizeof cov);
        out->fixed_sd = fsd;
        out->n_fixed_sd = nf;
        out->has_refusal = has_rf;
        if (has_rf) out->refusal = rf;
        out->excluded = ex.v;
        out->n_excluded = ex.n;
        ex.v = nullptr;
        ex.n = 0;
        out->max_resid_sigma = max_sig;
        out->consistency = dist / chi2_max;
        out->pos_var_ratio = pos_var_ratio;
        rc = GC_OK;
        goto done;
    }
done:
    if (has_dec) ge_decorrelated_free(&dec);
    if (has_srch) ge_lambda_search_free(&srch);
    excluded_free(ex.v, ex.n);
    free(sds);
    free(excl);
    free(a_sd);
    free(resid);
    cp_mat *ms[] = {&x,   &p,  &d,  &dt,    &asd,   &dp,   &q_sd, &q_tol, &eye,  &gb,   &gbt, &gq,  &chd,
                    &rs,  &g,  &gt, &pgt,   &gpg,   &chol, &w,    &dx,    &pg_p, &pg_pt, &cs, &corr, &dpg,
                    &ddx, &a_fix, &dpgt, &tt, &d_all, &resid_m};
    for (size_t i = 0; i < sizeof ms / sizeof ms[0]; i++) cp_mat_free(ms[i]);
    return rc;
}

int ge_ar_resolve(ge_ppp *ppp, const ge_ar_config *cfg, const ge_amb_info *ambs, size_t n_ambs,
                  const ge_phase_row *rows, size_t n_rows, ge_ar_result *out)
{
    if (!ppp || !cfg || !out || (n_ambs && !ambs) || (n_rows && !rows)) return GC_ERR_NULL;
    ge_ar_memory mem = ppp->ar_mem;
    memset(&ppp->ar_mem, 0, sizeof ppp->ar_mem);
    int rc = resolve_with(ppp, cfg, ambs, n_ambs, rows, n_rows, &mem, out);
    if (rc == GC_OK) out->n_held = mem.n_held;
    ppp->ar_mem = mem;
    return rc;
}
