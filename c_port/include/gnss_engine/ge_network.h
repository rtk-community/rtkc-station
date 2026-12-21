/*
 * Ajustement réseau des positions de stations par lignes de base (port de
 * crates/gnss-engine/src/network.rs) : gradient conjugué préconditionné par la diagonale,
 * repondération danoise des pseudo-observations « station immobile », composantes connexes.
 */
#ifndef GE_NETWORK_H
#define GE_NETWORK_H

#include <stddef.h>

#include "gnss_codec/gc_common.h"

/* `Link` : u[to] − u[from] = l (ECEF, m), écart-type par composante `sigma` (m). */
typedef struct {
    size_t from, to;
    double l[3];
    double sigma;
} ge_link;

/* `NetworkConfig` (ge_network_config_default : 0,01 m ; 0,003 m ; k = 2,5 ; 20 tours). */
typedef struct {
    double sigma_prior, min_link_sigma, k;
    size_t max_iter;
} ge_network_config;

typedef struct {
    double u[3];
    double prior_weight;
    size_t n_links, component_size;
    bool identifiable;
} ge_station_result;

/* `NetworkResult` : `link_residuals` dans l'ordre des lignes retenues (celles dont les
 * extrémités sont valides et distinctes et l'écart fini). */
typedef struct {
    ge_station_result *stations;
    size_t n_stations;
    double *link_residuals;
    size_t n_link_residuals;
    size_t iterations;
} ge_network_result;

void ge_network_config_default(ge_network_config *c);
/* `adjust(n, links, cfg)`. GC_ERR_NOMEM possible ; `links` peut être nullptr si nl vaut 0. */
[[nodiscard]] int ge_network_adjust(size_t n, const ge_link *links, size_t nl, const ge_network_config *cfg,
                                    ge_network_result *out);
void ge_network_result_free(ge_network_result *r);

#endif
