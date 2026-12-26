/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/firmware.rs : voir include/station/st_firmware.h. La liaison au
 * récepteur (lecture bornée, écriture complète, attente) sert aussi à firmware_unicore.rs
 * (st_firmware_unicore.c, par mj_rxlink.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "station/st_firmware.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/crypto.h>

#include "station/st_advice.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_update.h"
#include "mj_rxlink.h"
#include "../../station-miseenroute/src/sm_util.h"
#include "../../station/src/st_util.h"

/* ==== Liaison sur descripteur ================================================================ */
int64_t st_fw_mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* Délai poll(2) d'une échéance (arrondi au-dessus) ; -1 : aucune. */
static int poll_ms(int64_t deadline_ns)
{
    if (deadline_ns < 0) return -1;
    int64_t left = deadline_ns - st_fw_mono_ns();
    if (left <= 0) return 0;
    int64_t ms = (left + 999999) / 1000000;
    return ms > 3600000 ? 3600000 : (int)ms;
}

/* Attend fd prêt (events) ou l'échéance : 1 prêt, 0 délai, ST_LK_CANCEL. */
static int wait_fd(st_rxlink *l, short events, int64_t deadline_ns)
{
    for (;;) {
        struct pollfd p[2] = {{.fd = l->fd, .events = events}, {.fd = l->cancel_fd, .events = POLLIN}};
        int ms = poll_ms(deadline_ns);
        int r = poll(p, l->cancel_fd >= 0 ? 2 : 1, ms);
        if (r < 0) {
            if (errno == EINTR) continue;
            return 1; /* l'appel suivant rendra l'erreur */
        }
        if (l->cancel_fd >= 0 && p[1].revents) return ST_LK_CANCEL;
        if (r > 0 && p[0].revents) return 1;
        if (r == 0 && deadline_ns >= 0 && st_fw_mono_ns() >= deadline_ns) return 0;
        if (r == 0 && ms == 0) return 0;
    }
}

static int fd_read(st_rxlink *l, uint8_t *buf, size_t cap, int64_t deadline_ns, int *e)
{
    for (;;) {
        int w = wait_fd(l, POLLIN, deadline_ns);
        if (w == ST_LK_CANCEL) return ST_LK_CANCEL;
        if (w == 0) return ST_LK_TIMEOUT;
        ssize_t n = read(l->fd, buf, cap);
        if (n >= 0) return (int)n;
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        *e = errno;
        return ST_LK_ERR;
    }
}

static int fd_write(st_rxlink *l, const void *pv, size_t n, int *e)
{
    const uint8_t *p = pv;
    while (n) {
        ssize_t w = write(l->fd, p, n);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (wait_fd(l, POLLOUT, -1) == ST_LK_CANCEL) return ST_LK_CANCEL;
            continue;
        }
        *e = w < 0 ? errno : EIO; /* write_all : WriteZero n'arrive pas sur un fd */
        return ST_LK_ERR;
    }
    return 0;
}

static int fd_sleep(st_rxlink *l, uint64_t ms)
{
    int64_t until = st_fw_mono_ns() + (int64_t)ms * 1000000;
    for (;;) {
        int64_t left = until - st_fw_mono_ns();
        if (left <= 0) return 0;
        int t = poll_ms(until);
        struct pollfd p = {.fd = l->cancel_fd, .events = POLLIN};
        int r = poll(&p, l->cancel_fd >= 0 ? 1 : 0, t);
        if (r > 0 && p.revents) return ST_LK_CANCEL;
    }
}

void st_rxlink_fd(st_rxlink *l, int fd, int cancel_fd)
{
    int f = fcntl(fd, F_GETFL);
    if (f >= 0 && !(f & O_NONBLOCK)) (void)fcntl(fd, F_SETFL, f | O_NONBLOCK);
    *l = (st_rxlink){.read = fd_read, .write = fd_write, .sleep = fd_sleep, .fd = fd, .cancel_fd = cancel_fd};
}

/* ==== Outils internes (mj_rxlink.h) =========================================================== */
void mj_lower(ge_ds *d, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        ge_ds_ch(d, (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c);
    }
}

void mj_lossy(ge_ds *d, const void *p, size_t n)
{
    size_t need = 0;
    if (gc_utf8_lossy(p, n, nullptr, 0, &need) != GC_ERR_BUF && need == 0) return;
    size_t at = d->len;
    ge_ds_rep(d, ' ', need);
    if (d->oom) return;
    size_t got = 0;
    if (gc_utf8_lossy(p, n, d->s + at, need, &got) != GC_OK || got != need) d->oom = true;
}

