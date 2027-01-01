/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Ce fichier seul est compilé avec VFPv4 sur ARM 32 bits. Le test du processeur
 * est dans cp_linalg.c, compilé pour la cible de base. */
#include <math.h>
#include <stddef.h>

#if defined(__arm__) && defined(__linux__)
double cp_fma_arm(const double *x, size_t pas, const double *y, size_t n);
__attribute__((noinline)) double cp_fma_arm(const double *x, size_t pas, const double *y, size_t n)
{
    double s = 0.0;
    for (size_t i = 0; i < n; ++i) s = fma(x[i * pas], y[i], s);
    return s;
}
#endif
