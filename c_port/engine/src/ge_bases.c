/* Surveillance des bases par leurs voisines : port de crates/gnss-engine/src/bases.rs. */
#include "gnss_engine/ge_bases.h"

#include <math.h>
#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_codec/gc_sat.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_network.h"

void ge_reglages_bases_default(ge_reglages_bases *r)
{
    if (!r) return;
    *r = (ge_reglages_bases){.saut_m = 0.10,
                             .liaisons_min = 3,
                             .travers = 0.5,
                             .maintien_s = 150.0,
                             .maintien_m = 0.10,
                             .maintien_rapide_m = 0.06,
                             .rapide_s = 5,
                             .trou_max_s = 600.0,
                             .attente_max_s = 600.0,
                             .calme_s = 1800.0,
                             .stable_s = 3600.0,
                             .retour_part = 0.5};
}

/* ---- États ------------------------------------------------------------------------------------ */
typedef enum { E_NORMALE = 0, E_SUSPECTE, E_ECARTEE, E_CALME } etat_kind;

/* (liaison, segment, niveau avant le saut, sens). */
typedef struct {
    size_t lien;
    uint64_t seg;
    double avant[3];
    double signe;
} ref_t;

/* `Etat`. Pour une base suspecte, `avant_k` et les champs Ecartee/Calme décrivent l'état à
 * reprendre (`avant`, jamais lui-même suspect) ; sinon ces champs décrivent l'état courant. */
typedef struct {
    etat_kind k;
    /* Suspecte */
    int64_t t0;
    double s_saut[3];
    bool retour;
    etat_kind avant_k;
    /* Ecartee (depuis, saut, proposee, refs, perdu) ; Calme (depuis) */
    int64_t depuis;
    double saut[3];
    bool proposee;
    ref_t *refs;
    size_t n_refs;
    bool perdu;
} etat_t;

static void etat_clear(etat_t *e)
{
    free(e->refs);
    memset(e, 0, sizeof *e);
    e->k = E_NORMALE;
}

/* ---- Suivi des liaisons ---------------------------------------------------------------------- */
typedef struct {
    gc_sat sat;
    double r;
} residu_t;

typedef struct {
    int64_t t;
    uint64_t seg;
    double niveau[3];
} hist_t;

typedef struct {
    size_t lien; /* clé */
    size_t a, b;
    bool has_prec;
    int64_t prec_t;
    residu_t *prec;
    size_t n_prec;
    uint64_t segment;
    double niveau[3];
    hist_t *hist; /* hist[h0 .. h0 + nh) */
    size_t h0, nh, cap_h;
} suivi_t;

struct ge_surveillance_bases {
    ge_reglages_bases reglages;
    etat_t *etats;
    size_t n_etats;
    suivi_t *liens; /* triés par `lien` (BTreeMap) */
    size_t n_liens, cap_liens;
    bool has_derniere, has_pas;
    int64_t derniere, pas_s;
};

static void suivi_free(suivi_t *s)
{
    free(s->prec);
    free(s->hist);
    memset(s, 0, sizeof *s);
}

static int64_t cle(ge_epoch t) { return gc_wrap_add(t.sec, gc_f64_as_i64(round(t.frac))); }

