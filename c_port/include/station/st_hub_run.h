/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/hub.rs et hub/telemetry.rs (lot A, tranche 2), liaison en marche sur
 * la boucle libevent : client de l'API des stations v1 (`Client::call`, jeton Bearer, AC du hub
 * seule en HTTPS, réponses JSON bornées à 4 Mio), boucle `run` (une requête toutes les 2,1 s au
 * plus : `meta`, puis les cadences du document 7, déclaration de l'antenne, télémétrie, reculs
 * et états), lecture longue des événements (`events_loop`, curseur `hub-events.json`), envoi des
 * rapports d'erreur (`reports_loop`, document 15), journal des échanges (`EXCHANGES`), état
 * `HubStatus` pour `/api/status`.
 *
 * Portés ailleurs et branchés ici : `update::run` (contrat 17) et `receiver_job::run` (contrat
 * 18) dans station-majour (station-majour/src/mj_hub.h), la rotation de la clé de signature
 * (`key_rotation_state::advance` à la lecture de `meta`, station-appairage), le résumé des agents
 * dans la télémétrie (`agents::telemetry_summary`, station-diag) et la vue de la liaison pour
 * leur relevé (`agents::collect`). */
#ifndef ST_HUB_RUN_H
#define ST_HUB_RUN_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "station/st_config.h"
#include "station/st_hub.h"
#include "station/st_netc.h"
#include "station/st_json.h"
#include "station/st_state.h"

typedef struct st_hub_link st_hub_link;
typedef struct st_shared st_shared;

/* État initial d'une liaison (`HubStatus { state: "starting", events_state: "starting", url }`).
 * cfg est emprunté. */
[[nodiscard]] st_hub_link *st_hub_link_new(const st_hub_config *cfg);
void st_hub_link_free(st_hub_link *l);
/* Arrêt : les réponses encore attendues seront ignorées (avant st_netc_abort_all). */
void st_hub_link_halt(st_hub_link *l);
/* `hub::run(cfg, base_dir, shared, st, edition, reports, metadata, updater, …)` : lance la
 * liaison (métadonnées possédées, nullptr si aucune). edition_master : nom du logiciel des
 * rapports. Rend faux si mémoire épuisée. */
[[nodiscard]] bool st_hub_link_start(st_hub_link *l, struct event_base *base, const char *base_dir,
                                     const st_config *full, st_shared *shared, bool edition_master, bool reports,
                                     sj *metadata, bool updater);
/* Sortie demandée (`lifecycle::exit(code, cause)`) : rappel du programme. */
typedef void (*st_hub_exit_fn)(void *arg, int code, const char *cause);
/* Rotation de la clé de publication à la lecture de `meta` (`key_rotation_state::advance`,
 * `Change::HubRotate`, sortie 76) : chemin de station.toml, mode de l'édition, empreinte de la
 * configuration au démarrage (`config_fingerprint`). Sans cet appel, aucune rotation. */
void st_hub_link_set_rotation(st_hub_link *l, const char *config_path, st_mode edition_mode, const char *fingerprint,
                              st_hub_exit_fn exit_fn, void *arg);
/* Propre au C : empreinte à jour après un réglage appliqué sans relance (la rotation compare le fichier à elle). */
void st_hub_link_set_fingerprint(st_hub_link *l, const char *fingerprint);
/* `HubStatus` sérialisé (sans `pipeline`). */
[[nodiscard]] sj *st_hub_link_status(const st_hub_link *l);
/* État et dernière erreur (voyant de `snapshot`). */
const char *st_hub_link_status_state(const st_hub_link *l, const char **last_error);
/* Réponse 401 reçue avec le jeton de cette liaison depuis le dernier succès.
 * Lire cet état ne le consomme pas. Une erreur réseau ou un 403 ne le modifie pas. */
bool st_hub_link_401(st_hub_link *l);
/* Vue de la liaison pour les agents (`agents::collect`) : reliée (`state == "ok"`), contexte du
 * réseau (`resources["fleet_context"]` sans `unavailable`, emprunté, nullptr si absent) et verdict
 * du contrôle de position (`resources["position_check"]["verdict"]`, emprunté, nullptr si
 * absent). Valables jusqu'au prochain tour de boucle. */
void st_hub_link_agents_view(st_hub_link *l, bool *linked, const sj **fleet, const char **verdict, size_t *verdict_n);
/* Vigie, groupe « état » (propre au C, bouton « Relancer la liaison au hub ») : la liaison repart
 * tout de suite (attente remise à zéro, métadonnées relues), sans toucher à la diffusion. Le
 * premier tour commencé après la demande donne le résultat : `st_hub_link_relance_json` (`asked_ms`,
 * `done`, `ok`, `at_ms`, `rtt_ms` du dernier échange répondu, `revision_before`, `revision` des
 * réglages, `error`, `next_try_ms`, `state`, `url`). Faux si la liaison est arrêtée. */
