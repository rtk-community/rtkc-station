/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Clients réseau des alertes (lot A, tranche 2), sur libevent 2.1 et OpenSSL :
 *   - POST HTTP/1.1 comme reqwest 0.12.28 (hyper 1, rustls) le fait pour `notify::send` :
 *     mêmes octets de requête (ligne, en-têtes et leur ordre, corps), délai de connexion 10 s,
 *     délai total 20 s, sans redirection ni réutilisation de connexion ; réponse lue comme hyper
 *     (ligne d'état, en-têtes, longueur, morceaux, fin de connexion) ; erreurs au texte de reqwest
 *     (« error sending request for url (…): client error (Connect): tcp connect error: … ») ;
 *   - client SMTP comme lettre 0.11.23 (`AsyncSmtpTransport<Tokio1Executor>`, sans réserve de
 *     connexions) : TLS d'emblée, STARTTLS exigé ou relais local en clair, EHLO [127.0.0.1],
 *     AUTH PLAIN puis LOGIN, MAIL/RCPT/DATA, QUIT, et les textes d'erreur de lettre.
 * Les certificats sont vérifiés par OpenSSL (magasin du système, nom ou adresse du serveur). */
#ifndef ST_NETC_H
#define ST_NETC_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_mail.h"
#include "../../engine/src/ge_text.h"

typedef struct {
    const char *name, *value;
} st_kv;

typedef enum {
    ST_HTTP_OK = 0,   /* réponse 2xx */
    ST_HTTP_STATUS,   /* autre statut : status, body (début), body_ok */
    ST_HTTP_BUILDER,  /* erreur de construction (URL, en-tête) : chain */
    ST_HTTP_REQUEST,  /* erreur d'envoi : url, chain */
} st_http_kind;

typedef struct {
    st_http_kind kind;
    char *url;     /* `Url::as_str()` */
    ge_ds chain;   /* sources de l'erreur, jointes par « : » */
    int status;
    ge_ds body;    /* corps : 1 024 premiers octets (limit 0), ou entier */
    bool body_ok;  /* corps lu jusqu'au bout */
    bool timed_out;
    bool too_large; /* corps au-delà de la borne (limit) */
    bool has_content_length;
    uint64_t content_length;
    bool has_retry_after, retry_after_bad;
    uint64_t retry_after;   /* en-tête Retry-After (secondes) */
    char *content_range;    /* en-tête Content-Range, ou nullptr */
    char *location;         /* en-tête Location (redirection), ou nullptr */
    char *last_modified;    /* en-tête Last-Modified, ou nullptr */
    char *content_type;     /* en-tête Content-Type, ou nullptr */
    char *retry_after_texte; /* Retry-After qui n'est pas un nombre de secondes (une date), ou nullptr */
    bool partie;            /* requête écrite sur la liaison : le serveur a pu la prendre, même sans réponse */
    int cert;               /* refus du certificat : 0 aucun, 1 autorité inconnue, 2 nom, 3 expiré,
                             * 4 pas encore valable, 5 autre */
    uint8_t *peer_der;      /* HTTPS : certificat du serveur (DER), ou nullptr */
    size_t peer_der_n;
} st_http_result;

typedef struct {
    const char *method;   /* « GET », « POST », « PUT » */
    const char *url;
    const st_kv *h;       /* en-têtes, dans l'ordre (avant user-agent, host, content-length) */
    size_t nh;
    bool accept_any;      /* en-tête « accept » à « tout » (défaut de reqwest) */
    bool has_body;
    const char *body;
    size_t n;
    unsigned idle_s;      /* absence de progression du corps, 0 sans limite */
    unsigned timeout_s;   /* délai total (0 : 20 s) */
    void *tls_ctx;        /* racines données (st_netc_ca_new), nullptr : magasin du système */
    size_t limit;         /* 0 : début du corps des réponses refusées ; sinon corps entier, borné */
    bool (*sink)(void *,const uint8_t *,size_t); /* corps 200 vers le fichier de données */
    void *sink_arg;
    bool no_user_agent;   /* aucun en-tête user-agent (client reqwest sans `user_agent`) */
    unsigned debit_max;   /* octets reçus par seconde au plus, TLS compris ; 0 : sans limite */
    void **appel;         /* facultatif : reçoit la poignée de st_http_annuler, remise à nullptr avant le rappel ;
                           * doit durer autant que l'appel */
} st_http_req;

typedef void (*st_http_cb)(void *ctx, st_http_result *r);

/* POST `url` avec les en-têtes h (dans l'ordre, avant accept, user-agent, host et
 * content-length) et le corps. Rend faux si mémoire épuisée (cb jamais appelé) ; sinon cb est
 * appelé une fois, plus tard, depuis la boucle. */
[[nodiscard]] bool st_http_post(struct event_base *base, const char *url, const st_kv *h, size_t nh, const char *body,
                                size_t n, st_http_cb cb, void *ctx);
void st_http_result_free(st_http_result *r);
/* Requête générale (POST des alertes, appels au hub). Mêmes règles que st_http_post. */
[[nodiscard]] bool st_http_request(struct event_base *base, const st_http_req *rq, st_http_cb cb, void *ctx);
/* Abandonne un seul appel (poignée de `appel`, nullptr admis) : la liaison est fermée, aucun rappel ne
 * suivra. Jamais depuis `sink`. */
void st_http_annuler(void *appel);
/* Contexte TLS aux seules racines du PEM donné (`add_root_certificate`,
 * `tls_built_in_root_certs(false)`) ; *ncerts certificats lus. */
[[nodiscard]] void *st_netc_ca_new(const char *pem, size_t n, size_t *ncerts);
void st_netc_ca_free(void *ctx);
/* Contexte TLS sans vérification du certificat (`danger_accept_invalid_certs`) : lecture d'une
 * annonce publique, ou première requête d'appairage dont le certificat est vérifié ensuite contre
 * l'AC reçue (`peer_der`). À libérer par st_netc_ca_free. */
[[nodiscard]] void *st_netc_insecure_new(void);
/* « error sending request for url (…): chaîne » / « builder error: chaîne » (`{:#}` de reqwest). */
void st_http_error_text(ge_ds *d, const st_http_result *r, bool with_chain);
/* Corps d'une réponse refusée : `text()` (UTF-8 avec remplacement), 160 caractères, `trim`. */
void st_http_body_excerpt(ge_ds *d, const st_http_result *r);

typedef enum { ST_SMTP_TLS_WRAPPER = 0, ST_SMTP_TLS_REQUIRED = 1, ST_SMTP_TLS_NONE = 2 } st_smtp_mode;

/* Fin d'un envoi SMTP : err nullptr si accepté ; sinon le texte (`Display` de l'erreur de
 * lettre). `panic` : lettre aurait paniqué (la tâche d'envoi s'arrête) ; plus aucun cas depuis
 * lettre 0.11.24, qui passe une ligne d'extension faite d'espaces. `parti` : le message est parti en
 * entier et le serveur n'y a pas répondu (il a pu le prendre). */
typedef void (*st_smtp_cb)(void *ctx, const char *err, bool panic, bool parti);

/* `transport.send(msg)` : user nullptr sans authentification. Faux si mémoire épuisée. */
[[nodiscard]] bool st_smtp_send(struct event_base *base, st_smtp_mode mode, const char *host, uint16_t port,
                                const char *user, const char *pass, const st_mail_msg *msg, st_smtp_cb cb, void *ctx);
/* Essais seulement : durée totale d'un envoi (60 s en service, 0 la rétablit). Audit ST-12. */
void st_smtp_total_essai(unsigned secondes);

/* Lecture d'une réponse reçue en entier avant la fin de la connexion (essais, fuzz) : 0 lue
 * (OK ou STATUS), 1 erreur (REQUEST, chain), -1 mémoire. *out à libérer (st_http_result_free). */
[[nodiscard]] int st_http_parse_response(const uint8_t *p, size_t n, st_http_result *out);

/* Arrêt : chaque appel en cours est abandonné (son rappel reçoit l'erreur « abandon »). */
void st_netc_abort_all(void);
/* Libère le contexte TLS partagé (fin du programme). */
void st_netc_cleanup(void);

#endif
