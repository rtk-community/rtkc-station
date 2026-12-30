/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/position_report.rs (voir st_position_report.h). */
#include "station/st_position_report.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../../engine/src/ge_json.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_unicode.h"
#include "st_util.h"

typedef struct {
    bool panic, oom;
} ctx;

/* ---- Outils de texte --------------------------------------------------------------------- */
static ge_ds upper(ctx *c, ge_sv s)
{
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    st_str_upper(&d, s.p, s.n);
    if (d.oom) c->oom = true;
    return d;
}

static size_t find(ge_sv h, size_t from, const char *lit)
{
    size_t l = strlen(lit);
    for (size_t i = from; i + l <= h.n; i++)
        if (memcmp(h.p + i, lit, l) == 0) return i;
    return SIZE_MAX;
}
static bool contains(ge_sv h, const char *lit) { return find(h, 0, lit) != SIZE_MAX; }
static bool starts(ge_sv h, const char *lit)
{
    size_t l = strlen(lit);
    return h.n >= l && memcmp(h.p, lit, l) == 0;
}
static ge_sv dsv(const ge_ds *d) { return ge_sv_of(d->s ? d->s : "", d->len); }
static bool boundary(ge_sv s, size_t i)
{
    return i == s.n || (i < s.n && ((unsigned char)s.p[i] & 0xC0) != 0x80);
}

/* Points de code d'une chaîne (UTF-8 valide supposé ; un octet invalide compte pour un). */
static uint32_t *chars(ctx *c, ge_sv s, size_t *n)
{
    uint32_t *v = malloc((s.n + 1) * sizeof *v);
    if (!v) {
        c->oom = true;
        *n = 0;
        return nullptr;
    }
    size_t k = 0, i = 0;
    while (i < s.n) {
        uint32_t cp;
        size_t l = gc_utf8_decode((const uint8_t *)s.p + i, s.n - i, &cp);
        if (!l) {
            cp = (unsigned char)s.p[i];
            l = 1;
        }
        v[k++] = cp;
        i += l;
    }
    *n = k;
    return v;
}

static bool adigit(uint32_t c) { return c >= '0' && c <= '9'; }

/* `nums` : tous les nombres d'une chaîne. */
static size_t nums(ctx *c, ge_sv s, double **out)
{
    size_t n;
    uint32_t *b = chars(c, s, &n);
    *out = nullptr;
    if (!b) return 0;
    double *v = malloc((n + 1) * sizeof *v);
    if (!v) {
        free(b);
        c->oom = true;
        return 0;
    }
    for (size_t k=0;k<n;k++) if (b[k] == 0x2212 || b[k] == 0x2013) b[k] = '-';
    size_t m = 0, i = 0;
    while (i < n) {
        uint32_t ch = b[i];
        bool sgn = (ch == '-' || ch == '+') && i + 1 < n && adigit(b[i + 1]);
        if (!(adigit(ch) || sgn)) {
            i++;
            continue;
        }
        size_t start = i;
        bool glued = start > 0 && (st_is_alphabetic(b[start - 1]) || b[start - 1] == '_');
        size_t j = sgn ? i + 1 : i;
        bool dot = false;
        while (j < n) {
            if (adigit(b[j])) {
                j++;
            } else if (!dot && (b[j] == '.' || b[j] == ',') && j + 1 < n && adigit(b[j + 1])) {
                dot = true;
                j++;
            } else {
                break;
            }
        }
        if (!glued) {
            char *t = malloc(j - start + 1);
            if (!t) {
                c->oom = true;
                break;
            }
            for (size_t k = start; k < j; k++) t[k - start] = b[k] == ',' ? '.' : (char)b[k];
            double x;
            if (gc_parse_f64(t, j - start, &x)) v[m++] = x;
            free(t);
        }
        i = j;
    }
    free(b);
    *out = v;
    return m;
}

static bool first_num(ctx *c, ge_sv s, double *x)
{
    double *v;
    size_t n = nums(c, s, &v);
    bool ok = n > 0;
    if (ok) *x = v[0];
    free(v);
    return ok;
}

/* `after(line, key)` (clé ASCII). */
static bool after(ctx *c, ge_sv line, const char *key, ge_sv *out)
{
    ge_ds up = upper(c, line);
    size_t at = find(dsv(&up), 0, key);
    ge_ds_free(&up);
    if (at == SIZE_MAX) return false;
    size_t from = at + strlen(key);
    ge_sv rest = boundary(line, from) ? ge_sv_of(line.p + from, line.n - from) : ge_sv_of("", 0);
    rest = ge_sv_trim_start(rest);
    if (rest.n && (rest.p[0] == ':' || rest.p[0] == '=')) rest = ge_sv_of(rest.p + 1, rest.n - 1);
    *out = ge_sv_trim(rest);
    return true;
}

static const char *frame_of(ctx *c, ge_sv text)
{
    static const char *const K[14][2] = {
        {"RGF93", "RGF93"},       {"ETRF2000", "ETRF2000"}, {"ETRF2014", "ETRF2014"},
        {"ETRF2020", "ETRF2020"}, {"ETRS89", "ETRS89"},     {"ITRF2020", "ITRF2020"},
        {"IGS20", "ITRF2020 (IGS20)"}, {"ITRF2014", "ITRF2014"}, {"IGB14", "ITRF2014 (IGb14)"},
        {"ITRF2008", "ITRF2008"}, {"NAD83", "NAD83"},       {"GDA2020", "GDA2020"},
        {"WGS84", "WGS84"},       {"WGS 84", "WGS84"},
    };
    ge_ds up = upper(c, text);
    const char *r = nullptr;
    static const int family[14] = {0,0,2,3,0,5,5,7,7,9,10,11,5,5};
    int selected = -1;
    for (int k = 0; k < 14; k++) {
        if (!contains(dsv(&up), K[k][0])) continue;
        /* ETRS89 peut accompagner chacune de ses réalisations ETRF.
         * Deux réalisations précises différentes restent incompatibles. */
        if (k == 4 && selected >= 1 && selected <= 3) continue;
        if (selected >= 0 && family[selected] != family[k]) {
            /* Un rapport à deux repères ne permet pas de choisir par priorité. */
            r = nullptr;
            break;
        }
        if (!r) { r = K[k][1]; selected = k; }
    }
    ge_ds_free(&up);
    return r;
}

static void set_ostr(st_ostr *o, ge_sv v)
{
    ge_ds_free(&o->s);
    o->some = true;
    ge_ds_catn(&o->s, "", 0);
    ge_ds_sv(&o->s, v);
}
static void set_ostr_c(st_ostr *o, const char *v) { set_ostr(o, ge_sv_cstr(v)); }

static bool letter(char c) { return c >= 'A' && c <= 'Z'; }

/* Lire un champ de coordonnées en entier. Pas de recherche de nombre à
 * travers les mots du libellé, les signes ou les caractères inconnus. */
