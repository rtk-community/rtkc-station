/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Entrées du second calcul : demande, puis chaque fichier relu ligne à ligne et réécrit par nous. PRIDE lit
 * certains champs sans en contrôler le nombre (un RINEX piégé le fait écrire hors de ses tableaux) et passe des
 * noms à un interpréteur de commandes : il ne reçoit donc que ce que ce fichier a écrit. */
#define _GNU_SOURCE 1 /* memmem */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_geo.h"
#include "gnss_engine/ge_tides.h"
#include "station/st_pride.h"
#include "../../station/src/st_util.h"

#define LIGNE 1100
#define PAS_S 30.0
#define TOL_S 0.005

static const char *const NOMS[ST_PRIDE_F_N] = {"mesures.rnx", "ephemerides.rnx", "orbites.sp3", "horloges.clk",
                                               "biais.bia", "rotation.erp", "antennes.atx", "maree.blq"};
const char *st_pride_fichier_nom(st_pride_fichier f)
{
    return f < ST_PRIDE_F_N ? NOMS[f] : "";
}

/* ==== Lignes et nombres ========================================================================= */
typedef struct {
    FILE *f;
    char l[LIGNE + 1];
    size_t n;
    bool longue;
} lecteur;

/* Ligne suivante, sans fin de ligne ni espaces de fin ; tout octet hors de l'ASCII imprimable devient « ? ».
 * Faux à la fin du fichier ou devant une ligne trop longue. */
static bool ligne(lecteur *r)
{
    int c;
    r->n = 0;
    while ((c = getc(r->f)) != EOF && c != '\n') {
        if (r->n == LIGNE) {
            r->longue = true;
            return false;
        }
        r->l[r->n++] = (char)(c >= ' ' && c <= '~' ? c : c == '\r' || c == '\t' ? ' ' : '?');
    }
    if (c == EOF && !r->n) return false;
    while (r->n && r->l[r->n - 1] == ' ') r->n--;
    r->l[r->n] = '\0';
    return true;
}

/* Colonnes [a, a+k) de la ligne, sans espaces autour. */
static ge_sv col(const lecteur *r, size_t a, size_t k)
{
    if (a >= r->n) return (ge_sv){"", 0};
    return ge_sv_trim((ge_sv){r->l + a, r->n - a < k ? r->n - a : k});
}

static bool etiquette(const lecteur *r, const char *nom)
{
    return ge_sv_eq(col(r, 60, 20), nom);
}

static bool reel(ge_sv s, double *v)
{
    return ge_parse_f64(s, v) && isfinite(*v);
}

/* `min` positif ou nul, contrôlé après coup : ge_parse_int le compare aussi aux chiffres déjà lus. */
static bool entier(ge_sv s, long min, long max, long *v)
{
    int64_t i;
    if (!s.n || s.p[0] == '+' || !ge_parse_int(s, 0, max, &i) || i < min) return false;
    *v = (long)i;
    return true;
}

/* Six nombres « aaaa mm jj hh mm ss.sss » à partir de s : jour julien modifié et secondes du jour. */
static bool date6(ge_sv s, long *mjd, double *sod)
{
    ge_ws_iter it = ge_ws(s);
    ge_sv m;
    static const long BAS[5] = {1980, 1, 1, 0, 0}, HAUT[5] = {2099, 12, 31, 23, 59};
    long v[5];
    double sec;
    for (int i = 0; i < 5; i++)
        if (!ge_ws_next(&it, &m) || !entier(m, BAS[i], HAUT[i], &v[i])) return false;
    if (!ge_ws_next(&it, &m) || !reel(m, &sec) || !(sec >= 0 && sec < 60)) return false;
    if (!st_pride_mjd((int)v[0], (unsigned)v[1], (unsigned)v[2], mjd)) return false;
    *sod = (double)(v[3] * 3600 + v[4] * 60) + sec;
    return true;
}

/* « G07 », « G 7 » : système (ST_PRIDE_G, ST_PRIDE_E) et numéro ; -1 : autre constellation ; -2 : pas un satellite. */
static int satellite(const char *p, size_t n, long *prn)
{
    if (n < 3 || !strchr("GRECJIS", p[0])) return -2;
    char num[3] = {p[1] == ' ' ? '0' : p[1], p[2], 0};
    if (!entier((ge_sv){num, 2}, 0, 99, prn)) return -2;
    if (p[0] == 'G') return *prn >= 1 && *prn <= 32 ? ST_PRIDE_G : -2;
    if (p[0] == 'E') return *prn >= 1 && *prn <= 36 ? ST_PRIDE_E : -2;
    return -1;
}

static st_pride_err fin(const lecteur *r, FILE *vers, st_pride_err mal)
{
    if (r->longue) return mal;
    if (ferror(r->f) || ferror(vers) || fflush(vers) != 0) return ST_PRIDE_PANNE;
    return ST_PRIDE_OK;
}

bool st_pride_mjd(int annee, unsigned mois, unsigned jour, long *mjd)
{
    static const unsigned char J[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (annee < 1980 || annee > 2099 || mois < 1 || mois > 12 || jour < 1) return false;
    bool bis = annee % 4 == 0 && (annee % 100 != 0 || annee % 400 == 0);
    if (jour > J[mois - 1] + (mois == 2 && bis ? 1u : 0u)) return false;
    long a = annee - (mois <= 2), siecle = a / 100, m = (long)mois + (mois <= 2 ? 9 : -3);
    *mjd = 365 * a + a / 4 - siecle + siecle / 4 + (153 * m + 2) / 5 + (long)jour - 678882;
    return true;
}

/* ==== Demande =================================================================================== */
static bool nom_simple(const char *s, size_t n, size_t max, const char *plus)
{
    if (!n || n > max) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr(plus, c))))
            return false;
    }
    return true;
}

static bool texte(const sj *o, const char *k, char *out, size_t cap, const char *plus, bool vide)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, k), &p, &n)) return false;
    if (!n && vide) {
        out[0] = '\0';
        return true;
    }
    if (!nom_simple(p, n, cap - 1, plus) || p[0] == ' ' || p[n - 1] == ' ') return false;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

