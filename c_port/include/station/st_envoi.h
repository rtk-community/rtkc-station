/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Envoi au hub de la position calculée (docs/station/contrat-24-position-calculee.md). La Station envoie des
 * coordonnées, jamais de mesures. La file est gardée dans <dossier>/envoi.json : un arrêt ou une coupure ne
 * change pas la clé d'idempotence. Deux places, la dernière position appliquée et la dernière journée de la
 * surveillance ; un nouveau dépôt remplace celui qui attendait. Un seul échange à la fois. */
#ifndef ST_ENVOI_H
#define ST_ENVOI_H

#include <event2/event.h>

#include "station/st_hub_run.h"
#include "station/st_json.h"

#define ST_ENVOI_FICHIER "envoi.json"

typedef struct {
    /* Client du hub de la chaîne, neuf (l'envoi le libère) ; nul : la Station n'est pas appairée. */
    st_hub_client *(*client)(void *ctx, const char *chaine);
    void *ctx;
    /* Essais : heure (ms Unix) et cadence ; 0 ou nul : réelles. */
    int64_t (*maintenant)(void *ctx);
    unsigned tic_ms;
} st_envoi_env;

typedef struct st_envoi st_envoi;

[[nodiscard]] st_envoi *st_envoi_new(struct event_base *base, const char *dossier, const st_envoi_env *env);
void st_envoi_free(st_envoi *e);
void st_envoi_tic(st_envoi *e);

/* `corps` (pris, même en cas d'échec) : les champs du contrat, sans « mountpoint » ; « kind » dit la place.
 * Refusé : position appliquée en désaccord avec PRIDE ou non retenue. */
[[nodiscard]] bool st_envoi_deposer(st_envoi *e, const char *chaine, sj *corps);
/* La position d'avant est remise : ce qui attendait pour « applied » ne part pas, son contrôle est oublié. */
void st_envoi_retirer(st_envoi *e);
/* {"applique":{"etat","code","id"}|null,"suivi":…,"controle":réponse du hub|null,"hub_ancien":bool} ;
 * « etat » : attente, envoye, refuse ou abandonne. Nul : mémoire. */
[[nodiscard]] sj *st_envoi_vue(const st_envoi *e);

#endif
