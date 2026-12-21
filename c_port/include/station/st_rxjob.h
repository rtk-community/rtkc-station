/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/receiver_job.rs (contrat 18 : mise à jour du firmware du récepteur sur
 * ordre du hub) : contrôle de l'ordre signé (`check_order`), tâche et résultat (`Job`,
 * `JobResult`, lus et écrits comme serde), autorisation au redémarrage (`authorize_restart`),
 * fichiers de la tâche (`write_json`, `managed_firmware`, `read_firmware`, `job_lock`,
 * `queue_job`), dossier des résultats (`ResultDirectory` : `create`, `admit_order`, `pending`,
 * `archive`), exécution au démarrage (`run_pending`), boucle de la liaison au hub
 * (`run`, station-majour/src/st_rxjob_run.c) et mise à jour depuis la page (`flash_local`).
 * Lot A, tranche 2, point 5.
 *
 * Les erreurs sont rendues au texte du Rust : `{e}` (anyhow : message de tête seulement) ou
 * `{e:#}` (toute la chaîne), selon l'appelant ; voir chaque fonction. */
#ifndef ST_RXJOB_H
#define ST_RXJOB_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_firmware.h"
#include "station/st_json.h"
#include "station/st_keyrot.h"
#include "../../engine/src/ge_text.h"

struct event_base;

/* Code de sortie : « relance-moi, une tâche récepteur attend ». */
#define ST_RXJ_EXIT 77

/* Chaîne à longueur (p alloué, NUL final ; NUL internes possibles). p == nullptr : None. */
typedef st_fw_s st_rxj_s;

typedef struct {
    st_rxj_s hub_url;
    st_utc not_before;
    sj *manifest;
    st_rxj_s signature;
} st_rxj_proof;

/* `Job`. */
typedef struct {
    int64_t receiver_update_id;
    st_rxj_s pipeline, brand, product, version, file, file_name, sha256;
    uint64_t size;
    st_rxj_s target;
    uint32_t baud;
    st_utc not_after, created_at;
    bool has_proof;
    st_rxj_proof proof;
} st_rxj_job;
void st_rxj_job_free(st_rxj_job *j);

/* `JobResult` (before/after : p == nullptr pour None). */
typedef struct {
    int64_t receiver_update_id;
    st_rxj_s pipeline, state, before, after, reason;
    st_utc at;
} st_rxj_result;
void st_rxj_result_free(st_rxj_result *r);

/* `serde_json::from_value::<Job>(v)` : vrai, ou faux et le texte de l'erreur serde dans err. */
[[nodiscard]] bool st_rxj_job_from_value(const sj *v, st_rxj_job *out, ge_ds *err);
/* `serde_json::from_slice::<JobResult>(bytes).is_ok()` (et la valeur). */
[[nodiscard]] bool st_rxj_result_from_slice(const char *p, size_t n, st_rxj_result *out);
/* `serde_json::to_value(&job)` / `(&result)`. */
[[nodiscard]] sj *st_rxj_job_value(const st_rxj_job *j);
[[nodiscard]] sj *st_rxj_result_value(const st_rxj_result *r);
/* `serde_json::to_vec_pretty(&job)` / `(&result)` (champs dans l'ordre de la structure). */
void st_rxj_job_pretty(ge_ds *d, const st_rxj_job *j);
void st_rxj_result_pretty(ge_ds *d, const st_rxj_result *r);
/* `serde` d'un `DateTime<Utc>` (`to_rfc3339_opts(AutoSi, true)`), ajouté à d. */
void st_rxj_utc_serde(ge_ds *d, st_utc t);
/* Instant présent (`Utc::now()`). */
st_utc st_rxj_now(void);

/* `file_name_ok`. */
bool st_rxj_file_name_ok(const char *p, size_t n);

/* Ordre accepté par `check_order`. */
typedef struct {
    st_rxj_s brand, product, version, name, sha;
    uint64_t size;
} st_rxj_order;
void st_rxj_order_free(st_rxj_order *o);
/* `check_order(body, pinned_key)` : vrai et *out, ou faux et le texte dans err. */
[[nodiscard]] bool st_rxj_check_order(const sj *body, const char *key, st_rxj_order *out, ge_ds *err);

/* `authorize_restart(job, cfg, now)` : vrai, ou faux et `{e}` dans err. */
[[nodiscard]] bool st_rxj_authorize_restart(const st_rxj_job *j, const st_config *cfg, st_utc now, ge_ds *err);