static double norme(const double v[3]) { return sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

static int cmp_f64(const void *x, const void *y) { return gc_total_cmp(*(const double *)x, *(const double *)y); }

/* `mediane` : tri par total_cmp (le tri stable de Rust et qsort donnent le même ordre de valeurs :
 * deux éléments égaux pour total_cmp ont les mêmes bits). `v` est modifié. */
static double mediane(double *v, size_t n)
{
    if (n == 0) return 0.0;
    qsort(v, n, sizeof *v, cmp_f64);
    if (n % 2 == 1) return v[n / 2];
    return 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

/* Médiane de chaque composante de n vecteurs. GC_ERR_NOMEM possible. */
static int mediane3(const double (*vs)[3], size_t n, double out[3])
{
    double *tmp = malloc((n ? n : 1) * sizeof *tmp);
    if (!tmp) return GC_ERR_NOMEM;
    for (int c = 0; c < 3; c++) {
        for (size_t i = 0; i < n; i++) tmp[i] = vs[i][c];
        out[c] = mediane(tmp, n);
    }
    free(tmp);
    return GC_OK;
}

/* `commune` : GC_OK (*out), GC_NONE, GC_ERR_NOMEM. */
static int commune(const double (*vs)[3], size_t n, size_t n_min, double seuil, double travers, double out[3])
{
    if (n < (n_min > 1 ? n_min : 1)) return GC_NONE;
    double m[3];
    if (mediane3(vs, n, m) != GC_OK) return GC_ERR_NOMEM;
    double nm = norme(m);
    if (nm < 1e-9) return GC_NONE;
    double u[3] = {m[0] / nm, m[1] / nm, m[2] / nm};
    for (size_t i = 0; i < n; i++) {
        const double *v = vs[i];
        double p = v[0] * u[0] + v[1] * u[1] + v[2] * u[2];
        double perp = sqrt(fmax(cp_powi(norme(v), 2) - p * p, 0.0));
        if (p <= seuil || perp > travers * fmax(p, seuil)) return GC_NONE;
    }
    memcpy(out, m, sizeof m);
    return GC_OK;
}

/* ---- Variation d'une liaison ------------------------------------------------------------------ */
typedef struct {
    uint8_t sys;
    double dr;
    double u[3];
} ligne_t;

/* `sans_isoles` : retire en place les satellites seuls de leur constellation. */
static size_t sans_isoles(ligne_t *l, size_t n)
{
    size_t compte[256] = {0};
    for (size_t i = 0; i < n; i++) compte[l[i].sys]++;
    size_t w = 0;
    for (size_t i = 0; i < n; i++)
        if (compte[l[i].sys] > 1) l[w++] = l[i];
    return w;
}

/* `ajuster` : GC_OK (d, residus[n]), GC_NONE, GC_ERR_NOMEM. */
static int ajuster(const ligne_t *l, size_t n, size_t marge, double d[3], double *residus)
{
    uint8_t sys[256];
    size_t ns = 0;
    bool vu[256] = {false};
    for (size_t i = 0; i < n; i++) vu[l[i].sys] = true;
    for (size_t s = 0; s < 256; s++)
        if (vu[s]) sys[ns++] = (uint8_t)s;
    size_t k = 3 + ns;
    if (n < k + marge) return GC_NONE;
    int rc = GC_ERR_NOMEM;
    cp_mat a = {0}, y = {0}, at = {0}, nn = {0}, b = {0}, x = {0}, ax = {0}, r = {0};
    cp_lu lu = {0};
    bool have_lu = false;
    if (cp_mat_zeros(&a, n, k) != GC_OK || cp_mat_zeros(&y, n, 1) != GC_OK) goto fin;
    for (size_t i = 0; i < n; i++) {
        CP_AT(&a, i, 0) = -l[i].u[0];
        CP_AT(&a, i, 1) = -l[i].u[1];
        CP_AT(&a, i, 2) = -l[i].u[2];
        size_t j = 0;
        while (sys[j] != l[i].sys) j++;
        CP_AT(&a, i, 3 + j) = 1.0;
        CP_AT(&y, i, 0) = l[i].dr;
    }
    if ((rc = cp_mat_transpose(&at, &a)) != GC_OK) goto fin;
    if ((rc = cp_mat_mul(&nn, &at, &a)) != GC_OK) goto fin;
    if ((rc = cp_mat_mul(&b, &at, &y)) != GC_OK) goto fin;
    if ((rc = cp_lu_new(&lu, &nn)) != GC_OK) goto fin;
    have_lu = true;
    rc = cp_lu_solve(&x, &lu, &b);
    if (rc != GC_OK) goto fin;
    if ((rc = cp_mat_mul(&ax, &a, &x)) != GC_OK) goto fin;
    if ((rc = cp_mat_subm(&r, &y, &ax)) != GC_OK) goto fin;
    for (size_t i = 0; i < n; i++) residus[i] = CP_AT(&r, i, 0);
    d[0] = x.data[0];
    d[1] = x.data[1];
    d[2] = x.data[2];
    rc = GC_OK;
fin:
    if (have_lu) cp_lu_free(&lu);
    cp_mat_free(&a);
    cp_mat_free(&y);
    cp_mat_free(&at);
    cp_mat_free(&nn);
    cp_mat_free(&b);
    cp_mat_free(&x);
    cp_mat_free(&ax);
    cp_mat_free(&r);
    return rc;
}

/* `variation` : `l` (n lignes) est consommé (modifié). GC_OK, GC_NONE, GC_ERR_NOMEM. */
static int variation(ligne_t *l, size_t n, size_t marge, double d[3])
{
    n = sans_isoles(l, n);
    double *res = malloc((n ? n : 1) * sizeof *res);
    if (!res) return GC_ERR_NOMEM;
    int rc;
    for (;;) {
        rc = ajuster(l, n, marge, d, res);
        if (rc != GC_OK) break;
        /* `max_by` : le dernier des maxima. */
        size_t pire = SIZE_MAX;
        for (size_t i = 0; i < n; i++)
            if (pire == SIZE_MAX || gc_total_cmp(fabs(res[i]), fabs(res[pire])) >= 0) pire = i;
        if (pire != SIZE_MAX && fabs(res[pire]) > 0.03) {
            memmove(&l[pire], &l[pire + 1], (n - pire - 1) * sizeof *l);
            n = sans_isoles(l, n - 1);
        } else {
            break;
        }
    }
    free(res);
    return rc;
}

/* ---- Accès aux liaisons ------------------------------------------------------------------------- */
static size_t lien_pos(const ge_surveillance_bases *s, size_t lien, bool *found)
{
    size_t lo = 0, hi = s->n_liens;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s->liens[mid].lien < lien)
            lo = mid + 1;
        else
            hi = mid;
    }
    *found = lo < s->n_liens && s->liens[lo].lien == lien;
    return lo;
}

