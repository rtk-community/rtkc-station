/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parties internes de l'exécutable (station-cli) : commandes en réseau et outils de chemins. */
#ifndef ST_CLI_INT_H
#define ST_CLI_INT_H

#include "station/st_cli.h"

/* `Path::parent()` de Rust : faux pour None ; sinon le parent (possiblement vide) dans out. */
bool st_rs_parent(const char *path, ge_ds *out);
/* `Path::join(base, rel)` : rel absolu remplace base. */
void st_rs_join(ge_ds *out, const char *base, const char *rel);
/* Texte de `{:#}` découpé en contexte et cause quand la cause est une erreur d'entrée-sortie
 * (« … : Texte (os error N) ») ; sinon un seul message. */
void st_err_from_alt(st_err *e, const char *alt);

/* `Config::load(path)` : 0, ou -1 et err (« lecture de … » et sa cause). */
int config_load_cli(const char *path, st_config *c, st_err *e);

/* `Config::validate(edition)` avec les causes (`{:?}`, `{:#}`) des erreurs qui en ont. */
int cli_validate(const st_config *c, st_mode mode, st_err *e);

/* `enrollment::run_with_attempts(config, invitation, edition, attempts)` : 0 ou -1 et err. */
int st_cli_enroll(const char *config, const char *invitation, bool master, unsigned attempts, st_err *err);
/* Signal d'arrêt reçu par l'assistant (0 : aucun) : relevé par st_cli_main après la libération. */
extern int st_cli_term_signal;
/* `setup::run` (add faux) ou `setup::run_add` : ne rend la main qu'en cas d'erreur (-1, err) ou
 * après l'enregistrement (0, sortie du programme). */
int st_cli_setup(const char *config, const char *listen, bool master, bool add, st_err *err);
/* L'assistant sans réseau : mot de passe et sessions (config et listen empruntés), puis une demande
 * jusqu'à sa réponse. Sert à st_cli_setup et aux essais. nullptr et err : rien n'a été écrit. */
#include "station/st_api.h"
typedef struct st_setup_app st_setup_app;
[[nodiscard]] st_setup_app *st_setup_app_new(const char *config, const char *listen, bool master, bool add,
                                             st_err *err);
void st_setup_app_free(st_setup_app *a);
void st_setup_app_handle(st_setup_app *a, const st_req *r, st_resp *out);

/* Points d'entrée des essais et du fuzz : lecture d'une invitation et d'un journal de reprise
 * (0 lu, -1 refusé), requête à l'assistant (sans session : rien n'est écrit). */
int st_cli_invitation_check(const char *t, size_t n);
int st_cli_journal_check(const char *t, size_t n);
int st_setup_request_check(bool add, const char *config, const char *method, const char *path, const char *ctype,
                           const char *body, size_t n);

/* ---- Récepteur (apply.rs, ubxcfg.rs) : st_rxapply.c, st_cli_rx.c ---------------------------- */
#include <sys/types.h>
#include "station/st_receivers.h"
#include "station/st_rxlogin.h"
#include "station/st_firmware.h"

typedef enum { ST_RXCMD_UBX, ST_RXCMD_ASCII, ST_RXCMD_LOGIN } st_rxcmd_kind;
/* `Command` : trame UBX ou ligne (text), ou connexion Septentrio (login, empruntée). */
typedef struct {
    st_rxcmd_kind kind;
    ge_ds text;
    const st_rxlogin *login;
} st_rxcmd;
typedef struct {
    st_rxcmd *v;
    size_t n;
} st_rxcmds;
void st_rxcmds_free(st_rxcmds *c);
void st_rxcmd_label(const st_rxcmd *c, ge_ds *d);
void st_rxcmd_bytes(const st_rxcmd *c, ge_ds *d);
/* `with_login(model, commands(model, s), login)` : 0, ou -1 et err (`{:#}`). */
int st_rx_commands(st_rx_model m, const st_base_setup *s, const st_rxlogin *login, st_rxcmds *out, ge_ds *err);
/* `expected_for(model, s)` : types triés, uniques (au plus 64). */
size_t st_rx_expected_for(st_rx_model m, const st_base_setup *s, uint16_t *out);
/* `find_reply` : 0 rien encore, 1 accusé, 2 refus (texte dans why). */
int st_rx_find_reply(st_rx_model m, const st_rxcmd *c, const uint8_t *rx, size_t n, ge_ds *why);

