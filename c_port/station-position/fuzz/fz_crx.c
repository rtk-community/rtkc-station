/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Hatanaka ligne à ligne (sp_crx.c) sur une entrée quelconque ; quand lui et le moteur acceptent un texte
 * ASCII, ils doivent rendre les mêmes lignes. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/sp_crx.h"
#include "gnss_engine/ge_crinex.h"

#define SORTIE_MAX ((size_t)1 << 20)

typedef struct {
    const char *p;
    size_t n;
} texte;

static int lire(void *ctx, char *l, size_t cap, size_t *n)
{
    texte *t = ctx;
    if (!t->n) return 0;
    const char *fin = memchr(t->p, '\n', t->n);
    size_t k = fin ? (size_t)(fin - t->p) : t->n, pris = k + (fin != nullptr);
    if (k >= cap) return -1;
    memcpy(l, t->p, k);
    t->p += pris;
    t->n -= pris;
    while (k && l[k - 1] == '\r') k--;
    l[k] = '\0';
    *n = k;
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    bool ascii = true;
    for (size_t i = 0; i < n; i++) ascii = ascii && (d[i] == '\n' || (d[i] >= ' ' && d[i] < 127));
    ge_string bloc = {0};
    ge_crx_error e = {0};
    bool moteur = ge_crx_decompress_limited((const char *)d, n, SORTIE_MAX, &bloc, &e) == 0;
    ge_crx_error_free(&e);
    texte t = {(const char *)d, n};
    sp_crx *c = sp_crx_new(lire, &t);
    char l[SP_CRX_LIGNE], *tout = malloc(SORTIE_MAX);
    size_t k = 0, ln;
    int r = -1;
    while (c && tout && (r = sp_crx_ligne(c, l, sizeof l, &ln)) == 1) {
        size_t m = strlen(l);
        if (k + m + 1 >= SORTIE_MAX) {
            r = -1;
            break;
        }
        memcpy(tout + k, l, m);
        k += m;
        tout[k++] = '\n';
    }
    if (ascii && moteur && r == 0 && (k != bloc.len || (k && memcmp(tout, bloc.s, k)))) abort();
    free(tout);
    sp_crx_free(c);
    ge_string_free(&bloc);
    return 0;
}
