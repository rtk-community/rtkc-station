/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Outils communs des commandes de mh-ppp : voir ppp_cli.h. */
#include "ppp_cli.h"
#include "disque_reserve.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "json.h"
#include "text.h"

#include "mh_common.h"

void mh_cli_ioerr(int e, char *err, size_t el)
{
	char m[256] = "";
	/* strerror_r (POSIX) : texte de la glibc, celui que Rust lit aussi (sys::os::error_string) */
	if (strerror_r(e, m, sizeof m) != 0)
		snprintf(m, sizeof m, "Unknown error %d", e);
	snprintf(err, el, "%s (os error %d)", m, e);
}

int mh_cli_read(const char *path, mh_buf *out, char *err, size_t el)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		mh_cli_ioerr(errno, err, el);
		return -1;
	}
	char tmp[1 << 16];
	for (;;) {
		ssize_t r = read(fd, tmp, sizeof tmp);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			int e = errno;
			close(fd);
			mh_cli_ioerr(e, err, el);
			return -1;
		}
		if (r == 0)
			break;
		mh_buf_put(out, tmp, (size_t)r);
		if (mh_buf_failed(out)) {
			close(fd);
			mh_cli_ioerr(ENOMEM, err, el);
			return -1;
		}
	}
	close(fd);
	if (!out->data) {
		mh_buf_putc(out, 0);
		out->len = 0;
	}
	return 0;
}

int mh_cli_read_lossy(const char *path, mh_buf *out, char *err, size_t el)
{
	mh_buf raw;
	mh_buf_init(&raw, SIZE_MAX / 2);
	if (mh_cli_read(path, &raw, err, el) != 0) {
		mh_buf_free(&raw);
		return -1;
	}
	mh_utf8_lossy(raw.data ? raw.data : "", raw.len, out);
	mh_buf_free(&raw);
	if (!out->data) {
		mh_buf_putc(out, 0);
		out->len = 0;
	}
	if (mh_buf_failed(out)) {
		mh_cli_ioerr(ENOMEM, err, el);
		return -1;
	}
	return 0;
}

#define MH_CLI_GROS ((size_t)1024 * 1024)

int mh_cli_write(const char *path, const void *d, size_t n, char *err, size_t el)
{
	/* Les résumés (quelques Ko) passent toujours ; produits, RINEX et CSV gardent la réserve. */
	if (n >= MH_CLI_GROS && !mh_reserve_permet(path, n)) {
		snprintf(err, el, "%s", MH_RESERVE_TEXTE);
		return -1;
	}
	/* File::create : O_WRONLY | O_CREAT | O_TRUNC, mode 0666 (umask) */
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (fd < 0) {
		mh_cli_ioerr(errno, err, el);
		return -1;
	}
	const char *p = d;
	while (n > 0) {
		ssize_t w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			int e = errno;
			close(fd);
			mh_cli_ioerr(e, err, el);
			return -1;
		}
		p += w;
		n -= (size_t)w;
	}
	close(fd);
	return 0;
}

int mh_cli_f64n(const char *s, size_t n, double *out, char *err, size_t el)
{
	const char *m = mh_parse_f64(s, n, out);
	if (m) {
		snprintf(err, el, "%s", m);
		return -1;
	}
	return 0;
}

int mh_cli_f64(const char *s, double *out, char *err, size_t el)
{
	return mh_cli_f64n(s, strlen(s), out, err, el);
}

int mh_cli_u16(const char *s, uint16_t *out, char *err, size_t el)
{
	size_t n = strlen(s), i = 0;
	if (n == 0) {
		snprintf(err, el, "cannot parse integer from empty string");
		return -1;
	}
	if (s[0] == '+') {
		i = 1;
		if (n == 1) {
			snprintf(err, el, "invalid digit found in string");
			return -1;
		}
	}
	uint32_t v = 0;
	bool big = false;
	for (; i < n; i++) {
		if (s[i] < '0' || s[i] > '9') {
			snprintf(err, el, "invalid digit found in string");
			return -1;
		}
		if (!big) {
			v = v * 10 + (uint32_t)(s[i] - '0');
			if (v > 65535)
				big = true;
		}
	}
	if (big) {
		snprintf(err, el, "number too large to fit in target type");
		return -1;
	}
	*out = (uint16_t)v;
	return 0;
}

int mh_cli_xyz(const char *s, double out[3], char *err, size_t el)
{
	size_t n = strlen(s), k = 0, a = 0;
	double v[3] = {0};
	for (size_t i = 0; i <= n; i++) {
		if (i < n && s[i] != ',')
			continue;
		size_t ts, tl;
		mh_trim_unicode(s + a, i - a, &ts, &tl);
		double x;
		if (mh_cli_f64n(s + a + ts, tl, &x, err, el) != 0)
			return -1;
		if (k < 3)
			v[k] = x;
		k++;
		a = i + 1;
	}
	if (k != 3) {
		snprintf(err, el, "trois composantes attendues : %s", s);
		return -1;
	}
	memcpy(out, v, sizeof v);
	return 0;
}

json_t *mh_cli_jf(double v)
{
	return isfinite(v) ? json_real(v) : json_null();
}

json_t *mh_cli_jv(const double *v, size_t n)
{
	json_t *a = json_array();
	for (size_t i = 0; a && i < n; i++)
		json_array_append_new(a, mh_cli_jf(v[i]));
	return a;
}

int mh_cli_print_pretty(const json_t *v)
{
	mh_buf b;
	mh_buf_init(&b, SIZE_MAX / 2);
	if (mh_json_dump_pretty(v, &b) != 0) {
		mh_buf_free(&b);
		return -1;
	}
	mh_buf_putc(&b, '\n');
	int rc = mh_buf_failed(&b) || fwrite(b.data, 1, b.len, stdout) != b.len ? -1 : 0;
	fflush(stdout);
	mh_buf_free(&b);
	return rc;
}
