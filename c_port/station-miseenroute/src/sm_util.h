/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outils internes du point 4 et 5 de la tranche 2 (mise en route, maintenance, mises à jour). */
#ifndef SM_UTIL_H
#define SM_UTIL_H

#include <stddef.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* Code « contenu non UTF-8 » de sm_read_to_string (InvalidData de std::fs::read_to_string). */
#define SM_E_UTF8 (-1)

/* `str::replace(from, to)` de text (from non vide), ajouté à d. */
void sm_replace(ge_ds *d, const char *text, size_t n, const char *from, size_t fn, const char *to);
/* memmem (POSIX.1-2008 ne l'a pas). */
const char *sm_memmem(const char *h, size_t hn, const char *n, size_t nn);
/* `std::fs::read_to_string` : 0, ou errno / SM_E_UTF8. */
[[nodiscard]] int sm_read_to_string(const char *path, ge_ds *out);
/* `std::fs::read` : 0 ou errno. */
[[nodiscard]] int sm_read(const char *path, ge_ds *out);
/* Texte de std::io::Error : « … (os error N) », ou celui de SM_E_UTF8. */
void sm_io_text(ge_ds *d, int e);
/* `std::fs::create_dir_all` : 0 ou errno. */
[[nodiscard]] int sm_create_dir_all(const char *path);
/* `write_all` : 0 ou errno. */
[[nodiscard]] int sm_write_all(int fd, const char *p, size_t n);
/* `std::fs::write` (création 0666 & ~umask, troncature) : 0 ou errno. */
[[nodiscard]] int sm_write_file(const char *path, const char *p, size_t n);
/* `remove_dir_all` (liens non suivis) ; sans effet si absent. */
void sm_rm_rf(const char *path);
/* Comparaison en temps constant de deux tranches (fausse si longueurs différentes). */
bool sm_ct_eq(const char *a, size_t an, const char *b, size_t bn);

#endif
