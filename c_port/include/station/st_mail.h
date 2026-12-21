/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Courriel des alertes (lot A, tranche 2) : ce que `notify::send_mail` demande à lettre 0.11.24
 * (et à email-encoding 0.4.3, email_address 0.2.9, quoted_printable 0.5.2, idna 1.1.0),
 * sans bibliothèque de courriel :
 *   - lecture d'une adresse (`Mailbox::from_str`, analyseur RFC 2822 de lettre, contrôles
 *     `EmailAddress::is_valid_local_part`/`is_valid_domain`, IDNA sans liste ASCII interdite) ;
 *   - construction du message (`Message::builder()`… `.body(String)`) : en-têtes From, Subject,
 *     To, Content-Type, Content-Transfer-Encoding, Date, repliés comme lettre (RFC 2047 en base64),
 *     enveloppe relue des en-têtes, corps en 7bit, quoted-printable ou base64 ;
 *   - partie pure du client SMTP : lecture d'une réponse (`parse_response`, analyseur en flux ;
 *     `read_response`, lignes lues d'un flux d'octets),
 *     texte d'erreur (`Display` de `lettre::transport::smtp::Error`), extensions annoncées
 *     (`ServerInfo::from_response`), transparence des points (`ClientCodec`), commandes AUTH. */
#ifndef ST_MAIL_H
#define ST_MAIL_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* `Mailbox` : nom facultatif et adresse (`user@domain`). */
typedef struct {
    char *name; /* nullptr : None */
    char *email;
    size_t at; /* longueur de la partie locale */
} st_mailbox;
void st_mailbox_free(st_mailbox *m);

/* Erreurs `AddressError` (Display). */
typedef enum {
    ST_ADDR_OK = 0,
    ST_ADDR_MISSING_PARTS,
    ST_ADDR_UNBALANCED,
    ST_ADDR_INVALID_USER,
    ST_ADDR_INVALID_DOMAIN,
    ST_ADDR_INVALID_INPUT,
    ST_ADDR_OOM = -1,
} st_addr_err;
const char *st_addr_err_text(st_addr_err e);

/* `s.parse::<Mailbox>()` (s en UTF-8 valide). */
[[nodiscard]] st_addr_err st_mailbox_parse(const char *s, size_t n, st_mailbox *out);
/* `s.parse::<Mailboxes>()` : *v (st_mailboxes_free). */
[[nodiscard]] st_addr_err st_mailboxes_parse(const char *s, size_t n, st_mailbox **v, size_t *nv);
void st_mailboxes_free(st_mailbox *v, size_t n);
/* `Mailbox::to_string()` (lettre 0.11.24 : un CR ou un LF du nom écrits en espace). */
void st_mailbox_display(ge_ds *d, const st_mailbox *m);
/* `Mailboxes::to_string()`. */
void st_mailboxes_display(ge_ds *d, const st_mailbox *v, size_t n);
/* Ligne d'un en-tête de boîtes (`To`, `From`… : `Headers::to_string()`, « Nom: valeur codée\r\n »,
 * EmailWriter d'email-encoding 0.4.3). */
void st_mailboxes_header(ge_ds *d, const char *name, const st_mailbox *v, size_t n);

/* `send_mail` sans réseau : message formaté (`Message::formatted()`) et enveloppe (expéditeur
 * facultatif, destinataires), ou l'erreur au texte anyhow `{:#}` (« courriel : expéditeur
 * invalide: Invalid email user »…). `date` : secondes UNIX de l'en-tête Date. */
typedef struct {
    ge_ds data;     /* message formaté */
    char *from;     /* MAIL FROM (nullptr : `<>`) */
    char **to;      /* RCPT TO */
    size_t n_to;
    bool non_ascii_addr; /* `Envelope::has_non_ascii_addresses` */
} st_mail_msg;
void st_mail_msg_free(st_mail_msg *m);
[[nodiscard]] bool st_mail_build(const char *from, const char *to, const char *title, const char *body,
                                 const char *event, const char *level, const char *key, const char *at_utc,
                                 int64_t date, st_mail_msg *out, ge_ds *err);

/* ---- SMTP (partie pure) ------------------------------------------------------------------- */
typedef struct {
    uint16_t code; /* 3 chiffres */
    char **lines;
    size_t n;
} st_smtp_resp;
void st_smtp_resp_free(st_smtp_resp *r);

