/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires et contrôles propres au C de l'exécutable (station-cli). */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_config.h"

/* Essais de parité : l'oracle Rust applique encore les limites simple/pro et l'ajout automatique
 * des récepteurs (écart voulu du 16/12/2026 : docs/migration-c/ecarts-station-tout-pro.md). Les
 * essais propres au C (c_*) remettent le comportement de production le temps de leur contrôle. */
__attribute__((constructor)) static void st_essai_mode_herite(void) { st_mode_herite_set(true); }
#include "../src/cli_int.h"

extern const handler_t CLI_HANDLERS[], RX_HANDLERS[], SETUP_HANDLERS[];
const handler_t *const HANDLER_SETS[] = {CLI_HANDLERS, RX_HANDLERS, SETUP_HANDLERS, nullptr};

static bool parent_is(const char *p, const char *want)
{
    ge_ds d = {0};
    bool some = st_rs_parent(p, &d);
    bool ok = want ? some && !strcmp(d.s ? d.s : "", want) : !some;
    ge_ds_free(&d);
    return ok;
}

static void c_paths(void)
{
    /* `Path::parent` de Rust */
    C_CHECK(parent_is("station.toml", ""), "parent d'un nom seul");
    C_CHECK(parent_is("/etc/x/station.toml", "/etc/x"), "parent absolu");
    C_CHECK(parent_is("/a", "/"), "parent sous la racine");
    C_CHECK(parent_is("/", nullptr), "racine sans parent");
    C_CHECK(parent_is("", nullptr), "chemin vide sans parent");
    C_CHECK(parent_is("a/b//", "a"), "barres finales");
    C_CHECK(parent_is("./a", "."), "point de tête");
    C_CHECK(parent_is(".", ""), "point seul");
    C_CHECK(parent_is("a/./b", "a"), "point intérieur");
    ge_ds d = {0};
    st_rs_join(&d, "", "secrets");
    C_CHECK(d.s && !strcmp(d.s, "secrets"), "join sur vide");
    ge_ds_free(&d);
    st_rs_join(&d, "/x/", "/abs");
    C_CHECK(d.s && !strcmp(d.s, "/abs"), "join absolu");
    ge_ds_free(&d);
}

static void c_err(void)
{
    st_err e = {0};
    st_err_from_alt(&e, "lecture de x: No such file or directory (os error 2)");
    ge_ds d = {0};
    st_err_debug(&d, &e);
    C_CHECK(d.s && !strcmp(d.s, "lecture de x\n\nCaused by:\n    No such file or directory (os error 2)"), "{:?} une cause");
    ge_ds_free(&d);
    st_err_context(&e, "haut");
    st_err_debug(&d, &e);
    C_CHECK(d.s && !strcmp(d.s, "haut\n\nCaused by:\n    0: lecture de x\n    1: No such file or directory (os error 2)"),
            "{:?} deux causes");
    ge_ds_free(&d);
    st_err_alt(&d, &e);
    C_CHECK(d.s && !strcmp(d.s, "haut: lecture de x: No such file or directory (os error 2)"), "{:#}");
    ge_ds_free(&d);
    st_err_free(&e);
}

static void c_args(void)
{
    char *v1[] = {"x", "--enroll-invitation", "i.json", "-c", "s.toml", "--enroll-attempts", "+3", nullptr};
    st_cli_args a;
    st_err e = {0};
    C_CHECK(st_cli_parse(7, v1, nullptr, false, &a, &e) == ST_CLI_ENROLL && a.enrollment_attempts == 3, "appairage");
    st_cli_args_free(&a);
    char *v2[] = {"x", "--enroll-invitation", "i.json", "--check", nullptr};
    C_CHECK(st_cli_parse(4, v2, nullptr, false, &a, &e) == ST_CLI_ERROR, "appairage combiné refusé");
    st_cli_args_free(&a);
    st_err_free(&e);
    char *v3[] = {"x", "--device", "/dev/a", "--device", "b=/dev/b", "--import-rtkbase", "s.conf", nullptr};
    C_CHECK(st_cli_parse(7, v3, nullptr, false, &a, &e) == ST_CLI_IMPORT && a.n_devices == 2, "reprise RTKBase");
    st_cli_args_free(&a);
    char *v4[] = {"x", "\xff", nullptr};
    C_CHECK(st_cli_parse(2, v4, nullptr, false, &a, &e) == ST_CLI_ERROR, "argument non UTF-8");
    st_cli_args_free(&a);
    st_err_free(&e);
}

void run_c_specific(void)
{
    c_paths();
    c_err();
    c_args();
}
