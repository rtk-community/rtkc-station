/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Valeurs jugées par la règle N (leve_controle.h) : lecture et écriture, et textes de la décision. */
#ifndef MH_LEVE_ADOPTION_TEXTE_H
#define MH_LEVE_ADOPTION_TEXTE_H

#include <jansson.h>

#include "buf.h"
#include "leve_controle.h"

/* Clés de la règle N, les mêmes partout : objet « mesures_n » d'un résultat, et programme mh-leve-regles. Groupes : ce que
 * reçoit N, ce que rendent MESURES, ECARTS et CALCUL. Les clés de MESURES et d'ECARTS ne changent plus : celui qui les lit
 * refuse une clé de trop. Une clé nouvelle va dans CALCUL. */
enum { MH_LEVE_CLES_N = 1, MH_LEVE_CLES_MESURES = 2, MH_LEVE_CLES_ECARTS = 4, MH_LEVE_CLES_CALCUL = 8, MH_LEVE_CLES_TOUTES = 15 };
/* Numéro de la clé dans le groupe, ou -1. */
int mh_leve_cle(const char *cle, size_t n, unsigned groupe);
/* Pose une valeur écrite en texte : 1 ou 0, « sans_objet », nombre, jours, famille. L'antenne reste empruntée à
 * `valeur`. Faux : valeur illisible. */
NODISCARD bool mh_leve_poser(mh_leve_mesures *m, int cle, const char *valeur);
/* Objet JSON des clés du groupe ; null pour une valeur inconnue. nullptr si la mémoire manque. */
NODISCARD json_t *mh_leve_mesures_json(const mh_leve_mesures *m, unsigned groupe);
/* Lit un tel objet dans *m ; une valeur d'une autre forme reste inconnue. L'antenne reste empruntée à `o`. */
void mh_leve_mesures_relire(const json_t *o, mh_leve_mesures *m);

/* Résultat d'un levé (abs_surveys.result) : ses « mesures_n », ou, pour un levé d'une version plus ancienne, ce que
 * disent ses autres champs. Valeurs empruntées à `result`. */
mh_leve_mesures mh_leve_lire(const json_t *result);
/* Raisons en une phrase, sans point final ; vide si le levé est accepté. */
void mh_leve_texte(const mh_leve_mesures *m, const mh_leve_decision *d, bool anglais, mh_buf *out);
/* Ce qu'il faut faire après un refus, d'après sa première raison ; une phrase, sans point final. Vide s'il n'y a pas de refus. */
const char *mh_leve_conseil(const mh_leve_decision *d, bool anglais);
/* {"verdict", "reasons": [codes], "fr", "en"}, ou nullptr si la mémoire manque. */
NODISCARD json_t *mh_leve_avis(const mh_leve_mesures *m, const mh_leve_decision *d);

#endif
