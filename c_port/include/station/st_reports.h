/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/reports.rs (rapports d'erreur vers le hub, document 15) : partie
 * pure. `scrub`, `fingerprint`, `HourFilter`, `body` (identifiant et instant fournis par
 * l'appelant : st_reports_body_now les tire). Le canal tokio et la couche `tracing` (envoi) sont
 * à la tranche 2 (client du hub). */
#ifndef ST_REPORTS_H
#define ST_REPORTS_H

#include "station/st_version.h"

#include <stddef.h>
#include <stdint.h>

#include "station/st_json.h"

#define ST_REPORTS_MAX_PER_HOUR 30
/* CARGO_PKG_VERSION de station-core (version de l'espace de travail). */
#define ST_STATION_VERSION ST_VERSION

/* `scrub` : chaîne possédée (UTF-8), *out_n = longueur. */
[[nodiscard]] char *st_reports_scrub(const char *s, size_t n, size_t *out_n);
/* `fingerprint(code, message)` : « code|message aux nombres près ». */
[[nodiscard]] char *st_reports_fingerprint(const char *code, size_t cn, const char *msg, size_t mn,
                                           size_t *out_n);

typedef struct {
    int64_t hour;
    char **seen;
    size_t *seen_n;
    size_t n, cap;
} st_hour_filter;

void st_hour_filter_init(st_hour_filter *f);
void st_hour_filter_free(st_hour_filter *f);
/* `HourFilter::admit` (faux aussi si mémoire épuisée). */
bool st_hour_filter_admit(st_hour_filter *f, int64_t now_ms, const char *fp, size_t n);

typedef struct {
    const char *level; /* "error", "warning" */
    const char *code;
    const char *message;
} st_report;

/* `body(r, software)` avec `report_id` et `occurred_at_utc` donnés ; `platform` « os-arch ». */
[[nodiscard]] sj *st_reports_body(const st_report *r, const char *software, const char *report_id,
                                  const char *platform, const char *occurred_at_utc);
/* Même corps, identifiant UUID v4 (OpenSSL RAND_bytes) et instant UTC courant
 * (`%Y-%m-%dT%H:%M:%S%.3fZ`). */
[[nodiscard]] sj *st_reports_body_now(const st_report *r, const char *software);

#endif
