/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* libFuzzer : la préparation des fichiers de PRIDE (sp_second.c) sur des mesures ou des éphémérides
 * quelconques, en clair, en gzip ou en Hatanaka. Le premier octet choisit le fichier atteint.
 * Fichiers de travail : préfixe FZ_POSITION. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_pride.h"
#include "station/st_service.h"

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n);

static char dossier[256];

static void ecrire(const char *nom, const void *d, size_t n)
{
    char c[600];
    snprintf(c, sizeof c, "%s/%s", dossier, nom);
    FILE *f = fopen(c, "wb");
    if (!f) abort();
    if (n && fwrite(d, 1, n, f) != n) abort();
    fclose(f);
}

/* Ne retire que ce que la préparation vient d'écrire, sous son propre dossier de travail. */
static void ranger(void)
{
    char c[600];
    for (int k = 0; k < ST_PRIDE_F_N; k++) {
        snprintf(c, sizeof c, "%s/" ST_SECOND_DOSSIER "/%s", dossier, st_pride_fichier_nom((st_pride_fichier)k));
        (void)unlink(c);
    }
    snprintf(c, sizeof c, "%s/" ST_SECOND_DOSSIER "/" ST_SECOND_SESSION, dossier);
    (void)unlink(c);
    snprintf(c, sizeof c, "%s/" ST_SECOND_DOSSIER, dossier);
    (void)rmdir(c);
}

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    static const char SAINES[] = "     3.04           OBSERVATION DATA    M                   RINEX VERSION / TYPE\n"
                                 "> 2026 12 06 00 00  0.0000000  0  0\n> 2026 12 06 23 59 30.0000000  0  0\n";
    static const char *const NOMS[ST_SECOND_N] = {"m", "n", "o", "c", "b", "r", "a"};
    if (!dossier[0]) {
        const char *d = getenv("FZ_POSITION");
        snprintf(dossier, sizeof dossier, "%s-%d", d ? d : "fz-second", (int)getpid());
        (void)mkdir(dossier, 0700);
        for (int k = 2; k < ST_SECOND_N; k++) ecrire(NOMS[k], "x\n", 2);
    }
    if (!n) return 0;
    bool nav = p[0] & 1;
    ecrire("m", nav ? (const void *)SAINES : (const void *)(p + 1), nav ? sizeof SAINES - 1 : n - 1);
    ecrire("n", nav ? (const void *)(p + 1) : (const void *)"", nav ? n - 1 : 0);
    (void)st_second_preparer(dossier, NOMS);
    ranger();
    return 0;
}
