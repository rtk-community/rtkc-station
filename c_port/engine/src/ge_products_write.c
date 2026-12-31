/* Écriture des fichiers de post-traitement (RINEX 3.04/3.05/4.02, SP3-d, CLK, SINEX BIAS) :
 * port de la partie écriture de crates/gnss-engine/src/products.rs. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ge_products_int.h"
#include "gnss_codec/gc_rs.h"

static int finish(ge_ds *d, ge_string *out)
{
    if (d->oom) {
        ge_ds_free(d);
        return GC_ERR_NOMEM;
    }
    out->s = d->s;
    out->len = d->len;
    d->s = nullptr;
    return GC_OK;
}

static ge_sv cs(const char *s) { return ge_sv_cstr(s); }

/* `format!("{content:<60}{label}\n")`. */
static void header_line(ge_ds *d, ge_sv content, const char *label)
{
    ge_ds_pad(d, content, 60, false, SIZE_MAX);
    ge_ds_cat(d, label);
    ge_ds_ch(d, '\n');
}

/* Ligne d'en-tête construite dans un tampon temporaire. */
static void header_line_ds(ge_ds *d, ge_ds *content, const char *label)
{
    if (content->oom) d->oom = true;
    header_line(d, (ge_sv){content->s ? content->s : "", content->len}, label);
    ge_ds_free(content);
}

static uint32_t letter(gc_constellation s) { return (uint32_t)(unsigned char)gc_sys_letter(s); }

static void sat_id(ge_ds *d, gc_sat s)
{
    ge_ds_cp(d, letter(s.sys));
    ge_ds_uint(d, s.prn, 2, true);
}

/* `fortran_d(v)` : `{:.12E}` coupé en mantisse (15 caractères, à droite), « D », exposant
 * `{:+03}`. */
static void fortran_d(ge_ds *d, double v)
{
    ge_ds t = {0};
    ge_ds_sci(&t, v, 0, 12);
    if (t.oom) {
        d->oom = true;
        ge_ds_free(&t);
        return;
    }
    char *e = memchr(t.s, 'E', t.len);
    ge_sv m = {t.s, e ? (size_t)(e - t.s) : t.len};
    int64_t ex = 0;
    if (e && !ge_parse_int((ge_sv){e + 1, t.len - (size_t)(e + 1 - t.s)}, INT32_MIN, INT32_MAX, &ex)) ex = 0;
    ge_ds_pad(d, m, 15, true, SIZE_MAX);
    ge_ds_ch(d, 'D');
    ge_ds_ch(d, ex < 0 ? '-' : '+');
    ge_ds_uint(d, (uint64_t)(ex < 0 ? -ex : ex), 2, true);
    ge_ds_free(&t);
}

ge_rinex_version ge_rinex_version_from_f64(double v)
{
    if (v >= 4.0) return GE_RINEX_V402;
    if (v >= 3.045) return GE_RINEX_V305;
    return GE_RINEX_V304;
}

const char *ge_rinex_version_label(ge_rinex_version v)
{
    switch (v) {
    case GE_RINEX_V305: return "3.05";
    case GE_RINEX_V402: return "4.02";
    default: return "3.04";
    }
}

static void pgm_line(ge_ds *d, double now_unix_s, ge_sv program, ge_sv agency)
{
    ge_civil c = ge_epoch_to_utc(ge_epoch_from_unix_utc(now_unix_s, nullptr), nullptr);
    if (program.n == 0) program = cs("rtkc-hub " GE_PKG_VERSION);
    if (agency.n == 0) agency = cs("Hub de RTK Community");
    ge_ds date = {0}, line = {0};
    ge_ds_int(&date, c.y, 4, true);
    ge_ds_uint(&date, c.m, 2, true);
    ge_ds_uint(&date, c.d, 2, true);
    ge_ds_ch(&date, ' ');
    ge_ds_uint(&date, c.h, 2, true);
    ge_ds_uint(&date, c.min, 2, true);
    ge_ds_uint(&date, gc_f64_as_u32(c.s), 2, true);
    ge_ds_cat(&date, " UTC");
    ge_ds_pad(&line, program, 20, false, 20);
    ge_ds_pad(&line, agency, 20, false, 20);
    if (date.oom) line.oom = true;
    ge_ds_pad(&line, (ge_sv){date.s ? date.s : "", date.len}, 20, false, SIZE_MAX);
    ge_ds_free(&date);
    header_line_ds(d, &line, "PGM / RUN BY / DATE");
}

