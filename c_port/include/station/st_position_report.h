/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/position_report.rs : lecture d'un rapport de calcul de position
 * collé (IGN « Calcul GNSS en ligne », OPUS, RTKLIB .pos, repli générique). */
#ifndef ST_POSITION_REPORT_H
#define ST_POSITION_REPORT_H

#include <stddef.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* Option<String> : `some` faux pour None. */
typedef struct {
    bool some;
    ge_ds s;
} st_ostr;

typedef struct {
    const char *service; /* "ign", "opus", "rtklib", "generic" */
    ge_ds service_name;
    st_ostr frame, epoch, computed_on, software, antenna;
    bool missing_height;
    bool has_ecef, has_llh, has_sigma, has_arp_height, has_arp_llh, has_solutions;
    double ecef[3], llh[3], sigma_neu_m[3], arp_height_m, arp_llh[3];
    int phase_centers_zero; /* -1 : None */
    const char *point;      /* "phase_center", "marker", "arp", "unknown" */
    ge_ds origin, convention;
    ge_ds *warnings;
    size_t n_warnings;
    size_t solutions;
} st_pr_parsed;

typedef enum {
    ST_PR_OK = 0,
    ST_PR_ERR = 1,   /* refus (message dans *err) */
    ST_PR_PANIC = 2, /* le Rust panique ici (tranche d'octets hors limite de caractère) */
    ST_PR_NOMEM = -1,
} st_pr_status;

/* `parse(text)` (UTF-8 valide). En cas de refus, *err reçoit le texte `Display` de l'erreur. */
[[nodiscard]] st_pr_status st_pr_parse(const char *text, size_t n, st_pr_parsed *out, const char **err);
void st_pr_free(st_pr_parsed *p);
/* `serde_json::to_string(&Parsed)`. */
void st_pr_json(ge_ds *d, const st_pr_parsed *p);

#endif
