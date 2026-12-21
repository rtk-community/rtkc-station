/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Lecteur TOML à la manière de `toml::from_str` 1.2.1 (toml_parser 1.1.5, spécification TOML
 * 1.1) : même texte accepté ou refusé (grammaire, échappements \e et \xHH, tables en ligne sur
 * plusieurs lignes avec virgule finale, secondes facultatives, règles des tables implicites,
 * pointées, en ligne et des tableaux de tables), mêmes valeurs (entiers au-delà de i64 gardés pour
 * les champs u64/i128/u128 de serde, flottants par `str::parse`, dates de toml_datetime). Pas de
 * bibliothèque TOML. Lot A, tranche 1 (station-core). */
#ifndef ST_TOML_H
#define ST_TOML_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"
#include "station/st_u128.h"

typedef enum { ST_TV_STR, ST_TV_INT, ST_TV_FLOAT, ST_TV_BOOL, ST_TV_DT, ST_TV_ARR, ST_TV_TAB } st_tv_kind;

typedef struct st_tv st_tv;
typedef struct {
    char *k;
    size_t kn;
    st_tv *v;
} st_tkv;

struct st_tv {
    st_tv_kind kind;
    /* ST_TV_STR : texte ; ST_TV_DT : forme affichée (`Display` de toml_datetime) */
    char *s;
    size_t sn;
    /* ST_TV_INT : signe et valeur absolue ; `big` : au-delà de u128 (refusé partout) */
    bool neg, big;
    st_u128 mag;
    double f;
    bool b;
    /* ST_TV_ARR */
    st_tv **items;
    size_t n, cap;
    bool aot; /* tableau de tables ([[...]]) */
    /* ST_TV_TAB : clés triées (octets) */
    st_tkv *kv;
    size_t nk, capk;
    bool implicit, dotted, inl;
};

/* `toml::from_str` : table racine, ou nullptr si le texte est refusé (UTF-8 exigé). */
[[nodiscard]] st_tv *st_toml_parse(const char *text, size_t n);
void st_tv_free(st_tv *v);
const st_tv *st_tv_get(const st_tv *table, const char *key);
const st_tv *st_tv_getn(const st_tv *table, const char *key, size_t kn);

/* Entiers comme les visiteurs de serde : vrai si la valeur tient dans le type. */
bool st_tv_as_i64(const st_tv *v, int64_t *out);
bool st_tv_as_u64(const st_tv *v, uint64_t *out);
/* Flottant d'un champ f64 : flottant, ou entier converti (`as f64`, i64/u64/i128/u128). */
bool st_tv_as_f64(const st_tv *v, double *out);
/* Le champ `toml::Value` (Table) n'accepte que des entiers i64 : vrai si tous les entiers de
 * l'arbre tiennent dans i64. */
bool st_tv_all_i64(const st_tv *v);

#endif
