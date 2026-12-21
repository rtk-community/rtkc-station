/*
 * Échelles de temps (port de crates/gnss-engine/src/time.rs) : époque GPS continue
 * (secondes entières + fraction), UTC et secondes intercalaires (table IERS complétée par les
 * signaux), GLONASS, BeiDou, Galileo, jour julien, temps sidéral.
 *
 * `LeapSource` : la version Rust est partageable entre fils (RwLock, Mutex, atomiques). Ici
 * l'appelant sérialise les appels sur une même source (C23 n'impose pas <threads.h>) ; la
 * source globale (`ge_leap_global`) recopie ses sauts vers gnss-codec (gc_set_signal_leaps),
 * comme en Rust.
 */
#ifndef GE_TIME_H
#define GE_TIME_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_common.h"

#define GE_GPS_EPOCH_UNIX INT64_C(315964800)
#define GE_WEEK_S INT64_C(604800)
#define GE_DAY_S INT64_C(86400)
#define GE_BDT_GPS_OFFSET_S INT64_C(14)
#define GE_BDT_WEEK0_GPS INT64_C(1356)
#define GE_GST_WEEK0_GPS INT64_C(1024)
#define GE_TT_GPS_OFFSET_S 51.184
/* Nombre maximal de sauts appris des signaux. */
#define GE_MAX_SIGNAL_LEAPS 16

typedef struct {
    int64_t sec; /* secondes GPS entières depuis le 6 janvier 1980 */
    double frac; /* [0, 1) */
} ge_epoch;

/* ---- Calendrier ---------------------------------------------------------------------------- */
int64_t ge_days_from_civil(int64_t y, uint32_t m, uint32_t d);
void ge_civil_from_days(int64_t z, int64_t *y, uint32_t *m, uint32_t *d);
/* GPS − UTC d'après la seule table, à une époque GPS. */
int64_t ge_table_leap_seconds(int64_t gps_sec);
/* `resolve_week` (time.rs) : semaine complète la plus proche de `near_week`. */
int64_t ge_resolve_week(int64_t truncated, uint32_t bits, int64_t near_week);
/* `fold_week`. */
double ge_fold_week(double dt);

/* ---- Sources GPS − UTC -------------------------------------------------------------------- */
typedef enum { GE_LEAP_UBX_RAWX = 0, GE_LEAP_GPS_LNAV, GE_LEAP_GALILEO_INAV, GE_LEAP_OTHER } ge_leap_origin;

typedef struct {
    int64_t utc_nominal;
    int64_t after_s;
} ge_leap_announcement;

typedef struct {
    ge_leap_origin origin;
    bool validated;
    ge_epoch at;
    int64_t current_s;
    bool has_next;
    ge_leap_announcement next;
} ge_leap_observation;

typedef struct {
    int64_t ev_start[GE_MAX_SIGNAL_LEAPS + 2];
    int64_t ev_leap[GE_MAX_SIGNAL_LEAPS + 2];
    size_t n_ev;
    bool active;
    uint64_t disagreements, rejected;
    bool has_last;
    ge_leap_observation last;
    bool publish;
} ge_leap_source;

/* État pour le suivi (`LeapStatus`). */
typedef struct {
    size_t n_signal_leaps;
    int64_t signal_start[GE_MAX_SIGNAL_LEAPS];
    int64_t signal_leap[GE_MAX_SIGNAL_LEAPS];
    uint64_t disagreements, rejected;
    bool has_last;
    ge_leap_observation last;
} ge_leap_status;

/* `LeapAnnouncement::from_week_day`. */
ge_leap_announcement ge_leap_announcement_from_week_day(int64_t wn_lsf, int64_t dn, int64_t after_s);
/* `LeapSource::new()` (source indépendante). */
void ge_leap_source_init(ge_leap_source *s);
/* `LeapSource::global()`. */
ge_leap_source *ge_leap_global(void);
/* `leap_seconds(gps_sec)` (source globale). */
int64_t ge_leap_seconds(int64_t gps_sec);
int64_t ge_leap_at_gps(const ge_leap_source *s, int64_t gps_sec);
int64_t ge_leap_at_utc_nominal(const ge_leap_source *s, int64_t nominal);
/* `observe` : vrai si la lecture a changé la valeur appliquée. */
bool ge_leap_observe(ge_leap_source *s, const ge_leap_observation *o);
void ge_leap_status_get(const ge_leap_source *s, ge_leap_status *st);
bool ge_leap_disagrees(const ge_leap_source *s);

/* ---- Époque (`Epoch`) ; `leaps` nullptr = source globale --------------------------------- */
ge_epoch ge_epoch_new(int64_t sec, double frac);
ge_epoch ge_epoch_from_gps(int64_t week, double tow);
void ge_epoch_to_gps(ge_epoch e, int64_t *week, double *tow);
ge_epoch ge_epoch_from_gst(int64_t week, double tow);
ge_epoch ge_epoch_from_bdt(int64_t week, double tow);
void ge_epoch_to_bdt(ge_epoch e, int64_t *week, double *tow);
ge_epoch ge_epoch_from_unix_utc(double unix_s, const ge_leap_source *leaps);
ge_epoch ge_epoch_from_utc(int64_t y, uint32_t m, uint32_t d, uint32_t h, uint32_t min, double s);
double ge_epoch_to_unix_utc(ge_epoch e, const ge_leap_source *leaps);
/* Date civile (UTC, ou temps GPS pour ge_epoch_to_gps_civil). */
typedef struct {
    int64_t y;
    uint32_t m, d, h, min;
    double s;
} ge_civil;
ge_civil ge_epoch_to_utc(ge_epoch e, const ge_leap_source *leaps);
ge_civil ge_epoch_to_gps_civil(ge_epoch e);
ge_epoch ge_epoch_from_gps_civil(int64_t y, uint32_t m, uint32_t d, uint32_t h, uint32_t min, double s);
ge_epoch ge_epoch_from_glonass_tod(double tod_s, ge_epoch near, const ge_leap_source *leaps);
double ge_epoch_to_glonass_tod(ge_epoch e, const ge_leap_source *leaps);
ge_epoch ge_epoch_add_secs(ge_epoch e, double dt);
double ge_epoch_diff(ge_epoch a, ge_epoch b);
double ge_epoch_mjd_utc(ge_epoch e);
double ge_epoch_julian_centuries_tt(ge_epoch e);
double ge_epoch_gmst(ge_epoch e);
/* `PartialOrd` dérivé : -1, 0, 1, ou 2 si incomparable (fraction NaN). */
int ge_epoch_partial_cmp(ge_epoch a, ge_epoch b);
/* `Display` : « AAAA-MM-JJThh:mm:ss.sssZ » (UTC, source globale). Rend la longueur complète,
 * écrit au plus cap-1 octets puis un NUL (comme snprintf). */
size_t ge_epoch_format(ge_epoch e, char *out, size_t cap);

#endif
