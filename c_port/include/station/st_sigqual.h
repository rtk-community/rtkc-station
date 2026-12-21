/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/sigqual.rs : qualité du signal d'une chaîne (multitrajet, sauts,
 * complétude, verdict IGS) par fenêtres de 15 min, 24 h gardées. La boucle tokio (`run`) est
 * écrite ici en machine à états : une trame reçue (`st_sigqual_frame`), un tic de 5 s
 * (`st_sigqual_tick`) ; `of` lit les fenêtres closes. L'abonnement aux trames brutes du récepteur
 * (`raw_tx`) est fait par le moteur des chaînes (station-chaines). */
#ifndef ST_SIGQUAL_H
#define ST_SIGQUAL_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_sigqc.h"
#include "gnss_engine/ge_stream.h"
#include "station/st_json.h"

#define ST_SIGQUAL_WINDOW_MS 900000
#define ST_SIGQUAL_KEEP 96

typedef struct {
    int64_t at_ms;
    ge_sigqc_window w;
} st_sigqual_closed;

typedef struct {
    ge_feeder feeder;
    ge_signal_qc qc;
    int64_t started;
    bool has_last_epoch, has_pos;
    ge_epoch last_epoch;
    double pos[3];
    st_sigqual_closed win[ST_SIGQUAL_KEEP];
    size_t head, n; /* file circulaire */
} st_sigqual;

/* `window_ms()` : STATION_SIGQC_WINDOW_S (secondes, 10 au moins) ou 15 min. `env` : valeur de la
 * variable (nullptr : absente). */
int64_t st_sigqual_window_ms(const char *env);
void st_sigqual_init(st_sigqual *s, const double *ecef /* nullptr : None */, int64_t started_ms);
void st_sigqual_free(st_sigqual *s);
[[nodiscard]] bool st_sigqual_frame(st_sigqual *s, const uint8_t *raw, size_t n, int64_t now_ms);
[[nodiscard]] bool st_sigqual_tick(st_sigqual *s, int64_t now_ms, int64_t window_ms);
/* `of(id, since_ms)` pour cette chaîne (Null si aucune fenêtre). */
[[nodiscard]] sj *st_sigqual_of(const st_sigqual *s, int64_t since_ms);
/* JSON (`serde_json::to_value`) d'une fenêtre. */
[[nodiscard]] sj *st_sigqc_window_json(const ge_sigqc_window *w);

#endif
