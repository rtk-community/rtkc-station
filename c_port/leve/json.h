/* Écriture JSON identique à serde_json::to_string (voir json.c). */
#ifndef MH_JSON_H
#define MH_JSON_H

#include <jansson.h>

#include "buf.h"
#include "compat.h"

/* `v` écrit dans `out` ; 0, ou -1 (mémoire, plafond du tampon, profondeur > 2 048). */
NODISCARD int mh_json_dump(const json_t *v, mh_buf *out);
/* serde_json::to_vec_pretty (clés triées). */
NODISCARD int mh_json_dump_pretty(const json_t *v, mh_buf *out);
/* serde_json::to_string_pretty d'un texte déjà écrit en compact par serde (ordre des champs d'une
 * structure gardé) : 0, ou -1 (texte mal formé, profondeur > 2 048, tampon). */
NODISCARD int mh_json_text_pretty(const char *s, size_t n, mh_buf *out);
/* Chaîne JSON comme serde_json l'écrit (\" \\ \b \f \n \r \t, autres contrôles en \u00xx). */
void mh_json_put_str(const char *s, size_t n, mh_buf *out);
/* f64 au format de serde_json (ryu) ; null si non fini. */
void mh_json_put_f64(double v, mh_buf *out);

/* serde_json::from_str::<Value> (sans float_roundtrip) : valeur, ou nullptr si le texte ne se lit
 * pas. Sert à relire le JSON rendu par PostgreSQL (json_agg, row_to_json) comme le hub Rust. */
NODISCARD json_t *mh_json_parse_serde(const char *s, size_t n);

#endif
