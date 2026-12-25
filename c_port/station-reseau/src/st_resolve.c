/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Résolution de noms hors de la boucle. Voir st_resolve.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_resolve.h"

#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#include "../../engine/src/ge_text.h"
#include "../../station/src/st_util.h"

/* Une recherche en cours : elle appartient à son fil. Une attente appartient à qui l'a demandée.
 * Les listes et les champs partagés sont gardés par `mu`. */
typedef struct recherche {
    struct recherche *suiv;
    st_resolve *attentes;
    char host[];
} recherche;

struct st_resolve {
    st_resolve *suiv;
    recherche *r; /* nullptr : réponse reçue */
    int fd;       /* eventfd, lisible quand la réponse est là */
    uint16_t port;
    bool ok;
    st_addrs ad;
    char *err;
    struct event *ev;
    st_resolve_cb cb;
    void *arg;
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static recherche *en_cours;
static size_t n_en_cours;

/* `getaddrinfo` : adresses sans port, ou texte de `std::io::Error` (nullptr : mémoire épuisée). */
static bool demander(const char *host, int flags, st_addrs *ad, char **err)
{
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = flags}, *res = nullptr;
    int k = getaddrinfo(host, nullptr, &hints, &res);
    if (k != 0) {
        int e = errno;
        ge_ds d = {0};
        if (k == EAI_SYSTEM)
            st_ds_printf(&d, "%s (os error %d)", strerror(e), e);
        else
            st_ds_printf(&d, "failed to lookup address information: %s", gai_strerror(k));
        *err = st_ds_take(&d);
        return false;
    }
    ad->n = 0;
    for (struct addrinfo *p = res; p && ad->n < 16; p = p->ai_next) {
        if (p->ai_family != AF_INET && p->ai_family != AF_INET6) continue;
        memcpy(&ad->a[ad->n], p->ai_addr, p->ai_addrlen);
        ad->l[ad->n++] = (socklen_t)p->ai_addrlen;
    }
    freeaddrinfo(res);
    return true;
}

static void repondre(st_resolve *w, bool ok, const st_addrs *ad, const char *err)
{
    w->r = nullptr;
    w->ok = ok;
    if (ok) {
        w->ad = *ad;
        for (size_t i = 0; i < w->ad.n; i++) {
            if (w->ad.a[i].ss_family == AF_INET)
                ((struct sockaddr_in *)&w->ad.a[i])->sin_port = htons(w->port);
            else
                ((struct sockaddr_in6 *)&w->ad.a[i])->sin6_port = htons(w->port);
        }
    } else {
        w->err = err ? st_strdup(err) : nullptr;
    }
    uint64_t un = 1;
    ssize_t k;
    do k = write(w->fd, &un, sizeof un);
    while (k < 0 && errno == EINTR);
}

static void *fil(void *arg)
{
    recherche *r = arg;
    st_addrs ad = {0};
    char *err = nullptr;
    bool ok = demander(r->host, 0, &ad, &err);
    pthread_mutex_lock(&mu);
    for (st_resolve *w = r->attentes, *s; w; w = s) {
        s = w->suiv;
        repondre(w, ok, &ad, err);
    }
    recherche **p = &en_cours;
    while (*p != r) p = &(*p)->suiv;
    *p = r->suiv;
    n_en_cours--;
    pthread_mutex_unlock(&mu);
    free(err);
    free(r);
    return nullptr;
}

/* Recherche en cours pour ce nom, ou nouvelle ; nullptr et le texte si elle ne peut pas partir. */
static recherche *chercher(const char *host, const char **err)
{
    for (recherche *r = en_cours; r; r = r->suiv)
        if (strcmp(r->host, host) == 0) return r;
    *err = "failed to lookup address information: Temporary failure in name resolution";
    if (n_en_cours >= ST_RESOLVE_MAX) return nullptr;
    size_t n = strlen(host) + 1;
    recherche *r = malloc(sizeof *r + n);
    if (!r) return nullptr;
    *r = (recherche){0};
    memcpy(r->host, host, n);
    /* Les signaux restent à la boucle. */
    sigset_t tous, avant;
    sigfillset(&tous);
    pthread_sigmask(SIG_SETMASK, &tous, &avant);
    pthread_t th;
    int k = pthread_create(&th, nullptr, fil, r);
    pthread_sigmask(SIG_SETMASK, &avant, nullptr);
    if (k != 0) {
        free(r);
        return nullptr;
    }
    pthread_detach(th);
    r->suiv = en_cours;
    en_cours = r;
    n_en_cours++;
    return r;
}

