/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/correction.rs (voir st_correction.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_correction.h"

#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_models.h"
#include "station/st_advice.h"
#include "station/st_etats.h"
#include "station/st_settings.h"
#include "station/st_tedit.h"
#include "st_util.h"

bool st_is_local_peer_v4(const uint8_t o[4])
{
    bool loopback = o[0] == 127;
    bool priv = o[0] == 10 || (o[0] == 172 && (o[1] & 0xf0) == 16) || (o[0] == 192 && o[1] == 168);
    bool link = o[0] == 169 && o[1] == 254;
    return loopback || (priv && !(o[0] == 10 && o[1] == 88)) || link;
}

bool st_is_local_peer_v6(const uint8_t a[16])
{
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (!memcmp(a, mapped, 12)) return st_is_local_peer_v4(a + 12);
    static const uint8_t one[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    unsigned s = (unsigned)a[0] << 8 | a[1];
    return !memcmp(a, one, 16) || (s & 0xfe00) == 0xfc00 || (s & 0xffc0) == 0xfe80;
}

/* ---- chrono : parse_from_rfc3339 (0.4.45) -------------------------------------------------- */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

bool st_parse_rfc3339(const char *s, size_t n, int64_t *ms, int32_t *offset_s)
{
    if (n < 19) return false;
    for (int k = 0; k < 19; k++) {
        bool digit = s[k] >= '0' && s[k] <= '9';
        bool sep = k == 4 || k == 7 || k == 10 || k == 13 || k == 16;
        if (!sep && !digit) return false;
    }
#define D(k) (s[k] - '0')
    int year = D(0) * 1000 + D(1) * 100 + D(2) * 10 + D(3);
    if (s[4] != '-') return false;
    unsigned month = (unsigned)(D(5) * 10 + D(6));
    if (s[7] != '-') return false;
    unsigned day = (unsigned)(D(8) * 10 + D(9));
    static const unsigned mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12 || day < 1) return false;
    if (day > mdays[month - 1] + (month == 2 && leap(year))) return false;
    if (s[10] != 't' && s[10] != 'T' && s[10] != ' ') return false;
    unsigned hour = (unsigned)(D(11) * 10 + D(12));
    if (s[13] != ':') return false;
    unsigned min = (unsigned)(D(14) * 10 + D(15));
    if (s[16] != ':') return false;
    unsigned sec = (unsigned)(D(17) * 10 + D(18));
#undef D
    uint32_t nano = 0;
    if (sec == 60) {
        sec = 59;
        nano = 1000000000u;
    }
    size_t i = 19;
    if (i < n && s[i] == '.') {
        i++;
        size_t start = i;
        uint32_t v = 0;
        while (i < n && i - start < 9 && s[i] >= '0' && s[i] <= '9') v = v * 10 + (uint32_t)(s[i++] - '0');
        size_t used = i - start;
        if (!used) return false;
        static const uint32_t scale[10] = {0,      100000000, 10000000, 1000000, 100000,
                                           10000,  1000,      100,      10,      1};
        nano += v * scale[used];
        while (i < n && s[i] >= '0' && s[i] <= '9') i++;
    }
    /* NaiveTime::from_hms_nano_opt */
    if (hour > 23 || min > 59 || sec > 59 || nano >= 2000000000u) return false;
    if (nano >= 1000000000u && sec != 59) return false;
    /* horodate : une seconde intercalaire (:60) vaut 59,999999999, fraction ignorée. */
    if (nano >= 1000000000u) nano = 999999999u;
    /* timezone_offset(colon, zulu, sans minutes manquantes, signe moins U+2212) */
    int32_t off;
    if (i < n && (s[i] == 'Z' || s[i] == 'z')) {
        off = 0;
        i++;
    } else {
        bool neg;
        if (i >= n) return false;
        if (s[i] == '+') {
            neg = false;
            i++;
        } else if (s[i] == '-') {
            neg = true;
            i++;
        } else if (n - i >= 3 && !memcmp(s + i, "\xe2\x88\x92", 3)) {
            neg = true;
            i += 3;
        } else {
            return false;
        }
        if (n - i < 2 || s[i] < '0' || s[i] > '9' || s[i + 1] < '0' || s[i + 1] > '9') return false;
        int h = (s[i] - '0') * 10 + (s[i + 1] - '0');
        i += 2;
        if (i >= n || s[i] != ':') return false;
        i++;
        if (n - i < 2) return false;
        if (s[i] < '0' || s[i] > '5' || s[i + 1] < '0' || s[i + 1] > '9') return false;
        int m = (s[i] - '0') * 10 + (s[i + 1] - '0');
        i += 2;
        off = h * 3600 + m * 60;
        if (neg) off = -off;
    }
    if (i != n) return false;
    if (off <= -86400 || off >= 86400) return false;
    int64_t t = days_from_civil(year, month, day) * 86400 + (int64_t)hour * 3600 + min * 60 + sec - off;
    *ms = t * 1000 + nano / 1000000;
    *offset_s = off;
    return true;
}

/* ---- contrôles --------------------------------------------------------------------------- */
static bool fail(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return false;
}

bool st_check_observation_age(const sj *pc, int64_t now_ms, ge_ds *err)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(pc, "time_scale"), &p, &n) || n != 3 || memcmp(p, "UTC", 3))
        return fail(err, "échelle de temps du contrôle absente ou invalide");
    if (!sj_as_str(sj_get(pc, "observed_at_utc"), &p, &n)) return fail(err, "date d'observation absente");
    int64_t obs;
    int32_t off;
    if (!st_parse_rfc3339(p, n, &obs, &off)) return fail(err, "date d'observation invalide");
    if (off != 0) return fail(err, "date d'observation non UTC");
    uint64_t ttl;
    if (!sj_as_u64(sj_get(pc, "stale_after_s"), &ttl) || ttl == 0)
        return fail(err, "durée de validité du contrôle absente ou invalide");
    if (ttl > ST_MAX_AGE_S) ttl = ST_MAX_AGE_S;
    int64_t age;
    if (ckd_sub(&age, now_ms, obs) || age < 0 || age > (int64_t)ttl * 1000)
        return fail(err, "observation du hub périmée ou datée dans le futur : position conservée");
    return true;
}