bool mj_contains(const char *h, size_t hn, const char *lit) { return sm_memmem(h, hn, lit, strlen(lit)) != nullptr; }

int mj_write(st_rxlink *l, const void *p, size_t n, ge_ds *err)
{
    int e = 0;
    int r = l->write(l, p, n, &e);
    if (r == ST_LK_ERR) sm_io_text(err, e);
    return r;
}

uint64_t mj_elapsed_ms(int64_t t0) { return (uint64_t)((st_fw_mono_ns() - t0) / 1000000); }
uint64_t mj_elapsed_ns(int64_t t0) { return (uint64_t)(st_fw_mono_ns() - t0); }
uint64_t mj_ms_ns(uint64_t ms)
{
    uint64_t r;
    return ckd_mul(&r, ms, (uint64_t)1000000) ? UINT64_MAX : r;
}

int mj_read_until(st_rxlink *l, uint64_t timeout_ms, mj_done_fn done, void *ctx, ge_ds *err)
{
    int64_t t0 = st_fw_mono_ns();
    int64_t limit;
    if (ckd_mul(&limit, (int64_t)(timeout_ms > (uint64_t)INT64_MAX / 2 ? (uint64_t)INT64_MAX / 2 : timeout_ms),
                (int64_t)1000000))
        limit = INT64_MAX / 2;
    ge_ds rx = {0}, txt = {0};
    uint8_t buf[4096];
    int rc;
    for (;;) {
        txt.len = 0;
        if (txt.s) txt.s[0] = 0;
        mj_lossy(&txt, rx.s ? rx.s : "", rx.len);
        if (rx.oom || txt.oom) {
            ge_ds_cat(err, "memory allocation failed");
            rc = ST_LK_ERR;
            break;
        }
        int d = done(ctx, txt.s ? txt.s : "", txt.len);
        if (d) {
            rc = 1;
            break;
        }
        int64_t el = st_fw_mono_ns() - t0;
        if (el >= limit) {
            rc = 0;
            break;
        }
        int e = 0;
        int n = l->read(l, buf, sizeof buf, t0 + limit, &e);
        if (n == ST_LK_CANCEL) {
            rc = ST_LK_CANCEL;
            break;
        }
        if (n == ST_LK_ERR) {
            sm_io_text(err, e);
            rc = ST_LK_ERR;
            break;
        }
        if (n <= 0) {
            rc = 0;
            break;
        }
        ge_ds_catn(&rx, (const char *)buf, (size_t)n);
        if (rx.len > (1u << 16)) {
            size_t drop = rx.len - (1u << 15);
            memmove(rx.s, rx.s + drop, rx.len - drop);
            rx.len -= drop;
            rx.s[rx.len] = 0;
        }
    }
    ge_ds_free(&rx);
    ge_ds_free(&txt);
    return rc;
}

/* ==== load_suf =============================================================================== */
void st_suf_free(st_suf *s)
{
    free(s->name);
    free(s->bytes);
    *s = (st_suf){0};
}

char *mj_file_name(const char *path)
{
    sj *f = st_json_file_name(path);
    const char *s = "";
    size_t n = 0;
    if (f && !sj_as_str(f, &s, &n)) s = "", n = 0;
    if (!ge_utf8_valid(s, n)) s = "", n = 0;
    char *r = st_strndup(s, n);
    sj_free(f);
    return r;
}

bool mj_ends_ci(const char *s, const char *suf)
{
    size_t n = strlen(s), k = strlen(suf);
    if (n < k) return false;
    for (size_t i = 0; i < k; i++) {
        char c = s[n - k + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != suf[i]) return false;
    }
    return true;
}

int mj_read_file(const char *path, uint8_t **out, size_t *n)
{
    ge_ds d = {0};
    int e = sm_read(path, &d);
    if (e) {
        ge_ds_free(&d);
        return e;
    }
    if (d.oom) {
        ge_ds_free(&d);
        return ENOMEM;
    }
    *n = d.len;
    *out = d.s ? (uint8_t *)d.s : (uint8_t *)st_strdup("");
    return *out ? 0 : ENOMEM;
}

