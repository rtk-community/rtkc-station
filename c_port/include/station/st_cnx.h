/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Connexions de la page web et de l'assistant (serveur evhttp) : tout ce qui se décide avant qu'une
 * requête soit lue en entier.
 *
 * - Corps : petite limite pour toutes les routes. Une connexion reçoit une limite plus grande pour une
 *   seule requête, quand ses en-têtes sont là et que l'appelant l'admet (route d'envoi de fichier et
 *   droit vérifié). Un seul envoi de cette taille à la fois. Un en-tête illisible garde la petite limite.
 * - En-têtes : ST_CNX_ENTETES_MAX au plus.
 * - Tampon d'entrée : ce qui arrive en avance (pendant une réponse, ou au-delà du corps admis) est gardé
 *   jusqu'à ST_CNX_AVANCE ; au-delà, la connexion est fermée.
 * - « Expect: 100-continue » : un corps annoncé au-delà de la limite reçoit 413 tout de suite.
 * - Nombre : ST_CNX_MAX connexions en tout, ST_CNX_MAX_ADRESSE par adresse, et en IPv6 ST_CNX_MAX_RESEAU
 *   par réseau /64 (un appareil peut y prendre autant d'adresses qu'il veut). La machine elle-même (un
 *   relais local y passe pour tous ses visiteurs) n'a que la limite totale.
 * - Échec d'accept (plus de descripteur) : écoute suspendue ST_CNX_PAUSE_MS, au lieu de tourner à vide.
 * - Silence : une connexion qui n'envoie rien quand on attend d'elle une requête, ou ne lit plus sa
 *   réponse, est fermée après ST_CNX_SILENCE_MS. Une réponse encore en préparation n'est pas concernée.
 * - Fermeture : un rappel par connexion, à la place de celui d'evhttp, dont ce module se sert.
 *
 * Écart voulu avec la Station Rust : elle garde 2 Mio pour les routes ordinaires, n'a de limite ni de
 * connexions ni de silence, et répond 401 (non 413) à un gros envoi sans session, une fois le corps reçu. */
#ifndef RTKC_ST_CNX_H
#define RTKC_ST_CNX_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_api.h"

struct event_base;
struct evhttp;
struct evhttp_bound_socket;
struct evhttp_connection;
struct evhttp_request;

#define ST_CNX_CORPS_MAX ((size_t)257 << 10) /* 256 Kio de réglages importés, et un peu de marge */
#define ST_CNX_ENTETES_MAX ((size_t)32 << 10)
#define ST_CNX_MAX 128u
#define ST_CNX_MAX_ADRESSE 32u
#define ST_CNX_MAX_RESEAU 96u /* le reste sert aux autres réseaux, à IPv4 et à la machine */
#define ST_CNX_AVANCE ((size_t)128 << 10)
#define ST_CNX_PAUSE_MS 500
#define ST_CNX_SILENCE_MS 75000u

typedef struct st_cnxs st_cnxs;

/* Limite de corps d'une requête dont seuls les en-têtes sont lus (r->body vide, r->peer_ip rempli).
 * Appelée seulement pour un corps annoncé au-delà de ST_CNX_CORPS_MAX, ou de longueur non annoncée. */
typedef size_t (*st_cnx_limite_fn)(void *arg, const st_req *r);

/* À appeler avant l'écoute ; limite : nullptr, petite limite partout ; silence_ms : ST_CNX_SILENCE_MS
 * (autre valeur : essais). nullptr si mémoire épuisée. */
[[nodiscard]] st_cnxs *st_cnxs_new(struct event_base *base, struct evhttp *http, uint32_t silence_ms,
                                   st_cnx_limite_fn limite, void *arg);
void st_cnxs_ecoute(st_cnxs *g, struct evhttp_bound_socket *s);
/* Après evhttp_free. */
void st_cnxs_free(st_cnxs *g);

/* Requête lue en entier, à appeler au début de son traitement : la suivante repart de la petite limite.
 * Prend evhttp_request_set_on_complete_cb. */
void st_cnx_requete(struct evhttp_request *req);
/* Rappel à la fermeture de la connexion (un seul ; fn nullptr : retiré). */
void st_cnx_fermeture(struct evhttp_connection *con, void (*fn)(struct evhttp_connection *con, void *arg), void *arg);
/* Même rappel, une fois : réponse envoyée en entier, ou connexion fermée avant. */
void st_cnx_fin(struct evhttp_connection *con, void (*fn)(struct evhttp_connection *con, void *arg), void *arg);

/* Limite de corps pour des en-têtes bruts (n octets, ligne vide comprise, modifiés sur place) ; à part
 * pour les essais. Jamais sous ST_CNX_CORPS_MAX. *refus : le corps annoncé la dépasse et le client attend
 * un accord pour l'envoyer. */
size_t st_cnx_corps_de(char *tete, size_t n, const char *ip, st_cnx_limite_fn limite, void *arg, bool *refus);
/* Rappel du service, aussi utilisé pour les essais sans corps ni connexion. */
size_t st_api_corps_admis(void *api, const st_req *r);
bool st_cnx_sur_tunnel(const struct evhttp_connection *con);
/* Provenance de la connexion d'après les interfaces et les routes de la machine (st_api.h). */
st_passage st_cnx_passage(const struct evhttp_connection *con);
/* `STATION_LOCAL_NETWORKS` : autres réseaux privés à traiter comme le réseau local (« 192.168.2.0/24 »,
 * séparés par des virgules). Remplace la liste ; rend le nombre de réseaux retenus. */
/* Adresses de la Station sur ses réseaux, IPv4 d'abord, sans boucle locale, tunnel ni réseau interne de
 * conteneurs ; aucune en conteneur. Rend leur nombre (max au plus). */
#define ST_CNX_IP_MAX 46
size_t st_cnx_adresses(char (*ip)[ST_CNX_IP_MAX], size_t max);
#define ST_CNX_RESEAUX_MAX 16
size_t st_cnx_reseaux(const char *texte);
bool st_cnx_declare(const uint8_t a[16]); /* a : IPv6, ou IPv4 en ::ffff:a.b.c.d */
/* Une connexion de plus venant de a est-elle de trop, avec les n de l déjà ouvertes (adresses IPv6, IPv4 en
 * ::ffff:a.b.c.d) ? À part pour les essais. */
bool st_cnx_trop(const uint8_t (*l)[16], size_t n, const uint8_t a[16]);

/* Adresse du pair en texte (« 0.0.0.0 » si inconnue). */
void st_cnx_ip(struct evhttp_connection *con, char ip[ST_CNX_IP_MAX]);
const char *st_cnx_entete(const void *evkeyvalq, const char *name);

#endif
