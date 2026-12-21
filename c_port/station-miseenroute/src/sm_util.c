/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outils internes : voir sm_util.h. */
#define _POSIX_C_SOURCE 200809L
#include "sm_util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../station/src/st_util.h"

const char *sm_memmem(const char *h, size_t hn, const char *n, size_t nn)
{
    if (nn == 0) return h;
    for (size_t i = 0; i + nn <= hn; i++)
        if (h[i] == n[0] && memcmp(h + i, n, nn) == 0) return h + i;
    return nullptr;
}

void sm_replace(ge_ds *d, const char *text, size_t n, const char *from, size_t fn, const char *to)
{
    size_t i = 0;
    while (i < n) {
        const char *at = sm_memmem(text + i, n - i, from, fn);
        if (!at) break;
        ge_ds_catn(d, text + i, (size_t)(at - (text + i)));
        ge_ds_cat(d, to);
        i = (size_t)(at - text) + fn;
    }
    if (i < n) ge_ds_catn(d, text + i, n - i);
}

int sm_read(const char *path, ge_ds *out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    char buf[8192];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            return e;
        }
        if (r == 0) break;
        ge_ds_catn(out, buf, (size_t)r);
    }
    close(fd);
    return 0;
}

int sm_read_to_string(const char *path, ge_ds *out)
{
    ge_ds t = {0};
    int e = sm_read(path, &t);
    if (!e && !ge_utf8_valid(t.s ? t.s : "", t.len)) e = SM_E_UTF8;
    if (e) {
        ge_ds_free(&t);
        return e;
    }
    ge_ds_catn(out, t.s ? t.s : "", t.len);
    ge_ds_free(&t);
    return 0;
}

void sm_io_text(ge_ds *d, int e)
{
    if (e == SM_E_UTF8) {
        ge_ds_cat(d, "stream did not contain valid UTF-8");
        return;
    }
    st_ds_printf(d, "%s (os error %d)", strerror(e), e);
}

int sm_create_dir_all(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    if (mkdir(path, 0777) == 0) return 0;
    if (errno == EEXIST) return stat(path, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : EEXIST;
    if (errno != ENOENT) return errno;
    /* parent d'abord */
    char *p = st_strdup(path);
    if (!p) return ENOMEM;
    char *s = strrchr(p, '/');
    int e = 0;
    if (s && s != p) {
        *s = 0;
        e = sm_create_dir_all(p);
    }
    free(p);
    if (e) return e;
    if (mkdir(path, 0777) == 0) return 0;
    if (errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    return errno;
}

int sm_write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return errno;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

int sm_write_file(const char *path, const char *p, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) return errno;
    int e = sm_write_all(fd, p, n);
    close(fd);
    return e;
}

void sm_rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                ge_ds p = {0};
                st_ds_printf(&p, "%s/%s", path, e->d_name);
                if (p.s) sm_rm_rf(p.s);
                ge_ds_free(&p);
            }
            closedir(d);
        }
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

bool sm_ct_eq(const char *a, size_t an, const char *b, size_t bn)
{
    if (an != bn) return false;
    unsigned char x = 0;
    for (size_t i = 0; i < an; i++) x |= (unsigned char)(a[i] ^ b[i]);
    return x == 0;
}