static bool take(ge_sv *s, const char *word)
{
    size_t n = strlen(word);
    if (!starts(*s, word)) return false;
    s->p += n;
    s->n -= n;
    return true;
}
static bool word(ge_sv *s, const char *key)
{
    ge_sv t = *s;
    if (!take(&t, key)) return false;
    if (t.n && (letter(t.p[0]) || t.p[0] == '_' || (unsigned char)t.p[0] >= 128)) return false;
    *s = t;
    return true;
}
static bool number(ge_sv *s, bool sign, double *value)
{
    bool neg = sign && (take(s, "-") || take(s, "−") || take(s, "–"));
    if (sign && !neg) (void)take(s, "+");
    char token[96];
    size_t n = 0;
    bool decimal = false;
    if (!s->n || !adigit(s->p[0])) return false;
    while (n < s->n && n < sizeof token) {
        char ch = s->p[n];
        if (!decimal && (ch == ',' || ch == '.') && n + 1 < s->n && adigit(s->p[n+1])) {
            decimal = true;
            ch = '.';
        } else if (!adigit(ch)) break;
        token[n++] = ch;
    }
    if (n == sizeof token || !gc_parse_f64(token, n, value) || !isfinite(*value)) return false;
    if (neg) *value = -*value;
    s->p += n;
    s->n -= n;
    return true;
}
static int compass(ge_sv *s, bool lat)
{
    if (lat) {
        if (word(s,"NORD") || word(s,"NORTH") || word(s,"N")) return 1;
        if (word(s,"SUD") || word(s,"SOUTH") || word(s,"S")) return -1;
    } else {
        if (word(s,"OUEST") || word(s,"WEST") || word(s,"W") || word(s,"O")) return -1;
        if (word(s,"EST") || word(s,"EAST") || word(s,"E")) return 1;
    }
    return 0;
}
static bool degree(ge_sv *s)
{
    return take(s,"°") || word(s,"DEGRÉS") || word(s,"DEGRÉ") || word(s,"DEGRES") ||
           word(s,"DEGRE") || word(s,"DEG") || word(s,"DEGREE") || word(s,"DEGREES");
}
static bool coordinate(ge_sv *s, bool lat, int direction, double *out)
{
    ge_sv t = ge_sv_trim(*s);
    if (take(&t,"(")) {
        t = ge_sv_trim_start(t);
        if (!degree(&t) && !take(&t,"WGS 84") && !take(&t,"WGS84")) return false;
        t = ge_sv_trim_start(t);
        if (!take(&t,")")) return false;
        t = ge_sv_trim_start(t);
    }
    if (!direction) direction = compass(&t,lat);
    t = ge_sv_trim_start(t);
    if (take(&t,":") || take(&t,"=")) t = ge_sv_trim_start(t);
    if (!direction) direction = compass(&t,lat);
    t = ge_sv_trim_start(t);
    bool positive = starts(t,"+");
    double deg, min = 0, sec = 0;
    if (!number(&t,true,&deg)) return false;
    t = ge_sv_trim_start(t);
    bool symbol = degree(&t);
    t = ge_sv_trim_start(t);
    if (t.n && adigit(t.p[0])) {
        if (fabs(deg) != trunc(fabs(deg)) || !number(&t,false,&min) || min >= 60) return false;
        t = ge_sv_trim_start(t);
        bool minutes = take(&t,"'") || take(&t,"′") || word(&t,"MIN") || word(&t,"MINUTE") || word(&t,"MINUTES");
        t = ge_sv_trim_start(t);
        if (t.n && adigit(t.p[0])) {
            if (min != trunc(min) || !number(&t,false,&sec) || sec >= 60) return false;
            t = ge_sv_trim_start(t);
            if (!(take(&t,"\"") || take(&t,"″") || word(&t,"SEC") || word(&t,"SECONDS") ||
                  word(&t,"SECOND") || word(&t,"SECONDES") || word(&t,"SECONDE")) && minutes)
                (void)word(&t,"S");
            t = ge_sv_trim_start(t);
        } else if (!symbol && !minutes) return false;
    }
    if (!direction) direction = compass(&t,lat);
    t = ge_sv_trim_start(t);
    if (word(&t,"SIGMA")) {
        t = ge_sv_trim_start(t);
        double sigma;
        if (t.n && !number(&t,false,&sigma)) return false;
    }
    if ((direction > 0 && signbit(deg)) || (direction < 0 && positive)) return false;
    double angle = fabs(deg) + min / 60.0 + sec / 3600.0;
    if (angle > (lat ? 90 : 180)) return false;
    *out = direction < 0 || signbit(deg) ? -angle : angle;
    *s = ge_sv_trim(t);
    return true;
}

static bool angle(ctx *c, ge_sv s, bool latitude, double *out)
{
    ge_ds up = upper(c, s);
    ge_sv u = dsv(&up);
    /* Les colonnes de précision et les solutions multiples appartiennent
     * aux formats IGN et OPUS. Ne pas prendre le S de degrés pour Sud. */
    const char *units[] = {"DEGRÉS", "DEGRÉ", "DEGREES", "DEGREE"};
    for (size_t j=0; j<sizeof units / sizeof *units; ++j) {
        size_t k = find(u,0,units[j]);
        if (k!=SIZE_MAX) memset(up.s+k,' ',strlen(units[j]));
    }
    if (contains(u,"MIN")) {
        size_t k = find(u,0," S");
        if (k!=SIZE_MAX && k+2==u.n) up.s[k+1]=' ';
    }
    size_t stop = find(u,0,"SIGMA");
    if (stop < u.n) u.n=stop;
    stop = find(u,0,"LON");
    if (latitude && stop < u.n) u.n=stop;
    static const char *const names[] = {"NORD", "NORTH", "SUD", "SOUTH",
                                        "EST", "EAST", "OUEST", "WEST"};
    for (size_t i = 0; i < u.n;) {
        if (!letter(u.p[i])) {
            ++i;
            continue;
        }
        size_t start = i;
        while (i < u.n && letter(u.p[i])) ++i;
        for (size_t k = 0; k < sizeof names / sizeof *names; ++k)
            if (i - start == strlen(names[k]) && !memcmp(u.p + start, names[k], i - start))
                memset(up.s + start + 1, ' ', i - start - 1);
    }
    int direction = 0;
    bool ok = true;
    /* Une lettre de direction peut toucher le nombre, jamais une autre lettre.
     * Les mots « sec » et « sigma » ne désignent pas le sud. */
    for (size_t i = 0; i < u.n; i++) {
        char ch = u.p[i];
        if (!ch || !strchr("NSWEO", ch) || (i && letter(u.p[i-1])) ||
            (i+1 < u.n && letter(u.p[i+1]))) continue;
        int sign = ch == 'S' || ch == 'W' || ch == 'O' ? -1 : 1;
        if (latitude != (ch == 'N' || ch == 'S') || (direction && direction != sign)) ok = false;
        direction = sign;
        up.s[i] = ' ';
    }
    double *v;
    size_t n = nums(c, u, &v);
    bool minutes = contains(u, "°") || contains(u, "'") || contains(u, "′") || contains(u, "MIN");
    ge_ds_free(&up);
    if (!ok || n == 0 || !isfinite(v[0]) || (direction > 0 && signbit(v[0]))) {
        free(v);
        return false;
    }
    double a = fabs(v[0]);
    if (n >= 2 && a == trunc(a) && (n >= 3 || minutes)) {
        if (!(v[1] >= 0.0 && v[1] < 60.0) ||
            (n >= 3 && !(v[2] >= 0.0 && v[2] < 60.0))) {
            free(v);
            return false;
        }
        a += v[1] / 60.0;
        if (n >= 3) a += v[2] / 3600.0;
    } else if (n == 2 && a == trunc(a)) {
        free(v);
        return false;
    }
    *out = (direction < 0 || signbit(v[0])) ? -a : a;
    free(v);
    return true;
}



