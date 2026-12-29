/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Contrôle de construction sur l'hôte. On compare les données générées,
 * sans dépendre de l'architecture visée ni réécrire la table de référence. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/st_idna_tables.h"

#define MEMES(a, b) (sizeof(a) == sizeof(b) && !memcmp((a), (b), sizeof(a)))

int main(void)
{
    if (!MEMES(IDNA_MAP_EXPL, IDNA_NV_EXPL) || !MEMES(IDNA_MAP_DATA, IDNA_NV_DATA)) {
        fputs("Tables IDNA distinctes : rétablir les données propres à la validation.\n", stderr);
        return 1;
    }
    return 0;
}
