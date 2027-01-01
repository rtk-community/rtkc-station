/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * Fonctions pures communes au levé absolu et au PPP en direct, sans base de données ni réseau. Le hub et la
 * Station compilent ce fichier tel quel (docs/hub-c/leve-partage.md). Chaque fonction
 * porte le nom de la fonction Rust qu'elle reproduit.
 */
#ifndef MH_LEVE_OUTILS_H
#define MH_LEVE_OUTILS_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"
#include "compat.h"
#include "gnss_engine/ge_ppp.h"
#include "gnss_engine/ge_products.h"

/* survey::is_null_antenna(a) : premier mot vide, ADVNULLANTENNA, NONE ou UNKNOWN. */
NODISCARD bool mh_survey_is_null_antenna(const char *a, size_t n);
/* ppp::solid_fix, ppp::status_of, ppp::offset_enu. */
NODISCARD bool mh_ppp_solid_fix(const ge_ppp_solution *s);
const char *mh_ppp_status_of(const ge_ppp_solution *s);
void mh_ppp_offset_enu(const double pos[3], const double reference[3], double out[3]);

/* Mean. */
typedef struct {
	double sum[3];
	int64_t n;
} mh_ppp_mean;
void mh_ppp_mean_push(mh_ppp_mean *m, const double p[3]);
NODISCARD bool mh_ppp_mean_value(const mh_ppp_mean *m, double out[3]);

/* format!("{:.P}") et format!("{:+.P}") d'un f64 (NaN, inf comme Rust). */
void mh_fmt_fixed(mh_buf *out, double v, int prec, bool plus);

/* Table à donner au fournisseur SSR pour la variation du centre de phase des satellites : `atx` si
 * PPP_SSR_SAT_PCV vaut « 1 », sinon nullptr (défaut : comme avant). Les produits précis l'appliquent
 * toujours. */
const ge_antex *mh_ppp_ssr_sat_antex(const ge_antex *atx);

#endif