static bool demande_bonne(const st_pride_demande *d)
{
    long j;
    return nom_simple(d->id, strlen(d->id), ST_PRIDE_ID, "._-") && st_pride_mjd(d->annee, d->mois, d->jour, &j) &&
           j > 57754 && nom_simple(d->antenne, strlen(d->antenne), 16, "._-+/ ") &&
           (!d->radome[0] || nom_simple(d->radome, strlen(d->radome), 4, "")) && isfinite(d->hauteur_m) &&
           d->hauteur_m >= 0 && d->hauteur_m <= 20 && d->gps_utc_s >= 1 && d->gps_utc_s <= 60 &&
           (!d->maree[0] || nom_simple(d->maree, strlen(d->maree), 24, "._- "));
}

bool st_pride_demande_lire(const char *t, size_t n, st_pride_demande *d)
{
    *d = (st_pride_demande){0};
    if (!t || n > 4096) return false;
    sj *o = sj_parse_multi(t, n);
    char jour[11];
    uint64_t version, utc;
    bool ok = o && o->kind == SJ_OBJ && sj_len(o) == 9 && sj_as_u64(sj_get(o, "version"), &version) && version == 1 &&
              texte(o, "id", d->id, sizeof d->id, "._-", false) && texte(o, "jour", jour, sizeof jour, "-", false) &&
              sj_as_bool(sj_get(o, "final"), &d->final) &&
              texte(o, "antenne", d->antenne, sizeof d->antenne, "._-+/ ", false) &&
              texte(o, "radome", d->radome, sizeof d->radome, "", true) &&
              sj_as_f64(sj_get(o, "hauteur_m"), &d->hauteur_m) && sj_as_u64(sj_get(o, "gps_utc_s"), &utc) && utc < 100 &&
              texte(o, "maree", d->maree, sizeof d->maree, "._- ", true);
    if (ok) {
        long a, m, j;
        ok = strlen(jour) == 10 && jour[4] == '-' && jour[7] == '-' && entier((ge_sv){jour, 4}, 1980, 2099, &a) &&
             entier((ge_sv){jour + 5, 2}, 1, 12, &m) && entier((ge_sv){jour + 8, 2}, 1, 31, &j);
        if (ok) {
            d->annee = (int)a;
            d->mois = (unsigned)m;
            d->jour = (unsigned)j;
            d->gps_utc_s = (unsigned)utc;
            ok = demande_bonne(d);
        }
    }
    sj_free(o);
    return ok;
}

bool st_pride_demande_ecrire(const st_pride_demande *d, ge_ds *out)
{
    if (!demande_bonne(d)) return false;
    char jour[32];
    snprintf(jour, sizeof jour, "%04d-%02u-%02u", d->annee, d->mois, d->jour);
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "version", sj_u64(1)) && sj_set(o, "id", sj_str(d->id)) && sj_set(o, "jour", sj_str(jour)) &&
              sj_set(o, "final", sj_bool(d->final)) && sj_set(o, "antenne", sj_str(d->antenne)) &&
              sj_set(o, "radome", sj_str(d->radome)) && sj_set(o, "hauteur_m", sj_f64(d->hauteur_m)) &&
              sj_set(o, "gps_utc_s", sj_u64(d->gps_utc_s)) && sj_set(o, "maree", sj_str(d->maree));
    if (ok) sj_write(out, o);
    sj_free(o);
    return ok && !out->oom;
}

/* ==== Mesures (RINEX 3) ========================================================================= */
#define TYPES_LUS 128 /* par constellation, dans le fichier reçu */
#define TYPES_MAX 36  /* dans le fichier écrit : place prévue par PRIDE */
#define SATS_MAX 90

typedef struct {
    int declares, lus;          /* nombre annoncé, puis noms lus */
    int n;                      /* gardés */
    char nom[TYPES_MAX][4];
    int de[TYPES_MAX];          /* rang dans le fichier reçu */
    bool bande[2];              /* phase et code sur la première et la seconde bande */
} types;

typedef struct {
    double v[TYPES_MAX];
    unsigned char lli[TYPES_MAX], ssi[TYPES_MAX]; /* 0 : absent */
    int sys;
    long prn;
} mesure;

static void type_lu(types *t, int sys, ge_sv s)
{
    int rang = t->lus++;
    static const char BANDES[ST_PRIDE_SYS][2] = {{'1', '2'}, {'1', '5'}};
    if (s.n != 3 || (s.p[0] != 'C' && s.p[0] != 'L') || t->n == TYPES_MAX) return;
    if (s.p[1] != BANDES[sys][0] && s.p[1] != BANDES[sys][1]) return;
    if (s.p[2] < 'A' || s.p[2] > 'Z') return;
    for (int i = 0; i < t->n; i++)
        if (memcmp(t->nom[i], s.p, 3) == 0) return;
    memcpy(t->nom[t->n], s.p, 3);
    t->de[t->n++] = rang;
}

static void bandes(types *t, int sys)
{
    for (int b = 0; b < 2; b++) {
        char c = b == 0 ? '1' : sys == ST_PRIDE_G ? '2' : '5';
        bool code = false, phase = false;
        for (int i = 0; i < t->n; i++)
            if (t->nom[i][1] == c) *(t->nom[i][0] == 'C' ? &code : &phase) = true;
        t->bande[b] = code && phase;
    }
}

static void entete_types(FILE *vers, char s, const types *t)
{
    for (int i = 0; i < t->n; i += 13) {
        char l[61] = "";
        size_t n = i ? (size_t)snprintf(l, sizeof l, "      ") : (size_t)snprintf(l, sizeof l, "%c  %3d", s, t->n);
        for (int k = i; k < t->n && k < i + 13; k++) n += (size_t)snprintf(l + n, sizeof l - n, " %.3s", t->nom[k]);
        fprintf(vers, "%-60sSYS / # / OBS TYPES\n", l);
    }
}

/* Un satellite : champs de 16 colonnes (F14.3, perte de phase, force). */
static bool satellite_lu(const lecteur *r, const types *t, mesure *m)
{
    for (int i = 0; i < t->n; i++) {
        size_t a = 3 + 16 * (size_t)t->de[i];
        ge_sv s = col(r, a, 14);
        m->v[i] = 0;
        m->lli[i] = m->ssi[i] = 0;
        if (!s.n) continue;
        if (!reel(s, &m->v[i]) || fabs(m->v[i]) >= 1e9) return false;
        if (a + 14 < r->n && r->l[a + 14] != ' ') {
            if (r->l[a + 14] < '0' || r->l[a + 14] > '7') return false;
            m->lli[i] = (unsigned char)(r->l[a + 14] - '0');
        }
        if (a + 15 < r->n && r->l[a + 15] != ' ') {
            if (r->l[a + 15] < '0' || r->l[a + 15] > '9') return false;
            m->ssi[i] = (unsigned char)(r->l[a + 15] - '0');
        }
    }
    return true;
}

