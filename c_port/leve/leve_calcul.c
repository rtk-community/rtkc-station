/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Levé absolu d'une base, parties communes au hub et à la Station : voir leve_calcul.h. La
 * décompression suit flate2 1.1 (MultiGzDecoder, mêmes messages d'erreur). */
#include "leve_calcul.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "chrono.h"
#include "json.h"
#include "leve_adoption_texte.h"
#include "leve_outils.h"
#include "ppp_cli.h"
#include "ppp_post.h"
#include "text.h"

#include "gnss_engine/ge_frames.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_time.h"

#include "gnss_codec/gc_geo.h"

#include "mh_common.h"

/* ------------------------------------------------------------------ chemins */

char *mh_survey_dir(void)
{
	const char *v = getenv("SURVEY_DIR");
	return strdup(v ? v : "/var/lib/hub/surveys");
}

char *mh_path_join(const char *base, const char *name)
{
	if (name[0] == '/')
		return strdup(name);
	size_t bl = strlen(base);
	bool sep = bl > 0 && base[bl - 1] != '/';
	if (bl == 0)
		return strdup(name);
	size_t n = bl + (sep ? 1 : 0) + strlen(name) + 1;
	char *p = malloc(n);
	if (p)
		snprintf(p, n, "%s%s%s", base, sep ? "/" : "", name);
	return p;
}

/* Composants d'un chemin pour l'égalité et l'ordre de PathBuf : séparateurs répétés et « . »
 * intérieurs ignorés. Écrit la forme normalisée dans out. */
static void path_norm(const char *p, mh_buf *out)
{
	size_t n = strlen(p), i = 0;
	bool first = true;
	if (n && p[0] == '/') {
		mh_buf_putc(out, '/');
		i = 1;
	}
	while (i <= n) {
		size_t j = i;
		while (j < n && p[j] != '/')
			j++;
		size_t l = j - i;
		bool keep = l > 0 && !(l == 1 && p[i] == '.' && !(first && p[0] != '/'));
		if (keep) {
			if (out->len && out->data[out->len - 1] != '/')
				mh_buf_putc(out, '/');
			mh_buf_put(out, p + i, l);
		}
		if (l > 0)
			first = false;
		i = j + 1;
	}
}

static bool path_eq(const char *a, const char *b)
{
	mh_buf x, y;
	mh_buf_init(&x, 0);
	mh_buf_init(&y, 0);
	path_norm(a, &x);
	path_norm(b, &y);
	bool eq = !mh_buf_failed(&x) && !mh_buf_failed(&y) && x.len == y.len &&
		  (x.len == 0 || memcmp(x.data, y.data, x.len) == 0);
	mh_buf_free(&x);
	mh_buf_free(&y);
	return eq;
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

int mh_paths_push(mh_paths *p, const char *s)
{
	if (p->n == p->cap) {
		size_t c = p->cap ? p->cap * 2 : 8;
		char **v = realloc(p->v, c * sizeof *v);
		if (!v)
			return -1;
		p->v = v;
		p->cap = c;
	}
	p->v[p->n] = strdup(s);
	if (!p->v[p->n])
		return -1;
	p->n++;
	return 0;
}

void mh_paths_free(mh_paths *p)
{
	for (size_t i = 0; i < p->n; i++)
		free(p->v[i]);
	free(p->v);
	p->v = nullptr;
	p->n = p->cap = 0;
}

void mh_survey_products_free(mh_survey_products *p)
{
	mh_paths_free(&p->sp3);
	mh_paths_free(&p->clk);
	mh_paths_free(&p->bia);
}

/* Dernier composant (file_name) ; nullptr si aucun (« / », « .. »). */
const char *mh_path_file_name(const char *p)
{
	size_t n = strlen(p);
	while (n > 1 && p[n - 1] == '/')
		n--;
	const char *s = p;
	for (size_t i = 0; i < n; i++)
		if (p[i] == '/')
			s = p + i + 1;
	if (s >= p + n || !strncmp(s, "..", (size_t)(p + n - s) > 2 ? 3 : 2))
		return nullptr;
	return s;
}

/* ------------------------------------------------------------------ jours */

static void civil_of(int64_t days, int32_t *y, uint32_t *doy)
{
	int64_t yy, m, d;
	mh_civil_from_days(days, &yy, &m, &d);
	*y = (int32_t)yy;
	*doy = (uint32_t)(days - mh_days_from_civil(yy, 1, 1) + 1);
}

static int64_t floor_div(int64_t a, int64_t b)
{
	int64_t q = a / b;
	return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

static mh_survey_day day_of_days(int64_t days)
{
	mh_survey_day d;
	civil_of(days, &d.year, &d.doy);
	ge_epoch e = ge_epoch_from_unix_utc((double)(days * 86400), nullptr);
	double tow;
	ge_epoch_to_gps(e, &d.week, &tow);
	return d;
}

mh_survey_day mh_survey_day_of(mh_hdate t)
{
	return day_of_days(floor_div(t.secs, 86400));
}

mh_survey_day *mh_survey_days(mh_hdate a, mh_hdate b, size_t *n)
{
	int64_t da = floor_div(a.secs, 86400), db = floor_div(b.secs, 86400);
	*n = 0;
	size_t cnt = db >= da ? (size_t)(db - da + 1) : 0;
	mh_survey_day *v = malloc((cnt ? cnt : 1) * sizeof *v);
	if (!v)
		return nullptr;
	for (int64_t d = da; d <= db; d++)
		v[(*n)++] = day_of_days(d);
	return v;
}

/* str::replace : toutes les occurrences de `pat` remplacées dans `s`. */
static void replace_all(const char *s, const char *pat, const char *by, mh_buf *out)
{
	size_t pl = strlen(pat);
	const char *p = s;
	for (;;) {
		const char *q = strstr(p, pat);
		if (!q) {
			mh_buf_puts(out, p);
			return;
		}
		mh_buf_put(out, p, (size_t)(q - p));
		mh_buf_puts(out, by);
		p = q + pl;
	}
}

void mh_survey_fill(const mh_survey_day *d, const char *tpl, mh_buf *out)
{
	char y[24], dd[24], w[24];
	snprintf(y, sizeof y, "%04d", (int)d->year);
	snprintf(dd, sizeof dd, "%03u", (unsigned)d->doy);
	snprintf(w, sizeof w, "%04lld", (long long)d->week);
	mh_buf a, b;
	mh_buf_init(&a, 0);
	mh_buf_init(&b, 0);
	replace_all(tpl, "{yyyy}", y, &a);
	replace_all(mh_buf_failed(&a) ? "" : a.data, "{ddd}", dd, &b);
	replace_all(mh_buf_failed(&b) ? "" : b.data, "{wwww}", w, out);
	mh_buf_free(&a);
	mh_buf_free(&b);
}

/* ------------------------------------------------------------------ familles */

static const char *const CODE_FIN_O[] = {
    "https://www.aiub.unibe.ch/download/CODE/{yyyy}/COD0OPSFIN_{yyyy}{ddd}0000_01D_05M_ORB.SP3"};
static const char *const CODE_FIN_C[] = {
    "https://www.aiub.unibe.ch/download/CODE/{yyyy}/COD0OPSFIN_{yyyy}{ddd}0000_01D_30S_CLK.CLK",
    "https://www.aiub.unibe.ch/download/CODE/{yyyy}/COD0OPSFIN_{yyyy}{ddd}0000_01D_05S_CLK.CLK"};
static const char *const CODE_FIN_B[] = {
    "https://www.aiub.unibe.ch/download/CODE/{yyyy}/COD0OPSFIN_{yyyy}{ddd}0000_01D_01D_OSB.BIA"};
static const char *const IGN_FIN_O[] = {
    "https://igs.ign.fr/pub/igs/products/{wwww}/IGS0OPSFIN_{yyyy}{ddd}0000_01D_15M_ORB.SP3"};
static const char *const IGN_FIN_C[] = {
    "https://igs.ign.fr/pub/igs/products/{wwww}/IGS0OPSFIN_{yyyy}{ddd}0000_01D_30S_CLK.CLK"};
static const char *const BKG_FIN_O[] = {
    "https://igs.bkg.bund.de/root_ftp/IGS/products/{wwww}/IGS0OPSFIN_{yyyy}{ddd}0000_01D_15M_ORB.SP3"};
static const char *const BKG_FIN_C[] = {
    "https://igs.bkg.bund.de/root_ftp/IGS/products/{wwww}/IGS0OPSFIN_{yyyy}{ddd}0000_01D_30S_CLK.CLK"};
static const char *const CODE_RAP_O[] = {
    "https://www.aiub.unibe.ch/download/CODE/COD0OPSRAP_{yyyy}{ddd}0000_01D_05M_ORB.SP3"};
static const char *const CODE_RAP_C[] = {
    "https://www.aiub.unibe.ch/download/CODE/COD0OPSRAP_{yyyy}{ddd}0000_01D_30S_CLK.CLK",
    "https://www.aiub.unibe.ch/download/CODE/COD0OPSRAP_{yyyy}{ddd}0000_01D_05S_CLK.CLK"};
static const char *const CODE_RAP_B[] = {
    "https://www.aiub.unibe.ch/download/CODE/COD0OPSRAP_{yyyy}{ddd}0000_01D_01D_OSB.BIA"};
static const char *const IGN_RAP_O[] = {
    "https://igs.ign.fr/pub/igs/products/{wwww}/IGS0OPSRAP_{yyyy}{ddd}0000_01D_15M_ORB.SP3"};
static const char *const IGN_RAP_C[] = {
    "https://igs.ign.fr/pub/igs/products/{wwww}/IGS0OPSRAP_{yyyy}{ddd}0000_01D_05M_CLK.CLK"};
static const char *const BKG_RAP_O[] = {
    "https://igs.bkg.bund.de/root_ftp/IGS/products/{wwww}/IGS0OPSRAP_{yyyy}{ddd}0000_01D_15M_ORB.SP3"};
static const char *const BKG_RAP_C[] = {
    "https://igs.bkg.bund.de/root_ftp/IGS/products/{wwww}/IGS0OPSRAP_{yyyy}{ddd}0000_01D_05M_CLK.CLK"};

#define N(a) (sizeof(a) / sizeof *(a))
static const mh_survey_family FAMILIES[] = {
    {"CODE final", "final", CODE_FIN_O, N(CODE_FIN_O), CODE_FIN_C, N(CODE_FIN_C), CODE_FIN_B, N(CODE_FIN_B)},
    {"IGS final (IGN)", "final", IGN_FIN_O, N(IGN_FIN_O), IGN_FIN_C, N(IGN_FIN_C), nullptr, 0},
    {"IGS final (BKG)", "final", BKG_FIN_O, N(BKG_FIN_O), BKG_FIN_C, N(BKG_FIN_C), nullptr, 0},
    {"CODE rapide", "rapid", CODE_RAP_O, N(CODE_RAP_O), CODE_RAP_C, N(CODE_RAP_C), CODE_RAP_B, N(CODE_RAP_B)},
    {"IGS rapide (IGN)", "rapid", IGN_RAP_O, N(IGN_RAP_O), IGN_RAP_C, N(IGN_RAP_C), nullptr, 0},
    {"IGS rapide (BKG)", "rapid", BKG_RAP_O, N(BKG_RAP_O), BKG_RAP_C, N(BKG_RAP_C), nullptr, 0},
};

const mh_survey_family *mh_survey_families(size_t *n)
{
	*n = N(FAMILIES);
	return FAMILIES;
}

/* ------------------------------------------------------------------ gzip (flate2) */

#define FTEXT_MASK 0xE0
#define FHCRC 0x02
#define FEXTRA 0x04
#define FNAME 0x08
#define FCOMMENT 0x10
#define MAX_HEADER_BUF 65535

static const char *const E_EOF = "unexpected end of file";
static const char *const E_HEADER = "invalid gzip header";
static const char *const E_CORRUPT = "corrupt gzip stream does not have a matching checksum";

/* read_to_nul : vrai et *pos après le NUL ; faux et le message sinon. */
static bool to_nul(const uint8_t *p, size_t n, size_t *pos, const char **e)
{
	size_t len = 0;
	for (;;) {
		if (*pos >= n) {
			*e = E_EOF;
			return false;
		}
		uint8_t c = p[(*pos)++];
		if (c == 0)
			return true;
		if (len == MAX_HEADER_BUF) {
			*e = "gzip header field too long";
			return false;
		}
		len++;
	}
}

/* MultiGzDecoder::new(body).read_to_end : 0, ou -1 et le message d'io::Error de flate2. */
int mh_survey_gunzip(const uint8_t *p, size_t n, mh_buf *out, const char **e)
{
	size_t pos = 0;
	for (;;) {
		size_t h0 = pos;
		if (n - pos < 10) {
			*e = E_EOF;
			return -1;
		}
		if (p[pos] != 0x1f || p[pos + 1] != 0x8b || p[pos + 2] != 8 || (p[pos + 3] & FTEXT_MASK)) {
			*e = E_HEADER;
			return -1;
		}
		uint8_t flags = p[pos + 3];
		pos += 10;
		if (flags & FEXTRA) {
			if (n - pos < 2) {
				*e = E_EOF;
				return -1;
			}
			size_t xlen = (size_t)p[pos] | ((size_t)p[pos + 1] << 8);
			pos += 2;
			if (n - pos < xlen) {
				*e = E_EOF;
				return -1;
			}
			pos += xlen;
		}
		if ((flags & FNAME) && !to_nul(p, n, &pos, e))
			return -1;
		if ((flags & FCOMMENT) && !to_nul(p, n, &pos, e))
			return -1;
		if (flags & FHCRC) {
			if (n - pos < 2) {
				*e = E_EOF;
				return -1;
			}
			uLong c = crc32(0L, p + h0, (uInt)(pos - h0));
			unsigned stored = (unsigned)p[pos] | ((unsigned)p[pos + 1] << 8);
			if ((c & 0xFFFF) != stored) {
				*e = E_CORRUPT;
				return -1;
			}
			pos += 2;
		}
		/* corps : deflate brut */
		z_stream z;
		memset(&z, 0, sizeof z);
		if (inflateInit2(&z, -15) != Z_OK) {
			*e = "corrupt deflate stream";
			return -1;
		}
		/* miniz_oxide (flate2) décode dans un anneau de 32 Kio remis à zéro à chaque membre : une
		 * distance qui remonte avant le début des données y lit des zéros au lieu d'être refusée.
		 * Même chose ici avec un dictionnaire de 32 Kio de zéros. */
		static const unsigned char zeros[32768];
		if (inflateSetDictionary(&z, zeros, sizeof zeros) != Z_OK) {
			inflateEnd(&z);
			*e = "corrupt deflate stream";
			return -1;
		}
		uLong crc = crc32(0L, Z_NULL, 0);
		uint32_t amount = 0;
		unsigned char tmp[1 << 16];
		int zr = Z_OK;
		for (;;) {
			size_t avail = n - pos;
			z.next_in = (Bytef *)(uintptr_t)(p + pos);
			z.avail_in = avail > (1u << 30) ? (1u << 30) : (uInt)avail;
			z.next_out = tmp;
			z.avail_out = sizeof tmp;
			zr = inflate(&z, Z_NO_FLUSH);
			size_t used = (avail > (1u << 30) ? (1u << 30) : avail) - z.avail_in;
			size_t got = sizeof tmp - z.avail_out;
			pos += used;
			if (got) {
				mh_buf_put(out, tmp, got);
				crc = crc32(crc, tmp, (uInt)got);
				amount += (uint32_t)got;
			}
			if (zr == Z_STREAM_END)
				break;
			if (zr == Z_DATA_ERROR || zr == Z_STREAM_ERROR || zr == Z_NEED_DICT || zr == Z_MEM_ERROR) {
				inflateEnd(&z);
				*e = "corrupt deflate stream";
				return -1;
			}
			if (used == 0 && got == 0 && pos >= n) {
				inflateEnd(&z);
				*e = "incomplete deflate stream";
				return -1;
			}
		}
		inflateEnd(&z);
		if (n - pos < 8) {
			*e = E_EOF;
			return -1;
		}
		uint32_t s_crc = (uint32_t)p[pos] | ((uint32_t)p[pos + 1] << 8) | ((uint32_t)p[pos + 2] << 16) |
				 ((uint32_t)p[pos + 3] << 24);
		uint32_t s_amt = (uint32_t)p[pos + 4] | ((uint32_t)p[pos + 5] << 8) | ((uint32_t)p[pos + 6] << 16) |
				 ((uint32_t)p[pos + 7] << 24);
		pos += 8;
		if (s_crc != (uint32_t)crc || s_amt != amount) {
			*e = E_CORRUPT;
			return -1;
		}
		if (pos >= n)
			return 0;
	}
}

/* create_dir_all : 0, ou -1 et le message d'io::Error. */
int mh_mkdir_all(const char *path, char *err, size_t el)
{
	size_t n = strlen(path);
	char *p = strdup(path);
	if (!p) {
		mh_cli_ioerr(ENOMEM, err, el);
		return -1;
	}
	for (size_t i = 1; i <= n; i++) {
		if (i < n && p[i] != '/')
			continue;
		char c = p[i];
		p[i] = 0;
		if (mkdir(p, 0777) != 0 && errno != EEXIST) {
			int e = errno;
			free(p);
			mh_cli_ioerr(e, err, el);
			return -1;
		}
		p[i] = c;
	}
	struct stat sb;
	if (stat(path, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
		int e = stat(path, &sb) != 0 ? errno : EEXIST;
		free(p);
		mh_cli_ioerr(e, err, el);
		return -1;
	}
	free(p);
	return 0;
}

/* ------------------------------------------------------------------ résultat */

static bool v3(const json_t *v, double out[3])
{
	if (!json_is_array(v) || json_array_size(v) < 3)
		return false;
	for (size_t i = 0; i < 3; i++) {
		const json_t *x = json_array_get(v, i);
		if (!json_is_number(x))
			return false;
		out[i] = json_number_value(x);
	}
	return true;
}

static const json_t *at(const json_t *o, const char *k)
{
	return json_is_object(o) ? json_object_get(o, k) : nullptr;
}

static bool num(const json_t *v, double *out)
{
	if (!json_is_number(v))
		return false;
	*out = json_number_value(v);
	return true;
}

static json_t *llh(const double p[3])
{
	ge_geodetic g = ge_geodetic_from_ecef(p);
	double v[3] = {gc_to_degrees(g.lat), gc_to_degrees(g.lon), g.h};
	return mh_cli_jv(v, 3);
}

static json_t *pts(ge_ref_frame f, ge_epoch t, const double arp[3], const double *marker, const double *l1)
{
	json_t *o = json_object();
	double x[3];
	ge_ref_frame_from_itrf2020(f, arp, t, x);
	json_object_set_new(o, "arp", mh_cli_jv(x, 3));
	json_object_set_new(o, "arp_llh", llh(x));
	if (marker) {
		ge_ref_frame_from_itrf2020(f, marker, t, x);
		json_object_set_new(o, "marker", mh_cli_jv(x, 3));
		json_object_set_new(o, "marker_llh", llh(x));
	} else {
		json_object_set_new(o, "marker", json_null());
		json_object_set_new(o, "marker_llh", json_null());
	}
	if (l1) {
		ge_ref_frame_from_itrf2020(f, l1, t, x);
		json_object_set_new(o, "l1_pc", mh_cli_jv(x, 3));
		json_object_set_new(o, "l1_pc_llh", llh(x));
	} else {
		json_object_set_new(o, "l1_pc", json_null());
		json_object_set_new(o, "l1_pc_llh", json_null());
	}
	return o;
}

/* time::Duration b - a : secondes et nanosecondes de même signe (|ns| < 10^9). */
static void duration(mh_hdate a, mh_hdate b, int64_t *ds, int64_t *dn)
{
	*ds = b.secs - a.secs;
	*dn = (int64_t)b.nanos - a.nanos;
	if (*ds > 0 && *dn < 0) {
		(*ds)--;
		*dn += 1000000000;
	} else if (*ds < 0 && *dn > 0) {
		(*ds)++;
		*dn -= 1000000000;
	}
}

double mh_survey_hours(mh_hdate a, mh_hdate b)
{
	int64_t ds, dn;
	duration(a, b, &ds, &dn);
	/* whole_minutes : secondes entières (vers zéro) / 60 (vers zéro) */
	return (double)(ds / 60) / 60.0;
}

void mh_hdate_display(mh_hdate t, mh_buf *out)
{
	int64_t days = floor_div(t.secs, 86400), sod = t.secs - days * 86400;
	int64_t y, m, d;
	mh_civil_from_days(days, &y, &m, &d);
	if (y >= 0 && y <= 9999)
		mh_buf_putf(out, "%04lld", (long long)y);
	else
		mh_buf_putf(out, "%+05lld", (long long)y);
	mh_buf_putf(out, "-%02lld-%02lld %02lld:%02lld:%02lld", (long long)m, (long long)d, (long long)(sod / 3600),
		    (long long)(sod / 60 % 60), (long long)(sod % 60));
	int32_t ns = t.nanos;
	if (ns != 0) {
		if (ns % 1000000 == 0)
			mh_buf_putf(out, ".%03d", ns / 1000000);
		else if (ns % 1000 == 0)
			mh_buf_putf(out, ".%06d", ns / 1000);
		else
			mh_buf_putf(out, ".%09d", ns);
	}
	mh_buf_puts(out, " UTC");
}

static int par_valeur(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

bool mh_survey_step(const json_t *epochs, double *step)
{
	size_t n = json_array_size(epochs), m = 0;
	double *d = n > 2 ? malloc((n - 1) * sizeof *d) : nullptr;
	if (!d)
		return false;
	double avant = NAN;
	for (size_t i = 0; i < n; i++) {
		double t;
		if (!num(at(json_array_get(epochs, i), "t_gps"), &t))
			break;
		if (t - avant > 0.0)
			d[m++] = t - avant;
		avant = t;
	}
	/* Cadence du moment : valeur du milieu des onze intervalles autour de chacun. Un intervalle plus long est une
	 * lacune et compte pour cette cadence ; une base qui change de cadence garde donc sa vraie durée. Moins de la
	 * moitié des intervalles à 10 % près de leur cadence : pas de cadence régulière. */
	bool ok = m == n - 1;
	if (ok) {
		double utile = 0.0;
		size_t proches = 0;
		for (size_t i = 0; i < m; i++) {
			double v[11];
			size_t k = 0;
			for (size_t j = i < 5 ? 0 : i - 5; j < m && j <= i + 5; j++)
				v[k++] = d[j];
			qsort(v, k, sizeof *v, par_valeur);
			double cadence = v[(k - 1) / 2];
			utile += fmin(d[i], cadence);
			proches += fabs(d[i] - cadence) <= 0.1 * cadence;
		}
		*step = utile / (double)m;
		ok = 2 * proches >= m;
	}
	free(d);
	return ok;
}

mh_leve_position mh_leve_position_lire(const json_t *sum)
{
	mh_leve_position p = {0};
	const json_t *last = at(sum, "last");
	p.solution = num(at(last, "x"), &p.derniere[0]) && num(at(last, "y"), &p.derniere[1]) && num(at(last, "z"), &p.derniere[2]);
	p.moyenne = v3(at(sum, "fixed_mean_ecef"), p.fixee);
	if (!num(at(sum, "solutions"), &p.solutions))
		p.solutions = 0.0;
	if (!num(at(sum, "fixed"), &p.fixees))
		p.fixees = 0.0;
	return p;
}

/* Dernière solution d'un calcul et position qu'il retient. Faux : calcul sans solution. */
static bool retenue(const json_t *sum, double derniere[3], double pos[3], bool *moyenne)
{
	mh_leve_position p = mh_leve_position_lire(sum);
	memcpy(derniere, p.derniere, sizeof p.derniere);
	return mh_leve_position_retenue(&p, pos, moyenne);
}

/* Un avertissement du résultat : sa phrase dans « warnings » (en français, comme toujours), et son code avec les deux langues
 * dans « warnings_text ». `fr` nullptr : la même phrase. */
static void avertir(json_t *res, const char *code, const char *phrase, const char *fr, const char *en)
{
	static const char *const LISTES[2] = {"warnings", "warnings_text"};
	json_t *l[2];
	for (int k = 0; k < 2; k++) {
		l[k] = json_object_get(res, LISTES[k]);
		if (!json_is_array(l[k]) && json_object_set_new(res, LISTES[k], json_array()) == 0)
			l[k] = json_object_get(res, LISTES[k]);
	}
	json_array_append_new(l[0], json_string(phrase));
	json_array_append_new(l[1], json_pack("{s:s, s:s, s:s}", "code", code, "fr", fr ? fr : phrase, "en", en));
}

static void virgules(char *s)
{
	for (; *s; s++)
		if (*s == '.')
			*s = ',';
}

json_t *mh_survey_assemble(const json_t *sum, const mh_survey_input *j, const mh_survey_products *p)
{
	const json_t *last = at(sum, "last");
	double st[3], pos[3];
	bool moyenne;
	if (!retenue(sum, st, pos, &moyenne))
		return nullptr;
	double n_sol = 0.0, n_fix = 0.0;
	if (!num(at(sum, "solutions"), &n_sol))
		n_sol = 0.0;
	if (!num(at(sum, "fixed"), &n_fix))
		n_fix = 0.0;
	const char *solution =
	    moyenne ? "fixée (moyenne des solutions fixées)" : "flottante (estimation statique finale)";
	double sigma[3];
	const char *sk[3] = {"sigma_e", "sigma_n", "sigma_u"};
	for (int k = 0; k < 3; k++)
		if ((moyenne && !json_is_true(at(last, "fixed"))) || !num(at(last, sk[k]), &sigma[k]))
			sigma[k] = NAN;
	ge_geodetic geo = ge_geodetic_from_ecef(pos);
	double arp[3], marker[3];
	bool has_marker = j->has_arp_height;
	if (has_marker) {
		memcpy(marker, pos, sizeof marker);
		double d[3], up[3] = {0.0, 0.0, j->arp_height_m};
		ge_geodetic_from_enu(&geo, up, d);
		for (int k = 0; k < 3; k++)
			arp[k] = pos[k] + d[k];
	} else
		memcpy(arp, pos, sizeof arp);
	json_t *r = json_object(); /* reçoit d'abord les avertissements */
	json_object_set_new(r, "warnings", json_array());
	json_object_set_new(r, "warnings_text", json_array());
	long long perdus = (long long)json_integer_value(at(sum, "steps_off_time"));
	if (perdus > 0) {
		char fr[200], en[200];
		snprintf(fr, sizeof fr, "%lld mesures écartées du calcul : leur heure est décalée de plus d'une demi-seconde", perdus);
		snprintf(en, sizeof en, "%lld measurements left out of the computation: their time is off by more than half a second", perdus);
		avertir(r, "epochs_off_time", fr, nullptr, en);
	}
	const json_t *ant = at(sum, "antenna");
	double pco[3], l1[3];
	bool has_l1 = v3(at(at(ant, "pco_neu"), "G1"), pco);
	if (has_l1) {
		double d[3], enu[3] = {pco[1], pco[0], pco[2]};
		ge_geodetic_from_enu(&geo, enu, d);
		for (int k = 0; k < 3; k++)
			l1[k] = arp[k] + d[k];
	}
	mh_buf w, we;
	mh_buf_init(&w, 0);
	mh_buf_init(&we, 0);
	if (json_is_string(at(ant, "name"))) {
	} else if (j->antenna && !mh_survey_is_null_antenna(j->antenna, strlen(j->antenna))) {
		mh_buf_putf(&w,
			    "antenne « %s » absente des fichiers ANTEX : position du centre de phase, hauteur incertaine "
			    "de plusieurs centimètres",
			    j->antenna);
		mh_buf_putf(&we, "antenna “%s” is missing from the ANTEX files: position of the phase centre, height uncertain by several centimetres",
			    j->antenna);
		avertir(r, "antenna_not_in_table", w.data, nullptr, we.data);
	} else
		avertir(r, "no_antenna_model",
			"aucun modèle d'antenne (ADVNULLANTENNA) : la position est celle du centre de phase sans ionosphère, pas de l'ARP ; "
			"déclarer l'antenne réelle",
			nullptr,
			"no antenna model (ADVNULLANTENNA): the position is that of the ionosphere-free phase centre, not of the ARP; declare the "
			"real antenna");
	const json_t *po = at(ant, "pco_neu");
	if (json_is_object(po)) {
		bool g1 = json_object_get(po, "G1") != nullptr, g2 = json_object_get(po, "G2") != nullptr;
		if (!g1 || !g2) {
			mh_buf_reset(&w);
			mh_buf_reset(&we);
			mh_buf_putf(&w, "calibration d'antenne sans %s : valeurs de la bande voisine utilisées, hauteur incertaine de 1 à 3 cm",
				    !g1 && !g2 ? "G1 ni G2" : !g1 ? "G1" : "G2");
			mh_buf_putf(&we, "antenna calibration without %s: values of the neighbouring band used, height uncertain by 1 to 3 cm",
				    !g1 && !g2 ? "G1 or G2" : !g1 ? "G1" : "G2");
			avertir(r, "calibration_band_missing", w.data, nullptr, we.data);
		}
	}
	if (!strcmp(p->kind, "rapid"))
		avertir(r, "rapid_products", "produits rapides : recalcul automatique avec les produits finaux (environ deux semaines après)", nullptr,
			"rapid products: computed again automatically with the final products (about two weeks later)");
	if (p->bia.n == 0)
		avertir(r, "no_phase_bias", "sans biais de phase (OSB) : ambiguïtés flottantes", nullptr, "no phase biases (OSB): float ambiguities");
	/* Durée utile, sans les lacunes : nombre de solutions fois leur pas (run_post le mesure : 30 s, ou plus
	 * pour une base plus lente). Pas inconnu : aucune durée. Résumé sans ce champ : pas du calcul, 30 s. */
	const json_t *pas = at(sum, "step_s");
	double pas_s = 30.0;
	bool connue = !pas || num(pas, &pas_s);
	double hours = connue ? fmin(mh_survey_hours(j->starts_at, j->ends_at), n_sol * pas_s / 3600.0) : NAN;
	if (!connue && n_sol < 3.0)
		avertir(r, "too_few_solutions", "trop peu de solutions, durée utile inconnue : 24 h recommandées", nullptr,
			"too few solutions, usable duration unknown: 24 h recommended");
	else if (!connue)
		avertir(r, "irregular_measurements", "mesures irrégulières, durée utile inconnue : 24 h recommandées", nullptr,
			"irregular measurements, usable duration unknown: 24 h recommended");
	else if (hours < 23.0) {
		mh_buf_reset(&w);
		mh_buf_reset(&we);
		mh_buf_puts(&w, "session de ");
		mh_fmt_fixed(&w, hours, 1, false);
		mh_buf_puts(&w, " h : 24 h recommandées");
		mh_buf_puts(&we, "session of ");
		mh_fmt_fixed(&we, hours, 1, false);
		mh_buf_puts(&we, " h: 24 h recommended");
		char *fr = w.data ? strdup(w.data) : nullptr;
		if (fr)
			virgules(fr);
		avertir(r, "short_session", w.data ? w.data : "", fr, we.data ? we.data : "");
		free(fr);
	}
	mh_buf_free(&we);
	mh_buf_free(&w);
	/* époque moyenne : starts + (ends - starts) / 2, division du Duration vers zéro */
	int64_t ds, dn;
	duration(j->starts_at, j->ends_at, &ds, &dn);
	/* (ds·10⁹ + dn) / 2 vers zéro, ds et dn de même signe */
	int64_t inner = (ds % 2) * 1000000000 + dn;
	int64_t half_s = ds / 2, half_n = inner / 2;
	int64_t mid_s = j->starts_at.secs + half_s, mid_n = j->starts_at.nanos + half_n;
	mid_s += mid_n >= 0 ? mid_n / 1000000000 : -((-mid_n + 999999999) / 1000000000);
	ge_epoch t = ge_epoch_from_unix_utc((double)mid_s, nullptr);
	double year = ge_decimal_year(t);
	json_object_set_new(r, "epoch_year", mh_cli_jf(year));
	json_object_set_new(r, "itrf2020",
			    pts(GE_FRAME_ITRF2020, t, arp, has_marker ? marker : nullptr, has_l1 ? l1 : nullptr));
	json_object_set_new(r, "etrf2000",
			    pts(GE_FRAME_ETRF2000, t, arp, has_marker ? marker : nullptr, has_l1 ? l1 : nullptr));
	json_object_set_new(r, "sigma_enu", mh_cli_jv(sigma, 3));
	json_object_set_new(r, "solution", json_string(solution));
	json_object_set_new(r, "solutions", mh_cli_jf(n_sol));
	json_object_set_new(r, "fixed", mh_cli_jf(n_fix));
	json_object_set_new(r, "products", json_string(p->family));
	json_object_set_new(r, "products_kind", json_string(p->kind));
	json_object_set_new(r, "antenna", ant ? json_deep_copy(ant) : json_null());
	json_object_set_new(r, "arp_height_m", j->has_arp_height ? mh_cli_jf(j->arp_height_m) : json_null());
	json_object_set_new(r, "hours", mh_cli_jf(hours));
	return r;
}

/* ------------------------------------------------------------------ calcul */

void mh_survey_f64_display(double v, mh_buf *out)
{
	mh_f64_display(v, out);
}

int mh_survey_antex_files(mh_paths *out)
{
	memset(out, 0, sizeof *out);
	const char *env = getenv("PPP_ANTEX");
	if (!env)
		return 0;
	size_t ts, tl;
	mh_trim_unicode(env, strlen(env), &ts, &tl);
	if (tl == 0)
		return 0;
	char *main = strndup(env + ts, tl);
	if (!main)
		return -1;
	struct stat sb;
	if (stat(main, &sb) == 0 && mh_paths_push(out, main) != 0)
		goto fail;
	/* parent : tout avant le dernier composant (« » pour un nom seul : read_dir échoue) */
	{
		size_t n = strlen(main);
		while (n > 1 && main[n - 1] == '/')
			n--;
		size_t cut = 0;
		bool has_parent = false;
		for (size_t i = 0; i < n; i++)
			if (main[i] == '/') {
				cut = i;
				has_parent = true;
			}
		const char *fn = mh_path_file_name(main);
		if (fn && has_parent) {
			char *d = cut == 0 ? strdup("/") : strndup(main, cut);
			if (!d)
				goto fail;
			DIR *dir = opendir(d);
			mh_paths extra = {0};
			if (dir) {
				struct dirent *de;
				while ((de = readdir(dir))) {
					if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
						continue;
					const char *nm = de->d_name;
					size_t nl = strlen(nm);
					const char *dot = nullptr;
					for (size_t i = 1; i < nl; i++)
						if (nm[i] == '.')
							dot = nm + i;
					if (!dot || strcasecmp(dot + 1, "atx") != 0)
						continue;
					char *p = mh_path_join(d, nm);
					if (!p) {
						closedir(dir);
						free(d);
						mh_paths_free(&extra);
						goto fail;
					}
					bool same = path_eq(p, main);
					int pr = same ? 0 : mh_paths_push(&extra, p);
					free(p);
					if (pr != 0) {
						closedir(dir);
						free(d);
						mh_paths_free(&extra);
						goto fail;
					}
				}
				closedir(dir);
			}
			free(d);
			if (extra.n)
				qsort(extra.v, extra.n, sizeof *extra.v, cmp_str);
			for (size_t i = 0; i < extra.n; i++)
				if (mh_paths_push(out, extra.v[i]) != 0) {
					mh_paths_free(&extra);
					goto fail;
				}
			mh_paths_free(&extra);
		} else if (fn && !has_parent) {
			/* parent Some("") : read_dir("") échoue, rien de plus */
		}
	}
	free(main);
	return 0;
fail:
	free(main);
	mh_paths_free(out);
	return -1;
}

int mh_survey_post_direct(void *ctx, int argc, char *const argv[], mh_buf *raison, char *err, size_t el)
{
	(void)ctx;
	(void)err;
	(void)el;
	char m[MH_CLI_ERR] = "";
	char **args = (char **)(uintptr_t)(argv + 1);
	if ((!strcmp(argv[0], "mesures") ? mh_leve_mesures_commande(argc - 1, args, m, sizeof m)
					 : mh_ppp_post(argc - 1, args, m, sizeof m)) == 0)
		return 0;
	mh_buf_putf(raison, "Error: %s", m);
	return 1;
}

/* Lance `args` (commande et options) avec --json, et rend le document écrit : 0, ou -1 et le message. `nom` : ce que
 * dit le message d'un échec ; `suffixe` : fin du nom du fichier. */
static int run_commande(mh_survey_post_fn *post, void *ctx, const char *tag, const char *suffixe, const char *nom,
			mh_paths *args, json_t **doc, char *err, size_t el)
{
	char *sd = mh_survey_dir();
	if (!sd) {
		mh_cli_ioerr(ENOMEM, err, el);
		return -1;
	}
	char perr[256];
	(void)mh_mkdir_all(sd, perr, sizeof perr);
	char name[512];
	snprintf(name, sizeof name, "leve-%s-%s.json", tag, suffixe);
	char *out = mh_path_join(sd, name);
	free(sd);
	size_t n = args->n;
	if (!out || mh_paths_push(args, "--json") != 0 || mh_paths_push(args, out) != 0 || mh_paths_push(args, "") != 0) {
		free(out);
		mh_cli_ioerr(ENOMEM, err, el);
		return -1;
	}
	/* Dernière case : nullptr, comme le veut execve. */
	char *vide = args->v[n + 2];
	args->v[n + 2] = nullptr;
	mh_buf raison;
	mh_buf_init(&raison, SIZE_MAX / 4);
	int rc = post(ctx, (int)(n + 2), args->v, &raison, err, el);
	args->v[n + 2] = vide;
	if (rc != 0) {
		if (rc > 0)
			snprintf(err, el, "calcul %s en échec : %s", nom, raison.data ? raison.data : "");
		mh_buf_free(&raison);
		free(out);
		return -1;
	}
	mh_buf_free(&raison);
	mh_buf d;
	mh_buf_init(&d, SIZE_MAX / 4);
	if (mh_cli_read(out, &d, err, el) != 0) {
		mh_buf_free(&d);
		free(out);
		return -1;
	}
	*doc = mh_json_parse_serde(d.data ? d.data : "", d.len);
	mh_buf_free(&d);
	if (!*doc) {
		snprintf(err, el, "résumé JSON illisible");
		free(out);
		return -1;
	}
	unlink(out);
	free(out);
	return 0;
}

static int copier(mh_paths *a, const mh_paths *b)
{
	for (size_t i = 0; i < b->n; i++)
		if (mh_paths_push(a, b->v[i]) != 0)
			return -1;
	return 0;
}

/* run_post(tag, systems, base) : 0, le résumé et les époques (json_t à libérer), ou -1 et le message. `debut` et
 * `fin` : une partie de la session seulement (secondes GPS, NaN : sans limite) ; `partie`, fin du nom de son fichier. */
static int run_post(mh_survey_post_fn *post, void *ctx, const char *tag, const char *systems, const mh_paths *base,
		    const char *partie, double debut, double fin, json_t **summary, json_t **epochs, char *err, size_t el)
{
	char suffixe[40];
	size_t k = 0;
	for (const char *c = systems; *c && k + 8 < sizeof suffixe; c++)
		if (*c != ',')
			suffixe[k++] = *c;
	snprintf(suffixe + k, sizeof suffixe - k, "%s", partie);
	mh_paths args = {0};
	bool oom = copier(&args, base) != 0 || mh_paths_push(&args, "--systems") != 0 || mh_paths_push(&args, systems) != 0;
	const double bornes[2] = {debut, fin};
	for (int i = 0; i < 2; i++) {
		if (isnan(bornes[i]))
			continue;
		mh_buf t;
		mh_buf_init(&t, 0);
		mh_f64_display(bornes[i], &t);
		oom |= mh_buf_failed(&t) || mh_paths_push(&args, i ? "--end" : "--start") != 0 || mh_paths_push(&args, t.data) != 0;
		mh_buf_free(&t);
	}
	json_t *v = nullptr;
	if (oom)
		mh_cli_ioerr(ENOMEM, err, el);
	int rc = oom ? -1 : run_commande(post, ctx, tag, suffixe, systems, &args, &v, err, el);
	mh_paths_free(&args);
	if (rc != 0)
		return -1;
	json_t *s = json_object_get(v, "summary");
	double pas;
	if (json_is_object(s))
		json_object_set_new(s, "step_s", mh_survey_step(json_object_get(v, "epochs"), &pas) ? mh_cli_jf(pas) : json_null());
	*summary = s ? json_incref(s) : json_null();
	*epochs = json_incref(json_object_get(v, "epochs"));
	json_decref(v);
	return 0;
}

/* Instant du milieu de la session : la première époque calculée à partir de la moitié. Une journée de 0 h à
 * 23 h 59 min 30 s se coupe à 12 h. NaN : aucune époque lisible. */
static double milieu(const json_t *epoques)
{
	size_t n = json_array_size(epoques);
	double a, b, t;
	if (!n || !num(at(json_array_get(epoques, 0), "t_gps"), &a) || !num(at(json_array_get(epoques, n - 1), "t_gps"), &b))
		return NAN;
	for (size_t i = 0; i < n; i++)
		if (num(at(json_array_get(epoques, i), "t_gps"), &t) && t - a >= (b - a) / 2.0)
			return t;
	return NAN;
}

/* Début des MH_LEVE_FIN_H dernières heures calculées (secondes GPS) ; NaN si la session n'est pas plus longue. */
static double dernieres_heures(const json_t *epoques)
{
	size_t n = json_array_size(epoques);
	double a, b;
	if (!n || !num(at(json_array_get(epoques, 0), "t_gps"), &a) || !num(at(json_array_get(epoques, n - 1), "t_gps"), &b))
		return NAN;
	b -= MH_LEVE_FIN_H * 3600.0;
	return b > a ? b : NAN;
}

/* a - b (ECEF) en est, nord, haut au point b. */
static void ecart_enu(const double a[3], const double b[3], double enu[3])
{
	ge_geodetic geo = ge_geodetic_from_ecef(b);
	double s[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
	ge_geodetic_to_enu(&geo, s, enu);
}

/* Satellites signalés par les calculs d'un levé, une seule fois chacun. */
typedef struct {
	mh_paths sans_antenne, sans_variation;
} signales;

static int signaler(signales *g, const json_t *sum)
{
	const char *cles[2] = {"satellites_without_antenna", "satellites_without_variation"};
	mh_paths *l[2] = {&g->sans_antenne, &g->sans_variation};
	/* Aucun satellite dans la table : rien n'est écarté, le levé est refusé pour cette raison (règle N). */
	double avec;
	bool aucun = num(at(sum, "satellites_with_antenna"), &avec) && avec <= 0.0;
	for (int k = aucun; k < 2; k++) {
		const json_t *nom;
		size_t i;
		json_array_foreach(at(sum, cles[k]), i, nom) {
			bool vu = !json_is_string(nom);
			for (size_t q = 0; q < l[k]->n && !vu; q++)
				vu = !strcmp(l[k]->v[q], json_string_value(nom));
			if (!vu && mh_paths_push(l[k], json_string_value(nom)) != 0)
				return -1;
		}
	}
	return 0;
}

static int avertir_satellites(mh_paths *l, const char *code, const char *fr, const char *en, json_t *res)
{
	if (!l->n)
		return 0;
	mh_buf w[2];
	bool plein = false;
	for (int k = 0; k < 2; k++) {
		mh_buf_init(&w[k], 0);
		mh_buf_puts(&w[k], k ? en : fr);
		for (size_t i = 0; i < l->n; i++)
			mh_buf_putf(&w[k], "%s%s", i ? ", " : "", l->v[i]);
		mh_buf_puts(&w[k], k ? "; update the table" : " ; mettre la table à jour");
		plein = plein || mh_buf_failed(&w[k]);
	}
	if (!plein)
		avertir(res, code, w[0].data, nullptr, w[1].data);
	mh_buf_free(&w[0]);
	mh_buf_free(&w[1]);
	return plein ? -1 : 0;
}

/* Règle N : mesures lues dans les fichiers, deux moitiés de la session, écarts ; objet « mesures_n » du résultat. Une
 * moitié sans solution se dit (N9), elle n'arrête rien. */
static int controler(mh_survey_post_fn *post, void *ctx, const mh_survey_input *inp, const mh_paths *base, const mh_paths *atx,
		     const mh_survey_products *p, const json_t *ge, const json_t *g, bool gps_seul, const json_t *epoques,
		     json_t *res, signales *sig, char *err, size_t el)
{
	mh_paths a = {0};
	bool oom = mh_paths_push(&a, "mesures") != 0;
	for (size_t i = 0; i < inp->n_source; i++)
		oom |= mh_paths_push(&a, inp->source[i]) != 0;
	const char *flags[4] = {"--sp3", "--clk", "--bia", "--atx"};
	const mh_paths *lists[4] = {&p->sp3, &p->clk, &p->bia, atx};
	for (int f = 0; f < 4; f++)
		for (size_t i = 0; i < lists[f]->n; i++)
			oom |= mh_paths_push(&a, flags[f]) != 0 || mh_paths_push(&a, lists[f]->v[i]) != 0;
	if (inp->antenna && *inp->antenna)
		oom |= mh_paths_push(&a, "--antenna") != 0 || mh_paths_push(&a, inp->antenna) != 0;
	/* Base plus lente que 30 s : une époque par pas, comme la durée utile. Pas moyen d'une base qui change de cadence :
	 * 30 s, et la durée est alors sous-estimée. */
	double pas = 0.0, compte_s = 0.0;
	if (num(at(gps_seul ? g : ge, "step_s"), &pas) && pas > MH_LEVE_PAS_S && fabs(remainder(pas, MH_LEVE_PAS_S)) < 1e-6) {
		mh_buf t;
		mh_buf_init(&t, 0);
		compte_s = pas;
		mh_f64_display(pas, &t);
		oom |= mh_buf_failed(&t) || mh_paths_push(&a, "--pas") != 0 || mh_paths_push(&a, t.data) != 0;
		mh_buf_free(&t);
	}
	if (oom)
		mh_cli_ioerr(ENOMEM, err, el);
	json_t *doc = nullptr;
	int rc = oom ? -1 : run_commande(post, ctx, inp->tag, "mesures", "des mesures", &a, &doc, err, el);
	mh_paths_free(&a);
	if (rc != 0)
		return -1;
	mh_leve_mesures m = mh_leve_mesures_vides();
	mh_leve_mesures_relire(json_object_get(doc, "measures"), &m);
	m.antenne = inp->antenna;
	m.antenne_confirmee = inp->antenne_confirmee;
	m.voisine = inp->voisine;
	/* Époques réellement calculées, par le calcul retenu. */
	double couverts = NAN, intervalle = NAN;
	(void)!num(at(gps_seul ? g : ge, "steps"), &couverts);
	(void)!num(at(gps_seul ? g : ge, "longest_gap_s"), &intervalle);
	mh_leve_calcul_bilan(couverts, intervalle, compte_s, m.epoques, &m);
	(void)!num(at(gps_seul ? g : ge, "step_s"), &m.pas_calcul_s);
	double galileo = NAN;
	(void)!num(at(ge, "galileo_steps"), &galileo);
	/* Le second avis ne vaut que sur les pas que GPS seul a aussi calculés : sans ses orbites ou ses horloges, GPS ne
	 * confirme rien. */
	double gps = NAN;
	if (!gps_seul && num(at(g, "steps"), &gps))
		galileo = fmin(galileo, gps);
	mh_leve_galileo_bilan(galileo, couverts, &m);
	/* Comptés par le calcul lui-même : il a écarté ceux que la table n'a pas, s'il en reste. */
	double avec;
	const json_t *sans = at(gps_seul ? g : ge, "satellites_without_antenna");
	if (num(at(gps_seul ? g : ge, "satellites_with_antenna"), &avec)) {
		m.satellites_dans_table = avec > 0.0 ? MH_LEVE_OUI : MH_LEVE_NON;
		if (avec <= 0.0) /* calculés sans correction, pas écartés */
			sans = nullptr;
		m.satellites_ecartes = (double)json_array_size(sans);
	}
	size_t nd = 0;
	mh_survey_day *jours = mh_survey_days(inp->starts_at, inp->ends_at, &nd);
	for (size_t i = 0; jours && i < nd; i++)
		mh_leve_jours_ajouter(&m.jour, jours[i].year * 1000 + (int32_t)jours[i].doy);
	free(jours);
	mh_leve_position moitie[2] = {0};
	double t = milieu(epoques);
	for (int k = 0; k < 2 && !isnan(t); k++) {
		json_t *s = nullptr, *e = nullptr;
		char perdu[MH_CLI_ERR];
		if (run_post(post, ctx, inp->tag, gps_seul ? "G" : "G,E", base, k ? "-2" : "-1", k ? t : NAN, k ? NAN : t, &s, &e, perdu,
			     sizeof perdu) == 0) {
			moitie[k] = mh_leve_position_lire(s);
			oom |= signaler(sig, s) != 0;
		}
		json_decref(s);
		json_decref(e);
	}
	mh_leve_position tous[2] = {mh_leve_position_lire(ge), mh_leve_position_lire(g)};
	mh_leve_ecarts(&tous[0], &tous[1], gps_seul, &moitie[0], &moitie[1], &m);
	/* Les dernières heures seules. Session plus courte : elles sont toute la session, déjà calculée. */
	mh_leve_position fin = tous[gps_seul];
	double debut = dernieres_heures(epoques);
	if (!isnan(debut)) {
		json_t *s = nullptr, *e = nullptr;
		char perdu[MH_CLI_ERR];
		fin = (mh_leve_position){0};
		if (run_post(post, ctx, inp->tag, gps_seul ? "G" : "G,E", base, "-3", debut, NAN, &s, &e, perdu, sizeof perdu) == 0) {
			fin = mh_leve_position_lire(s);
			oom |= signaler(sig, s) != 0;
		}
		json_decref(s);
		json_decref(e);
	}
	mh_leve_fin_ecart(&tous[gps_seul], &fin, &m);
	double v[3];
	if (v3(at(res, "sigma_enu"), v) && v[0] >= 0.0 && v[1] >= 0.0) {
		m.sigma_plan_m = hypot(v[0], v[1]);
		m.sigma_haut_m = v[2];
	}
	m.autonome = inp->autonome;
	double haut;
	if (inp->autonome == MH_LEVE_OUI && v3(at(at(res, "itrf2020"), "arp"), v))
		mh_leve_ecart(inp->autonome_ecef, v, &m.autonome_plan_m, &haut);
	json_t *o = mh_leve_mesures_json(&m, MH_LEVE_CLES_TOUTES);
	/* Le seuil c est celui du jour où le levé est jugé, pas celui du calcul. */
	json_object_del(o, "c_plan_m");
	json_object_del(o, "c_haut_m");
	rc = o && !oom ? json_object_set_new(res, "mesures_n", o) : -1;
	if (rc == 0 && json_array_size(sans))
		rc = json_object_set_new(res, "satellites_without_antenna", json_deep_copy(sans));
	json_decref(doc);
	if (rc != 0)
		mh_cli_ioerr(ENOMEM, err, el);
	return rc;
}

int mh_survey_compute(mh_survey_post_fn *post, void *ctx, const mh_survey_input *inp, const mh_survey_products *p,
		      json_t **result, json_t **primary, char *err, size_t el)
{
	*result = *primary = nullptr;
	mh_paths base = {0};
	mh_paths atx = {0};
	signales sig = {0};
	json_t *ge = nullptr, *g = nullptr, *ge_ep = nullptr, *g_ep = nullptr;
	int rc = -1;
	bool oom = mh_paths_push(&base, "post") != 0;
	for (size_t i = 0; i < inp->n_source; i++)
		oom |= mh_paths_push(&base, inp->source[i]) != 0;
	const char *fixed[] = {"--mode", "static", "--decimate", "30", "--quiet", "--sat-antennas"};
	for (size_t i = 0; i < 6; i++)
		oom |= mh_paths_push(&base, fixed[i]) != 0;
	const char *flags[3] = {"--sp3", "--clk", "--bia"};
	const mh_paths *lists[3] = {&p->sp3, &p->clk, &p->bia};
	for (int f = 0; f < 3; f++)
		for (size_t i = 0; i < lists[f]->n; i++) {
			oom |= mh_paths_push(&base, flags[f]) != 0;
			oom |= mh_paths_push(&base, lists[f]->v[i]) != 0;
		}
	if (mh_survey_antex_files(&atx) != 0)
		oom = true;
	for (size_t i = 0; i < atx.n; i++) {
		oom |= mh_paths_push(&base, "--atx") != 0;
		oom |= mh_paths_push(&base, atx.v[i]) != 0;
	}
	if (inp->antenna) {
		size_t ts, tl;
		mh_trim_unicode(inp->antenna, strlen(inp->antenna), &ts, &tl);
		if (tl > 0 && !mh_survey_is_null_antenna(inp->antenna, strlen(inp->antenna))) {
			char *t = strndup(inp->antenna + ts, tl);
			oom |= !t || mh_paths_push(&base, "--antenna") != 0 || mh_paths_push(&base, t) != 0;
			free(t);
		}
	}
	if (inp->has_arp_height) {
		mh_buf h;
		mh_buf_init(&h, 0);
		mh_f64_display(inp->arp_height_m, &h);
		oom |= mh_buf_failed(&h) || mh_paths_push(&base, "--arp-height") != 0 || mh_paths_push(&base, h.data) != 0;
		mh_buf_free(&h);
	}
	if (oom) {
		mh_cli_ioerr(ENOMEM, err, el);
		goto out;
	}
	if (run_post(post, ctx, inp->tag, "G,E", &base, "", NAN, NAN, &ge, &ge_ep, err, el) != 0)
		goto out;
	if (run_post(post, ctx, inp->tag, "G", &base, "", NAN, NAN, &g, &g_ep, err, el) != 0)
		goto out;
	const json_t *pco = at(at(ge, "antenna"), "pco_neu");
	bool has_pco = json_is_object(pco);
	bool band5 = has_pco && (json_object_get(pco, "G5") || json_object_get(pco, "E5"));
	bool gps_only = has_pco && !band5;
	json_t *prim = gps_only ? g : ge;
	json_t *res = mh_survey_assemble(prim, inp, p);
	if (!res) {
		snprintf(err, el, "calcul sans solution");
		goto out;
	}
	double a[3], b[3], ra[3], rb[3], d[3];
	bool moyenne;
	bool pa = retenue(ge, a, ra, &moyenne), pb = retenue(g, b, rb, &moyenne);
	/* Propres au C, pour l'adoption (docs/hub-c/adoption-leve.md) : la position retenue contre la dernière
	 * solution du même calcul, puis contre celle de l'autre calcul. Aucun ne change la position. */
	if (gps_only)
		ecart_enu(rb, b, d);
	else
		ecart_enu(ra, a, d);
	json_object_set_new(res, "check_retained_minus_last_enu", mh_cli_jv(d, 3));
	if (pa && pb) {
		ecart_enu(ra, rb, d);
		json_object_set_new(res, "check_retained_enu", mh_cli_jv(d, 3));
		ecart_enu(a, b, d);
		json_object_set_new(res, "systems", json_string(gps_only ? "GPS" : "GPS + Galileo"));
		json_object_set_new(res, "check_ge_minus_g_enu", mh_cli_jv(d, 3));
		if (gps_only)
			avertir(res, "gps_only_position",
				"calibration d'antenne sans L5/E5a : position calculée en GPS seul (L1/L2), Galileo servant de contrôle", nullptr,
				"antenna calibration without L5/E5a: position computed with GPS only (L1/L2), Galileo used as a check");
		if (sqrt(d[0] * d[0] + d[1] * d[1]) > 0.01 || fabs(d[2]) > 0.02) {
			static const char *const DEBUT[2] = {"écart GPS+Galileo / GPS seul : ", "difference GPS+Galileo / GPS only: "};
			mh_buf m[2];
			for (int k = 0; k < 2; k++) {
				mh_buf_init(&m[k], 0);
				mh_buf_puts(&m[k], DEBUT[k]);
				for (int a_ = 0; a_ < 3; a_++) {
					mh_buf_puts(&m[k], a_ == 0 ? "E " : a_ == 1 ? " N " : " U ");
					mh_fmt_fixed(&m[k], d[a_], 3, true);
				}
				mh_buf_puts(&m[k], k ? " m (over 1 cm horizontally or 2 cm in height: to be examined)"
						     : " m (au-delà de 1 cm en plan ou 2 cm en hauteur : à examiner)");
			}
			if (!mh_buf_failed(&m[0]) && !mh_buf_failed(&m[1])) {
				char *fr = strdup(m[0].data);
				if (fr)
					virgules(fr);
				avertir(res, "solutions_differ", m[0].data, fr, m[1].data);
				free(fr);
			}
			mh_buf_free(&m[0]);
			mh_buf_free(&m[1]);
		}
	}
	/* Tous les calculs du levé : le retenu et le contrôle, puis les moitiés. */
	if (signaler(&sig, prim) != 0 || signaler(&sig, gps_only ? ge : g) != 0) {
		json_decref(res);
		mh_cli_ioerr(ENOMEM, err, el);
		goto out;
	}
	if (inp->controles && controler(post, ctx, inp, &base, &atx, p, ge, g, gps_only, gps_only ? g_ep : ge_ep, res, &sig, err, el) != 0) {
		json_decref(res);
		goto out;
	}
	if (avertir_satellites(&sig.sans_antenne, "satellites_without_antenna", "satellites absents de la table d'antennes, écartés du calcul : ",
			       "satellites missing from the antenna table, left out of the computation: ", res) != 0 ||
	    avertir_satellites(&sig.sans_variation, "satellites_without_variation",
			       "satellites dont une bande n'a pas de variation dans la table d'antennes, calculés avec le décalage seul : ",
			       "satellites with a band that has no variation in the antenna table, computed with the offset only: ", res) != 0) {
		json_decref(res);
		mh_cli_ioerr(ENOMEM, err, el);
		goto out;
	}
	*result = res;
	*primary = json_incref(prim);
	rc = 0;
out:
	json_decref(ge);
	json_decref(g);
	json_decref(ge_ep);
	json_decref(g_ep);
	mh_paths_free(&base);
	mh_paths_free(&atx);
	mh_paths_free(&sig.sans_antenne);
	mh_paths_free(&sig.sans_variation);
	return rc;
}

void mh_survey_sans_propres(json_t *result)
{
	json_object_del(result, "check_retained_enu");
	json_object_del(result, "check_retained_minus_last_enu");
	json_object_del(result, "mesures_n");
	json_object_del(result, "satellites_without_antenna");
	json_object_del(result, "warnings_text");
}

/* ------------------------------------------------------------------ règle N : fichiers d'un levé */

static int lire(const char *f, mh_buf *t, char *err, size_t el)
{
	char m[MH_CLI_ERR];
	mh_buf_init(t, SIZE_MAX / 2);
	if (mh_cli_read(f, t, m, sizeof m) == 0)
		return 0;
	snprintf(err, el, "%s : %s", f, m);
	mh_buf_free(t);
	return -1;
}

static int memoire(char *err, size_t el)
{
	mh_cli_ioerr(ENOMEM, err, el);
	return -1;
}

/* Biais de plusieurs jours réunis : leurs séries s'ajoutent. */
static int biais_ajouter(ge_bias_file *a, ge_bias_file *b)
{
	ge_osb_series *v = realloc(a->osb, (a->n + b->n + 1) * sizeof *v);
	if (!v)
		return -1;
	a->osb = v;
	if (b->n)
		memcpy(v + a->n, b->osb, b->n * sizeof *v);
	a->n += b->n;
	a->cap = a->n + 1;
	free(b->osb);
	*b = (ge_bias_file){0};
	return 0;
}

typedef struct {
	mh_leve_compte *c;
	bool debut;
} compteur;

static int compter(void *ctx, ge_epoch_obs *e, const ge_feeder *fd)
{
	(void)fd;
	compteur *k = ctx;
	if (!k->debut) {
		k->c->debut = e->t;
		k->debut = true;
	}
	return mh_leve_compter(k->c, e);
}

static int mesurer_rinex(const char *f, compteur *k, mh_leve_materiel *mat, char *err, size_t el)
{
	mh_buf t;
	if (lire(f, &t, err, el) != 0)
		return -1;
	mh_leve_materiel_rinex(mat, t.data ? t.data : "", t.len);
	ge_rinex_obs r = {0};
	ge_string e = {0};
	int pr = ge_parse_rinex_obs(t.data ? t.data : "", t.len, &r, &e), rc = -1;
	mh_buf_free(&t);
	if (pr == GC_ERR_DOMAIN)
		snprintf(err, el, "%s : %s", f, e.s ? e.s : "");
	else if (pr != GC_OK)
		rc = memoire(err, el);
	else
		rc = 0;
	for (size_t i = 0; rc == 0 && i < r.n_epochs; i++)
		if (compter(k, &r.epochs[i], nullptr) != 0)
			rc = memoire(err, el);
	ge_string_free(&e);
	if (pr == GC_OK)
		ge_rinex_obs_free(&r);
	return rc;
}

static int mesurer_rtcm(const mh_leve_entrees *e, compteur *k, mh_leve_materiel *mat, char *err, size_t el)
{
	mh_buf t;
	if (lire(e->rtcm, &t, err, el) != 0)
		return -1;
	int rc = mh_leve_materiel_rtcm(mat, (const uint8_t *)t.data, t.len);
	mh_buf_free(&t);
	if (rc != 0)
		return memoire(err, el);
	ge_feeder fd;
	if (mh_ppp_read_rtcm(e->rtcm, e->has_near, e->near, compter, k, &fd, err, el) != 0)
		return -1;
	ge_feeder_free(&fd);
	return 0;
}

/* Un genre de produits : jours et famille ; les biais sont aussi gardés. */
static int mesurer_produits(const mh_paths *l, mh_leve_genre genre, mh_leve_jours *jours, mh_leve_famille *famille,
			    ge_bias_file *bia, char *err, size_t el)
{
	mh_leve_produit p = {0};
	for (size_t i = 0; l && i < l->n; i++) {
		mh_buf t;
		if (lire(l->v[i], &t, err, el) != 0)
			return -1;
		const char *s = t.data ? t.data : "";
		mh_leve_produit_lire(&p, genre, s, t.len);
		ge_bias_file b = {0};
		bool plein = genre == MH_LEVE_BIA && (ge_parse_bia(s, t.len, &b) != GC_OK || biais_ajouter(bia, &b) != 0);
		ge_bias_file_free(&b);
		mh_buf_free(&t);
		if (plein)
			return memoire(err, el);
	}
	mh_leve_produit_bilan(&p, jours, famille);
	return 0;
}

static int lire_antex(const mh_paths *l, ge_antex *atx, char *err, size_t el)
{
	for (size_t i = 0; l && i < l->n; i++) {
		mh_buf t;
		if (lire(l->v[i], &t, err, el) != 0)
			return -1;
		ge_antex a = {0};
		int pr = ge_parse_antex(t.data ? t.data : "", t.len, &a);
		mh_buf_free(&t);
		if (pr == GC_OK && i == 0)
			*atx = a;
		else {
			if (pr == GC_OK)
				pr = ge_antex_merge_receivers(atx, &a);
			ge_antex_free(&a);
		}
		if (pr != GC_OK)
			return memoire(err, el);
	}
	return 0;
}

int mh_leve_mesurer(const mh_leve_entrees *e, mh_leve_mesures *m, char *err, size_t el)
{
	int rc = -1;
	ge_bias_file bia = {0};
	ge_antex atx = {0};
	mh_leve_compte c = {.debut = e->debut, .pas_s = e->pas_s, .max = e->max, .biais = &bia};
	compteur k = {&c, e->has_debut};
	mh_leve_materiel mat = {0};
	/* Produits d'abord : leurs jours se disent même si les mesures sont illisibles. */
	if (mesurer_produits(e->sp3, MH_LEVE_SP3, &m->jour_orbites, &m->famille_orbites, nullptr, err, el) != 0 ||
	    mesurer_produits(e->clk, MH_LEVE_CLK, &m->jour_horloges, &m->famille_horloges, nullptr, err, el) != 0 ||
	    mesurer_produits(e->bia, MH_LEVE_BIA, &m->jour_biais, &m->famille_biais, &bia, err, el) != 0 ||
	    lire_antex(e->atx, &atx, err, el) != 0)
		goto fin;
	mh_leve_antenne_mesurer(&atx, e->antenne, m);
	for (size_t i = 0; i < e->n_obs; i++)
		if (mesurer_rinex(e->obs[i], &k, &mat, err, el) != 0)
			goto fin;
	if (e->rtcm && mesurer_rtcm(e, &k, &mat, err, el) != 0)
		goto fin;
	mh_leve_compte_bilan(&c, m);
	m->changement = mat.change ? MH_LEVE_OUI : MH_LEVE_NON;
	/* Un flux RTCM peut ne pas annoncer d'antenne : rien à comparer. Un en-tête RINEX sans antenne en est un. */
	m->reglage_differe = e->rtcm && !mat.antenne[0]			  ? MH_LEVE_SANS_OBJET
			     : mh_leve_meme_antenne(e->antenne, mat.antenne) ? MH_LEVE_NON
									  : MH_LEVE_OUI;
	rc = 0;
fin:
	mh_leve_compte_free(&c);
	ge_bias_file_free(&bia);
	ge_antex_free(&atx);
	return rc;
}

int mh_leve_mesures_commande(int argc, char **a, char *err, size_t el)
{
	mh_paths obs = {0}, sp3 = {0}, clk = {0}, bia = {0}, atx = {0};
	mh_leve_entrees e = {.sp3 = &sp3, .clk = &clk, .bia = &bia, .atx = &atx, .max = INT64_C(1) << 40};
	const char *json = nullptr;
	int rc = -1;
	for (int i = 0; i < argc; i += 2) {
		static const char *const LISTES[5] = {"--obs", "--sp3", "--clk", "--bia", "--atx"};
		mh_paths *const listes[5] = {&obs, &sp3, &clk, &bia, &atx};
		if (i + 1 >= argc) {
			snprintf(err, el, "valeur manquante après %s", a[i]);
			goto fin;
		}
		const char *v = a[i + 1];
		int l = 0;
		while (l < 5 && strcmp(a[i], LISTES[l]) != 0)
			l++;
		if (l < 5) {
			if (mh_paths_push(listes[l], v) != 0) {
				(void)memoire(err, el);
				goto fin;
			}
		} else if (!strcmp(a[i], "--rtcm"))
			e.rtcm = v;
		else if (!strcmp(a[i], "--antenna"))
			e.antenne = v;
		else if (!strcmp(a[i], "--json"))
			json = v;
		else if (!strcmp(a[i], "--near")) {
			double t;
			if (mh_cli_f64(v, &t, err, el) != 0)
				goto fin;
			e.near = ge_epoch_from_unix_utc(t, nullptr);
			e.has_near = true;
		} else if (!strcmp(a[i], "--pas")) {
			if (mh_cli_f64(v, &e.pas_s, err, el) != 0)
				goto fin;
		} else if (strcmp(a[i], "--nav") != 0) {
			snprintf(err, el, "option inconnue %s", a[i]);
			goto fin;
		}
	}
	e.obs = (const char *const *)obs.v;
	e.n_obs = obs.n;
	if (!json || (!obs.n && !e.rtcm)) {
		snprintf(err, el, "--json, et --obs ou --rtcm requis");
		goto fin;
	}
	mh_leve_mesures m = mh_leve_mesures_vides();
	if (mh_leve_mesurer(&e, &m, err, el) != 0)
		goto fin;
	json_t *doc = json_pack("{s:o}", "measures", mh_leve_mesures_json(&m, MH_LEVE_CLES_MESURES));
	mh_buf t;
	mh_buf_init(&t, SIZE_MAX / 4);
	if (doc && mh_json_dump_pretty(doc, &t) == 0 && !mh_buf_failed(&t))
		rc = mh_cli_write(json, t.data, t.len, err, el);
	else
		(void)memoire(err, el);
	mh_buf_free(&t);
	json_decref(doc);
fin:
	mh_paths_free(&obs);
	mh_paths_free(&sp3);
	mh_paths_free(&clk);
	mh_paths_free(&bia);
	mh_paths_free(&atx);
	return rc;
}
