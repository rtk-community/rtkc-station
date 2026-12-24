/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/etats.rs (journal des changements d'état, `journal-etats.jsonl`, 500
 * lignes au plus) et de station-core/src/lifecycle.rs (cause du dernier redémarrage,
 * `etat-programme.json`). L'instant courant est donné par l'appelant (`*_at`) ou lu sur
 * l'horloge (`st_now_ms`, `st_rfc3339`). La boucle `etats::run` (instantané de l'état partagé,
 * toutes les 10 s) est à la tranche 2 (`st_etats_tick`, st_loops.h) : une coupure courte de la
 * liaison au hub, rétablie seule, y tient une seule ligne (`record_brief`). */
#ifndef ST_ETATS_H
#define ST_ETATS_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_json.h"

#define ST_ETATS_FILE "journal-etats.jsonl"
#define ST_ETATS_MAX 500

/* Horloge : ms Unix, et `chrono::Utc::now().to_rfc3339()` d'un instant (s, ns). */
int64_t st_now_ms(void);
void st_rfc3339(ge_ds *d, int64_t secs, uint32_t nanos);

/* `read(base, n)` : tableau JSON (possédé) des n dernières entrées. */
[[nodiscard]] sj *st_etats_read(const char *base, size_t n);
/* `record` : `id_ms` et `at_utc` sont l'instant d'inscription. Rend vrai si inscrit. */
bool st_etats_record_at(const char *base, const char *subject, const char *level, const char *title,
                        const char *reason, const char *cause, const char *todo, const char *link /* nullable */,
                        int64_t id_ms, const char *at_utc);
bool st_etats_record(const char *base, const char *subject, const char *level, const char *title, const char *reason,
                     const char *cause, const char *todo, const char *link);
bool st_etats_record_event_at(const char *base, const char *subject, const char *level, const char *title,
                              const char *reason, const char *cause, const char *todo, int64_t id_ms,
                              const char *at_utc);
/* `record_since` : comme `record`, avec le vrai début de l'état (`since_utc`) s'il est connu. */
bool st_etats_record_since_at(const char *base, const char *subject, const char *level, const char *title,
                              const char *reason, const char *cause, const char *todo,
                              const char *link /* nullable */, bool has_since, int64_t since_ms, int64_t id_ms,
                              const char *at_utc);
bool st_etats_record_since(const char *base, const char *subject, const char *level, const char *title,
                           const char *reason, const char *cause, const char *todo, const char *link,
                           bool has_since, int64_t since_ms);
/* `record_brief` : coupure courte rétablie seule, une ligne de niveau `good` écrite au retour. */
bool st_etats_record_brief(const char *base, const char *subject, const char *title, const char *reason,
                           const char *cause, int64_t since_ms, int64_t now_ms);
/* `last_level(base, subject)` : niveau de la dernière entrée du sujet (possédé), nullptr si aucune. */
[[nodiscard]] char *st_etats_last_level(const char *base, const char *subject);

#define ST_ETATS_BRIEF_TITLE "Coupure courte de la liaison au hub, rétablie seule"
#define ST_ETATS_BRIEF_MS 120000
#define ST_ETATS_STEP_MS 10000
/* `network_evidence(snap)` : 1 (Some(true)), 0 (Some(false)), -1 (None). */
int st_etats_network_evidence(const sj *snapshot);

typedef struct {
    const char *level; /* good, warn, crit */
    const char *title;
    const char *cause;
    const char *todo;
    const char *link;
} st_hub_meaning;
/* `hub_meaning(states, error, network)` : faux pour None ; `network` comme
 * `st_etats_network_evidence`. */
bool st_etats_hub_meaning(const char *const *states, size_t n, const char *error /* nullable */, int network,
                          st_hub_meaning *out);

/* ---- lifecycle.rs ------------------------------------------------------------------------ */
#define ST_LIFECYCLE_FILE "etat-programme.json"

typedef struct {
    char *version;
    int64_t started_ms;
    bool has_exit_ms;
    int64_t exit_ms;
    char *exit_cause; /* nullable */
} st_run;

typedef struct {
    const char *kind; /* first_start, requested, update, machine_reboot, unexpected */
    char *cause;
    bool has_previous_exit_ms;
    int64_t previous_exit_ms;
    char *previous_version; /* nullable */
} st_last_restart;

void st_run_free(st_run *r);
void st_last_restart_free(st_last_restart *l);
/* Lecture `serde_json::from_slice::<Run>` (faux si refusé). */
[[nodiscard]] bool st_run_parse(const char *p, size_t n, st_run *out);
/* `serde_json::to_vec_pretty(&Run)`. */
void st_run_json_pretty(ge_ds *d, const st_run *r);
/* `classify(prev, version, boot_ms)` (privée en Rust). */
[[nodiscard]] bool st_lifecycle_classify(const st_run *prev /* nullable */, const char *version, bool has_boot,
                                         int64_t boot_ms, st_last_restart *out);
/* JSON serde de LastRestart. */
void st_last_restart_json(ge_ds *d, const st_last_restart *l);
/* `machine_boot_ms` à partir du texte de /proc/stat. */
bool st_lifecycle_boot_ms(const char *proc_stat, size_t n, int64_t *out);
/* `start(state_dir, started_ms)` : lit l'état précédent, classe (rendu dans *last), écrit le
 * nouvel état. `version` : version du programme. */
[[nodiscard]] bool st_lifecycle_start(const char *state_dir, int64_t started_ms, const char *version,
                                      st_last_restart *last);
/* Partie « note la cause » de `exit` (sans quitter) : relit et réécrit l'état. */
void st_lifecycle_note_exit(const char *state_dir, int64_t now_ms, const char *cause);
/* `fmt_ms` : « 21/11/2026 à 05:30 » (heure locale), « ? » hors domaine. */
void st_lifecycle_fmt_ms(ge_ds *d, int64_t ms);
/* `recent_unexpected` sur un LastRestart donné. */
bool st_lifecycle_recent_unexpected(const st_last_restart *l, int64_t started_ms, int64_t now_ms);

#endif
