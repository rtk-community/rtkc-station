/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Essais unitaires de la lecture ANTEX (include/station/st_antex.h) : fichiers fabriqués en ANTEX
 * 1.4 et 2.0, antennes individuelles et de satellite écartées, doublons, fins de ligne, octets
 * hors ASCII, nombres, fichiers tronqués ou qui ne sont pas des ANTEX, bornes. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_antex.h"

static int echecs, essais;
#define VERIFIE(c)                                                                                 \
    do {                                                                                           \
        essais++;                                                                                  \
        if (!(c)) {                                                                                \
            echecs++;                                                                              \
            fprintf(stderr, "%s:%d : échec : %s\n", __FILE__, __LINE__, #c);                       \
        }                                                                                          \
    } while (0)

/* Texte dynamique simple pour fabriquer les fichiers. */
typedef struct {
    char *s;
    size_t n, cap;
} tampon;

static void ajoute(tampon *t, const char *s, size_t n)
{
    if (t->n + n + 1 > t->cap) {
        size_t c = (t->n + n + 1) * 2;
        char *x = realloc(t->s, c);
        if (!x) abort();
        t->s = x;
        t->cap = c;
    }
    memcpy(t->s + t->n, s, n);
    t->n += n;
    t->s[t->n] = '\0';
}

/* Enregistrement : texte sur 60 colonnes puis l'étiquette, fin « fin ». */
static void rec(tampon *t, const char *txt, const char *lab, const char *fin)
{
    char b[200];
    int k = snprintf(b, sizeof b, "%-60s%s%s", txt, lab, fin);
    ajoute(t, b, (size_t)k);
}

static void entete(tampon *t, const char *version, const char *fin)
{
    char v[80];
    snprintf(v, sizeof v, "%8s            M", version);
    rec(t, v, "ANTEX VERSION / SYST", fin);
    rec(t, "A", "PCV TYPE / REFANT", fin);
    rec(t, "# igs20_2447.atx : fichier d'essai fabriqué", "COMMENT", fin);
    rec(t, "", "END OF HEADER", fin);
}

static void antenne(tampon *t, const char *nom, const char *serie, const char *g01, const char *fin)
{
    char b[80];
    rec(t, "", "START OF ANTENNA", fin);
    snprintf(b, sizeof b, "%-20s%-20s", nom, serie);
    rec(t, b, "TYPE / SERIAL NO", fin);
    rec(t, "ROBOT               Geo++ GmbH           0    01-JAN-20", "METH / BY / # / DATE", fin);
    if (g01) {
        rec(t, "   G01", "START OF FREQUENCY", fin);
        rec(t, g01, "NORTH / EAST / UP", fin);
        rec(t, "   NOAZI    0.00   -0.10", "", fin);
        rec(t, "   G01", "END OF FREQUENCY", fin);
    }
    rec(t, "   G02", "START OF FREQUENCY", fin);
    rec(t, "      9.00      9.00     99.00", "NORTH / EAST / UP", fin);
    rec(t, "   G02", "END OF FREQUENCY", fin);
    rec(t, "", "END OF ANTENNA", fin);
}

static st_atx_err lit(const tampon *t, st_atx_liste *l, st_atx_err *verif)
{
    st_atx_err e = st_atx_lire((const uint8_t *)t->s, t->n, l);
    *verif = e == ST_ATX_OK ? st_atx_verifier((const uint8_t *)t->s, t->n, l) : e;
    return e;
}

static const st_atx_antenne *trouve(const st_atx_liste *l, const char *nom)
{
    for (size_t i = 0; i < l->n; i++)
        if (strcmp(l->a[i].nom, nom) == 0) return &l->a[i];
    return nullptr;
}

/* Fichier type, en 1.4 et 2.0 et avec chaque fin de ligne. */
static void essai_type(const char *version, const char *fin)
{
    tampon t = {0};
    entete(&t, version, fin);
    antenne(&t, "TWIVSP6037L     NONE", "", "      0.35     -0.70     48.82", fin);
    antenne(&t, "LEIAR25.R4      LEIT", "", "     -0.53      0.62    155.47", fin);
    antenne(&t, "LEIAR25.R4      LEIT", "09440024", "      9.99      9.99      9.99", fin); /* individuelle */
    antenne(&t, "BLOCK IIR-M", "G05", "      7.00      7.00      7.00", fin);                  /* satellite */
    antenne(&t, "GALILEO-2", "E201", "      7.00      7.00      7.00", fin);
    antenne(&t, "AERAT1675_120   SPKE", "", nullptr, fin); /* sans G01 */
    antenne(&t, "ASH700936D_M    SCIS", "", "      1.00      2.00      3.00", fin);
    antenne(&t, "ASH700936D_M    SCIS", "", "      4.00      5.00      6.00", fin); /* doublon : le premier */
    st_atx_liste l;
    st_atx_err v, e = lit(&t, &l, &v);
    VERIFIE(e == ST_ATX_OK);
    VERIFIE(v == ST_ATX_OK);
    VERIFIE(l.n == 4);
    VERIFIE(l.n_individuelles == 1);
    VERIFIE(l.n_satellites == 2);
    VERIFIE(l.n_sans_g01 == 1);
    VERIFIE(l.n_illisibles == 0);
    VERIFIE(strcmp(l.version, version) == 0);
    VERIFIE(l.version_majeure == version[0] - '0');
    VERIFIE(strcmp(l.edition, "igs20_2447") == 0);
    for (size_t i = 1; i < l.n; i++) VERIFIE(strcmp(l.a[i - 1].nom, l.a[i].nom) < 0);
    const st_atx_antenne *a = trouve(&l, "TWIVSP6037L     NONE");
    VERIFIE(a && a->g01 && a->neu[0] == 0.35 && a->neu[1] == -0.70 && a->neu[2] == 48.82);
    a = trouve(&l, "LEIAR25.R4      LEIT");
    VERIFIE(a && a->g01 && a->neu[2] == 155.47);
    a = trouve(&l, "AERAT1675_120   SPKE");
    VERIFIE(a && !a->g01);
    a = trouve(&l, "ASH700936D_M    SCIS");
    VERIFIE(a && a->g01 && a->neu[0] == 1.0 && a->neu[2] == 3.0);
    VERIFIE(!trouve(&l, "BLOCK IIR-M"));
    st_atx_liberer(&l);
    free(t.s);
}

/* Refus du format : pas un ANTEX, version, en-tête, tronqué, vide. */
static void essai_refus(void)
{
    st_atx_liste l;
    st_atx_err v;
    tampon t = {0};
    ajoute(&t, "<html><body>404 Not Found</body></html>\n", 41);
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_PAS_ANTEX && l.ligne_err == 1);
    st_atx_liberer(&l);
    free(t.s);

    t = (tampon){0};
    entete(&t, "3.0", "\n");
    antenne(&t, "ESSAI-1         NONE", "", "      1.10     -2.20     33.30", "\n");
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_VERSION);
    st_atx_liberer(&l);
    free(t.s);

    t = (tampon){0};
    entete(&t, "1.4", "\n");
    antenne(&t, "ESSAI-1         NONE", "", "      1.10     -2.20     33.30", "\n");
    /* Coupé au milieu de la deuxième antenne. */
    size_t avant = t.n;
    antenne(&t, "ESSAI-2         NONE", "", "      1.10     -2.20     33.30", "\n");
    t.n = avant + (t.n - avant) / 2;
    t.s[t.n] = '\0';
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_TRONQUE);
    VERIFIE(l.ligne_err > 0);
    st_atx_liberer(&l);
    /* Coupé au milieu d'une ligne : l'étiquette « END OF ANTENNA » est incomplète. */
    t.n = avant - 5;
    t.s[t.n] = '\0';
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_TRONQUE);
    st_atx_liberer(&l);
    free(t.s);

    t = (tampon){0};
    rec(&t, "     1.4            M", "ANTEX VERSION / SYST", "\n");
    antenne(&t, "ESSAI-1         NONE", "", "      1.10     -2.20     33.30", "\n");
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_SANS_ENTETE);
    st_atx_liberer(&l);
    free(t.s);

    t = (tampon){0};
    entete(&t, "1.4", "\n");
    antenne(&t, "BLOCK IIF", "G01", "      1.10     -2.20     33.30", "\n");
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_VIDE);
    st_atx_liberer(&l);
    free(t.s);

    t = (tampon){0};
    entete(&t, "1.4", "\n");
    rec(&t, "", "END OF ANTENNA", "\n");
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_TRONQUE);
    st_atx_liberer(&l);
    free(t.s);

    /* Vide, et pointeur nul. */
    VERIFIE(st_atx_lire(nullptr, 0, &l) == ST_ATX_OK && l.n == 0);
    VERIFIE(st_atx_verifier(nullptr, 0, &l) == ST_ATX_PAS_ANTEX);
    st_atx_liberer(&l);
    /* Taille au-delà de la borne : refusée sans lecture. */
    VERIFIE(st_atx_lire((const uint8_t *)"", ST_ATX_MAX_OCTETS + 1, &l) == ST_ATX_TROP_GROS);
    VERIFIE(st_atx_verifier((const uint8_t *)"", ST_ATX_MAX_OCTETS + 1, &l) == ST_ATX_TROP_GROS);
    st_atx_liberer(&l);
}