static st_resolve *attente(const char *host, uint16_t port)
{
    st_resolve *w = calloc(1, sizeof *w);
    if (!w) return nullptr;
    w->port = port;
    w->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (w->fd < 0) {
        free(w);
        return nullptr;
    }
    st_addrs ad = {0};
    char *err = nullptr;
    /* Adresse écrite en chiffres : aucune question au serveur de noms. */
    if (demander(host, AI_NUMERICHOST, &ad, &err)) {
        repondre(w, true, &ad, nullptr);
        return w;
    }
    free(err);
    const char *e = nullptr;
    pthread_mutex_lock(&mu);
    w->r = chercher(host, &e);
    if (w->r) {
        w->suiv = w->r->attentes;
        w->r->attentes = w;
    } else {
        repondre(w, false, nullptr, e);
    }
    pthread_mutex_unlock(&mu);
    return w;
}

/* Détache l'attente de sa recherche ; vrai si la réponse était déjà là. */
static bool detacher(st_resolve *w)
{
    pthread_mutex_lock(&mu);
    bool la = !w->r;
    if (w->r) {
        st_resolve **p = &w->r->attentes;
        while (*p != w) p = &(*p)->suiv;
        *p = w->suiv;
        w->r = nullptr;
    }
    pthread_mutex_unlock(&mu);
    return la;
}

static void liberer(st_resolve *w)
{
    if (w->ev) event_free(w->ev);
    close(w->fd);
    free(w->err);
    free(w);
}

static void pret(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_resolve *w = arg;
    st_resolve_cb cb = w->cb;
    void *a = w->arg;
    bool la = detacher(w), ok = w->ok;
    st_addrs ad = w->ad;
    char *err = w->err;
    w->err = nullptr;
    liberer(w);
    cb(a, la && ok ? &ad : nullptr, la && !ok ? (err ? err : "Cannot allocate memory (os error 12)") : nullptr);
    free(err);
}

st_resolve *st_resolve_start(struct event_base *base, const char *host, uint16_t port, unsigned delai_s,
                             st_resolve_cb cb, void *arg)
{
    st_resolve *w = attente(host, port);
    if (!w) return nullptr;
    w->cb = cb;
    w->arg = arg;
    w->ev = event_new(base, w->fd, EV_READ, pret, w);
    struct timeval tv = {(time_t)delai_s, 0};
    if (!w->ev || event_add(w->ev, &tv) != 0) {
        st_resolve_cancel(w);
        return nullptr;
    }
    return w;
}

void st_resolve_cancel(st_resolve *w)
{
    if (!w) return;
    (void)detacher(w);
    liberer(w);
}

static int64_t maintenant_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int st_resolve_wait(const char *host, uint16_t port, int64_t delai_ms, int cancel_fd, st_addrs *a, char **err)
{
    *err = nullptr;
    a->n = 0;
    st_resolve *w = attente(host, port);
    if (!w) return -1;
    int64_t fin = maintenant_ms() + delai_ms;
    for (;;) {
        int64_t reste = delai_ms < 0 ? -1 : fin - maintenant_ms();
        if (delai_ms >= 0 && reste < 0) reste = 0;
        struct pollfd p[2] = {{.fd = w->fd, .events = POLLIN}, {.fd = cancel_fd, .events = POLLIN}};
        int k = poll(p, cancel_fd >= 0 ? 2 : 1, reste > INT_MAX ? INT_MAX : (int)reste);
        if (k >= 0 || errno != EINTR) break;
    }
    int rc = -2;
    if (detacher(w)) {
        rc = w->ok ? 0 : -1;
        if (w->ok) *a = w->ad;
        *err = w->err;
        w->err = nullptr;
    }
    liberer(w);
    return rc;
}

int64_t st_addrs_part_ms(size_t n, size_t i, int64_t connexion_ms, int64_t reste_ms)
{
    int64_t ms = connexion_ms / (n ? (int64_t)n : 1);
    if (ms < 2000) ms = 2000;
    if (reste_ms >= 0 && i + 1 < n) {
        int64_t part = reste_ms / (int64_t)(n - i);
        if (ms > part) ms = part;
    }
    return ms;
}

struct timeval st_addrs_delai(const st_addrs *a, size_t i, unsigned connexion_s, int64_t reste_ms)
{
    int64_t ms = st_addrs_part_ms(a->n, i, (int64_t)connexion_s * 1000, reste_ms);
    return (struct timeval){(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000};
}
