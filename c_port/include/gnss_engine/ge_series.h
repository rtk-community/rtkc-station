/*
 * Séries temporelles de positions journalières (port de crates/gnss-engine/src/series.rs) :
 * vitesse robuste (Huber, échelle par l'écart médian absolu), sauts par segmentation binaire,
 * points aberrants.
 */
#ifndef GE_SERIES_H
#define GE_SERIES_H

#include <stddef.h>

#include "gnss_codec/gc_common.h"

/* `DailyPoint` : MJD, écart Est/Nord/Haut (m), écarts-types (m, inutilisés par l'analyse). */
typedef struct {
    double mjd;
    double enu[3];
    double sigma[3];
} ge_daily_point;

/* `SeriesConfig` (ge_series_config_default : 5 jours, 6 σ, 3 mm, 5 σ, 5 sauts). */
typedef struct {
    size_t min_side;
    double step_sigma, step_min_m, outlier_sigma;
    size_t max_steps;
} ge_series_config;

typedef struct {
    double mjd;
    double delta_enu[3];
    double significance;
} ge_step;

typedef struct {
    size_t n;
    double span_days;
    double velocity[3], velocity_sigma[3];
    ge_step *steps;
    size_t n_steps;
    double *outliers;
    size_t n_outliers;
    double scatter[3], last_level[3];
} ge_series_analysis;

void ge_series_config_default(ge_series_config *c);
/* `analyse(points, cfg)` : GC_OK et *out, GC_NONE (moins de trois jours à composantes finies, ou
 * ajustement impossible), GC_ERR_NOMEM. `points` peut être nullptr si n vaut 0. */
[[nodiscard]] int ge_series_analyse(const ge_daily_point *points, size_t n, const ge_series_config *cfg,
                                    ge_series_analysis *out);
void ge_series_analysis_free(ge_series_analysis *a);

#endif