/* Nombres de la ligne NORTH / EAST / UP retenue : erreurs comme Python, écarts stricts. */
static void essai_nombres(void)
{
    static const struct {
        const char *neu;
        st_atx_err e;
    } cas[] = {
        {"      1.10     -2.20     33.30", ST_ATX_OK},
        {"  +1.   .5e1   -3E-2", ST_ATX_OK},
        {"      1.10     -2.20", ST_ATX_NOMBRE},
        {"      1.10     -2.20  3  4", ST_ATX_NOMBRE},
        {"      1.10     -2.20     3x", ST_ATX_NOMBRE},
        {"      1.10     -2.20     1e", ST_ATX_NOMBRE},
        {"      1.10     -2.20     0x1p3", ST_ATX_NOMBRE},
        {"      1.10     -2.20     1__0", ST_ATX_NOMBRE},
        {"      1.10     -2.20     _1", ST_ATX_NOMBRE},
        {"      1.10     -2.20     .", ST_ATX_NOMBRE},
        {"      1.10     -2.20     inf", ST_ATX_NOMBRE_STRICT},
        {"      1.10     -2.20     -NaN", ST_ATX_NOMBRE_STRICT},
        {"      1.10     -2.20     1_0", ST_ATX_NOMBRE_STRICT},
        {"      1.10     -2.20     1e999", ST_ATX_NOMBRE_STRICT},
        {"      1.10     -2.20     1e-999", ST_ATX_OK},
    };
    for (size_t i = 0; i < sizeof cas / sizeof cas[0]; i++) {
        tampon t = {0};
        entete(&t, "1.4", "\n");
        antenne(&t, "ESSAI           NONE", "", cas[i].neu, "\n");
        st_atx_liste l;
        st_atx_err e = st_atx_lire((const uint8_t *)t.s, t.n, &l);
        VERIFIE(e == cas[i].e);
        if (e != ST_ATX_OK) VERIFIE(l.ligne_err == 9);
        st_atx_liberer(&l);
        free(t.s);
    }
    /* Ligne illisible d'une antenne écartée : jamais lue (Python ne la lit pas non plus). */
    tampon t = {0};
    entete(&t, "1.4", "\n");
    antenne(&t, "ESSAI           NONE", "123", "  x y", "\n");
    antenne(&t, "BLOCK IIA", "", "  x y", "\n");
    antenne(&t, "ESSAI           NONE", "", "  1 2 3", "\n");
    antenne(&t, "ESSAI           NONE", "", "  x y", "\n"); /* G01 déjà lu pour ce nom */
    st_atx_liste l;
    VERIFIE(st_atx_lire((const uint8_t *)t.s, t.n, &l) == ST_ATX_OK && l.n == 1);
    st_atx_liberer(&l);
    free(t.s);
    /* Arrondi à 2 décimales comme round(x, 2) de Python. */
    VERIFIE(st_atx_arrondi2(0.125) == 0.12);
    VERIFIE(st_atx_arrondi2(0.375) == 0.38);
    VERIFIE(st_atx_arrondi2(2.675) == 2.67); /* 2.67499999… en binaire */
    VERIFIE(st_atx_arrondi2(-1.005) == -1.0);
    VERIFIE(st_atx_arrondi2(48.82) == 48.82);
    VERIFIE(signbit(st_atx_arrondi2(-0.001)) && st_atx_arrondi2(-0.001) == 0.0);
    VERIFIE(st_atx_arrondi2(1e300) == 1e300);
}

