/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outils internes du port de station-core (voir st_util.h). */
#define _POSIX_C_SOURCE 200809L
#include "st_util.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

char *st_strndup(const char *s, size_t n)
{
    char *p = malloc(n + 1);
    if (!p) return nullptr;
    if (n) memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *st_strdup(const char *s) { return st_strndup(s, strlen(s)); }

char *st_ds_take(ge_ds *d)
{
    if (d->oom) {
        ge_ds_free(d);
        return nullptr;
    }
    char *s = d->s ? d->s : st_strdup("");
    *d = (ge_ds){0};
    return s;
}

void st_ds_printf(ge_ds *d, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) {
        d->oom = true;
        return;
    }
    if ((size_t)n < sizeof buf) {
        ge_ds_catn(d, buf, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    if (!big) {
        d->oom = true;
        return;
    }
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    ge_ds_catn(d, big, (size_t)n);
    free(big);
}

char *st_read_small(const char *path, size_t limit, size_t *n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    ge_ds d = {0};
    char buf[4096];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0) {
            close(fd);
            ge_ds_free(&d);
            return nullptr;
        }
        if (r == 0) break;
        ge_ds_catn(&d, buf, (size_t)r);
        if (d.len > limit || d.oom) {
            close(fd);
            ge_ds_free(&d);
            return nullptr;
        }
    }
    close(fd);
    if (n) *n = d.len;
    return st_ds_take(&d);
}

bool st_sv_contains(ge_sv s, const char *lit)
{
    size_t l = strlen(lit);
    if (l == 0) return true;
    if (s.n < l) return false;
    for (size_t i = 0; i + l <= s.n; i++)
        if (memcmp(s.p + i, lit, l) == 0) return true;
    return false;
}

void st_ds_u(ge_ds *d, unsigned long long v) { ge_ds_uint(d, v, 0, false); }
void st_ds_i(ge_ds *d, long long v) { ge_ds_int(d, v, 0, false); }
