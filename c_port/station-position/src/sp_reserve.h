/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Réserve du disque de la Station pour le calcul de position. La réserve du hub (leve/disque_reserve.h,
 * au moins 5 Go) n'a pas de sens sur la carte d'une base : ce fichier la remplace à la compilation, sans
 * toucher à la copie. Il se donne par « -include » avant les sources communes, et prend leur garde. */
#ifndef MH_DISQUE_RESERVE_H
#define MH_DISQUE_RESERVE_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/statvfs.h>

#include "station/st_place.h"

/* « os error 28 » : le calcul classe la panne comme un manque de place. */
#define MH_RESERVE_TEXTE "disque presque plein (os error 28)"

/* Avant d'écrire : la réserve de la Station pour le disque du système (st_place.h) doit rester libre après le
 * fichier. Place inconnue : permis, l'écriture dira l'erreur. */
static inline bool mh_reserve_permet(const char *chemin, uint64_t octets)
{
    char c[4096];
    const size_t n = strlen(chemin);
    if (n == 0 || n >= sizeof c) return true;
    memcpy(c, chemin, n + 1);
    struct statvfs v = {0};
    while (statvfs(c, &v) != 0) {
        char *s = strrchr(c, '/');
        if (errno != ENOENT || !s || s == c) return true;
        *s = '\0';
    }
    const uint64_t u = v.f_frsize ? v.f_frsize : v.f_bsize;
    const uint64_t libre = (uint64_t)v.f_bavail * u;
    return !v.f_blocks || (libre >= octets && libre - octets >= st_place_reserve((uint64_t)v.f_blocks * u, true));
}

#endif
