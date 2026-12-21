/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Lecture des noms d'antennes de récepteur d'un fichier ANTEX (igs20.atx de l'IGS), en ANTEX 1.4
 * et 2.0, pour la liste de la page « Position et antenne » de la Station C. Propre au C : pas
 * d'oracle Rust ; la référence est tools/antennes_igs.py (mêmes noms retenus, mêmes antennes
 * individuelles et de satellite écartées), voir c_port/station-antennes/README.md.
 *
 * Deux étages :
 *   - st_atx_lire : extraction, ligne à ligne, exactement comme `antennes()` de
 *     tools/antennes_igs.py (étiquette des colonnes 61 et suivantes, nom aux colonnes 1 à 20,
 *     numéro de série aux colonnes 21 à 40, décalage G01 nord/est/haut aux colonnes 1 à 30), avec
 *     trois écarts voulus, plus stricts, comptés à part : nom hors ASCII imprimable écarté, nombre
 *     non décimal (inf, nan, « _ », hexadécimal) ou infini refusé, au plus ST_ATX_MAX_ANTENNES noms ;
 *   - st_atx_verifier : contrôle du format (en-tête « ANTEX VERSION / SYST » en première ligne,
 *     version 1.x ou 2.x, « END OF HEADER », antennes ouvertes et fermées, au moins une antenne
 *     retenue) : un fichier tronqué ou qui n'est pas un ANTEX est refusé.
 *
 * Entrée extérieure (fichier téléchargé) : bornée (ST_ATX_MAX_OCTETS), lue sans copie, octets
 * quelconques acceptés (NUL compris), aucune allocation proportionnelle à une ligne. */
#ifndef ST_ANTEX_H
#define ST_ANTEX_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"

/* Taille maximale lue : igs20.atx fait environ 20 Mio en 2026 et grossit. */
#define ST_ATX_MAX_OCTETS ((size_t)64 * 1024 * 1024)
/* Noms d'antennes génériques gardés, au plus (igs20.atx : environ 500). */
#define ST_ATX_MAX_ANTENNES 20000
/* Nom : type et radôme, 20 colonnes de l'ANTEX. */
#define ST_ATX_NOM 20
/* Édition lue dans l'en-tête ou l'adresse (« igs20_2447 »). */
#define ST_ATX_EDITION 31

typedef struct {
    char nom[ST_ATX_NOM + 1]; /* colonnes 1 à 20, espaces de fin retirés */
    bool g01;                 /* décalage G01 lu */
    double neu[3];            /* décalage G01 (mm) : nord, est, haut, tels que lus */
} st_atx_antenne;

typedef enum {
    ST_ATX_OK = 0,
    ST_ATX_MEMOIRE,       /* mémoire épuisée */
    ST_ATX_TROP_GROS,     /* plus de ST_ATX_MAX_OCTETS octets */
    ST_ATX_NOMBRE,        /* ligne NORTH / EAST / UP retenue illisible (tools/antennes_igs.py échoue) */
    ST_ATX_NOMBRE_STRICT, /* nombre lisible par Python (inf, nan, « _ ») mais refusé ici */
    ST_ATX_TROP_DANTENNES, /* plus de ST_ATX_MAX_ANTENNES noms */
    /* st_atx_verifier */
    ST_ATX_PAS_ANTEX,     /* première ligne sans « ANTEX VERSION / SYST » */
    ST_ATX_VERSION,       /* version ni 1.x ni 2.x */
    ST_ATX_SANS_ENTETE,   /* pas de « END OF HEADER » */
    ST_ATX_TRONQUE,       /* antenne ouverte et jamais fermée, ou fermée sans être ouverte */
    ST_ATX_VIDE,          /* aucune antenne de récepteur retenue */
} st_atx_err;

typedef struct {
    st_atx_antenne *a; /* triées par nom (octets), sans doublon : la première rencontrée */
    size_t n;
    /* Comptes (lignes « TYPE / SERIAL NO ») */
    size_t n_individuelles; /* avec un numéro de série (calibration individuelle) */
    size_t n_satellites;    /* BLOCK, GLONASS, BEIDOU, GALILEO, QZSS, IRNSS */
    size_t n_illisibles;    /* nom hors ASCII imprimable (écart voulu) */
    size_t n_sans_g01;      /* génériques gardés sans décalage G01 */
    /* st_atx_verifier */
    char version[9];        /* colonnes 1 à 8 de « ANTEX VERSION / SYST », sans espaces (« 1.4 ») */
    int version_majeure;
    char edition[ST_ATX_EDITION + 1]; /* « igs20_2447 » si l'en-tête le nomme, sinon vide */
    size_t ligne_err;       /* ligne (à partir de 1) de l'erreur, 0 si sans objet */
} st_atx_liste;

/* Extraction (voir plus haut). *out est remis à zéro ; à libérer par st_atx_liberer, même en cas
 * d'erreur. */
[[nodiscard]] st_atx_err st_atx_lire(const uint8_t *p, size_t n, st_atx_liste *out);
/* Contrôle du format (fichier entier, après st_atx_lire réussi) ; remplit version et edition. */
[[nodiscard]] st_atx_err st_atx_verifier(const uint8_t *p, size_t n, st_atx_liste *l);
void st_atx_liberer(st_atx_liste *l);
/* Texte français de l'erreur (statique). */
const char *st_atx_message(st_atx_err e);
/* Cherche une édition « igs20_2447 » (lettres, deux chiffres, « _ », 3 à 5 chiffres, entre deux
 * séparateurs) dans p[0..n) ; vrai et ed (ST_ATX_EDITION + 1 octets) si trouvée. */
bool st_atx_edition(const char *p, size_t n, char *ed);
/* Décalage arrondi à 2 décimales comme `round(x, 2)` de Python (correctement arrondi). */
double st_atx_arrondi2(double x);

#endif
