/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rinex.rs, parties synchrones (voir st_rinex.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "station/st_provenance.h"
#include "station/st_rinex.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include <openssl/evp.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_msm.h"
#include "gnss_engine/ge_crinex.h"
#include "gnss_engine/ge_products.h"
#include "station/st_files.h"
#include "st_rinex_compte.h"
#include "st_util.h"

#define PROGRAM "mp-station " ST_RINEX_PKG_VERSION
#define ST_RINEX_PKG_VERSION ST_VERSION

/* ---- Erreurs ---------------------------------------------------------------------------- */
static int fail(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return err->oom ? -2 : -1;
}

/* Erreur système : texte de `std::io::Error` (« … (os error N) »). */
static int ioerr(ge_ds *err, int e)
{
    if (e < 0) e = -e;
    if (e == ENOMEM) return -2;
    st_ds_printf(err, "%s (os error %d)", strerror(e), e);
    return err->oom ? -2 : -3;
}

static int iomsg(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return err->oom ? -2 : -3;
}

/* ---- Dates (chrono) --------------------------------------------------------------------- */
/* Jours depuis 1970 → date civile (Howard Hinnant). */
static void civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (unsigned)(doy - (153 * mp + 2) / 5 + 1);
    *m = (unsigned)(mp < 10 ? mp + 3 : mp - 9);
    *y = yy + (*m <= 2);
}

static bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

typedef struct {
    int64_t y;
    unsigned m, d, h, mi, yday;
} civil;

/* `DateTime::from_timestamp(secs, 0)` : faux hors de la plage de chrono. */
static bool from_timestamp(int64_t secs, civil *c)
{
    int64_t days = secs / 86400, rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    /* NaiveDate (chrono 0.4.45) : années -262143 à +262142. */
    if (days < -96465658 - 1000 || days > 95026237 + 1000) return false;
    civil_from_days(days, &c->y, &c->m, &c->d);
    if (c->y < -262143 || c->y > 262142) return false;
    c->h = (unsigned)(rem / 3600);
    c->mi = (unsigned)(rem % 3600 / 60);
    static const unsigned cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    c->yday = cum[c->m - 1] + c->d + (c->m > 2 && leap(c->y));
    return true;
}

static civil ts_or_default(int64_t secs)
{
    civil c;
    if (!from_timestamp(secs, &c)) c = (civil){1970, 1, 1, 0, 0, 1};
    return c;
}

/* `%Y` de chrono. */
static void put_year(ge_ds *d, int64_t y)
{
    if (y >= 0 && y <= 9999)
        st_ds_printf(d, "%04lld", (long long)y);
    else
        st_ds_printf(d, "%+05lld", (long long)y);
}

/* ---- Noms ------------------------------------------------------------------------------- */
void st_marker_from(ge_ds *d, const char *id, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k < 4;) {
        unsigned char c = (unsigned char)id[i];
        if (c < 0x80) {
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
                ge_ds_ch(d, (char)(c >= 'a' && c <= 'z' ? c - 32 : c));
                k++;
            }
            i++;
        } else {
            i++; /* caractère non ASCII : jamais alphanumérique ASCII */
            while (i < n && ((unsigned char)id[i] & 0xC0) == 0x80) i++;
        }
    }
    for (; k < 4; k++) ge_ds_ch(d, 'X');
    ge_ds_cat(d, "00FRA");
}

/* « -<n> » à partir de la deuxième partie (propre au C), sinon rien. */
static void put_part(ge_ds *d, unsigned part)
{
    if (part > 1) st_ds_printf(d, "-%u", part);
}

static void part_names(const char *marker, int64_t start, st_rinex_period period, double interval_s, unsigned part,
                       ge_ds *obs, ge_ds *nav)
{
    civil c = ts_or_default(start);
    ge_ds stamp = {0};
    put_year(&stamp, c.y);
    st_ds_printf(&stamp, "%03u%02u%02u", c.yday, c.h, c.mi);
    ge_ds per = {0};
    ge_ds_cat(&per, period == ST_RINEX_HOURLY ? "01H" : "01D");
    put_part(&per, part);
    const char *pt = per.s ? per.s : "";
    ge_ds step = {0};
    if (interval_s >= 1.0) {
        /* `interval_s.round() as u32` : saturant. */
        double r = round(interval_s);
        uint32_t u = r >= 4294967295.0 ? UINT32_MAX : (uint32_t)r;
        /* Deux chiffres et une unité. Ne pas arrondir un pas atypique à la minute. */
        if (u < 100) st_ds_printf(&step, "%02uS", u);
        else if (r == interval_s && u % 60 == 0 && u / 60 < 100) st_ds_printf(&step, "%02uM", u / 60);
        else if (r == interval_s && u % 3600 == 0 && u / 3600 < 100) st_ds_printf(&step, "%02uH", u / 3600);
        else ge_ds_cat(&step, "00U");
    } else {
        ge_ds_cat(&step, "00U");
    }
    if (obs) st_ds_printf(obs, "%s_R_%s_%s_%s_MO.rnx", marker, stamp.s ? stamp.s : "", pt, step.s ? step.s : "");
    if (nav) st_ds_printf(nav, "%s_R_%s_%s_MN.rnx", marker, stamp.s ? stamp.s : "", pt);
    ge_ds_free(&stamp);
    ge_ds_free(&per);
    ge_ds_free(&step);
}

void st_rinex_file_names(const char *marker, int64_t start, st_rinex_period period, double interval_s, ge_ds *obs,
                         ge_ds *nav)
{
    part_names(marker, start, period, interval_s, 1, obs, nav);
}

void st_rinex_obs_file_name(const st_rinex_settings *c, int64_t start, ge_ds *out)
{
    ge_ds o = {0};
    part_names(c->marker, start, c->period, c->interval_s, c->part, &o, nullptr);
    if (c->hatanaka) {
        /* `replace("_MO.rnx", "_MO.crx")` : toutes les occurrences. */
        const char *p = o.s ? o.s : "";
        const char *q;
        while ((q = strstr(p, "_MO.rnx"))) {
            ge_ds_catn(out, p, (size_t)(q - p));
            ge_ds_cat(out, "_MO.crx");
            p = q + 7;
        }
        ge_ds_cat(out, p);
    } else if (o.len) {
        ge_ds_catn(out, o.s, o.len);
    }
    if (o.oom) out->oom = true;
    ge_ds_free(&o);
}

void st_rinex_day_of(int64_t start, ge_ds *out)
{
    civil c = ts_or_default(start);
    put_year(out, c.y);
    st_ds_printf(out, "%02u%02u", c.m, c.d);
}

/* `Path::join` : un composant absolu remplace le chemin. */
static void join(ge_ds *d, const char *a, const char *b)
{
    if (b[0] == '/' || !a[0]) {
        ge_ds_cat(d, b);
        return;
    }
    ge_ds_cat(d, a);
    if (a[strlen(a) - 1] != '/') ge_ds_ch(d, '/');
    ge_ds_cat(d, b);
}

static void day_dir(const st_rinex_settings *c, int64_t start, ge_ds *out)
{
    ge_ds day = {0};
    st_rinex_day_of(start, &day);
    join(out, c->dir, day.s ? day.s : "");
    ge_ds_free(&day);
}

static void spool_name(ge_ds *d, int64_t start, unsigned part)
{
    st_ds_printf(d, ".spool-%lld", (long long)start);
    put_part(d, part);
    ge_ds_cat(d, ".rtcm");
}

void st_rinex_spool_path(const st_rinex_settings *c, int64_t start, ge_ds *out)
{
    ge_ds d = {0}, n = {0};
    day_dir(c, start, &d);
    spool_name(&n, start, c->part);
    join(out, d.s ? d.s : "", n.s ? n.s : "");
    if (d.oom || n.oom) out->oom = true;
    ge_ds_free(&d);
    ge_ds_free(&n);
}

/* `f as i64` (saturant, NaN → 0). */
static int64_t sat_i64(double f)
{
    if (isnan(f)) return 0;
    if (f >= 9223372036854775807.0) return INT64_MAX;
    if (f <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)f;
}

static int64_t rem_euclid(int64_t a, int64_t b)
{
    int64_t r = a % b;
    return r < 0 ? r + b : r;
}

int64_t st_rinex_period_start(ge_epoch t, st_rinex_period period)
{
    int64_t u = sat_i64(floor(ge_epoch_to_unix_utc(t, nullptr)));
    return u - rem_euclid(u, period == ST_RINEX_HOURLY ? 3600 : 86400);
}

static double frem_euclid(double a, double b)
{
    double r = fmod(a, b);
    return r < 0.0 ? r + fabs(b) : r;
}

bool st_rinex_keep(const st_rinex_settings *c, const ge_epoch_obs *e, const ge_epoch *last)
{
    if (c->interval_s >= 1.0) {
        int64_t week;
        double tow;
        ge_epoch_to_gps(e->t, &week, &tow);
        double rem = frem_euclid(tow, c->interval_s);
        if (rem > 0.05 && c->interval_s - rem > 0.05) return false;
    }
    return e->n_sats != 0 && (!last || fabs(ge_epoch_diff(*last, e->t)) >= 1e-3);
}

static void expected_files(const st_rinex_settings *c, int64_t start, ge_ds *day, ge_ds files[2])
{
    st_rinex_day_of(start, day);
    ge_ds o = {0}, n = {0};
    part_names(c->marker, start, c->period, c->interval_s, c->part, nullptr, &n);
    st_rinex_obs_file_name(c, start, &o);
    ge_ds *src[2] = {&o, &n};
    for (int k = 0; k < 2; k++) {
        ge_ds dd = {0}, f = {0};
        join(&dd, c->dir, day->s ? day->s : "");
        ge_ds_cat(&f, src[k]->s ? src[k]->s : "");
        if (c->gzip) ge_ds_cat(&f, ".gz");
        join(&files[k], dd.s ? dd.s : "", f.s ? f.s : "");
        ge_ds_free(&dd);
        ge_ds_free(&f);
    }
    ge_ds_free(&o);
    ge_ds_free(&n);
}

void st_rinex_published_files(const st_rinex_settings *c, int64_t start, bool navigation, ge_ds *day, ge_ds files[2],
                              size_t *n)
{
    expected_files(c, start, day, files);
    *n = 2;
    if (!navigation) {
        ge_ds_free(&files[1]);
        *n = 1;
    }
}

void st_rinex_period_files(const st_rinex_settings *c, int64_t start, ge_ds *day, ge_ds files[2], size_t *n)
{
    ge_ds all[2] = {{0}, {0}};
    expected_files(c, start, day, all);
    *n = 0;
    for (int k = 0; k < 2; k++) {
        struct stat st;
        if (all[k].s && stat(all[k].s, &st) == 0 && S_ISREG(st.st_mode))
            files[(*n)++] = all[k];
        else
            ge_ds_free(&all[k]);
    }
}

bool st_rinex_recovery_start(const char *name, const char *day, int64_t now, st_rinex_period period, int64_t *out)
{
    size_t n = strlen(name);
    if (n < 12 || strncmp(name, ".spool-", 7) || strcmp(name + n - 5, ".rtcm")) return false;
    const char *v = name + 7;
    size_t vn = n - 12;
    if (vn == 0 || vn > 19) return false;
    int64_t start = 0;
    for (size_t i = 0; i < vn; i++) {
        if (v[i] < '0' || v[i] > '9') return false;
        if (ckd_mul(&start, start, 10) || ckd_add(&start, start, v[i] - '0')) return false;
    }
    int64_t step = period == ST_RINEX_HOURLY ? 3600 : 86400;
    if (start >= now || rem_euclid(start, step) != 0) return false;
    char canon[48];
    snprintf(canon, sizeof canon, ".spool-%lld.rtcm", (long long)start);
    if (strcmp(canon, name)) return false;
    civil c;
    if (!from_timestamp(start, &c)) return false;
    ge_ds d = {0};
    put_year(&d, c.y);
    st_ds_printf(&d, "%02u%02u", c.m, c.d);
    bool ok = d.s && !strcmp(d.s, day);
    ge_ds_free(&d);
    if (ok) *out = start;
    return ok;
}