static bool ecef_ok(const double p[3])
{
    double r = sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    return r >= 6300000.0 && r < 6400000.0;
}

static void to_llh(const double p[3], double o[3])
{
    gc_llh l = gc_ecef_to_llh((gc_ecef){p[0], p[1], p[2]});
    o[0] = l.lat;
    o[1] = l.lon;
    o[2] = l.h;
}
static void to_ecef(const double p[3], double o[3])
{
    gc_ecef e = gc_llh_to_ecef((gc_llh){p[0], p[1], p[2]});
    o[0] = e.x;
    o[1] = e.y;
    o[2] = e.z;
}

static bool alnum_b(unsigned char b) { return (b >= '0' && b <= '9') || ((b | 32) >= 'a' && (b | 32) <= 'z'); }

/* `xyz(lines)`. */
static bool xyz(ctx *c, const ge_sv *lines, size_t nl, double out[3])
{
    static const char *const KEY[3] = {"X", "Y", "Z"};
    bool has[3] = {false, false, false};
    double v[3] = {0, 0, 0};
    for (size_t li = 0; li < nl && !c->panic; li++) {
        ge_sv t = ge_sv_trim(lines[li]);
        ge_ds upd = upper(c, t);
        ge_sv up = dsv(&upd);
        for (int k = 0; k < 3 && !c->panic; k++) {
            if (has[k]) continue;
            size_t from = 0, at;
            while ((at = find(up, from, KEY[k])) != SIZE_MAX) {
                bool before_ok = at == 0 || !alnum_b((unsigned char)up.p[at - 1]);
                ge_sv rest = ge_sv_trim_start(ge_sv_of(up.p + at + 1, up.n - at - 1));
                if (before_ok && (starts(rest, ":") || starts(rest, "=") || starts(rest, "(M)"))) {
                    /* `&t[at + 1..]` : panique si la position (prise dans la majuscule) n'est pas
                     * une limite de caractère de t. */
                    if (!boundary(t, at + 1)) {
                        c->panic = true;
                        break;
                    }
                    double x;
                    if (first_num(c, ge_sv_of(t.p + at + 1, t.n - at - 1), &x) && fabs(x) > 1000.0) {
                        has[k] = true;
                        v[k] = x;
                        break;
                    }
                }
                from = at + 1;
            }
        }
        ge_ds_free(&upd);
    }
    if (c->panic || !has[0] || !has[1] || !has[2]) return false;
    if (!ecef_ok(v)) return false;
    memcpy(out, v, sizeof v);
    return true;
}

static bool uncalibrated(ctx *c, ge_sv antenna)
{
    ge_ds upd = upper(c, antenna);
    ge_sv up = dsv(&upd);
    bool r = up.n == 0 || contains(up, "ADVNULLANTENNA") || contains(up, "UNKNOWN") || starts(up, "NONE");
    ge_ds_free(&upd);
    return r;
}

static void warn(st_pr_parsed *p, ge_ds *w)
{
    ge_ds *n = realloc(p->warnings, (p->n_warnings + 1) * sizeof *n);
    if (!n) {
        ge_ds_free(w);
        return;
    }
    p->warnings = n;
    p->warnings[p->n_warnings++] = *w;
    *w = (ge_ds){0};
}
static void warn_c(st_pr_parsed *p, const char *s)
{
    ge_ds w = {0};
    ge_ds_cat(&w, s);
    warn(p, &w);
}

void st_pr_free(st_pr_parsed *p)
{
    ge_ds_free(&p->service_name);
    ge_ds_free(&p->frame.s);
    ge_ds_free(&p->epoch.s);
    ge_ds_free(&p->computed_on.s);
    ge_ds_free(&p->software.s);
    ge_ds_free(&p->antenna.s);
    ge_ds_free(&p->origin);
    ge_ds_free(&p->convention);
    for (size_t k = 0; k < p->n_warnings; k++) ge_ds_free(&p->warnings[k]);
    free(p->warnings);
    memset(p, 0, sizeof *p);
}

static const char *const E_AUCUNE = "aucune position reconnue dans ce texte : saisissez-la à la main";

