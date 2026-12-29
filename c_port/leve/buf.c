#include "buf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mh_common.h"

void mh_buf_init(mh_buf *b, size_t max)
{
	b->data = nullptr;
	b->len = 0;
	b->cap = 0;
	b->max = max ? max : MH_BUF_DEFAULT_MAX;
	b->failed = false;
}

int mh_buf_reserve(mh_buf *b, size_t extra)
{
	size_t max = b->max ? b->max : MH_BUF_DEFAULT_MAX, want, need;
	if (ckd_add(&want, b->len, extra) || want > max || ckd_add(&need, want, (size_t)1))
		goto fail; /* + zéro final */
	if (need <= b->cap)
		return 0;
	size_t cap = b->cap ? b->cap : 256;
	while (cap < need)
		if (ckd_mul(&cap, cap, (size_t)2)) {
			cap = need;
			break;
		}
	if (cap > max + 1)
		cap = max + 1;
	char *d = realloc(b->data, cap);
	if (!d)
		goto fail;
	b->data = d;
	b->cap = cap;
	return 0;
fail:
	b->failed = true;
	return -1;
}

void mh_buf_put(mh_buf *b, const void *d, size_t n)
{
	if (mh_buf_reserve(b, n) != 0)
		return;
	if (n)
		memcpy(b->data + b->len, d, n);
	b->len += n;
	b->data[b->len] = '\0';
}

void mh_buf_puts(mh_buf *b, const char *s)
{
	mh_buf_put(b, s, strlen(s));
}

void mh_buf_putc(mh_buf *b, char c)
{
	mh_buf_put(b, &c, 1);
}

void mh_buf_vputf(mh_buf *b, const char *fmt, va_list ap)
{
	va_list ap2;
	va_copy(ap2, ap);
	int n = vsnprintf(nullptr, 0, fmt, ap2);
	va_end(ap2);
	if (n < 0) {
		b->failed = true;
		return;
	}
	if (mh_buf_reserve(b, (size_t)n) != 0)
		return;
	int m = vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
	if (m != n) {
		b->data[b->len] = '\0';
		b->failed = true;
		return;
	}
	b->len += (size_t)n;
}

void mh_buf_putf(mh_buf *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	mh_buf_vputf(b, fmt, ap);
	va_end(ap);
}

bool mh_buf_failed(const mh_buf *b)
{
	return b->failed;
}

void mh_buf_reset(mh_buf *b)
{
	b->len = 0;
	b->failed = false;
	if (b->data)
		b->data[0] = '\0';
}

char *mh_buf_steal(mh_buf *b, size_t *len)
{
	char *d = b->data;
	if (len)
		*len = b->len;
	b->data = nullptr;
	b->len = 0;
	b->cap = 0;
	b->failed = false;
	return d;
}

void mh_buf_free(mh_buf *b)
{
	free(b->data);
	b->data = nullptr;
	b->len = 0;
	b->cap = 0;
	b->failed = false;
}
