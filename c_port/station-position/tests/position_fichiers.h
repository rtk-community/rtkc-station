/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Fichiers précis fabriqués pour les essais : valeurs inventées, aucune donnée d'un vrai centre. La forme
 * est celle des fichiers rapides de CODE : orbites signées AIUB jusqu'à 0 h le lendemain, horloges et
 * biais signés COD, biais GPS et Galileo de 0 h à 0 h le lendemain, sans E5b. */
#ifndef POSITION_FICHIERS_H
#define POSITION_FICHIERS_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../station/src/st_util.h"

#define PF_GPS 32
#define PF_GAL 30
#define PF_NOM "ESSAI900.00     DOME"

/* Ce qui change d'un fichier d'essai à l'autre ; zéro : fichier normal du 26 décembre 2026. */
typedef struct {
    unsigned jour;          /* au lieu du 26 */
    unsigned pas_s;         /* au lieu de 300 */
    unsigned dates_en_moins; /* à la fin */
    unsigned gps, gal;      /* au lieu de PF_GPS et PF_GAL */
    unsigned sans_antenne;  /* premiers satellites GPS absents de la table */
    const char *centre;     /* au lieu de AIUB ou COD */
    bool sans_fin;          /* marque de fin absente */
    bool sans_l1;           /* antenne sans G01 */
    bool sans_dome;         /* radôme DOME absent de la table */
    bool e5b;               /* biais Galileo en E5b, au lieu d'E5a */
    unsigned biais_fin_s;   /* fin des biais au-delà de 0 h le lendemain */
} pf_options;

static inline unsigned pf_ou(unsigned v, unsigned d) { return v ? v : d; }

static inline void pf_ligne(ge_ds *d, const char *txt, const char *etiquette)
{
    st_ds_printf(d, "%-60s%s\n", txt, etiquette);
}

static inline void pf_orbites(ge_ds *d, const pf_options *o)
{
    unsigned j = pf_ou(o->jour, 26), pas = pf_ou(o->pas_s, 300), n = 86400 / pas + 1 - o->dates_en_moins;
    st_ds_printf(d, "#dP2026 12 %2u  0  0  0.00000000 %7u ORBIT IGc20 FIT %4s\n", j, n, o->centre ? o->centre : "AIUB");
    st_ds_printf(d, "## 2450 518400.00000000 %14.8f 61400 0.0000000000000\n", (double)pas);
    ge_ds_cat(d, "%c M  cc GPS ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n"
                 "%c cc cc ccc ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n/* ESSAI\n");
    for (unsigned k = 0; k < n; k++) {
        unsigned t = k * pas % 86400;
        st_ds_printf(d, "*  2026 12 %2u %2u %2u %11.8f\n", j + k * pas / 86400, t / 3600, t / 60 % 60, (double)(t % 60));
        for (unsigned s = 1; s <= pf_ou(o->gps, PF_GPS); s++)
            st_ds_printf(d, "PG%02u%14.6f%14.6f%14.6f%14.6f\n", s, 15000.0 + s, -12000.5 + k, 9000.25, 12.5 + s);
        for (unsigned s = 1; s <= pf_ou(o->gal, PF_GAL); s++)
            st_ds_printf(d, "PE%02u%14.6f%14.6f%14.6f%14.6f\n", s, 17000.0 + s, -11000.5 + k, 8000.25, 999999.999999);
        st_ds_printf(d, "PR01%14.6f%14.6f%14.6f%14.6f\n", 1.0, 2.0, 3.0, 4.0);
    }
    if (!o->sans_fin) ge_ds_cat(d, "EOF\n");
}

static inline void pf_horloges(ge_ds *d, const pf_options *o)
{
    unsigned j = pf_ou(o->jour, 26), pas = pf_ou(o->pas_s, 300);
    char c[80];
    pf_ligne(d, "     3.00           C", "RINEX VERSION / TYPE");
    pf_ligne(d, "ESSAI               AIUB                26-DEC-26 00:00", "PGM / RUN BY / DATE");
    pf_ligne(d, "G ESSAI             IGS20_2447", "SYS / PCVS APPLIED");
    pf_ligne(d, "   GPS", "TIME SYSTEM ID");
    snprintf(c, sizeof c, "%s  Essai", o->centre ? o->centre : "COD");
    pf_ligne(d, c, "ANALYSIS CENTER");
    pf_ligne(d, "", "END OF HEADER");
    for (unsigned t = 0;; t += pas) {
        if (t >= 86400 && !o->dates_en_moins) t = 86370; /* dernière date : 23:59:30 */
        if (t >= 86400) break;
        for (unsigned g = 0; g < 3; g++) {
            unsigned n = g == 0 ? pf_ou(o->gps, PF_GPS) : g == 1 ? pf_ou(o->gal, PF_GAL) : 2;
            for (unsigned s = 1; s <= n; s++)
                st_ds_printf(d, "AS %c%02u  2026 12 %02u %02u %02u %9.6f  2    %.12E  1.0E-11\n", "GER"[g], s, j, t / 3600,
                             t / 60 % 60, (double)(t % 60), 1e-5 * s + 1e-9 * t);
        }
        st_ds_printf(d, "AR ESSA  2026 12 %02u %02u %02u %9.6f  2    %.12E  1.0E-11\n", j, t / 3600, t / 60 % 60,
                     (double)(t % 60), 1e-7);
        if (t == 86370) break;
    }
}

