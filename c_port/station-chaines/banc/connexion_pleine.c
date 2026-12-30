/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Même tmpfs plein que connexion_pleine.py, dans un répertoire séparé. */
#include "station/st_uiauth.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    assert(argc == 2);
    st_sessions s;
    ge_ds e = {0};
    char debut[65], suite[65];
    st_sess_fingerprint("essai initial", debut);
    st_sess_fingerprint("essai modifié", suite);
    assert(st_sessions_load(&s, argv[1], debut));
    char *valeur = nullptr, *id = nullptr;
    assert(st_sessions_create(&s, "127.0.0.1", "essai", &valeur, &id, &e));
    assert(st_session_temporaire(&s, id));
    assert(st_sessions_validate(&s, valeur, strlen(valeur)));
    assert(st_sessions_rekey(&s, suite) == 1);
    assert(!st_sessions_validate(&s, valeur, strlen(valeur)));
    assert(!st_session_temporaire(&s, id));
    free(id);
    free(valeur);
    st_sessions_free(&s);
    ge_ds_free(&e);
    puts("Changement de mot de passe, session temporaire fermée");
    return 0;
}