/* Découpe des lignes et des blancs : comme splitlines() et strip() de Python. */
static void essai_lignes(void)
{
    /* \v, \f, \x1c, \x1d, \x1e coupent la ligne : l'étiquette TYPE n'est plus en colonne 61. */
    const char *coupe[] = {"\v", "\f", "\x1c", "\x1d", "\x1e"};
    for (size_t i = 0; i < 5; i++) {
        tampon t = {0};
        entete(&t, "1.4", "\n");
        rec(&t, "", "START OF ANTENNA", "\n");
        char b[200];
        snprintf(b, sizeof b, "COUPE%s           NONE", coupe[i]);
        rec(&t, b, "TYPE / SERIAL NO", "\n");
        rec(&t, "   G01", "START OF FREQUENCY", "\n");
        rec(&t, "  1 2 3", "NORTH / EAST / UP", "\n");
        rec(&t, "", "END OF ANTENNA", "\n");
        st_atx_liste l;
        VERIFIE(st_atx_lire((const uint8_t *)t.s, t.n, &l) == ST_ATX_OK && l.n == 0);
        st_atx_liberer(&l);
        free(t.s);
    }
    /* \t et \x1f : blancs (étiquette nettoyée, nom raccourci à droite) ; \r seul : fin de ligne. */
    tampon t = {0};
    entete(&t, "1.4", "\r");
    ajoute(&t, "\t", 1);
    rec(&t, "", "START OF ANTENNA \x1f", "\r");
    rec(&t, "BLANCS\t\x1f", "TYPE / SERIAL NO", "\r");
    rec(&t, "   G01", "START OF FREQUENCY", "\r");
    rec(&t, " 1\t2\x1f" "3", "NORTH / EAST / UP", "\r");
    rec(&t, "", "END OF ANTENNA", "\r");
    st_atx_liste l;
    st_atx_err v;
    st_atx_err e0 = lit(&t, &l, &v);
    if (e0 || v) fprintf(stderr, "DBG %d %d %zu\n", e0, v, l.ligne_err);
    VERIFIE(e0 == ST_ATX_OK && v == ST_ATX_OK);
    VERIFIE(l.n == 1 && strcmp(l.a[0].nom, "BLANCS") == 0 && l.a[0].neu[1] == 2.0);
    st_atx_liberer(&l);
    free(t.s);
    /* Octets hors ASCII et NUL dans le nom : écarté (écart voulu, compté), sans planter. */
    t = (tampon){0};
    entete(&t, "1.4", "\n");
    rec(&t, "", "START OF ANTENNA", "\n");
    ajoute(&t, "ANT\xc3\xa9\0X", 7);
    rec(&t, "", "TYPE / SERIAL NO", "\n"); /* colonne 61 décalée : 7 + 60 */
    rec(&t, "", "END OF ANTENNA", "\n");
    rec(&t, "", "START OF ANTENNA", "\n");
    char nom[61];
    memset(nom, ' ', 60);
    memcpy(nom, "ANT\xc3\xa9", 5);
    nom[60] = '\0';
    ajoute(&t, nom, 60);
    ajoute(&t, "TYPE / SERIAL NO\n", 17);
    rec(&t, "   G01", "START OF FREQUENCY", "\n");
    rec(&t, " 1 2 3", "NORTH / EAST / UP", "\n");
    rec(&t, "", "END OF ANTENNA", "\n");
    antenne(&t, "BONNE           NONE", "", " 1 2 3", "\n");
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && v == ST_ATX_OK);
    VERIFIE(l.n == 1 && l.n_illisibles == 2 && strcmp(l.a[0].nom, "BONNE           NONE") == 0);
    st_atx_liberer(&l);
    free(t.s);
    /* Nom fait de blancs : vide pour Python, jamais gardé. */
    t = (tampon){0};
    entete(&t, "1.4", "\n");
    antenne(&t, "", "", " 1 2 3", "\n");
    VERIFIE(lit(&t, &l, &v) == ST_ATX_OK && l.n == 0 && v == ST_ATX_VIDE);
    st_atx_liberer(&l);
    free(t.s);
}

