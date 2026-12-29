/*
 * Dates que serde lit et écrit dans les corps JSON du hub : horodate (crates/horodate, sur
 * time), qui garde les formats de chrono 0.4.45 au même octet près :
 *   - lecture de DateTime<Utc> par serde (DateTime<FixedOffset>::from_str, c'est-à-dire
 *     parse_rfc3339_relaxed, puis with_timezone(&Utc)) ;
 *   - écriture par serde (to_rfc3339_opts(SecondsFormat::AutoSi, true)) ;
 *   - to_rfc3339_opts(SecondsFormat::Secs, true), format("%d/%m %H:%M").
 * Un instant est (secondes depuis 1970, nanosecondes de 0 à 999 999 999) : une seconde
 * intercalaire (:60) est lue 59,999999999 (seule différence connue d'horodate avec chrono).
 */
#ifndef MH_CHRONO_H
#define MH_CHRONO_H

#include <stddef.h>
#include <stdint.h>

#include "compat.h"

/* nullptr et l'instant si le texte se lit ; sinon le texte de ParseError (« input contains
 * invalid characters »…). `s` : UTF-8 valide. */
NODISCARD const char *mh_chrono_parse(const char *s, size_t n, int64_t *secs, int32_t *nanos);
/* Serialize de DateTime<Utc> (AutoSi, « Z »). Faux hors de la plage de chrono. */
NODISCARD bool mh_chrono_ser(int64_t secs, int32_t nanos, char out[64]);
/* to_rfc3339_opts(SecondsFormat::Secs, true). */
NODISCARD bool mh_chrono_secs(int64_t secs, int32_t nanos, char out[64]);
/* format("%d/%m %H:%M") si `day`, sinon format("%H:%M"). */
void mh_chrono_dm_hm(int64_t secs, int32_t nanos, bool day, char out[32]);
/* Texte lu par PostgreSQL (timestamptz) pour l'instant que sqlx enverrait (microsecondes,
 * arrondi vers le bas) ; faux hors de la plage de PostgreSQL. */
NODISCARD bool mh_chrono_pg(int64_t secs, int32_t nanos, char out[64]);
/* Horodatage texte de PostgreSQL (UTC) en instant ; faux s'il ne se lit pas. */
NODISCARD bool mh_chrono_from_pg(const char *pg, int64_t *secs, int32_t *nanos);

/* Bornes de chrono (NaiveDate : années -262143 à 262142 en UTC). */
#define MH_CHRONO_MIN_YEAR (-262143)
#define MH_CHRONO_MAX_YEAR 262142

void mh_civil_from_days(int64_t z, int64_t *y, int64_t *m, int64_t *d);
int64_t mh_days_from_civil(int64_t y, int64_t m, int64_t d);

#endif
