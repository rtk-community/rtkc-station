/*
 * Écriture JSON identique à serde_json::to_string (sans preserve_order) : objets à clés triées
 * octet par octet (BTreeMap), sortie compacte, échappements de serde_json (\" \\ \b \f \n \r \t,
 * autres caractères de contrôle en \u00xx minuscules, rien d'autre), nombres réels au format de
 * zmij 1.0.23 (le plus court qui relit la même valeur ; notation fixe pour un exposant de -5 à 15 :
 * « 48.8566 », « 100.0 », « 0.00001 » ; sinon « 1e+16 », « 1.5e-7 »), réels non finis en null.
 *
 * Lecture (mh_json_parse_serde) : comme serde_json::from_str::<Value> SANS « float_roundtrip »
 * (réglage du hub) : mantisse sur 64 bits, chiffres en trop ignorés, puis mantisse × 10^e en
 * arithmétique flottante (pas toujours l'arrondi correct de strtod) ; « -0 » devient -0.0.
 *
 * jansson (json_dumps) écrit les réels avec 17 chiffres (« 48.856599999999998 ») et les
 * contrôles en majuscules : d'où cette écriture.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "text.h"

#include "mh_common.h"

static void put_string(const char *s, size_t n, mh_buf *out)
{
	static const char HEX[] = "0123456789abcdef";
	mh_buf_putc(out, '"');
	size_t run = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		const char *esc = nullptr;
		char u[7];
		switch (c) {
		case '"': esc = "\\\""; break;
		case '\\': esc = "\\\\"; break;
		case '\b': esc = "\\b"; break;
		case '\f': esc = "\\f"; break;
		case '\n': esc = "\\n"; break;
		case '\r': esc = "\\r"; break;
		case '\t': esc = "\\t"; break;
		default:
			if (c < 0x20) {
				u[0] = '\\';
				u[1] = 'u';
				u[2] = '0';
				u[3] = '0';
				u[4] = HEX[c >> 4];
				u[5] = HEX[c & 15];
				u[6] = 0;
				esc = u;
			}
		}
		if (!esc)
			continue;
		mh_buf_put(out, s + run, i - run);
		mh_buf_puts(out, esc);
		run = i + 1;
	}
	mh_buf_put(out, s + run, n - run);
	mh_buf_putc(out, '"');
}

void mh_json_put_str(const char *s, size_t n, mh_buf *out)
{
	put_string(s, n, out);
}

void mh_json_put_f64(double v, mh_buf *out)
{
	if (!isfinite(v)) {
		mh_buf_puts(out, "null");
		return;
	}
	if (v == 0) {
		mh_buf_puts(out, signbit(v) ? "-0.0" : "0.0");
		return;
	}
	/* chiffres les plus courts qui relisent v (et, à longueur égale, les plus proches) */
	char e[40];
	int p;
	for (p = 0; p < 17; p++) {
		snprintf(e, sizeof e, "%.*e", p, v);
		double r = strtod(e, nullptr);
		if (r == v)
			break;
		/* Arrondi de printf (au plus proche, à égalité au pair) qui ne relit pas v : l'autre
		 * voisin à p + 1 chiffres peut le relire. Cas d'une puissance de deux, dont l'écart
		 * au flottant suivant est double de l'écart au précédent : 2^-24 s'écrit
		 * 5.960464477539063e-8 chez zmij, pas 5.9604644775390625e-8 (relevé par l'oracle de
		 * decode_full_json, réels f32 de rtcm-rs). */
		char *m = strchr(e, 'e');
		if (!m)
			continue;
		char alt[40];
		memcpy(alt, e, sizeof alt);
		char *d = alt + (m - e) - 1;
		bool up = r < v;
		if (*e == '-')
			up = !up;
		bool done = false;
		while (d >= alt && !done) {
			if (*d == '.' || *d == '-') {
				d--;
				continue;
			}
			if (up) {
				if (*d == '9') {
					*d = '0';
					d--;
				} else {
					(*d)++;
					done = true;
				}
			} else {
				if (*d == '0') {
					*d = '9';
					d--;
				} else {
					(*d)--;
					done = true;
				}
			}
		}
		/* une retenue qui sort du premier chiffre (9.99 → 10.0) ou un premier chiffre
		 * devenu nul change l'exposant : laissé à la précision suivante */
		if (done && alt[*alt == '-' ? 1 : 0] != '0' && strtod(alt, nullptr) == v) {
			memcpy(e, alt, sizeof e);
			break;
		}
	}
	/* e : [-]d[.ddd]e±XX */
	const char *q = e;
	bool neg = *q == '-';
	if (neg)
		q++;
	char digits[24];
	size_t len = 0;
	while (*q && *q != 'e') {
		if (*q != '.')
			digits[len++] = *q;
		q++;
	}
	int exp10 = atoi(q + 1); /* v = 0.d1d2… × 10^(exp10 + 1) */
	while (len > 1 && digits[len - 1] == '0')
		len--;
	int dexp = exp10; /* exposant du premier chiffre */
	if (neg)
		mh_buf_putc(out, '-');
	if (dexp >= -5 && dexp <= 15) { /* zmij : FIXED_DEC_EXP = -5..=15 */
		if ((int)len - 1 <= dexp) {
			mh_buf_put(out, digits, len);
			for (int i = (int)len; i <= dexp; i++)
				mh_buf_putc(out, '0');
			mh_buf_puts(out, ".0");
		} else if (dexp >= 0) {
			mh_buf_put(out, digits, (size_t)dexp + 1);
			mh_buf_putc(out, '.');
			mh_buf_put(out, digits + dexp + 1, len - (size_t)dexp - 1);
		} else {
			mh_buf_puts(out, "0.");
			for (int i = 0; i < -dexp - 1; i++)
				mh_buf_putc(out, '0');
			mh_buf_put(out, digits, len);
		}
	} else {
		mh_buf_putc(out, digits[0]);
		if (len > 1) {
			mh_buf_putc(out, '.');
			mh_buf_put(out, digits + 1, len - 1);
		}
		mh_buf_putf(out, "e%c%d", dexp >= 0 ? '+' : '-', dexp >= 0 ? dexp : -dexp);
	}
}

