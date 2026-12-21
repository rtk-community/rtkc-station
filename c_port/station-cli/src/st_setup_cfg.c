/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Assistant de mise en route, partie sans réseau (station-core/src/setup.rs) : `build_config`,
 * `add_receiver`, `write_files` / `write_files_named`, `write_private`. Lot A, tranche 2,
 * point 7 (station-cli). */
#define _POSIX_C_SOURCE 200809L
#include "cli_int.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/crypto.h>

#include "station/st_valid.h"
#include "station/st_provenance.h"
#include "../../station/src/st_util.h"

void st_caster_req_free(st_caster_req *c)
{
    free(c->host);
    free(c->mountpoint);
    free(c->user);
    if (c->password) OPENSSL_cleanse(c->password, strlen(c->password));
    free(c->password);
    *c = (st_caster_req){0};
}

void st_save_req_free(st_save_req *r)
{
    free(r->name);
    free(r->update_signing_key);
    free(r->input.device);
    free(r->input.address);
    free(r->antenna);
    free(r->frame);
    free(r->origin);
    st_caster_req_free(&r->caster);
    *r = (st_save_req){0};
}

/* `s.trim().chars().take(k).collect()` (nullptr si vide et `nonempty`). */
static char *trim_take(const char *s, size_t k, bool nonempty, bool *oom)
{
    ge_sv t = ge_sv_take_chars(ge_sv_trim(ge_sv_cstr(s)), k);
    if (nonempty && !t.n) return nullptr;
    char *r = st_strndup(t.p, t.n);
    if (!r) *oom = true;
    return r;
}

static char *xdup(const char *s, bool *oom)
{
    if (!s) return nullptr;
    char *r = st_strdup(s);
    if (!r) *oom = true;
    return r;
}

static bool blank(const char *s) { return ge_sv_trim(ge_sv_cstr(s)).n == 0; }

