/*
 * Lecture d'un flux RTCM brut (port de crates/gnss-engine/src/stream.rs) : tramage, puis
 * répartition des messages vers le magasin d'éphémérides, le magasin SSR et l'assembleur
 * d'époques d'observations ; statistiques et résumé lisible.
 */
#ifndef GE_STREAM_H
#define GE_STREAM_H

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_rinexqc.h"
#include "gnss_engine/ge_ssr.h"

typedef struct {
    uint64_t frames, ephemerides, ssr, msm, msm_rejected, epochs, unknown, mixed_station_ids;
} ge_feed_stats;

typedef struct {
    uint16_t type;
    uint64_t n;
} ge_type_count;

typedef struct {
    gc_framer framer;
    ge_epoch_assembler assembler;
    ge_nav_store nav;
    ge_ssr_store ssr;
    ge_feed_stats stats;
    ge_glo_channel *channels; /* clés distinctes (`HashMap<Sat, i8>`) */
    size_t n_channels, cap_channels;
    ge_ephemeris *fresh;
    size_t n_fresh, cap_fresh;
    bool keep_fresh;
    ge_type_count *types; /* triés par type (`BTreeMap`) */
    size_t n_types, cap_types;
    uint16_t *rejected_types; /* triés, sans doublon (`BTreeSet`) */
    size_t n_rejected_types, cap_rejected_types;
} ge_feeder;

/* `Feeder::new()` (éphémérides bornées à la fenêtre d'un flux) et `Feeder::replay()`. */
void ge_feeder_new(ge_feeder *f);
void ge_feeder_replay(ge_feeder *f);
void ge_feeder_free(ge_feeder *f);
/* `summary()` : texte UTF-8 alloué (à libérer par free). */
[[nodiscard]] int ge_feeder_summary(const ge_feeder *f, ge_string *out);
/* `take_new_ephemerides()` : tableau alloué (à libérer par free), éventuellement vide. */
void ge_feeder_take_new_ephemerides(ge_feeder *f, ge_ephemeris **out, size_t *n);
/* `push(bytes, now)` : époques complétées (tableau alloué ; chaque époque à libérer par
 * ge_epoch_obs_free, puis le tableau par free). GC_ERR_NOMEM possible (les trames déjà
 * traitées le restent). */
[[nodiscard]] int ge_feeder_push(ge_feeder *f, const uint8_t *bytes, size_t n, ge_epoch now, ge_epoch_obs **out,
                                 size_t *n_out);
void ge_feeder_reset_framing(ge_feeder *f);
/* `flush()` : vrai si une époque est rendue dans *out. */
bool ge_feeder_flush(ge_feeder *f, ge_epoch_obs *out);

#endif
