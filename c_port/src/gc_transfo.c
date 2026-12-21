/* Port de `crs/transfo.rs`. Tailles, résolutions et bornes : voir l'en-tête du fichier Rust. */
#include "gnss_codec/gc_transfo.h"

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_rs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* Champ numérique à pas fixe : valeur = brut × res + decalage. */
typedef struct {
    const char *nom;
    size_t bits;
    bool signe;
    double res;
    double decalage;
    double min, max;
    bool zero_absent;
} df_t;

#define SEC (1.0 / 3600.0)
#define DF(nom, bits, signe, res) {nom, bits, signe, res, 0.0, -INFINITY, INFINITY, false}
#define DFB(nom, bits, signe, res, mn, mx) {nom, bits, signe, res, 0.0, mn, mx, false}

static const df_t DF152 = DFB("DF152 φV", 19, true, 2.0 * SEC, -90.0, 90.0);
static const df_t DF153 = DFB("DF153 λV", 20, true, 2.0 * SEC, -180.0, 180.0);
static const df_t DF154 = DF("DF154 ΔφV", 14, false, 2.0 * SEC);
static const df_t DF155 = DF("DF155 ΔλV", 14, false, 2.0 * SEC);
static const df_t DF156 = DF("DF156 dX", 23, true, 0.001);
static const df_t DF157 = DF("DF157 dY", 23, true, 0.001);
static const df_t DF158 = DF("DF158 dZ", 23, true, 0.001);
static const df_t DF159 = DF("DF159 R1", 32, true, 0.00002);
static const df_t DF160 = DF("DF160 R2", 32, true, 0.00002);
static const df_t DF161 = DF("DF161 R3", 32, true, 0.00002);
static const df_t DF162 = DF("DF162 dS", 25, true, 0.00001);
static const df_t DF166 = {"DF166 aS", 24, false, 0.001, 6370000.0, -INFINITY, INFINITY, true};
static const df_t DF168 = {"DF168 aT", 24, false, 0.001, 6370000.0, -INFINITY, INFINITY, true};
static const df_t DF167 = {"DF167 bS", 25, false, 0.001, 6350000.0, -INFINITY, INFINITY, true};
static const df_t DF169 = {"DF169 bT", 25, false, 0.001, 6350000.0, -INFINITY, INFINITY, true};

static const df_t DF192 = DFB("DF192 φ0", 21, true, 0.5 * SEC, -90.0, 90.0);
static const df_t DF193 = DFB("DF193 λ0", 22, true, 0.5 * SEC, -180.0, 180.0);
static const df_t DF194 = DF("DF194 Δφ", 12, false, 0.5 * SEC);
static const df_t DF195 = DF("DF195 Δλ", 12, false, 0.5 * SEC);
static const df_t DF196 = DF("DF196 Δφ moyen", 8, true, 0.001);
static const df_t DF197 = DF("DF197 Δλ moyen", 8, true, 0.001);
static const df_t DF198 = DF("DF198 Δh moyen", 15, true, 0.01);
static const df_t DF199 = DF("DF199 δφi", 9, true, 0.00003);
static const df_t DF200 = DF("DF200 δλi", 9, true, 0.00003);
static const df_t DF201 = DF("DF201 δhi", 9, true, 0.001);

#define LAT(nom) DFB(nom, 34, true, 1.1e-8, -90.0, 90.0)
#define LON(nom) DFB(nom, 35, true, 1.1e-8, -180.0, 180.0)
#define ECHELLE(nom) {nom, 30, false, 0.00001, 993000.0, -INFINITY, INFINITY, false}
#define EST(nom) DF(nom, 36, false, 0.001)
#define NORD(nom) DF(nom, 35, true, 0.001)

static const df_t DF171 = LAT("DF171 LaNO");
static const df_t DF172 = LON("DF172 LoNO");
static const df_t DF173 = ECHELLE("DF173 SNO");
static const df_t DF174 = EST("DF174 FE");
static const df_t DF175 = NORD("DF175 FN");
static const df_t DF176 = LAT("DF176 LaFO");
static const df_t DF177 = LON("DF177 LoFO");
static const df_t DF178 = LAT("DF178 LaSP1");
static const df_t DF179 = LAT("DF179 LaSP2");
static const df_t DF180 = EST("DF180 EFO");
static const df_t DF181 = NORD("DF181 NFO");
static const df_t DF183 = LAT("DF183 LaPC");
static const df_t DF184 = LON("DF184 LoPC");
static const df_t DF185 = DFB("DF185 AzIL", 35, false, 1.1e-8, 0.0, 360.0);
static const df_t DF186 = DF("DF186 Diff ARSG", 26, true, 1.1e-8);
static const df_t DF187 = ECHELLE("DF187 SIL");
static const df_t DF188 = EST("DF188 EPC");
static const df_t DF189 = NORD("DF189 NPC");