static const suivi_t *lien_get(const ge_surveillance_bases *s, size_t lien)
{
    bool f;
    size_t p = lien_pos(s, lien, &f);
    return f ? &s->liens[p] : nullptr;
}

/* `entry(lien).or_default()`. */
static suivi_t *lien_entry(ge_surveillance_bases *s, size_t lien)
{
    bool f;
    size_t p = lien_pos(s, lien, &f);
    if (f) return &s->liens[p];
    if (s->n_liens == s->cap_liens) {
        size_t nc = s->cap_liens ? s->cap_liens : 8;
        if (ckd_mul(&nc, nc, (size_t)2)) return nullptr;
        size_t bytes;
        if (ckd_mul(&bytes, nc, sizeof *s->liens)) return nullptr;
        suivi_t *nl = realloc(s->liens, bytes);
        if (!nl) return nullptr;
        s->liens = nl;
        s->cap_liens = nc;
    }
    memmove(&s->liens[p + 1], &s->liens[p], (s->n_liens - p) * sizeof *s->liens);
    s->n_liens++;
    memset(&s->liens[p], 0, sizeof *s->liens);
    s->liens[p].lien = lien;
    return &s->liens[p];
}

static int hist_push(suivi_t *s, hist_t h)
{
    if (s->h0 + s->nh == s->cap_h) {
        if (s->h0 > 0) {
            memmove(s->hist, &s->hist[s->h0], s->nh * sizeof *s->hist);
            s->h0 = 0;
        }
        if (s->nh == s->cap_h) {
            size_t nc = s->cap_h ? s->cap_h : 16;
            if (ckd_mul(&nc, nc, (size_t)2)) return GC_ERR_NOMEM;
            size_t bytes;
            if (ckd_mul(&bytes, nc, sizeof *s->hist)) return GC_ERR_NOMEM;
            hist_t *nh = realloc(s->hist, bytes);
            if (!nh) return GC_ERR_NOMEM;
            s->hist = nh;
            s->cap_h = nc;
        }
    }
    s->hist[s->h0 + s->nh++] = h;
    return GC_OK;
}

/* Premier élément de l'histoire à l'instant t0 : GC_OK (*seg) ou GC_NONE. */
static int hist_find(const suivi_t *s, int64_t t0, uint64_t *seg)
{
    for (size_t i = 0; i < s->nh; i++)
        if (s->hist[s->h0 + i].t == t0) {
            *seg = s->hist[s->h0 + i].seg;
            return GC_OK;
        }
    return GC_NONE;
}

/* ---- Création ------------------------------------------------------------------------------------ */
int ge_surveillance_bases_new(ge_surveillance_bases **out, size_t n_bases, const ge_reglages_bases *r)
{
    if (!out || !r) return GC_ERR_NULL;
    *out = nullptr;
    ge_surveillance_bases *s = calloc(1, sizeof *s);
    if (!s) return GC_ERR_NOMEM;
    s->reglages = *r;
    s->etats = calloc(n_bases ? n_bases : 1, sizeof *s->etats);
    if (!s->etats) {
        free(s);
        return GC_ERR_NOMEM;
    }
    s->n_etats = n_bases;
    *out = s;
    return GC_OK;
}

void ge_surveillance_bases_free(ge_surveillance_bases *s)
{
    if (!s) return;
    for (size_t i = 0; i < s->n_etats; i++) free(s->etats[i].refs);
    free(s->etats);
    for (size_t i = 0; i < s->n_liens; i++) suivi_free(&s->liens[i]);
    free(s->liens);
    free(s);
}

const ge_reglages_bases *ge_surveillance_bases_reglages(const ge_surveillance_bases *s)
{
    return s ? &s->reglages : nullptr;
}

static bool rapide(const ge_surveillance_bases *s) { return s->has_pas && s->pas_s <= s->reglages.rapide_s; }

static double maintien_m(const ge_surveillance_bases *s)
{
    return rapide(s) ? s->reglages.maintien_rapide_m : s->reglages.maintien_m;
}

bool ge_surveillance_bases_ecartee(const ge_surveillance_bases *s, size_t base)
{
    if (!s || base >= s->n_etats) return false;
    const etat_t *e = &s->etats[base];
    return e->k == E_ECARTEE || e->k == E_CALME || (e->k == E_SUSPECTE && e->retour);
}

