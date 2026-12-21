/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de crates/storage_lease.rs (voir st_storage_lease.h). */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE /* flock (Linux), comme libc::flock du Rust ; le reste est POSIX.1-2008 */
#include "station/st_storage_lease.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "st_util.h"

#include "c_port/rtkc_noms.h"

#define MAX_IDS 128
#define MAX_LIST 8192

/* Baux tenus (descripteurs gardés jusqu'à la fin du processus, comme `_storage_leases`). */
static int held[MAX_IDS];
static size_t n_held;

bool st_storage_lease_fd(int fd)
{
    for (size_t k = 0; k < n_held; k++)
        if (held[k] == fd) return true;
    return false;
}

void st_storage_leases_release(void)
{
    for (size_t k = 0; k < n_held; k++) close(held[k]);
    n_held = 0;
}

/* `std::io::Error` d'un errno, tel que `?` le rend à anyhow. */
static int io_err(ge_ds *err, int e)
{
    st_ds_printf(err, "%s (os error %d)", strerror(e), e);
    return -1;
}

static int fail(ge_ds *err, const char *msg)
{
    ge_ds_cat(err, msg);
    return -1;
}

static bool id_ok(const char *p, size_t n)
{
    if (!n || n > 64 || (n == 16 && !memcmp(p, "maintenance-gate", 16))) return false;
    for (size_t k = 0; k < n; k++) {
        unsigned char b = (unsigned char)p[k];
        bool an = (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
        if (!an && b != '_' && b != '-') return false;
    }
    return true;
}

static int cmp_id(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* `private_directory(path)` : descripteur du dossier, ou -1 et err. */
static int private_directory(const char *path, ge_ds *err)
{
    if (path[0] != '/') return fail(err, "absolute lease directory required");
    int parent = open("/", O_RDONLY | O_CLOEXEC);
    if (parent < 0) return io_err(err, errno);
    /* `Path::components().skip(1)` : séparateurs répétés et « . » ignorés, « .. » refusé. */
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = strchr(p, '/');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == 1 && p[0] == '.') {
            p += n;
            continue;
        }
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            close(parent);
            return fail(err, "ordinary directory required");
        }
        char *name = st_strndup(p, n);
        if (!name) {
            close(parent);
            return io_err(err, ENOMEM);
        }
        int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        free(name);
        close(parent);
        if (fd < 0) return fail(err, "lease directory unavailable");
        parent = fd;
        p += n;
    }
    struct stat st;
    if (fstat(parent, &st) != 0) {
        int e = errno;
        close(parent);
        return io_err(err, e);
    }
    if (st.st_uid != geteuid() || (st.st_mode & 0777) != 0700) {
        close(parent);
        return fail(err, "private owned lease directory required");
    }
    return parent;
}

/* `shared_lock(parent, id, inherit)` : descripteur verrouillé en partage, ou -1 et err. */
static int shared_lock(int parent, const char *id, bool inherit, ge_ds *err)
{
    ge_ds name = {0};
    st_ds_printf(&name, "%s.lock", id);
    if (!name.s) return io_err(err, ENOMEM);
    int fd = openat(parent, name.s, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        ge_ds_free(&name);
        return fail(err, "preprovisioned dataset lease unavailable");
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        ge_ds_free(&name);
        return io_err(err, e);
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0777) != 0600 || st.st_nlink != 1) {
        close(fd);
        ge_ds_free(&name);
        return fail(err, "private ordinary lease required");
    }
    if (flock(fd, LOCK_SH | LOCK_NB) != 0) {
        close(fd);
        ge_ds_free(&name);
        return fail(err, "storage maintenance in progress");
    }
    /* Le nom désigne toujours le fichier verrouillé (lien remplacé entre-temps : refus). */
    ge_ds proc = {0};
    st_ds_printf(&proc, "/proc/self/fd/%d/%s", parent, name.s);
    ge_ds_free(&name);
    if (!proc.s) {
        close(fd);
        return io_err(err, ENOMEM);
    }
    struct stat after;
    int r = lstat(proc.s, &after);
    int e = errno;
    ge_ds_free(&proc);
    if (r != 0) {
        close(fd);
        return io_err(err, e);
    }
    if (st.st_dev != after.st_dev || st.st_ino != after.st_ino) {
        close(fd);
        return fail(err, "lease replaced");
    }
    /* Les fils qui finissent un enregistrement après la sortie du père gardent le bail ; la porte
     * n'est jamais héritée. */
    if (inherit && fcntl(fd, F_SETFD, 0) != 0) {
        close(fd);
        return fail(err, "child lease inheritance unavailable");
    }
    return fd;
}