/* Tampon d'une partie : « .spool-<début>.rtcm » (Rust) ou « .spool-<début>-<n>.rtcm », n de 2 à
 * ST_RINEX_PARTS_MAX sans zéro devant. */
static bool recovery_part(const char *name, const char *day, int64_t now, st_rinex_period period, int64_t *start,
                          unsigned *part)
{
    *part = 1;
    if (st_rinex_recovery_start(name, day, now, period, start)) return true;
    if (strncmp(name, ".spool-", 7)) return false;
    const char *dash = strchr(name + 7, '-');
    char base[48];
    unsigned k = 0;
    size_t i = 1;
    if (!dash || (size_t)(dash - name) + 6 > sizeof base) return false;
    for (; i < 5 && dash[i] >= '0' && dash[i] <= '9'; i++) k = 10 * k + (unsigned)(dash[i] - '0');
    if (dash[1] == '0' || k < 2 || k > ST_RINEX_PARTS_MAX || strcmp(dash + i, ".rtcm")) return false;
    snprintf(base, sizeof base, "%.*s.rtcm", (int)(dash - name), name);
    *part = k;
    return st_rinex_recovery_start(base, day, now, period, start);
}

bool st_ymd8_valid(const char *s, size_t n)
{
    if (n != 8) return false;
    for (size_t k = 0; k < 8; k++)
        if (s[k] < '0' || s[k] > '9') return false;
    int y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    int m = (s[4] - '0') * 10 + (s[5] - '0');
    int dd = (s[6] - '0') * 10 + (s[7] - '0');
    static const int mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12 || dd < 1) return false;
    int lim = mdays[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) lim = 29;
    return dd <= lim;
}

/* « -<n> », n de 2 à `max` sans zéro devant : avance *s et rend vrai ; rien de tel : vrai sans avancer. */
static bool suite_n(const char **s, unsigned max)
{
    if (**s != '-') return true;
    const char *p = *s + 1;
    unsigned k = 0;
    size_t i = 0;
    for (; i < 4 && p[i] >= '0' && p[i] <= '9'; i++) k = 10 * k + (unsigned)(p[i] - '0');
    if (p[0] == '0' || k < 2 || k > max) return false;
    *s = p + i;
    return true;
}

/* Deux chiffres, `max` au plus ; -1 sinon. */
static int deux(const char *s, int max)
{
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return -1;
    int v = 10 * (s[0] - '0') + s[1] - '0';
    return v <= max ? v : -1;
}

/* Identifiant de 36 caractères (8-4-4-4-12, chiffres hexadécimaux minuscules) au début de `s` ? */
static bool uuid_ici(const char *s)
{
    for (size_t k = 0; k < 36; k++)
        if (k == 8 || k == 13 || k == 18 || k == 23 ? s[k] != '-' : !s[k] || !strchr("0123456789abcdef", s[k])) return false;
    return true;
}

static const char *apres(const char *s, const char *debut)
{
    size_t n = strlen(debut);
    return strncmp(s, debut, n) ? nullptr : s + n;
}

