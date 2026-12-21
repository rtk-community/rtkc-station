/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : Config::validate et ses petites dépendances. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_valid.h"
#include "st_th.h"

static bool h_validate(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_config c;
    if (!st_config_parse(t, n, &c)) return false;
    static const st_mode M[2] = {ST_MODE_SIMPLE, ST_MODE_PRO};
    bool ok = true;
    for (int k = 0; k < 2; k++) {
        ge_ds e = {0};
        st_valid v = st_config_validate(&c, M[k], &e);
        if (v == ST_VALID_OK) {
            sb_tok(out, "OK");
        } else if (v == ST_VALID_ERR) {
            sb_tok(out, "E");
            /* Erreur de serde_json dans l'historique de clés : comparée par classe. */
            if (e.s && !strcmp(e.s, "historique de clés : JSON refusé"))
                sb_xs(out, "E-json");
            else
                sb_x(out, e.s ? e.s : "", e.len);
        } else {
            ok = false; /* l'oracle n'envoie pas de section de la tranche 2 */
        }
        ge_ds_free(&e);
    }
    st_config_free(&c);
    return ok;
}

static bool h_socket(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    sb_b(out, st_rust_socket_addr_ok(s, n));
    return true;
}

static bool h_remote(tr_t *in, sb_t *out)
{
    sb_b(out, st_check_remote(th_str(in)));
    return true;
}

static bool h_pubkey(tr_t *in, sb_t *out)
{
    sb_b(out, st_public_key_valid(th_str(in)));
    return true;
}

static bool h_debug(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    ge_ds d = {0};
    st_debug_str(&d, s, n);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    return true;
}

const handler_t VALID_HANDLERS[] = {
    {"st_config_validate", h_validate},
    {"st_socket_addr", h_socket},
    {"st_check_remote", h_remote},
    {"st_public_key_valid", h_pubkey},
    {"st_debug_str", h_debug},
    {nullptr, nullptr},
};
