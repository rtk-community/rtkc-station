/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rinex.rs, parties réseau et en arrière-plan (lot A, tranche 2) :
 * envoi rclone d'une période (`push_files`, `push_open_file`, `backup::rclone_with`), rapports
 * d'état de la sortie (`apply_report`, `report`, `report_background`), publication hors de la
 * boucle (`write_bg`, `write_closed_bg` : fil POSIX par tâche bloquante, comme `spawn_blocking`),
 * livraison (`deliver_closed(_with)`), reprise bornée (`recover`), tâche unique de publication
 * (`start_writer`) et boucle de la sortie (`run`) sur libevent 2.1.
 *
 * Tout est rappelé dans la boucle libevent du demandeur ; seules les fonctions bloquantes de la
 * tranche 1 (inventaire, relecture du tampon, écriture RINEX) tournent dans un fil.
 * Écart voulu avec le Rust : fichier journalier d'un flux GLONASS seul, dont les mesures ne portent pas la date.
 * La trame qui finit la veille n'entre pas dans le nouveau jour, et une partie qui n'a que des époques du
 * lendemain est effacée ici : la relecture les daterait du mauvais jour.
 * L'horloge est injectable (`st_rinex_clock`), le binaire rclone aussi (`STATION_RCLONE`). */
#ifndef ST_RINEX_RUN_H
#define ST_RINEX_RUN_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_horloge.h"
#include "station/st_rinex.h"

struct event_base;

/* ---- Fil de fond (`spawn_blocking`) ------------------------------------------------------- */
typedef void (*st_bg_fn)(void *ctx);
/* `work(ctx)` dans un fil, puis `done(ctx)` dans la boucle. Si le fil ne peut être créé, `work`
 * est appelé sur place et `done` au tour suivant. 0, ou -2 (mémoire). */
[[nodiscard]] int st_bg_run(struct event_base *base, st_bg_fn work, st_bg_fn done, void *ctx);
/* Heure (st_mono_ms) depuis laquelle un des fils lancés par le fil appelant n'avance plus : il attend un disque ; maintenant
 * si tous avancent. À appeler régulièrement. */
int64_t st_bg_avance(void);
/* Fils de fond encore en cours, dans tout le programme. */
int st_bg_actifs(void);

/* ---- Textes ------------------------------------------------------------------------------- */
/* `String::from_utf8_lossy` (U+FFFD par sous-partie maximale, comme Utf8Chunks). */
void st_utf8_lossy(ge_ds *d, const void *p, size_t n);

/* ---- rclone (`backup::rclone_with`) ------------------------------------------------------- */
#define ST_RCLONE_STDOUT_MAX (1024u * 1024u)
#define ST_RCLONE_STDERR_MAX (64u * 1024u)
#define ST_RCLONE_TIMEOUT_MS (30u * 60u * 1000u)

typedef struct st_rclone st_rclone;
/* rc 0 : `text` = sortie standard (UTF-8 « lossy ») ; rc -1 : `text` = erreur `{:#}` ; -2 :
 * mémoire épuisée. */
typedef void (*st_rclone_cb)(void *arg, int rc, const char *text, size_t n);
/* Lance `bin args…` (stdin /dev/null, sorties bornées, délai `timeout_ms` ; 0 : 30 min). Rend
 * nullptr si le lancement échoue : *err contient alors le message (`{bin} introuvable …: …`). */
[[nodiscard]] st_rclone *st_rclone_start(struct event_base *base, const char *bin, const char *const *args,
                                         size_t nargs, uint32_t timeout_ms, st_rclone_cb cb, void *arg, ge_ds *err);
/* Partie pure de `rclone_with` après la fin du processus : `success` (code 0) → sortie standard
 * (rc 0) ; sinon « rclone {op} : {dernière ligne de stderr, rognée | échec} » (rc -1). */
int st_rclone_outcome(bool success, const char *op, const void *out, size_t nout, const void *err, size_t nerr,
                      ge_ds *text);
/* Abandon (`kill_on_drop`) : processus tué et attendu, rappel jamais appelé. */
void st_rclone_cancel(st_rclone *r);

/* ---- push_files ---------------------------------------------------------------------------- */
/* Rappel : `errs` (n messages) rendus par `push_files` ; -2 si mémoire épuisée. Écart voulu avec le
 * Rust : le journal plein tourne (st_rinex_push_journal_rotate), et un journal en échec après un envoi
 * réussi est seulement noté au journal du programme : l'envoi reste réussi. */