st_pride_err st_pride_net_mesures(FILE *de, FILE *vers, const st_pride_demande *d, st_pride_bilan *b)
{
    lecteur r = {.f = de};
    types t[ST_PRIDE_SYS] = {0};
    int suite = -1; /* constellation dont la liste de types continue ; -2 : une autre */
    bool version = false, position = false, antenne = false, hauteur = false, temps = false, fini = false;
    char recepteur[21] = "RECEPTEUR";
    long jour;
    if (!st_pride_mjd(d->annee, d->mois, d->jour, &jour)) return ST_PRIDE_DEMANDE;
    for (int nl = 0; !fini; nl++) {
        if (nl == 2000 || !ligne(&r)) return ST_PRIDE_MESURES;
        if (nl == 0) {
            double v;
            if (!etiquette(&r, "RINEX VERSION / TYPE") || !reel(col(&r, 0, 9), &v) || !(v >= 3 && v < 4) || r.l[20] != 'O')
                return ST_PRIDE_MESURES;
            version = true;
        } else if (etiquette(&r, "APPROX POSITION XYZ")) {
            for (int i = 0; i < 3; i++)
                if (!reel(col(&r, 14 * (size_t)i, 14), &b->approx_m[i])) return ST_PRIDE_MESURES;
            double n = sqrt(b->approx_m[0] * b->approx_m[0] + b->approx_m[1] * b->approx_m[1] + b->approx_m[2] * b->approx_m[2]);
            if (position || !(n > 6.30e6 && n < 6.42e6)) return ST_PRIDE_MESURES;
            position = true;
        } else if (etiquette(&r, "ANT # / TYPE")) {
            /* L'antenne du fichier doit être celle de la demande : sinon l'un des deux est faux. */
            ge_sv dome = col(&r, 36, 4);
            if (antenne || !ge_sv_eq(col(&r, 20, 16), d->antenne) ||
                !ge_sv_eq(dome.n ? dome : ge_sv_cstr("NONE"), d->radome[0] ? d->radome : "NONE"))
                return ST_PRIDE_DEMANDE;
            antenne = true;
        } else if (etiquette(&r, "ANTENNA: DELTA H/E/N")) {
            double v[3];
            for (int i = 0; i < 3; i++)
                if (!reel(col(&r, 14 * (size_t)i, 14), &v[i])) return ST_PRIDE_MESURES;
            if (hauteur || fabs(v[0] - d->hauteur_m) > 1.01e-4 || v[1] != 0 || v[2] != 0) return ST_PRIDE_DEMANDE;
            hauteur = true;
        } else if (etiquette(&r, "REC # / TYPE / VERS")) {
            ge_sv s = col(&r, 20, 20);
            if (nom_simple(s.p, s.n, 20, "._-+/ ")) snprintf(recepteur, sizeof recepteur, "%.*s", (int)s.n, s.p);
        } else if (etiquette(&r, "SYS / SCALE FACTOR")) {
            return ST_PRIDE_MESURES; /* mesures multipliées : jamais écrit par la Station */
        } else if (etiquette(&r, "TIME OF FIRST OBS")) {
            ge_sv s = col(&r, 48, 3);
            if (s.n && !ge_sv_eq(s, "GPS")) return ST_PRIDE_MESURES;
            temps = true;
        } else if (etiquette(&r, "SYS / # / OBS TYPES")) {
            if (r.l[0] != ' ') {
                long n;
                int c = r.l[0] == 'G' ? ST_PRIDE_G : r.l[0] == 'E' ? ST_PRIDE_E : -2;
                if (!entier(col(&r, 3, 3), 1, TYPES_LUS, &n)) return ST_PRIDE_MESURES;
                if (suite >= 0 && t[suite].lus != t[suite].declares) return ST_PRIDE_MESURES;
                suite = c;
                if (c >= 0) {
                    if (t[c].declares) return ST_PRIDE_MESURES;
                    t[c].declares = (int)n;
                }
            }
            if (suite == -1) return ST_PRIDE_MESURES;
            for (int k = 0; suite >= 0 && k < 13; k++) {
                ge_sv s = col(&r, 7 + 4 * (size_t)k, 3);
                if (!s.n) break;
                if (t[suite].lus == t[suite].declares) return ST_PRIDE_MESURES;
                type_lu(&t[suite], suite, s);
            }
        } else if (etiquette(&r, "END OF HEADER")) {
            fini = true;
        }
    }
    if (!version || !position || !temps) return ST_PRIDE_MESURES;
    if (!antenne || !hauteur) return ST_PRIDE_DEMANDE;
    for (int c = 0; c < ST_PRIDE_SYS; c++) {
        if (t[c].lus != t[c].declares) return ST_PRIDE_MESURES;
        bandes(&t[c], c);
    }
    if (!t[ST_PRIDE_G].bande[0] || !t[ST_PRIDE_G].bande[1]) return ST_PRIDE_MESURES; /* une seule fréquence */
    b->galileo = t[ST_PRIDE_E].bande[0] && t[ST_PRIDE_E].bande[1];

    char nom[21];
    snprintf(nom, sizeof nom, "%-16s%-4s", d->antenne, d->radome[0] ? d->radome : "NONE");
    static const char S[ST_PRIDE_SYS] = {'G', 'E'};
    /* Pertes de phase des époques sautées par la réduction à 30 s, à reporter sur l'époque gardée. */
    static const int PRN_MAX = 37;
    unsigned char(*perte)[37][TYPES_MAX] = calloc(ST_PRIDE_SYS, sizeof *perte);
    mesure *m = malloc(SATS_MAX * sizeof *m);
    st_pride_err err = !perte || !m ? ST_PRIDE_MEMOIRE : ST_PRIDE_OK;
    double avant = -1;
    b->epoques = 0;
    while (!err && ligne(&r)) {
        if (!r.n) continue;
        long ej, ind, nb;
        double sod;
        /* Colonnes fixes : « > 2026 12  6  0  0  0.0000000  0 41 ». */
        if (r.l[0] != '>' || !entier(col(&r, 31, 1), 0, 6, &ind) || !entier(col(&r, 32, 3), 0, 999, &nb)) {
            err = ST_PRIDE_MESURES;
            break;
        }
        if (ind > 1) {
            /* Évènement : ses lignes sont sautées, sauf si l'antenne ou la base change en cours de route. */
            for (long i = 0; i < nb && !err; i++)
                if (!ligne(&r) || st_sv_contains(col(&r, 60, 20), "ANT") || st_sv_contains(col(&r, 60, 20), "MARKER") ||
                    st_sv_contains(col(&r, 60, 20), "OBS TYPES") || st_sv_contains(col(&r, 60, 20), "POSITION"))
                    err = ST_PRIDE_MESURES;
            continue;
        }
        if (nb > SATS_MAX || !date6((ge_sv){r.l + 1, r.n < 29 ? r.n - 1 : 28}, &ej, &sod)) {
            err = ST_PRIDE_MESURES;
            break;
        }
        double tabs = (double)(ej - jour) * 86400.0 + sod;
        if (tabs <= avant && avant >= 0) {
            err = ST_PRIDE_MESURES; /* époque répétée ou en arrière */
            break;
        }
        bool dedans = tabs > -TOL_S && tabs < 86400.0 - TOL_S;
        double ecart = fabs(tabs - PAS_S * round(tabs / PAS_S));
        bool garde = dedans && ecart <= TOL_S;
        if (dedans) avant = tabs;
        int n = 0;
        uint64_t vus[ST_PRIDE_SYS] = {0};
        for (long i = 0; i < nb && !err; i++) {
            long prn;
            if (!ligne(&r)) {
                err = ST_PRIDE_MESURES;
                break;
            }
            int c = satellite(r.l, r.n, &prn);
            if (c == -1 || (c == ST_PRIDE_E && !b->galileo)) continue;
            if (c < 0 || (vus[c] >> prn & 1) || !satellite_lu(&r, &t[c], &m[n])) {
                err = ST_PRIDE_MESURES;
                break;
            }
            vus[c] |= UINT64_C(1) << prn;
            m[n].sys = c;
            m[n].prn = prn;
            for (int k = 0; k < t[c].n; k++) {
                unsigned char *p = &perte[c][prn % PRN_MAX][k];
                *p |= m[n].lli[k] & 1;
                if (garde) {
                    m[n].lli[k] |= *p;
                    *p = 0;
                }
            }
            n++;
        }
        if (err || !garde || !n) continue;
        double tc = tabs < 0 ? 0 : tabs;
        int hh = (int)(tc / 3600), mm = (int)((tc - hh * 3600.0) / 60);
        double sec = tc - hh * 3600.0 - mm * 60.0;
        if (!b->epoques) {
            fprintf(vers, "%9.2f%11s%-20s%-20sRINEX VERSION / TYPE\n", 3.04, "", "OBSERVATION DATA", "M");
            fprintf(vers, "%-60sMARKER NAME\n", "BASE");
            fprintf(vers, "%-20s%-20s%-20sREC # / TYPE / VERS\n", "0", recepteur, "0");
            fprintf(vers, "%-20s%-40sANT # / TYPE\n", "0", nom);
            fprintf(vers, "%14.4f%14.4f%14.4f%18sAPPROX POSITION XYZ\n", b->approx_m[0], b->approx_m[1], b->approx_m[2], "");
            fprintf(vers, "%14.4f%14.4f%14.4f%18sANTENNA: DELTA H/E/N\n", d->hauteur_m, 0.0, 0.0, "");
            entete_types(vers, 'G', &t[ST_PRIDE_G]);
            if (b->galileo) entete_types(vers, 'E', &t[ST_PRIDE_E]);
            fprintf(vers, "%10.3f%50sINTERVAL\n", PAS_S, "");
            fprintf(vers, "%6d%6u%6u%6d%6d%13.7f     GPS%9sTIME OF FIRST OBS\n", d->annee, d->mois, d->jour, hh, mm, sec, "");
            fprintf(vers, "%60sEND OF HEADER\n", "");
            b->debut_mjd = (double)jour + tabs / 86400.0;
        }
        b->fin_mjd = (double)jour + tabs / 86400.0;
        b->epoques++;
        fprintf(vers, "> %04d %02u %02u %02d %02d%11.7f  0%3d\n", d->annee, d->mois, d->jour, hh, mm, sec, n);
        for (int i = 0; i < n; i++) {
            const types *tt = &t[m[i].sys];
            fprintf(vers, "%c%02ld", S[m[i].sys], m[i].prn);
            for (int k = 0; k < tt->n; k++) {
                if (m[i].v[k] == 0) fprintf(vers, "%16s", "");
                else {
                    fprintf(vers, "%14.3f%c%c", m[i].v[k], m[i].lli[k] ? '0' + m[i].lli[k] : ' ',
                            m[i].ssi[k] ? '0' + m[i].ssi[k] : ' ');
                }
            }
            putc('\n', vers);
        }
    }
    free(perte);
    free(m);
    if (err) return err;
    if ((err = fin(&r, vers, ST_PRIDE_MESURES)) != ST_PRIDE_OK) return err;
    return b->epoques < ST_PRIDE_MIN_EPOQUES ? ST_PRIDE_COURT : ST_PRIDE_OK;
}

