/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de crates/ntrip (`Client::connect`, `Client::read`, `Source::connect`, `Source::send`) et
 * des connexions TCP de la Station (lot A, tranche 2, moteur des chaînes), sur libevent 2.1 et
 * OpenSSL :
 *   - connexion à « hôte:port » comme `TcpStream::connect` de tokio (adresse littérale, sinon
 *     résolution hors de la boucle ; chaque adresse essayée, dernière erreur rendue), délai 10 s
 *     pour le nom puis 10 s partagées entre ses adresses (écart voulu, voir st_resolve.h) ;
 *   - NTRIP : contrôle des champs recopiés, requête v1/v2 à l'octet près, en-tête lu ligne à ligne
 *     (8 Kio par ligne, 15 s), `ICY 200`, `SOURCETABLE 200`, `ERROR - …`, statuts, corps par blocs
 *     (`Transfer-Encoding: chunked`), textes d'erreur de `NtripError`. */
#ifndef ST_NTRIP_H
#define ST_NTRIP_H

#include <stddef.h>
#include <stdint.h>

#include <event2/bufferevent.h>
#include <event2/event.h>

#include "station/st_backoff.h"
#include "../../engine/src/ge_text.h"

/* ---- Connexion TCP ------------------------------------------------------------------------- */
/* bev nullptr : échec, err = texte de `std::io::Error` (ou de la résolution, serveur de noms muet
 * compris), nullptr si la dernière adresse n'a pas répondu à temps. */
typedef void (*st_tcp_cb)(void *arg, struct bufferevent *bev, const char *err);
typedef struct st_tcp_try st_tcp_try;
/* `TcpStream::connect(addr)` (addr « hôte:port »), délais compris. */
[[nodiscard]] st_tcp_try *st_tcp_connect(struct event_base *base, const char *addr, st_tcp_cb cb, void *arg);
/* Abandon (aucun rappel ensuite). */
void st_tcp_cancel(st_tcp_try *t);
/* `std::io::Error` d'un code errno : « texte (os error N) ». */
void st_io_text(ge_ds *d, int e);

/* ---- NTRIP --------------------------------------------------------------------------------- */
typedef struct {
    const char *host;
    uint16_t port;
    const char *user, *password; /* nullptr : None */
    const char *agent;           /* nullptr : « NTRIP RtkcHub/<ST_VERSION> » */
    bool tls;
    const uint8_t *ca_pem; /* AC privée (PEM), nullptr : aucune */
    size_t ca_len;
} st_ntrip_ep;

typedef enum { ST_NTRIP_CLIENT_V1, ST_NTRIP_CLIENT_V2, ST_NTRIP_SOURCE_V1, ST_NTRIP_SOURCE_V2 } st_ntrip_mode;

typedef struct {
    st_ntrip_error kind; /* pour `backoff::classify` */
    ge_ds text;          /* Display de NtripError */
    ge_ds detail;        /* BadResponse : texte intérieur */
} st_ntrip_err;
void st_ntrip_err_free(st_ntrip_err *e);

typedef struct st_ntrip_conn st_ntrip_conn;
/* c nullptr : échec (e). Sinon la connexion est prise par l'appelant (st_ntrip_conn_free). */
typedef void (*st_ntrip_cb)(void *arg, st_ntrip_conn *c, st_ntrip_err *e);
typedef struct st_ntrip_open st_ntrip_open;
[[nodiscard]] st_ntrip_open *st_ntrip_connect(struct event_base *base, const st_ntrip_ep *ep, const char *mountpoint,
                                              st_ntrip_mode mode, st_ntrip_cb cb, void *arg);
void st_ntrip_open_cancel(st_ntrip_open *o);

struct bufferevent *st_ntrip_conn_bev(st_ntrip_conn *c);
/* `Client::read` sur ce qui est déjà reçu : 1 (données dans buf, *got), 0 (attendre),
 * -1 (fin de flux), -2 (erreur e). */
int st_ntrip_conn_read(st_ntrip_conn *c, uint8_t *buf, size_t cap, size_t *got, st_ntrip_err *e);
/* `Source::send` : octets mis en file (bloc « chunked » en v2). Faux si mémoire épuisée. */
[[nodiscard]] bool st_ntrip_conn_send(st_ntrip_conn *c, const uint8_t *p, size_t n);
void st_ntrip_conn_free(st_ntrip_conn *c);
/* Rappels : `fn` à chaque lecture ou événement (fin, erreur), `wfn` quand la file d'envoi est
 * vide. Une source ne lit plus rien après l'en-tête (le Rust garde le lecteur sans le lire). */
void st_ntrip_conn_watch(st_ntrip_conn *c, void (*fn)(void *), void (*wfn)(void *), void *arg);
/* Fin ou erreur vue (errno dans *err, 0 pour une fin). */
bool st_ntrip_conn_failed(const st_ntrip_conn *c, int *err);

/* `check_field` : faux si un caractère de contrôle est présent. */
bool st_ntrip_field_ok(const char *v);

#endif