static double creation_time(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* ---- RINEX observations ---------------------------------------------------------------------- */
int ge_add_glo_channels(ge_rinex_obs_header *h, const ge_epoch_obs *e, size_t n)
{
    if (!h || (n && !e)) return GC_ERR_NULL;
    for (size_t i = 0; i < n; i++)
        for (size_t k = 0; k < e[i].n_sats; k++) {
            const ge_sat_obs *so = &e[i].sats[k];
            if (so->sat.sys != GC_GLONASS || !so->has_glo_channel) continue;
            bool found = false;
            for (size_t q = 0; q < h->n_glo_channels && !found; q++)
                found = h->glo_channels[q].sat.sys == so->sat.sys && h->glo_channels[q].sat.prn == so->sat.prn;
            if (!found && ge_rinex_obs_header_set_glo(h, so->sat, so->glo_channel) != GC_OK) return GC_ERR_NOMEM;
        }
    return GC_OK;
}

static int cmp_types_sys(const void *a, const void *b)
{
    const ge_obs_types *x = *(const ge_obs_types *const *)a, *y = *(const ge_obs_types *const *)b;
    return (int)x->sys - (int)y->sys;
}

int ge_rinex_obs_header_text_dated(const ge_rinex_obs_header *h, const ge_epoch *first, double created,
                                   ge_string *out)
{
    if (!h || !out) return GC_ERR_NULL;
    ge_rinex_version version = ge_rinex_version_from_f64(h->version);
    ge_ds d = {0}, l = {0};
    ge_ds_pad(&l, cs(ge_rinex_version_label(version)), 9, true, SIZE_MAX);
    ge_ds_rep(&l, ' ', 11);
    ge_ds_pad(&l, cs("OBSERVATION DATA"), 20, false, SIZE_MAX);
    ge_ds_pad(&l, cs("M: Mixed"), 20, false, SIZE_MAX);
    header_line_ds(&d, &l, "RINEX VERSION / TYPE");
    pgm_line(&d, created, ge_str_sv(&h->program), ge_str_sv(&h->agency));
    header_line(&d, ge_str_sv(&h->marker), "MARKER NAME");
    header_line(&d, cs("GEODETIC"), "MARKER TYPE");
    l = (ge_ds){0};
    ge_ds_rep(&l, ' ', 20);
    ge_ds_pad(&l, h->agency.len ? ge_str_sv(&h->agency) : cs("Hub de RTK Community"), 40, false, 40);
    header_line_ds(&d, &l, "OBSERVER / AGENCY");
    l = (ge_ds){0};
    ge_ds_rep(&l, ' ', 20);
    ge_ds_pad(&l, ge_str_sv(&h->receiver_type), 20, false, SIZE_MAX);
    ge_ds_rep(&l, ' ', 20);
    header_line_ds(&d, &l, "REC # / TYPE / VERS");
    l = (ge_ds){0};
    ge_ds_pad(&l, ge_str_sv(&h->antenna_serial), 20, false, SIZE_MAX);
    ge_ds_pad(&l, ge_str_sv(&h->antenna_type), 20, false, SIZE_MAX);
    header_line_ds(&d, &l, "ANT # / TYPE");
    l = (ge_ds){0};
    for (int k = 0; k < 3; k++) ge_ds_fixed(&l, h->has_approx_xyz ? h->approx_xyz[k] : 0.0, 14, 4);
    header_line_ds(&d, &l, "APPROX POSITION XYZ");
    l = (ge_ds){0};
    for (int k = 0; k < 3; k++) ge_ds_fixed(&l, h->antenna_delta_hen[k], 14, 4);
    header_line_ds(&d, &l, "ANTENNA: DELTA H/E/N");
    const ge_obs_types **sys = malloc((h->n_obs_types + 1) * sizeof *sys);
    if (!sys) {
        ge_ds_free(&d);
        return GC_ERR_NOMEM;
    }
    for (size_t i = 0; i < h->n_obs_types; i++) sys[i] = &h->obs_types[i];
    qsort(sys, h->n_obs_types, sizeof *sys, cmp_types_sys);
    bool any_s = false;
    for (size_t q = 0; q < h->n_obs_types; q++) {
        const ge_obs_types *t = sys[q];
        for (size_t i = 0; i < t->n; i++) any_s |= ge_sv_starts_with(ge_str_sv(&t->types[i]), "S");
        size_t i = 0;
        bool firstl = true;
        while (i < t->n || firstl) {
            l = (ge_ds){0};
            if (firstl) {
                ge_ds_cp(&l, letter(t->sys));
                ge_ds_cat(&l, "  ");
                ge_ds_uint(&l, t->n, 3, false);
            } else {
                ge_ds_rep(&l, ' ', 6);
            }
            for (size_t k = i; k < t->n && k < i + 13; k++) {
                ge_ds_ch(&l, ' ');
                ge_ds_pad(&l, ge_str_sv(&t->types[k]), 3, false, SIZE_MAX);
            }
            header_line_ds(&d, &l, "SYS / # / OBS TYPES");
            firstl = false;
            i += 13;
        }
    }
    if (any_s) header_line(&d, cs("DBHZ"), "SIGNAL STRENGTH UNIT");
    if (h->has_interval) {
        l = (ge_ds){0};
        ge_ds_fixed(&l, h->interval, 10, 3);
        header_line_ds(&d, &l, "INTERVAL");
    }
    if (first) {
        ge_civil c = ge_epoch_to_gps_civil(*first);
        l = (ge_ds){0};
        ge_ds_int(&l, c.y, 6, false);
        ge_ds_uint(&l, c.m, 6, false);
        ge_ds_uint(&l, c.d, 6, false);
        ge_ds_uint(&l, c.h, 6, false);
        ge_ds_uint(&l, c.min, 6, false);
        ge_ds_fixed(&l, c.s, 13, 7);
        ge_ds_cat(&l, "     GPS");
        header_line_ds(&d, &l, "TIME OF FIRST OBS");
    }
    bool has_glo = ge_rinex_obs_types(h, GC_GLONASS) != nullptr;
    if (h->n_glo_channels) {
        size_t n = h->n_glo_channels;
        ge_glo_channel *ch = malloc(n * sizeof *ch);
        if (!ch) {
            free(sys);
            ge_ds_free(&d);
            return GC_ERR_NOMEM;
        }
        memcpy(ch, h->glo_channels, n * sizeof *ch);
        /* Tri stable par numéro (insertion). */
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && ch[j - 1].sat.prn > ch[j].sat.prn; j--) {
                ge_glo_channel x = ch[j];
                ch[j] = ch[j - 1];
                ch[j - 1] = x;
            }
        l = (ge_ds){0};
        ge_ds_uint(&l, n, 3, false);
        for (size_t k = 0; k < n; k++) {
            if (k > 0 && k % 8 == 0) {
                header_line_ds(&d, &l, "GLONASS SLOT / FRQ #");
                l = (ge_ds){0};
                ge_ds_cat(&l, "   ");
            }
            ge_ds_cat(&l, " R");
            ge_ds_uint(&l, ch[k].sat.prn, 2, true);
            ge_ds_ch(&l, ' ');
            ge_ds_int(&l, ch[k].channel, 2, false);
        }
        header_line_ds(&d, &l, "GLONASS SLOT / FRQ #");
        free(ch);
    } else if (has_glo) {
        header_line(&d, cs("  0"), "GLONASS SLOT / FRQ #");
    }
    if (version != GE_RINEX_V402) {
        for (size_t q = 0; q < h->n_obs_types; q++) {
            const ge_obs_types *t = sys[q];
            bool any_l = false;
            for (size_t i = 0; i < t->n; i++) any_l |= ge_sv_starts_with(ge_str_sv(&t->types[i]), "L");
            if (any_l) {
                l = (ge_ds){0};
                ge_ds_cp(&l, letter(t->sys));
                header_line_ds(&d, &l, "SYS / PHASE SHIFT");
            }
        }
        if (has_glo) header_line(&d, cs(""), "GLONASS COD/PHS/BIS");
    }
    free(sys);
    if (first) {
        l = (ge_ds){0};
        ge_ds_int(&l, ge_leap_seconds(first->sec), 6, false);
        header_line_ds(&d, &l, "LEAP SECONDS");
    }
    header_line(&d, cs(""), "END OF HEADER");
    return finish(&d, out);
}

