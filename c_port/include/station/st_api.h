/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/api.rs (lot A, tranche 2) : API locale de la Station sur libevent
 * (`evhttp`), mêmes routes, codes, en-têtes et JSON qu'axum. Couches, de l'extérieur vers
 * l'intérieur, comme `api::router` : garde (Host attendu, Origin des écritures), pair local
 * (`LOCAL_PEER`), session (cookie ou HTTP Basic), lecture protégée (`[api] user`), puis la
 * route (405 et `allow` pour une méthode non prévue, 404 JSON sinon).
 *
 * Routes servies par le C : voir la table ROUTES de st_api.c et le README (« Lot A,
 * tranche 2 ») ; les autres routes connues répondent 501 `not_ported` en attendant leur port. */
#ifndef ST_API_H
#define ST_API_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_place.h"

typedef enum { ST_EDITION_STATION = 0, ST_EDITION_MASTER = 1 } st_edition;

typedef struct st_api st_api;
typedef struct st_shared st_shared;

/* `api::router(shared, cfg, config_path)` : la configuration et l'état partagé sont empruntés
 * (gardés par l'appelant tant que l'API vit). nullptr si mémoire épuisée. */
[[nodiscard]] st_api *st_api_new(struct event_base *base, const st_config *cfg, const char *config_path,
                                 st_edition edition, st_shared *shared);
/* Écoute sur `listen` (« hôte:port », IPv4 ou [IPv6]) : 0, ou -1 et err. */
[[nodiscard]] int st_api_listen(st_api *a, const char *listen, ge_ds *err);
/* Page qui n'a pas pu s'ouvrir (échec de st_api_listen) : la diffusion continue, l'adresse demandée est
 * réessayée toutes les dix secondes. Port déjà pris : la page s'ouvre en attendant sur l'un des neuf suivants. `cause` : voir st_secours_page. */
void st_api_listen_secours(st_api *a, const char *listen, const char *cause, bool occupe);
/* Arrêt du programme (propre au C) : la page n'écoute plus et ses connexions sont fermées ; l'API
 * reste utilisable par les tâches qui finissent, jusqu'à st_api_free. */
void st_api_close(st_api *a);
void st_api_free(st_api *a);
/* Une demande de la page est-elle encore retenue par un disque qui ne répond plus ? Attend une seconde, et
 * jusqu'à 20 s un calcul qui avance encore. Vrai : st_api_free attendrait trop, ou sans fin. */
bool st_api_bloquee(const st_api *a);
/* État de la surveillance tenu par l'API (pour l'agent SNMP). */
typedef struct st_mon_state st_mon_state;
const st_mon_state *st_api_monitor(const st_api *a);
/* Point 6 (pilier, agents, diagnostic, sauvegarde) tenu par l'API (st_sd.h, emprunté). */
struct st_sd *st_api_sd(st_api *a);
/* Âge maximal des données des sorties réseau en vigueur (réglage `age_max_s` de vigie.json, propre
 * au C), en millisecondes. */
uint64_t st_api_max_age_ms(const st_api *a);
/* Place des enregistrements (st_place.h) : choix et seuil en vigueur. */
st_place_reglage st_api_place(const st_api *a);
/* `/api/flux/history` et `/api/flux/report` : `fluxhist::history(minutes, points)` et
 * `fluxhist::report(hours)` fournis par l'exécutable (sans eux : 501 not_ported). Objets possédés. */
typedef struct sj sj;
typedef sj *(*st_flux_history_fn)(void *arg, uint64_t minutes, size_t points);
typedef sj *(*st_flux_report_fn)(void *arg, uint64_t hours);
void st_api_set_flux(st_api *a, st_flux_history_fn h, st_flux_report_fn r, void *arg);
/* Journées RINEX en cours. Le rappel renvoie un tableau possédé. */
typedef sj *(*st_recording_days_fn)(void *arg);
void st_api_set_recording_days(st_api *a, st_recording_days_fn fn, void *arg);
/* Détection à chaud (`hotplug::DETECTED`) : path nullptr → `detected()` (tableau), sinon la
 * détection du chemin ou Null. Objet possédé. Sans elle : Null et tableau vide. */
typedef sj *(*st_detected_fn)(void *arg, const char *path);
void st_api_set_detected(st_api *a, st_detected_fn fn, void *arg);

/* Maintenance du récepteur (points 4 et 5) : `InputCtl::find(pipeline, idx)` puis `pause()` /
 * `resume()`, fournis par l'exécutable (moteur des chaînes). Sans eux : entrée introuvable. */
typedef bool (*st_api_input_fn)(void *arg, const char *pipeline, size_t idx);
void st_api_set_inputs(st_api *a, st_api_input_fn pause, st_api_input_fn resume, void *arg);

/* Propre au C (données Vigie) : relance des sources NTRIP en attente (`POST /api/outputs/reconnect`),
 * fournie par l'exécutable (moteur des chaînes) ; rend le nombre de sorties relancées. Sans elle :
 * 501. */
