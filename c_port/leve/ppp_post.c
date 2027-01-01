/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * `gnss-ppp post` : post-traitement PPP de fichiers (port de crates/hub/src/bin/gnss_ppp.rs,
 * fonctions post, parse_post_args, parse_systems, parse_mode, merge_sp3, merge_clk, merge_bia,
 * read_rtcm, epoch_out, utc_string, ocean_loading, receiver_calibration, no_radome_note).
 *
 * Même ordre des lectures et des contrôles que le Rust, donc même première erreur ; mêmes
 * messages sur la sortie d'erreur ; résumé JSON et fichiers CSV/JSON au même octet près (seul
 * `elapsed_s`, la durée du calcul, diffère par nature).
 */
#include "ppp_post.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "json.h"
#include "leve_controle.h"
#include "leve_outils.h"
#include "ppp_cli.h"
#include "text.h"

#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_stream.h"

#include "gnss_codec/gc_geo.h"

#include "mh_common.h"

/* ------------------------------------------------------------------ arguments */

typedef struct {
	const char **v;
	size_t n, cap;
} strv;

static int strv_push(strv *s, const char *x)
{
	if (s->n == s->cap) {
		size_t c = s->cap ? s->cap * 2 : 4;
		const char **p = realloc(s->v, c * sizeof *p);
		if (!p)
			return -1;
		s->v = p;
		s->cap = c;
	}
	s->v[s->n++] = x;
	return 0;
}

typedef struct {
	strv obs, nav, sp3, clk, bia, atx;
	const char *rtcm, *blq, *blq_station, *antenna, *mode, *systems, *csv, *json;
	bool has_pole, has_arp_height, has_near, has_ar, ar, has_elev, has_ref, has_start, has_end, has_dec, quiet, sat_antennas;
	double pole[2], arp_height, elev, ref[3], start, end, dec;
	ge_epoch near;
} post_args;

static void args_free(post_args *p)
{
	free(p->obs.v);
	free(p->nav.v);
	free(p->sp3.v);
	free(p->clk.v);
	free(p->bia.v);
	free(p->atx.v);
}

/* parse_pole : « xp,yp » en secondes d'arc, |valeur| ≤ 1. */
static int parse_pole(const char *s, double out[2], char *err, size_t el)
{
	size_t n = strlen(s), k = 0, a = 0;
	double v[2] = {0};
	bool fin = true;
	for (size_t i = 0; i <= n; i++) {
		if (i < n && s[i] != ',')
			continue;
		size_t ts, tl;
		mh_trim_unicode(s + a, i - a, &ts, &tl);
		double x;
		if (mh_cli_f64n(s + a + ts, tl, &x, err, el) != 0)
			return -1;
		if (k < 2)
			v[k] = x;
		if (!(isfinite(x) && fabs(x) <= 1.0))
			fin = false;
		k++;
		a = i + 1;
	}
	if (!(k == 2 && fin)) {
		snprintf(err, el, "--pole attend xp,yp en secondes d'arc (|valeur| ≤ 1) : %s", s);
		return -1;
	}
	out[0] = v[0];
	out[1] = v[1];
	return 0;
}

static int parse_post_args(int argc, char **a, post_args *p, char *err, size_t el)
{
	memset(p, 0, sizeof *p);
	for (int i = 0; i < argc; i++) {
		const char *o = a[i];
		const char *v = nullptr;
#define VAL()                                                                                                          \
	do {                                                                                                           \
		if (i + 1 >= argc) {                                                                                   \
			snprintf(err, el, "valeur manquante après %s", a[i]);                                          \
			return -1;                                                                                     \
		}                                                                                                      \
		v = a[++i];                                                                                            \
	} while (0)
#define PUSH(lst)                                                                                                      \
	do {                                                                                                           \
		VAL();                                                                                                 \
		if (strv_push(&p->lst, v) != 0) {                                                                      \
			mh_cli_ioerr(ENOMEM, err, el);                                                                 \
			return -1;                                                                                     \
		}                                                                                                      \
	} while (0)
#define F64(dst, flag)                                                                                                 \
	do {                                                                                                           \
		VAL();                                                                                                 \
		if (mh_cli_f64(v, &(dst), err, el) != 0)                                                               \
			return -1;                                                                                     \
		flag = true;                                                                                           \
	} while (0)
		if (!strcmp(o, "--obs"))
			PUSH(obs);
		else if (!strcmp(o, "--rtcm")) {
			VAL();
			p->rtcm = v;
		} else if (!strcmp(o, "--nav"))
			PUSH(nav);
		else if (!strcmp(o, "--sp3"))
			PUSH(sp3);
		else if (!strcmp(o, "--clk"))
			PUSH(clk);
		else if (!strcmp(o, "--bia"))
			PUSH(bia);
		else if (!strcmp(o, "--atx"))
			PUSH(atx);
		else if (!strcmp(o, "--blq")) {
			VAL();
			p->blq = v;
		} else if (!strcmp(o, "--blq-station")) {
			VAL();
			p->blq_station = v;
		} else if (!strcmp(o, "--pole")) {
			VAL();
			if (parse_pole(v, p->pole, err, el) != 0)
				return -1;
			p->has_pole = true;
		} else if (!strcmp(o, "--antenna")) {
			VAL();
			p->antenna = v;
		} else if (!strcmp(o, "--arp-height"))
			F64(p->arp_height, p->has_arp_height);
		else if (!strcmp(o, "--near")) {
			double t;
			F64(t, p->has_near);
			p->near = ge_epoch_from_unix_utc(t, nullptr);
		} else if (!strcmp(o, "--mode")) {
			VAL();
			p->mode = v;
		} else if (!strcmp(o, "--ar")) {
			p->has_ar = true;
			p->ar = true;
		} else if (!strcmp(o, "--no-ar")) {
			p->has_ar = true;
			p->ar = false;
		} else if (!strcmp(o, "--systems")) {
			VAL();
			p->systems = v;
		} else if (!strcmp(o, "--elev"))
			F64(p->elev, p->has_elev);
		else if (!strcmp(o, "--ref")) {
			VAL();
			if (mh_cli_xyz(v, p->ref, err, el) != 0)
				return -1;
			p->has_ref = true;
		} else if (!strcmp(o, "--start"))
			F64(p->start, p->has_start);
		else if (!strcmp(o, "--end"))
			F64(p->end, p->has_end);
		else if (!strcmp(o, "--decimate"))
			F64(p->dec, p->has_dec);
		else if (!strcmp(o, "--csv")) {
			VAL();
			p->csv = v;
		} else if (!strcmp(o, "--json")) {
			VAL();
			p->json = v;
		} else if (!strcmp(o, "--quiet"))
			p->quiet = true;
		else if (!strcmp(o, "--sat-antennas")) /* propre au C : levé absolu (leve_calcul.c) */
			p->sat_antennas = true;
		else {
			snprintf(err, el, "option inconnue : %s", o);
			return -1;
		}
#undef F64
#undef PUSH
#undef VAL
	}
	if (p->obs.n == 0 && !p->rtcm) {
		snprintf(err, el, "--obs <rinex> ou --rtcm <fichier> requis");
		return -1;
	}
	return 0;
}

/* Morceau suivant de `s` coupé aux virgules (split(',')) : faux après le dernier. */
static bool next_piece(const char *s, size_t n, size_t *pos, bool *done, size_t *a, size_t *l)
{
	if (*done)
		return false;
	size_t i = *pos;
	while (i < n && s[i] != ',')
		i++;
	*a = *pos;
	*l = i - *pos;
	if (i >= n)
		*done = true;
	else
		*pos = i + 1;
	return true;
}

int mh_ppp_parse_systems(const char *s, gc_constellation *out, size_t cap, size_t *n_out, char *err, size_t el)
{
	size_t n = strlen(s), pos = 0, a, l, k = 0;
	bool done = false;
	while (next_piece(s, n, &pos, &done, &a, &l)) {
		size_t ts, tl;
		mh_trim_unicode(s + a, l, &ts, &tl);
		const char *c = s + a + ts;
		gc_constellation sys;
		if (tl == 1 && *c == 'G')
			sys = GC_GPS;
		else if (tl == 1 && *c == 'E')
			sys = GC_GALILEO;
		else if (tl == 1 && *c == 'R')
			sys = GC_GLONASS;
		else if (tl == 1 && *c == 'C')
			sys = GC_BEIDOU;
		else if (tl == 1 && *c == 'J')
			sys = GC_QZSS;
		else {
			snprintf(err, el, "constellation inconnue : %.*s", (int)tl, c);
			return -1;
		}
		if (k < cap)
			out[k] = sys;
		k++;
	}
	*n_out = k < cap ? k : cap;
	return 0;
}

