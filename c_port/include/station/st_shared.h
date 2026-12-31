/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* État partagé de la Station (lot A, tranche 2) : port de `start` / `start_pipeline` (état
 * initial des chaînes et des liaisons au hub, chaînes suspendues), de `Shared::snapshot`
 * (station-core/src/state.rs : voyant, contrôle croisé, liaisons, corrections et conseils
 * appliqués) et du verdict de capacité mis en cache (`capacity::cached`, 10 s).
 *
 * Les chaînes sont mises à jour en place par le moteur des chaînes (station-chaines,
 * st_chaines.h) au travers des accesseurs `_mut`. */
#ifndef ST_SHARED_H
#define ST_SHARED_H

#include <stdint.h>

#include "station/st_api.h"
#include "station/st_config.h"
#include "station/st_json.h"
#include "station/st_place.h"
#include "station/st_state.h"

typedef struct st_shared st_shared;

/* `start(edition, cfg, base)` : état initial (la configuration est empruntée). */
[[nodiscard]] st_shared *st_shared_new(const st_config *cfg, const char *base, st_edition edition, int64_t started_ms);
sj *st_shared_notices(const st_shared *s,sj *hubs,const sj *refs,const sj *read,int64_t now,bool precise);
void st_shared_important(st_shared *s,const char *version);
const char *st_shared_update_alert(const st_shared *s);
void st_shared_free(st_shared *s);
/* `snapshot()` à l'instant `now` (ms Unix) : objet possédé. */
[[nodiscard]] sj *st_shared_snapshot(st_shared *s, int64_t now);
/* `capacity::cached(&snapshot)` : verdict relu au plus toutes les 10 s (horloge monotone, ns). */
[[nodiscard]] sj *st_shared_capacity(st_shared *s, const sj *snapshot, uint64_t mono_ns);
int64_t st_shared_started_ms(const st_shared *s);
/* Liaisons au hub en marche (une par `[[hub]]`, empruntées) : `snapshot` rend leur état. */
typedef struct st_hub_link st_hub_link;
void st_shared_set_hub_links(st_shared *s, st_hub_link **links, size_t n);
/* Vigie, groupe « état » (propre au C) : relance de chaque liaison au hub (st_hub_link_relancer),
 * rend le nombre de liaisons relancées (0 : aucun hub) ; résultat de la dernière relance de chaque
 * liaison (tableau possédé, st_hub_link_relance_json ; nullptr : mémoire épuisée). */
size_t st_shared_hub_relancer(st_shared *s, int64_t now_ms);
[[nodiscard]] sj *st_shared_hub_relance(const st_shared *s);
/* Groupe « systeme » (Vigie) : liaison n° i en marche (empruntée), nullptr si aucune. */
st_hub_link *st_shared_hub_link(const st_shared *s, size_t i);
/* `shared.hub.first()` vue par les agents (st_hub_link_agents_view) : faux si aucune liaison
 * n'est en marche. */
bool st_shared_hub_agents(const st_shared *s, bool *linked, const sj **fleet, const char **verdict,
                          size_t *verdict_n);
/* Statuts des chaînes (empruntés, pour la surveillance). */
const st_pipeline_status *st_shared_pipelines(const st_shared *s, size_t *n);
/* Moteur des chaînes (station-chaines) : états modifiables en place, et rappel de recopie fait
 * avant toute lecture (st_shared_pipelines, st_shared_snapshot). */
st_pipeline_status *st_shared_pipeline_mut(st_shared *s, size_t i);
st_input_status *st_shared_input_mut(st_shared *s, size_t i, size_t j);
st_output_status *st_shared_output_mut(st_shared *s, size_t i, size_t j);
void st_shared_set_sync(st_shared *s, void (*fn)(void *), void *arg);
/* Champs propres au C d'une sortie dans `snapshot()` (`/api/status`), sans équivalent Rust :
 * rappel pour chaque sortie (son statut, son objet JSON, à compléter) ; faux : mémoire. Les
 * statuts comparés au Rust (st_pipeline_json, st_shared_pipelines) ne changent pas. */
typedef bool (*st_shared_extra_fn)(void *arg, const st_output_status *o, sj *json);
void st_shared_set_extra(st_shared *s, st_shared_extra_fn fn, void *arg);

/* Diagnostic des écritures RTCM par destination NTRIP. Lu uniquement sur la page Liaisons,
 * hors du relevé partagé avec le hub. Le résultat appartient à l'appelant. */
void st_shared_set_rtcm(st_shared *s, sj *(*fn)(void *), void *arg);
[[nodiscard]] sj *st_shared_rtcm(const st_shared *s);
/* Journal local, hors du statut transmis au Hub. Tableau possédé par l'appelant. */
void st_shared_set_releves(st_shared *s, sj *(*fn)(void *), void *arg);
[[nodiscard]] sj *st_shared_releves(const st_shared *s);
/* Place des enregistrements (st_place.h), donnée par le moteur des chaînes et retirée à son arrêt ;
 * empruntée, nullptr : aucune. */
void st_shared_set_place(st_shared *s, st_place *p);
st_place *st_shared_place(const st_shared *s);

#endif
