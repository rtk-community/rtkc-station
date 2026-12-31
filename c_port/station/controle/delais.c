/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "station/st_route.h"
#include "station/st_monitor_run.h"
#include "station/st_system.h"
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

static void verifier_age(st_mon_state *m, const st_pipeline_status *p, uint64_t mono_ms, float age, bool silence)
{
    const st_mon_host *host;
    const st_mon_pipe *pipes;
    const st_mon_alerts *active;
    size_t np;
    st_mon_tick(m, p, 1, 3700000, ".", (int64_t)mono_ms, mono_ms * 1000000, nullptr, 0);
    st_mon_view(m, &host, &pipes, &np, &active);
    bool muet = false;
    for (size_t i = 0; i < active->n; i++)
        if (strcmp(active->v[i].key, "input:base") == 0) muet = true;
    assert(np == 1 && pipes[0].last_frame_age_s.has);
    assert(muet == silence);
    assert(pipes[0].last_frame_age_s.v == age);
}

static void secours_et_remise_a_l_heure(void)
{
    st_mon_state *m = st_mon_state_new();
    assert(m);
    st_input_status in[] = {
        {.label = "principal", .state = "receiving", .has_last_frame_ms = true, .last_frame_ms = 3700000,
         .has_last_frame_mono = true, .last_frame_mono_ms = 100000},
        {.label = "secours", .state = "connecting"},
    };
    st_pipeline_status p = {.id = "base", .inputs = in, .n_inputs = 2, .has_active_input = true};
    st_mon_tick(m, &p, 1, 3700000, ".", 3700000, 100000000000ULL, nullptr, 0);

    /* L'heure recule d'une heure avant la relève. La dernière trame du principal
     * paraît plus récente, mais elle a déjà 31 s à la fin du délai de démarrage. */
    in[0].state = "silent";
    in[1] = (st_input_status){.label = "secours", .state = "receiving", .has_last_frame_ms = true,
                              .last_frame_ms = 130000, .has_last_frame_mono = true, .last_frame_mono_ms = 130000};
    p.active_input = 1;
    verifier_age(m, &p, 131000, 1, false);
    verifier_age(m, &p, 161000, 31, true);

    /* Sans horodatage monotone, garder la date murale la plus récente de la chaîne. */
    in[0].has_last_frame_mono = in[1].has_last_frame_mono = false;
    in[0].last_frame_ms = 170000;
    verifier_age(m, &p, 171000, 1, false);
    st_mon_state_free(m);
}

int main(void)
{
    st_selector s;
    bool switched;
    assert(st_selector_init(&s, 2, 1000));
    (void)st_selector_on_frame(&s, 1, 1077, true, 1800000, &switched);
    (void)st_selector_on_frame(&s, 0, 1077, true, 1000, &switched);
    bool route = s.has_active && s.active == 0;
    st_selector_free(&s);
    assert(st_selector_init(&s, 2, 1000));
    civil = 25;
    stable = 100;
    (void)st_selector_on_frame(&s,0,1077,true,stable*1000,&switched);
    int64_t wall = civil*1000;
    wall -= 500;
    (void)st_selector_on_frame(&s,1,1077,true,stable*1000+100,&switched);
    assert(wall==24500 && !switched && s.has_active && s.active==0);
    st_selector_free(&s);
    st_mon_state *monitor=st_mon_state_new();
    assert(monitor);
    st_mon_cond test={.key="input:sim",.level="warning",.message="simulation"};
    for (int j=0;j<3;j++){
        st_mon_tick(monitor,nullptr,0,100000,".",j==1?3700000:95000,
                    (1+15*(uint64_t)j)*1000000000,&test,1);
        const st_mon_alerts *active;
        const st_mon_host *host;
        const st_mon_pipe *pipes;
        size_t np;
        st_mon_view(monitor,&host,&pipes,&np,&active);
        bool raised=false;
        for(size_t k=0;k<active->n;k++) if(!strcmp(active->v[k].key,test.key)) raised=true;
        assert(raised==(j==2));
    }
    st_mon_state_free(monitor);
    secours_et_remise_a_l_heure();
    st_log_clear(); /* journal en mémoire (global) rendu */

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