typedef struct {
	const char *k;
	size_t n;
	json_t *v;
} kv;

static int kv_cmp(const void *a, const void *b)
{
	const kv *x = a, *y = b;
	size_t m = x->n < y->n ? x->n : y->n;
	int c = memcmp(x->k, y->k, m);
	return c ? c : (x->n > y->n) - (x->n < y->n);
}

static void indent(mh_buf *out, int pretty, int depth)
{
	mh_buf_putc(out, '\n');
	for (int i = 0; i < depth; i++)
		mh_buf_puts(out, "  ");
	(void)pretty;
}

/* pretty : PrettyFormatter de serde_json (deux espaces, « ": " », conteneur vide « {} »/« [] »). */
static void put_ex(const json_t *v, mh_buf *out, int depth, int pretty);

static void put(const json_t *v, mh_buf *out, int depth)
{
	put_ex(v, out, depth, 0);
}

static void put_ex(const json_t *v, mh_buf *out, int depth, int pretty)
{
	if (!v || depth > 2048) { /* pas de valeur : la mémoire a manqué en la créant */
		out->failed = true;
		return;
	}
	switch (json_typeof(v)) {
	case JSON_OBJECT: {
		size_t n = json_object_size(v), i = 0;
		kv *a = calloc(n ? n : 1, sizeof *a);
		if (!a) {
			out->failed = true;
			return;
		}
		const char *key;
		size_t kl;
		json_t *val;
		json_object_keylen_foreach((json_t *)v, key, kl, val)
		{
			a[i++] = (kv){key, kl, val};
		}
		qsort(a, n, sizeof *a, kv_cmp);
		mh_buf_putc(out, '{');
		for (i = 0; i < n; i++) {
			if (i)
				mh_buf_putc(out, ',');
			if (pretty)
				indent(out, pretty, depth + 1);
			put_string(a[i].k, a[i].n, out);
			mh_buf_puts(out, pretty ? ": " : ":");
			put_ex(a[i].v, out, depth + 1, pretty);
		}
		if (pretty && n)
			indent(out, pretty, depth);
		mh_buf_putc(out, '}');
		free(a);
		break;
	}
	case JSON_ARRAY:
		mh_buf_putc(out, '[');
		for (size_t i = 0; i < json_array_size(v); i++) {
			if (i)
				mh_buf_putc(out, ',');
			if (pretty)
				indent(out, pretty, depth + 1);
			put_ex(json_array_get(v, i), out, depth + 1, pretty);
		}
		if (pretty && json_array_size(v))
			indent(out, pretty, depth);
		mh_buf_putc(out, ']');
		break;
	case JSON_STRING:
		put_string(json_string_value(v), json_string_length(v), out);
		break;
	case JSON_INTEGER:
		mh_buf_putf(out, "%lld", (long long)json_integer_value(v));
		break;
	case JSON_REAL:
		mh_json_put_f64(json_real_value(v), out);
		break;
	case JSON_TRUE:
		mh_buf_puts(out, "true");
		break;
	case JSON_FALSE:
		mh_buf_puts(out, "false");
		break;
	default:
		mh_buf_puts(out, "null");
	}
}

