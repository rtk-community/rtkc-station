/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/update.rs (mise à jour de la Station par le hub, contrat 17) : lecture
 * et contrôle du plan (signature Ed25519 du manifeste avec la clé épinglée, SemVer 1.0.28,
 * taille, SHA-256), bascule A/B dans `<base_dir>/bin/`, marqueurs `pending.json` et
 * `rollback.json`, archivage dans `bin/history/`. Lot A, tranche 2, point 5.
 *
 * Les erreurs sont rendues dans err au texte `{:#}` du Rust (anyhow, std::io::Error). */
#ifndef ST_UPDATE_H
#define ST_UPDATE_H

#include "station/st_version.h"

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_json.h"
#include "station/st_keyrot.h"
#include "../../engine/src/ge_text.h"

/* Code de sortie après bascule : « relance-moi ». */
#define ST_UPD_EXIT_RESTART 75
/* Budget local des téléchargements (Station et récepteur). */
#define ST_UPD_MAX_BINARY_BYTES (128ull * 1024 * 1024)
/* Version de ce programme (st_version.h, depuis station/VERSION). */
#define ST_UPD_VERSION ST_VERSION

/* `identity(edition)` : « station »/« master » et « <arch>-<gnu|musl> ». */
const char *st_upd_identity(bool master, char arch[32]);
/* SHA-256 en hexadécimal minuscule (65 octets avec le NUL). */
void st_upd_sha256_hex(const void *p, size_t n, char out[65]);
/* `canonical(v)` et `verify(public, manifest, signature)` : st_update_canonical et
 * st_update_verify (station/st_keyrot.h). */
/* `public_key_valid`. */
bool st_upd_public_key_valid(const char *key, size_t n);

/* SemVer 1.0.28 : `Version::parse`, puis `cmp_precedence` (-1, 0, 1). */
typedef struct {
    uint64_t major, minor, patch;
    const char *pre; /* dans le texte d'origine (non NUL-terminé), longueur pre_n ; 0 : aucune */
    size_t pre_n;
} st_semver;
bool st_semver_parse(const char *s, size_t n, st_semver *out);
int st_semver_cmp_precedence(const st_semver *a, const st_semver *b);

/* `check_announce(body, pinned_key, edition, arch, current_version)` : vrai si accepté, sinon le
 * texte de l'erreur dans err. */
bool st_upd_check_announce(const sj *body, const char *key, const char *edition, const char *arch,
                           const char *current, ge_ds *err);
/* Livraison du hub, contrôlée avant tout accord ou téléchargement (contrat 17). */
bool st_upd_check_delivery(const sj *body, const char *key, const char *edition, const char *arch,
                           const char *current, ge_ds *err);
/* `check_binary(bytes, manifest)`. */
bool st_upd_check_binary(const uint8_t *p, size_t n, const sj *manifest, ge_ds *err);
/* `version_name_ok`. */
bool st_upd_version_name_ok(const char *v, size_t n);

/* `read_json(path)` : objet JSON d'un fichier ordinaire de 64 Kio au plus, lu sans suivre de lien
 * ni attendre (FIFO) ; nullptr sinon. */
[[nodiscard]] sj *st_upd_read_json(const char *path);

/* Copie de l'exécutable en cours (`File::open(current_exe())`) : fd en lecture ou -errno. */
typedef int (*st_upd_snapshot_fn)(void *ctx);
/* `apply(base_dir, version, bytes, pending)` (instantané : l'exécutable en cours si snap est
 * nullptr). Vrai si la bascule est faite. */
[[nodiscard]] bool st_upd_apply(const char *base_dir, const char *version, size_t vn, const uint8_t *bytes, size_t n,
                                const sj *pending, st_upd_snapshot_fn snap, void *ctx, ge_ds *err);
/* `archive(base_dir, name, v)` : name « pending » ou « rollback ». */
[[nodiscard]] bool st_upd_archive(const char *base_dir, const char *name, const sj *v, ge_ds *err);
/* `start_state(base_dir)` : marqueurs (possédés, nullptr si absents). `ours` : SHA-256 de
 * l'exécutable en cours (nullptr : calculé). */
void st_upd_start_state(const char *base_dir, const char *ours, sj **pending, sj **rollback);
/* SHA-256 de l'exécutable en cours (/proc/self/exe) ; faux si illisible. */
bool st_upd_self_sha256(char out[65]);

/* `VersionDirectory::versions(base)` : descripteur de `<base>/bin` (créé au besoin, ancêtres
 * ouverts sans suivre de lien), ou -errno. */
int st_upd_versions(const char *base);
/* Raison publique de la suspension des mises à jour, ou nullptr. */
const char *st_upd_suspension(void);
/* `uuid::Uuid::new_v4()` en texte. */
void st_upd_uuid4(char out[37]);

/* La porte des écritures de configuration (`settings::WritePermit`) est st_write_permit_acquire
 * et st_write_permit_release (station/st_settings.h). */

/* `launcher_guard(arguments)` (--launcher-guard) : verrou des mises à jour pris, versions
 * `current` et `previous` retenues, dossier `history`, puis `/bin/bash script --native-guarded …`
 * à la place du programme. Ne revient que sur erreur : -1 et le texte dans err. */
int st_upd_launcher_guard(int argc, char **argv, ge_ds *err);

/* Accord de la Station avant une mise à jour proposée par le hub (propre au C, page Vigie Système ›
 * Mises à jour) : appelé par `update::run` une fois l'annonce vérifiée (signature, édition,
 * architecture, version), avant le téléchargement. Faux : l'offre attend (état « waiting », raison
 * dans *why), sans rapport au hub. Aucun rappel posé (défaut, et banc de parité) : comportement du
 * Rust, l'offre s'installe dans la fenêtre du hub. */
typedef bool (*st_upd_consent_fn)(void *arg, int64_t update_id, const char *version, const char *running, ge_ds *why);
void st_upd_set_consent(st_upd_consent_fn fn, void *arg);

#endif