bool st_fw_load_suf(const char *path, st_suf *out, ge_ds *err)
{
    *out = (st_suf){0};
    char *name = mj_file_name(path);
    if (!name) return ge_ds_cat(err, "memory allocation failed"), false;
    if (!mj_ends_ci(name, ".suf")) {
        st_ds_printf(err, "%s : un fichier .suf (Septentrio Upgrade File) est attendu", name);
        free(name);
        return false;
    }
    struct stat sb;
    if (stat(path, &sb) != 0) {
        int e = errno;
        ge_ds_cat(err, "lecture de ");
        ge_ds_cat(err, path);
        ge_ds_cat(err, ": ");
        sm_io_text(err, e);
        free(name);
        return false;
    }
    if (sb.st_size == 0) {
        st_ds_printf(err, "%s : fichier vide", name);
        free(name);
        return false;
    }
    if ((uint64_t)sb.st_size > ST_FW_MAX_SUF_BYTES) {
        st_ds_printf(err, "%s : %llu octets, au-delà de %llu Mio", name, (unsigned long long)sb.st_size,
                     (unsigned long long)(ST_FW_MAX_SUF_BYTES >> 20));
        free(name);
        return false;
    }
    uint8_t *b = nullptr;
    size_t n = 0;
    int e = mj_read_file(path, &b, &n);
    if (e) {
        sm_io_text(err, e);
        free(name);
        return false;
    }
    out->name = name;
    out->bytes = b;
    out->size = n;
    st_upd_sha256_hex(b, n, out->sha256);
    return true;
}

/* ==== Identification ========================================================================= */
static void s_free(st_fw_s *x)
{
    free(x->p);
    *x = (st_fw_s){0};
}

/* Copie ; faux : mémoire. */
static bool s_dup(st_fw_s *d, const char *p, size_t n)
{
    d->p = malloc(n + 1);
    if (!d->p) return false;
    if (n) memcpy(d->p, p, n);
    d->p[n] = 0;
    d->n = n;
    return true;
}

void st_fw_ident_free(st_fw_ident *id)
{
    s_free(&id->product);
    s_free(&id->firmware);
    s_free(&id->serial);
    for (size_t i = 0; i < id->n; i++) {
        s_free(&id->keys[i]);
        s_free(&id->values[i]);
    }
    free(id->keys);
    free(id->values);
    *id = (st_fw_ident){0};
}

static bool is_alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* `is_prompt` : « USB1> », « COM2> », « IP10> »… */
static bool is_prompt(ge_sv l)
{
    if (l.n > 8 || l.n == 0 || l.p[l.n - 1] != '>') return false;
    bool alpha = false;
    for (size_t i = 0; i + 1 < l.n; i++) {
        if (!is_alnum(l.p[i])) return false;
        alpha |= is_alpha(l.p[i]);
    }
    return alpha;
}