/* « <marker>_R_<AAAAJJJHHMM>_01D_30S_MO.rnx.gz » et ses variantes (part_names), le jour `day`. */
static bool nom_rinex(const char *nom, const char *day, const char *marker)
{
    static const int avant[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const char *s = marker[0] ? apres(nom, marker) : nullptr;
    int y = deux(day, 99) * 100 + deux(day + 2, 99), m = deux(day + 4, 12);
    char date[32];
    if (m < 1) return false;
    snprintf(date, sizeof date, "_R_%04d%03d", y, avant[m - 1] + deux(day + 6, 31) + (m > 2 && leap(y)));
    if (!s || !(s = apres(s, date))) return false;
    int h = deux(s, 23);
    if (h < 0 || !(s = apres(s + 2, "00_01")) || (*s != 'H' && (*s != 'D' || h))) return false;
    s++;
    if (!suite_n(&s, ST_RINEX_PARTS_MAX)) return false;
    const char *f = apres(s, "_MN.rnx");
    if (!f && *s == '_' && deux(s + 1, 99) >= 0 && s[3] && strchr("SMHU", s[3]) && (s[3] != 'U' || !deux(s + 1, 99))) {
        f = apres(s + 4, "_MO.rnx");
        if (!f) f = apres(s + 4, "_MO.crx");
    }
    return f && (!*f || !strcmp(f, ".gz"));
}

bool st_rinex_day_file_ours(const char *nom, const char *day, const char *marker)
{
    if (!st_ymd8_valid(day, strlen(day))) return false;
    const char *s;
    if (deux(nom, 23) >= 0) { /* st_chaines.c, pick_hour_file */
        s = nom + 2;
        return suite_n(&s, 999) && !strcmp(s, ".rtcm3");
    }
    if ((s = apres(nom, "heure-inconnue-"))) /* st_attente_put_aside */
        return !strcmp(s, "0.rtcm3") || (uuid_ici(s) && !strcmp(s + 36, ".rtcm3"));
    if ((s = apres(nom, ".station-"))) return uuid_ici(s) && !strcmp(s + 36, ".tmp"); /* st_ad_publish */
    if (!strncmp(nom, ".spool-", 7)) {
        char tampon[64];
        size_t n = strlen(nom);
        bool meta = n > 5 && !strcmp(nom + n - 5, ".meta");
        int64_t debut;
        unsigned partie;
        if (n >= sizeof tampon) return false;
        snprintf(tampon, sizeof tampon, "%.*s%s", (int)(meta ? n - 5 : n), nom, meta ? ".rtcm" : "");
        return recovery_part(tampon, day, INT64_MAX, ST_RINEX_HOURLY, &debut, &partie);
    }
    return nom_rinex(nom, day, marker);
}

/* ---- Types d'observation, en-tête ------------------------------------------------------- */
static bool gs_set(ge_string *g, const char *s)
{
    size_t n = strlen(s);
    g->s = nullptr;
    g->len = 0;
    if (!n) return true;
    g->s = malloc(n + 1);
    if (!g->s) return false;
    memcpy(g->s, s, n + 1);
    g->len = n;
    return true;
}

/* `add_types` (ordre de première apparition). */
[[nodiscard]] static bool add_types(ge_rinex_obs_header *h, const ge_epoch_obs *e)
{
    for (size_t i = 0; i < e->n_sats; i++) {
        const ge_sat_obs *so = &e->sats[i];
        if (ge_rinex_obs_header_add_sys(h, so->sat.sys) != GC_OK) return false;
        for (size_t j = 0; j < so->n_signals; j++) {
            const ge_obs_signal *sg = &so->signals[j];
            const struct {
                char k;
                bool present;
            } kinds[4] = {{'C', sg->has_code}, {'L', sg->has_phase}, {'D', sg->has_doppler}, {'S', sg->has_cnr}};
            for (int q = 0; q < 4; q++) {
                if (!kinds[q].present) continue;
                ge_ds name = {0};
                ge_ds_ch(&name, kinds[q].k);
                st_ds_printf(&name, "%u", (unsigned)sg->sig.band);
                ge_ds_cp(&name, sg->sig.attr);
                if (name.oom) {
                    ge_ds_free(&name);
                    return false;
                }
                const ge_obs_types *t = ge_rinex_obs_types(h, so->sat.sys);
                bool have = false;
                for (size_t r = 0; t && r < t->n && !have; r++)
                    have = t->types[r].len == name.len && !memcmp(t->types[r].s, name.s, name.len);
                int rc = have ? GC_OK : ge_rinex_obs_header_add_type(h, so->sat.sys, name.s, name.len);
                ge_ds_free(&name);
                if (rc != GC_OK) return false;
            }
        }
    }
    return true;
}

static int str_cmp(const void *a, const void *b)
{
    const ge_string *x = a, *y = b;
    size_t n = x->len < y->len ? x->len : y->len;
    int c = n ? memcmp(x->s, y->s, n) : 0;
    if (c) return c;
    return (x->len > y->len) - (x->len < y->len);
}

static void sort_types(ge_rinex_obs_header *h)
{
    for (size_t i = 0; i < h->n_obs_types; i++)
        if (h->obs_types[i].n > 1) qsort(h->obs_types[i].types, h->obs_types[i].n, sizeof(ge_string), str_cmp);
}

static bool has_glo(const ge_rinex_obs_header *h, gc_sat s)
{
    for (size_t i = 0; i < h->n_glo_channels; i++)
        if (h->glo_channels[i].sat.sys == s.sys && h->glo_channels[i].sat.prn == s.prn) return true;
    return false;
}

/* `header_for(cfg, obs_types, nav)` : types déjà ajoutés dans *h (ou vide). */
[[nodiscard]] static bool header_for(const st_rinex_settings *c, const ge_nav_store *nav, ge_rinex_obs_header *h)
{
    const st_station_rewrite *st = c->station;
    h->version = c->version;
    bool ok = gs_set(&h->marker, c->marker) && gs_set(&h->receiver_type, st && st->receiver ? st->receiver : "") &&
              gs_set(&h->antenna_type, st && st->antenna ? st->antenna : "") &&
              gs_set(&h->antenna_serial, st && st->antenna_serial ? st->antenna_serial : "") &&
              gs_set(&h->program, PROGRAM) && gs_set(&h->agency, st_prov_texte("Station de RTK Community", "RTKC Station"));
    if (!ok) return false;
    h->has_approx_xyz = st && st_station_position_ecef(st, h->approx_xyz);
    h->antenna_delta_hen[0] = st && st->has_antenna_height ? st->antenna_height_m : 0.0;
    h->antenna_delta_hen[1] = h->antenna_delta_hen[2] = 0.0;
    /* La position déclarée est celle de l’ARP. APPROX POSITION désigne le repère au sol. */
    if (h->has_approx_xyz && h->antenna_delta_hen[0] != 0.0) {
        double *p = h->approx_xyz;
        gc_llh mark = gc_ecef_to_llh((gc_ecef){p[0], p[1], p[2]});
        mark.h -= h->antenna_delta_hen[0];
        gc_ecef xyz = gc_llh_to_ecef(mark);
        p[0] = xyz.x;
        p[1] = xyz.y;
        p[2] = xyz.z;
    }
    h->has_interval = c->interval_s > 0.0;
    h->interval = h->has_interval ? c->interval_s : 0.0;
    size_t total = 0;
    (void)ge_nav_store_sats(nav, nullptr, 0, &total);
    if (total) {
        gc_sat *sats = malloc(total * sizeof *sats);
        if (!sats) return false;
        size_t got = ge_nav_store_sats(nav, sats, total, &total);
        for (size_t i = 0; i < got; i++) {
            int8_t k;
            if (ge_nav_store_glo_channel(nav, sats[i], &k) == GC_OK &&
                ge_rinex_obs_header_set_glo(h, sats[i], k) != GC_OK) {
                free(sats);
                return false;
            }
        }
        free(sats);
    }
    return true;
}

/* ---- Sorties : fichier, gzip, Hatanaka -------------------------------------------------- */
typedef struct sink sink;
struct sink {
    int (*write)(sink *s, const char *p, size_t n); /* 0 ou code (-2, -3 avec texte) */
};

typedef struct {
    sink base;
    int fd;
    char buf[8192];
    size_t n;
    ge_ds *err;
    const st_rinex_settings *c;
    uint64_t depuis; /* octets écrits depuis la dernière question sur la place */
} fd_sink;

/* Place demandée au plus tous les PLACE_PAS octets : le fichier s'arrête avant de toucher à la réserve. */
#define PLACE_PAS ((uint64_t)256 * 1024)
static bool place_ok(const st_rinex_settings *c, uint64_t octets)
{
    return !c || !c->place || c->place(c->place_arg, octets);
}

uint64_t st_rinex_taille_prevue(const st_rinex_settings *c, uint64_t len)
{
    uint64_t t = c->hatanaka ? (c->gzip ? len / 2 : len * 2) : c->gzip ? len + len / 2 : len * 5;
    if (c->interval_s > 1.0) t = (uint64_t)((double)t / c->interval_s);
    return t + 65536;
}

static int fd_write_all(int fd, const char *p, size_t n, ge_ds *err)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return ioerr(err, errno);
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int fd_flush(fd_sink *s)
{
    s->depuis += s->n;
    if (s->depuis >= PLACE_PAS) {
        s->depuis = 0;
        if (!place_ok(s->c, PLACE_PAS)) return iomsg(s->err, ST_RINEX_SANS_PLACE);
    }
    int r = fd_write_all(s->fd, s->buf, s->n, s->err);
    s->n = 0;
    return r;
}

static int fd_sink_write(sink *b, const char *p, size_t n)
{
    fd_sink *s = (fd_sink *)b;
    if (s->n + n > sizeof s->buf) {
        int r = fd_flush(s);
        if (r) return r;
    }
    if (n >= sizeof s->buf) return fd_write_all(s->fd, p, n, s->err);
    memcpy(s->buf + s->n, p, n);
    s->n += n;
    return 0;
}

typedef struct {
    sink base;
    sink *next;
    z_stream z;
    bool init;
    ge_ds *err;
} gz_sink;

static int gz_pump(gz_sink *s, int flush)
{
    unsigned char out[16384];
    int zr;
    do {
        s->z.next_out = out;
        s->z.avail_out = sizeof out;
        zr = deflate(&s->z, flush);
        if (zr == Z_STREAM_ERROR) return iomsg(s->err, "erreur de compression gzip");
        size_t have = sizeof out - s->z.avail_out;
        if (have) {
            int r = s->next->write(s->next, (const char *)out, have);
            if (r) return r;
        }
    } while (s->z.avail_out == 0 || (flush == Z_FINISH && zr != Z_STREAM_END));
    return 0;
}

static int gz_sink_write(sink *b, const char *p, size_t n)
{
    gz_sink *s = (gz_sink *)b;
    while (n) {
        uInt chunk = n > 1u << 30 ? 1u << 30 : (uInt)n;
        s->z.next_in = (Bytef *)(uintptr_t)p;
        s->z.avail_in = chunk;
        int r = gz_pump(s, Z_NO_FLUSH);
        if (r) return r;
        p += chunk;
        n -= chunk;
    }
    return 0;
}

static int gz_init(gz_sink *s, sink *next, ge_ds *err)
{
    *s = (gz_sink){.base = {gz_sink_write}, .next = next, .err = err};
    if (deflateInit2(&s->z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) != Z_OK) return -2;
    s->init = true;
    /* En-tête gzip comme flate2 (`GzBuilder` : système « inconnu »). */
    static gz_header hd = {.os = 255};
    (void)deflateSetHeader(&s->z, &hd);
    return 0;
}

static int gz_finish(gz_sink *s)
{
    s->z.next_in = nullptr;
    s->z.avail_in = 0;
    return gz_pump(s, Z_FINISH);
}

static void gz_end(gz_sink *s)
{
    if (s->init) deflateEnd(&s->z);
    s->init = false;
}

typedef struct {
    sink base;
    sink *next;
    ge_crx_writer *w;
    int inner; /* code de l'écrivain intérieur */
    ge_ds *err;
} crx_sink;

static int crx_inner(void *ctx, const char *p, size_t n)
{
    crx_sink *s = ctx;
    int r = s->next->write(s->next, p, n);
    if (r) s->inner = r;
    return r ? 1 : 0;
}

static int crx_code(crx_sink *s, int rc, ge_crx_error *e)
{
    if (rc == GC_OK) return 0;
    if (rc == GC_ERR_NOMEM) return -2;
    if (s->inner) return s->inner;
    /* Erreur de compression : `std::io::Error` (classe système). */
    char buf[512];
    ge_crx_error_format(e, buf, sizeof buf);
    ge_crx_error_free(e);
    return iomsg(s->err, buf);
}

static int crx_sink_write(sink *b, const char *p, size_t n)
{
    crx_sink *s = (crx_sink *)b;
    ge_crx_error e = {0};
    return crx_code(s, ge_crx_writer_write(s->w, p, n, &e), &e);
}

/* `crx_stamp()` : programme et date UTC « %d-%b-%y %H:%M ». */
static void crx_date(char out[32])
{
    static const char *mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    civil c = ts_or_default((int64_t)ts.tv_sec);
    snprintf(out, 32, "%02u-%s-%02u %02u:%02u", c.d, mon[c.m - 1], (unsigned)(((c.y % 100) + 100) % 100), c.h, c.mi);
}

/* ---- Tampon : relecture en deux passes -------------------------------------------------- */
typedef struct {
    int fd;
    uint64_t len;
    bool *seen; /* facultatif : au moins une époque lue, gardée ou non */
    bool *no_obs; /* facultatif : que des trames entières, aucune de mesures (éphémérides seules) */
} snapshot;

typedef int (*epoch_fn)(void *ctx, const ge_epoch_obs *e);

static void take_nav(ge_feeder *f, ge_nav_store *out)
{
    *out = f->nav;
    ge_nav_store_default(&f->nav);
}

/* Message de mesures, lisible ou non par le décodeur ? */
static bool is_obs(uint16_t mt)
{
    return (mt >= 1001 && mt <= 1004) || (mt >= 1009 && mt <= 1012) || (mt >= 1071 && mt <= 1137);
}

/* Repère des dates de la relecture (écart voulu avec le Rust, qui garde le milieu de la période).
 * Un message GLONASS (MSM, 1020) ne porte que l'heure du jour. Dans un tampon journalier, le milieu
 * du jour ne dit pas de quel minuit il s'agit : l'époque de 0 h UTC du lendemain, dernière du
 * tampon, était datée du matin même. Le repère suit donc la dernière époque lue. Tampon horaire : le
 * milieu suffit toujours.
 *  - MSM : l'heure tombe entre 1 h avant cette époque et 23 h après, les époques ne reculent pas ;
 *  - 1020 : une éphéméride peut être vieille de plusieurs heures. Elle est du jour du tampon, sauf si
 *    la dernière époque est à moins de 6 h d'un minuit : le jour voisin est alors admis jusqu'à 6 h
 *    de l'autre côté de ce minuit, d'autant moins que l'époque s'en éloigne. */
typedef struct {
    bool jour;       /* tampon journalier */
    bool vu;         /* `t` : dernière époque MSM lue */
    ge_epoch milieu, t;
} reperes;

static ge_epoch repere(const reperes *r, uint16_t type)
{
    if (!r->jour || !r->vu) return r->milieu;
    if (type >= 1081 && type <= 1087) return ge_epoch_add_secs(r->t, 11.0 * 3600.0);
    if (type != 1020) return r->milieu;
    double e = ge_epoch_diff(r->t, r->milieu), six = 6.0 * 3600.0;
    return ge_epoch_add_secs(r->milieu, fabs(e) > six ? e - copysign(six, e) : 0.0);
}

/* Époque du MSM `h` prise pour repère, si elle est de la période (1 h près). */
static void repere_suivre(reperes *r, const gc_msm_header *h)
{
    uint32_t raw = h->epoch.kind == GC_EPOCH_GLONASS ? h->epoch.tod_ms : h->epoch.tow;
    ge_epoch t = ge_msm_epoch(h->constellation, raw, repere(r, h->msg_type));
    if (fabs(ge_epoch_diff(t, r->milieu)) > 13.0 * 3600.0) return;
    r->t = t;
    r->vu = true;
}

/* Premières époques GLONASS d'un tampon où rien d'autre n'est daté, dans l'ordre reçu. */
typedef struct {
    size_t n; /* 3 : trois ou plus */
    gc_msm_header h; /* la première */
    uint32_t tod[2], der; /* les deux premières, la dernière lue */
    bool entier;          /* tout le tampon est lu */
} glonass_seul;

static void glonass_suivre(glonass_seul *g, const gc_msm_header *h)
{
    g->der = h->epoch.tod_ms;
    if (g->n == 3 || (g->n && h->epoch.tod_ms == g->tod[g->n - 1])) return;
    if (!g->n) g->h = *h;
    if (g->n < 2) g->tod[g->n] = h->epoch.tod_ms;
    g->n++;
}

/* Repère d'un tampon GLONASS seul : la première époque. Le tampon d'un nouveau jour peut commencer par le
 * dernier message de la veille (amorçage ; la Station ne l'y met plus, st_rinex_run.c) : l'heure recule
 * ensuite. Ce peut aussi être la dernière du jour suivie du lendemain, qui n'y tient que jusqu'à la première
 * époque gardée (`pas`, s). Le jour de la semaine du message (Moscou, 7 = inconnu) le dit, sinon la durée. */
static void glonass_premier(reperes *r, const glonass_seul *g, double pas)
{
    if (!g->n) return;
    ge_epoch t[2];
    for (int k = 0; k < 2; k++) t[k] = ge_msm_epoch(GC_GLONASS, g->tod[g->n > 1 ? k : 0], r->milieu);
    r->t = t[0];
    r->vu = true;
    if (ge_epoch_diff(t[1], t[0]) >= 0.0) return;
    int64_t jour = sat_i64(floor((ge_epoch_to_unix_utc(t[0], nullptr) + 10800.0) / 86400.0));
    bool veille = g->h.epoch.day == rem_euclid(jour + 3, 7);
    if (!veille && g->h.epoch.day != rem_euclid(jour + 4, 7) && g->n == 3)
        veille = !g->entier || g->der < g->tod[1] || g->der - g->tod[1] > 1000.0 * fmax(pas, 1.0);
    if (veille) r->t = ge_epoch_add_secs(t[0], -86400.0);
}

/* Premier repère : le premier MSM daté par la semaine, cherché en tête du tampon (GLONASS peut
 * arriver avant lui), sinon la première époque GLONASS. */
static int repere_premier(const snapshot *sp, double pas, unsigned char *buf, size_t cap, reperes *r, ge_ds *err)
{
    size_t want = sp->len < cap ? (size_t)sp->len : cap;
    ssize_t n;
    do n = pread(sp->fd, buf, want, 0);
    while (n < 0 && errno == EINTR);
    if (n < 0) return ioerr(err, errno);
    gc_framer f;
    gc_framer_init(&f);
    int ret = gc_framer_push(&f, buf, (size_t)n) == GC_OK ? 0 : -2;
    glonass_seul glo = {.entier = sp->len <= cap};
    gc_frame fr;
    while (!ret && !r->vu && gc_framer_next_frame(&f, &fr) == GC_OK) {
        size_t po, pl;
        gc_frame_payload(fr.raw, fr.len, &po, &pl);
        gc_msm_header h;
        if (gc_decode_msm_header(fr.raw + po, pl, &h) != GC_OK) continue;
        if (h.constellation == GC_GLONASS)
            glonass_suivre(&glo, &h);
        else
            repere_suivre(r, &h);
    }
    gc_framer_free(&f);
    if (!ret && !r->vu) glonass_premier(r, &glo, pas);
    return ret;
}

/* Pertes de verrouillage (écart voulu avec le Rust, qui ne les marque jamais) : durée de
 * verrouillage du signal comparée d'une époque reçue à l'autre, même hors de l'intervalle du
 * fichier. */
typedef struct {
    gc_sat sat;
    gc_signal sig;
    uint64_t lock_ms;
    ge_epoch t;
    bool perdu; /* depuis la dernière phase écrite */
    bool ecrit; /* phase déjà écrite dans ce fichier */
} verrou;

typedef struct {
    verrou *v;
    size_t n, cap, suivant;
} verrous;

/* Plus petite durée que l'indicateur `ms` exclut (DF402 sur 4 bits, DF407 sur 10 bits) : le
 * message donne une durée minimale. Une puissance de deux peut venir des deux : la plus longue. */
static double verrou_borne(uint64_t ms)
{
    if (ms == 0) return 32.0;
    if ((ms & (ms - 1)) == 0 && ms >= 32) return ms >= 524288 ? INFINITY : 2.0 * (double)ms;
    uint64_t pas = 1;
    for (uint64_t k = ms; k >= 64; k >>= 1) pas <<= 1;
    return (double)(ms + pas);
}

/* Entrée du signal ; les époques gardent le même ordre, la recherche reprend après la dernière. */
static verrou *verrou_de(verrous *p, gc_sat sat, gc_signal sig, bool *neuf)
{
    *neuf = false;
    for (size_t k = 0; k < p->n; k++) {
        size_t i = (p->suivant + k) % p->n;
        verrou *v = &p->v[i];
        if (v->sat.sys == sat.sys && v->sat.prn == sat.prn && gc_signal_eq(v->sig, sig)) {
            p->suivant = i + 1;
            return v;
        }
    }
    if (p->n == p->cap) {
        size_t nc = p->cap ? 2 * p->cap : 128;
        verrou *v = realloc(p->v, nc * sizeof *v);
        if (!v) return nullptr;
        p->v = v;
        p->cap = nc;
    }
    *neuf = true;
    p->v[p->n] = (verrou){.sat = sat, .sig = sig};
    return &p->v[p->n++];
}

/* Perte : la durée baisse, ou le signal n'a pas pu rester verrouillé depuis la fois d'avant.
 * Durée inchangée : indicateur plafonné ou absent du récepteur, rien à en dire. Après une absence plus
 * longue que la durée annoncée, rien ne prouve que le signal a tenu (le plafond du récepteur n'est pas
 * dans le flux) : la perte possible est marquée, c'est le sens du LLI. */
static bool verrous_suivre(verrous *p, ge_epoch_obs *e, bool ecrite)
{
    for (size_t i = 0; i < e->n_sats; i++) {
        ge_sat_obs *so = &e->sats[i];
        for (size_t k = 0; k < so->n_signals; k++) {
            ge_obs_signal *x = &so->signals[k];
            if (!x->has_lock) continue;
            bool neuf;
            verrou *v = verrou_de(p, so->sat, x->sig, &neuf);
            if (!v) return false;
            double dt = neuf ? 0.0 : ge_epoch_diff(e->t, v->t) * 1e3;
            if (dt > 0.0 && x->lock_ms != v->lock_ms)
                v->perdu = v->perdu || x->lock_ms < v->lock_ms || verrou_borne(x->lock_ms) <= dt;
            v->lock_ms = x->lock_ms;
            v->t = e->t;
            if (!ecrite || !x->has_phase) continue;
            x->slip = x->slip || (v->perdu && v->ecrit);
            v->perdu = false;
            v->ecrit = true;
        }
    }
    return true;
}

/* Canaux GLONASS de `nav` donnés au décodeur avant la relecture (écart voulu avec le Rust, qui les
 * attend du tampon) : sans canal, un MSM4 ou MSM6 GLONASS perd sa phase jusqu'au premier 1020. */
static bool canaux_connus(ge_feeder *f, const ge_nav_store *nav)
{
    size_t total = 0;
    (void)ge_nav_store_sats(nav, nullptr, 0, &total);
    if (!total) return true;
    gc_sat *sats = malloc(total * sizeof *sats);
    ge_glo_channel *ch = malloc(total * sizeof *ch);
    if (!sats || !ch) {
        free(sats);
        free(ch);
        return false;
    }
    size_t got = ge_nav_store_sats(nav, sats, total, &total), n = 0;
    for (size_t i = 0; i < got; i++) {
        int8_t k;
        if (ge_nav_store_glo_channel(nav, sats[i], &k) == GC_OK) ch[n++] = (ge_glo_channel){sats[i], k};
    }
    free(sats);
    f->channels = ch;
    f->n_channels = n;
    f->cap_channels = total;
    return true;
}

/* Époque rendue par le décodeur : passée à `fn` si elle est de la période et de l'intervalle. */
typedef struct {
    const st_rinex_settings *c;
    int64_t start;
    bool has_last;
    ge_epoch last;
    verrous *ver; /* nullptr : pertes de verrouillage non suivies */
    epoch_fn fn;
    void *ctx;
} relecture;

static int relue(relecture *l, ge_epoch_obs *e)
{
    bool prise = st_rinex_period_start(e->t, l->c->period) == l->start &&
                 st_rinex_keep(l->c, e, l->has_last ? &l->last : nullptr);
    if (l->ver && !verrous_suivre(l->ver, e, prise)) return -2;
    if (!prise) return 0;
    l->has_last = true;
    l->last = e->t;
    return l->fn(l->ctx, e);
}

/* `replay` : rend la navigation lue et l'empreinte SHA-256 du tampon. `canaux` : canaux GLONASS
 * déjà connus ; `sauts` : pertes de verrouillage marquées dans les époques passées à `fn`. */
static int replay(const st_rinex_settings *c, const snapshot *sp, int64_t start, const ge_nav_store *canaux,
                  bool sauts, epoch_fn fn, void *ctx, ge_nav_store *nav_out, unsigned char digest[32], ge_ds *err)
{
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    if (!md || EVP_DigestInit_ex(md, EVP_sha256(), nullptr) != 1) {
        EVP_MD_CTX_free(md);
        return -2;
    }
    ge_feeder feeder;
    ge_feeder_replay(&feeder);
    gc_framer ident;
    gc_framer_init(&ident);
    bool have_id = false, obs = false;
    uint64_t framed = 0;
    uint16_t station_id = 0;
    int64_t half = c->period == ST_RINEX_HOURLY ? 1800 : 43200;
    reperes rep = {.jour = c->period == ST_RINEX_DAILY,
                   .milieu = ge_epoch_from_unix_utc((double)(start + half), nullptr)};
    verrous ver = {0};
    relecture l = {.c = c, .start = start, .ver = sauts ? &ver : nullptr, .fn = fn, .ctx = ctx};
    unsigned char *buf = malloc(64 * 1024);
    int ret = 0;
    if (!buf || !canaux_connus(&feeder, canaux)) {
        ret = -2;
        goto out;
    }
    if (rep.jour && (ret = repere_premier(sp, c->interval_s, buf, 64 * 1024, &rep, err))) goto out;
    uint64_t off = 0;
    for (;;) {
        size_t want = 64 * 1024;
        if (sp->len - off < want) want = (size_t)(sp->len - off);
        ssize_t n = 0;
        if (want) {
            n = pread(sp->fd, buf, want, (off_t)off);
            if (n < 0) {
                if (errno == EINTR) continue;
                ret = ioerr(err, errno);
                goto out;
            }
        }
        if (n == 0) break;
        off += (uint64_t)n;
        if (EVP_DigestUpdate(md, buf, (size_t)n) != 1) {
            ret = -2;
            goto out;
        }
        if (gc_framer_push(&ident, buf, (size_t)n) != GC_OK) {
            ret = -2;
            goto out;
        }
        gc_frame fr;
        /* Trame par trame : chacune a son repère de date. */
        while (gc_framer_next_frame(&ident, &fr) == GC_OK) {
            size_t po, pl;
            gc_frame_payload(fr.raw, fr.len, &po, &pl);
            ge_epoch now = repere(&rep, gc_msg_type(fr.raw + po, pl));
            gc_msm_header h;
            framed += fr.len;
            obs = obs || is_obs(gc_msg_type(fr.raw + po, pl));
            if (gc_decode_msm_header(fr.raw + po, pl, &h) == GC_OK) {
                if (have_id) {
                    if (h.station_id != station_id) {
                        ret = fail(err, "identifiants MSM différents dans la période RINEX : tampon conservé");
                        goto out;
                    }
                } else {
                    have_id = true;
                    station_id = h.station_id;
                }
                repere_suivre(&rep, &h);
            }
            ge_epoch_obs *eps = nullptr;
            size_t ne = 0;
            if (ge_feeder_push(&feeder, fr.raw, fr.len, now, &eps, &ne) != GC_OK) ret = -2;
            if (ne && sp->seen) *sp->seen = true;
            for (size_t i = 0; i < ne; i++) {
                if (!ret) ret = relue(&l, &eps[i]);
                ge_epoch_obs_free(&eps[i]);
            }
            free(eps);
            if (ret) goto out;
        }
    }
    if (off != sp->len) {
        ret = fail(err, "tampon tronque pendant lecture");
        goto out;
    }
    ge_epoch_obs e;
    while (ge_feeder_flush(&feeder, &e)) {
        if (sp->seen) *sp->seen = true;
        if (!ret) ret = relue(&l, &e);
        ge_epoch_obs_free(&e);
    }
    if (ret) goto out;
    unsigned int dl = 0;
    if (EVP_DigestFinal_ex(md, digest, &dl) != 1) {
        ret = -2;
        goto out;
    }
    if (nav_out) take_nav(&feeder, nav_out);
    if (sp->no_obs) *sp->no_obs = !obs && framed == sp->len;
out:
    free(buf);
    free(ver.v);
    gc_framer_free(&ident);
    ge_feeder_free(&feeder);
    EVP_MD_CTX_free(md);
    return ret;
}

/* Première passe : types, canaux GLONASS, première époque. */
typedef struct {
    ge_rinex_obs_header *h;
    ge_glo_channel *glo;
    size_t n_glo, cap_glo;
    bool has_first;
    ge_epoch first;
    uint64_t sans_canal; /* satellites GLONASS vus sans canal, bit = numéro */
} pass1;

static int pass1_fn(void *ctx, const ge_epoch_obs *e)
{
    pass1 *p = ctx;
    if (!p->has_first) {
        p->has_first = true;
        p->first = e->t;
    }
    if (!add_types(p->h, e)) return -2;
    for (size_t i = 0; i < e->n_sats; i++) {
        const ge_sat_obs *so = &e->sats[i];
        if (so->sat.sys != GC_GLONASS) continue;
        if (!so->has_glo_channel) {
            if (so->sat.prn < 64) p->sans_canal |= UINT64_C(1) << so->sat.prn;
            continue;
        }
        bool have = false;
        for (size_t k = 0; k < p->n_glo && !have; k++)
            have = p->glo[k].sat.sys == so->sat.sys && p->glo[k].sat.prn == so->sat.prn;
        if (have) continue;
        if (p->n_glo == p->cap_glo) {
            size_t nc = p->cap_glo ? 2 * p->cap_glo : 16;
            ge_glo_channel *g = realloc(p->glo, nc * sizeof *g);
            if (!g) return -2;
            p->glo = g;
            p->cap_glo = nc;
        }
        p->glo[p->n_glo++] = (ge_glo_channel){so->sat, so->glo_channel};
    }
    return 0;
}

/* Première passe à refaire : un canal appris dans le tampon manquait à des observations déjà lues, dont
 * la phase n'est pas dans les types (cas du 1020 reçu après elles, à la reprise d'un tampon). */
static bool canal_tardif(const pass1 *p, const ge_nav_store *nav)
{
    int8_t k;
    for (uint8_t n = 0; n < 64; n++)
        if ((p->sans_canal >> n & 1) && ge_nav_store_glo_channel(nav, gc_sat_new(GC_GLONASS, n), &k) == GC_OK)
            return true;
    return false;
}

/* Seconde passe : lignes d'époque vers la sortie. */
typedef struct {
    const ge_rinex_obs_header *h;
    sink *out;
    ge_string line;
    uint64_t epochs;
} pass2;

static int pass2_fn(void *ctx, const ge_epoch_obs *e)
{
    pass2 *p = ctx;
    ge_string_free(&p->line);
    if (ge_rinex_obs_epoch(p->h, e, &p->line) != GC_OK) return -2;
    if (!p->line.len) return 0;
    p->epochs++;
    return p->out->write(p->out, p->line.s, p->line.len);
}

typedef struct {
    const st_rinex_settings *c;
    const snapshot *sp;
    int64_t start;
    const ge_rinex_obs_header *h;
    const ge_nav_store *nav;
    const ge_epoch *first;
    const unsigned char *digest;
    ge_ds *err;
    int code; /* code de l'erreur (rendue par publish) */
    st_rinex_timing *tm;
    uint64_t epochs;
} emit_ctx;

/* `emit_spool` vers `out`. */
static int emit_spool(emit_ctx *x, sink *out)
{
    ge_string hd = {0};
    if (ge_rinex_obs_header_text(x->h, x->first, &hd) != GC_OK) return -2;
    int r = hd.len ? out->write(out, hd.s, hd.len) : 0;
    ge_string_free(&hd);
    if (r) return r;
    pass2 p = {.h = x->h, .out = out};
    unsigned char d2[32];
    r = replay(x->c, x->sp, x->start, x->nav, true, pass2_fn, &p, nullptr, d2, x->err);
    x->epochs = p.epochs;
    ge_string_free(&p.line);
    if (r) return r;
    if (memcmp(d2, x->digest, 32)) return fail(x->err, "tampon modifie entre les deux passes");
    return 0;
}

/* La réécriture périodique du jour en cours et la clôture passent ici.
 * Les époques comptées sont les lignes de la seconde passe, après le
 * filtrage de la période et du pas. Le fichier ne sera renommé qu'après. */
static void note_epochs(int fd, const emit_ctx *x)
{
    if (x->c->voisine && !st_mode_herite()) (void)fsetxattr(fd, ST_RINEX_VOISINE, "1", 1, 0);
    double step = x->c->interval_s;
    if (x->c->period != ST_RINEX_DAILY || !(step >= 1 && step <= 3600) ||
        x->start < 0 || x->start % 86400 || st_mode_herite()) return;
    struct stat st;
    if (fstat(fd, &st) || st.st_size <= 0) return;
    st_rinex_compte c = {.debut_utc = (uint64_t)x->start, .epoques = x->epochs,
                         .attendues = (uint64_t)ceil(86400.0 / step), .taille = (uint64_t)st.st_size,
                         .secondes = (uint64_t)st.st_mtim.tv_sec, .nanos = (uint64_t)st.st_mtim.tv_nsec};
    (void)fsetxattr(fd, ST_RINEX_COMPTE, &c, sizeof c, 0);
}

static int publish_writer(int fd, void *ctx)
{
    emit_ctx *x = ctx;
    st_rinex_timing_enter(x->tm, ST_RXP_ECRITURE);
    fd_sink fs = {.base = {fd_sink_write}, .fd = fd, .err = x->err, .c = x->c};
    gz_sink gz = {0};
    crx_sink cx = {0};
    sink *top = &fs.base;
    int r = 0;
    if (x->c->gzip) {
        r = gz_init(&gz, top, x->err);
        if (r) goto out;
        top = &gz.base;
    }
    if (x->c->hatanaka) {
        char date[32];
        crx_date(date);
        cx = (crx_sink){.base = {crx_sink_write}, .next = top, .err = x->err};
        if (ge_crx_writer_new(crx_inner, &cx, PROGRAM, strlen(PROGRAM), date, strlen(date), &cx.w) != GC_OK) {
            r = -2;
            goto out;
        }
        r = emit_spool(x, &cx.base);
        if (!r) {
            ge_crx_error e = {0};
            r = crx_code(&cx, ge_crx_writer_finish(cx.w, &e), &e);
        }
    } else {
        r = emit_spool(x, top);
    }
    if (!r && x->c->gzip) r = gz_finish(&gz);
    if (!r) r = fd_flush(&fs);
out:
    if (cx.w) ge_crx_writer_free(cx.w);
    gz_end(&gz);
    if (r) {
        x->code = r;
        return -EPROTO;
    }
    note_epochs(fd, x);
    st_rinex_timing_enter(x->tm, ST_RXP_PUBLICATION);
    return 0;
}

static void ds_join_name(ge_ds *out, const char *dir, const char *name) { join(out, dir, name); }

/* `put(path, text, gzip)`. */
typedef struct {
    const char *p;
    size_t n;
    bool gzip;
    const st_rinex_settings *c;
    ge_ds *err;
    int code;
    st_rinex_timing *tm;
} put_ctx;

static int put_writer(int fd, void *ctx)
{
    put_ctx *x = ctx;
    st_rinex_timing_enter(x->tm, ST_RXP_ECRITURE);
    fd_sink fs = {.base = {fd_sink_write}, .fd = fd, .err = x->err, .c = x->c};
    int r;
    if (x->gzip) {
        gz_sink gz;
        r = gz_init(&gz, &fs.base, x->err);
        if (!r) r = gz.base.write(&gz.base, x->p, x->n);
        if (!r) r = gz_finish(&gz);
        gz_end(&gz);
    } else {
        r = fs.base.write(&fs.base, x->p, x->n);
    }
    if (!r) r = fd_flush(&fs);
    if (r) {
        x->code = r;
        return -EPROTO;
    }
    st_rinex_timing_enter(x->tm, ST_RXP_PUBLICATION);
    return 0;
}

static int publish_code(int r, int code, ge_ds *err)
{
    if (r == -EPROTO && code) return code;
    if (r == -ENOMEM) return -2;
    return ioerr(err, r);
}

static int put(const st_rinex_settings *c, const char *path, const char *text, size_t n, bool gzip, uint64_t *size, st_rinex_timing *tm,
               ge_ds *err)
{
    ge_ds fp = {0};
    ge_ds_cat(&fp, path);
    if (gzip) ge_ds_cat(&fp, ".gz");
    if (fp.oom) {
        ge_ds_free(&fp);
        return -2;
    }
    if (!place_ok(c, (uint64_t)n + 4096)) {
        ge_ds_free(&fp);
        return iomsg(err, ST_RINEX_SANS_PLACE);
    }
    put_ctx x = {text, n, gzip, c, err, 0, tm};
    st_rinex_timing_enter(tm, ST_RXP_PUBLICATION);
    int r = st_ad_publish(fp.s, put_writer, &x, size);
    ge_ds_free(&fp);
    return r ? publish_code(r, x.code, err) : 0;
}

/* `write_period_snapshot`. */
static int write_snapshot(const st_rinex_settings *c, const snapshot *sp, int64_t start, const ge_nav_store *live,
                          st_rinex_published *out, st_rinex_timing *tm, ge_ds *err)
{
    st_rinex_timing_enter(tm, ST_RXP_ECRITURE);
    *out = (st_rinex_published){0};
    ge_rinex_obs_header h = {0};
    pass1 p = {.h = &h};
    ge_nav_store nav;
    ge_nav_store_default(&nav);
    unsigned char digest[32];
    ge_ds dir = {0}, obs = {0}, navn = {0}, fp = {0}, np = {0};
    ge_string navtext = {0};
    bool seen = false, no_obs = false;
    snapshot first = {sp->fd, sp->len, &seen, &no_obs};
    day_dir(c, start, &dir);
    st_rinex_obs_file_name(c, start, &obs);
    if (c->gzip) ge_ds_cat(&obs, ".gz");
    ds_join_name(&fp, dir.s ? dir.s : "", obs.s ? obs.s : "");
    int r;
    if (!fp.oom && sp->len && !place_ok(c, st_rinex_taille_prevue(c, sp->len))) {
        r = iomsg(err, ST_RINEX_SANS_PLACE);
        goto out;
    }
    r = replay(c, &first, start, live, false, pass1_fn, &p, &nav, digest, err);
    out->empty = !r && !p.has_first && (seen || !sp->len || (c->part > 1 && no_obs));
    if (r || !p.has_first) goto out;
    if (ge_nav_store_merge(&nav, live) != GC_OK) {
        r = -2;
        goto out;
    }
    if (canal_tardif(&p, &nav)) {
        unsigned char d1[32];
        memcpy(d1, digest, 32);
        ge_rinex_obs_header_free(&h);
        h = (ge_rinex_obs_header){0};
        free(p.glo);
        p = (pass1){.h = &h};
        r = replay(c, sp, start, &nav, false, pass1_fn, &p, nullptr, digest, err);
        if (!r && (!p.has_first || memcmp(d1, digest, 32))) r = fail(err, "tampon modifie entre les deux passes");
        if (r) goto out;
    }
    sort_types(&h);
    if (!header_for(c, &nav, &h)) {
        r = -2;
        goto out;
    }
    for (size_t i = 0; i < p.n_glo; i++)
        if (!has_glo(&h, p.glo[i].sat) && ge_rinex_obs_header_set_glo(&h, p.glo[i].sat, p.glo[i].channel) != GC_OK) {
            r = -2;
            goto out;
        }
    part_names(c->marker, start, c->period, c->interval_s, c->part, nullptr, &navn);
    if (dir.oom || obs.oom || navn.oom || fp.oom) {
        r = -2;
        goto out;
    }
    emit_ctx x = {c, sp, start, &h, &nav, &p.first, digest, err, 0, tm, 0};
    uint64_t total = 0;
    st_rinex_timing_enter(tm, ST_RXP_PUBLICATION);
    r = st_ad_publish(fp.s, publish_writer, &x, &total);
    if (r) {
        r = publish_code(r, x.code, err);
        goto out;
    }
    bool navigation = ge_nav_store_len(&nav) != 0;
    if (navigation) {
        st_rinex_timing_enter(tm, ST_RXP_ECRITURE);
        if (ge_write_rinex_nav_version(&nav, ge_rinex_version_from_f64(c->version), &navtext) != GC_OK) {
            r = -2;
            goto out;
        }
        ds_join_name(&np, dir.s ? dir.s : "", navn.s ? navn.s : "");
        uint64_t sz = 0;
        r = put(c, np.s ? np.s : "", navtext.s ? navtext.s : "", navtext.len, c->gzip, &sz, tm, err);
        if (r) goto out;
        total += sz;
    }
    out->bytes = total;
    out->navigation = navigation;
out:
    ge_rinex_obs_header_free(&h);
    free(p.glo);
    ge_nav_store_free(&nav);
    ge_string_free(&navtext);
    ge_ds_free(&dir);
    ge_ds_free(&obs);
    ge_ds_free(&navn);
    ge_ds_free(&fp);
    ge_ds_free(&np);
    return r;
}

static int snap_from_fd(int fd, snapshot *sp, ge_ds *err)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return ioerr(err, errno);
    *sp = (snapshot){fd, (uint64_t)st.st_size, nullptr, nullptr};
    return 0;
}

