/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Exécutable de la Station (lot A, tranche 2, point 7) : analyse des arguments de
 * crates/station/src/lib.rs (`main`), commandes hors service, écriture de la configuration
 * comme `toml::to_string_pretty`, parties de l'assistant de mise en route (setup.rs :
 * `build_config`, `write_files`, `add_receiver`) et appairage initial (enrollment.rs). */
#ifndef ST_CLI_H
#define ST_CLI_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_json.h"
#include "../../engine/src/ge_text.h"

/* ---- Erreur à la manière d'anyhow ---------------------------------------------------------- */
/* Message, puis ses causes (`context`) : écrite comme `{:?}` (« msg\n\nCaused by:\n    … ») ou
 * `{:#}` (« msg: cause: … »). */
typedef struct {
    ge_ds msg;
    ge_ds *cause;
    size_t n;
} st_err;
void st_err_free(st_err *e);
void st_err_set(st_err *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Nouveau message au-dessus de l'actuel (`.context(…)`). */
void st_err_context(st_err *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* `std::io::Error` d'un errno (« No such file or directory (os error 2) »). */
void st_err_io(st_err *e, int err);
void st_err_debug(ge_ds *d, const st_err *e);
void st_err_alt(ge_ds *d, const st_err *e);
/* `Error: {:?}` sur la sortie d'erreur, comme `main() -> anyhow::Result<()>`. */
void st_err_print(const st_err *e);

/* ---- Arguments (`main`) ------------------------------------------------------------------ */
typedef enum {
    ST_CLI_RUN = 0,      /* service, ou assistant de mise en route sans configuration */
    ST_CLI_VERSION,      /* --version */
    ST_CLI_USAGE,        /* argument inconnu : usage, code 2 */
    ST_CLI_ERROR,        /* erreur d'analyse (err) */
    ST_CLI_SIMULATE,     /* --simulate-* */
    ST_CLI_RESET_PASSWORD,
    ST_CLI_SEPTENTRIO_LOGIN,
    ST_CLI_BACKUP_KEYGEN,
    ST_CLI_BACKUP_READ,
    ST_CLI_BACKUP_NOW,
    ST_CLI_UPGRADE,
    ST_CLI_IMPORT,
    ST_CLI_PRINT_PROFILE,
    ST_CLI_RESTORE_PROFILE,
    ST_CLI_APPLY_PROFILE,
    ST_CLI_ENROLL,
    ST_CLI_CHECK,
    ST_CLI_ADD,
} st_cli_action;

typedef struct {
    st_cli_action action;
    const char *config; /* chemin de la configuration */
    const char *enrollment;
    unsigned enrollment_attempts; /* 0 : non donné */
    bool check, add;
    const char *profile, *apply_model, *diff_model, *restore, *port, *import, *upgrade, *tcp, *expect_version;
    uint32_t baud;
    bool yes, persist, replace, force, reset_password, backup_now;
    const char *const *simulate; /* argv à partir de --simulate-… */
    size_t n_simulate;
    const char **devices;
    size_t n_devices;
    const char *rtcm_ready, *enabled, *septentrio_login, *backup_keygen;
    bool backup_write;
    const char *backup_archive, *identity, *restore_to;
    const char *device; /* --upgrade-firmware, --restore-profile, --apply-profile : seul --device */
} st_cli_args;

/* Analyse comme `main` (variables STATION_CONFIG et STATION_ADD_RECEIVER lues par l'appelant et
 * données ici) ; rend l'action (err rempli pour ST_CLI_ERROR). `a->devices` à libérer par
 * st_cli_args_free. */
st_cli_action st_cli_parse(int argc, char *const *argv, const char *config_env, bool add_env, st_cli_args *a,
                           st_err *err);
void st_cli_args_free(st_cli_args *a);
/* Usage (`USAGE` avec `{bin}` remplacé). */
void st_cli_usage(ge_ds *d, const char *bin);

/* ---- Configuration écrite ---------------------------------------------------------------- */
/* `toml::to_string_pretty(&Config)` ; faux : mémoire. */
[[nodiscard]] bool st_config_toml_pretty(const st_config *c, ge_ds *out);

/* ---- Assistant de mise en route (setup.rs, sans réseau) ---------------------------------- */
typedef struct {
    bool tcp;
    char *device; /* serial */
    bool has_baud;
    uint32_t baud;
    char *address; /* tcp */
} st_setup_input;

typedef struct {
    char *host;
    uint16_t port;
    char *mountpoint;
    char *user; /* nullptr : None */
    char *password;
    uint8_t version;
    bool tls;
} st_caster_req;

typedef struct {
    char *name;
    char *update_signing_key;
    st_setup_input input;
    bool has_position;
    double lat, lon, h;
    bool has_station_id;
    uint16_t station_id;
    char *antenna, *frame, *origin;
    st_caster_req caster;
} st_save_req;
void st_save_req_free(st_save_req *r);
void st_caster_req_free(st_caster_req *c);

/* `build_config(r)` : vrai et *out, ou faux et err (`{e:#}`). */
[[nodiscard]] bool st_setup_build_config(const st_save_req *r, st_config *out, ge_ds *err);
/* `add_receiver(config_path, new, edition)` : 0 et *full, *id ; -1 et err (`{e:#}`). new est
 * vidé (sa chaîne passe dans full). */
[[nodiscard]] int st_setup_add_receiver(const char *config_path, st_config *new_cfg, st_mode edition_mode,
                                        st_config *full, char **id, ge_ds *err);
/* `write_files_named(dir, config_name, cfg, password, secret_name)` : 0, ou -1 et err (`{e:#}`).
 * `now_utc` : « %Y-%m-%d %H:%M UTC » de l'en-tête (nullptr : heure courante). */
[[nodiscard]] int st_setup_write_files(const char *dir, const char *config_name, const st_config *cfg,
                                       const char *password, const char *secret_name, const char *now_utc,
                                       ge_ds *err);

/* ---- Commandes de l'exécutable ----------------------------------------------------------- */
/* Service (`run`) : fourni par l'exécutable. */
typedef int (*st_cli_serve_fn)(const char *config);
/* `main` : code de sortie. master : édition Master. */
int st_cli_main(int argc, char **argv, bool master, st_cli_serve_fn serve);
/* Programme unique (propre au C, une seule Station) : l'édition d'origine n'est plus compilée ;
 * `master_of(argv0, config)` la donne une fois les arguments lus (st_provenance.h), puis tout se
 * passe comme `st_cli_main(…, master, …)`. *master_out (facultatif) reçoit la valeur retenue. */
typedef bool (*st_cli_master_fn)(const char *argv0, const char *config);
int st_cli_main_unique(int argc, char **argv, st_cli_master_fn master_of, st_cli_serve_fn serve);

#endif
