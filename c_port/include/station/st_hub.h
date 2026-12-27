/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/hub.rs et hub/telemetry.rs (lot A, tranche 2), partie pure : chemin
 * d'une ressource du hub (`Client::resource_url`), expurgation du journal des échanges
 * (`redact_exchange`, `exchange_body`, `exchange_metadata`), recul après erreur (`retry_delay`,
 * hasard fourni), état de la liaison (`link_state`), ressources facultatives
 * (`optional_unavailable`), pages d'événements (`validate_event_page`, `resync_cursor`), curseur
 * (`load_cursor_checked`), `binary_range_length`, document des métadonnées (`metadata_doc`,
 * `ssr_mode`, `gate_metadata`), génération de source (`source_generation`). La boucle de la
 * liaison est dans st_hub_run.h. */
#ifndef ST_HUB_H
#define ST_HUB_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_config.h"
#include "station/st_json.h"

/* `CallError` (document 5). */
typedef struct {
    bool has_http;
    uint16_t http;
    char *code, *message;
    bool retryable;
    bool has_retry_after;
    uint64_t retry_after_s;
    sj *body; /* corps JSON (Null si aucun) */
} st_call_error;
void st_call_error_free(st_call_error *e);
/* `Display` : « 404 code : message » ou « code : message ». */
void st_call_error_text(ge_ds *d, const st_call_error *e);

/* `resource_url(path)` : URL complète (sérialisée), ou faux et le message d'erreur. */
[[nodiscard]] bool st_hub_resource_url(const char *base, const char *path, ge_ds *url, ge_ds *err);

/* `redact_exchange(value, token)` en place (rend faux si mémoire épuisée). */
[[nodiscard]] bool st_hub_redact(sj **v, const char *token);
/* `exchange_body(body_text, token)`. */
[[nodiscard]] sj *st_hub_exchange_body(const char *text, size_t n, const char *token);
/* `exchange_metadata(value, max)`. */
const char *st_hub_exchange_metadata(const char *v, size_t max);

/* `retry_delay(e, attempts, jitter)` : 1 et le délai (secondes, puis millisecondes de la
 * seconde entamée : `as_millis` = secs × 1000 + ms), 0 si None, -1 si `Duration::from_secs_f64`
 * paniquerait (Retry-After au-delà de u64::MAX s). */
int st_hub_retry_delay(const st_call_error *e, uint32_t attempts, double jitter, uint64_t *secs, uint32_t *ms);
/* `link_state(e)`. */
const char *st_hub_link_state(const st_call_error *e);
/* `optional_unavailable(name, e)` : corps à garder, ou nullptr. */
[[nodiscard]] sj *st_hub_optional_unavailable(const char *name, const st_call_error *e);

/* Curseur d'événements. */
typedef struct {
    char *hub_instance_id; /* nullptr : None */
    int64_t after;
} st_hub_cursor;
void st_hub_cursor_free(st_hub_cursor *c);
/* `validate_event_page(v, after)` : 0 et *next, ou -1 et *why (texte statique). */
int st_hub_validate_event_page(const sj *v, int64_t after, int64_t *next, const char **why);
/* `resync_cursor(v)`. */
bool st_hub_resync_cursor(const sj *v, st_hub_cursor *out);
/* `load_cursor_checked(path)` (lecture sans suivre de lien, 1 024 octets au plus). */
bool st_hub_load_events(const char *path,st_hub_cursor *out,sj **events);
int st_hub_save_events(const char *path,const st_hub_cursor *c,const sj *events);
bool st_hub_load_cursor(const char *path, st_hub_cursor *out);
/* `save_cursor(path, c)` : 0, ou -1. */
[[nodiscard]] int st_hub_save_cursor(const char *path, const st_hub_cursor *c);
/* `serde_json::to_vec(&Cursor)`. */
void st_hub_cursor_json(ge_ds *d, const st_hub_cursor *c);

/* `binary_range_length(value, from, expected)` : vrai et la longueur. */
bool st_hub_binary_range_length(const char *value, uint64_t from, uint64_t expected, uint64_t *len);

/* `metadata_doc(p)` : nullptr si la chaîne ne déclare pas d'antenne réelle. */
[[nodiscard]] sj *st_hub_metadata_doc(const st_pipeline *p);
/* `ssr_mode(cfg, p)`. */
bool st_hub_ssr_mode(const st_config *cfg, const st_pipeline *p);
/* `gate_metadata(doc, meta)` : `ssr_mode` retiré si `meta.station_features` ne l'annonce pas
 * (meta : corps de la ressource `meta`, ou nullptr). */
[[nodiscard]] sj *st_hub_gate_metadata(const sj *doc, const sj *meta);
/* `source_generation` d'après les corps des ressources `generations` et `status` (nullptr si
 * absentes). */
bool st_hub_source_generation(const sj *generations, const sj *status, int64_t *out);

#endif