int st_rinex_write_period_spool(const st_rinex_settings *c, const char *spool, int64_t start, const ge_nav_store *live,
                                uint64_t *bytes, ge_ds *err)
{
    int fd = st_ad_read(spool);
    if (fd < 0) return ioerr(err, fd);
    snapshot sp;
    int r = snap_from_fd(fd, &sp, err);
    st_rinex_published p;
    if (!r) r = write_snapshot(c, &sp, start, live, &p, nullptr, err);
    close(fd);
    if (!r) *bytes = p.bytes;
    return r;
}

int st_rinex_write_period(const st_rinex_settings *c, const ge_nav_store *nav, int64_t start,
                          const ge_epoch_obs *epochs, size_t n, uint64_t *bytes, ge_ds *err)
{
    for (size_t i = 1; i < n; i++)
        if (epochs[i].station_id != epochs[0].station_id)
            return fail(err, "identifiants d'époque différents dans la période RINEX");
    ge_rinex_obs_header h = {0};
    ge_string text = {0}, crx = {0}, navtext = {0};
    ge_ds dir = {0}, obs = {0}, navn = {0}, op = {0}, np = {0};
    int r = 0;
    for (size_t i = 0; i < n; i++)
        if (!add_types(&h, &epochs[i])) {
            r = -2;
            goto out;
        }
    sort_types(&h);
    if (!header_for(c, nav, &h)) {
        r = -2;
        goto out;
    }
    day_dir(c, start, &dir);
    part_names(c->marker, start, c->period, c->interval_s, c->part, nullptr, &navn);
    st_rinex_obs_file_name(c, start, &obs);
    if (ge_write_rinex_obs(&h, epochs, n, &text) != GC_OK) {
        r = -2;
        goto out;
    }
    const ge_string *body = &text;
    if (c->hatanaka) {
        char date[32];
        crx_date(date);
        ge_crx_error e = {0};
        int rc = ge_crx_compress(text.s ? text.s : "", text.len, PROGRAM, strlen(PROGRAM), date, strlen(date), &crx, &e);
        if (rc == GC_ERR_NOMEM) {
            r = -2;
            goto out;
        }
        if (rc != GC_OK) {
            char buf[512];
            ge_crx_error_format(&e, buf, sizeof buf);
            ge_crx_error_free(&e);
            r = fail(err, buf);
            goto out;
        }
        body = &crx;
    }
    ds_join_name(&op, dir.s ? dir.s : "", obs.s ? obs.s : "");
    if (op.oom) {
        r = -2;
        goto out;
    }
    uint64_t total = 0, sz = 0;
    r = put(c, op.s, body->s ? body->s : "", body->len, c->gzip, &sz, nullptr, err);
    if (r) goto out;
    total += sz;
    if (ge_nav_store_len(nav) != 0) {
        if (ge_write_rinex_nav_version(nav, ge_rinex_version_from_f64(c->version), &navtext) != GC_OK) {
            r = -2;
            goto out;
        }
        ds_join_name(&np, dir.s ? dir.s : "", navn.s ? navn.s : "");
        r = put(c, np.s ? np.s : "", navtext.s ? navtext.s : "", navtext.len, c->gzip, &sz, nullptr, err);
        if (r) goto out;
        total += sz;
    }
    *bytes = total;
out:
    ge_rinex_obs_header_free(&h);
    ge_string_free(&text);
    ge_string_free(&crx);
    ge_string_free(&navtext);
    ge_ds_free(&dir);
    ge_ds_free(&obs);
    ge_ds_free(&navn);
    ge_ds_free(&op);
    ge_ds_free(&np);
    return r;
}