typedef void (*st_push_cb)(void *arg, int rc, char **errs, size_t n);
typedef struct st_push st_push;
/* `push_files(bin, remote, day, files, journal_dir)` (délai rclone `timeout_ms`, 0 : 30 min). Si
 * le rappel est fait avant le retour (destination invalide, envois tous finis sur place,
 * mémoire), rend nullptr ; sinon la poignée de l'envoi en cours. */
st_push *st_push_files(struct event_base *base, const char *bin, const char *remote, const char *day,
                       const char *const *files, size_t n, const char *journal_dir, uint32_t timeout_ms, st_push_cb cb,
                       void *arg);
void st_push_cancel(st_push *p);

/* ---- État d'une sortie RINEX (`OutputStatus`, champs touchés par rinex.rs) --------------- */
/* Propre au C (écart voulu, README « Lot A, tranche 2 », écart voulu 8) : durées de la dernière
 * clôture d'une période et dernière erreur, gardée après un succès. Jamais comparé à l'oracle. */
typedef struct {
    bool has;
    const char *origin;    /* littéral : "rotation", "end_of_stream" ou "recovery" */
    int64_t period_start;  /* début de la période (s Unix) */
    int64_t started_at_ms; /* horloge de la tâche (ms Unix) */
    int64_t duration_ns;
    int64_t phase_ns[ST_RXP_TIMED];
    bool phase_seen[ST_RXP_TIMED];
    bool ok;
    int failed_phase; /* ST_RXP_* ; ST_RXP_NONE si ok */
} st_rinex_closure;

typedef struct {
    char *message;      /* possédé : même texte que last_error à l'instant de l'erreur */
    const char *origin; /* littéral : "rotation", "end_of_stream", "recovery", "tick" ou "stream" */
    int phase;          /* ST_RXP_* */
    int64_t at_ms;      /* horloge de la tâche (ms Unix) */
    bool has_period;
    int64_t period_start;
} st_rinex_failure;

typedef struct {
    const char *state; /* littéral : "writing", "error"… */
    char *last_error;  /* possédé ; nullptr : None */
    uint64_t bytes_sent, frames_sent, lagged_frames;
    /* Propre au C (voir plus haut). */
    st_rinex_closure last_closure, last_recovery;
    uint64_t closures, failed_closures, recoveries, failed_recoveries;
    st_rinex_failure last_failure; /* message nullptr : aucune erreur depuis le démarrage */
} st_rinex_status;
void st_rinex_status_free(st_rinex_status *s);
/* Champs propres au C de la sortie dans `/api/status` : ajoute à l'objet `output` les membres
 * `closure` (dès la première clôture ou reprise) et `last_failure` (dès la première erreur) ;
 * rien tant qu'il n'y a rien à montrer (sortie identique à celle du Rust). Faux : mémoire. */
[[nodiscard]] bool st_rinex_status_c_fields(const st_rinex_status *s, sj *output);
/* Journal des clôtures : une ligne `info` par clôture réussie, `warn` pour une clôture en échec
 * ou une autre erreur de la sortie. Par défaut : sortie d'erreur, au format des lignes du
 * programme (« NIVEAU station_core::rinex: message »). nullptr : rétablit ce défaut. */
typedef void (*st_rinex_log_fn)(const char *level, const char *message);
void st_rinex_set_logger(st_rinex_log_fn fn);

/* Résultat `anyhow::Result<u64>` : rc 0 et bytes, ou rc ≠ 0 et `{:#}` dans err. */
typedef struct {
    int rc;
    uint64_t bytes;
    ge_ds err;
} st_rinex_result;
/* `apply_report(output, result)`. */
void st_rinex_apply_report(st_rinex_status *s, const st_rinex_result *r);
/* `apply_background_report(output, result, revision, ticket)`. */
void st_rinex_apply_background_report(st_rinex_status *s, const st_rinex_result *r, uint64_t revision,
                                      uint64_t ticket);

/* ---- Purge des jours (`output::purge`, budgets 16 384 entrées, 32 jours, 4 096 fichiers) --- */
void st_output_purge(const char *dir, uint32_t keep_days, int64_t now_s);
void st_output_purge_limited(const char *dir, uint32_t keep_days, int64_t now_s, size_t entry_budget,
                             size_t day_budget, size_t file_budget);

