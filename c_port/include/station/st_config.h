/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/config.rs : `station.toml` (Config et ses parties, avec les
 * structures de configuration des modules de la tranche 2 qu'il contient : hub::HubConfig,
 * backup::BackupConfig, notify::NotifyConfig, snmp::SnmpConfig, mode::Mode). Lecture comme
 * `toml::from_str::<Config>` (serde : deny_unknown_fields, valeurs par défaut, enums à étiquette
 * interne `kind` avec `flatten`, `[hub]` ou `[[hub]]`), écriture JSON comme
 * `serde_json::to_string(&Config)`, et méthodes pures (labels, filtres, position ECEF…).
 *
 * Chaînes : possédées, nullptr pour None. */
#ifndef ST_CONFIG_H
#define ST_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_toml.h"

#define ST_CONFIG_VERSION 1u
#define ST_DEFAULT_TAGLINE "La Source Ntrip de Centipède RTK"
#define ST_MAX_STATION_OUTPUTS 3u

/* ST_MODE_AUTO (propre au C, programme unique, jamais écrit dans station.toml ni lu) : mode d'une
 * Station sans clé `mode` qui ne vient pas d'une Master : pro dès deux récepteurs
 * (st_config_receivers), simple sinon. Seul st_config_mode le résout. */
typedef enum { ST_MODE_NONE = 0, ST_MODE_SIMPLE, ST_MODE_PRO, ST_MODE_AUTO } st_mode;
typedef enum { ST_ROLE_RECEIVER = 0, ST_ROLE_EPHEMERIS } st_input_role;
typedef enum { ST_ANT_DECLARED = 0, ST_ANT_NULL } st_antenna_profile;
typedef enum { ST_RINEX_HOURLY = 0, ST_RINEX_DAILY } st_rinex_period;

typedef struct {
    char *password_file, *password_env;
} st_secret;

typedef enum { ST_IN_SERIAL, ST_IN_TCP, ST_IN_FILE, ST_IN_NTRIP, ST_IN_CHAIN } st_input_kind;
typedef struct {
    st_input_kind kind;
    char *device;  /* serial */
    uint32_t baud; /* serial */
    char *address; /* tcp */
    char *path;    /* file */
    bool realtime, repeat;
    char *host; /* ntrip */
    uint16_t port;
    char *mountpoint, *user;
    st_secret secret;
    bool tls;
    char *ca_file;
    char *id; /* chain */
    st_input_role role;
} st_input;

/* Valeurs de `msm` d'une sortie NTRIP, dans l'ordre de `msm_profile`. */
#define ST_MSM_PROFILES 4
extern const char *const st_msm_profiles[ST_MSM_PROFILES];
typedef enum { ST_OUT_NTRIP, ST_OUT_NTRIP_CASTER, ST_OUT_SERIAL, ST_OUT_TCP_SERVER, ST_OUT_FILE, ST_OUT_RINEX } st_output_kind;
typedef struct {
    st_output_kind kind;
    bool rover_check; /* GET de contrôle anonyme, désactivé par défaut */
    bool enabled;
    char *host; /* ntrip */
    uint16_t port;
    char *mountpoint;
    uint8_t version; /* ntrip */
    char *user;
    st_secret secret;
    char *name;
    uint16_t *drop_types, *keep_types;
    size_t n_drop, n_keep;
    st_antenna_profile antenna;
    unsigned msm_profile; /* 0 original, bit 0 MSM4, bit 1 une époque par seconde */
    bool tls;
    char *ca_file;
    char *listen; /* ntrip_caster, tcp_server */
    bool auto_description; /* caster local seulement, éteinte d'origine */
    uint64_t max_clients;
    char *device; /* serial */
    uint32_t baud;
    char *dir; /* file, rinex */
    uint32_t keep_days;
    char *rinex_version;
    st_rinex_period period;
    double interval_s;
    bool gzip, hatanaka;
    char *marker, *push;
} st_output;

typedef struct {
    uint16_t station_id;
    bool has_ecef, has_llh, has_antenna_height, has_pco;
    double ecef[3], llh[3], antenna_height_m, antenna_pco_l1_neu_mm[3];
    char *frame, *origin, *antenna, *antenna_serial, *receiver, *firmware, *receiver_serial, *antenna_group;
    uint64_t inject_every_s;
    bool glonass_aligned; /* glonass_biases = "aligned" */
} st_station_rewrite;

typedef struct {
    char *id;
    bool enabled;
    bool quarantaine; /* posé par st_secours.c, jamais lu dans le fichier : rien ne sort vers une autre chaîne non plus */
    st_input *inputs;
    size_t n_inputs;
    uint64_t failover_after_s;
    bool has_station;
    st_station_rewrite station;
    uint16_t *drop_types, *keep_types; /* filter */
    size_t n_drop, n_keep;
    st_output *outputs;
    size_t n_outputs;
    bool has_complete;
    char **complete_from;
    size_t n_complete_from;
    bool has_monitor;
    char *monitor_reference;
} st_pipeline;

typedef struct {
    char *url, *ca_file, *token_file, *pipeline;
    bool telemetry, events, reports, metadata, update;
    uint64_t update_min_uptime_s;
    char *update_signing_key, *update_key_history;
    bool receiver_updates;
    char *receiver_target;
    bool has_receiver_baud;
    uint32_t receiver_baud;
} st_hub_config;