/* ---- Journal des envois ----------------------------------------------------------------- */
enum { PUSH_JOURNAL_MAX = 8 * 1024 * 1024 };

int st_rinex_push_journal(const char *dir, const sj *line, ge_ds *err)
{
    enum { MAX_LINE = 16 * 1024 };
    ge_ds b = {0};
    sj_write(&b, line);
    ge_ds_ch(&b, '\n');
    if (b.oom) {
        ge_ds_free(&b);
        return -2;
    }
    int r = 0;
    if (b.len > MAX_LINE) {
        r = iomsg(err, "ligne du journal trop volumineuse");
        goto out;
    }
    ge_ds p = {0};
    join(&p, dir, "push.jsonl");
    int fd = p.oom ? -ENOMEM : st_ad_append(p.s);
    ge_ds_free(&p);
    if (fd < 0) {
        r = ioerr(err, fd);
        goto out;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        r = ioerr(err, errno);
    } else {
        uint64_t sum;
        if (ckd_add(&sum, (uint64_t)st.st_size, (uint64_t)b.len)) sum = UINT64_MAX;
        if (sum > PUSH_JOURNAL_MAX)
            r = iomsg(err, "journal plein (8 Mio), archivage requis");
        else
            r = fd_write_all(fd, b.s, b.len, err);
    }
    close(fd);
out:
    ge_ds_free(&b);
    return r;
}

