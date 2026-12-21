/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Boucles de fond de la Station sur libevent 2.1 (lot A, tranche 2) : port des tâches tokio
 * `sigqual::run` (qualité du signal, tic de 5 s), `fluxhist::run` (relevé des flux toutes les
 * 10 s, 24 h gardées ; vues `history` et `report`) et `etats::run` (liaison au hub inscrite dans
 * `journal-etats.jsonl` toutes les 10 s). Les corps des boucles sont les fonctions déjà portées
 * (tranche 1 : st_sigqual.h, st_fluxhist.h, st_etats.h) ; l'horloge est injectable. */
#ifndef ST_LOOPS_H
#define ST_LOOPS_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_fluxhist.h"
#include "station/st_json.h"
#include "station/st_sigqual.h"
#include "station/st_state.h"

struct event_base;

typedef int64_t (*st_clock_fn)(void *arg); /* ms Unix ; nullptr : horloge du système */

/* ---- sigqual::run ------------------------------------------------------------------------- */
typedef struct st_sigqual_task st_sigqual_task;
/* Tâche de la chaîne `id` (position déclarée `ecef`, nullptr : None) ; `tick_ms` 0 : 5 s. La
 * fenêtre (`window_ms()`) est relue de STATION_SIGQC_WINDOW_S à chaque tic, comme le Rust. */
[[nodiscard]] st_sigqual_task *st_sigqual_task_start(struct event_base *base, const char *id, const double *ecef,
                                                     st_clock_fn clock, void *clock_arg, uint32_t tick_ms);
/* Une trame entière du récepteur actif (`raw_tx`). Faux si la mémoire manque. */
[[nodiscard]] bool st_sigqual_task_frame(st_sigqual_task *t, const uint8_t *raw, size_t n);
/* Fin du flux (`RecvError::Closed`) : la boucle s'arrête, les fenêtres closes restent lisibles. */
void st_sigqual_task_close(st_sigqual_task *t);
void st_sigqual_task_free(st_sigqual_task *t);
/* `sigqual::of(id, since_ms)` sur les tâches vivantes (Null si aucune fenêtre). */
[[nodiscard]] sj *st_sigqual_of_id(const char *id, int64_t since_ms);

/* ---- fluxhist::run, history, report ------------------------------------------------------- */
typedef struct st_fluxhist st_fluxhist;
[[nodiscard]] st_fluxhist *st_fluxhist_new(void);
void st_fluxhist_free(st_fluxhist *h);
/* Corps de la boucle à l'instant `t` (ms) : un relevé par chaîne (créée à sa première vue). */
[[nodiscard]] bool st_fluxhist_tick(st_fluxhist *h, const st_pipeline_status *ps, size_t n, int64_t t);
/* `history(minutes, max_points)` et `report(hours)` à l'instant `now`. `signal(arg, id, from)`
 * rend `sigqual::of(id, from)` (nullptr : Null). */
typedef sj *(*st_signal_fn)(void *arg, const char *id, int64_t from);
[[nodiscard]] sj *st_fluxhist_history(const st_fluxhist *h, int64_t now, uint64_t minutes, size_t max_points);
[[nodiscard]] sj *st_fluxhist_report(const st_fluxhist *h, int64_t now, uint64_t hours, st_signal_fn signal,
                                     void *arg);

/* Chaînes de l'état partagé (empruntées le temps du tic). */
typedef const st_pipeline_status *(*st_pipelines_fn)(void *arg, size_t *n);
typedef struct st_fluxhist_task st_fluxhist_task;
/* Premier relevé tout de suite, puis toutes les `step_ms` (0 : 10 s). */
[[nodiscard]] st_fluxhist_task *st_fluxhist_task_start(struct event_base *base, st_fluxhist *h, st_pipelines_fn fn,
                                                       void *arg, st_clock_fn clock, void *clock_arg, uint32_t step_ms);
void st_fluxhist_task_free(st_fluxhist_task *t);

/* ---- etats::run --------------------------------------------------------------------------- */
/* `etats::Memory` : ce que la boucle retient d'un passage à l'autre (coupure en cours). */
typedef struct {
    bool has_since;
    int64_t since_ms;
    char *reason; /* message brut et cause probable relevés au début (possédés, nullable) */
    char *cause;
    bool open; /* la coupure est inscrite comme incident */
} st_etats_mem;
void st_etats_mem_free(st_etats_mem *m);
/* `etats::tick` : liaisons au hub de l'instantané (sauf `disabled` et `starting`, l'état initial,
 * qui n'est pas une coupure) → `hub_meaning` ; une coupure plus courte que ST_ETATS_BRIEF_MS, rétablie seule, tient une seule ligne écrite à son retour (`record_brief`) ;
 * au-delà, ou pour un refus, un incident (`record_since`, horloge du système pour l'inscription,
 * comme le Rust). Vrai si une ligne est inscrite. */
bool st_etats_tick(const char *base, const sj *snapshot, int64_t now_ms, st_etats_mem *mem);
typedef sj *(*st_snapshot_fn)(void *arg); /* instantané possédé */
typedef struct st_etats_task st_etats_task;
/* Attente de `period_ms` (0 : ST_ETATS_STEP_MS, 10 s), instantané, inscription ; puis de nouveau. */
[[nodiscard]] st_etats_task *st_etats_task_start(struct event_base *base, const char *dir, st_snapshot_fn fn,
                                                 void *arg, uint32_t period_ms);
void st_etats_task_free(st_etats_task *t);

#endif
