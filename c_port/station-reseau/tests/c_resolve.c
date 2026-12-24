/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Résolution des noms hors de la boucle (st_resolve.h). `getaddrinfo` est remplacé ici, pour tout le
 * programme d'essai : les noms « muet* » attendent, comme un serveur de noms qui ne répond pas,
 * jusqu'à ce que l'essai les libère ; « apres-N » a N adresses muettes (127.0.0.2) puis une bonne
 * (127.0.0.1). Aucune question ne sort de la machine. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_netc.h"
#include "station/st_resolve.h"
#include "muet.h"

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/listener.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static bool libre;
static int entres, sortis;

int getaddrinfo(const char *restrict nom, const char *restrict service, const struct addrinfo *restrict h,
                struct addrinfo **restrict res)
{
    (void)service;
    struct sockaddr_in a = {.sin_family = AF_INET};
    size_t muettes = 0;
    if (strncmp(nom, "muet", 4) == 0 && !(h->ai_flags & AI_NUMERICHOST)) {
        pthread_mutex_lock(&mu);
        entres++;
        while (!libre) pthread_cond_wait(&cv, &mu);
        sortis++;
        pthread_mutex_unlock(&mu);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    } else if (strncmp(nom, "apres-", 6) == 0 && !(h->ai_flags & AI_NUMERICHOST)) {
        muettes = strtoul(nom + 6, nullptr, 10);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    } else if (inet_pton(AF_INET, nom, &a.sin_addr) != 1) {
        return EAI_NONAME;
    }
    struct {
        struct addrinfo ai;
        struct sockaddr_in sa;
    } *r = calloc(muettes + 1, sizeof *r);
    if (!r) return EAI_MEMORY;
    for (size_t i = 0; i <= muettes; i++) {
        r[i].sa = a;
        if (i < muettes) r[i].sa.sin_addr.s_addr = htonl(0x7f000002);
        r[i].ai = (struct addrinfo){.ai_family = AF_INET, .ai_socktype = SOCK_STREAM, .ai_addrlen = sizeof r->sa,
                                    .ai_addr = (struct sockaddr *)&r[i].sa,
                                    .ai_next = i < muettes ? &r[i + 1].ai : nullptr};
    }
    *res = &r->ai;
    return 0;
}

void freeaddrinfo(struct addrinfo *r) { free(r); }

static double maintenant(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void pause_ms(long ms) { (void)nanosleep(&(struct timespec){ms / 1000, ms % 1000 * 1000000}, nullptr); }

/* Attend que n recherches soient entrées dans `getaddrinfo` (2 s au plus) ; rend leur nombre. */
static int attendre_entres(int n)
{
    int k = 0;
    for (int i = 0; i < 200; i++) {
        pthread_mutex_lock(&mu);
        k = entres;
        pthread_mutex_unlock(&mu);
        if (k >= n) break;
        pause_ms(10);
    }
    return k;
}

/* Le serveur de noms répond : toutes les recherches finissent, plus aucun fil ne reste. */
static void liberer_tout(void)
{
    pthread_mutex_lock(&mu);
    libre = true;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < 500; i++) {
        pthread_mutex_lock(&mu);
        bool fini = sortis == entres;
        pthread_mutex_unlock(&mu);
        if (fini) break;
        pause_ms(10);
    }
    pause_ms(100);
    pthread_mutex_lock(&mu);
    libre = false;
    entres = sortis = 0;
    pthread_mutex_unlock(&mu);
}

typedef struct {
    int n;
    bool ok, delai;
    char err[128];
    st_addrs a;
} recu;

static void sur(void *arg, const st_addrs *a, const char *err)
{
    recu *r = arg;
    r->n++;
    r->ok = a != nullptr;
    r->delai = !a && !err;
    if (a) r->a = *a;
    snprintf(r->err, sizeof r->err, "%s", err ? err : "");
}

static void c_muet(struct event_base *b)
{
    recu r[3] = {0};
    double t0 = maintenant();
    st_resolve *x = st_resolve_start(b, "muet", 2101, 1, sur, &r[0]);
    st_resolve *y = st_resolve_start(b, "muet", 80, 1, sur, &r[1]);
    st_resolve *z = st_resolve_start(b, "muet", 80, 1, sur, &r[2]);
    C_CHECK(x && y && z && maintenant() - t0 < 0.5, "nom muet : la demande rend la main aussitôt");
    st_resolve_cancel(z);
    (void)event_base_dispatch(b);
    double dt = maintenant() - t0;
    C_CHECK(r[0].n == 1 && r[0].delai && r[1].n == 1 && r[1].delai && dt >= 0.9 && dt < 5.0,
            "nom muet : délai rendu au bout d'une seconde");
    C_CHECK(r[2].n == 0, "nom muet : aucun rappel après l'abandon");
    C_CHECK(attendre_entres(1) == 1, "nom muet : une seule recherche pour trois demandes");

    /* Une demande plus tardive profite de la même recherche, avec son propre port. */
    recu s = {0};
    C_CHECK(st_resolve_start(b, "muet", 443, 5, sur, &s) != nullptr, "nom muet : nouvelle demande");
    liberer_tout();
    (void)event_base_dispatch(b);
    C_CHECK(s.ok && s.a.n == 1 && ntohs(((struct sockaddr_in *)&s.a.a[0])->sin_port) == 443,
            "réponse tardive : adresse et port de la demande");
}

