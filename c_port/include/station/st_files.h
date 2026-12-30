/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/archive_dir.rs (dossiers ouverts sans suivre leurs ancêtres, ajout et
 * lecture sans suivre le nom final, publication atomique, purge bornée d'un jour) et de
 * station-core/src/config_file.rs (lectures bornées, secrets privés 0600 dans un dossier 0700,
 * instantané verrouillé de la configuration et écriture atomique avec copie de sauvegarde).
 * POSIX.1-2008 (openat, O_NOFOLLOW, O_DIRECTORY, flock de Linux pour `File::try_lock`).
 *
 * Retour : descripteur ≥ 0 ou -errno ; les fonctions booléennes rendent 0 / -errno. */
#ifndef ST_FILES_H
#define ST_FILES_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

#define ST_CONFIG_MAX_BYTES (4u * 1024u * 1024u)

/* ---- archive_dir.rs ---------------------------------------------------------------------- */
/* Raison du dernier -EINVAL de st_ad_open/st_ad_create (texte de l'erreur Rust), ou nullptr. */
const char *st_ad_why(void);
int st_ad_open(const char *path);   /* dossier existant */
int st_ad_create(const char *path); /* dossiers manquants créés */
int st_ad_child(int parent, const char *name);
int st_ad_append(const char *path);
int st_ad_append_read(const char *path);
int st_ad_read(const char *path);
int st_ad_read_child(int parent, const char *name);
/* `publish(path, write)` : `write` rend 0 ou -errno ; *size = taille publiée. */
typedef int (*st_ad_writer)(int fd, void *ctx);
int st_ad_publish(const char *path, st_ad_writer write, void *ctx, uint64_t *size);
int st_ad_remove_flat_day(int parent, const char *name, size_t max_files);
/* De même, si `ok` accepte le nom de chaque fichier : un seul refus, et rien n'est effacé (-EPERM). */
typedef struct {
    size_t fichiers;
    uint64_t octets; /* place qu'ils occupaient */
} st_ad_partis;
/* `partis` (nullable) : ce qui est vraiment parti, même si la fonction échoue en route. */
int st_ad_remove_flat_day_if(int parent, const char *name, size_t max_files, bool (*ok)(void *arg, const char *name),
                             void *arg, st_ad_partis *partis);

/* ---- config_file.rs ---------------------------------------------------------------------- */
/* `read_secret(path, limit)` / `read_external(path)` : texte possédé dans out. */
int st_cf_read_secret(const char *path, uint64_t limit, ge_ds *out);
int st_cf_read_external(const char *path, ge_ds *out);
/* `read_secret` avec le texte de l'erreur Rust (`{:#}` de la cause) dans err. */
int st_cf_read_secret_err(const char *path, uint64_t limit, ge_ds *out, ge_ds *err);
/* Distingue un disque plein avant le renommage d’un échec de synchronisation après celui-ci. */
int st_cf_replace_secret_suivi(const char *path, const void *p, size_t n, bool *publie);
int st_cf_replace_secret(const char *path, const void *p, size_t n);
int st_cf_create_secret(const char *path, const void *p, size_t n);
/* Propre au C : fichier privé (0600) posé d'un coup dans un dossier existant, dont les droits ne changent
 * pas : temporaire, fsync, mise en place, fsync du dossier. Sans `replace`, un fichier déjà là (ou un
 * lien) est laissé tel quel : -EEXIST. */
int st_cf_publish(const char *path, const void *p, size_t n, bool replace);
/* `remove_secret` : 1 retiré, 0 absent, -errno. */
int st_cf_remove_secret(const char *path);

typedef struct {
    int lock, source, dir;
    char *parent, *name;
    ge_ds text;
} st_snapshot;

int st_snapshot_open(st_snapshot *s, const char *path);
int st_snapshot_open_bounded(st_snapshot *s, const char *path, uint64_t limit);
void st_snapshot_close(st_snapshot *s);
int st_snapshot_require_private(const st_snapshot *s);
int st_snapshot_read_copy(const st_snapshot *s, const char *name, ge_ds *out);
/* `commit(new, kind)` : chemin de la copie de sauvegarde dans backup. */
int st_snapshot_commit(const st_snapshot *s, const char *text, size_t n, const char *kind, ge_ds *backup);
/* Texte de l'erreur (anyhow `Display`) d'un échec de `Snapshot::open`/`commit` : -EINVAL
 * « écriture de configuration invalide », -EAGAIN « configuration changée … », sinon celui de
 * std::io::Error (« … (os error N) »). */
void st_snapshot_err(ge_ds *d, int r);
/* `settings::copy_name_ok`. */
bool st_copy_name_ok(const char *config_file, const char *name);

#endif