int st_rinex_push_journal_rotate(const char *dir, const sj *line, ge_ds *err)
{
    ge_ds b = {0};
    sj_write(&b, line);
    int d = b.oom ? -ENOMEM : st_ad_open(dir);
    struct stat st;
    /* Journal plein pour cette ligne (« \n » compris) ; un renommage impossible se voit à l'ajout. */
    if (d >= 0 && fstatat(d, "push.jsonl", &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode) &&
        (uint64_t)st.st_size + b.len + 1 > PUSH_JOURNAL_MAX)
        (void)renameat(d, "push.jsonl", d, ST_RINEX_PUSH_JOURNAL_OLD);
    if (d >= 0) close(d);
    ge_ds_free(&b);
    return st_rinex_push_journal(dir, line, err);
}

size_t st_rinex_day_unsent(const st_rinex_settings *c, int parent, const char *day, ge_ds *names)
{
    int fd = st_ad_child(parent, day);
    DIR *d = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!d) {
        if (fd >= 0) close(fd);
        return 0;
    }
    size_t n = 0;
    for (struct dirent *e; (e = readdir(d)) != nullptr;) {
        int64_t start;
        struct stat st;
        st_rinex_settings cp = *c;
        /* Pas horaire : il prend aussi les tampons journaliers, quel que soit le réglage actuel. */
        if (!recovery_part(e->d_name, day, INT64_MAX, ST_RINEX_HOURLY, &start, &cp.part) ||
            fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode) || !st.st_size)
            continue;
        size_t before = n;
        ge_ds sub = {0}, files[2] = {{0}, {0}};
        expected_files(&cp, start, &sub, files);
        for (int k = 0; k < 2; k++) {
            const char *sl = files[k].s && !files[k].oom ? strrchr(files[k].s, '/') : nullptr;
            if (!sl || fstatat(fd, sl + 1, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) continue;
            st_ds_printf(names, "%s%s", n ? ", " : "", sl + 1);
            n++;
        }
        if (n == before) st_ds_printf(names, "%s%s", n++ ? ", " : "", e->d_name);
        ge_ds_free(&sub);
        ge_ds_free(&files[0]);
        ge_ds_free(&files[1]);
    }
    closedir(d);
    return n;
}

/* ---- Reprise ---------------------------------------------------------------------------- */
static void cand_release(st_rinex_candidate *c)
{
    if (c->refs && --*c->refs == 0) {
        close(c->directory);
        free(c->refs);
    }
    free(c->name);
    *c = (st_rinex_candidate){.directory = -1};
}

void st_rinex_candidates_free(st_rinex_candidate *v, size_t n)
{
    for (size_t i = 0; i < n; i++) cand_release(&v[i]);
    free(v);
}