int ge_rinex_obs_header_text(const ge_rinex_obs_header *h, const ge_epoch *first, ge_string *out)
{
    return ge_rinex_obs_header_text_dated(h, first, creation_time(), out);
}

static void obs_epoch(ge_ds *d, const ge_rinex_obs_header *h, const ge_epoch_obs *e)
{
    ge_civil c = ge_epoch_to_gps_civil(e->t);
    size_t n = 0;
    for (size_t i = 0; i < e->n_sats; i++)
        if (ge_rinex_obs_types(h, e->sats[i].sat.sys)) n++;
    ge_ds_cat(d, "> ");
    ge_ds_int(d, c.y, 4, false);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.m, 2, true);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.d, 2, true);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.h, 2, true);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.min, 2, true);
    ge_ds_fixed(d, c.s, 11, 7);
    ge_ds_cat(d, "  0");
    ge_ds_uint(d, n, 3, false);
    ge_ds_ch(d, '\n');
    for (size_t i = 0; i < e->n_sats; i++) {
        const ge_sat_obs *so = &e->sats[i];
        const ge_obs_types *types = ge_rinex_obs_types(h, so->sat.sys);
        if (!types) continue;
        size_t start = d->len;
        sat_id(d, so->sat);
        for (size_t k = 0; k < types->n; k++) {
            ge_sv ty = ge_str_sv(&types->types[k]), rest;
            gc_signal sig;
            if (!ge_sv_get_from(ty, 1, &rest) || gc_signal_parse(rest.p, rest.n, &sig) != GC_OK) {
                ge_ds_rep(d, ' ', 16);
                continue;
            }
            const ge_obs_signal *x = nullptr;
            for (size_t q = 0; q < so->n_signals && !x; q++)
                if (gc_signal_eq(so->signals[q].sig, sig)) x = &so->signals[q];
            bool has = false;
            double v = 0.0;
            char lli = ' ';
            if (x) switch (ty.p[0]) {
                case 'C':
                    has = x->has_code;
                    v = x->code;
                    break;
                case 'L':
                    has = x->has_phase;
                    v = x->phase;
                    lli = x->slip ? (x->half_cycle ? '3' : '1') : (x->half_cycle ? '2' : ' ');
                    break;
                case 'D':
                    has = x->has_doppler;
                    v = x->doppler;
                    break;
                case 'S':
                    has = x->has_cnr;
                    v = x->cnr;
                    break;
                default: break;
                }
            if (has) {
                ge_ds_fixed(d, v, 14, 3);
                ge_ds_ch(d, lli);
                ge_ds_ch(d, ' ');
            } else {
                ge_ds_rep(d, ' ', 16);
            }
        }
        ge_ds_trim_end_from(d, start);
        ge_ds_ch(d, '\n');
    }
}

