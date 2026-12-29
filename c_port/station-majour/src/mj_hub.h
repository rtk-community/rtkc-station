/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Lien entre la liaison au hub (station-reseau/src/st_hub_run.c) et les boucles du point 5 :
 * `update::run` (contrat 17) et `receiver_job::run` (contrat 18). Interne au port. */
#ifndef MJ_HUB_H
#define MJ_HUB_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "station/st_hub.h"
#include "station/st_hub_run.h"
#include "station/st_json.h"

/* ---- fournis par st_hub_run.c ------------------------------------------------------------- */
/* Corps gardé de la ressource `name` (emprunté), ou nullptr. */
const sj *mj_hub_resource(st_hub_link *l, const char *name);
/* `st.update = v` (receiver : `st.receiver_update`) ; v pris. */
void mj_hub_set_status(st_hub_link *l, bool receiver, sj *v);
/* `st.update` (receiver : `st.receiver_update`), emprunté. */
const sj *mj_hub_status(st_hub_link *l, bool receiver);
/* État de la liaison (`HubStatus.state`). */
const char *mj_hub_state(st_hub_link *l);
/* Origine du hub (`Client::base`). */
const char *mj_hub_origin(st_hub_link *l);
/* Arrêt en cours : plus aucun rappel ne doit toucher la boucle. */
bool mj_hub_stopping(st_hub_link *l);
/* `client.post_json(path, body)` (20 s, `st_hub_call`) : rappel (status 2xx, v possédée) ou
 * (-1, e possédée) ; aucun rappel si la liaison est arrêtée entre-temps. */
typedef st_hub_call_cb mj_json_cb;
void mj_hub_post_json(st_hub_link *l, const char *path, const sj *body, mj_json_cb cb, void *ctx);
/* `client.get_bytes(path, from, expected)` : rappel (200 ou 206, octets possédés) ou (-1, texte
 * de l'erreur). */
typedef void (*mj_bytes_cb)(void *ctx, int status, uint8_t *b, size_t n, const char *err);
void mj_hub_get_bytes(st_hub_link *l, const char *path, uint64_t from, uint64_t expected, mj_bytes_cb cb, void *ctx);

/* ---- fournis par station-majour ----------------------------------------------------------- */
typedef struct st_upd_run st_upd_run;
typedef struct st_shared st_shared;
/* `update::run(client, upd_dir, shared, st, edition, min_uptime_s, pinned_key)`. `config_dir` (propre au
 * C) : une mise à jour n'est confirmée que si la base diffuse comme avant (st_diffusion.h). */
[[nodiscard]] st_upd_run *st_upd_run_start(st_hub_link *l, struct event_base *base, const char *upd_dir,
                                           const char *config_dir, st_shared *shared, bool master, uint64_t min_uptime_s,
                                           const char *pinned_key);
void st_upd_run_free(st_upd_run *r);
/* `receiver_job::run(client, state_dir, st, pipeline, hub_url, target, baud, pinned_key)`. */
typedef struct st_rxj_run st_rxj_run;
[[nodiscard]] st_rxj_run *st_rxj_run_start(st_hub_link *l, struct event_base *base, const char *state_dir,
                                           const char *pipeline, const char *hub_url, const char *target,
                                           uint32_t baud, const char *pinned_key);
void st_rxj_run_free(st_rxj_run *r);

#endif
