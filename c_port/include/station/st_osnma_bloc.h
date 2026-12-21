/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Blocage OSNMA en option (propre au C, sans équivalent Rust ; désactivé par défaut).
 *
 * RÈGLE ABSOLUE : aucune commande n'est jamais envoyée au récepteur. Le blocage n'agit que sur la
 * COPIE des données que la Station transmet (vers le hub, vers un caster) ou sert (caster local) : les
 * observations Galileo d'un satellite « à écarter » sont ôtées des messages RTCM MSM de cette copie.
 * Les enregistrements (fichiers, RINEX) ne sont jamais touchés : on garde ce que le récepteur a dit.
 *
 * Quand un satellite est à écarter (réglage `bloquer` et `actif` ; l'état OSNMA du récepteur est frais) :
 *  - le récepteur le met dans le masque « refusé » (usurpation) : écarté tout de suite ;
 *  - ou le récepteur a OSNMA en service (état « en_service ») et le satellite n'est pas dans son masque
 *    « authentifié » depuis plus de `delai_s` : écarté.
 * Il est repris dès que la condition cesse (après ST_OSNMA_GATE_HOLD_MS, pour ne pas clignoter).
 * Dans tous les autres cas (récepteur sans OSNMA, bloc plus vieux que 30 s, OSNMA en initialisation,
 * en échec ou désactivé dans le récepteur) RIEN n'est écarté : sans information sûre, on ne coupe pas
 * plus que nécessaire (l'alerte reste le garde-fou).
 *
 * Message traité : les MSM1 à MSM7 Galileo (1091 à 1097) ; tout le reste passe tel quel, octet pour
 * octet. Un MSM Galileo sans satellite écarté passe tel quel aussi. Un MSM dont tous les satellites
 * sont écartés est supprimé (le drapeau « message multiple » du message précédent n'est alors pas
 * corrigé : voir docs/guides/osnma.md). Un MSM Galileo illisible n'est supprimé que si un satellite
 * est écarté. */
#ifndef ST_OSNMA_BLOC_H
#define ST_OSNMA_BLOC_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_osnma.h"

#define ST_OSNMA_GATE_HOLD_MS 10000     /* reprise : condition cessée depuis au moins 10 s */
#define ST_OSNMA_GATE_FORGET_MS 120000  /* satellite revu après ce silence : mesure de non-authentification refaite */

/* État de blocage d'une chaîne (un par chaîne, tenu par le fil des sorties). */
typedef struct {
    int64_t unauth_since[64]; /* depuis quand le satellite E(i+1) est vu non authentifié (0 : non) */
    int64_t last_seen[64];
    int64_t clear_since[64];  /* depuis quand la condition d'écart a cessé (0 : elle dure) */
    uint64_t blocked;         /* bit i : E(i+1) écarté en ce moment */
    uint64_t ev_on, ev_off;   /* changements à journaliser (pris par st_osnma_gate_events) */
    uint64_t dropped_msgs, rewritten_msgs, dropped_sats; /* compteurs depuis le démarrage */
} st_osnma_gate;

/* Résultat de st_osnma_gate_frame. */
enum { ST_GATE_PASS = 0, ST_GATE_REWRITTEN = 1, ST_GATE_DROPPED = 2, ST_GATE_NOMEM = -1 };

/* Trame RTCM `f` (n octets, préambule compris) de la copie sortante. PASS : à envoyer telle quelle
 * (aucune allocation). REWRITTEN : *out (possédé, free) et *outn, la même trame sans les satellites
 * écartés, CRC recalculé. DROPPED : rien à envoyer. */
[[nodiscard]] int st_osnma_gate_frame(st_osnma_gate *g, const uint8_t *f, size_t n, const st_osnma_view *v,
                                      const st_osnma_settings *s, int64_t now_ms, uint8_t **out, size_t *outn);

/* Masque (bit i : E(i+1)) des satellites à écarter parmi `present`, et mise à jour de g (suivi,
 * `blocked`, événements). Fonction pure du suivi et des arguments ; `v` peut être nullptr. */
uint64_t st_osnma_gate_decide(st_osnma_gate *g, uint64_t present, const st_osnma_view *v, const st_osnma_settings *s,
                              int64_t now_ms);

/* Réglage éteint : lève tous les blocages (événements « levée » notés). */
void st_osnma_gate_release_all(st_osnma_gate *g);

/* Changements depuis le dernier appel (masques de satellites) ; remis à zéro. */
void st_osnma_gate_events(st_osnma_gate *g, uint64_t *on, uint64_t *off);

/* Texte « E03 E17 » des satellites d'un masque dans buf (cap octets, terminé par 0). */
void st_osnma_sats_text(uint64_t mask, char *buf, size_t cap);

#endif
