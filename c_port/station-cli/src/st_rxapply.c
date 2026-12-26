/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Envoi d'un profil au récepteur : port de station-core/src/apply.rs (`Command`, `with_login`,
 * `commands`, `expected_types`, `expected_for`, `find_reply`, `apply`, `holders`) ; lot A,
 * tranche 2, point 7. La liaison (série ou TCP) est donnée par l'appelant (st_rxlink) : lecture
 * avec délai, écriture complète. */
#define _XOPEN_SOURCE 700
#include "cli_int.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/crypto.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_ubx.h"
#include "station/st_rinex_run.h"
#include "../../station/src/st_util.h"

/* ---- Adaptateur de liaison (cli_int.h) ------------------------------------------------- */
static int ms_read(st_rxlink *l, uint8_t *buf, size_t cap, int64_t deadline_ns, int *e)
{
    st_rxlink_ms *m = l->ctx;
    int64_t ms = deadline_ns < 0 ? INT32_MAX : (deadline_ns - st_fw_mono_ns() + 999999) / 1000000;
    ssize_t k = m->rd(m->ctx, buf, cap > INT32_MAX ? INT32_MAX : cap, ms < 0 ? 0 : ms);
    if (k >= 0) return (int)k;
    if (k == -2) return ST_LK_TIMEOUT;
    *e = errno ? errno : EIO;
    return ST_LK_ERR;
}

static int ms_write(st_rxlink *l, const void *p, size_t n, int *e)
{
    st_rxlink_ms *m = l->ctx;
    int w = m->wr(m->ctx, p, n);
    if (!w) return 0;
    *e = w;
    return ST_LK_ERR;
}

static int ms_sleep(st_rxlink *l, uint64_t ms)
{
    (void)l;
    struct timespec ts = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
    return 0;
}

void st_rxlink_ms_init(st_rxlink_ms *m, void *ctx, st_rx_read_ms_fn rd, st_rx_write_fn wr)
{
    *m = (st_rxlink_ms){.link = {.read = ms_read, .write = ms_write, .sleep = ms_sleep, .fd = -1, .cancel_fd = -1},
                        .ctx = ctx, .rd = rd, .wr = wr};
    m->link.ctx = m;
}

ssize_t st_rx_read(st_rxlink *l, uint8_t *buf, size_t n, int64_t timeout_ms)
{
    if (l->read == ms_read) {
        st_rxlink_ms *m = l->ctx;
        return m->rd(m->ctx, buf, n, timeout_ms);
    }
    int64_t d;
    if (timeout_ms < 0) timeout_ms = 0;
    if (ckd_mul(&d, timeout_ms, (int64_t)1000000) || ckd_add(&d, d, st_fw_mono_ns())) d = INT64_MAX / 2;
    int e = 0;
    int k = l->read(l, buf, n > INT32_MAX ? INT32_MAX : n, d, &e);
    if (k >= 0) return k;
    if (k == ST_LK_ERR) {
        errno = e ? e : EIO;
        return -1;
    }
    return -2; /* délai dépassé ou abandon */
}

int st_rx_write(st_rxlink *l, const uint8_t *p, size_t n)
{
    if (l->write == ms_write) {
        st_rxlink_ms *m = l->ctx;
        return m->wr(m->ctx, p, n);
    }
    int e = 0;
    int w = l->write(l, p, n, &e);
    if (!w) return 0;
    return w == ST_LK_ERR ? (e ? e : EIO) : ECANCELED;
}

int64_t st_rx_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ---- Commandes --------------------------------------------------------------------------- */
void st_rxcmds_free(st_rxcmds *c)
{
    for (size_t i = 0; i < c->n; i++) ge_ds_free(&c->v[i].text);
    free(c->v);
    *c = (st_rxcmds){0};
}

void st_rxcmd_label(const st_rxcmd *c, ge_ds *d)
{
    switch (c->kind) {
    case ST_RXCMD_UBX:
        for (size_t i = 0; i < c->text.len; i++) st_ds_printf(d, i ? " %02X" : "%02X", (uint8_t)c->text.s[i]);
        break;
    case ST_RXCMD_ASCII: ge_ds_catn(d, c->text.s ? c->text.s : "", c->text.len); break;
    case ST_RXCMD_LOGIN: st_rxlogin_label(c->login, d); break;
    }
}