typedef struct {
    char *dir, *remote;
    char **recipients;
    size_t n_recipients;
    uint32_t every_h;
    uint64_t keep;
} st_backup_config;

typedef struct {
    char *ntfy, *ntfy_token_file, *webhook, *webhook_token_file, *telegram_chat_id, *telegram_token_file;
    char *email_to, *email_smtp, *email_user, *email_password_file, *email_from;
    char *min_level;
    uint64_t quiet_s;
    bool resolved;
} st_notify_config;

typedef struct {
    char *listen, *community_file, *community_env, *root_oid;
    uint32_t max_rate;
} st_snmp_config;

typedef struct {
    st_mode mode;
    uint32_t version;
    /* [station] */
    char *name, *tagline;
    bool has_auto_receivers, auto_receivers;
    char *update_signing_key;
    /* [api] */
    char *listen, *api_user, *api_password_file;
    bool admin_without_code, local_without_code;
    st_pipeline *pipelines;
    size_t n_pipelines;
    st_hub_config *hub;
    size_t n_hub;
    bool has_backup, has_notify, has_snmp;
    st_backup_config backup;
    st_notify_config notify;
    st_snmp_config snmp;
} st_config;

/* `Config::parse(text)` (toml::from_str) : faux si refusé (« station.toml invalide »). */
[[nodiscard]] bool st_config_parse(const char *text, size_t n, st_config *out);
void st_config_free(st_config *c);
/* `serde_json::to_string(&Config)`. */
void st_config_json(ge_ds *d, const st_config *c);

/* Méthodes pures. */
/* `StationInfo::tagline` (texte taillé, ou ST_DEFAULT_TAGLINE). */
void st_config_tagline(ge_ds *d, const st_config *c);
st_mode st_config_mode(const st_config *c, st_mode edition_mode);
/* Récepteurs physiques : chaque entrée de rôle récepteur, hors NTRIP et hors `chain`. */
size_t st_config_receivers(const st_config *c);
/* Propre au C (programme unique) : mode de l'édition d'origine. Master : pro ; Station : simple,
 * ou ST_MODE_AUTO quand le programme unique l'a demandé (st_mode_auto_set, une fois au
 * démarrage). Les essais de parité ne le demandent jamais : ils gardent le comportement du Rust. */
st_mode st_edition_mode(bool master);
void st_mode_auto_set(bool on);
/* Écart voulu avec l'oracle Rust (16/12/2026) : plus de mode simple/pro. st_config_mode et
 * st_edition_mode rendent toujours ST_MODE_PRO. Avec `on`, ils retrouvent le comportement hérité de
 * l'oracle ; usage réservé aux essais de parité (docs/migration-c/ecarts-station-tout-pro.md). Même
 * usage pour le secours d'une autre antenne : voir st_router dans st_route.h. */
void st_mode_herite_set(bool on);
bool st_mode_herite(void);
bool st_station_position_ecef(const st_station_rewrite *s, double out[3]);
bool st_station_declares_hardware(const st_station_rewrite *s);
bool st_filter_passes(const uint16_t *drop, size_t nd, const uint16_t *keep, size_t nk, uint16_t t);
bool st_secret_is_set(const st_secret *s);
st_input_role st_input_role_of(const st_input *i);
void st_input_label(ge_ds *d, const st_input *i);
bool st_output_enabled(const st_output *o);
const char *st_output_kind_name(const st_output *o);
void st_output_label(ge_ds *d, const st_output *o);
/* `Secret::load(base)` : 1 et le secret dans out (libérer par st_secret_free), 0 (None), -1 et
 * err (texte `Display` de l'erreur). */
int st_secret_load(const st_secret *s, const char *base, ge_ds *out, ge_ds *err);
/* `warn_if_readable_by_others` (config.rs) : avant de lire un fichier de secret dont le mode laisse
 * un droit au groupe ou aux autres (mode & 077), `Secret::load` avertit, cible
 * « station_core::config », « le fichier de secret … est lisible par d'autres comptes (chmod 600
 * conseillé) ». L'exécutable donne ici ce qui écrit l'avertissement (journal, rapport au hub) ;
 * sans cela (bibliothèque seule, essais), rien n'est écrit. */
typedef void (*st_secret_warn_fn)(const char *target, const char *message);
void st_secret_set_warn(st_secret_warn_fn f);
/* Même lecture, erreur au texte `{:#}` (cause comprise : « … : No such file or directory (os error 2) »). */
int st_secret_load_chain(const st_secret *s, const char *base, ge_ds *out, ge_ds *err);
void st_secret_free(ge_ds *d);
/* `tls_ca(base, ca_file)` : 1 et les octets, 0 (None), -1 et err. */
int st_tls_ca(const char *base, const char *ca_file, ge_ds *out, ge_ds *err);
/* `Config::load(path)` : 0, ou -1 et err. */
int st_config_load(const char *path, st_config *out, ge_ds *err);
/* Dossiers des sorties en fichiers. */
size_t st_config_file_output_dirs(const st_config *c, const char **out, size_t cap);

#endif