/* ------------------------------------------------------------------------------------------ */

size_t gc_transfo_error_format(const gc_transfo_error *e, char *out, size_t cap)
{
    char v[400];
    int n;
    if (!e) return 0;
    switch (e->kind) {
    case GC_TRANSFO_HORS_PLAGE:
        gc_fmt_display(v, sizeof v, e->valeur);
        n = snprintf(out, cap, "%s : valeur %s hors de l'étendue du champ", e->champ, v);
        break;
    case GC_TRANSFO_NON_FINI: n = snprintf(out, cap, "%s : valeur non finie", e->champ); break;
    case GC_TRANSFO_ENTIER_TROP_GRAND:
        n = snprintf(out, cap, "%s : %llu ne tient pas sur %llu bits", e->champ,
                     (unsigned long long)e->valeur_u, (unsigned long long)e->bits);
        break;
    case GC_TRANSFO_NOM_INVALIDE:
        n = snprintf(out, cap,
                     "%s : nom de plus de 31 caractères ou caractère hors ISO 8859-1", e->champ);
        break;
    case GC_TRANSFO_TRONQUE: n = snprintf(out, cap, "message tronqué"); break;
    case GC_TRANSFO_MAUVAIS_TYPE:
        n = snprintf(out, cap, "message %u inattendu", (unsigned)e->msg_type);
        break;
    default: n = snprintf(out, cap, "erreur inconnue"); break;
    }
    return n < 0 ? 0 : (size_t)n;
}

/* Contexte d'encodage : écrivain et première erreur rencontrée. */
typedef struct {
    gc_bitwriter w;
    gc_transfo_error err;
    bool failed;
} enc_t;

static void fail(enc_t *c, gc_transfo_err_kind k, const char *champ)
{
    memset(&c->err, 0, sizeof c->err);
    c->err.kind = k;
    c->err.champ = champ;
    c->failed = true;
}

static bool brut(enc_t *c, const df_t *d, double v, int64_t *q_out)
{
    if (!isfinite(v)) {
        fail(c, GC_TRANSFO_NON_FINI, d->nom);
        return false;
    }
    if (v < d->min || v > d->max) {
        fail(c, GC_TRANSFO_HORS_PLAGE, d->nom);
        c->err.valeur = v;
        return false;
    }
    double q = round((v - d->decalage) / d->res);
    double lo, hi;
    if (d->signe) {
        double m = (double)((UINT64_C(1) << (d->bits - 1)) - 1);
        lo = -m;
        hi = m;
    } else {
        lo = d->zero_absent ? 1.0 : 0.0;
        hi = (double)((UINT64_C(1) << d->bits) - 1);
    }
    if (q < lo || q > hi) {
        fail(c, GC_TRANSFO_HORS_PLAGE, d->nom);
        c->err.valeur = v;
        return false;
    }
    *q_out = gc_f64_as_i64(q);
    return true;
}

static bool put(enc_t *c, const df_t *d, double v)
{
    if (c->failed) return false;
    int64_t q;
    if (!brut(c, d, v, &q)) return false;
    if (d->signe)
        gc_bw_i(&c->w, q, d->bits);
    else
        gc_bw_u(&c->w, (uint64_t)q, d->bits);
    return true;
}

static bool put_opt(enc_t *c, const df_t *d, bool has, double v)
{
    if (c->failed) return false;
    if (has) return put(c, d, v);
    gc_bw_u(&c->w, 0, d->bits);
    return true;
}

static bool put_uint(enc_t *c, const char *champ, uint64_t v, size_t bits)
{
    if (c->failed) return false;
    if (v >> bits != 0) {
        fail(c, GC_TRANSFO_ENTIER_TROP_GRAND, champ);
        c->err.valeur_u = v;
        c->err.bits = bits;
        return false;
    }
    gc_bw_u(&c->w, v, bits);
    return true;
}

