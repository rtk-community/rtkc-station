/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C du port de la tranche 2 (station-core : réseau, API, interface). */
#define _POSIX_C_SOURCE 200809L /* clock_gettime */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/listener.h>

#include "gc_test/harness.h"
#include "station/st_mail.h"
#include "station/st_monitor.h"
#include "station/st_netc.h"
#include "station/st_ui.h"

static void c_monitor(void)
{
    ge_ds d = {0};
    st_mon_rfc3339_secs_z(&d, 0);
    C_CHECK(d.s && strcmp(d.s, "1970-01-01T00:00:00Z") == 0, "rfc3339 de 0");
    ge_ds_free(&d);
    st_mon_rfc3339_secs_z(&d, -1);
    C_CHECK(d.s && strcmp(d.s, "1969-12-31T23:59:59Z") == 0, "rfc3339 de -1 ms");
    ge_ds_free(&d);
    st_mon_alerts a = {0};
    sj *ev = sj_arr();
    C_CHECK(st_mon_update_alerts(&a, nullptr, 0, 0, ev) && sj_len(ev) == 0, "aucune condition");
    sj_free(ev);
    st_mon_alerts_free(&a);
    st_mon_netdev *v = nullptr;
    size_t n = 1;
    C_CHECK(st_mon_parse_net_dev("", 0, &v, &n) && n == 0, "net/dev vide");
    st_mon_netdev_free(v, n);
}

/* ---- commandes SMTP sur une seule ligne (lettre 0.11.26, RUSTSEC-2026-0669) -------------------
 * Faux serveur SMTP local (127.0.0.1) : il note chaque ligne reçue. Une enveloppe forgée, qui ne
 * passe pas par la lecture des adresses, porte un saut de ligne suivi d'une commande : la commande
 * injectée ne doit jamais arriver au serveur, et l'envoi doit échouer. */

typedef struct {
    struct event_base *base;
    struct bufferevent *bev;
    ge_ds recu;
    bool data, fini, parti;
    char *err;
    int lent;                  /* audit ST-12 : 0 normal, 1 muet, 2 compte-gouttes ; 3 message pris sans
                                * réponse, 4 message refusé */
    struct event *goutte;      /* compte-gouttes : « 250-encore » toutes les 200 ms, sans fin */
} faux_smtp;

static void fs_goutte(evutil_socket_t fd, short what, void *ctx)
{
    (void)fd;
    (void)what;
    faux_smtp *f = ctx;
    if (f->bev) (void)bufferevent_write(f->bev, "250-encore\r\n", 12);
}

static void fs_lire(struct bufferevent *b, void *ctx)
{
    faux_smtp *f = ctx;
    struct evbuffer *in = bufferevent_get_input(b);
    size_t n;
    char *l;
    while ((l = evbuffer_readln(in, &n, EVBUFFER_EOL_CRLF_STRICT))) {
        ge_ds_catn(&f->recu, l, n);
        ge_ds_cat(&f->recu, "\n");
        if (f->lent == 1 || f->lent == 2) {
            /* Compte-gouttes : la réponse à EHLO commence et ne finit jamais. */
            if (f->lent == 2 && !f->goutte) {
                f->goutte = event_new(f->base, -1, EV_PERSIST, fs_goutte, f);
                struct timeval tv = {0, 200000};
                if (f->goutte) (void)event_add(f->goutte, &tv);
            }
        } else if (f->data) {
            if (n == 1 && l[0] == '.') {
                f->data = false;
                if (f->lent == 4) (void)bufferevent_write(b, "554 non\r\n", 9);
                if (!f->lent) (void)bufferevent_write(b, "250 ok\r\n", 8);
            }
        } else if (strncmp(l, "EHLO", 4) == 0) {
            (void)bufferevent_write(b, "250-essai\r\n250 8BITMIME\r\n", 25);
        } else if (strncmp(l, "DATA", 4) == 0) {
            f->data = true;
            (void)bufferevent_write(b, "354 suite\r\n", 11);
        } else if (strncmp(l, "QUIT", 4) == 0) {
            (void)bufferevent_write(b, "221 fin\r\n", 9);
        } else {
            (void)bufferevent_write(b, "250 ok\r\n", 8);
        }
        free(l);
    }
}

static void fs_evt(struct bufferevent *b, short what, void *ctx)
{
    faux_smtp *f = ctx;
    if (what & (BEV_EVENT_EOF | BEV_EVENT_ERROR)) {
        bufferevent_free(b);
        f->bev = nullptr;
    }
}