static void signed3(ge_ds *d, double v)
{
    if (!isnan(v)) ge_ds_ch(d, signbit(v) ? '-' : '+');
    ge_ds_fixed(d, isnan(v) ? v : fabs(v), 0, 3);
}

void st_fmt_enu(ge_ds *d, const double v[3])
{
    ge_ds_cat(d, "E ");
    signed3(d, v[0]);
    ge_ds_cat(d, " N ");
    signed3(d, v[1]);
    ge_ds_cat(d, " U ");
    signed3(d, v[2]);
    ge_ds_cat(d, " m");
}

bool st_check_against_hub(const sj *pc, int64_t fetched_ms, int64_t now_ms, const double delta[3], bool *has_ref,
                          int64_t *ref, bool *has_src, int64_t *src, ge_ds *err)
{
    int64_t age;
    if (ckd_sub(&age, now_ms, fetched_ms) || age < 0)
        return fail(err, "horodatage du contrôle de position incohérent : attendez une nouvelle lecture");
    if (age > (int64_t)ST_MAX_AGE_S * 1000)
        return fail(err, "le contrôle de position du hub date de plus de dix minutes : attendez sa prochaine lecture");
    const sj *a = sj_get(pc, "suggested_delta_enu_m");
    if (!a || a->kind != SJ_ARR)
        return fail(err, "le hub ne suggère plus d'écart (position jugée stable ou contrôle incomplet) : rien à "
                         "appliquer");
    if (a->a.n != 3) return fail(err, "écart suggéré par le hub illisible");
    double sug[3];
    for (int k = 0; k < 3; k++)
        if (!sj_as_f64(a->a.v[k], &sug[k])) return fail(err, "écart suggéré par le hub illisible");
    for (int k = 0; k < 3; k++)
        if (!isfinite(delta[k])) return fail(err, "écart demandé illisible");
    for (int k = 0; k < 3; k++)
        if (fabs(sug[k] - delta[k]) > ST_TOLERANCE_M) {
            ge_ds_cat(err, "l'écart demandé (");
            st_fmt_enu(err, delta);
            ge_ds_cat(err, ") n'est plus celui que le hub suggère (");
            st_fmt_enu(err, sug);
            ge_ds_cat(err, ") : rechargez la page");
            return false;
        }
    double sum = -0.0;
    for (int k = 0; k < 3; k++) sum += delta[k] * delta[k];
    double norm = sqrt(sum);
    if (norm > ST_MAX_DELTA_M) {
        ge_ds_cat(err, "écart de ");
        ge_ds_fixed(err, norm, 0, 2);
        ge_ds_cat(err, " m : au-delà de 5 m, refaites une mesure plutôt qu'une correction");
        return false;
    }
    if (norm < 0.001) return fail(err, "écart nul : rien à appliquer");
    const sj *r = sj_get(pc, "reference");
    *has_ref = sj_as_i64(sj_get(r, "reference_generation"), ref) || sj_as_i64(sj_get(r, "generation"), ref);
    *has_src = sj_as_i64(sj_get(r, "source_generation"), src);
    return true;
}