/* ==== Éphémérides diffusées (RINEX 3) =========================================================== */
static bool ligne_eph(const char *p, size_t n)
{
    if (n > 80) return false;
    for (size_t i = 0; i < n; i++)
        if (!strchr(" 0123456789.+-DEde", p[i])) return false;
    return true;
}

/* Un message par satellite et par heure de référence (au pas de 16 s), sur la veille, le jour et le lendemain. */
#define EPH_PAS 16
#define EPH_PAR_SAT (3 * 86400 / EPH_PAS)
#define EPH_MOTS ((size_t)ST_PRIDE_SYS * 64 * EPH_PAR_SAT / 64)
#define EPH_MAX 8000

static bool deja_vu(uint64_t *vus, int c, long prn, long jour, double sod)
{
    const size_t i = ((size_t)c * 64 + (size_t)prn) * EPH_PAR_SAT + (size_t)jour * (86400 / EPH_PAS) + (size_t)sod / EPH_PAS;
    const bool vu = vus[i / 64] >> (i % 64) & 1;
    vus[i / 64] |= UINT64_C(1) << (i % 64);
    return vu;
}

static st_pride_err ephemerides_copier(FILE *de, FILE *vers, const st_pride_demande *d, uint64_t *vus)
{
    lecteur r = {.f = de};
    double v;
    long jour, prn;
    if (!st_pride_mjd(d->annee, d->mois, d->jour, &jour)) return ST_PRIDE_DEMANDE;
    if (!ligne(&r) || !etiquette(&r, "RINEX VERSION / TYPE") || !reel(col(&r, 0, 9), &v) || !(v >= 3 && v < 4) || r.l[20] != 'N')
        return ST_PRIDE_PRODUIT;
    for (int nl = 0; !etiquette(&r, "END OF HEADER"); nl++)
        if (nl == 5000 || !ligne(&r)) return ST_PRIDE_PRODUIT;
    fprintf(vers, "%9.2f%11s%-20s%-20sRINEX VERSION / TYPE\n", 3.04, "", "NAVIGATION DATA", "M: MIXED");
    fprintf(vers, "%6u%54sLEAP SECONDS\n", d->gps_utc_s, "");
    fprintf(vers, "%60sEND OF HEADER\n", "");
    unsigned n[ST_PRIDE_SYS] = {0};
    uint64_t gps = 0;
    bool lu = ligne(&r);
    while (lu) {
        int c = r.n ? satellite(r.l, r.n, &prn) : -1;
        if (c == -2) return ST_PRIDE_PRODUIT;
        if (c == -1) { /* autre constellation, ou suite de l'une d'elles */
            while ((lu = ligne(&r)) && (!r.n || r.l[0] == ' ')) {}
            continue;
        }
        long j;
        double sod;
        if (r.n < 23 || !date6((ge_sv){r.l + 3, 20}, &j, &sod) || j < jour - 1 || j > jour + 1 || !ligne_eph(r.l + 1, r.n - 1) ||
            prn < 0 || prn > 63 || !(sod >= 0 && sod < 86400))
            return ST_PRIDE_PRODUIT;
        /* Les fichiers publics répètent un même message : seul le premier est gardé. Ses lignes sont relues. */
        const bool double_ = deja_vu(vus, c, prn, j - jour + 1, sod);
        if (!double_ && ++n[c] > EPH_MAX) return ST_PRIDE_PRODUIT;
        if (c == ST_PRIDE_G) gps |= UINT64_C(1) << prn;
        if (!double_) fprintf(vers, "%s\n", r.l);
        for (int i = 0; i < 7; i++) {
            if (!ligne(&r) || (r.n && r.l[0] != ' ') || !ligne_eph(r.l, r.n)) return ST_PRIDE_PRODUIT;
            if (!double_) fprintf(vers, "%s\n", r.l);
        }
        lu = ligne(&r);
    }
    if (__builtin_popcountll(gps) < 8) return ST_PRIDE_PRODUIT;
    return fin(&r, vers, ST_PRIDE_PRODUIT);
}

