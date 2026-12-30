/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/uiauth.rs (mot de passe de la station, PBKDF2-HMAC-SHA256 par
 * OpenSSL) et de station-core/src/actionsession.rs (sessions de connexion gardées dans
 * secrets/sessions.json, cookie) ; base64 0.22 (STANDARD canonique, URL_SAFE_NO_PAD) au
 * besoin de ces deux modules. Lot A, tranche 2.
 *
 * Instants : u64 en nanosecondes d'une horloge monotone (`Instant`). Les secrets (mots de
 * passe, jetons, empreintes intermédiaires) sont effacés par OPENSSL_cleanse. */
#ifndef ST_UIAUTH_H
#define ST_UIAUTH_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_json.h"

/* ---- base64 0.22 ------------------------------------------------------------------------- */
/* `STANDARD.encode` (url_nopad faux) ou `URL_SAFE_NO_PAD.encode`. */
void st_b64_encode(ge_ds *d, const void *p, size_t n, bool url_nopad);
/* `STANDARD.decode` (padding canonique, bits de fin nuls) : 0 et les octets (possédés), ou -1
 * et err (texte `Display` de DecodeError). */
int st_b64_decode(const char *s, size_t n, uint8_t **out, size_t *nout, ge_ds *err);

/* ---- uiauth.rs --------------------------------------------------------------------------- */
#define ST_UI_SECRET_FILE "secrets/ui-password"
#define ST_UI_ITERATIONS 100000u
#define ST_UI_LOCK_AFTER 10u
#define ST_UI_LOCK_S 60u

/* `hash_password` : vrai et la ligne, ou faux et err. */
[[nodiscard]] bool st_hash_password(const char *pw, size_t pn, ge_ds *line, ge_ds *err);
/* `verify_hash(stored, password)` : 1 (vrai), 0 (faux), -1 et err (`{:#}`). */
int st_verify_hash(const char *stored, size_t sn, const char *pw, size_t pn, ge_ds *err);
/* `parse_basic(header)` : vrai et (utilisateur, mot de passe) possédés. */
[[nodiscard]] bool st_parse_basic(const char *h, size_t n, char **user, size_t *un, char **pass, size_t *pn);

typedef enum { ST_VERDICT_OK = 0, ST_VERDICT_REFUSED = 1, ST_VERDICT_LOCKED = 2 } st_verdict;

typedef struct st_login st_login;
/* `Login::new(file, stored, read_protected)` (stored nullptr : à créer). */
[[nodiscard]] st_login *st_login_new(const char *file, const char *stored, bool read_protected);
/* `Login::from_config(api, base)` : password_file nullptr pour le chemin par défaut. */
[[nodiscard]] st_login *st_login_from_config(const char *password_file, bool has_user, const char *base);
void st_login_free(st_login *l);
bool st_login_configured(const st_login *l);
bool st_login_read_protected(const st_login *l);
/* Ligne en service (nullptr si aucun mot de passe). */
const char *st_login_line(const st_login *l);
/* Le mot de passe en service est-il celui d'origine (« admin ») ? Connu de tous : reconnu depuis le
 * réseau local seulement (st_api.c). Relu au chargement et à chaque changement, rien sur le disque. */
bool st_login_origine(const st_login *l);
/* Station neuve seulement (assistant, st_api_setup.inc) : écrit l'empreinte du mot de passe d'origine,
 * sans jamais remplacer un fichier. Seul endroit du programme qui l'écrit. Faux et err sinon. */
[[nodiscard]] bool st_login_poser_origine(st_login *l, ge_ds *err);
/* `create` / `change` : vrai et la ligne, ou faux et err (`{:#}`). */
[[nodiscard]] bool st_login_create(st_login *l, const char *pw, size_t pn, ge_ds *line, ge_ds *err);
[[nodiscard]] bool st_login_change(st_login *l, const char *pw, size_t pn, ge_ds *line, ge_ds *err);
/* Accès local, propre au C : `acces-local.json`, à côté de station.toml, dit si le mot de passe est aussi
 * demandé depuis le réseau local. Les versions sans ce fichier le demandaient toujours : un mot de passe
 * choisi sans lui reste demandé en local (st_api.c). Le premier mot de passe choisi avec cette version
 * écrit donc que l'accès local reste libre, sans remplacer un choix enregistré. */
int st_acces_local_chemin(ge_ds *chemin, const char *dir);
void st_acces_local_libre(const char *dir);
/* Le fichier du mot de passe est-il absent, ou celui d'origine ? */
bool st_login_premier_choix(const char *file);
st_verdict st_login_check_at(st_login *l, const char *pw, size_t pn, uint64_t now_ns);
st_verdict st_login_check(st_login *l, const char *pw, size_t pn);
/* `check_basic(header)` (header nullptr : None). */
st_verdict st_login_check_basic(st_login *l, const char *h, size_t n);
uint64_t st_mono_ns(void);

/* ---- actionsession.rs -------------------------------------------------------------------- */
#define ST_SESS_FILE "secrets/sessions.json"
#define ST_SESS_COOKIE "rtkc_session"
#define ST_SESS_MAX 16
#define ST_SESS_COOKIE_MAX_AGE_S (400ull * 86400ull)
#define ST_SESS_SEEN_WRITE_EVERY_S 3600

/* `fingerprint(password_line)` : 64 chiffres hexadécimaux et un NUL. */
void st_sess_fingerprint(const char *line, char out[65]);
/* `cookie_token(header)` : vrai et le jeton (possédé). */
[[nodiscard]] bool st_sess_cookie_token(const char *h, size_t n, char **tok);
void st_sess_set_cookie(ge_ds *d, const char *token, bool https);
void st_sess_clear_cookie(ge_ds *d, bool https);

typedef struct {
    char *id, *token_sha256, *created_utc, *last_seen_utc, *peer, *agent;
    bool temporaire; /* jamais exportée, même après retour de la place */
} st_sess_entry;

typedef struct {
    char *path; /* "" : en mémoire seulement */
    char *fingerprint;
    st_sess_entry *v;
    size_t n;
} st_sessions;

/* `Sessions::load(base, fingerprint)` ; faux si mémoire épuisée. */
[[nodiscard]] bool st_sessions_load(st_sessions *s, const char *base, const char *fingerprint);
void st_sessions_free(st_sessions *s);
/* `create(peer, agent)` : jeton (à remettre) et identifiant, possédés ; faux et err sinon. */
[[nodiscard]] bool st_sessions_create(st_sessions *s, const char *peer, const char *agent, char **token, char **id,
                                      ge_ds *err);
/* `validate(token)` : identifiant (emprunté à la session) ou nullptr ; `now_ms` : horloge. */
const char *st_sessions_validate_at(st_sessions *s, const char *token, size_t n, int64_t now_ms);
const char *st_sessions_validate(st_sessions *s, const char *token, size_t n);
bool st_sessions_revoke_token(st_sessions *s, const char *token, size_t n);
bool st_session_temporaire(const st_sessions *s, const char *id);
bool st_sessions_revoke_id(st_sessions *s, const char *id);
size_t st_sessions_revoke_all(st_sessions *s);
size_t st_sessions_rekey(st_sessions *s, const char *fingerprint);
/* `list(current)` : tableau JSON possédé. */
[[nodiscard]] sj *st_sessions_list(const st_sessions *s, const char *current);

#endif