void st_rxcmd_bytes(const st_rxcmd *c, ge_ds *d)
{
    switch (c->kind) {
    case ST_RXCMD_UBX: ge_ds_catn(d, c->text.s ? c->text.s : "", c->text.len); break;
    case ST_RXCMD_ASCII:
        ge_ds_catn(d, c->text.s ? c->text.s : "", c->text.len);
        ge_ds_cat(d, "\r\n");
        break;
    case ST_RXCMD_LOGIN:
        st_rxlogin_command_line(c->login, d);
        ge_ds_cat(d, "\r\n");
        break;
    }
}

int st_rx_commands(st_rx_model m, const st_base_setup *s, const st_rxlogin *login, st_rxcmds *out, ge_ds *err)
{
    *out = (st_rxcmds){0};
    st_rx_list l = {0};
    int r;
    st_rxcmd_kind k = ST_RXCMD_ASCII;
    switch (m) {
    case ST_RX_UBLOX_X20P: r = st_rx_ublox_x20p(s, &l, err), k = ST_RXCMD_UBX; break;
    case ST_RX_UBLOX_RAW: r = st_rx_ublox_raw(s, &l, err), k = ST_RXCMD_UBX; break;
    case ST_RX_UNICORE_UM980: r = st_rx_unicore_um980(s, &l, err); break;
    case ST_RX_SEPTENTRIO_MOSAIC: r = st_rx_septentrio_mosaic(s, &l, err); break;
    default: r = -1;
    }
    if (r) {
        st_rx_list_free(&l);
        return -1;
    }
    bool with = m == ST_RX_SEPTENTRIO_MOSAIC && login;
    out->v = calloc(l.n + 2, sizeof *out->v);
    if (!out->v) {
        st_rx_list_free(&l);
        return -1;
    }
    if (with) out->v[out->n++] = (st_rxcmd){.kind = ST_RXCMD_LOGIN, .login = login};
    for (size_t i = 0; i < l.n; i++) {
        out->v[out->n] = (st_rxcmd){.kind = k, .text = l.v[i]};
        l.v[i] = (ge_ds){0};
        out->n++;
    }
    st_rx_list_free(&l);
    return 0;
}

static int cmp_u16(const void *a, const void *b)
{
    uint16_t x = *(const uint16_t *)a, y = *(const uint16_t *)b;
    return (x > y) - (x < y);
}

size_t st_rx_expected_for(st_rx_model m, const st_base_setup *s, uint16_t *out)
{
    if (m == ST_RX_UBLOX_RAW) return 0;
    uint16_t t[64];
    uint32_t every[64];
    size_t n = st_base_setup_messages(s, t, every), k = 0;
    for (size_t i = 0; i < n; i++)
        if ((t[i] >= 1071 && t[i] <= 1137) || (t[i] == 1005 && s->has_ecef)) out[k++] = t[i];
    qsort(out, k, sizeof *out, cmp_u16);
    size_t w = 0;
    for (size_t i = 0; i < k; i++)
        if (!w || out[w - 1] != out[i]) out[w++] = out[i];
    return w;
}

/* ---- find_reply -------------------------------------------------------------------------- */
static bool starts_ci_lower(ge_sv s, const char *lit_lower)
{
    size_t n = strlen(lit_lower);
    if (s.n < n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s.p[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != lit_lower[i]) return false;
    }
    return true;
}

static const char *find_ci_upper(const char *p, size_t n, const char *lit_upper)
{
    size_t k = strlen(lit_upper);
    for (size_t i = 0; i + k <= n; i++) {
        size_t j = 0;
        for (; j < k; j++) {
            char c = p[i + j];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (c != lit_upper[j]) break;
        }
        if (j == k) return p + i;
    }
    return nullptr;
}

static void set_text(ge_ds *d, const char *p, size_t n)
{
    ge_ds_free(d);
    ge_ds_catn(d, p, n);
}

