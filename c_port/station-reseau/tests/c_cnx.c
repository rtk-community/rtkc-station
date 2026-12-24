/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Limite de corps choisie d'après des en-têtes bruts, et connexions silencieuses avec un délai court
 * (station/st_cnx.h). Le reste du module est essayé sur la vraie Station par banc/limites.py. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/http.h>

#include "gc_test/harness.h"
#include "station/st_cnx.h"

#define GRAND ((size_t)128 << 20)

void run_c_cnx(void);

/* Admet l'envoi de mise à jour qui porte le bon cookie ; compte les appels. */
static size_t admet(void *arg, const st_req *r)
{
    ++*(int *)arg;
    const char *c = r->header(r->hctx, "cookie");
    bool ok = !strcmp(r->method, "POST") && !strcmp(r->path, "/envoi") && r->query && !strcmp(r->query, "a=1?b") &&
              !strcmp(r->peer_ip, "192.0.2.7") && c && !strcmp(c, "s=bon") && r->body_n == 0;
    return ok ? GRAND : 0;
}

static size_t limite(const char *tete, size_t n, int *appels, bool *refus)
{
    char *t = malloc(n + 1);
    if (!t) return 0;
    memcpy(t, tete, n + 1);
    *appels = 0;
    size_t m = st_cnx_corps_de(t, n, "192.0.2.7", admet, appels, refus);
    free(t);
    return m;
}

#define SILENCE_MS 400

struct silence {
    struct event_base *base;
    struct evhttp_request *lente; /* réponse en préparation */
    int fins;
};

static void lente_fin(struct evhttp_connection *con, void *arg)
{
    (void)con;
    ((struct silence *)arg)->fins++;
}

static void lente_repond(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    struct silence *s = arg;
    if (s->lente) evhttp_send_reply(s->lente, 200, "OK", nullptr);
    s->lente = nullptr;
}

static void sert(struct evhttp_request *req, void *arg)
{
    struct silence *s = arg;
    st_cnx_requete(req);
    if (strcmp(evhttp_request_get_uri(req), "/lente") != 0) {
        evhttp_send_reply(req, 200, "OK", nullptr);
        return;
    }
    s->lente = req;
    st_cnx_fin(evhttp_request_get_connection(req), lente_fin, s);
    static const struct timeval TV = {3 * SILENCE_MS / 1000, 3 * SILENCE_MS % 1000 * 1000};
    (void)event_base_once(s->base, -1, EV_TIMEOUT, lente_repond, s, &TV);
}

struct client {
    struct bufferevent *b;
    bool ferme;
    size_t recu; /* octets de la réponse */
};

static void client_lit(struct bufferevent *b, void *arg)
{
    struct client *c = arg;
    struct evbuffer *i = bufferevent_get_input(b);
    c->recu += evbuffer_get_length(i);
    (void)evbuffer_drain(i, evbuffer_get_length(i));
}

static void client_evt(struct bufferevent *b, short what, void *arg)
{
    (void)b;
    if (what & (BEV_EVENT_EOF | BEV_EVENT_ERROR)) ((struct client *)arg)->ferme = true;
}

static void tourne(struct event_base *base, int ms)
{
    struct timeval tv = {ms / 1000, ms % 1000 * 1000};
    (void)event_base_loopexit(base, &tv);
    (void)event_base_dispatch(base);
}

