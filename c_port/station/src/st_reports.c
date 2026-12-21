/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/reports.rs, partie pure (voir st_reports.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_reports.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openssl/rand.h>

#include "gnss_codec/gc_rs.h"
#include "st_util.h"

static bool ends_with(const char *p, size_t n, const char *lit)
{
    size_t l = strlen(lit);
    return n >= l && memcmp(p + n - l, lit, l) == 0;
}

static bool eq_lower(const char *p, size_t n, const char *lit)
{
    size_t l = strlen(lit);
    if (n != l) return false;
    for (size_t k = 0; k < n; k++) {
        char c = p[k];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != lit[k]) return false;
    }
    return true;
}

static size_t find_ch(const char *p, size_t n, char c)
{
    const char *q = n ? (const char *)memchr(p, c, n) : nullptr;
    return q ? (size_t)(q - p) : SIZE_MAX;
}

static bool url_with_user(ge_sv w)
{
    for (size_t i = 0; i + 3 <= w.n; i++) {
        if (memcmp(w.p + i, "://", 3) != 0) continue;
        const char *r = w.p + i + 3;
        size_t rn = w.n - i - 3;
        size_t e = 0;
        while (e < rn && r[e] != '/' && r[e] != '?' && r[e] != '#') e++;
        return find_ch(r, e, '@') != SIZE_MAX;
    }
    return false;
}

/* `w.starts_with('$') && w.len() > 6 && w.get(1..6)` tout en majuscules ASCII. */
static bool nmea_head(ge_sv w)
{
    if (w.n <= 6 || w.p[0] != '$') return false;
    for (size_t k = 1; k < 6; k++)
        if (w.p[k] < 'A' || w.p[k] > 'Z') return false;
    return true;
}

char *st_reports_scrub(const char *s, size_t n, size_t *out_n)
{
    static const char *const KEYS[6] = {"password", "passwd", "pass", "token", "secret", "authorization"};
    ge_ds out = {0};
    ge_ds_catn(&out, "", 0);
    bool mask_next = false, first = true;
    ge_ws_iter it = ge_ws(ge_sv_of(s, n));
    ge_sv w;
    while (ge_ws_next(&it, &w)) {
        if (!first) ge_ds_ch(&out, ' ');
        first = false;
        bool bb = eq_lower(w.p, w.n, "basic") || eq_lower(w.p, w.n, "bearer");
        if (mask_next && bb) {
            ge_ds_sv(&out, w);
        } else if (mask_next) {
            ge_ds_cat(&out, "[masqué]");
            mask_next = false;
        } else if (url_with_user(w)) {
            ge_ds_cat(&out, "[URL masquée]");
        } else if (st_sv_contains(w, "st1.") || st_sv_contains(w, "rv1.") || st_sv_contains(w, "ra1.")) {
            ge_ds_cat(&out, "[jeton masqué]");
        } else if (nmea_head(w)) {
            ge_ds_catn(&out, w.p, 6);
            ge_ds_cat(&out, "…");
        } else {
            size_t eq = find_ch(w.p, w.n, '='), col = find_ch(w.p, w.n, ':');
            size_t kpos = eq != SIZE_MAX ? eq : col;
            if (kpos != SIZE_MAX) {
                char *k = st_strndup(w.p, kpos);
                if (!k) {
                    out.oom = true;
                    break;
                }
                for (size_t z = 0; z < kpos; z++)
                    if (k[z] >= 'A' && k[z] <= 'Z') k[z] = (char)(k[z] - 'A' + 'a');
                bool hit = false;
                for (int z = 0; z < 6 && !hit; z++) hit = ends_with(k, kpos, KEYS[z]);
                if (hit) {
                    char sep = eq != SIZE_MAX ? '=' : ':';
                    if (w.n > kpos + 1) {
                        ge_ds_catn(&out, k, kpos);
                        ge_ds_ch(&out, sep);
                        ge_ds_cat(&out, "[masqué]");
                    } else {
                        ge_ds_sv(&out, w);
                        mask_next = true;
                    }
                } else {
                    ge_ds_sv(&out, w);
                }
                free(k);
            } else if (bb) {
                ge_ds_sv(&out, w);
                mask_next = true;
            } else {
                ge_ds_sv(&out, w);
            }
        }
    }
    if (out.oom) {
        ge_ds_free(&out);
        return nullptr;
    }
    /* .chars().take(2000) */
    ge_sv t = ge_sv_take_chars(ge_sv_of(out.s, out.len), 2000);
    out.len = t.n;
    out.s[t.n] = 0;
    if (out_n) *out_n = out.len;
    return st_ds_take(&out);
}

