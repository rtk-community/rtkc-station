/*
 * Surveillance des bases par leurs voisines (port de crates/gnss-engine/src/bases.rs) : le cœur
 * réseau détecte seul une base dont l'antenne a bougé. Variation d'une époque à l'autre sur
 * chaque liaison (moindres carrés d'un décalage et d'une horloge par constellation), saut commun
 * à au moins `liaisons_min` liaisons, confirmation par la marche des niveaux et l'ajustement du
 * réseau, mise de côté, retour, nouvelle position proposée, suivi perdu.
 */
#ifndef GE_BASES_H
#define GE_BASES_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_common.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_netrtk.h"
#include "gnss_engine/ge_time.h"

/* `ReglagesBases` (+ `Default` : ge_reglages_bases_default). */
typedef struct {
    double saut_m;
    size_t liaisons_min;
    double travers, maintien_s, maintien_m, maintien_rapide_m;
    int64_t rapide_s;
    double trou_max_s, attente_max_s, calme_s, stable_s, retour_part;
} ge_reglages_bases;
void ge_reglages_bases_default(ge_reglages_bases *r);

/* `EvenementBase`. `saut_m` (est, nord, haut) pour Ecartee et NouvellePosition ; `repere`
 * (ECEF) pour NouvellePosition seulement. */
typedef enum {
    GE_EV_ECARTEE = 0,
    GE_EV_REVENUE = 1,
    GE_EV_NOUVELLE_POSITION = 2,
    GE_EV_REINTEGREE = 3,
    GE_EV_SUIVI_PERDU = 4
} ge_evenement_kind;
typedef struct {
    ge_evenement_kind kind;
    ge_epoch t;
    size_t base;
    double saut_m[3];
    double repere[3];
} ge_evenement_base;

/* `Variation` : `has_d` faux = `d_m: None`. */
typedef struct {
    size_t lien, a, b;
    bool has_d;
    double d_m[3];
} ge_variation;

/* `SurveillanceBases` : structure opaque, allouée par ge_surveillance_bases_new. */
typedef struct ge_surveillance_bases ge_surveillance_bases;

/* `SurveillanceBases::new`. GC_OK, GC_ERR_NULL, GC_ERR_NOMEM. */
[[nodiscard]] int ge_surveillance_bases_new(ge_surveillance_bases **out, size_t n_bases, const ge_reglages_bases *r);
void ge_surveillance_bases_free(ge_surveillance_bases *s);
/* `reglages()`. */
const ge_reglages_bases *ge_surveillance_bases_reglages(const ge_surveillance_bases *s);
/* `ecartee(base)` (faux pour une base inconnue ou s nul). */
bool ge_surveillance_bases_ecartee(const ge_surveillance_bases *s, size_t base);
/* `zone_ecartee(bases)`. */
bool ge_surveillance_bases_zone_ecartee(const ge_surveillance_bases *s, const size_t *bases, size_t n);
/* `variations(core, ep, nav, t)` : tableau alloué (*out, *n), à libérer par free. */
[[nodiscard]] int ge_surveillance_bases_variations(ge_surveillance_bases *s, const ge_net_core *core,
                                                   const ge_net_epoch *ep, const ge_nav_store *nav, ge_epoch t,
                                                   ge_variation **out, size_t *n);
/* `avancer(t, variations, reperes)` : événements alloués (*out, *n), à libérer par free.
 * `reperes` : n_reperes positions ECEF (peut être nul si n_reperes vaut 0). */
[[nodiscard]] int ge_surveillance_bases_avancer(ge_surveillance_bases *s, ge_epoch t, const ge_variation *v, size_t nv,
                                                const double (*reperes)[3], size_t n_reperes, ge_evenement_base **out,
                                                size_t *n);
/* `noter(core, ep, nav, t)` : variations puis avancer avec les repères du cœur. */
[[nodiscard]] int ge_surveillance_bases_noter(ge_surveillance_bases *s, const ge_net_core *core, const ge_net_epoch *ep,
                                              const ge_nav_store *nav, ge_epoch t, ge_evenement_base **out, size_t *n);
/* `position_appliquee(base, t)`. */
void ge_surveillance_bases_position_appliquee(ge_surveillance_bases *s, size_t base, ge_epoch t);

#endif
