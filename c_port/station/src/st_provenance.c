/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Provenance d'une Station (voir st_provenance.h). Propre au C. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_provenance.h"

#include <stdlib.h>
#include <string.h>

#include "station/st_files.h"
#include "st_util.h"

/* Plus que n'en a un service (≈ 2 Kio) ; au-delà, le fichier n'est pas lu. */
#define UNIT_MAX ((size_t)64 * 1024)

int st_prov_parse_file(const char *s, size_t n)
{
    if (!s) return -1;
    if (n == 7 && !memcmp(s, "master\n", 7)) return 1;
    if (n == 8 && !memcmp(s, "station\n", 8)) return 0;
    return -1;
}

static bool path_char(char c) { return c != ' ' && c != '\t' && c != '"' && c != '\'' && c != '\0'; }

bool st_prov_parse_unit(const char *s, size_t n)
{
    if (!s) return false;
    static const char key[] = "ExecStart=";
    static const char name[] = ST_PROV_NOM_MASTER;
    const size_t kl = sizeof key - 1, nl = sizeof name - 1;
    size_t i = 0;
    while (i < n) {
        size_t e = i;
        while (e < n && s[e] != '\n') e++;
        size_t b = i;
        while (b < e && (s[b] == ' ' || s[b] == '\t')) b++;
        if (e - b >= kl && !memcmp(s + b, key, kl)) {
            for (size_t k = b + kl; k + nl <= e; k++) {
                if (memcmp(s + k, name, nl) != 0) continue;
                /* Mot entier de chemin : précédé de « / » ou d'un séparateur, suivi d'un
                 * séparateur ou de la fin de la ligne (pas « …-master2 », pas « x-rtkc… »). */
                bool before = k == b + kl || s[k - 1] == '/' || !path_char(s[k - 1]);
                bool after = k + nl == e || !path_char(s[k + nl]) || s[k + nl] == '\r';
                if (before && after) return true;
            }
        }
        i = e + 1;
    }
    return false;
}

bool st_prov_argv0_master(const char *argv0)
{
    if (!argv0) return false;
    const char *slash = strrchr(argv0, '/');
    return strcmp(slash ? slash + 1 : argv0, ST_PROV_NOM_MASTER) == 0;
}

bool st_prov_argv0_rtkc(const char *argv0)
{
    if (!argv0) return false;
    const char *slash = strrchr(argv0, '/');
    return strcmp(slash ? slash + 1 : argv0, ST_PROV_NOM_RTKC) == 0;
}

char *st_prov_base_dir(const char *config_path, const char *env_base)
{
    if (env_base) return st_strdup(env_base);
    const char *path = config_path ? config_path : "station.toml";
    const char *slash = strrchr(path, '/');
    return slash ? st_strndup(path, (size_t)(slash - path)) : st_strdup(".");
}

st_prov_source st_provenance(const char *base, const char *argv0, const char *unit_path, bool *master)
{
    *master = false;
    bool station_file = false;
    if (base) {
        ge_ds path = {0}, text = {0};
        ge_ds_cat(&path, base);
        if (path.len && path.s[path.len - 1] != '/') ge_ds_ch(&path, '/');
        ge_ds_cat(&path, "mode-transition/legacy-edition");
        int got = -1;
        if (!path.oom && st_cf_read_secret(path.s, 32, &text) == 0) got = st_prov_parse_file(text.s, text.len);
        ge_ds_free(&path);
        ge_ds_free(&text);
        if (got == 1) {
            *master = true;
            return ST_PROV_FICHIER;
        }
        if (got == 0) station_file = true;
    }
    /* Un fichier « station » ne retire pas le mode pro à une Station lancée comme Master : il a
     * pu être écrit avant un passage de l'édition Station à l'édition Master (le fichier ne
     * s'écrit qu'une fois). */
    if (st_prov_argv0_master(argv0)) {
        *master = true;
        return ST_PROV_NOM;
    }
    if (unit_path) {
        size_t n = 0;
        char *u = st_read_small(unit_path, UNIT_MAX, &n);
        bool m = u && st_prov_parse_unit(u, n);
        free(u);
        if (m) {
            *master = true;
            return ST_PROV_SERVICE;
        }
    }
    return station_file ? ST_PROV_FICHIER : ST_PROV_DEFAUT;
}

st_prov_source st_provenance_env(const char *config_path, const char *argv0, bool *master)
{
    char *base = st_prov_base_dir(config_path, getenv("STATION_BASE_DIR"));
    const char *unit = nullptr;
    if (getenv("INVOCATION_ID")) unit = getenv("STATION_UNIT_FILE") ? getenv("STATION_UNIT_FILE") : ST_PROV_UNITE;
    st_prov_source s = st_provenance(base, argv0, unit, master);
    free(base);
    return s;
}

const char *st_prov_source_text(st_prov_source s)
{
    switch (s) {
    case ST_PROV_FICHIER: return "mode-transition/legacy-edition";
    case ST_PROV_NOM: return "nom du programme";
    case ST_PROV_SERVICE: return "service systemd en place";
    case ST_PROV_DEFAUT: break;
    }
    return "aucune trace d'une édition Master";
}

static bool g_unique;
void st_prov_unique_set(bool on) { g_unique = on; }
bool st_prov_unique(void) { return g_unique; }
const char *st_prov_nom(bool master)
{
    if (g_unique) return "RTKC Station";
    return master ? "Station de RTK Community Master" : "Station de RTK Community";
}
const char *st_prov_texte(const char *edition, const char *unique) { return g_unique ? unique : edition; }

const char *st_prov_update_edition(bool master, const char *e, size_t n)
{
    const char *own = master ? "master" : "station";
    if (e && n == strlen(own) && !memcmp(e, own, n)) return own;
    if (g_unique && master && e && n == 7 && !memcmp(e, "station", 7)) return "station";
    return nullptr;
}
