/*
 * Suivi du mouvement d'une antenne (port de crates/gnss-engine/src/motion.rs) : mouvement
 * brusque et écart durable à partir d'une série de solutions RTK fixées (E, N, H en m).
 * Les files `VecDeque` deviennent des tampons circulaires alloués (ge_track_free les libère).
 */
#ifndef GE_MOTION_H
#define GE_MOTION_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_common.h"

#define GE_JUMP_M 0.03
#define GE_JUMP_EPOCHS 3
#define GE_DRIFT_H_M 0.015
#define GE_SETTLE_MAX_MS INT64_C(90000)
#define GE_DRIFT_V_M 0.025
#define GE_JUMP_HOLD_MS INT64_C(600000)
#define GE_WINDOW_MS INT64_C(600000)
#define GE_MOTION_MAX_KEPT 100000

typedef struct {
    int64_t t;
    double p[3];
} ge_fix;

typedef struct {
    int64_t t;
    bool fixed;
} ge_epoch_mark;

typedef struct {
    int64_t window_ms;
    ge_fix *fixes; /* tampon circulaire : fix_head, fix_len, fix_cap */
    size_t fix_head, fix_len, fix_cap;
    ge_epoch_mark *epochs;
    size_t ep_head, ep_len, ep_cap;
    bool has_jump_at;
    int64_t jump_at;
    bool has_jump;
    double jump[3];
} ge_track;

/* `Track::new(window_ms)` (fenêtre d'au moins 10 s) ; `Track::default()` = GE_WINDOW_MS. */
void ge_track_init(ge_track *tr, int64_t window_ms);
void ge_track_free(ge_track *tr);
/* `push(t, enu)` : `enu` nullptr pour une époque non fixée. *jumped (facultatif) : vrai quand
 * l'époque révèle un nouveau mouvement brusque. GC_ERR_NOMEM si la file ne peut grandir (la
 * version Rust abandonne alors le processus). */
[[nodiscard]] int ge_track_push(ge_track *tr, int64_t t, const double *enu, bool *jumped);
/* Accès aux files dans l'ordre (0 = plus ancienne). */
const ge_fix *ge_track_fix(const ge_track *tr, size_t k);
const ge_epoch_mark *ge_track_epoch(const ge_track *tr, size_t k);
/* `median()` : false si moins de 30 solutions fixées. */
bool ge_track_median(const ge_track *tr, double out[3]);
double ge_track_fixed_pct(const ge_track *tr);
bool ge_track_settled(const ge_track *tr);
bool ge_track_moved(const ge_track *tr, int64_t now);
/* `state(now)` : "waiting", "converging", "ok", "drift" ou "moved". */
const char *ge_track_state(const ge_track *tr, int64_t now);

/* Médiane d'un tableau (trié sur place par `total_cmp`) ; 0 si vide. */
double ge_median(double *v, size_t n);

/* `same_jump`. */
bool ge_same_jump(const double a[3], const double b[3]);

/* Un mouvement brusque vu par une liaison (`Jump`). Chaînes UTF-8 (pointeur, longueur). */
typedef struct {
    const char *base;
    size_t base_len;
    const char *reference;
    size_t reference_len;
    int64_t t;
    double v[3];
} ge_jump;

typedef enum { GE_CULPRIT_BASE, GE_CULPRIT_REFERENCE, GE_CULPRIT_EITHER } ge_culprit_kind;

/* `culprit(jumps, (base, reference), t, d, tol_ms)` : le genre ; les noms sont ceux de la
 * liaison (`base`, `reference`). GC_ERR_NULL si un pointeur exigé manque. */
[[nodiscard]] int ge_culprit(const ge_jump *jumps, size_t n, const char *base, size_t base_len,
                             const char *reference, size_t reference_len, int64_t t, const double d[3],
                             int64_t tol_ms, ge_culprit_kind *out);

#endif
