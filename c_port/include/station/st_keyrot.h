/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core : key_rotation.rs (`audit`), update.rs (`canonical`, `verify` : Ed25519
 * par OpenSSL), key_rotation_state.rs (`validate`, `advance`), key_rotation_journal.rs
 * (`Binding`, `Journal::initialize/open/prepare/commit`), et l'analyse « relâchée » de
 * `DateTime<Utc>::from_str` de chrono 0.4.45. Lot A, tranche 1. */
#ifndef ST_KEYROT_H
#define ST_KEYROT_H

#include <stdint.h>

#include "station/st_config.h"
#include "station/st_files.h"
#include "station/st_json.h"

/* Instant UTC : secondes depuis 1970 et nanosecondes (≥ 1e9 pour une seconde intercalaire). */
typedef struct {
    int64_t secs;
    uint32_t nanos;
} st_utc;

/* `s.parse::<DateTime<Utc>>()` : 0 et *out, ou le texte `Display` de chrono::ParseError. */
const char *st_chrono_parse_utc(const char *s, size_t n, st_utc *out);

/* `update::canonical` (clés triées, forme compacte). */
void st_update_canonical(ge_ds *d, const sj *v);
/* `update::verify(public, manifest, signature)` (clé et signature « ed25519: » + base64 STANDARD
 * canonique, longueurs données ; manifeste nullptr : `null`). Seule version du port : les mises à
 * jour (station-majour) l'appellent aussi. */
bool st_update_verify(const char *public_key, size_t kn, const sj *manifest, const char *signature, size_t gn);

typedef struct {
    char *key;
    uint64_t seq;
    size_t steps;
} st_candidate;

/* Codes : 0, -1 (err), -2 mémoire, -3 erreur système, -4 JSON refusé par serde (err : texte du C). */
#define ST_K_JSON (-4)

/* `key_rotation::audit(pinned, last_seq, chain, now)`. */
[[nodiscard]] int st_key_audit(const char *pinned, uint64_t last_seq, const sj *chain, st_utc now, st_candidate *out,
                               ge_ds *err);
void st_candidate_free(st_candidate *c);

/* `key_rotation_state::validate(cfg, now)`. */
[[nodiscard]] int st_keyrot_validate(const st_hub_config *h, st_utc now, ge_ds *err);
/* `key_rotation_state::advance(cfg, remote, now)` : 0 et *has (clé et historique), ou erreur. */
[[nodiscard]] int st_keyrot_advance(const st_hub_config *h, const sj *remote, st_utc now, bool *has, ge_ds *key,
                                    ge_ds *text, ge_ds *err);

typedef struct {
    char *endpoint, *anchor;
} st_binding;
typedef struct {
    uint64_t seq;
    char digest[65];
} st_checkpoint;

/* `Binding::new(endpoint, anchor)`. */
[[nodiscard]] int st_binding_new(const char *endpoint, const char *anchor, st_binding *out, ge_ds *err);
void st_binding_free(st_binding *b);

typedef struct {
    st_snapshot snap;
    st_binding binding;
    sj *chain;
    st_checkpoint checkpoint;
    char *parent;
} st_kjournal;

typedef struct {
    ge_ds text;
    st_checkpoint checkpoint, previous;
} st_kprepared;

[[nodiscard]] int st_kjournal_initialize(const char *path, const st_binding *b, st_utc now, st_checkpoint *out,
                                         ge_ds *err);
[[nodiscard]] int st_kjournal_open(st_kjournal *j, const char *path, const st_binding *b, const st_checkpoint *expected,
                                   st_utc now, ge_ds *err);
void st_kjournal_close(st_kjournal *j);
[[nodiscard]] int st_kjournal_prepare(const st_kjournal *j, const sj *complete, st_utc now, st_kprepared *out,
                                      ge_ds *err);
void st_kprepared_free(st_kprepared *p);
/* `commit` (consomme le journal) : 0 et le point de reprise. */
[[nodiscard]] int st_kjournal_commit(st_kjournal *j, st_kprepared *p, st_checkpoint *out, ge_ds *err);

#endif
