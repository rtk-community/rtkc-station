/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ROUTE_IDS_H
#define ROUTE_IDS_H
#include "route_replay.h"

/* Oracle du banc : marquer les identifiants des autres entrées,
 * puis chercher le premier numéro libre dans le cercle des 12 bits. Le numéro
 * donné aux observations reste celui de l'entrée quand sa position en annonce un autre. */
static uint16_t model_id(st_station_id_slot *v, size_t count, size_t rank, uint16_t wanted, bool obs)
{
    bool taken[4096] = {0};
    for (size_t i = 0; i < count; i++)
        if (rank != i && v[i].used) taken[v[i].assigned] = true;
    unsigned id = wanted;
    if (v[rank].used && v[rank].preferred == wanted) id = v[rank].assigned;
    else while (taken[id]) id = (id + 1) % 4096;
    if (obs || !v[rank].obs) v[rank] = (st_station_id_slot){wanted, (uint16_t)id, true, obs || v[rank].obs};
    return (uint16_t)id;
}
#endif
