/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : archive_dir.rs et config_file.rs sur de vrais dossiers temporaires. */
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
#include "station/st_files.h"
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

/* normalise : UUID → U, AAAAMMJJTHHMMSSZ → S */
static void normalise(ge_ds *o, const char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n;) {
        bool u = i + 36 <= n;
        for (size_t k = 0; u && k < 36; k++) {
            char c = s[i + k];
            u = (k == 8 || k == 13 || k == 18 || k == 23) ? c == '-' : ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
        }
        if (u) {
            ge_ds_ch(o, 'U');
            i += 36;
            continue;
        }
        bool st = i + 16 <= n;
        for (size_t k = 0; st && k < 16; k++) {
            char c = s[i + k];
            st = k == 8 ? c == 'T' : k == 15 ? c == 'Z' : (c >= '0' && c <= '9');
        }
        if (st) {
            ge_ds_ch(o, 'S');
            i += 16;
            continue;
        }
        ge_ds_ch(o, s[i++]);
    }
}

typedef struct {
    char **v;
    size_t n, cap;
} lines;

static void add_line(lines *l, const char *s)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
    }
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    normalise(&d, s);
    l->v[l->n++] = d.s;
}

static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void visite(const char *base, const char *dir, lines *out)
{
    DIR *d = opendir(dir);
    if (!d) return;
    char **names = nullptr;
    size_t n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        names = realloc(names, (n + 1) * sizeof *names);
        names[n++] = strdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, cmp_name);
    size_t bl = strlen(base);
    for (size_t k = 0; k < n; k++) {
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", dir, names[k]);
        const char *rel = p + bl + 1;
        struct stat st;
        if (lstat(p, &st) != 0) continue;
        ge_ds l = {0};
        unsigned mode = st.st_mode & 0777;
        if (S_ISLNK(st.st_mode)) {
            char t[4096];
            ssize_t tl = readlink(p, t, sizeof t - 1);
            t[tl < 0 ? 0 : tl] = 0;
            ge_ds_cat(&l, rel);
            ge_ds_cat(&l, " l ");
            ge_ds_cat(&l, t);
            add_line(out, l.s);
        } else if (S_ISDIR(st.st_mode)) {
            char m[16];
            snprintf(m, sizeof m, " d %o", mode);
            ge_ds_cat(&l, rel);
            ge_ds_cat(&l, m);
            add_line(out, l.s);
            visite(base, p, out);
        } else if (S_ISREG(st.st_mode)) {
            char m[16];
            snprintf(m, sizeof m, " f %o ", mode);
            ge_ds_cat(&l, rel);
            ge_ds_cat(&l, m);
            FILE *f = fopen(p, "rb");
            if (f) {
                char b[4096];
                size_t r;
                while ((r = fread(b, 1, sizeof b, f)) > 0) ge_ds_catn(&l, b, r);
                fclose(f);
            }
            add_line(out, l.s ? l.s : "");
        } else {
            char m[16];
            snprintf(m, sizeof m, " o %o", mode);
            ge_ds_cat(&l, rel);
            ge_ds_cat(&l, m);
            add_line(out, l.s);
        }
        ge_ds_free(&l);
        free(names[k]);
    }
    free(names);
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

static int w_publie(int fd, void *ctx)
{
    if (*(bool *)ctx) return -EIO;
    return write(fd, "publie", 6) == 6 ? 0 : -errno;
}