static void c_silence(void)
{
    static const char *const DIT[] = {
        nullptr,                                               /* rien */
        "GET / HTTP/1.1\r\nHost",                              /* en-têtes inachevés */
        "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 9\r\n\r\nab", /* corps inachevé */
        "GET / HTTP/1.1\r\nHost: x\r\n\r\n",                    /* servie, gardée ouverte, puis rien */
        "GET /lente HTTP/1.1\r\nHost: x\r\n\r\n",               /* réponse après trois délais */
    };
    enum { N = sizeof DIT / sizeof DIT[0] };
    struct client c[N] = {0};
    struct silence s = {.base = event_base_new()};
    struct evhttp *h = s.base ? evhttp_new(s.base) : nullptr;
    st_cnxs *g = h ? st_cnxs_new(s.base, h, SILENCE_MS, nullptr, nullptr) : nullptr;
    struct evhttp_bound_socket *e = g ? evhttp_bind_socket_with_handle(h, "127.0.0.1", 0) : nullptr;
    struct sockaddr_in a = {0};
    socklen_t an = sizeof a;
    bool ok = e && getsockname(evhttp_bound_socket_get_fd(e), (struct sockaddr *)(void *)&a, &an) == 0;
    C_CHECK(ok, "silence : serveur prêt");
    if (ok) {
        evhttp_set_gencb(h, sert, &s);
        st_cnxs_ecoute(g, e);
        for (size_t i = 0; i < N; i++) {
            c[i].b = bufferevent_socket_new(s.base, -1, BEV_OPT_CLOSE_ON_FREE);
            if (!c[i].b) continue;
            bufferevent_setcb(c[i].b, client_lit, nullptr, client_evt, &c[i]);
            (void)bufferevent_enable(c[i].b, EV_READ | EV_WRITE);
            if (DIT[i]) (void)bufferevent_write(c[i].b, DIT[i], strlen(DIT[i]));
            (void)bufferevent_socket_connect(c[i].b, (struct sockaddr *)(void *)&a, (int)an);
        }
        tourne(s.base, SILENCE_MS / 2);
        C_CHECK(!c[0].ferme && !c[1].ferme && !c[2].ferme && !c[3].ferme && c[3].recu, "silence : pas avant le délai");
        tourne(s.base, 2 * SILENCE_MS);
        C_CHECK(c[0].ferme, "silence : connexion muette fermée");
        C_CHECK(c[1].ferme, "silence : en-têtes inachevés, fermée");
        C_CHECK(c[2].ferme, "silence : corps inachevé, fermée");
        C_CHECK(c[3].ferme, "silence : gardée ouverte puis muette, fermée");
        C_CHECK(!c[4].ferme && !c[4].recu && s.fins == 0, "silence : réponse en préparation, gardée");
        tourne(s.base, SILENCE_MS);
        C_CHECK(c[4].recu && s.fins == 1, "silence : réponse tardive reçue, fin signalée une fois");
        tourne(s.base, 2 * SILENCE_MS);
        C_CHECK(c[4].ferme && s.fins == 1, "silence : puis fermée, sans deuxième signal");
    }
    for (size_t i = 0; i < N; i++)
        if (c[i].b) bufferevent_free(c[i].b);
    if (h) evhttp_free(h);
    st_cnxs_free(g);
    if (s.base) event_base_free(s.base);
}

static void c_nombre(void)
{
    static uint8_t l[ST_CNX_MAX][16];
    uint8_t a[16] = {0x20, 1, 0xd, 0xb8, [15] = 9}, voisin[16] = {0x20, 1, 0xd, 0xb8, [15] = 8};
    uint8_t autre[16] = {0x20, 1, 0xd, 0xb8, [7] = 1, [15] = 9}, un[16] = {[15] = 1};
    uint8_t v4[16] = {[10] = 0xff, [11] = 0xff, [12] = 192, [13] = 0, [14] = 2, [15] = 7};
    for (size_t i = 0; i < ST_CNX_MAX_ADRESSE; i++) memcpy(l[i], a, 16);
    C_CHECK(!st_cnx_trop(l, ST_CNX_MAX_ADRESSE - 1, a), "nombre : la dernière place d'une adresse");
    C_CHECK(st_cnx_trop(l, ST_CNX_MAX_ADRESSE, a), "nombre : adresse IPv6 pleine");
    C_CHECK(!st_cnx_trop(l, ST_CNX_MAX_ADRESSE, voisin), "nombre : un voisin du même réseau IPv6 est servi");
    for (size_t i = 0; i < ST_CNX_MAX; i++) { /* un appareil qui change d'adresse */
        memcpy(l[i], a, 16);
        l[i][14] = (uint8_t)(i + 1);
    }
    C_CHECK(!st_cnx_trop(l, ST_CNX_MAX_RESEAU - 1, a), "nombre : la dernière place d'un réseau IPv6");
    C_CHECK(st_cnx_trop(l, ST_CNX_MAX_RESEAU, a), "nombre : réseau IPv6 plein");
    C_CHECK(!st_cnx_trop(l, ST_CNX_MAX_RESEAU, autre) && !st_cnx_trop(l, ST_CNX_MAX_RESEAU, v4) &&
                !st_cnx_trop(l, ST_CNX_MAX_RESEAU, un), "nombre : autre réseau, IPv4 et machine servis");
    C_CHECK(st_cnx_trop(l, ST_CNX_MAX, un), "nombre : limite totale");
    for (size_t i = 0; i < ST_CNX_MAX; i++) {
        memcpy(l[i], v4, 16);
        l[i][15] = (uint8_t)(i / ST_CNX_MAX_ADRESSE);
    }
    C_CHECK(!st_cnx_trop(l, ST_CNX_MAX_RESEAU + 1, v4), "nombre : IPv4, par adresse seulement");
    v4[15] = 0;
    C_CHECK(st_cnx_trop(l, ST_CNX_MAX_RESEAU + 1, v4), "nombre : adresse IPv4 pleine");
}

