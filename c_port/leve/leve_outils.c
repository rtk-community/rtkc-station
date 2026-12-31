/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Fonctions pures du levé absolu et du PPP en direct : voir leve_outils.h. */
#include "leve_outils.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "text.h"

#include "gnss_engine/ge_frames.h"
#include "gnss_engine/ge_models.h"

#include "mh_common.h"

bool mh_survey_is_null_antenna(const char *a, size_t n)
{
	size_t pos = 0, ws, wl;
	if (!mh_next_word(a, n, &pos, &ws, &wl))
		return true;
	char w[16];
	if (wl >= sizeof w)
		return false;
	for (size_t i = 0; i < wl; i++) {
		char c = a[ws + i];
		w[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
	}
	w[wl] = '\0';
	return !strcmp(w, "ADVNULLANTENNA") || !strcmp(w, "NONE") || !strcmp(w, "UNKNOWN");
}

/* ---- qualité d'une solution ---- */

static double sigma_h(const ge_ppp_solution *s)
{
	return sqrt(s->sigma_enu[0] * s->sigma_enu[0] + s->sigma_enu[1] * s->sigma_enu[1]);
}

bool mh_ppp_solid_fix(const ge_ppp_solution *s)
{
	double sh = sigma_h(s);
	return s->fixed && sh < 0.02 && s->sigma_enu[2] < 0.05;
}

const char *mh_ppp_status_of(const ge_ppp_solution *s)
{
	double sh = sigma_h(s);
	if (mh_ppp_solid_fix(s))
		return "fixed";
	return sh < 0.1 ? "float" : "converging";
}

void mh_ppp_offset_enu(const double pos[3], const double reference[3], double out[3])
{
	ge_geodetic g = ge_geodetic_from_ecef(reference);
	double d[3];
	ge_sub(pos, reference, d);
	ge_geodetic_to_enu(&g, d, out);
}

void mh_ppp_mean_push(mh_ppp_mean *m, const double p[3])
{
	for (int k = 0; k < 3; k++)
		m->sum[k] += p[k];
	m->n++;
}

bool mh_ppp_mean_value(const mh_ppp_mean *m, double out[3])
{
	if (m->n <= 0)
		return false;
	double n = (double)m->n;
	for (int k = 0; k < 3; k++)
		out[k] = m->sum[k] / n;
	return true;
}

void mh_fmt_fixed(mh_buf *o, double v, int prec, bool plus)
{
	if (isnan(v))
		mh_buf_puts(o, "NaN");
	else if (isinf(v))
		mh_buf_puts(o, v > 0 ? (plus ? "+inf" : "inf") : "-inf");
	else
		mh_buf_putf(o, plus ? "%+.*f" : "%.*f", prec, v);
}

const ge_antex *mh_ppp_ssr_sat_antex(const ge_antex *atx)
{
	const char *v = getenv("PPP_SSR_SAT_PCV");
	return v && !strcmp(v, "1") ? atx : nullptr;
}