static st_pr_status finish(ctx *c, st_pr_parsed *p, const char **err)
{
    if (c->panic) return ST_PR_PANIC;
    if (!p->has_ecef && !p->has_llh) {
        *err = E_AUCUNE;
        return ST_PR_ERR;
    }
    if (!p->has_llh) {
        to_llh(p->ecef, p->llh);
        p->has_llh = true;
    }
    if (!p->has_ecef) {
        to_ecef(p->llh, p->ecef);
        p->has_ecef = true;
    }
    {
        double d[3];
        to_ecef(p->llh, d);
        double dx = d[0] - p->ecef[0], dy = d[1] - p->ecef[1], dz = d[2] - p->ecef[2];
        double gap = sqrt(dx * dx + dy * dy + dz * dz);
        if (gap > 0.05) {
            ge_ds w = {0};
            ge_ds_cat(&w, "les coordonnées cartésiennes et géographiques du rapport diffèrent de ");
            ge_ds_fixed(&w, gap, 0, 2);
            ge_ds_cat(&w, " m : vérifiez le repère et l'ellipsoïde");
            warn(p, &w);
        }
    }
    if (!p->frame.some) {
        warn_c(p, "repère non indiqué : précisez-le (RGF93 pour le réseau Centipède)");
    } else {
        ge_sv f = dsv(&p->frame.s);
        if (!(starts(f, "RGF93") || starts(f, "ETRS89") || starts(f, "ETRF"))) {
            ge_ds w = {0};
            ge_ds_cat(&w, "repère ");
            ge_ds_sv(&w, f);
            ge_ds_cat(&w, " : le réseau Centipède attend RGF93 / ETRS89. La Station ne convertit pas : "
                          "faites calculer la position dans ce repère (IGN « Calcul GNSS en ligne »), "
                          "sinon l'écart peut atteindre plusieurs décimètres");
            warn(p, &w);
        }
    }
    if (!p->epoch.some) warn_c(p, "époque des coordonnées non indiquée : à confirmer");
    double h = p->has_arp_height ? p->arp_height_m : 0.0;
    ge_sv ant = p->antenna.some ? dsv(&p->antenna.s) : ge_sv_of("", 0);
    ge_sv antt = ge_sv_trim(ant);
    bool unc = uncalibrated(c, ant);
    ge_ds_free(&p->convention);
    if (p->antenna.some && unc && fabs(h) < 1e-4) {
        p->point = "phase_center";
        p->has_arp_llh = p->has_llh;
        memcpy(p->arp_llh, p->llh, sizeof p->llh);
        ge_ds_cat(&p->convention, "Calcul fait avec l'antenne « ");
        ge_ds_sv(&p->convention, antt);
        ge_ds_cat(&p->convention,
                  " » et une hauteur ARP nulle : la position obtenue est un centre de phase moyen, pas "
                  "l'ARP. La Station la déclare telle quelle et n'ajoute aucun décalage (convention "
                  "ADVNULLANTENNA du réseau Centipède).");
    } else if (p->antenna.some && !unc && fabs(h) >= 1e-4) {
        p->point = "marker";
        p->has_arp_llh = true;
        p->arp_llh[0] = p->llh[0];
        p->arp_llh[1] = p->llh[1];
        p->arp_llh[2] = p->llh[2] + h;
        ge_ds_cat(&p->convention, "Calcul fait avec l'antenne calibrée « ");
        ge_ds_sv(&p->convention, antt);
        ge_ds_cat(&p->convention, " » et une hauteur ARP de ");
        ge_ds_fixed(&p->convention, h, 0, 4);
        ge_ds_cat(&p->convention, " m : la position du rapport est celle du repère au sol. La Station "
                                  "en déduit l'ARP en ajoutant cette hauteur (hauteur ellipsoïdale + ");
        ge_ds_fixed(&p->convention, h, 0, 4);
        ge_ds_cat(&p->convention, " m).");
    } else if (p->antenna.some && !unc) {
        p->point = "arp";
        p->has_arp_llh = true;
        memcpy(p->arp_llh, p->llh, sizeof p->llh);
        ge_ds_cat(&p->convention, "Calcul fait avec l'antenne calibrée « ");
        ge_ds_sv(&p->convention, antt);
        ge_ds_cat(&p->convention, " » sans hauteur : la position est celle de l'ARP, déclarée telle quelle.");
    } else {
        p->point = "unknown";
        p->has_arp_llh = true;
        memcpy(p->arp_llh, p->llh, sizeof p->llh);
        ge_ds_cat(&p->convention,
                  "Antenne et hauteur du calcul inconnues : la position est déclarée telle quelle ; "
                  "vérifiez si elle désigne l'ARP, un repère au sol ou un centre de phase.");
        if (fabs(h) >= 1e-4) {
            ge_ds w = {0};
            ge_ds_cat(&w, "hauteur d'antenne ");
            ge_ds_fixed(&w, h, 0, 4);
            ge_ds_cat(&w, " m avec une antenne inconnue : vérifiez la convention");
            warn(p, &w);
        }
    }
    ge_ds_free(&p->origin);
    ge_ds_catn(&p->origin, "", 0);
    ge_ds_sv(&p->origin, dsv(&p->service_name));
    if (p->computed_on.some) {
        ge_sv d = dsv(&p->computed_on.s);
        ge_ws_iter it = ge_ws(d);
        ge_sv w;
        ge_ds_cat(&p->origin, " du ");
        ge_ds_sv(&p->origin, ge_ws_next(&it, &w) ? w : d);
    }
    if (p->software.some) {
        ge_ds_cat(&p->origin, ", ");
        ge_ds_sv(&p->origin, dsv(&p->software.s));
    }
    if (p->has_sigma) {
        ge_ds t = {0};
        ge_ds_fixed(&t, p->sigma_neu_m[2] * 1000.0, 0, 1);
        for (size_t k = 0; k < t.len; k++)
            if (t.s[k] == '.') t.s[k] = ',';
        ge_ds_cat(&p->origin, ", exactitude H ±");
        ge_ds_catn(&p->origin, t.s ? t.s : "", t.len);
        ge_ds_cat(&p->origin, " mm");
        ge_ds_free(&t);
    }
    if (p->has_solutions) st_ds_printf(&p->origin, ", %zu solutions fixées", p->solutions);
    return c->oom ? ST_PR_NOMEM : ST_PR_OK;
}

/* ---- Lignes ------------------------------------------------------------------------------ */
static ge_sv *split_lines(ctx *c, ge_sv text, size_t *n)
{
    size_t cap = 16, k = 0;
    ge_sv *v = malloc(cap * sizeof *v);
    if (!v) {
        c->oom = true;
        *n = 0;
        return nullptr;
    }
    ge_lines it;
    ge_lines_init(&it, text.p, text.n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (k == cap) {
            cap *= 2;
            ge_sv *nv = realloc(v, cap * sizeof *nv);
            if (!nv) {
                c->oom = true;
                break;
            }
            v = nv;
        }
        v[k++] = l;
    }
    *n = k;
    return v;
}

static bool up_contains(ctx *c, ge_sv l, const char *lit)
{
    ge_ds u = upper(c, l);
    bool r = contains(dsv(&u), lit);
    ge_ds_free(&u);
    return r;
}

