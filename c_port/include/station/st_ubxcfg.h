/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/ubxcfg.rs : aperçu différentiel d'un profil u-blox (UBX-CFG-VALSET /
 * VALGET), trames, noms des clés, rendu texte, sauvegarde JSON (Backup), et la doublure
 * `Simulator` (réponses VALGET/VALSET ; ses sorties périodiques par une fonction à part). Le
 * dialogue avec le port (`diff`, `read_chunk`) prend une fonction d'échange fournie par
 * l'appelant (tokio et le délai d'attente restent à la tranche 2). */
#ifndef ST_UBXCFG_H
#define ST_UBXCFG_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

typedef struct {
    uint32_t key;
    int64_t value;
} st_ubx_kv;

/* Trame UBX allouée (*n octets). */
[[nodiscard]] uint8_t *st_ubx_frame(uint8_t cls, uint8_t id, const uint8_t *p, size_t n, size_t *out_n);
size_t st_ubx_key_size(uint32_t key);
void st_ubx_key_name(ge_ds *d, uint32_t key);
/* `valset_items` : 0 et tableau alloué, ou -1 et message d'erreur dans err. */
int st_ubx_valset_items(const uint8_t *f, size_t n, st_ubx_kv **out, size_t *nout, ge_ds *err);
[[nodiscard]] uint8_t *st_ubx_valget_request(const uint32_t *keys, size_t nk, uint8_t layer, size_t *out_n);

typedef enum { ST_SEEN_NONE, ST_SEEN_VALUES, ST_SEEN_NAK } st_seen;
/* `find_valget_reply` : valeurs allouées dans *out pour ST_SEEN_VALUES. */
st_seen st_ubx_find_valget_reply(const uint8_t *rx, size_t n, st_ubx_kv **out, size_t *nout);
/* `valset_frames` : trames allouées (tableau de pointeurs et longueurs). */
[[nodiscard]] bool st_ubx_valset_frames(const st_ubx_kv *items, size_t n, bool persist, uint8_t ***frames, size_t **lens,
                                        size_t *nf);

typedef struct {
    uint32_t key;
    char *name;
    bool has_current;
    int64_t current, wanted;
    bool changes;
} st_ubx_line;

typedef struct {
    st_ubx_line *lines;
    size_t n_lines;
    uint32_t *unknown;
    size_t n_unknown;
    size_t changed;
} st_ubx_diff;

/* Échange : envoie la requête `req` et rend les octets reçus (alloués, *n) ; nullptr : délai
 * dépassé ou fin. */
typedef uint8_t *(*st_ubx_exchange)(void *ctx, const uint8_t *req, size_t n, size_t *rn);
/* `diff(link, frames)` : 0, ou -1 et err. */
int st_ubx_diff_run(const uint8_t *const *frames, const size_t *lens, size_t nf, st_ubx_exchange x, void *ctx,
                    st_ubx_diff *out, ge_ds *err);
void st_ubx_diff_free(st_ubx_diff *d);
void st_ubx_render(ge_ds *d, const st_ubx_diff *df);
/* JSON serde (`Diff`). */
void st_ubx_diff_json(ge_ds *d, const st_ubx_diff *df);

/* Backup : JSON indenté (`to_vec_pretty`) et lecture (`load` sur un texte, `path` pour les
 * messages). */
typedef struct {
    char *kind, *at_utc, *device;
    st_ubx_kv *values;
    char **names;
    size_t n;
} st_ubx_backup;
[[nodiscard]] bool st_ubx_backup_from_diff(const st_ubx_diff *d, const char *device, const char *at_utc,
                                           st_ubx_backup *out);
void st_ubx_backup_json(ge_ds *d, const st_ubx_backup *b);
int st_ubx_backup_load(const char *text, size_t n, const char *path, st_ubx_backup *out, ge_ds *err);
void st_ubx_backup_free(st_ubx_backup *b);

/* Doublure : état (clés triées), clés inconnues ; `handle` traite les octets reçus et rend les
 * réponses (allouées). */
typedef struct {
    st_ubx_kv *values;
    size_t n, cap;
    uint32_t *unknown;
    size_t n_unknown;
    uint8_t *rx;
    size_t rx_n, rx_cap;
} st_ubx_sim;
void st_ubx_sim_free(st_ubx_sim *s);
[[nodiscard]] bool st_ubx_sim_set(st_ubx_sim *s, uint32_t key, int64_t v);
[[nodiscard]] uint8_t *st_ubx_sim_handle(st_ubx_sim *s, const uint8_t *in, size_t n, size_t *out_n);
/* Sorties périodiques (une seconde sans requête) : RTCM activés, RAWX, SFRBX, NAV-PVT. */
[[nodiscard]] uint8_t *st_ubx_sim_tick(const st_ubx_sim *s, size_t *out_n);

#endif
