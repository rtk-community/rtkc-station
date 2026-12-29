/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/pipeline.rs (`Processor` : filtre de la chaîne, réécriture de la
 * position et du matériel déclarés, identifiant de station, injection des 1005/1006, 1033 et
 * 1230, résumé des observations) et du `Shaper` d'output.rs (filtre propre à un caster,
 * ADVNULLANTENNA, centre de phase L1). Lot A, tranche 2. */
#ifndef ST_PIPELINE_H
#define ST_PIPELINE_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_msm.h"
#include "station/st_config.h"
#include "station/st_state.h"

/* Résumé des observations possédé (les tableaux de st_obs_summary pointent ici). */
typedef struct {
    char code[4];
    bool has_epoch;
    gc_msm_epoch epoch;
    uint64_t sats[4];  /* ensemble de satellites (1..64) */
    const char *bands[32];
    size_t n_bands;
} st_pending_epoch;

typedef struct {
    st_pending_epoch pending[8];
    size_t n_pending;
    st_count_entry sat_entries[8];
    char sat_keys[8][4];
    size_t n_sats;
    st_bands_entry band_entries[8];
    const char *band_lists[8][32];
    size_t n_bands;
} st_obs_store;

typedef struct {
    uint64_t filtered, rewritten, injected;
    st_obs_summary obs; /* tableaux tenus par `store` */
    st_obs_store store;
} st_proc_status;

void st_proc_status_init(st_proc_status *s);

typedef struct st_processor st_processor;

/* `Processor::new(rewrite, filter)` : rewrite nullptr pour None (emprunté, gardé par l'appelant) ;
 * filtre recopié. */
[[nodiscard]] st_processor *st_processor_new(const st_station_rewrite *rewrite, const uint16_t *drop, size_t nd,
                                             const uint16_t *keep, size_t nk);
void st_processor_free(st_processor *p);
bool st_processor_observations_recent(const st_processor *p, int64_t now);
void st_processor_set_input(st_processor *p, size_t k);

/* Une case par récepteur, partagée entre les traitements d'une même chaîne.
 * `obs` : numéro donné d'après ses observations, qu'un autre message ne change plus. */
typedef struct {
    uint16_t preferred, assigned;
    bool used, obs;
} st_station_id_slot;
void st_processor_share_ids(st_processor *p, st_station_id_slot *slots, size_t count);

typedef struct {
    uint8_t *frame; /* possédé */
    size_t len;
    uint16_t msg_type;
} st_out_frame;

/* `process(f, now, st)` : 1 et la trame à émettre, 0 si filtrée, -1 si mémoire épuisée. */
[[nodiscard]] int st_processor_process(st_processor *p, const uint8_t *raw, size_t n, int64_t now, st_proc_status *st,
                                       st_out_frame *out);
/* `tick(now, st)` : trames injectées (au plus 3) dans out ; rend leur nombre. */
size_t st_processor_tick(st_processor *p, int64_t now, st_proc_status *st, st_out_frame out[3]);

typedef struct {
    uint16_t *drop, *keep;
    size_t nd, nk;
    bool null_antenna;
    bool has_pco;
    double pco_l1_neu_m[3];
} st_shaper;

/* `Shaper::new(drop, keep, antenna, station)` (tableaux recopiés). Faux si mémoire épuisée. */
[[nodiscard]] bool st_shaper_init(st_shaper *s, const uint16_t *drop, size_t nd, const uint16_t *keep, size_t nk,
                                  bool null_antenna, const st_station_rewrite *station);
void st_shaper_free(st_shaper *s);
/* `apply(frame)` : 1 et la trame (possédée, éventuellement une copie), 0 si filtrée, -1 mémoire. */
[[nodiscard]] int st_shaper_apply(const st_shaper *s, const uint8_t *f, size_t n, uint8_t **out, size_t *on);

/* Trame déjà sélectionnée. La déclaration empruntée peut être vide (PCO inconnu). */
[[nodiscard]] int st_shaper_from(const st_shaper *s, const st_station_rewrite *source, const uint8_t *f, size_t n,
                                  uint8_t **out, size_t *on);

#endif
