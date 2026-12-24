/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Point 6 de la tranche 2 : ce que la Station fait tourner pour pilier.rs, system.rs, backup.rs,
 * agents.rs et diag.rs (état partagé, tâches et boucles libevent), tenu par l'API (st_api.c) et
 * lu par ses routes. Le Rust le lance depuis `lib.rs` (`run_service`, `start`) ; le C le crée
 * avec l'API (`st_api_new`), sur la même boucle. */
#ifndef ST_SD_H
#define ST_SD_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_etats.h"
#include "station/st_json.h"
#include "station/st_monitor.h"

typedef struct st_sd st_sd;

/* `dir` : dossier de la configuration (`base`) ; configuration empruntée. */
[[nodiscard]] st_sd *st_sd_new(struct event_base *base, const st_config *cfg, const char *dir, const char *config_path,
                               int64_t started_ms);
void st_sd_free(st_sd *s);
/* Tâche des agents (`agents::run`) : chaînes lues dans `shared`, machine dans la surveillance
 * `mon` (empruntés, vivants tant que s). */
struct st_shared;
struct st_mon_state;
[[nodiscard]] bool st_sd_start_agents(st_sd *s, const struct st_shared *shared, const struct st_mon_state *mon);

/* ---- pilier.rs --------------------------------------------------------------------------- */
/* `pilier::status()` à l'instant `now`. */
[[nodiscard]] sj *st_sd_pilier_status(st_sd *s, int64_t now);
/* `pilier::conditions()` (pour la surveillance) : tableau alloué de *n conditions. */
[[nodiscard]] bool st_sd_pilier_conditions(st_sd *s, int64_t now, st_mon_cond **out, size_t *n);
/* Trame brute émise par la chaîne `chain` (`raw_tx(chain)`), remise aux contrôles de position
 * qui l'écoutent (essais). */
[[nodiscard]] bool st_sd_pilier_frame(st_sd *s, const char *chain, const uint8_t *raw, size_t n, int64_t now);
/* Contrôles de position lancés (`pilier::run`, un par chaîne surveillée) : leur nombre, la chaîne
 * écoutée par le contrôle k (`reference` : flux de la référence, sinon celui de la chaîne), et la
 * remise d'une trame de ce flux seul (abonnement propre à chaque flux, comme les deux
 * `subscribe()` de `pilier::run`). */
size_t st_sd_pilier_tasks(const st_sd *s);
const char *st_sd_pilier_stream(const st_sd *s, size_t k, bool reference);
[[nodiscard]] bool st_sd_pilier_task_frame(st_sd *s, size_t k, bool reference, const uint8_t *raw, size_t n,
                                           int64_t now);

/* ---- lifecycle / system.rs --------------------------------------------------------------- */
/* `lifecycle::start` a classé le démarrage : gardé (pris) pour `lifecycle::view()`. */
void st_sd_keep_last_restart(st_last_restart *l);
/* `lifecycle::view()` : JSON (emprunté) ou nullptr (null). */
const sj *st_sd_last_restart(void);
/* `lifecycle::recent_unexpected(started_ms, now)` (nullptr si aucun). */
const st_last_restart *st_sd_recent_unexpected(int64_t started_ms, int64_t now);
/* Code de sortie demandé (`lifecycle::exit`, relance) : 0 tant que rien n'est demandé. */
int st_sd_exit_code(void);
/* `lifecycle::exit(code, cause)` sans quitter tout de suite : la cause est notée dans l'état du
 * programme (dossier d'état `state_dir`), la boucle est arrêtée et le programme rend `code`. */
void st_sd_exit(struct event_base *base, const char *state_dir, int code, const char *cause);
/* `std::process::exit(code)` depuis la boucle : rien n'est noté, la boucle est arrêtée et le
 * programme rend `code`. */
void st_sd_exit_now(struct event_base *base, int code);
/* Arrêt demandé par un signal : fin de la boucle. Propre au C : comme les deux sorties ci-dessus,
 * il attend la fin de l'écriture du firmware d'un récepteur (st_firmware_writing, st_settings.h). */
void st_sd_stop(struct event_base *base);
/* Redémarrage demandé (`POST /api/system/restart`) : `exit` dans 2 s. */
[[nodiscard]] bool st_sd_restart_in(st_sd *s, int64_t ms);
/* Battement de la surveillance (monitor.rs, après chaque relevé) : WATCHDOG=1 puis STATUS=…. */
void st_sd_monitor_beat(size_t n_pipes, const st_mon_alerts *alerts);
/* `receiver_job::state_dir(base)` : STATION_BASE_DIR, sinon le dossier de la configuration. */
const char *st_sd_state_dir(const st_sd *s);
/* Propre au C (`POST /api/backup/now`) : -1 sauvegarde non réglée, 0 déjà en cours, 1 lancée,
 * -2 démarrage impossible (`err` dit pourquoi). */
int st_sd_backup_now(st_sd *s, ge_ds *err);
bool st_sd_backup_busy(const st_sd *s);
/* `diag::storage_paths(cfg, base)` : étiquettes et chemins (tableau alloué, chaînes possédées). */
typedef struct {
    const char *label;
    char *path;
} st_sd_path;
[[nodiscard]] bool st_sd_storage_paths(const st_config *cfg, const char *base, st_sd_path **out, size_t *n);
void st_sd_paths_free(st_sd_path *p, size_t n);
/* `GET /api/system` (sans hub_updates ni maintenance, ajoutés par l'API). */
[[nodiscard]] sj *st_sd_system_info(st_sd *s, const char *edition_code, const char *edition_name, int64_t now);

/* ---- Maintenance (maintenance.rs, autre sous-agent) -------------------------------------- */
/* Interface minimale : `status()` et `busy()` de la maintenance du récepteur. Sans maintenance
 * portée : `{"open": false}` et jamais occupée. */
typedef struct {
    sj *(*status)(void *ctx);
    bool (*busy)(void *ctx);
    void *ctx;
} st_sd_maint;
void st_sd_set_maint(st_sd *s, st_sd_maint m);
[[nodiscard]] sj *st_sd_maint_status(st_sd *s);
bool st_sd_maint_busy(st_sd *s);

#endif
