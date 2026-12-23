/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Variante du seul essai de saut d'horloge. Simuler une préemption pendant le
 * contrôle du pilier du premier relevé après le saut de 69 minutes. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_sd.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

bool __real_st_sd_pilier_conditions(st_sd *s, int64_t now, st_mon_cond **out, size_t *n);

bool __wrap_st_sd_pilier_conditions(st_sd *s, int64_t now, st_mon_cond **out, size_t *n)
{
    static int64_t debut;
    static bool fait;
    if (!debut) debut = now;
    if (!fait && now - debut > 3600000) {
        struct timespec attente = {.tv_nsec = 750000000};
        while (nanosleep(&attente, &attente) != 0)
            if (errno != EINTR) abort();
        fait = true;
        const char *nom = getenv("ST_ESSAI_RETARD");
        FILE *temoin = nom ? fopen(nom, "w") : nullptr;
        if (!temoin || fputs("retard de 750 ms\n", temoin) < 0 || fclose(temoin) != 0) abort();
    }
    return __real_st_sd_pilier_conditions(s, now, out, n);
}
