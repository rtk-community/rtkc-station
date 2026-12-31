/*
 * Fournisseurs d'états satellites (port de crates/gnss-engine/src/provider.rs) : éphémérides
 * radiodiffusées (avec ou sans retards de groupe) et SSR (avec repli éventuel sur le
 * radiodiffusé). Le trait `SatProvider` devient une structure à variante.
 */
#ifndef GE_PROVIDER_H
#define GE_PROVIDER_H

#include "gnss_engine/ge_ssr.h"

struct ge_antex;

typedef enum { GE_BIAS_PRODUCTS = 0, GE_BIAS_BROADCAST, GE_BIAS_NONE } ge_bias_source;

typedef enum { GE_PROVIDER_BROADCAST = 0, GE_PROVIDER_SSR, GE_PROVIDER_CUSTOM } ge_provider_kind;

/* Lot 2c : fournisseur quelconque (vérité du simulateur, produits précis) par une table de
 * fonctions ; `sat_pco_delta` peut être nullptr (méthode par défaut du trait : None), `sat_pcv` aussi
 * (pas de variation : ligne de base, simulateur). */
typedef struct {
    int (*sat_state)(const void *ctx, gc_sat sat, ge_epoch t_tx, ge_sat_state *out);
    int (*code_bias)(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *out);
    int (*phase_bias)(const void *ctx, gc_sat sat, gc_signal sig, ge_epoch t, double *bias, bool *integer);
    int (*sat_pco_delta)(const void *ctx, gc_sat sat, uint8_t band, ge_epoch t_tx, double out[3]);
    int (*sat_pcv)(const void *ctx, gc_sat sat, uint8_t band, ge_epoch t_tx, const double sat_pos[3],
                   const double rcv_pos[3], double *out);
    int (*glo_channel)(const void *ctx, gc_sat sat, int8_t *out);
    const char *name; /* UTF-8, statique */
} ge_sat_provider_vt;

/* `BroadcastProvider { nav, bias }` ou `SsrProvider { nav, ssr, fallback_broadcast }`. */
typedef struct {
    ge_provider_kind kind;
    const ge_nav_store *nav;
    ge_bias_source bias;          /* radiodiffusé */
    const ge_ssr_store *ssr;      /* SSR */
    bool fallback_broadcast;      /* SSR */
    const ge_sat_provider_vt *vt; /* quelconque */
    const void *ctx;              /* quelconque */
    const struct ge_antex *sat_antex; /* SSR : table des antennes de satellite pour `ge_provider_sat_pcv`
                                       * (nullptr : variation non appliquée) */
} ge_sat_provider;

[[nodiscard]] int ge_provider_sat_state(const ge_sat_provider *p, gc_sat sat, ge_epoch t_tx, ge_sat_state *out);
[[nodiscard]] int ge_provider_code_bias(const ge_sat_provider *p, gc_sat sat, gc_signal sig, ge_epoch t, double *out);
/* (biais, indicateur entier). */
[[nodiscard]] int ge_provider_phase_bias(const ge_sat_provider *p, gc_sat sat, gc_signal sig, ge_epoch t,
                                         double *bias, bool *integer);
/* Méthode par défaut du trait : toujours GC_NONE. */
[[nodiscard]] int ge_provider_sat_pco_delta(const ge_sat_provider *p, gc_sat sat, uint8_t band, ge_epoch t_tx,
                                            double out[3]);
/* Variation du centre de phase de l'antenne du satellite (m), à ajouter à la distance calculée, code et
 * phase ; propre au C (le Rust ne l'applique pas). GC_NONE : pas de table, satellite absent de la table à
 * cette date, ou fournisseur sans variation ; rien n'est alors ajouté. */
[[nodiscard]] int ge_provider_sat_pcv(const ge_sat_provider *p, gc_sat sat, uint8_t band, ge_epoch t_tx,
                                      const double sat_pos[3], const double rcv_pos[3], double *out);
[[nodiscard]] int ge_provider_glo_channel(const ge_sat_provider *p, gc_sat sat, int8_t *out);
/* « radiodiffusé » ou « SSR » (UTF-8, statique). */
const char *ge_provider_name(const ge_sat_provider *p);

#endif