st_pride_err st_pride_net_ephemerides(FILE *de, FILE *vers, const st_pride_demande *d)
{
    uint64_t *vus = calloc(EPH_MOTS, sizeof *vus);
    if (!vus) return ST_PRIDE_MEMOIRE;
    const st_pride_err e = ephemerides_copier(de, vers, d, vus);
    free(vus);
    return e;
}

/* ==== Orbites (SP3) ============================================================================= */
st_pride_err st_pride_net_orbites(FILE *de, FILE *vers, const st_pride_demande *d)
{
    lecteur r = {.f = de};
    long jour, j, n, prn;
    double sod;
    if (!st_pride_mjd(d->annee, d->mois, d->jour, &jour)) return ST_PRIDE_DEMANDE;
    if (!ligne(&r) || r.n < 55 || r.l[0] != '#' || !strchr("cd", r.l[1]) || r.l[2] != 'P' ||
        !date6((ge_sv){r.l + 3, 28}, &j, &sod) || j != jour || sod != 0 || !entier(col(&r, 32, 7), 24, 3000, &n))
        return ST_PRIDE_PRODUIT;
    /* Repères alignés sur l'ITRF2020. */
    ge_sv rep = col(&r, 46, 5);
    if (!ge_sv_eq(rep, "IGS20") && !ge_sv_eq(rep, "IGb20") && !ge_sv_eq(rep, "IGc20") && !ge_sv_eq(rep, "ITR20"))
        return ST_PRIDE_PRODUIT;
    fprintf(vers, "%s\n", r.l);
    long sats = -1, plus = 0, eps = 0, dans = 0;
    double dernier = -1;
    bool eof = false;
    for (int entete = 0; !eof && ligne(&r);) {
        if (r.n > 80) return ST_PRIDE_PRODUIT;
        if (ge_sv_eq((ge_sv){r.l, r.n}, "EOF")) {
            eof = true;
        } else if (r.l[0] == '*') {
            double t;
            if (sats < 0 || !date6((ge_sv){r.l + 1, r.n - 1}, &j, &sod) || (t = (double)(j - jour) * 86400 + sod) <= dernier ||
                t < 0 || t > 86400 || ++eps > n)
                return ST_PRIDE_PRODUIT;
            dernier = t;
            dans = 0;
        } else if (r.l[0] == 'P' || r.l[0] == 'V') {
            if (!eps || satellite(r.l + 1, r.n - 1, &prn) == -2 || (r.l[0] == 'P' && ++dans > sats)) return ST_PRIDE_PRODUIT;
            if (r.l[0] == 'V') continue;
        } else {
            if (eps || ++entete > 400 || !strchr("#+%/", r.l[0])) return ST_PRIDE_PRODUIT;
            if (r.l[0] == '+' && r.l[1] == ' ') {
                if (sats < 0 && !entier(col(&r, 3, 3), 1, 150, &sats)) return ST_PRIDE_PRODUIT;
                if (++plus > 10) return ST_PRIDE_PRODUIT;
            }
        }
        fprintf(vers, "%s\n", r.l);
    }
    if (!eof || eps * 100 < n * 97 || dernier < 84600) return ST_PRIDE_PRODUIT;
    return fin(&r, vers, ST_PRIDE_PRODUIT);
}