/* ---- IGN --------------------------------------------------------------------------------- */
static st_pr_status ign(ctx *c, ge_sv text, st_pr_parsed *p, const char **err)
{
    size_t nl;
    ge_sv *lines = split_lines(c, text, &nl);
    p->service = "ign";
    ge_ds_cat(&p->service_name, "calcul IGN");
    size_t res = 0;
    for (size_t i = 0; i < nl; i++)
        if (up_contains(c, lines[i], "RESULTATS")) {
            res = i;
            break;
        }
    for (size_t i = 0; i < nl; i++) {
        ge_sv l = lines[i];
        ge_ds upd = upper(c, l);
        ge_sv up = dsv(&upd);
        ge_sv a;
        if (contains(up, "DATE DU CALCUL") || contains(up, "DATE DE CALCUL")) {
            if (after(c, l, "CALCUL", &a))
                set_ostr(&p->computed_on, a);
            else
                p->computed_on.some = false;
        } else if (starts(up, "LOGICIEL")) {
            if (after(c, l, "LOGICIEL", &a)) {
                /* s.replace("GNSS Software ", "").trim() */
                ge_ds r = {0};
                ge_ds_catn(&r, "", 0);
                size_t from = 0, at;
                while ((at = find(a, from, "GNSS Software ")) != SIZE_MAX) {
                    ge_ds_catn(&r, a.p + from, at - from);
                    from = at + 14;
                }
                ge_ds_catn(&r, a.p + from, a.n - from);
                set_ostr(&p->software, ge_sv_trim(dsv(&r)));
                ge_ds_free(&r);
            } else {
                p->software.some = false;
            }
        } else if (contains(up, "EN-TETE ANTENNE")) {
            if (after(c, l, "EN-TETE ANTENNE", &a)) {
                ge_ds r = {0};
                ge_ds_catn(&r, "", 0);
                ge_ws_iter it = ge_ws(a);
                ge_sv w;
                bool first = true;
                while (ge_ws_next(&it, &w)) {
                    if (!first) ge_ds_ch(&r, ' ');
                    first = false;
                    ge_ds_sv(&r, w);
                }
                set_ostr(&p->antenna, dsv(&r));
                ge_ds_free(&r);
            } else {
                p->antenna.some = false;
            }
        } else if (contains(up, "EN-TETE ANT H/E/N")) {
            p->has_arp_height = after(c, l, "H/E/N", &a) && first_num(c, a, &p->arp_height_m);
        } else if (contains(up, "EPOQUE") && i >= res) {
            if (after(c, l, "COORDONNEES", &a) || after(c, l, "EPOQUE", &a))
                set_ostr(&p->epoch, a);
            else
                p->epoch.some = false;
        } else if ((contains(up, "E_N") || contains(up, "E_H")) && i >= res) {
            double n, e, h;
            bool okn = after(c, l, "E_N", &a) && first_num(c, a, &n);
            bool oke = after(c, l, "E_E", &a) && first_num(c, a, &e);
            bool okh = after(c, l, "E_H", &a) && first_num(c, a, &h);
            if (okn && oke && okh) {
                p->has_sigma = true;
                p->sigma_neu_m[0] = n;
                p->sigma_neu_m[1] = e;
                p->sigma_neu_m[2] = h;
            }
        } else if (starts(ge_sv_trim_start(up), "L1 N/E/H") || starts(ge_sv_trim_start(up), "L2 N/E/H")) {
            bool zero = true;
            if (after(c, l, "N/E/H", &a)) {
                double *v;
                size_t m = nums(c, a, &v);
                for (size_t k = 0; k < m; k++) zero &= fabs(v[k]) < 1e-6;
                free(v);
            }
            bool prev = p->phase_centers_zero < 0 ? true : p->phase_centers_zero == 1;
            p->phase_centers_zero = (prev && zero) ? 1 : 0;
        }
        ge_ds_free(&upd);
    }
    for (size_t i = res; i < nl; i++)
        if (up_contains(c, lines[i], "POSITION")) {
            const char *f = frame_of(c, lines[i]);
            if (f)
                set_ostr_c(&p->frame, f);
            else
                p->frame.some = false;
            size_t e = i + 6 < nl ? i + 6 : nl;
            p->has_ecef = xyz(c, lines + i, e - i, p->ecef);
            break;
        }
    for (size_t i = res; i < nl && !c->panic; i++)
        if (up_contains(c, lines[i], "GEOGRAPHIQUES")) {
            if (!p->frame.some) {
                const char *f = frame_of(c, lines[i]);
                if (f) set_ostr_c(&p->frame, f);
            }
            bool hla = false, hlo = false, hh = false;
            double la = 0, lo = 0, h = 0;
            size_t e = i + 6 < nl ? i + 6 : nl;
            for (size_t k = i; k < e; k++) {
                ge_sv l = lines[k], a;
                ge_ds upd = upper(c, l);
                ge_sv up = dsv(&upd);
                if (contains(up, "LATITUDE")) {
                    hla = after(c, l, "LATITUDE", &a) && angle(c, a, true, &la);
                } else if (contains(up, "LONGITUDE")) {
                    hlo = after(c, l, "LONGITUDE", &a) && angle(c, a, false, &lo);
                } else if (contains(up, "HELL") || contains(up, "HAUTEUR ELL")) {
                    hh = (after(c, l, "HELL", &a) || after(c, l, "ELLIPSOIDALE", &a)) && first_num(c, a, &h);
                }
                ge_ds_free(&upd);
            }
            if (hla && hlo && hh) {
                p->has_llh = true;
                p->llh[0] = la;
                p->llh[1] = lo;
                p->llh[2] = h;
            }
            break;
        }
    if (!p->frame.some && !c->panic) {
        ge_ds j = {0};
        ge_ds_catn(&j, "", 0);
        for (size_t i = res; i < nl; i++) {
            if (i > res) ge_ds_ch(&j, '\n');
            ge_ds_sv(&j, lines[i]);
        }
        const char *f = frame_of(c, dsv(&j));
        if (f) set_ostr_c(&p->frame, f);
        ge_ds_free(&j);
    }
    free(lines);
    return finish(c, p, err);
}

