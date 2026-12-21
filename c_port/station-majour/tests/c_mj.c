/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C du point 5 de la tranche 2 (mises à jour). */
#include "mj_th.h"

#include "station/st_update.h"
#include "station/st_settings.h"

static int prec(const char *a, const char *b)
{
    st_semver x, y;
    if (!st_semver_parse(a, strlen(a), &x) || !st_semver_parse(b, strlen(b), &y)) return 9;
    return st_semver_cmp_precedence(&x, &y);
}

static void c_semver(void)
{
    /* Ordre de la spécification SemVer 2.0.0 (§ 11). */
    static const char *const O[] = {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta",
                                    "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0"};
    for (size_t i = 0; i + 1 < 8; i++) C_CHECK(prec(O[i], O[i + 1]) == -1 && prec(O[i + 1], O[i]) == 1, O[i]);
    C_CHECK(prec("1.0.0+a", "1.0.0+b") == 0, "métadonnées de construction ignorées");
    st_semver v;
    C_CHECK(!st_semver_parse("01.0.0", 6, &v) && !st_semver_parse("1.0.0-01", 8, &v), "zéros de tête");
    C_CHECK(st_semver_parse("1.0.0+01", 8, &v), "zéro de tête permis dans la construction");
}

static void c_permit(void)
{
    C_CHECK(st_write_permit_acquire() && !st_write_permit_acquire(), "porte exclusive");
    st_write_permit_release();
    C_CHECK(st_write_permit_acquire(), "porte rouverte");
    st_write_permit_release();
}

void run_c_specific(void)
{
    c_semver();
    c_permit();
}