/* Liaison au récepteur : st_rxlink (station/st_firmware.h), seule interface du port. Les
 * liaisons de l'exécutable, des essais et du fuzz sont écrites en délai relatif (read rend > 0,
 * 0 (fin), -1 (errno) ou -2 (délai dépassé) ; write rend 0 ou un errno) et passent par cet
 * adaptateur mince (lien en tête : st_rxlink_ms_init le remplit, ctx pointe sur lui). */
typedef ssize_t (*st_rx_read_ms_fn)(void *ctx, uint8_t *buf, size_t n, int64_t timeout_ms);
typedef int (*st_rx_write_fn)(void *ctx, const uint8_t *p, size_t n);
typedef struct {
    st_rxlink link;
    void *ctx;
    st_rx_read_ms_fn rd;
    st_rx_write_fn wr;
} st_rxlink_ms;
void st_rxlink_ms_init(st_rxlink_ms *m, void *ctx, st_rx_read_ms_fn rd, st_rx_write_fn wr);
/* Lecture et écriture sur une liaison quelconque, dans la convention relative ci-dessus (sur un
 * st_rxlink_ms : appel direct, sans conversion ; ailleurs : échéance, abandon rendu comme un
 * délai dépassé). */
ssize_t st_rx_read(st_rxlink *l, uint8_t *buf, size_t n, int64_t timeout_ms);
int st_rx_write(st_rxlink *l, const uint8_t *p, size_t n);

typedef enum { ST_REPLY_ACK, ST_REPLY_REFUSED, ST_REPLY_TIMEOUT } st_reply;
typedef struct {
    size_t index;
    ge_ds command;
    st_reply reply;
    ge_ds detail;
    uint64_t ms;
} st_rxstep;
typedef struct {
    st_rxstep *steps;
    size_t n_steps;
    bool completed;
    bool has_verification;
    double seconds;
    size_t frames;
    size_t *types; /* 4 096 compteurs, par type RTCM */
    uint16_t missing[64];
    size_t n_missing;
    size_t rawx, sfrbx;
    bool ok;
} st_rxreport;
void st_rxreport_free(st_rxreport *r);
/* `apply(link, model, cmds, expected, {ack_ms, verify_ms})` : 0, ou -1 et *err (errno). */
int st_rx_apply(st_rxlink *io, st_rx_model m, const st_rxcmd *cmds, size_t n, const uint16_t *expected,
                size_t ne, int64_t ack_ms, int64_t verify_ms, st_rxreport *rep, int *err);
/* `holders(device)` : « nom (pid), … » ajouté à who (rien si personne). */
void st_rx_holders(const char *device, ge_ds *who);
int64_t st_rx_now_ms(void);

/* Commandes : code de sortie (0, 2, 3, 4, 5), ou -1 et err. */
int st_cli_apply_profile(const st_cli_args *a, bool diff_only, st_err *e);
int st_cli_restore_profile(const st_cli_args *a, st_err *e);
int st_cli_simulate_ublox(const char *addr, st_err *e);
int st_cli_reset_password(const char *config, st_err *e);
/* `upgrade_firmware` (--upgrade-firmware) : 0, 2 (abandon), 6 (rien envoyé), 7 (version non
 * confirmée), ou -1 et e. */
int st_cli_upgrade_firmware(const st_cli_args *a, st_err *e);
/* `simulate_receiver` pour --simulate-septentrio et --simulate-unicore (a : argv à partir de
 * l'option, n ≥ 3) : ne rend la main que sur erreur (-1, e) ou signal d'arrêt (0). */
int st_cli_simulate_firmware(const char *const *a, size_t n, st_err *e);
/* Fuzz : délais des doublures ramenés à 1 ms ; une connexion sur fd avec les doublures par
 * défaut (0 ou errno). */
extern bool st_cli_sim_fast;
int st_cli_sim_conversation(bool uni, int fd, const uint8_t *expected, size_t n);
/* Doublure u-blox : une trame de tête de rx (voir st_cli_rx.c). */
#include "station/st_ubxcfg.h"
int st_cli_sim_next(st_ubx_sim *s, uint8_t *rx, size_t *rn, uint8_t **out, size_t *on, bool *valget, size_t *plen);

/* Liaisons de l'assistant : port série (comme serialport 4.10 ; erreur : texte de nix), TCP avec
 * délai (0, -1 et e, -2 délai dépassé ou arrêt demandé par cancel_fd lisible). */