static void c_direct(struct event_base *b)
{
    recu r = {0};
    C_CHECK(st_resolve_start(b, "127.0.0.1", 2101, 1, sur, &r) != nullptr, "adresse en chiffres : demande");
    C_CHECK(r.n == 0, "adresse en chiffres : rappel depuis la boucle seulement");
    (void)event_base_dispatch(b);
    C_CHECK(r.ok && r.a.n == 1 && ntohs(((struct sockaddr_in *)&r.a.a[0])->sin_port) == 2101,
            "adresse en chiffres : rendue telle quelle");
    r = (recu){0};
    C_CHECK(st_resolve_start(b, "inconnu", 1, 5, sur, &r) != nullptr, "nom inconnu : demande");
    (void)event_base_dispatch(b);
    C_CHECK(!r.ok && strcmp(r.err, "failed to lookup address information: Name or service not known") == 0,
            "nom inconnu : texte de la référence");
}

/* Au plus ST_RESOLVE_MAX recherches en même temps ; tout est abandonné ensuite. */
static void c_borne(struct event_base *b)
{
    recu r[ST_RESOLVE_MAX + 1] = {0};
    st_resolve *h[ST_RESOLVE_MAX + 1];
    for (int i = 0; i <= ST_RESOLVE_MAX; i++) {
        char nom[16];
        snprintf(nom, sizeof nom, "muet%d", i);
        h[i] = st_resolve_start(b, nom, 1, 30, sur, &r[i]);
    }
    (void)event_base_loop(b, EVLOOP_ONCE);
    int finis = 0;
    for (int i = 0; i < ST_RESOLVE_MAX; i++) finis += r[i].n;
    C_CHECK(finis == 0 && r[ST_RESOLVE_MAX].n == 1 && !r[ST_RESOLVE_MAX].ok && !r[ST_RESOLVE_MAX].delai,
            "recherches bornées : la suivante est refusée aussitôt");
    for (int i = 0; i < ST_RESOLVE_MAX; i++) st_resolve_cancel(h[i]);
    C_CHECK(attendre_entres(ST_RESOLVE_MAX) == ST_RESOLVE_MAX, "recherches bornées : pas une de plus");
    liberer_tout();
}

static void c_attente(void)
{
    st_addrs a;
    char *e = nullptr;
    double t0 = maintenant();
    C_CHECK(st_resolve_wait("muet", 1, 200, -1, &a, &e) == -2 && !e && maintenant() - t0 < 3.0,
            "attente hors de la boucle : délai respecté");
    int p[2];
    if (pipe(p) == 0) {
        t0 = maintenant();
        C_CHECK(write(p[1], "x", 1) == 1 && st_resolve_wait("muet", 1, 30000, p[0], &a, &e) == -2 && !e &&
                    maintenant() - t0 < 3.0,
                "attente hors de la boucle : arrêt demandé, rendue aussitôt");
        close(p[0]);
        close(p[1]);
    }
    C_CHECK(st_resolve_wait("127.0.0.1", 7, -1, -1, &a, &e) == 0 && a.n == 1, "attente hors de la boucle : adresse");
    C_CHECK(st_resolve_wait("inconnu", 7, -1, -1, &a, &e) == -1 && e, "attente hors de la boucle : texte de l'échec");
    free(e);
    (void)attendre_entres(1);
    liberer_tout();
}

static void http_fin(void *ctx, st_http_result *r)
{
    recu *x = ctx;
    x->n++;
    snprintf(x->err, sizeof x->err, "%s", r->chain.s ? r->chain.s : "");
}

/* Requête et courriel vers un nom muet : la main est rendue, l'arrêt les abandonne sans fuite. */
static void c_http(struct event_base *b)
{
    recu r = {0};
    double t0 = maintenant();
    C_CHECK(st_http_post(b, "http://muet.exemple/", nullptr, 0, "", 0, http_fin, &r) && maintenant() - t0 < 0.5,
            "HTTP vers un nom muet : la main est rendue aussitôt");
    C_CHECK(attendre_entres(1) == 1 && r.n == 0, "HTTP vers un nom muet : recherche en cours");
    st_netc_abort_all();
    C_CHECK(r.n == 1 && strcmp(r.err, "abandon") == 0, "HTTP vers un nom muet : abandonné à l'arrêt");
    r = (recu){0};
    st_http_req q = {.method = "GET", .url = "http://muet.exemple/", .timeout_s = 1};
    C_CHECK(st_http_request(b, &q, http_fin, &r), "HTTP vers un nom muet : délai total de 1 s");
    (void)event_base_dispatch(b);
    C_CHECK(r.n == 1 && strcmp(r.err, "operation timed out") == 0 && maintenant() - t0 < 5.0,
            "HTTP vers un nom muet : délai total respecté");
    liberer_tout();
}