int ge_rinex_obs_epoch(const ge_rinex_obs_header *h, const ge_epoch_obs *e, ge_string *out)
{
    if (!h || !e || !out) return GC_ERR_NULL;
    ge_ds d = {out->s, out->len, out->len, false};
    if (out->s) {
        d.cap = out->len + 1;
    }
    obs_epoch(&d, h, e);
    if (d.oom) {
        /* La chaîne d'origine reste valide (realloc a échoué, ou n'a pas eu lieu). */
        out->s = d.s;
        return GC_ERR_NOMEM;
    }
    out->s = d.s;
    out->len = d.len;
    return GC_OK;
}

int ge_write_rinex_obs_dated(const ge_rinex_obs_header *h, const ge_epoch_obs *e, size_t n, double created,
                             ge_string *out)
{
    if (!h || !out || (n && !e)) return GC_ERR_NULL;
    ge_rinex_obs_header hh;
    int rc = ge_rinex_obs_header_clone(&hh, h);
    if (rc) return rc;
    rc = ge_add_glo_channels(&hh, e, n);
    ge_string s = {0};
    if (rc == GC_OK) rc = ge_rinex_obs_header_text_dated(&hh, n ? &e[0].t : nullptr, created, &s);
    for (size_t i = 0; rc == GC_OK && i < n; i++) rc = ge_rinex_obs_epoch(&hh, &e[i], &s);
    ge_rinex_obs_header_free(&hh);
    if (rc != GC_OK) {
        ge_string_free(&s);
        return rc;
    }
    *out = s;
    return GC_OK;
}

int ge_write_rinex_obs(const ge_rinex_obs_header *h, const ge_epoch_obs *e, size_t n, ge_string *out)
{
    return ge_write_rinex_obs_dated(h, e, n, creation_time(), out);
}

/* ---- RINEX navigation ----------------------------------------------------------------------- */
static const char *nav_record_type(const ge_ephemeris *e)
{
    if (e->glonass) return "FDMA";
    const ge_kepler_eph *k = &e->k;
    if (k->sat.sys == GC_GALILEO) return k->source == GE_SRC_GAL_FNAV ? "FNAV" : "INAV";
    if (k->sat.sys == GC_BEIDOU) return (k->sat.prn <= 5 || k->sat.prn >= 59) ? "D2" : "D1";
    return "LNAV";
}

static double ura_m_from_index(uint8_t i)
{
    static const double URA[16] = {2.4,  3.4,   4.85,  6.85,  9.65,   13.65,  24.0,   48.0,
                                   96.0, 192.0, 384.0, 768.0, 1536.0, 3072.0, 6144.0, 6144.0};
    return URA[i < 15 ? i : 15];
}

static double sisa_m_from_index(uint8_t ix)
{
    double i = ix;
    if (i <= 49.0) return i * 0.01;
    if (i <= 74.0) return 0.5 + (i - 50.0) * 0.02;
    if (i <= 99.0) return 1.0 + (i - 75.0) * 0.04;
    if (i <= 125.0) return 2.0 + (i - 100.0) * 0.16;
    return -1.0;
}

static void row4(ge_ds *d, double a, double b, double c, double e)
{
    ge_ds_cat(d, "    ");
    fortran_d(d, a);
    fortran_d(d, b);
    fortran_d(d, c);
    fortran_d(d, e);
    ge_ds_ch(d, '\n');
}

static void civil_line(ge_ds *d, ge_civil c)
{
    ge_ds_ch(d, ' ');
    ge_ds_int(d, c.y, 4, false);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.m, 2, true);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.d, 2, true);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.h, 2, true);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, c.min, 2, true);
    ge_ds_ch(d, ' ');
    ge_ds_uint(d, gc_f64_as_u32(round(c.s)), 2, true);
}

static int eph_toe_cmp(const ge_ephemeris *a, const ge_ephemeris *b)
{
    return gc_total_cmp(ge_epoch_diff(ge_eph_toe(a), ge_eph_toe(b)), 0.0);
}

