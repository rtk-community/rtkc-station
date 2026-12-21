/*
 * Position autonome en code GPS/Galileo sans corrections (port de
 * crates/gnss-engine/src/spp.rs) : combinaison sans ionosphère, moindres carrés par SVD,
 * élimination itérative du plus grand résidu. Diagnostic seulement.
 */
#ifndef GE_SPP_H
#define GE_SPP_H

#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_obs.h"

typedef struct {
    double pos[3];
    size_t n_sats;
    double rms_m;
    bool iono_free;
} ge_spp_solution;

/* `solve(e, nav, approx)` (approx nullptr : None) : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_spp_solve(const ge_epoch_obs *e, const ge_nav_store *nav, const double *approx,
                               ge_spp_solution *out);

#endif
