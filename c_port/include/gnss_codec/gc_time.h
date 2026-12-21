/* Échelles de temps GNSS et latence d'un flux. Port de `time.rs`. */
#ifndef GC_TIME_H
#define GC_TIME_H

#include "gc_common.h"
#include "gc_msm.h"

/* GPS − UTC par défaut (s). */
#define GC_GPS_UTC_LEAP_S 18

/* Saut appris des signaux : minuit UTC (s Unix) et GPS − UTC à partir de là. */
typedef struct {
    int64_t start_unix_s;
    int64_t leap_s;
} gc_leap;

/* `set_signal_leaps` : remplace la table (copiée puis triée). Une table vide libère la
 * mémoire. GC_ERR_NOMEM si la copie est impossible (table précédente conservée).
 * Écart assumé : la version Rust protège la table par un RwLock ; ici l'appelant sérialise les
 * appels à gc_set_signal_leaps avec les lectures (C11 n'impose pas <threads.h>). */
[[nodiscard]] int gc_set_signal_leaps(const gc_leap *leaps, size_t n);

/* `gps_utc_leap_s(unix_ms)`. */
int64_t gc_gps_utc_leap_s(int64_t unix_ms);
/* `current_gps_utc_leap_s()`. */
int64_t gc_current_gps_utc_leap_s(void);
/* `gps_tow_ms(unix_ms)`. */
int64_t gc_gps_tow_ms(int64_t unix_ms);
/* `gps_week(unix_ms)`. */
int64_t gc_gps_week(int64_t unix_ms);
/* `latency_ms` : GC_OK (*out) ; GC_ERR_NULL. (La version Rust rend toujours Some.) */
[[nodiscard]] int gc_latency_ms(const gc_msm_epoch *epoch, int64_t now_unix_ms, int64_t *out);
/* `now_unix_ms()` (horloge système, `timespec_get`). */
int64_t gc_now_unix_ms(void);

#endif