/* DF143-146 : compteur 5 bits puis caractères ISO 8859-1 (nom donné en UTF-8). */
static bool put_name(enc_t *c, const char *champ, const char *s, size_t n)
{
    if (c->failed) return false;
    uint8_t b[GC_TRANSFO_NAME_CAP];
    size_t k = 0, i = 0;
    bool bad = n >= GC_TRANSFO_NAME_CAP;
    while (!bad && i < n) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (!w || cp > 0xFF) {
            bad = true;
            break;
        }
        b[k++] = (uint8_t)cp;
        i += w;
    }
    if (bad || k > 31) {
        fail(c, GC_TRANSFO_NOM_INVALIDE, champ);
        return false;
    }
    gc_bw_u(&c->w, k, 5);
    for (size_t j = 0; j < k; j++) gc_bw_u(&c->w, b[j], 8);
    return true;
}

static int enc_finish(enc_t *c, size_t *out_len, gc_transfo_error *err)
{
    if (c->failed) {
        if (err) *err = c->err;
        return GC_ERR_DOMAIN;
    }
    if (out_len) *out_len = gc_bw_len_bytes(&c->w);
    return c->w.overflow ? GC_ERR_BUF : GC_OK;
}

/* Décodage : lecteur et erreur. */
typedef struct {
    gc_bitreader r;
    gc_transfo_error err;
    bool failed;
} dec_t;

static void tronque(dec_t *d)
{
    if (d->failed) return;
    memset(&d->err, 0, sizeof d->err);
    d->err.kind = GC_TRANSFO_TRONQUE;
    d->failed = true;
}

static double get(dec_t *d, const df_t *f)
{
    if (d->failed) return 0.0;
    double q;
    if (f->signe) {
        int64_t v;
        if (!gc_br_i(&d->r, f->bits, &v)) {
            tronque(d);
            return 0.0;
        }
        q = (double)v;
    } else {
        uint64_t v;
        if (!gc_br_u(&d->r, f->bits, &v)) {
            tronque(d);
            return 0.0;
        }
        q = (double)v;
    }
    return q * f->res + f->decalage;
}

static double get_opt(dec_t *d, const df_t *f, bool *has)
{
    *has = false;
    if (d->failed) return 0.0;
    uint64_t q;
    if (!gc_br_u(&d->r, f->bits, &q)) {
        tronque(d);
        return 0.0;
    }
    if (q == 0) return 0.0;
    *has = true;
    return (double)q * f->res + f->decalage;
}

static uint64_t get_uint(dec_t *d, size_t bits)
{
    if (d->failed) return 0;
    uint64_t v;
    if (!gc_br_u(&d->r, bits, &v)) {
        tronque(d);
        return 0;
    }
    return v;
}

/* Nom ISO 8859-1 -> UTF-8. */
static void get_name(dec_t *d, char *dst, size_t *dst_len)
{
    *dst_len = 0;
    dst[0] = 0;
    uint64_t n = get_uint(d, 5);
    if (d->failed) return;
    uint8_t raw[31];
    if (!gc_br_bytes(&d->r, (size_t)n, raw)) {
        tronque(d);
        return;
    }
    size_t o = 0;
    for (size_t k = 0; k < n; k++) {
        uint8_t u[4];
        size_t w = gc_utf8_encode(raw[k], u);
        memcpy(dst + o, u, w);
        o += w;
    }
    dst[o] = 0;
    *dst_len = o;
}

static void entete(dec_t *d, uint16_t attendu)
{
    uint64_t t = get_uint(d, 12);
    if (d->failed) return;
    if ((uint16_t)t != attendu) {
        memset(&d->err, 0, sizeof d->err);
        d->err.kind = GC_TRANSFO_MAUVAIS_TYPE;
        d->err.msg_type = (uint16_t)t;
        d->failed = true;
    }
}

static int dec_finish(dec_t *d, gc_transfo_error *err)
{
    if (d->failed) {
        if (err) *err = d->err;
        return GC_ERR_DOMAIN;
    }
    return GC_OK;
}

#define ENC_BEGIN(m)                                                                           \
    if (!(m) || (!out && cap)) return GC_ERR_NULL;                                             \
    enc_t c;                                                                                   \
    memset(&c, 0, sizeof c);                                                                   \
    gc_bw_init(&c.w, out, cap)

#define DEC_BEGIN(t)                                                                           \
    if (!out || (!p && len)) return GC_ERR_NULL;                                               \
    dec_t d;                                                                                   \
    memset(&d, 0, sizeof d);                                                                   \
    gc_br_init(&d.r, p, len);                                                                  \
    entete(&d, (t))

/* ------------------------------------------------------------------------------------------ */