bool ge_surveillance_bases_zone_ecartee(const ge_surveillance_bases *s, const size_t *bases, size_t n)
{
    if (!s || !bases) return false;
    for (size_t i = 0; i < n; i++)
        if (ge_surveillance_bases_ecartee(s, bases[i])) return true;
    return false;
}

/* ---- Variations ------------------------------------------------------------------------------------ */
/* Direction du satellite vue de `marker` : GC_OK ou GC_NONE. */
static int direction(const ge_nav_store *nav, ge_epoch t, const ge_geodetic *geo, const double marker[3], gc_sat sat,
                     double u[3])
{
    const ge_ephemeris *eph = ge_nav_store_select(nav, sat, t);
    if (!eph) return GC_NONE;
    ge_sat_state st = ge_eph_state(eph, t);
    double az, el;
    ge_azimuth_elevation(geo, marker, st.pos, &az, &el);
    if (!(isfinite(el) && el > 0.0)) return GC_NONE;
    u[0] = cos(el) * sin(az);
    u[1] = cos(el) * cos(az);
    u[2] = sin(el);
    return GC_OK;
}

/* `suivre` : `actuels` (n, trié, possédé) remplace l'époque précédente. GC_OK (*d), GC_NONE,
 * GC_ERR_NOMEM. */
static int suivre(suivi_t *sv, int64_t ts, residu_t *actuels, size_t n, double trou_max_s, size_t marge,
                  const ge_nav_store *nav, ge_epoch t, const ge_geodetic *geo, const double marker[3], double d[3])
{
    ligne_t *l = nullptr;
    size_t nl = 0;
    bool calc = false;
    if (sv->has_prec && (double)gc_wrap_sub(ts, sv->prec_t) <= trou_max_s) {
        calc = true;
        l = malloc((n ? n : 1) * sizeof *l);
        if (!l) {
            free(actuels);
            return GC_ERR_NOMEM;
        }
        size_t j = 0;
        for (size_t i = 0; i < n; i++) {
            while (j < sv->n_prec && gc_sat_cmp(sv->prec[j].sat, actuels[i].sat) < 0) j++;
            if (j >= sv->n_prec || gc_sat_cmp(sv->prec[j].sat, actuels[i].sat) != 0) continue;
            double u[3];
            if (direction(nav, t, geo, marker, actuels[i].sat, u) != GC_OK) continue;
            l[nl].sys = (uint8_t)actuels[i].sat.sys;
            l[nl].dr = actuels[i].r - sv->prec[j].r;
            memcpy(l[nl].u, u, sizeof u);
            nl++;
        }
    }
    free(sv->prec);
    sv->has_prec = true;
    sv->prec_t = ts;
    sv->prec = actuels;
    sv->n_prec = n;
    if (!calc) return GC_NONE;
    int rc = variation(l, nl, marge, d);
    free(l);
    return rc;
}

