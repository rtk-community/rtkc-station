/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Mouvement lent d'une base : la règle du protocole (docs/pride/protocole-surveillance.md), en fonctions
 * pures, les mêmes pour l'épreuve et pour la Station. Elles signalent ; elles ne déplacent rien. */
#ifndef ST_MOUVEMENT_H
#define ST_MOUVEMENT_H

#include <stddef.h>

#include "c_port/compat.h"

#define ST_MV_REFERENCE 14 /* jours retenus qui font la référence */
#define ST_MV_JOURS_MAX 30 /* plus grand D accepté */

/* Vitesse (m/an, ECEF) de la plaque du point `xyz` (ECEF, m), modèle ITRF2020 (Altamimi et al., 2023),
 * sans biais d'origine. La plaque vient de la seule position : boîtes d'intérieurs stables. Faux si le
 * point n'est dans aucune (près d'une limite, zone qui se déforme, océan) ou n'est pas plausible. */
[[nodiscard]] bool st_mv_vitesse_plaque(const double xyz[3], double v[3]);

/* Une journée calculée. */
typedef struct {
    long jour;          /* numéro de jour (MJD) */
    double itrf[3];     /* ECEF ITRF2020 à la date, bas de l'antenne (m) */
    double etrf[3];     /* ECEF ETRF2000, si `europe` */
    bool europe;        /* juger en ETRF2000 : le mouvement de la plaque y est déjà retiré */
    bool retenu;        /* faux : la journée ne compte pas */
} st_mv_jour;

/* Valeurs de docs/pride/seuils-surveillance.json ; mètres. */
typedef struct {
    unsigned jours;                 /* D */
    double relatif_m[2];            /* à plat, en hauteur : contre la référence */
    double diffusee_m[2];           /* contre la position diffusée */
} st_mv_seuils;

typedef struct {
    bool presente;
    long jour;          /* date de la position diffusée */
    double xyz[3];      /* dans le repère jugé : ETRF2000 en Europe, sinon ITRF2020 à `jour` */
} st_mv_diffusee;

typedef enum { ST_MV_PAS_ASSEZ, ST_MV_STABLE, ST_MV_MOUVEMENT, ST_MV_PLAQUE_INCONNUE } st_mv_etat;

typedef struct {
    st_mv_etat etat;
    unsigned retenus;               /* journées retenues depuis le dernier changement */
    bool contre_reference, contre_diffusee; /* lequel des deux écarts alerte */
    double reference_m[2];          /* écart récent - référence : à plat, en hauteur (signée) */
    double diffusee_m[2];           /* écart récent - position diffusée ; 0 si absente */
} st_mv_avis;

/* `j` : dans l'ordre des jours, strictement croissants (sinon ST_MV_PAS_ASSEZ). `change` : jour du dernier
 * changement d'antenne ou de récepteur (0 : aucun) ; les journées d'avant et de ce jour ne comptent pas.
 * Il faut ST_MV_REFERENCE + D journées retenues. */
[[nodiscard]] st_mv_avis st_mv_evaluer(const st_mv_jour *j, size_t n, const st_mv_seuils *s, const st_mv_diffusee *d, long change);
const char *st_mv_etat_code(st_mv_etat e); /* "pas_assez", "stable", "mouvement", "plaque_inconnue" */

#endif
