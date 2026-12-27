/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_ARCHIVE_H
#define ST_ARCHIVE_H
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef struct st_archive st_archive;
typedef struct {
    uint64_t frames, bytes, missed;
    size_t pending;
    uint64_t writes, accepted, started, available, checked;
    bool capacity_known;
    int error;
} st_archive_stats;

st_archive *st_archive_new(const char *dir, uint32_t days, const char *label);
int st_archive_fd(const st_archive *a);
bool st_archive_add(st_archive *a, const void *p, size_t n, time_t at);
st_archive_stats st_archive_read(st_archive *a);
void st_archive_stop(st_archive *a);
bool st_archive_done(st_archive *a);
void st_archive_free(st_archive *a);
#endif