/* 0 : rien encore ; 1 accusé ; 2 refus (texte dans why). */
int st_rx_find_reply(st_rx_model m, const st_rxcmd *c, const uint8_t *rx, size_t n, ge_ds *why)
{
    bool ublox = m == ST_RX_UBLOX_X20P || m == ST_RX_UBLOX_RAW;
    if (ublox && c->kind == ST_RXCMD_UBX) {
        if (c->text.len < 4) return 0;
        uint8_t cls = (uint8_t)c->text.s[2], id = (uint8_t)c->text.s[3];
        for (size_t i = 0; i + 10 <= n; i++) {
            if (rx[i] == 0xB5 && rx[i + 1] == 0x62 && rx[i + 2] == 0x05 && rx[i + 3] <= 1) {
                size_t len = (size_t)rx[i + 4] | (size_t)rx[i + 5] << 8;
                if (len == 2 && rx[i + 6] == cls && rx[i + 7] == id) {
                    uint8_t a = 0, b = 0;
                    for (size_t k = i + 2; k < i + 8; k++) {
                        a = (uint8_t)(a + rx[k]);
                        b = (uint8_t)(b + a);
                    }
                    if (rx[i + 8] == a && rx[i + 9] == b) {
                        if (rx[i + 3] == 1) return 1;
                        set_text(why, "UBX-ACK-NAK", 11);
                        return 2;
                    }
                }
            }
        }
        return 0;
    }
    if (m == ST_RX_UNICORE_UM980 && c->kind == ST_RXCMD_ASCII) {
        ge_ds text = {0};
        st_utf8_lossy(&text, rx, n);
        ge_ws_iter it = ge_ws(ge_sv_of(c->text.s ? c->text.s : "", c->text.len));
        ge_sv name = {"", 0};
        (void)ge_ws_next(&it, &name);
        const char *t = text.s ? text.s : "";
        size_t a = 0;
        int r = 0;
        for (size_t i = 0; i <= text.len && !r; i++) {
            if (i < text.len && t[i] != '\n') continue;
            const char *line = t + a;
            size_t ln = i - a;
            a = i + 1;
            const char *at = find_ci_upper(line, ln, "$COMMAND,");
            if (!at) continue;
            ge_sv l = ge_sv_trim(ge_sv_of(at, ln - (size_t)(at - line)));
            const char *resp = find_ci_upper(l.p, l.n, "RESPONSE:");
            if (!resp || l.n < 9) continue;
            /* u[9..].starts_with(name.to_ascii_uppercase()) */
            bool same = l.n - 9 >= name.n;
            for (size_t k = 0; same && k < name.n; k++) {
                char x = l.p[9 + k], y = name.p[k];
                if (x >= 'a' && x <= 'z') x = (char)(x - 32);
                if (y >= 'a' && y <= 'z') y = (char)(y - 32);
                same = x == y;
            }
            if (!same) continue;
            const char *rs = resp + 9;
            const char *re = find_ci_upper(rs, (size_t)(l.p + l.n - rs), "RESPONSE:");
            ge_sv part = ge_sv_trim(ge_sv_of(rs, (size_t)((re ? re : l.p + l.n) - rs)));
            if (part.n >= 2 && (part.p[0] == 'O' || part.p[0] == 'o') && (part.p[1] == 'K' || part.p[1] == 'k')) {
                r = 1;
            } else {
                set_text(why, l.p, l.n);
                r = 2;
            }
        }
        ge_ds_free(&text);
        return r;
    }
    if (m == ST_RX_SEPTENTRIO_MOSAIC && c->kind == ST_RXCMD_LOGIN) {
        ge_ds text = {0};
        st_utf8_lossy(&text, rx, n);
        ge_ds w = {0};
        int r = st_rxlogin_reply(c->login, text.s ? text.s : "", text.len, &w);
        ge_ds_free(&text);
        if (r < 0) {
            set_text(why, w.s ? w.s : "", w.len);
            ge_ds_free(&w);
            return 2;
        }
        ge_ds_free(&w);
        return r == 1 ? 1 : 0;
    }
    if (m == ST_RX_SEPTENTRIO_MOSAIC && c->kind == ST_RXCMD_ASCII) {
        const char *cs = c->text.s ? c->text.s : "";
        const char *comma = memchr(cs, ',', c->text.len);
        ge_sv name = ge_sv_trim(ge_sv_of(cs, comma ? (size_t)(comma - cs) : c->text.len));
        char *low = malloc(name.n + 1);
        if (!low) return 0;
        for (size_t k = 0; k < name.n; k++) low[k] = (char)((name.p[k] >= 'A' && name.p[k] <= 'Z') ? name.p[k] + 32 : name.p[k]);
        low[name.n] = 0;
        ge_ds text = {0};
        st_utf8_lossy(&text, rx, n);
        const char *t = text.s ? text.s : "";
        size_t a = 0;
        int r = 0;
        for (size_t i = 0; i <= text.len && !r; i++) {
            if (i < text.len && t[i] != '\n') continue;
            const char *line = t + a;
            size_t ln = i - a;
            a = i + 1;
            const char *at = nullptr;
            for (size_t k = 0; k + 2 <= ln; k++)
                if (line[k] == '$' && line[k + 1] == 'R') {
                    at = line + k;
                    break;
                }
            if (!at) continue;
            ge_sv l = ge_sv_trim(ge_sv_of(at, ln - (size_t)(at - line)));
            if (starts_ci_lower(l, "$r:")) {
                if (starts_ci_lower(ge_sv_trim_start(ge_sv_of(l.p + 3, l.n - 3)), low)) r = 1;
            } else if (starts_ci_lower(l, "$r?")) {
                if (starts_ci_lower(ge_sv_trim_start(ge_sv_of(l.p + 3, l.n - 3)), low)) {
                    set_text(why, l.p, l.n);
                    r = 2;
                }
            }
        }
        free(low);
        ge_ds_free(&text);
        return r;
    }
    set_text(why, "commande inadaptée au récepteur", strlen("commande inadaptée au récepteur"));
    return 2;
}

