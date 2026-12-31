/* Contrôle de conformité RINEX d'observations : port de crates/gnss-engine/src/rinexqc.rs. */
#include "gnss_engine/ge_rinexqc.h"

#include <math.h>
#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"

/* ---- Chaînes dynamiques -------------------------------------------------------------------- */
typedef struct {
    char *s;
    size_t len, cap;
    bool *oom;
} ds_t;

static void ds_catn(ds_t *d, const char *p, size_t n)
{
    if (*d->oom) return;
    size_t need;
    if (ckd_add(&need, d->len, n + 1)) {
        *d->oom = true;
        return;
    }
    if (need > d->cap) {
        size_t nc = d->cap ? d->cap : 32;
        while (nc < need) nc *= 2;
        char *q = realloc(d->s, nc);
        if (!q) {
            *d->oom = true;
            return;
        }
        d->s = q;
        d->cap = nc;
    }
    if (n) memcpy(d->s + d->len, p, n);
    d->len += n;
    d->s[d->len] = 0;
}
static void ds_cat(ds_t *d, const char *p) { ds_catn(d, p, strlen(p)); }
static void ds_u(ds_t *d, size_t v)
{
    char b[32];
    size_t k = sizeof b;
    do {
        b[--k] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    ds_catn(d, b + k, sizeof b - k);
}
static void ds_f(ds_t *d, double v)
{
    char b[400];
    size_t n = gc_fmt_display(b, sizeof b, v);
    ds_catn(d, b, n < sizeof b ? n : sizeof b - 1);
}
static void ds_cp(ds_t *d, uint32_t cp)
{
    uint8_t b[4];
    size_t n = gc_utf8_encode(cp, b);
    ds_catn(d, (const char *)b, n);
}
static ge_string ds_take(ds_t *d)
{
    ge_string s = {d->s, d->len};
    d->s = nullptr;
    d->len = d->cap = 0;
    return s;
}
static ge_string str_dup(const char *p, size_t n, bool *oom)
{
    ds_t d = {nullptr, 0, 0, oom};
    if (n) ds_catn(&d, p, n);
    return ds_take(&d);
}
static void str_free(ge_string *s)
{
    free(s->s);
    s->s = nullptr;
    s->len = 0;
}
static bool str_eq(ge_string a, const char *p, size_t n) { return a.len == n && (n == 0 || memcmp(a.s, p, n) == 0); }
/* Ordre de `String` (octets). */
static int str_cmp(const char *a, size_t an, const char *b, size_t bn)
{
    size_t m = an < bn ? an : bn;
    int c = m ? memcmp(a, b, m) : 0;
    if (c) return c;
    return an < bn ? -1 : an > bn ? 1 : 0;
}

/* ---- Sémantique Rust des chaînes ------------------------------------------------------------- */
typedef struct {
    const char *p;
    size_t n;
} sv;

static bool is_boundary(sv s, size_t i)
{
    if (i == 0 || i == s.n) return true;
    if (i > s.n) return false;
    return ((unsigned char)s.p[i] & 0xC0) != 0x80;
}

/* `col(line, a, b)` */
static sv col(sv line, size_t a, size_t b)
{
    size_t n = line.n;
    if (a >= n || !is_boundary(line, a < n ? a : n) || !is_boundary(line, b < n ? b : n)) return (sv){line.p, 0};
    return (sv){line.p + a, (b < n ? b : n) - a};
}

static sv trim(sv s)
{
    size_t a, b;
    gc_str_trim(s.p, s.n, &a, &b);
    return (sv){s.p + a, b - a};
}

static sv trim_end(sv s)
{
    size_t a, b;
    gc_str_trim(s.p, s.n, &a, &b);
    if (a == b) return (sv){s.p, 0};
    return (sv){s.p, b};
}

static bool sv_eq(sv s, const char *lit) { return s.n == strlen(lit) && memcmp(s.p, lit, s.n) == 0; }

/* `str::parse::<uN>()` : max = valeur maximale du type. */
static bool parse_unsigned(sv s, uint64_t max, uint64_t *out)
{
    if (s.n == 0) return false;
    size_t i = 0;
    if (s.p[0] == '+') {
        if (s.n == 1) return false;
        i = 1;
    } else if (s.p[0] == '-' && s.n == 1) {
        return false;
    }
    uint64_t v = 0;
    for (; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return false;
        if (ckd_mul(&v, v, (uint64_t)10) || ckd_add(&v, v, (uint64_t)(s.p[i] - '0')) || v > max) return false;
    }
    *out = v;
    return true;
}

/* `str::parse::<i64>()` */
static bool parse_i64(sv s, int64_t *out)
{
    if (s.n == 0) return false;
    size_t i = 0;
    bool neg = false;
    if (s.p[0] == '+' || s.p[0] == '-') {
        if (s.n == 1) return false;
        neg = s.p[0] == '-';
        i = 1;
    }
    int64_t v = 0;
    for (; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return false;
        int64_t dg = s.p[i] - '0';
        if (ckd_mul(&v, v, (int64_t)10) || (neg ? ckd_sub(&v, v, dg) : ckd_add(&v, v, dg))) return false;
    }
    *out = v;
    return true;
}

static bool parse_f64(sv s, double *out) { return gc_parse_f64(s.p, s.n, out); }

/* Premier caractère (point de code) d'une chaîne, ou ' ' si vide. */
static uint32_t first_char(sv s)
{
    if (s.n == 0) return ' ';
    uint32_t cp;
    size_t w = gc_utf8_decode((const uint8_t *)s.p, s.n, &cp);
    return w ? cp : 0xFFFD;
}

/* ---- Constats ------------------------------------------------------------------------------ */
typedef struct {
    ge_finding *f;
    size_t n, errors, warnings;
    bool oom;
} ctx_t;

static void push(ctx_t *c, ge_level lv, size_t line, ds_t *msg)
{
    if (lv == GE_LEVEL_ERROR)
        c->errors++;
    else
        c->warnings++;
    if (c->n < GE_MAX_FINDINGS && !c->oom) {
        c->f[c->n].level = lv;
        c->f[c->n].line = line;
        c->f[c->n].message = ds_take(msg);
        c->n++;
    }
    free(msg->s);
    msg->s = nullptr;
    msg->len = msg->cap = 0;
}
static void lit(ctx_t *c, ge_level lv, size_t line, const char *m)
{
    ds_t d = {nullptr, 0, 0, &c->oom};
    if (c->n < GE_MAX_FINDINGS) ds_cat(&d, m);
    push(c, lv, line, &d);
}
#define ERR(c, n, m) lit(c, GE_LEVEL_ERROR, n, m)
#define WARN(c, n, m) lit(c, GE_LEVEL_WARNING, n, m)

static const char *const LABELS[] = {
    "RINEX VERSION / TYPE", "PGM / RUN BY / DATE",  "COMMENT",              "MARKER NAME",
    "MARKER NUMBER",        "MARKER TYPE",          "OBSERVER / AGENCY",    "REC # / TYPE / VERS",
    "ANT # / TYPE",         "APPROX POSITION XYZ",  "ANTENNA: DELTA H/E/N", "ANTENNA: DELTA X/Y/Z",
    "ANTENNA:PHASECENTER",  "ANTENNA: B.SIGHT XYZ", "ANTENNA: ZERODIR AZI", "ANTENNA: ZERODIR XYZ",
    "CENTER OF MASS: XYZ",  "DOI",                  "LICENSE OF USE",       "STATION INFORMATION",
    "SYS / # / OBS TYPES",  "SIGNAL STRENGTH UNIT", "INTERVAL",             "TIME OF FIRST OBS",
    "TIME OF LAST OBS",     "RCV CLOCK OFFS APPL",  "SYS / DCBS APPLIED",   "SYS / PCVS APPLIED",
    "SYS / SCALE FACTOR",   "SYS / PHASE SHIFT",    "GLONASS SLOT / FRQ #", "GLONASS COD/PHS/BIS",
    "LEAP SECONDS",         "# OF SATELLITES",      "PRN / # OF OBS",       "END OF HEADER",
};
#define N_LABELS (sizeof LABELS / sizeof LABELS[0])
static int label_idx(const char *l)
{
    for (size_t k = 0; k < N_LABELS; k++)
        if (strcmp(LABELS[k], l) == 0) return (int)k;
    return -1;
}

/* Secondes depuis 1980 d'une date civile (calendrier grégorien), false hors bornes. */
static bool civil_seconds(int64_t y, int64_t mo, int64_t d, int64_t h, int64_t mi, double s, double *out)
{
    if (!(y >= 1980 && y <= 2200) || !(mo >= 1 && mo <= 12) || !(d >= 1 && d <= 31) || !(h >= 0 && h <= 23) ||
        !(mi >= 0 && mi <= 59) || !(s >= 0.0 && s < 61.0))
        return false;
    int64_t yy = mo <= 2 ? y - 1 : y, mm = mo <= 2 ? mo + 9 : mo - 3;
    int64_t era = gc_div_euclid(yy, 400);
    int64_t yoe = yy - era * 400;
    int64_t doy = (153 * mm + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    *out = (double)days * 86400.0 + (double)(h * 3600 + mi * 60) + s;
    return true;
}

static void fmt_epoch(ds_t *d, int64_t y, int64_t mo, int64_t dd, int64_t h, int64_t mi, double s)
{
    char b[512];
    char sb[400];
    gc_fmt_fixed(sb, sizeof sb, s, 1, 4, true);
    /* {y:04}-{mo:02}-{d:02} {h:02}:{mi:02}:{s:04.1} */
    int64_t v[5] = {y, mo, dd, h, mi};
    const int w[5] = {4, 2, 2, 2, 2};
    const char *sep[5] = {"-", "-", " ", ":", ":"};
    size_t k = 0;
    for (int i = 0; i < 5; i++) {
        char num[32];
        size_t m = sizeof num;
        uint64_t a = v[i] < 0 ? (uint64_t)0 - (uint64_t)v[i] : (uint64_t)v[i];
        do {
            num[--m] = (char)('0' + a % 10);
            a /= 10;
        } while (a);
        size_t digits = sizeof num - m;
        int width = w[i] - (v[i] < 0 ? 1 : 0);
        if (v[i] < 0) b[k++] = '-';
        for (int z = (int)digits; z < width; z++) b[k++] = '0';
        memcpy(b + k, num + m, digits);
        k += digits;
        b[k++] = sep[i][0];
    }
    ds_catn(d, b, k);
    ds_cat(d, sb);
}

static bool valid_obs_type(sv t)
{
    const unsigned char *b = (const unsigned char *)t.p;
    return t.n == 3 && (b[0] == 'C' || b[0] == 'L' || b[0] == 'D' || b[0] == 'S' || b[0] == 'X') &&
           (b[1] >= '0' && b[1] <= '9') && b[1] != '0' && ((b[2] >= 'A' && b[2] <= 'Z') || b[0] == 'X');
}

/* ---- Cartes ordonnées ----------------------------------------------------------------------- */
static ge_sys_types *sys_find(ge_obs_report *r, uint32_t s)
{
    for (size_t k = 0; k < r->n_systems; k++)
        if (r->obs_types[k].sys == s) return &r->obs_types[k];
    return nullptr;
}

static void sys_types_free(ge_sys_types *t)
{
    for (size_t k = 0; k < t->n_types; k++) str_free(&t->types[k]);
    free(t->types);
    t->types = nullptr;
    t->n_types = 0;
}

/* Insère ou remet à vide la liste du système s (`obs_types.insert(s, Vec::new())`), en gardant
 * l'ordre des clés. */
static ge_sys_types *sys_reset(ge_obs_report *r, uint32_t s, size_t *cap, bool *oom)
{
    ge_sys_types *e = sys_find(r, s);
    if (e) {
        sys_types_free(e);
        return e;
    }
    if (r->n_systems == *cap) {
        size_t nc = *cap ? *cap * 2 : 8;
        ge_sys_types *q = realloc(r->obs_types, nc * sizeof *q);
        if (!q) {
            *oom = true;
            return nullptr;
        }
        r->obs_types = q;
        *cap = nc;
    }
    size_t k = r->n_systems;
    while (k > 0 && r->obs_types[k - 1].sys > s) {
        r->obs_types[k] = r->obs_types[k - 1];
        k--;
    }
    r->obs_types[k] = (ge_sys_types){s, nullptr, 0, false, 0};
    r->n_systems++;
    return &r->obs_types[k];
}

static void sys_push_type(ge_sys_types *e, sv t, bool *oom)
{
    if (*oom) return;
    ge_string *q = realloc(e->types, (e->n_types + 1) * sizeof *q);
    if (!q) {
        *oom = true;
        return;
    }
    e->types = q;
    e->types[e->n_types++] = str_dup(t.p, t.n, oom);
}

typedef struct {
    ge_sat_report *v;
    size_t n, cap;
} sats_t;

static ge_sat_report *sat_entry(sats_t *ss, sv id, bool *oom)
{
    for (size_t k = 0; k < ss->n; k++)
        if (str_eq(ss->v[k].sat, id.p, id.n)) return &ss->v[k];
    if (ss->n == ss->cap) {
        size_t nc = ss->cap ? ss->cap * 2 : 16;
        ge_sat_report *q = realloc(ss->v, nc * sizeof *q);
        if (!q) {
            *oom = true;
            return nullptr;
        }
        ss->v = q;
        ss->cap = nc;
    }
    ge_sat_report *e = &ss->v[ss->n++];
    memset(e, 0, sizeof *e);
    e->sat = str_dup(id.p, id.n, oom);
    return e;
}

static void sat_count(ge_sat_report *e, ge_string ty, bool *oom)
{
    for (size_t k = 0; k < e->n_obs; k++)
        if (str_eq(e->obs[k].type, ty.s, ty.len)) {
            e->obs[k].count++;
            return;
        }
    if (*oom) return;
    ge_obs_count *q = realloc(e->obs, (e->n_obs + 1) * sizeof *q);
    if (!q) {
        *oom = true;
        return;
    }
    e->obs = q;
    e->obs[e->n_obs++] = (ge_obs_count){str_dup(ty.s, ty.len, oom), 1};
}

/* ---- Lignes ---------------------------------------------------------------------------------- */
typedef struct {
    sv *v;
    size_t n;
} lines_t;

/* `str::lines()` */
static bool split_lines(const char *text, size_t n, lines_t *out)
{
    size_t cnt = 0;
    for (size_t i = 0; i < n; i++)
        if (text[i] == '\n') cnt++;
    out->v = malloc((cnt + 1) * sizeof *out->v);
    if (!out->v) return false;
    out->n = 0;
    size_t a = 0;
    while (a < n) {
        const char *nl = memchr(text + a, '\n', n - a);
        size_t b = nl ? (size_t)(nl - text) : n;
        size_t e = b;
        if (nl && e > a && text[e - 1] == '\r') e--;
        out->v[out->n++] = (sv){text + a, e - a};
        a = nl ? b + 1 : n;
    }
    return true;
}

void ge_obs_report_free(ge_obs_report *r)
{
    if (!r) return;
    str_free(&r->version);
    str_free(&r->marker);
    str_free(&r->receiver);
    str_free(&r->antenna);
    str_free(&r->first);
    str_free(&r->last);
    for (size_t k = 0; k < r->n_systems; k++) sys_types_free(&r->obs_types[k]);
    free(r->obs_types);
    for (size_t k = 0; k < r->n_findings; k++) str_free(&r->findings[k].message);
    free(r->findings);
    for (size_t k = 0; k < r->n_sats; k++) {
        str_free(&r->sats[k].sat);
        for (size_t j = 0; j < r->sats[k].n_obs; j++) str_free(&r->sats[k].obs[j].type);
        free(r->sats[k].obs);
    }
    free(r->sats);
    memset(r, 0, sizeof *r);
}

static int cmp_f64(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

static void sort_sats(sats_t *ss)
{
    for (size_t k = 1; k < ss->n; k++) {
        ge_sat_report v = ss->v[k];
        size_t j = k;
        while (j > 0 && str_cmp(ss->v[j - 1].sat.s, ss->v[j - 1].sat.len, v.sat.s, v.sat.len) > 0) {
            ss->v[j] = ss->v[j - 1];
            j--;
        }
        ss->v[j] = v;
    }
    for (size_t s = 0; s < ss->n; s++) {
        ge_sat_report *e = &ss->v[s];
        for (size_t k = 1; k < e->n_obs; k++) {
            ge_obs_count v = e->obs[k];
            size_t j = k;
            while (j > 0 && str_cmp(e->obs[j - 1].type.s, e->obs[j - 1].type.len, v.type.s, v.type.len) > 0) {
                e->obs[j] = e->obs[j - 1];
                j--;
            }
            e->obs[j] = v;
        }
    }
}

int ge_check_obs(const char *text, size_t tn, ge_obs_report *out)
{
    if ((!text && tn) || !out) return GC_ERR_NULL;
    ge_obs_report r = {0};
    ctx_t c = {0};
    c.f = calloc(GE_MAX_FINDINGS, sizeof *c.f);
    lines_t L = {0};
    sats_t sats = {0};
    double *diffs = nullptr;
    size_t n_diffs = 0, cap_diffs = 0, sys_cap = 0;
    bool *oom = &c.oom;
    if (!c.f || !split_lines(text ? text : "", tn, &L)) {
        free(c.f);
        free(L.v);
        return GC_ERR_NOMEM;
    }
    bool seen[N_LABELS] = {0};
    bool pgm_precedent = false;
    double vnum = 0.0;
    bool has_cur = false;
    uint32_t cur_sys = 0;
    uint32_t *phase = nullptr;
    size_t n_phase = 0;
    bool has_interval = false, has_first_obs = false, has_marker_type = false;
    double interval = 0.0, first_t = 0.0;
    size_t first_sys_len = 0, marker_type_len = 0;
    bool has_end = false;
    size_t end = 0;
    ds_t d = {nullptr, 0, 0, oom};

    for (size_t i = 0; i < L.n; i++) {
        sv line = L.v[i];
        size_t n = i + 1;
        if (line.n > 80) {
            ds_cat(&d, "en-tête : ligne de ");
            ds_u(&d, line.n);
            ds_cat(&d, " caractères (80 au plus)");
            push(&c, GE_LEVEL_ERROR, n, &d);
        }
        sv label = trim_end(col(line, 60, 80));
        int known = -1;
        if (label.n < 64) {
            char lb[64];
            memcpy(lb, label.p, label.n);
            lb[label.n] = 0;
            if (memchr(label.p, 0, label.n) == nullptr) known = label_idx(lb);
        }
        /* RINEX 4, § 5.2.1 : l'historique PGM doit prolonger la deuxième ligne sans interruption. */
        bool pgm = known >= 0 && strcmp(LABELS[known], "PGM / RUN BY / DATE") == 0;
        if (vnum >= 4.0 && vnum < 5.0) {
            if (n == 2 && !pgm) ERR(&c, n, "la deuxième ligne doit être PGM / RUN BY / DATE");
            if (n > 2 && pgm && seen[known] && !pgm_precedent)
                ERR(&c, n, "les lignes PGM / RUN BY / DATE supplémentaires doivent suivre la deuxième ligne");
        }
        pgm_precedent = pgm;
        if (known < 0) {
            if (label.n == 0) {
                ERR(&c, n, "en-tête : étiquette absente des colonnes 61 à 80");
            } else {
                ds_cat(&d, "en-tête : étiquette inconnue « ");
                ds_catn(&d, label.p, label.n);
                ds_cat(&d, " »");
                push(&c, GE_LEVEL_WARNING, n, &d);
            }
            continue;
        }
        const char *kn = LABELS[known];
        if (i == 0 && strcmp(kn, "RINEX VERSION / TYPE") != 0) ERR(&c, n, "la première ligne doit être RINEX VERSION / TYPE");
        seen[known] = true;
        if (strcmp(kn, "RINEX VERSION / TYPE") == 0) {
            sv v = trim(col(line, 0, 9));
            str_free(&r.version);
            r.version = str_dup(v.p, v.n, oom);
            if (!parse_f64(v, &vnum)) vnum = 0.0;
            if (!(vnum >= 3.0 && vnum < 5.0)) {
                ds_cat(&d, "version « ");
                ds_catn(&d, v.p, v.n);
                ds_cat(&d, " » : 3.0x ou 4.0x attendue");
                push(&c, GE_LEVEL_ERROR, n, &d);
            }
            if (!sv_eq(col(line, 20, 21), "O")) ERR(&c, n, "type de fichier : « O » (observations) attendu en colonne 21");
        } else if (strcmp(kn, "MARKER NAME") == 0) {
            sv v = trim(col(line, 0, 60));
            str_free(&r.marker);
            r.marker = str_dup(v.p, v.n, oom);
        } else if (strcmp(kn, "MARKER TYPE") == 0) {
            has_marker_type = true;
            marker_type_len = trim(col(line, 0, 20)).n;
        } else if (strcmp(kn, "REC # / TYPE / VERS") == 0) {
            sv v = trim(col(line, 20, 40));
            str_free(&r.receiver);
            r.receiver = str_dup(v.p, v.n, oom);
        } else if (strcmp(kn, "ANT # / TYPE") == 0) {
            sv v = trim(col(line, 20, 40));
            str_free(&r.antenna);
            r.antenna = str_dup(v.p, v.n, oom);
        } else if (strcmp(kn, "APPROX POSITION XYZ") == 0) {
            bool ok = true;
            for (size_t k = 0; k < 3 && ok; k++) {
                double x;
                ok = parse_f64(trim(col(line, 14 * k, 14 * k + 14)), &x);
            }
            if (!ok) ERR(&c, n, "APPROX POSITION XYZ illisible (3F14.4)");
        } else if (strcmp(kn, "SYS / # / OBS TYPES") == 0) {
            uint32_t s = first_char(col(line, 0, 1));
            if (s != ' ') {
                if (!(s == 'G' || s == 'R' || s == 'E' || s == 'C' || s == 'J' || s == 'I' || s == 'S')) {
                    ds_cat(&d, "système « ");
                    ds_cp(&d, s);
                    ds_cat(&d, " » inconnu");
                    push(&c, GE_LEVEL_ERROR, n, &d);
                }
                uint64_t k;
                bool kok = parse_unsigned(trim(col(line, 3, 6)), UINT64_MAX, &k);
                if (!kok) ERR(&c, n, "nombre de types d'observation illisible (colonnes 4 à 6)");
                if (sys_find(&r, s)) {
                    ds_cat(&d, "types d'observation de ");
                    ds_cp(&d, s);
                    ds_cat(&d, " déclarés deux fois");
                    push(&c, GE_LEVEL_ERROR, n, &d);
                }
                /* declared.insert puis obs_types.insert(s, Vec::new()) */
                bool had = false;
                size_t prevk = 0;
                ge_sys_types *e0 = sys_find(&r, s);
                if (e0) {
                    had = e0->has_declared;
                    prevk = e0->declared;
                }
                ge_sys_types *e = sys_reset(&r, s, &sys_cap, oom);
                if (e) {
                    e->has_declared = kok ? true : had;
                    e->declared = kok ? (size_t)k : prevk;
                }
                has_cur = true;
                cur_sys = s;
            } else if (!has_cur) {
                ERR(&c, n, "suite de SYS / # / OBS TYPES sans système");
            }
            if (has_cur) {
                for (size_t k = 0; k < 13; k++) {
                    sv t = trim(col(line, 7 + 4 * k, 10 + 4 * k));
                    if (t.n == 0) continue;
                    if (!valid_obs_type(t)) {
                        ds_cat(&d, "type d'observation « ");
                        ds_catn(&d, t.p, t.n);
                        ds_cat(&d, " » mal formé");
                        push(&c, GE_LEVEL_ERROR, n, &d);
                    }
                    ge_sys_types *e = sys_find(&r, cur_sys);
                    if (!e) e = sys_reset(&r, cur_sys, &sys_cap, oom);
                    if (e) sys_push_type(e, t, oom);
                }
            }
        } else if (strcmp(kn, "SYS / PHASE SHIFT") == 0) {
            sv f = col(line, 0, 1);
            if (f.n) {
                uint32_t s = first_char(f);
                if (s != ' ') {
                    bool have = false;
                    for (size_t k = 0; k < n_phase; k++) have = have || phase[k] == s;
                    if (!have) {
                        uint32_t *q = realloc(phase, (n_phase + 1) * sizeof *q);
                        if (!q)
                            *oom = true;
                        else {
                            phase = q;
                            phase[n_phase++] = s;
                        }
                    }
                }
            }
        } else if (strcmp(kn, "INTERVAL") == 0) {
            double v;
            if (parse_f64(trim(col(line, 0, 10)), &v) && v > 0.0) {
                has_interval = true;
                interval = v;
            } else {
                ERR(&c, n, "INTERVAL illisible (F10.3, positif)");
            }
        } else if (strcmp(kn, "TIME OF FIRST OBS") == 0) {
            int64_t y, mo, dd, h, mi;
            double s;
            bool ok = parse_i64(trim(col(line, 0, 6)), &y) && parse_i64(trim(col(line, 6, 12)), &mo) &&
                      parse_i64(trim(col(line, 12, 18)), &dd) && parse_i64(trim(col(line, 18, 24)), &h) &&
                      parse_i64(trim(col(line, 24, 30)), &mi) && parse_f64(trim(col(line, 30, 43)), &s);
            if (ok) {
                double t;
                if (civil_seconds(y, mo, dd, h, mi, s, &t)) {
                    has_first_obs = true;
                    first_t = t;
                    first_sys_len = trim(col(line, 48, 51)).n;
                } else {
                    ERR(&c, n, "TIME OF FIRST OBS hors calendrier");
                }
            } else {
                ERR(&c, n, "TIME OF FIRST OBS illisible (5I6,F13.7,5X,A3)");
            }
        } else if (strcmp(kn, "END OF HEADER") == 0) {
            has_end = true;
            end = i;
            break;
        }
        if (strcmp(kn, "SYS / # / OBS TYPES") != 0 && strcmp(kn, "COMMENT") != 0) has_cur = false;
    }

    size_t epochs = 0;
    if (!has_end) {
        ERR(&c, 0, "END OF HEADER absent : en-tête non terminé");
        goto finish;
    }
#define SEEN(lab) seen[label_idx(lab)]
    {
        bool v3 = vnum < 4.0;
        const char *required[11] = {"PGM / RUN BY / DATE", "MARKER NAME",          "OBSERVER / AGENCY",
                                    "REC # / TYPE / VERS", "ANT # / TYPE",         "ANTENNA: DELTA H/E/N",
                                    "SYS / # / OBS TYPES", "TIME OF FIRST OBS"};
        size_t nreq = 8;
        bool has_glo = sys_find(&r, 'R') != nullptr;
        if (has_glo) required[nreq++] = "GLONASS SLOT / FRQ #";
        if (v3) {
            required[nreq++] = "SYS / PHASE SHIFT";
            if (has_glo) required[nreq++] = "GLONASS COD/PHS/BIS";
        }
        for (size_t k = 0; k < nreq; k++)
            if (!SEEN(required[k])) {
                ds_cat(&d, "enregistrement obligatoire absent : ");
                ds_cat(&d, required[k]);
                push(&c, GE_LEVEL_ERROR, 0, &d);
            }
        if (!SEEN("APPROX POSITION XYZ")) WARN(&c, 0, "APPROX POSITION XYZ absent (facultatif seulement pour un mobile)");
        if (!has_marker_type)
            WARN(&c, 0, "MARKER TYPE absent : requis sauf pour GEODETIC et NON_GEODETIC");
        else if (marker_type_len == 0)
            ERR(&c, 0, "MARKER TYPE vide");
        if (!v3) {
            const char *dep[2] = {"SYS / PHASE SHIFT", "GLONASS COD/PHS/BIS"};
            for (int k = 0; k < 2; k++)
                if (SEEN(dep[k])) {
                    ds_cat(&d, dep[k]);
                    ds_cat(&d, " : déprécié en RINEX 4, à omettre");
                    push(&c, GE_LEVEL_WARNING, 0, &d);
                }
        }
        if (v3) {
            for (size_t k = 0; k < r.n_systems; k++) {
                ge_sys_types *e = &r.obs_types[k];
                bool has_phase = false;
                for (size_t j = 0; j < e->n_types; j++) has_phase = has_phase || (e->types[j].len && e->types[j].s[0] == 'L');
                bool in_ps = false;
                for (size_t j = 0; j < n_phase; j++) in_ps = in_ps || phase[j] == e->sys;
                if (has_phase && SEEN("SYS / PHASE SHIFT") && !in_ps) {
                    ds_cat(&d, "SYS / PHASE SHIFT : aucun enregistrement pour ");
                    ds_cp(&d, e->sys);
                    push(&c, GE_LEVEL_ERROR, 0, &d);
                }
            }
        }
        for (size_t k = 0; k < r.n_systems; k++) {
            ge_sys_types *e = &r.obs_types[k];
            if (e->has_declared && e->declared != e->n_types) {
                ds_cat(&d, "SYS / # / OBS TYPES de ");
                ds_cp(&d, e->sys);
                ds_cat(&d, " : ");
                ds_u(&d, e->declared);
                ds_cat(&d, " annoncés, ");
                ds_u(&d, e->n_types);
                ds_cat(&d, " listés");
                push(&c, GE_LEVEL_ERROR, 0, &d);
            }
        }
        bool any_s = false;
        for (size_t k = 0; k < r.n_systems; k++)
            for (size_t j = 0; j < r.obs_types[k].n_types; j++)
                any_s = any_s || (r.obs_types[k].types[j].len && r.obs_types[k].types[j].s[0] == 'S');
        if (any_s && !SEEN("SIGNAL STRENGTH UNIT")) WARN(&c, 0, "observations S sans SIGNAL STRENGTH UNIT (DBHZ recommandé)");
        if (!SEEN("LEAP SECONDS")) WARN(&c, 0, "LEAP SECONDS absent (recommandé)");
        if (r.n_systems > 1 && has_first_obs && first_sys_len == 0)
            ERR(&c, 0, "TIME OF FIRST OBS sans système de temps (obligatoire en multi-GNSS)");
    }

    /* Données */
    {
        bool has_prev = false;
        double prev_t = 0.0;
        size_t i = end + 1;
        ge_string *in_epoch = nullptr;
        size_t n_in = 0;
        while (i < L.n && !*oom) {
            sv line = L.v[i];
            size_t n = i + 1;
            i += 1;
            if (trim(line).n == 0) continue;
            if (line.p[0] != '>') {
                ERR(&c, n, "ligne hors d'un enregistrement d'époque (« > » attendu)");
                continue;
            }
            int64_t y, mo, dd, h, mi;
            double s;
            bool oky = parse_i64(trim(col(line, 2, 6)), &y), okmo = parse_i64(trim(col(line, 7, 9)), &mo),
                 okd = parse_i64(trim(col(line, 10, 12)), &dd), okh = parse_i64(trim(col(line, 13, 15)), &h),
                 okmi = parse_i64(trim(col(line, 16, 18)), &mi), oks = parse_f64(trim(col(line, 18, 29)), &s);
            uint64_t flag, nsat;
            bool okf = parse_unsigned(trim(col(line, 31, 32)), 255, &flag);
            bool okn = parse_unsigned(trim(col(line, 32, 35)), UINT64_MAX, &nsat);
            if (!(okf && okn)) {
                ERR(&c, n, "enregistrement d'époque illisible (indicateur ou nombre de satellites)");
                continue;
            }
            if (flag > 1) {
                i += (size_t)nsat;
                continue;
            }
            double t;
            bool tok = oky && okmo && okd && okh && okmi && oks && civil_seconds(y, mo, dd, h, mi, s, &t);
            if (!tok) {
                ERR(&c, n, "date de l'époque illisible (> AAAA MM JJ hh mm ss.sssssss)");
                i += (size_t)nsat;
                continue;
            }
            ds_t lab = {nullptr, 0, 0, oom};
            fmt_epoch(&lab, y, mo, dd, h, mi, s);
            if (epochs == 0) {
                str_free(&r.first);
                r.first = str_dup(lab.s, lab.len, oom);
                r.has_first = true;
                if (has_first_obs && fabs(t - first_t) > 1e-6) ERR(&c, n, "première époque différente de TIME OF FIRST OBS");
            }
            if (has_prev) {
                if (t <= prev_t)
                    ERR(&c, n, "époque non postérieure à la précédente");
                else {
                    if (n_diffs == cap_diffs) {
                        size_t nc = cap_diffs ? cap_diffs * 2 : 64;
                        double *q = realloc(diffs, nc * sizeof *q);
                        if (!q)
                            *oom = true;
                        else {
                            diffs = q;
                            cap_diffs = nc;
                        }
                    }
                    if (n_diffs < cap_diffs) diffs[n_diffs++] = t - prev_t;
                }
            }
            has_prev = true;
            prev_t = t;
            str_free(&r.last);
            r.last = ds_take(&lab);
            r.has_last = true;
            epochs += 1;
            for (size_t k = 0; k < n_in; k++) str_free(&in_epoch[k]);
            n_in = 0;
            for (uint64_t q = 0; q < nsat; q++) {
                if (i >= L.n) {
                    ERR(&c, n, "fichier tronqué : satellites annoncés manquants");
                    break;
                }
                sv sl = L.v[i];
                size_t sn = i + 1;
                i += 1;
                if (sl.n && sl.p[0] == '>') {
                    ERR(&c, sn, "moins de satellites que le nombre annoncé à l'époque");
                    i -= 1;
                    break;
                }
                sv id = col(sl, 0, 3);
                uint32_t s0 = first_char(id);
                bool ascii = true;
                for (size_t k = 0; k < id.n; k++) ascii = ascii && (unsigned char)id.p[k] < 0x80;
                bool prn_ok = ascii && id.n == 3 && id.p[1] >= '0' && id.p[1] <= '9' && id.p[2] >= '0' && id.p[2] <= '9';
                if (!prn_ok) {
                    ds_cat(&d, "identifiant de satellite « ");
                    ds_catn(&d, id.p, id.n);
                    ds_cat(&d, " » (A1,I2.2 attendu)");
                    push(&c, GE_LEVEL_ERROR, sn, &d);
                    continue;
                }
                ge_sys_types *types = sys_find(&r, s0);
                if (!types) {
                    ds_cat(&d, "satellite ");
                    ds_catn(&d, id.p, id.n);
                    ds_cat(&d, " d'un système non déclaré");
                    push(&c, GE_LEVEL_ERROR, sn, &d);
                    continue;
                }
                bool dup = false;
                for (size_t k = 0; k < n_in; k++) dup = dup || str_eq(in_epoch[k], id.p, id.n);
                if (dup) {
                    ds_cat(&d, "satellite ");
                    ds_catn(&d, id.p, id.n);
                    ds_cat(&d, " deux fois dans l'époque");
                    push(&c, GE_LEVEL_ERROR, sn, &d);
                } else {
                    ge_string *nq = realloc(in_epoch, (n_in + 1) * sizeof *nq);
                    if (!nq)
                        *oom = true;
                    else {
                        in_epoch = nq;
                        in_epoch[n_in++] = str_dup(id.p, id.n, oom);
                    }
                }
                size_t lim;
                if (ckd_mul(&lim, (size_t)16, types->n_types) || ckd_add(&lim, lim, (size_t)3)) lim = SIZE_MAX;
                if (sl.n > lim) {
                    ds_cat(&d, "ligne de ");
                    ds_catn(&d, id.p, id.n);
                    ds_cat(&d, " plus longue que ses ");
                    ds_u(&d, types->n_types);
                    ds_cat(&d, " types déclarés");
                    push(&c, GE_LEVEL_ERROR, sn, &d);
                }
                ge_sat_report *e = sat_entry(&sats, id, oom);
                if (!e) break;
                e->epochs += 1;
                for (size_t k = 0; k < types->n_types; k++) {
                    ge_string ty = types->types[k];
                    size_t a = 3 + 16 * k;
                    sv v = col(sl, a, a + 14);
                    sv vt = trim(v);
                    if (vt.n == 0) continue;
                    double x;
                    if (!parse_f64(vt, &x)) {
                        ds_cat(&d, "valeur ");
                        ds_catn(&d, ty.s, ty.len);
                        ds_cat(&d, " de ");
                        ds_catn(&d, id.p, id.n);
                        ds_cat(&d, " illisible (F14.3)");
                        push(&c, GE_LEVEL_ERROR, sn, &d);
                        continue;
                    }
                    sat_count(e, ty, oom);
                    uint64_t lli;
                    if (!parse_unsigned(trim(col(sl, a + 14, a + 15)), 255, &lli)) lli = 0;
                    if (ty.len && ty.s[0] == 'L' && (lli & 1) == 1) e->slips += 1;
                }
            }
        }
        for (size_t k = 0; k < n_in; k++) str_free(&in_epoch[k]);
        free(in_epoch);
    }
    if (n_diffs) {
        double *ds = malloc(n_diffs * sizeof *ds);
        if (!ds) {
            *oom = true;
        } else {
            memcpy(ds, diffs, n_diffs * sizeof *ds);
            qsort(ds, n_diffs, sizeof *ds, cmp_f64);
            double typical = ds[n_diffs / 2];
            free(ds);
            double iv = has_interval ? interval : typical;
            r.has_interval = true;
            r.interval_s = iv;
            if (has_interval) {
                if (fabs(typical - interval) > 1e-3) {
                    ds_cat(&d, "INTERVAL ");
                    ds_f(&d, interval);
                    ds_cat(&d, " s, mais époques espacées de ");
                    ds_f(&d, typical);
                    ds_cat(&d, " s");
                    push(&c, GE_LEVEL_WARNING, 0, &d);
                }
            } else {
                WARN(&c, 0, "INTERVAL absent (recommandé)");
            }
            for (size_t k = 0; k < n_diffs; k++) {
                double x = diffs[k];
                if (x > 1.5 * iv) {
                    r.gaps += 1;
                    uint64_t m = gc_f64_as_u64(round(x / iv));
                    r.missing_epochs += (size_t)(m ? m - 1 : 0);
                }
            }
        }
    }
    if (epochs == 0) ERR(&c, 0, "aucune époque");

finish:
    sort_sats(&sats);
    for (size_t k = 0; k < sats.n; k++)
        sats.v[k].presence = epochs > 0 ? (double)sats.v[k].epochs / (double)epochs : 0.0;
    r.sats = sats.v;
    r.n_sats = sats.n;
    r.epochs = epochs;
    r.errors = c.errors;
    r.warnings = c.warnings;
    r.findings = c.f;
    r.n_findings = c.n;
    r.conform = c.errors == 0;
    free(d.s);
    free(diffs);
    free(phase);
    free(L.v);
    if (*oom) {
        ge_obs_report_free(&r);
        return GC_ERR_NOMEM;
    }
    ge_obs_report_free(out);
    *out = r;
    return GC_OK;
}
