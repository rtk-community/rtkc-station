/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/correction_intent.rs : intention durable de changement de référence
 * (journal privé `correction-intents/<sha256(chaîne)>.json` sous verrou `flock`, enveloppe
 * versionnée et empreinte SHA-256 du contenu, phases Pending → Acknowledged → Applied), reprise
 * et consultation d'opération du hub (`check_resume`, `lookup_path`, `check_lookup`). L'envoi
 * HTTP (`declare`) relève de la tranche 2. Lot A, tranche 1. */
#ifndef ST_INTENT_H
#define ST_INTENT_H

#include <stdint.h>

#include "station/st_json.h"

typedef struct {
    char *key, *pipeline, *hub, *instance, *mountpoint, *config_sha256;
    int64_t source_generation, reference_generation, created_ms;
    double delta[3];
    sj *body;
} st_intent;

typedef enum { ST_PH_PENDING, ST_PH_ACKNOWLEDGED, ST_PH_APPLIED, ST_PH_REFUSED } st_phase;

typedef struct {
    st_intent intent;
    st_phase phase;
    sj *ack; /* nullptr : None */
} st_irecord;

typedef struct {
    int lock, dir;
    char name[65];
    bool has_record;
    st_irecord record;
} st_ijournal;

/* Codes de retour : 0, -1 (err : message du module), -2 mémoire, -3 erreur système (err :
 * texte de std::io::Error). */
#define ST_I_IO (-3)

/* `digest` : SHA-256 en hexadécimal minuscule. */
void st_digest_hex(const void *p, size_t n, char out[65]);
/* `uuid::Uuid::parse_str`. */
bool st_uuid_parse_ok(const char *s, size_t n);

void st_intent_free(st_intent *a);
[[nodiscard]] bool st_intent_clone(st_intent *d, const st_intent *s);
/* `Intent::validate` (privée en Rust) : vrai, ou faux et err. */
[[nodiscard]] bool st_intent_validate(const st_intent *a, ge_ds *err);
[[nodiscard]] bool st_intent_check_resume(const st_intent *a, const st_intent *proposed, int64_t now, ge_ds *err);
void st_intent_lookup_path(ge_ds *d, const st_intent *a, const char *lookup);
/* `check_lookup` : l'acquittement (à libérer), ou nullptr et err. */
[[nodiscard]] sj *st_intent_check_lookup(const st_intent *a, const sj *reply, const char *lookup, int64_t now,
                                         ge_ds *err);
/* `serde_json::to_vec(&record)` (ordre des champs de la structure). */
void st_irecord_json(ge_ds *d, const st_irecord *r);

[[nodiscard]] int st_ijournal_open(st_ijournal *j, const char *base, const char *pipeline, ge_ds *err);
void st_ijournal_close(st_ijournal *j);
[[nodiscard]] int st_ijournal_begin(st_ijournal *j, const st_intent *in, ge_ds *err);
[[nodiscard]] int st_ijournal_acknowledge(st_ijournal *j, const sj *ack, ge_ds *err);
[[nodiscard]] int st_ijournal_refused(st_ijournal *j, ge_ds *err);
[[nodiscard]] int st_ijournal_applied(st_ijournal *j, ge_ds *err);

#endif
