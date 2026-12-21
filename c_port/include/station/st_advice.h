/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/advice.rs : réglages proposés par le hub (`Patch` : `drop_types`,
 * `glonass_biases`), lus d'une réponse `stream-advice` (serde : enum à étiquette interne `op`,
 * champs inconnus refusés), contrôlés, décrits, appliqués au document TOML (st_tedit) et écrits
 * dans station.toml (copie gardée), journal `advice.jsonl`. Lot A, tranche 1. */
#ifndef ST_ADVICE_H
#define ST_ADVICE_H

#include <stdint.h>

#include "station/st_config.h"
#include "station/st_files.h"
#include "station/st_json.h"
#include "station/st_tedit.h"

#define ST_ADVICE_JOURNAL "advice.jsonl"

typedef struct {
    bool glonass; /* GlonassBiases (sinon DropTypes) */
    uint16_t *types;
    size_t n;
    char *value; /* GlonassBiases */
} st_patch;

void st_patch_free(st_patch *p);
/* `serde_json::from_value::<Patch>` : vrai et *out, faux si refusé. */
[[nodiscard]] bool st_patch_from_json(const sj *v, st_patch *out);
/* `Serialize` (forme `{"op":…}`) ; nullptr : mémoire. */
[[nodiscard]] sj *st_patch_to_json(const st_patch *p);
/* `find_patch(advice, code)`. */
[[nodiscard]] bool st_advice_find_patch(const sj *advice, const char *code, st_patch *out);
/* `Patch::check` : vrai, ou faux et err. */
[[nodiscard]] bool st_patch_check(const st_patch *p, ge_ds *err);
/* `Patch::describe(mountpoint)`. */
void st_patch_describe(ge_ds *d, const st_patch *p, const char *mountpoint);
/* `apply(doc, pipeline, mountpoint, patch)` : 0 et la description dans what, -1 et err, -2
 * mémoire. */
[[nodiscard]] int st_advice_apply(st_te_doc *doc, const char *pipeline, const char *mountpoint, const st_patch *p,
                                  ge_ds *what, ge_ds *err);
/* `rewrite_config(path, edition, pipeline, mountpoint, patch)` : 0 et la copie gardée, -1 et
 * err, -2 mémoire, -3 : la validation atteint une section de la tranche 2 (ST_VALID_TRANCHE2). */
[[nodiscard]] int st_advice_rewrite_config(const char *path, st_mode edition_mode, const char *pipeline,
                                           const char *mountpoint, const st_patch *p, ge_ds *backup, ge_ds *err);
/* `journal` (date injectable : at_utc_s < 0 pour l'horloge). `read_journal` :
 * st_read_journal(base, ST_ADVICE_JOURNAL, n). */
void st_advice_journal_at(const char *base, const char *pipeline, const char *code, const st_patch *p,
                          const char *what, const char *backup, int64_t at_utc_s);
void st_advice_journal(const char *base, const char *pipeline, const char *code, const st_patch *p, const char *what,
                       const char *backup);

/* Partagés avec settings et correction : table [[pipeline]] d'identifiant `id` (première), ligne
 * de journal écrite en fin de fichier, `Path::file_name` en JSON (chaîne ou null). */
st_te *st_te_pipeline(st_te *pipes, const char *id);
void st_journal_append(const char *base, const char *file, const sj *line);
[[nodiscard]] sj *st_json_file_name(const char *path);
/* `Utc::now().to_rfc3339_opts(Secs, true)` d'un instant en s (< 0 : horloge). */
void st_at_utc(ge_ds *d, int64_t at_utc_s);

#endif
