/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Bibliothèque du banc uniquement. Le client garde le vrai nom TLS et l'en-tête
 * Host. Seul le faux Hub de la boucle locale peut répondre. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <stdlib.h>
#include <string.h>

int getaddrinfo(const char *restrict nom, const char *restrict service, const struct addrinfo *restrict h,
                struct addrinfo **restrict res)
{
    if (!nom) return EAI_NONAME;
    if (strcmp(nom, "127.0.0.1")) {
        if ((h && h->ai_flags & AI_NUMERICHOST) || (strcmp(nom, "hub.test") && strcmp(nom, "localhost")))
            return EAI_NONAME;
    }
    int (*reel)(const char *, const char *, const struct addrinfo *, struct addrinfo **) = nullptr;
    void *symbole = dlsym(RTLD_NEXT, "getaddrinfo");
    if (!symbole) return EAI_FAIL;
    memcpy(&reel, &symbole, sizeof reel);
    return reel("127.0.0.1", service, h, res);
}

int connect(int fd, const struct sockaddr *adresse, socklen_t taille)
{
    struct sockaddr_in a;
    if (taille != sizeof a || adresse->sa_family != AF_INET) {
        errno = EACCES;
        return -1;
    }
    memcpy(&a, adresse, sizeof a);
    if (a.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
        errno = EACCES;
        return -1;
    }
    const char *port = getenv("ST_BANC_ANNONCE_PORT");
    if (a.sin_port == htons(443) && port) {
        char *fin;
        unsigned long n = strtoul(port, &fin, 10);
        if (!n || n > 65535 || *fin) {
            errno = EINVAL;
            return -1;
        }
        a.sin_port = htons((uint16_t)n);
    }
    int (*reel)(int, const struct sockaddr *, socklen_t) = nullptr;
    void *symbole = dlsym(RTLD_NEXT, "connect");
    if (!symbole) {
        errno = ENOSYS;
        return -1;
    }
    memcpy(&reel, &symbole, sizeof reel);
    return reel(fd, (const struct sockaddr *)&a, sizeof a);
}

/* Avancer uniquement l'heure UTC du processus simulé, sans toucher à l'horloge de la machine. */
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

int clock_gettime(clockid_t id, struct timespec *ts)
{
    int (*reel)(clockid_t, struct timespec *) = nullptr;
    void *symbole = dlsym(RTLD_NEXT, "clock_gettime");
    if (!symbole) return -1;
    memcpy(&reel, &symbole, sizeof reel);
    int rc = reel(id, ts);
    /* ST_BANC_MONOTONE raccourcit une attente, sans changer la date. */
    const char *plus = getenv("ST_BANC_MONOTONE");
    if (!rc && id == CLOCK_MONOTONIC && plus) {
        static time_t debut;
        if (!debut) debut = ts->tv_sec;
        if (ts->tv_sec - debut >= 4) ts->tv_sec += strtol(plus, nullptr, 10);
    }
    const char *path = getenv("ST_BANC_AVANCE");
    if (!rc && id == CLOCK_REALTIME && path) {
        int saved = errno;
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char buf[16] = {0};
            if (read(fd, buf, sizeof buf - 1) > 0) ts->tv_sec += strtol(buf, nullptr, 10);
            close(fd);
        }
        errno = saved;
    }
    return rc;
}

/* Coupure exactement après la synchronisation du répertoire de la configuration,
 * avant le retour de st_snapshot_commit. Aucun crochet dans le produit. */
int fsync(int fd)
{
    int (*reel)(int) = nullptr;
    void *symbole = dlsym(RTLD_NEXT, "fsync");
    if (!symbole) return -1;
    memcpy(&reel, &symbole, sizeof reel);
    int rc = reel(fd);
    if (!rc && getenv("ST_BANC_COUPURE")) {
        int saved = errno;
        int cfg = openat(fd, "station.toml", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (cfg >= 0) {
            char buf[8192] = {0};
            ssize_t n = read(cfg, buf, sizeof buf - 1);
            close(cfg);
            if (n > 0 && strstr(buf, "secrets/liaison-")) _exit(88);
        }
        errno = saved;
    }
    return rc;
}
