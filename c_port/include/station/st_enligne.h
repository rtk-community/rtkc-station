/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_ENLIGNE_H
#define ST_ENLIGNE_H
#include "station/st_manualupd.h"
typedef struct st_online st_online;
typedef void (*st_online_restart)(void *);
bool st_online_valid(const sj *r, const char *key, const char *arch,
                     const char *version);
bool st_online_newer(const char *v, const char *running, bool test);
bool st_online_url(const char *url);
const char *st_online_key(void);
st_online *st_online_new(struct event_base *base, const char *dir,
                         st_online_restart restart, void *arg);
void st_online_free(st_online *s);
void st_online_tick(st_online *s, bool daily, bool test, int64_t now);
bool st_online_start(st_online *s, const char *version, const char *sha,
                     bool test, int64_t now);
sj *st_online_state(st_online *s, bool daily);
void st_online_notice(st_online *s, sj *status);
const char *st_online_important(const st_online *s);
#endif
