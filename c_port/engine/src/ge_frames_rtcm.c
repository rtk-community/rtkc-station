/* Messages RTCM de transformation pour la France : port de
 * crates/gnss-engine/src/frames/rtcm.rs (lot 2d). */
#include "gnss_engine/ge_frames_rtcm.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"
#include "ge_rsx.h"
#include "ge_text.h"
#include "gnss_codec/gc_rs.h"

static int set_err(ge_string *err, const char *msg)
{
    if (!err) return GC_ERR_DOMAIN;
    free(err->s);
    size_t n = strlen(msg);
    err->s = malloc(n + 1);
    err->len = 0;
    if (!err->s) return GC_ERR_NOMEM;
    memcpy(err->s, msg, n + 1);
    err->len = n;
    return GC_ERR_DOMAIN;
}

/* ---- Conventions, zone, 1021 ------------------------------------------------------------- */
int ge_convention_rotation_parse(const char *s, size_t n, ge_convention_rotation *out)
{
    if ((!s && n) || !out) return GC_ERR_NULL;
    if (n == 15 && memcmp(s, "position_vector", 15) == 0) {
        *out = GE_ROT_VECTEUR_POSITION;
        return GC_OK;
    }
    if (n == 16 && memcmp(s, "coordinate_frame", 16) == 0) {
        *out = GE_ROT_ROTATION_REPERE;
        return GC_OK;
    }
    return GC_NONE;
}

ge_repere_base ge_repere_base_of(ge_ref_frame f) { return f == GE_FRAME_ITRF2020 ? GE_REPERE_ITRF2020 : GE_REPERE_RGF93; }

ge_zone ge_zone_robuste(double lat, double lon, double d)
{
    return (ge_zone){ge_clampf(lat - d, -90.0, 90.0), ge_clampf(lon - d, -180.0, 180.0), 4.0 * d, 4.0 * d};
}

static void set_name(char *dst, size_t *len, const char *s)
{
    size_t n = strlen(s);
    memcpy(dst, s, n + 1);
    *len = n;
}

void ge_helmert_1021(ge_repere_base repere, double annee, ge_convention_rotation convention, uint8_t system_id,
                     ge_zone zone, bool avec_grille_hauteurs, gc_helmert1021 *m)
{
    if (!m) return;
    double t[3] = {0.0, 0.0, 0.0}, r[3] = {0.0, 0.0, 0.0}, d = 0.0;
    if (repere == GE_REPERE_ITRF2020) ge_frames_params(annee, t, r, &d);
    double signe = convention == GE_ROT_VECTEUR_POSITION ? 1.0 : -1.0;
    memset(m, 0, sizeof *m);
    set_name(m->source_name, &m->source_name_len, repere == GE_REPERE_ITRF2020 ? GE_NOM_ITRF2020 : GE_NOM_RGF93);
    set_name(m->target_name, &m->target_name_len, GE_NOM_RGF93);
    m->system_id = system_id;
    m->utilized_msgs = (uint16_t)(GE_DF148_1026 | (avec_grille_hauteurs ? GE_DF148_1023 : 0u));
    m->plate_number = 0;
    m->computation = 0;
    m->height_indicator = avec_grille_hauteurs ? 1 : 0;
    m->validity_lat_deg = zone.lat_origine;
    m->validity_lon_deg = zone.lon_origine;
    m->validity_dlat_deg = zone.dlat;
    m->validity_dlon_deg = zone.dlon;
    m->dx_m = t[0];
    m->dy_m = t[1];
    m->dz_m = t[2];
    m->r1_arcsec = signe * r[0] / GE_FRAMES_MAS / 1000.0;
    m->r2_arcsec = signe * r[1] / GE_FRAMES_MAS / 1000.0;
    m->r3_arcsec = signe * r[2] / GE_FRAMES_MAS / 1000.0;
    m->ds_ppm = d * 1e6;
    m->has_source_a_m = m->has_source_b_m = m->has_target_a_m = m->has_target_b_m = true;
    m->source_a_m = GE_GRS80_A;
    m->source_b_m = GE_GRS80_B;
    m->target_a_m = GE_GRS80_A;
    m->target_b_m = GE_GRS80_B;
    m->hor_quality = 0;
    m->ver_quality = 0;
}