/* ---- Tâche de sortie (`run`) --------------------------------------------------------------- */
typedef int64_t (*st_rinex_clock)(void *arg); /* ms Unix */

/* Heure sûre (écart voulu avec le Rust, qui date tout avec l'horloge du moment). Le RTCM ne donne que
 * l'heure dans la semaine : une horloge en retard de plusieurs jours range les mesures une semaine trop
 * tôt. L'heure est sûre dès que le noyau la dit synchronisée (ou que son état est illisible), ou que
 * les éphémérides du flux, qui portent le numéro de semaine, la confirment ; elle le reste ensuite.
 * D'ici là rien n'est daté ni publié : les trames attendent sur disque (station-rinex/src/st_attente.h),
 * puis sont datées avec l'heure devenue sûre. Au-delà de ST_RINEX_HEURE_ALERTE_MS, la sortie passe en
 * erreur et le dit. Une horloge juste que rien ne confirme n'est pas sûre. */
#define ST_RINEX_HEURE_ALERTE_MS 300000

typedef struct {
    struct event_base *base;
    const st_rinex_settings *cfg; /* recopiée */
    const char *rclone;           /* nullptr : STATION_RCLONE, sinon « rclone » (lu à chaque envoi) */
    st_rinex_status *status;      /* appartient à l'appelant, mis à jour par la tâche */
    st_rinex_clock clock;         /* nullptr : horloge du système */
    void *clock_arg;
    st_horloge_sonde heure; /* état de l'heure (st_horloge.h) ; nullptr : toujours sûre, comme le Rust */
    void *heure_arg;
    uint32_t flush_ms;   /* 0 : 60 s (horaire) ou 1 h (quotidien), comme `flush_s` */
    uint32_t rclone_timeout_ms; /* 0 : 30 min */
    /* Propre au C : au démarrage, durée au-delà de laquelle les trames reçues n'attendent plus les envois de la reprise
     * pour aller sur le disque (0 : 30 s). */
    uint32_t debut_ms;
    void (*done)(void *arg);    /* fin de `run` (après la dernière publication) */
    void *done_arg;
    /* Enregistrement arrêté par l'utilisateur, propre au C : publier ce qui reste en tampon, période en
     * cours comprise, puis finir (st_rinex_task_stop dès le départ). Aucune trame n'est prise. */
    bool finition;
    const char *label;  /* nom de la sortie dans le journal des clôtures (nullptr : dossier) */
    st_rinex_mono mono; /* durées des clôtures (nullptr : CLOCK_MONOTONIC) */
    void *mono_arg;
    /* Place insuffisante sur le disque de `dir` ? (nullptr : rempli à 97 % ou plus, comme l'alerte
     * « disque plein »). Propre au C, voir « Purge » de st_rinex_run.c. */
    bool (*low_space)(void *arg, const char *dir);
    void *low_space_arg;
    /* Les jours plus vieux que keep_days peuvent-ils s'effacer maintenant ? Faux : plus tard. nullptr : toujours. */
    bool (*effacer)(void *arg);
    void *effacer_arg;
} st_rinex_task_opts;

typedef struct st_rinex_task st_rinex_task;
/* Époques retenues depuis le démarrage pour la journée ouverte (3.04, 30 s).
 * Lecture en mémoire dans la boucle des chaînes, sans rouvrir le tampon. */
uint64_t st_rinex_task_open_day(const st_rinex_task *t, int64_t *start);
/* Démarre la tâche : reprise initiale (asynchrone), puis état « writing ». nullptr : mémoire. */
[[nodiscard]] st_rinex_task *st_rinex_task_start(const st_rinex_task_opts *o);
/* Une trame du flux de la chaîne (copiée ; traitée dans l'ordre). 0 ou -2 (mémoire). */
[[nodiscard]] int st_rinex_task_frame(st_rinex_task *t, const uint8_t *p, size_t n);
/* Même chose pour une trame reçue plus tôt : heure de la réception (ms Unix) et horloge monotone (0 : maintenant). */
[[nodiscard]] int st_rinex_task_frame_at(st_rinex_task *t, const uint8_t *p, size_t n, int64_t at_ms, int64_t mono_ms);
/* Propre au C : les trames suivantes viennent de cette base voisine, prise en secours (nullptr : retour à la
 * station de la chaîne). La période est coupée, et la partie du secours porte l'antenne, le récepteur et la
 * position de cette base, vides s'ils ne sont pas déclarés. Déclaration recopiée. 0 ou -2 (mémoire). */