/* ---- OPUS -------------------------------------------------------------------------------- */
static st_pr_status opus(ctx *c, ge_sv text, st_pr_parsed *p, const char **err)
{
    p->service = "opus";
    ge_ds_cat(&p->service_name, "calcul OPUS (NGS)");
    bool hx = false, hy = false, hz = false, hla = false, hlo = false, hh = false;
    double x = 0, y = 0, z = 0, la = 0, lo = 0, h = 0;
    st_ostr itrf = {0};
    ge_lines it;
    ge_lines_init(&it, text.p, text.n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        ge_ds upd = upper(c, l);
        ge_sv up = dsv(&upd);
        ge_sv t = ge_sv_trim_start(up);
        ge_sv a;
        if (starts(t, "REF FRAME")) {
            itrf.some = false;
            ge_ws_iter wi = ge_ws(up);
            ge_sv w;
            while (ge_ws_next(&wi, &w)) {
                if (starts(w, "ITRF") || starts(w, "IGS")) {
                    size_t pp = 0;
                    while (pp < w.n && w.p[pp] != '(') pp++;
                    set_ostr(&itrf, ge_sv_of(w.p, pp));
                    break;
                }
            }
            /* up.rsplit("EPOCH:").next() : après la dernière occurrence (ou tout) */
            size_t last = SIZE_MAX, from = 0, at;
            while ((at = find(up, from, "EPOCH:")) != SIZE_MAX) {
                last = at;
                from = at + 1;
            }
            ge_sv e = last == SIZE_MAX ? up : ge_sv_of(up.p + last + 6, up.n - last - 6);
            while (e.n && e.p[e.n - 1] == ')') e.n--;
            set_ostr(&p->epoch, ge_sv_trim(e));
        } else if (starts(t, "SOLUTION RUN") || starts(t, "SOFTWARE")) {
            if (starts(t, "SOFTWARE")) {
                if (after(c, l, "SOFTWARE", &a))
                    set_ostr(&p->software, a);
                else
                    p->software.some = false;
            } else {
                if (after(c, l, "RUN", &a))
                    set_ostr(&p->computed_on, a);
                else
                    p->computed_on.some = false;
            }
        } else if (starts(t, "ANTENNA NAME")) {
            if (after(c, l, "ANTENNA NAME", &a)) {
                ge_ds r = {0};
                ge_ds_catn(&r, "", 0);
                ge_ws_iter wi = ge_ws(a);
                ge_sv w;
                for (int k = 0; k < 2 && ge_ws_next(&wi, &w); k++) {
                    if (k) ge_ds_ch(&r, ' ');
                    ge_ds_sv(&r, w);
                }
                set_ostr(&p->antenna, dsv(&r));
                ge_ds_free(&r);
            } else {
                p->antenna.some = false;
            }
        } else if (starts(t, "ARP HEIGHT")) {
            p->has_arp_height = after(c, l, "ARP HEIGHT", &a) && first_num(c, a, &p->arp_height_m);
        } else if (starts(t, "X:") || starts(t, "Y:") || starts(t, "Z:")) {
            size_t colon = find(l, 0, ":");
            size_t off = colon == SIZE_MAX ? 0 : colon + 1;
            double *v;
            size_t m = nums(c, ge_sv_of(l.p + off, l.n - off), &v);
            size_t q = 0;
            for (size_t k = 0; k < m; k++)
                if (fabs(v[k]) > 1000.0) v[q++] = v[k];
            bool has = q > 0;
            double val = q > 1 ? v[1] : q ? v[0] : 0;
            free(v);
            if (t.p[0] == 'X') {
                hx = has;
                x = val;
            } else if (t.p[0] == 'Y') {
                hy = has;
                y = val;
            } else {
                hz = has;
                z = val;
            }
        } else if (starts(t, "LAT:")) {
            hla = after(c, l, "LAT", &a) && angle(c, a, true, &la);
        } else if (starts(t, "E LON:") || starts(t, "W LON:")) {
            hlo = after(c, l, "LON", &a) && angle(c, a, false, &lo);
            if (hlo && t.p[0] == 'W') lo = -fabs(lo);
        } else if (starts(t, "EL HGT:")) {
            hh = after(c, l, "EL HGT", &a) && first_num(c, a, &h);
        }
        ge_ds_free(&upd);
    }
    if (itrf.some) {
        set_ostr(&p->frame, dsv(&itrf.s));
    } else {
        const char *f = frame_of(c, text);
        if (f) set_ostr_c(&p->frame, f);
    }
    ge_ds_free(&itrf.s);
    if (hx && hy && hz) {
        double e[3] = {x, y, z};
        if (ecef_ok(e)) {
            p->has_ecef = true;
            memcpy(p->ecef, e, sizeof e);
        }
    }
    if (!p->has_ecef && hla && hlo && hh) {
        p->has_llh = true;
        p->llh[0] = la;
        p->llh[1] = lo;
        p->llh[2] = h;
    }
    return finish(c, p, err);
}

/* ---- RTKLIB ------------------------------------------------------------------------------ */
static st_pr_status missing_height(st_pr_parsed *p, double lat, double lon);

static st_pr_status rtklib(ctx *c, ge_sv text, st_pr_parsed *p, const char **err)
{
    p->service = "rtklib";
    ge_ds_cat(&p->service_name, "calcul RTKLIB (.pos)");
    bool xyz_mode = false, geodetic = false;
    size_t nf = 0, na = 0, cap = 0;
    double (*fixed)[3] = nullptr, (*all)[3] = nullptr;
    ge_lines it;
    ge_lines_init(&it, text.p, text.n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (l.n && l.p[0] == '%') {
            ge_sv h = ge_sv_of(l.p + 1, l.n - 1);
            ge_ds upd = upper(c, h);
            ge_sv up = dsv(&upd);
            if (contains(up, "BASELINE(") || contains(up, "LATITUDE(D'") ||
                contains(up, "LATITUDE(DMS") || contains(up, "LATITUDE(°")) {
                ge_ds_free(&upd);
                free(fixed);
                free(all);
                *err = "coordonnées non prises en charge : fournir des degrés décimaux ou X/Y/Z en mètres";
                return ST_PR_ERR;
            }
            if (contains(up, "/GEODETIC")) geodetic = true;
            if (contains(up, "X-ECEF")) xyz_mode = true;
            if (contains(up, "PROGRAM")) {
                /* h.split(':').nth(1) */
                size_t a = find(h, 0, ":");
                if (a == SIZE_MAX) {
                    p->software.some = false;
                } else {
                    size_t b = find(h, a + 1, ":");
                    if (b == SIZE_MAX) b = h.n;
                    set_ostr(&p->software, ge_sv_trim(ge_sv_of(h.p + a + 1, b - a - 1)));
                }
            }
            if (!p->frame.some) {
                const char *f = frame_of(c, h);
                if (f) set_ostr_c(&p->frame, f);
            }
            ge_ds_free(&upd);
            continue;
        }
        ge_sv f[6];
        size_t k = 0;
        ge_ws_iter wi = ge_ws(l);
        ge_sv w;
        while (k < 6 && ge_ws_next(&wi, &w)) f[k++] = w;
        if (k < 6) continue;
        double v[4];
        bool ok = true;
        for (int q = 0; q < 4 && ok; q++) ok = ge_parse_f64(f[2 + q], &v[q]);
        if (!ok) continue;
        if (!p->epoch.some) {
            set_ostr(&p->epoch, f[0]);
            ge_ds r = {0};
            ge_ds_catn(&r, "", 0);
            for (size_t z = 0; z < f[0].n; z++) ge_ds_ch(&r, f[0].p[z] == '/' ? '-' : f[0].p[z]);
            set_ostr(&p->computed_on, dsv(&r));
            ge_ds_free(&r);
        }
        uint8_t q = gc_f64_as_u8(v[3]);
        if (na == cap) {
            cap = cap ? cap * 2 : 64;
            double(*na2)[3] = realloc(all, cap * sizeof *na2);
            double(*nf2)[3] = na2 ? realloc(fixed, cap * sizeof *nf2) : nullptr;
            if (!na2 || !nf2) {
                free(na2 ? na2 : all);
                free(fixed);
                return ST_PR_NOMEM;
            }
            all = na2;
            fixed = nf2;
        }
        all[na][0] = v[0];
        all[na][1] = v[1];
        all[na][2] = v[2];
        na++;
        if (q == 1) {
            fixed[nf][0] = v[0];
            fixed[nf][1] = v[1];
            fixed[nf][2] = v[2];
            nf++;
        }
    }
    bool use_fixed = nf > 0;
    double(*set)[3] = use_fixed ? fixed : all;
    size_t ns = use_fixed ? nf : na;
    if (ns == 0) {
        free(all);
        free(fixed);
        *err = "aucune solution dans ce fichier .pos";
        return ST_PR_ERR;
    }
    if (!xyz_mode) {
        /* Le même tour doit contenir toutes les longitudes dans moins d'un demi-tour.
         * Sinon, le résultat pourrait dépendre de la première ligne du fichier. */
        double lo = set[0][1], hi = lo;
        for (size_t i = 0; i < ns; i++) {
            double v = set[i][1], ecart = v - set[0][1];
            if (!isfinite(v) || fabs(v) > 180.0) {
                free(all);
                free(fixed);
                *err = "longitude hors limites dans ce fichier .pos";
                return ST_PR_ERR;
            }
            if (fabs(ecart) > 180.0) v -= copysign(360.0, ecart);
            set[i][1] = v;
            lo = fmin(lo, v);
            hi = fmax(hi, v);
        }
        if (hi - lo >= 180.0) {
            free(all);
            free(fixed);
            *err = "longitudes trop dispersées pour calculer la position de la base";
            return ST_PR_ERR;
        }
    }
    double n = (double)ns, mean[3];
    for (int k = 0; k < 3; k++) {
        double s = -0.0;
        for (size_t i = 0; i < ns; i++) s += set[i][k];
        mean[k] = s / n;
    }
    if (!xyz_mode && fabs(mean[1]) > 180.0) mean[1] -= copysign(360.0, mean[1]);
    free(all);
    free(fixed);
    if (!use_fixed) warn_c(p, "aucune solution fixée : moyenne de solutions flottantes, à vérifier");
    p->has_solutions = true;
    p->solutions = ns;
    if (xyz_mode) {
        p->has_ecef = true;
        memcpy(p->ecef, mean, sizeof mean);
    } else {
        p->has_llh = true;
        memcpy(p->llh, mean, sizeof mean);
    }
    if (!xyz_mode && geodetic) return missing_height(p,mean[0],mean[1]);
    if (!p->frame.some) {
        set_ostr_c(&p->frame, "WGS84");
        warn_c(p, "RTKLIB écrit « WGS84 » : le repère réel est celui de la base de référence ou des "
                  "produits utilisés");
    }
    return finish(c, p, err);
}