static bool is_dir_entry(int dirfd, const struct dirent *e, bool *is_dir, bool *is_reg, int *errc)
{
    /* `DirEntry::file_type` : type du nom lui-même (sans suivre un lien), par fstatat (POSIX). */
    struct stat st;
    if (fstatat(dirfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        *errc = errno;
        return false;
    }
    *is_dir = S_ISDIR(st.st_mode);
    *is_reg = S_ISREG(st.st_mode);
    return true;
}

static DIR *open_listing(int fd, int *errc)
{
    int d = dup(fd);
    if (d < 0) {
        *errc = errno;
        return nullptr;
    }
    DIR *dd = fdopendir(d);
    if (!dd) {
        *errc = errno;
        close(d);
        return nullptr;
    }
    return dd;
}

int st_rinex_inventory(const st_rinex_settings *c, int64_t now, size_t entries, size_t candidates, int64_t after,
                       st_rinex_candidate **out, size_t *n, bool *partial, ge_ds *err)
{
    *out = nullptr;
    *n = 0;
    *partial = false;
    int root = st_ad_open(c->dir);
    if (root == -ENOENT) return 0;
    if (root < 0) return ioerr(err, root);
    /* Candidats triés par début (BTreeMap), au plus `candidates` + 1 avant de retirer le dernier. */
    st_rinex_candidate *v = malloc((candidates + 1) * sizeof *v);
    size_t nv = 0;
    int ret = 0;
    size_t examined = 0;
    int errc = 0;
    DIR *days = nullptr, *files = nullptr;
    if (!v) {
        ret = -2;
        goto out;
    }
    days = open_listing(root, &errc);
    if (!days) {
        ret = ioerr(err, errc);
        goto out;
    }
    struct dirent *de;
    for (;;) {
        errno = 0;
        de = readdir(days);
        if (!de) {
            if (errno) ret = ioerr(err, errno);
            break;
        }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (examined == entries) {
            *partial = true;
            goto out;
        }
        examined++;
        const char *text = de->d_name;
        bool digits = strlen(text) == 8;
        for (size_t i = 0; digits && i < 8; i++) digits = text[i] >= '0' && text[i] <= '9';
        if (!digits) continue;
        bool isd, isr;
        if (!is_dir_entry(root, de, &isd, &isr, &errc)) {
            ret = ioerr(err, errc);
            goto out;
        }
        if (!isd) continue;
        int dfd = st_ad_child(root, text);
        if (dfd < 0) {
            ret = ioerr(err, dfd);
            goto out;
        }
        int *refs = malloc(sizeof *refs);
        if (!refs) {
            close(dfd);
            ret = -2;
            goto out;
        }
        *refs = 1; /* référence de la boucle */
        char day[9];
        memcpy(day, text, 9);
        files = open_listing(dfd, &errc);
        if (!files) {
            if (--*refs == 0) {
                close(dfd);
                free(refs);
            }
            ret = ioerr(err, errc);
            goto out;
        }
        struct dirent *fe;
        for (;;) {
            errno = 0;
            fe = readdir(files);
            if (!fe) {
                if (errno) ret = ioerr(err, errno);
                break;
            }
            if (!strcmp(fe->d_name, ".") || !strcmp(fe->d_name, "..")) continue;
            if (examined == entries) {
                *partial = true;
                break;
            }
            examined++;
            if (!is_dir_entry(dfd, fe, &isd, &isr, &errc)) {
                ret = ioerr(err, errc);
                break;
            }
            if (!isr) continue;
            int64_t start;
            unsigned part;
            if (!recovery_part(fe->d_name, day, now, c->period, &start, &part)) continue;
            if (start <= after) continue;
            char *name = st_strdup(fe->d_name);
            if (!name) {
                ret = -2;
                break;
            }
            /* Insertion triée (début, puis partie) ; même clé : remplacement (BTreeMap::insert). */
            size_t pos = 0;
            while (pos < nv && (v[pos].start < start || (v[pos].start == start && v[pos].part < part))) pos++;
            (*refs)++;
            if (pos < nv && v[pos].start == start && v[pos].part == part) {
                cand_release(&v[pos]);
                v[pos] = (st_rinex_candidate){dfd, refs, name, start, part};
            } else {
                memmove(&v[pos + 1], &v[pos], (nv - pos) * sizeof *v);
                v[pos] = (st_rinex_candidate){dfd, refs, name, start, part};
                nv++;
            }
            if (nv > candidates) {
                cand_release(&v[--nv]);
                *partial = true;
            }
        }
        closedir(files);
        files = nullptr;
        if (--*refs == 0) {
            close(dfd);
            free(refs);
        }
        if (ret || (*partial && examined == entries)) goto out;
    }
out:
    if (days) closedir(days);
    close(root);
    if (ret) {
        st_rinex_candidates_free(v, nv);
        *partial = false;
        return ret;
    }
    *out = v;
    *n = nv;
    return 0;
}

/* ---- Durées de la clôture (propre au C) -------------------------------------------------- */
static const char *const PHASE_NAMES[ST_RXP_COUNT] = {"reprise", "snapshot",  "ecriture", "publication", "envoi",
                                                      "nettoyage", "occupee", "tampon"};

const char *st_rinex_phase_name(int phase)
{
    return phase >= 0 && phase < ST_RXP_COUNT ? PHASE_NAMES[phase] : nullptr;
}

int64_t st_rinex_mono_default(void *arg)
{
    (void)arg;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int64_t timing_now(const st_rinex_timing *t)
{
    return t->mono ? t->mono(t->mono_arg) : st_rinex_mono_default(nullptr);
}

void st_rinex_timing_start(st_rinex_timing *t, st_rinex_mono mono, void *arg, int phase)
{
    *t = (st_rinex_timing){.mono = mono, .mono_arg = arg, .cur = phase};
    t->t0 = t->mark = timing_now(t);
}

/* Durée d'un intervalle de l'horloge monotone (jamais négative). */
static int64_t span(int64_t a, int64_t b) { return b > a ? b - a : 0; }

static void timing_close(st_rinex_timing *t, int64_t now)
{
    if (t->cur >= 0 && t->cur < ST_RXP_TIMED) {
        int64_t s;
        if (ckd_add(&s, t->ns[t->cur], span(t->mark, now))) s = INT64_MAX;
        t->ns[t->cur] = s;
        t->seen[t->cur] = true;
    }
    t->mark = now;
}

void st_rinex_timing_enter(st_rinex_timing *t, int phase)
{
    if (!t || t->stopped) return;
    timing_close(t, timing_now(t));
    t->cur = phase;
}

int64_t st_rinex_timing_stop(st_rinex_timing *t)
{
    if (!t) return 0;
    if (!t->stopped) {
        int64_t now = timing_now(t);
        timing_close(t, now);
        t->stopped = true;
        if (ckd_add(&t->total_ns, span(t->t0, now), t->extra_ns)) t->total_ns = INT64_MAX;
    }
    return t->total_ns;
}

/* ---- Antenne d'un tampon (propre au C) ---------------------------------------------------- */
/* « .spool-….rtcm » -> « .spool-….meta ». */
static void meta_name(ge_ds *d, const char *spool)
{
    size_t n = strlen(spool);
    ge_ds_catn(d, spool, n >= 5 ? n - 5 : n);
    ge_ds_cat(d, ".meta");
}

static bool has_antenna(const st_station_rewrite *s)
{
    return s && (s->antenna || s->antenna_serial || s->has_antenna_height);
}

static bool txt_eq(const char *a, const char *b) { return !strcmp(a ? a : "", b ? b : ""); }

bool st_rinex_same_antenna(const st_station_rewrite *a, const st_station_rewrite *b)
{
    static const st_station_rewrite none = {0};
    if (!a) a = &none;
    if (!b) b = &none;
    double ha = a->has_antenna_height ? a->antenna_height_m : 0.0;
    double hb = b->has_antenna_height ? b->antenna_height_m : 0.0;
    return txt_eq(a->antenna, b->antenna) && txt_eq(a->antenna_serial, b->antenna_serial) && fabs(ha - hb) < 5e-5;
}

bool st_rinex_antenna_changed(const st_station_rewrite *was, const st_station_rewrite *now)
{
    return has_antenna(was) && !st_rinex_same_antenna(was, now);
}

bool st_rinex_same_station(const st_station_rewrite *a, const st_station_rewrite *b)
{
    static const st_station_rewrite none = {0};
    if (!a) a = &none;
    if (!b) b = &none;
    double x[3] = {0}, y[3] = {0};
    if (!st_rinex_same_antenna(a, b) || !txt_eq(a->receiver, b->receiver) ||
        st_station_position_ecef(a, x) != st_station_position_ecef(b, y))
        return false;
    return fabs(x[0] - y[0]) < 5e-5 && fabs(x[1] - y[1]) < 5e-5 && fabs(x[2] - y[2]) < 5e-5;
}

void st_rinex_antenna_free(st_station_rewrite *m)
{
    free(m->antenna);
    free(m->antenna_serial);
    free(m->receiver);
    *m = (st_station_rewrite){0};
}

static int meta_writer(int fd, void *ctx)
{
    const ge_ds *d = ctx;
    ge_ds e = {0};
    int r = fd_write_all(fd, d->s, d->len, &e);
    ge_ds_free(&e);
    return r ? -EIO : 0;
}

bool st_rinex_antenna_text(const st_station_rewrite *s, bool voisine, ge_ds *d)
{
    static const st_station_rewrite none = {0};
    if (!s) s = &none;
    sj *o = sj_obj(), *xyz = nullptr;
    double x[3];
    bool ok = o && (!s->antenna || sj_set(o, "antenna", sj_str(s->antenna))) &&
              (!s->antenna_serial || sj_set(o, "antenna_serial", sj_str(s->antenna_serial))) &&
              (!s->receiver || sj_set(o, "receiver", sj_str(s->receiver))) &&
              (!s->has_antenna_height || sj_set(o, "antenna_height_m", sj_f64(s->antenna_height_m))) &&
              (!voisine || sj_set(o, "voisine", sj_bool(true)));
    if (ok && st_station_position_ecef(s, x)) {
        xyz = sj_arr();
        ok = xyz && sj_push(xyz, sj_f64(x[0])) && sj_push(xyz, sj_f64(x[1])) && sj_push(xyz, sj_f64(x[2]));
        if (ok) {
            ok = sj_set(o, "ecef", xyz); /* pris, même en cas d'échec */
            xyz = nullptr;
        }
    }
    if (ok) sj_write(d, o);
    sj_free(xyz);
    sj_free(o);
    return ok && !d->oom;
}

/* Écrit l'antenne déclarée à côté du tampon `spool`, neuf ou commencé sans antenne. Un échec ne coûte
 * que cette mémoire : le tampon, lui, dira son erreur d'écriture. */
static void meta_write(const st_rinex_settings *c, const char *spool)
{
    if (!has_antenna(c->station) && !c->voisine) return;
    ge_ds p = {0}, d = {0};
    meta_name(&p, spool);
    uint64_t size;
    if (st_rinex_antenna_text(c->station, c->voisine, &d) && !p.oom) (void)st_ad_publish(p.s, meta_writer, &d, &size);
    ge_ds_free(&p);
    ge_ds_free(&d);
}

static bool meta_text(const sj *o, const char *k, char **out)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, k), &p, &n)) return true;
    *out = st_strndup(p, n);
    return *out != nullptr;
}

bool st_rinex_antenna_parse(const char *b, size_t n, st_station_rewrite *m, bool *voisine)
{
    *m = (st_station_rewrite){0};
    *voisine = false;
    sj *o = sj_parse(b, n);
    if (!o) return false;
    bool ok = meta_text(o, "antenna", &m->antenna) && meta_text(o, "antenna_serial", &m->antenna_serial) &&
              meta_text(o, "receiver", &m->receiver);
    m->has_antenna_height = sj_as_f64(sj_get(o, "antenna_height_m"), &m->antenna_height_m);
    if (!sj_as_bool(sj_get(o, "voisine"), voisine)) *voisine = false;
    const sj *x = sj_get(o, "ecef");
    m->has_ecef = sj_len(x) == 3;
    for (size_t k = 0; k < 3 && m->has_ecef; k++) m->has_ecef = sj_as_f64(sj_at(x, k), &m->ecef[k]);
    sj_free(o);
    if (!ok) st_rinex_antenna_free(m);
    return ok;
}

/* Antenne gardée avec le tampon `spool` de `dirfd`. Faux : aucune (ancien tampon, rien de déclaré). */
static bool meta_read(int dirfd, const char *spool, st_station_rewrite *m, bool *voisine)
{
    *m = (st_station_rewrite){0};
    *voisine = false;
    ge_ds p = {0};
    meta_name(&p, spool);
    int fd = p.oom ? -1 : st_ad_read_child(dirfd, p.s);
    ge_ds_free(&p);
    if (fd < 0) return false;
    char b[8192];
    ssize_t n = pread(fd, b, sizeof b, 0);
    close(fd);
    return n > 0 && st_rinex_antenna_parse(b, (size_t)n, m, voisine);
}

void st_rinex_antenna_note(const st_rinex_settings *c, int64_t start)
{
    ge_ds p = {0};
    st_rinex_spool_path(c, start, &p);
    if (!p.oom) meta_write(c, p.s);
    ge_ds_free(&p);
}

int st_rinex_spool_unlink(int dirfd, const char *name)
{
    if (unlinkat(dirfd, name, 0) != 0) return -errno;
    ge_ds p = {0};
    meta_name(&p, name);
    if (!p.oom) (void)unlinkat(dirfd, p.s, 0); /* absent le plus souvent */
    ge_ds_free(&p);
    return fsync(dirfd) != 0 ? -errno : 0;
}

/* `publish_closed` (navigation vide de la reprise). `held` (facultatif) : tampon retenu pour
 * l'envoi (descripteurs dupliqués comme `try_clone`). */
static int publish_snapshot(const st_rinex_settings *c, const snapshot *sp, int dirfd, const char *name,
                            int64_t start, const ge_nav_store *nav, st_rinex_published *out, st_rinex_held *held,
                            st_rinex_timing *tm, ge_ds *err)
{
    struct stat orig;
    if (fstat(sp->fd, &orig) != 0) return ioerr(err, errno);
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            int r = write_snapshot(c, sp, start, nav, out, tm, err);
            if (r) return r;
            if (out->bytes == 0) return fail(err, "tampon sans observations conserve pour examen");
            st_rinex_timing_enter(tm, ST_RXP_PUBLICATION);
        }
        struct stat cur;
        if (fstatat(dirfd, name, &cur, AT_SYMLINK_NOFOLLOW) != 0) return ioerr(err, errno);
        if (!S_ISREG(cur.st_mode) || cur.st_dev != orig.st_dev || cur.st_ino != orig.st_ino ||
            (uint64_t)cur.st_size != sp->len)
            return fail(err, "tampon change, publication ou nettoyage refuse");
    }
    if (c->push) {
        if (held) {
            int f = fcntl(sp->fd, F_DUPFD_CLOEXEC, 0);
            if (f < 0) return ioerr(err, errno);
            int d = fcntl(dirfd, F_DUPFD_CLOEXEC, 0);
            if (d < 0) {
                int e = errno;
                close(f);
                return ioerr(err, e);
            }
            char *nm = st_strdup(name);
            if (!nm) {
                close(f);
                close(d);
                return -2;
            }
            *held = (st_rinex_held){f, d, nm, sp->len};
        }
        out->retained = true;
    } else {
        st_rinex_timing_enter(tm, ST_RXP_NETTOYAGE);
        int e = st_rinex_spool_unlink(dirfd, name);
        if (e) return ioerr(err, e);
    }
    return 0;
}

