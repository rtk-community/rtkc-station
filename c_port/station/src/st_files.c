/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/archive_dir.rs et config_file.rs (voir st_files.h). Les chemins
 * « /proc/self/fd/N/nom » du Rust deviennent des appels *at() sur le descripteur du dossier. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE /* flock (Linux), comme File::try_lock du Rust ; le reste est POSIX.1-2008 */
#include "station/st_files.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/rand.h>

#include "st_util.h"

/* ---- Chemins (Path::components, parent, file_name, absolute) ----------------------------- */
typedef struct {
    bool root;
    char **c; /* composants normaux ou ".." (CurDir retirés sauf en tête : sans effet ici) */
    size_t n;
} comps;

/* Raison du dernier -EINVAL de lecture (texte de l'erreur Rust), pour st_cf_read_secret_err. */
static const char *g_why;

static void comps_free(comps *p)
{
    for (size_t k = 0; k < p->n; k++) free(p->c[k]);
    free(p->c);
    p->c = nullptr;
    p->n = 0;
}

static int split(const char *path, comps *out)
{
    memset(out, 0, sizeof *out);
    size_t n = strlen(path);
    out->root = n && path[0] == '/';
    out->c = calloc(n / 2 + 2, sizeof *out->c);
    if (!out->c) return -ENOMEM;
    size_t i = 0;
    while (i < n) {
        while (i < n && path[i] == '/') i++;
        size_t s = i;
        while (i < n && path[i] != '/') i++;
        if (i == s) break;
        if (i - s == 1 && path[s] == '.') continue;
        char *c = st_strndup(path + s, i - s);
        if (!c) {
            comps_free(out);
            return -ENOMEM;
        }
        out->c[out->n++] = c;
    }
    return 0;
}

/* `path.parent()` (chaîne possédée, "" pour un nom seul ; nullptr : pas de parent) et
 * `file_name()` (nullptr : aucun). */
static int parent_name(const char *path, char **parent, char **name)
{
    *parent = *name = nullptr;
    comps c;
    int e = split(path, &c);
    if (e) return e;
    if (c.n == 0) {
        comps_free(&c);
        if (!c.root && path[0]) { /* "." : parent "" , pas de nom */
            *parent = st_strdup("");
        }
        return 0;
    }
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    if (c.root) ge_ds_ch(&d, '/');
    for (size_t k = 0; k + 1 < c.n; k++) {
        if (k) ge_ds_ch(&d, '/');
        ge_ds_cat(&d, c.c[k]);
    }
    *parent = st_ds_take(&d);
    if (strcmp(c.c[c.n - 1], "..") != 0) *name = st_strdup(c.c[c.n - 1]);
    comps_free(&c);
    return 0;
}

/* `walk(path, create)` : depuis « / », composant par composant, sans suivre de lien. */
static int walk(const char *path, bool create)
{
    if (!path[0]) {
        g_why = "cannot make an empty path absolute";
        return -EINVAL; /* absolute("") */
    }
    ge_ds abs = {0};
    if (path[0] != '/') {
        char cwd[4096];
        if (!getcwd(cwd, sizeof cwd)) return -errno;
        ge_ds_cat(&abs, cwd);
        ge_ds_ch(&abs, '/');
    }
    ge_ds_cat(&abs, path);
    comps c;
    int e = split(abs.s, &c);
    ge_ds_free(&abs);
    if (e) return e;
    int dir = open("/", O_RDONLY | O_CLOEXEC);
    if (dir < 0) {
        comps_free(&c);
        return -errno;
    }
    for (size_t k = 0; k < c.n; k++) {
        if (strcmp(c.c[k], "..") == 0) {
            close(dir);
            comps_free(&c);
            g_why = "dossier d'archive non normalisé";
            return -EINVAL; /* dossier d'archive non normalisé */
        }
        int next = st_ad_child(dir, c.c[k]);
        if (next == -ENOENT && create) {
            if (mkdirat(dir, c.c[k], 0777) != 0 && errno != EEXIST) {
                int er = -errno;
                close(dir);
                comps_free(&c);
                return er;
            }
            next = st_ad_child(dir, c.c[k]);
        }
        close(dir);
        if (next < 0) {
            comps_free(&c);
            return next;
        }
        dir = next;
    }
    comps_free(&c);
    return dir;
}

