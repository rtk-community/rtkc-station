/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rtkbase.rs (lot A, tranche 2, point 4) : reprise d'une base RTKBase
 * (`settings.conf`) en configuration de Station de RTK Community (`station.toml` et mots de passe pour
 * `secrets/`). Fonctions pures : lecture du format, liste des services, import. */
#ifndef ST_RTKBASE_H
#define ST_RTKBASE_H

#include <stddef.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* `Settings` : section → clé → valeur (dernière valeur gardée, comme BTreeMap::insert). */
typedef struct {
    char *k, *v;
} st_rtk_kv;
typedef struct {
    char *name;
    st_rtk_kv *kv;
    size_t n, cap;
} st_rtk_section;
typedef struct {
    st_rtk_section *s; /* triées par nom (ordre des octets) */
    size_t n, cap;
    bool oom;
} st_rtk_settings;

/* `parse_settings(text)`. Faux si mémoire épuisée. */
[[nodiscard]] bool st_rtk_parse_settings(st_rtk_settings *s, const char *text, size_t n);
void st_rtk_settings_free(st_rtk_settings *s);
/* Valeur ou nullptr. */
const char *st_rtk_get(const st_rtk_settings *s, const char *sec, const char *k);

typedef struct {
    bool ntrip[6];
    bool local_caster, rtcm_server, file;
} st_rtk_enabled;
/* `Enabled::parse(list)` : faux et err (texte anyhow) si un service est inconnu. */
[[nodiscard]] bool st_rtk_enabled_parse(st_rtk_enabled *e, const char *list, size_t n, ge_ds *err);

typedef struct {
    const char *id, *path;
} st_rtk_device;
typedef struct {
    bool has_enabled;
    st_rtk_enabled enabled;
    const st_rtk_device *devices; /* identités distinctes */
    size_t n_devices;
    const char *const *rtcm_ready;
    size_t n_rtcm_ready;
    bool master;
    const char *receiver_cfg; /* nullptr : aucun */
    size_t receiver_cfg_n;
} st_rtk_options;

typedef struct {
    char *name, *content; /* content : secret (effacé à la libération) */
} st_rtk_secret;
/* Propre au C : ce que la page doit dire de l'import, un code par avertissement (`muet` faux, dans
 * l'ordre de `warnings`), plus les cas que la ligne de commande ne dit pas (`muet` vrai). `code` vide :
 * aucune action à faire, rien à montrer. `nom` : récepteur, caster ou format concerné, ou nullptr. */
typedef struct {
    const char *code;
    char *nom;
    bool muet;
} st_rtk_code;
typedef struct {
    ge_ds toml;
    st_rtk_secret *secrets;
    size_t n_secrets;
    char **warnings;
    size_t n_warnings;
    st_rtk_code *codes;
    size_t n_codes;
    char **blocking;
    size_t n_blocking;
} st_rtk_import;

/* `import(s, o)` : vrai et imp rempli, sinon faux et err. */
[[nodiscard]] bool st_rtk_import_run(const st_rtk_settings *s, const st_rtk_options *o, st_rtk_import *imp, ge_ds *err);
void st_rtk_import_free(st_rtk_import *imp);

#endif