/* ------------------------------------------------------------------ lecture comme serde_json */

typedef struct {
	const unsigned char *p, *e;
	int depth;
} rd;

static void ws(rd *r)
{
	while (r->p < r->e && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r'))
		r->p++;
}

static const double POW10[309] = {
#define P10(n) 1e##n
	P10(0), P10(1), P10(2), P10(3), P10(4), P10(5), P10(6), P10(7), P10(8), P10(9), P10(10),
	P10(11), P10(12), P10(13), P10(14), P10(15), P10(16), P10(17), P10(18), P10(19), P10(20),
	P10(21), P10(22), P10(23), P10(24), P10(25), P10(26), P10(27), P10(28), P10(29), P10(30),
	P10(31), P10(32), P10(33), P10(34), P10(35), P10(36), P10(37), P10(38), P10(39), P10(40),
	P10(41), P10(42), P10(43), P10(44), P10(45), P10(46), P10(47), P10(48), P10(49), P10(50),
	P10(51), P10(52), P10(53), P10(54), P10(55), P10(56), P10(57), P10(58), P10(59), P10(60),
	P10(61), P10(62), P10(63), P10(64), P10(65), P10(66), P10(67), P10(68), P10(69), P10(70),
	P10(71), P10(72), P10(73), P10(74), P10(75), P10(76), P10(77), P10(78), P10(79), P10(80),
	P10(81), P10(82), P10(83), P10(84), P10(85), P10(86), P10(87), P10(88), P10(89), P10(90),
	P10(91), P10(92), P10(93), P10(94), P10(95), P10(96), P10(97), P10(98), P10(99), P10(100),
	P10(101), P10(102), P10(103), P10(104), P10(105), P10(106), P10(107), P10(108), P10(109),
	P10(110), P10(111), P10(112), P10(113), P10(114), P10(115), P10(116), P10(117), P10(118),
	P10(119), P10(120), P10(121), P10(122), P10(123), P10(124), P10(125), P10(126), P10(127),
	P10(128), P10(129), P10(130), P10(131), P10(132), P10(133), P10(134), P10(135), P10(136),
	P10(137), P10(138), P10(139), P10(140), P10(141), P10(142), P10(143), P10(144), P10(145),
	P10(146), P10(147), P10(148), P10(149), P10(150), P10(151), P10(152), P10(153), P10(154),
	P10(155), P10(156), P10(157), P10(158), P10(159), P10(160), P10(161), P10(162), P10(163),
	P10(164), P10(165), P10(166), P10(167), P10(168), P10(169), P10(170), P10(171), P10(172),
	P10(173), P10(174), P10(175), P10(176), P10(177), P10(178), P10(179), P10(180), P10(181),
	P10(182), P10(183), P10(184), P10(185), P10(186), P10(187), P10(188), P10(189), P10(190),
	P10(191), P10(192), P10(193), P10(194), P10(195), P10(196), P10(197), P10(198), P10(199),
	P10(200), P10(201), P10(202), P10(203), P10(204), P10(205), P10(206), P10(207), P10(208),
	P10(209), P10(210), P10(211), P10(212), P10(213), P10(214), P10(215), P10(216), P10(217),
	P10(218), P10(219), P10(220), P10(221), P10(222), P10(223), P10(224), P10(225), P10(226),
	P10(227), P10(228), P10(229), P10(230), P10(231), P10(232), P10(233), P10(234), P10(235),
	P10(236), P10(237), P10(238), P10(239), P10(240), P10(241), P10(242), P10(243), P10(244),
	P10(245), P10(246), P10(247), P10(248), P10(249), P10(250), P10(251), P10(252), P10(253),
	P10(254), P10(255), P10(256), P10(257), P10(258), P10(259), P10(260), P10(261), P10(262),
	P10(263), P10(264), P10(265), P10(266), P10(267), P10(268), P10(269), P10(270), P10(271),
	P10(272), P10(273), P10(274), P10(275), P10(276), P10(277), P10(278), P10(279), P10(280),
	P10(281), P10(282), P10(283), P10(284), P10(285), P10(286), P10(287), P10(288), P10(289),
	P10(290), P10(291), P10(292), P10(293), P10(294), P10(295), P10(296), P10(297), P10(298),
	P10(299), P10(300), P10(301), P10(302), P10(303), P10(304), P10(305), P10(306), P10(307),
	P10(308),
#undef P10
};

/* f64_from_parts sans float_roundtrip ; faux si hors limites (infini). */
static bool from_parts(bool positive, uint64_t sig, int32_t exp, double *out)
{
	double f = (double)sig;
	for (;;) {
		uint32_t a = exp < 0 ? (uint32_t)0 - (uint32_t)exp : (uint32_t)exp;
		if (a <= 308) {
			if (exp >= 0) {
				f *= POW10[a];
				if (isinf(f))
					return false;
			} else {
				f /= POW10[a];
			}
			break;
		}
		if (f == 0.0)
			break;
		if (exp >= 0)
			return false;
		f /= 1e308;
		exp += 308;
	}
	*out = positive ? f : -f;
	return true;
}

static bool digit(const rd *r)
{
	return r->p < r->e && *r->p >= '0' && *r->p <= '9';
}

/* parse_exponent (après « e ») */
static json_t *num_exponent(rd *r, bool positive, uint64_t sig, int32_t start)
{
	r->p++;
	bool pos = true;
	if (r->p < r->e && (*r->p == '+' || *r->p == '-'))
		pos = *r->p++ == '+';
	if (!digit(r))
		return nullptr;
	int32_t exp = *r->p++ - '0';
	while (digit(r)) {
		int32_t d = *r->p++ - '0';
		if (exp > (INT32_MAX - d) / 10) { /* parse_exponent_overflow */
			if (sig != 0 && pos)
				return nullptr;
			while (digit(r))
				r->p++;
			return json_real(positive ? 0.0 : -0.0);
		}
		exp = exp * 10 + d;
	}
	int64_t fe = pos ? (int64_t)start + exp : (int64_t)start - exp;
	if (fe > INT32_MAX)
		fe = INT32_MAX;
	if (fe < INT32_MIN)
		fe = INT32_MIN;
	double f;
	return from_parts(positive, sig, (int32_t)fe, &f) ? json_real(f) : nullptr;
}

/* parse_decimal (après la partie entière, sur « . ») */
static json_t *num_decimal(rd *r, bool positive, uint64_t sig, int32_t before)
{
	r->p++;
	int32_t after = 0;
	while (digit(r)) {
		uint64_t d = (uint64_t)(*r->p - '0');
		if (sig > (UINT64_MAX - d) / 10) { /* parse_decimal_overflow */
			while (digit(r))
				r->p++;
			goto tail;
		}
		r->p++;
		sig = sig * 10 + d;
		after--;
	}
	if (after == 0)
		return nullptr;
tail:;
	int32_t exp = before + after;
	if (r->p < r->e && (*r->p == 'e' || *r->p == 'E'))
		return num_exponent(r, positive, sig, exp);
	double f;
	return from_parts(positive, sig, exp, &f) ? json_real(f) : nullptr;
}

static json_t *number(rd *r)
{
	bool positive = true;
	if (*r->p == '-') {
		positive = false;
		r->p++;
	}
	if (r->p >= r->e)
		return nullptr;
	uint64_t sig;
	if (*r->p == '0') {
		r->p++;
		if (digit(r))
			return nullptr;
		sig = 0;
	} else if (*r->p >= '1' && *r->p <= '9') {
		sig = (uint64_t)(*r->p++ - '0');
		while (digit(r)) {
			uint64_t d = (uint64_t)(*r->p - '0');
			if (sig > (UINT64_MAX - d) / 10) { /* parse_long_integer */
				int32_t exp = 0;
				while (digit(r)) {
					r->p++;
					exp++;
				}
				if (r->p < r->e && *r->p == '.')
					return num_decimal(r, positive, sig, exp);
				if (r->p < r->e && (*r->p == 'e' || *r->p == 'E'))
					return num_exponent(r, positive, sig, exp);
				double f;
				return from_parts(positive, sig, exp, &f) ? json_real(f) : nullptr;
			}
			r->p++;
			sig = sig * 10 + d;
		}
	} else {
		return nullptr;
	}
	if (r->p < r->e && *r->p == '.')
		return num_decimal(r, positive, sig, 0);
	if (r->p < r->e && (*r->p == 'e' || *r->p == 'E'))
		return num_exponent(r, positive, sig, 0);
	if (positive)
		return sig <= (uint64_t)INT64_MAX ? json_integer((json_int_t)sig) : json_real((double)sig);
	if (sig == 0 || sig > (uint64_t)INT64_MAX + 1)
		return json_real(-(double)sig);
	return json_integer(sig == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(json_int_t)sig);
}

static int hex4(rd *r, uint32_t *v)
{
	if (r->e - r->p < 4)
		return -1;
	*v = 0;
	for (int i = 0; i < 4; i++) {
		unsigned char c = *r->p++;
		*v <<= 4;
		if (c >= '0' && c <= '9')
			*v |= (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f')
			*v |= (uint32_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			*v |= (uint32_t)(c - 'A' + 10);
		else
			return -1;
	}
	return 0;
}

static void put_cp(mh_buf *b, uint32_t c)
{
	if (c < 0x80) {
		mh_buf_putc(b, (char)c);
	} else if (c < 0x800) {
		mh_buf_putc(b, (char)(0xc0 | (c >> 6)));
		mh_buf_putc(b, (char)(0x80 | (c & 0x3f)));
	} else if (c < 0x10000) {
		mh_buf_putc(b, (char)(0xe0 | (c >> 12)));
		mh_buf_putc(b, (char)(0x80 | ((c >> 6) & 0x3f)));
		mh_buf_putc(b, (char)(0x80 | (c & 0x3f)));
	} else {
		mh_buf_putc(b, (char)(0xf0 | (c >> 18)));
		mh_buf_putc(b, (char)(0x80 | ((c >> 12) & 0x3f)));
		mh_buf_putc(b, (char)(0x80 | ((c >> 6) & 0x3f)));
		mh_buf_putc(b, (char)(0x80 | (c & 0x3f)));
	}
}

/* Chaîne après « " » : texte décodé dans b ; -1 si invalide (surrogat isolé : refusé). */
static int string(rd *r, mh_buf *b)
{
	const unsigned char *run = r->p;
	while (r->p < r->e) {
		unsigned char c = *r->p;
		if (c == '"') {
			mh_buf_put(b, run, (size_t)(r->p - run));
			r->p++;
			return mh_buf_failed(b) || !mh_utf8_valid(b->data ? b->data : "", b->len) ? -1 : 0;
		}
		if (c < 0x20)
			return -1;
		if (c != '\\') {
			r->p++;
			continue;
		}
		mh_buf_put(b, run, (size_t)(r->p - run));
		r->p++;
		if (r->p >= r->e)
			return -1;
		unsigned char k = *r->p++;
		uint32_t u, lo;
		switch (k) {
		case '"': mh_buf_putc(b, '"'); break;
		case '\\': mh_buf_putc(b, '\\'); break;
		case '/': mh_buf_putc(b, '/'); break;
		case 'b': mh_buf_putc(b, '\b'); break;
		case 'f': mh_buf_putc(b, '\f'); break;
		case 'n': mh_buf_putc(b, '\n'); break;
		case 'r': mh_buf_putc(b, '\r'); break;
		case 't': mh_buf_putc(b, '\t'); break;
		case 'u':
			if (hex4(r, &u))
				return -1;
			if (u >= 0xd800 && u < 0xdc00) {
				if (r->e - r->p < 6 || r->p[0] != '\\' || r->p[1] != 'u')
					return -1;
				r->p += 2;
				if (hex4(r, &lo) || lo < 0xdc00 || lo > 0xdfff)
					return -1;
				u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
			} else if (u >= 0xdc00 && u < 0xe000) {
				return -1;
			}
			put_cp(b, u);
			break;
		default:
			return -1;
		}
		run = r->p;
	}
	return -1;
}

static json_t *value(rd *r);

static json_t *value(rd *r)
{
	ws(r);
	if (r->p >= r->e)
		return nullptr;
	unsigned char c = *r->p;
	if (c == '{' || c == '[') {
		if (++r->depth > 128) /* limite de récursion de serde_json */
			return nullptr;
		r->p++;
		json_t *v = c == '{' ? json_object() : json_array();
		ws(r);
		if (r->p < r->e && *r->p == (c == '{' ? '}' : ']')) {
			r->p++;
			r->depth--;
			return v;
		}
		for (;;) {
			if (c == '{') {
				ws(r);
				if (r->p >= r->e || *r->p != '"')
					goto bad;
				r->p++;
				mh_buf k;
				mh_buf_init(&k, 0);
				if (string(r, &k) != 0) {
					mh_buf_free(&k);
					goto bad;
				}
				ws(r);
				if (r->p >= r->e || *r->p != ':') {
					mh_buf_free(&k);
					goto bad;
				}
				r->p++;
				json_t *x = value(r);
				/* clé en double : la dernière gagne (BTreeMap::insert) */
				if (!x || json_object_setn_new(v, k.data ? k.data : "", k.len, x) != 0) {
					mh_buf_free(&k);
					goto bad;
				}
				mh_buf_free(&k);
			} else {
				json_t *x = value(r);
				if (!x || json_array_append_new(v, x) != 0)
					goto bad;
			}
			ws(r);
			if (r->p < r->e && *r->p == ',') {
				r->p++;
				continue;
			}
			if (r->p < r->e && *r->p == (c == '{' ? '}' : ']')) {
				r->p++;
				r->depth--;
				return v;
			}
			goto bad;
		}
	bad:
		json_decref(v);
		return nullptr;
	}
	if (c == '"') {
		r->p++;
		mh_buf b;
		mh_buf_init(&b, 0);
		json_t *v = string(r, &b) == 0 ? json_stringn(b.data ? b.data : "", b.len) : nullptr;
		mh_buf_free(&b);
		return v;
	}
	if (c == '-' || (c >= '0' && c <= '9'))
		return number(r);
	static const struct {
		const char *w;
		int t;
	} lit[3] = {{"true", 1}, {"false", 0}, {"null", 2}};
	for (int i = 0; i < 3; i++) {
		size_t l = strlen(lit[i].w);
		if ((size_t)(r->e - r->p) >= l && !memcmp(r->p, lit[i].w, l)) {
			r->p += l;
			return lit[i].t == 2 ? json_null() : json_boolean(lit[i].t);
		}
	}
	return nullptr;
}

json_t *mh_json_parse_serde(const char *s, size_t n)
{
	rd r = {(const unsigned char *)s, (const unsigned char *)s + n, 0};
	json_t *v = value(&r);
	ws(&r);
	if (v && r.p != r.e) {
		json_decref(v);
		return nullptr;
	}
	return v;
}

int mh_json_dump_pretty(const json_t *v, mh_buf *out)
{
	put_ex(v, out, 0, 1);
	return mh_buf_failed(out) ? -1 : 0;
}

/* Texte JSON compact (écrit comme serde_json::to_string, champs dans l'ordre de la structure)
 * remis en forme comme serde_json::to_string_pretty : retrait de deux espaces, « ": " », « {} » et
 * « [] » vides. Les chaînes et les nombres sont recopiés tels quels. */
int mh_json_text_pretty(const char *s, size_t n, mh_buf *out)
{
	int depth = 0;
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		switch (c) {
		case '"': {
			size_t j = i + 1;
			while (j < n && s[j] != '"')
				j += s[j] == '\\' ? 2 : 1;
			if (j >= n)
				return -1; /* chaîne non fermée */
			mh_buf_put(out, s + i, j + 1 - i);
			i = j;
			break;
		}
		case '{':
		case '[': {
			size_t j = i + 1;
			while (j < n && (s[j] == ' ' || s[j] == '\n' || s[j] == '\t' || s[j] == '\r'))
				j++;
			if (j < n && s[j] == (c == '{' ? '}' : ']')) {
				mh_buf_putc(out, c);
				mh_buf_putc(out, s[j]);
				i = j;
				break;
			}
			if (depth >= 2048)
				return -1;
			depth++;
			mh_buf_putc(out, c);
			indent(out, 1, depth);
			break;
		}
		case '}':
		case ']':
			if (depth == 0)
				return -1;
			depth--;
			indent(out, 1, depth);
			mh_buf_putc(out, c);
			break;
		case ',':
			mh_buf_putc(out, ',');
			indent(out, 1, depth);
			break;
		case ':':
			mh_buf_puts(out, ": ");
			break;
		case ' ':
		case '\n':
		case '\t':
		case '\r':
			break;
		default:
			mh_buf_putc(out, c);
		}
	}
	if (depth != 0)
		return -1;
	return mh_buf_failed(out) ? -1 : 0;
}

int mh_json_dump(const json_t *v, mh_buf *out)
{
	put(v, out, 0);
	return mh_buf_failed(out) ? -1 : 0;
}
