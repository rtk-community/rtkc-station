/* Fichiers de post-traitement (lecture, ANTEX, fournisseur précis) : port de
 * crates/gnss-engine/src/products.rs. L'écriture est dans ge_products_write.c. */
#include "gnss_engine/ge_products.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ge_products_int.h"
#include "ge_rsx.h"
#include "gnss_codec/gc_rs.h"

/* ---- Outils communs ------------------------------------------------------------------------- */
bool ge_grow(void **p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return true;
    size_t nc = *cap ? *cap : 4, bytes;
    while (nc < need)
        if (ckd_mul(&nc, nc, (size_t)2)) return false;
    if (ckd_mul(&bytes, nc, elem)) return false;
    void *q = realloc(*p, bytes);
    if (!q) return false;
    *p = q;
    *cap = nc;
    return true;
}

void ge_string_free(ge_string *s)
{
    if (!s) return;
    free(s->s);
    s->s = nullptr;
    s->len = 0;
}

bool ge_str_set(ge_string *dst, ge_sv v)
{
    char *p = nullptr;
    if (v.n) {
        p = malloc(v.n + 1);
        if (!p) return false;
        memcpy(p, v.p, v.n);
        p[v.n] = 0;
    }
    free(dst->s);
    dst->s = p;
    dst->len = v.n;
    return true;
}

ge_sv ge_str_sv(const ge_string *s) { return (ge_sv){s->s, s->len}; }

static bool set_err(ge_string *err, const char *msg)
{
    if (!err) return true;
    ge_ds d = {0};
    ge_ds_cat(&d, "format non reconnu : ");
    ge_ds_cat(&d, msg);
    if (d.oom) return false;
    err->s = d.s;
    err->len = d.len;
    return true;
}

/* `parse_f` : trim, D/d -> E, f64::from_str. */
bool ge_parse_f(ge_sv s, double *out)
{
    ge_sv t = ge_sv_trim(s);
    if (t.n == 0) return false;
    char stack[128];
    char *b = t.n <= sizeof stack ? stack : malloc(t.n);
    if (!b) return false;
    for (size_t i = 0; i < t.n; i++) b[i] = (t.p[i] == 'D' || t.p[i] == 'd') ? 'E' : t.p[i];
    bool ok = gc_parse_f64(b, t.n, out);
    if (b != stack) free(b);
    return ok;
}

static bool parse_i64(ge_sv s, int64_t *v) { return ge_parse_int(ge_sv_trim(s), INT64_MIN, INT64_MAX, v); }
static uint32_t parse_u32_or0(ge_sv s)
{
    uint64_t v;
    return ge_parse_uint(ge_sv_trim(s), UINT32_MAX, &v) ? (uint32_t)v : 0;
}

int8_t ge_f64_as_i8(double x)
{
    if (isnan(x)) return 0;
    if (x <= -128.0) return -128;
    if (x >= 127.0) return 127;
    return (int8_t)x;
}

ge_epoch ge_epoch_from_fields(int64_t y, uint32_t m, uint32_t d, uint32_t h, uint32_t mi, double s, ge_time_sys sys)
{
    switch (sys) {
    case GE_TIMESYS_GPS: return ge_epoch_from_gps_civil(y, m, d, h, mi, s);
    case GE_TIMESYS_UTC: return ge_epoch_from_utc(y, m, d, h, mi, s);
    default: {
        int64_t days = ge_days_from_civil(y, m, d);
        int64_t sec = gc_wrap_add(gc_wrap_add(gc_wrap_mul(days, 86400), gc_wrap_mul((int64_t)h, 3600)),
                                  gc_wrap_mul((int64_t)mi, 60));
        sec = gc_wrap_add(gc_wrap_sub(sec, GE_GPS_EPOCH_UNIX), GE_BDT_GPS_OFFSET_S);
        return ge_epoch_add_secs(ge_epoch_new(sec, 0.0), s);
    }
    }
}

static bool sat_parse(ge_sv s, gc_sat *out) { return gc_sat_parse(s.p, s.n, out) == GC_OK; }
static bool sat_eq(gc_sat a, gc_sat b) { return a.sys == b.sys && a.prn == b.prn; }

/* ---- RINEX observations ----------------------------------------------------------------------- */
void ge_rinex_obs_header_free(ge_rinex_obs_header *h)
{
    if (!h) return;
    ge_string_free(&h->marker);
    ge_string_free(&h->receiver_type);
    ge_string_free(&h->antenna_type);
    ge_string_free(&h->antenna_serial);
    ge_string_free(&h->program);
    ge_string_free(&h->agency);
    for (size_t i = 0; i < h->n_obs_types; i++) {
        for (size_t k = 0; k < h->obs_types[i].n; k++) ge_string_free(&h->obs_types[i].types[k]);
        free(h->obs_types[i].types);
    }
    free(h->obs_types);
    free(h->glo_channels);
    memset(h, 0, sizeof *h);
}

void ge_rinex_obs_free(ge_rinex_obs *r)
{
    if (!r) return;
    ge_rinex_obs_header_free(&r->header);
    for (size_t i = 0; i < r->n_epochs; i++) ge_epoch_obs_free(&r->epochs[i]);
    free(r->epochs);
    memset(r, 0, sizeof *r);
}

const ge_obs_types *ge_rinex_obs_types(const ge_rinex_obs_header *h, gc_constellation sys)
{
    if (!h) return nullptr;
    for (size_t i = 0; i < h->n_obs_types; i++)
        if (h->obs_types[i].sys == sys) return &h->obs_types[i];
    return nullptr;
}

static ge_obs_types *types_entry(ge_rinex_obs_header *h, gc_constellation sys)
{
    for (size_t i = 0; i < h->n_obs_types; i++)
        if (h->obs_types[i].sys == sys) return &h->obs_types[i];
    if (!ge_grow((void **)&h->obs_types, &h->cap_obs_types, h->n_obs_types + 1, sizeof *h->obs_types)) return nullptr;
    ge_obs_types *e = &h->obs_types[h->n_obs_types++];
    memset(e, 0, sizeof *e);
    e->sys = sys;
    return e;
}

static bool types_push(ge_obs_types *e, ge_sv t)
{
    if (!ge_grow((void **)&e->types, &e->cap, e->n + 1, sizeof *e->types)) return false;
    ge_string s = {0};
    if (!ge_str_set(&s, t)) return false;
    e->types[e->n++] = s;
    return true;
}

int ge_rinex_obs_header_add_sys(ge_rinex_obs_header *h, gc_constellation sys)
{
    if (!h) return GC_ERR_NULL;
    return types_entry(h, sys) ? GC_OK : GC_ERR_NOMEM;
}

int ge_rinex_obs_header_add_type(ge_rinex_obs_header *h, gc_constellation sys, const char *t, size_t n)
{
    if (!h || (n && !t)) return GC_ERR_NULL;
    ge_obs_types *e = types_entry(h, sys);
    if (!e || !types_push(e, (ge_sv){t, n})) return GC_ERR_NOMEM;
    return GC_OK;
}

int ge_rinex_obs_header_set_glo(ge_rinex_obs_header *h, gc_sat sat, int8_t k)
{
    if (!h) return GC_ERR_NULL;
    for (size_t i = 0; i < h->n_glo_channels; i++)
        if (sat_eq(h->glo_channels[i].sat, sat)) {
            h->glo_channels[i].channel = k;
            return GC_OK;
        }
    if (!ge_grow((void **)&h->glo_channels, &h->cap_glo_channels, h->n_glo_channels + 1, sizeof *h->glo_channels))
        return GC_ERR_NOMEM;
    h->glo_channels[h->n_glo_channels++] = (ge_glo_channel){sat, k};
    return GC_OK;
}

int ge_rinex_obs_header_clone(ge_rinex_obs_header *dst, const ge_rinex_obs_header *src)
{
    if (!dst || !src) return GC_ERR_NULL;
    ge_rinex_obs_header h;
    memset(&h, 0, sizeof h);
    h.version = src->version;
    h.has_approx_xyz = src->has_approx_xyz;
    memcpy(h.approx_xyz, src->approx_xyz, sizeof h.approx_xyz);
    memcpy(h.antenna_delta_hen, src->antenna_delta_hen, sizeof h.antenna_delta_hen);
    h.has_interval = src->has_interval;
    h.interval = src->interval;
    bool ok = ge_str_set(&h.marker, ge_str_sv(&src->marker)) && ge_str_set(&h.receiver_type, ge_str_sv(&src->receiver_type)) &&
              ge_str_set(&h.antenna_type, ge_str_sv(&src->antenna_type)) &&
              ge_str_set(&h.antenna_serial, ge_str_sv(&src->antenna_serial)) &&
              ge_str_set(&h.program, ge_str_sv(&src->program)) && ge_str_set(&h.agency, ge_str_sv(&src->agency));
    for (size_t i = 0; ok && i < src->n_obs_types; i++) {
        ge_obs_types *e = types_entry(&h, src->obs_types[i].sys);
        ok = e != nullptr;
        for (size_t k = 0; ok && k < src->obs_types[i].n; k++) ok = types_push(e, ge_str_sv(&src->obs_types[i].types[k]));
    }
    for (size_t i = 0; ok && i < src->n_glo_channels; i++)
        ok = ge_rinex_obs_header_set_glo(&h, src->glo_channels[i].sat, src->glo_channels[i].channel) == GC_OK;
    if (!ok) {
        ge_rinex_obs_header_free(&h);
        return GC_ERR_NOMEM;
    }
    *dst = h;
    return GC_OK;
}