void ge_appliquer_1021(const gc_helmert1021 *m, ge_convention_rotation convention, const double p[3], double out[3])
{
    double signe = convention == GE_ROT_VECTEUR_POSITION ? 1.0 : -1.0;
    double t[3] = {m->dx_m, m->dy_m, m->dz_m};
    double r[3] = {signe * m->r1_arcsec * 1000.0 * GE_FRAMES_MAS, signe * m->r2_arcsec * 1000.0 * GE_FRAMES_MAS,
                   signe * m->r3_arcsec * 1000.0 * GE_FRAMES_MAS};
    ge_frames_helmert(p, t, r, m->ds_ppm * 1e-6, out);
}

/* ---- Projections -------------------------------------------------------------------------- */
int ge_projection_france_parse(const char *s, size_t n, ge_projection_france *out)
{
    if ((!s && n) || !out) return GC_ERR_NULL;
    char *k = malloc(n ? n : 1);
    if (!k) return GC_ERR_NOMEM;
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        bool alnum = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (alnum) k[m++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    ge_sv key = {k, m};
    int rc = GC_NONE;
    if (ge_sv_eq(key, "lambert93") || ge_sv_eq(key, "l93") || ge_sv_eq(key, "2154")) {
        *out = (ge_projection_france){true, 0};
        rc = GC_OK;
    } else if (m >= 2 && ((k[0] == 'c' && k[1] == 'c') || (k[0] == '3' && k[1] == '9'))) {
        uint8_t z;
        if (gc_parse_u8(k + 2, m - 2, &z) && z >= 42 && z <= 50) {
            *out = (ge_projection_france){false, z};
            rc = GC_OK;
        }
    }
    free(k);
    return rc;
}

uint16_t ge_projection_france_epsg(ge_projection_france p)
{
    return p.lambert93 ? 2154 : (uint16_t)(3900u + p.cc);
}

static void definition(ge_projection_france p, double d[6])
{
    if (p.lambert93) {
        const double v[6] = {46.5, 3.0, 49.0, 44.0, 700000.0, 6600000.0};
        memcpy(d, v, sizeof v);
        return;
    }
    double z = (double)p.cc;
    d[0] = z;
    d[1] = 3.0;
    d[2] = z - 0.75;
    d[3] = z + 0.75;
    d[4] = 1700000.0;
    d[5] = (z - 41.0) * 1000000.0 + 200000.0;
}

void ge_projection_france_lcc_1026(ge_projection_france p, uint8_t system_id, gc_lcc2sp1026 *out)
{
    double d[6];
    definition(p, d);
    *out = (gc_lcc2sp1026){.system_id = system_id,
                           .projection_type = GE_DF170_LCC2SP,
                           .lat_false_origin_deg = d[0],
                           .lon_false_origin_deg = d[1],
                           .lat_sp1_deg = d[2],
                           .lat_sp2_deg = d[3],
                           .easting_false_origin_m = d[4],
                           .northing_false_origin_m = d[5]};
}

#define FRAC_PI_4 0.7853981633974483

static double lcc_t(double e, double phi)
{
    double s = e * sin(phi);
    return tan(FRAC_PI_4 - phi / 2.0) / pow((1.0 - s) / (1.0 + s), e / 2.0);
}

static double lcc_m(double e, double phi) { return cos(phi) / sqrt(1.0 - cp_powi(e * sin(phi), 2)); }

ge_lcc ge_lcc_from_1026(const gc_lcc2sp1026 *p)
{
    double e = sqrt(1.0 - cp_powi(GE_GRS80_B / GE_GRS80_A, 2));
    double p0 = ge_rad(p->lat_false_origin_deg), p1 = ge_rad(p->lat_sp1_deg), p2 = ge_rad(p->lat_sp2_deg);
    double m1 = lcc_m(e, p1), m2 = lcc_m(e, p2);
    double t0 = lcc_t(e, p0), t1 = lcc_t(e, p1), t2 = lcc_t(e, p2);
    double n = (log(m1) - log(m2)) / (log(t1) - log(t2));
    double f = m1 / (n * pow(t1, n));
    double af = GE_GRS80_A * f;
    return (ge_lcc){e, n, af, af * pow(t0, n), ge_rad(p->lon_false_origin_deg), p->easting_false_origin_m,
                    p->northing_false_origin_m};
}

void ge_lcc_forward(const ge_lcc *l, double lat, double lon, double *e, double *n)
{
    double r = l->af * pow(lcc_t(l->e, ge_rad(lat)), l->n);
    double th = l->n * (ge_rad(lon) - l->lon0);
    *e = l->e0 + r * sin(th);
    *n = l->n0 + l->rf - r * cos(th);
}

void ge_lcc_inverse(const ge_lcc *l, double e, double n, double *lat, double *lon)
{
    double de = e - l->e0, dn = l->rf - (n - l->n0);
    double sg = cp_signum(l->n);
    double r = sg * hypot(de, dn);
    double t = pow(r / l->af, 1.0 / l->n);
    double th = atan2(sg * de, sg * dn);
    double phi = GE_FRAC_PI_2 - 2.0 * atan(t);
    for (int it = 0; it < 20; it++) {
        double s = l->e * sin(phi);
        double next = GE_FRAC_PI_2 - 2.0 * atan(t * pow((1.0 - s) / (1.0 + s), l->e / 2.0));
        bool fini = fabs(next - phi) < 1e-14;
        phi = next;
        if (fini) break;
    }
    *lat = ge_deg(phi);
    *lon = ge_deg(th / l->n + l->lon0);
}

/* ---- Grilles ------------------------------------------------------------------------------- */
void ge_grille_free(ge_grille_reguliere *g)
{
    if (!g) return;
    free(g->vals);
    g->vals = nullptr;
    g->cols = g->rows = 0;
}

/* `new` qui prend possession de `vals` (libéré en cas d'erreur). */
static int grille_own(double lat_nord, double lon_ouest, double dlat, double dlon, size_t cols, size_t rows,
                      double *vals, size_t n_vals, ge_grille_reguliere *out, ge_string *err)
{
    bool pas_ok = isfinite(dlat) && isfinite(dlon) && dlat > 0.0 && dlon > 0.0;
    bool origine_ok = isfinite(lat_nord) && isfinite(lon_ouest);
    size_t cr;
    bool dims = cols >= 2 && rows >= 2 && !ckd_mul(&cr, cols, rows) && n_vals == cr;
    if (!pas_ok || !origine_ok || !dims) {
        free(vals);
        return set_err(err, "grille : dimensions ou pas incohérents");
    }
    for (size_t i = 0; i < n_vals; i++)
        if (!isfinite(vals[i])) {
            free(vals);
            return set_err(err, "grille : valeur non finie");
        }
    *out = (ge_grille_reguliere){lon_ouest, lat_nord, dlon, dlat, cols, rows, vals};
    return GC_OK;
}

int ge_grille_new(double lat_nord, double lon_ouest, double dlat, double dlon, size_t cols, size_t rows,
                  const double *vals, size_t n_vals, ge_grille_reguliere *out, ge_string *err)
{
    if (!out || (!vals && n_vals)) return GC_ERR_NULL;
    *out = (ge_grille_reguliere){0};
    double *v = malloc((n_vals ? n_vals : 1) * sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    if (n_vals) memcpy(v, vals, n_vals * sizeof *v);
    return grille_own(lat_nord, lon_ouest, dlat, dlon, cols, rows, v, n_vals, out, err);
}

static double f64_le(const uint8_t *p)
{
    uint64_t u = 0;
    for (int i = 7; i >= 0; i--) u = (u << 8) | p[i];
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

static uint32_t u32_le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int ge_grille_parse_mgrd(const uint8_t *b, size_t n, ge_grille_reguliere *out, ge_string *err)
{
    if ((!b && n) || !out) return GC_ERR_NULL;
    *out = (ge_grille_reguliere){0};
    if (n < 6 || memcmp(b, "MGRD\x01\x00", 6) != 0) return set_err(err, "grille : en-tête MGRD version 1 attendu");
    if (n < 48) return set_err(err, "grille MGRD tronquée");
    size_t cols = u32_le(b + 40), rows = u32_le(b + 44);
    size_t cnt, nb, total;
    if (ckd_mul(&cnt, cols, rows) || ckd_mul(&nb, cnt, (size_t)4)) return set_err(err, "grille MGRD : taille incohérente");
    if (ckd_add(&total, nb, (size_t)48) || n != total) return set_err(err, "grille MGRD : taille incohérente");
    double *v = malloc((cnt ? cnt : 1) * sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    for (size_t i = 0; i < cnt; i++) {
        uint32_t u = u32_le(b + 48 + 4 * i);
        float f;
        memcpy(&f, &u, sizeof f);
        v[i] = (double)f;
    }
    return grille_own(f64_le(b + 16), f64_le(b + 8), f64_le(b + 32), f64_le(b + 24), cols, rows, v, cnt, out, err);
}

static int total_cmp_q(const void *a, const void *b)
{
    return gc_total_cmp(*(const double *)a, *(const double *)b);
}

/* Tri stable (sort_by total_cmp) puis `dedup_by(|a, b| (a - b).abs() < 1e-9)`. */
static size_t distincts(double *v, size_t n)
{
    /* des valeurs égales pour total_cmp ont les mêmes bits : la stabilité ne se voit pas */
    if (n > 1) qsort(v, n, sizeof *v, total_cmp_q);
    if (n == 0) return 0;
    size_t k = 1;
    for (size_t i = 1; i < n; i++)
        if (!(fabs(v[i] - v[k - 1]) < 1e-9)) v[k++] = v[i];
    return k;
}

static bool regular(const double *v, size_t n, double d)
{
    for (size_t i = 0; i + 1 < n; i++)
        if (!(fabs((v[i + 1] - v[i]) - d) < 1e-7 * fmax(d, 1.0))) return false;
    return true;
}

typedef struct {
    double lat, lon, n;
} pt3;

int ge_grille_parse_texte(const char *s, size_t n, ge_grille_reguliere *out, ge_string *err)
{
    if ((!s && n) || !out) return GC_ERR_NULL;
    *out = (ge_grille_reguliere){0};
    pt3 *pts = nullptr;
    size_t np = 0, cap = 0, ln = 0;
    ge_lines it;
    ge_lines_init(&it, s ? s : "", n);
    ge_sv l;
    char msg[96];
    while (ge_lines_next(&it, &l)) {
        ln++;
        l = ge_sv_trim(l);
        if (l.n == 0 || l.p[0] == '#') continue;
        double v[3];
        size_t nv = 0;
        size_t i = 0, start = 0;
        bool bad = false;
        while (i <= l.n) {
            size_t w = 1;
            bool sep = false;
            if (i == l.n) {
                sep = true;
            } else {
                uint32_t cp;
                size_t k = gc_utf8_decode((const uint8_t *)l.p + i, l.n - i, &cp);
                if (k) {
                    w = k;
                    sep = cp == ',' || gc_is_unicode_whitespace(cp);
                }
            }
            if (sep) {
                if (i > start) {
                    double x;
                    if (!ge_parse_f64((ge_sv){l.p + start, i - start}, &x)) {
                        bad = true;
                        break;
                    }
                    if (nv < 3) v[nv] = x;
                    nv++;
                }
                start = i + w;
            }
            i += w;
        }
        if (bad) {
            free(pts);
            snprintf(msg, sizeof msg, "grille texte, ligne %zu : nombre illisible", ln);
            return set_err(err, msg);
        }
        if (nv != 3) {
            free(pts);
            snprintf(msg, sizeof msg, "grille texte, ligne %zu : trois valeurs attendues", ln);
            return set_err(err, msg);
        }
        if (np == cap) {
            size_t nc = cap ? cap * 2 : 64;
            pt3 *q = realloc(pts, nc * sizeof *q);
            if (!q) {
                free(pts);
                return GC_ERR_NOMEM;
            }
            pts = q;
            cap = nc;
        }
        pts[np++] = (pt3){v[0], v[1], v[2]};
    }
    double *lats = malloc((np ? np : 1) * sizeof *lats), *lons = malloc((np ? np : 1) * sizeof *lons);
    if (!lats || !lons) {
        free(lats);
        free(lons);
        free(pts);
        return GC_ERR_NOMEM;
    }
    for (size_t i = 0; i < np; i++) {
        lats[i] = pts[i].lat;
        lons[i] = pts[i].lon;
    }
    size_t rows = distincts(lats, np), cols = distincts(lons, np);
    size_t cr;
    int rc;
    if (rows < 2 || cols < 2 || ckd_mul(&cr, rows, cols) || np != cr) {
        rc = set_err(err, "grille texte : nœuds ne formant pas une grille complète");
        goto fin;
    }
    double dlat = lats[1] - lats[0], dlon = lons[1] - lons[0];
    if (!regular(lats, rows, dlat) || !regular(lons, cols, dlon)) {
        rc = set_err(err, "grille texte : pas irrégulier");
        goto fin;
    }
    double *vals = malloc(cr * sizeof *vals);
    if (!vals) {
        rc = GC_ERR_NOMEM;
        goto fin;
    }
    for (size_t i = 0; i < cr; i++) vals[i] = NAN;
    double lat_nord = lats[rows - 1], lon_ouest = lons[0];
    for (size_t i = 0; i < np; i++) {
        uint64_t r = gc_f64_as_u64(round((lat_nord - pts[i].lat) / dlat));
        uint64_t c = gc_f64_as_u64(round((pts[i].lon - lon_ouest) / dlon));
        uint64_t k = r * (uint64_t)cols + c; /* repli, comme le Rust en profil release */
        if (k >= cr) {
            /* le Rust panique (indice hors du tableau) */
            free(vals);
            rc = GC_ERR_ARG;
            goto fin;
        }
        if (!isnan(vals[k])) {
            free(vals);
            rc = set_err(err, "grille texte : nœud en double");
            goto fin;
        }
        vals[k] = pts[i].n;
    }
    rc = grille_own(lat_nord, lon_ouest, dlat, dlon, cols, rows, vals, cr, out, err);
fin:
    free(lats);
    free(lons);
    free(pts);
    return rc;
}

int ge_grille_charger(const char *chemin, ge_grille_reguliere *out, ge_string *err)
{
    if (!chemin || !out) return GC_ERR_NULL;
    *out = (ge_grille_reguliere){0};
    errno = 0;
    FILE *f = fopen(chemin, "rb");
    uint8_t *b = nullptr;
    size_t n = 0, cap = 0;
    int e = 0;
    if (!f) {
        e = errno;
    } else {
        for (;;) {
            if (n == cap) {
                size_t nc = cap ? cap * 2 : 65536;
                uint8_t *q = realloc(b, nc);
                if (!q) {
                    free(b);
                    fclose(f);
                    return GC_ERR_NOMEM;
                }
                b = q;
                cap = nc;
            }
            errno = 0;
            size_t k = fread(b + n, 1, cap - n, f);
            n += k;
            if (k == 0) {
                if (ferror(f)) e = errno ? errno : EIO;
                break;
            }
        }
        fclose(f);
    }
    if (e) {
        free(b);
        char msg[1024];
        snprintf(msg, sizeof msg, "%s : %s (os error %d)", chemin, strerror(e), e);
        return set_err(err, msg);
    }
    int rc;
    if (n >= 4 && memcmp(b, "MGRD", 4) == 0)
        rc = ge_grille_parse_mgrd(b, n, out, err);
    else if (!ge_utf8_valid((const char *)b, n))
        rc = set_err(err, "grille texte : UTF-8 invalide");
    else
        rc = ge_grille_parse_texte((const char *)b, n, out, err);
    free(b);
    return rc;
}

int ge_grille_ondulation(const ge_grille_reguliere *g, double lat, double lon, double *n)
{
    if (!g || !n || !g->vals) return GC_ERR_NULL;
    double x = (lon - g->lon0) / g->dlon;
    double y = (g->lat0 - lat) / g->dlat;
    double xmax = (double)(g->cols - 1), ymax = (double)(g->rows - 1);
    const double EPS = 1e-9;
    if (!(x > -EPS && y > -EPS && x < xmax + EPS && y < ymax + EPS)) return GC_NONE;
    x = ge_clampf(x, 0.0, xmax);
    y = ge_clampf(y, 0.0, ymax);
    size_t i = (size_t)gc_f64_as_u64(floor(x)), j = (size_t)gc_f64_as_u64(floor(y));
    if (i > g->cols - 2) i = g->cols - 2;
    if (j > g->rows - 2) j = g->rows - 2;
    double fx = x - (double)i, fy = y - (double)j;
    const double *v = g->vals;
    size_t c = g->cols;
    double haut = v[j * c + i] * (1.0 - fx) + v[j * c + i + 1] * fx;
    double bas = v[(j + 1) * c + i] * (1.0 - fx) + v[(j + 1) * c + i + 1] * fx;
    *n = haut * (1.0 - fy) + bas * fy;
    return GC_OK;
}

static int grille_ond_cb(const void *ctx, double lat, double lon, double *n)
{
    return ge_grille_ondulation(ctx, lat, lon, n);
}

ge_grille_geoide ge_grille_as(const ge_grille_reguliere *g) { return (ge_grille_geoide){grille_ond_cb, g}; }

/* ---- 1023 ---------------------------------------------------------------------------------- */
void ge_noeud_grille(double olat, double olon, double plat, double plon, size_t i, double *lat, double *lon)
{
    double rangee = (double)(i / 4), colonne = (double)(i % 4);
    *lat = olat + (1.5 - rangee) * plat;
    *lon = olon + (colonne - 1.5) * plon;
}

size_t ge_erreur_grille_format(const ge_erreur_grille *e, char *out, size_t cap)
{
    if (!e) return 0;
    switch (e->kind) {
    case GE_GRILLE_HORS_GRILLE: {
        char a[400], b[400];
        gc_fmt_fixed(a, sizeof a, e->lat, 4, 0, false);
        gc_fmt_fixed(b, sizeof b, e->lon, 4, 0, false);
        int k = snprintf(out, cap, "le nœud (%s, %s) est hors de la grille du géoïde", a, b);
        return k < 0 ? 0 : (size_t)k;
    }
    case GE_GRILLE_TROP_DE_RELIEF: {
        int k = snprintf(out, cap, "variation du géoïde trop forte pour l'étendue choisie : réduisez-la");
        return k < 0 ? 0 : (size_t)k;
    }
    case GE_GRILLE_CHAMP: return gc_transfo_error_format(&e->champ, out, cap);
    }
    return 0;
}

static double demi_sec(double x) { return round(x * 7200.0) / 7200.0; }

int ge_residus_1023(const ge_grille_geoide *grille, double centre_lat, double centre_lon, double etendue_lat,
                    double etendue_lon, uint8_t system_id, uint16_t mjd, ge_hauteurs1023 *out, ge_erreur_grille *err)
{
    if (!grille || !grille->ondulation || !out) return GC_ERR_NULL;
    double olat = demi_sec(centre_lat), olon = demi_sec(centre_lon);
    double plat = demi_sec(etendue_lat / 3.0), plon = demi_sec(etendue_lon / 3.0);
    double moins_n[GC_POINTS_GRILLE];
    for (size_t i = 0; i < GC_POINTS_GRILLE; i++) {
        double lat, lon, nn;
        ge_noeud_grille(olat, olon, plat, plon, i, &lat, &lon);
        int rc = grille->ondulation(grille->ctx, lat, lon, &nn);
        if (rc == GC_NONE) {
            if (err) *err = (ge_erreur_grille){.kind = GE_GRILLE_HORS_GRILLE, .lat = lat, .lon = lon};
            return GC_ERR_DOMAIN;
        }
        if (rc != GC_OK) return rc;
        moins_n[i] = -nn;
    }
    double mn = INFINITY, mx = -INFINITY, sum = -0.0;
    for (size_t i = 0; i < GC_POINTS_GRILLE; i++) {
        mn = fmin(mn, moins_n[i]);
        mx = fmax(mx, moins_n[i]);
    }
    for (size_t i = 0; i < GC_POINTS_GRILLE; i++) sum += moins_n[i];
    double moyenne = sum / (double)GC_POINTS_GRILLE;
    moyenne = round(moyenne * 100.0) / 100.0;
    gc_residuals1023 m = {0};
    for (size_t i = 0; i < GC_POINTS_GRILLE; i++) {
        double r = round((moins_n[i] - moyenne) * 1000.0) / 1000.0;
        if (fabs(r) > 0.255) {
            if (err) *err = (ge_erreur_grille){.kind = GE_GRILLE_TROP_DE_RELIEF};
            return GC_ERR_DOMAIN;
        }
        m.points[i].dh_m = r;
    }
    m.system_id = system_id;
    m.horizontal_shift = false;
    m.vertical_shift = true;
    m.origin_lat_deg = olat;
    m.origin_lon_deg = olon;
    m.spacing_lat_deg = plat;
    m.spacing_lon_deg = plon;
    m.mean_dh_m = moyenne;
    m.mjd = mjd;
    uint8_t buf[GC_TRANSFO_MAX_LEN];
    size_t len;
    gc_transfo_error te;
    int rc = gc_encode_1023(&m, buf, sizeof buf, &len, &te);
    if (rc == GC_ERR_DOMAIN) {
        if (err) *err = (ge_erreur_grille){.kind = GE_GRILLE_CHAMP, .champ = te};
        return GC_ERR_DOMAIN;
    }
    if (rc != GC_OK) return rc;
    out->message = m;
    out->ecart_crete_m = mx - mn;
    return GC_OK;
}

int ge_dh_interpole(const gc_residuals1023 *m, double lat, double lon, double *dh)
{
    if (!m || !dh) return GC_ERR_NULL;
    double y = (m->origin_lat_deg - lat) / m->spacing_lat_deg + 1.5;
    double x = (lon - m->origin_lon_deg) / m->spacing_lon_deg + 1.5;
    if (!(-1e-9 <= x && x <= 3.0 + 1e-9) || !(-1e-9 <= y && y <= 3.0 + 1e-9)) return GC_NONE;
    x = ge_clampf(x, 0.0, 3.0);
    y = ge_clampf(y, 0.0, 3.0);
    size_t i = (size_t)gc_f64_as_u64(floor(x)), j = (size_t)gc_f64_as_u64(floor(y));
    if (i > 2) i = 2;
    if (j > 2) j = 2;
    double fx = x - (double)i, fy = y - (double)j;
#define V(c, r) (m->mean_dh_m + m->points[(r) * 4 + (c)].dh_m)
    double nord = V(i, j) * (1.0 - fx) + V(i + 1, j) * fx;
    double sud = V(i, j + 1) * (1.0 - fx) + V(i + 1, j + 1) * fx;
#undef V
    *dh = nord * (1.0 - fy) + sud * fy;
    return GC_OK;
}
