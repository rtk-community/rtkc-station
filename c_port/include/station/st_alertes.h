/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* File des alertes envoyées : ce qui reste à dire à chaque canal, sans réseau ni horloge propre
 * (l'heure monotone est donnée, en ms, jamais 0). Propre au C.
 *
 * Écart voulu avec le Rust (notify.rs), qui jette une note tombée dans le silence, perd celle dont
 * l'envoi échoue et oublie tout à l'arrêt. Ici, pour chaque alerte (clé) et chaque canal :
 *  - une note en attente au plus, la dernière : le dernier message reçu dit l'état réel ;
 *  - le silence (`quiet_s`) retarde, il ne supprime pas ; une aggravation part tout de suite ;
 *  - une panne finie pendant son silence ne part pas ; une panne finie avant d'avoir pu partir (canal en
 *    échec) est dite par son « résolu » ;
 *  - une alerte annoncée est suivie jusqu'à sa fin, même quand son niveau redescend sous `min_level` ;
 *  - un envoi en échec est refait après 10 s, puis une attente doublée jusqu'à 5 min, sur les seuls
 *    canaux en échec ;
 *  - l'état passe un redémarrage : ce qui attendait part, une panne encore là n'est pas redite, une panne
 *    disparue est dite résolue.
 * La décision du Rust (st_notify_admit) reste comparée au corpus de l'oracle ; elle ne sert plus aux envois. */
#ifndef ST_ALERTES_H
#define ST_ALERTES_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_notify.h"

#define ST_AL_CANAUX 4u /* ntfy, webhook, courriel, telegram (ordre des envois) */
#define ST_AL_MAX 100u  /* alertes suivies ou en attente */
#define ST_AL_ATTENTE_MIN_MS 10000u
#define ST_AL_ATTENTE_MAX_MS 300000u
/* Alerte d'avant le redémarrage : temps laissé à la surveillance pour la constater à nouveau. */
#define ST_AL_REPRISE_MS 180000u
/* Au-delà, le message dit quand l'alerte a été constatée. */
#define ST_AL_TARD_MS 60000u

typedef struct st_alertes st_alertes;

/* Un envoi à faire : la même note vers un ou plusieurs canaux. Les textes sont possédés. */
typedef struct {
    char *event, *key, *level, *message, *at_utc;
    unsigned canaux; /* un bit par canal */
    bool premier;    /* premier essai sur l'un d'eux */
    bool tard;       /* constatée il y a plus de ST_AL_TARD_MS, ou avant le redémarrage */
    void *entree;    /* interne */
} st_al_envoi;
void st_al_envoi_free(st_al_envoi *e);

/* cfg emprunté (gardé par l'appelant). */
[[nodiscard]] st_alertes *st_al_new(const st_notify_config *cfg);
void st_al_free(st_alertes *a);
/* Une note. `suivie` : alerte qui a une fin (raised, changed, resolved). Faux si mémoire épuisée ou si la
 * file est pleine de notes plus graves ; *perdue : une note en attente a dû céder sa place. */
[[nodiscard]] bool st_al_note(st_alertes *a, const st_note *n, bool suivie, uint64_t now, bool *perdue);
/* L'envoi à faire maintenant ; faux s'il n'y en a pas, *reveil : quand rappeler (0 : rien n'attend). */
bool st_al_choisir(st_alertes *a, uint64_t now, st_al_envoi *e, uint64_t *reveil);
/* Fin d'un envoi : `rates`, les canaux en échec. */
void st_al_resultat(st_alertes *a, st_al_envoi *e, unsigned rates, uint64_t now);
/* Canaux réglés (un bit par canal). */
unsigned st_al_canaux(const st_alertes *a);
/* Un envoi d'essai a réussi sur ces canaux : ce qui les attend part sans attendre la fin du délai. */
void st_al_retabli(st_alertes *a, unsigned canaux);
/* Un canal autre que ceux-ci est en échec. */
bool st_al_autre_en_echec(const st_alertes *a, unsigned canaux);
/* Alertes en attente (tous canaux). */
size_t st_al_attente(const st_alertes *a);
/* La chaîne ne peut pas être jugée (récepteur débranché) : ses alertes d'avant le redémarrage restent. */
void st_al_inconnue(st_alertes *a, const char *chaine, uint64_t now);

/* État gardé d'un démarrage à l'autre. `st_al_a_garder` : vrai une fois après chaque changement. */
bool st_al_a_garder(st_alertes *a);
[[nodiscard]] bool st_al_ecrire(const st_alertes *a, ge_ds *out);
/* Faux (rien de repris) si le texte est illisible. */
bool st_al_lire(st_alertes *a, const char *s, size_t n, uint64_t now);

#endif
