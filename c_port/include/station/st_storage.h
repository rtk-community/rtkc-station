/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de crates/storage_inventory.rs (partie de la Station : `collect`, `enrich_smart`,
 * `smart_health`, `kind`, `unescape`) et de crates/storage_control.rs + local_control.rs
 * (`POST /api/system/storage` : commande validée, demande au contrôleur local par socket Unix,
 * réponse expurgée). Inventaire en lecture seule : ni numéro de série ni UUID. */
#ifndef ST_STORAGE_H
#define ST_STORAGE_H

#include <time.h>
#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_json.h"
#include "station/st_serde.h"

typedef struct {
    const char *label;
    const char *path;
} st_storage_path;

/* `mounts` est au format /proc/self/mountinfo. Table illisible ou vide : inventaire indisponible. */
[[nodiscard]] sj *st_storage_collect(const char *sys, const char *mounts, const char *root,
                                     const st_storage_path *important, size_t n);
/* `smart_health(bytes, code)`. */
const char *st_smart_health(const char *bytes, size_t n, int code);
/* `kind(sys)` d'un dossier `<sys>/block/<nom>`. */
const char *st_storage_kind(const char *dir);
/* `unescape(s)`. */
void st_storage_unescape(ge_ds *d, const char *s, size_t n);
/* `enrich_smart(report, native)` : smartctl (`smartctl` : chemin du programme, nullptr =
 * /usr/sbin/smartctl), 8 s en tout, 2 s par disque. */
/* realpath qui n'attend pas un disque muet : 1 fait (dans `reel`, PATH_MAX octets), 0 refusé, -1 pas de réponse.
 * `fin` : échéance commune à plusieurs demandes, donnée par st_storage_echeance. */
void st_storage_echeance(struct timespec *fin);
int st_storage_realpath(const char *path, char *reel, const struct timespec *fin);

void st_storage_enrich_smart(sj *report, bool native, const char *smartctl);

/* ---- storage_control.rs ------------------------------------------------------------------ */
typedef struct {
    char *command;
    bool has_dataset, has_target, has_plan_token, has_confirmed;
    char *dataset, *target, *plan_token;
    bool confirmed;
} st_storage_cmd;
void st_storage_cmd_free(st_storage_cmd *c);
/* `Command::body()` : corps JSON, ou nullptr (commande invalide). */
[[nodiscard]] sj *st_storage_cmd_body(const st_storage_cmd *c);
/* `safe_reply(command, v)` : nullptr si refusée. */
[[nodiscard]] sj *st_storage_safe_reply(const char *command, const sj *v);
/* `request(c)` : demande au contrôleur (`HOST_MAINTENANCE_SOCKET`) ; nullptr si refusée,
 * incertaine ou en échec (le Rust répond alors 409 sans détail). */
[[nodiscard]] sj *st_storage_request(const st_storage_cmd *c);
/* `local_control::request_at(env, body)` : réponse (`ok` vrai) ou nullptr ; texte dans err. */
[[nodiscard]] sj *st_local_control(const char *environment, const sj *body, ge_ds *err);
/* Réponse lue du contrôleur (une ligne JSON, `ok` vrai) : objet, ou nullptr et texte dans err. */
[[nodiscard]] sj *st_local_control_reply(const char *b, size_t n, ge_ds *err);

/* Corps des routes (extracteur `Json<T>`, st_serde.h) : `StorageAction` (champs `code`
 * IgnoredAny, `request` : `Command`, deny_unknown_fields aux deux niveaux) et `ActionOnly`
 * (`/api/system/restart`, `/api/system/power`, défini dans st_api.c). */
extern const sf_field ST_STORAGE_CMD[5];
extern const sf_field ST_STORAGE_ACTION[2];
extern const sf_nested ST_STORAGE_NEST[1];
extern const sf_field ST_ACTION_ONLY[1];

#endif
