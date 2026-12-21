/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Lecture des noms d'antennes d'un fichier ANTEX (include/station/st_antex.h). Les règles de
 * découpe suivent tools/antennes_igs.py, qui lit le fichier comme `bytes.decode('ascii',
 * 'replace')` puis `str.splitlines()` : un octet vaut un caractère (un octet hors ASCII devient
 * U+FFFD), les fins de ligne sont \n, \r, \r\n, \v, \f, \x1c, \x1d et \x1e, les blancs de `strip`
 * et `split` dans une ligne sont l'espace, \t et \x1f. */
#include "station/st_antex.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Lignes et blancs à la manière de Python ---------------------------------------------- */
static bool fin_ligne(uint8_t c) { return c == '\n' || c == '\r' || c == 0x0b || c == 0x0c || (c >= 0x1c && c <= 0x1e); }
static bool blanc(uint8_t c) { return c == ' ' || c == '\t' || c == 0x1f; }

typedef struct {
    const uint8_t *p;
    size_t n;
} vue;

/* Ligne suivante à partir de *pos (sans sa fin) ; faux à la fin du texte. */
static bool ligne_suivante(const uint8_t *p, size_t n, size_t *pos, vue *l)
{
    if (*pos >= n) return false;
    size_t d = *pos, f = d;
    while (f < n && !fin_ligne(p[f])) f++;
    l->p = p + d;
    l->n = f - d;
    if (f < n) {
        f += (p[f] == '\r' && f + 1 < n && p[f + 1] == '\n') ? 2 : 1;
    }
    *pos = f;
    return true;
}

/* ligne[a:b] (bornes tronquées comme une tranche Python). */
static vue tranche(vue l, size_t a, size_t b)
{
    if (a > l.n) a = l.n;
    if (b > l.n) b = l.n;
    if (b < a) b = a;
    return (vue){l.p + a, b - a};
}

static vue nettoie(vue v)
{
    while (v.n && blanc(v.p[0])) v.p++, v.n--;
    while (v.n && blanc(v.p[v.n - 1])) v.n--;
    return v;
}

static bool egal(vue v, const char *s) { return v.n == strlen(s) && memcmp(v.p, s, v.n) == 0; }

/* Étiquette : ligne[60:].strip(). */
static vue etiquette(vue l) { return nettoie(tranche(l, 60, l.n)); }

/* ---- Nombres : float() de Python, et la forme décimale stricte acceptée ici ----------------- */
static bool chiffre(uint8_t c) { return c >= '0' && c <= '9'; }

/* Suite de chiffres avec « _ » seulement entre deux chiffres (grammaire de float()) ; *und vrai
 * si un « _ » a été vu. Rend le nombre de caractères lus (0 : aucun chiffre). */
static size_t chiffres_py(const uint8_t *s, size_t n, bool *und)
{
    size_t i = 0;
    if (i >= n || !chiffre(s[i])) return 0;
    while (i < n) {
        if (chiffre(s[i])) {
            i++;
        } else if (s[i] == '_' && i + 1 < n && chiffre(s[i + 1])) {
            *und = true;
            i++;
        } else {
            break;
        }
    }
    return i;
}

static bool sans_casse(const uint8_t *s, size_t n, const char *mot)
{
    size_t m = strlen(mot);
    if (n != m) return false;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c - 'A' + 'a');
        if (c != (uint8_t)mot[i]) return false;
    }
    return true;
}

typedef enum { NB_REFUSE, NB_PY_SEUL, NB_DECIMAL } nb_forme;

/* Forme du jeton (sans blanc) : refusé par float(), accepté par float() seulement (inf, nan,
 * « _ »), ou décimal strict [+-]?(c+(.c*)?|.c+)([eE][+-]?c+)?. */
static nb_forme forme_nombre(const uint8_t *s, size_t n)
{
    size_t i = 0;
    if (i < n && (s[i] == '+' || s[i] == '-')) i++;
    if (sans_casse(s + i, n - i, "inf") || sans_casse(s + i, n - i, "infinity") || sans_casse(s + i, n - i, "nan"))
        return NB_PY_SEUL;
    bool und = false;
    size_t a = chiffres_py(s + i, n - i, &und);
    i += a;
    size_t b = 0;
    if (i < n && s[i] == '.') {
        i++;
        b = chiffres_py(s + i, n - i, &und);
        i += b;
    }
    if (a == 0 && b == 0) return NB_REFUSE;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        size_t c = chiffres_py(s + i, n - i, &und);
        if (c == 0) return NB_REFUSE;
        i += c;
    }
    if (i != n) return NB_REFUSE;
    return und ? NB_PY_SEUL : NB_DECIMAL;
}

/* ligne[0:30].split() puis trois float() : ST_ATX_OK et neu, ST_ATX_NOMBRE (Python échoue),
 * ST_ATX_NOMBRE_STRICT (Python lit, refusé ici : inf, nan, « _ », dépassement). */