bool st_setup_build_config(const st_save_req *r, st_config *out, ge_ds *err)
{
    memset(out, 0, sizeof *out);
    bool oom = false;
    char *key = r->update_signing_key ? trim_take(r->update_signing_key, SIZE_MAX, true, &oom) : nullptr;
    if (key && !st_public_key_valid(key)) {
        free(key);
        ge_ds_cat(err, "clé publique de publication Ed25519 invalide");
        return false;
    }
    if (r->has_position && !(r->lat >= -90.0 && r->lat <= 90.0 && r->lon >= -180.0 && r->lon <= 180.0 &&
                             r->h >= -500.0 && r->h <= 9000.0)) {
        free(key);
        ge_ds_cat(err, "position hors limites");
        return false;
    }
    out->version = ST_CONFIG_VERSION;
    out->name = trim_take(r->name ? r->name : "", 64, false, &oom);
    out->update_signing_key = key;
    out->listen = xdup("0.0.0.0:8080", &oom);
    out->pipelines = calloc(1, sizeof *out->pipelines);
    if (!out->pipelines) {
        st_config_free(out);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    out->n_pipelines = 1;
    st_pipeline *p = &out->pipelines[0];
    p->id = xdup("base", &oom);
    p->enabled = true;
    p->failover_after_s = 10;
    p->inputs = calloc(1, sizeof *p->inputs);
    p->outputs = calloc(1, sizeof *p->outputs);
    if (!p->inputs || !p->outputs) oom = true;
    if (p->inputs) {
        p->n_inputs = 1;
        st_input *in = &p->inputs[0];
        if (r->input.tcp) {
            in->kind = ST_IN_TCP;
            in->address = xdup(r->input.address ? r->input.address : "", &oom);
        } else {
            in->kind = ST_IN_SERIAL;
            in->device = xdup(r->input.device ? r->input.device : "", &oom);
            in->baud = r->input.has_baud ? r->input.baud : 115200;
        }
        in->role = ST_ROLE_RECEIVER;
    }
    if (r->has_position || r->has_station_id || r->antenna) {
        p->has_station = true;
        st_station_rewrite *s = &p->station;
        s->station_id = r->has_station_id ? r->station_id : 0;
        if (r->has_position) {
            s->has_llh = true;
            s->llh[0] = round(r->lat * 1e9) / 1e9;
            s->llh[1] = round(r->lon * 1e9) / 1e9;
            s->llh[2] = round(r->h * 1e4) / 1e4;
            if (r->frame) s->frame = trim_take(r->frame, 32, true, &oom);
            if (r->origin) s->origin = trim_take(r->origin, 160, true, &oom);
        }
        if (r->antenna && !blank(r->antenna)) s->antenna = xdup(r->antenna, &oom);
        s->inject_every_s = 10;
    }
    if (p->outputs) {
        p->n_outputs = 1;
        st_output *o = &p->outputs[0];
        o->kind = ST_OUT_NTRIP;
        o->enabled = true;
        o->host = trim_take(r->caster.host ? r->caster.host : "", SIZE_MAX, false, &oom);
        o->port = r->caster.port;
        o->mountpoint = trim_take(r->caster.mountpoint ? r->caster.mountpoint : "", SIZE_MAX, false, &oom);
        o->version = r->caster.version == 1 ? 1 : 2;
        if (r->caster.user && r->caster.user[0]) o->user = xdup(r->caster.user, &oom);
        o->secret.password_file = xdup("secrets/caster", &oom);
        o->antenna = ST_ANT_DECLARED;
        o->tls = r->caster.tls;
    }
    if (oom) {
        st_config_free(out);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    return true;
}

/* `Path::with_extension(ext)`. */
static void with_extension(ge_ds *d, const char *path, const char *ext)
{
    const char *slash = strrchr(path, '/');
    const char *file = slash ? slash + 1 : path;
    size_t keep = strlen(path);
    if (*file && strcmp(file, "..")) {
        const char *dot = strrchr(file, '.');
        if (dot && dot != file) keep = (size_t)(dot - path);
    }
    ge_ds_catn(d, path, keep);
    if (*ext) {
        ge_ds_ch(d, '.');
        ge_ds_cat(d, ext);
    }
}

/* `std::fs::copy` (contenu et droits) ; erreurs ignorées par l'appelant. */
static void copy_file(const char *from, const char *to)
{
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    struct stat sb;
    int out = fstat(in, &sb) == 0 && S_ISREG(sb.st_mode) ? open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, sb.st_mode & 07777)
                                                         : -1;
    if (out >= 0) {
        char buf[65536];
        ssize_t r;
        while ((r = read(in, buf, sizeof buf)) > 0) {
            ssize_t off = 0;
            while (off < r) {
                ssize_t w = write(out, buf + off, (size_t)(r - off));
                if (w <= 0) break;
                off += w;
            }
        }
        (void)fchmod(out, sb.st_mode & 07777);
        close(out);
    }
    close(in);
}

int st_setup_add_receiver(const char *config_path, st_config *new_cfg, st_mode edition_mode, st_config *full,
                          char **id, ge_ds *err)
{
    *id = nullptr;
    st_err e = {0};
    if (config_load_cli(config_path, full, &e)) {
        st_err_alt(err, &e);
        st_err_free(&e);
        return -1;
    }
    if (!new_cfg->n_pipelines) {
        st_config_free(full);
        ge_ds_cat(err, "aucune chaîne à ajouter");
        return -1;
    }
    char name[32];
    for (unsigned n = 2;; n++) {
        snprintf(name, sizeof name, "base%u", n);
        bool used = false;
        for (size_t k = 0; k < full->n_pipelines && !used; k++) used = !strcmp(full->pipelines[k].id, name);
        if (!used) break;
    }
    st_pipeline p = new_cfg->pipelines[0];
    free(p.id);
    p.id = st_strdup(name);
    for (size_t k = 0; k < p.n_outputs; k++) {
        st_output *o = &p.outputs[k];
        if (o->kind != ST_OUT_NTRIP) continue;
        for (size_t a = 0; a < full->n_pipelines; a++)
            for (size_t b = 0; b < full->pipelines[a].n_outputs; b++) {
                const st_output *x = &full->pipelines[a].outputs[b];
                if (x->kind == ST_OUT_NTRIP && !strcmp(x->mountpoint, o->mountpoint)) {
                    st_ds_printf(err, "le point de montage %s est déjà utilisé par un autre récepteur", o->mountpoint);
                    new_cfg->pipelines[0] = p;
                    st_config_free(full);
                    return -1;
                }
            }
        free(o->secret.password_file);
        ge_ds pf = {0};
        st_ds_printf(&pf, "secrets/caster-%s", name);
        o->secret.password_file = st_ds_take(&pf);
    }
    st_pipeline *np = realloc(full->pipelines, (full->n_pipelines + 1) * sizeof *np);
    if (!np || !p.id) {
        new_cfg->pipelines[0] = p;
        st_config_free(full);
        ge_ds_cat(err, "mémoire épuisée");
        return -1;
    }
    full->pipelines = np;
    full->pipelines[full->n_pipelines++] = p;
    /* la chaîne passe dans full */
    free(new_cfg->pipelines);
    new_cfg->pipelines = nullptr;
    new_cfg->n_pipelines = 0;
    *id = st_strdup(name);
    if (cli_validate(full, edition_mode, &e)) {
        st_err_alt(err, &e);
        st_err_free(&e);
        st_config_free(full);
        free(*id);
        *id = nullptr;
        return -1;
    }
    ge_ds bak = {0};
    with_extension(&bak, config_path, "toml.avant-ajout");
    if (bak.s) copy_file(config_path, bak.s);
    ge_ds_free(&bak);
    return 0;
}

/* `create_dir_all`. */
static int mkdir_all(const char *path)
{
    struct stat sb;
    if (!*path || (stat(path, &sb) == 0 && S_ISDIR(sb.st_mode))) return 0;
    char *p = st_strdup(path);
    if (!p) return ENOMEM;
    int e = 0;
    for (char *q = p + 1; *q && !e; q++) {
        if (*q != '/') continue;
        *q = 0;
        if (mkdir(p, 0777) && errno != EEXIST) e = errno;
        *q = '/';
    }
    if (!e && mkdir(p, 0777)) {
        e = errno;
        if (e == EEXIST && stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) e = 0;
    }
    free(p);
    return e;
}

static int io_fail(ge_ds *err, int e, const char *ctx)
{
    if (ctx) st_ds_printf(err, "%s: ", ctx);
    st_ds_printf(err, "%s (os error %d)", strerror(e), e);
    return -1;
}

int st_setup_write_files(const char *dir, const char *config_name, const st_config *cfg, const char *password,
                         const char *secret_name, const char *now_utc, ge_ds *err)
{
    ge_ds secrets = {0}, sp = {0}, tmp = {0}, name = {0};
    int rc = -1, e;
    st_rs_join(&secrets, dir, "secrets");
    if ((e = mkdir_all(secrets.s))) {
        io_fail(err, e, "création du dossier secrets");
        goto out;
    }
    if (chmod(secrets.s, 0700)) {
        io_fail(err, errno, "dossier secrets : passage en 0700 impossible");
        goto out;
    }
    st_rs_join(&sp, secrets.s, secret_name);
    st_ds_printf(&name, ".%s.%ld.tmp", secret_name, (long)getpid());
    st_rs_join(&tmp, secrets.s, name.s);
    (void)unlink(tmp.s);
    {
        int fd = open(tmp.s, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) {
            ge_ds c = {0};
            st_ds_printf(&c, "écriture du mot de passe: création de %s", tmp.s);
            io_fail(err, errno, c.s);
            ge_ds_free(&c);
            goto out;
        }
        size_t n = strlen(password), off = 0;
        while (off < n) {
            ssize_t w = write(fd, password + off, n - off);
            if (w < 0 && errno == EINTR) continue;
            if (w < 0) {
                e = errno;
                close(fd);
                io_fail(err, e, "écriture du mot de passe");
                goto out;
            }
            off += (size_t)w;
        }
        if (fsync(fd)) {
            e = errno;
            close(fd);
            io_fail(err, e, "écriture du mot de passe");
            goto out;
        }
        close(fd);
    }
    if (rename(tmp.s, sp.s)) {
        io_fail(err, errno, nullptr);
        goto out;
    }
    {
        char date[64];
        if (now_utc) {
            snprintf(date, sizeof date, "%s", now_utc);
        } else {
            time_t now = time(nullptr);
            struct tm tm;
            gmtime_r(&now, &tm);
            strftime(date, sizeof date, "%Y-%m-%d %H:%M UTC", &tm);
        }
        ge_ds text = {0};
        st_ds_printf(&text,
                     "# Écrit par l'assistant de mise en route de %s le %s.\n# Le mot de passe du "
                     "caster est dans secrets/caster (0600), jamais ici.\n\n",
                     /* « RTKC Station » pour le programme unique (règle du nom servi), texte exact du Rust sinon */
                     st_prov_texte("Station de RTK Community", "RTKC Station"), date);
        ge_ds toml = {0};
        bool tok = st_config_toml_pretty(cfg, &toml);
        ge_ds_catn(&text, toml.s ? toml.s : "", toml.len);
        ge_ds_free(&toml);
        if (!tok || text.oom) {
            ge_ds_free(&text);
            ge_ds_cat(err, "mise en forme de la configuration: mémoire épuisée");
            goto out;
        }
        ge_ds t2 = {0};
        st_rs_join(&t2, dir, ".station.toml.tmp");
        /* Écart voulu (sécurité) : `std::fs::write` suit un lien posé au nom temporaire ; le C refuse. */
        int fd = open(t2.s, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0666);
        bool ok = fd >= 0;
        e = ok ? 0 : errno;
        size_t off = 0;
        while (ok && off < text.len) {
            ssize_t w = write(fd, text.s + off, text.len - off);
            if (w < 0 && errno == EINTR) continue;
            if (w < 0) {
                e = errno;
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        if (fd >= 0) close(fd);
        ge_ds_free(&text);
        if (!ok) {
            ge_ds_free(&t2);
            io_fail(err, e, "écriture de la configuration");
            goto out;
        }
        if (rename(t2.s, config_name)) {
            e = errno;
            ge_ds_free(&t2);
            io_fail(err, e, "mise en place de la configuration");
            goto out;
        }
        ge_ds_free(&t2);
    }
    rc = 0;
out:
    ge_ds_free(&secrets);
    ge_ds_free(&sp);
    ge_ds_free(&tmp);
    ge_ds_free(&name);
    return rc;
}