static bool str_is(const sj *v, const char *s)
{
    const char *p;
    size_t n;
    return sj_as_str(v, &p, &n) && n == strlen(s) && !memcmp(p, s, n);
}

bool st_check_declaration(const sj *v, const char *mountpoint, int64_t reference_generation, ge_ds *err)
{
    bool b;
    int64_t id, g;
    if (!mountpoint[0] || reference_generation < 0 || !sj_as_bool(sj_get(v, "accepted"), &b) || !b ||
        !sj_as_bool(sj_get(v, "applied"), &b) || b || !str_is(sj_get(v, "kind"), "reference_change") ||
        !str_is(sj_get(v, "mountpoint"), mountpoint) || !sj_as_i64(sj_get(v, "declaration_id"), &id) || id <= 0 ||
        !sj_as_i64(sj_get(v, "reference_generation"), &g) || g != reference_generation)
        return fail(err, "acquittement de déclaration incomplet ou incohérent : position conservée");
    return true;
}

static double round_to(double v, int digits)
{
    double f = 1.0;
    for (int k = 0; k < digits; k++) f *= 10.0; /* powi : produits exacts jusqu'à 1e10 */
    return round(v * f) / f;
}

bool st_correction_shifted(const st_station_rewrite *rw, const double delta[3], bool *is_ecef, double out[3],
                           ge_ds *err)
{
    double p[3];
    if (!st_station_position_ecef(rw, p))
        return fail(err, "cette chaîne ne déclare pas de coordonnée dans station.toml (le récepteur émet la sienne)");
    ge_geodetic g = ge_geodetic_from_ecef(p);
    double d[3];
    ge_geodetic_from_enu(&g, delta, d);
    double n[3] = {p[0] + d[0], p[1] + d[1], p[2] + d[2]};
    *is_ecef = rw->has_ecef;
    if (rw->has_ecef) {
        for (int k = 0; k < 3; k++) out[k] = round_to(n[k], 4);
    } else {
        gc_llh l = gc_ecef_to_llh((gc_ecef){n[0], n[1], n[2]});
        out[0] = round_to(l.lat, 10);
        out[1] = round_to(l.lon, 10);
        out[2] = round_to(l.h, 4);
    }
    return true;
}

/* ---- journal ----------------------------------------------------------------------------- */
static void join(ge_ds *d, const char *base, const char *f)
{
    ge_ds_cat(d, base);
    if (d->len && d->s[d->len - 1] != '/') ge_ds_ch(d, '/');
    ge_ds_cat(d, f);
}

/* `Path::file_name` : dernier composant normal, ou rien. */
static sj *file_name(const char *path)
{
    size_t n = strlen(path);
    for (;;) {
        while (n && path[n - 1] == '/') n--;
        if (n >= 2 && path[n - 1] == '.' && path[n - 2] == '/') {
            n -= 2;
            continue;
        }
        break;
    }
    size_t b = n;
    while (b && path[b - 1] != '/') b--;
    size_t len = n - b;
    if (!len || (len == 1 && path[b] == '.' && b == 0) || (len == 2 && path[b] == '.' && path[b + 1] == '.'))
        return sj_null();
    if (len == 1 && path[b] == '.') return sj_null();
    return sj_strn(path + b, len);
}