static st_atx_err lire_neu(vue l, double neu[3])
{
    vue v = tranche(l, 0, 30);
    vue jet[4];
    size_t k = 0;
    for (size_t i = 0; i < v.n;) {
        while (i < v.n && blanc(v.p[i])) i++;
        if (i >= v.n) break;
        size_t d = i;
        while (i < v.n && !blanc(v.p[i])) i++;
        if (k == 4) return ST_ATX_NOMBRE;
        jet[k++] = (vue){v.p + d, i - d};
    }
    if (k != 3) return ST_ATX_NOMBRE;
    bool strict = true;
    for (size_t j = 0; j < 3; j++) {
        nb_forme f = forme_nombre(jet[j].p, jet[j].n);
        if (f == NB_REFUSE) return ST_ATX_NOMBRE;
        if (f == NB_PY_SEUL) strict = false;
    }
    if (!strict) return ST_ATX_NOMBRE_STRICT;
    for (size_t j = 0; j < 3; j++) {
        char b[32];
        if (jet[j].n >= sizeof b) return ST_ATX_NOMBRE_STRICT; /* au plus 30 colonnes : jamais */
        memcpy(b, jet[j].p, jet[j].n);
        b[jet[j].n] = '\0';
        char *e = nullptr;
        double x = strtod(b, &e);
        if (!e || *e != '\0') return ST_ATX_NOMBRE;
        if (!isfinite(x)) return ST_ATX_NOMBRE_STRICT;
        neu[j] = x;
    }
    return ST_ATX_OK;
}

double st_atx_arrondi2(double x)
{
    if (!isfinite(x)) return x;
    /* glibc : printf arrondit correctement la valeur binaire exacte (au plus proche, égalité au
     * pair), comme le dtoa de Python ; strtod rend le flottant le plus proche. Au plus 309 chiffres
     * avant la virgule. */
    char b[400];
    int k = snprintf(b, sizeof b, "%.2f", x);
    if (k < 0 || (size_t)k >= sizeof b) return x;
    return strtod(b, nullptr);
}

/* ---- Table des noms (adressage ouvert) ---------------------------------------------------- */
/* Clé : le nom tel que Python le voit (octet hors ASCII → 0x80, comme U+FFFD), au plus 20 octets. */
typedef struct {
    uint8_t k[ST_ATX_NOM];
    uint8_t kn;
    bool lisible;
    bool g01;
    double neu[3];
    size_t ordre;
    bool pris;
} entree;

typedef struct {
    entree *t;
    size_t cap, n;
} table;

static uint64_t hache(const uint8_t *k, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) h = (h ^ k[i]) * 1099511628211ULL;
    return h ^ n;
}

static entree *cherche(table *t, const uint8_t *k, size_t n, bool *nouveau)
{
    *nouveau = false;
    if (t->cap == 0 || (t->n + 1) * 2 > t->cap) {
        size_t nc = t->cap ? t->cap * 2 : 1024;
        entree *x = calloc(nc, sizeof *x);
        if (!x) return nullptr;
        for (size_t i = 0; i < t->cap; i++) {
            if (!t->t[i].pris) continue;
            size_t j = (size_t)(hache(t->t[i].k, t->t[i].kn) & (nc - 1));
            while (x[j].pris) j = (j + 1) & (nc - 1);
            x[j] = t->t[i];
        }
        free(t->t);
        t->t = x;
        t->cap = nc;
    }
    size_t j = (size_t)(hache(k, n) & (t->cap - 1));
    while (t->t[j].pris) {
        if (t->t[j].kn == n && memcmp(t->t[j].k, k, n) == 0) return &t->t[j];
        j = (j + 1) & (t->cap - 1);
    }
    entree *e = &t->t[j];
    *e = (entree){0};
    memcpy(e->k, k, n);
    e->kn = (uint8_t)n;
    e->pris = true;
    e->ordre = t->n++;
    *nouveau = true;
    return e;
}

static int par_nom(const void *a, const void *b)
{
    const st_atx_antenne *x = a, *y = b;
    return strcmp(x->nom, y->nom);
}

static const char *const SATELLITES[] = {"BLOCK", "GLONASS", "BEIDOU", "GALILEO", "QZSS", "IRNSS"};

