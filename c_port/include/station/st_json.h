/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Valeur JSON à la manière de `serde_json::Value` 1.0.154 (sans `preserve_order` ni
 * `float_roundtrip`, comme dans le graphe de station-core) : objets triés par clé (BTreeMap,
 * octets), nombres PosInt (u64) / NegInt (i64) / Float (f64 fini), lecture `from_str`/`from_slice`
 * (mêmes nombres au bit près : algorithme sans arrondi correct de serde_json, limite de
 * profondeur 128), écriture compacte (`to_string`, `Display`) et indentée (`to_string_pretty`).
 * Lot A, tranche 1 (station-core). */
#ifndef ST_JSON_H
#define ST_JSON_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

typedef enum { SJ_NULL, SJ_BOOL, SJ_U64, SJ_I64, SJ_F64, SJ_STR, SJ_ARR, SJ_OBJ } sj_kind;

typedef struct sj sj;
typedef struct {
    char *k;
    size_t kn;
    sj *v;
} sj_member;

struct sj {
    sj_kind kind;
    union {
        bool b;
        uint64_t u; /* SJ_U64 (PosInt) */
        int64_t i;  /* SJ_I64 (NegInt, toujours < 0) */
        double f;   /* SJ_F64 (fini) */
        struct {
            char *p; /* terminée par un NUL (les NUL internes restent possibles) */
            size_t n;
        } s;
        struct {
            sj **v;
            size_t n, cap;
        } a;
        struct {
            sj_member *m; /* triés par clé (octets) */
            size_t n, cap;
        } o;
    };
};

/* Lecture (`serde_json::from_slice::<Value>`) ; nullptr si le texte est refusé (ou mémoire). */
[[nodiscard]] sj *sj_parse(const char *p, size_t n);
/* Même lecture, en gardant les clés en double des objets (pour les structures serde, qui refusent
 * un champ en double) ; sj_get rend alors la première. */
[[nodiscard]] sj *sj_parse_multi(const char *p, size_t n);
size_t sj_count_key(const sj *obj, const char *k);
void sj_free(sj *v);
[[nodiscard]] sj *sj_clone(const sj *v);
bool sj_eq(const sj *a, const sj *b);

/* Constructeurs (nullptr si mémoire épuisée ; les fonctions qui prennent un sj* le gardent ou le
 * libèrent). `sj_f64` rend Null si la valeur n'est pas finie (`Value::from(f64)`, `json!`). */
sj *sj_null(void);
sj *sj_bool(bool b);
sj *sj_u64(uint64_t u);
sj *sj_i64(int64_t i);
sj *sj_f64(double f);
sj *sj_strn(const char *p, size_t n);
sj *sj_str(const char *s);
sj *sj_arr(void);
sj *sj_obj(void);
/* Ajoute v (pris) à un tableau ; faux si mémoire (v libéré). */
bool sj_push(sj *arr, sj *v);
/* Insère ou remplace la clé (v pris) ; faux si mémoire. */
bool sj_setn(sj *obj, const char *k, size_t kn, sj *v);
bool sj_set(sj *obj, const char *k, sj *v);
/* Retire une clé ; rend vrai si elle existait. */
bool sj_remove(sj *obj, const char *k);

/* `v[k]` / `v[i]` : nullptr pour Null (clé absente, mauvais type). */
const sj *sj_get(const sj *obj, const char *k);
sj *sj_get_mut(sj *obj, const char *k);
const sj *sj_at(const sj *arr, size_t i);
/* `as_str`, `as_i64`, `as_u64`, `as_f64`, `as_bool`, `as_array().len()`. */
bool sj_as_str(const sj *v, const char **p, size_t *n);
bool sj_as_i64(const sj *v, int64_t *out);
bool sj_as_u64(const sj *v, uint64_t *out);
bool sj_as_f64(const sj *v, double *out);
bool sj_as_bool(const sj *v, bool *out);
bool sj_is_null(const sj *v);
size_t sj_len(const sj *v); /* éléments (tableau) ou membres (objet), sinon 0 */

/* Écriture compacte (`to_string`) et indentée de deux espaces (`to_string_pretty`). */
void sj_write(ge_ds *d, const sj *v);
void sj_write_pretty(ge_ds *d, const sj *v);

#endif