int gc_encode_1021(const gc_helmert1021 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err)
{
    ENC_BEGIN(m);
    gc_bw_u(&c.w, GC_MSG_HELMERT, 12);
    put_name(&c, "DF144 nom source", m->source_name, m->source_name_len);
    put_name(&c, "DF146 nom cible", m->target_name, m->target_name_len);
    put_uint(&c, "DF147", m->system_id, 8);
    put_uint(&c, "DF148", m->utilized_msgs, 10);
    put_uint(&c, "DF149", m->plate_number, 5);
    put_uint(&c, "DF150", m->computation, 4);
    put_uint(&c, "DF151", m->height_indicator, 2);
    put(&c, &DF152, m->validity_lat_deg);
    put(&c, &DF153, m->validity_lon_deg);
    put(&c, &DF154, m->validity_dlat_deg);
    put(&c, &DF155, m->validity_dlon_deg);
    put(&c, &DF156, m->dx_m);
    put(&c, &DF157, m->dy_m);
    put(&c, &DF158, m->dz_m);
    put(&c, &DF159, m->r1_arcsec);
    put(&c, &DF160, m->r2_arcsec);
    put(&c, &DF161, m->r3_arcsec);
    put(&c, &DF162, m->ds_ppm);
    put_opt(&c, &DF166, m->has_source_a_m, m->source_a_m);
    put_opt(&c, &DF167, m->has_source_b_m, m->source_b_m);
    put_opt(&c, &DF168, m->has_target_a_m, m->target_a_m);
    put_opt(&c, &DF169, m->has_target_b_m, m->target_b_m);
    put_uint(&c, "DF214", m->hor_quality, 3);
    put_uint(&c, "DF215", m->ver_quality, 3);
    return enc_finish(&c, out_len, err);
}

int gc_decode_1021(const uint8_t *p, size_t len, gc_helmert1021 *out, gc_transfo_error *err)
{
    DEC_BEGIN(GC_MSG_HELMERT);
    gc_helmert1021 m;
    memset(&m, 0, sizeof m);
    get_name(&d, m.source_name, &m.source_name_len);
    get_name(&d, m.target_name, &m.target_name_len);
    m.system_id = (uint8_t)get_uint(&d, 8);
    m.utilized_msgs = (uint16_t)get_uint(&d, 10);
    m.plate_number = (uint8_t)get_uint(&d, 5);
    m.computation = (uint8_t)get_uint(&d, 4);
    m.height_indicator = (uint8_t)get_uint(&d, 2);
    m.validity_lat_deg = get(&d, &DF152);
    m.validity_lon_deg = get(&d, &DF153);
    m.validity_dlat_deg = get(&d, &DF154);
    m.validity_dlon_deg = get(&d, &DF155);
    m.dx_m = get(&d, &DF156);
    m.dy_m = get(&d, &DF157);
    m.dz_m = get(&d, &DF158);
    m.r1_arcsec = get(&d, &DF159);
    m.r2_arcsec = get(&d, &DF160);
    m.r3_arcsec = get(&d, &DF161);
    m.ds_ppm = get(&d, &DF162);
    m.source_a_m = get_opt(&d, &DF166, &m.has_source_a_m);
    m.source_b_m = get_opt(&d, &DF167, &m.has_source_b_m);
    m.target_a_m = get_opt(&d, &DF168, &m.has_target_a_m);
    m.target_b_m = get_opt(&d, &DF169, &m.has_target_b_m);
    m.hor_quality = (uint8_t)get_uint(&d, 3);
    m.ver_quality = (uint8_t)get_uint(&d, 3);
    int rc = dec_finish(&d, err);
    if (rc == GC_OK) *out = m;
    return rc;
}

int gc_encode_1023(const gc_residuals1023 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err)
{
    ENC_BEGIN(m);
    gc_bw_u(&c.w, GC_MSG_RESIDUS_ELLIPSOIDAUX, 12);
    put_uint(&c, "DF147", m->system_id, 8);
    if (!c.failed) {
        gc_bw_bool(&c.w, m->horizontal_shift);
        gc_bw_bool(&c.w, m->vertical_shift);
    }
    put(&c, &DF192, m->origin_lat_deg);
    put(&c, &DF193, m->origin_lon_deg);
    put(&c, &DF194, m->spacing_lat_deg);
    put(&c, &DF195, m->spacing_lon_deg);
    put(&c, &DF196, m->mean_dlat_arcsec);
    put(&c, &DF197, m->mean_dlon_arcsec);
    put(&c, &DF198, m->mean_dh_m);
    for (int k = 0; k < GC_POINTS_GRILLE; k++) {
        put(&c, &DF199, m->points[k].dlat_arcsec);
        put(&c, &DF200, m->points[k].dlon_arcsec);
        put(&c, &DF201, m->points[k].dh_m);
    }
    put_uint(&c, "DF212", m->hor_interp, 2);
    put_uint(&c, "DF213", m->ver_interp, 2);
    put_uint(&c, "DF216", m->hor_quality, 3);
    put_uint(&c, "DF217", m->ver_quality, 3);
    if (!c.failed) gc_bw_u(&c.w, m->mjd, 16);
    return enc_finish(&c, out_len, err);
}

