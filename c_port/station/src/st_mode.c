/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/mode.rs (voir st_mode.h). */
#include "station/st_mode.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "station/st_files.h"
#include "st_util.h"

const char *st_mode_code(st_mode m) { return m == ST_MODE_PRO ? "pro" : "simple"; }

static const char *edition_code(st_mode edition_mode) { return edition_mode == ST_MODE_PRO ? "master" : "station"; }

int st_mode_remember_edition(const char *base, st_mode edition_mode, ge_ds *err)
{
    ge_ds path = {0}, value = {0};
    ge_ds_cat(&path, base);
    if (path.len && path.s[path.len - 1] != '/') ge_ds_ch(&path, '/');
    ge_ds_cat(&path, "mode-transition/legacy-edition");
    st_ds_printf(&value, "%s\n", edition_code(edition_mode));
    ge_ds existing = {0};
    int r = st_cf_read_secret(path.s, 32, &existing);
    if (r == 0) {
        if (existing.len != value.len || memcmp(existing.s, value.s, value.len) != 0) {
            ge_ds_cat(err, "provenance d’édition contradictoire");
            r = -1;
        }
    } else if (r == -ENOENT) {
        r = st_cf_create_secret(path.s, value.s, value.len) == 0 ? 0 : -1;
        if (r) ge_ds_cat(err, "provenance non créée");
    } else {
        ge_ds_cat(err, "provenance illisible");
        r = -1;
    }
    ge_ds_free(&existing);
    ge_ds_free(&path);
    ge_ds_free(&value);
    return r;
}

st_valid st_mode_load(const char *path, const char *base, st_mode edition_mode, st_config *out, ge_ds *err)
{
    memset(out, 0, sizeof *out);
    ge_ds text = {0};
    if (st_cf_read_external(path, &text) != 0) {
        ge_ds_cat(err, "lecture refusée");
        return ST_VALID_ERR;
    }
    bool ok = st_config_parse(text.s, text.len, out);
    ge_ds_free(&text);
    if (!ok) {
        ge_ds_cat(err, "station.toml invalide");
        return ST_VALID_ERR;
    }
    if (out->mode != ST_MODE_NONE && !st_mode_herite())
        fprintf(stderr, "WARN [config] la clé `mode` de station.toml n'a plus d'effet : toutes les fonctions "
                        "(jusqu'à 4 récepteurs, enregistrement horaire, secours, contrôle croisé) sont "
                        "disponibles d'origine ; elle est ignorée\n");
    /* startup_mode */
    st_valid v = st_config_validate_mode(out, ST_MODE_PRO, err);
    if (v != ST_VALID_OK) {
        st_config_free(out);
        return v;
    }
    st_mode requested = st_config_mode(out, edition_mode), inferred = requested;
    if (requested == ST_MODE_SIMPLE) {
        ge_ds e2 = {0};
        st_valid s = st_config_validate_mode(out, ST_MODE_SIMPLE, &e2);
        ge_ds_free(&e2);
        if (s == ST_VALID_TRANCHE2) {
            st_config_free(out);
            return s;
        }
        if (s == ST_VALID_ERR) inferred = ST_MODE_PRO; /* configuration avancée conservée en mode pro */
    }
    ge_ds e3 = {0};
    (void)st_mode_remember_edition(base, edition_mode, &e3); /* journalisé en Rust, sans effet */
    ge_ds_free(&e3);
    /* with_effective_mode */
    if (inferred != st_config_mode(out, edition_mode)) out->mode = inferred;
    return ST_VALID_OK;
}