typedef enum { ST_SMTP_PARSE_OK, ST_SMTP_PARSE_INCOMPLETE, ST_SMTP_PARSE_ERROR } st_smtp_parse;
/* `parse_response(buf)` (lettre 0.11.24, nom 8, en flux : `parse_line` puis
 * `ResponseParser::push` ligne à ligne) : réponse, ou attente d'octets, ou l'erreur (texte
 * `nom::Err` : « error Tag at: … »). */
st_smtp_parse st_smtp_parse_response(const char *buf, size_t n, st_smtp_resp *out, ge_ds *err);

/* `read_response` (lettre 0.11.24) : lecture d'une réponse dans un flux, une ligne (jusqu'à un
 * LF) à la fois, la réponse entière bornée à MAX_RESPONSE_BYTES (100 000) octets, chaque ligne
 * en UTF-8 valide, chaque ligne finie par un CRLF analysée une seule fois (`ResponseParser`). */
typedef struct st_smtp_reader st_smtp_reader;
st_smtp_reader *st_smtp_reader_new(void);
void st_smtp_reader_free(st_smtp_reader *rd);
/* Oublie la réponse en cours (nouvel appel de `read_response`). */
void st_smtp_reader_reset(st_smtp_reader *rd);
/* Prend dans p[0..n) (eof : rien ne suivra) les lignes de la réponse en cours ; *used : octets
 * pris (rien au-delà de la dernière ligne de la réponse). OK : *out (positive ou non) ;
 * INCOMPLETE : tout est pris, attendre la suite ; ERROR : texte complet de l'erreur de lettre
 * (« response error: incomplete response », « … SMTP response too large », « … invalid utf-8
 * sequence of 1 bytes from index 3 », « … error Tag at: … »). Après OK ou ERROR, le lecteur
 * est prêt pour la réponse suivante. */
st_smtp_parse st_smtp_read(st_smtp_reader *rd, const char *p, size_t n, bool eof, size_t *used, st_smtp_resp *out,
                           ge_ds *err);
/* Les deux pas de st_smtp_read, pour un lecteur qui cherche lui-même le LF (sans relire les
 * octets déjà parcourus) : place pour la ligne suivante (`MAX_RESPONSE_BYTES - buffer.len()`) ;
 * ligne entière q[0..n) (finie par un LF, n au plus la place) : INCOMPLETE quand la réponse
 * continue ; ou avail octets reçus sans LF dans les `room` premiers : INCOMPLETE (attendre) ou
 * ERROR (« SMTP response too large », « incomplete response » à la fin du flux). */
size_t st_smtp_reader_room(const st_smtp_reader *rd);
st_smtp_parse st_smtp_read_line(st_smtp_reader *rd, const char *q, size_t n, st_smtp_resp *out, ge_ds *err);
st_smtp_parse st_smtp_read_stall(st_smtp_reader *rd, size_t avail, bool eof, ge_ds *err);
/* `Response::message_joined()`. */
void st_smtp_message_joined(ge_ds *d, const st_smtp_resp *r);
/* `Display` de l'erreur rendue pour une réponse négative (`code_from_response`). */
void st_smtp_code_error(ge_ds *d, const st_smtp_resp *r);

/* `ServerInfo` : extensions retenues. */
typedef struct {
    bool eight_bit_mime, smtp_utf8, starttls, auth_plain, auth_login, auth_xoauth2;
} st_smtp_info;
/* `ServerInfo::from_response` (lettre 0.11.24) : 0, ou 1 (« Could not read server name ») ;
 * une ligne vide ou faite de blancs est passée. */
int st_smtp_server_info(const st_smtp_resp *r, st_smtp_info *out);
/* `Response::first_word` (le nom du serveur de `ServerInfo`). */
ge_sv st_smtp_first_word(const st_smtp_resp *r);

/* `ClientCodec::encode` (transparence des points, aussi après un CR ou un LF nus) puis
 * `ClientCodec::terminator` (« .\r\n » après un CRLF final, « \r\n.\r\n » sinon), lettre
 * 0.11.24. */
void st_smtp_data(ge_ds *d, const char *msg, size_t n);
/* `Mechanism::response` de LOGIN pour un défi décodé : 0 compte, 1 mot de passe, -1 refus
 * (« Unrecognized challenge »). */
int st_smtp_login_answer(const char *challenge, size_t n);

#endif
