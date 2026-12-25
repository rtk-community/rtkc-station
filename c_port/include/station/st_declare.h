/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de `correction_intent::Journal::declare` (station-core, lot A, tranche 2) : déclaration
 * d'un changement de référence au hub, durable avant toute requête. Une intention encore
 * incertaine n'autorise qu'une consultation du registre d'opérations du hub (GET), jamais un
 * nouveau POST ; sinon l'intention est inscrite (`begin`) puis envoyée en POST idempotent
 * (`Idempotency-Key`, `If-Match` sur la génération de source).
 *
 * Le client est celui de la liaison au hub (`hub::Client`, st_hub_run.h : `st_hub_client_new`,
 * `st_hub_client_from_config`, `st_hub_call`) : TLS par l'AC du hub, journal des échanges ;
 * `get` et `post_idempotent` en rendent le résultat en `st_hub_reply`. */
#ifndef ST_DECLARE_H
#define ST_DECLARE_H

#include <stdint.h>

#include "station/st_hub_run.h"
#include "station/st_intent.h"
#include "station/st_json.h"

/* ---- Client du hub ------------------------------------------------------------------------ */

/* Réponse d'un appel (`Result<Value, CallError>`) : ok et valeur, ou code d'erreur. */
typedef struct {
    bool ok;
    bool has_http;
    uint16_t http;
    char *code; /* nullptr si ok */
    sj *value;  /* ok : corps lu (Null pour 204 vide) ; sinon corps d'erreur (expurgé) ou Null */
} st_hub_reply;
void st_hub_reply_free(st_hub_reply *r);
/* Partie pure de `call` une fois le corps reçu en entier (statut, octets) : 2xx et JSON valide
 * (ou 204 vide) → ok ; 2xx et JSON invalide → `invalid_json` ; sinon `code` du corps ou
 * `http_error`. `token` : jeton à expurger des corps d'erreur. */
void st_hub_reply_parse(st_hub_reply *r, uint16_t status, const void *body, size_t n, const char *token);

typedef void (*st_hub_cb)(void *arg, st_hub_reply *r);
/* `get(path)` (15 s) et `post_idempotent(path, body, source_generation, key)` (20 s). Le rappel
 * est toujours fait (dans la boucle) ; 0, ou -2 (mémoire). */
[[nodiscard]] int st_hub_get(st_hub_client *c, const char *path, st_hub_cb cb, void *arg);
[[nodiscard]] int st_hub_post_idempotent(st_hub_client *c, const char *path, const sj *body, int64_t source_generation,
                                         const char *key, st_hub_cb cb, void *arg);

/* ---- declare ------------------------------------------------------------------------------- */
/* rc 0 : `value` (réponse du POST, ou acquittement de la consultation ; à libérer) ; rc -1 :
 * `err` (`{:#}` d'anyhow) ; -2 mémoire ; -3 erreur système (`err`). */
/* Refus définitif du POST, inscrit dans le journal. */
#define ST_DECLARE_REFUSED (-4)
typedef void (*st_declare_cb)(void *arg, int rc, sj *value, const char *err);
typedef int64_t (*st_declare_clock)(void *arg); /* ms Unix ; nullptr : horloge du système */
/* `declare(client, proposed, now)` : le journal reste verrouillé jusqu'au rappel. */
void st_ijournal_declare(st_ijournal *j, st_hub_client *c, const st_intent *proposed, int64_t now,
                         st_declare_clock clock, void *clock_arg, st_declare_cb cb, void *arg);

/* `Uuid::parse_str(s)` puis `to_string()` : forme canonique (minuscules, tirets) ; faux si refusé. */
bool st_uuid_canonical(const char *s, char out[37]);

#endif