static void fs_accepte(struct evconnlistener *ls, evutil_socket_t fd, struct sockaddr *sa, int len, void *ctx)
{
    (void)ls;
    (void)sa;
    (void)len;
    faux_smtp *f = ctx;
    if (f->bev) {
        evutil_closesocket(fd);
        return;
    }
    f->bev = bufferevent_socket_new(f->base, fd, BEV_OPT_CLOSE_ON_FREE);
    if (!f->bev) return;
    bufferevent_setcb(f->bev, fs_lire, nullptr, fs_evt, f);
    (void)bufferevent_enable(f->bev, EV_READ | EV_WRITE);
    if (f->lent != 1) (void)bufferevent_write(f->bev, "220 essai\r\n", 11);
}

static void fs_fin(void *ctx, const char *err, bool panic, bool parti)
{
    (void)panic;
    faux_smtp *f = ctx;
    f->fini = true;
    f->parti = parti;
    f->err = err ? strdup(err) : nullptr;
    (void)event_base_loopexit(f->base, nullptr);
}

/* Envoi de l'enveloppe (from, to) au faux serveur ; rend les lignes reçues et l'erreur. `lent` :
 * comportement du serveur (faux_smtp). */
static bool smtp_envoi_lent(const char *from, const char *to, int lent, faux_smtp *f)
{
    *f = (faux_smtp){0};
    f->lent = lent;
    f->base = event_base_new();
    if (!f->base) return false;
    struct sockaddr_in sin = {0};
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct evconnlistener *ls = evconnlistener_new_bind(f->base, fs_accepte, f, LEV_OPT_CLOSE_ON_FREE | LEV_OPT_REUSEABLE,
                                                        4, (struct sockaddr *)&sin, sizeof sin);
    if (!ls) {
        event_base_free(f->base);
        return false;
    }
    socklen_t sl = sizeof sin;
    if (getsockname(evconnlistener_get_fd(ls), (struct sockaddr *)&sin, &sl) != 0) {
        evconnlistener_free(ls);
        event_base_free(f->base);
        return false;
    }
    st_mail_msg m = {0};
    ge_ds_cat(&m.data, "Subject: essai\r\n\r\ncorps\r\n");
    char *dest[1] = {(char *)to};
    m.from = (char *)from;
    m.to = dest;
    m.n_to = 1;
    bool ok = st_smtp_send(f->base, ST_SMTP_TLS_NONE, "127.0.0.1", ntohs(sin.sin_port), nullptr, nullptr, &m, fs_fin, f);
    ge_ds_free(&m.data);
    if (ok) {
        struct timeval tv = {10, 0};
        (void)event_base_loopexit(f->base, &tv);
        (void)event_base_dispatch(f->base);
        if (!f->fini) st_netc_abort_all();
    }
    if (f->goutte) event_free(f->goutte);
    if (f->bev) bufferevent_free(f->bev);
    evconnlistener_free(ls);
    event_base_free(f->base);
    return ok && f->fini;
}

static bool smtp_envoi(const char *from, const char *to, faux_smtp *f) { return smtp_envoi_lent(from, to, 0, f); }

/* Audit ST-12 : un serveur SMTP muet (connexion acceptée, aucun accueil) ou au compte-gouttes
 * (« 250-encore » toutes les 200 ms, sans fin) ne retient pas l'envoi au-delà du délai total
 * (réduit à 1 s ici, 60 s en service) : l'envoi finit en échec « délai dépassé (1 s) », bien avant
 * les 10 s de garde de l'essai. */
static void c_smtp_lent(void)
{
    st_smtp_total_essai(1);
    for (int lent = 1; lent <= 2; lent++) {
        faux_smtp f;
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        bool ok = smtp_envoi_lent("a@b.fr", "c@d.fr", lent, &f);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double dt = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
        C_CHECK(ok && f.err && strcmp(f.err, "délai dépassé (1 s)") == 0,
                lent == 1 ? "SMTP muet : envoi fini en échec « délai dépassé (1 s) »"
                          : "SMTP au compte-gouttes : envoi fini en échec « délai dépassé (1 s) »");
        C_CHECK(dt >= 0.9 && dt < 5.0, lent == 1 ? "SMTP muet : fin au délai total" : "SMTP au compte-gouttes : fin au délai total");
        C_CHECK(lent == 1 || (f.recu.s && strstr(f.recu.s, "EHLO")), "SMTP au compte-gouttes : échange commencé");
        free(f.err);
        ge_ds_free(&f.recu);
    }
    st_smtp_total_essai(0);
}