/* BTreeMap::insert (k et v pris) : remplace la valeur d'une clé présente. */
static bool fields_insert(st_fw_ident *id, st_fw_s k, st_fw_s v)
{
    size_t lo = 0, hi = id->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = ge_sv_cmp(ge_sv_of(id->keys[mid].p, id->keys[mid].n), ge_sv_of(k.p, k.n));
        if (c == 0) {
            s_free(&id->values[mid]);
            id->values[mid] = v;
            s_free(&k);
            return true;
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (id->n == id->cap) {
        size_t c = id->cap ? id->cap * 2 : 8;
        st_fw_s *nk = realloc(id->keys, c * sizeof *nk);
        if (!nk) return false;
        id->keys = nk;
        st_fw_s *nv = realloc(id->values, c * sizeof *nv);
        if (!nv) return false;
        id->values = nv;
        id->cap = c;
    }
    memmove(id->keys + lo + 1, id->keys + lo, (id->n - lo) * sizeof *id->keys);
    memmove(id->values + lo + 1, id->values + lo, (id->n - lo) * sizeof *id->values);
    id->keys[lo] = k;
    id->values[lo] = v;
    id->n++;
    return true;
}

static bool sv_has(ge_sv s, const char *lit) { return mj_contains(s.p, s.n, lit); }

bool st_fw_ident_parse(const char *text, size_t n, st_fw_ident *out)
{
    *out = (st_fw_ident){0};
    ge_ds low = {0};
    mj_lower(&low, text, n);
    const char *at = low.oom ? nullptr : sm_memmem(low.s ? low.s : "", low.len, "$r: lif", 7);
    if (!at) {
        ge_ds_free(&low);
        return false;
    }
    size_t off = (size_t)(at - low.s);
    ge_ds_free(&low);
    ge_lines it;
    ge_lines_init(&it, text + off, n - off);
    ge_sv line;
    bool first = true, complete = false, oom = false;
    while (ge_lines_next(&it, &line)) {
        if (first) {
            first = false;
            continue;
        }
        ge_sv l = ge_sv_trim(line);
        if (is_prompt(l)) {
            complete = true;
            break;
        }
        const char *c = l.n ? memchr(l.p, ':', l.n) : nullptr;
        if (!c) continue;
        ge_sv ks = ge_sv_trim(ge_sv_of(l.p, (size_t)(c - l.p)));
        ge_sv vs = ge_sv_trim(ge_sv_of(c + 1, l.n - (size_t)(c - l.p) - 1));
        if (ks.n == 0 || vs.n == 0) continue;
        ge_ds kd = {0};
        mj_lower(&kd, ks.p, ks.n);
        if (kd.oom) {
            ge_ds_free(&kd);
            oom = true;
            break;
        }
        ge_sv kv = ge_sv_of(kd.s, kd.len);
        bool prod = sv_has(kv, "product") || (ge_sv_eq(kv, "hwplatform") && !out->product.p);
        if (prod && !out->product.p) oom |= !s_dup(&out->product, vs.p, vs.n);
        if (sv_has(kv, "firmware") && !out->firmware.p) oom |= !s_dup(&out->firmware, vs.p, vs.n);
        if (sv_has(kv, "serial") && !out->serial.p) oom |= !s_dup(&out->serial, vs.p, vs.n);
        st_fw_s k = {0}, v = {0};
        if (oom || !s_dup(&k, kd.s, kd.len) || !s_dup(&v, vs.p, vs.n) || !fields_insert(out, k, v)) {
            ge_ds_free(&kd);
            s_free(&k);
            s_free(&v);
            oom = true;
            break;
        }
        ge_ds_free(&kd);
    }
    if (oom || !(complete || out->firmware.p)) {
        st_fw_ident_free(out);
        return false;
    }
    return true;
}

void mj_json_str(ge_ds *d, const char *s, size_t n)
{
    sj *v = sj_strn(s, n);
    if (!v) {
        d->oom = true;
        return;
    }
    sj_write(d, v);
    sj_free(v);
}

static void opt_s(ge_ds *d, st_fw_s x)
{
    if (x.p)
        mj_json_str(d, x.p, x.n);
    else
        ge_ds_cat(d, "null");
}

void st_fw_ident_json(ge_ds *d, const st_fw_ident *id)
{
    ge_ds_cat(d, "{\"product\":");
    opt_s(d, id->product);
    ge_ds_cat(d, ",\"firmware\":");
    opt_s(d, id->firmware);
    ge_ds_cat(d, ",\"serial\":");
    opt_s(d, id->serial);
    ge_ds_cat(d, ",\"fields\":{");
    for (size_t i = 0; i < id->n; i++) {
        if (i) ge_ds_ch(d, ',');
        opt_s(d, id->keys[i]);
        ge_ds_ch(d, ':');
        opt_s(d, id->values[i]);
    }
    ge_ds_cat(d, "}}");
}

/* ==== Rapport et journal ===================================================================== */
st_fw_options st_fw_options_default(void)
{
    return (st_fw_options){.identify_ms = 5000, .ready_ms = 30000, .chunk = 4096, .restart_ms = 240000};
}

void st_fw_report_free(st_fw_report *r)
{
    free(r->file);
    s_free(&r->message);
    st_fw_ident_free(&r->before);
    st_fw_ident_free(&r->after);
    *r = (st_fw_report){0};
}

static void opt_u(ge_ds *d, bool has, uint64_t v)
{
    if (has)
        st_ds_u(d, v);
    else
        ge_ds_cat(d, "null");
}

static void str_c(ge_ds *d, const char *s) { mj_json_str(d, s ? s : "", s ? strlen(s) : 0); }

void st_fw_report_json(ge_ds *d, const st_fw_report *r)
{
    ge_ds_cat(d, "{\"file\":");
    str_c(d, r->file);
    ge_ds_cat(d, ",\"size\":");
    st_ds_u(d, r->size);
    ge_ds_cat(d, ",\"sha256\":");
    str_c(d, r->sha256);
    ge_ds_cat(d, ",\"before\":");
    st_fw_ident_json(d, &r->before);
    ge_ds_cat(d, ",\"ready_ms\":");
    opt_u(d, r->has_ready, r->ready_ms);
    ge_ds_cat(d, ",\"bytes_sent\":");
    st_ds_u(d, r->bytes_sent);
    ge_ds_cat(d, ",\"send_ms\":");
    st_ds_u(d, r->send_ms);
    ge_ds_cat(d, ",\"after\":");
    if (r->has_after)
        st_fw_ident_json(d, &r->after);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"restart_ms\":");
    opt_u(d, r->has_restart, r->restart_ms);
    ge_ds_cat(d, ",\"ok\":");
    ge_ds_cat(d, r->ok ? "true" : "false");
    ge_ds_cat(d, ",\"message\":");
    mj_json_str(d, r->message.p ? r->message.p : "", r->message.n);
    ge_ds_ch(d, '}');
}