/* État de Python : END OF ANTENNA remet `typ` à None mais garde `freq`. */
static void essai_etat(void)
{
    tampon t = {0};
    entete(&t, "1.4", "\n");
    rec(&t, "", "START OF ANTENNA", "\n");
    rec(&t, "   G01", "START OF FREQUENCY", "\n");
    rec(&t, "", "END OF ANTENNA", "\n");
    rec(&t, "ORPHELINE       NONE", "TYPE / SERIAL NO", "\n"); /* hors antenne : lue quand même */
    rec(&t, "  4 5 6", "NORTH / EAST / UP", "\n");
    st_atx_liste l;
    VERIFIE(st_atx_lire((const uint8_t *)t.s, t.n, &l) == ST_ATX_OK);
    VERIFIE(l.n == 1 && l.a[0].g01 && l.a[0].neu[2] == 6.0);
    st_atx_liberer(&l);
    free(t.s);
}

/* Édition « igs20_2447 » : dans l'en-tête ou une adresse. */
static void essai_edition(void)
{
    char ed[ST_ATX_EDITION + 1];
    const char *s = "https://files.igs.org/pub/station/general/igs20_2447.atx";
    VERIFIE(st_atx_edition(s, strlen(s), ed) && strcmp(ed, "igs20_2447") == 0);
    s = "igs14_2196.atx";
    VERIFIE(st_atx_edition(s, strlen(s), ed) && strcmp(ed, "igs14_2196") == 0);
    s = "1igs20_2447 igs20_24 igs20_244789 igs20_2447a 9igs20_1 igs20.atx";
    VERIFIE(!st_atx_edition(s, strlen(s), ed));
    s = "abcdefghi20_2447 / igs20_12345";
    VERIFIE(st_atx_edition(s, strlen(s), ed) && strcmp(ed, "igs20_12345") == 0);
    VERIFIE(!st_atx_edition("", 0, ed));
    s = "ig20_";
    VERIFIE(!st_atx_edition(s, strlen(s), ed));
}