/* ---- Extraction --------------------------------------------------------------------------- */
st_atx_err st_atx_lire(const uint8_t *p, size_t n, st_atx_liste *out)
{
    *out = (st_atx_liste){0};
    if (n > ST_ATX_MAX_OCTETS) return ST_ATX_TROP_GROS;
    if (!p) n = 0;
    table t = {0};
    st_atx_err rc = ST_ATX_OK;
    entree *typ = nullptr; /* `typ` de Python : nullptr pour None */
    bool freq_g01 = false; /* `freq == 'G01'` */
    size_t gardes = 0;     /* noms lisibles (sortie) */
    size_t pos = 0, num = 0, strict_ligne = 0;
    vue l;
    while (rc == ST_ATX_OK && ligne_suivante(p, n, &pos, &l)) {
        num++;
        vue lab = etiquette(l);
        if (egal(lab, "START OF ANTENNA")) {
            typ = nullptr;
            freq_g01 = false;
        } else if (egal(lab, "TYPE / SERIAL NO")) {
            vue nom = tranche(l, 0, 20), serie = nettoie(tranche(l, 20, 40));
            bool sat = false;
            for (size_t i = 0; i < sizeof SATELLITES / sizeof SATELLITES[0]; i++) {
                size_t m = strlen(SATELLITES[i]);
                if (nom.n >= m && memcmp(nom.p, SATELLITES[i], m) == 0) sat = true;
            }
            typ = nullptr;
            if (sat) {
                out->n_satellites++;
            } else if (serie.n) {
                out->n_individuelles++;
            } else {
                while (nom.n && blanc(nom.p[nom.n - 1])) nom.n--; /* rstrip() */
                if (nom.n) {                                      /* '' est faux pour Python */
                    uint8_t k[ST_ATX_NOM];
                    bool lisible = true;
                    for (size_t i = 0; i < nom.n; i++) {
                        k[i] = nom.p[i] >= 0x80 ? 0x80 : nom.p[i];
                        if (nom.p[i] < 0x20 || nom.p[i] > 0x7e) lisible = false;
                    }
                    bool nouveau = false;
                    typ = cherche(&t, k, nom.n, &nouveau);
                    if (!typ) {
                        rc = ST_ATX_MEMOIRE;
                    } else if (nouveau) {
                        typ->lisible = lisible;
                        if (!lisible) {
                            out->n_illisibles++;
                        } else if (++gardes > ST_ATX_MAX_ANTENNES) {
                            rc = ST_ATX_TROP_DANTENNES;
                        }
                    }
                }
            }
        } else if (egal(lab, "START OF FREQUENCY")) {
            vue f = tranche(l, 3, 6);
            freq_g01 = egal(f, "G01");
        } else if (egal(lab, "NORTH / EAST / UP") && typ && freq_g01 && !typ->g01) {
            double neu[3];
            st_atx_err e = lire_neu(l, neu);
            if (e == ST_ATX_NOMBRE_STRICT) {
                /* Python lit ce nombre et continue : on continue aussi, pour rendre ST_ATX_NOMBRE
                 * si Python échoue plus loin ; sinon ST_ATX_NOMBRE_STRICT à la fin. */
                typ->g01 = true;
                if (!strict_ligne) strict_ligne = num;
            } else if (e != ST_ATX_OK) {
                rc = e;
            } else {
                typ->g01 = true;
                for (size_t j = 0; j < 3; j++) typ->neu[j] = neu[j];
            }
        } else if (egal(lab, "END OF ANTENNA")) {
            typ = nullptr;
        }
        if (rc != ST_ATX_OK) out->ligne_err = num;
    }
    if (rc == ST_ATX_OK && strict_ligne) {
        rc = ST_ATX_NOMBRE_STRICT;
        out->ligne_err = strict_ligne;
    }
    if (rc == ST_ATX_OK && gardes) {
        out->a = calloc(gardes, sizeof *out->a);
        if (!out->a) rc = ST_ATX_MEMOIRE;
    }
    if (rc == ST_ATX_OK) {
        for (size_t i = 0; i < t.cap; i++) {
            const entree *e = &t.t[i];
            if (!e->pris || !e->lisible) continue;
            st_atx_antenne *a = &out->a[out->n++];
            memcpy(a->nom, e->k, e->kn);
            a->nom[e->kn] = '\0';
            a->g01 = e->g01;
            for (size_t j = 0; j < 3; j++) a->neu[j] = e->neu[j];
            if (!e->g01) out->n_sans_g01++;
        }
        /* Noms distincts (clés distinctes, toutes lisibles) : l'ordre des octets suffit. */
        if (out->n > 1) qsort(out->a, out->n, sizeof *out->a, par_nom);
    }
    free(t.t);
    return rc;
}

