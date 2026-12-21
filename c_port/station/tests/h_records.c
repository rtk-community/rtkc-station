/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : records.rs sur de vrais dossiers temporaires (voir oracle-station/src/m_records.rs). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_records.h"
#include "st_th.h"

static void rm_rf(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char q[4096];
                snprintf(q, sizeof q, "%s/%s", p, e->d_name);
                rm_rf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}

static void mkdirs(const char *p)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    for (char *c = b + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(b, 0777);
            *c = '/';
        }
    mkdir(b, 0777);
}

static void put(const char *p, const void *b, size_t n)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) return;
    const char *c = b;
    while (n) {
        ssize_t w = write(fd, c, n);
        if (w <= 0) break;
        c += w;
        n -= (size_t)w;
    }
    close(fd);
}

static uint64_t fnv(const char *b, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t k = 0; k < n; k++) {
        h ^= (unsigned char)b[k];
        h *= 0x100000001b3ull;
    }
    return h;
}

static void texte(sb_t *out, const ge_ds *t)
{
    if (t->len <= 2048) {
        sb_x(out, t->s ? t->s : "", t->len);
    } else {
        sb_u(out, t->len);
        sb_u(out, fnv(t->s, t->len));
    }
}

static void replace_base(ge_ds *o, const char *s, size_t n, const char *base)
{
    size_t bl = strlen(base);
    ge_ds_catn(o, "", 0);
    for (size_t i = 0; i < n;) {
        if (i + bl <= n && !memcmp(s + i, base, bl)) {
            ge_ds_ch(o, '@');
            i += bl;
        } else {
            ge_ds_ch(o, s[i++]);
        }
    }
}

static void erreur(sb_t *out, st_rec_status r, const ge_ds *e, const char *base)
{
    sb_tok(out, "E");
    if (r == ST_REC_IO) {
        sb_tok(out, "io");
        return;
    }
    ge_ds d = {0};
    replace_base(&d, e->s ? e->s : "", e->len, base);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
}

typedef struct {
    char **v;
    size_t n;
} lines;

static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void visite(const char *base, const char *dir, lines *out)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    size_t bl = strlen(base);
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st) != 0) continue;
        char l[4200];
        const char *rel = p + bl + 1;
        bool sub = false;
        if (S_ISLNK(st.st_mode))
            snprintf(l, sizeof l, "%s l", rel);
        else if (S_ISDIR(st.st_mode)) {
            snprintf(l, sizeof l, "%s d", rel);
            sub = true;
        } else if (S_ISREG(st.st_mode))
            snprintf(l, sizeof l, "%s f %lld", rel, (long long)st.st_size);
        else
            snprintf(l, sizeof l, "%s o", rel);
        out->v = realloc(out->v, (out->n + 1) * sizeof *out->v);
        out->v[out->n++] = strdup(l);
        if (sub) visite(base, p, out);
    }
    closedir(d);
}

static void arbre(sb_t *out, const char *base)
{
    lines l = {0};
    visite(base, base, &l);
    if (l.n) qsort(l.v, l.n, sizeof *l.v, cmp_name);
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    for (size_t k = 0; k < l.n; k++) {
        if (k) ge_ds_ch(&d, '\n');
        ge_ds_cat(&d, l.v[k]);
        free(l.v[k]);
    }
    free(l.v);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
}

