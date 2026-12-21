/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rxlogin.rs (lot A, tranche 2, point 4) : identifiant du récepteur
 * Septentrio (firmware 4.15 et suivants), gardé dans `secrets/septentrio-login` (mode 0600),
 * jamais affiché ni journalisé (`********`). Le mot de passe est effacé (OPENSSL_cleanse) à la
 * libération. */
#ifndef ST_RXLOGIN_H
#define ST_RXLOGIN_H

#include <stddef.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

#define ST_RXLOGIN_FILE "septentrio-login"

typedef struct {
    char *user;
    char *password;
} st_rxlogin;

/* `RxLogin::new(user, password)` : faux (et le texte de l'erreur dans err) si invalide. */
[[nodiscard]] bool st_rxlogin_new(st_rxlogin *l, const char *user, size_t un, const char *pw, size_t pn, ge_ds *err);
void st_rxlogin_free(st_rxlogin *l);
/* `command_line`, `label`, `file_text`, `mask(text)` : ajoutés à d. */
void st_rxlogin_command_line(const st_rxlogin *l, ge_ds *d);
void st_rxlogin_label(const st_rxlogin *l, ge_ds *d);
void st_rxlogin_file_text(const st_rxlogin *l, ge_ds *d);
void st_rxlogin_mask(const st_rxlogin *l, const char *text, size_t n, ge_ds *d);
/* `RxLogin::parse(text)`. */
[[nodiscard]] bool st_rxlogin_parse(st_rxlogin *l, const char *text, size_t n, ge_ds *err);
/* `RxLogin::from_command_file(text)` : vrai si une ligne `login`/`lgi` valable. */
[[nodiscard]] bool st_rxlogin_from_command_file(st_rxlogin *l, const char *text, size_t n);
/* `RxLogin::load(config_dir)` : 1 trouvé (l rempli), 0 absent, -1 erreur (texte `{:#}` dans err). */
[[nodiscard]] int st_rxlogin_load(st_rxlogin *l, const char *config_dir, ge_ds *err);
/* `save(config_dir)` : chemin écrit dans path ; faux et err sinon. */
[[nodiscard]] bool st_rxlogin_save(const st_rxlogin *l, const char *config_dir, ge_ds *path, ge_ds *err);
/* `login_reply(l, rx)` : 1 accepté, 0 pas encore de réponse, -1 refusé (texte masqué dans why). */
int st_rxlogin_reply(const st_rxlogin *l, const char *rx, size_t n, ge_ds *why);

#endif