/* ==== Horloges (RINEX d'horloges) =============================================================== */
st_pride_err st_pride_net_horloges(FILE *de, FILE *vers, const st_pride_demande *d, st_pride_bilan *b)
{
    lecteur r = {.f = de};
    long jour, prn, j;
    double sod, dernier = -1;
    size_t k; /* une horloge de la version 3.04 a des noms de 9 lettres : étiquettes et dates décalées de 5 */
    if (!st_pride_mjd(d->annee, d->mois, d->jour, &jour)) return ST_PRIDE_DEMANDE;
    if (!ligne(&r) || (!st_sv_contains((ge_sv){r.l, r.n}, "RINEX VERSION / TYPE"))) return ST_PRIDE_PRODUIT;
    double v;
    if (!reel(col(&r, 0, 9), &v) || !(v >= 3 && v < 4)) return ST_PRIDE_PRODUIT;
    k = v > 3.035 ? 5 : 0;
    b->table[0] = '\0';
    bool centre = false;
    for (int nl = 0;; nl++) {
        ge_sv e = col(&r, 60 + k, 20);
        if (nl == 5000 || r.n > 130) return ST_PRIDE_PRODUIT;
        if (ge_sv_eq(e, "SYS / PCVS APPLIED") && !b->table[0]) {
            ge_sv s = col(&r, 20, 15); /* « IGS20_2447 » : devient un nom de fichier */
            if (s.n != 10 || !ge_sv_starts_with(s, "IGS") || s.p[5] != '_') return ST_PRIDE_PRODUIT;
            for (size_t i = 3; i < 10; i++)
                if (i != 5 && (s.p[i] < '0' || s.p[i] > '9')) return ST_PRIDE_PRODUIT;
            memcpy(b->table, s.p, 10);
            b->table[10] = '\0';
        }
        if (ge_sv_eq(e, "ANALYSIS CENTER")) centre = ge_sv_eq(col(&r, 0, 3), "COD") || ge_sv_eq(col(&r, 0, 3), "AIU");
        fprintf(vers, "%s\n", r.l);
        if (ge_sv_eq(e, "END OF HEADER")) break;
        if (!ligne(&r)) return ST_PRIDE_PRODUIT;
    }
    if (!centre || !b->table[0]) return ST_PRIDE_PRODUIT;
    uint64_t gps = 0;
    while (ligne(&r)) {
        if (r.n > 130) return ST_PRIDE_PRODUIT;
        if (r.n < 40 || memcmp(r.l, "AS ", 3) != 0) continue; /* stations : sans usage */
        int c = satellite(r.l + 3, r.n - 3, &prn);
        if (c == -2) return ST_PRIDE_PRODUIT;
        if (c == -1) continue;
        if (!date6((ge_sv){r.l + 7, r.n - 7 < 32 ? r.n - 7 : 32}, &j, &sod) || j < jour || j > jour + 1) return ST_PRIDE_PRODUIT;
        double t = (double)(j - jour) * 86400 + sod;
        if (t < dernier) return ST_PRIDE_PRODUIT;
        dernier = t;
        if (c == ST_PRIDE_G) gps |= UINT64_C(1) << prn;
        fprintf(vers, "%s\n", r.l);
    }
    if (__builtin_popcountll(gps) < 24 || dernier < 86100) return ST_PRIDE_PRODUIT;
    return fin(&r, vers, ST_PRIDE_PRODUIT);
}

/* ==== Biais (SINEX de biais) ==================================================================== */
st_pride_err st_pride_net_biais(FILE *de, FILE *vers, const st_pride_demande *d)
{
    lecteur r = {.f = de};
    long j0, j1, prn;
    if (!st_pride_mjd(d->annee, 1, 1, &j0) || !st_pride_mjd(d->annee, d->mois, d->jour, &j1)) return ST_PRIDE_DEMANDE;
    char debut[40];
    snprintf(debut, sizeof debut, "%04d:%03ld:00000", d->annee, j1 - j0 + 1);
    /* « %=BIA 1.00 COD 2026:345:09043 IGS 2026:340:00000 2026:341:00000 A ... » */
    if (!ligne(&r) || !ge_sv_starts_with((ge_sv){r.l, r.n}, "%=BIA 1.0") || !ge_sv_eq(col(&r, 11, 3), "COD") ||
        !ge_sv_eq(col(&r, 34, 14), debut))
        return ST_PRIDE_PRODUIT;
    fprintf(vers, "%s\n", r.l);
    uint64_t gps = 0;
    unsigned long osb = 0, autres = 0;
    bool complet = false;
    while (!complet && ligne(&r)) {
        if (r.n > 160) return ST_PRIDE_PRODUIT;
        if (ge_sv_starts_with((ge_sv){r.l, r.n}, " OSB ")) {
            int c = r.n > 14 ? satellite(r.l + 11, 3, &prn) : -2;
            if (r.l[11] == ' ' || col(&r, 15, 9).n || c == -1) continue; /* biais d'une station ou autre satellite */
            double v;
            ge_sv nom = col(&r, 25, 4);
            if (c < 0 || nom.n != 3 || !strchr("CL", nom.p[0]) || !reel(col(&r, 70, 21), &v) || fabs(v) > 1e6 || ++osb > 5000)
                return ST_PRIDE_PRODUIT;
            if (c == ST_PRIDE_G && nom.p[0] == 'L') gps |= UINT64_C(1) << prn;
        } else {
            if (++autres > 5000) return ST_PRIDE_PRODUIT;
            complet = ge_sv_eq((ge_sv){r.l, r.n}, "%=ENDBIA");
        }
        fprintf(vers, "%s\n", r.l);
    }
    /* Sans biais de phase, aucune ambiguïté ne serait fixée. */
    if (!complet || __builtin_popcountll(gps) < 20) return ST_PRIDE_PRODUIT;
    return fin(&r, vers, ST_PRIDE_PRODUIT);
}

