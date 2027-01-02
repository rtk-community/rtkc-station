/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_CAPTURE_H
#define ST_CAPTURE_H
#include <stddef.h>
#include <stdint.h>
typedef struct st_capture st_capture;
const char *st_capture_target(const char *spec, const char *id);
st_capture *st_capture_open(const char *dir);
void st_capture_frame(st_capture *c, uint64_t now, uint64_t switches, const void *p, size_t n);
void st_capture_tick(st_capture *c, uint64_t now);
bool st_capture_done(st_capture *c);
void st_capture_free(st_capture *c);
#endif