/* ---- Édition « igs20_2447 » --------------------------------------------------------------- */
static bool lettre(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool alnum(char c) { return lettre(c) || (c >= '0' && c <= '9'); }

bool st_atx_edition(const char *p, size_t n, char *ed)
{
    for (size_t d = 0; d < n; d++) {
        if (!lettre(p[d]) || (d > 0 && alnum(p[d - 1]))) continue;
        size_t i = d;
        while (i < n && lettre(p[i]) && i - d < 8) i++;
        if (i - d < 2 || i + 3 > n || !chiffre((uint8_t)p[i]) || !chiffre((uint8_t)p[i + 1]) || p[i + 2] != '_') continue;
        i += 3;
        size_t c = i;
        while (i < n && chiffre((uint8_t)p[i]) && i - c < 6) i++;
        if (i - c < 3 || i - c > 5 || (i < n && alnum(p[i]))) continue;
        size_t m = i - d;
        if (m > ST_ATX_EDITION) continue;
        memcpy(ed, p + d, m);
        ed[m] = '\0';
        return true;
    }
    return false;
}

/* ---- Contrôle du format ------------------------------------------------------------------- */
st_atx_err st_atx_verifier(const uint8_t *p, size_t n, st_atx_liste *l)
{
    l->version[0] = '\0';
    l->version_majeure = 0;
    l->edition[0] = '\0';
    l->ligne_err = 0;
    if (n > ST_ATX_MAX_OCTETS) return ST_ATX_TROP_GROS;
    if (!p) n = 0;
    size_t pos = 0, num = 0;
    vue li;
    if (!ligne_suivante(p, n, &pos, &li) || !egal(etiquette(li), "ANTEX VERSION / SYST")) {
        l->ligne_err = 1;
        return ST_ATX_PAS_ANTEX;
    }
    num = 1;
    /* Version : colonnes 1 à 8 (F8.1), « 1.4 » ou « 2.0 ». */
    vue v = nettoie(tranche(li, 0, 8));
    size_t i = 0;
    while (i < v.n && chiffre(v.p[i])) i++;
    bool ok = i > 0 && i < v.n && v.p[i] == '.' && i + 1 < v.n;
    for (size_t j = i + 1; ok && j < v.n; j++) ok = chiffre(v.p[j]);
    if (!ok || i != 1 || (v.p[0] != '1' && v.p[0] != '2')) {
        l->ligne_err = 1;
        return ST_ATX_VERSION;
    }
    memcpy(l->version, v.p, v.n);
    l->version[v.n] = '\0';
    l->version_majeure = v.p[0] - '0';
    bool entete = false, ouverte = false;
    char ed[ST_ATX_EDITION + 1];
    while (ligne_suivante(p, n, &pos, &li)) {
        num++;
        vue lab = etiquette(li);
        if (!entete) {
            if (egal(lab, "END OF HEADER")) {
                entete = true;
            } else if (egal(lab, "START OF ANTENNA")) {
                l->ligne_err = num;
                return ST_ATX_SANS_ENTETE;
            } else if (!l->edition[0] && st_atx_edition((const char *)li.p, li.n, ed)) {
                memcpy(l->edition, ed, sizeof ed);
            }
            continue;
        }
        if (egal(lab, "START OF ANTENNA")) {
            if (ouverte) {
                l->ligne_err = num;
                return ST_ATX_TRONQUE;
            }
            ouverte = true;
        } else if (egal(lab, "END OF ANTENNA")) {
            if (!ouverte) {
                l->ligne_err = num;
                return ST_ATX_TRONQUE;
            }
            ouverte = false;
        }
    }
    if (!entete) {
        l->ligne_err = num;
        return ST_ATX_SANS_ENTETE;
    }
    if (ouverte) {
        l->ligne_err = num;
        return ST_ATX_TRONQUE;
    }
    if (l->n == 0) return ST_ATX_VIDE;
    return ST_ATX_OK;
}

void st_atx_liberer(st_atx_liste *l)
{
    if (!l) return;
    free(l->a);
    l->a = nullptr;
    l->n = 0;
}

const char *st_atx_message(st_atx_err e)
{
    switch (e) {
    case ST_ATX_OK: return "fichier ANTEX lu";
    case ST_ATX_MEMOIRE: return "mémoire épuisée";
    case ST_ATX_TROP_GROS: return "fichier trop gros (64 Mio au plus)";
    case ST_ATX_NOMBRE: return "décalage G01 illisible (ligne NORTH / EAST / UP)";
    case ST_ATX_NOMBRE_STRICT: return "décalage G01 non décimal ou infini (ligne NORTH / EAST / UP)";
    case ST_ATX_TROP_DANTENNES: return "trop d'antennes (20 000 au plus)";
    case ST_ATX_PAS_ANTEX: return "ce n'est pas un fichier ANTEX (première ligne sans ANTEX VERSION / SYST)";
    case ST_ATX_VERSION: return "version ANTEX non prise en charge (1.x ou 2.x attendue)";
    case ST_ATX_SANS_ENTETE: return "en-tête ANTEX incomplet (END OF HEADER absent)";
    case ST_ATX_TRONQUE: return "fichier ANTEX tronqué (antenne non fermée)";
    case ST_ATX_VIDE: return "aucune antenne de récepteur dans le fichier";
    }
    return "erreur inconnue";
}