/* ==== Rotation de la Terre (format de l'IGS) ==================================================== */
st_pride_err st_pride_net_rotation(FILE *de, FILE *vers, const st_pride_demande *d)
{
    lecteur r = {.f = de};
    long jour;
    double prem = 0, dern = 0, v;
    if (!st_pride_mjd(d->annee, d->mois, d->jour, &jour)) return ST_PRIDE_DEMANDE;
    if (!ligne(&r) || !ge_sv_starts_with(ge_sv_trim((ge_sv){r.l, r.n}), "VERSION 2")) return ST_PRIDE_PRODUIT;
    fprintf(vers, "%s\n", r.l);
    int nl = 0, lus = 0;
    while (ligne(&r)) {
        if (r.n > 300 || ++nl > 400) return ST_PRIDE_PRODUIT;
        ge_ws_iter it = ge_ws((ge_sv){r.l, r.n});
        ge_sv m;
        if (ge_ws_next(&it, &m) && reel(m, &v) && v > 40000) {
            if (lus && v <= dern) return ST_PRIDE_PRODUIT;
            if (!lus++) prem = v;
            dern = v;
            for (int i = 0; i < 4; i++)
                if (!ge_ws_next(&it, &m) || !reel(m, &v)) return ST_PRIDE_PRODUIT;
        } else if (lus) {
            continue; /* texte après les valeurs : sans usage */
        }
        fprintf(vers, "%s\n", r.l);
    }
    if (!lus || prem > (double)jour + 0.51 || dern < (double)jour + 0.49) return ST_PRIDE_PRODUIT;
    return fin(&r, vers, ST_PRIDE_PRODUIT);
}

/* ==== Table d'antennes (ANTEX) ================================================================== */
#define BLOC_MAX ((size_t)4 << 20)

/* Retient la plus récente des éditions « IGSnn_ssss » nommées par les lignes SINEX CODE d'un bloc. */
static void edition(const char *t, size_t n, char lue[11])
{
    ge_lines it;
    ge_lines_init(&it, t, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (l.n <= 60 || !ge_sv_eq(ge_sv_trim((ge_sv){l.p + 60, l.n - 60}), "SINEX CODE")) continue;
        ge_sv s = ge_sv_trim((ge_sv){l.p, 60});
        if (s.n != 10 || !ge_sv_starts_with(s, "IGS") || s.p[5] != '_') continue;
        bool bon = true;
        for (size_t i = 3; i < 10; i++) bon = bon && (i == 5 || (s.p[i] >= '0' && s.p[i] <= '9'));
        if (!bon) continue;
        if (!lue[0] || memcmp(s.p + 6, lue + 6, 4) > 0) {
            memcpy(lue, s.p, 10);
            lue[10] = '\0';
        }
    }
}

/* Centre de phase des bandes utiles dans un bloc d'antenne ; faux si le bloc est abîmé. */
static bool centres(const char *t, size_t n, double pco[ST_PRIDE_SYS][2][3], bool lu[ST_PRIDE_SYS][2])
{
    ge_lines it;
    ge_lines_init(&it, t, n);
    ge_sv l;
    int c = -1, k = -1;
    while (ge_lines_next(&it, &l)) {
        ge_sv e = l.n > 60 ? ge_sv_trim((ge_sv){l.p + 60, l.n - 60}) : (ge_sv){"", 0};
        if (ge_sv_eq(e, "START OF FREQUENCY")) {
            c = l.p[3] == 'G' ? ST_PRIDE_G : l.p[3] == 'E' ? ST_PRIDE_E : -1;
            k = l.p[4] != '0' ? -1 : l.p[5] == '1' ? 0 : l.p[5] == (c == ST_PRIDE_G ? '2' : '5') ? 1 : -1;
        } else if (ge_sv_eq(e, "NORTH / EAST / UP") && c >= 0 && k >= 0) {
            double v[3];
            ge_ws_iter w = ge_ws((ge_sv){l.p, 60});
            ge_sv m;
            for (int i = 0; i < 3; i++)
                if (!ge_ws_next(&w, &m) || !reel(m, &v[i])) return false;
            pco[c][k][0] = v[1];
            pco[c][k][1] = v[0];
            pco[c][k][2] = v[2];
            lu[c][k] = true;
        }
    }
    return true;
}

st_pride_err st_pride_net_antennes(FILE *de, FILE *vers, const st_pride_demande *d, st_pride_bilan *b)
{
    lecteur r = {.f = de};
    char exact[21], nu[21];
    snprintf(exact, sizeof exact, "%-16s%-4s", d->antenne, d->radome[0] ? d->radome : "NONE");
    snprintf(nu, sizeof nu, "%-16sNONE", d->antenne);
    if (!ligne(&r) || !etiquette(&r, "ANTEX VERSION / SYST")) return ST_PRIDE_PRODUIT;
    bool absolu = false;
    for (int nl = 0;; nl++) {
        if (nl == 5000) return ST_PRIDE_PRODUIT;
        if (etiquette(&r, "PCV TYPE / REFANT")) absolu = r.l[0] == 'A';
        if (!etiquette(&r, "COMMENT")) fprintf(vers, "%s\n", r.l);
        if (etiquette(&r, "END OF HEADER")) break;
        if (!ligne(&r)) return ST_PRIDE_PRODUIT;
    }
    if (!absolu) return ST_PRIDE_PRODUIT;
    memset(b->pco_lu, 0, sizeof b->pco_lu);
    b->antenne[0] = '\0';
    b->table_lue[0] = '\0';
    ge_ds bloc = {0};
    st_pride_err err = ST_PRIDE_OK;
    uint64_t gps = 0;
    while (!err && ligne(&r)) {
        if (!etiquette(&r, "START OF ANTENNA")) continue;
        bloc.len = 0;
        bool type = false, prendre = false, recepteur = false, clos = false;
        do {
            if (etiquette(&r, "TYPE / SERIAL NO") && !type) {
                type = true;
                long prn;
                ge_sv serie = col(&r, 20, 20);
                int c = serie.n == 3 ? satellite(serie.p, 3, &prn) : -2;
                if (c >= 0) {
                    prendre = true;
                    if (c == ST_PRIDE_G) gps |= UINT64_C(1) << prn;
                } else if (!serie.n && r.n >= 20) { /* étalonnage moyen du modèle */
                    prendre = recepteur = memcmp(r.l, exact, 20) == 0 || memcmp(r.l, nu, 20) == 0;
                }
                if (!prendre) break;
            }
            if (!etiquette(&r, "COMMENT")) st_ds_printf(&bloc, "%s\n", r.l);
            clos = etiquette(&r, "END OF ANTENNA");
            if (bloc.oom) err = ST_PRIDE_MEMOIRE;
            else if (bloc.len > BLOC_MAX || (!type && bloc.len > 4096)) err = ST_PRIDE_PRODUIT;
        } while (!err && !clos && ligne(&r));
        if (err) break;
        while (!clos && ligne(&r)) clos = etiquette(&r, "END OF ANTENNA");
        if (!clos) {
            err = ST_PRIDE_PRODUIT; /* fichier coupé */
            break;
        }
        if (!prendre) continue;
        edition(bloc.s, bloc.len, b->table_lue);
        if (recepteur) {
            const char *q = memmem(bloc.s, bloc.len, "TYPE / SERIAL NO", 16);
            bool juste = q && q - bloc.s >= 60 && memcmp(q - 60, exact, 20) == 0;
            if (b->antenne[0] && !b->sans_radome && !juste) continue; /* l'antenne exacte est déjà trouvée */
            double pco[ST_PRIDE_SYS][2][3] = {0};
            bool lu[ST_PRIDE_SYS][2] = {0};
            if (!centres(bloc.s, bloc.len, pco, lu)) {
                err = ST_PRIDE_PRODUIT;
                break;
            }
            memcpy(b->pco_mm, pco, sizeof pco);
            memcpy(b->pco_lu, lu, sizeof lu);
            memcpy(b->antenne, juste ? exact : nu, sizeof exact);
            b->sans_radome = !juste;
        }
        fwrite(bloc.s, 1, bloc.len, vers);
    }
    ge_ds_free(&bloc);
    if (err) return err;
    if ((err = fin(&r, vers, ST_PRIDE_PRODUIT)) != ST_PRIDE_OK) return err;
    if (__builtin_popcountll(gps) < 24) return ST_PRIDE_PRODUIT;
    /* Sans étalonnage, PRIDE calculerait quand même, avec une hauteur fausse de plusieurs centimètres. */
    if (!b->antenne[0]) return ST_PRIDE_ANTENNE;
    for (int k = 0; k < 2; k++) {
        const double *p = b->pco_mm[ST_PRIDE_G][k];
        if (!b->pco_lu[ST_PRIDE_G][k] || (p[0] == 0 && p[1] == 0 && p[2] == 0)) return ST_PRIDE_ANTENNE;
    }
    return ST_PRIDE_OK;
}

