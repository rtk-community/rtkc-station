/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc du point 5 de la tranche 2 : scènes et relevés (voir mj_th.h). */
#include "mj_th.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static ge_ds EXE;
static void exe_free(void) { ge_ds_free(&EXE); }

const ge_ds *mj_exe(void)
{
    static ge_ds *const exe_p = &EXE;
    ge_ds *exe = exe_p;
    static bool lu;
    if (!lu) {
        lu = true;
        atexit(exe_free);
        if (sm_read("/proc/self/exe", exe) != 0) exe->len = 0;
    }
    return exe;
}

void mj_racine(char *out, size_t cap, unsigned n)
{
    const char *t = getenv("TMPDIR");
    snprintf(out, cap, "%s/smj-c-%ld-%u", t && *t ? t : "/tmp", (long)getpid(), n);
    sm_rm_rf(out);
    (void)sm_create_dir_all(out);
}

static int hexv(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

bool mj_scene(const char *root, const char *script, size_t n)
{
    char *s = malloc(n + 1);
    if (!s) return false;
    memcpy(s, script, n);
    s[n] = 0;
    bool ok = true;
    for (char *l = s, *nx; ok && l && *l; l = nx) {
        nx = strchr(l, '\n');
        if (nx) *nx++ = 0;
        char op = l[0];
        char *a = l + 2, *b = strchr(a, ' '), *c = nullptr;
        if (b) {
            *b++ = 0;
            c = strchr(b, ' ');
            if (c) *c++ = 0;
        }
        ge_ds p = {0};
        st_ds_printf(&p, "%s/%s", root, a);
        if (op == 'd') {
            ok = b && mkdir(p.s, 0700) == 0 && chmod(p.s, (mode_t)strtoul(b, nullptr, 8)) == 0;
        } else if (op == 'f') {
            ge_ds bytes = {0};
            if (c && strcmp(c, "@exe") == 0) {
                ge_ds_catn(&bytes, mj_exe()->s, mj_exe()->len);
            } else if (c) {
                for (size_t i = 0; c[i] && c[i + 1]; i += 2) ge_ds_ch(&bytes, (char)(hexv(c[i]) * 16 + hexv(c[i + 1])));
            }
            ok = b && sm_write_file(p.s, bytes.s ? bytes.s : "", bytes.len) == 0 &&
                 chmod(p.s, (mode_t)strtoul(b, nullptr, 8)) == 0;
            ge_ds_free(&bytes);
        } else if (op == 'l') {
            ok = b && symlink(b, p.s) == 0;
        } else if (op == 's') {
            int fd = b ? open(p.s, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666) : -1;
            ok = fd >= 0 && ftruncate(fd, (off_t)strtoll(b, nullptr, 10)) == 0;
            if (fd >= 0) close(fd);
        } else if (op == 'p') {
            ok = mkfifo(p.s, 0600) == 0;
        } else if (op == 'h') {
            ge_ds q = {0};
            if (b) st_ds_printf(&q, "%s/%s", root, b);
            ok = b && link(q.s, p.s) == 0;
            ge_ds_free(&q);
        } else if (op == 't') {
            struct timespec ts[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_sec = b ? (time_t)strtoll(b, nullptr, 10) : 0}};
            ok = utimensat(AT_FDCWD, p.s, ts, 0) == 0;
        } else {
            ok = false;
        }
        ge_ds_free(&p);
    }
    free(s);
    return ok;
}

static bool est_uuid(const char *s, size_t n, size_t i)
{
    if (i + 36 > n) return false;
    for (size_t k = 0; k < 36; k++) {
        char c = s[i + k];
        if (k == 8 || k == 13 || k == 18 || k == 23) {
            if (c != '-') return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

void mj_masque(ge_ds *d, const char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        if (est_uuid(s, n, i)) {
            ge_ds_ch(d, '*');
            i += 36;
        } else {
            ge_ds_ch(d, s[i++]);
        }
    }
}

typedef struct {
    char **v;
    size_t n, cap;
} lignes;

static void push(lignes *l, ge_ds *d)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 16;
        char **v = realloc(l->v, cap * sizeof *v);
        if (!v) abort();
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = st_ds_take(d);
}

static int cmp_noms(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void walk(const char *root, const char *rel, lignes *out)
{
    ge_ds dir = {0};
    st_ds_printf(&dir, "%s%s%s", root, *rel ? "/" : "", rel);
    DIR *dp = opendir(dir.s);
    ge_ds_free(&dir);
    if (!dp) return;
    lignes noms = {0};
    for (struct dirent *e; (e = readdir(dp));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ge_ds n = {0};
        ge_ds_cat(&n, e->d_name);
        push(&noms, &n);
    }
    closedir(dp);
    if (noms.n) qsort(noms.v, noms.n, sizeof *noms.v, cmp_noms);
    for (size_t i = 0; i < noms.n; i++) {
        ge_ds r = {0}, p = {0}, l = {0};
        st_ds_printf(&r, "%s%s%s", rel, *rel ? "/" : "", noms.v[i]);
        st_ds_printf(&p, "%s/%s", root, r.s);
        struct stat st;
        if (lstat(p.s, &st) == 0) {
            unsigned mode = st.st_mode & 07777;
            if (S_ISLNK(st.st_mode)) {
                char t[4096];
                ssize_t tn = readlink(p.s, t, sizeof t);
                ge_ds_cat(&l, "l ");
                mj_masque(&l, r.s, r.len);
                ge_ds_ch(&l, ' ');
                mj_masque(&l, t, tn > 0 ? (size_t)tn : 0);
                push(out, &l);
            } else if (S_ISDIR(st.st_mode)) {
                ge_ds_cat(&l, "d ");
                mj_masque(&l, r.s, r.len);
                st_ds_printf(&l, " %o", mode);
                push(out, &l);
                walk(root, r.s, out);
            } else if (S_ISFIFO(st.st_mode)) {
                ge_ds_cat(&l, "p ");
                mj_masque(&l, r.s, r.len);
                push(out, &l);
            } else {
                ge_ds b = {0};
                (void)sm_read(p.s, &b);
                ge_ds_cat(&l, "f ");
                mj_masque(&l, r.s, r.len);
                st_ds_printf(&l, " %o ", mode);
                const ge_ds *x = mj_exe();
                if (b.len == x->len && b.len && memcmp(b.s, x->s, b.len) == 0)
                    ge_ds_cat(&l, "@exe");
                else
                    for (size_t k = 0; k < b.len; k++) st_ds_printf(&l, "%02x", (uint8_t)b.s[k]);
                ge_ds_free(&b);
                push(out, &l);
            }
        }
        ge_ds_free(&r);
        ge_ds_free(&p);
        free(noms.v[i]);
    }
    free(noms.v);
}

void mj_releve(ge_ds *d, const char *root)
{
    lignes l = {0};
    walk(root, "", &l);
    if (l.n) qsort(l.v, l.n, sizeof *l.v, cmp_noms);
    for (size_t i = 0; i < l.n; i++) {
        if (i) ge_ds_ch(d, '\n');
        ge_ds_cat(d, l.v[i]);
        free(l.v[i]);
    }
    free(l.v);
}