static bool parse_3(ge_sv line, size_t w, double v[3])
{
    double t[3];
    size_t n = 0;
    for (size_t i = 0; i < 3; i++) {
        double x;
        if (ge_parse_f(ge_field(line, i * w, w), &x)) t[n++] = x;
    }
    if (n != 3) return false;
    memcpy(v, t, sizeof t);
    return true;
}

static int cmp_signal_obs(const void *a, const void *b)
{
    return gc_signal_cmp(((const ge_obs_signal *)a)->sig, ((const ge_obs_signal *)b)->sig);
}

int ge_parse_rinex_obs(const char *text, size_t n, ge_rinex_obs *out, ge_string *err)
{
    if (!out || (n && !text)) return GC_ERR_NULL;
    if (err) *err = (ge_string){0};
    ge_rinex_obs r;
    memset(&r, 0, sizeof r);
    ge_rinex_obs_header *h = &r.header;
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    bool has_cur = false;
    gc_constellation cur_sys = GC_GPS;
    int rc = GC_ERR_NOMEM;
    while (ge_lines_next(&it, &line)) {
        ge_sv label = ge_sv_trim(ge_field(line, 60, 20));
        if (ge_sv_eq(label, "RINEX VERSION / TYPE")) {
            double v;
            h->version = ge_parse_f(ge_field(line, 0, 9), &v) ? v : 0.0;
            if (!ge_sv_eq(ge_field(line, 20, 1), "O")) {
                rc = set_err(err, "pas un RINEX d'observations") ? GC_ERR_DOMAIN : GC_ERR_NOMEM;
                goto fail;
            }
            if (h->version < 3.0) {
                ge_ds d = {0};
                ge_ds_cat(&d, "RINEX ");
                ge_ds_disp(&d, h->version);
                ge_ds_cat(&d, " : seule la version 3 est lue");
                bool ok = !d.oom && set_err(err, d.s);
                ge_ds_free(&d);
                rc = ok ? GC_ERR_DOMAIN : GC_ERR_NOMEM;
                goto fail;
            }
        } else if (ge_sv_eq(label, "MARKER NAME")) {
            if (!ge_str_set(&h->marker, ge_sv_trim(ge_field(line, 0, 60)))) goto fail;
        } else if (ge_sv_eq(label, "REC # / TYPE / VERS")) {
            if (!ge_str_set(&h->receiver_type, ge_sv_trim(ge_field(line, 20, 20)))) goto fail;
        } else if (ge_sv_eq(label, "ANT # / TYPE")) {
            if (!ge_str_set(&h->antenna_serial, ge_sv_trim(ge_field(line, 0, 20)))) goto fail;
            if (!ge_str_set(&h->antenna_type, ge_sv_trim(ge_field(line, 20, 20)))) goto fail;
        } else if (ge_sv_eq(label, "APPROX POSITION XYZ")) {
            if (parse_3(line, 14, h->approx_xyz)) h->has_approx_xyz = true;
        } else if (ge_sv_eq(label, "ANTENNA: DELTA H/E/N")) {
            (void)parse_3(line, 14, h->antenna_delta_hen);
        } else if (ge_sv_eq(label, "INTERVAL")) {
            h->has_interval = ge_parse_f(ge_field(line, 0, 10), &h->interval);
        } else if (ge_sv_eq(label, "SYS / # / OBS TYPES")) {
            ge_sv sc = ge_field(line, 0, 1);
            if (!ge_sv_eq(sc, " ")) {
                uint32_t cp;
                has_cur = ge_sv_first_char(sc, &cp, nullptr) && gc_sys_from_letter(cp, &cur_sys) == GC_OK;
                if (has_cur && !types_entry(h, cur_sys)) goto fail;
            }
            if (has_cur) {
                ge_obs_types *e = types_entry(h, cur_sys);
                if (!e) goto fail;
                for (size_t i = 0; i < 13; i++) {
                    ge_sv t = ge_sv_trim(ge_field(line, 7 + i * 4, 3));
                    if (t.n && !types_push(e, t)) goto fail;
                }
            }
        } else if (ge_sv_eq(label, "GLONASS SLOT / FRQ #")) {
            for (size_t i = 4; i + 6 <= 60; i += 7) {
                ge_sv s = ge_sv_trim(ge_field(line, i, 3));
                ge_sv k = ge_sv_trim(ge_field(line, i + 4, 2));
                gc_sat sat;
                int64_t kv;
                if (sat_parse(s, &sat) && ge_parse_int(k, -128, 127, &kv))
                    if (ge_rinex_obs_header_set_glo(h, sat, (int8_t)kv) != GC_OK) goto fail;
            }
        } else if (ge_sv_eq(label, "END OF HEADER")) {
            break;
        }
    }
    while (ge_lines_next(&it, &line)) {
        if (!ge_sv_starts_with(line, ">")) continue;
        int64_t y = 0;
        (void)parse_i64(ge_field(line, 2, 4), &y);
        uint32_t mo = parse_u32_or0(ge_field(line, 7, 2)), d = parse_u32_or0(ge_field(line, 10, 2));
        uint32_t hh = parse_u32_or0(ge_field(line, 13, 2)), mi = parse_u32_or0(ge_field(line, 16, 2));
        double s;
        if (!ge_parse_f(ge_field(line, 18, 11), &s)) s = 0.0;
        uint32_t flag = parse_u32_or0(ge_field(line, 31, 1));
        uint64_t nsat = 0;
        if (!ge_parse_uint(ge_sv_trim(ge_field(line, 32, 3)), UINT64_MAX, &nsat)) nsat = 0;
        ge_epoch t = ge_epoch_from_fields(y, mo, d, hh, mi, s, GE_TIMESYS_GPS);
        if (flag > 1) {
            ge_sv skip;
            for (uint64_t k = 0; k < nsat && ge_lines_next(&it, &skip); k++) {
            }
            continue;
        }
        ge_epoch_obs e;
        memset(&e, 0, sizeof e);
        e.t = t;
        for (uint64_t k = 0; k < nsat; k++) {
            ge_sv l;
            if (!ge_lines_next(&it, &l)) break;
            gc_sat sat;
            if (!sat_parse(ge_field(l, 0, 3), &sat)) continue;
            const ge_obs_types *types = ge_rinex_obs_types(h, sat.sys);
            if (!types) continue;
            ge_sat_obs so;
            memset(&so, 0, sizeof so);
            so.sat = sat;
            for (size_t i = 0; i < h->n_glo_channels; i++)
                if (sat_eq(h->glo_channels[i].sat, sat)) {
                    so.has_glo_channel = true;
                    so.glo_channel = h->glo_channels[i].channel;
                }
            for (size_t i = 0; i < types->n; i++) {
                ge_sv ty = ge_str_sv(&types->types[i]);
                double v;
                if (!ge_parse_f(ge_field(l, 3 + i * 16, 14), &v)) continue;
                ge_sv lli = ge_sv_trim(ge_field(l, 3 + i * 16 + 14, 1));
                ge_sv rest;
                gc_signal sig;
                if (!ge_sv_get_from(ty, 1, &rest) || gc_signal_parse(rest.p, rest.n, &sig) != GC_OK) continue;
                ge_obs_signal *x = nullptr;
                for (size_t q = 0; q < so.n_signals; q++)
                    if (gc_signal_eq(so.signals[q].sig, sig)) x = &so.signals[q];
                if (!x) {
                    ge_obs_signal z;
                    memset(&z, 0, sizeof z);
                    z.sig = sig;
                    if (ge_sat_obs_push(&so, &z) != GC_OK) {
                        ge_sat_obs_free(&so);
                        ge_epoch_obs_free(&e);
                        goto fail;
                    }
                    x = &so.signals[so.n_signals - 1];
                }
                switch (ty.p[0]) {
                case 'C':
                    x->has_code = true;
                    x->code = v;
                    break;
                case 'L': {
                    x->has_phase = true;
                    x->phase = v;
                    uint64_t f;
                    if (ge_parse_uint(lli, 255, &f)) {
                        x->slip |= (f & 1) != 0;
                        x->half_cycle |= (f & 2) != 0;
                    }
                    break;
                }
                case 'D':
                    x->has_doppler = true;
                    x->doppler = v;
                    break;
                case 'S':
                    x->has_cnr = true;
                    x->cnr = v;
                    break;
                default: break;
                }
            }
            /* BTreeMap : signaux triés (clés distinctes). */
            if (so.n_signals > 1) qsort(so.signals, so.n_signals, sizeof *so.signals, cmp_signal_obs);
            int prc = ge_epoch_obs_push(&e, &so);
            ge_sat_obs_free(&so);
            if (prc != GC_OK) {
                ge_epoch_obs_free(&e);
                goto fail;
            }
        }
        if (!ge_grow((void **)&r.epochs, &r.cap_epochs, r.n_epochs + 1, sizeof *r.epochs)) {
            ge_epoch_obs_free(&e);
            goto fail;
        }
        r.epochs[r.n_epochs++] = e;
    }
    *out = r;
    return GC_OK;
fail:
    ge_rinex_obs_free(&r);
    return rc;
}

/* ---- RINEX navigation ------------------------------------------------------------------------ */
static uint8_t ura_index_from_m(double m)
{
    static const double URA[15] = {2.4,   3.4,   4.85,  6.85,   9.65,   13.65,  24.0,  48.0,
                                   96.0, 192.0, 384.0, 768.0, 1536.0, 3072.0, 6144.0};
    for (int i = 0; i < 15; i++)
        if (m <= URA[i] + 1e-9) return (uint8_t)i;
    return 15;
}