void st_fw_journal_value(const char *base, const sj *line) { st_journal_append(base, ST_FW_JOURNAL_FILE, line); }

static sj *jopt(st_fw_s x) { return x.p ? sj_strn(x.p, x.n) : sj_null(); }

void st_fw_journal(const char *base, const char *device, const st_fw_report *r, int64_t at_utc_s)
{
    sj *o = sj_obj();
    if (!o) return;
    ge_ds at = {0};
    st_at_utc(&at, at_utc_s);
    bool ok = sj_set(o, "at_utc", sj_strn(at.s ? at.s : "", at.len)) && sj_set(o, "device", sj_str(device)) &&
              sj_set(o, "file", sj_str(r->file ? r->file : "")) && sj_set(o, "size", sj_u64(r->size)) &&
              sj_set(o, "sha256", sj_str(r->sha256)) && sj_set(o, "before", jopt(r->before.firmware)) &&
              sj_set(o, "after", r->has_after ? jopt(r->after.firmware) : sj_null()) &&
              sj_set(o, "product", jopt(r->before.product)) && sj_set(o, "bytes_sent", sj_u64(r->bytes_sent)) &&
              sj_set(o, "ok", sj_bool(r->ok)) &&
              sj_set(o, "message", sj_strn(r->message.p ? r->message.p : "", r->message.n));
    ge_ds_free(&at);
    if (ok) st_fw_journal_value(base, o);
    sj_free(o);
}

/* ==== Procédure ============================================================================== */
static int parse_done(void *ctx, const char *t, size_t n)
{
    st_fw_ident *id = ctx;
    st_fw_ident_free(id);
    return st_fw_ident_parse(t, n, id) ? 1 : 0;
}

int st_fw_identify(st_rxlink *l, uint64_t timeout_ms, st_fw_ident *out, ge_ds *err)
{
    *out = (st_fw_ident){0};
    static const char C[] = "lif, Identification\r\n";
    int r = mj_write(l, C, sizeof C - 1, err);
    if (r) return r;
    r = mj_read_until(l, timeout_ms, parse_done, out, err);
    if (r != 1) st_fw_ident_free(out);
    return r;
}

typedef struct {
    const st_rxlogin *l;
    ge_ds why;
    int res;
} login_ctx;

static int login_done(void *ctx, const char *t, size_t n)
{
    login_ctx *c = ctx;
    c->why.len = 0;
    if (c->why.s) c->why.s[0] = 0;
    c->res = st_rxlogin_reply(c->l, t, n, &c->why);
    return c->res != 0;
}

typedef struct {
    ge_ds refused;
    int res; /* 1 prêt, -1 refusé */
} ready_ctx;

static int ready_done(void *ctx, const char *t, size_t n)
{
    ready_ctx *c = ctx;
    ge_ds low = {0};
    mj_lower(&low, t, n);
    int r = 0;
    if (mj_contains(low.s ? low.s : "", low.len, ST_FW_READY_PROMPT)) {
        c->res = 1;
        r = 1;
    } else {
        const char *at = sm_memmem(low.s ? low.s : "", low.len, "$r? exeresetreceiver", 20);
        if (at) {
            size_t off = (size_t)(at - low.s);
            ge_lines it;
            ge_lines_init(&it, t + off, n - off);
            ge_sv line = {"", 0};
            if (!ge_lines_next(&it, &line)) line = (ge_sv){"", 0};
            c->refused.len = 0;
            ge_ds_sv(&c->refused, ge_sv_trim(line));
            c->res = -1;
            r = 1;
        }
    }
    ge_ds_free(&low);
    return r;
}

