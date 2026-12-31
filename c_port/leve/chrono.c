/*
 * Dates de chrono 0.4.45 (voir chrono.h) : reprise de format/parse.rs (parse_rfc3339_relaxed,
 * parse_internal pour les éléments Numeric, Space, Literal, Fixed::Nanosecond), format/scan.rs
 * (number, nanosecond, timezone_offset, colon_or_space), format/parsed.rs (set_*, to_datetime)
 * et format/formatting.rs (write_rfc3339). Comparé à chrono par l'oracle (tools/compare_chrono.py).
 *
 * chrono : Copyright (c) 2014--2026, Kang Seonghoon and contributors. Pris sous licence MIT : texte
 * complet dans THIRD_PARTY.md.
 */
#include "chrono.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "text.h"

#include "mh_common.h"

int64_t mh_days_from_civil(int64_t y, int64_t m, int64_t d)
{
	y -= m <= 2;
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	int64_t yoe = y - era * 400;
	int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

void mh_civil_from_days(int64_t z, int64_t *y, int64_t *m, int64_t *d)
{
	z += 719468;
	int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	int64_t doe = z - era * 146097;
	int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	int64_t mp = (5 * doy + 2) / 153;
	*d = doy - (153 * mp + 2) / 5 + 1;
	*m = mp + (mp < 10 ? 3 : -9);
	*y = yoe + era * 400 + (*m <= 2);
}

/* ---- lecture ---- */

static const char *const E_OUT_OF_RANGE = "input is out of range";
static const char *const E_IMPOSSIBLE = "no possible date and time matching input";
static const char *const E_INVALID = "input contains invalid characters";
static const char *const E_TOO_SHORT = "premature end of input";
static const char *const E_TOO_LONG = "trailing input";

typedef struct {
	const unsigned char *s;
	size_t n; /* reste : s[0..n) */
} cur;

static uint32_t cp_at(const cur *c, size_t *len)
{
	unsigned char b = c->s[0];
	size_t k = b < 0x80 ? 0 : b < 0xe0 ? 1 : b < 0xf0 ? 2 : 3;
	if (k >= c->n) {
		*len = 1;
		return 0xfffd;
	}
	uint32_t v = k == 0 ? b : k == 1 ? (b & 0x1fu) : k == 2 ? (b & 0x0fu) : (b & 0x07u);
	for (size_t i = 1; i <= k; i++)
		v = (v << 6) | (c->s[i] & 0x3fu);
	*len = k + 1;
	return v;
}

static void adv(cur *c, size_t k)
{
	c->s += k;
	c->n -= k;
}

/* str::trim_start (char::is_whitespace) */
static void trim_start(cur *c)
{
	while (c->n) {
		size_t l;
		if (!mh_uni_space(cp_at(c, &l)))
			break;
		adv(c, l);
	}
}

/* scan::number : de min à max chiffres ; nullptr ou l'erreur. */
static const char *number(cur *c, size_t min, size_t max, int64_t *out)
{
	if (c->n < min)
		return E_TOO_SHORT;
	int64_t v = 0;
	size_t i = 0;
	for (; i < c->n && i < max; i++) {
		unsigned char ch = c->s[i];
		if (ch < '0' || ch > '9') {
			if (i < min)
				return E_INVALID;
			break;
		}
		if (ckd_mul(&v, v, (int64_t)10) || ckd_add(&v, v, (int64_t)(ch - '0')))
			return E_OUT_OF_RANGE;
	}
	adv(c, i);
	*out = v;
	return nullptr;
}

typedef struct {
	bool has_year, has_month, has_day, has_hour, has_min, has_sec, has_nano, has_off;
	int32_t year;
	uint32_t month, day, hdiv, hmod, minute, second, nano;
	int32_t off;
} parsed;

#define SET(field, flag, v)                                                                                       \
	do {                                                                                                      \
		if (p->flag && p->field != (v))                                                                   \
			return E_IMPOSSIBLE;                                                                       \
		p->flag = true;                                                                                   \
		p->field = (v);                                                                                   \
	} while (0)

static const char *set_year(parsed *p, int64_t v)
{
	if (v < INT32_MIN || v > INT32_MAX)
		return E_OUT_OF_RANGE;
	SET(year, has_year, (int32_t)v);
	return nullptr;
}

/* Numeric : blancs mangés, signe pour l'année seulement. */
static const char *numeric(cur *c, parsed *p, char what)
{
	trim_start(c);
	int64_t v;
	const char *e;
	if (what == 'Y') {
		if (c->n && c->s[0] == '-') {
			adv(c, 1);
			if ((e = number(c, 1, SIZE_MAX, &v)))
				return e;
			v = -v; /* 0 - v : jamais de débordement (v >= 0) */
		} else if (c->n && c->s[0] == '+') {
			adv(c, 1);
			if ((e = number(c, 1, SIZE_MAX, &v)))
				return e;
		} else if ((e = number(c, 1, 4, &v))) {
			return e;
		}
		return set_year(p, v);
	}
	if ((e = number(c, 1, 2, &v)))
		return e;
	switch (what) {
	case 'm':
		if (v < 1 || v > 12)
			return E_OUT_OF_RANGE;
		SET(month, has_month, (uint32_t)v);
		break;
	case 'd':
		if (v < 1 || v > 31)
			return E_OUT_OF_RANGE;
		SET(day, has_day, (uint32_t)v);
		break;
	case 'H': {
		if (v > 23)
			return E_OUT_OF_RANGE;
		uint32_t dv = v >= 12, md = (uint32_t)v - 12 * dv;
		SET(hdiv, has_hour, dv);
		p->hmod = md;
		break;
	}
	case 'M':
		if (v > 59)
			return E_OUT_OF_RANGE;
		SET(minute, has_min, (uint32_t)v);
		break;
	case 'S':
		if (v > 60)
			return E_OUT_OF_RANGE;
		SET(second, has_sec, (uint32_t)v);
		break;
	default:
		break;
	}
	return nullptr;
}

static const char *literal(cur *c, char ch)
{
	if (c->n < 1)
		return E_TOO_SHORT;
	if (c->s[0] != (unsigned char)ch)
		return E_INVALID;
	adv(c, 1);
	return nullptr;
}

/* Fixed::Nanosecond : « . » puis 1 à 9 chiffres (le reste des chiffres sauté). */
static const char *fraction(cur *c, parsed *p)
{
	if (!c->n || c->s[0] != '.')
		return nullptr;
	adv(c, 1);
	size_t before = c->n;
	int64_t v;
	const char *e = number(c, 1, 9, &v);
	if (e)
		return e;
	static const int64_t SCALE[10] = {0, 100000000, 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1};
	v *= SCALE[before - c->n];
	while (c->n && c->s[0] >= '0' && c->s[0] <= '9')
		adv(c, 1);
	SET(nano, has_nano, (uint32_t)v);
	return nullptr;
}

/* scan::timezone_offset(s, colon_or_space, allow_zulu, !allow_missing_minutes, allow_tz_minus_sign) */
static const char *tz_offset(cur *c, int32_t *out)
{
	if (c->n && (c->s[0] == 'Z' || c->s[0] == 'z')) {
		adv(c, 1);
		*out = 0;
		return nullptr;
	}
	if (!c->n)
		return E_TOO_SHORT;
	bool neg;
	if (c->s[0] == '+') {
		neg = false;
		adv(c, 1);
	} else if (c->s[0] == '-') {
		neg = true;
		adv(c, 1);
	} else if (c->n >= 3 && c->s[0] == 0xe2 && c->s[1] == 0x88 && c->s[2] == 0x92) { /* U+2212 */
		neg = true;
		adv(c, 3);
	} else {
		return E_INVALID;
	}
	if (c->n < 2)
		return E_TOO_SHORT;
	if (c->s[0] < '0' || c->s[0] > '9' || c->s[1] < '0' || c->s[1] > '9')
		return E_INVALID;
	int32_t h = (c->s[0] - '0') * 10 + (c->s[1] - '0');
	adv(c, 2);
	/* colon_or_space : « : » ou blancs, autant qu'il y en a */
	while (c->n) {
		size_t l;
		uint32_t cp = cp_at(c, &l);
		if (cp != ':' && !mh_uni_space(cp))
			break;
		adv(c, l);
	}
	if (c->n < 2)
		return E_TOO_SHORT;
	unsigned char m1 = c->s[0], m2 = c->s[1];
	int32_t m;
	if (m1 >= '0' && m1 <= '5' && m2 >= '0' && m2 <= '9')
		m = (m1 - '0') * 10 + (m2 - '0');
	else if (m1 >= '6' && m1 <= '9' && m2 >= '0' && m2 <= '9')
		return E_OUT_OF_RANGE;
	else
		return E_INVALID;
	adv(c, 2);
	int32_t sec = h * 3600 + m * 60;
	*out = neg ? -sec : sec;
	return nullptr;
}

static bool leap(int64_t y)
{
	return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

const char *mh_chrono_parse(const char *str, size_t n, int64_t *secs, int32_t *nanos)
{
	cur c = {(const unsigned char *)str, n};
	parsed p = {0};
	const char *e;
	/* DATE_ITEMS : Year, Space, « - », Month, Space, « - », Day */
	if ((e = numeric(&c, &p, 'Y')))
		return e;
	trim_start(&c);
	if ((e = literal(&c, '-')) || (e = numeric(&c, &p, 'm')))
		return e;
	trim_start(&c);
	if ((e = literal(&c, '-')) || (e = numeric(&c, &p, 'd')))
		return e;
	if (!c.n)
		return E_TOO_SHORT;
	if (c.s[0] != 't' && c.s[0] != 'T' && c.s[0] != ' ')
		return E_INVALID;
	adv(&c, 1);
	/* TIME_ITEMS : Hour, Space, « : », Minute, Space, « : », Second, Nanosecond, Space */
	if ((e = numeric(&c, &p, 'H')))
		return e;
	trim_start(&c);
	if ((e = literal(&c, ':')) || (e = numeric(&c, &p, 'M')))
		return e;
	trim_start(&c);
	if ((e = literal(&c, ':')) || (e = numeric(&c, &p, 'S')) || (e = fraction(&c, &p)))
		return e;
	trim_start(&c);
	trim_start(&c);
	int32_t off;
	if (c.n >= 3 && (c.s[0] | 0x20) == 'u' && (c.s[1] | 0x20) == 't' && (c.s[2] | 0x20) == 'c') {
		adv(&c, 3);
		off = 0;
	} else if ((e = tz_offset(&c, &off))) {
		return e;
	}
	p.has_off = true;
	p.off = off;
	/* FromStr : rien après, sauf des blancs */
	trim_start(&c);
	if (c.n)
		return E_TOO_LONG;
	/* to_datetime : date (NaiveDate::from_ymd_opt), heure, décalage, puis UTC */
	int64_t y = p.year;
	static const uint32_t MDAYS[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if (y < MH_CHRONO_MIN_YEAR || y > MH_CHRONO_MAX_YEAR ||
	    p.day > MDAYS[p.month - 1] + (p.month == 2 && leap(y)))
		return E_OUT_OF_RANGE;
	uint32_t sec = p.second, nano = p.has_nano ? p.nano : 0;
	/* horodate (time) : une seconde intercalaire (:60) est lue 59,999999999, fraction ignorée
	 * (chrono la gardait en nanosecondes >= 10^9). */
	if (sec == 60) {
		sec = 59;
		nano = 999999999u;
	}
	if (p.off <= -86400 || p.off >= 86400)
		return E_OUT_OF_RANGE;
	int64_t days = mh_days_from_civil(y, p.month, p.day);
	int64_t t = days * 86400 + (int64_t)(p.hdiv * 12 + p.hmod) * 3600 + (int64_t)p.minute * 60 + sec - p.off;
	/* checked_sub_offset : le résultat doit rester dans la plage de NaiveDateTime */
	int64_t lo = mh_days_from_civil(MH_CHRONO_MIN_YEAR, 1, 1) * 86400;
	int64_t hi = mh_days_from_civil(MH_CHRONO_MAX_YEAR, 12, 31) * 86400 + 86399;
	if (t < lo || t > hi)
		return E_IMPOSSIBLE;
	*secs = t;
	*nanos = (int32_t)nano;
	return nullptr;
}

/* ---- écriture ---- */

static bool split(int64_t secs, int64_t *y, int64_t *mo, int64_t *d, int64_t *h, int64_t *mi, int64_t *s)
{
	int64_t lo = mh_days_from_civil(MH_CHRONO_MIN_YEAR, 1, 1) * 86400;
	int64_t hi = mh_days_from_civil(MH_CHRONO_MAX_YEAR, 12, 31) * 86400 + 86399;
	if (secs < lo || secs > hi)
		return false;
	int64_t days = secs >= 0 ? secs / 86400 : -((-secs + 86399) / 86400);
	int64_t rem = secs - days * 86400;
	mh_civil_from_days(days, y, mo, d);
	*h = rem / 3600;
	*mi = rem / 60 % 60;
	*s = rem % 60;
	return true;
}

static int ymd(char *out, size_t cap, int64_t y, int64_t mo, int64_t d)
{
	if (y >= 0 && y <= 9999)
		return snprintf(out, cap, "%04" PRId64 "-%02" PRId64 "-%02" PRId64, y, mo, d);
	/* {year:+05} */
	return snprintf(out, cap, "%c%04" PRId64 "-%02" PRId64 "-%02" PRId64, y < 0 ? '-' : '+', y < 0 ? -y : y, mo, d);
}

static bool rfc3339(int64_t secs, int32_t nanos, bool auto_si, char out[64])
{
	int64_t y, mo, d, h, mi, s;
	if (!split(secs, &y, &mo, &d, &h, &mi, &s))
		return false;
	int32_t ns = nanos;
	if (ns >= 1000000000) {
		s += 1;
		ns -= 1000000000;
	}
	int k = ymd(out, 64, y, mo, d);
	k += snprintf(out + k, (size_t)(64 - k), "T%02" PRId64 ":%02" PRId64 ":%02" PRId64, h, mi, s);
	if (auto_si && ns != 0) {
		if (ns % 1000000 == 0)
			k += snprintf(out + k, (size_t)(64 - k), ".%03" PRId32, ns / 1000000);
		else if (ns % 1000 == 0)
			k += snprintf(out + k, (size_t)(64 - k), ".%06" PRId32, ns / 1000);
		else
			k += snprintf(out + k, (size_t)(64 - k), ".%09" PRId32, ns);
	}
	snprintf(out + k, (size_t)(64 - k), "Z");
	return true;
}

bool mh_chrono_ser(int64_t secs, int32_t nanos, char out[64])
{
	return rfc3339(secs, nanos, true, out);
}

bool mh_chrono_secs(int64_t secs, int32_t nanos, char out[64])
{
	return rfc3339(secs, nanos, false, out);
}

void mh_chrono_dm_hm(int64_t secs, int32_t nanos, bool day, char out[32])
{
	(void)nanos;
	int64_t y, mo, d, h, mi, s;
	if (!split(secs, &y, &mo, &d, &h, &mi, &s)) {
		snprintf(out, 32, "?");
		return;
	}
	if (day)
		snprintf(out, 32, "%02" PRId64 "/%02" PRId64 " %02" PRId64 ":%02" PRId64, d, mo, h, mi);
	else
		snprintf(out, 32, "%02" PRId64 ":%02" PRId64, h, mi);
}

bool mh_chrono_pg(int64_t secs, int32_t nanos, char out[64])
{
	int64_t y, mo, d, h, mi, s;
	if (!split(secs, &y, &mo, &d, &h, &mi, &s))
		return false;
	/* sqlx (time, comme chrono avant lui) envoie les microsecondes depuis 2000-01-01 tronquées
	 * vers zéro : avant 2000, une fraction plus fine que la microseconde arrondit vers le haut. */
	const int64_t e2000 = 946684800;
	int64_t rel = secs - e2000, n = nanos;
	rel += n / 1000000000;
	n %= 1000000000;
	int64_t rel_us = rel < 0 && n > 0 ? (rel + 1) * 1000000 + (n - 1000000000) / 1000 : rel * 1000000 + n / 1000;
	int64_t t_s = rel_us >= 0 ? rel_us / 1000000 : -((-rel_us + 999999) / 1000000);
	int64_t us = rel_us - t_s * 1000000;
	if (!split(t_s + e2000, &y, &mo, &d, &h, &mi, &s))
		return false;
	/* PostgreSQL : années 4713 av. J.-C. à 294276 ; avant l'an 1, « BC » (année 0 = 1 BC). */
	if (y < -4712 || y > 294276)
		return false;
	bool bc = y <= 0;
	int64_t yy = bc ? 1 - y : y;
	snprintf(out, 64, "%04" PRId64 "-%02" PRId64 "-%02" PRId64 " %02" PRId64 ":%02" PRId64 ":%02" PRId64 ".%06" PRId64 "+00%s",
		 yy, mo, d, h, mi, s, us, bc ? " BC" : "");
	return true;
}

bool mh_chrono_from_pg(const char *pg, int64_t *secs, int32_t *nanos)
{
	int y, mo, d, h, mi, s, used = 0;
	if (!pg || sscanf(pg, "%d-%d-%d %d:%d:%d%n", &y, &mo, &d, &h, &mi, &s, &used) != 6)
		return false;
	const char *q = pg + used;
	int32_t ns = 0;
	if (*q == '.') {
		int32_t scale = 100000000;
		for (q++; *q >= '0' && *q <= '9'; q++) {
			ns += (*q - '0') * scale;
			scale /= 10;
		}
	}
	int off = 0;
	if (*q == '+' || *q == '-') {
		int oh = 0, om = 0;
		if (sscanf(q + 1, "%d:%d", &oh, &om) < 1)
			return false;
		off = (*q == '-' ? -1 : 1) * (oh * 3600 + om * 60);
	}
	bool bc = strstr(q, "BC") != nullptr;
	int64_t yy = bc ? 1 - (int64_t)y : y;
	*secs = mh_days_from_civil(yy, mo, d) * 86400 + h * 3600 + mi * 60 + s - off;
	*nanos = ns;
	return true;
}
