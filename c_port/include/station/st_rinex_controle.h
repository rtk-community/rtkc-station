/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôle d'un fichier RINEX d'observations enregistré par la Station : celui du moteur
 * (ge_check_obs, port du Rust), complété par ce qu'il ne voit pas (propre au C, écart voulu,
 * déclaré dans station/ecarts_c.json) :
 *  - valeur d'observation hors du format F14.3 (14 colonnes, 3 décimales) : erreur ;
 *  - dernière ligne sans fin de ligne, fichier coupé : erreur ;
 *  - période du nom (…_AAAAJJJHHMM_01H_… ou _01D_, en UTC ou en GPS) incomplète au début ou à la fin, ou
 *    époques en dehors : avertissement. Au pas du fichier (INTERVAL, sinon pas observé) ; une seule
 *    époque et aucun INTERVAL : dit sans nombre d'époques. Partie 2 ou suivante d'une période coupée
 *    (…_01H-2_…) : seules les époques en dehors sont dites, le reste est dans les autres parties.
 * Rien n'est ajouté à un fichier sans aucune époque lue (déjà en erreur). */
#ifndef ST_RINEX_CONTROLE_H
#define ST_RINEX_CONTROLE_H

#include "gnss_engine/ge_rinexqc.h"

/* `name` : nom du fichier. Mêmes codes que ge_check_obs. */
[[nodiscard]] int st_rinex_controle(const char *name, const char *text, size_t n, ge_obs_report *out);

#endif