/* `managed_firmware(job, directory)` : chemin (alloué) ou nullptr et `{e}` dans err. */
[[nodiscard]] char *st_rxj_managed_firmware(const st_rxj_job *j, const char *directory, ge_ds *err);
/* `read_firmware(path, expected)` relatif au dossier dirfd (AT_FDCWD : chemin seul). */
[[nodiscard]] bool st_rxj_read_firmware(int dirfd, const char *path, uint64_t expected, uint8_t **out, size_t *n,
                                        ge_ds *err);

/* `job_lock(directory)` : garde (fd du dossier retenu et du verrou), ou faux et l'erreur
 * (`{e:#}` dans err, `{e}` dans top). */
typedef struct {
    int dir, lock;
} st_rxj_guard;
[[nodiscard]] bool st_rxj_job_lock(const char *directory, st_rxj_guard *g, ge_ds *err, ge_ds *top);
void st_rxj_guard_release(st_rxj_guard *g);
/* `write_json(dir/name, v)` pour une valeur JSON (`serde_json::Value`). */
[[nodiscard]] bool st_rxj_write_json(int dirfd, const char *name, const sj *v, ge_ds *err);
/* `queue_job(directory, job, bytes)` : vrai, ou faux et l'erreur (`{e:#}`, et `{e}` dans top). */
[[nodiscard]] bool st_rxj_queue_job(const char *directory, const st_rxj_job *j, const uint8_t *b, size_t n,
                                    ge_ds *err, ge_ds *top);

/* `ResultDirectory`. */
typedef struct {
    int fd;
} st_rxj_results;
typedef struct {
    char *name;
    int fd;
    uint8_t digest[32];
} st_rxj_snapshot;
typedef struct {
    st_rxj_snapshot snap;
    st_rxj_result r;
} st_rxj_pitem;
/* `ResultDirectory::create(logical)` : faux et `{e}` dans err. */
[[nodiscard]] bool st_rxj_results_create(const char *logical, st_rxj_results *out, ge_ds *err);
void st_rxj_results_close(st_rxj_results *d);
/* `admit_order(id, body)` : faux et `{e}` (le message de tête) dans err. */
[[nodiscard]] bool st_rxj_admit_order(const st_rxj_results *d, int64_t id, const sj *body, ge_ds *err);
/* `pending(pipeline, entry_limit, result_limit)` : tableau (*v, *n) ou faux et `{e:#}`. */
[[nodiscard]] bool st_rxj_pending(const st_rxj_results *d, const char *pipeline, size_t entry_limit,
                                  size_t result_limit, st_rxj_pitem **v, size_t *n, ge_ds *err);
void st_rxj_pending_free(st_rxj_pitem *v, size_t n);
/* `archive(snapshot)` : faux et `{e}` dans err. */
[[nodiscard]] bool st_rxj_archive(const st_rxj_results *d, const st_rxj_snapshot *s, ge_ds *err);

/* `run_pending(state_dir, config_dir, cfg)` (avant d'ouvrir les entrées ; bloquant) : vrai et
 * *out si un résultat est rendu (Some). Les messages vont au journal (st_log). */
[[nodiscard]] bool st_rxj_run_pending(const char *state_dir, const char *config_dir, const st_config *cfg,
                                      st_rxj_result *out);

/* Ouverture de la liaison au récepteur (`open_and`) : « tcp:hôte:port » ou port série : fd
 * bloquant ou -1 et `{e:#}` dans err. */
[[nodiscard]] int st_rxj_open_link(const char *target, uint32_t baud, ge_ds *err);

/* `flash_local(brand, file_name, bytes, target, baud, expect_version, config_dir)` dans un fil,
 * rappel dans la boucle : ok et la valeur rendue (empruntée le temps de l'appel), ou l'erreur
 * `{e:#}`. bytes est pris. Rend faux si le fil n'a pu partir (rien n'est appelé). */
typedef void (*st_rxj_flash_done)(void *ctx, bool ok, const sj *v, const char *err);
[[nodiscard]] bool st_rxj_flash_start(struct event_base *base, const char *brand, const char *file_name, uint8_t *bytes,
                                      size_t n, const char *target, uint32_t baud, const char *expect_version,
                                      const char *config_dir, st_rxj_flash_done done, void *ctx);
/* La même, bloquante (essais). */
[[nodiscard]] bool st_rxj_flash_local(const char *brand, const char *file_name, const uint8_t *bytes, size_t n,
                                      const char *target, uint32_t baud, const char *expect_version,
                                      const char *config_dir, sj **out, ge_ds *err);

#endif
