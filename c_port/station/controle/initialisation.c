/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* L'exécutable sans serveur : ni réseau, ni accès aux ports. */
#include "station/st_cli.h"
#include "station/st_files.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

int __real_st_cf_publish(const char *path, const void *p, size_t n, bool replace);
int __wrap_st_cf_publish(const char *path, const void *p, size_t n, bool replace);

int __wrap_st_cf_publish(const char *path, const void *p, size_t n, bool replace)
{
    const char *incident = getenv("ESSAI_PUBLICATION");
    const char *config = getenv("STATION_CONFIG");
    if (incident && config && !strcmp(path, config)) {
        if (!strcmp(incident, "coupure")) return -EIO;
        if (!strcmp(incident, "concurrence")) {
            static const char temoin[] = "fichier concurrent\n";
            int r = __real_st_cf_publish(path, temoin, sizeof temoin - 1, false);
            if (r) return r;
        }
    }
    return __real_st_cf_publish(path, p, n, replace);
}

static int servir(const char *config)
{
    const char *attendu = getenv("STATION_CONFIG");
    return attendu && !strcmp(config, attendu) ? 77 : 78;
}

int main(int argc, char **argv) { return st_cli_main(argc, argv, false, servir); }