static bool h_files(tr_t *in, sb_t *out)
{
    static unsigned seq;
    char base[256];
    mkdir("/tmp/essai-0", 0700);
    snprintf(base, sizeof base, "/tmp/essai-0/station-c-fs-%ld-%u", (long)getpid(), seq++);
    rm_rf(base);
    mkdirs(base);
    uint64_t ns = tr_u(in);
    for (uint64_t k = 0; k < ns; k++) {
        uint64_t op = tr_u(in);
        char *r = th_str(in);
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", base, r);
        if (op == 0) {
            unsigned mode = (unsigned)tr_u(in);
            mkdirs(p);
            chmod(p, mode);
        } else if (op == 1) {
            size_t cl;
            const char *c = th_bytes(in, &cl);
            unsigned mode = (unsigned)tr_u(in);
            char dir[1024];
            snprintf(dir, sizeof dir, "%s", p);
            char *sl = strrchr(dir, '/');
            if (sl) {
                *sl = 0;
                mkdirs(dir);
            }
            struct stat fs;
            FILE *f = (stat(p, &fs) == 0 && S_ISFIFO(fs.st_mode)) ? nullptr : fopen(p, "wb");
            if (f) {
                fwrite(c, 1, cl, f);
                fclose(f);
                chmod(p, mode);
            }
        } else if (op == 2) {
            if (symlink(th_str(in), p) != 0) { /* comme le Rust : erreur ignorée */ }
        } else if (op == 3) {
            char t[1024];
            snprintf(t, sizeof t, "%s/%s", base, th_str(in));
            if (link(t, p) != 0) { /* erreur ignorée */ }
        } else {
            (void)mkfifo(p, 0600);
        }
    }
    st_snapshot snaps[2];
    bool has[2] = {false, false};
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        uint64_t op = tr_u(in);
        char *r = th_str(in);
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", base, r);
        switch (op) {
        case 0: {
            int fd = st_ad_append(p);
            bool ok = fd >= 0 && write(fd, "+ajout", 6) == 6;
            if (fd >= 0) close(fd);
            sb_b(out, ok);
            break;
        }
        case 1: {
            int fd = st_ad_append_read(p);
            sb_b(out, fd >= 0);
            if (fd >= 0) close(fd);
            break;
        }
        case 2: {
            int fd = st_ad_read(p);
            if (fd < 0) {
                sb_tok(out, "E");
            } else {
                ge_ds d = {0};
                char b[4096];
                ssize_t rr;
                while ((rr = read(fd, b, sizeof b)) > 0) ge_ds_catn(&d, b, (size_t)rr);
                close(fd);
                sb_x(out, d.s ? d.s : "", d.len);
                ge_ds_free(&d);
            }
            break;
        }
        case 3:
        case 4: {
            int fd = op == 3 ? st_ad_open(p) : st_ad_create(p);
            sb_b(out, fd >= 0);
            if (fd >= 0) close(fd);
            break;
        }
        case 5: {
            bool echec = tr_b(in);
            uint64_t size;
            int e = st_ad_publish(p, w_publie, &echec, &size);
            if (e)
                sb_tok(out, "E");
            else
                sb_u(out, size);
            break;
        }
        case 6: {
            uint64_t max = tr_u(in);
            int d = st_ad_open(base);
            int e = d < 0 ? d : st_ad_remove_flat_day(d, r, (size_t)max);
            if (d >= 0) close(d);
            sb_b(out, e == 0);
            break;
        }
        case 7: {
            uint64_t lim = tr_u(in);
            ge_ds t = {0};
            if (st_cf_read_secret(p, lim, &t) == 0)
                sb_x(out, t.s, t.len);
            else
                sb_tok(out, "E");
            ge_ds_free(&t);
            break;
        }
        case 8: sb_b(out, st_cf_replace_secret(p, "secret", 6) == 0); break;
        case 9: sb_b(out, st_cf_create_secret(p, "secret2", 7) == 0); break;
        case 10: {
            int e = st_cf_remove_secret(p);
            if (e < 0)
                sb_tok(out, "E");
            else
                sb_b(out, e == 1);
            break;
        }
        case 11: {
            ge_ds t = {0};
            if (st_cf_read_external(p, &t) == 0)
                sb_x(out, t.s, t.len);
            else
                sb_tok(out, "E");
            ge_ds_free(&t);
            break;
        }
        case 12:
        case 13: {
            uint64_t s = tr_u(in);
            if (has[s]) st_snapshot_close(&snaps[s]);
            has[s] = st_snapshot_open(&snaps[s], p) == 0;
            if (has[s])
                sb_x(out, snaps[s].text.s, snaps[s].text.len);
            else
                sb_tok(out, "E");
            break;
        }
        case 14:
        case 15: {
            uint64_t s = tr_u(in);
            char *kind = th_str(in);
            if (!has[s]) {
                sb_tok(out, "N");
                break;
            }
            ge_ds b = {0};
            const char *t = "nouveau = 1\n";
            if (st_snapshot_commit(&snaps[s], t, strlen(t), kind, &b) == 0) {
                const char *rel = strncmp(b.s, base, strlen(base)) == 0 ? b.s + strlen(base) + 1 : b.s;
                ge_ds nb = {0};
                ge_ds_catn(&nb, "", 0);
                normalise(&nb, rel);
                sb_x(out, nb.s, nb.len);
                ge_ds_free(&nb);
            } else {
                sb_tok(out, "E");
            }
            ge_ds_free(&b);
            break;
        }
        case 16: {
            uint64_t s = tr_u(in);
            char *name = th_str(in);
            if (!has[s]) {
                sb_tok(out, "N");
                break;
            }
            ge_ds t = {0};
            if (st_snapshot_read_copy(&snaps[s], name, &t) == 0)
                sb_x(out, t.s, t.len);
            else
                sb_tok(out, "E");
            ge_ds_free(&t);
            break;
        }
        case 17: {
            uint64_t s = tr_u(in);
            if (!has[s])
                sb_tok(out, "N");
            else
                sb_u(out, st_snapshot_require_private(&snaps[s]) == 0);
            break;
        }
        case 18: {
            struct stat fs;
            FILE *f = (stat(p, &fs) == 0 && S_ISFIFO(fs.st_mode)) ? nullptr : fopen(p, "wb");
            if (f) {
                fputs("edite = 2\n", f);
                fclose(f);
            }
            break;
        }
        default: {
            uint64_t s = tr_u(in);
            if (has[s]) st_snapshot_close(&snaps[s]);
            has[s] = false;
        }
        }
    }
    for (int s = 0; s < 2; s++)
        if (has[s]) st_snapshot_close(&snaps[s]);
    arbre(out, base);
    rm_rf(base);
    return true;
}

const handler_t FILES_HANDLERS[] = {
    {"st_files", h_files},
    {nullptr, nullptr},
};
