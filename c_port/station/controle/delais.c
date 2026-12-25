/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "station/st_route.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../../station-reseau/src/st_pipeline.c"

static time_t civil, stable;
static int simulated_time(clockid_t id, struct timespec *out)
{
    *out = (struct timespec){.tv_sec = id == CLOCK_MONOTONIC ? stable : civil};
    return 0;
}
#define clock_gettime simulated_time
#include "../../station-majour/src/st_update_run.c"
#undef clock_gettime
#include "station/st_delays.h"

int main(void)
{
    st_selector s;
    bool switched;
    assert(st_selector_init(&s, 2, 1000));
    (void)st_selector_on_frame(&s, 1, 1077, true, 1800000, &switched);
    (void)st_selector_on_frame(&s, 0, 1077, true, 1000, &switched);
    bool route = s.has_active && s.active == 0;
    st_selector_free(&s);

    st_station_rewrite rewrite = {.has_ecef = true, .ecef = {4e6, 1e6, 5e6}, .inject_every_s = 1};
    st_processor *p = st_processor_new(&rewrite, nullptr, 0, nullptr, 0);
    assert(p);
    st_proc_status status;
    st_proc_status_init(&status);
    st_out_frame out[3];
    p->last_inject_pos_ms = 1800000;
    p->last_receiver_pos_ms = 1799000;
    p->last_obs_ms = 1000;
    size_t n = st_processor_tick(p, 1000, &status, out);
    bool position = n == 1 && out[0].msg_type == 1005;
    for (size_t j = 0; j < n; j++) free(out[j].frame);
    st_processor_free(p);

    civil = 100;
    stable = 5;
    int64_t start = now_ms();
    civil += 3600;
    stable += 1;
    bool trial = now_ms() - start == 1000;
    bool grace = false;
    grace = st_monitor_starting(10, 30000000009ULL) && !st_monitor_starting(10, 30000000010ULL);
    printf("Secours %d / position %d / mise à jour %d / délai %d\n", (int)route, (int)position, (int)trial, (int)grace);
    return route && position && trial && grace ? 0 : 1;
}