static bool h_records(tr_t *in, sb_t *out)
{
    static unsigned seq;
    char base[256];
    mkdir("/tmp/essai-0", 0700);
    snprintf(base, sizeof base, "/tmp/essai-0/station-c-rec-%ld-%u", (long)getpid(), seq++);
    rm_rf(base);
    mkdirs(base);
    char *toml = th_str(in);
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        char *d = th_str(in), *j = th_str(in), *nom = th_str(in);
        uint64_t kind = tr_u(in);
        char p[2048], f[4096];
        snprintf(p, sizeof p, "%s/%s/%s", base, d, j);
        mkdirs(p);
        snprintf(f, sizeof f, "%s/%s", p, nom);
        if (kind == 0) {
            char q[4200];
            snprintf(q, sizeof q, "%s/x", f);
            mkdirs(q);
            snprintf(q, sizeof q, "%s/x/y", f);
            struct stat st;
            if (stat(f, &st) == 0 && S_ISDIR(st.st_mode)) put(q, "abc", 3);
        } else if (kind == 1) {
            size_t bn;
            const char *b = th_bytes(in, &bn);
            uint64_t nl = tr_u(in);
            int64_t s = tr_i(in), ns = tr_i(in);
            struct stat st;
            bool exists = stat(f, &st) == 0;
            bool isfile = lstat(f, &st) == 0 && S_ISREG(st.st_mode);
            if (!exists || isfile) {
                if (nl) {
                    char *v = malloc(nl);
                    memset(v, '\n', nl);
                    put(f, v, nl);
                    free(v);
                } else {
                    put(f, b, bn);
                }
                struct timespec ts[2] = {{.tv_sec = s, .tv_nsec = ns}, {.tv_sec = s, .tv_nsec = ns}};
                (void)utimensat(AT_FDCWD, f, ts, 0);
            }
        } else if (kind == 2) {
            char *t = th_str(in);
            if (symlink(t, f) != 0) {
            }
        } else {
            (void)mkfifo(f, 0600);
        }
    }
    if (tr_u(in)) {
        char q[512];
        snprintf(q, sizeof q, "%s/lien-dossier", base);
        if (symlink("archive", q) != 0) {
        }
    }
    ge_ds t = {0};
    for (const char *c = toml; *c; c++)
        if (*c == '@')
            ge_ds_cat(&t, base);
        else
            ge_ds_ch(&t, *c);
    st_config cfg;
    if (!st_config_parse(t.s, t.len, &cfg)) {
        ge_ds_free(&t);
        sb_tok(out, "config-refusee");
        rm_rf(base);
        return true;
    }
    ge_ds_free(&t);
    uint64_t nops = tr_u(in);
    for (uint64_t k = 0; k < nops; k++) {
        uint64_t op = tr_u(in);
        if (op == 0) {
            uint64_t e = tr_u(in), fi = tr_u(in), d = tr_u(in), no = tr_u(in);
            sj *v = st_records_list_bounded(&cfg, base, e, fi, d, no);
            ge_ds j = {0}, r = {0};
            sj_write(&j, v);
            replace_base(&r, j.s, j.len, base);
            sb_x(out, r.s, r.len);
            ge_ds_free(&j);
            ge_ds_free(&r);
            sj_free(v);
            continue;
        }
        char *p = th_str(in);
        uint64_t idx = tr_u(in);
        char *rel = th_str(in);
        st_record rr;
        ge_ds err = {0};
        st_rec_status s = st_records_resolve(&cfg, base, p, idx, rel, &rr, &err);
        if (s) {
            erreur(out, s, &err, base);
            ge_ds_free(&err);
            continue;
        }
        sb_tok(out, "ok");
        ge_ds txt = {0};
        if (op == 1) {
            s = st_records_check_text(rr.parent, rr.name, &txt, &err);
            if (s)
                erreur(out, s, &err, base);
            else
                texte(out, &txt);
        } else if (op == 2) {
            uint64_t raw = tr_u(in), tl = tr_u(in);
            s = st_records_read_check_text(rr.parent, rr.name, raw, tl, &txt, &err);
            if (s)
                erreur(out, s, &err, base);
            else
                texte(out, &txt);
        } else {
            uint64_t freed = 0;
            s = st_records_delete(rr.parent, rr.name, &freed, &err);
            if (s)
                erreur(out, s, &err, base);
            else
                sb_u(out, freed);
        }
        ge_ds_free(&txt);
        ge_ds_free(&err);
        st_record_close(&rr);
    }
    arbre(out, base);
    st_config_free(&cfg);
    rm_rf(base);
    return true;
}

const handler_t RECORDS_HANDLERS[] = {
    {"st_records", h_records},
    {nullptr, nullptr},
};
