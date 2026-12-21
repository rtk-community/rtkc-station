/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Analyse d'URL comme `url::Url::parse` 2.5.8 (WHATWG, sans base) et IDNA comme
 * `idna::domain_to_ascii_cow(…, AsciiDenyList::URL)` 1.1.0 (UTS 46 non transitionnel,
 * CheckBidi, CheckJoiners, Punycode, NFC) : tables tirées d'idna_adapter 1.2.2 / ICU4X 2.4
 * (st_idna_tables.h). `hub::check_url` de station-core. Pas de bibliothèque URL ni IDNA.
 * Lot A, tranche 1. */
#ifndef ST_URL_H
#define ST_URL_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

typedef enum {
    ST_URL_OK = 0,
    ST_URL_EMPTY_HOST,
    ST_URL_IDNA,
    ST_URL_INVALID_PORT,
    ST_URL_INVALID_IPV4,
    ST_URL_INVALID_IPV6,
    ST_URL_INVALID_DOMAIN_CHAR,
    ST_URL_RELATIVE_WITHOUT_BASE,
    ST_URL_OOM = -1,
} st_url_err;

typedef enum { ST_HOST_NONE, ST_HOST_DOMAIN, ST_HOST_V4, ST_HOST_V6 } st_host_kind;

typedef struct {
    ge_ds ser; /* `as_str()` */
    uint32_t scheme_end, username_end, host_start, host_end, path_start;
    bool has_query, has_fragment, has_port;
    uint32_t query_start, fragment_start;
    uint16_t port;
    st_host_kind host;
} st_url;

/* `Url::parse(s)` (s en UTF-8 valide) : ST_URL_OK et *u (st_url_free), ou l'erreur. */
[[nodiscard]] st_url_err st_url_parse(const char *s, size_t n, st_url *u);
void st_url_free(st_url *u);
/* `Display` de ParseError. */
const char *st_url_err_text(st_url_err e);
/* Composants (tranches de u->ser) ; faux pour None. */
ge_sv st_url_scheme(const st_url *u);
ge_sv st_url_username(const st_url *u);
bool st_url_password(const st_url *u, ge_sv *out);
bool st_url_host_str(const st_url *u, ge_sv *out);
ge_sv st_url_path(const st_url *u);
bool st_url_query(const st_url *u, ge_sv *out);
bool st_url_fragment(const st_url *u, ge_sv *out);
bool st_url_cannot_be_a_base(const st_url *u);

/* `idna::domain_to_ascii_cow(d, AsciiDenyList::URL)` : 0 et out, 1 refusé, -1 mémoire. */
[[nodiscard]] int st_idna_to_ascii(const uint8_t *d, size_t n, ge_ds *out);
/* `idna::domain_to_ascii(d)` (`AsciiDenyList::EMPTY` : seules les majuscules sont ramenées). */
[[nodiscard]] int st_idna_to_ascii_empty(const uint8_t *d, size_t n, ge_ds *out);
/* Contrôle des tables : `map_normalize`, `normalize_validate` et NFC d'une chaîne UTF-8. */
[[nodiscard]] bool st_idna_map_normalize(const char *s, size_t n, ge_ds *out);
[[nodiscard]] bool st_idna_normalize_validate(const char *s, size_t n, ge_ds *out);
[[nodiscard]] bool st_nfc(const char *s, size_t n, ge_ds *out);

/* `hub::check_url(url)` : 0, *tls et l'adresse normalisée, ou -1 et err (texte `Display`). */
[[nodiscard]] int st_hub_check_url(const char *url, size_t n, bool *tls, ge_ds *norm, ge_ds *err);

/* `str::parse::<IpAddr>` puis `is_loopback`. */
bool st_ip_parse(const char *s, size_t n, bool *v6, uint8_t out[16]);

#endif