static bool ident_clone(st_fw_ident *dst, const st_fw_ident *s)
{
    *dst = (st_fw_ident){0};
    bool ok = true;
    if (s->product.p) ok &= s_dup(&dst->product, s->product.p, s->product.n);
    if (s->firmware.p) ok &= s_dup(&dst->firmware, s->firmware.p, s->firmware.n);
    if (s->serial.p) ok &= s_dup(&dst->serial, s->serial.p, s->serial.n);
    for (size_t i = 0; ok && i < s->n; i++) {
        st_fw_s k = {0}, v = {0};
        if (!s_dup(&k, s->keys[i].p, s->keys[i].n) || !s_dup(&v, s->values[i].p, s->values[i].n) ||
            !fields_insert(dst, k, v)) {
            s_free(&k);
            s_free(&v);
            ok = false;
        }
    }
    if (!ok) st_fw_ident_free(dst);
    return ok;
}

static void cat_s(ge_ds *d, st_fw_s x) { ge_ds_catn(d, x.p ? x.p : "", x.p ? x.n : 0); }
static bool s_eq(st_fw_s a, st_fw_s b) { return a.n == b.n && (a.n == 0 || memcmp(a.p, b.p, a.n) == 0); }

int st_fw_upgrade(st_rxlink *l, const st_suf *suf, const st_fw_options *o, st_fw_report *r, ge_ds *err)
{
    *r = (st_fw_report){.file = st_strdup(suf->name ? suf->name : ""), .size = suf->size};
    memcpy(r->sha256, suf->sha256, sizeof r->sha256);
    ge_ds m = {0};
    int rc;
    /* 1. Le récepteur répond et c'est un Septentrio. */
    st_fw_ident before;
    rc = st_fw_identify(l, o->identify_ms, &before, err);
    if (rc < 0) goto fail;
    if (rc == 0) {
        ge_ds_cat(&m, "le récepteur ne répond pas à « lif, Identification » : rien n'a été envoyé");
        goto done;
    }
    if (!ident_clone(&r->before, &before)) {
        ge_ds_cat(err, "memory allocation failed");
        rc = ST_LK_ERR;
        goto fail_b;
    }
    if (o->expect_product) {
        st_fw_s got = before.product.p ? before.product : (st_fw_s){(char *)"", 0};
        if (!ge_sv_eq_ignore_ascii_case(ge_sv_trim(ge_sv_of(got.p, got.n)), ge_sv_trim(ge_sv_cstr(o->expect_product)))) {
            ge_ds_cat(&m, "le récepteur est un « ");
            if (got.n)
                cat_s(&m, got);
            else
                ge_ds_cat(&m, "?");
            ge_ds_cat(&m, " » et le firmware est fait pour « ");
            ge_ds_cat(&m, o->expect_product);
            ge_ds_cat(&m, " » : rien n'a été envoyé");
            goto done_b;
        }
    }
    if (o->expect_version && before.firmware.p &&
        s_eq(before.firmware, (st_fw_s){(char *)o->expect_version, strlen(o->expect_version)})) {
        st_ds_printf(&m, "version %s déjà installée : rien n'a été envoyé", o->expect_version);
        goto done_b;
    }
    /* 1 bis. Connexion de l'utilisateur, si un identifiant est enregistré (firmware ≥ 4.15). */
    if (o->login) {
        ge_ds cmd = {0};
        st_rxlogin_command_line(o->login, &cmd);
        ge_ds_cat(&cmd, "\r\n");
        rc = cmd.oom ? (ge_ds_cat(err, "memory allocation failed"), ST_LK_ERR) : mj_write(l, cmd.s, cmd.len, err);
        if (cmd.s) OPENSSL_cleanse(cmd.s, cmd.cap);
        ge_ds_free(&cmd);
        if (rc) goto fail_b;
        login_ctx lc = {.l = o->login};
        rc = mj_read_until(l, o->identify_ms, login_done, &lc, err);
        if (rc < 0) {
            ge_ds_free(&lc.why);
            goto fail_b;
        }
        if (rc == 1 && lc.res == -1) {
            ge_ds_cat(&m, "connexion refusée par le récepteur : ");
            ge_ds_catn(&m, lc.why.s ? lc.why.s : "", lc.why.len);
            ge_ds_cat(&m, " ; rien n'a été envoyé");
            ge_ds_free(&lc.why);
            goto done_b;
        }
        ge_ds_free(&lc.why);
        if (rc == 0) {
            ge_ds_cat(&m, "pas de réponse à la connexion (login) : rien n'a été envoyé");
            goto done_b;
        }
    }
    /* 2. Passage en mode mise à jour. */
    static const char UP[] = "exeResetReceiver, Upgrade, none\r\n";
    r->command_started = true;
    rc = mj_write(l, UP, sizeof UP - 1, err);
    if (rc) goto fail_b;
    int64_t t0 = st_fw_mono_ns();
    ready_ctx rd = {0};
    rc = mj_read_until(l, o->ready_ms, ready_done, &rd, err);
    if (rc < 0) {
        ge_ds_free(&rd.refused);
        goto fail_b;
    }
    if (rc == 1 && rd.res == 1) {
        r->has_ready = true;
        r->ready_ms = mj_elapsed_ms(t0);
        ge_ds_free(&rd.refused);
    } else if (rc == 1) {
        ge_ds lr = {0};
        mj_lower(&lr, rd.refused.s ? rd.refused.s : "", rd.refused.len);
        ge_ds_cat(&m, "mode mise à jour refusé par le récepteur : ");
        ge_ds_catn(&m, rd.refused.s ? rd.refused.s : "", rd.refused.len);
        if (mj_contains(lr.s ? lr.s : "", lr.len, "not authorized"))
            ge_ds_cat(&m, " — firmware ≥ 4.15 : enregistrer l'utilisateur du récepteur (rtkc-station "
                          "--septentrio-login <fichier>, ou reprise de RTKBase)");
        ge_ds_free(&lr);
        ge_ds_free(&rd.refused);
        goto done_b;
    } else {
        ge_ds_free(&rd.refused);
        ge_ds_cat(&m, "pas de « Ready for SUF download » : le récepteur reste en mode normal, rien n'a été envoyé");
        goto done_b;
    }
    /* 3. Envoi du fichier, tel quel. */
    t0 = st_fw_mono_ns();
    size_t ch = o->chunk ? o->chunk : 1;
    for (uint64_t at = 0; at < suf->size; at += ch) {
        size_t k = suf->size - at < ch ? (size_t)(suf->size - at) : ch;
        rc = mj_write(l, suf->bytes + at, k, err);
        if (rc) goto fail_b;
        r->bytes_sent += k;
    }
    r->send_ms = mj_elapsed_ms(t0);
    /* 4. Redémarrage : identité toutes les 5 s jusqu'à réponse. */
    t0 = st_fw_mono_ns();
    st_fw_ident after = {0};
    bool got = false;
    for (;;) {
        if (mj_elapsed_ns(t0) >= mj_ms_ns(o->restart_ms)) break;
        /* Un récepteur en train d'écrire sa flash ignore la commande : attendre avant d'insister. */
        rc = l->sleep(l, 5000);
        if (rc) goto fail_b;
        rc = st_fw_identify(l, o->identify_ms, &after, err);
        if (rc < 0) goto fail_b;
        if (rc == 1) {
            got = true;
            break;
        }
    }
    if (got) {
        r->has_restart = true;
        r->restart_ms = mj_elapsed_ms(t0);
    } else {
        st_ds_printf(&m,
                     "fichier envoyé (%llu octets), mais le récepteur n'a pas répondu dans les %llu s : vérifier "
                     "l'alimentation, puis « lif, Identification » à la main",
                     (unsigned long long)r->bytes_sent, (unsigned long long)(o->restart_ms / 1000));
        goto done_b;
    }
    r->has_after = true;
    if (!ident_clone(&r->after, &after)) {
        st_fw_ident_free(&after);
        ge_ds_cat(err, "memory allocation failed");
        rc = ST_LK_ERR;
        goto fail_b;
    }
    st_fw_s fb = before.firmware.p ? before.firmware : (st_fw_s){(char *)"", 0};
    st_fw_s fa = after.firmware.p ? after.firmware : (st_fw_s){(char *)"", 0};
    st_fw_s ev = {(char *)o->expect_version, o->expect_version ? strlen(o->expect_version) : 0};
    bool success = (ev.p && s_eq(fa, ev)) || (!ev.p && !s_eq(fa, fb) && fa.n);
    if (success) {
        r->ok = true;
        ge_ds_cat(&m, "firmware ");
        cat_s(&m, fb);
        ge_ds_cat(&m, " → ");
        cat_s(&m, fa);
        ge_ds_cat(&m, " ; relire la configuration du récepteur (elle peut avoir été effacée)");
    } else if (ev.p) {
        ge_ds_cat(&m, "version attendue ");
        cat_s(&m, ev);
        ge_ds_cat(&m, ", version relue ");
        cat_s(&m, fa);
        ge_ds_cat(&m, " (avant : ");
        cat_s(&m, fb);
        ge_ds_cat(&m, ") : fichier refusé par le récepteur, ou mauvais fichier");
    } else {
        ge_ds_cat(&m, "version inchangée (");
        cat_s(&m, fa);
        ge_ds_cat(&m, ") : fichier refusé par le récepteur, ou déjà installé");
    }
    st_fw_ident_free(&after);
done_b:
    st_fw_ident_free(&before);
done:
    bool started = r->command_started;
    uint64_t confirmed = r->bytes_sent;
    if (m.oom || !r->file || !s_dup(&r->message, m.s ? m.s : "", m.len)) {
        ge_ds_free(&m);
        ge_ds_cat(err, "memory allocation failed");
        st_fw_report_free(r);
        r->command_started = started;
        r->bytes_sent = confirmed;
        return ST_LK_ERR;
    }
    ge_ds_free(&m);
    return 0;
fail_b:
    st_fw_ident_free(&before);
fail:
    ge_ds_free(&m);
    started = r->command_started;
    confirmed = r->bytes_sent;
    st_fw_report_free(r);
    r->command_started = started;
    r->bytes_sent = confirmed;
    return rc;
}

