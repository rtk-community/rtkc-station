/*
 * gnss-codec (port C11) : types et codes de retour communs.
 *
 * Conventions de toute la bibliothèque :
 *  - une fonction qui rend un `int` rend GC_OK (0) pour un résultat (Rust `Some`/`Ok`),
 *    GC_NONE (1) pour l'absence de résultat (Rust `None`), et un code négatif pour une erreur
 *    d'usage propre au C (pointeur NULL, tampon trop petit, mémoire épuisée) ou une erreur du
 *    domaine (Rust `Err`, détaillée dans une structure d'erreur propre au module) ;
 *  - aucune fonction n'écrit hors des tampons fournis : un tampon trop petit rend GC_ERR_BUF et
 *    la longueur nécessaire est rendue dans `*out_len` quand ce pointeur est fourni ;
 *  - une sortie n'est significative que si le code rendu est GC_OK.
 */
#ifndef GC_COMMON_H
#define GC_COMMON_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"

#define GC_OK 0
/* Rust `None` : pas de résultat (entrée non reconnue, tronquée…). */
#define GC_NONE 1
/* Pointeur NULL là où une valeur est exigée. */
#define GC_ERR_NULL (-1)
/* Tampon de sortie trop petit (rien n'est écrit au-delà de sa capacité). */
#define GC_ERR_BUF (-2)
/* Allocation impossible. */
#define GC_ERR_NOMEM (-3)
/* Argument hors domaine propre au C (valeur d'énumération inconnue…). */
#define GC_ERR_ARG (-4)
/* Erreur du domaine (Rust `Err(..)`), détaillée dans la structure d'erreur du module. */
#define GC_ERR_DOMAIN (-5)

/* Constellations, dans l'ordre de déclaration Rust (`msm::Constellation`, dont l'ordre `Ord`
 * dérive). GC_CONST_NONE représente `Option::<Constellation>::None`. */
typedef enum {
    GC_CONST_NONE = -1,
    GC_GPS = 0,
    GC_GLONASS = 1,
    GC_GALILEO = 2,
    GC_SBAS = 3,
    GC_QZSS = 4,
    GC_BEIDOU = 5,
    GC_NAVIC = 6
} gc_constellation;

#define GC_N_CONSTELLATIONS 7

/* Vrai pour GC_GPS..GC_NAVIC. */
bool gc_constellation_valid(int c);

/* Signal au sens RINEX 3 (`sat::Signal`) : bande (chiffre) et attribut (caractère Unicode,
 * point de code). */
typedef struct {
    uint8_t band;
    uint32_t attr;
} gc_signal;

/* Libellé court d'un code de retour (pour les journaux). */
const char *gc_strerror(int code);

#endif
