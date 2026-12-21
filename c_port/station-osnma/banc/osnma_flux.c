/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Fabrique les flux du banc d'OSNMA (jeu INVENTÉ : aucune donnée réelle, aucun flux de récepteur) :
 * un fichier par scénario dans le dossier donné ; le banc (osnma.py) les envoie à la Station, une
 * fois par seconde, comme le ferait un récepteur. Le bloc OSNMA suit le format SUPPOSÉ de
 * st_osnma.h. Usage : osnma_flux <dossier>. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osnma_trames.h"
#include "osnma_msm.h"

static bool ecrire(const char *dir, const char *nom, const uint8_t *p, size_t n)
{
    char chemin[512];
    snprintf(chemin, sizeof chemin, "%s/%s", dir, nom);
    FILE *f = fopen(chemin, "wb");
    if (!f) return false;
    bool ok = fwrite(p, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

/* Une seconde de flux : parasites, un bloc SBF d'un autre numéro, une trame UBX, puis (si osnma) le bloc. */
static bool seconde(const char *dir, const char *nom, bool osnma, unsigned code, uint64_t auth, uint64_t spoof)
{
    uint8_t buf[512];
    size_t m = 0, n;
    memcpy(buf + m, "\x24\x24\x00", 3);
    m += 3;
    uint8_t *o = ot_autre(4007, 52, &n);
    memcpy(buf + m, o, n);
    m += n;
    free(o);
    uint8_t pl[36] = {9, 8, 7};
    m += ot_ubx(0x01, 0x07, pl, sizeof pl, buf + m);
    if (osnma) {
        o = ot_osnma(36, code, 0.0021f, auth, spoof, &n);
        memcpy(buf + m, o, n);
        m += n;
        free(o);
    }
    return ecrire(dir, nom, buf, m);
}

/* Une seconde de flux pour le blocage : un message RTCM MSM7 Galileo (E02, E05, E07, E12 ; deux signaux)
 * puis le bloc OSNMA du scénario. Les messages sont inventés (osnma_msm.h). */
static bool seconde_msm(const char *dir, const char *nom, unsigned code, uint64_t auth, uint64_t spoof)
{
    static const unsigned sats[] = {2, 5, 7, 12}, sigs[] = {2, 6};
    size_t fn, n;
    uint8_t *msm = fabrique(7, sats, 4, sigs, 2, &fn);
    uint8_t *o = ot_osnma(36, code, 0.0021f, auth, spoof, &n);
    uint8_t *buf = malloc(fn + n);
    bool ok = msm && o && buf;
    if (ok) {
        memcpy(buf, msm, fn);
        memcpy(buf + fn, o, n);
        ok = ecrire(dir, nom, buf, fn + n);
    }
    free(msm);
    free(o);
    free(buf);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage : osnma_flux <dossier>\n");
        return 2;
    }
    const char *d = argv[1];
    bool ok = seconde(d, "sans_osnma.bin", false, 0, 0, 0);
    ok = seconde(d, "service.bin", true, ST_OSNMA_C_ACTIVE, 1ull << 1 | 1ull << 4 | 1ull << 11, 0) && ok;
    ok = seconde(d, "usurpation.bin", true, ST_OSNMA_C_ACTIVE, 1ull << 1 | 1ull << 4, 1ull << 6) && ok;
    ok = seconde(d, "echec.bin", true, ST_OSNMA_C_FAILED, 0, 0) && ok;
    ok = seconde(d, "initialisation.bin", true, ST_OSNMA_C_INIT, 0, 0) && ok;
    ok = seconde(d, "desactive.bin", true, ST_OSNMA_C_OFF, 0, 0) && ok;
    /* blocage : E07 refusé par le récepteur ; E07 jamais authentifié ; tous authentifiés */
    ok = seconde_msm(d, "bloc_usurpation.bin", ST_OSNMA_C_ACTIVE, 1ull << 1 | 1ull << 4 | 1ull << 11, 1ull << 6) && ok;
    ok = seconde_msm(d, "bloc_nonauth.bin", ST_OSNMA_C_ACTIVE, 1ull << 1 | 1ull << 4 | 1ull << 11, 0) && ok;
    ok = seconde_msm(d, "bloc_service.bin", ST_OSNMA_C_ACTIVE, 1ull << 1 | 1ull << 4 | 1ull << 6 | 1ull << 11, 0) && ok;
    ok = seconde_msm(d, "bloc_initialisation.bin", ST_OSNMA_C_INIT, 0, 0) && ok;
    if (!ok) {
        fprintf(stderr, "osnma_flux : écriture impossible dans %s\n", d);
        return 1;
    }
    return 0;
}