/* ==== Dans un fil ============================================================================ */
struct st_fw_job {
    st_rxlink link;
    int cancel[2], ready[2];
    pthread_t th;
    struct event *ev;
    const st_suf *suf;
    const st_fw_options *o;
    st_fw_done done;
    void *ctx;
    int rc;
    st_fw_report r;
    ge_ds err;
};

static void *job_main(void *p)
{
    st_fw_job *j = p;
    j->rc = st_fw_upgrade(&j->link, j->suf, j->o, &j->r, &j->err);
    char c = 'x';
    ssize_t w;
    do w = write(j->ready[1], &c, 1);
    while (w < 0 && errno == EINTR);
    return nullptr;
}

static void job_close(st_fw_job *j)
{
    for (int k = 0; k < 2; k++) {
        if (j->cancel[k] >= 0) close(j->cancel[k]);
        if (j->ready[k] >= 0) close(j->ready[k]);
    }
    if (j->ev) event_free(j->ev);
    free(j);
}

static void job_done(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    st_fw_job *j = p;
    pthread_join(j->th, nullptr);
    j->done(j->ctx, j->rc, j->rc == 0 ? &j->r : nullptr, j->err.s ? j->err.s : "");
    st_fw_report_free(&j->r);
    ge_ds_free(&j->err);
    job_close(j);
}