/* ---- Générique --------------------------------------------------------------------------- */
static bool ordinate(ge_sv *s, bool lat, double *out, bool *found)
{
    ge_sv t = *s;
    int dir = compass(&t, lat);
    t = ge_sv_trim_start(t);
    if (!(lat ? word(&t,"LATITUDE") || word(&t,"LAT") :
                word(&t,"LONGITUDE") || word(&t,"LONG") || word(&t,"LON"))) return true;
    *found = true;
    if (!coordinate(&t,lat,dir,out)) return false;
    *s = t;
    return true;
}

static st_pr_status missing_height(st_pr_parsed *p, double lat, double lon)
{
    p->missing_height = true;
    p->has_llh = p->has_ecef = p->has_arp_llh = false;
    p->llh[0] = lat;
    p->llh[1] = lon;
    p->llh[2] = 0;
    p->point = "unknown";
    warn_c(p,"Latitude et longitude conservées. Seule la hauteur ellipsoïdale reste à préciser.");
    return ST_PR_OK;
}

/* Distinguer une hauteur, une indication de précision et les métadonnées.
 * Une unité inconnue ou une seconde valeur ne fournit jamais une hauteur. */
typedef enum { META, AMBIGUOUS, INVALID, ELL } height_kind;
static height_kind read_height(ge_sv up, double *h)
{
    size_t i = find(up,0,":");
    if (i == SIZE_MAX) i = find(up,0,"=");
    if (i == SIZE_MAX) return META;
    ge_sv name = ge_sv_trim(ge_sv_of(up.p,i));
    ge_sv t = ge_sv_trim(ge_sv_of(up.p+i+1,up.n-i-1));
    static const char *const exclude[] = {"GEOID","GÉOÏD","GÉOID","GEOÏD","SEPARATION","SÉPARATION",
        "ECART","ÉCART","SIGMA","PRECISION","PRÉCISION","STD","ERROR","ACCURACY","INCERTITUDE","ARP "};
    for (size_t j=0;j<sizeof exclude/sizeof *exclude;j++) if (contains(name,exclude[j])) return META;
    bool ell = false, height = false, antenna = false;
    while (name.n) {
        if (word(&name,"ELLIPSOIDAL") || word(&name,"ELLIPSOÏDAL") || word(&name,"ELLIPSOÏDALE") ||
            word(&name,"ELLIPSOIDALE") || word(&name,"ELLIPSOIDE") || word(&name,"ELLIPSOÏDE") ||
            word(&name,"ELLIPSOID") || word(&name,"ELL")) {
            ell = true;
            (void)take(&name,".");
        } else if (word(&name,"HELL")) ell = height = true;
        else if (word(&name,"HEIGHT") || word(&name,"HAUTEUR") || word(&name,"HGT") || word(&name,"H")) height = true;
        else if (word(&name,"ANTENNE") || word(&name,"ANTENNA")) antenna = true;
        else if (!take(&name,"(M)") && !take(&name,"[M]")) return height ? AMBIGUOUS : META;
        name = ge_sv_trim_start(name);
    }
    if (!height || (antenna && !ell)) return META;
    if (!ell) return AMBIGUOUS;
    if (!number(&t,true,h)) return t.n >= 96 && adigit(t.p[0]) ? INVALID : AMBIGUOUS;
    if (*h < -500 || *h > 9000) return INVALID;
    t = ge_sv_trim_start(t);
    if (word(&t,"M")) t = ge_sv_trim_start(t);
    if (word(&t,"SIGMA")) {
        double precision;
        t = ge_sv_trim_start(t);
        if (!number(&t,false,&precision)) return AMBIGUOUS;
    }
    return ge_sv_trim(t).n ? AMBIGUOUS : ELL;
}

static const char *unreadable(ge_sv line)
{
    static _Thread_local char message[640];
    const char prefix[] = "Je n'ai pas compris cette ligne : saisissez la position à la main\n";
    size_t n = line.n < sizeof message - sizeof prefix ? line.n : sizeof message - sizeof prefix;
    while (n && !boundary(line,n)) n--;
    memcpy(message,prefix,sizeof prefix-1);
    memcpy(message+sizeof prefix-1,line.p,n);
    message[sizeof prefix-1+n] = 0;
    return message;
}