int ge_write_rinex_nav_dated(const ge_nav_store *nav, ge_rinex_version version, double created, ge_string *out)
{
    if (!nav || !out) return GC_ERR_NULL;
    ge_ds d = {0}, l = {0};
    ge_ds_pad(&l, cs(ge_rinex_version_label(version)), 9, true, SIZE_MAX);
    ge_ds_rep(&l, ' ', 11);
    ge_ds_pad(&l, cs("N: GNSS NAV DATA"), 20, false, SIZE_MAX);
    ge_ds_pad(&l, cs("M: Mixed"), 20, false, SIZE_MAX);
    header_line_ds(&d, &l, "RINEX VERSION / TYPE");
    pgm_line(&d, created, cs(""), cs(""));
    header_line(&d, cs(""), "END OF HEADER");
    size_t total = 0;
    (void)ge_nav_store_sats(nav, nullptr, 0, &total);
    gc_sat *sats = malloc((total + 1) * sizeof *sats);
    if (!sats) {
        ge_ds_free(&d);
        return GC_ERR_NOMEM;
    }
    size_t ns = ge_nav_store_sats(nav, sats, total, &total);
    for (size_t q = 0; q < ns; q++) {
        gc_sat sat = sats[q];
        size_t ne = 0;
        while (ge_nav_store_all(nav, sat, ne)) ne++;
        const ge_ephemeris **ephs = malloc((ne + 1) * sizeof *ephs);
        if (!ephs) {
            free(sats);
            ge_ds_free(&d);
            return GC_ERR_NOMEM;
        }
        for (size_t k = 0; k < ne; k++) ephs[k] = ge_nav_store_all(nav, sat, k);
        for (size_t i = 1; i < ne; i++)
            for (size_t j = i; j > 0 && eph_toe_cmp(ephs[j - 1], ephs[j]) > 0; j--) {
                const ge_ephemeris *x = ephs[j];
                ephs[j] = ephs[j - 1];
                ephs[j - 1] = x;
            }
        for (size_t k = 0; k < ne; k++) {
            const ge_ephemeris *e = ephs[k];
            if (version == GE_RINEX_V402) {
                ge_ds_cat(&d, "> EPH ");
                sat_id(&d, sat);
                ge_ds_ch(&d, ' ');
                ge_ds_cat(&d, nav_record_type(e));
                ge_ds_ch(&d, '\n');
            }
            if (!e->glonass) {
                const ge_kepler_eph *kk = &e->k;
                ge_civil c = sat.sys == GC_BEIDOU
                                 ? ge_epoch_to_gps_civil(ge_epoch_new(gc_wrap_sub(kk->toc.sec, GE_BDT_GPS_OFFSET_S), kk->toc.frac))
                                 : ge_epoch_to_gps_civil(kk->toc);
                sat_id(&d, sat);
                civil_line(&d, c);
                fortran_d(&d, kk->af0);
                fortran_d(&d, kk->af1);
                fortran_d(&d, kk->af2);
                ge_ds_ch(&d, '\n');
                int64_t wk;
                double toe_s, toc_tow;
                if (sat.sys == GC_BEIDOU) {
                    ge_epoch_to_bdt(kk->toe, &wk, &toe_s);
                    ge_epoch_to_bdt(kk->toc, nullptr, &toc_tow);
                } else {
                    ge_epoch_to_gps(kk->toe, &wk, &toe_s);
                    ge_epoch_to_gps(kk->toc, nullptr, &toc_tow);
                }
                double week = (double)wk, iode = (double)kk->iode;
                double l6b, l6d = 0.0;
                if (sat.sys == GC_GALILEO)
                    l6b = kk->source == GE_SRC_GAL_FNAV ? 258.0 : 516.0;
                else if (sat.sys == GC_BEIDOU)
                    l6b = 0.0;
                else
                    l6b = 1.0;
                double l7a, l7c, l7d;
                if (sat.sys == GC_GALILEO) {
                    l7a = sisa_m_from_index(kk->ura_index);
                    l7c = kk->tgd[0];
                    l7d = kk->tgd[1];
                } else if (sat.sys == GC_BEIDOU) {
                    l7a = ura_m_from_index(kk->ura_index);
                    l7c = kk->tgd[0];
                    l7d = kk->tgd[1];
                } else {
                    l7a = ura_m_from_index(kk->ura_index);
                    l7c = kk->tgd[0];
                    l7d = (double)kk->iodc;
                }
                double l8b = sat.sys == GC_BEIDOU ? (double)kk->iodc : 4.0;
                row4(&d, iode, kk->crs, kk->delta_n, kk->m0);
                row4(&d, kk->cuc, kk->e, kk->cus, kk->sqrt_a);
                row4(&d, toe_s, kk->cic, kk->omega0, kk->cis);
                row4(&d, kk->i0, kk->crc, kk->omega, kk->omega_dot);
                row4(&d, kk->idot, l6b, week, l6d);
                /* RINEX 3.04/3.05 A8 et 4.02 : E1B, E5a, E5b en groupes de trois bits. */
                uint32_t health = kk->health;
                if (sat.sys == GC_GALILEO && !kk->health_rinex)
                    health = kk->source == GE_SRC_GAL_FNAV ? (health & 7u) << 3
                                                           : (health & 7u) | ((health & 56u) << 3);
                row4(&d, l7a, (double)health, l7c, l7d);
                row4(&d, toc_tow, l8b, 0.0, 0.0);
            } else {
                const ge_glo_eph *g = &e->g;
                ge_civil c = ge_epoch_to_utc(g->toe, nullptr);
                ge_ds_ch(&d, 'R');
                ge_ds_uint(&d, sat.prn, 2, true);
                civil_line(&d, c);
                fortran_d(&d, -g->taun);
                fortran_d(&d, g->gamn);
                /* La semaine UTC commence le dimanche. Le message peut précéder
                 * l'époque orbitale, y compris au changement de jour. */
                ge_epoch trame = g->tk_slot ? ge_epoch_from_glonass_tod(30.0 * (g->tk_slot - 1), g->toe, nullptr)
                                            : g->toe;
                double utc = ge_epoch_to_unix_utc(trame, nullptr) - (double)GE_GPS_EPOCH_UNIX;
                fortran_d(&d, utc - 604800.0 * floor(utc / 604800.0));
                ge_ds_ch(&d, '\n');
                double health = g->healthy ? 0.0 : 1.0;
                row4(&d, g->pos[0] / 1e3, g->vel[0] / 1e3, g->acc[0] / 1e3, health);
                row4(&d, g->pos[1] / 1e3, g->vel[1] / 1e3, g->acc[1] / 1e3, (double)g->channel);
                row4(&d, g->pos[2] / 1e3, g->vel[2] / 1e3, g->acc[2] / 1e3, (double)g->age_days);
                if (version == GE_RINEX_V305) {
                    /* A10 : drapeaux inconnus laissés blancs, indice FT inconnu = 15. */
                    ge_ds_rep(&d, ' ', 23);
                    fortran_d(&d, g->dtaun);
                    fortran_d(&d, 15.0);
                    ge_ds_rep(&d, ' ', 19);
                    ge_ds_ch(&d, '\n');
                } else if (version == GE_RINEX_V402)
                    row4(&d, 0.0, 0.0, 0.0, 0.0);
            }
        }
        free(ephs);
    }
    free(sats);
    return finish(&d, out);
}

