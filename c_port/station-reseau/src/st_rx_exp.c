/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Récepteurs expérimentaux : reconnaissance seulement. Voir st_rx_exp.h. */
#include "station/st_rx_exp.h"

#include <stddef.h>
#include <string.h>

#define LIM 512

/* `mot` (minuscules) apparaît-il dans les LIM premiers octets de `s`, sans tenir compte de la
 * casse ASCII ? */
static bool contient(const char *s, const char *mot)
{
    if (!s) return false;
    size_t m = strlen(mot), n = 0;
    while (n < LIM && s[n]) n++;
    for (size_t i = 0; i + m <= n; i++) {
        size_t k = 0;
        while (k < m) {
            char c = s[i + k];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            if (c != mot[k]) break;
            k++;
        }
        if (k == m) return true;
    }
    return false;
}

static st_rx_exp de_texte(const char *s)
{
    /* Le module se nomme « LG290P » chez Quectel ; le seul nom « Quectel » ne suffit pas (autres
     * modules de la marque, non essayés). */
    if (contient(s, "lg290p")) return ST_RXE_QUECTEL_LG290P;
    /* Septentrio mosaic-G5 : « mosaic-g5 » (ou « mosaic_g5 », « mosaicg5 ») et la variante. P3H
     * avant P3 ; P3, P1, T et P8 ne sont pas reconnus (non demandés). */
    if (contient(s, "mosaic-g5") || contient(s, "mosaic_g5") || contient(s, "mosaicg5") || contient(s, "mosaic g5")) {
        if (contient(s, "p3h")) return ST_RXE_SEPT_G5_P3H;
        if (contient(s, "p6")) return ST_RXE_SEPT_G5_P6;
    }
    return ST_RXE_AUCUN;
}

st_rx_exp st_rx_exp_reconnaitre(const char *port, const char *annonce, st_rx_exp_src *src)
{
    st_rx_exp r = de_texte(annonce);
    st_rx_exp_src s = r ? ST_RXE_SRC_1033 : ST_RXE_SRC_AUCUNE;
    if (!r) {
        const char *b = port ? strrchr(port, '/') : nullptr;
        r = de_texte(b ? b + 1 : port);
        if (r) s = ST_RXE_SRC_PORT;
    }
    if (src) *src = s;
    return r;
}

const char *st_rx_exp_nom(st_rx_exp r)
{
    switch (r) {
    case ST_RXE_QUECTEL_LG290P: return "Quectel LG290P";
    case ST_RXE_SEPT_G5_P3H: return "Septentrio mosaic-G5 P3H";
    case ST_RXE_SEPT_G5_P6: return "Septentrio mosaic-G5 P6";
    case ST_RXE_AUCUN: break;
    }
    return nullptr;
}
const char *st_rx_exp_cle(st_rx_exp r)
{
    switch (r) {
    case ST_RXE_QUECTEL_LG290P: return "quectel_lg290p";
    case ST_RXE_SEPT_G5_P3H: return "septentrio_mosaic_g5_p3h";
    case ST_RXE_SEPT_G5_P6: return "septentrio_mosaic_g5_p6";
    case ST_RXE_AUCUN: break;
    }
    return nullptr;
}
const char *st_rx_exp_src_nom(st_rx_exp_src s)
{
    return s == ST_RXE_SRC_PORT ? "port" : s == ST_RXE_SRC_1033 ? "1033" : nullptr;
}