/* ---- apply ------------------------------------------------------------------------------- */
void st_rxreport_free(st_rxreport *r)
{
    for (size_t i = 0; i < r->n_steps; i++) {
        ge_ds_free(&r->steps[i].command);
        ge_ds_free(&r->steps[i].detail);
    }
    free(r->steps);
    free(r->types);
    *r = (st_rxreport){0};
}

#define RXBUF 4096

/* Un accusé, une position, une éphéméride ou une époque vide ne prouvent pas
 * que la station pourra exploiter des mesures. Réutiliser ses décodeurs. */
static size_t observed_sats(const ge_epoch_obs *e)
{
    size_t n = 0;
    for (size_t j = 0; j < e->n_sats; j++) {
        const ge_sat_obs *s = &e->sats[j];
        for (size_t k = 0; k < s->n_signals; k++)
            if (s->signals[k].has_code || s->signals[k].has_phase) {
                n++;
                break;
            }
    }
    return n;
}

static size_t observed_msm(const gc_frame *f, uint16_t type)
{
    if (type != 1077 && type != 1087 && type != 1097 && type != 1127) return 0;
    size_t off, len, n = 0;
    gc_frame_payload(f->raw, f->len, &off, &len);
    ge_msm_block b = {0};
    ge_epoch now = ge_epoch_from_unix_utc((double)time(nullptr), nullptr);
    if (ge_msm_from_rtcm(f->raw + off, len, now, nullptr, 0, &b) == GC_OK)
        n = observed_sats(&b.e);
    ge_msm_block_free(&b);
    return n;
}

static size_t observed_rawx(const uint8_t *p, size_t len)
{
    ge_epoch_obs ep = {0};
    ge_lock_map lock = {0};
    size_t n = 0;
    if (ge_ubx_parse_rawx(p, len, 0, &lock, &ep) == GC_OK) n = observed_sats(&ep);
    ge_epoch_obs_free(&ep);
    ge_lock_map_free(&lock);
    return n;
}

