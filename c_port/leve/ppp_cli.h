/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * Outils communs des commandes de mh-ppp (port de crates/hub/src/bin/gnss_ppp.rs) : lectures de
 * fichiers avec le message d'erreur de std::io::Error, lectures de nombres avec celui de Rust,
 * valeurs JSON au format de serde_json (réel non fini : null).
 *
 * Convention des commandes : 0 si tout va bien ; -1 et le message de l'erreur anyhow (celui que
 * le Rust écrit après « Error: ») dans `err`.
 */
#ifndef MH_PPP_CLI_H
#define MH_PPP_CLI_H

#include <jansson.h>
#include <stddef.h>
#include <stdint.h>

#include "buf.h"
#include "compat.h"

#define MH_CLI_ERR 2048

/* Display de std::io::Error pour errno `e` : « No such file or directory (os error 2) ». */
void mh_cli_ioerr(int e, char *err, size_t el);
/* std::fs::read (sans plafond, comme le Rust) : 0, ou -1 et le message. */
NODISCARD int mh_cli_read(const char *path, mh_buf *out, char *err, size_t el);
/* textfile::read_lossy : UTF-8 remplacé par U+FFFD là où il ne se lit pas. */
NODISCARD int mh_cli_read_lossy(const char *path, mh_buf *out, char *err, size_t el);
/* std::fs::write : 0, ou -1 et le message. */
/* Refusé sous la réserve du disque pour un gros fichier (disque_reserve.h). */
NODISCARD int mh_cli_write(const char *path, const void *d, size_t n, char *err, size_t el);
/* str::parse::<f64>() : 0 et la valeur, ou -1 et « invalid float literal »… */
NODISCARD int mh_cli_f64(const char *s, double *out, char *err, size_t el);
/* Idem d'une partie d'un texte. */
NODISCARD int mh_cli_f64n(const char *s, size_t n, double *out, char *err, size_t el);
/* str::parse::<u16>() / ::<i64>() : messages de ParseIntError. */
NODISCARD int mh_cli_u16(const char *s, uint16_t *out, char *err, size_t el);
/* « x,y,z » (parse_xyz) : chaque morceau lu après trim ; message « trois composantes
 * attendues : … » si le compte n'est pas 3. */
NODISCARD int mh_cli_xyz(const char *s, double out[3], char *err, size_t el);
/* Valeur JSON d'un f64 comme serde_json::json! (non fini : null). */
NODISCARD json_t *mh_cli_jf(double v);
/* Tableau JSON de `n` réels. */
NODISCARD json_t *mh_cli_jv(const double *v, size_t n);
/* serde_json::to_string_pretty, puis println! : écrit sur la sortie standard. */
NODISCARD int mh_cli_print_pretty(const json_t *v);

#endif