void st_correction_journal_at(const char *base, const char *pipeline, const double delta[3], const sj *declaration,
                              const char *backup, int64_t at_utc_s)
{
    sj *line = sj_obj();
    if (!line) return;
    ge_ds at = {0};
    st_rfc3339(&at, at_utc_s, 0);
    if (at.len >= 6) at.len -= 6;
    ge_ds_ch(&at, 'Z');
    (void)sj_set(line, "at_utc", sj_strn(at.s ? at.s : "", at.len));
    ge_ds_free(&at);
    (void)sj_set(line, "pipeline", sj_str(pipeline));
    sj *d = sj_arr();
    for (int k = 0; d && k < 3; k++) (void)sj_push(d, sj_f64(delta[k]));
    (void)sj_set(line, "delta_enu_m", d ? d : sj_null());
    const sj *id = sj_get(declaration, "declaration_id");
    const sj *g = sj_get(declaration, "reference_generation");
    (void)sj_set(line, "declaration_id", id ? sj_clone(id) : sj_null());
    (void)sj_set(line, "reference_generation", g ? sj_clone(g) : sj_null());
    (void)sj_set(line, "backup", file_name(backup));
    ge_ds t = {0}, p = {0};
    sj_write(&t, line);
    ge_ds_ch(&t, '\n');
    sj_free(line);
    join(&p, base, ST_CORRECTION_JOURNAL);
    int fd = p.oom ? -1 : open(p.s, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
    if (fd >= 0) {
        if (!t.oom && write(fd, t.s, t.len) < 0) {
        }
        close(fd);
    }
    ge_ds_free(&t);
    ge_ds_free(&p);
}

void st_correction_journal(const char *base, const char *pipeline, const double delta[3], const sj *declaration,
                           const char *backup)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    st_correction_journal_at(base, pipeline, delta, declaration, backup, (int64_t)ts.tv_sec);
}

/* Une écriture interrompue au milieu d'une lettre laisse au plus trois octets
 * d'un caractère UTF-8 en fin d'objet. Tout autre UTF-8 invalide reste refusé. */
static bool incomplete_object(const char *s, size_t n)
{
    if (!n || s[0] != '{') return false;
    size_t i = n - 1;
    while (i && (s[i] & 0xc0) == 0x80) i--;
    if (n - i > 3 || !ge_utf8_valid(s, i)) return false;
    uint8_t first = (uint8_t)s[i];
    if (n - i == 1) return first >= 0xc2 && first <= 0xf4;
    /* Vérifier le préfixe avec le décodeur habituel, sans modifier le fichier. */
    uint8_t tail[4] = {0x80, 0x80, 0x80, 0x80};
    memcpy(tail, s + i, n - i);
    uint32_t cp;
    return gc_utf8_decode(tail, sizeof tail, &cp) > n - i;
}

sj *st_read_journal(const char *base, const char *file, size_t n)
{
    ge_ds p = {0};
    join(&p, base, file);
    sj *out = sj_arr();
    size_t len = 0;
    char *t = p.oom ? nullptr : st_read_small(p.s, (size_t)1 << 30, &len);
    ge_ds_free(&p);
    if (!out || !t) {
        free(t);
        return out;
    }
    sj **all = nullptr;
    size_t na = 0, cap = 0;
    bool recover = !strcmp(file, ST_ADVICE_JOURNAL) || !strcmp(file, ST_SETTINGS_JOURNAL);
    for (size_t i = 0; i < len;) {
        const char *nl = memchr(t + i, '\n', len - i);
        size_t e = nl ? (size_t)(nl - t) : len;
        size_t le = e;
        if (le > i && t[le - 1] == '\r') le--;
        bool valid = ge_utf8_valid(t + i, le - i);
        if (!valid && !(recover && incomplete_object(t + i, le - i))) {
            n = 0; /* rendre la liste vide et libérer les lignes déjà lues */
            break;
        }
        sj *v = valid ? sj_parse(t + i, le - i) : nullptr;
        if (v) {
            if (na == cap) {
                cap = cap ? cap * 2 : 16;
                sj **nv = realloc(all, cap * sizeof *nv);
                if (!nv) {
                    sj_free(v);
                    break;
                }
                all = nv;
            }
            all[na++] = v;
        }
        i = nl ? e + 1 : len;
    }
    size_t from = na > n ? na - n : 0;
    for (size_t k = 0; k < na; k++)
        if (k >= from)
            (void)sj_push(out, all[k]);
        else
            sj_free(all[k]);
    free(all);
    free(t);
    return out;
}

/* ---- rewrite_config / rewrite_snapshot ---------------------------------------------------- */
static int rw_fail(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return err->oom ? -2 : -1;
}

/* Table [[pipeline]] dont `id` vaut `pipeline` (première trouvée), ou nullptr. */
static st_te *te_pipeline(st_te *pipes, const char *pipeline)
{
    for (size_t i = 0; i < pipes->n; i++)
        if (st_te_str_eq(st_te_get(pipes->el[i], "id"), pipeline)) return pipes->el[i];
    return nullptr;
}

