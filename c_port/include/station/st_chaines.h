/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Moteur des chaînes de la Station sur libevent 2.1 (lot A, tranche 2) : port de
 *   - lib.rs : `start` / `start_pipeline` (entrées, sorties, `route`), registre `raw_tx` des trames
 *     brutes du récepteur actif, `InputCtl` (pause et reprise d'une entrée) ;
 *   - input.rs : entrées série (lecture seule), TCP, rejeu de fichier, relais NTRIP, secours par
 *     une autre chaîne ; conversion UBX/SBF en RTCM 3 (`Sink`), reprise de 2 s à 30 s, état
 *     `absent` d'un récepteur série débranché ;
 *   - output.rs : source NTRIP (document 7, recul de backoff.rs), serveur TCP, sortie série,
 *     fichiers horaires et leur purge, sortie RINEX (tâche st_rinex_task) ;
 *   - localcaster.rs : caster NTRIP local ;
 *   - le lancement, par chaîne, de `sigqual::run` (tâche st_sigqual_task sur `raw_tx`).
 * L'état des chaînes est celui de l'état partagé (st_shared), mis à jour en place. */
#ifndef ST_CHAINES_H
#define ST_CHAINES_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "station/st_config.h"
#include "station/st_place.h"
#include "station/st_shared.h"

typedef struct st_chaines st_chaines;
sj *st_chaines_recording_days(void *arg);

/* Âge maximal des données d'une sortie réseau (source NTRIP, serveur TCP, caster local ; propre au
 * C, constat N1) : une trame qui a attendu plus longtemps dans la Station est écartée, et une
 * connexion qui reste en retard pendant cette durée est coupée puis reprise. 10 s par défaut : au-delà,
 * des corrections RTK ne servent plus guère à un rover (beaucoup abandonnent la solution fixe entre
 * 10 et 30 s d'âge), et un à-coup du réseau de quelques secondes passe sans rien écarter. Réglable de
 * 2 s à 10 min (réglage `age_max_s` de vigie.json). La même limite vaut pour une sortie série, dont
 * les trames trop vieilles sont écartées sans jamais refermer le port ni couper une trame. */
#define ST_CHAINES_MAX_AGE_MS 10000u
#define ST_CHAINES_MAX_AGE_MIN_MS 2000u
#define ST_CHAINES_MAX_AGE_MAX_MS 600000u

typedef struct {
    bool sigqual;     /* lancer `sigqual::run` par chaîne (comme `run` de lib.rs) */
    const char *rclone; /* sorties RINEX : nullptr = STATION_RCLONE, sinon « rclone » */
    /* âge maximal (ms), relu à chaque contrôle (un changement de réglage vaut tout de suite) ;
     * nullptr, ou valeur hors bornes : ST_CHAINES_MAX_AGE_MS */
    uint64_t (*max_age_ms)(void *arg);
    void *max_age_arg;
    /* place des enregistrements (st_place.h), relue à chaque passage ; nullptr : réglages d'origine */
    st_place_reglage (*place)(void *arg);
    void *place_arg;
} st_chaines_opts;

/* Vrai si `ms` est un âge maximal accepté (ST_CHAINES_MAX_AGE_MIN_MS à ST_CHAINES_MAX_AGE_MAX_MS). */
bool st_chaines_max_age_ok(uint64_t ms);

/* `start(edition, cfg, base)` pour les chaînes : configuration et état partagé empruntés. */
[[nodiscard]] st_chaines *st_chaines_start(struct event_base *base, const st_config *cfg, const char *dir,
                                           st_shared *shared, const st_chaines_opts *o);
/* Arrêt : connexions fermées, tâches RINEX fermées puis attendues (dans la boucle). */
void st_chaines_stop(st_chaines *c);
/* Vrai quand toutes les tâches de fond (RINEX) ont fini après st_chaines_stop. */
bool st_chaines_finished(const st_chaines *c);
/* Faux : un disque d'enregistrement ne répond plus, son fil est encore là et rien n'est libéré. Le programme doit alors
 * sortir sans rien libérer d'autre (_exit). */
bool st_chaines_free(st_chaines *c);

/* `InputCtl::find(pipeline, idx)` puis `pause` / `resume` / `paused`. Faux si inconnue. */
bool st_chaines_input_pause(st_chaines *c, const char *pipeline, size_t idx);
bool st_chaines_input_resume(st_chaines *c, const char *pipeline, size_t idx);
/* Propre au C : enregistrement (RINEX ou RTCM brut) arrêté ou repris selon `enabled` de la configuration
 * empruntée, que l'appelant vient de changer. Rien d'autre n'est relancé. À l'arrêt, le fichier en cours est
 * publié ; à la reprise, la période déjà commencée se poursuit dans une nouvelle partie. Faux si inconnu. */
bool st_chaines_recording_apply(st_chaines *c, const char *pipeline, size_t idx);
/* Propre au C : sources NTRIP en attente relancées tout de suite (attente remise à zéro) ;
 * rend leur nombre. */
size_t st_chaines_reconnect_now(st_chaines *c);
/* Propre au C : sorties RINEX avec envoi, passe de reprise (renvoi des périodes en échec) lancée
 * tout de suite ; rend leur nombre. */
size_t st_chaines_push_retry_now(st_chaines *c);
bool st_chaines_input_paused(st_chaines *c, const char *pipeline, size_t idx, bool *paused);

/* Propre au C (page Vigie « État › Liaisons », rovers connectés) : chaque rover servi en ce moment
 * par un caster local (réponse 200 partie), remis à `fn` sur la boucle. Tout est emprunté, valable
 * le temps de l'appel. `gga` : dernière phrase GGA reçue du rover (nullptr : aucune), en mémoire
 * seulement. Rend le nombre de rovers. */
typedef struct st_chaines_rover {
    const char *pipeline, *mountpoint, *peer;
    int64_t since_ms;
    const char *gga;
    size_t gga_n;
    int64_t gga_ms;
    bool wrote_obs; /* au moins une observation écrite sur cette connexion */
    uint64_t obs_age_ms;
} st_chaines_rover;
typedef void (*st_chaines_rover_fn)(void *arg, const st_chaines_rover *r);
size_t st_chaines_rovers(st_chaines *c, st_chaines_rover_fn fn, void *arg);

/* `raw_tx(chain).subscribe()` : trames brutes du récepteur actif de la chaîne (même file bornée
 * de 512 trames ; trames perdues par retard sautées, comme `RecvError::Lagged => continue`),
 * remises une à une sur la boucle. L'abonnement vit jusqu'à st_chaines_stop. Faux si mémoire
 * épuisée. */
typedef void (*st_chaines_raw_fn)(void *arg, const uint8_t *raw, size_t n);
[[nodiscard]] bool st_chaines_raw_watch(st_chaines *c, const char *chain, st_chaines_raw_fn fn, void *arg);


#endif
