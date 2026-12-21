/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Trames FABRIQUÉES pour les essais d'OSNMA (jeu inventé : aucune donnée réelle, aucun flux de
 * récepteur). Le bloc OSNMA suit le format SUPPOSÉ de st_osnma.h ; les autres trames (UBX
 * NAV-PVT/MON-HW de forme valide, bloc SBF d'un autre numéro) servent à vérifier qu'un récepteur
 * sans OSNMA ne donne rien et que le déframage ne se trompe pas. */
#ifndef OSNMA_TRAMES_H
#define OSNMA_TRAMES_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_engine/ge_sbf.h"
#include "station/st_osnma.h"

static inline void ot_put4(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Bloc OSNMA de `total` octets (16, 20, 28 ou 36 ; en-tête compris) : code d'état, écart de
 * l'heure, masques. Rend le tampon (à libérer par free) et sa taille. */
static inline uint8_t *ot_osnma(unsigned total, unsigned code, float delta, uint64_t auth, uint64_t spoof, size_t *n)
{
    uint8_t body[28] = {0};
    ot_put4(body, 123456); /* TOW */
    body[4] = 2400 & 0xFF;
    body[5] = 2400 >> 8; /* WNc */
    body[6] = (uint8_t)code;
    uint32_t raw;
    memcpy(&raw, &delta, 4);
    ot_put4(body + 8, raw);
    ot_put4(body + 12, (uint32_t)auth);
    ot_put4(body + 16, (uint32_t)(auth >> 32));
    ot_put4(body + 20, (uint32_t)spoof);
    ot_put4(body + 24, (uint32_t)(spoof >> 32));
    ge_bytes b = {0};
    if (ge_sbf_block(ST_OSNMA_SBF_ID, 0, body, total - 8, &b) != 0) abort();
    *n = b.n;
    return b.b;
}

/* Autre bloc SBF (numéro quelconque, corps arbitraire). */
static inline uint8_t *ot_autre(uint16_t id, size_t corps, size_t *n)
{
    uint8_t body[64] = {0};
    for (size_t i = 0; i < corps && i < sizeof body; i++) body[i] = (uint8_t)(i * 7 + 1);
    ge_bytes b = {0};
    if (ge_sbf_block(id, 0, body, corps, &b) != 0) abort();
    *n = b.n;
    return b.b;
}

/* Trame UBX valide (somme de contrôle Fletcher 8 bits), classe/numéro/charge au choix. */
static inline size_t ot_ubx(uint8_t cls, uint8_t id, const uint8_t *pl, size_t len, uint8_t *out)
{
    out[0] = 0xB5;
    out[1] = 0x62;
    out[2] = cls;
    out[3] = id;
    out[4] = (uint8_t)len;
    out[5] = (uint8_t)(len >> 8);
    if (len) memcpy(out + 6, pl, len);
    uint8_t a = 0, b = 0;
    for (size_t i = 2; i < 6 + len; i++) {
        a = (uint8_t)(a + out[i]);
        b = (uint8_t)(b + a);
    }
    out[6 + len] = a;
    out[7 + len] = b;
    return 8 + len;
}

#endif