typedef struct {
    ge_sv *v;
    size_t n, cap;
} svvec;

int ge_parse_rinex_nav(const char *text, size_t n, ge_nav_store *nav, size_t *n_added, ge_string *err)
{
    if (!nav || !n_added || (n && !text)) return GC_ERR_NULL;
    if (err) *err = (ge_string){0};
    *n_added = 0;
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    while (ge_lines_next(&it, &line)) {
        ge_sv label = ge_sv_trim(ge_field(line, 60, 20));
        if (ge_sv_eq(label, "RINEX VERSION / TYPE")) {
            double version;
            if (!ge_parse_f(ge_field(line, 0, 9), &version)) version = 0.0;
            if (!ge_sv_eq(ge_field(line, 20, 1), "N"))
                return set_err(err, "pas un RINEX de navigation") ? GC_ERR_DOMAIN : GC_ERR_NOMEM;
            if (version < 3.0)
                return set_err(err, "RINEX nav : seule la version 3 est lue") ? GC_ERR_DOMAIN : GC_ERR_NOMEM;
        }
        if (ge_sv_eq(label, "END OF HEADER")) break;
    }
    nav->retention_s = INFINITY;
    svvec lines = {0};
    while (ge_lines_next(&it, &line)) {
        if (!ge_grow((void **)&lines.v, &lines.cap, lines.n + 1, sizeof *lines.v)) {
            free(lines.v);
            return GC_ERR_NOMEM;
        }
        lines.v[lines.n++] = line;
    }
    size_t i = 0, added = 0;
    bool has_rt = false;
    ge_sv rt = {nullptr, 0};
    while (i < lines.n) {
        ge_sv l = lines.v[i];
        if (ge_sv_starts_with(l, ">")) {
            ge_ws_iter w = ge_ws((ge_sv){l.p + 1, l.n - 1});
            ge_sv kind = {nullptr, 0}, tok;
            if (!ge_ws_next(&w, &kind)) kind = (ge_sv){l.p, 0};
            (void)ge_ws_next(&w, &tok);
            has_rt = ge_ws_next(&w, &rt);
            i++;
            if (!ge_sv_eq(kind, "EPH")) {
                while (i < lines.n && !ge_sv_starts_with(lines.v[i], ">")) i++;
                has_rt = false;
            }
            continue;
        }
        gc_sat sat;
        if (!sat_parse(ge_field(l, 0, 3), &sat)) {
            i++;
            continue;
        }
        int64_t y = 0;
        (void)parse_i64(ge_field(l, 4, 4), &y);
        uint32_t mo = parse_u32_or0(ge_field(l, 9, 2)), d = parse_u32_or0(ge_field(l, 12, 2));
        uint32_t hh = parse_u32_or0(ge_field(l, 15, 2)), mi = parse_u32_or0(ge_field(l, 18, 2));
        double s, c[3];
        if (!ge_parse_f(ge_field(l, 21, 2), &s)) s = 0.0;
        for (size_t k = 0; k < 3; k++)
            if (!ge_parse_f(ge_field(l, 23 + k * 19, 19), &c[k])) c[k] = 0.0;
        /* GLONASS et SBAS : trois lignes de suite ; les autres, sept. */
        size_t n_lines = (sat.sys == GC_GLONASS || sat.sys == GC_SBAS) ? 3 : 7;
        double v[28];
        size_t nv = 0;
        for (size_t k = 1; k <= n_lines; k++) {
            if (i + k >= lines.n) break;
            for (size_t f = 0; f < 4; f++) {
                double x;
                v[nv++] = ge_parse_f(ge_field(lines.v[i + k], 4 + f * 19, 19), &x) ? x : 0.0;
            }
        }
        i += n_lines + 1;
        /* SBAS : pas d'éphéméride képlérienne, l'enregistrement est sauté. */
        if (nv < n_lines * 4 || sat.sys == GC_SBAS) continue;
        ge_ephemeris eph;
        memset(&eph, 0, sizeof eph);
        if (sat.sys == GC_GLONASS) {
            ge_epoch toc = ge_epoch_from_fields(y, mo, d, hh, mi, s, GE_TIMESYS_UTC);
            uint32_t tb_min = gc_f64_as_u32(round(ge_epoch_to_glonass_tod(toc, nullptr) / 60.0));
            eph.glonass = true;
            ge_glo_eph *g = &eph.g;
            g->sat = sat;
            g->channel = ge_f64_as_i8(v[7]);
            g->iode = (tb_min / 15) & 0x7f;
            g->toe = toc;
            double pos[3] = {v[0] * 1e3, v[4] * 1e3, v[8] * 1e3}, vel[3] = {v[1] * 1e3, v[5] * 1e3, v[9] * 1e3},
                   acc[3] = {v[2] * 1e3, v[6] * 1e3, v[10] * 1e3};
            memcpy(g->pos, pos, sizeof pos);
            memcpy(g->vel, vel, sizeof vel);
            memcpy(g->acc, acc, sizeof acc);
            g->taun = -c[0];
            g->gamn = c[1];
            g->dtaun = 0.0;
            g->age_days = gc_f64_as_u32(v[11]);
            g->healthy = v[3] == 0.0;
        } else {
            ge_kepler_eph *k = &eph.k;
            ge_epoch toe, toc;
            ge_eph_source source;
            int64_t wk = gc_f64_as_i64(v[18]);
            switch (sat.sys) {
            case GC_BEIDOU:
                toc = ge_epoch_from_fields(y, mo, d, hh, mi, s, GE_TIMESYS_BDT);
                toe = ge_epoch_from_bdt(wk, v[8]);
                source = GE_SRC_BDS_D1D2;
                break;
            case GC_GALILEO:
                toc = ge_epoch_from_fields(y, mo, d, hh, mi, s, GE_TIMESYS_GPS);
                toe = ge_epoch_from_gps(wk, v[8]);
                source = GE_SRC_GAL_INAV;
                break;
            case GC_QZSS:
                toc = ge_epoch_from_fields(y, mo, d, hh, mi, s, GE_TIMESYS_GPS);
                toe = ge_epoch_from_gps(wk, v[8]);
                source = GE_SRC_QZSS_LNAV;
                break;
            default:
                toc = ge_epoch_from_fields(y, mo, d, hh, mi, s, GE_TIMESYS_GPS);
                toe = ge_epoch_from_gps(wk, v[8]);
                source = GE_SRC_GPS_LNAV;
                break;
            }
            uint8_t ura;
            double tgd[2];
            uint32_t health = gc_f64_as_u32(v[21]);
            if (sat.sys == GC_GALILEO) {
                double sm = v[20];
                if (sm < 0.0)
                    ura = 255;
                else if (sm < 0.5)
                    ura = gc_f64_as_u8(round(sm / 0.01));
                else if (sm < 1.0)
                    ura = (uint8_t)(50 + gc_f64_as_u8(round((sm - 0.5) / 0.02)));
                else if (sm < 2.0)
                    ura = (uint8_t)(75 + gc_f64_as_u8(round((sm - 1.0) / 0.04)));
                else {
                    uint8_t q = gc_f64_as_u8(round((sm - 2.0) / 0.16));
                    ura = (uint8_t)(100 + (q < 25 ? q : 25));
                }
                tgd[0] = v[22];
                tgd[1] = v[23];
            } else if (sat.sys == GC_BEIDOU) {
                ura = ura_index_from_m(v[20]);
                tgd[0] = v[22];
                tgd[1] = v[23];
            } else {
                ura = ura_index_from_m(v[20]);
                tgd[0] = v[22];
                tgd[1] = 0.0;
            }
            if (sat.sys == GC_GALILEO) {
                uint32_t ds = gc_f64_as_u32(v[17]);
                if ((has_rt && ge_sv_eq(rt, "FNAV")) || ((ds & (1u << 8)) != 0 && (ds & (1u << 9)) == 0))
                    source = GE_SRC_GAL_FNAV;
            }
            has_rt = false;
            k->sat = sat;
            k->source = source;
            k->iode = gc_f64_as_u32(v[0]);
            k->iodc = (sat.sys == GC_GPS || sat.sys == GC_QZSS) ? gc_f64_as_u32(v[23])
                      : sat.sys == GC_BEIDOU                    ? gc_f64_as_u32(v[25])
                                                                : gc_f64_as_u32(v[0]);
            k->toe = toe;
            k->toc = toc;
            k->sqrt_a = v[7];
            k->e = v[5];
            k->i0 = v[12];
            k->omega0 = v[10];
            k->omega = v[14];
            k->m0 = v[3];
            k->delta_n = v[2];
            k->omega_dot = v[15];
            k->idot = v[16];
            k->cuc = v[4];
            k->cus = v[6];
            k->crc = v[13];
            k->crs = v[1];
            k->cic = v[9];
            k->cis = v[11];
            k->af0 = c[0];
            k->af1 = c[1];
            k->af2 = c[2];
            k->tgd[0] = tgd[0];
            k->tgd[1] = tgd[1];
            k->ura_index = ura;
            k->health = health;
            k->health_rinex = sat.sys == GC_GALILEO;
            k->healthy = health == 0;
        }
        bool ok;
        if (ge_nav_store_insert(nav, &eph, &ok) != GC_OK) {
            free(lines.v);
            return GC_ERR_NOMEM;
        }
        if (ok) added++;
    }
    free(lines.v);
    *n_added = added;
    return GC_OK;
}

