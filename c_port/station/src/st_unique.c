/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Une seule Station par configuration (voir st_unique.h). */
#define _GNU_SOURCE /* struct ucred, accept4 */
#include "station/st_unique.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "station/st_intent.h"
#include "st_util.h"

static int prise(void) { return socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0); }

/* La garde est-elle tenue par une Station ? Seuls comptent ce compte, root et ceux du dossier et du fichier : un
 * autre compte de la machine ne peut pas empêcher la Station de démarrer. */
static bool tenue(const struct sockaddr_un *a, socklen_t n, const struct stat *dossier, const char *path)
{
    int s = prise();
    if (s < 0) return false;
    struct ucred u;
    socklen_t un = sizeof u;
    bool ok = connect(s, (const struct sockaddr *)a, n) == 0 && getsockopt(s, SOL_SOCKET, SO_PEERCRED, &u, &un) == 0;
    close(s);
    struct stat f;
    return ok && (u.uid == geteuid() || u.uid == 0 || u.uid == dossier->st_uid || (lstat(path, &f) == 0 && u.uid == f.st_uid));
}

int st_unique_prendre(const char *path, bool *deja)
{
    *deja = false;
    /* Le dossier et le nom : le fichier change à chaque réglage, et peut manquer. Un lien compte pour sa cible. */
    ge_ds d = {0}, cle = {0};
    char *vrai = realpath(path, nullptr);
    if (vrai) path = vrai;
    const char *nom = strrchr(path, '/');
    struct stat st;
    if (nom)
        ge_ds_catn(&d, path, (size_t)(nom - path) + 1);
    else
        ge_ds_cat(&d, ".");
    int g = -1;
    if (d.oom || stat(d.s, &st) != 0) goto fin;
    st_ds_printf(&cle, "%llx:%llx:%s", (unsigned long long)st.st_dev, (unsigned long long)st.st_ino, nom ? nom + 1 : path);
    struct sockaddr_un a = {.sun_family = AF_UNIX}; /* premier octet nul : adresse sans fichier */
    char h[65] = {0};
    if (!cle.oom) st_digest_hex(cle.s, cle.len, h);
    int k = snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "rtkc-station-%.32s", h);
    socklen_t n = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)k);
    if (h[0]) g = prise();
    for (int essai = 0; g >= 0; essai++) {
        /* file longue : une Station qui démarre ne répond pas encore */
        if (bind(g, (const struct sockaddr *)&a, n) == 0 && listen(g, SOMAXCONN) == 0) break;
        if (errno != EADDRINUSE || essai == 25) {
            *deja = errno == EADDRINUSE && tenue(&a, n, &st, path);
            close(g);
            g = -1;
        } else {
            (void)nanosleep(&(struct timespec){.tv_nsec = 200000000}, nullptr);
        }
    }
fin:
    ge_ds_free(&d);
    ge_ds_free(&cle);
    free(vrai);
    return g;
}

void st_unique_repondre(int garde)
{
    for (int c; (c = accept4(garde, nullptr, nullptr, SOCK_CLOEXEC)) >= 0;) close(c);
}
