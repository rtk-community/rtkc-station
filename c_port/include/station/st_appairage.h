/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de crates/pairing-protocol (`code`, `parse_pub`, `verify_request`) et des parties sans
 * réseau de station-core/src/pairing.rs (message signé d'une requête de session, `decision`,
 * lecture de la réponse du hub de `poll_meta`, `explain`, `proposed_mountpoint`,
 * `request_extra`, `paired_change`, `config_fingerprint`) et de enrollment.rs (invitation, reçu
 * `claimed`). Lot A, tranche 2 (appairage). Signatures ed25519 par OpenSSL (clé tirée d'une
 * graine de 32 octets, comme `Ed25519KeyPair` de ring), SHA-256 par OpenSSL. */
#ifndef ST_APPAIRAGE_H
#define ST_APPAIRAGE_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_config.h"
#include "station/st_json.h"

/* ---- pairing-protocol --------------------------------------------------------------------- */
/* `code(ca_fp, station_pub, station_nonce, hub_nonce)` : vrai et « XXXX-XXXX », faux et *err. */
[[nodiscard]] bool st_pair_code(const char *fp, size_t fpn, const char *pub, size_t pn, const char *sn, size_t snn,
                                const char *hn, size_t hnn, char out[10], const char **err);
/* `parse_pub(s)` : vrai et les 32 octets de la clé. */
[[nodiscard]] bool st_pair_parse_pub(const char *s, size_t n, uint8_t out[32]);
/* `verify_request(pubkey, method, path, body, headers, now)` : nullptr si accepté, sinon le
 * texte du refus. tv/sv : valeurs des en-têtes X-Pairing-Time et X-Pairing-Signature (nullptr :
 * absent). */
const char *st_pair_verify(const uint8_t *pk, size_t pkn, const char *method, const char *path, const void *body,
                           size_t bn, const char *tv, size_t tvn, const char *sv, size_t svn, int64_t now);

/* ---- Clé de session et message signé ------------------------------------------------------- */
typedef struct {
    uint8_t seed[32]; /* effacée par st_pair_key_clear */
} st_pair_key;
/* Nouvelle clé (aléa d'OpenSSL) ; faux si l'aléa manque. */
[[nodiscard]] bool st_pair_key_generate(st_pair_key *k);
void st_pair_key_clear(st_pair_key *k);
/* « ed25519:<base64 de la clé publique> ». */
[[nodiscard]] bool st_pair_key_public(const st_pair_key *k, ge_ds *out);
/* Message « rtkc-pairing-v1 {method} {path} {t} {sha256 hex du corps} » et sa signature
 * en base64 (en-têtes X-Pairing-Time et X-Pairing-Signature). */
[[nodiscard]] bool st_pair_sign(const st_pair_key *k, const char *method, const char *path, int64_t t,
                                const void *body, size_t bn, ge_ds *msg, ge_ds *sig);

/* ---- Session : réponse du hub --------------------------------------------------------------- */
/* `Session::decision(v)`. */
[[nodiscard]] sj *st_pair_decision(const sj *v);

typedef struct {
    char *pipeline; /* nullptr : aucun */
    char *mountpoint, *token;
    char *source_user, *source_password; /* nullptr : aucune source */
} st_pair_base;

typedef struct {
    char *url, *mountpoint, *token, *ca_pem, *update_signing_key;
    st_pair_base *bases;
    size_t n_bases;
    uint16_t caster_port;
} st_pair_binding;
void st_pair_binding_free(st_pair_binding *b);

/* Lecture de la réponse de `GET …/pairing/{id}` (fin de `poll_meta`) : 0 et l'état, la décision
 * et, pour « accepted », la liaison (*has_binding) ; -1 et *err ; -2 mémoire. */
[[nodiscard]] int st_pair_poll_reply(const sj *v, const char *code, const char *ca, const char *origin, char **state,
                                     sj **meta, bool *has_binding, st_pair_binding *b, const char **err);
/* `check_token`, `check_mountpoint`. */
bool st_pair_token_ok(const char *t, size_t n);
bool st_pair_mountpoint_ok(const char *m, size_t n);

/* `explain(e)` sur le texte `{e:#}` : code, message et réessayable. */
void st_pair_explain(const char *all, const char **code, ge_ds *msg, bool *retry);

/* ---- Configuration -------------------------------------------------------------------------- */
void st_pair_proposed_mountpoint(ge_ds *d, const st_pipeline *p);
[[nodiscard]] sj *st_pair_request_extra(const st_config *cfg, char *const *ids, size_t n);
/* `config_fingerprint(cfg)` : SHA-256 (hexadécimal) de `serde_json::to_vec(cfg)`. */
[[nodiscard]] bool st_config_fingerprint(const st_config *cfg, char out[65]);

typedef struct {
    char *pipeline, *host;
    uint16_t port;
    char *mountpoint, *user, *password;
} st_hub_caster;

/* `Change::HubPaired`. */
typedef struct {
    char *pipeline, *url, *token, *ca_pem, *signing_key;
    bool replace, local_identity;
    bool *refused; /* facultatif : réglages refusés, une nouvelle tentative ne changerait rien */
    char *expected_config;
    char **more_id, **more_token;
    size_t n_more;
    st_hub_caster *casters;
    size_t n_casters;
} st_hub_paired;
void st_hub_paired_free(st_hub_paired *p);

