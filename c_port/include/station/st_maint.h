/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/maintenance.rs et de `setup::Maintenance` (lot A, tranche 2, point 4) :
 * maintenance du récepteur depuis la page de la station en service. Le propriétaire ouvre la
 * maintenance d'une chaîne : l'entrée est mise en pause (port refermé), un jeton de dix
 * caractères est remis pour les opérations sur le récepteur (`X-Setup-Code`), sur le seul port
 * de la chaîne ; elle se referme d'elle-même après 20 minutes sans prolongation (chien de garde
 * toutes les 5 s sur la boucle libevent), jamais au milieu d'une opération. */
#ifndef ST_MAINT_H
#define ST_MAINT_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_json.h"

#define ST_MAINT_TIMEOUT_S 1200u

typedef struct st_maint st_maint;

/* `InputCtl::find(pipeline, idx)` puis `pause()` / `resume()` : faux si l'entrée est inconnue. */
typedef bool (*st_maint_input_fn)(void *arg, const char *pipeline, size_t idx);

/* `Maint::new` (+ chien de garde sur base si non nul). nullptr si mémoire épuisée. */
[[nodiscard]] st_maint *st_maint_new(struct event_base *base);
void st_maint_free(st_maint *m);
void st_maint_set_inputs(st_maint *m, st_maint_input_fn pause, st_maint_input_fn resume, void *arg);

/* `open(cfg, active, pipeline, input)` : JSON de la réponse, ou nullptr et err (texte `{:#}`). */
[[nodiscard]] sj *st_maint_open(st_maint *m, const st_config *cfg, bool has_active, size_t active, const char *pipeline,
                                bool has_input, size_t input, ge_ds *err);
bool st_maint_token_ok(st_maint *m, const char *given);
bool st_maint_busy(st_maint *m);
/* `extend()` : faux si aucune maintenance (None). */
bool st_maint_extend(st_maint *m, uint64_t *secs);
/* `close(why)` : faux et err si occupée ou fermée. */
bool st_maint_close(st_maint *m, const char *why, ge_ds *err);
/* `flash(file_name, bytes, expect_version)` (maintenance.rs, point 5) : mise à jour du firmware en
 * tâche de fond (`receiver_job::flash_local` dans un fil, suivi par `status`). Réponse JSON, ou
 * nullptr et err (texte `{:#}`). bytes est copié. */
[[nodiscard]] sj *st_maint_flash(st_maint *m, const char *config_dir, const char *file_name, const uint8_t *bytes,
                                 size_t n, const char *expect_version, ge_ds *err);
[[nodiscard]] sj *st_maint_status(st_maint *m);

/* ---- setup::Maintenance (routes /api/setup/… de la station en service) ------------------- */
/* `check(app, headers)` : 0 si le code `X-Setup-Code` (nullptr : absent) est le bon ; sinon le
 * statut HTTP (403, 429) avec le code et le texte de l'erreur. */
int st_maint_setup_check(st_maint *m, const char *header, const char **code, const char **msg);
/* `allowed(app, input)` : vrai si l'entrée désignée (série : device, TCP : address) est celle
 * de la maintenance (ou si aucune n'est imposée). */
/* Le réglage conseillé ne peut viser que le port série suspendu, à son débit actuel. */
/* Une maintenance demandée par l'Accueil doit démarrer rapidement. */
[[nodiscard]] bool st_maint_quick_deadline(st_maint *m, sj *opening);
bool st_maint_configure_target(const st_maint *m, const char *device, uint32_t baud);
bool st_maint_setup_allowed(st_maint *m, bool serial, const char *device_or_address);
/* Opération longue sur le récepteur (aperçu, envoi, retour arrière) : `rx_busy`. */
bool st_maint_rx_try_lock(st_maint *m);
void st_maint_rx_unlock(st_maint *m);
/* `set(None)` arrête aussi la moyenne de position en cours : appelé à la fermeture. */
void st_maint_set_on_close(st_maint *m, void (*fn)(void *arg), void *arg);

#endif