/* ---- SP3 ------------------------------------------------------------------------------------------- */
void ge_sp3_free(ge_sp3 *s)
{
    if (!s) return;
    ge_string_free(&s->agency);
    ge_string_free(&s->coord_sys);
    ge_string_free(&s->time_sys);
    for (size_t i = 0; i < s->n_sats; i++) free(s->sats[i].v);
    free(s->sats);
    memset(s, 0, sizeof *s);
}

const ge_sp3_series *ge_sp3_series_of(const ge_sp3 *s, gc_sat sat)
{
    if (!s) return nullptr;
    for (size_t i = 0; i < s->n_sats; i++)
        if (sat_eq(s->sats[i].sat, sat)) return &s->sats[i];
    return nullptr;
}

int ge_parse_sp3(const char *text, size_t n, ge_sp3 *out, ge_string *err)
{
    if (!out || (n && !text)) return GC_ERR_NULL;
    if (err) *err = (ge_string){0};
    ge_sp3 sp;
    memset(&sp, 0, sizeof sp);
    ge_time_sys ts = GE_TIMESYS_GPS;
    bool has_cur = false;
    ge_epoch cur = {0, 0.0};
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    for (size_t i = 0; ge_lines_next(&it, &line); i++) {
        if (i == 0) {
            if (!ge_sv_starts_with(line, "#")) {
                ge_sp3_free(&sp);
                return set_err(err, "pas un SP3") ? GC_ERR_DOMAIN : GC_ERR_NOMEM;
            }
            if (!ge_str_set(&sp.coord_sys, ge_sv_trim(ge_field(line, 46, 5))) ||
                !ge_str_set(&sp.agency, ge_sv_trim(ge_field(line, 56, 4))))
                goto nomem;
            continue;
        }
        if (ge_sv_starts_with(line, "##")) {
            if (!ge_parse_f(ge_field(line, 24, 14), &sp.interval)) sp.interval = 900.0;
            continue;
        }
        if (ge_sv_starts_with(line, "%c") && sp.time_sys.len == 0) {
            if (!ge_str_set(&sp.time_sys, ge_sv_trim(ge_field(line, 9, 3)))) goto nomem;
            if (ge_sv_eq(ge_str_sv(&sp.time_sys), "UTC")) ts = GE_TIMESYS_UTC;
            continue;
        }
        if (ge_sv_starts_with(line, "*")) {
            int64_t y = 0;
            (void)parse_i64(ge_field(line, 3, 4), &y);
            uint32_t mo = parse_u32_or0(ge_field(line, 8, 2)), d = parse_u32_or0(ge_field(line, 11, 2));
            uint32_t hh = parse_u32_or0(ge_field(line, 14, 2)), mi = parse_u32_or0(ge_field(line, 17, 2));
            double s;
            if (!ge_parse_f(ge_field(line, 20, 11), &s)) s = 0.0;
            cur = ge_epoch_from_fields(y, mo, d, hh, mi, s, ts);
            has_cur = true;
            continue;
        }
        if (ge_sv_starts_with(line, "P")) {
            if (!has_cur) continue;
            gc_sat sat;
            if (!sat_parse(ge_field(line, 1, 3), &sat)) continue;
            double v[4];
            bool h[4];
            for (size_t k = 0; k < 4; k++) h[k] = ge_parse_f(ge_field(line, 4 + k * 14, 14), &v[k]);
            if (!h[0] || !h[1] || !h[2]) continue;
            if (v[0] == 0.0 && v[1] == 0.0 && v[2] == 0.0) continue;
            ge_sp3_point p = {cur, {v[0] * 1e3, v[1] * 1e3, v[2] * 1e3}, h[3] && v[3] < 999999.0, 0.0};
            if (p.has_clk) p.clk = v[3] * 1e-6;
            ge_sp3_series *se = nullptr;
            for (size_t q = 0; q < sp.n_sats; q++)
                if (sat_eq(sp.sats[q].sat, sat)) se = &sp.sats[q];
            if (!se) {
                if (!ge_grow((void **)&sp.sats, &sp.cap_sats, sp.n_sats + 1, sizeof *sp.sats)) goto nomem;
                se = &sp.sats[sp.n_sats++];
                memset(se, 0, sizeof *se);
                se->sat = sat;
            }
            if (!ge_grow((void **)&se->v, &se->cap, se->n + 1, sizeof *se->v)) goto nomem;
            se->v[se->n++] = p;
        }
    }
    *out = sp;
    return GC_OK;
nomem:
    ge_sp3_free(&sp);
    return GC_ERR_NOMEM;
}

/* ---- Horloges --------------------------------------------------------------------------------- */
void ge_clock_file_free(ge_clock_file *c)
{
    if (!c) return;
    for (size_t i = 0; i < c->n_sats; i++) free(c->sats[i].v);
    free(c->sats);
    memset(c, 0, sizeof *c);
}

const ge_clk_series *ge_clk_series_of(const ge_clock_file *c, gc_sat sat)
{
    if (!c) return nullptr;
    for (size_t i = 0; i < c->n_sats; i++)
        if (sat_eq(c->sats[i].sat, sat)) return &c->sats[i];
    return nullptr;
}

/* `partial_cmp(a, b).unwrap_or(Equal)` sur les époques. */
static int epoch_pcmp(ge_epoch a, ge_epoch b)
{
    int c = ge_epoch_partial_cmp(a, b);
    return c == 2 ? 0 : c;
}

/* Tri fusion stable (comme `sort_by` pour un ordre cohérent). */
static bool stable_sort_clk(ge_clk_point *v, size_t n)
{
    if (n < 2) return true;
    ge_clk_point *tmp = malloc(n * sizeof *tmp);
    if (!tmp) return false;
    for (size_t w = 1; w < n; w *= 2) {
        for (size_t a = 0; a < n; a += 2 * w) {
            size_t m = a + w < n ? a + w : n, b = a + 2 * w < n ? a + 2 * w : n, i = a, j = m, k = a;
            while (i < m && j < b) tmp[k++] = epoch_pcmp(v[j].t, v[i].t) < 0 ? v[j++] : v[i++];
            while (i < m) tmp[k++] = v[i++];
            while (j < b) tmp[k++] = v[j++];
        }
        memcpy(v, tmp, n * sizeof *v);
    }
    free(tmp);
    return true;
}

int ge_parse_clk(const char *text, size_t n, ge_clock_file *out)
{
    if (!out || (n && !text)) return GC_ERR_NULL;
    ge_clock_file f;
    memset(&f, 0, sizeof f);
    bool in_header = true;
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    while (ge_lines_next(&it, &line)) {
        if (in_header) {
            if (ge_sv_eq(ge_sv_trim(ge_field(line, 60, 20)), "END OF HEADER")) in_header = false;
            continue;
        }
        if (!ge_sv_starts_with(line, "AS")) continue;
        ge_sv tok[10];
        size_t nt = 0;
        ge_ws_iter w = ge_ws(line);
        ge_sv t;
        while (nt < 10 && ge_ws_next(&w, &t)) tok[nt++] = t;
        if (nt < 10) continue;
        gc_sat sat;
        if (!sat_parse(tok[1], &sat)) continue;
        int64_t y;
        uint64_t mo, d, hh, mi;
        double s, bias;
        if (!ge_parse_int(tok[2], INT64_MIN, INT64_MAX, &y) || !ge_parse_uint(tok[3], UINT32_MAX, &mo) ||
            !ge_parse_uint(tok[4], UINT32_MAX, &d) || !ge_parse_uint(tok[5], UINT32_MAX, &hh) ||
            !ge_parse_uint(tok[6], UINT32_MAX, &mi) || !ge_parse_f(tok[7], &s))
            continue;
        if (!ge_parse_f(tok[9], &bias)) continue;
        ge_epoch te = ge_epoch_from_fields(y, (uint32_t)mo, (uint32_t)d, (uint32_t)hh, (uint32_t)mi, s, GE_TIMESYS_GPS);
        ge_clk_series *se = nullptr;
        for (size_t q = 0; q < f.n_sats; q++)
            if (sat_eq(f.sats[q].sat, sat)) se = &f.sats[q];
        if (!se) {
            if (!ge_grow((void **)&f.sats, &f.cap_sats, f.n_sats + 1, sizeof *f.sats)) goto nomem;
            se = &f.sats[f.n_sats++];
            memset(se, 0, sizeof *se);
            se->sat = sat;
        }
        if (!ge_grow((void **)&se->v, &se->cap, se->n + 1, sizeof *se->v)) goto nomem;
        se->v[se->n++] = (ge_clk_point){te, bias};
    }
    for (size_t q = 0; q < f.n_sats; q++)
        if (!stable_sort_clk(f.sats[q].v, f.sats[q].n)) goto nomem;
    *out = f;
    return GC_OK;
nomem:
    ge_clock_file_free(&f);
    return GC_ERR_NOMEM;
}

/* ---- SINEX BIAS ------------------------------------------------------------------------------------ */
void ge_bias_file_free(ge_bias_file *b)
{
    if (!b) return;
    for (size_t i = 0; i < b->n; i++) free(b->osb[i].v);
    free(b->osb);
    memset(b, 0, sizeof *b);
}