int gc_decode_1023(const uint8_t *p, size_t len, gc_residuals1023 *out, gc_transfo_error *err)
{
    DEC_BEGIN(GC_MSG_RESIDUS_ELLIPSOIDAUX);
    gc_residuals1023 m;
    memset(&m, 0, sizeof m);
    m.system_id = (uint8_t)get_uint(&d, 8);
    m.horizontal_shift = get_uint(&d, 1) == 1;
    m.vertical_shift = get_uint(&d, 1) == 1;
    m.origin_lat_deg = get(&d, &DF192);
    m.origin_lon_deg = get(&d, &DF193);
    m.spacing_lat_deg = get(&d, &DF194);
    m.spacing_lon_deg = get(&d, &DF195);
    m.mean_dlat_arcsec = get(&d, &DF196);
    m.mean_dlon_arcsec = get(&d, &DF197);
    m.mean_dh_m = get(&d, &DF198);
    for (int k = 0; k < GC_POINTS_GRILLE; k++) {
        m.points[k].dlat_arcsec = get(&d, &DF199);
        m.points[k].dlon_arcsec = get(&d, &DF200);
        m.points[k].dh_m = get(&d, &DF201);
    }
    m.hor_interp = (uint8_t)get_uint(&d, 2);
    m.ver_interp = (uint8_t)get_uint(&d, 2);
    m.hor_quality = (uint8_t)get_uint(&d, 3);
    m.ver_quality = (uint8_t)get_uint(&d, 3);
    m.mjd = (uint16_t)get_uint(&d, 16);
    int rc = dec_finish(&d, err);
    if (rc == GC_OK) *out = m;
    return rc;
}

int gc_encode_1025(const gc_projection1025 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err)
{
    ENC_BEGIN(m);
    gc_bw_u(&c.w, GC_MSG_PROJECTION, 12);
    put_uint(&c, "DF147", m->system_id, 8);
    put_uint(&c, "DF170", m->projection_type, 6);
    put(&c, &DF171, m->lat_origin_deg);
    put(&c, &DF172, m->lon_origin_deg);
    put(&c, &DF173, m->scale_ppm);
    put(&c, &DF174, m->false_easting_m);
    put(&c, &DF175, m->false_northing_m);
    return enc_finish(&c, out_len, err);
}

int gc_decode_1025(const uint8_t *p, size_t len, gc_projection1025 *out, gc_transfo_error *err)
{
    DEC_BEGIN(GC_MSG_PROJECTION);
    gc_projection1025 m;
    memset(&m, 0, sizeof m);
    m.system_id = (uint8_t)get_uint(&d, 8);
    m.projection_type = (uint8_t)get_uint(&d, 6);
    m.lat_origin_deg = get(&d, &DF171);
    m.lon_origin_deg = get(&d, &DF172);
    m.scale_ppm = get(&d, &DF173);
    m.false_easting_m = get(&d, &DF174);
    m.false_northing_m = get(&d, &DF175);
    int rc = dec_finish(&d, err);
    if (rc == GC_OK) *out = m;
    return rc;
}

int gc_encode_1026(const gc_lcc2sp1026 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err)
{
    ENC_BEGIN(m);
    gc_bw_u(&c.w, GC_MSG_PROJECTION_LCC2SP, 12);
    put_uint(&c, "DF147", m->system_id, 8);
    put_uint(&c, "DF170", m->projection_type, 6);
    put(&c, &DF176, m->lat_false_origin_deg);
    put(&c, &DF177, m->lon_false_origin_deg);
    put(&c, &DF178, m->lat_sp1_deg);
    put(&c, &DF179, m->lat_sp2_deg);
    put(&c, &DF180, m->easting_false_origin_m);
    put(&c, &DF181, m->northing_false_origin_m);
    return enc_finish(&c, out_len, err);
}