static void c_delais(void)
{
    static const struct {
        size_t n, i;
        int64_t reste;
        long ms;
    } v[] = {{0, 0, -1, 10000}, {1, 0, -1, 10000}, {2, 0, -1, 5000}, {3, 0, -1, 3333}, {5, 0, -1, 2000},
             {16, 3, -1, 2000},
             /* délai total de l'appelant : partagé, sauf pour la dernière adresse */
             {2, 0, 3000, 1500}, {2, 1, 1500, 5000}, {9, 0, 10000, 1111}, {13, 6, 7000, 1000}, {2, 0, 60000, 5000},
             {2, 0, 0, 0}, {1, 0, 3000, 10000}};
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        struct timeval t = st_addrs_delai(&(st_addrs){.n = v[i].n}, v[i].i, 10, v[i].reste);
        C_CHECK((long)t.tv_sec * 1000 + (long)t.tv_usec / 1000 == v[i].ms, "délai partagé entre les adresses");
    }
}

static struct bufferevent *servi;

static void servir(struct bufferevent *b, void *arg)
{
    (void)arg;
    if (evbuffer_search(bufferevent_get_input(b), "\r\n\r\n", 4, nullptr).pos < 0) return;
    static const char R[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    (void)bufferevent_write(b, R, sizeof R - 1);
}

static void accepter(struct evconnlistener *l, evutil_socket_t fd, struct sockaddr *a, int n, void *arg)
{
    (void)a;
    (void)n;
    (void)arg;
    servi = bufferevent_socket_new(evconnlistener_get_base(l), fd, BEV_OPT_CLOSE_ON_FREE);
    if (!servi) return;
    bufferevent_setcb(servi, servir, nullptr, nullptr, nullptr);
    (void)bufferevent_enable(servi, EV_READ | EV_WRITE);
}

static void adresses_fin(void *ctx, st_http_result *r)
{
    recu *x = ctx;
    x->n++;
    x->ok = r->kind == ST_HTTP_OK && r->status == 200;
    snprintf(x->err, sizeof x->err, "%s", r->chain.s ? r->chain.s : "");
}

/* Premières adresses muettes et délai total court (appairage : 3 s, puis 1 s) : la bonne est jointe. */
static void c_adresses(struct event_base *b)
{
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct evconnlistener *l = evconnlistener_new_bind(b, accepter, nullptr, LEV_OPT_CLOSE_ON_FREE, 8,
                                                       (struct sockaddr *)&a, sizeof a);
    socklen_t n = sizeof a;
    st_muet m;
    st_muet_ouvrir(&m, l && getsockname(evconnlistener_get_fd(l), (struct sockaddr *)&a, &n) == 0 ? a.sin_port : 0);
    C_CHECK(l && m.ok, "adresse muette : simulée");
    static const struct {
        unsigned muettes, total;
    } v[] = {{1, 3}, {1, 1}, {8, 4}};
    for (size_t i = 0; l && m.ok && i < sizeof v / sizeof *v; i++) {
        char url[64], quoi[96];
        snprintf(url, sizeof url, "http://apres-%u:%u/", v[i].muettes, (unsigned)ntohs(a.sin_port));
        snprintf(quoi, sizeof quoi, "HTTP : %u adresse(s) muette(s) en %u s, la suivante est jointe", v[i].muettes,
                 v[i].total);
        recu r = {0};
        st_http_req q = {.method = "GET", .url = url, .timeout_s = v[i].total};
        bool ok = st_http_request(b, &q, adresses_fin, &r);
        while (ok && !r.n) (void)event_base_loop(b, EVLOOP_ONCE);
        C_CHECK(ok && r.ok, quoi);
        if (servi) bufferevent_free(servi);
        servi = nullptr;
    }
    if (l) evconnlistener_free(l);
    st_muet_fermer(&m);
}

void run_c_resolve(void);
void run_c_resolve(void)
{
    struct event_base *b = event_base_new();
    C_CHECK(b != nullptr, "boucle");
    if (!b) return;
    c_delais();
    c_direct(b);
    c_muet(b);
    c_borne(b);
    c_attente();
    c_http(b);
    c_adresses(b);
    event_base_free(b);
}