int ge_write_rinex_nav_version(const ge_nav_store *nav, ge_rinex_version v, ge_string *out)
{
    return ge_write_rinex_nav_dated(nav, v, creation_time(), out);
}

int ge_write_rinex_nav(const ge_nav_store *nav, ge_string *out)
{
    return ge_write_rinex_nav_version(nav, GE_RINEX_V304, out);
}

/* ---- SP3 ---------------------------------------------------------------------------------------- */
static int cmp_sat(const void *a, const void *b) { return gc_sat_cmp(*(const gc_sat *)a, *(const gc_sat *)b); }

int ge_write_sp3(const ge_sp3_epoch *ep, size_t n, double interval_s, ge_string *out)
{
    if (!out || (n && !ep)) return GC_ERR_NULL;
    ge_ds d = {0};
    if (n == 0) {
        out->s = nullptr;
        out->len = 0;
        return GC_OK;
    }
    ge_civil c = ge_epoch_to_gps_civil(ep[0].t);
    int64_t week;
    double tow;
    ge_epoch_to_gps(ep[0].t, &week, &tow);
    double mjd = (double)gc_wrap_add(ep[0].t.sec, GE_GPS_EPOCH_UNIX) / 86400.0 + 40587.0;
    size_t total = 0;
    for (size_t i = 0; i < n; i++) total += ep[i].n;
    gc_sat *sats = malloc((total + 1) * sizeof *sats);
    if (!sats) return GC_ERR_NOMEM;
    size_t ns = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t k = 0; k < ep[i].n; k++) sats[ns++] = ep[i].v[k].sat;
    qsort(sats, ns, sizeof *sats, cmp_sat);
    size_t u = 0;
    for (size_t i = 0; i < ns; i++)
        if (u == 0 || gc_sat_cmp(sats[u - 1], sats[i]) != 0) sats[u++] = sats[i];
    ns = u;
    ge_ds_cat(&d, "#dP");
    ge_ds_int(&d, c.y, 4, false);
    ge_ds_ch(&d, ' ');
    ge_ds_uint(&d, c.m, 2, false);
    ge_ds_ch(&d, ' ');
    ge_ds_uint(&d, c.d, 2, false);
    ge_ds_ch(&d, ' ');
    ge_ds_uint(&d, c.h, 2, false);
    ge_ds_ch(&d, ' ');
    ge_ds_uint(&d, c.min, 2, false);
    ge_ds_ch(&d, ' ');
    ge_ds_fixed(&d, c.s, 11, 8);
    ge_ds_ch(&d, ' ');
    ge_ds_uint(&d, n, 7, false);
    ge_ds_cat(&d, " ORBIT IGS20 FIT  HUB\n");
    ge_ds_cat(&d, "## ");
    ge_ds_int(&d, week, 4, false);
    ge_ds_ch(&d, ' ');
    ge_ds_fixed(&d, tow, 15, 8);
    ge_ds_ch(&d, ' ');
    ge_ds_fixed(&d, interval_s, 14, 8);
    ge_ds_ch(&d, ' ');
    ge_ds_int(&d, gc_f64_as_i64(floor(mjd)), 5, false);
    ge_ds_ch(&d, ' ');
    ge_ds_fixed(&d, mjd - trunc(mjd), 15, 13);
    ge_ds_ch(&d, '\n');
    for (size_t i = 0; i * 17 < ns; i++) {
        if (i == 0) {
            ge_ds_cat(&d, "+  ");
            ge_ds_uint(&d, ns, 3, false);
            ge_ds_cat(&d, "   ");
        } else {
            ge_ds_cat(&d, "+        ");
        }
        for (size_t k = 0; k < 17; k++) {
            size_t q = i * 17 + k;
            if (q < ns)
                sat_id(&d, sats[q]);
            else
                ge_ds_cat(&d, "  0");
        }
        ge_ds_ch(&d, '\n');
    }
    size_t nq = (ns + 16) / 17;
    if (nq < 1) nq = 1;
    for (size_t i = 0; i < nq; i++) ge_ds_cat(&d, "++         0  0  0  0  0  0  0  0  0  0  0  0  0  0  0  0  0\n");
    ge_ds_cat(&d, "%c M  cc GPS ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n");
    ge_ds_cat(&d, "%c cc cc ccc ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n");
    ge_ds_cat(&d, "%f  1.2500000  1.025000000  0.00000000000  0.000000000000000\n");
    ge_ds_cat(&d, "%f  0.0000000  0.000000000  0.00000000000  0.000000000000000\n");
    ge_ds_cat(&d, "%i    0    0    0    0      0      0      0      0         0\n");
    ge_ds_cat(&d, "%i    0    0    0    0      0      0      0      0         0\n");
    ge_ds_cat(&d, "/* Hub de RTK Community                                              \n");
    free(sats);
    for (size_t i = 0; i < n; i++) {
        ge_civil t = ge_epoch_to_gps_civil(ep[i].t);
        ge_ds_cat(&d, "*  ");
        ge_ds_int(&d, t.y, 4, false);
        ge_ds_ch(&d, ' ');
        ge_ds_uint(&d, t.m, 2, false);
        ge_ds_ch(&d, ' ');
        ge_ds_uint(&d, t.d, 2, false);
        ge_ds_ch(&d, ' ');
        ge_ds_uint(&d, t.h, 2, false);
        ge_ds_ch(&d, ' ');
        ge_ds_uint(&d, t.min, 2, false);
        ge_ds_ch(&d, ' ');
        ge_ds_fixed(&d, t.s, 11, 8);
        ge_ds_ch(&d, '\n');
        size_t m = ep[i].n;
        const ge_sp3_sat_value **v = malloc((m + 1) * sizeof *v);
        if (!v) {
            ge_ds_free(&d);
            return GC_ERR_NOMEM;
        }
        for (size_t k = 0; k < m; k++) v[k] = &ep[i].v[k];
        for (size_t a = 1; a < m; a++)
            for (size_t b = a; b > 0 && gc_sat_cmp(v[b - 1]->sat, v[b]->sat) > 0; b--) {
                const ge_sp3_sat_value *x = v[b];
                v[b] = v[b - 1];
                v[b - 1] = x;
            }
        for (size_t k = 0; k < m; k++) {
            ge_ds_ch(&d, 'P');
            sat_id(&d, v[k]->sat);
            ge_ds_fixed(&d, v[k]->pos[0] / 1e3, 14, 6);
            ge_ds_fixed(&d, v[k]->pos[1] / 1e3, 14, 6);
            ge_ds_fixed(&d, v[k]->pos[2] / 1e3, 14, 6);
            ge_ds_fixed(&d, v[k]->has_clk ? v[k]->clk * 1e6 : 999999.999999, 14, 6);
            ge_ds_ch(&d, '\n');
        }
        free(v);
    }
    ge_ds_cat(&d, "EOF\n");
    return finish(&d, out);
}

