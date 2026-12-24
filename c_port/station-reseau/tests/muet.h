/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Adresse locale qui ne répond pas aux connexions : file d'attente pleine, les demandes suivantes
 * restent sans réponse, comme avec une machine éteinte. Rien ne sort de la machine. */
#ifndef ST_ESSAI_MUET_H
#define ST_ESSAI_MUET_H

#include <arpa/inet.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    struct sockaddr_in a;
    int fd[9];
    bool ok;
} st_muet;

/* 127.0.0.2, port donné en ordre du réseau (0 : au choix du système, rendu dans m->a). */
static inline void st_muet_ouvrir(st_muet *m, in_port_t port)
{
    m->a = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = port, .sin_addr.s_addr = htonl(0x7f000002)};
    m->ok = false;
    for (int i = 0; i < 9; i++) m->fd[i] = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    socklen_t n = sizeof m->a;
    if (bind(m->fd[0], (struct sockaddr *)&m->a, n) != 0 || listen(m->fd[0], 0) != 0 ||
        getsockname(m->fd[0], (struct sockaddr *)&m->a, &n) != 0)
        return;
    int sans_reponse = 0;
    for (int i = 1; i < 9; i++)
        if (connect(m->fd[i], (struct sockaddr *)&m->a, sizeof m->a) != 0 && errno == EINPROGRESS) sans_reponse++;
    struct timespec t = {0, 50000000};
    (void)nanosleep(&t, nullptr);
    int e = 0;
    n = sizeof e;
    m->ok = sans_reponse > 0 && connect(m->fd[8], (struct sockaddr *)&m->a, sizeof m->a) != 0 && errno == EALREADY &&
            getsockopt(m->fd[8], SOL_SOCKET, SO_ERROR, &e, &n) == 0 && e == 0;
}

static inline void st_muet_fermer(st_muet *m)
{
    for (int i = 0; i < 9; i++)
        if (m->fd[i] >= 0) close(m->fd[i]);
}

#endif
