/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* « crx-essai compresser | decompresser » de l'entrée vers la sortie, par le moteur : la référence de
 * station-position/banc/extrait.py. La compression va au fil de l'eau. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_engine/ge_crinex.h"

static int ecrire(void *ctx, const char *p, size_t n)
{
    return fwrite(p, 1, n, ctx) == n ? 0 : 1;
}

int main(int argc, char **argv)
{
    ge_crx_error e = {0};
    static char bloc[1 << 16];
    size_t n;
    if (argc == 2 && !strcmp(argv[1], "compresser")) {
        ge_crx_writer *w = nullptr;
        if (ge_crx_writer_new(ecrire, stdout, "essai", 5, "31-Dec-26 00:00", 15, &w) != 0) return 1;
        int r = 0;
        while (!r && (n = fread(bloc, 1, sizeof bloc, stdin)) > 0) r = ge_crx_writer_write(w, bloc, n, &e);
        if (!r) r = ge_crx_writer_finish(w, &e);
        ge_crx_writer_free(w);
        ge_crx_error_free(&e);
        return r != 0;
    }
    size_t cap = 1 << 26, k = 0;
    char *t = malloc(cap);
    while (t && (n = fread(t + k, 1, cap - k, stdin)) > 0) k += n;
    ge_string out = {0};
    int r = t ? ge_crx_decompress(t, k, &out, &e) : 1;
    if (!r) r = ecrire(stdout, out.s, out.len);
    ge_string_free(&out);
    ge_crx_error_free(&e);
    free(t);
    return r != 0;
}
