#include "text.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mh_common.h"

bool mh_uni_space(uint32_t c)
{
	return (c >= 0x09 && c <= 0x0d) || c == 0x20 || c == 0x85 || c == 0xa0 || c == 0x1680 ||
	       (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f ||
	       c == 0x205f || c == 0x3000;
}

static size_t dec_fwd(const unsigned char *s, size_t n, uint32_t *cp)
{
	unsigned char c = s[0];
	size_t k = c < 0x80 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
	if (k >= n) {
		*cp = 0xfffd;
		return 1;
	}
	uint32_t v = k == 0 ? c : k == 1 ? (c & 0x1fu) : k == 2 ? (c & 0x0fu) : (c & 0x07u);
	for (size_t i = 1; i <= k; i++)
		v = (v << 6) | (s[i] & 0x3fu);
	*cp = v;
	return k + 1;
}

void mh_trim_unicode(const char *str, size_t n, size_t *start, size_t *len)
{
	const unsigned char *s = (const unsigned char *)str;
	size_t a = 0, z = n;
	while (a < z) {
		uint32_t cp;
		size_t k = dec_fwd(s + a, z - a, &cp);
		if (!mh_uni_space(cp))
			break;
		a += k;
	}
	while (z > a) {
		size_t b = z - 1;
		while (b > a && (s[b] & 0xc0) == 0x80)
			b--;
		uint32_t cp;
		dec_fwd(s + b, z - b, &cp);
		if (!mh_uni_space(cp))
			break;
		z = b;
	}
	*start = a;
	*len = z - a;
}

size_t mh_utf8_chars(const char *s, size_t n)
{
	size_t c = 0;
	for (size_t i = 0; i < n; i++)
		c += ((unsigned char)s[i] & 0xc0) != 0x80;
	return c;
}

void mh_form_encode(const char *s, size_t n, mh_buf *out)
{
	static const char hex[] = "0123456789ABCDEF";
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		    c == '*' || c == '-' || c == '.' || c == '_')
			mh_buf_putc(out, (char)c);
		else if (c == ' ')
			mh_buf_putc(out, '+');
		else {
			char e[3] = {'%', hex[c >> 4], hex[c & 15]};
			mh_buf_put(out, e, 3);
		}
	}
}

