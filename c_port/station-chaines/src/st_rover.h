/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_ROVER_H
#define ST_ROVER_H
#include "gnss_codec/gc_frame.h"
#include "station/st_json.h"
#include "station/st_ntrip.h"

typedef struct {
    gc_frame recent[16];
    size_t cursor;
    uint64_t next;
    int64_t checked_ms, age_ms;
    const char *state;
} st_sample;

/* Un seul emplacement, partagé par toutes les chaînes de la Station. */
typedef struct {
    st_sample *active;
    st_ntrip_open *opening;
    st_ntrip_conn *conn;
    struct event *timeout;
    gc_framer framer;
    const char *failure;
    int64_t epoch;
    bool matched;
} st_rover;

void st_sample_sent(st_sample *s, const uint8_t *f, size_t n);
void st_rover_start(st_rover *r, st_sample *s, struct event_base *base, const st_ntrip_ep *ep,
                    const char *mount, bool v1, uint64_t now);
void st_rover_stop(st_rover *r);
bool st_rover_observe(st_rover *r, const uint8_t *p, size_t n, int64_t now);
sj *st_sample_json(const st_sample *s);
#endif