/* Le serveur a-t-il pu prendre le message ? Oui s'il l'a reçu sans répondre, non s'il l'a refusé ou n'a
 * pas dépassé l'accueil : les alertes n'espacent leurs nouveaux essais que dans le premier cas. */
static void c_smtp_parti(void)
{
    static const struct {
        int lent;
        bool parti;
        const char *nom;
    } T[] = {{3, true, "SMTP : message pris sans réponse, peut-être reçu"},
             {4, false, "SMTP : message refusé, pas reçu"},
             {1, false, "SMTP : serveur muet, pas reçu"}};
    st_smtp_total_essai(1);
    for (size_t k = 0; k < sizeof T / sizeof *T; k++) {
        faux_smtp f;
        bool ok = smtp_envoi_lent("a@b.fr", "c@d.fr", T[k].lent, &f);
        C_CHECK(ok && f.err && f.parti == T[k].parti, T[k].nom);
        free(f.err);
        ge_ds_free(&f.recu);
    }
    st_smtp_total_essai(0);
}

static void c_smtp_une_ligne(void)
{
    faux_smtp f;
    /* Témoin : une enveloppe normale part. */
    bool ok = smtp_envoi("a@b.fr", "c@d.fr", &f);
    C_CHECK(ok && !f.err && f.recu.s && strstr(f.recu.s, "RCPT TO:<c@d.fr>") && strstr(f.recu.s, "DATA"),
            "SMTP : enveloppe normale envoyée");
    free(f.err);
    ge_ds_free(&f.recu);

    /* Destinataire avec CRLF puis une commande : rien d'injecté ne part. */
    ok = smtp_envoi("a@b.fr", "c@d.fr>\r\nRCPT TO:<x@evil.fr", &f);
    C_CHECK(ok && (!f.recu.s || (!strstr(f.recu.s, "evil") && !strstr(f.recu.s, "DATA"))),
            "SMTP : destinataire avec CRLF, rien d'injecté sur le réseau");
    C_CHECK(ok && f.err && strstr(f.err, "the command is not a single line"),
            "SMTP : destinataire avec CRLF, envoi refusé (« the command is not a single line »)");
    free(f.err);
    ge_ds_free(&f.recu);

    /* Expéditeur avec un LF nu puis une commande. */
    ok = smtp_envoi("a@b.fr>\nRSET", "c@d.fr", &f);
    C_CHECK(ok && (!f.recu.s || (!strstr(f.recu.s, "RSET") && !strstr(f.recu.s, "RCPT"))),
            "SMTP : expéditeur avec LF, rien d'injecté sur le réseau");
    C_CHECK(ok && f.err && strstr(f.err, "the command is not a single line"),
            "SMTP : expéditeur avec LF, envoi refusé");
    free(f.err);
    ge_ds_free(&f.recu);

    /* CR seul. */
    ok = smtp_envoi("a@b.fr", "c@d.fr>\rQUIT", &f);
    C_CHECK(ok && f.err && strstr(f.err, "the command is not a single line") &&
                (!f.recu.s || !strstr(f.recu.s, "RCPT")),
            "SMTP : destinataire avec CR, envoi refusé sans RCPT");
    free(f.err);
    ge_ds_free(&f.recu);
}

/* Police des titres de la charte (servie à /polices/ par la Station C seulement) : le fichier
 * d'origine, non modifié (crates/charte/polices, 408 496 octets, TrueType), et sa licence OFL. */
static void c_police(void)
{
    const st_ui_file *f = st_ui_find("polices/BricolageGrotesque-variable.ttf");
    C_CHECK(f && f->len == 408496 && f->data[0] == 0 && f->data[1] == 1 && f->data[2] == 0 && f->data[3] == 0,
            "police des titres embarquée, TrueType, taille d'origine");
    const st_ui_file *l = st_ui_find("polices/OFL-BricolageGrotesque.txt");
    C_CHECK(l && l->len > 0 && strstr((const char *)l->data, "SIL OPEN FONT LICENSE Version 1.1"),
            "licence OFL de la police embarquée");
    C_CHECK(!st_ui_find("polices/IBMPlexSans-variable.ttf") && !st_ui_find("BricolageGrotesque-variable.ttf"),
            "aucune autre police");
}

void run_c_compression(void);
void run_c_vigie(void);
void run_c_cnx(void);
void run_c_resolve(void);
void run_c_alertes(void);

void run_c_specific(void)
{
    c_monitor();
    run_c_alertes();
    run_c_vigie();
    c_smtp_une_ligne();
    c_smtp_lent();
    c_smtp_parti();
    c_police();
    run_c_compression();
    run_c_cnx();
    run_c_resolve();
}
