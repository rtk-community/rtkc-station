/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/firmware_unicore.rs (lot H, mise à jour du firmware d'un récepteur
 * Unicore UM980/UM982 par son chargeur série : `RESET`, « T@ » répété jusqu'au menu, « 2 », paquets
 * XMODEM-1K à somme « − 1 », EOT, « 6 », relecture `VERSIONA`) : en-tête du paquet
 * (`pkg_product`), chargement (`load_pkg`), `Version::parse` et `build`, `packet`, rapport
 * (`Report`, sérialisé comme serde), et la procédure `upgrade` sur la liaison au récepteur
 * (st_firmware.h : même liaison, même fil). Lot A, tranche 2, point 5. */
#ifndef ST_FIRMWARE_UNICORE_H
#define ST_FIRMWARE_UNICORE_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_firmware.h"

#define ST_FWU_MAX_PKG_BYTES (64ull << 20)
#define ST_FWU_MENU_PROMPT "efuse from uart"
#define ST_FWU_PKT_LEN (3 + 1024 + 1)

/* `PkgFile` (octets possédés). */
typedef struct {
    char *name;
    uint64_t size;
    char sha256[65];
    char *product;
    uint8_t *bytes;
} st_pkg;

/* `pkg_product(bytes)` : produit alloué, ou nullptr (None). */
[[nodiscard]] char *st_fwu_pkg_product(const uint8_t *p, size_t n);
/* `load_pkg(path)` : vrai et *out rempli, ou faux et le texte `{:#}` dans err. */
[[nodiscard]] bool st_fwu_load_pkg(const char *path, st_pkg *out, ge_ds *err);
void st_pkg_free(st_pkg *p);

/* `Version` (modèle et version, possédés). */
typedef struct {
    st_fw_s model, firmware;
} st_fwu_version;
/* `Version::parse(text)` : vrai si Some. */
[[nodiscard]] bool st_fwu_version_parse(const char *text, size_t n, st_fwu_version *out);
void st_fwu_version_free(st_fwu_version *v);
/* `build()` : vrai et *b si Some. */
bool st_fwu_version_build(const st_fwu_version *v, uint64_t *b);

/* `packet(seq, data)` : octets alloués (*on). */
[[nodiscard]] uint8_t *st_fwu_packet(uint8_t seq, const uint8_t *data, size_t n, size_t *on);

/* `Options` (délais en ms). */
typedef struct {
    uint64_t version_ms, menu_ms, ack_ms, verify_ms, restart_ms;
    bool has_build;
    uint64_t expect_build;
} st_fwu_options;
st_fwu_options st_fwu_options_default(void);

/* `Report`. */
typedef struct {
    char *file;
    uint64_t size;
    char sha256[65];
    char *product;
    bool has_before;
    st_fwu_version before;
    bool has_menu;
    uint64_t menu_ms;
    uint32_t packets, resent;
    bool command_started;
    uint64_t bytes_sent, send_ms;
    bool verified;
    bool has_after;
    st_fwu_version after;
    bool ok;
    st_fw_s message;
} st_fwu_report;
void st_fwu_report_free(st_fwu_report *r);
/* `serde_json::to_string(&report)`, ajouté à d. */
void st_fwu_report_json(ge_ds *d, const st_fwu_report *r);
/* Ligne de journal écrite par `rtkc-station --upgrade-firmware` (crates/station) pour un
 * paquet Unicore (`firmware::journal_value`) ; at_utc_s < 0 : horloge. */
void st_fwu_journal(const char *base, const char *device, const st_fwu_report *r, int64_t at_utc_s);

/* `version(link, timeout)` : 1 Some (*out), 0 None, ST_LK_ERR (texte dans err), ST_LK_CANCEL. */
[[nodiscard]] int st_fwu_version_query(st_rxlink *l, uint64_t timeout_ms, st_fwu_version *out, ge_ds *err);
/* `upgrade(link, pkg, o)` : 0 et *r (Ok), ST_LK_ERR et err (Err), ST_LK_CANCEL. */
[[nodiscard]] int st_fwu_upgrade(st_rxlink *l, const st_pkg *pkg, const st_fwu_options *o, st_fwu_report *r,
                                 ge_ds *err);

/* Dans un fil, rappel dans la boucle (comme st_fw_upgrade_start). */
typedef struct st_fwu_job st_fwu_job;
typedef void (*st_fwu_done)(void *ctx, int rc, const st_fwu_report *r, const char *err);
[[nodiscard]] st_fwu_job *st_fwu_upgrade_start(struct event_base *base, int fd, const st_pkg *pkg,
                                               const st_fwu_options *o, st_fwu_done done, void *ctx);
void st_fwu_job_cancel(st_fwu_job *j);

#endif