int st_ad_child(int parent, const char *name)
{
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}

const char *st_ad_why(void) { return g_why; }
int st_ad_open(const char *path) { return walk(path, false); }
int st_ad_create(const char *path) { return walk(path, true); }

static int open_leaf(int dir, const char *name, bool append, bool readable)
{
    int fl = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    if (append) fl |= O_APPEND | O_CREAT | (readable ? O_RDWR : O_WRONLY);
    else fl |= O_RDONLY;
    int fd = openat(dir, name, fl, 0666);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = -errno;
        close(fd);
        return e;
    }
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1) {
        close(fd);
        return -EINVAL;
    }
    return fd;
}

static int open_file(const char *path, bool append, bool readable)
{
    char *parent, *name;
    int e = parent_name(path, &parent, &name);
    if (e) return e;
    int r;
    if (!parent || !name) {
        r = -EINVAL;
    } else {
        int dir = walk(parent, append);
        if (dir < 0) {
            r = dir;
        } else {
            r = open_leaf(dir, name, append, readable);
            close(dir);
        }
    }
    free(parent);
    free(name);
    return r;
}

int st_ad_append(const char *path) { return open_file(path, true, false); }
int st_ad_append_read(const char *path) { return open_file(path, true, true); }
int st_ad_read(const char *path) { return open_file(path, false, true); }
int st_ad_read_child(int parent, const char *name) { return open_leaf(parent, name, false, true); }

static void uuid4(char out[37])
{
    unsigned char u[16];
    if (RAND_bytes(u, sizeof u) != 1) {
        for (int k = 0; k < 16; k++) u[k] = (unsigned char)rand();
    }
    u[6] = (unsigned char)((u[6] & 0x0F) | 0x40);
    u[8] = (unsigned char)((u[8] & 0x3F) | 0x80);
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", u[0], u[1], u[2], u[3],
             u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
}

int st_ad_publish(const char *path, st_ad_writer write, void *ctx, uint64_t *size)
{
    char *parent, *name;
    int e = parent_name(path, &parent, &name);
    if (e) return e;
    int r = 0, dir = -1, fd = -1;
    char tmp[64];
    if (!parent || !name) {
        r = -EINVAL;
        goto out;
    }
    dir = walk(parent, true);
    if (dir < 0) {
        r = dir;
        goto out;
    }
    char id[37];
    uuid4(id);
    snprintf(tmp, sizeof tmp, ".station-%s.tmp", id);
    fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd < 0) {
        r = -errno;
        goto out;
    }
    r = write(fd, ctx);
    if (!r && fsync(fd) != 0) r = -errno;
    struct stat st;
    if (!r && fstat(fd, &st) != 0) r = -errno;
    close(fd);
    fd = -1;
    if (!r && renameat(dir, tmp, dir, name) != 0) r = -errno;
    if (!r) {
        *size = (uint64_t)st.st_size;
        if (fsync(dir) != 0) r = -errno;
    }
    (void)unlinkat(dir, tmp, 0); /* Drop du temporaire : sans effet après le renommage */
out:
    if (dir >= 0) close(dir);
    free(parent);
    free(name);
    return r;
}

int st_ad_remove_flat_day(int parent, const char *name, size_t max_files)
{
    return st_ad_remove_flat_day_if(parent, name, max_files, nullptr, nullptr, nullptr);
}

