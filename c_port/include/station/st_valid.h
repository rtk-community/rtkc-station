/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* `Config::validate` (station-core/src/config.rs) et ses petites dépendances : adresse de socket
 * au sens de Rust (`SocketAddr::from_str`), `backup::check_remote`, `update::public_key_valid`,
 * `{:?}` d'une chaîne (table d'échappement tirée de Rust). */
#ifndef ST_VALID_H
#define ST_VALID_H

#include <stddef.h>

#include "station/st_config.h"

typedef enum {
    ST_VALID_OK = 0,
    ST_VALID_ERR = 1,      /* message dans err (texte `Display` de l'erreur anyhow) */
    ST_VALID_TRANCHE2 = 2, /* rien de faux jusqu'à une section [hub], dont la vérification de
                            * l'historique de clés (key_rotation_state) reste à porter */
} st_valid;

/* `validate(edition)` : `edition_mode` = Mode de l'édition (Station → simple, Master → pro). */
bool st_serial_conflict(const st_config *old, const st_config *cfg, ge_ds *err);
[[nodiscard]] st_valid st_config_validate(const st_config *c, st_mode edition_mode, ge_ds *err);
/* `validate_mode(mode)` (pub(crate) en Rust). */
[[nodiscard]] st_valid st_config_validate_mode(const st_config *c, st_mode mode, ge_ds *err);
/* Propre au C : instant déjà vécu par cette Station (secondes Unix). Une horloge repartie plus tôt compte
 * comme cet instant pour les dates de l'historique des clés. */
void st_config_valid_since(int64_t unix_s);
bool st_rust_socket_addr_ok(const char *s, size_t n);
/* `NotifyConfig::validate`, `BackupConfig::validate` (destinataires age en Bech32),
 * `backup::check_remote` (avec son message), `SnmpConfig::validate` (OID) : vrai, ou faux et err. */
bool st_notify_validate(const st_notify_config *n, ge_ds *err);
bool st_backup_validate(const st_backup_config *b, ge_ds *err);
bool st_backup_check_remote(const char *r, ge_ds *err);
bool st_snmp_validate(const st_snmp_config *c, ge_ds *err);
bool st_rust_ip_addr_ok(const char *s, size_t n);
bool st_check_remote(const char *r);
bool st_public_key_valid(const char *key);
void st_debug_str(ge_ds *d, const char *s, size_t n);

#endif