/* Borne du nombre d'antennes. */
static void essai_borne(void)
{
    tampon t = {0};
    entete(&t, "1.4", "\n");
    char nom[32];
    for (int i = 0; i <= ST_ATX_MAX_ANTENNES; i++) {
        snprintf(nom, sizeof nom, "N%06d", i);
        rec(&t, nom, "TYPE / SERIAL NO", "\n");
    }
    st_atx_liste l;
    VERIFIE(st_atx_lire((const uint8_t *)t.s, t.n, &l) == ST_ATX_TROP_DANTENNES);
    st_atx_liberer(&l);
    /* Exactement la borne : accepté. */
    t.n -= 60 + strlen("TYPE / SERIAL NO") + 1;
    t.s[t.n] = '\0';
    VERIFIE(st_atx_lire((const uint8_t *)t.s, t.n, &l) == ST_ATX_OK && l.n == ST_ATX_MAX_ANTENNES);
    VERIFIE(l.n_sans_g01 == ST_ATX_MAX_ANTENNES);
    st_atx_liberer(&l);
    free(t.s);
    for (int e = ST_ATX_OK; e <= ST_ATX_VIDE; e++) VERIFIE(st_atx_message((st_atx_err)e)[0] != '\0');
}

int main(void)
{
    const char *fins[] = {"\n", "\r\n", "\r"};
    for (size_t i = 0; i < 3; i++) {
        essai_type("1.4", fins[i]);
        essai_type("2.0", fins[i]);
    }
    essai_refus();
    essai_nombres();
    essai_lignes();
    essai_etat();
    essai_edition();
    essai_borne();
    printf("st_antex : %d vérifications, %d échec(s)\n", essais, echecs);
    return echecs ? 1 : 0;
}