int st_ad_remove_flat_day_if(int parent, const char *name, size_t max_files, bool (*ok)(void *arg, const char *name),
                             void *arg, st_ad_partis *partis)
{
    if (partis) *partis = (st_ad_partis){0};
    int day = st_ad_child(parent, name);
    if (day < 0) return day;
    int dup_fd = dup(day);
    DIR *d = dup_fd >= 0 ? fdopendir(dup_fd) : nullptr;
    if (!d) {
        int e = -errno;
        if (dup_fd >= 0) close(dup_fd);
        close(day);
        return e;
    }
    char **names = nullptr;
    size_t n = 0;
    int r = 0;
    struct dirent *ent;
    while (errno = 0, (ent = readdir(d)) != nullptr || errno) {
        if (!ent) { /* liste incomplète : rien n'est effacé */
            r = -errno;
            break;
        }
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        if (n == max_files) {
            r = -EFBIG;
            break;
        }
        struct stat st;
        if (fstatat(day, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            r = -errno;
            break;
        }
        if (!S_ISREG(st.st_mode)) {
            r = -EINVAL;
            break;
        }
        if (ok && !ok(arg, ent->d_name)) {
            r = -EPERM;
            break;
        }
        char **nv = realloc(names, (n + 1) * sizeof *nv);
        if (!nv || !(nv[n] = st_strdup(ent->d_name))) {
            if (nv) names = nv;
            r = -ENOMEM;
            break;
        }
        names = nv;
        n++;
    }
    closedir(d);
    for (size_t k = 0; !r && k < n; k++) {
        struct stat st;
        const bool su = partis && fstatat(day, names[k], &st, AT_SYMLINK_NOFOLLOW) == 0;
        if (unlinkat(day, names[k], 0) != 0) {
            r = -errno;
        } else if (partis) {
            const uint64_t t = su && st.st_nlink == 1 ? (uint64_t)st.st_size : 0, b = su ? (uint64_t)st.st_blocks * 512 : 0;
            partis->fichiers++;
            partis->octets += t < b ? t : b;
        }
    }
    for (size_t k = 0; k < n; k++) free(names[k]);
    free(names);
    close(day);
    if (!r && unlinkat(parent, name, AT_REMOVEDIR) != 0) r = -errno;
    return r;
}

/* ---- config_file.rs ---------------------------------------------------------------------- */
static int read_bounded_at(int dir, const char *name, uint64_t limit, int *fd_out, ge_ds *text)
{
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > limit) {
        close(fd);
        g_why = "fichier ordinaire";
        return -EINVAL;
    }
    ge_ds t = {0};
    ge_ds_catn(&t, "", 0);
    char buf[65536];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0) {
            int e = -errno;
            close(fd);
            ge_ds_free(&t);
            return e;
        }
        if (r == 0) break;
        ge_ds_catn(&t, buf, (size_t)r);
        if (t.len > limit) break;
    }
    if (t.oom || t.len > limit || !ge_utf8_valid(t.s, t.len)) {
        g_why = t.oom ? "mémoire épuisée" : t.len > limit ? "fichier trop long" : "stream did not contain valid UTF-8";
        close(fd);
        ge_ds_free(&t);
        return -EINVAL;
    }
    if (fd_out)
        *fd_out = fd;
    else
        close(fd);
    *text = t;
    return 0;
}