void run_c_cnx(void)
{
    c_silence();
    c_nombre();
#define L "POST /envoi?a=1?b HTTP/1.1\r\n"
    static const struct {
        const char *nom, *tete;
        size_t m;
        int appels;
    } CAS[] = {
        {"envoi admis", L "Host: x\r\nCookie: s=bon\r\nContent-Length: 20000000\r\n\r\n", GRAND, 1},
        {"casse et blancs", L "COOKIE:\t s=bon \r\ncontent-length:20000000\r\n\r\n", GRAND, 1},
        {"lignes finies par LF", "POST /envoi?a=1?b HTTP/1.1\nCookie: s=bon\nContent-Length: 20000000\n\n", GRAND, 1},
        {"corps par morceaux", L "Cookie: s=bon\r\nTransfer-Encoding: chunked\r\n\r\n", GRAND, 1},
        {"mauvais cookie", L "Cookie: s=non\r\nContent-Length: 20000000\r\n\r\n", ST_CNX_CORPS_MAX, 1},
        {"premier cookie seul", L "Cookie: s=non\r\nCookie: s=bon\r\nContent-Length: 20000000\r\n\r\n", ST_CNX_CORPS_MAX, 1},
        {"petit corps : droit non demandé", L "Cookie: s=bon\r\nContent-Length: 1000\r\n\r\n", ST_CNX_CORPS_MAX, 0},
        {"aucun corps", L "Cookie: s=bon\r\n\r\n", ST_CNX_CORPS_MAX, 0},
        {"longueur illisible", L "Cookie: s=bon\r\nContent-Length: 20000000x\r\n\r\n", ST_CNX_CORPS_MAX, 0},
        {"ligne pliée", L "Cookie: s=bon\r\n suite\r\nContent-Length: 20000000\r\n\r\n", ST_CNX_CORPS_MAX, 0},
        {"ligne sans deux-points", L "Cookie s=bon\r\nContent-Length: 20000000\r\n\r\n", ST_CNX_CORPS_MAX, 0},
        {"première ligne sans version", "POST /envoi\r\nContent-Length: 20000000\r\n\r\n", ST_CNX_CORPS_MAX, 0},
        {"première ligne d'un mot", "POST\r\nContent-Length: 20000000\r\n\r\n", ST_CNX_CORPS_MAX, 0},
        {"ligne vide seule", "\r\n", ST_CNX_CORPS_MAX, 0},
    };
#undef L
    int n = -1;
    bool refus;
    for (size_t i = 0; i < sizeof CAS / sizeof CAS[0]; i++) {
        size_t m = limite(CAS[i].tete, strlen(CAS[i].tete), &n, &refus);
        C_CHECK(m == CAS[i].m && n == CAS[i].appels && !refus, CAS[i].nom);
    }
    static const char NUL[] = "POST /envoi?a=1?b HTTP/1.1\r\nCookie: s=bon\0\r\nContent-Length: 20000000\r\n\r\n";
    C_CHECK(limite(NUL, sizeof NUL - 1, &n, &refus) == ST_CNX_CORPS_MAX && n == 0, "octet nul dans les en-têtes");
    C_CHECK(limite("", 0, &n, &refus) == ST_CNX_CORPS_MAX && n == 0, "en-têtes absents");
#define A "POST /envoi?a=1?b HTTP/1.1\r\nExpect: 100-Continue\r\n"
    static const struct {
        const char *nom, *tete;
        bool refus;
    } ACCORD[] = {
        {"accord attendu : gros corps sans droit", A "Content-Length: 20000000\r\n\r\n", true},
        {"accord attendu : gros corps admis", A "Cookie: s=bon\r\nContent-Length: 20000000\r\n\r\n", false},
        {"accord attendu : trop gros même admis", A "Cookie: s=bon\r\nContent-Length: 200000000\r\n\r\n", true},
        {"accord attendu : petit corps", A "Content-Length: 1000\r\n\r\n", false},
        {"accord attendu : par morceaux", A "Transfer-Encoding: chunked\r\n\r\n", false},
    };
#undef A
    for (size_t i = 0; i < sizeof ACCORD / sizeof ACCORD[0]; i++) {
        (void)limite(ACCORD[i].tete, strlen(ACCORD[i].tete), &n, &refus);
        C_CHECK(refus == ACCORD[i].refus, ACCORD[i].nom);
    }
}
