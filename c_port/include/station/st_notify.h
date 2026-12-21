/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/notify.rs (lot A, tranche 2), partie sans réseau : serveur SMTP
 * (`parse_smtp`), URL des canaux (`check_url`), `channels`,
 * `email_sender`, admission d'un envoi (niveau minimal, résolutions, silence par clé), titre et
 * corps, ligne du journal `notifications.jsonl`, état pour la page (`status`). Les envois (ntfy,
 * webhook, Telegram, SMTP) restent à porter (voir README). */
#ifndef ST_NOTIFY_H
#define ST_NOTIFY_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_config.h"
#include "station/st_json.h"

typedef enum { ST_SMTP_IMPLICIT = 0, ST_SMTP_STARTTLS = 1, ST_SMTP_LOCAL = 2 } st_smtp_tls;

/* `parse_smtp(u)` : vrai et (chiffrement, hôte possédé, port), ou faux et err (`{:#}`). */
[[nodiscard]] bool st_parse_smtp(const char *u, st_smtp_tls *tls, char **host, uint16_t *port, ge_ds *err);
/* `check_url(what, u)`. */
[[nodiscard]] bool st_notify_check_url(const char *what, const char *u, ge_ds *err);
size_t st_notify_channels(const st_notify_config *c);
/* `email_sender()` : emprunté (nullptr : None). */
const char *st_notify_email_sender(const st_notify_config *c);
/* `NotifyConfig::validate()` : st_notify_validate (station/st_valid.h, tranche 1). */

typedef struct {
    const char *event, *key, *level, *message, *at_utc;
} st_note;

/* Silence par clé (`Queue::last`) : instants en ms d'une horloge monotone. */
typedef struct {
    char **keys;
    uint64_t *at;
    size_t n, cap;
} st_notify_quiet;
void st_notify_quiet_free(st_notify_quiet *q);
/* `admit(cfg, q, n, now)`. */
bool st_notify_admit(const st_notify_config *c, st_notify_quiet *q, const st_note *n, uint64_t now_ms);
/* `texts(station, n)` : titre et corps (ajoutés aux tampons). */
void st_notify_texts(const char *station, const st_note *n, ge_ds *title, ge_ds *body);
/* `status(cfg)` : état pour la page (canaux, puis l'état de la file : st_notify_queue_status). */
[[nodiscard]] sj *st_notify_status(const st_notify_config *cfg);

/* ---- envois (st_notify_run.c) : `notify::run`, `publish`, `send_reset_mail` ---------------- */
struct event_base;
/* `notify::run(cfg, base, station)` sur la boucle libevent : active la file, dépose l'envoi
 * de démarrage, puis envoie une note à la fois (niveau, silence, canaux, journal), une par
 * seconde au plus. cfg est emprunté (gardé par l'appelant). Faux si mémoire épuisée. */
[[nodiscard]] bool st_notify_run_start(struct event_base *base, const st_notify_config *cfg, const char *dir,
                                       const char *station);
/* Arrêt (fin du programme) : file vidée, envois en cours abandonnés. */
void st_notify_run_stop(void);
/* `publish(event, key, level, message)` : sans `[notify]` actif, rien n'est gardé. */
void st_notify_publish(const char *event, const char *key, const char *level, const char *message);
/* `alert_event(e)` : un événement d'alerte de la surveillance. */
void st_notify_alert_event(const sj *e);
/* Champs de la file pour `status` : enabled, pending, sent, failed, last_sent, last_error,
 * journal_error. */
[[nodiscard]] bool st_notify_queue_status(sj *o);
/* `send_reset_mail(cfg, base, body)` lancé en tâche de fond : l'échec est journalisé. */
void st_notify_send_reset_mail(struct event_base *base, const st_notify_config *cfg, const char *dir,
                               const char *body);
/* Ligne du journal (bornes de `journal`) : vrai et la ligne (avec « \n »), faux et err. */
[[nodiscard]] bool st_notify_journal_line(const st_note *n, const char *const *errs, size_t nerrs, ge_ds *line,
                                          ge_ds *err);

#endif