static inline void pf_biais(ge_ds *d, const pf_options *o)
{
    unsigned j = pf_ou(o->jour, 26) + 334; /* rang du 1er décembre 2026, moins un */
    st_ds_printf(d, "%%=BIA 1.00 %s 2026:362:00000 IGS 2026:%03u:00000 2026:%03u:00000 A 00000124\n+BIAS/SOLUTION\n",
                 o->centre ? o->centre : "COD", j, j + 1);
    ge_ds_cat(d, "*BIAS SVN_ PRN STATION__ OBS1 OBS2 BIAS_START____ BIAS_END______ UNIT __ESTIMATED_VALUE____ _STD_DEV___\n");
    for (unsigned g = 0; g < 2; g++)
        for (unsigned s = 1; s <= (g ? pf_ou(o->gal, PF_GAL) : pf_ou(o->gps, PF_GPS)); s++)
            for (unsigned k = 0; k < 4; k++) {
                const char *const OBS[2][4] = {{"C1W", "C2W", "L1W", "L2W"},
                                               {"C1X", o->e5b ? "C7X" : "C5X", "L1X", o->e5b ? "L7X" : "L5X"}};
                char deb[40];
                snprintf(deb, sizeof deb, " OSB  %c%03u %c%02u", "GE"[g], s, "GE"[g], s);
                st_ds_printf(d, "%-25s%-4s      2026:%03u:00000 2026:%03u:%05u ns   %21.4f %11.4f\n", deb, OBS[g][k], j, j + 1,
                             o->biais_fin_s, 0.5 * s + k, 0.0);
            }
    ge_ds_cat(d, "-BIAS/SOLUTION\n");
    if (!o->sans_fin) ge_ds_cat(d, "%=ENDBIA\n");
}

static inline void pf_frequence(ge_ds *d, const char *f, double haut)
{
    char c[96];
    snprintf(c, sizeof c, "   %s", f);
    pf_ligne(d, c, "START OF FREQUENCY");
    snprintf(c, sizeof c, "%10.2f%10.2f%10.2f", 1.25, -0.5, haut);
    pf_ligne(d, c, "NORTH / EAST / UP");
    ge_ds_cat(d, "   NOAZI    0.00   -0.25   -1.00\n     0.0    0.00   -0.20   -1.10\n");
    pf_ligne(d, c, "END OF FREQUENCY");
}

static inline void pf_antenne(ge_ds *d, const char *nom, const char *serie, const char *f1, const char *f2, const char *f3,
                              double haut)
{
    char c[96];
    pf_ligne(d, "", "START OF ANTENNA");
    snprintf(c, sizeof c, "%-20s%-20s", nom, serie);
    pf_ligne(d, c, "TYPE / SERIAL NO");
    pf_ligne(d, "     5.0", "DAZI");
    pf_ligne(d, "     0.0  10.0   5.0", "ZEN1 / ZEN2 / DZEN");
    if (strlen(serie) == 3) pf_ligne(d, "  2020     1     1     0     0    0.0000000", "VALID FROM");
    const char *f[3] = {f1, f2, f3};
    for (size_t k = 0; k < 3; k++)
        if (f[k]) pf_frequence(d, f[k], haut + (double)k);
    pf_ligne(d, "", "END OF ANTENNA");
}

static inline void pf_antennes(ge_ds *d, const pf_options *o)
{
    pf_ligne(d, "     1.4            M", "ANTEX VERSION / SYST");
    pf_ligne(d, "A", "PCV TYPE / REFANT");
    pf_ligne(d, "", "END OF HEADER");
    char s[8];
    for (unsigned k = 1 + o->sans_antenne; k <= PF_GPS; k++) {
        snprintf(s, sizeof s, "G%02u", k);
        pf_antenne(d, "BLOCK IIF", s, "G01", "G02", "G05", 1500.0 + k);
    }
    for (unsigned k = 1; k <= PF_GAL; k++) {
        snprintf(s, sizeof s, "E%02u", k);
        pf_antenne(d, "GALILEO-2", s, "E01", "E05", nullptr, 700.0 + k);
    }
    pf_antenne(d, "GLONASS-M", "R01", "R01", "R02", nullptr, 2400.0);
    pf_antenne(d, "AUTRE123        NONE", "", "G01", "G02", nullptr, 10.0);
    pf_antenne(d, "ESSAI900.00     NONE", "", o->sans_l1 ? nullptr : "G01", "G02", nullptr, 80.0);
    pf_antenne(d, "ESSAI900.00     AUTR", "", "G01", "G02", nullptr, 81.0);
    if (!o->sans_dome) {
        pf_antenne(d, PF_NOM, "", o->sans_l1 ? nullptr : "G01", "G02", "G05", 90.0);
        pf_antenne(d, PF_NOM, "12345", "G01", "G02", "E05", 95.0);
    }
}

static inline void pf_rinex(ge_ds *d)
{
    pf_ligne(d, "     3.04           OBSERVATION DATA    M", "RINEX VERSION / TYPE");
    pf_ligne(d, "ESSA", "MARKER NAME");
    pf_ligne(d, "G    4 C1C L1C C2W L2W", "SYS / # / OBS TYPES");
    pf_ligne(d, "E    4 C1C L1C C5Q L5Q", "SYS / # / OBS TYPES");
    pf_ligne(d, "", "END OF HEADER");
    for (unsigned k = 0; k < 40; k++) {
        st_ds_printf(d, "> 2026 12 26  0 %2u %10.7f  0  4\n", k / 2, (double)(k % 2 * 30));
        for (unsigned s = 0; s < 4; s++) {
            st_ds_printf(d, "%c%02u", s < 2 ? 'G' : 'E', s + 1);
            for (unsigned q = 0; q < 4; q++) st_ds_printf(d, "%14.3f  ", 2.2e7 + 1000.0 * k + s + 0.125 * q);
            /* Les fichiers écrits par la Station n'ont pas d'espace en fin de ligne. */
            d->len -= 2;
            d->s[d->len] = '\0';
            ge_ds_ch(d, '\n');
        }
    }
}

#endif
