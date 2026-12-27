/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/firmware.rs (lot H, mise à jour du firmware d'un récepteur
 * Septentrio par `exeResetReceiver, Upgrade, none` puis envoi du `.suf`) : chargement du
 * fichier (`load_suf`), lecture de l'identification (`Identification::parse`), rapport
 * (`UpgradeReport`, sérialisé comme serde), journal `firmware.jsonl` (`journal`,
 * `journal_value`), et la procédure `upgrade` sur une liaison au récepteur. Lot A, tranche 2,
 * point 5.
 *
 * La procédure est écrite pas à pas comme le futur Rust, en entrées-sorties bloquantes bornées
 * par poll(2) sur un descripteur (socket ou port série) ; `st_fw_upgrade_start` la fait tourner
 * dans un fil (`st_bg_run`) et rend le rapport dans la boucle libevent du demandeur. Les délais
 * se mesurent sur CLOCK_MONOTONIC (std::time::Instant).
 *
 * Les erreurs sont rendues au texte `{:#}` du Rust (anyhow, std::io::Error). */
#ifndef ST_FIRMWARE_H
#define ST_FIRMWARE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_json.h"
#include "station/st_rxlogin.h"
#include "../../engine/src/ge_text.h"

struct event_base;

#define ST_FW_MAX_SUF_BYTES (128ull << 20)
#define ST_FW_JOURNAL_FILE "firmware.jsonl"
#define ST_FW_READY_PROMPT "ready for suf download"

/* `SufFile` (octets possédés). */
typedef struct {
    char *name;
    uint64_t size;
    char sha256[65];
    uint8_t *bytes;
} st_suf;

/* `load_suf(path)` : vrai et *out rempli, ou faux et le texte de l'erreur dans err. */
[[nodiscard]] bool st_fw_load_suf(const char *path, st_suf *out, ge_ds *err);
void st_suf_free(st_suf *s);

/* Chaîne à longueur (les NUL internes restent possibles) ; p == nullptr : None. */
typedef struct {
    char *p;
    size_t n;
} st_fw_s;

/* `Identification` : champs optionnels et « clé : valeur » triés par clé (octets). */
typedef struct {
    st_fw_s product, firmware, serial;
    st_fw_s *keys, *values;
    size_t n, cap;
} st_fw_ident;

/* `Identification::parse(text)` (texte déjà passé par `from_utf8_lossy`) : vrai si Some. */
[[nodiscard]] bool st_fw_ident_parse(const char *text, size_t n, st_fw_ident *out);
void st_fw_ident_free(st_fw_ident *id);
/* `serde_json::to_string(&id)`, ajouté à d. */
void st_fw_ident_json(ge_ds *d, const st_fw_ident *id);

/* `UpgradeOptions` (délais en ms). login : emprunté, nullptr pour None. */
typedef struct {
    uint64_t identify_ms, ready_ms, restart_ms;
    size_t chunk;
    const char *expect_version, *expect_product;
    const st_rxlogin *login;
} st_fw_options;
/* `UpgradeOptions::default()`. */
st_fw_options st_fw_options_default(void);

/* `UpgradeReport`. */
typedef struct {
    char *file;
    uint64_t size;
    char sha256[65];
    st_fw_ident before;
    bool has_ready;
    uint64_t ready_ms;
    bool command_started;
    uint64_t bytes_sent, send_ms;
    bool has_after;
    st_fw_ident after;
    bool has_restart;
    uint64_t restart_ms;
    bool ok;
    st_fw_s message;
} st_fw_report;
void st_fw_report_free(st_fw_report *r);
/* `serde_json::to_string(&report)`, ajouté à d. */
void st_fw_report_json(ge_ds *d, const st_fw_report *r);

/* `journal(base, device, r)` (at_utc_s < 0 : horloge du système) et `journal_value(base, line)`. */
void st_fw_journal(const char *base, const char *device, const st_fw_report *r, int64_t at_utc_s);
void st_fw_journal_value(const char *base, const sj *line);

/* ---- Liaison au récepteur --------------------------------------------------------------- */
/* Lecture : >0 octets lus, 0 fin, ST_LK_TIMEOUT délai, ST_LK_ERR (errno dans *e), ST_LK_CANCEL.
 * deadline_ns : CLOCK_MONOTONIC, < 0 pour aucune. Écriture complète : 0, ST_LK_ERR, ST_LK_CANCEL.
 * `sleep` : 0 ou ST_LK_CANCEL. */
#define ST_LK_TIMEOUT (-1)
#define ST_LK_ERR (-2)
#define ST_LK_CANCEL (-3)
typedef struct st_rxlink st_rxlink;
struct st_rxlink {
    int (*read)(st_rxlink *l, uint8_t *buf, size_t cap, int64_t deadline_ns, int *e);
    int (*write)(st_rxlink *l, const void *p, size_t n, int *e);
    int (*sleep)(st_rxlink *l, uint64_t ms);
    void *ctx;
    int fd, cancel_fd; /* liaison sur descripteur (st_rxlink_fd) */
};
/* Liaison sur un descripteur (passé en non bloquant ; non fermé). cancel_fd : lisible =
 * abandon (-1 : jamais). */
void st_rxlink_fd(st_rxlink *l, int fd, int cancel_fd);
int64_t st_fw_mono_ns(void);

/* `identify(link, timeout)` : 1 Some (*out), 0 None, ST_LK_ERR (texte dans err), ST_LK_CANCEL. */
[[nodiscard]] int st_fw_identify(st_rxlink *l, uint64_t timeout_ms, st_fw_ident *out, ge_ds *err);

/* `upgrade(link, suf, o)` : 0 et *r rempli (Ok), ST_LK_ERR et le texte dans err (Err),
 * ST_LK_CANCEL (futur abandonné). */
[[nodiscard]] int st_fw_upgrade(st_rxlink *l, const st_suf *suf, const st_fw_options *o, st_fw_report *r,
                                ge_ds *err);

/* La même dans un fil, rappel dans la boucle : rc comme ci-dessus ; r et err appartiennent à
 * l'appelant du rappel le temps de l'appel. suf, o et login doivent vivre jusqu'au rappel.
 * Rend la tâche (st_fw_job_cancel : abandon au plus tôt, rappel quand même) ou nullptr. */
typedef struct st_fw_job st_fw_job;
typedef void (*st_fw_done)(void *ctx, int rc, const st_fw_report *r, const char *err);
[[nodiscard]] st_fw_job *st_fw_upgrade_start(struct event_base *base, int fd, const st_suf *suf,
                                             const st_fw_options *o, st_fw_done done, void *ctx);
void st_fw_job_cancel(st_fw_job *j);

#endif
