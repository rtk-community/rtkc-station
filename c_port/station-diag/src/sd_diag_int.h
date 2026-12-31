/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides internes du diagnostic (point 6). */
#ifndef SD_DIAG_INT_H
#define SD_DIAG_INT_H

#include <stdarg.h>
#include <stddef.h>

#include "station/st_diag.h"

/* Âge partagé entre le suivi, la ligne « Données reçues » et les agents.
 * INT64_MIN pour mono conserve le calcul mural des relevés sans horloge monotone. */
int64_t sd_age_trame_ms(const st_input_status *inp, int64_t now, int64_t mono);
/* Avance l'échéance seulement si le bilan est lancé. Les deux dates sont monotones. */
[[nodiscard]] bool sd_bilan_du(int64_t mono, bool force, int64_t *dernier_mono);

/* `format!` restreint : %s (chaîne), %S (pointeur, longueur), %I (long long), %U (unsigned long
 * long), %.Nf et %+.Nf (flottant comme Rust `{:.N}`, `{:+.N}`), %%. nullptr si mémoire. */
char *sd_fmt(const char *f, ...);
void sd_dsfmt(ge_ds *d, const char *f, ...);
char *sd_strn(const char *p, size_t n);
/* Tableau de chaînes : ajout d'une copie. */
[[nodiscard]] bool sd_sv_push(char ***v, size_t *n, const char *s);
void sd_sv_free(char **v, size_t n);
/* Lit un fichier entier (texte UTF-8 valide ; sinon nullptr), sans la fin `trim`. */
char *sd_rd_trim(const char *path);
sj *sd_opt_rfc(bool has, int64_t ms);
/* `DateTime::parse_from_str(ts, "%Y-%m-%dT%H:%M:%S,%f%:z")` en ms (chrono 0.4 : %f lu en
 * nanosecondes entières). */
bool sd_parse_dmesg_ts(const char *p, size_t n, int64_t *ms);
/* Rapproche les sorties NTRIP configurées, leurs états et les débits du moniteur. */
[[nodiscard]] bool sd_output_views(const st_config *cfg, const st_pipeline_status *pp, size_t np, const sj *mon,
                                   st_dg_outview **out, size_t *n);

#endif