[[nodiscard]] int st_rinex_task_station(st_rinex_task *t, const st_station_rewrite *voisine);
/* `RecvError::Lagged(n)`. */
void st_rinex_task_lagged(st_rinex_task *t, uint64_t n);
/* Fin du flux (`RecvError::Closed`) : publication en cours attendue, dernière écriture, puis
 * `done`. */
void st_rinex_task_close(st_rinex_task *t);
/* Propre au C, enregistrement arrêté par l'utilisateur : le fichier en cours, puis tous les tampons restés sur le
 * disque, sont d'abord publiés sur place (un envoi en cours est coupé), puis envoyés au dépôt. */
void st_rinex_task_stop(st_rinex_task *t);
/* Arrêt demandé, fichier en cours pas encore fermé : "file" ; "space" s'il manque de la place pour le publier (nouvel
 * essai dès qu'elle revient) ; "error" si le disque refuse de l'écrire (lecture seule, erreur d'écriture), ses mesures
 * restant sur le disque ; "unreadable" si ces mesures ne s'y lisent plus (nouvel essai chaque minute dans les deux cas) ;
 * "clock" si ses trames attendent l'heure sûre (la tâche l'attend, et lit encore les
 * éphémérides du flux par st_rinex_task_frame). nullptr : aucun arrêt, ou fichier fermé et publié. */
const char *st_rinex_task_stopping(const st_rinex_task *t);
/* Vrai si rien n'est en cours (ni reprise, ni publication, ni trame en attente). */
bool st_rinex_task_idle(const st_rinex_task *t);
bool st_rinex_task_finished(const st_rinex_task *t);
/* Jours (« AAAAMMJJ », vide : aucun) que la tâche de fond clôt, reprend ou envoie : à ne pas effacer
 * maintenant. Rend vrai pendant l'inventaire du dossier : tous ses jours sont alors à laisser. */
bool st_rinex_task_busy_days(const st_rinex_task *t, char jours[2][9]);
/* Place que cette sortie devra encore prendre pour publier ce qu'elle a reçu : période en cours, attente, fichiers remis
 * faute de place (st_place_engager). */
uint64_t st_rinex_task_a_publier(const st_rinex_task *t);
/* Enregistrement en pause, faute de place (st_place.h) : à appeler à chaque trame laissée de côté. Les jours
 * plus vieux que keep_days sont toujours effacés, une fois par jour, sans attendre la reprise. */
void st_rinex_task_paused(st_rinex_task *t, const uint8_t *p, size_t n);
/* Libère une tâche finie (ou jamais démarrée) ; une tâche en cours est d'abord fermée de force
 * (processus rclone tués, fils attendus). */
void st_rinex_task_free(st_rinex_task *t);
/* Propre au C, enregistrement repris pendant que son arrêt finit : la tâche se ferme sans attendre l'envoi
 * en cours (coupé) ni publier la période, dont le tampon reste pour la tâche suivante. `done` est appelé
 * à la fin. */
void st_rinex_task_hurry(st_rinex_task *t);
/* Arrêt du programme (SIGTERM), comme le processus Rust tué : la période en cours n'est ni
 * écrite ni publiée, son tampon reste pour la reprise au démarrage suivant ; une publication déjà
 * lancée est attendue, un envoi rclone non : il est coupé, aucun autre ne part, et les tampons gardés
 * sont renvoyés par la reprise du démarrage suivant. Puis libération. */
void st_rinex_task_abandon(st_rinex_task *t);
/* Propre au C (page Vigie Enregistrements, « Réessayer ») : la passe de reprise des périodes restées
 * en tampon (envoi en échec) est lancée tout de suite. Faux si la tâche n'est pas dans sa boucle
 * (reprise initiale, fermeture) ou nulle. */
bool st_rinex_task_retry_now(st_rinex_task *t);
/* Serait-elle suivie d'effet ? */
bool st_rinex_task_can_retry(const st_rinex_task *t);

#endif