static bool sinex_epoch(ge_sv s, ge_epoch *out)
{
    ge_sv t = ge_sv_trim(s), p[3];
    size_t np = 0, a = 0;
    for (size_t i = 0; i <= t.n; i++)
        if (i == t.n || t.p[i] == ':') {
            if (np == 3) return false;
            p[np++] = (ge_sv){t.p + a, i - a};
            a = i + 1;
        }
    if (np != 3) return false;
    int64_t y, doy;
    double sod;
    if (!ge_parse_int(p[0], INT64_MIN, INT64_MAX, &y) || !ge_parse_int(p[1], INT64_MIN, INT64_MAX, &doy) ||
        !ge_parse_f64(p[2], &sod))
        return false;
    if (y == 0 && doy == 0) {
        *out = ge_epoch_new(INT64_MAX / 4, 0.0);
        return true;
    }
    int64_t days = gc_wrap_sub(gc_wrap_add(ge_days_from_civil(y, 1, 1), doy), 1);
    *out = ge_epoch_add_secs(ge_epoch_new(gc_wrap_sub(gc_wrap_mul(days, 86400), GE_GPS_EPOCH_UNIX), 0.0), sod);
    return true;
}

int ge_parse_bia(const char *text, size_t n, ge_bias_file *out)
{
    if (!out || (n && !text)) return GC_ERR_NULL;
    ge_bias_file f;
    memset(&f, 0, sizeof f);
    bool in_block = false;
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    while (ge_lines_next(&it, &line)) {
        if (ge_sv_starts_with(line, "+BIAS/SOLUTION")) {
            in_block = true;
            continue;
        }
        if (ge_sv_starts_with(line, "-BIAS/SOLUTION")) {
            in_block = false;
            continue;
        }
        if (!in_block || ge_sv_starts_with(line, "*") || !ge_sv_starts_with(line, " ")) continue;
        if (!ge_sv_eq(ge_sv_trim(ge_field(line, 1, 4)), "OSB")) continue;
        ge_sv prn = ge_sv_trim(ge_field(line, 11, 3));
        if (ge_sv_trim(ge_field(line, 15, 9)).n) continue;
        gc_sat sat;
        if (!sat_parse(prn, &sat)) continue;
        ge_sv obs1 = ge_sv_trim(ge_field(line, 25, 4));
        bool is_phase = ge_sv_starts_with(obs1, "L");
        if (!(ge_sv_starts_with(obs1, "C") || is_phase)) continue;
        gc_signal sig;
        if (gc_signal_parse(obs1.p, obs1.n, &sig) != GC_OK) continue;
        ge_epoch st, en;
        if (!sinex_epoch(ge_field(line, 35, 14), &st) || !sinex_epoch(ge_field(line, 50, 14), &en)) continue;
        ge_sv unit = ge_sv_trim(ge_field(line, 65, 4));
        double value;
        if (!ge_parse_f(ge_field(line, 70, 21), &value)) continue;
        if (ge_sv_eq(unit, "cyc") || ge_sv_eq(unit, "cycle")) continue;
        ge_osb_series *se = nullptr;
        for (size_t q = 0; q < f.n; q++)
            if (sat_eq(f.osb[q].sat, sat) && gc_signal_eq(f.osb[q].sig, sig) && f.osb[q].phase == is_phase)
                se = &f.osb[q];
        if (!se) {
            if (!ge_grow((void **)&f.osb, &f.cap, f.n + 1, sizeof *f.osb)) goto nomem;
            se = &f.osb[f.n++];
            memset(se, 0, sizeof *se);
            se->sat = sat;
            se->sig = sig;
            se->phase = is_phase;
        }
        if (!ge_grow((void **)&se->v, &se->cap, se->n + 1, sizeof *se->v)) goto nomem;
        se->v[se->n++] = (ge_bias_interval){st, en, value};
    }
    *out = f;
    return GC_OK;
nomem:
    ge_bias_file_free(&f);
    return GC_ERR_NOMEM;
}

static int osb_kind(const ge_bias_file *b, gc_sat sat, gc_signal sig, bool phase, ge_epoch t, double *out)
{
    if (!b || !out) return GC_ERR_NULL;
    for (size_t q = 0; q < b->n; q++) {
        const ge_osb_series *s = &b->osb[q];
        if (!sat_eq(s->sat, sat) || !gc_signal_eq(s->sig, sig) || s->phase != phase) continue;
        for (size_t i = 0; i < s->n; i++)
            if (ge_epoch_diff(t, s->v[i].start) >= 0.0 && ge_epoch_diff(t, s->v[i].end) < 0.0) {
                *out = s->v[i].value;
                return GC_OK;
            }
        return GC_NONE;
    }
    return GC_NONE;
}

int ge_bias_osb_ns(const ge_bias_file *b, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    return osb_kind(b, sat, sig, false, t, out);
}

int ge_bias_phase_osb_ns(const ge_bias_file *b, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    return osb_kind(b, sat, sig, true, t, out);
}

/* ---- ANTEX -------------------------------------------------------------------------------------- */
const char *ge_antenna_match_label(ge_antenna_match m)
{
    return m == GE_ANTENNA_MATCH_EXACT ? "exacte" : "sans radôme";
}

void ge_antex_free(ge_antex *a)
{
    if (!a) return;
    for (size_t i = 0; i < a->n_receivers; i++) {
        ge_string_free(&a->receivers[i].serial);
        ge_antenna_model_free(&a->receivers[i].model);
    }
    free(a->receivers);
    for (size_t i = 0; i < a->n_sats; i++) {
        for (size_t k = 0; k < a->sats[i].n; k++) ge_antenna_model_free(&a->sats[i].v[k].model);
        free(a->sats[i].v);
    }
    free(a->sats);
    memset(a, 0, sizeof *a);
}

static bool antex_epoch(ge_sv line, ge_epoch *out)
{
    ge_sv tok[6], t;
    size_t nt = 0;
    ge_ws_iter w = ge_ws(ge_field(line, 0, 60));
    while (nt < 6 && ge_ws_next(&w, &t)) tok[nt++] = t;
    if (nt < 6) return false;
    int64_t y;
    uint64_t mo, d, h, mi;
    double s;
    if (!ge_parse_int(tok[0], INT64_MIN, INT64_MAX, &y) || !ge_parse_uint(tok[1], UINT32_MAX, &mo) ||
        !ge_parse_uint(tok[2], UINT32_MAX, &d) || !ge_parse_uint(tok[3], UINT32_MAX, &h) ||
        !ge_parse_uint(tok[4], UINT32_MAX, &mi) || !ge_parse_f(tok[5], &s))
        return false;
    *out = ge_epoch_from_fields(y, (uint32_t)mo, (uint32_t)d, (uint32_t)h, (uint32_t)mi, s, GE_TIMESYS_GPS);
    return true;
}

/* Valeurs (×1e-3) des jetons d'une ligne de PCV à partir de l'octet 8. */
static double *pcv_values(ge_sv line, size_t *n)
{
    *n = 0;
    ge_sv rest;
    if (!ge_sv_get_from(line, 8 < line.n ? 8 : line.n, &rest)) rest = (ge_sv){line.p, 0};
    if (line.n < 8) rest = (ge_sv){line.p, 0};
    double *v = malloc((rest.n / 2 + 2) * sizeof *v);
    if (!v) return nullptr;
    ge_ws_iter w = ge_ws(rest);
    ge_sv t;
    while (ge_ws_next(&w, &t)) {
        double x;
        if (ge_parse_f(t, &x)) v[(*n)++] = x * 1e-3;
    }
    return v;
}

static bool bornees(const double *v, size_t n, double max)
{
    for (size_t i = 0; i < n; i++)
        if (!(fabs(v[i]) <= max)) return false;
    return true;
}

/* Valeurs possibles pour une antenne de satellite (m). Dans igs20.atx, au plus 3,5 m de décalage et 43 mm de
 * variation. NaN et infini sont refusés aussi. */
static bool antenne_possible(const ge_antenna_model *a)
{
    const double PCO_MAX = 10.0, PCV_MAX = 0.2;
    for (size_t i = 0; i < a->n_pco; i++)
        if (!bornees(a->pco[i].v, 3, PCO_MAX)) return false;
    for (size_t i = 0; i < a->n_pcv; i++) {
        const ge_ant_pcv *p = &a->pcv[i];
        if (!bornees(p->noazi.v, p->noazi.n, PCV_MAX)) return false;
        for (size_t k = 0; k < p->n_azi; k++)
            if (!bornees(p->azi[k].v, p->azi[k].n, PCV_MAX)) return false;
    }
    return true;
}

static int antex_add_receiver(ge_antex *a, ge_string serial, ge_antenna_model *m)
{
    for (size_t i = 0; i < a->n_receivers; i++) {
        ge_antex_rcv *r = &a->receivers[i];
        if (ge_sv_eq_sv(ge_str_sv(&r->model.name), ge_str_sv(&m->name)) &&
            ge_sv_eq_sv(ge_str_sv(&r->serial), ge_str_sv(&serial))) {
            ge_antenna_model_free(&r->model);
            r->model = *m;
            ge_string_free(&serial);
            return GC_OK;
        }
    }
    if (!ge_grow((void **)&a->receivers, &a->cap_receivers, a->n_receivers + 1, sizeof *a->receivers)) {
        ge_string_free(&serial);
        ge_antenna_model_free(m);
        return GC_ERR_NOMEM;
    }
    a->receivers[a->n_receivers++] = (ge_antex_rcv){serial, *m};
    return GC_OK;
}