static int apply(st_rxlink *io, st_rx_model m, const st_rxcmd *cmds, size_t n, const uint16_t *expected,
                 size_t ne, int64_t ack_ms, int64_t verify_ms, bool checked, st_rxreport *rep, int *err)
{
    *rep = (st_rxreport){0};
    *err = 0;
    rep->steps = calloc(n + 1, sizeof *rep->steps);
    rep->types = calloc(4096, sizeof *rep->types);
    uint8_t *buf = malloc(RXBUF);
    if (!rep->steps || !rep->types || !buf) {
        free(buf);
        *err = ENOMEM;
        return -1;
    }
    for (size_t index = 0; index < n; index++) {
        ge_ds b = {0};
        st_rxcmd_bytes(&cmds[index], &b);
        int w = st_rx_write(io, (const uint8_t *)(b.s ? b.s : ""), b.len);
        if (b.s) OPENSSL_cleanse(b.s, b.len);
        ge_ds_free(&b);
        if (w) {
            free(buf);
            *err = w;
            return -1;
        }
        int64_t t0 = st_rx_now_ms();
        uint8_t *rx = nullptr;
        size_t rn = 0, rcap = 0;
        int reply = 0;
        ge_ds why = {0};
        for (;;) {
            int f = st_rx_find_reply(m, &cmds[index], rx ? rx : (const uint8_t *)"", rn, &why);
            if (f) {
                reply = f;
                break;
            }
            int64_t left = ack_ms - (st_rx_now_ms() - t0);
            if (left <= 0) {
                reply = 3;
                break;
            }
            ssize_t k = st_rx_read(io, buf, RXBUF, left);
            if (k == 0 || k == -2) {
                reply = 3;
                break;
            }
            if (k < 0) {
                int e = errno ? errno : EIO;
                free(rx);
                free(buf);
                ge_ds_free(&why);
                *err = e;
                return -1;
            }
            if (rn + (size_t)k > rcap) {
                size_t nc = (rn + (size_t)k) * 2;
                uint8_t *nr = realloc(rx, nc);
                if (!nr) {
                    free(rx);
                    free(buf);
                    ge_ds_free(&why);
                    *err = ENOMEM;
                    return -1;
                }
                rx = nr;
                rcap = nc;
            }
            memcpy(rx + rn, buf, (size_t)k);
            rn += (size_t)k;
            if (rn > (size_t)1 << 16) {
                size_t keep = (size_t)1 << 15;
                memmove(rx, rx + rn - keep, keep);
                rn = keep;
            }
        }
        free(rx);
        st_rxstep *s = &rep->steps[rep->n_steps++];
        s->index = index;
        st_rxcmd_label(&cmds[index], &s->command);
        s->reply = reply == 1 ? ST_REPLY_ACK : reply == 2 ? ST_REPLY_REFUSED : ST_REPLY_TIMEOUT;
        s->detail = why;
        int64_t ms = st_rx_now_ms() - t0;
        s->ms = ms > 0 ? (uint64_t)ms : 0;
        if (reply != 1) {
            free(buf);
            return 0;
        }
    }
    rep->completed = true;
    if (verify_ms > 0) {
        double t0 = now_s();
        double lim = (double)verify_ms / 1000.0;
        gc_framer fr;
        gc_framer_init(&fr);
        ge_ubx_deframer ubx = {0};
        int r = 0;
        while (now_s() - t0 < lim) {
            int64_t left = (int64_t)((lim - (now_s() - t0)) * 1000.0 + 0.999);
            if (left < 1) left = 1;
            ssize_t k = st_rx_read(io, buf, RXBUF, left);
            if (k == 0 || k == -2) break;
            if (k < 0) {
                *err = errno ? errno : EIO;
                r = -1;
                break;
            }
            if (gc_framer_push(&fr, buf, (size_t)k) != GC_OK) {
                *err = ENOMEM;
                r = -1;
                break;
            }
            gc_frame f;
            while (gc_framer_next_frame(&fr, &f) == GC_OK) {
                rep->frames++;
                uint16_t type = gc_frame_msg_type(f.raw, f.len);
                rep->types[type]++;
                if (checked && m != ST_RX_UBLOX_RAW && !rep->satellites)
                    rep->satellites = observed_msm(&f, type);
            }
            if (m == ST_RX_UBLOX_RAW) {
                if (ge_ubx_deframer_push(&ubx, buf, (size_t)k) != GC_OK) {
                    *err = ENOMEM;
                    r = -1;
                    break;
                }
                uint8_t cls, id, *p;
                size_t pn;
                while (ge_ubx_deframer_next(&ubx, &cls, &id, &p, &pn) == GC_OK) {
                    if (cls == GE_UBX_RXM && id == GE_UBX_RAWX) {
                        rep->rawx++;
                        if (checked && !rep->satellites) rep->satellites = observed_rawx(p, pn);
                    }
                    free(p);
                    if (cls == GE_UBX_RXM && id == GE_UBX_SFRBX) rep->sfrbx++;
                }
            }
            if (checked && rep->satellites) break;
        }
        gc_framer_free(&fr);
        ge_ubx_deframer_free(&ubx);
        if (r) {
            free(buf);
            return -1;
        }
        rep->has_verification = true;
        rep->seconds = now_s() - t0;
        for (size_t i = 0; i < ne && rep->n_missing < 64; i++)
            if (!rep->types[expected[i]]) rep->missing[rep->n_missing++] = expected[i];
        rep->ok = checked ? rep->satellites > 0 : m == ST_RX_UBLOX_RAW ? rep->rawx > 0 : rep->n_missing == 0 && rep->frames > 0;
    }
    free(buf);
    return 0;
}