int mh_pg_ts_rfc3339(const char *pg, bool z, char out[64])
{
	/* « AAAA-MM-JJ HH:MM:SS[.ffffff]+00 » (TimeZone UTC, DateStyle ISO) */
	int y, mo, d, h, mi, s;
	int used = 0;
	if (sscanf(pg, "%4d-%2d-%2d %2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &s, &used) != 6)
		return -1;
	const char *p = pg + used;
	long us = 0;
	if (*p == '.') {
		p++;
		int digits = 0;
		while (*p >= '0' && *p <= '9') {
			if (digits < 6)
				us = us * 10 + (*p - '0');
			digits++;
			p++;
		}
		for (; digits < 6; digits++)
			us *= 10;
	}
	if (strcmp(p, "+00") != 0)
		return -1;
	char frac[16] = "";
	long ns = us * 1000;
	if (ns == 0)
		frac[0] = '\0';
	else if (ns % 1000000 == 0)
		snprintf(frac, sizeof frac, ".%03ld", ns / 1000000);
	else
		snprintf(frac, sizeof frac, ".%06ld", us);
	snprintf(out, 64, "%04d-%02d-%02dT%02d:%02d:%02d%s%s", y, mo, d, h, mi, s, frac,
		 z ? "Z" : "+00:00");
	return 0;
}

/* String::from_utf8_lossy : U+FFFD par sous-suite maximale invalide. */
void mh_utf8_lossy(const char *p, size_t len, mh_buf *out)
{
	const unsigned char *s = (const unsigned char *)p;
	size_t i = 0;
	while (i < len) {
		unsigned char c = s[i];
		size_t need;
		unsigned char lo = 0x80, hi = 0xbf;
		if (c < 0x80) {
			mh_buf_putc(out, (char)c);
			i++;
			continue;
		} else if (c >= 0xc2 && c <= 0xdf) {
			need = 1;
		} else if (c >= 0xe0 && c <= 0xef) {
			need = 2;
			if (c == 0xe0)
				lo = 0xa0;
			if (c == 0xed)
				hi = 0x9f;
		} else if (c >= 0xf0 && c <= 0xf4) {
			need = 3;
			if (c == 0xf0)
				lo = 0x90;
			if (c == 0xf4)
				hi = 0x8f;
		} else {
			mh_buf_puts(out, "\xef\xbf\xbd");
			i++;
			continue;
		}
		size_t k = 1;
		for (; k <= need && i + k < len; k++) {
			unsigned char b = s[i + k];
			unsigned char l = k == 1 ? lo : 0x80, h = k == 1 ? hi : 0xbf;
			if (b < l || b > h)
				break;
		}
		if (k == need + 1) {
			mh_buf_put(out, s + i, need + 1);
			i += need + 1;
		} else {
			mh_buf_puts(out, "\xef\xbf\xbd"); /* sous-suite maximale invalide */
			i += k;
		}
	}
}

/* Scalaire Unicode en s[0..n) (n ≥ 1) ; rend sa longueur en octets. */
size_t mh_utf8_dec(const unsigned char *s, size_t n, uint32_t *cp)
{
	unsigned char b = s[0];
	size_t k = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
	if (k > n)
		k = n;
	if (k == 1)
		*cp = b;
	else if (k == 2)
		*cp = ((b & 0x1Fu) << 6) | (s[1] & 0x3Fu);
	else if (k == 3)
		*cp = ((b & 0x0Fu) << 12) | ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
	else
		*cp = ((b & 0x07u) << 18) | ((s[1] & 0x3Fu) << 12) | ((s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
	return k;
}

/* str::split_whitespace : mot suivant à partir de *pos (début et longueur) ; faux s'il n'y en a
 * plus. */
bool mh_next_word(const char *str, size_t n, size_t *pos, size_t *ws, size_t *wl)
{
	const unsigned char *s = (const unsigned char *)str;
	size_t i = *pos;
	uint32_t cp;
	while (i < n) {
		size_t k = mh_utf8_dec(s + i, n - i, &cp);
		if (!mh_uni_space(cp))
			break;
		i += k;
	}
	if (i >= n) {
		*pos = n;
		return false;
	}
	size_t a = i;
	while (i < n) {
		size_t k = mh_utf8_dec(s + i, n - i, &cp);
		if (mh_uni_space(cp))
			break;
		i += k;
	}
	*ws = a;
	*wl = i - a;
	*pos = i;
	return true;
}

/* f64 comme Display de Rust : chiffres du plus court aller-retour, sans exposant. */
void mh_f64_display(double v, mh_buf *out)
{
	if (isnan(v)) {
		mh_buf_puts(out, "NaN");
		return;
	}
	if (isinf(v)) {
		mh_buf_puts(out, v > 0 ? "inf" : "-inf");
		return;
	}
	if (signbit(v))
		mh_buf_putc(out, '-');
	v = fabs(v);
	if (v == 0) {
		mh_buf_putc(out, '0');
		return;
	}
	char e[64];
	for (int p = 1; p <= 17; p++) {
		snprintf(e, sizeof e, "%.*e", p - 1, v);
		if (strtod(e, nullptr) == v)
			break;
	}
	/* e : « d.ddde±XX » */
	char dig[32];
	size_t nd = 0;
	const char *q = e;
	for (; *q && *q != 'e'; q++)
		if (*q >= '0' && *q <= '9' && nd < sizeof dig)
			dig[nd++] = *q;
	long ex = strtol(q + 1, nullptr, 10); /* position de la virgule : après ex + 1 chiffres */
	while (nd > 1 && dig[nd - 1] == '0')
		nd--;
	long point = ex + 1;
	if (point <= 0) {
		mh_buf_puts(out, "0.");
		for (long i = 0; i < -point; i++)
			mh_buf_putc(out, '0');
		mh_buf_put(out, dig, nd);
	} else if ((size_t)point >= nd) {
		mh_buf_put(out, dig, nd);
		for (long i = (long)nd; i < point; i++)
			mh_buf_putc(out, '0');
	} else {
		mh_buf_put(out, dig, (size_t)point);
		mh_buf_putc(out, '.');
		mh_buf_put(out, dig + point, nd - (size_t)point);
	}
}

bool mh_utf8_valid(const char *s, size_t n)
{
	const unsigned char *u = (const unsigned char *)s;
	size_t i = 0;
	while (i < n) {
		unsigned char c = u[i];
		if (c < 0x80) {
			i++;
			continue;
		}
		size_t k;
		uint32_t cp;
		if (c >= 0xc2 && c <= 0xdf) {
			k = 1;
			cp = c & 0x1f;
		} else if (c >= 0xe0 && c <= 0xef) {
			k = 2;
			cp = c & 0x0f;
		} else if (c >= 0xf0 && c <= 0xf4) {
			k = 3;
			cp = c & 0x07;
		} else
			return false;
		if (n - i <= k)
			return false;
		for (size_t j = 1; j <= k; j++) {
			if ((u[i + j] & 0xc0) != 0x80)
				return false;
			cp = (cp << 6) | (u[i + j] & 0x3f);
		}
		if ((k == 2 && cp < 0x800) || (k == 3 && (cp < 0x10000 || cp > 0x10ffff)) ||
		    (cp >= 0xd800 && cp <= 0xdfff))
			return false;
		i += k + 1;
	}
	return true;
}

static bool ieq(const char *s, size_t n, const char *lit)
{
	size_t l = strlen(lit);
	if (n != l)
		return false;
	for (size_t i = 0; i < n; i++) {
		char a = s[i];
		if (a >= 'A' && a <= 'Z')
			a = (char)(a - 'A' + 'a');
		if (a != lit[i])
			return false;
	}
	return true;
}

/* f64::from_str (core::num::dec2flt) : signe facultatif, puis « inf », « infinity » ou « nan »
 * (casse indifférente), ou chiffres [. chiffres] [e|E [signe] chiffres] avec au moins un chiffre
 * avant l'exposant. Valeur arrondie au plus près (strtod de la glibc, exact comme dec2flt) sur un
 * texte déjà validé. */
const char *mh_parse_f64(const char *s, size_t n, double *out)
{
	if (n == 0)
		return "cannot parse float from empty string";
	size_t i = 0;
	bool neg = false;
	if (s[0] == '+' || s[0] == '-') {
		neg = s[0] == '-';
		i = 1;
	}
	if (ieq(s + i, n - i, "inf") || ieq(s + i, n - i, "infinity")) {
		*out = neg ? -HUGE_VAL : HUGE_VAL;
		return nullptr;
	}
	if (ieq(s + i, n - i, "nan")) {
		*out = neg ? -NAN : NAN;
		return nullptr;
	}
	size_t digits = 0, j = i;
	while (j < n && s[j] >= '0' && s[j] <= '9')
		j++, digits++;
	if (j < n && s[j] == '.') {
		j++;
		while (j < n && s[j] >= '0' && s[j] <= '9')
			j++, digits++;
	}
	if (digits == 0)
		return "invalid float literal";
	if (j < n && (s[j] == 'e' || s[j] == 'E')) {
		j++;
		if (j < n && (s[j] == '+' || s[j] == '-'))
			j++;
		size_t e = 0;
		while (j < n && s[j] >= '0' && s[j] <= '9')
			j++, e++;
		if (e == 0)
			return "invalid float literal";
	}
	if (j != n)
		return "invalid float literal";
	char court[64]; /* les nombres ordinaires (dates, mesures) ne demandent pas de mémoire */
	char *tmp = n < sizeof court ? court : malloc(n + 1);
	if (!tmp)
		return "out of memory";
	memcpy(tmp, s, n);
	tmp[n] = 0;
	*out = strtod(tmp, nullptr); /* ERANGE : ±inf ou 0 arrondi, comme dec2flt */
	if (tmp != court)
		free(tmp);
	return nullptr;
}
