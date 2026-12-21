/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de `Secret::load`, `tls_ca` et `Config::load` (station-core/src/config.rs) : lectures de
 * fichiers relatifs au dossier de configuration. Les secrets lus sont effacés par
 * OPENSSL_cleanse quand l'appelant les libère par st_secret_free. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_config.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <openssl/crypto.h>

#include "st_util.h"

static void join(ge_ds *d, const char *base, const char *f)
{
    if (f[0] == '/') {
        ge_ds_cat(d, f);
        return;
    }
    /* Path::join : séparateur ajouté si la base ne finit pas par « / » (base vide : rien) */
    ge_ds_cat(d, base);
    if (d->len && d->s[d->len - 1] != '/') ge_ds_ch(d, '/');
    ge_ds_cat(d, f);
}

/* Cause du dernier échec de read_all (errno, 0 : UTF-8 invalide). */
static int g_cause;

static bool read_all(const char *path, ge_ds *out)
{
    g_cause = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        g_cause = errno;
        return false;
    }
    struct stat st;
    if (fstat(fileno(f), &st) == 0 && S_ISDIR(st.st_mode)) { /* lire un dossier échoue (EISDIR) */
        fclose(f);
        g_cause = EISDIR;
        return false;
    }
    char b[4096];
    size_t r;
    ge_ds_catn(out, "", 0);
    while ((r = fread(b, 1, sizeof b, f)) > 0) ge_ds_catn(out, b, r);
    bool ok = !ferror(f) && !out->oom;
    OPENSSL_cleanse(b, sizeof b);
    fclose(f);
    return ok;
}

static st_secret_warn_fn g_warn;

void st_secret_set_warn(st_secret_warn_fn f) { g_warn = f; }

/* `warn_if_readable_by_others` : `fs::metadata` (suit un lien), puis mode & 0o077. */
static void warn_if_readable_by_others(const char *path)
{
    struct stat st;
    if (!g_warn || !path || stat(path, &st) != 0 || (st.st_mode & 077) == 0) return;
    ge_ds m = {0};
    st_ds_printf(&m, "le fichier de secret %s est lisible par d'autres comptes (chmod 600 conseillé)", path);
    if (m.s && !m.oom) g_warn("station_core::config", m.s);
    ge_ds_free(&m);
}

int st_secret_load_chain(const st_secret *s, const char *base, ge_ds *out, ge_ds *err)
{
    int r = st_secret_load(s, base, out, err);
    if (r < 0 && s->password_file) {
        if (g_cause)
            st_ds_printf(err, ": %s (os error %d)", strerror(g_cause), g_cause);
        else
            ge_ds_cat(err, ": stream did not contain valid UTF-8");
    }
    return r;
}

int st_secret_load(const st_secret *s, const char *base, ge_ds *out, ge_ds *err)
{
    if (s->password_file) {
        ge_ds p = {0};
        join(&p, base, s->password_file);
        ge_ds t = {0};
        if (!p.oom) warn_if_readable_by_others(p.s);
        bool ok = !p.oom && read_all(p.s, &t) && ge_utf8_valid(t.s, t.len);
        if (!ok) {
            st_ds_printf(err, "lecture du fichier de secret %s", p.s ? p.s : "");
            if (t.s) OPENSSL_cleanse(t.s, t.len);
            ge_ds_free(&t);
            ge_ds_free(&p);
            return -1;
        }
        while (t.len && (t.s[t.len - 1] == '\r' || t.s[t.len - 1] == '\n')) t.s[--t.len] = 0;
        ge_ds_catn(out, t.s, t.len);
        OPENSSL_cleanse(t.s, t.len);
        ge_ds_free(&t);
        ge_ds_free(&p);
        return 1;
    }
    if (s->password_env) {
        const char *v = getenv(s->password_env);
        if (!v || !ge_utf8_valid(v, strlen(v))) { /* std::env::var : absente ou hors Unicode */
            st_ds_printf(err, "variable %s absente", s->password_env);
            return -1;
        }
        ge_ds_cat(out, v);
        return 1;
    }
    return 0;
}

void st_secret_free(ge_ds *d)
{
    if (d->s) OPENSSL_cleanse(d->s, d->len);
    ge_ds_free(d);
}

int st_tls_ca(const char *base, const char *ca_file, ge_ds *out, ge_ds *err)
{
    if (!ca_file) return 0;
    ge_ds p = {0};
    join(&p, base, ca_file);
    if (p.oom || !read_all(p.s, out)) {
        st_ds_printf(err, "lecture de l'autorité de certification %s", p.s ? p.s : "");
        ge_ds_free(&p);
        return -1;
    }
    ge_ds_free(&p);
    return 1;
}

int st_config_load(const char *path, st_config *out, ge_ds *err)
{
    ge_ds t = {0};
    if (!read_all(path, &t) || !ge_utf8_valid(t.s, t.len)) {
        st_ds_printf(err, "lecture de %s", path);
        ge_ds_free(&t);
        return -1;
    }
    bool ok = st_config_parse(t.s, t.len, out);
    ge_ds_free(&t);
    if (!ok) {
        ge_ds_cat(err, "station.toml invalide");
        return -1;
    }
    return 0;
}
