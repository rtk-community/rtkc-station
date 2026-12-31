/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Un enregistrement (sortie `file` ou `rinex`) dans son propre fil, propre au C. Un disque peut ne plus répondre sans
 * rendre d'erreur (disque USB débranché, disque réseau perdu) : ce fil attend alors, seul. La diffusion, la page et les
 * enregistrements des autres disques continuent.
 *
 *   - Le fil a sa boucle libevent : la tâche RINEX (st_rinex_run.h) y tourne telle quelle, l'écriture RTCM aussi. Lui seul
 *     touche au disque.
 *   - Une file bornée le relie à la boucle principale : trames datées à leur réception, arrêts et reprises, dans l'ordre.
 *     Pleine : les trames sont perdues par époques entières, et comptées. Rien n'est perdu tant qu'elle suffit.
 *   - Il publie une copie de son état ; la boucle principale ne lit qu'elle.
 *
 * Place (st_place.h) : les trames attendent la première mesure. Si elle tarde (un autre disque retient le passage),
 * le fil mesure lui-même son disque avec st_place_peut : la réserve reste entière, et aucun jour ne s'efface tant que le
 * passage n'a pas fini. */
#ifndef ST_ENREG_H
#define ST_ENREG_H

#include "station/st_place.h"
#include "station/st_rinex_run.h"

#define ST_ENREG_OCTETS ((size_t)8 << 20)
#define ST_ENREG_TRAMES 65536u
#define ST_ENREG_MUET_MS 10000 /* sans signe de vie : le disque ne répond plus */
#define ST_ENREG_PLACE_MS 15000

struct event_base;
typedef struct st_enreg st_enreg;
typedef struct {
    const st_output *sortie;   /* lue tant que le fil vit : `enabled` excepté */
    const st_pipeline *chaine; /* id, station */
    size_t index;
    const char *label, *dir, *rclone; /* recopiés */
    st_place *place;                  /* vit plus longtemps que le fil */
    bool marche;                      /* faux : arrêté, seuls les tampons restés sont publiés */
    uint64_t tour;                    /* passage de la place à attendre avant la première trame ; 0 : le premier */
    struct event_base *boucle;        /* `change(arg)` y est appelé dès que l'état dit autre chose */
    void (*change)(void *arg);
    void *arg;
} st_enreg_opts;

typedef struct {
    const char *etat; /* littéral */
    char *erreur;     /* possédé */
    uint64_t octets, trames, perdues;
    uint64_t last_write_ms; /* dernière trame du fichier RTCM (horloge monotone), si trames > 0 */
    st_rinex_status rinex;  /* possédé (st_rinex_status_free) */
    const char *stopping;   /* littéral, st_rinex_task_stopping ; nullptr : rien à attendre */
    bool arrete;            /* le dernier arrêt demandé est pris en compte */
    bool boucle;            /* RINEX : st_rinex_task_retry_now sera suivi d'effet */
    bool observe;           /* une observation a été écrite, à `observe_ms` (horloge monotone) */
    uint64_t observe_ms;
    uint64_t jour_epoques, a_publier; /* st_rinex_task_open_day, st_rinex_task_a_publier */
    int64_t jour_debut;
} st_enreg_etat;
void st_enreg_etat_free(st_enreg_etat *x);

[[nodiscard]] st_enreg *st_enreg_new(const st_enreg_opts *o);
/* Boucle principale : jamais d'attente. `at_ms` : heure de réception (ms Unix). */
void st_enreg_trame(st_enreg *e, const uint8_t *p, size_t n, const st_station_rewrite *voisine, int64_t at_ms);
/* Arrêt, ou reprise : à sa place dans la file. Reprise : attend la fin du passage `tour` de la place. */
void st_enreg_marche(st_enreg *e, bool oui, uint64_t tour);
/* Passage de la place numéro `tour` fini ; `retard` : le suivant tarde, son résultat est trop vieux. */
void st_enreg_place(st_enreg *e, uint64_t tour, bool retard);
void st_enreg_reessayer(st_enreg *e);
/* Copie de l'état dans `x` (remis à zéro ou rempli par un appel précédent). */
void st_enreg_lire(st_enreg *e, st_enreg_etat *x);
bool st_enreg_muet(const st_enreg *e);
/* Dernier arrêt ou dernière reprise pris en compte, attendu `ms` au plus. */
void st_enreg_attendre(st_enreg *e, unsigned ms);
/* Fin du programme : la file est écrite, la période en cours reste dans son tampon (st_rinex_task_abandon). */
void st_enreg_finir(st_enreg *e);
bool st_enreg_fini(const st_enreg *e);
/* Après st_enreg_fini. */
void st_enreg_free(st_enreg *e);

#endif