int gc_decode_1026(const uint8_t *p, size_t len, gc_lcc2sp1026 *out, gc_transfo_error *err)
{
    DEC_BEGIN(GC_MSG_PROJECTION_LCC2SP);
    gc_lcc2sp1026 m;
    memset(&m, 0, sizeof m);
    m.system_id = (uint8_t)get_uint(&d, 8);
    m.projection_type = (uint8_t)get_uint(&d, 6);
    m.lat_false_origin_deg = get(&d, &DF176);
    m.lon_false_origin_deg = get(&d, &DF177);
    m.lat_sp1_deg = get(&d, &DF178);
    m.lat_sp2_deg = get(&d, &DF179);
    m.easting_false_origin_m = get(&d, &DF180);
    m.northing_false_origin_m = get(&d, &DF181);
    int rc = dec_finish(&d, err);
    if (rc == GC_OK) *out = m;
    return rc;
}

int gc_encode_1027(const gc_oblique_mercator1027 *m, uint8_t *out, size_t cap,
                   size_t *out_len, gc_transfo_error *err)
{
    ENC_BEGIN(m);
    gc_bw_u(&c.w, GC_MSG_PROJECTION_OM, 12);
    put_uint(&c, "DF147", m->system_id, 8);
    put_uint(&c, "DF170", m->projection_type, 6);
    if (!c.failed) gc_bw_bool(&c.w, m->rectification);
    put(&c, &DF183, m->lat_center_deg);
    put(&c, &DF184, m->lon_center_deg);
    put(&c, &DF185, m->azimuth_deg);
    put(&c, &DF186, m->diff_arsg_deg);
    put(&c, &DF187, m->scale_ppm);
    put(&c, &DF188, m->easting_center_m);
    put(&c, &DF189, m->northing_center_m);
    return enc_finish(&c, out_len, err);
}

int gc_decode_1027(const uint8_t *p, size_t len, gc_oblique_mercator1027 *out,
                   gc_transfo_error *err)
{
    DEC_BEGIN(GC_MSG_PROJECTION_OM);
    gc_oblique_mercator1027 m;
    memset(&m, 0, sizeof m);
    m.system_id = (uint8_t)get_uint(&d, 8);
    m.projection_type = (uint8_t)get_uint(&d, 6);
    m.rectification = get_uint(&d, 1) == 1;
    m.lat_center_deg = get(&d, &DF183);
    m.lon_center_deg = get(&d, &DF184);
    m.azimuth_deg = get(&d, &DF185);
    m.diff_arsg_deg = get(&d, &DF186);
    m.scale_ppm = get(&d, &DF187);
    m.easting_center_m = get(&d, &DF188);
    m.northing_center_m = get(&d, &DF189);
    int rc = dec_finish(&d, err);
    if (rc == GC_OK) *out = m;
    return rc;
}

int gc_decode_transfo(const uint8_t *p, size_t len, gc_transfo_message *out,
                      gc_transfo_error *err)
{
    if (!out || (!p && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, p, len);
    uint64_t t;
    if (!gc_br_u(&r, 12, &t)) {
        if (err) {
            memset(err, 0, sizeof *err);
            err->kind = GC_TRANSFO_TRONQUE;
        }
        return GC_ERR_DOMAIN;
    }
    switch ((uint16_t)t) {
    case GC_MSG_HELMERT:
        out->kind = GC_TRANSFO_HELMERT;
        return gc_decode_1021(p, len, &out->u.helmert, err);
    case GC_MSG_RESIDUS_ELLIPSOIDAUX:
        out->kind = GC_TRANSFO_RESIDUALS;
        return gc_decode_1023(p, len, &out->u.residuals, err);
    case GC_MSG_PROJECTION:
        out->kind = GC_TRANSFO_PROJECTION;
        return gc_decode_1025(p, len, &out->u.projection, err);
    case GC_MSG_PROJECTION_LCC2SP:
        out->kind = GC_TRANSFO_LCC2SP;
        return gc_decode_1026(p, len, &out->u.lcc2sp, err);
    case GC_MSG_PROJECTION_OM:
        out->kind = GC_TRANSFO_OBLIQUE_MERCATOR;
        return gc_decode_1027(p, len, &out->u.oblique_mercator, err);
    default:
        if (err) {
            memset(err, 0, sizeof *err);
            err->kind = GC_TRANSFO_MAUVAIS_TYPE;
            err->msg_type = (uint16_t)t;
        }
        return GC_ERR_DOMAIN;
    }
}