static bool same_file(int a, int b)
{
    struct stat x, y;
    return fstat(a, &x) == 0 && fstat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

static int new_private_at(int dir, const char *name, const void *p, size_t n)
{
    int fd = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    const char *c = p;
    while (n) {
        ssize_t w = write(fd, c, n);
        if (w < 0) {
            int e = -errno;
            close(fd);
            return e;
        }
        c += w;
        n -= (size_t)w;
    }
    int r = fsync(fd) != 0 ? -errno : 0;
    close(fd);
    return r;
}

int st_cf_read_secret(const char *path, uint64_t limit, ge_ds *out)
{
    if (limit > ST_CONFIG_MAX_BYTES) return -EINVAL;
    char *parent, *name;
    int e = parent_name(path, &parent, &name);
    if (e) return e;
    int r;
    if (!parent || !name) {
        r = -EINVAL;
        g_why = !parent ? "secret sans dossier" : "secret sans nom";
    } else {
        int dir = st_ad_open(parent);
        if (dir < 0) {
            r = dir;
        } else {
            ge_ds t = {0};
            r = read_bounded_at(dir, name, limit, nullptr, &t);
            if (!r) {
                int again = st_ad_open(parent);
                if (again < 0) {
                    r = again;
                } else {
                    if (!same_file(dir, again)) {
                        r = -EINVAL;
                        g_why = "dossier de secret remplacé";
                    }
                    close(again);
                }
            }
            if (!r)
                *out = t;
            else
                ge_ds_free(&t);
            close(dir);
        }
    }
    free(parent);
    free(name);
    return r;
}

int st_cf_read_external(const char *path, ge_ds *out)
{
    if (!path[0]) return -EINVAL;
    ge_ds abs = {0};
    if (path[0] != '/') {
        char cwd[4096];
        if (!getcwd(cwd, sizeof cwd)) return -errno;
        ge_ds_cat(&abs, cwd);
        ge_ds_ch(&abs, '/');
    }
    ge_ds_cat(&abs, path);
    int r = abs.oom ? -ENOMEM : st_cf_read_secret(abs.s, ST_CONFIG_MAX_BYTES, out);
    ge_ds_free(&abs);
    return r;
}

int st_cf_remove_secret(const char *path)
{
    char *parent, *name;
    int e = parent_name(path, &parent, &name);
    if (e) return e;
    int r;
    if (!parent || !name) {
        r = -EINVAL;
        goto out;
    }
    int dir = st_ad_open(parent);
    if (dir == -ENOENT) {
        r = 0;
        goto out;
    }
    if (dir < 0) {
        r = dir;
        goto out;
    }
    struct stat st;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        r = errno == ENOENT ? 0 : -errno;
        close(dir);
        goto out;
    }
    int again = S_ISREG(st.st_mode) ? st_ad_open(parent) : -EINVAL;
    if (again < 0) {
        r = again;
    } else {
        bool same = same_file(dir, again);
        close(again);
        if (!same)
            r = -EINVAL;
        else if (unlinkat(dir, name, 0) != 0)
            r = -errno;
        else
            r = fsync(dir) != 0 ? -errno : 1;
    }
    close(dir);
out:
    free(parent);
    free(name);
    return r;
}

/* secret_directory (Linux) : dossier 0700 créé dans son parent ouvert. */
static int secret_directory(const char *parent)
{
    char *grand, *name;
    int e = parent_name(parent, &grand, &name);
    if (e) return e;
    int r;
    if (!name) {
        r = -EINVAL;
    } else {
        int anc = st_ad_open(grand && grand[0] ? grand : ".");
        if (anc < 0) {
            r = anc;
        } else {
            r = 0;
            if (mkdirat(anc, name, 0700) == 0) {
                if (fsync(anc) != 0) r = -errno;
            } else if (errno != EEXIST) {
                r = -errno;
            }
            if (!r) r = st_ad_child(anc, name);
            close(anc);
        }
    }
    free(grand);
    free(name);
    return r;
}

static int write_secret(const char *path, const void *p, size_t n, bool replace, bool *publie)
{
    if (publie) *publie = false;
    char *parent, *name;
    int e = parent_name(path, &parent, &name);
    if (e) return e;
    int r = 0, dir = -1;
    char tmp[64] = "";
    if (!parent || !name) {
        r = -EINVAL;
        goto out;
    }
    if (n > ST_CONFIG_MAX_BYTES) {
        r = -EFBIG;
        goto out;
    }
    dir = secret_directory(parent);
    if (dir < 0) {
        r = dir;
        goto out;
    }
    struct stat st;
    if (fstat(dir, &st) != 0) {
        r = -errno;
        goto out;
    }
    if (st.st_uid != geteuid()) {
        r = -EPERM;
        goto out;
    }
    if (fchmod(dir, 0700) != 0) {
        r = -errno;
        goto out;
    }
    char id[37];
    uuid4(id);
    snprintf(tmp, sizeof tmp, ".secret-%s.tmp", id);
    r = new_private_at(dir, tmp, p, n);
    if (!r) {
        int again = st_ad_open(parent);
        if (again < 0) {
            r = again;
        } else {
            if (!same_file(dir, again)) r = -EINVAL;
            close(again);
        }
    }
    if (!r) {
        if (replace) {
            if (renameat(dir, tmp, dir, name) != 0) r = -errno;
            else if (publie) *publie = true;
        } else {
            if (linkat(dir, tmp, dir, name, 0) != 0)
                r = -errno;
            else if (unlinkat(dir, tmp, 0) != 0)
                r = -errno;
        }
    }
    if (!r && fsync(dir) != 0) r = -errno;
    if (r) (void)unlinkat(dir, tmp, 0);
out:
    if (dir >= 0) close(dir);
    free(parent);
    free(name);
    return r;
}

