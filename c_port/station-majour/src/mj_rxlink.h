/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outils internes de la liaison au récepteur, partagés par firmware.rs (st_firmware.c) et
 * firmware_unicore.rs (st_firmware_unicore.c). */
#ifndef MJ_RXLINK_H
#define MJ_RXLINK_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_firmware.h"

/* `to_ascii_lowercase` ajouté à d. */
void mj_lower(ge_ds *d, const char *s, size_t n);
/* `String::from_utf8_lossy` ajouté à d. */
void mj_lossy(ge_ds *d, const void *p, size_t n);
bool mj_contains(const char *h, size_t hn, const char *lit);
/* `link.write_all(p)` (puis flush, sans effet) : 0, ST_LK_ERR (texte dans err), ST_LK_CANCEL. */
int mj_write(st_rxlink *l, const void *p, size_t n, ge_ds *err);
uint64_t mj_elapsed_ms(int64_t t0);
uint64_t mj_elapsed_ns(int64_t t0);
uint64_t mj_ms_ns(uint64_t ms);
/* `read_until(link, timeout, done)` : done(ctx, texte « lossy ») rend non nul quand la réponse
 * est reconnue. 1 Some, 0 None (délai ou fin), ST_LK_ERR (texte dans err), ST_LK_CANCEL. */
typedef int (*mj_done_fn)(void *ctx, const char *t, size_t n);
int mj_read_until(st_rxlink *l, uint64_t timeout_ms, mj_done_fn done, void *ctx, ge_ds *err);
/* `Path::file_name().and_then(to_str).unwrap_or("")` (alloué). */
[[nodiscard]] char *mj_file_name(const char *path);
/* `to_ascii_lowercase().ends_with(suf)` (suf en minuscules). */
bool mj_ends_ci(const char *s, const char *suf);
/* `std::fs::read` : 0 ou errno. */
[[nodiscard]] int mj_read_file(const char *path, uint8_t **out, size_t *n);
/* Chaîne JSON (serde_json) ajoutée à d. */
void mj_json_str(ge_ds *d, const char *s, size_t n);

#endif