static int parse_mode(const char *s, ge_pos_mode *m, char *err, size_t el)
{
	memset(m, 0, sizeof *m);
	if (!strcmp(s, "static"))
		m->kind = GE_POS_STATIC;
	else if (!strcmp(s, "kinematic")) {
		m->kind = GE_POS_KINEMATIC;
		m->q = 1.0;
	} else if (!strncmp(s, "kinematic=", 10)) {
		m->kind = GE_POS_KINEMATIC;
		if (mh_cli_f64(s + 10, &m->q, err, el) != 0)
			return -1;
	} else if (!strncmp(s, "fixed=", 6)) {
		m->kind = GE_POS_FIXED;
		if (mh_cli_xyz(s + 6, m->fixed, err, el) != 0)
			return -1;
	} else {
		snprintf(err, el, "mode inconnu : %s", s);
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------ époques */

typedef struct {
	ge_epoch_obs *v;
	size_t n, cap;
} epochs;

static int epochs_push(epochs *e, ge_epoch_obs *o)
{
	if (e->n == e->cap) {
		size_t c = e->cap ? e->cap * 2 : 256;
		ge_epoch_obs *p = realloc(e->v, c * sizeof *p);
		if (!p)
			return -1;
		e->v = p;
		e->cap = c;
	}
	e->v[e->n++] = *o; /* pris en charge */
	return 0;
}

static void epochs_free(epochs *e)
{
	for (size_t i = 0; i < e->n; i++)
		ge_epoch_obs_free(&e->v[i]);
	free(e->v);
	e->v = nullptr;
	e->n = e->cap = 0;
}

/* sort_by(|a, b| a.t.diff(b.t).total_cmp(&0.0)) : tri stable (fusion). */
static int cmp_t(ge_epoch a, ge_epoch b)
{
	double d = ge_epoch_diff(a, b);
	return d < 0 ? -1 : d > 0 ? 1 : 0;
}

static void merge_sort_epochs(ge_epoch_obs *v, ge_epoch_obs *tmp, size_t n)
{
	if (n < 2)
		return;
	size_t h = n / 2;
	merge_sort_epochs(v, tmp, h);
	merge_sort_epochs(v + h, tmp, n - h);
	size_t i = 0, j = h, k = 0;
	while (i < h && j < n)
		tmp[k++] = cmp_t(v[j].t, v[i].t) < 0 ? v[j++] : v[i++];
	while (i < h)
		tmp[k++] = v[i++];
	while (j < n)
		tmp[k++] = v[j++];
	memcpy(v, tmp, n * sizeof *v);
}

static int sort_epochs(epochs *e)
{
	if (e->n < 2)
		return 0;
	ge_epoch_obs *tmp = malloc(e->n * sizeof *tmp);
	if (!tmp)
		return -1;
	merge_sort_epochs(e->v, tmp, e->n);
	free(tmp);
	return 0;
}

/* ------------------------------------------------------------------ RTCM */

typedef int (*on_epoch_fn)(void *ctx, ge_epoch_obs *e, const ge_feeder *fd);

/* read_rtcm : `on` reçoit chaque époque (qu'il garde ou libère : 1 = gardée) ; le lecteur final
 * est rendu dans *out (à libérer). */
int mh_ppp_read_rtcm(const char *path, bool has_near, ge_epoch near, on_epoch_fn on, void *ctx, ge_feeder *out,
		     char *err, size_t el)
{
	mh_buf bytes;
	mh_buf_init(&bytes, SIZE_MAX / 2);
	if (mh_cli_read(path, &bytes, err, el) != 0) {
		mh_buf_free(&bytes);
		return -1;
	}
	ge_epoch wall;
	if (has_near)
		wall = near;
	else {
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
		wall = ge_epoch_from_unix_utc((double)ms / 1000.0, nullptr);
	}
	const uint8_t *b = (const uint8_t *)bytes.data;
	size_t n = bytes.len;
	int rc = -1;
	ge_feeder first;
	ge_feeder_new(&first);
	ge_epoch now = wall;
	for (size_t off = 0; off < n; off += 4096) {
		size_t k = n - off < 4096 ? n - off : 4096;
		ge_epoch_obs *got = nullptr;
		size_t ng = 0;
		if (ge_feeder_push(&first, b + off, k, wall, &got, &ng) != GC_OK) {
			ge_feeder_free(&first);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
		bool found = ng > 0;
		if (found)
			now = got[0].t;
		for (size_t i = 0; i < ng; i++)
			ge_epoch_obs_free(&got[i]);
		free(got);
		if (found)
			break;
	}
	ge_feeder_free(&first);
	ge_feeder_replay(out);
	for (size_t off = 0; off < n; off += 4096) {
		size_t k = n - off < 4096 ? n - off : 4096;
		ge_epoch_obs *got = nullptr;
		size_t ng = 0;
		if (ge_feeder_push(out, b + off, k, now, &got, &ng) != GC_OK) {
			ge_feeder_free(out);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
		int bad = 0;
		for (size_t i = 0; i < ng; i++) {
			now = got[i].t;
			int r = bad ? -1 : on(ctx, &got[i], out);
			if (r < 0)
				bad = 1;
			if (r != 1)
				ge_epoch_obs_free(&got[i]);
		}
		free(got);
		if (bad) {
			ge_feeder_free(out);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
	}
	for (;;) {
		ge_epoch_obs e;
		if (!ge_feeder_flush(out, &e))
			break;
		int r = on(ctx, &e, out);
		if (r != 1)
			ge_epoch_obs_free(&e);
		if (r < 0) {
			ge_feeder_free(out);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
	}
	rc = 0;
out:
	mh_buf_free(&bytes);
	return rc;
}

static int keep_all(void *ctx, ge_epoch_obs *e, const ge_feeder *fd)
{
	(void)fd;
	return epochs_push(ctx, e) == 0 ? 1 : -1;
}

static int keep_none(void *ctx, ge_epoch_obs *e, const ge_feeder *fd)
{
	(void)ctx;
	(void)e;
	(void)fd;
	return 0;
}

/* ------------------------------------------------------------------ produits */

static void sp3_series_sort(ge_sp3_series *s)
{
	/* insertion stable : séries courtes et presque triées */
	for (size_t i = 1; i < s->n; i++) {
		ge_sp3_point x = s->v[i];
		size_t j = i;
		while (j > 0 && cmp_t(x.t, s->v[j - 1].t) < 0) {
			s->v[j] = s->v[j - 1];
			j--;
		}
		s->v[j] = x;
	}
}

static int product_text(const char *f, mh_buf *t, char *err, size_t el)
{
	mh_buf_init(t, SIZE_MAX / 2);
	return mh_cli_read_lossy(f, t, err, el);
}

static int merge_sp3(const strv *files, ge_sp3 *out, char *err, size_t el)
{
	bool have = false;
	memset(out, 0, sizeof *out);
	for (size_t i = 0; i < files->n; i++) {
		const char *f = files->v[i];
		mh_buf t;
		if (product_text(f, &t, err, el) != 0) {
			mh_buf_free(&t);
			goto fail;
		}
		ge_sp3 s;
		memset(&s, 0, sizeof s);
		ge_string e = {0};
		int r = ge_parse_sp3(t.data, t.len, &s, &e);
		mh_buf_free(&t);
		if (r != GC_OK) {
			if (r == GC_ERR_DOMAIN)
				snprintf(err, el, "%s : %s", f, e.s ? e.s : "");
			else
				mh_cli_ioerr(ENOMEM, err, el);
			ge_string_free(&e);
			ge_sp3_free(&s);
			goto fail;
		}
		ge_string_free(&e);
		if (!have) {
			*out = s;
			have = true;
			continue;
		}
		for (size_t k = 0; k < s.n_sats; k++) {
			ge_sp3_series *src = &s.sats[k], *dst = nullptr;
			for (size_t q = 0; q < out->n_sats; q++)
				if (out->sats[q].sat.sys == src->sat.sys && out->sats[q].sat.prn == src->sat.prn)
					dst = &out->sats[q];
			if (!dst) {
				if (out->n_sats == out->cap_sats) {
					size_t c = out->cap_sats ? out->cap_sats * 2 : 64;
					ge_sp3_series *p = realloc(out->sats, c * sizeof *p);
					if (!p) {
						ge_sp3_free(&s);
						mh_cli_ioerr(ENOMEM, err, el);
						goto fail;
					}
					out->sats = p;
					out->cap_sats = c;
				}
				dst = &out->sats[out->n_sats++];
				memset(dst, 0, sizeof *dst);
				dst->sat = src->sat;
			}
			for (size_t j = 0; j < src->n; j++) {
				const ge_sp3_point *pt = &src->v[j];
				bool dup = false;
				for (size_t q = 0; q < dst->n && !dup; q++)
					dup = fabs(ge_epoch_diff(dst->v[q].t, pt->t)) < 1e-3;
				if (dup)
					continue;
				if (dst->n == dst->cap) {
					size_t c = dst->cap ? dst->cap * 2 : 128;
					ge_sp3_point *p = realloc(dst->v, c * sizeof *p);
					if (!p) {
						ge_sp3_free(&s);
						mh_cli_ioerr(ENOMEM, err, el);
						goto fail;
					}
					dst->v = p;
					dst->cap = c;
				}
				dst->v[dst->n++] = *pt;
			}
			sp3_series_sort(dst);
		}
		ge_sp3_free(&s);
	}
	if (!have) {
		snprintf(err, el, "aucun SP3");
		return -1;
	}
	return 0;
fail:
	if (have)
		ge_sp3_free(out);
	return -1;
}

/* Dates d'horloge gardées pour un satellite : six jours à la seconde, un mois à cinq secondes. */
#define CLK_DATES_MAX 600000

/* Ajoute à `dst` les dates de `src`, les deux dans l'ordre du temps (ge_parse_clk trie) : une seule passe. À moins d'une
 * milliseconde d'une date déjà gardée, la valeur est laissée : la première lue l'emporte. 0, -1 (mémoire) ou 1 (trop). */
static int clk_reunir(ge_clk_series *dst, const ge_clk_series *src)
{
	if (!src->n)
		return 0;
	size_t cap = dst->n + src->n, i = 0, j = 0, n = 0;
	ge_clk_point *v = malloc(cap * sizeof *v);
	if (!v)
		return -1;
	while (i < dst->n || j < src->n) {
		if (i < dst->n && (j >= src->n || cmp_t(src->v[j].t, dst->v[i].t) >= 0)) {
			v[n++] = dst->v[i++];
			continue;
		}
		const ge_clk_point *pt = &src->v[j++];
		if ((n && fabs(ge_epoch_diff(v[n - 1].t, pt->t)) < 1e-3) || (i < dst->n && fabs(ge_epoch_diff(dst->v[i].t, pt->t)) < 1e-3))
			continue;
		v[n++] = *pt;
	}
	free(dst->v);
	dst->v = v;
	dst->n = n;
	dst->cap = cap;
	return n > CLK_DATES_MAX ? 1 : 0;
}

static int merge_clk(const strv *files, ge_clock_file *out, char *err, size_t el)
{
	memset(out, 0, sizeof *out);
	for (size_t i = 0; i < files->n; i++) {
		const char *f = files->v[i];
		mh_buf t;
		if (product_text(f, &t, err, el) != 0) {
			mh_buf_free(&t);
			goto fail;
		}
		ge_clock_file c;
		memset(&c, 0, sizeof c);
		int r = ge_parse_clk(t.data, t.len, &c);
		mh_buf_free(&t);
		if (r != GC_OK) {
			ge_clock_file_free(&c);
			mh_cli_ioerr(ENOMEM, err, el);
			goto fail;
		}
		for (size_t k = 0; k < c.n_sats; k++) {
			ge_clk_series *src = &c.sats[k], *dst = nullptr;
			for (size_t q = 0; q < out->n_sats; q++)
				if (out->sats[q].sat.sys == src->sat.sys && out->sats[q].sat.prn == src->sat.prn)
					dst = &out->sats[q];
			if (!dst) {
				if (out->n_sats == out->cap_sats) {
					size_t cc = out->cap_sats ? out->cap_sats * 2 : 64;
					ge_clk_series *p = realloc(out->sats, cc * sizeof *p);
					if (!p) {
						ge_clock_file_free(&c);
						mh_cli_ioerr(ENOMEM, err, el);
						goto fail;
					}
					out->sats = p;
					out->cap_sats = cc;
				}
				dst = &out->sats[out->n_sats++];
				memset(dst, 0, sizeof *dst);
				dst->sat = src->sat;
			}
			int f_rc = clk_reunir(dst, src);
			if (f_rc != 0) {
				ge_clock_file_free(&c);
				if (f_rc > 0)
					snprintf(err, el, "%s : trop de dates pour un satellite (plus de %d)", f, CLK_DATES_MAX);
				else
					mh_cli_ioerr(ENOMEM, err, el);
				goto fail;
			}
		}
		ge_clock_file_free(&c);
	}
	return 0;
fail:
	ge_clock_file_free(out);
	return -1;
}

static int merge_bia(const strv *files, ge_bias_file *out, char *err, size_t el)
{
	memset(out, 0, sizeof *out);
	for (size_t i = 0; i < files->n; i++) {
		const char *f = files->v[i];
		mh_buf t;
		if (product_text(f, &t, err, el) != 0) {
			mh_buf_free(&t);
			goto fail;
		}
		ge_bias_file b;
		memset(&b, 0, sizeof b);
		int r = ge_parse_bia(t.data, t.len, &b);
		mh_buf_free(&t);
		if (r != GC_OK) {
			ge_bias_file_free(&b);
			mh_cli_ioerr(ENOMEM, err, el);
			goto fail;
		}
		for (size_t k = 0; k < b.n; k++) {
			ge_osb_series *src = &b.osb[k], *dst = nullptr;
			for (size_t q = 0; q < out->n; q++) {
				ge_osb_series *o = &out->osb[q];
				if (o->sat.sys == src->sat.sys && o->sat.prn == src->sat.prn &&
				    o->sig.band == src->sig.band && o->sig.attr == src->sig.attr && o->phase == src->phase)
					dst = o;
			}
			if (!dst) {
				if (out->n == out->cap) {
					size_t c = out->cap ? out->cap * 2 : 64;
					ge_osb_series *p = realloc(out->osb, c * sizeof *p);
					if (!p) {
						ge_bias_file_free(&b);
						mh_cli_ioerr(ENOMEM, err, el);
						goto fail;
					}
					out->osb = p;
					out->cap = c;
				}
				dst = &out->osb[out->n++];
				memset(dst, 0, sizeof *dst);
				dst->sat = src->sat;
				dst->sig = src->sig;
				dst->phase = src->phase;
			}
			if (src->n) {
				if (dst->n + src->n > dst->cap) {
					size_t c = dst->n + src->n;
					ge_bias_interval *p = realloc(dst->v, c * sizeof *p);
					if (!p) {
						ge_bias_file_free(&b);
						mh_cli_ioerr(ENOMEM, err, el);
						goto fail;
					}
					dst->v = p;
					dst->cap = c;
				}
				memcpy(dst->v + dst->n, src->v, src->n * sizeof *src->v);
				dst->n += src->n;
			}
		}
		ge_bias_file_free(&b);
	}
	return 0;
fail:
	ge_bias_file_free(out);
	return -1;
}

/* ------------------------------------------------------------------ antennes */

void mh_ppp_no_radome_note(const char *qui, const char *antenna_type, size_t tn, const char *used, size_t un,
			   mh_buf *out)
{
	mh_buf_putf(out, "%s « ", qui);
	for (int pass = 0; pass < 2; pass++) {
		const char *s = pass ? used : antenna_type;
		size_t n = pass ? un : tn, pos = 0, ws, wl;
		bool first = true;
		while (mh_next_word(s, n, &pos, &ws, &wl)) {
			if (!first)
				mh_buf_putc(out, ' ');
			mh_buf_put(out, s + ws, wl);
			first = false;
		}
		if (!pass)
			mh_buf_puts(out, " » : radôme absent de l'ANTEX, calibration sans radôme « ");
	}
	mh_buf_puts(out, " » utilisée (écart possible de quelques millimètres, surtout en hauteur)");
}

const ge_antenna_model *mh_ppp_receiver_calibration(const ge_antex *atx, const char *type, size_t tn,
						    const char *serial, size_t sn, const char *qui,
						    ge_antenna_match *how)
{
	const ge_antenna_model *m = ge_antex_receiver_or_no_radome(atx, type, tn, serial, sn, how);
	if (m && *how == GE_ANTENNA_MATCH_NO_RADOME) {
		mh_buf b;
		mh_buf_init(&b, 0);
		mh_ppp_no_radome_note(qui, type, tn, m->name.s ? m->name.s : "", m->name.len, &b);
		if (!mh_buf_failed(&b))
			fprintf(stderr, "%s\n", b.data);
		mh_buf_free(&b);
	}
	return m;
}

/* « {sys}{f} » : caractère (point de code) puis numéro de bande. */
static void ant_key_name(ge_ant_key k, char out[16])
{
	uint32_t c = k.sys;
	size_t i = 0;
	if (c < 0x80)
		out[i++] = (char)c;
	else if (c < 0x800) {
		out[i++] = (char)(0xC0 | (c >> 6));
		out[i++] = (char)(0x80 | (c & 0x3F));
	} else if (c < 0x10000) {
		out[i++] = (char)(0xE0 | (c >> 12));
		out[i++] = (char)(0x80 | ((c >> 6) & 0x3F));
		out[i++] = (char)(0x80 | (c & 0x3F));
	} else {
		out[i++] = (char)(0xF0 | (c >> 18));
		out[i++] = (char)(0x80 | ((c >> 12) & 0x3F));
		out[i++] = (char)(0x80 | ((c >> 6) & 0x3F));
		out[i++] = (char)(0x80 | (c & 0x3F));
	}
	snprintf(out + i, 16 - i, "%u", (unsigned)k.band);
}

/* ------------------------------------------------------------------ sorties */

typedef struct {
	double t_gps;
	char utc[40];
	double lat, lon, h, x, y, z;
	bool has_d;
	double de, dn, du;
	double se, sn, su;
	size_t n_sat;
	bool fixed;
	double ratio, ztd_wet, rms_code, rms_phase;
	char *ar_reason; /* nullptr : absent */
} epoch_out;

void mh_ppp_utc_string(ge_epoch t, char out[40])
{
	ge_civil c = ge_epoch_to_utc(t, nullptr);
	mh_buf b;
	mh_buf_init(&b, 0);
	mh_buf_putf(&b, "%04lld-%02u-%02uT%02u:%02u:", (long long)c.y, c.m, c.d, c.h, c.min);
	/* {s:06.3} : largeur 6, zéros à gauche */
	mh_buf f;
	mh_buf_init(&f, 0);
	mh_fmt_fixed(&f, c.s, 3, false);
	if (!mh_buf_failed(&f)) {
		bool neg = f.data[0] == '-';
		if (neg)
			mh_buf_putc(&b, '-');
		for (size_t k = f.len; k < 6; k++)
			mh_buf_putc(&b, '0');
		mh_buf_puts(&b, f.data + (neg ? 1 : 0));
	}
	mh_buf_putc(&b, 'Z');
	snprintf(out, 40, "%s", mh_buf_failed(&b) ? "" : b.data);
	mh_buf_free(&f);
	mh_buf_free(&b);
}

static int epoch_out_of(const ge_ppp_solution *s, bool has_ref, const double ref[3], epoch_out *o)
{
	memset(o, 0, sizeof *o);
	ge_geodetic g = ge_ppp_solution_geodetic(s);
	int64_t w;
	double tow;
	ge_epoch_to_gps(s->t, &w, &tow);
	o->t_gps = (double)w * 604800.0 + tow;
	mh_ppp_utc_string(s->t, o->utc);
	o->lat = gc_to_degrees(g.lat);
	o->lon = gc_to_degrees(g.lon);
	o->h = g.h;
	o->x = s->pos[0];
	o->y = s->pos[1];
	o->z = s->pos[2];
	if (has_ref) {
		double d[3];
		mh_ppp_offset_enu(s->pos, ref, d);
		o->has_d = true;
		o->de = d[0];
		o->dn = d[1];
		o->du = d[2];
	}
	o->se = s->sigma_enu[0];
	o->sn = s->sigma_enu[1];
	o->su = s->sigma_enu[2];
	o->n_sat = s->n_sat;
	o->fixed = s->fixed;
	o->ratio = s->ratio;
	o->ztd_wet = s->ztd_wet;
	o->rms_code = s->rms_code;
	o->rms_phase = s->rms_phase;
	if (s->has_ar && s->ar.has_refusal) {
		o->ar_reason = strndup(s->ar.reason.s ? s->ar.reason.s : "", s->ar.reason.len);
		if (!o->ar_reason)
			return -1;
	}
	return 0;
}

static json_t *epoch_json(const epoch_out *r)
{
	json_t *o = json_object();
	if (!o)
		return nullptr;
	json_object_set_new(o, "t_gps", mh_cli_jf(r->t_gps));
	json_object_set_new(o, "utc", json_string(r->utc));
	json_object_set_new(o, "lat", mh_cli_jf(r->lat));
	json_object_set_new(o, "lon", mh_cli_jf(r->lon));
	json_object_set_new(o, "h", mh_cli_jf(r->h));
	json_object_set_new(o, "x", mh_cli_jf(r->x));
	json_object_set_new(o, "y", mh_cli_jf(r->y));
	json_object_set_new(o, "z", mh_cli_jf(r->z));
	json_object_set_new(o, "de", r->has_d ? mh_cli_jf(r->de) : json_null());
	json_object_set_new(o, "dn", r->has_d ? mh_cli_jf(r->dn) : json_null());
	json_object_set_new(o, "du", r->has_d ? mh_cli_jf(r->du) : json_null());
	json_object_set_new(o, "sigma_e", mh_cli_jf(r->se));
	json_object_set_new(o, "sigma_n", mh_cli_jf(r->sn));
	json_object_set_new(o, "sigma_u", mh_cli_jf(r->su));
	json_object_set_new(o, "n_sat", json_integer((json_int_t)r->n_sat));
	json_object_set_new(o, "fixed", json_boolean(r->fixed));
	json_object_set_new(o, "ratio", mh_cli_jf(r->ratio));
	json_object_set_new(o, "ztd_wet", mh_cli_jf(r->ztd_wet));
	json_object_set_new(o, "rms_code", mh_cli_jf(r->rms_code));
	json_object_set_new(o, "rms_phase", mh_cli_jf(r->rms_phase));
	if (r->ar_reason)
		json_object_set_new(o, "ar_reason", json_string(r->ar_reason));
	return o;
}

/* Compteur de textes (HashMap<String, usize>), clés distinctes. */
typedef struct {
	char **k;
	size_t *n;
	size_t len, cap;
} counter;

static int counter_add(counter *c, const char *key)
{
	for (size_t i = 0; i < c->len; i++)
		if (!strcmp(c->k[i], key)) {
			c->n[i]++;
			return 0;
		}
	if (c->len == c->cap) {
		size_t cap = c->cap ? c->cap * 2 : 8;
		char **k = realloc(c->k, cap * sizeof *k);
		if (!k)
			return -1;
		c->k = k;
		size_t *n = realloc(c->n, cap * sizeof *n);
		if (!n)
			return -1;
		c->n = n;
		c->cap = cap;
	}
	c->k[c->len] = strdup(key);
	if (!c->k[c->len])
		return -1;
	c->n[c->len++] = 1;
	return 0;
}

static json_t *counter_json(const counter *c)
{
	json_t *o = json_object();
	for (size_t i = 0; o && i < c->len; i++)
		json_object_set_new(o, c->k[i], json_integer((json_int_t)c->n[i]));
	return o;
}

static void counter_free(counter *c)
{
	for (size_t i = 0; i < c->len; i++)
		free(c->k[i]);
	free(c->k);
	free(c->n);
}

static const char *refusal_kind(ge_ar_refusal_kind k)
{
	static const char *const kind[] = {"no_phase_bias",	"too_few_candidates", "numerical",
					   "search_incomplete", "single_candidate",   "success_rate",
					   "ratio",		"inconsistent",	      "residual",
					   "position_not_fixed", "position_imprecise", "hold_released"};
	return (unsigned)k < sizeof kind / sizeof *kind ? kind[k] : "";
}

/* ------------------------------------------------------------------ traitement */

typedef struct {
	ge_ppp ppp;
	bool has_ref;
	double ref[3];
	epoch_out *rows;
	size_t n_rows, cap_rows;
	size_t n_err, n_fixed, n_epochs;
	bool has_last;
	ge_ppp_solution last;
	counter errors, refusals;
	mh_ppp_mean fixed_mean;
	bool oom;
	/* fenêtre et décimation */
	const post_args *args;
	bool has_t0;
	ge_epoch t0;
	/* antennes de satellite : table des produits précis, satellites calculés sans entrée valable */
	const ge_antex *sat_atx;
	bool sat_antennes; /* le calcul applique les antennes de satellite : dire celles qui manquent */
	gc_sat *sat_sans, *sat_sans_pcv;
	size_t n_sat_sans, n_sat_sans_pcv;
	size_t n_steps;	   /* pas qui ont une solution */
	size_t n_galileo;  /* ceux où au moins MH_LEVE_N_GALILEO Galileo ont servi */
	size_t n_hors_heure; /* pas perdus : leurs mesures sont toutes trop loin de l'heure du pas */
	double gap_s;	   /* plus long intervalle entre deux solutions */
	size_t n_sat_avec; /* --sat-antennas : satellites employés, trouvés dans la table */
} run_state;

/* Ajoute `sat` à une liste triée, une seule fois. */
static bool noter_sat(gc_sat **v, size_t *n, gc_sat sat)
{
	size_t k = 0;
	while (k < *n && gc_sat_cmp((*v)[k], sat) != 0)
		k++;
	if (k < *n)
		return true;
	gc_sat *p = realloc(*v, (*n + 1) * sizeof *p);
	if (!p)
		return false;
	*v = p;
	for (k = (*n)++; k > 0 && gc_sat_cmp(p[k - 1], sat) > 0; k--)
		p[k] = p[k - 1];
	p[k] = sat;
	return true;
}

/* --sat-antennas : satellites qui ont orbite et horloge, mais pas d'antenne dans la table, écartés du calcul. Si aucun
 * satellite employé n'y est, rien n'est écarté : le compte nul le dit, et le levé sera refusé (règle N). */
static int ecarter_sans_antenne(run_state *st, epochs *eps, const ge_ppp_config *cfg, const ge_sp3 *sp3, const ge_clock_file *clk,
				const ge_antex *atx)
{
	enum { MAX = 128 };
	gc_sat avec[MAX], sans[MAX], absents[MAX];
	size_t na = 0, ns = 0, n = 0;
	if (atx && eps->n)
		n = mh_leve_satellites_sans_antenne(sp3, clk, atx, eps->v[eps->n / 2].t, absents, MAX);
	if (n > MAX)
		n = MAX;
	for (size_t i = 0; atx && i < eps->n; i++)
		for (size_t k = 0; k < eps->v[i].n_sats; k++) {
			gc_sat s = eps->v[i].sats[k].sat;
			bool employe = false, absent = false, vu = false;
			for (size_t q = 0; q < cfg->n_systems; q++)
				employe = employe || cfg->systems[q] == s.sys;
			if (!employe || !ge_sp3_series_of(sp3, s) || (clk && !ge_clk_series_of(clk, s)))
				continue;
			for (size_t q = 0; q < n && !absent; q++)
				absent = gc_sat_cmp(absents[q], s) == 0;
			gc_sat *l = absent ? sans : avec;
			size_t *nl = absent ? &ns : &na;
			for (size_t q = 0; q < *nl && !vu; q++)
				vu = gc_sat_cmp(l[q], s) == 0;
			if (!vu && *nl < MAX)
				l[(*nl)++] = s;
		}
	st->n_sat_avec = na;
	if (na == 0 || ns == 0)
		return 0;
	for (size_t i = 0; i < eps->n; i++) {
		size_t w = 0;
		for (size_t k = 0; k < eps->v[i].n_sats; k++) {
			bool absent = false;
			for (size_t q = 0; q < ns && !absent; q++)
				absent = gc_sat_cmp(sans[q], eps->v[i].sats[k].sat) == 0;
			if (absent)
				ge_sat_obs_free(&eps->v[i].sats[k]);
			else
				eps->v[i].sats[w++] = eps->v[i].sats[k];
		}
		eps->v[i].n_sats = w;
	}
	for (size_t q = 0; q < ns; q++)
		if (!noter_sat(&st->sat_sans, &st->n_sat_sans, sans[q]))
			return -1;
	return 0;
}

/* Satellites de la solution absents de la table à cette date (ni décalage ni variation pour eux), ou dont une
 * bande n'a pas de variation (décalage seul). */
static void sats_sans_antenne(run_state *st, const ge_ppp_solution *s)
{
	for (size_t i = 0; st->sat_antennes && i < s->n_sats; i++) {
		gc_sat sat = s->sats[i].sat;
		const ge_antenna_model *a = ge_antex_satellite_utile(st->sat_atx, sat, s->t);
		if (!a)
			st->oom |= !noter_sat(&st->sat_sans, &st->n_sat_sans, sat);
		else if (!ge_antenna_satellite_variation_complete(a))
			st->oom |= !noter_sat(&st->sat_sans_pcv, &st->n_sat_sans_pcv, sat);
	}
}

/* Écrit la liste dans `sum`, et à l'écran après `quoi`. */
static void dire_sats(json_t *sum, const char *cle, const gc_sat *v, size_t n, const char *quoi)
{
	if (!n)
		return;
	mh_buf noms;
	mh_buf_init(&noms, 0);
	json_t *l = json_array();
	for (size_t i = 0; l && i < n; i++) {
		char nom[16];
		gc_sat_format(v[i], nom, sizeof nom);
		mh_buf_putf(&noms, "%s%s", i ? ", " : "", nom);
		json_array_append_new(l, json_string(nom));
	}
	json_object_set_new(sum, cle, l);
	if (!mh_buf_failed(&noms))
		fprintf(stderr, "attention : %s : %s\n", quoi, noms.data);
	mh_buf_free(&noms);
}

static bool dans_la_fenetre(const post_args *a, ge_epoch t)
{
	int64_t w;
	double tow;
	ge_epoch_to_gps(t, &w, &tow);
	double g = (double)w * 604800.0 + tow;
	return (!a->has_start || g >= a->start) && (!a->has_end || g <= a->end);
}

/* Flux temps réel : époque à l'heure exacte du pas seulement, on ne sait pas encore si une meilleure vient. */
static bool keep(run_state *st, ge_epoch t)
{
	ge_epoch base = st->has_t0 ? st->t0 : t;
	st->t0 = base;
	st->has_t0 = true;
	const post_args *a = st->args;
	double dec = a->has_dec ? a->dec : 0.0;
	if (!dans_la_fenetre(a, t))
		return false;
	if (dec <= 0.0)
		return true;
	double q = ge_epoch_diff(t, base) / dec;
	return fabs(q - round(q)) < 1e-6;
}

/* Fichiers : fenêtre et décimation. Un pas qui a une époque à l'heure exacte garde celle-là, comme toujours ; sinon il
 * garde la plus proche, à moins d'une demi-seconde (MH_LEVE_HEURE_S, la même tolérance que la règle N). */
static void garder_epoques(run_state *st, epochs *eps)
{
	const post_args *a = st->args;
	double dec = a->has_dec ? a->dec : 0.0;
	size_t w = 0;
	for (size_t i = 0; i < eps->n;) {
		/* Époques i à j-1 : celles du même pas. */
		size_t j = i + 1, proche = i;
		bool exacte = dec <= 0.0;
		double ecart = INFINITY;
		if (dec > 0.0) {
			double rang = round(ge_epoch_diff(eps->v[i].t, st->t0) / dec);
			for (j = i; j < eps->n; j++) {
				double dt = ge_epoch_diff(eps->v[j].t, st->t0);
				if (j > i && (round(dt / dec) > rang || round(dt / dec) < rang))
					break;
				if (!dans_la_fenetre(a, eps->v[j].t))
					continue;
				exacte = exacte || fabs(dt / dec - rang) < 1e-6;
				if (fabs(dt - rang * dec) < ecart) {
					ecart = fabs(dt - rang * dec);
					proche = j;
				}
			}
		}
		if (!exacte && ecart >= MH_LEVE_HEURE_S && ecart < INFINITY)
			st->n_hors_heure++;
		for (size_t k = i; k < j; k++) {
			double q = dec > 0.0 ? ge_epoch_diff(eps->v[k].t, st->t0) / dec : 0.0;
			bool garde = dans_la_fenetre(a, eps->v[k].t) &&
				     (exacte ? fabs(q - round(q)) < 1e-6 : k == proche && ecart < MH_LEVE_HEURE_S);
			if (garde)
				eps->v[w++] = eps->v[k];
			else
				ge_epoch_obs_free(&eps->v[k]);
		}
		i = j;
	}
	eps->n = w;
}

/* Pas couverts par les solutions, plus long intervalle entre deux d'entre elles, et pas où Galileo a servi (règle N : N4, N5
 * et N7 du calcul). */
static void noter_pas(run_state *st, const ge_ppp_solution *s)
{
	ge_epoch t = s->t;
	double dec = st->args->has_dec && st->args->dec > 0.0 ? st->args->dec : 0.0;
	if (st->n_steps) {
		double dt = ge_epoch_diff(t, st->last.t);
		st->gap_s = fmax(st->gap_s, dt);
		if (dec > 0.0 && round(ge_epoch_diff(t, st->t0) / dec) <= round(ge_epoch_diff(st->last.t, st->t0) / dec))
			return;
	}
	st->n_steps++;
	/* Galileo que la solution a employés : la phase d'au moins deux bandes, gardée par le filtre. */
	size_t galileo = 0;
	for (size_t i = 0; i < s->n_sats; i++) {
		size_t bandes = 0;
		for (size_t k = 0; k < s->sats[i].n_residuals; k++)
			bandes += s->sats[i].residuals[k].has_phase;
		galileo += s->sats[i].sat.sys == GC_GALILEO && bandes >= 2;
	}
	st->n_galileo += galileo >= MH_LEVE_N_GALILEO;
}

static void process(run_state *st, const ge_epoch_obs *e, const ge_sat_provider *prov)
{
	if (st->oom)
		return;
	ge_ppp_solution s;
	ge_ppp_error perr;
	memset(&s, 0, sizeof s);
	int r = ge_ppp_process(&st->ppp, e, prov, &s, &perr);
	if (r == GC_OK) {
		sats_sans_antenne(st, &s);
		noter_pas(st, &s);
		if (s.fixed)
			st->n_fixed++;
		if (mh_ppp_solid_fix(&s))
			mh_ppp_mean_push(&st->fixed_mean, s.pos);
		if (s.has_ar && s.ar.has_refusal && counter_add(&st->refusals, refusal_kind(s.ar.refusal.kind)) != 0)
			st->oom = true;
		if (st->n_rows == st->cap_rows) {
			size_t c = st->cap_rows ? st->cap_rows * 2 : 256;
			epoch_out *p = realloc(st->rows, c * sizeof *p);
			if (!p) {
				st->oom = true;
				ge_ppp_solution_free(&s);
				return;
			}
			st->rows = p;
			st->cap_rows = c;
		}
		if (epoch_out_of(&s, st->has_ref, st->ref, &st->rows[st->n_rows]) != 0)
			st->oom = true;
		st->n_rows++;
		if (st->has_last)
			ge_ppp_solution_free(&st->last);
		st->last = s;
		st->has_last = true;
	} else if (r == GC_ERR_DOMAIN) {
		st->n_err++;
		if (counter_add(&st->errors, perr.msg) != 0)
			st->oom = true;
	} else
		st->oom = true;
}

typedef struct {
	run_state *st;
} stream_ctx;

static int on_stream_epoch(void *ctx, ge_epoch_obs *e, const ge_feeder *fd)
{
	run_state *st = ((stream_ctx *)ctx)->st;
	if (!keep(st, e->t))
		return 0;
	st->n_epochs++;
	ge_sat_provider prov;
	memset(&prov, 0, sizeof prov);
	if (fd->ssr.n_sats == 0) {
		prov.kind = GE_PROVIDER_BROADCAST;
		prov.nav = &fd->nav;
		prov.bias = GE_BIAS_BROADCAST;
	} else {
		prov.kind = GE_PROVIDER_SSR;
		prov.nav = &fd->nav;
		prov.ssr = &fd->ssr;
		prov.fallback_broadcast = false;
		prov.sat_antex = st->sat_atx;
	}
	process(st, e, &prov);
	return st->oom ? -1 : 0;
}

static void csv_opt(mh_buf *f, bool has, double v)
{
	if (has)
		mh_fmt_fixed(f, v, 4, false);
}

static int write_csv(const char *path, const run_state *st, char *err, size_t el)
{
	mh_buf f;
	mh_buf_init(&f, SIZE_MAX / 2);
	mh_buf_puts(&f, "t_gps,utc,lat,lon,h,x,y,z,de,dn,du,sigma_e,sigma_n,sigma_u,n_sat,fixed,ratio,ztd_wet,rms_code,"
			"rms_phase,ar_reason\n");
	for (size_t i = 0; i < st->n_rows; i++) {
		const epoch_out *r = &st->rows[i];
		mh_fmt_fixed(&f, r->t_gps, 3, false);
		mh_buf_putf(&f, ",%s,", r->utc);
		mh_fmt_fixed(&f, r->lat, 9, false);
		mh_buf_putc(&f, ',');
		mh_fmt_fixed(&f, r->lon, 9, false);
		const double v4[] = {r->h, r->x, r->y, r->z};
		for (int k = 0; k < 4; k++) {
			mh_buf_putc(&f, ',');
			mh_fmt_fixed(&f, v4[k], 4, false);
		}
		mh_buf_putc(&f, ',');
		csv_opt(&f, r->has_d, r->de);
		mh_buf_putc(&f, ',');
		csv_opt(&f, r->has_d, r->dn);
		mh_buf_putc(&f, ',');
		csv_opt(&f, r->has_d, r->du);
		const double s3[] = {r->se, r->sn, r->su};
		for (int k = 0; k < 3; k++) {
			mh_buf_putc(&f, ',');
			mh_fmt_fixed(&f, s3[k], 4, false);
		}
		mh_buf_putf(&f, ",%zu,%u,", r->n_sat, r->fixed ? 1u : 0u);
		mh_fmt_fixed(&f, r->ratio, 2, false);
		mh_buf_putc(&f, ',');
		mh_fmt_fixed(&f, r->ztd_wet, 4, false);
		mh_buf_putc(&f, ',');
		mh_fmt_fixed(&f, r->rms_code, 3, false);
		mh_buf_putc(&f, ',');
		mh_fmt_fixed(&f, r->rms_phase, 4, false);
		mh_buf_puts(&f, ",\"");
		for (const char *p = r->ar_reason ? r->ar_reason : ""; *p; p++) {
			if (*p == '"')
				mh_buf_putc(&f, '"');
			mh_buf_putc(&f, *p);
		}
		mh_buf_puts(&f, "\"\n");
	}
	if (mh_buf_failed(&f)) {
		mh_buf_free(&f);
		mh_cli_ioerr(ENOMEM, err, el);
		return -1;
	}
	int rc = mh_cli_write(path, f.data, f.len, err, el);
	mh_buf_free(&f);
	return rc;
}

static double mono_s(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int mh_ppp_post(int argc, char **argv, char *err, size_t el)
{
	post_args args;
	if (parse_post_args(argc, argv, &args, err, el) != 0) {
		args_free(&args);
		return -1;
	}
	double t_start = mono_s();
	int rc = -1;
	bool has_header = false;
	ge_rinex_obs_header header;
	memset(&header, 0, sizeof header);
	epochs eps = {0};
	ge_nav_store nav;
	ge_nav_store_new(&nav);
	ge_ssr_store ssr;
	ge_ssr_store_init(&ssr, nullptr);
	ge_antex atx;
	bool has_atx = false;
	ge_sp3 sp3;
	bool has_sp3 = false;
	ge_clock_file clk;
	bool has_clk = false;
	ge_bias_file bia;
	bool has_bia = false;
	ge_blq blq;
	bool has_blq = false;
	json_t *ocean_info = nullptr, *antenna_info = nullptr;
	const ge_antenna_model *rcv_model = nullptr;
	run_state st;
	memset(&st, 0, sizeof st);
	bool ppp_made = false;

	/* Observations. */
	for (size_t i = 0; i < args.obs.n; i++) {
		const char *f = args.obs.v[i];
		mh_buf t;
		mh_buf_init(&t, SIZE_MAX / 2);
		if (mh_cli_read_lossy(f, &t, err, el) != 0) {
			mh_buf_free(&t);
			goto out;
		}
		ge_rinex_obs r;
		memset(&r, 0, sizeof r);
		ge_string e = {0};
		int pr = ge_parse_rinex_obs(t.data, t.len, &r, &e);
		mh_buf_free(&t);
		if (pr != GC_OK) {
			if (pr == GC_ERR_DOMAIN)
				snprintf(err, el, "%s : %s", f, e.s ? e.s : "");
			else
				mh_cli_ioerr(ENOMEM, err, el);
			ge_string_free(&e);
			ge_rinex_obs_free(&r);
			goto out;
		}
		ge_string_free(&e);
		if (!has_header) {
			if (ge_rinex_obs_header_clone(&header, &r.header) != GC_OK) {
				ge_rinex_obs_free(&r);
				mh_cli_ioerr(ENOMEM, err, el);
				goto out;
			}
			has_header = true;
		}
		for (size_t k = 0; k < r.n_epochs; k++) {
			if (epochs_push(&eps, &r.epochs[k]) != 0) {
				for (size_t q = k; q < r.n_epochs; q++)
					ge_epoch_obs_free(&r.epochs[q]);
				r.n_epochs = 0;
				ge_rinex_obs_free(&r);
				mh_cli_ioerr(ENOMEM, err, el);
				goto out;
			}
		}
		r.n_epochs = 0;
		ge_rinex_obs_free(&r);
	}
	bool streaming_ssr = args.rtcm && args.sp3.n == 0;
	if (args.rtcm && !streaming_ssr) {
		ge_feeder fd;
		if (mh_ppp_read_rtcm(args.rtcm, args.has_near, args.near, keep_all, &eps, &fd, err, el) != 0)
			goto out;
		ge_nav_store_free(&nav);
		nav = fd.nav;
		ge_nav_store_new(&fd.nav);
		ge_ssr_store_free(&ssr);
		ssr = fd.ssr;
		ge_ssr_store_init(&fd.ssr, nullptr);
		ge_feeder_free(&fd);
	}
	if (sort_epochs(&eps) != 0) {
		mh_cli_ioerr(ENOMEM, err, el);
		goto out;
	}
	for (size_t i = 0; i < args.nav.n; i++) {
		const char *f = args.nav.v[i];
		mh_buf t;
		mh_buf_init(&t, SIZE_MAX / 2);
		if (mh_cli_read_lossy(f, &t, err, el) != 0) {
			mh_buf_free(&t);
			goto out;
		}
		ge_string e = {0};
		size_t added;
		int pr = ge_parse_rinex_nav(t.data, t.len, &nav, &added, &e);
		mh_buf_free(&t);
		if (pr != GC_OK) {
			if (pr == GC_ERR_DOMAIN)
				snprintf(err, el, "%s : %s", f, e.s ? e.s : "");
			else
				mh_cli_ioerr(ENOMEM, err, el);
			ge_string_free(&e);
			goto out;
		}
		ge_string_free(&e);
	}
	if (eps.n == 0 && !streaming_ssr) {
		snprintf(err, el, "aucune époque d'observation");
		goto out;
	}

	/* Fenêtre et décimation. */
	st.args = &args;
	if (eps.n) {
		st.has_t0 = true;
		st.t0 = eps.v[0].t;
	}
	garder_epoques(&st, &eps);
	if (eps.n == 0 && !streaming_ssr) {
		snprintf(err, el, "aucune époque dans la fenêtre");
		goto out;
	}

	/* Produits. */
	for (size_t i = 0; i < args.atx.n; i++) {
		const char *f = args.atx.v[i];
		mh_buf t;
		mh_buf_init(&t, SIZE_MAX / 2);
		if (mh_cli_read_lossy(f, &t, err, el) != 0) {
			mh_buf_free(&t);
			goto out;
		}
		ge_antex a;
		memset(&a, 0, sizeof a);
		int pr = ge_parse_antex(t.data, t.len, &a);
		mh_buf_free(&t);
		if (pr != GC_OK) {
			ge_antex_free(&a);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
		if (!has_atx) {
			atx = a;
			has_atx = true;
		} else {
			int mr = ge_antex_merge_receivers(&atx, &a);
			ge_antex_free(&a);
			if (mr != GC_OK) {
				mh_cli_ioerr(ENOMEM, err, el);
				goto out;
			}
		}
	}
	if (args.sp3.n) {
		if (merge_sp3(&args.sp3, &sp3, err, el) != 0)
			goto out;
		has_sp3 = true;
	}
	if (args.clk.n) {
		if (merge_clk(&args.clk, &clk, err, el) != 0)
			goto out;
		has_clk = true;
	}
	if (args.bia.n) {
		if (merge_bia(&args.bia, &bia, err, el) != 0)
			goto out;
		has_bia = true;
	}
	bool rtcm_has_ssr = false, rtcm_has_pb = false;
	if (args.rtcm && streaming_ssr) {
		ge_feeder fd;
		if (mh_ppp_read_rtcm(args.rtcm, args.has_near, args.near, keep_none, nullptr, &fd, err, el) != 0)
			goto out;
		rtcm_has_ssr = fd.ssr.n_sats > 0;
		for (size_t i = 0; i < fd.ssr.n_sats; i++)
			if (fd.ssr.sats[i].n_phase_bias)
				rtcm_has_pb = true;
		ge_feeder_free(&fd);
	}
	const char *provider_kind = has_sp3 ? "précis" : (ssr.n_sats || rtcm_has_ssr) ? "SSR" : "radiodiffusé";
	bool pba = has_bia || rtcm_has_pb;
	for (size_t i = 0; i < ssr.n_sats; i++)
		if (ssr.sats[i].n_phase_bias)
			pba = true;
	bool ar = args.has_ar ? args.ar : pba;
	if (ar && !pba) {
		snprintf(err, el, "--ar demande des biais de phase (fichier BIA ou messages SSR de biais de phase)");
		goto out;
	}

	/* Configuration du filtre. */
	ge_antenna_match how = GE_ANTENNA_MATCH_EXACT;
	if (has_atx && args.antenna) {
		rcv_model = mh_ppp_receiver_calibration(&atx, args.antenna, strlen(args.antenna), "", 0, "antenne", &how);
		if (!rcv_model) {
			snprintf(err, el, "antenne « %s » absente des fichiers ANTEX fournis", args.antenna);
			goto out;
		}
	} else if (has_atx && !args.antenna && has_header) {
		size_t ts, tl;
		const char *ty = header.antenna_type.s ? header.antenna_type.s : "";
		mh_trim_unicode(ty, header.antenna_type.len, &ts, &tl);
		if (tl > 0) {
			rcv_model = mh_ppp_receiver_calibration(
			    &atx, ty, header.antenna_type.len,
			    header.antenna_serial.s ? header.antenna_serial.s : "", header.antenna_serial.len,
			    "antenne", &how);
			if (!rcv_model)
				fprintf(stderr, "antenne « %.*s » absente de l'ANTEX : PCO/PCV récepteur ignorés\n",
					(int)tl, ty + ts);
		}
	}
	if (rcv_model) {
		antenna_info = json_object();
		json_t *pco = json_object();
		for (size_t i = 0; pco && i < rcv_model->n_pco; i++) {
			char k[16];
			ant_key_name(rcv_model->pco[i].key, k);
			json_object_set_new(pco, k, mh_cli_jv(rcv_model->pco[i].v, 3));
		}
		json_object_set_new(antenna_info, "name",
				    json_stringn(rcv_model->name.s ? rcv_model->name.s : "", rcv_model->name.len));
		json_object_set_new(antenna_info, "calibration",
				    json_string(how == GE_ANTENNA_MATCH_NO_RADOME ? "no_radome" : "exact"));
		json_object_set_new(antenna_info, "pco_neu", pco);
	}
	double arp_offset[3] = {0, 0, 0};
	if (args.has_arp_height)
		arp_offset[2] = args.arp_height;
	else if (has_header) {
		arp_offset[0] = header.antenna_delta_hen[1];
		arp_offset[1] = header.antenna_delta_hen[2];
		arp_offset[2] = header.antenna_delta_hen[0];
	}
	const ge_ocean_loading *ocean = nullptr;
	if (args.blq) {
		char station[512] = "";
		if (args.blq_station)
			snprintf(station, sizeof station, "%s", args.blq_station);
		else if (has_header) {
			size_t ts, tl;
			const char *m = header.marker.s ? header.marker.s : "";
			mh_trim_unicode(m, header.marker.len, &ts, &tl);
			snprintf(station, sizeof station, "%.*s", (int)tl, m + ts);
		}
		mh_buf t;
		mh_buf_init(&t, SIZE_MAX / 2);
		if (mh_cli_read_lossy(args.blq, &t, err, el) != 0) {
			mh_buf_free(&t);
			goto out;
		}
		memset(&blq, 0, sizeof blq);
		int pr = ge_parse_blq(t.data, t.len, &blq);
		mh_buf_free(&t);
		if (pr != GC_OK) {
			ge_blq_free(&blq);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
		has_blq = true;
		ocean = ge_blq_station(&blq, station, strlen(station));
		ocean_info = json_object();
		json_object_set_new(ocean_info, "file", json_string(args.blq));
		json_object_set_new(ocean_info, "station", json_string(station));
		json_object_set_new(ocean_info, "applied", json_boolean(ocean != nullptr));
		json_object_set_new(ocean_info, "blq_station",
				    ocean ? json_stringn(ocean->station.s ? ocean->station.s : "", ocean->station.len)
					  : json_null());
		json_object_set_new(ocean_info, "stations_in_file", json_integer((json_int_t)blq.n_stations));
		json_object_set_new(ocean_info, "rejected_blocks", json_integer((json_int_t)blq.n_rejets));
		json_t *rej = json_array();
		for (size_t i = 0; rej && i < blq.n_rejets; i++)
			json_array_append_new(rej, json_stringn(blq.rejets[i].s ? blq.rejets[i].s : "",
								blq.rejets[i].len));
		json_object_set_new(ocean_info, "rejected", rej);
		if (!ocean)
			fprintf(stderr, "attention : station « %s » absente de %s : surcharge océanique non appliquée\n",
				station, args.blq);
		if (blq.n_rejets > 0)
			fprintf(stderr,
				"attention : %zu bloc(s) de station écarté(s) dans %s (liste : « rejected » du résumé "
				"JSON)\n",
				blq.n_rejets, args.blq);
	}
	ge_ppp_config cfg;
	ge_ppp_config_default(&cfg);
	cfg.station_tides.ocean = ocean;
	cfg.station_tides.has_pole = args.has_pole;
	cfg.station_tides.xp = args.pole[0];
	cfg.station_tides.yp = args.pole[1];
	if (args.mode) {
		if (parse_mode(args.mode, &cfg.mode, err, el) != 0)
			goto out;
	} else {
		memset(&cfg.mode, 0, sizeof cfg.mode);
		cfg.mode.kind = GE_POS_STATIC;
	}
	if (args.systems) {
		if (mh_ppp_parse_systems(args.systems, cfg.systems, GE_PPP_MAX_SYS, &cfg.n_systems, err, el) != 0)
			goto out;
	} else {
		cfg.systems[0] = GC_GPS;
		cfg.systems[1] = GC_GALILEO;
		cfg.n_systems = 2;
	}
	cfg.elevation_mask_deg = args.has_elev ? args.elev : 10.0;
	cfg.rcv_antenna = rcv_model;
	memcpy(cfg.arp_offset_enu, arp_offset, sizeof arp_offset);
	cfg.use_code_bias = true;
	cfg.use_phase_bias = pba;
	cfg.has_ar = ar;
	if (ar)
		ge_ar_config_default(&cfg.ar);
	if (args.has_ref) {
		st.has_ref = true;
		memcpy(st.ref, args.ref, sizeof st.ref);
	} else if (has_header && header.has_approx_xyz) {
		st.has_ref = true;
		memcpy(st.ref, header.approx_xyz, sizeof st.ref);
	}

	/* Traitement. */
	if (ge_ppp_new(&st.ppp, &cfg) != GC_OK) {
		mh_cli_ioerr(ENOMEM, err, el);
		goto out;
	}
	ppp_made = true;
	st.n_epochs = eps.n;
	st.sat_atx = !has_atx ? nullptr : has_sp3 ? &atx : mh_ppp_ssr_sat_antex(&atx);
	st.sat_antennes = has_sp3 || st.sat_atx;
	if (streaming_ssr) {
		st.n_epochs = 0;
		ge_feeder fd;
		stream_ctx sc = {&st};
		if (mh_ppp_read_rtcm(args.rtcm, args.has_near, args.near, on_stream_epoch, &sc, &fd, err, el) != 0)
			goto out;
		ge_feeder_free(&fd);
	} else if (has_sp3) {
		ge_precise_provider pp = {.sp3 = &sp3,
					  .clk = has_clk ? &clk : nullptr,
					  .bia = has_bia ? &bia : nullptr,
					  .antex = has_atx ? &atx : nullptr,
					  .nav = &nav,
					  .n_points = 10};
		ge_sat_provider prov = ge_precise_provider_as(&pp);
		if (args.sat_antennas &&
		    ecarter_sans_antenne(&st, &eps, &cfg, &sp3, has_clk ? &clk : nullptr, has_atx ? &atx : nullptr) != 0) {
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
		for (size_t i = 0; i < eps.n; i++)
			process(&st, &eps.v[i], &prov);
	} else {
		ge_sat_provider prov;
		memset(&prov, 0, sizeof prov);
		prov.nav = &nav;
		if (ssr.n_sats) {
			prov.kind = GE_PROVIDER_SSR;
			prov.ssr = &ssr;
			prov.fallback_broadcast = false;
			prov.sat_antex = st.sat_atx;
		} else {
			prov.kind = GE_PROVIDER_BROADCAST;
			prov.bias = GE_BIAS_BROADCAST;
		}
		for (size_t i = 0; i < eps.n; i++)
			process(&st, &eps.v[i], &prov);
	}
	if (st.oom) {
		mh_cli_ioerr(ENOMEM, err, el);
		goto out;
	}

	/* Sorties. */
	if (args.csv && write_csv(args.csv, &st, err, el) != 0)
		goto out;
	double mean[3];
	bool has_mean = mh_ppp_mean_value(&st.fixed_mean, mean);
	json_t *sum = json_object();
	if (!sum) {
		mh_cli_ioerr(ENOMEM, err, el);
		goto out;
	}
	json_object_set_new(sum, "epochs", json_integer((json_int_t)st.n_epochs));
	json_object_set_new(sum, "solutions", json_integer((json_int_t)st.n_rows));
	json_object_set_new(sum, "fixed", json_integer((json_int_t)st.n_fixed));
	json_object_set_new(sum, "ar_refusals", counter_json(&st.refusals));
	json_object_set_new(sum, "errors", json_integer((json_int_t)st.n_err));
	if (st.n_hors_heure) /* absent sinon : le résumé d'une session régulière ne change pas */
		json_object_set_new(sum, "steps_off_time", json_integer((json_int_t)st.n_hors_heure));
	json_object_set_new(sum, "error_kinds", counter_json(&st.errors));
	json_object_set_new(sum, "provider", json_string(provider_kind));
	json_object_set_new(sum, "ar", json_boolean(ar));
	json_object_set_new(sum, "mode", json_string(args.mode ? args.mode : "static"));
	json_object_set_new(sum, "reference", st.has_ref ? mh_cli_jv(st.ref, 3) : json_null());
	if (st.has_last) {
		epoch_out lo;
		if (epoch_out_of(&st.last, st.has_ref, st.ref, &lo) != 0) {
			json_decref(sum);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
		json_object_set_new(sum, "last", epoch_json(&lo));
		free(lo.ar_reason);
	} else
		json_object_set_new(sum, "last", json_null());
	json_object_set_new(sum, "fixed_mean_ecef", has_mean ? mh_cli_jv(mean, 3) : json_null());
	if (has_mean && st.has_ref) {
		double d[3];
		mh_ppp_offset_enu(mean, st.ref, d);
		json_object_set_new(sum, "fixed_mean_enu_vs_ref", mh_cli_jv(d, 3));
	} else
		json_object_set_new(sum, "fixed_mean_enu_vs_ref", json_null());
	if (has_mean) {
		ge_geodetic g = ge_geodetic_from_ecef(mean);
		double llh[3] = {gc_to_degrees(g.lat), gc_to_degrees(g.lon), g.h};
		json_object_set_new(sum, "fixed_mean_llh", mh_cli_jv(llh, 3));
	} else
		json_object_set_new(sum, "fixed_mean_llh", json_null());
	json_object_set_new(sum, "fixed_mean_n", json_integer((json_int_t)st.fixed_mean.n));
	json_object_set_new(sum, "antenna", antenna_info ? json_incref(antenna_info) : json_null());
	bool aucune = !st.sat_atx || st.sat_atx->n_sats == 0;
	dire_sats(sum, "satellites_without_antenna", st.sat_sans, st.n_sat_sans,
		  aucune ? "aucune antenne de satellite dans la table des antennes, position faussée de plusieurs centimètres"
		  : args.sat_antennas && st.n_sat_avec
			  ? "satellites absents de la table des antennes à cette date, écartés du calcul"
			  : "satellites absents de la table des antennes à cette date, calculés sans correction d'antenne");
	dire_sats(sum, "satellites_without_variation", st.sat_sans_pcv, st.n_sat_sans_pcv,
		  "satellites dont une bande n'a pas de variation dans la table des antennes, calculés avec le décalage seul");
	if (args.sat_antennas) {
		json_object_set_new(sum, "satellites_with_antenna", json_integer((json_int_t)st.n_sat_avec));
		json_object_set_new(sum, "steps", json_integer((json_int_t)st.n_steps));
		json_object_set_new(sum, "longest_gap_s", mh_cli_jf(st.gap_s));
		json_object_set_new(sum, "galileo_steps", json_integer((json_int_t)st.n_galileo));
	}
	json_object_set_new(sum, "ocean_loading", ocean_info ? json_incref(ocean_info) : json_null());
	if (args.has_pole) {
		json_t *pa = json_array();
		json_array_append_new(pa, mh_cli_jf(args.pole[0]));
		json_array_append_new(pa, mh_cli_jf(args.pole[1]));
		json_object_set_new(sum, "pole_arcsec", pa);
	} else
		json_object_set_new(sum, "pole_arcsec", json_null());
	json_object_set_new(sum, "arp_offset_enu", mh_cli_jv(arp_offset, 3));
	json_object_set_new(sum, "first_utc", st.n_rows ? json_string(st.rows[0].utc) : json_null());
	json_object_set_new(sum, "last_utc", st.n_rows ? json_string(st.rows[st.n_rows - 1].utc) : json_null());
	if (st.has_last) {
		json_t *cv = json_array();
		for (int k = 0; cv && k < 3; k++)
			json_array_append_new(cv, mh_cli_jv(st.last.cov[k], 3));
		json_object_set_new(sum, "last_cov_ecef", cv);
	} else
		json_object_set_new(sum, "last_cov_ecef", json_null());
	json_object_set_new(sum, "elapsed_s", mh_cli_jf(mono_s() - t_start));
	if (args.json) {
		json_t *doc = json_object();
		json_t *rows = json_array();
		for (size_t i = 0; rows && i < st.n_rows; i++)
			json_array_append_new(rows, epoch_json(&st.rows[i]));
		json_object_set_new(doc, "summary", json_incref(sum));
		json_object_set_new(doc, "epochs", rows);
		mh_buf b;
		mh_buf_init(&b, SIZE_MAX / 2);
		int dr = mh_json_dump_pretty(doc, &b);
		json_decref(doc);
		if (dr != 0 || mh_buf_failed(&b)) {
			mh_buf_free(&b);
			json_decref(sum);
			mh_cli_ioerr(ENOMEM, err, el);
			goto out;
		}
		int wr = mh_cli_write(args.json, b.data, b.len, err, el);
		mh_buf_free(&b);
		if (wr != 0) {
			json_decref(sum);
			goto out;
		}
	}
	if (!args.quiet && mh_cli_print_pretty(sum) != 0) {
		json_decref(sum);
		mh_cli_ioerr(EIO, err, el);
		goto out;
	}
	json_decref(sum);
	rc = 0;
out:
	if (ppp_made)
		ge_ppp_free(&st.ppp);
	for (size_t i = 0; i < st.n_rows; i++)
		free(st.rows[i].ar_reason);
	free(st.rows);
	free(st.sat_sans);
	free(st.sat_sans_pcv);
	if (st.has_last)
		ge_ppp_solution_free(&st.last);
	counter_free(&st.errors);
	counter_free(&st.refusals);
	json_decref(ocean_info);
	json_decref(antenna_info);
	if (has_blq)
		ge_blq_free(&blq);
	if (has_bia)
		ge_bias_file_free(&bia);
	if (has_clk)
		ge_clock_file_free(&clk);
	if (has_sp3)
		ge_sp3_free(&sp3);
	if (has_atx)
		ge_antex_free(&atx);
	ge_ssr_store_free(&ssr);
	ge_nav_store_free(&nav);
	epochs_free(&eps);
	if (has_header)
		ge_rinex_obs_header_free(&header);
	args_free(&args);
	return rc;
}