/* ---- Horloges -------------------------------------------------------------------------------------- */
int ge_write_clk(const ge_clk_epoch *ep, size_t n, ge_string *out)
{
    if (!out || (n && !ep)) return GC_ERR_NULL;
    ge_ds d = {0}, l = {0};
    ge_ds_pad(&l, cs("3.04"), 9, true, SIZE_MAX);
    ge_ds_rep(&l, ' ', 11);
    ge_ds_pad(&l, cs("C"), 20, false, SIZE_MAX);
    header_line_ds(&d, &l, "RINEX VERSION / TYPE");
    l = (ge_ds){0};
    ge_ds_pad(&l, cs("rtkc-hub"), 20, false, SIZE_MAX);
    ge_ds_rep(&l, ' ', 20);
    ge_ds_pad(&l, cs("20261031 000000 GPS"), 20, false, SIZE_MAX);
    header_line_ds(&d, &l, "PGM / RUN BY / DATE");
    header_line(&d, cs("GPS"), "TIME SYSTEM ID");
    header_line(&d, cs("     1    AS"), "# / TYPES OF DATA");
    header_line(&d, cs(""), "END OF HEADER");
    for (size_t i = 0; i < n; i++) {
        ge_civil c = ge_epoch_to_gps_civil(ep[i].t);
        size_t m = ep[i].n;
        const ge_clk_sat_value **v = malloc((m + 1) * sizeof *v);
        if (!v) {
            ge_ds_free(&d);
            return GC_ERR_NOMEM;
        }
        for (size_t k = 0; k < m; k++) v[k] = &ep[i].v[k];
        for (size_t a = 1; a < m; a++)
            for (size_t b = a; b > 0 && gc_sat_cmp(v[b - 1]->sat, v[b]->sat) > 0; b--) {
                const ge_clk_sat_value *x = v[b];
                v[b] = v[b - 1];
                v[b - 1] = x;
            }
        for (size_t k = 0; k < m; k++) {
            ge_ds_cat(&d, "AS ");
            sat_id(&d, v[k]->sat);
            ge_ds_cat(&d, "  ");
            ge_ds_int(&d, c.y, 4, false);
            ge_ds_ch(&d, ' ');
            ge_ds_uint(&d, c.m, 2, true);
            ge_ds_ch(&d, ' ');
            ge_ds_uint(&d, c.d, 2, true);
            ge_ds_ch(&d, ' ');
            ge_ds_uint(&d, c.h, 2, true);
            ge_ds_ch(&d, ' ');
            ge_ds_uint(&d, c.min, 2, true);
            ge_ds_ch(&d, ' ');
            ge_ds_fixed(&d, c.s, 9, 6);
            ge_ds_cat(&d, "  1   ");
            ge_ds_sci(&d, v[k]->bias, 19, 12);
            ge_ds_ch(&d, '\n');
        }
        free(v);
    }
    return finish(&d, out);
}

