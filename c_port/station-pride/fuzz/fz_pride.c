/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Fuzz de chaque fichier lu par le second calcul (-DFZ_CIBLE=n, dans l'ordre de pride.mk). */
#define _GNU_SOURCE 1
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_pride.h"

static void exiger(bool vrai)
{
    if (!vrai) abort();
}

/* Tout ce qui sort est de l'ASCII en lignes courtes : c'est ce que PRIDE lira. */
static void propre(const char *t, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        exiger(t[i] == '\n' || (t[i] >= ' ' && t[i] <= '~'));
        k = t[i] == '\n' ? 0 : k + 1;
        exiger(k <= 1100);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t n)
{
    static const st_pride_demande D = {.id = "f", .annee = 2026, .mois = 12, .jour = 6, .final = true, .antenne = "TRM57971.00",
                                       .hauteur_m = 2.0431, .gps_utc_s = 18};
    const char *t = (const char *)data;
    if (FZ_CIBLE == 0) {
        st_pride_pos p;
        if (st_pride_pos_lire(t, n, &p)) exiger(isfinite(p.ecef_m[0]) && p.mesures && strlen(p.antenne) < sizeof p.antenne);
        return 0;
    }
    if (FZ_CIBLE == 1) {
        st_pride_demande d, e;
        ge_ds o = {0};
        if (st_pride_demande_lire(t, n, &d))
            exiger(st_pride_demande_ecrire(&d, &o) && st_pride_demande_lire(o.s, o.len, &e) && strcmp(d.antenne, e.antenne) == 0);
        ge_ds_free(&o);
        return 0;
    }
    if (FZ_CIBLE == 2) {
        st_pride_second s;
        if (!st_pride_second_lire(t, n, &s)) exiger(s.err == ST_PRIDE_PANNE);
        return 0;
    }
    st_pride_bilan b = {.approx_m = {4231162.779, -332746.923, 4745130.681}};
    if (FZ_CIBLE == 10 && st_pride_maree_blq(t, n, "", &b) != ST_PRIDE_OK) b.maree = false;
    if (!n) return 0;
    FILE *de = fmemopen((void *)(uintptr_t)data, n, "rb");
    char *s = nullptr;
    size_t ns = 0;
    FILE *vers = open_memstream(&s, &ns);
    if (!de || !vers) abort();
    switch (FZ_CIBLE) {
    case 3: (void)!st_pride_net_mesures(de, vers, &D, &b); break;
    case 4: (void)!st_pride_net_ephemerides(de, vers, &D); break;
    case 5: (void)!st_pride_net_orbites(de, vers, &D); break;
    case 6: (void)!st_pride_net_horloges(de, vers, &D, &b); break;
    case 7: (void)!st_pride_net_biais(de, vers, &D); break;
    case 8: (void)!st_pride_net_rotation(de, vers, &D); break;
    case 9: (void)!st_pride_net_antennes(de, vers, &D, &b); break;
    default:
        if (!b.maree) st_pride_maree_table(de, &b);
        exiger(st_pride_maree_ecrire(vers, &b));
    }
    fclose(de);
    fclose(vers);
    propre(s, ns);
    free(s);
    return 0;
}
