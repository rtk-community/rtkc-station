/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Fichier de réglages refusé : recherche de la ligne en cause et lecture de la table [api]. */
#include "../src/st_secours.c"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t n)
{
    ge_ds t = {0};
    st_config c;
    if (n > 4096 || !ge_utf8_valid((const char *)data, n)) return 0;
    ge_ds_catn(&t, (const char *)data, n);
    expliquer("station.toml", &t, true, "raison");
    if (S.ligne > n + 1) abort();
    ge_ds d = {0};
    phrase(&d);
    ge_ds_free(&d);
    lieu l = {0};
    lieu_texte(&t, "base", &l);
    sj_free(lieu_json(&l));
    if (table_api(&t, &c)) st_config_free(&c);
    if (st_config_parse("", 0, &c)) {
        acces_strict(&t, &c);
        table_notify(&t, &c);
        st_config_free(&c);
    }
    st_secours_clear();
    ge_ds_free(&t);
    return 0;
}
