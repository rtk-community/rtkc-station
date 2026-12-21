/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outil du banc de comparaison avec tools/antennes_igs.py : pour chaque fichier donné, une ligne
 * JSON (erreurs, comptes, version, édition, noms et décalages G01 arrondis à 2 décimales comme
 * `round(x, 2)`). Usage : atx_liste fichier...  */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_antex.h"

static void chaine(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\')
            printf("\\%c", c);
        else if (c < 0x20 || c > 0x7e)
            printf("\\u%04x", c);
        else
            putchar(c);
    }
    putchar('"');
}

static int un_fichier(const char *chemin)
{
    FILE *f = fopen(chemin, "rb");
    if (!f) return -1;
    uint8_t *b = nullptr;
    size_t n = 0, cap = 0;
    bool ok = true;
    for (;;) {
        if (n == cap) {
            size_t nc = cap ? cap * 2 : 65536;
            if (nc > ST_ATX_MAX_OCTETS + 65536) nc = ST_ATX_MAX_OCTETS + 65536;
            if (nc == cap) break;
            uint8_t *x = realloc(b, nc);
            if (!x) {
                ok = false;
                break;
            }
            b = x;
            cap = nc;
        }
        size_t k = fread(b + n, 1, cap - n, f);
        n += k;
        if (k == 0) break;
    }
    if (ferror(f)) ok = false;
    fclose(f);
    if (!ok) {
        free(b);
        return -1;
    }
    st_atx_liste l;
    st_atx_err e = st_atx_lire(b, n, &l);
    size_t ligne_lire = l.ligne_err;
    st_atx_err v = e == ST_ATX_OK ? st_atx_verifier(b, n, &l) : e;
    printf("{\"lire\":%d,\"ligne\":%zu,\"verif\":%d,\"individuelles\":%zu,\"satellites\":%zu,\"illisibles\":%zu,"
           "\"sans_g01\":%zu,\"version\":",
           (int)e, ligne_lire, (int)v, l.n_individuelles, l.n_satellites, l.n_illisibles, l.n_sans_g01);
    chaine(l.version);
    printf(",\"edition\":");
    chaine(l.edition);
    printf(",\"antennes\":[");
    for (size_t i = 0; i < l.n; i++) {
        printf("%s[", i ? "," : "");
        chaine(l.a[i].nom);
        if (l.a[i].g01)
            printf(",[%.17g,%.17g,%.17g]]", st_atx_arrondi2(l.a[i].neu[0]), st_atx_arrondi2(l.a[i].neu[1]),
                   st_atx_arrondi2(l.a[i].neu[2]));
        else
            printf(",null]");
    }
    printf("]}\n");
    st_atx_liberer(&l);
    free(b);
    return 0;
}

int main(int argc, char **argv)
{
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        if (un_fichier(argv[i]) != 0) {
            fprintf(stderr, "%s : illisible\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}