static st_pr_status generic(ctx *c, ge_sv text, st_pr_parsed *p, const char **err)
{
    size_t nl;
    ge_sv *lines = split_lines(c, text, &nl);
    p->service = "generic";
    ge_ds_cat(&p->service_name, "rapport collé");
    const char *f = frame_of(c, text);
    if (f) set_ostr_c(&p->frame, f);
    p->has_ecef = xyz(c, lines, nl, p->ecef);
    if (!p->has_ecef && !c->panic) {
        bool seen[2] = {false,false}, hh = false, conflict = false, partial = false;
        double coords[2] = {0,0}, h = 0;
        for (size_t i = 0; i < nl; i++) {
            ge_ds upd = upper(c,lines[i]);
            ge_sv up = ge_sv_trim(dsv(&upd));
            bool consumed = false, ok = true;
            for (int pass=0; pass<2 && up.n; ++pass) {
                bool found = false;
                for (int k=0;k<2 && !found;k++) {
                    double v = 0;
                    ok = ordinate(&up,k==0,&v,&found);
                    if (found && ok) {
                        if (seen[k] && coords[k] != v) ok = false;
                        seen[k] = true;
                        coords[k] = v;
                    }
                }
                if (!ok || !found) break;
                consumed = true;
            }
            if (!ok || (consumed && up.n)) {
                *err = unreadable(lines[i]);
                ge_ds_free(&upd);
                free(lines);
                return ST_PR_ERR;
            }
            if (!consumed) {
                double v;
                height_kind kind = read_height(up,&v);
                if (kind == ELL) {
                    if (hh && h != v) conflict = true;
                    hh = true;
                    h = v;
                } else if (kind == AMBIGUOUS) partial = true;
            }
            ge_ds_free(&upd);
        }
        if (seen[0] && seen[1]) {
            if (conflict || (!hh && partial)) {
                free(lines);
                return missing_height(p,coords[0],coords[1]);
            }
            if (hh) {
                p->has_llh = true;
                p->llh[0] = coords[0];
                p->llh[1] = coords[1];
                p->llh[2] = h;
            }
        }
    }
    free(lines);
    if (c->panic) return ST_PR_PANIC;
    warn_c(p, "rapport d'un service non reconnu : confirmez le repère et l'époque");
    return finish(c, p, err);
}

st_pr_status st_pr_parse(const char *text, size_t n, st_pr_parsed *out, const char **err)
{
    memset(out, 0, sizeof *out);
    out->phase_centers_zero = -1;
    out->point = "";
    *err = nullptr;
    if (n > 512 * 1024) {
        *err = "texte trop long (512 Kio au plus)";
        return ST_PR_ERR;
    }
    ctx c = {false, false};
    ge_sv t = ge_sv_of(text, n);
    ge_ds upd = upper(&c, t);
    ge_sv up = dsv(&upd);
    st_pr_status r;
    if (contains(up, "CALCUL GNSS EN LIGNE") || contains(up, "CALCUL EN LIGNE") ||
        (contains(up, "EN-TETE ANTENNE") && contains(up, "RESULTATS")))
        r = ign(&c, t, out, err);
    else if (contains(up, "OPUS") && contains(up, "REF FRAME"))
        r = opus(&c, t, out, err);
    else if (contains(up, "RTKPOST") || contains(up, "RTKLIB") || contains(up, "LATITUDE(DEG)") ||
             contains(up, "X-ECEF(M)"))
        r = rtklib(&c, t, out, err);
    else
        r = generic(&c, t, out, err);
    ge_ds_free(&upd);
    if (c.oom && r == ST_PR_OK) r = ST_PR_NOMEM;
    if (r != ST_PR_OK) {
        const char *e = *err;
        st_pr_free(out);
        *err = e;
    }
    return r;
}

/* ---- JSON (serde) ------------------------------------------------------------------------ */
static void j_ostr(ge_ds *d, const st_ostr *o)
{
    if (o->some)
        ge_json_str(d, o->s.s ? o->s.s : "", o->s.len);
    else
        ge_ds_cat(d, "null");
}
static void j_arr3(ge_ds *d, bool has, const double v[3])
{
    if (!has) {
        ge_ds_cat(d, "null");
        return;
    }
    ge_ds_ch(d, '[');
    for (int k = 0; k < 3; k++) {
        if (k) ge_ds_ch(d, ',');
        ge_json_f64(d, v[k]);
    }
    ge_ds_ch(d, ']');
}
static void j_ds(ge_ds *d, const ge_ds *s) { ge_json_str(d, s->s ? s->s : "", s->len); }

void st_pr_json(ge_ds *d, const st_pr_parsed *p)
{
    ge_ds_ch(d, '{');
    ge_json_key(d, "service", true);
    ge_json_str(d, p->service ? p->service : "", p->service ? strlen(p->service) : 0);
    ge_json_key(d, "service_name", false);
    j_ds(d, &p->service_name);
    ge_json_key(d, "frame", false);
    j_ostr(d, &p->frame);
    ge_json_key(d, "epoch", false);
    j_ostr(d, &p->epoch);
    ge_json_key(d, "computed_on", false);
    j_ostr(d, &p->computed_on);
    ge_json_key(d, "software", false);
    j_ostr(d, &p->software);
    ge_json_key(d, "ecef", false);
    j_arr3(d, p->has_ecef, p->ecef);
    ge_json_key(d, "llh", false);
    if(p->missing_height) {
        ge_ds_ch(d,'[');
        ge_json_f64(d, p->llh[0]);
        ge_ds_ch(d, ',');
        ge_json_f64(d, p->llh[1]);
        ge_ds_cat(d, ",null]");
    } else j_arr3(d, p->has_llh, p->llh);
    ge_json_key(d, "sigma_neu_m", false);
    j_arr3(d, p->has_sigma, p->sigma_neu_m);
    ge_json_key(d, "antenna", false);
    j_ostr(d, &p->antenna);
    ge_json_key(d, "arp_height_m", false);
    if (p->has_arp_height)
        ge_json_f64(d, p->arp_height_m);
    else
        ge_ds_cat(d, "null");
    ge_json_key(d, "phase_centers_zero", false);
    ge_ds_cat(d, p->phase_centers_zero < 0 ? "null" : p->phase_centers_zero ? "true" : "false");
    ge_json_key(d, "point", false);
    ge_json_str(d, p->point, strlen(p->point));
    ge_json_key(d, "arp_llh", false);
    j_arr3(d, p->has_arp_llh, p->arp_llh);
    ge_json_key(d, "origin", false);
    j_ds(d, &p->origin);
    ge_json_key(d, "convention", false);
    j_ds(d, &p->convention);
    ge_json_key(d, "warnings", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < p->n_warnings; k++) {
        if (k) ge_ds_ch(d, ',');
        j_ds(d, &p->warnings[k]);
    }
    ge_ds_ch(d, ']');
    ge_json_key(d, "solutions", false);
    if (p->has_solutions)
        ge_ds_uint(d, p->solutions, 0, false);
    else
        ge_ds_cat(d, "null");
    ge_ds_ch(d, '}');
}
