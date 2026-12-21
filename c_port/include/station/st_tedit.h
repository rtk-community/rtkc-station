/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Document TOML sans perte à la manière de toml_edit 0.25.19 (`DocumentMut`) : lecture
 * (toml_parser 1.1.5, lexèmes et événements), décor (blancs et commentaires avant et après chaque
 * clé, valeur, en-tête), représentation d'origine des clés et des valeurs, position des tables,
 * tables implicites et pointées, puis écriture (`Display`, toml_writer 1.2.0 pour les valeurs
 * neuves). Mêmes opérations que celles dont se sert la Station : `get`, `insert` (Table et
 * InlineTable), `remove`, tableaux, tableaux de tables, copie. Pas de bibliothèque TOML.
 * Lot A, tranche 1 (station-core). */
#ifndef ST_TEDIT_H
#define ST_TEDIT_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* Option<RawString> : has faux = défaut (None). */
typedef struct {
    bool has;
    char *s;
    size_t n;
} st_te_raw;

typedef struct {
    st_te_raw pre, suf;
} st_te_decor;

typedef struct {
    char *k; /* clé décodée */
    size_t kn;
    st_te_raw repr; /* has faux : représentation par défaut */
    st_te_decor leaf, dotted;
} st_te_key;

typedef enum {
    ST_TE_STR,
    ST_TE_INT,
    ST_TE_FLOAT,
    ST_TE_BOOL,
    ST_TE_DT,
    ST_TE_ARR,
    ST_TE_ITAB, /* table en ligne (Value::InlineTable) */
    ST_TE_TAB,  /* Item::Table */
    ST_TE_AOT,  /* Item::ArrayOfTables */
} st_te_kind;

typedef struct st_te st_te;
typedef struct {
    st_te_key key;
    st_te *v;
} st_te_ent;

struct st_te {
    st_te_kind kind;
    st_te_decor decor; /* valeur : avant/après ; table : avant/après l'en-tête */
    st_te_raw repr;    /* scalaires */
    char *s;           /* ST_TE_STR décodée, ST_TE_DT forme affichée */
    size_t sn;
    int64_t i;
    double f;
    bool b;
    /* ST_TE_ARR (valeurs), ST_TE_AOT (tables) */
    st_te **el;
    size_t n, cap;
    /* ST_TE_TAB, ST_TE_ITAB : clés dans l'ordre d'insertion (IndexMap) */
    st_te_ent *e;
    size_t ne, cape;
    bool implicit, dotted, has_pos;
    int64_t pos;
    /* ST_TE_ARR, ST_TE_ITAB */
    st_te_raw trailing;
    bool trailing_comma;
};

typedef struct {
    st_te *root; /* ST_TE_TAB */
    st_te_raw trailing;
} st_te_doc;

/* `str::parse::<DocumentMut>` : 0 lu, 1 refusé (TOML illisible), -1 mémoire. */
[[nodiscard]] int st_te_parse(const char *text, size_t n, st_te_doc *out);
void st_te_doc_free(st_te_doc *d);
/* `doc.to_string()` ; faux : mémoire. */
[[nodiscard]] bool st_te_display(const st_te_doc *d, ge_ds *out);

/* Valeurs et tables neuves (nullptr : mémoire). */
[[nodiscard]] st_te *st_te_str(const char *s, size_t n);
[[nodiscard]] st_te *st_te_int(int64_t v);
[[nodiscard]] st_te *st_te_float(double v);
[[nodiscard]] st_te *st_te_bool(bool v);
[[nodiscard]] st_te *st_te_arr(void);
[[nodiscard]] st_te *st_te_table(void);
[[nodiscard]] st_te *st_te_aot(void);
/* Copie profonde (`clone`). */
[[nodiscard]] st_te *st_te_clone(const st_te *v);
void st_te_free(st_te *v);

/* `Array::push` / `ArrayOfTables::push` : v pris (libéré en cas d'échec). */
[[nodiscard]] bool st_te_push(st_te *arr, st_te *v);
/* `ArrayOfTables::remove` / `Array::remove` : élément rendu (à libérer). */
[[nodiscard]] st_te *st_te_take_at(st_te *arr, size_t i);

/* `Table::get` / `InlineTable::get` (TableLike). */
st_te *st_te_get(const st_te *t, const char *k);
st_te *st_te_getn(const st_te *t, const char *k, size_t kn);
/* `insert` : Table::insert ou InlineTable::insert (clé remise à son format par défaut si elle
 * existait) ; v pris (libéré en cas d'échec). Rend faux en cas de manque de mémoire. */
[[nodiscard]] bool st_te_insert(st_te *t, const char *k, st_te *v);
/* `remove` (shift_remove) : l'élément retiré (à libérer), ou nullptr. */
[[nodiscard]] st_te *st_te_take(st_te *t, const char *k);
/* `remove` dont le résultat est ignoré. */
void st_te_remove(st_te *t, const char *k);

/* `as_str`, `as_integer`, `as_bool`, `as_array`, `as_array_of_tables`, `as_table`,
 * `as_table_like` (Table ou InlineTable), `as_value` (valeur). */
bool st_te_as_str(const st_te *v, const char **s, size_t *n);
bool st_te_str_eq(const st_te *v, const char *s);
bool st_te_is_value(const st_te *v);
bool st_te_is_table_like(const st_te *v);

/* Représentations par défaut de toml_writer 1.2.0 (chaîne, clé, flottant). */
void st_te_fmt_str(ge_ds *d, const char *s, size_t n);
void st_te_fmt_key(ge_ds *d, const char *s, size_t n);
void st_te_fmt_float(ge_ds *d, double f);

/* `*v.decor_mut() = d.clone()`. */
[[nodiscard]] bool st_te_set_decor(st_te *v, const st_te_decor *d);

#endif