int ge_parse_antex(const char *text, size_t n, ge_antex *out)
{
    if (!out || (n && !text)) return GC_ERR_NULL;
    ge_antex atx;
    memset(&atx, 0, sizeof atx);
    ge_antenna_model cur;
    bool has_cur = false, has_prn = false, has_from = false, has_until = false, has_freq = false, in_header = true;
    ge_string serial = {0};
    gc_sat prn = {GC_GPS, 0};
    ge_epoch vfrom = {0, 0.0}, vuntil = {0, 0.0};
    ge_ant_key freq = {0, 0};
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    int rc = GC_ERR_NOMEM;
    while (ge_lines_next(&it, &line)) {
        ge_sv label = ge_sv_trim(ge_field(line, 60, 20));
        if (in_header) {
            if (ge_sv_eq(label, "END OF HEADER")) in_header = false;
            continue;
        }
        if (ge_sv_eq(label, "START OF ANTENNA")) {
            if (has_cur) ge_antenna_model_free(&cur);
            has_cur = false;
            if (ge_antenna_model_init(&cur) != GC_OK) goto fail;
            has_cur = true;
            ge_string_free(&serial);
            has_prn = has_from = has_until = false;
        } else if (ge_sv_eq(label, "TYPE / SERIAL NO")) {
            if (has_cur) {
                if (!ge_str_set(&cur.name, ge_sv_trim(ge_field(line, 0, 20)))) goto fail;
                if (!ge_str_set(&serial, ge_sv_trim(ge_field(line, 20, 20)))) goto fail;
                has_prn = sat_parse(ge_str_sv(&serial), &prn);
            }
        } else if (ge_sv_eq(label, "DAZI")) {
            if (has_cur && !ge_parse_f(ge_field(line, 2, 6), &cur.dazi)) cur.dazi = 0.0;
        } else if (ge_sv_eq(label, "ZEN1 / ZEN2 / DZEN")) {
            if (has_cur) (void)parse_3((ge_sv){line.p + (line.n >= 2 ? 2 : line.n), line.n >= 2 ? line.n - 2 : 0}, 6, cur.zen);
        } else if (ge_sv_eq(label, "VALID FROM")) {
            has_from = antex_epoch(line, &vfrom);
        } else if (ge_sv_eq(label, "VALID UNTIL")) {
            has_until = antex_epoch(line, &vuntil);
        } else if (ge_sv_eq(label, "START OF FREQUENCY")) {
            ge_sv code = ge_sv_trim(ge_field(line, 3, 3));
            uint32_t cp = 'G';
            size_t w = 0;
            if (!ge_sv_first_char(code, &cp, &w)) cp = 'G';
            uint64_t b;
            if (!ge_parse_uint(ge_sv_trim((ge_sv){code.p + w, code.n - w}), 255, &b)) b = 0;
            freq = (ge_ant_key){cp, (uint8_t)b};
            has_freq = true;
        } else if (ge_sv_eq(label, "NORTH / EAST / UP")) {
            if (has_cur && has_freq) {
                double v[3];
                if (parse_3(line, 10, v)) {
                    double p[3] = {v[0] * 1e-3, v[1] * 1e-3, v[2] * 1e-3};
                    if (ge_antenna_set_pco(&cur, freq, p) != GC_OK) goto fail;
                }
            }
        } else if (ge_sv_eq(label, "END OF FREQUENCY")) {
            has_freq = false;
        } else if (ge_sv_eq(label, "END OF ANTENNA")) {
            if (has_cur) {
                has_cur = false;
                if (has_prn) {
                    ge_antex_sat *se = nullptr;
                    for (size_t q = 0; q < atx.n_sats; q++)
                        if (sat_eq(atx.sats[q].sat, prn)) se = &atx.sats[q];
                    if (!se) {
                        if (!ge_grow((void **)&atx.sats, &atx.cap_sats, atx.n_sats + 1, sizeof *atx.sats)) {
                            ge_antenna_model_free(&cur);
                            goto fail;
                        }
                        se = &atx.sats[atx.n_sats++];
                        memset(se, 0, sizeof *se);
                        se->sat = prn;
                    }
                    if (!ge_grow((void **)&se->v, &se->cap, se->n + 1, sizeof *se->v)) {
                        ge_antenna_model_free(&cur);
                        goto fail;
                    }
                    se->v[se->n++] = (ge_antex_sat_entry){has_from ? vfrom : ge_epoch_new(0, 0.0),
                                                          has_until ? vuntil : ge_epoch_new(INT64_MAX / 4, 0.0), cur,
                                                          !antenne_possible(&cur)};
                } else {
                    ge_string sc = {0};
                    if (!ge_str_set(&sc, ge_str_sv(&serial))) {
                        ge_antenna_model_free(&cur);
                        goto fail;
                    }
                    if (antex_add_receiver(&atx, sc, &cur) != GC_OK) goto fail;
                }
            }
        } else if (has_cur && has_freq) {
            ge_sv head = ge_sv_trim(ge_field(line, 0, 8));
            double az;
            if (ge_sv_eq(head, "NOAZI")) {
                size_t nv;
                double *v = pcv_values(line, &nv);
                if (!v) goto fail;
                ge_ant_pcv *p = ge_antenna_pcv_entry(&cur, freq);
                int r2 = p ? ge_ant_pcv_set_noazi(p, v, nv) : GC_ERR_NOMEM;
                free(v);
                if (r2 != GC_OK) goto fail;
            } else if (ge_parse_f(head, &az)) {
                size_t nv;
                double *v = pcv_values(line, &nv);
                if (!v) goto fail;
                ge_ant_pcv *p = ge_antenna_pcv_entry(&cur, freq);
                int r2 = p ? ge_ant_pcv_push_azi(p, v, nv) : GC_ERR_NOMEM;
                free(v);
                if (r2 != GC_OK) goto fail;
            }
        }
    }
    if (has_cur) ge_antenna_model_free(&cur);
    ge_string_free(&serial);
    *out = atx;
    return GC_OK;
fail:
    if (has_cur) ge_antenna_model_free(&cur);
    ge_string_free(&serial);
    ge_antex_free(&atx);
    return rc;
}

/* `antenna_key` sur des tranches : type et radôme (radôme absent = « NONE »), comparés sans
 * casse ASCII. */
static void key_of(ge_sv name, ge_sv *t, ge_sv *r)
{
    ge_ws_iter w = ge_ws(name);
    if (!ge_ws_next(&w, t)) *t = (ge_sv){name.p, 0};
    if (!ge_ws_next(&w, r)) *r = ge_sv_cstr("NONE");
}

static bool key_eq(ge_sv an, ge_sv bt, ge_sv br)
{
    ge_sv at, ar;
    key_of(an, &at, &ar);
    return ge_sv_eq_ignore_ascii_case(at, bt) && ge_sv_eq_ignore_ascii_case(ar, br);
}

static bool upper_copy(ge_sv s, ge_string *out)
{
    if (!ge_str_set(out, s)) return false;
    for (size_t i = 0; i < out->len; i++)
        if (out->s[i] >= 'a' && out->s[i] <= 'z') out->s[i] = (char)(out->s[i] - 32);
    return true;
}

int ge_antenna_key(const char *name, size_t n, ge_string *type, ge_string *radome)
{
    if (!type || !radome || (n && !name)) return GC_ERR_NULL;
    ge_sv t, r;
    key_of((ge_sv){name, n}, &t, &r);
    *type = (ge_string){0};
    *radome = (ge_string){0};
    if (!upper_copy(t, type) || !upper_copy(r, radome)) {
        ge_string_free(type);
        ge_string_free(radome);
        return GC_ERR_NOMEM;
    }
    return GC_OK;
}

const ge_antenna_model *ge_antex_receiver(const ge_antex *a, const char *type, size_t tn, const char *serial, size_t sn)
{
    if (!a || (tn && !type) || (sn && !serial)) return nullptr;
    ge_sv t = ge_sv_trim((ge_sv){type, tn}), s = ge_sv_trim((ge_sv){serial, sn});
    for (size_t i = 0; i < a->n_receivers; i++)
        if (ge_sv_eq_sv(ge_str_sv(&a->receivers[i].model.name), t) && ge_sv_eq_sv(ge_str_sv(&a->receivers[i].serial), s))
            return &a->receivers[i].model;
    for (size_t i = 0; i < a->n_receivers; i++)
        if (ge_sv_eq_sv(ge_str_sv(&a->receivers[i].model.name), t) && a->receivers[i].serial.len == 0)
            return &a->receivers[i].model;
    for (size_t i = 0; i < a->n_receivers; i++)
        if (ge_sv_eq_sv(ge_str_sv(&a->receivers[i].model.name), t)) return &a->receivers[i].model;
    ge_sv wt, wr;
    key_of(t, &wt, &wr);
    const ge_antex_rcv *best = nullptr;
    for (size_t i = 0; i < a->n_receivers; i++) {
        const ge_antex_rcv *r = &a->receivers[i];
        if (!key_eq(ge_str_sv(&r->model.name), wt, wr)) continue;
        if (!best || r->serial.len < best->serial.len ||
            (r->serial.len == best->serial.len && ge_sv_cmp(ge_str_sv(&r->serial), ge_str_sv(&best->serial)) < 0))
            best = r;
    }
    return best ? &best->model : nullptr;
}

