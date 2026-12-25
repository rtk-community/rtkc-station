/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/backup.rs (lot A, tranche 2, point 6) : sauvegarde automatique
 * chiffrée de la Station. Archive `tar.gz` chiffrée par age (st_age.h) vers les clés publiques
 * du propriétaire, copie locale (`dir`) et/ou dépôt rclone (`remote`), conservation des `keep`
 * dernières, journal `backups.jsonl`, état dans `/api/status` (`backup`) ; lecture et
 * restauration d'une archive avec la clé privée, création d'une paire de clés.
 *
 * Écarts voulus (README) : archive construite en mémoire (64 Mio au plus de fichiers), lecture
 * d'une archive bornée à 256 Mio décompressés (bombe gzip), restauration des seuls fichiers et
 * dossiers (une entrée d'un autre type est refusée).
 *
 * Écarts voulus sur ce qui est écrit et effacé (le Rust de référence garde l'ancien comportement ;
 * essais : h_backup.c et banc/diag.py les vérifient puis les retirent, c_bk_purge.c) :
 * - nom `rtkc-station-<nom>-<identifiant>-<date>.tar.gz.age`, identifiant propre à la Station ; la
 *   purge n'efface que ces noms exacts, et les anciens (sans identifiant) notés dans le journal de
 *   cette Station ; jamais l'archive qui vient d'être faite ;
 * - secrets/ et receiver/ pris même si `dir` ou une sortie est rangée dans le dossier de la
 *   configuration ou de l'état ; fichiers nommés par la configuration pris où qu'ils soient ;
 *   un fichier illisible est écarté au lieu d'arrêter la sauvegarde ;
 * - sous secrets/ et receiver/, tout ce qui n'est pas pris est dans `skipped` : élément qui ne se lit
 *   pas, dossier caché, quatrième niveau de sous-dossier, « .part », autre qu'un fichier ordinaire ;
 * - `ok` avec un texte dans `error` : sauvegarde faite, mais archive incomplète ou purge impossible ;
 * - dépôt en panne : la boucle renvoie la même archive au lieu d'en refaire une à chaque essai ;
 * - aucun reste : « .part » effacé en cas d'échec, restes d'un arrêt effacés à la sauvegarde
 *   suivante. */
#ifndef ST_BACKUP_H
#define ST_BACKUP_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_json.h"

#define ST_BACKUP_PREFIX "rtkc-station-"
#define ST_BACKUP_EXT ".tar.gz.age"
#define ST_BACKUP_JOURNAL "backups.jsonl"
#define ST_BACKUP_MANIFEST "MANIFEST.json"
#define ST_BACKUP_ID_FILE "sauvegarde-id"
#define ST_BACKUP_ID_LEN 16u
#define ST_BACKUP_MAX_FILE (UINT64_C(4) << 20)
#define ST_BACKUP_MAX_TOTAL (UINT64_C(64) << 20)
#define ST_BACKUP_MAX_READ (UINT64_C(256) << 20)

/* `slug(name)`. */
void st_backup_slug(ge_ds *d, const char *name);
/* `ours(names, slug)` : archives de cette station, de la plus ancienne à la plus récente (indices dans
 * `names`, tableau alloué). Écart voulu : nom exact, avec l'identifiant `id` (nullable), ou ancien nom
 * sans identifiant présent dans `known` (journal de la Station). */
[[nodiscard]] bool st_backup_ours(const char *const *names, size_t n, const char *slug, const char *id,
                                  const char *const *known, size_t nk, size_t **idx, size_t *ni);
/* `recipients(list)` : clés publiques (tableau alloué) ou faux et le texte de l'erreur. */
[[nodiscard]] bool st_backup_recipients(char *const *list, size_t n, uint8_t (**pks)[32], ge_ds *err);

typedef struct {
    char *path, *rel;
} st_bk_file;
typedef struct {
    char *rel;
    const char *why;
} st_bk_skip;
typedef struct {
    st_bk_file *files;
    size_t nf;
    st_bk_skip *skipped;
    size_t ns;
    uint64_t total;
} st_bk_collected;
/* `collect(config_dir, state_dir, exclude)` : faux et le texte (`{e:#}`) dans err. */
[[nodiscard]] bool st_backup_collect(const char *config_dir, const char *state_dir, const char *const *exclude,
                                     size_t nex, st_bk_collected *c, ge_ds *err);
/* Propre au C : ajoute les fichiers nommés par la configuration (chemins relatifs à son dossier) et
 * pas encore pris ; hors des deux dossiers, sous « ailleurs/ » et le chemin écrit dans la configuration (celui
 * d'un lien, pas de sa cible). Trop gros ou illisible : écarté. */
[[nodiscard]] bool st_backup_collect_named(const char *config_dir, const char *state_dir, const char *const *named,
                                           size_t n, st_bk_collected *c, ge_ds *err);
/* Propre au C : ces fichiers dans une configuration (mots de passe, jetons, autorités de
 * certification, et le fichier de configuration lui-même). Tableau alloué, chaînes empruntées. */
[[nodiscard]] bool st_backup_config_files(const st_config *cfg, const char *config_path, const char ***out, size_t *n);
void st_bk_collected_free(st_bk_collected *c);

/* Archive tar (en clair, avant gzip) que `write_archive` écrit : `MANIFEST.json` puis les fichiers
 * (`created_s` : `created_utc` du manifeste ; `mtime_s` : date de son en-tête, et des fichiers
 * datés d'avant 1970 ; le Rust lit l'horloge deux fois). *n : fichiers archivés. Un fichier illisible
 * est ajouté à `c->skipped`. */
[[nodiscard]] bool st_backup_tar(st_bk_collected *c, const char *station, int64_t created_s, int64_t mtime_s,
                                 size_t *n, ge_ds *tar, ge_ds *err);
/* `write_archive(c, recips, station, out)` : tar → gzip → age, ajouté à `out`. */
[[nodiscard]] bool st_backup_write_archive(st_bk_collected *c, const uint8_t (*pks)[32], size_t npk,
                                           const char *station, int64_t now_s, size_t *n, ge_ds *out, ge_ds *err);

/* `open_archive(file, identity)` jusqu'au tar en clair (gzip décompressé). */
[[nodiscard]] bool st_backup_open(const char *file, const char *identity, ge_ds *tar, ge_ds *err);
/* Entrées d'un tar en clair (mêmes règles que `list`) : tableau JSON de [chemin, taille]. */
[[nodiscard]] bool st_backup_tar_list(const uint8_t *tar, size_t n, sj **out, ge_ds *err);
/* `list(file, identity)` : tableau JSON de [chemin, taille]. */
[[nodiscard]] bool st_backup_list(const char *file, const char *identity, sj **out, ge_ds *err);
/* `restore(file, identity, to)` : nombre de fichiers vérifiés. */
[[nodiscard]] bool st_backup_restore(const char *file, const char *identity, const char *to, size_t *n, ge_ds *err);
/* `keygen(path)` : clé publique (`age1…`). */
[[nodiscard]] bool st_backup_keygen(const char *path, ge_ds *pub, ge_ds *err);

/* ---- Une sauvegarde complète, la boucle de la station ------------------------------------ */
/* `Status` (Serialize, ordre des champs de la structure). */
typedef struct {
    char *at_utc;
    bool ok;
    char *file; /* nullable */
    uint64_t size;
    uint64_t files, skipped;
    bool local, remote;
    char *error;    /* nullable ; avec `ok` : avis (archive incomplète, purge impossible) */
    char *next_utc; /* nullable */
} st_bk_status;
void st_bk_status_free(st_bk_status *s);
/* `serde_json::to_string(&status)`. */
void st_bk_status_line(ge_ds *d, const st_bk_status *s);
/* `status_json()` : état de la dernière sauvegarde (global), ou null. */
[[nodiscard]] sj *st_backup_status_json(void);

/* `run_once(cfg, station, config_dir, state_dir, exclude)` sur la boucle (rclone asynchrone ;
 * archive écrite dans la boucle) : `done(arg, status)` (status emprunté pendant l'appel). */
typedef struct st_bk_run st_bk_run;
typedef void (*st_bk_done)(void *arg, const st_bk_status *st);
[[nodiscard]] st_bk_run *st_backup_run_once(struct event_base *base, const st_backup_config *cfg, const char *station,
                                            const char *config_dir, const char *state_dir, const char *const *exclude,
                                            size_t nex, st_bk_done done, void *arg);
/* Fichiers nommés par la configuration, à donner avant que la boucle tourne (copiés). */
[[nodiscard]] bool st_backup_run_files(st_bk_run *r, const char *const *named, size_t n);
void st_backup_run_cancel(st_bk_run *r);

/* `run(cfg, station, config_dir, state_dir, exclude)` : première sauvegarde après
 * STATION_BACKUP_DELAY_S (300 s), puis toutes les `every_h` heures, une heure après un échec. */
typedef struct st_bk_loop st_bk_loop;
[[nodiscard]] st_bk_loop *st_backup_loop_start(struct event_base *base, const st_backup_config *cfg,
                                               const char *station, const char *config_dir, const char *state_dir,
                                               const char *const *exclude, size_t nex);
[[nodiscard]] bool st_backup_loop_files(st_bk_loop *l, const char *const *named, size_t n);
void st_backup_loop_stop(st_bk_loop *l);
/* Propre au C : sauvegarde lancée tout de suite. 1 lancée ; 0 une autre est déjà en cours ; -1 elle
 * n'a pas pu démarrer (clés de chiffrement illisibles, mémoire, minuteur) et `err` dit pourquoi. */
int st_backup_loop_now(st_bk_loop *l, ge_ds *err);
bool st_backup_loop_busy(const st_bk_loop *l);

#endif
