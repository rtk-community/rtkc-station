/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Source du faux exécutable de l'oracle des mises à jour : FAUX_C de
 * c_port/oracle-station-majour/src/m_manualupd.rs, recopié tel quel. `cc -O1 -o faux faux.c`
 * (gcc 13.3.0 d'Ubuntu 24.04, x86_64) redonne faux-exe.bin octet pour octet (voir
 * station/gel-oracles/README.md). */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static char b[1 << 22];
int main(void) {
    FILE *f = fopen("/proc/self/exe", "rb");
    if (!f) return 9;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    char *p = 0;
    for (size_t i = 0; i + 9 <= n; i++)
        if (!memcmp(b + i, "@@MJCFG@@", 9)) p = b + i + 9;
    if (!p || p + 2 > b + n) return 8;
    char mode = p[0];
    int code = (unsigned char)p[1];
    size_t len = (size_t)(b + n - (p + 2));
    if (mode == 'p') {
        fwrite(p + 2, 1, len, stdout);
        fflush(stdout);
        return code;
    }
    if (mode == 'l')
        for (;;)
            if (fwrite("0123456789", 1, 10, stdout) != 10) return 1;
    if (mode == 's') {
        sleep(30);
        return 0;
    }
    if (mode == 'c') {
        fclose(stdout);
        sleep(30);
        return 0;
    }
    return 7;
}
