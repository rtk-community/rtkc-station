/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Attribut privé du fichier journalier. Il est publié avec le fichier,
 * sans changer un octet du RINEX. Si le volume n'accepte pas les attributs
 * étendus, l'enregistrement reste utilisable, sans promesse de couverture. */
#ifndef ST_RINEX_COMPTE_H
#define ST_RINEX_COMPTE_H

#include <stdint.h>
#include <sys/xattr.h>

#define ST_RINEX_COMPTE "user.rtkc.epochs.v1"
/* Posé sur les fichiers qui portent les mesures d'une base voisine, prise en secours : le calcul de la position
 * de notre base ne doit pas les prendre pour les siennes. */
#define ST_RINEX_VOISINE "user.rtkc.voisine"
typedef struct {
    uint64_t debut_utc, epoques, attendues;
    uint64_t taille, secondes, nanos;
} st_rinex_compte;

#endif
