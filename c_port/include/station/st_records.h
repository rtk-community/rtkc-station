/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/records.rs : archive des enregistrements (sorties `file` et `rinex`
 * rangées par jour) : contrôle borné d'un fichier RINEX (gzip multi-membres par zlib, CRINEX par
 * ge_crx_decompress_limited), liste bornée, résolution d'un jour ou d'un fichier sous le dossier
 * ouvert de la sortie, suppression. Les sémaphores et le téléchargement asynchrone (tokio)
 * relèvent de la tranche 2.
 *
 * Un enregistrement résolu est un dossier parent ouvert et un nom (là où Rust rend le chemin
 * /proc/self/fd/N/nom) : les opérations passent par openat, fstatat, unlinkat.
 *
 * Erreurs : ST_REC_MSG (message propre au module, texte `Display` exact dans err),
 * ST_REC_IO (erreur système, de décompression ou d'UTF-8 : `std::io::Error` côté Rust, texte
 * strerror ou zlib dans err, non comparé). */
#ifndef ST_RECORDS_H
#define ST_RECORDS_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_config.h"
#include "station/st_json.h"

#define ST_QC_RAW_BYTES (16ull * 1024 * 1024)
#define ST_QC_TEXT_BYTES (64ull * 1024 * 1024)
#define ST_QC_LINES 500000u
#define ST_LIST_ENTRIES 16384u
#define ST_LIST_FILES 4096u
#define ST_LIST_DAYS 366u
#define ST_LIST_OUTPUTS 64u

typedef enum { ST_REC_OK = 0, ST_REC_MSG = -1, ST_REC_IO = -2 } st_rec_status;

typedef struct {
    int parent; /* dossier ouvert (-1 : aucun) */
    char *name; /* fichier ou jour, relatif à parent */
} st_record;

void st_record_close(st_record *r);

/* `check_text(path)` sur dirfd/nom (dirfd = AT_FDCWD pour un chemin) : texte dans out. */
[[nodiscard]] st_rec_status st_records_check_text(int dirfd, const char *name, ge_ds *out, ge_ds *err);
/* `read_check_text(path, raw_limit, text_limit)` (privée en Rust). */
[[nodiscard]] st_rec_status st_records_read_check_text(int dirfd, const char *name, uint64_t raw_limit,
                                                       uint64_t text_limit, ge_ds *out, ge_ds *err);
/* `list(cfg, base)` et `list_bounded` (privée) : valeur JSON possédée (nullptr : mémoire). */
[[nodiscard]] sj *st_records_list(const st_config *cfg, const char *base);
/* Prévision Vigie : sept journées UTC terminées et jour en cours (dépôts). */
[[nodiscard]] sj *st_records_campagne(const st_config *cfg, const char *base, int64_t now_ms);
[[nodiscard]] sj *st_records_list_bounded(const st_config *cfg, const char *base, size_t entries, size_t files,
                                          size_t days, size_t outputs);
/* `resolve(cfg, base, pipeline, index, rel)`. */
[[nodiscard]] st_rec_status st_records_resolve(const st_config *cfg, const char *base, const char *pipeline,
                                               size_t index, const char *rel, st_record *out, ge_ds *err);
/* Propre au C (écart voulu : le Rust supprime) : `rel` est-il en cours d'écriture à `now_s` (s Unix) ?
 * Vrai pour le jour UTC en cours (AAAAMMJJ) et pour son fichier RTCM de l'heure (AAAAMMJJ/HH.rtcm3,
 * ou HH-2.rtcm3… quand il continue à côté d'un fichier déjà là). */
bool st_records_in_progress(const char *rel, int64_t now_s);
/* `delete(path)` : octets libérés dans *freed. */
[[nodiscard]] st_rec_status st_records_delete(int dirfd, const char *name, uint64_t *freed, ge_ds *err);

#endif