int st_correction_rewrite_snapshot(const st_snapshot *s, const char *pipeline, const st_station_rewrite *nw,
                                   ge_ds *backup, ge_ds *err)
{
    st_te_doc doc;
    int r = st_te_parse(s->text.s ? s->text.s : "", s->text.len, &doc);
    if (r < 0) return -2;
    if (r) return rw_fail(err, "configuration : TOML illisible");
    int ret = -1;
    ge_ds upd = {0};
    st_te *pipes = st_te_get(doc.root, "pipeline");
    if (!pipes || pipes->kind != ST_TE_AOT) {
        ret = rw_fail(err, "station.toml : pas de table [[pipeline]]");
        goto out;
    }
    st_te *t = te_pipeline(pipes, pipeline);
    if (!t) {
        st_ds_printf(err, "station.toml : chaîne %s introuvable", pipeline);
        ret = err->oom ? -2 : -1;
        goto out;
    }
    st_te *st = st_te_get(t, "station");
    if (!st_te_is_table_like(st)) {
        st_ds_printf(err, "station.toml : chaîne %s sans table [pipeline.station]", pipeline);
        ret = err->oom ? -2 : -1;
        goto out;
    }
    const char *key;
    const double *vals;
    if (nw->has_ecef) {
        key = "ecef";
        vals = nw->ecef;
    } else if (nw->has_llh) {
        key = "llh";
        vals = nw->llh;
    } else {
        ret = rw_fail(err, "coordonnée corrigée absente");
        goto out;
    }
    st_te *arr = st_te_arr();
    if (!arr) {
        ret = -2;
        goto out;
    }
    for (int k = 0; k < 3; k++)
        if (!st_te_push(arr, st_te_float(vals[k]))) {
            st_te_free(arr);
            ret = -2;
            goto out;
        }
    /* Décoration de l'ancienne valeur (commentaire en fin de ligne) conservée. */
    st_te *old = st_te_get(st, key);
    if (old && st_te_is_value(old) && !st_te_set_decor(arr, &old->decor)) {
        st_te_free(arr);
        ret = -2;
        goto out;
    }
    if (!st_te_insert(st, key, arr)) {
        ret = -2;
        goto out;
    }
    st_te_remove(st, strcmp(key, "ecef") == 0 ? "llh" : "ecef");
    if (!st_te_display(&doc, &upd)) {
        ret = -2;
        goto out;
    }
    st_config cfg;
    if (!st_config_parse(upd.s, upd.len, &cfg)) {
        ret = rw_fail(err, "configuration corrigée illisible");
        goto out;
    }
    double got[3], want[3] = {NAN, NAN, NAN};
    bool have = false;
    for (size_t i = 0; i < cfg.n_pipelines; i++)
        if (strcmp(cfg.pipelines[i].id, pipeline) == 0) {
            have = cfg.pipelines[i].has_station && st_station_position_ecef(&cfg.pipelines[i].station, got);
            break;
        }
    st_config_free(&cfg);
    if (!have) {
        ret = rw_fail(err, "configuration réécrite : coordonnée absente");
        goto out;
    }
    (void)st_station_position_ecef(nw, want);
    for (int k = 0; k < 3; k++)
        if (!isfinite(got[k]) || !isfinite(want[k]) || fabs(got[k] - want[k]) > 0.001) {
            ret = rw_fail(err, "configuration réécrite : coordonnée inattendue");
            goto out;
        }
    r = st_snapshot_commit(s, upd.s, upd.len, "correction", backup);
    if (r) {
        st_snapshot_err(err, r);
        ret = err->oom ? -2 : -1;
        goto out;
    }
    ret = 0;
out:
    ge_ds_free(&upd);
    st_te_doc_free(&doc);
    return ret;
}

int st_correction_rewrite_config(const char *path, const char *pipeline, const st_station_rewrite *nw, ge_ds *backup,
                                 ge_ds *err)
{
    st_snapshot s;
    int r = st_snapshot_open(&s, path);
    if (r) {
        st_snapshot_err(err, r);
        return err->oom ? -2 : -1;
    }
    r = st_correction_rewrite_snapshot(&s, pipeline, nw, backup, err);
    st_snapshot_close(&s);
    return r;
}