int st_rx_serial_open(const char *dev, uint32_t baud, int *fd, st_err *e);
int st_rx_tcp_open(const char *target, int64_t timeout_ms, int cancel_fd, int *fd, st_err *e);
/* `Backup::save(dir)` (lien refusé : O_NOFOLLOW) : chemin écrit dans path. */
int st_rx_backup_save(const st_ubx_backup *b, const char *dir, ge_ds *path, st_err *e);
/* `std::fs::read` : 0 ou errno. */
int st_rx_read_all(const char *path, ge_ds *out);
/* `ubxcfg::diff(link, frames, 3 s)` : 0, ou -1 et e (erreur d'entrée-sortie ou refus). */
int st_rx_run_diff(st_rxlink *io, uint8_t *const *frames, const size_t *lens, size_t nf, st_ubx_diff *d,
                   st_err *e);
struct event_base;

/* ---- Récepteur depuis l'assistant (setup.rs : detect, survey, receiver) : st_rxsetup.c -------- */
#include "station/st_hotplug.h"
#include "station/st_setup.h"

/* `sniff(buf)` complet : comptes, types RTCM (triés), position annoncée. */
typedef struct {
    st_sniff c;
    uint16_t *types;
    size_t n_types;
    bool has_pos;
    double pos[3];    /* lat, lon (degrés), h */
    const char *from; /* "1005", "ubx", "sbf", "gga" ou nullptr */
} st_sniffx;
[[nodiscard]] bool st_sniffx_buf(const uint8_t *b, size_t n, st_sniffx *s);
void st_sniffx_free(st_sniffx *s);
const char *st_sniff_protocol(const st_sniff *s);
const char *st_sniff_advice(const st_sniff *s);
/* `gga_llh(line)` : faux pour None. */
bool st_gga_llh(const char *line, size_t n, double llh[3]);

/* Moyenne de position (boucle de `survey_start`) : un morceau lu à la fois. */
typedef struct {
    void *fr, *sbf, *ubx; /* Framer, sbf::Deframer, ubx::Deframer */
    ge_ds text;
    st_accum pts;
    const char *from;
    bool oom;
} st_survey_feed;
[[nodiscard]] bool st_survey_feed_init(st_survey_feed *f);
void st_survey_feed_free(st_survey_feed *f);
void st_survey_feed_push(st_survey_feed *f, const uint8_t *b, size_t n);

/* `SetupInput` (st_cli.h) : champs libérés. */
void st_setup_input_free(st_setup_input *i);

/* `RxReq` et `RestoreReq`. */
typedef struct {
    st_setup_input input;
    char *model, *port, *backup;
    uint32_t rate_hz;
    bool persist, confirm;
    bool has_uart_baud;
    uint32_t uart_baud;
    bool has_login, login_save;
    char *user, *password;
} st_rxreq;
void st_rxreq_free(st_rxreq *r);

/* Opérations sur le récepteur d'un assistant (autonome ou maintenance de la station en service) :
 * les attentes (lecture, envoi) tournent sur un fil ; done est appelé sur la boucle libevent avec
 * le statut HTTP et le corps JSON (pris). */
typedef struct st_rxhost st_rxhost;
typedef void (*st_rxhost_done)(void *arg, int status, sj *body);
/* lock : nullptr, verrou propre ; sinon `rx_busy` de la maintenance. */
[[nodiscard]] st_rxhost *st_rxhost_new(struct event_base *base, const char *config_path, bool (*try_lock)(void *),
                                       void (*unlock)(void *), void *lock_arg);
/* Arrête la moyenne et les opérations en cours (attendues), sans répondre. */
void st_rxhost_free(st_rxhost *h);
bool st_rxhost_busy(st_rxhost *h);
/* `survey_stop` (moyenne arrêtée, running faux) ; `survey_start` ; état JSON (`Survey`). */
void st_rxhost_survey_stop(st_rxhost *h);
[[nodiscard]] bool st_rxhost_survey_start(st_rxhost *h, const st_setup_input *in, uint64_t seconds);
void st_rxhost_survey_json(st_rxhost *h, ge_ds *out);
/* `detect` ; `rx_preview` (op 0), `rx_apply` (1), `rx_restore` (2), garde déjà passée (code,
 * port, confirmation, nom de sauvegarde). Faux : réponse immédiate dans *status, *body. Req pris. */
[[nodiscard]] bool st_rxhost_detect(st_rxhost *h, st_setup_input *in, st_rxhost_done done, void *arg);
[[nodiscard]] bool st_rxhost_receiver(st_rxhost *h, int op, st_rxreq *r, st_rxhost_done done, void *arg, int *status,
                                      sj **body);
/* Réponse d'erreur au format de setup.rs (`err`). */
[[nodiscard]] sj *st_rx_err_json(const char *code, const char *msg);

#endif