/* Tampon publié avec l'antenne sous laquelle il a été enregistré, si elle a changé depuis ; celui d'une base
 * voisine, avec toute sa déclaration. */
static int publish_closed(const st_rinex_settings *c, const snapshot *sp, int dirfd, const char *name, int64_t start,
                          const ge_nav_store *nav, st_rinex_published *out, st_rinex_held *held, st_rinex_timing *tm,
                          ge_ds *err)
{
    st_rinex_settings old = *c;
    st_station_rewrite m;
    bool voisine, has = meta_read(dirfd, name, &m, &voisine);
    if (has && (voisine || !st_rinex_same_antenna(&m, c->station))) old.station = &m;
    /* La marque vient du tampon, pas de l'état du moment : une base voisine a toujours sa fiche à côté du sien. */
    old.voisine = has && voisine;
    int r = publish_snapshot(&old, sp, dirfd, name, start, nav, out, held, tm, err);
    if (has) st_rinex_antenna_free(&m);
    return r;
}

int st_rinex_recover_one_held(const st_rinex_settings *c, const st_rinex_candidate *cand, st_rinex_published *out,
                              st_rinex_held *held, ge_ds *err)
{
    return st_rinex_recover_one_held_timed(c, cand, out, held, nullptr, err);
}

int st_rinex_recover_one_held_timed(const st_rinex_settings *c, const st_rinex_candidate *cand,
                                    st_rinex_published *out, st_rinex_held *held, st_rinex_timing *tm, ge_ds *err)
{
    st_rinex_timing_enter(tm, ST_RXP_SNAPSHOT);
    int fd = st_ad_read_child(cand->directory, cand->name);
    if (fd < 0) return ioerr(err, fd);
    snapshot sp;
    int r = snap_from_fd(fd, &sp, err);
    ge_nav_store nav;
    ge_nav_store_new(&nav);
    st_rinex_settings cp = *c;
    cp.part = cand->part;
    if (!r) r = publish_closed(&cp, &sp, cand->directory, cand->name, cand->start, &nav, out, held, tm, err);
    ge_nav_store_free(&nav);
    close(fd);
    return r;
}

int st_rinex_recover_one(const st_rinex_settings *c, const st_rinex_candidate *cand, st_rinex_published *out,
                         ge_ds *err)
{
    return st_rinex_recover_one_held(c, cand, out, nullptr, err);
}

void st_rinex_held_free(st_rinex_held *h)
{
    if (h->file >= 0) close(h->file);
    if (h->dir >= 0) close(h->dir);
    free(h->name);
    *h = (st_rinex_held){-1, -1, nullptr, 0};
}

int st_rinex_write_closed(const st_rinex_settings *c, int fd, int64_t start, const ge_nav_store *nav,
                          st_rinex_published *out, st_rinex_held *held, ge_ds *err)
{
    return st_rinex_write_closed_timed(c, fd, start, nav, out, held, nullptr, err);
}

int st_rinex_write_closed_timed(const st_rinex_settings *c, int fd, int64_t start, const ge_nav_store *nav,
                                st_rinex_published *out, st_rinex_held *held, st_rinex_timing *tm, ge_ds *err)
{
    st_rinex_timing_enter(tm, ST_RXP_SNAPSHOT);
    ge_ds dp = {0};
    day_dir(c, start, &dp);
    int dirfd = dp.oom ? -ENOMEM : st_ad_open(dp.s ? dp.s : "");
    ge_ds_free(&dp);
    if (dirfd < 0) {
        close(fd);
        return ioerr(err, dirfd);
    }
    ge_ds name = {0};
    spool_name(&name, start, c->part);
    snapshot sp;
    int r = name.oom ? -2 : snap_from_fd(fd, &sp, err);
    if (!r) r = publish_closed(c, &sp, dirfd, name.s, start, nav, out, held, tm, err);
    ge_ds_free(&name);
    close(dirfd);
    close(fd);
    return r;
}

/* ---- Tampon d'une période ---------------------------------------------------------------- */
int st_rinex_open_spool(const st_rinex_settings *c, int64_t start, const ge_sv *frames, size_t n, int *fd,
                        ge_ds *err)
{
    ge_ds p = {0};
    st_rinex_spool_path(c, start, &p);
    if (p.oom) {
        ge_ds_free(&p);
        return -2;
    }
    int f = st_ad_append_read(p.s);
    ge_ds_free(&p);
    if (f < 0) return ioerr(err, f);
    struct stat st;
    bool sized = fstat(f, &st) == 0;
    for (size_t i = 0; i < n; i++) {
        int r = fd_write_all(f, frames[i].p, frames[i].n, err);
        if (r) {
            /* Disque plein : un morceau d'époque resterait dans l'heure publiée (propre au C). Une
             * remise à la taille d'avant impossible ne change pas l'erreur rendue. */
            if (sized && ftruncate(f, st.st_size) != 0) sized = false;
            close(f);
            return r;
        }
    }
    *fd = f;
    return 0;
}

/* Premier numéro de station MSM du tampon (cherché dans son premier Mio). */
static bool spool_id(int fd, uint16_t *id)
{
    gc_framer fr;
    gc_framer_init(&fr);
    unsigned char b[16 * 1024];
    bool found = false;
    for (off_t off = 0; !found && off < 1024 * 1024;) {
        ssize_t n = pread(fd, b, sizeof b, off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || gc_framer_push(&fr, b, (size_t)n) != GC_OK) break;
        off += n;
        gc_frame f;
        while (!found && gc_framer_next_frame(&fr, &f) == GC_OK) {
            size_t po, pl;
            gc_msm_header h;
            gc_frame_payload(f.raw, f.len, &po, &pl);
            found = gc_decode_msm_header(f.raw + po, pl, &h) == GC_OK;
            if (found) *id = h.station_id;
        }
    }
    gc_framer_free(&fr);
    return found;
}

/* Le tampon laissé `path` se continue-t-il avec ce numéro de station et l'antenne déclarée ? */
static bool spool_fits(const st_rinex_settings *c, const char *path, const uint16_t *id)
{
    int fd = st_ad_read(path);
    if (fd < 0) return true; /* l'ouverture dira l'erreur */
    uint16_t was;
    bool ok = !id || !spool_id(fd, &was) || was == *id;
    close(fd);
    const char *sl = strrchr(path, '/');
    ge_ds dir = {0};
    ge_ds_catn(&dir, path, sl ? (size_t)(sl - path) : 0);
    int d = sl && !dir.oom ? st_ad_open(dir.s) : -1;
    ge_ds_free(&dir);
    if (d < 0) return ok;
    st_station_rewrite m;
    bool voisine;
    if (meta_read(d, sl + 1, &m, &voisine)) {
        ok = ok && (voisine ? st_rinex_same_station(&m, c->station) : !st_rinex_antenna_changed(&m, c->station));
        st_rinex_antenna_free(&m);
    }
    ok = ok && voisine == c->voisine;
    close(d);
    return ok;
}

/* Ouverture d'une nouvelle partie en échec (disque plein) : ni tampon vide ni fichier d'antenne laissés,
 * sinon chaque nouvel essai prendrait la partie suivante. */
static void part_undo(const char *spool)
{
    ge_ds p = {0};
    (void)unlink(spool);
    meta_name(&p, spool);
    if (!p.oom) (void)unlink(p.s);
    ge_ds_free(&p);
}

static bool there(const char *path)
{
    struct stat st;
    return path && lstat(path, &st) == 0;
}

int st_rinex_open_part(const st_rinex_settings *c, int64_t start, const uint16_t *id, unsigned from,
                       const ge_sv *frames, size_t n, int *fd, unsigned *part, ge_ds *err)
{
    st_rinex_settings cp = *c;
    ge_ds path = {0};
    bool left = false; /* la partie précédente a encore son tampon */
    for (unsigned k = from ? from : 1; k <= ST_RINEX_PARTS_MAX; k++) {
        cp.part = k;
        ge_ds sp = {0}, day = {0}, files[2] = {{0}, {0}};
        size_t nf;
        st_rinex_spool_path(&cp, start, &sp);
        st_rinex_published_files(&cp, start, true, &day, files, &nf);
        bool oom = sp.oom || day.oom || files[0].oom || files[1].oom;
        bool spool = there(sp.s), used = spool || there(files[0].s) || there(files[1].s);
        ge_ds_free(&day);
        ge_ds_free(&files[0]);
        ge_ds_free(&files[1]);
        bool resume = !used && from <= 1 && left && spool_fits(c, path.s, id);
        if (oom || resume || !used) {
            int r = -2;
            if (!oom) {
                cp.part = resume ? k - 1 : k;
                /* Reprise : la dernière déclaration (même antenne, ou la première pour ce tampon). */
                meta_write(&cp, resume ? path.s : sp.s);
                r = st_rinex_open_spool(&cp, start, frames, n, fd, err);
                if (r && !resume) part_undo(sp.s);
                *part = cp.part;
            }
            ge_ds_free(&sp);
            ge_ds_free(&path);
            return r;
        }
        left = spool;
        ge_ds_free(&path);
        path = sp;
    }
    ge_ds_free(&path);
    return fail(err, "trop de parties pour cette période RINEX");
}

int st_rinex_finish_spool(int fd, bool healthy, ge_ds *err)
{
    (void)fd; /* écritures directes : rien à vider */
    if (!healthy) return iomsg(err, "tampon ayant subi une erreur d'ecriture conserve");
    return 0;
}

/* ---- EpochFrames -------------------------------------------------------------------------- */
void st_epoch_frames_new(st_epoch_frames *f, size_t max_bytes, size_t max_frames)
{
    *f = (st_epoch_frames){.valid = true, .max_bytes = max_bytes, .max_frames = max_frames};
}

static void frames_clear(st_epoch_frames *f)
{
    for (size_t i = 0; i < f->n; i++) free((void *)f->frames[i].p);
    free(f->frames);
    f->frames = nullptr;
    f->n = f->cap = 0;
}

void st_epoch_frames_free(st_epoch_frames *f)
{
    frames_clear(f);
    f->bytes = 0;
}

bool st_epoch_frames_push(st_epoch_frames *f, const void *p, size_t n, bool *oom)
{
    *oom = false;
    if (!f->valid) return false;
    size_t room = f->max_bytes > f->bytes ? f->max_bytes - f->bytes : 0;
    if (f->n >= f->max_frames || n > room) {
        frames_clear(f);
        f->bytes = 0;
        f->valid = false;
        return true;
    }
    if (f->n == f->cap) {
        size_t nc = f->cap ? 2 * f->cap : 8;
        ge_sv *g = realloc(f->frames, nc * sizeof *g);
        if (!g) {
            *oom = true;
            return false;
        }
        f->frames = g;
        f->cap = nc;
    }
    char *c = malloc(n ? n : 1);
    if (!c) {
        *oom = true;
        return false;
    }
    if (n) memcpy(c, p, n);
    f->frames[f->n++] = (ge_sv){c, n};
    f->bytes += n;
    return false;
}

bool st_epoch_frames_rotate(st_epoch_frames *f, st_epoch_frames *out)
{
    bool valid = f->valid;
    f->valid = true;
    f->bytes = 0;
    *out = (st_epoch_frames){.frames = f->frames, .n = f->n, .cap = f->cap, .valid = true};
    f->frames = nullptr;
    f->n = f->cap = 0;
    if (!valid) {
        frames_clear(out);
        return false;
    }
    return true;
}
