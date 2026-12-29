/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Interface Vigie de la Station C : fichiers intégrés au programme (pages, feuille de style,
 * scripts, polices), table produite à la construction par c_port/vigie/embarquer.c depuis
 * station-reseau/vigie/ et c_port/vigie/polices/ (liste fermée : station-reseau/reseau.mk), puis
 * compressée en gzip par station-reseau/tools/compacter.c, avec l'ancienne interface. Servis
 * par GET /vigie/{nom} (st_api.c), propre à la Station C (la Station Rust répond 404). Rien n'est
 * lu sur le disque à l'exécution, rien ne vient de crates/. */
#ifndef ST_VIGIE_UI_H
#define ST_VIGIE_UI_H

#include "../../vigie/vigie_fichiers.h"

typedef struct {
    const char *name, *mime; /* mime nul pour les routes historiques */
    const unsigned char *gzip;
    size_t size, original;
    const char *etag, *gzip_etag;
} st_web_file;

extern const st_web_file st_web_files[];
extern const unsigned char st_web_licenses[];
const st_web_file *st_web_find(const char *name, bool vigie);
unsigned char *st_web_decode(const st_web_file *file);
int st_web_encoding(const char *value);
bool st_web_matches(const char *value, const char *tag);

#endif
