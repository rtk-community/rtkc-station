/* Sémantique Rust des flottants employée par les modules du lot 2c (en-tête interne). */
#ifndef GE_RSX_H
#define GE_RSX_H

#include <math.h>
#include <stdint.h>

#include "c_port/compat.h"

#define GE_PI 3.141592653589793
#define GE_TAU 6.283185307179586
#define GE_FRAC_PI_2 1.5707963267948966

/* `f64::rem_euclid`. */
static inline double ge_rem_euclid_f(double x, double rhs)
{
    double r = fmod(x, rhs);
    return r < 0.0 ? r + fabs(rhs) : r;
}

/* `f64::to_radians` / `to_degrees` (même expression que la bibliothèque standard). */
static inline double ge_rad(double x) { return x * (GE_PI / 180.0); }
static inline double ge_deg(double x) { return x * (180.0 / GE_PI); }

/* `f64::clamp` (bornes supposées ordonnées ; NaN reste NaN). */
static inline double ge_clampf(double x, double lo, double hi)
{
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    return x;
}

/* `f64::fract` : x − trunc(x). */
static inline double ge_fract(double x) { return x - trunc(x); }

/* Vrai si les bits sont ceux d'un NaN. */
static inline bool ge_isnan(double x) { return isnan(x); }

/* `usize::div_ceil`. */
static inline size_t ge_div_ceil(size_t a, size_t b) { return a / b + (a % b != 0); }

#endif
