/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc : dossier d'essai vidé, état d'un dossier de configuration après réécriture
 * (station.toml, puis les autres fichiers triés, nom de copie vérifié), comme
 * oracle-station/src/m_reecriture.rs (`etat`). */
#ifndef ST_TH_DIR_H
#define ST_TH_DIR_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "../src/st_util.h"

[[maybe_unused]] static void th_rm_rf(const char *p)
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
                th_rm_rf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}

/* Dossier d'essai neuf (vide) : /tmp/essai-0/station-b3-c-<nom>-<pid>. */
[[maybe_unused]] static void th_fresh_dir(char *out, size_t cap, const char *nom)
{
    snprintf(out, cap, "/tmp/essai-0/station-b3-c-%s-%ld", nom, (long)getpid());
    mkdir("/tmp/essai-0", 0700);
    th_rm_rf(out);
    mkdir(out, 0755);
}

[[maybe_unused]] static void th_put_file(sb_t *out, const char *path)
{
    size_t n = 0;
    char *t = st_read_small(path, 1u << 26, &n);
    sb_x(out, t ? t : "", t ? n : 0);
    free(t);
}

[[maybe_unused]] static int th_scmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* station.toml, nombre d'autres fichiers, pour chacun (nom de copie valable, contenu), puis si
 * backup : la copie rendue est l'un d'eux. */
[[maybe_unused]] static void th_dir_state(sb_t *out, const char *dir, const char *backup, const char *kind)
{
    char p[4096];
    snprintf(p, sizeof p, "%s/station.toml", dir);
    th_put_file(out, p);
    char *names[256];
    size_t nn = 0;
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && nn < 256) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strcmp(e->d_name, "station.toml")) continue;
            names[nn++] = st_strdup(e->d_name);
        }
        closedir(d);
    }
    qsort(names, nn, sizeof *names, th_scmp);
    sb_u(out, nn);
    char pre[128];
    snprintf(pre, sizeof pre, "station.toml.avant-%s-", kind);
    size_t pl = strlen(pre);
    bool found = false;
    size_t dl = strlen(dir);
    const char *bn = nullptr;
    if (backup && strncmp(backup, dir, dl) == 0 && backup[dl] == '/') bn = backup + dl + 1;
    for (size_t i = 0; i < nn; i++) {
        sb_b(out, strncmp(names[i], pre, pl) == 0 && strlen(names[i]) == pl + 16 + 1 + 36);
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        th_put_file(out, p);
        if (bn && !strcmp(bn, names[i])) found = true;
        free(names[i]);
    }
    if (backup) sb_b(out, found);
    /* Secrets écrits (dossier 0700, fichiers 0600). */
    char sd[1024];
    snprintf(sd, sizeof sd, "%s/secrets", dir);
    struct stat st;
    if (stat(sd, &st) == 0) {
        sb_tok(out, "sec");
        sb_u(out, st.st_mode & 0777);
        char *sn[256];
        size_t ns = 0;
        DIR *e = opendir(sd);
        if (e) {
            struct dirent *x;
            while ((x = readdir(e)) && ns < 256) {
                if (!strcmp(x->d_name, ".") || !strcmp(x->d_name, "..")) continue;
                sn[ns++] = st_strdup(x->d_name);
            }
            closedir(e);
        }
        qsort(sn, ns, sizeof *sn, th_scmp);
        sb_u(out, ns);
        for (size_t i = 0; i < ns; i++) {
            snprintf(p, sizeof p, "%s/%s", sd, sn[i]);
            struct stat fs;
            sb_xs(out, sn[i]);
            sb_u(out, stat(p, &fs) == 0 ? fs.st_mode & 0777 : 0);
            th_put_file(out, p);
            free(sn[i]);
        }
    }
}

#endif
