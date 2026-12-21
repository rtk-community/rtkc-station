/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Extracteur `Json<T>` d'axum 0.8 pour des structures plates (lot A, tranche 2) : même lecture
 * que `serde_json::Deserializer::from_slice` (1.0.154) suivie de `serde_path_to_error` puis
 * `end()`, mêmes refus (400 « Failed to parse the request body as JSON: … » pour une erreur de
 * syntaxe ou de fin, 422 « Failed to deserialize the JSON body into the target type: … » pour
 * une erreur de données), avec la ligne et la colonne de serde_json et le chemin du champ.
 *
 * Champs reconnus : chaîne, chaîne facultative (`Option<String>`), booléen, `usize`/`u64` ; les
 * champs inconnus sont lus et ignorés (`IgnoredAny`). */
#ifndef ST_SERDE_H
#define ST_SERDE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* Point 6 (POST /api/system/storage) : `Option<bool>` (SF_OPT_BOOL), champ connu dont la valeur
 * est ignorée (`IgnoredAny`, SF_IGNORE) et structure imbriquée (SF_STRUCT, décrite par un
 * `sf_nested` passé à st_serde_struct_nested ; chemin d'erreur « a.b » de serde_path_to_error).
 * Un champ `Option<…>` sans `#[serde(default)]` est facultatif pour serde : le décrire avec
 * has_default. */
/* Points 4 et 5 : `Option<usize>` (SF_OPT_USIZE). */
typedef enum { SF_STRING, SF_OPT_STRING, SF_BOOL, SF_USIZE, SF_OPT_BOOL, SF_IGNORE, SF_STRUCT, SF_OPT_USIZE } sf_kind;

typedef struct {
    const char *name;
    sf_kind kind;
    bool has_default; /* #[serde(default)] */
} sf_field;

/* Structure imbriquée : le champ SF_STRUCT `field` (pointeur dans une table de champs) a les
 * champs `sub`, le nom `name`, et `deny_unknown_fields` si `deny`. */
typedef struct {
    const sf_field *field;
    const sf_field *sub;
    size_t nsub;
    const char *name;
    bool deny;
} sf_nested;

typedef struct sf_value {
    bool present;    /* lu dans le corps (sinon valeur par défaut) */
    bool is_null;    /* Option : null */
    char *s;         /* chaîne possédée (SF_STRING, SF_OPT_STRING) */
    size_t sn;
    bool b;
    uint64_t u;
    struct sf_value *sub; /* SF_STRUCT : valeurs des champs (nsub), possédées */
    size_t nsub;
} sf_value;

/* Lit `body` comme la structure `name` (champs f, valeurs dans out[nf]). Rend 0 si accepté,
 * sinon le statut HTTP (400 ou 422) et le corps texte de la réponse d'axum dans msg. Rend -1
 * si la mémoire manque. */
[[nodiscard]] int st_serde_struct(const char *body, size_t n, const char *name, const sf_field *f, size_t nf,
                                  sf_value *out, ge_ds *msg);
/* Même lecture avec `#[serde(deny_unknown_fields)]` : un champ inconnu est refusé (« unknown
 * field `x`, expected one of `a`, `b` »). */
[[nodiscard]] int st_serde_struct_deny(const char *body, size_t n, const char *name, const sf_field *f, size_t nf,
                                       sf_value *out, ge_ds *msg);
/* Même lecture, structures imbriquées décrites par `nested` ; `deny` pour la structure de tête. */
[[nodiscard]] int st_serde_struct_nested(const char *body, size_t n, const char *name, const sf_field *f, size_t nf,
                                         bool deny, const sf_nested *nested, size_t nn, sf_value *out, ge_ds *msg);
void st_serde_values_free(sf_value *v, size_t n);

#endif