/* ---- SINEX BIAS ------------------------------------------------------------------------------------ */
static void sinex(ge_ds *d, ge_epoch t)
{
    ge_civil c = ge_epoch_to_gps_civil(t);
    int64_t doy = gc_wrap_add(gc_wrap_sub(ge_days_from_civil(c.y, c.m, c.d), ge_days_from_civil(c.y, 1, 1)), 1);
    int64_t sod = gc_wrap_add(gc_wrap_add((int64_t)c.h * 3600, (int64_t)c.min * 60), gc_f64_as_i64(c.s));
    ge_ds_int(d, c.y, 4, true);
    ge_ds_ch(d, ':');
    ge_ds_int(d, doy, 3, true);
    ge_ds_ch(d, ':');
    ge_ds_int(d, sod, 5, true);
}

int ge_write_bia(const ge_osb_value *osb, size_t n, ge_epoch start, ge_epoch end, ge_string *out)
{
    if (!out || (n && !osb)) return GC_ERR_NULL;
    ge_ds d = {0};
    ge_ds_cat(&d, "%=BIA 1.00 HUB ");
    sinex(&d, start);
    ge_ds_cat(&d, " HUB ");
    sinex(&d, start);
    ge_ds_ch(&d, ' ');
    sinex(&d, end);
    ge_ds_cat(&d, " A ");
    ge_ds_uint(&d, n, 8, true);
    ge_ds_ch(&d, '\n');
    ge_ds_cat(&d, "+BIAS/SOLUTION\n");
    ge_ds_cat(&d, "*BIAS SVN_ PRN STATION__ OBS1 OBS2 BIAS_START____ BIAS_END______ UNIT __ESTIMATED_VALUE____ "
                  "_STD_DEV___\n");
    for (size_t i = 0; i < n; i++) {
        const ge_osb_value *o = &osb[i];
        ge_ds_cat(&d, " OSB  ");
        ge_ds_cp(&d, letter(o->sat.sys));
        ge_ds_cat(&d, "000 ");
        sat_id(&d, o->sat);
        ge_ds_cat(&d, "           ");
        ge_ds_ch(&d, o->phase ? 'L' : 'C');
        ge_ds_uint(&d, o->sig.band, 0, false);
        ge_ds_cp(&d, o->sig.attr);
        ge_ds_cat(&d, "       ");
        sinex(&d, start);
        ge_ds_ch(&d, ' ');
        sinex(&d, end);
        ge_ds_cat(&d, " ns   ");
        ge_ds_fixed(&d, o->ns, 21, 4);
        ge_ds_ch(&d, ' ');
        ge_ds_fixed(&d, 0.01, 11, 4);
        ge_ds_ch(&d, '\n');
    }
    ge_ds_cat(&d, "-BIAS/SOLUTION\n");
    ge_ds_cat(&d, "%=ENDBIA\n");
    return finish(&d, out);
}
