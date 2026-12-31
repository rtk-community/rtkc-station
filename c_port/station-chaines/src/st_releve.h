/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Journal local de Vigie. Le sélecteur reste seul responsable des décisions. */
#ifndef ST_RELEVE_H
#define ST_RELEVE_H

#include "station/st_route.h"
#include "station/st_json.h"

typedef struct st_releve st_releve;

/* La dernière observation est celle du sélecteur, jamais une référence ni une éphéméride. */
bool st_router_observation(const st_router *r, size_t index, int64_t *mono, bool *figee);
/* Pas de journal pour une chaîne sans secours. Les entrées et sorties restent empruntées. */
st_releve *st_releve_new(const st_pipeline *p);
void st_releve_free(st_releve *j);
void st_releve_pas(st_releve *j, const st_router *r, const st_pipeline_status *ps, int64_t mur, int64_t mono);
void st_releve_ecrit(st_releve *j, size_t sortie, int64_t mono);
[[nodiscard]] bool st_releve_ajouter(const st_releve *j, sj *liste, int64_t mono);

#endif