char *st_reports_fingerprint(const char *code, size_t cn, const char *msg, size_t mn, size_t *out_n)
{
    ge_ds d = {0};
    ge_ds_catn(&d, code, cn);
    ge_ds_ch(&d, '|');
    bool in_num = false;
    for (size_t i = 0; i < mn; i++) {
        unsigned char c = (unsigned char)msg[i];
        if (c >= '0' && c <= '9') {
            if (!in_num) ge_ds_ch(&d, '#');
            in_num = true;
        } else {
            in_num = false;
            ge_ds_ch(&d, (char)c); /* octets d'un caractère multioctet recopiés tels quels */
        }
    }
    if (out_n) *out_n = d.len;
    return st_ds_take(&d);
}

void st_hour_filter_init(st_hour_filter *f) { memset(f, 0, sizeof *f); }

static void clear(st_hour_filter *f)
{
    for (size_t k = 0; k < f->n; k++) free(f->seen[k]);
    f->n = 0;
}

void st_hour_filter_free(st_hour_filter *f)
{
    clear(f);
    free(f->seen);
    free(f->seen_n);
    memset(f, 0, sizeof *f);
}

bool st_hour_filter_admit(st_hour_filter *f, int64_t now_ms, const char *fp, size_t n)
{
    int64_t h = now_ms / 3600000;
    if (h != f->hour) {
        f->hour = h;
        clear(f);
    }
    if (f->n >= ST_REPORTS_MAX_PER_HOUR) return false;
    for (size_t k = 0; k < f->n; k++)
        if (f->seen_n[k] == n && memcmp(f->seen[k], fp, n) == 0) return false;
    if (f->n == f->cap) {
        size_t nc = f->cap ? f->cap * 2 : 8;
        char **s = realloc(f->seen, nc * sizeof *s);
        if (!s) return false;
        f->seen = s;
        size_t *l = realloc(f->seen_n, nc * sizeof *l);
        if (!l) return false;
        f->seen_n = l;
        f->cap = nc;
    }
    char *c = st_strndup(fp, n);
    if (!c) return false;
    f->seen[f->n] = c;
    f->seen_n[f->n] = n;
    f->n++;
    return true;
}

sj *st_reports_body(const st_report *r, const char *software, const char *report_id,
                    const char *platform, const char *occurred_at_utc)
{
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "report_id", sj_str(report_id)) && sj_set(o, "software", sj_str(software)) &&
              sj_set(o, "version", sj_str(ST_STATION_VERSION)) && sj_set(o, "platform", sj_str(platform)) &&
              sj_set(o, "level", sj_str(r->level)) && sj_set(o, "code", sj_str(r->code)) &&
              sj_set(o, "message", sj_str(r->message)) &&
              sj_set(o, "occurred_at_utc", sj_str(occurred_at_utc));
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_reports_body_now(const st_report *r, const char *software)
{
    unsigned char u[16];
    if (RAND_bytes(u, sizeof u) != 1) return nullptr;
    u[6] = (unsigned char)((u[6] & 0x0F) | 0x40);
    u[8] = (unsigned char)((u[8] & 0x3F) | 0x80);
    char id[37];
    snprintf(id, sizeof id,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", u[0], u[1],
             u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    char when[64];
    snprintf(when, sizeof when, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ", tm.tm_year + 1900,
             tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);
#if defined(__aarch64__)
    const char *platform = "linux-aarch64";
#elif defined(__arm__)
    const char *platform = "linux-arm";
#else
    const char *platform = "linux-x86_64";
#endif
    return st_reports_body(r, software, id, platform, when);
}