bool st_hub_link_relancer(st_hub_link *l, int64_t now_ms);
[[nodiscard]] sj *st_hub_link_relance_json(const st_hub_link *l);
/* Vigie, page État › Position (propre au C, document 23 : demande de nouvelle moyenne au hub,
 * acceptée ou refusée par un opérateur du hub ; le hub ne lance rien seul).
 * `st_hub_link_moyenne_demander` : POST /api/v1/station/survey-request {mountpoint (celui que rend
 * le hub dans /status), reason, comment (omis si nullptr ou vide)} ; rend 0 (envoyée, réponse plus
 * tard), 1 (liaison pas reliée : état autre que "ok", sans jeton ou sans point de montage connu),
 * 2 (un échange de demande est déjà en cours), -1 (mémoire épuisée). Le motif et le commentaire
 * sont contrôlés par l'appelant (le hub les contrôle aussi).
 * `st_hub_link_moyenne_lire` : GET de la même route, au plus toutes les 20 s, seulement si la liaison
 * est reliée et sans échange en cours ; vrai si la relecture part.
 * `st_hub_link_moyenne_json` : {request (dernière demande connue ou null ; sans `comment` ni
 * `refusal_reason` si details est faux), pipeline, url, state, linked, mountpoint, busy, known, at_ms,
 * error, error_code, http, retry_after_s} possédé ; nullptr : mémoire épuisée. */
int st_hub_link_moyenne_demander(st_hub_link *l, const char *reason, const char *comment, int64_t now_ms);
bool st_hub_link_moyenne_lire(st_hub_link *l, int64_t now_ms);
[[nodiscard]] sj *st_hub_link_moyenne_json(st_hub_link *l, bool details);

/* ---- Client du hub (`hub::Client`), API d'appel générique ---------------------------------- */
typedef struct st_hub_client st_hub_client;
/* `Client::new` sur une adresse et un jeton déjà lus : `check_url`, jeton `st1.<id>.<secret>`,
 * en HTTPS l'AC du hub (PEM, seule racine admise). nullptr et err si refusé. */
[[nodiscard]] st_hub_client *st_hub_client_new(struct event_base *base, const char *url, const char *token,
                                               const char *ca_pem, size_t ca_n, ge_ds *err);
/* `Client::new(cfg, base_dir)` : jeton (`token_file`) et AC (`ca_file`) lus sous base_dir. */
[[nodiscard]] st_hub_client *st_hub_client_from_config(struct event_base *base, const st_hub_config *cfg,
                                                       const char *base_dir, ge_ds *err);
void st_hub_client_free(st_hub_client *c);
/* Arrêt : les réponses encore attendues sont rendues avec status -2 et e nullptr. */
void st_hub_client_halt(st_hub_client *c);
const char *st_hub_client_token(const st_hub_client *c);
/* Rappel d'un appel : 2xx (status, v possédée) ou erreur (status -1, e possédée : `CallError`) ;
 * status -2 et e nullptr : client arrêté. */
typedef void (*st_hub_call_cb)(void *arg, int status, sj *v, st_call_error *e);
/* `Client::call(method, path, body, headers, timeout)` (jeton Bearer, Accept JSON, corps JSON,
 * réponse bornée à 4 Mio, journal des échanges). Le rappel est toujours fait (tout de suite si le
 * chemin est refusé) ; rend 0, ou -2 si la mémoire manque (rappel non fait). */
[[nodiscard]] int st_hub_call(st_hub_client *c, const char *method, const char *path, const sj *body,
                              const st_kv *extra, size_t nextra, unsigned timeout_s, st_hub_call_cb cb, void *arg);

/* Temps de réponse du hub (propre au C, données Vigie) : somme, nombre et maximum des échanges
 * répondus depuis le dernier relevé, échanges sans réponse (`fail`) ; remis à zéro par `take`.
 * La lecture longue des événements (`wait_s`) n'est pas comptée. `recent` : moyenne des 10
 * derniers (faux si aucun). `note` : relevé d'un échange (essais). */
typedef struct {
    uint64_t sum_ms, n, max_ms, fail;
} st_hub_rtt;
void st_hub_rtt_take(st_hub_rtt *out);
bool st_hub_rtt_recent(double *avg_ms);
void st_hub_rtt_note(const char *path, bool answered, uint64_t ms);

/* `exchanges(n)` : les derniers échanges avec le hub, le plus récent en dernier. */
[[nodiscard]] sj *st_hub_exchanges(size_t n);
/* Fin du programme : échanges et rapports en attente libérés. */
void st_hub_globals_free(void);

/* Couche des rapports (`ReportLayer::on_event`) : un avertissement ou une erreur de la station
 * (`target` : module Rust, p. ex. « station_core::monitor ») part au hub si une liaison accepte
 * les rapports. Le message est expurgé (`scrub`). */
void st_hub_report(const char *level, const char *target, const char *message);

#endif