typedef size_t (*st_api_reconnect_fn)(void *arg);
void st_api_set_reconnect(st_api *a, st_api_reconnect_fn fn, void *arg);
/* Propre au C (page Vigie Enregistrements) : renvoi tout de suite des périodes RINEX dont l'envoi a
 * échoué (`POST /api/records/push/retry`), fourni par l'exécutable (moteur des chaînes) ; rend le
 * nombre de sorties RINEX relancées. Sans lui : 501. */
void st_api_set_push_retry(st_api *a, st_api_reconnect_fn fn, void *arg);

/* Propre au C : enregistrement (RINEX ou RTCM brut) arrêté ou repris dans la configuration en service et le
 * moteur des chaînes, sans relancer la Station. station.toml est déjà écrit. Sans lui, ou faux : la Station
 * est relancée comme pour tout réglage. */
typedef bool (*st_api_recording_fn)(void *arg, const char *pipeline, size_t idx, bool enabled);
void st_api_set_recording(st_api *a, st_api_recording_fn fn, void *arg);

/* Vigie, groupe « état » (propre au C, `GET /api/vigie/rovers`) : rovers servis par les casters
 * locaux, fournis par l'exécutable (st_chaines_rovers). Sans elle : aucun rover connu. */
struct st_chaines_rover; /* station/st_chaines.h */
typedef size_t (*st_api_rovers_fn)(void *arg, void (*fn)(void *fnarg, const struct st_chaines_rover *r), void *fnarg);
void st_api_set_rovers(st_api *a, st_api_rovers_fn fn, void *arg);

/* Requête en attente d'une réponse différée. */
typedef struct st_later st_later;

/* `lifecycle::exit(code, cause)` demandé par une route (2 s après la réponse) : rappel du
 * programme, qui arrête la boucle et sort avec ce code. */
typedef void (*st_api_exit_fn)(void *arg, int code, const char *cause);
void st_api_set_exit(st_api *a, st_api_exit_fn fn, void *arg);

/* Réponse HTTP construite par une route (exposée pour les essais). */
typedef struct {
    char *name, *value;
} st_hdr;

typedef struct {
    int status;
    st_hdr *h;
    size_t nh;
    ge_ds body;
    size_t web_head_size; /* HEAD statique : longueur de GET sans matérialiser son corps */
    /* Corps lu dans un fichier ouvert (téléchargement, st_api_records.inc) : descripteur + 1 (0 : aucun), longueur. */
    int fd_plus1;
    uint64_t fd_len;
    /* Réponse différée (points 4 et 5) : la route pose `later` ; le serveur l'appelle avec la
     * requête en attente, que l'opération de fond termine par st_later_reply. */
    void (*later)(st_later *l, void *arg);
    void *later_arg;
    /* Libère `later_arg` si la réponse est abandonnée sans que `later` soit appelée
     * (st_resp_free) ; le serveur remet `later` à nullptr avant de la libérer. */
    void (*later_free)(void *arg);
    bool visiteur; /* demande sans session : les adresses privées s'effacent aussi d'une réponse faite plus tard */
    /* Réponse différée (appel au hub en cours) : envoyée plus tard par la couche HTTP. */
    struct st_later *deferred;
} st_resp;

/* Ce que dit l'adresse d'un visiteur. L'accès local libre n'est donné qu'à un appareil du réseau de la
 * Station, vu directement. */
typedef enum {
    ST_PASSAGE_DIRECT,   /* appareil du réseau d'une interface de la machine, ou réseau déclaré */
    ST_PASSAGE_PARTAGE,  /* adresse de la machine ou de son routeur : d'autres visiteurs peuvent la prendre.
                          * Libre tant qu'aucun mot de passe n'est choisi, connexion demandée ensuite. */
    ST_PASSAGE_INCERTAIN /* autre réseau, conteneur : jamais traité comme local */
} st_passage;

typedef struct {
    const char *method; /* « GET », « POST »… */
    const char *path;   /* chemin brut (non décodé), sans la requête */
    const char *query;  /* nullptr si absente */
    const char *body;
    size_t body_n;
    const char *peer_ip; /* adresse du pair, texte */
    /* En-têtes : fonction de lecture fournie par la couche HTTP (nullptr si absent). */
    const char *(*header)(const void *ctx, const char *name);
    const void *hctx;
    bool tunnel; /* interface locale de la connexion, jamais fournie par un en-tête */
    st_passage passage; /* calculé sur la connexion (st_cnx_passage) */
} st_req;



/* Envoie la réponse (si la connexion vit encore) ; libère out et l. */
void st_later_reply(st_later *l, st_resp *out);
st_api *st_later_api(const st_later *l);
/* Rappel quand le client coupe la connexion avant la réponse (comme axum, qui lâche alors le futur
 * du gestionnaire) ; le rappel doit encore appeler st_later_reply (rien n'est envoyé). */
void st_later_on_gone(st_later *l, void (*fn)(void *arg), void *arg);

/* Traite une requête jusqu'à la réponse (sans réseau) : sert au serveur et aux essais. */
void st_api_handle(st_api *a, const st_req *r, st_resp *out);
void st_resp_free(st_resp *r);
const char *st_http_reason(int status);

#endif
