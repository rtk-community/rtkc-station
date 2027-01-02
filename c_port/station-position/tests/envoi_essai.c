/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* L'envoi au hub mené pas à pas par station-position/banc/envoi.py, face à un faux hub sur 127.0.0.1.
 * Usage : envoi-essai <dossier> <adresse du hub> <jeton ou « - » : pas appairée>. Commandes sur l'entrée :
 * « deposer <corps JSON> », « heure <ms> », « tic », « vue ». */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <event2/event.h>

#include "station/st_envoi.h"
#include "station/st_netc.h"

typedef struct {
    struct event_base *base;
    const char *url, *jeton;
    int64_t heure;
} essai;

static st_hub_client *client(void *ctx, const char *chaine)
{
    essai *x = ctx;
    (void)chaine;
    if (!strcmp(x->jeton, "-")) return nullptr;
    ge_ds err = {0};
    st_hub_client *c = st_hub_client_new(x->base, x->url, x->jeton, nullptr, 0, &err);
    if (!c) fprintf(stderr, "client : %s\n", err.s ? err.s : "");
    ge_ds_free(&err);
    return c;
}

static int64_t heure(void *ctx) { return ((essai *)ctx)->heure; }

/* Laisse aux échanges avec 127.0.0.1 le temps de finir. */
static void tourner(struct event_base *base)
{
    const struct timeval t = {0, 300000};
    event_base_loopexit(base, &t);
    event_base_dispatch(base);
}

int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    essai x = {.base = event_base_new(), .url = argv[2], .jeton = argv[3], .heure = 1798700000000};
    const st_envoi_env env = {.client = client, .ctx = &x, .maintenant = heure, .tic_ms = 3600000};
    st_envoi *e = x.base ? st_envoi_new(x.base, argv[1], &env) : nullptr;
    if (!e) return 1;
    static char l[20000];
    while (fgets(l, sizeof l, stdin)) {
        l[strcspn(l, "\n")] = '\0';
        if (!strncmp(l, "deposer ", 8)) {
            sj *c = sj_parse(l + 8, strlen(l + 8));
            puts(c && st_envoi_deposer(e, "base", c) ? "oui" : "non");
        } else if (!strncmp(l, "heure ", 6)) {
            x.heure = strtoll(l + 6, nullptr, 10);
            puts("ok");
        } else if (!strcmp(l, "tic")) {
            st_envoi_tic(e);
            tourner(x.base);
            puts("ok");
        } else if (!strcmp(l, "vue")) {
            sj *v = st_envoi_vue(e);
            ge_ds t = {0};
            if (v) sj_write(&t, v);
            puts(t.s ? t.s : "null");
            ge_ds_free(&t);
            sj_free(v);
        }
        fflush(stdout);
    }
    st_netc_abort_all();
    st_envoi_free(e);
    event_base_free(x.base);
    st_hub_globals_free();
    return 0;
}
