/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Bibliothèque de l'essai serie_age.py (LD_PRELOAD), jamais livrée : le terminal ECRITURE_COURTE
 * n'accepte que 8 octets par écriture, comme un pilote série presque plein. Un pseudo-terminal
 * refuse sinon d'avance ce qu'il ne peut prendre en entier, et ne s'arrête jamais en pleine trame. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

#define PAR_ECRITURE 8

static bool vise(int fd)
{
    char nom[64];
    const char *v = getenv("ECRITURE_COURTE");
    return v && isatty(fd) && ttyname_r(fd, nom, sizeof nom) == 0 && strcmp(nom, v) == 0;
}

ssize_t writev(int fd, const struct iovec *v, int n)
{
    if (n > 0 && v[0].iov_len > 0 && vise(fd))
        return write(fd, v[0].iov_base, v[0].iov_len < PAR_ECRITURE ? v[0].iov_len : PAR_ECRITURE);
    ssize_t (*vraie)(int, const struct iovec *, int) = nullptr;
    void *s = dlsym(RTLD_NEXT, "writev");
    memcpy(&vraie, &s, sizeof vraie);
    return vraie(fd, v, n);
}