const ge_antenna_model *ge_antex_receiver_or_no_radome(const ge_antex *a, const char *type, size_t tn,
                                                       const char *serial, size_t sn, ge_antenna_match *how)
{
    if (!a || !how) return nullptr;
    const ge_antenna_model *m = ge_antex_receiver(a, type, tn, serial, sn);
    if (m) {
        *how = GE_ANTENNA_MATCH_EXACT;
        return m;
    }
    ge_sv t, r;
    key_of((ge_sv){type, tn}, &t, &r);
    if (t.n == 0 || (r.n == 4 && memcmp(r.p, "NONE", 4) == 0)) {
        /* Le radôme comparé est en majuscules : « none » vaut aussi « NONE ». */
        return nullptr;
    }
    if (ge_sv_eq_ignore_ascii_case(r, ge_sv_cstr("NONE"))) {
        /* `radome == "NONE"` après passage en majuscules. */
        return nullptr;
    }
    const ge_antex_rcv *best = nullptr;
    for (size_t i = 0; i < a->n_receivers; i++) {
        const ge_antex_rcv *x = &a->receivers[i];
        if (x->serial.len || !key_eq(ge_str_sv(&x->model.name), t, ge_sv_cstr("NONE"))) continue;
        if (!best || ge_sv_cmp(ge_str_sv(&x->model.name), ge_str_sv(&best->model.name)) < 0) best = x;
    }
    if (!best) return nullptr;
    *how = GE_ANTENNA_MATCH_NO_RADOME;
    return &best->model;
}

int ge_antex_merge_receivers(ge_antex *a, const ge_antex *other)
{
    if (!a || !other) return GC_ERR_NULL;
    for (size_t i = 0; i < other->n_receivers; i++) {
        const ge_antex_rcv *o = &other->receivers[i];
        bool found = false;
        for (size_t k = 0; k < a->n_receivers && !found; k++)
            found = ge_sv_eq_sv(ge_str_sv(&a->receivers[k].model.name), ge_str_sv(&o->model.name)) &&
                    ge_sv_eq_sv(ge_str_sv(&a->receivers[k].serial), ge_str_sv(&o->serial));
        if (found) continue;
        ge_antenna_model m;
        ge_string s = {0};
        if (ge_antenna_model_clone(&m, &o->model) != GC_OK) return GC_ERR_NOMEM;
        if (!ge_str_set(&s, ge_str_sv(&o->serial))) {
            ge_antenna_model_free(&m);
            return GC_ERR_NOMEM;
        }
        if (antex_add_receiver(a, s, &m) != GC_OK) return GC_ERR_NOMEM;
    }
    return GC_OK;
}

void ge_strings_free(ge_strings *s)
{
    if (!s) return;
    for (size_t i = 0; i < s->n; i++) ge_string_free(&s->v[i]);
    free(s->v);
    s->v = nullptr;
    s->n = 0;
}

static int cmp_string(const void *a, const void *b)
{
    return ge_sv_cmp(ge_str_sv((const ge_string *)a), ge_str_sv((const ge_string *)b));
}

int ge_antex_receiver_names(const ge_antex *a, ge_strings *out)
{
    if (!a || !out) return GC_ERR_NULL;
    out->v = calloc(a->n_receivers + 1, sizeof *out->v);
    out->n = 0;
    if (!out->v) return GC_ERR_NOMEM;
    for (size_t i = 0; i < a->n_receivers; i++) {
        ge_ds d = {0};
        ge_ws_iter w = ge_ws(ge_str_sv(&a->receivers[i].model.name));
        ge_sv t;
        bool first = true;
        while (ge_ws_next(&w, &t)) {
            if (!first) ge_ds_ch(&d, ' ');
            ge_ds_sv(&d, t);
            first = false;
        }
        if (d.oom) {
            ge_ds_free(&d);
            ge_strings_free(out);
            return GC_ERR_NOMEM;
        }
        out->v[out->n++] = (ge_string){d.s, d.len};
    }
    qsort(out->v, out->n, sizeof *out->v, cmp_string);
    size_t k = 0;
    for (size_t i = 0; i < out->n; i++) {
        if (k && cmp_string(&out->v[k - 1], &out->v[i]) == 0) {
            ge_string_free(&out->v[i]);
            continue;
        }
        out->v[k++] = out->v[i];
    }
    out->n = k;
    return GC_OK;
}

static const ge_antenna_model *antex_satellite(const ge_antex *a, gc_sat sat, ge_epoch t, bool utile)
{
    if (!a) return nullptr;
    for (size_t q = 0; q < a->n_sats; q++) {
        if (!sat_eq(a->sats[q].sat, sat)) continue;
        for (size_t i = 0; i < a->sats[q].n; i++) {
            const ge_antex_sat_entry *e = &a->sats[q].v[i];
            if (!(utile && e->fausse) && ge_epoch_diff(t, e->from) >= 0.0 && ge_epoch_diff(t, e->until) <= 0.0) return &e->model;
        }
        return nullptr;
    }
    return nullptr;
}

const ge_antenna_model *ge_antex_satellite(const ge_antex *a, gc_sat sat, ge_epoch t)
{
    return antex_satellite(a, sat, t, false);
}

const ge_antenna_model *ge_antex_satellite_utile(const ge_antex *a, gc_sat sat, ge_epoch t)
{
    return antex_satellite(a, sat, t, true);
}

int ge_receiver_antenna(const ge_antex *a, const ge_rinex_obs_header *h, ge_antenna_model *out)
{
    if (!a || !h || !out) return GC_ERR_NULL;
    const ge_antenna_model *m =
        ge_antex_receiver(a, h->antenna_type.s, h->antenna_type.len, h->antenna_serial.s, h->antenna_serial.len);
    if (!m) return GC_NONE;
    return ge_antenna_model_clone(out, m);
}

/* ---- Fournisseur précis ------------------------------------------------------------------- */
/* `partition_point` (recherche dichotomique de la bibliothèque standard Rust, reproduite pour
 * donner le même indice même sur une série non triée). */
static size_t partition_point_sp3(const ge_sp3_point *v, size_t n, ge_epoch t0, double x)
{
    if (n == 0) return 0;
    size_t size = n, base = 0;
    while (size > 1) {
        size_t half = size / 2, mid = base + half;
        bool less = ge_epoch_diff(v[mid].t, t0) < x;
        base = less ? mid : base;
        size -= half;
    }
    return base + (ge_epoch_diff(v[base].t, t0) < x);
}

static size_t partition_point_clk(const ge_clk_point *v, size_t n, ge_epoch t0, double x)
{
    if (n == 0) return 0;
    size_t size = n, base = 0;
    while (size > 1) {
        size_t half = size / 2, mid = base + half;
        bool less = ge_epoch_diff(v[mid].t, t0) < x;
        base = less ? mid : base;
        size -= half;
    }
    return base + (ge_epoch_diff(v[base].t, t0) < x);
}

/* `SP3_MARGE_S` : dépassement admis (s) avant le premier et après le dernier point d'un SP3 (temps
 * de trajet du signal et vitesse par différences de ± 0,5 s ; erreur mesurée au plus 0,6 mm). */
#define SP3_MARGE_S 1.0

static bool pp_position(const ge_precise_provider *pp, gc_sat sat, ge_epoch t, double pos[3], bool *has_clk,
                        double *clk)
{
    const ge_sp3_series *se = ge_sp3_series_of(pp->sp3, sat);
    if (!se || se->n < 2) return false;
    const ge_sp3_point *s = se->v;
    size_t len = se->n;
    ge_epoch t0 = s[0].t;
    double x = ge_epoch_diff(t, t0);
    size_t idx = partition_point_sp3(s, len, t0, x);
    size_t n = pp->n_points > 2 ? pp->n_points : 2;
    if (n > len) n = len;
    size_t start = idx >= n / 2 ? idx - n / 2 : 0;
    if (start > len - n) start = len - n;
    const ge_sp3_point *w = &s[start];
    double s0 = ge_epoch_diff(w[0].t, t0), s1 = ge_epoch_diff(w[n - 1].t, t0);
    /* Pas d'extrapolation hors des points du fichier, sauf SP3_MARGE_S (issue #177). */
    if (x < s0 - SP3_MARGE_S || x > s1 + SP3_MARGE_S) return false;
    double out[3] = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < n; i++) {
        double ti = ge_epoch_diff(w[i].t, t0), l = 1.0;
        for (size_t j = 0; j < n; j++)
            if (i != j) {
                double tj = ge_epoch_diff(w[j].t, t0);
                l *= (x - tj) / (ti - tj);
            }
        for (int k = 0; k < 3; k++) out[k] += l * w[i].pos[k];
    }
    memcpy(pos, out, sizeof out);
    size_t i1 = idx < 1 ? 1 : idx > len - 1 ? len - 1 : idx;
    const ge_sp3_point *a = &s[i1 - 1], *b = &s[i1];
    *has_clk = a->has_clk && b->has_clk;
    if (*has_clk) {
        double f = ge_epoch_diff(t, a->t) / fmax(ge_epoch_diff(b->t, a->t), 1e-9);
        *clk = a->clk + (b->clk - a->clk) * f;
    }
    return true;
}