/* `paired_change(cfg, edition, pipelines, replace, expected_config, b)` : 1 et *out, 0 (None),
 * -2 mémoire. */
[[nodiscard]] int st_pair_paired_change(const st_config *cfg, st_mode edition_mode, char *const *pipelines, size_t np,
                                        bool replace, const char *expected, const st_pair_binding *b,
                                        st_hub_paired *out);
/* Liaison durable. Reprendre une sortie du même récepteur ne consomme aucune place. */
[[nodiscard]] int st_pair_paired_local(const st_config *cfg, st_mode edition_mode, char *const *pipelines, size_t np,
                                       bool replace, const char *expected, const st_pair_binding *b,
                                       st_hub_paired *out);

/* ---- enrollment.rs ----------------------------------------------------------------------- */
typedef struct {
    char *id, *station_id, *pipeline, *mountpoint, *url, *ca_pem, *secret;
} st_invitation;
/* `serde_json::from_str::<Invitation>` (champs inconnus refusés) : 0, 1 (refusé), -2 mémoire. */
[[nodiscard]] int st_invitation_parse(const char *text, size_t n, st_invitation *out);
void st_invitation_free(st_invitation *i);
bool st_enroll_identifier(const char *s);
/* Empreinte `digest(update::canonical(to_value(invitation)))`. */
[[nodiscard]] bool st_invitation_hash(const st_invitation *i, char out[65]);
/* Contrôles du reçu `claimed` : nullptr et *binding (copie de `hub`), ou le texte du refus. */
const char *st_enroll_claim_check(const sj *r, const st_invitation *i, sj **binding);

/* Le contrat 20 admet aussi les points et envoie toujours la liste des récepteurs.
 * Les fonctions historiques restent les points de comparaison avec la référence Rust. */
int st_pair_read_reply(bool durable, const sj *v, const char *code, const char *ca, const char *origin,
                       char **state, sj **meta, bool *bound, st_pair_binding *b, const char **err);
sj *st_pair_proposals(const st_config *cfg, char *const *ids, size_t n, bool durable);

/* ---- Partie réseau (st_session.c, boucle libevent) ---------------------------------------- */
struct event_base;
#define ST_PAIR_DEFAULT_PORT 8443
/* Nom montré pour un hub trouvé : `name` de son annonce (/.well-known/rtkc-hub), 120 caractères
 * au plus ; quand l'annonce n'en a pas (ou n'est pas un objet), « RTKC Hub » pour le programme unique,
 * « Hub de RTK Community » (texte du Rust) pour les éditions. Alloué, nullptr si la mémoire manque. */
[[nodiscard]] char *st_pair_hub_name(const sj *ann);
/* Une seule opération à la fois sur la boucle. Le rappel peut libérer la session.
 * L'AC reçue doit être enregistrée avant ST_REVEAL. Le JSON est emprunté. */
typedef enum { ST_OPEN, ST_REVEAL, ST_POLL, ST_CONFIRM, ST_WITHDRAW } st_pair_op;
typedef enum { ST_PAIR_OK, ST_PAIR_CLOCK, ST_PAIR_LATER, ST_PAIR_REOPEN, ST_PAIR_READ, ST_PAIR_CA, ST_PAIR_STOP } st_pair_result;
/* Heure synchronisée, ou plausible après cinq minutes d’attente. */
bool st_pair_clock_ok(void);
typedef void (*st_pair_cb)(void *arg, st_pair_result result, const sj *body, const char *why);
typedef struct {
    struct event_base *base;
    char *origin, *host, *ca, *opening;
    char id[65], code[10], announced[65];
    st_pair_key key;
    uint8_t nonce[16];
    bool verified, legacy, closing;
    int64_t expires, reveal_before;
    const char *problem;
    uint64_t retry;
    unsigned wait_s; /* délai d’un retrait, 0 pour cinq secondes */
    void *tls;
    st_pair_op op;
    st_pair_cb cb;
    void *arg;
} st_pair_session;

bool st_pair_address(const char *input, ge_ds *url);
bool st_pair_init(st_pair_session *s, struct event_base *base, const char *dir, const char *url,
                  const char *ca, bool verified, bool create);
void st_pair_clear(st_pair_session *s);
void st_pair_open(st_pair_session *s, const char *name, const sj *extra, st_pair_cb cb, void *arg);
void st_pair_request(st_pair_session *s, st_pair_op op, st_pair_cb cb, void *arg);
void st_pair_remember(const char *base, const char *url);

/* ---- webrelay.rs (st_webrelay.c) --------------------------------------------------------- */
struct sockaddr_in;
/* `check_target(t)` : vrai et l'adresse, faux et le texte du refus. */
bool st_webrelay_check_target(const char *t, struct sockaddr_in *out, ge_ds *err);
/* `status()` (objet possédé), `close()`. */
[[nodiscard]] sj *st_webrelay_status(void);
void st_webrelay_close(void);
/* `open(target, client, minutes)` : état (possédé) ou err. */
typedef void (*st_webrelay_cb)(void *arg, sj *status, const char *err);
void st_webrelay_open(struct event_base *base, const char *target, const char *client, uint64_t minutes,
                      st_webrelay_cb cb, void *arg);

/* `Uuid::new_v4().to_string()` (aléa d'OpenSSL). */
void st_uuid_v4(char out[37]);

/* SHA-256 en hexadécimal (out : 65 octets). */
void st_sha256_hex(const void *p, size_t n, char out[65]);

#endif