int ge_surveillance_bases_variations(ge_surveillance_bases *s, const ge_net_core *core, const ge_net_epoch *ep,
                                     const ge_nav_store *nav, ge_epoch t, ge_variation **out, size_t *n)
{
    if (!s || !core || !ep || !nav || !out || !n) return GC_ERR_NULL;
    *out = nullptr;
    *n = 0;
    int64_t ts = cle(t);
    double trou_max_s = s->reglages.trou_max_s;
    size_t marge = rapide(s) ? 1 : 2;
    ge_variation *v = malloc((ep->n_links ? ep->n_links : 1) * sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    size_t nv = 0;
    for (size_t q = 0; q < ep->n_links; q++) {
        const ge_link_epoch *le = &ep->links[q];
        if (le->link >= core->n_links) continue;
        const ge_net_link *lien = &core->links[le->link];
        if (lien->b >= core->n_stations) continue;
        const ge_net_station *sb = &core->stations[lien->b];
        residu_t *act = malloc((le->n_corr ? le->n_corr : 1) * sizeof *act);
        if (!act) {
            free(v);
            return GC_ERR_NOMEM;
        }
        size_t na = 0;
        for (size_t k = 0; k < le->n_corr; k++) {
            const ge_sat_correction *c = &le->sats[k];
            uint8_t b1, b2;
            double f1, f2;
            if (ge_net_link_band_pair(lien, c->sat.sys, &b1, &b2) != GC_OK) continue;
            if (gc_frequency(c->sat.sys, b1, false, 0, &f1) != GC_OK) continue;
            if (gc_frequency(c->sat.sys, b2, false, 0, &f2) != GC_OK) continue;
            double l_nl = GC_C / (f1 + f2);
            double k_wl = GC_C * f2 / (f1 * f1 - f2 * f2);
            act[na].sat = c->sat;
            act[na].r = c->nondisp_m + l_nl * (double)c->n1 + k_wl * (double)c->wl;
            na++;
        }
        /* BTreeMap : trié par satellite, la dernière valeur d'un satellite en double l'emporte. */
        for (size_t i = 1; i < na; i++) {
            residu_t x = act[i];
            size_t j = i;
            while (j > 0 && gc_sat_cmp(act[j - 1].sat, x.sat) > 0) {
                act[j] = act[j - 1];
                j--;
            }
            act[j] = x;
        }
        size_t w = 0;
        for (size_t i = 0; i < na; i++) {
            if (w > 0 && gc_sat_cmp(act[w - 1].sat, act[i].sat) == 0)
                act[w - 1] = act[i];
            else
                act[w++] = act[i];
        }
        na = w;
        if (na == 0) {
            free(act);
            continue;
        }
        ge_geodetic geo = ge_geodetic_from_ecef(sb->marker);
        suivi_t *sv = lien_entry(s, le->link);
        if (!sv) {
            free(act);
            free(v);
            return GC_ERR_NOMEM;
        }
        double d[3];
        int rc = suivre(sv, ts, act, na, trou_max_s, marge, nav, t, &geo, sb->marker, d);
        if (rc < 0) {
            free(v);
            return rc;
        }
        v[nv] = (ge_variation){.lien = le->link, .a = lien->a, .b = lien->b, .has_d = rc == GC_OK};
        if (rc == GC_OK) memcpy(v[nv].d_m, d, sizeof d);
        nv++;
    }
    *out = v;
    *n = nv;
    return GC_OK;
}

/* ---- Niveaux, marches, références -------------------------------------------------------------- */
/* `niveau_moyen` : GC_OK, GC_NONE. */
static int niveau_moyen(const ge_surveillance_bases *s, size_t lien, int64_t de, int64_t a, uint64_t seg, double m[3])
{
    const suivi_t *sv = lien_get(s, lien);
    if (!sv) return GC_NONE;
    size_t pris = 0;
    for (size_t i = 0; i < sv->nh; i++) {
        const hist_t *h = &sv->hist[sv->h0 + i];
        if (h->t >= de && h->t < a && h->seg == seg) pris++;
    }
    if (pris < 2) return GC_NONE;
    double n = (double)pris;
    m[0] = m[1] = m[2] = 0.0;
    for (size_t i = 0; i < sv->nh; i++) {
        const hist_t *h = &sv->hist[sv->h0 + i];
        if (h->t >= de && h->t < a && h->seg == seg)
            for (int c = 0; c < 3; c++) m[c] += h->niveau[c] / n;
    }
    return GC_OK;
}

static int64_t fenetre(const ge_surveillance_bases *s) { return gc_f64_as_i64(round(s->reglages.maintien_s)); }

/* `marche` : GC_OK, GC_NONE. */
static int marche(const ge_surveillance_bases *s, size_t lien, int64_t t0, int64_t fin, double out[3])
{
    int64_t w = fenetre(s);
    const suivi_t *sv = lien_get(s, lien);
    if (!sv) return GC_NONE;
    uint64_t seg;
    if (hist_find(sv, t0, &seg) != GC_OK) return GC_NONE;
    double avant[3], apres[3];
    if (niveau_moyen(s, lien, gc_wrap_sub(t0, w), t0, seg, avant) != GC_OK) return GC_NONE;
    if (niveau_moyen(s, lien, t0, gc_wrap_add(fin, 1), seg, apres) != GC_OK) return GC_NONE;
    for (int c = 0; c < 3; c++) out[c] = apres[c] - avant[c];
    return GC_OK;
}

/* `references(base, t0)` : tableau alloué (peut être vide). */
static int references(const ge_surveillance_bases *s, size_t base, int64_t t0, ref_t **out, size_t *n)
{
    int64_t w = fenetre(s);
    *out = malloc((s->n_liens ? s->n_liens : 1) * sizeof **out);
    *n = 0;
    if (!*out) return GC_ERR_NOMEM;
    for (size_t i = 0; i < s->n_liens; i++) {
        const suivi_t *sv = &s->liens[i];
        double signe;
        if (sv->b == base)
            signe = 1.0;
        else if (sv->a == base)
            signe = -1.0;
        else
            continue;
        uint64_t seg;
        if (hist_find(sv, t0, &seg) != GC_OK) continue;
        double avant[3];
        if (niveau_moyen(s, sv->lien, gc_wrap_sub(t0, w), t0, seg, avant) == GC_OK) {
            ref_t *r = &(*out)[(*n)++];
            r->lien = sv->lien;
            r->seg = seg;
            memcpy(r->avant, avant, sizeof avant);
            r->signe = signe;
        }
    }
    return GC_OK;
}

/* `decalage_suivi` : GC_OK (suivi tenu), GC_NONE (perdu), GC_ERR_NOMEM. */
static int decalage_suivi(const ge_surveillance_bases *s, const ref_t *refs, size_t nr, int64_t ts)
{
    double (*vus)[3] = malloc((nr ? nr : 1) * sizeof *vus);
    if (!vus) return GC_ERR_NOMEM;
    size_t nv = 0;
    for (size_t i = 0; i < nr; i++) {
        const suivi_t *sv = lien_get(s, refs[i].lien);
        if (!sv || sv->nh == 0) continue;
        const hist_t *h = &sv->hist[sv->h0 + sv->nh - 1];
        if (h->seg == refs[i].seg && (double)gc_wrap_sub(ts, h->t) <= s->reglages.trou_max_s) {
            for (int c = 0; c < 3; c++) vus[nv][c] = refs[i].signe * (h->niveau[c] - refs[i].avant[c]);
            nv++;
        }
    }
    size_t lm = s->reglages.liaisons_min > 1 ? s->reglages.liaisons_min : 1;
    int rc = GC_NONE;
    if (nv >= lm) {
        /* La valeur (médianes) ne sert qu'à savoir si le suivi tient ; elle est calculée comme
         * le Rust pour ne rien laisser au hasard des allocations. */
        double m[3];
        rc = mediane3((const double (*)[3])vus, nv, m);
    }
    free(vus);
    return rc;
}

typedef enum { CONF_OUI, CONF_NON, CONF_ATTENDRE } conf_t;

/* `confirmer` : *res (et *m pour Oui) ; GC_OK ou GC_ERR_NOMEM. */
static int confirmer(const ge_surveillance_bases *s, size_t base, int64_t t0, int64_t ts, const double (*reperes)[3],
                     size_t nrep, conf_t *res, double m_out[3])
{
    const ge_reglages_bases *r = &s->reglages;
    double (*siennes)[3] = malloc((s->n_liens ? s->n_liens : 1) * sizeof *siennes);
    ge_link *toutes = malloc((s->n_liens ? s->n_liens : 1) * sizeof *toutes);
    int rc = GC_ERR_NOMEM;
    if (!siennes || !toutes) goto fin;
    size_t ns = 0, nt = 0;
    for (size_t i = 0; i < s->n_liens; i++) {
        const suivi_t *sv = &s->liens[i];
        double m[3];
        if (marche(s, sv->lien, t0, ts, m) != GC_OK) continue;
        if (sv->b < nrep) {
            ge_geodetic g = ge_geodetic_from_ecef(reperes[sv->b]);
            ge_link *lk = &toutes[nt++];
            lk->from = sv->a;
            lk->to = sv->b;
            ge_geodetic_from_enu(&g, m, lk->l);
            lk->sigma = 0.02;
        }
        if (sv->b == base) {
            memcpy(siennes[ns++], m, sizeof m);
        } else if (sv->a == base) {
            siennes[ns][0] = -m[0];
            siennes[ns][1] = -m[1];
            siennes[ns][2] = -m[2];
            ns++;
        }
    }
    size_t lm = r->liaisons_min > 1 ? r->liaisons_min : 1;
    if (ns < lm) {
        *res = CONF_ATTENDRE;
        rc = GC_OK;
        goto fin;
    }
    double m[3];
    rc = commune((const double (*)[3])siennes, ns, r->liaisons_min, maintien_m(s), r->travers, m);
    if (rc == GC_NONE) {
        *res = CONF_NON;
        rc = GC_OK;
        goto fin;
    }
    if (rc != GC_OK) goto fin;
    ge_network_config nc;
    ge_network_config_default(&nc);
    ge_network_result nr;
    rc = ge_network_adjust(nrep, toutes, nt, &nc, &nr);
    if (rc != GC_OK) goto fin;
    size_t designee = SIZE_MAX;
    for (size_t i = 0; i < nr.n_stations; i++)
        if (designee == SIZE_MAX || gc_total_cmp(norme(nr.stations[i].u), norme(nr.stations[designee].u)) >= 0)
            designee = i;
    double poids = base < nr.n_stations ? nr.stations[base].prior_weight : 1.0;
    ge_network_result_free(&nr);
    if (designee == base && poids < 0.5) {
        *res = CONF_OUI;
        memcpy(m_out, m, sizeof m);
    } else {
        *res = CONF_NON;
    }
    rc = GC_OK;
fin:
    free(siennes);
    free(toutes);
    return rc;
}

/* ---- Logique ------------------------------------------------------------------------------------ */
static int ev_push(ge_evenement_base **ev, size_t *n, size_t *cap, ge_evenement_base e)
{
    if (*n == *cap) {
        size_t nc = *cap ? *cap : 2, bytes;
        if (ckd_mul(&nc, nc, (size_t)2) || ckd_mul(&bytes, nc, sizeof **ev)) return GC_ERR_NOMEM;
        ge_evenement_base *ne = realloc(*ev, bytes);
        if (!ne) return GC_ERR_NOMEM;
        *ev = ne;
        *cap = nc;
    }
    (*ev)[(*n)++] = e;
    return GC_OK;
}

int ge_surveillance_bases_avancer(ge_surveillance_bases *s, ge_epoch t, const ge_variation *variations, size_t nv,
                                  const double (*reperes)[3], size_t nrep, ge_evenement_base **out, size_t *n_out)
{
    if (!s || !out || !n_out || (!variations && nv) || (!reperes && nrep)) return GC_ERR_NULL;
    *out = nullptr;
    *n_out = 0;
    const ge_reglages_bases r = s->reglages;
    int64_t ts = cle(t);
    if (s->has_derniere && ts > s->derniere) {
        int64_t d = gc_wrap_sub(ts, s->derniere);
        s->pas_s = s->has_pas ? (s->pas_s < d ? s->pas_s : d) : d;
        s->has_pas = true;
    }
    s->has_derniere = true;
    s->derniere = ts;
    /* Niveaux des liaisons. */
    int64_t garde = gc_wrap_add(gc_wrap_mul(3, fenetre(s)), 60);
    for (size_t i = 0; i < nv; i++) {
        const ge_variation *v = &variations[i];
        suivi_t *sv = lien_entry(s, v->lien);
        if (!sv) return GC_ERR_NOMEM;
        sv->a = v->a;
        sv->b = v->b;
        if (v->has_d) {
            for (int c = 0; c < 3; c++) sv->niveau[c] += v->d_m[c];
        } else {
            sv->segment++;
            sv->niveau[0] = sv->niveau[1] = sv->niveau[2] = 0.0;
        }
        hist_t h = {.t = ts, .seg = sv->segment};
        memcpy(h.niveau, sv->niveau, sizeof h.niveau);
        if (hist_push(sv, h) != GC_OK) return GC_ERR_NOMEM;
        int64_t lim = gc_wrap_sub(ts, garde);
        while (sv->nh > 0 && sv->hist[sv->h0].t < lim) {
            sv->h0++;
            sv->nh--;
        }
    }
    if (s->n_etats < nrep) {
        size_t bytes;
        if (ckd_mul(&bytes, nrep, sizeof *s->etats)) return GC_ERR_NOMEM;
        etat_t *ne = realloc(s->etats, bytes);
        if (!ne) return GC_ERR_NOMEM;
        memset(&ne[s->n_etats], 0, (nrep - s->n_etats) * sizeof *ne);
        s->etats = ne;
        s->n_etats = nrep;
    }
    ge_evenement_base *ev = nullptr;
    size_t nev = 0, cap = 0;
    double (*vues)[3] = malloc((nv ? nv : 1) * sizeof *vues);
    if (!vues) return GC_ERR_NOMEM;
    int rc = GC_OK;
    for (size_t base = 0; base < s->n_etats && rc == GC_OK; base++) {
        size_t nvu = 0;
        for (size_t i = 0; i < nv; i++) {
            const ge_variation *v = &variations[i];
            if (!v->has_d) continue;
            if (v->b == base) {
                memcpy(vues[nvu++], v->d_m, sizeof v->d_m);
            } else if (v->a == base) {
                vues[nvu][0] = -v->d_m[0];
                vues[nvu][1] = -v->d_m[1];
                vues[nvu][2] = -v->d_m[2];
                nvu++;
            }
        }
        double saut[3];
        int sc = commune((const double (*)[3])vues, nvu, r.liaisons_min, r.saut_m, r.travers, saut);
        if (sc < 0) {
            rc = sc;
            break;
        }
        bool has_saut = sc == GC_OK;
        etat_t *e = &s->etats[base];
        switch (e->k) {
        case E_NORMALE:
            if (has_saut) {
                e->k = E_SUSPECTE;
                e->t0 = ts;
                memcpy(e->s_saut, saut, sizeof saut);
                e->retour = false;
                e->avant_k = E_NORMALE;
            }
            break;
        case E_ECARTEE: {
            double nn = fmax(norme(e->saut), 1e-9);
            bool inverse = has_saut &&
                           (saut[0] * e->saut[0] + saut[1] * e->saut[1] + saut[2] * e->saut[2]) / nn < -r.retour_part * nn;
            bool lisible = !has_saut && nvu >= r.liaisons_min;
            if (inverse) {
                e->k = E_SUSPECTE;
                e->t0 = ts;
                memcpy(e->s_saut, saut, sizeof saut);
                e->retour = true;
                e->avant_k = E_ECARTEE;
                break;
            }
            int dc = decalage_suivi(s, e->refs, e->n_refs, ts);
            if (dc < 0) {
                rc = dc;
                break;
            }
            if (dc == GC_OK) {
                if (!e->proposee && (double)gc_wrap_sub(ts, e->depuis) >= r.stable_s && lisible) {
                    e->proposee = true;
                    if (base < nrep) {
                        const double *m = reperes[base];
                        ge_geodetic g = ge_geodetic_from_ecef(m);
                        double d[3];
                        ge_geodetic_from_enu(&g, e->saut, d);
                        ge_evenement_base x = {.kind = GE_EV_NOUVELLE_POSITION, .t = t, .base = base};
                        memcpy(x.saut_m, e->saut, sizeof x.saut_m);
                        for (int c = 0; c < 3; c++) x.repere[c] = m[c] + d[c];
                        rc = ev_push(&ev, &nev, &cap, x);
                    }
                }
            } else {
                if (!e->perdu) rc = ev_push(&ev, &nev, &cap, (ge_evenement_base){.kind = GE_EV_SUIVI_PERDU, .t = t, .base = base});
                e->perdu = true;
            }
            break;
        }
        case E_CALME:
            if (has_saut) {
                e->k = E_SUSPECTE;
                e->t0 = ts;
                memcpy(e->s_saut, saut, sizeof saut);
                e->retour = false;
                e->avant_k = E_CALME;
            } else if ((double)gc_wrap_sub(ts, e->depuis) >= r.calme_s && nvu >= r.liaisons_min) {
                rc = ev_push(&ev, &nev, &cap, (ge_evenement_base){.kind = GE_EV_REINTEGREE, .t = t, .base = base});
                etat_clear(e);
            }
            break;
        case E_SUSPECTE: {
            double age = (double)gc_wrap_sub(ts, e->t0);
            if (age < r.maintien_s) break;
            conf_t cf;
            double m[3];
            rc = confirmer(s, base, e->t0, ts, reperes, nrep, &cf, m);
            if (rc != GC_OK) break;
            if (cf == CONF_ATTENDRE && age < r.maintien_s + r.attente_max_s) break;
            if (cf == CONF_OUI && !e->retour) {
                rc = ev_push(&ev, &nev, &cap, (ge_evenement_base){.kind = GE_EV_ECARTEE, .t = t, .base = base,
                                                                  .saut_m = {m[0], m[1], m[2]}});
                if (rc != GC_OK) break;
                ref_t *refs;
                size_t nr;
                rc = references(s, base, e->t0, &refs, &nr);
                if (rc != GC_OK) break;
                int64_t depuis = e->t0;
                etat_clear(e);
                e->k = E_ECARTEE;
                e->depuis = depuis;
                memcpy(e->saut, m, sizeof m);
                e->proposee = false;
                e->refs = refs;
                e->n_refs = nr;
                e->perdu = false;
            } else if (cf == CONF_OUI) {
                rc = ev_push(&ev, &nev, &cap, (ge_evenement_base){.kind = GE_EV_REVENUE, .t = t, .base = base});
                etat_clear(e);
                e->k = E_CALME;
                e->depuis = ts;
            } else {
                /* Non, ou Attendre au-delà de l'attente : l'état d'avant. */
                e->k = e->avant_k;
            }
            break;
        }
        }
    }
    free(vues);
    if (rc != GC_OK) {
        free(ev);
        return rc;
    }
    *out = ev;
    *n_out = nev;
    return GC_OK;
}

int ge_surveillance_bases_noter(ge_surveillance_bases *s, const ge_net_core *core, const ge_net_epoch *ep,
                                const ge_nav_store *nav, ge_epoch t, ge_evenement_base **out, size_t *n)
{
    if (!s || !core || !ep || !nav || !out || !n) return GC_ERR_NULL;
    *out = nullptr;
    *n = 0;
    ge_variation *v;
    size_t nv;
    int rc = ge_surveillance_bases_variations(s, core, ep, nav, t, &v, &nv);
    if (rc != GC_OK) return rc;
    double (*rep)[3] = malloc((core->n_stations ? core->n_stations : 1) * sizeof *rep);
    if (!rep) {
        free(v);
        return GC_ERR_NOMEM;
    }
    for (size_t i = 0; i < core->n_stations; i++) memcpy(rep[i], core->stations[i].marker, sizeof rep[i]);
    rc = ge_surveillance_bases_avancer(s, t, v, nv, (const double (*)[3])rep, core->n_stations, out, n);
    free(rep);
    free(v);
    return rc;
}

void ge_surveillance_bases_position_appliquee(ge_surveillance_bases *s, size_t base, ge_epoch t)
{
    if (!s) return;
    if (base < s->n_etats) {
        etat_clear(&s->etats[base]);
        s->etats[base].k = E_CALME;
        s->etats[base].depuis = cle(t);
    }
    size_t w = 0;
    for (size_t i = 0; i < s->n_liens; i++) {
        if (s->liens[i].a != base && s->liens[i].b != base)
            s->liens[w++] = s->liens[i];
        else
            suivi_free(&s->liens[i]);
    }
    s->n_liens = w;
}
