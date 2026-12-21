/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Récepteurs expérimentaux (propre au C, absent du Rust ; REGLES.md § 7) : Quectel LG290P,
 * Septentrio mosaic-G5 P3H et P6. Reconnaissance seulement, à partir de ce que la Station lit déjà :
 * le nom du port série (/dev/serial/by-id) et le type de récepteur annoncé dans le message RTCM 1033.
 * Aucune commande n'est envoyée au récepteur : ses mesures sont lues par le chemin RTCM 3 existant
 * (MSM 1071 à 1137). N'agit que si le réglage `recepteurs_experimentaux` (vigie.json, faux par
 * défaut) est activé. Voir docs/station/recepteurs-experimentaux.md. */
#ifndef ST_RX_EXP_H
#define ST_RX_EXP_H

typedef enum {
    ST_RXE_AUCUN = 0,
    ST_RXE_QUECTEL_LG290P, /* module GNSS Quectel LG290P */
    ST_RXE_SEPT_G5_P3H,    /* Septentrio mosaic-G5 P3H (cap à deux antennes) */
    ST_RXE_SEPT_G5_P6,     /* Septentrio mosaic-G5 P6 */
} st_rx_exp;

/* D'où vient la reconnaissance. */
typedef enum { ST_RXE_SRC_AUCUNE = 0, ST_RXE_SRC_PORT, ST_RXE_SRC_1033 } st_rx_exp_src;

/* Reconnaît un récepteur expérimental. `port` : nom du port série (chemin by-id ou seulement son
 * dernier élément), nullptr si aucun ; `annonce` : type de récepteur du message 1033, nullptr ou ""
 * si rien reçu. Le message 1033 l'emporte sur le nom du port. Lecture bornée (512 octets par
 * texte), sans allocation. */
st_rx_exp st_rx_exp_reconnaitre(const char *port, const char *annonce, st_rx_exp_src *src);

/* Nom lisible (« Quectel LG290P », « Septentrio mosaic-G5 P6 »…) ; nullptr pour ST_RXE_AUCUN. */
const char *st_rx_exp_nom(st_rx_exp r);
/* Clé stable pour l'API (« quectel_lg290p ») ; nullptr pour ST_RXE_AUCUN. */
const char *st_rx_exp_cle(st_rx_exp r);
/* « port » ou « 1033 » ; nullptr pour ST_RXE_SRC_AUCUNE. */
const char *st_rx_exp_src_nom(st_rx_exp_src s);

#endif
