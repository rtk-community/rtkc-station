/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/garde.rs, partie pure : `Host` attendu, `Origin` des écritures,
 * verrouillage progressif par adresse, lien « mot de passe oublié » (empreinte SHA-256 par
 * OpenSSL). La couche axum (`layer`) et l'alerte de `note` (notify) sont à la tranche 2 ; `note`
 * inscrit déjà dans le journal des états (st_etats). Instants : nanosecondes monotones. */
#ifndef ST_GARDE_H
#define ST_GARDE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

#define ST_FREE_FAILURES 5u
#define ST_RESET_TTL_NS (30ull * 60 * 1000000000ull)

/* `host_name(host)` (chaîne possédée par d). */
void st_host_name(ge_ds *d, const char *host, size_t n);
/* `STATION_ALLOWED_HOSTS` découpé ; `declared` : tableau de noms (déjà normalisés). */
void st_declared_hosts(const char *env, char ***out, size_t *n);
bool st_host_allowed(const char *host, size_t n, char *const *declared, size_t nd);
/* `origin_allowed` : en-têtes `origin`, `host`, `sec-fetch-site` (nullptr : absents). */
bool st_origin_allowed(const char *origin, const char *host, const char *sec_fetch_site);
/* `is_write` : méthode et en-tête `upgrade` (nullptr : absent). */
bool st_is_write(const char *method, const char *upgrade);

typedef struct {
    char *key;
    uint32_t fails;
    uint64_t last;
    bool locked;
    uint64_t until;
} st_addr_entry;

typedef struct {
    st_addr_entry *e;
    size_t n, cap;
} st_per_address;

void st_per_address_init(st_per_address *p);
void st_per_address_free(st_per_address *p);
/* `locked` : secondes restantes, faux si libre. */
bool st_per_address_locked(const st_per_address *p, const char *key, uint64_t now, uint64_t *secs);
/* `fail` : vrai et *secs si un verrou commence. */
bool st_per_address_fail(st_per_address *p, const char *key, uint64_t now, uint64_t *secs);
void st_per_address_success(st_per_address *p, const char *key);

/* `token_hash` : SHA-256 hexadécimal de `token.trim()` (65 octets avec le NUL). */
void st_token_hash(const char *token, size_t n, char out[65]);

typedef struct {
    bool pending;
    char hash[65];
    uint64_t until;
} st_oubli;

/* `issue` : jeton aléatoire (48 chiffres hexadécimaux, RAND_bytes) dans out[49]. */
[[nodiscard]] bool st_oubli_issue(st_oubli *o, uint64_t now, char out[49]);
/* Même chose avec un jeton donné (essais). */
void st_oubli_issue_with(st_oubli *o, uint64_t now, const char *token);
bool st_oubli_consume(st_oubli *o, const char *token, size_t n, uint64_t now);
void st_oubli_cancel(st_oubli *o);
/* `note` : partie journal des états (l'alerte est à la tranche 2). */
void st_garde_note_at(const char *base, const char *title, const char *reason, const char *cause, const char *todo,
                      int64_t id_ms, const char *at_utc);

#endif
