/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de la partie sans réseau de station-core/src/localcaster.rs (caster NTRIP local) :
 * `parse_request`, `authorized` (temps constant), `sourcetable`, `sourcetable_response`,
 * `simple`, `admit`, `AuthAttempts::allow` (lot A, tranche 2, moteur des chaînes). */
#ifndef ST_LCASTER_H
#define ST_LCASTER_H

#include <stddef.h>
#include <stdint.h>

#include "../../engine/src/ge_text.h"

typedef struct {
    const char *mountpoint;
    const char *user, *password; /* auth : les deux, ou nullptr */
    const char *name;
    bool has_approx;
    double lat, lon;
} st_lc_settings;

/* `path` et `authorization` gardent tous leurs octets, octets nuls compris (un &str de Rust peut
 * en contenir) : longueurs dans `path_len` et `authorization_len`, zéro final ajouté. */
typedef struct {
    char *path;
    size_t path_len;
    bool v2;
    char *authorization; /* nullptr : None */
    size_t authorization_len;
} st_lc_request;
void st_lc_request_free(st_lc_request *r);
/* `parse_request(head)` (texte déjà décodé en UTF-8 « lossy »). Faux pour None ou mémoire. */
[[nodiscard]] bool st_lc_parse_request(const char *head, size_t n, st_lc_request *out);
bool st_lc_authorized(const st_lc_settings *s, const char *header);
/* La même, sur `n` octets (octets nuls compris : jamais autorisé, comme en Rust). */
bool st_lc_authorized_n(const st_lc_settings *s, const char *header, size_t n);
void st_lc_sourcetable(ge_ds *d, const st_lc_settings *s);
void st_lc_sourcetable_response(ge_ds *d, const st_lc_settings *s, bool v2);
void st_lc_simple(ge_ds *d, bool v2, const char *code, const char *extra);

/* `AuthAttempts` : 10 essais par adresse et par minute, 1 024 adresses suivies. */
typedef struct {
    uint8_t ip[16];
    int64_t start_ms;
    uint8_t count;
} st_lc_attempt;
typedef struct {
    st_lc_attempt *v;
    size_t n, cap;
} st_lc_attempts;
void st_lc_attempts_free(st_lc_attempts *a);
/* `allow(ip, now)` (ip : IPv6 ou IPv4 projetée, forme canonique). -1 : mémoire. */
int st_lc_attempts_allow(st_lc_attempts *a, const uint8_t ip[16], int64_t now_ms);

#endif
