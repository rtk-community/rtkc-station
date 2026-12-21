/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/correction.rs : pair local, âge de
 * l'observation du hub, contrôle de l'écart demandé, acquittement de déclaration, coordonnée
 * décalée, journal `corrections.jsonl`, réécriture de station.toml (`rewrite_config`,
 * `rewrite_snapshot`, par st_tedit) ; `ApplyRequest`/`Applied` (serde de l'API HTTP) et le
 * `task_local` LOCAL_PEER relèvent de la tranche 2. */
#ifndef ST_CORRECTION_H
#define ST_CORRECTION_H

#include <stdint.h>

#include "station/st_config.h"
#include "station/st_files.h"
#include "station/st_json.h"

#define ST_EXIT_RESTART 76
#define ST_CORRECTION_JOURNAL "corrections.jsonl"
#define ST_TOLERANCE_M 0.0015
#define ST_MAX_AGE_S 600
#define ST_MAX_DELTA_M 5.0

/* `is_local_peer` : v4 (4 octets) ou v6 (16 octets). */
bool st_is_local_peer_v4(const uint8_t a[4]);
bool st_is_local_peer_v6(const uint8_t a[16]);
/* `check_observation_age` : vrai, ou faux et le message dans err. */
[[nodiscard]] bool st_check_observation_age(const sj *pc, int64_t now_ms, ge_ds *err);
/* `check_against_hub` : vrai et les générations (has_* faux pour None), ou faux et err. */
[[nodiscard]] bool st_check_against_hub(const sj *pc, int64_t fetched_ms, int64_t now_ms, const double delta[3],
                                        bool *has_ref, int64_t *ref, bool *has_src, int64_t *src, ge_ds *err);
void st_fmt_enu(ge_ds *d, const double v[3]);
[[nodiscard]] bool st_check_declaration(const sj *v, const char *mountpoint, int64_t reference_generation, ge_ds *err);
/* `shifted` : nouvelle valeur de la forme déclarée (*is_ecef : `ecef`, sinon `llh`), les autres
 * champs de StationRewrite restant ceux de rw ; faux et err si aucune coordonnée. */
[[nodiscard]] bool st_correction_shifted(const st_station_rewrite *rw, const double delta[3], bool *is_ecef,
                                         double out[3], ge_ds *err);
/* `journal` (horloge du système, `at_utc_s` injectable : < 0 pour l'horloge) et `read_journal`. */
void st_correction_journal_at(const char *base, const char *pipeline, const double delta[3], const sj *declaration,
                              const char *backup, int64_t at_utc_s);
void st_correction_journal(const char *base, const char *pipeline, const double delta[3], const sj *declaration,
                           const char *backup);
/* Tableau JSON des `n` dernières lignes lisibles (nullptr : mémoire). */
[[nodiscard]] sj *st_read_journal(const char *base, const char *file, size_t n);
/* `rewrite_snapshot(snapshot, pipeline, new)` / `rewrite_config(path, …)` (toml_edit par
 * st_tedit) : 0 et le chemin de la copie gardée dans backup, -1 et err (texte `Display` de
 * l'erreur anyhow), -2 mémoire. */
[[nodiscard]] int st_correction_rewrite_snapshot(const st_snapshot *s, const char *pipeline,
                                                 const st_station_rewrite *nw, ge_ds *backup, ge_ds *err);
[[nodiscard]] int st_correction_rewrite_config(const char *path, const char *pipeline, const st_station_rewrite *nw,
                                               ge_ds *backup, ge_ds *err);
/* `chrono::DateTime::parse_from_rfc3339` : vrai, instant en ms (secondes intercalaires comprises
 * comme chrono) et décalage en s. */
bool st_parse_rfc3339(const char *s, size_t n, int64_t *ms, int32_t *offset_s);

#endif
