/*
 * Contrôle qualité par signal d'une base (port de crates/gnss-engine/src/sigqc.rs) :
 * multitrajet de code par bande, sauts de cycle, complétude et seuils locaux.
 */
#ifndef GE_SIGQC_H
#define GE_SIGQC_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_obs.h"

/* Repères IGS CORS v1.1, § 5.3, appliqués ici aux seules données RTCM reçues.
 * La complétude locale utilise un masque de 10°, le guide IGS retient 5°.
 * Le champ historique igs_ok représente le résultat de cette comparaison locale. */
#define GE_MP_MAX_M 0.30
#define GE_SLIPS_PER_1000_MAX 1.0
#define GE_COMPLETENESS_MIN 0.95
#define GE_COMPLETENESS_MASK_DEG 10.0

typedef struct {
    double t, code, phase_m;
    bool has_lock;
    uint64_t lock;
} ge_sigqc_pt;

typedef struct {
    gc_sat sat;
    uint8_t band;
    ge_sigqc_pt *pts;
    size_t n, cap;
} ge_sigqc_series;

typedef struct {
    gc_sat sat;
    uint32_t n;      /* obs_by_sat */
    bool has_seen;   /* last_seen */
    double seen;
    bool has_ch;     /* channels */
    int8_t ch;
} ge_sigqc_sat;

/* `SignalQc` (accumulateur d'une fenêtre). */
typedef struct {
    ge_sigqc_series *series;
    size_t n_series, cap_series;
    uint64_t slips_flagged, phases;
    double *epochs;
    size_t n_epochs, cap_epochs;
    ge_sigqc_sat *sats;
    size_t n_sats, cap_sats;
} ge_signal_qc;

/* Entrée d'un `BTreeMap<String, f64>` (clé « G1 », « E5 »…, triée). */
typedef struct {
    char key[8];
    double value;
} ge_sigqc_entry;

typedef struct {
    ge_sigqc_entry *mp_rms_m;
    size_t n_mp_rms_m;
    ge_sigqc_entry *mp_rms_sys_m;
    size_t n_mp_rms_sys_m;
    bool has_slips_per_1000;
    double slips_per_1000;
    uint64_t slips, phases;
    bool has_completeness;
    double completeness;
    uint32_t epochs, observed, expected;
    bool has_igs_ok, igs_ok;
} ge_sigqc_window;

/* Élévation (°) d'un satellite : vrai et *out, ou faux (inconnue). */
typedef bool (*ge_elevation_fn)(gc_sat sat, void *ctx, double *out);

void ge_signal_qc_init(ge_signal_qc *q);
void ge_signal_qc_free(ge_signal_qc *q);
/* `push(epoch)`. GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_signal_qc_push(ge_signal_qc *q, const ge_epoch_obs *e);
/* `close(elevation)` : remet l'accumulateur à zéro (même en cas d'erreur). `elev` nullptr :
 * élévation toujours inconnue. */
[[nodiscard]] int ge_signal_qc_close(ge_signal_qc *q, ge_elevation_fn elev, void *ctx, ge_sigqc_window *out);
void ge_sigqc_window_free(ge_sigqc_window *w);

#endif
