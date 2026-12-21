/*
 * Repères de référence (port de crates/gnss-engine/src/frames.rs, sans le sous-module rtcm) :
 * ITRF2020 ↔ ETRF2000 (EPSG 10586, Helmert à 14 paramètres).
 */
#ifndef GE_FRAMES_H
#define GE_FRAMES_H

#include <stddef.h>

#include "gnss_engine/ge_time.h"

typedef enum { GE_FRAME_ITRF2020 = 0, GE_FRAME_ETRF2000 = 1 } ge_ref_frame;

/* `RefFrame::parse` : GC_OK, GC_NONE (nom inconnu), GC_ERR_NULL. */
[[nodiscard]] int ge_ref_frame_parse(const char *s, size_t n, ge_ref_frame *out);
/* `RefFrame::name` ; nullptr pour une valeur hors énumération. */
const char *ge_ref_frame_name(ge_ref_frame f);
/* `from_itrf2020` / `to_itrf2020` (t : époque de la mesure). Une valeur hors énumération
 * recopie p. */
void ge_ref_frame_from_itrf2020(ge_ref_frame f, const double p[3], ge_epoch t, double out[3]);
void ge_ref_frame_to_itrf2020(ge_ref_frame f, const double p[3], ge_epoch t, double out[3]);
/* Année décimale UTC. */
double ge_decimal_year(ge_epoch t);
void ge_itrf2020_to_etrf2000(const double p[3], double year, double out[3]);
void ge_etrf2000_to_itrf2020(const double p[3], double year, double out[3]);

/* Lot 2d (pour frames::rtcm) : milliseconde d'arc en radians (`MAS`), paramètres ITRF2020 →
 * ETRF2000 à l'année `year` (`params` : translations m, rotations rad, échelle) et similitude
 * « position vector » (`helmert`). */
#define GE_FRAMES_MAS (1e-3 / 3600.0 * 3.141592653589793 / 180.0)
void ge_frames_params(double year, double t[3], double r[3], double *d);
void ge_frames_helmert(const double p[3], const double t[3], const double r[3], double d, double out[3]);

#endif
