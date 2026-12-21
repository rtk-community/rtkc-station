/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/system.rs (lot A, tranche 2, point 6) : journal de la station gardé en
 * mémoire (couche `tracing` `LogLayer`, 2 000 événements, codes masqués), filtres et texte du
 * journal, demande de redémarrage ou d'extinction de la machine, page « Système » (`info`),
 * chien de garde systemd (`sd_notify`, `WatchdogKeepalive`), QR code SVG.
 *
 * Le journal est global comme `system::LOGS`. `st_log` est la façon d'écrire un événement en C
 * (équivalent des macros `tracing::warn!`…) : filtré comme `EnvFilter` (variable RUST_LOG,
 * sous-ensemble : niveau seul et `cible=niveau`, défaut « info »), gardé masqué, recopié sur la
 * sortie d'erreur. */
#ifndef ST_SYSTEM_H
#define ST_SYSTEM_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_json.h"

#define ST_LOG_MAX 2000

/* ---- Journal ----------------------------------------------------------------------------- */
/* `str::to_lowercase` complet (règle du sigma final comprise). Entrée UTF-8 valide. */
void st_str_lower_full(ge_ds *d, const char *s, size_t n);

/* Ajoute un événement tel que `LogLayer::on_event` le garde (sans filtre) : `at_utc` donné
 * (nullptr : maintenant, à la ms, `Z`), niveau en minuscules (« warn »…), cible, message masqué
 * par `system::redact`. Faux si mémoire épuisée. */
[[nodiscard]] bool st_log_push(const char *at_utc, const char *level, const char *target, const char *message);
/* Vide le journal (essais, fin du programme). */
void st_log_clear(void);
/* Événement de la station (filtré par RUST_LOG) : `level` parmi error, warn, info, debug, trace. */
[[gnu::format(printf, 3, 4)]] void st_log(const char *level, const char *target, const char *fmt, ...);
/* Le filtre (RUST_LOG, sous-ensemble d'EnvFilter) laisse-t-il passer ce niveau pour cette cible ? */
bool st_log_enabled(const char *level, const char *target);
/* Relit RUST_LOG (au démarrage). */
void st_log_init(void);

/* `logs(n, min_level, contains)` : tableau JSON (possédé) des derniers événements. */
[[nodiscard]] sj *st_logs(size_t n, const char *min_level, const char *contains, size_t contains_len);
/* `logs_text()`. */
void st_logs_text(ge_ds *d);

/* ---- Machine ----------------------------------------------------------------------------- */
/* Service système des demandes de redémarrage : rtkc-station-power.path depuis le renommage rtkc
 * (install.sh, Alias= de l'ancien nom) ; l'ancien fichier rtkc-station-power.path (Station
 * installée avant) est toujours reconnu. */
#define ST_POWER_HELPER_PATH "/etc/systemd/system/rtkc-station-power.path"
#define ST_POWER_HELPER_PATH_ANCIEN "/etc/systemd/system/rtkc-station-power.path"
/* `power_helper_installed()` (chemin donné pour les essais : nullptr = celui du service, sous son
 * nouveau ou son ancien nom). */
bool st_power_helper_installed(const char *path);
/* Vrai si l'unité `nouveau` ou, à défaut, `ancien` existe (renommage rtkc ; ancien peut être nul). */
bool st_unite_installee(const char *nouveau, const char *ancien);
/* `request_power(state_dir, what)` : vrai, ou faux et le texte de l'erreur (`{e:#}`) dans err. */
[[nodiscard]] bool st_request_power(const char *state_dir, const char *what, size_t what_len, const char *helper,
                                    ge_ds *err);

/* ---- Page Système ------------------------------------------------------------------------ */
typedef struct {
    const char *state_dir, *config_path;
    const char *edition_code, *edition_name;
    const char *version;
    int64_t started_ms, now_ms;
    const sj *last_restart; /* lifecycle::view() (nullptr : null) */
} st_system_ctx;
/* `info(state_dir, config_path, edition, started_ms)`. */
[[nodiscard]] sj *st_system_info(const st_system_ctx *c);
/* `watchdog_info()`. */
[[nodiscard]] sj *st_watchdog_info(void);

/* ---- systemd ----------------------------------------------------------------------------- */
/* `sd_notify(state)` : un datagramme sur NOTIFY_SOCKET (chemin, ou `@` abstrait). */
void st_sd_notify(const char *state);
/* `notify_socket(path, state)`. */
void st_notify_socket(const char *path, const char *state);
/* `WatchdogKeepalive::start_on(socket, every)` : battement sur la boucle ; nullptr sans socket. */
typedef struct st_keepalive st_keepalive;
[[nodiscard]] st_keepalive *st_keepalive_start(struct event_base *base, const char *socket, int64_t every_ms);
void st_keepalive_stop(st_keepalive *k);

/* ---- QR code ----------------------------------------------------------------------------- */
/* `qr_svg(data)` : SVG alloué, ou nullptr (données trop longues, mémoire). */
[[nodiscard]] char *st_qr_svg(const char *data, size_t n);

#endif