/* ==== Marée océanique =========================================================================== */
st_pride_err st_pride_maree_blq(const char *t, size_t n, const char *station, st_pride_bilan *b)
{
    ge_blq q = {0};
    b->maree = false;
    if (ge_parse_blq(t, n, &q) != GC_OK) {
        ge_blq_free(&q);
        return ST_PRIDE_MEMOIRE;
    }
    const ge_ocean_loading *o = station && station[0] ? ge_blq_station(&q, station, strlen(station))
                                : q.n_stations == 1   ? &q.stations[0]
                                                      : nullptr;
    bool ok = o != nullptr;
    for (int c = 0; ok && c < 3; c++)
        for (int i = 0; i < 11; i++)
            if (!(fabs(o->amp[c][i]) < 1) || !(fabs(o->phase_deg[c][i]) <= 360)) ok = false;
    if (ok) {
        memcpy(b->maree_amp_m, o->amp, sizeof b->maree_amp_m);
        memcpy(b->maree_phase_deg, o->phase_deg, sizeof b->maree_phase_deg);
        b->maree = true;
    }
    ge_blq_free(&q);
    return ok ? ST_PRIDE_OK : ST_PRIDE_PRODUIT;
}

void st_pride_maree_table(FILE *table, st_pride_bilan *b)
{
    lecteur r = {.f = table};
    gc_llh g = gc_ecef_to_llh((gc_ecef){b->approx_m[0], b->approx_m[1], b->approx_m[2]});
    double mieux = 10.0; /* km : au-delà, PRIDE lui-même n'emploie pas le point */
    b->maree = false;
    while (ligne(&r)) {
        const char *q = strstr(r.l, "lon/lat:");
        double v[2];
        ge_sv m;
        if (!q) continue;
        ge_ws_iter it = ge_ws(ge_sv_cstr(q + 8));
        if (!ge_ws_next(&it, &m) || !reel(m, &v[0]) || !ge_ws_next(&it, &m) || !reel(m, &v[1]) || fabs(v[1]) > 90) continue;
        double km = gc_haversine_km(g.lat, g.lon, v[1], v[0] > 180 ? v[0] - 360 : v[0]);
        if (!(km < mieux)) continue;
        double x[2][3][11];
        bool ok = true;
        for (int i = 0; ok && i < 6; i++) {
            ok = ligne(&r);
            it = ge_ws((ge_sv){r.l, r.n});
            for (int k = 0; ok && k < 11; k++)
                ok = ge_ws_next(&it, &m) && reel(m, &x[i / 3][i % 3][k]) && fabs(x[i / 3][i % 3][k]) <= (i < 3 ? 1 : 360);
        }
        if (!ok) continue;
        memcpy(b->maree_amp_m, x[0], sizeof b->maree_amp_m);
        memcpy(b->maree_phase_deg, x[1], sizeof b->maree_phase_deg);
        b->maree = true;
        mieux = km;
    }
}

bool st_pride_maree_ecrire(FILE *vers, const st_pride_bilan *b)
{
    gc_llh g = gc_ecef_to_llh((gc_ecef){b->approx_m[0], b->approx_m[1], b->approx_m[2]});
    fprintf(vers, "$$ Coefficients d'un seul point\n$$ END HEADER\n$$\n");
    if (b->maree) {
        fprintf(vers, "  BASE\n$$ BASE,  RADI TANG  lon/lat: %9.4f %9.4f    0.000\n", g.lon < 0 ? g.lon + 360 : g.lon, g.lat);
        for (int i = 0; i < 6; i++) {
            for (int k = 0; k < 11; k++) {
                double v = i < 3 ? b->maree_amp_m[i][k] : b->maree_phase_deg[i - 3][k];
                if (fabs(v) < (i < 3 ? 1e-9 : 1e-6)) v = i < 3 ? 1e-9 : 1e-6;
                fprintf(vers, " %.9f", v);
            }
            putc('\n', vers);
        }
        fprintf(vers, "$$\n");
    }
    return fflush(vers) == 0 && !ferror(vers);
}
