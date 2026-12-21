/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer de la tranche 2 (rinex en réseau, boucles de fond, déclaration au hub).
 * FZ_CIBLE choisit l'entrée lue :
 *   0 srx_rclone : sorties d'un rclone terminé (stdout, stderr, code), texte « lossy », jours
 *   1 srx_flux   : flux RTCM quelconque reçu par la tâche de sortie RINEX (tampon, périodes,
 *                  reprise, publication, envoi vers un rclone absent), puis fin du flux
 *   2 srx_hub    : réponse HTTP du hub à la déclaration (`declare`), lue par le client
 */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_rinex_run.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2) return 0;
    size_t cut = size > 2 ? data[1] % (size - 1) : 0;
    const uint8_t *a = data + 2, *b = data + 2 + cut;
    size_t na = cut < size - 2 ? cut : size - 2, nb = size - 2 - na;
    ge_ds t = {0};
    (void)st_rclone_outcome(data[0] & 1, "copyto", a, na, b, nb, &t);
    ge_ds_free(&t);
    ge_ds l = {0};
    st_utf8_lossy(&l, data, size);
    ge_ds_free(&l);
    (void)st_ymd8_valid((const char *)data, size < 8 ? size : 8);
    return 0;
}
#endif

#if FZ_CIBLE == 1
static void rm_rf(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char q[4096];
                snprintf(q, sizeof q, "%s/%s", p, e->d_name);
                rm_rf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}

static int64_t fixed_clock(void *arg)
{
    (void)arg;
    return 1795257600000LL;
}

/* Journal des clôtures : rien d'écrit pendant le fuzz. */
static void quiet_log(const char *level, const char *msg)
{
    (void)level;
    (void)msg;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3) return 0;
    char dir[256];
    snprintf(dir, sizeof dir, "/tmp/essai-0/srx-fuzz-%ld", (long)getpid());
    rm_rf(dir);
    mkdir("/tmp/essai-0", 0755);
    mkdir(dir, 0755);
    st_rinex_settings c = {.dir = dir,
                           .version = (data[0] & 3) == 0 ? 3.04 : (data[0] & 3) == 1 ? 3.05 : 4.02,
                           .period = (data[0] & 4) ? ST_RINEX_DAILY : ST_RINEX_HOURLY,
                           .interval_s = (data[0] & 8) ? 30.0 : 0.0,
                           .keep_days = 30,
                           .gzip = data[0] & 16,
                           .hatanaka = data[0] & 32,
                           .push = (data[0] & 64) ? "depot:x" : nullptr,
                           .marker = "FUZZ00FRA"};
    struct event_base *b = event_base_new();
    st_rinex_set_logger(quiet_log);
    st_rinex_status st = {.state = "waiting_data"};
    st_rinex_task_opts o = {.base = b, .cfg = &c, .rclone = "/nonexistent/rclone", .status = &st,
                            .clock = fixed_clock};
    st_rinex_task *t = st_rinex_task_start(&o);
    if (t) {
        size_t i = 1;
        while (i < size) {
            size_t n = 1 + data[i] % 64;
            i++;
            if (n > size - i) n = size - i;
            (void)st_rinex_task_frame(t, data + i, n);
            i += n;
        }
        st_rinex_task_close(t);
        while (!st_rinex_task_finished(t))
            if (event_base_loop(b, EVLOOP_ONCE) < 0) break;
        st_rinex_task_free(t);
    }
    /* Champs propres au C (durées des clôtures, dernière erreur) écrits pour /api/status. */
    sj *j = sj_obj();
    if (j && !st_rinex_status_c_fields(&st, j)) abort();
    sj_free(j);
    st_rinex_status_free(&st);
    event_base_free(b);
    rm_rf(dir);
    return 0;
}
#endif

#if FZ_CIBLE == 2
#include "station/st_declare.h"
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_hub_reply r;
    if (size < 2) return 0;
    st_hub_reply_parse(&r, (uint16_t)(100 + (data[0] | data[1] << 8) % 500), data + 2, size - 2, "st1.a.b");
    st_hub_reply_free(&r);
    return 0;
}
#endif
