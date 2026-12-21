/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Pilote C du banc firmware.py : charge le fichier (`load_suf` / `load_pkg`), se connecte au faux
 * récepteur (127.0.0.1), lance la procédure dans un fil (`st_fw_upgrade_start`,
 * `st_fwu_upgrade_start`) et rend le rapport dans la boucle libevent, écrit la ligne de journal
 * dans <dossier>/firmware.jsonl. Même interface que `station-majour-oracle banc-fw`.
 *
 *   banc_firmware sept <hôte:port> <fichier.suf> <identify_ms> <ready_ms> <chunk> <restart_ms>
 *                      <version|-> <produit|-> <utilisateur|-> <mot de passe|-> <dossier>
 *   banc_firmware unicore <hôte:port> <fichier.pkg> <version_ms> <menu_ms> <ack_ms> <verify_ms>
 *                      <restart_ms> <build|-> <dossier>
 * Sortie : « OK <rapport JSON> » ou « ERR <texte> ». */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_firmware.h"
#if __has_include("station/st_firmware_unicore.h")
#include "station/st_firmware_unicore.h"
#define MJ_UNICORE 1
#endif

static int connect_to(const char *hp)
{
    const char *c = strrchr(hp, ':');
    if (!c) return -1;
    char host[64];
    size_t hn = (size_t)(c - hp);
    if (hn >= sizeof host) return -1;
    memcpy(host, hp, hn);
    host[hn] = 0;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(c + 1))};
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return -1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

typedef struct {
    struct event_base *base;
    const char *dir, *device;
    int status;
} run_t;

static void sept_done(void *ctx, int rc, const st_fw_report *r, const char *err)
{
    run_t *x = ctx;
    if (rc == 0) {
        ge_ds d = {0};
        st_fw_report_json(&d, r);
        printf("OK %s\n", d.s ? d.s : "");
        ge_ds_free(&d);
        st_fw_journal(x->dir, x->device, r, -1);
    } else {
        printf("ERR %s\n", rc == ST_LK_CANCEL ? "annulé" : err);
    }
    x->status = 0;
    event_base_loopbreak(x->base);
}

#ifdef MJ_UNICORE
static void uni_done(void *ctx, int rc, const st_fwu_report *r, const char *err)
{
    run_t *x = ctx;
    if (rc == 0) {
        ge_ds d = {0};
        st_fwu_report_json(&d, r);
        printf("OK %s\n", d.s ? d.s : "");
        ge_ds_free(&d);
        st_fwu_journal(x->dir, x->device, r, -1);
    } else {
        printf("ERR %s\n", rc == ST_LK_CANCEL ? "annulé" : err);
    }
    x->status = 0;
    event_base_loopbreak(x->base);
}
#endif

static const char *opt(const char *s) { return strcmp(s, "-") == 0 ? nullptr : s; }

static int run_sept(char **argv, run_t *x)
{
    ge_ds err = {0};
    st_suf suf = {0};
    if (!st_fw_load_suf(argv[3], &suf, &err)) {
        printf("ERR load: %s\n", err.s ? err.s : "");
        ge_ds_free(&err);
        return 0;
    }
    int fd = connect_to(argv[2]);
    if (fd < 0) {
        printf("ERR connexion\n");
        st_suf_free(&suf);
        return 1;
    }
    x->base = event_base_new();
    st_rxlogin lg = {0};
    bool has_login = false;
    st_fw_options o = st_fw_options_default();
    o.identify_ms = strtoull(argv[4], nullptr, 10);
    o.ready_ms = strtoull(argv[5], nullptr, 10);
    o.chunk = (size_t)strtoull(argv[6], nullptr, 10);
    o.restart_ms = strtoull(argv[7], nullptr, 10);
    o.expect_version = opt(argv[8]);
    o.expect_product = opt(argv[9]);
    if (opt(argv[10])) {
        ge_ds e2 = {0};
        has_login = st_rxlogin_new(&lg, argv[10], strlen(argv[10]), argv[11], strlen(argv[11]), &e2);
        ge_ds_free(&e2);
        if (has_login) o.login = &lg;
    }
    st_fw_job *job = st_fw_upgrade_start(x->base, fd, &suf, &o, sept_done, x);
    if (job) event_base_dispatch(x->base);
    event_base_free(x->base);
    close(fd);
    if (has_login) st_rxlogin_free(&lg);
    st_suf_free(&suf);
    return job ? x->status : 1;
}

#ifdef MJ_UNICORE
static int run_uni(char **argv, run_t *x)
{
    ge_ds err = {0};
    st_pkg pkg = {0};
    if (!st_fwu_load_pkg(argv[3], &pkg, &err)) {
        printf("ERR load: %s\n", err.s ? err.s : "");
        ge_ds_free(&err);
        return 0;
    }
    int fd = connect_to(argv[2]);
    if (fd < 0) {
        printf("ERR connexion\n");
        st_pkg_free(&pkg);
        return 1;
    }
    x->base = event_base_new();
    st_fwu_options u = st_fwu_options_default();
    u.version_ms = strtoull(argv[4], nullptr, 10);
    u.menu_ms = strtoull(argv[5], nullptr, 10);
    u.ack_ms = strtoull(argv[6], nullptr, 10);
    u.verify_ms = strtoull(argv[7], nullptr, 10);
    u.restart_ms = strtoull(argv[8], nullptr, 10);
    if (opt(argv[9])) {
        u.has_build = true;
        u.expect_build = strtoull(argv[9], nullptr, 10);
    }
    st_fwu_job *job = st_fwu_upgrade_start(x->base, fd, &pkg, &u, uni_done, x);
    if (job) event_base_dispatch(x->base);
    event_base_free(x->base);
    close(fd);
    st_pkg_free(&pkg);
    return job ? x->status : 1;
}
#endif

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    run_t x = {.dir = argv[argc - 1], .device = argc > 2 ? argv[2] : "", .status = 1};
    int rc = 2;
    if (argc == 13 && strcmp(argv[1], "sept") == 0) rc = run_sept(argv, &x);
#ifdef MJ_UNICORE
    else if (argc == 11 && strcmp(argv[1], "unicore") == 0)
        rc = run_uni(argv, &x);
#endif
    else
        fprintf(stderr, "usage : voir l'en-tête de banc_firmware.c\n");
    fflush(stdout);
    return rc;
}