static bool pp_clock(const ge_precise_provider *pp, gc_sat sat, ge_epoch t, double *out)
{
    if (!pp->clk) return false;
    const ge_clk_series *se = ge_clk_series_of(pp->clk, sat);
    if (!se || se->n == 0) return false;
    /* Une série d'un seul point : `clamp(1, 0)` panique en Rust ; ici, pas d'horloge. */
    if (se->n < 2) return false;
    ge_epoch t0 = se->v[0].t;
    double x = ge_epoch_diff(t, t0);
    size_t idx = partition_point_clk(se->v, se->n, t0, x);
    if (idx < 1) idx = 1;
    if (idx > se->n - 1) idx = se->n - 1;
    ge_clk_point a = se->v[idx - 1], b = se->v[idx];
    double dt = ge_epoch_diff(b.t, a.t);
    if (dt <= 0.0 || ge_epoch_diff(t, a.t) < -dt || ge_epoch_diff(b.t, t) < -dt) return false;
    /* Trou dans la série (enregistrements absents : le centre d'analyse a écarté le satellite) :
     * un intervalle d'au moins une fois et demie celui de ses voisins n'est pas interpolé (#177).
     * Hypothèse : une cadence régulière autour du trou (le fichier CLK n'en donne pas de nominale
     * ici). Une cadence qui change (30 s puis 60 s) fait refuser le premier pas de 60 s ; une série
     * de deux points n'a aucun voisin, et son unique intervalle n'est jamais un trou. */
    double voisin = INFINITY;
    if (idx >= 2) {
        double d = ge_epoch_diff(a.t, se->v[idx - 2].t);
        if (d > 0.0) voisin = fmin(voisin, d);
    }
    if (idx + 1 < se->n) {
        double d = ge_epoch_diff(se->v[idx + 1].t, b.t);
        if (d > 0.0) voisin = fmin(voisin, d);
    }
    if (dt >= 1.5 * voisin) {
        /* Un instant qui tombe exactement sur un bord du trou a sa mesure : elle est rendue telle
         * quelle ; seule l'interpolation par-dessus le trou est refusée. */
        if (ge_epoch_diff(b.t, t) == 0.0) {
            *out = b.bias;
            return true;
        }
        if (ge_epoch_diff(t, a.t) == 0.0) {
            *out = a.bias;
            return true;
        }
        return false;
    }
    *out = a.bias + (b.bias - a.bias) * ge_epoch_diff(t, a.t) / dt;
    return true;
}

static uint32_t letter(gc_constellation s) { return (uint32_t)(unsigned char)gc_sys_letter(s); }

/* Même choix de fréquence que `pp_sat_pco` et `pp_sat_pco_delta` : une variation ne va qu'avec son
 * décalage. L'appliquer à une bande et pas à l'autre serait amplifié par l'élimination de l'ionosphère. */
int ge_antex_satellite_variation(const ge_antex *atx, gc_sat sat, uint8_t band, ge_epoch t, const double sat_pos[3],
                                 const double rcv_pos[3], double *out)
{
    if (!sat_pos || !rcv_pos || !out) return GC_ERR_NULL;
    const ge_antenna_model *a = ge_antex_satellite_utile(atx, sat, t);
    if (!ge_antenna_satellite_variation_complete(a)) return GC_NONE;
    const ge_ant_pco *own = ge_antenna_pco(a, (ge_ant_key){letter(sat.sys), band});
    const ge_ant_pco *ref = ge_antenna_pco(a, (ge_ant_key){letter(sat.sys), 1});
    ge_ant_key key = own && ref ? own->key : ref ? ref->key : a->pco[0].key;
    double sun[3];
    ge_sun_moon_ecef(t, sun, nullptr);
    *out = ge_antenna_satellite_variation(a, key, sat_pos, rcv_pos, sun);
    return GC_OK;
}

static bool pp_sat_pco(const ge_precise_provider *pp, gc_sat sat, uint8_t band, const double com[3], ge_epoch t_tx,
                       double pco[3], double ex[3], double ey[3], double ez[3])
{
    if (!pp->antex) return false;
    const ge_antenna_model *a = ge_antex_satellite_utile(pp->antex, sat, t_tx);
    if (!a) return false;
    const ge_ant_pco *p = ge_antenna_pco(a, (ge_ant_key){letter(sat.sys), band});
    if (!p) p = ge_antenna_pco(a, (ge_ant_key){letter(sat.sys), 1});
    if (!p && a->n_pco) p = &a->pco[0];
    if (!p) return false;
    memcpy(pco, p->v, 3 * sizeof *pco);
    double sun[3];
    ge_sun_moon_ecef(t_tx, sun, nullptr);
    ge_satellite_axes(com, sun, ex, ey, ez);
    return true;
}

static int pp_sat_pco_delta(const void *ctx, gc_sat sat, uint8_t band, ge_epoch t_tx, double out[3])
{
    const ge_precise_provider *pp = ctx;
    if (!pp->antex) return GC_NONE;
    const ge_antenna_model *a = ge_antex_satellite_utile(pp->antex, sat, t_tx);
    if (!a) return GC_NONE;
    const ge_ant_pco *own = ge_antenna_pco(a, (ge_ant_key){letter(sat.sys), band});
    const ge_ant_pco *ref = ge_antenna_pco(a, (ge_ant_key){letter(sat.sys), 1});
    if (!own || !ref) return GC_NONE;
    double d[3] = {own->v[0] - ref->v[0], own->v[1] - ref->v[1], own->v[2] - ref->v[2]};
    if (d[0] == 0.0 && d[1] == 0.0 && d[2] == 0.0) return GC_NONE;
    double com[3], clk;
    bool hc;
    if (!pp_position(pp, sat, t_tx, com, &hc, &clk)) return GC_NONE;
    double sun[3], ex[3], ey[3], ez[3];
    ge_sun_moon_ecef(t_tx, sun, nullptr);
    ge_satellite_axes(com, sun, ex, ey, ez);
    for (int k = 0; k < 3; k++) out[k] = d[0] * ex[k] + d[1] * ey[k] + d[2] * ez[k];
    return GC_OK;
}

static int pp_sat_pcv(const void *ctx, gc_sat sat, uint8_t band, ge_epoch t_tx, const double sat_pos[3],
                      const double rcv_pos[3], double *out)
{
    const ge_precise_provider *pp = ctx;
    return ge_antex_satellite_variation(pp->antex, sat, band, t_tx, sat_pos, rcv_pos, out);
}

static int pp_sat_state(const void *ctx, gc_sat sat, ge_epoch t_tx, ge_sat_state *out)
{
    const ge_precise_provider *pp = ctx;
    if (!pp->sp3) return GC_NONE;
    double com[3], p1[3], p2[3], clk = 0.0, c2;
    bool has_clk = false, h2;
    const double H = 0.5;
    if (!pp_position(pp, sat, t_tx, com, &has_clk, &clk)) return GC_NONE;
    if (!pp_position(pp, sat, ge_epoch_add_secs(t_tx, -H), p1, &h2, &c2)) return GC_NONE;
    if (!pp_position(pp, sat, ge_epoch_add_secs(t_tx, H), p2, &h2, &c2)) return GC_NONE;
    double vel[3] = {(p2[0] - p1[0]) / (2.0 * H), (p2[1] - p1[1]) / (2.0 * H), (p2[2] - p1[2]) / (2.0 * H)};
    double pos[3] = {com[0], com[1], com[2]}, pco[3], ex[3], ey[3], ez[3];
    if (pp_sat_pco(pp, sat, 1, com, t_tx, pco, ex, ey, ez))
        for (int k = 0; k < 3; k++) pos[k] += pco[0] * ex[k] + pco[1] * ey[k] + pco[2] * ez[k];
    double clk0;
    if (!pp_clock(pp, sat, t_tx, &clk0)) {
        if (!has_clk) return GC_NONE;
        clk0 = clk;
    }
    double rel = -2.0 * ge_dot(pos, vel) / (GC_C * GC_C);
    memset(out, 0, sizeof *out);
    memcpy(out->pos, pos, sizeof pos);
    memcpy(out->vel, vel, sizeof vel);
    out->clk = clk0 + rel;
    out->clk_drift = 0.0;
    out->var = 0.03 * 0.03;
    out->iode = 0;
    return GC_OK;
}

static int pp_code_bias(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *out)
{
    const ge_precise_provider *pp = ctx;
    double ns;
    if (!pp->bia || ge_bias_osb_ns(pp->bia, sat, sig, t, &ns) != GC_OK) return GC_NONE;
    *out = -ns * 1e-9 * GC_C;
    return GC_OK;
}

static int pp_phase_bias(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *bias, bool *integer)
{
    const ge_precise_provider *pp = ctx;
    double ns;
    if (!pp->bia || ge_bias_phase_osb_ns(pp->bia, sat, sig, t, &ns) != GC_OK) return GC_NONE;
    *bias = -ns * 1e-9 * GC_C;
    *integer = true;
    return GC_OK;
}

static int pp_glo_channel(const void *ctx, gc_sat sat, int8_t *out)
{
    const ge_precise_provider *pp = ctx;
    if (!pp->nav) return GC_NONE;
    return ge_nav_store_glo_channel(pp->nav, sat, out);
}

static const ge_sat_provider_vt PRECISE_VT = {pp_sat_state,     pp_code_bias,   pp_phase_bias,
                                              pp_sat_pco_delta, pp_sat_pcv, pp_glo_channel, "pr\xc3\xa9" "cis (SP3/CLK)"};

ge_sat_provider ge_precise_provider_as(const ge_precise_provider *pp)
{
    ge_sat_provider p;
    memset(&p, 0, sizeof p);
    p.kind = GE_PROVIDER_CUSTOM;
    p.vt = &PRECISE_VT;
    p.ctx = pp;
    return p;
}