int st_cf_replace_secret_suivi(const char *path, const void *p, size_t n, bool *publie)
{
    return write_secret(path, p, n, true, publie);
}

int st_cf_replace_secret(const char *path, const void *p, size_t n) { return write_secret(path, p, n, true, nullptr); }
int st_cf_create_secret(const char *path, const void *p, size_t n) { return write_secret(path, p, n, false, nullptr); }

int st_cf_publish(const char *path, const void *p, size_t n, bool replace)
{
    char *parent, *name;
    int e = parent_name(path, &parent, &name);
    if (e) return e;
    int r = -EINVAL, dir = -1;
    if (parent && name && n <= ST_CONFIG_MAX_BYTES) r = dir = st_ad_open(parent[0] ? parent : ".");
    if (dir >= 0) {
        char id[37], tmp[64];
        uuid4(id);
        snprintf(tmp, sizeof tmp, ".prive-%s.tmp", id);
        r = new_private_at(dir, tmp, p, n);
        if (!r && (replace ? renameat(dir, tmp, dir, name) : linkat(dir, tmp, dir, name, 0)) != 0) r = -errno;
        if (r || !replace) (void)unlinkat(dir, tmp, 0);
        if (!r && fsync(dir) != 0) r = -errno;
        close(dir);
    }
    free(parent);
    free(name);
    return r;
}

