/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/backoff.rs : règles de reconnexion de la source NTRIP (document 7
 * du contrat d'API). `jitter()` (tirage aléatoire) et `classify` (erreur du client NTRIP, réseau)
 * restent à la tranche 2 ; `st_backoff_classify` en porte la règle sur un code d'erreur. */
#ifndef ST_BACKOFF_H
#define ST_BACKOFF_H

#include <stdint.h>

#include "station/st_rs.h"

typedef enum {
    ST_CAUSE_DISCONNECT,
    ST_CAUSE_CONFLICT,
    ST_CAUSE_UNAUTHORIZED,
    ST_CAUSE_NOT_FOUND,
} st_cause;

#define ST_STABLE_AFTER_S 60
#define ST_CONFLICT_HINT_AFTER_S 75

typedef struct {
    uint32_t attempts;
    st_dur conflict_total;
} st_backoff;

typedef struct {
    st_dur wait;
    bool conflict_hint;
} st_backoff_decision;

void st_backoff_init(st_backoff *b);
void st_backoff_session_ended(st_backoff *b, st_dur connected_for);
st_backoff_decision st_backoff_next(st_backoff *b, st_cause cause, double jitter);
uint32_t st_backoff_attempts(const st_backoff *b);

/* Erreurs du client NTRIP vues par `classify` (ntrip::NtripError). */
typedef enum {
    ST_NTRIP_UNAUTHORIZED,
    ST_NTRIP_MOUNTPOINT_NOT_FOUND,
    ST_NTRIP_CONFLICT,
    ST_NTRIP_BAD_RESPONSE, /* texte de la réponse dans `detail` */
    ST_NTRIP_OTHER,
} st_ntrip_error;
/* Code de la réponse, indépendamment du nom du point de montage. */
unsigned st_ntrip_response_code(const char *text);
st_cause st_backoff_classify(st_ntrip_error e, const char *detail);

#endif