int st_storage_leases_acquire(const char *dir, const char *list, ge_ds *err)
{
    size_t len = strlen(list), count = 1;
    for (size_t k = 0; k < len; k++) count += list[k] == ',';
    if (count > MAX_IDS || len > MAX_LIST) return fail(err, "lease budget exceeded");
    char *copy = st_strdup(list);
    char *ids[MAX_IDS];
    if (!copy) return io_err(err, ENOMEM);
    size_t n = 0;
    for (char *p = copy;;) {
        char *c = strchr(p, ',');
        if (c) *c = 0;
        bool dup = false;
        for (size_t k = 0; k < n && !dup; k++) dup = !strcmp(ids[k], p);
        if (!id_ok(p, strlen(p)) || dup) {
            free(copy);
            return fail(err, "invalid or duplicate dataset ID");
        }
        ids[n++] = p;
        if (!c) break;
        p = c + 1;
    }
    qsort(ids, n, sizeof *ids, cmp_id);
    int parent = private_directory(dir, err);
    if (parent < 0) {
        free(copy);
        return -1;
    }
    /* Porte tenue seulement le temps d'entrer : la maintenance la prend en exclusif, arrête les
     * producteurs inscrits, puis prend leurs verrous de données en exclusif. */
    int gate = shared_lock(parent, "maintenance-gate", false, err);
    if (gate < 0) {
        close(parent);
        free(copy);
        return -1;
    }
    int fds[MAX_IDS];
    size_t got = 0;
    int rc = 1;
    for (size_t k = 0; k < n; k++) {
        int fd = shared_lock(parent, ids[k], true, err);
        if (fd < 0) {
            rc = -1;
            break;
        }
        fds[got++] = fd;
    }
    close(gate);
    close(parent);
    free(copy);
    if (rc < 0) {
        for (size_t k = 0; k < got; k++) close(fds[k]);
        return -1;
    }
    for (size_t k = 0; k < got && n_held < MAX_IDS; k++) held[n_held++] = fds[k];
    return 1;
}

int st_storage_leases_from(const char *dir, const char *ids, bool ids_utf8, ge_ds *err)
{
    if (!dir && !ids) return 0;
    if (!dir || !ids) return fail(err, "both storage lease settings are required");
    if (!ids_utf8) return fail(err, "invalid dataset list");
    return st_storage_leases_acquire(dir, ids, err);
}

int st_storage_leases_from_environment(ge_ds *err)
{
    /* Noms RTKC_* d'abord, RTKC_* acceptés avec un avertissement (docs/renommage-rtkc.md). */
    static bool av_dir, av_ids;
    const char *dir = rtkc_env_choisir("RTKC_STORAGE_LOCK_DIR", getenv("RTKC_STORAGE_LOCK_DIR"),
                                       "RTKC_STORAGE_LOCK_DIR", getenv("RTKC_STORAGE_LOCK_DIR"), &av_dir);
    const char *ids = rtkc_env_choisir("RTKC_STORAGE_DATASETS", getenv("RTKC_STORAGE_DATASETS"),
                                       "RTKC_STORAGE_DATASETS", getenv("RTKC_STORAGE_DATASETS"), &av_ids);
    return st_storage_leases_from(dir, ids, ids ? ge_utf8_valid(ids, strlen(ids)) : true, err);
}
