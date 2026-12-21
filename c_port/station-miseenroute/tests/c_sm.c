/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C des points 4 et 5 de la tranche 2. */
#include "sm_th.h"

#include "station/st_rxlogin.h"
#include "station/st_setup.h"

static void c_setup(void)
{
    char a[12], b[12];
    C_CHECK(st_setup_new_code(a) && st_setup_new_code(b), "tirage du code");
    C_CHECK(strlen(a) == 11 && a[5] == '-', "forme ABCDE-FGHJK");
    bool alpha = true;
    for (size_t i = 0; i < 11; i++)
        if (i != 5) alpha &= strchr("ABCDEFGHJKLMNPQRSTUVWXYZ23456789", a[i]) != nullptr;
    C_CHECK(alpha, "alphabet sans I, O, 0, 1");
    C_CHECK(strcmp(a, b) != 0, "deux codes différents");
    ge_ds d = {0};
    st_setup_normalize_code(&d, "ab-cd e\xc3\xa9", 9);
    C_CHECK(d.s && !strcmp(d.s, "ABCDE\xc3\xa9"), "normalize_code");
    ge_ds_free(&d);
}

static void c_rxlogin(void)
{
    st_rxlogin l;
    ge_ds e = {0};
    C_CHECK(!st_rxlogin_new(&l, "", 0, "x", 1, &e) && e.len, "champ vide refusé");
    ge_ds_free(&e);
    C_CHECK(st_rxlogin_new(&l, "u", 1, "p", 1, nullptr), "identifiant valable");
    st_rxlogin_free(&l);
    st_rxlogin_free(&l); /* double libération sans effet */
    C_CHECK(l.user == nullptr, "remise à zéro");
}

void run_c_specific(void)
{
    c_setup();
    c_rxlogin();
}