st_fw_job *st_fw_upgrade_start(struct event_base *base, int fd, const st_suf *suf, const st_fw_options *o,
                               st_fw_done done, void *ctx)
{
    st_fw_job *j = calloc(1, sizeof *j);
    if (!j) return nullptr;
    j->cancel[0] = j->cancel[1] = j->ready[0] = j->ready[1] = -1;
    if (pipe(j->cancel) != 0 || pipe(j->ready) != 0) {
        job_close(j);
        return nullptr;
    }
    for (int k = 0; k < 2; k++) {
        (void)fcntl(j->cancel[k], F_SETFD, FD_CLOEXEC);
        (void)fcntl(j->ready[k], F_SETFD, FD_CLOEXEC);
    }
    st_rxlink_fd(&j->link, fd, j->cancel[0]);
    j->suf = suf;
    j->o = o;
    j->done = done;
    j->ctx = ctx;
    j->ev = event_new(base, j->ready[0], EV_READ, job_done, j);
    if (!j->ev || event_add(j->ev, nullptr) != 0) {
        job_close(j);
        return nullptr;
    }
    if (pthread_create(&j->th, nullptr, job_main, j) != 0) {
        event_del(j->ev);
        job_close(j);
        return nullptr;
    }
    return j;
}

void st_fw_job_cancel(st_fw_job *j)
{
    char c = 'x';
    ssize_t w;
    do w = write(j->cancel[1], &c, 1);
    while (w < 0 && errno == EINTR);
}