bool st_copy_name_ok(const char *cf, const char *name)
{
    size_t l = strlen(cf);
    if (strncmp(name, cf, l) != 0 || name[l] != '.') return false;
    const char *suf = name + l + 1;
    size_t sl = strlen(suf);
    if (!sl || !strcmp(suf, "tmp") || sl > 80) return false;
    for (const char *c = suf; *c; c++)
        if (!(((*c | 32) >= 'a' && (*c | 32) <= 'z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '_' || *c == '-'))
            return false;
    return true;
}

void st_snapshot_close(st_snapshot *s)
{
    if (s->lock >= 0) close(s->lock);
    if (s->source >= 0) close(s->source);
    if (s->dir >= 0) close(s->dir);
    free(s->parent);
    free(s->name);
    ge_ds_free(&s->text);
    memset(s, 0, sizeof *s);
    s->lock = s->source = s->dir = -1;
}

int st_snapshot_open(st_snapshot *s, const char *path) { return st_snapshot_open_bounded(s, path, ST_CONFIG_MAX_BYTES); }

int st_snapshot_open_bounded(st_snapshot *s, const char *path, uint64_t limit)
{
    memset(s, 0, sizeof *s);
    s->lock = s->source = s->dir = -1;
    if (limit > ST_CONFIG_MAX_BYTES) return -EINVAL;
    char *parent, *name;
    int e = parent_name(path, &parent, &name);
    if (e) return e;
    if (!name || !ge_utf8_valid(name, strlen(name))) {
        free(parent);
        free(name);
        return -EINVAL;
    }
    s->parent = st_strdup(parent && parent[0] ? parent : ".");
    s->name = name;
    free(parent);
    int r = 0;
    s->dir = st_ad_open(s->parent);
    if (s->dir < 0) {
        r = s->dir;
        goto fail;
    }
    char lockname[4096];
    snprintf(lockname, sizeof lockname, ".%s.write.lock", s->name);
    s->lock = openat(s->dir, lockname, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (s->lock < 0) {
        r = -errno;
        goto fail;
    }
    struct stat st;
    if (fstat(s->lock, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 || (st.st_mode & 077) ||
        st.st_uid != geteuid()) {
        r = -EINVAL;
        goto fail;
    }
    if (flock(s->lock, LOCK_EX | LOCK_NB) != 0) {
        r = -errno;
        goto fail;
    }
    r = read_bounded_at(s->dir, s->name, limit, &s->source, &s->text);
    if (r) goto fail;
    return 0;
fail:
    st_snapshot_close(s);
    return r;
}

int st_snapshot_require_private(const st_snapshot *s)
{
    struct stat st;
    if (fstat(s->source, &st) != 0) return -errno;
    if (st.st_nlink != 1 || (st.st_mode & 077) || st.st_uid != geteuid()) return -EPERM;
    return 0;
}

int st_snapshot_read_copy(const st_snapshot *s, const char *name, ge_ds *out)
{
    if (!st_copy_name_ok(s->name, name)) return -EINVAL;
    return read_bounded_at(s->dir, name, ST_CONFIG_MAX_BYTES, nullptr, out);
}

int st_snapshot_commit(const st_snapshot *s, const char *text, size_t n, const char *kind, ge_ds *backup)
{
    if ((strcmp(kind, "reglage") && strcmp(kind, "conseil") && strcmp(kind, "correction")) || n > ST_CONFIG_MAX_BYTES)
        return -EINVAL;
    int cur_dir = st_ad_open(s->parent);
    if (cur_dir < 0) return cur_dir;
    int cur = -1;
    ge_ds t = {0};
    int r = read_bounded_at(s->dir, s->name, ST_CONFIG_MAX_BYTES, &cur, &t);
    if (r) {
        close(cur_dir);
        return r;
    }
    bool same = same_file(s->dir, cur_dir) && same_file(s->source, cur) && t.len == s->text.len &&
                memcmp(t.s, s->text.s, t.len) == 0;
    close(cur_dir);
    close(cur);
    ge_ds_free(&t);
    if (!same) return -EAGAIN;
    char id[37];
    uuid4(id);
    time_t now = time(nullptr);
    struct tm tm;
    gmtime_r(&now, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%SZ", &tm);
    ge_ds bn = {0};
    st_ds_printf(&bn, "%s.avant-%s-%s-%s", s->name, kind, stamp, id);
    if (bn.oom) return -ENOMEM;
    r = new_private_at(s->dir, bn.s, s->text.s, s->text.len);
    if (!r && fsync(s->dir) != 0) r = -errno;
    if (r) {
        ge_ds_free(&bn);
        return r;
    }
    char tmp[4200];
    snprintf(tmp, sizeof tmp, ".%s.%s.tmp", s->name, id);
    r = new_private_at(s->dir, tmp, text, n);
    if (!r && renameat(s->dir, tmp, s->dir, s->name) != 0) r = -errno;
    if (!r && fsync(s->dir) != 0) r = -errno;
    if (r) {
        (void)unlinkat(s->dir, tmp, 0);
        ge_ds_free(&bn);
        return r;
    }
    /* parent.join(backup_name) */
    ge_ds_cat(backup, s->parent);
    if (backup->len && backup->s[backup->len - 1] != '/') ge_ds_ch(backup, '/');
    ge_ds_catn(backup, bn.s, bn.len);
    ge_ds_free(&bn);
    return 0;
}

void st_snapshot_err(ge_ds *d, int r)
{
    if (r == -EINVAL)
        ge_ds_cat(d, "écriture de configuration invalide");
    else if (r == -EAGAIN)
        ge_ds_cat(d, "configuration changée pendant la préparation : écriture refusée");
    else
        st_ds_printf(d, "%s (os error %d)", strerror(-r), -r);
}

int st_cf_read_secret_err(const char *path, uint64_t limit, ge_ds *out, ge_ds *err)
{
    g_why = nullptr;
    int r = st_cf_read_secret(path, limit, out);
    if (r == 0) return 0;
    if (r == -EINVAL && g_why) {
        if (strcmp(g_why, "fichier ordinaire") == 0)
            st_ds_printf(err, "fichier ordinaire de %llu octets au plus attendu", (unsigned long long)limit);
        else
            ge_ds_cat(err, g_why);
    } else if (r == -EINVAL && limit > ST_CONFIG_MAX_BYTES) {
        ge_ds_cat(err, "limite de lecture trop grande");
    } else {
        st_ds_printf(err, "%s (os error %d)", strerror(-r), -r);
    }
    return r;
}
