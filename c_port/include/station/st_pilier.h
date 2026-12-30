/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/pilier.rs (lot A, tranche 2, point 6) : contrôle de position de
 * l'antenne par la station elle-même. Une ligne de base RTK (gnss_engine::baseline, ambiguïtés
 * fixées) entre le récepteur de référence et celui de la chaîne, appariée à la même seconde, suit
 * la position (`Track` de gnss_engine::motion) : mouvement brusque, écart durable.
 *
 * L'état partagé (`STATE`, table des chaînes suivies) est un objet `st_pilier`, lu par la route
 * `GET /api/pilier` et par la surveillance (`conditions`). Chaque chaîne suivie a sa tâche
 * (`st_pilier_task`) qui reçoit les trames RTCM brutes des deux flux (le canal `raw_tx` du
 * Rust), avec l'heure injectée (ms Unix) : le C n'a pas d'horloge cachée. */
#ifndef ST_PILIER_H
#define ST_PILIER_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "gnss_engine/ge_motion.h"
#include "station/st_json.h"

typedef struct st_pilier st_pilier;
typedef struct st_pilier_task st_pilier_task;

/* `window_ms()` : STATION_PILIER_WINDOW_S (entier i64 de Rust), sinon 600, au moins 10, en ms
 * (produit replié comme le Rust compilé en version optimisée). */
int64_t st_pilier_window_ms(void);
/* Idem, la valeur de la variable étant donnée (nullptr : absente). */
int64_t st_pilier_window_of(const char *env);

[[nodiscard]] st_pilier *st_pilier_new(void);
void st_pilier_free(st_pilier *p);
/* `status()` à l'instant `now` (ms Unix), fenêtre affichée `window_ms` : `{"chains":[…]}`. */
[[nodiscard]] sj *st_pilier_status(const st_pilier *p, int64_t now, int64_t window_ms);

/* Une condition d'alerte (`conditions()`) : clé, niveau, message (chaînes possédées). */
typedef struct {
    char *key;
    const char *level; /* "critical" ou "warning" */
    char *message;
} st_pilier_cond;
/* `conditions()` : tableau alloué (triées par clé ; le Rust les rend dans l'ordre d'une table de
 * hachage), *n éléments ; faux si mémoire épuisée. */
[[nodiscard]] bool st_pilier_conditions(const st_pilier *p, int64_t now, int64_t window_ms, st_pilier_cond **out,
                                        size_t *n);
/* Écart mesuré de la chaîne, comme st_pilier_conditions : 0 aucun, 1 « drift » (médiane), 2 « moved » (saut). */
[[nodiscard]] int st_pilier_ecart(const st_pilier *p, const char *id, int64_t now, double enu[3], const char **reference);
void st_pilier_conds_free(st_pilier_cond *c, size_t n);
/* Suivi d'une chaîne (emprunté ; nullptr si elle n'est pas suivie) : essais. */
ge_track *st_pilier_track(st_pilier *p, const char *id);

/* `run(p, reference, reference_pos)` jusqu'au premier `recv` : `expected` est la position
 * déclarée de la chaîne (ECEF ; nullptr : pas de contrôle, `run` rend aussitôt : *out reste
 * nullptr et la fonction rend vrai). L'entrée de la chaîne est créée (ou remplacée) dans `p`
 * avec la note « en attente des deux flux ». `window_ms` : fenêtre du suivi. */
[[nodiscard]] bool st_pilier_task_new(st_pilier *p, const char *id, const char *reference, const double *expected,
                                      const double *reference_pos, int64_t window_ms, st_pilier_task **out);
void st_pilier_task_free(st_pilier_task *t);
/* Une trame brute reçue (`from_reference` : flux de la référence, sinon de la chaîne) à
 * l'instant `now_ms` ; faux si mémoire épuisée. */
[[nodiscard]] bool st_pilier_task_frame(st_pilier_task *t, bool from_reference, const uint8_t *raw, size_t n,
                                        int64_t now_ms);

#endif