int st_rx_apply(st_rxlink *io, st_rx_model m, const st_rxcmd *cmds, size_t n, const uint16_t *expected,
                size_t ne, int64_t ack_ms, int64_t verify_ms, st_rxreport *rep, int *err)
{
    return apply(io, m, cmds, n, expected, ne, ack_ms, verify_ms, false, rep, err);
}

int st_rx_apply_checked(st_rxlink *io, st_rx_model m, const st_rxcmds *cmds, st_rxreport *rep, int *err)
{
    return apply(io, m, cmds->v, cmds->n, nullptr, 0, 1500, 12000, true, rep, err);
}

/* ---- holders ----------------------------------------------------------------------------- */
void st_rx_holders(const char *device, ge_ds *who)
{
    char target[PATH_MAX];
    if (!realpath(device, target)) return;
    DIR *d = opendir("/proc");
    if (!d) return;
    pid_t me = getpid();
    struct dirent *de;
    size_t count = 0;
    while ((de = readdir(d))) {
        char *end;
        errno = 0;
        unsigned long pid = strtoul(de->d_name, &end, 10);
        if (!de->d_name[0] || *end || errno || pid > UINT32_MAX || de->d_name[0] == '+' || de->d_name[0] == '-' ||
            (de->d_name[0] == '0' && de->d_name[1]))
            continue;
        if ((pid_t)pid == me) continue;
        char fdp[64];
        snprintf(fdp, sizeof fdp, "/proc/%lu/fd", pid);
        DIR *fds = opendir(fdp);
        if (!fds) continue;
        bool held = false;
        struct dirent *fe;
        while (!held && (fe = readdir(fds))) {
            char lp[128], l[PATH_MAX + 1];
            if (snprintf(lp, sizeof lp, "%s/%s", fdp, fe->d_name) >= (int)sizeof lp) continue;
            ssize_t k = readlink(lp, l, PATH_MAX);
            if (k < 0) continue;
            l[k] = 0;
            held = !strcmp(l, target);
        }
        closedir(fds);
        if (!held) continue;
        char cp[64];
        snprintf(cp, sizeof cp, "/proc/%lu/comm", pid);
        ge_ds name = {0};
        FILE *f = fopen(cp, "r");
        if (f) {
            char tmp[256];
            size_t k = fread(tmp, 1, sizeof tmp, f);
            fclose(f);
            if (ge_utf8_valid(tmp, k)) {
                ge_sv t = ge_sv_trim(ge_sv_of(tmp, k));
                ge_ds_catn(&name, t.p, t.n);
            }
        }
        if (count++) ge_ds_cat(who, ", ");
        st_ds_printf(who, "%.*s (%lu)", (int)name.len, name.s ? name.s : "", pid);
        ge_ds_free(&name);
    }
    closedir(d);
}
