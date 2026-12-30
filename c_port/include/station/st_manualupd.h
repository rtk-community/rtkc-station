/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/manualupd.rs (mise à jour manuelle de la Station, sans hub : le
 * propriétaire envoie depuis la page le binaire de la publication, ou son archive `.tar.gz`, avec
 * son manifeste signé). Lot A, tranche 2, point 5.
 *
 * Avant toute écriture ou exécution : signature (clé épinglée), édition, architecture, version du
 * manifeste, SHA-256 de l'envoi s'il est donné, extraction (`extract`), taille et empreinte du
 * binaire, exécutable ELF de la même machine. Puis essai `--version` du binaire dans
 * `bin/.essai-<uuid>/` (environnement vide, 15 s au plus, 1 024 octets au plus), même version que
 * le manifeste, et bascule A/B (`st_upd_apply`, origine « manual »). Les erreurs sont rendues au
 * texte `{:#}` du Rust (anyhow). */
#ifndef ST_MANUALUPD_H
#define ST_MANUALUPD_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_json.h"
#include "station/st_shared.h"
#include "../../engine/src/ge_text.h"

/* `MAX_BYTES` : taille maximale d'un envoi (binaire ou archive). */
#define ST_MU_MAX_BYTES ((size_t)128 << 20)
/* Borne de l'archive décompressée d'`extract` : 2 × MAX_BYTES + 1 Mio. */
#define ST_MU_MAX_ARCHIVE ((uint64_t)2 * ST_MU_MAX_BYTES + ((uint64_t)1 << 20))

/* `extract_bounded(upload, edition, max_binary, max_archive)` : binaire possédé dans bin. */
[[nodiscard]] bool st_mu_extract(const uint8_t *up, size_t n, bool master, size_t max_binary, uint64_t max_archive,
                                 ge_ds *bin, ge_ds *err);
/* `elf_machine` : champ e_machine d'un exécutable ELF. */
bool st_mu_elf_machine(const uint8_t *b, size_t n, uint16_t *machine);
/* Analyse de la réponse à `--version` (après une sortie réussie) : version dans ver. */
[[nodiscard]] bool st_mu_version_text(const uint8_t *out, size_t n, bool master, ge_ds *ver, ge_ds *err);
/* `std::str::Utf8Error` en texte (`Display`) si p n'est pas de l'UTF-8 ; faux sinon. */
bool st_mu_utf8_error(const uint8_t *p, size_t n, ge_ds *err);

/* `state(base_dir, edition)` : JSON de `GET /api/update` (possédé). */
[[nodiscard]] sj *st_mu_state(const char *base_dir, bool master);

/* `install` : première partie (contrôles, extraction, binaire d'essai écrit), puis essai
 * `--version` sur la boucle libevent et bascule. `cb` reçoit le JSON de la version installée
 * (possédé) ou nullptr et le texte de l'erreur ; il peut être appelé avant le retour. */
typedef void (*st_mu_cb)(void *arg, sj *installed, const char *err);
/* sha : paramètre `sha256` (nullptr : absent). key : clé épinglée (nullptr : absente). Rend l'essai
 * en cours (cb pas encore appelé), ou nullptr si cb l'a déjà été. */
typedef struct st_mu_job st_mu_job;
st_mu_job *st_mu_install(struct event_base *base, const char *base_dir, bool master, const uint8_t *up, size_t n,
                         const char *sha, size_t shan, const char *key, const sj *release, st_mu_cb cb, void *arg);
/* Abandon de l'essai en cours, comme le futur Rust lâché quand le client coupe : processus tué,
 * dossier d'essai laissé tel quel (défaut du Rust reproduit), cb jamais appelé. */
void st_mu_abandon(st_mu_job *j);
/* Même chose, en attendant la fin (programme d'essai) : vrai si installé (*out), sinon err. */
[[nodiscard]] bool st_mu_install_wait(const char *base_dir, bool master, const uint8_t *up, size_t n, const char *sha,
                                      size_t shan, const char *key, const sj *release, sj **out, ge_ds *err);

/* `confirm(shared, base_dir, pending)` : confirmation de la mise à jour manuelle au démarrage
 * (une minute de marche saine, au plus tard 5 min ; sinon arrêt avec le code 75 via exit_fn).
 * Propre au C : seulement si la base diffuse comme avant (st_diffusion.h ; `config_dir` : dossier de la
 * configuration, où sont les relevés). Une base déjà muette avant la mise à jour ne l'empêche pas. */
typedef void (*st_mu_exit_fn)(void *ctx, int code, const char *cause);
typedef struct st_mu_confirm st_mu_confirm;
[[nodiscard]] st_mu_confirm *st_mu_confirm_start(struct event_base *base, st_shared *shared, const char *base_dir,
                                                 const char *config_dir, sj *pending, st_mu_exit_fn exit_fn, void *ctx);
void st_mu_confirm_free(st_mu_confirm *c);

/* Essai : tailles demandées par `read_to_end` (Vec de capacité cap0) ou `io::copy` vers `sink`
 * pour un lecteur qui rend script[i] octets au plus ; rend le nombre de tailles notées. */
size_t st_mu_rte_sizes(const uint32_t *script, size_t n, size_t cap0, bool copy, uint32_t *log, size_t caplog);

#endif
