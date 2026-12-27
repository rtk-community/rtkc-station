/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Le protocole du chargeur de ce fichier est réécrit d'après `src/um980_fw.c` de Decipede
 * (https://github.com/philippebourcier/decipede). Comme sa licence l'exige, sa mention de droits
 * et sa licence sont reproduites ci-dessous en entier. Le reste du fichier est à nous, sous
 * AGPL-3.0-or-later (voir THIRD_PARTY.md).
 *
 * BSD 3-Clause License
 *
 * Copyright (c) 2026, the decipede authors
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE. */
/* Port de station-core/src/firmware_unicore.rs : voir include/station/st_firmware_unicore.h.
 * Liaison, lecture « jusqu'à » et fil partagés avec st_firmware.c (mj_rxlink.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "station/st_firmware_unicore.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_advice.h"
#include "station/st_update.h"
#include "mj_rxlink.h"
#include "../../station-miseenroute/src/sm_util.h"
#include "../../station/src/st_util.h"

enum { PKG_HEADER = 0xC0, PKG_PRODUCT_AT = 0x9C, PKT_DATA = 1024 };
static const uint8_t PKG_MAGIC[4] = {0xA5, 0xA4, 0xA3, 0xA2};
enum { STX = 0x02, EOT = 0x04, ACK = 0x06, NAK = 0x15, CAN = 0x18 };
static const char TRIGGER[] = "T@T@T@T@T@T@T@T@";

static bool is_alnum(uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* ==== Paquet ================================================================================= */
char *st_fwu_pkg_product(const uint8_t *p, size_t n)
{
    if (n < PKG_HEADER || memcmp(p, PKG_MAGIC, 4) != 0) return nullptr;
    const uint8_t *name = p + PKG_PRODUCT_AT;
    const uint8_t *z = memchr(name, 0, PKG_HEADER - PKG_PRODUCT_AT);
    if (!z || z == name) return nullptr;
    size_t len = (size_t)(z - name);
    for (size_t i = 0; i < len; i++)
        if (!is_alnum(name[i])) return nullptr; /* ASCII alphanumérique : UTF-8 valide d'office */
    return st_strndup((const char *)name, len);
}

void st_pkg_free(st_pkg *p)
{
    free(p->name);
    free(p->product);
    free(p->bytes);
    *p = (st_pkg){0};
}

bool st_fwu_load_pkg(const char *path, st_pkg *out, ge_ds *err)
{
    *out = (st_pkg){0};
    char *name = mj_file_name(path);
    if (!name) return ge_ds_cat(err, "memory allocation failed"), false;
    if (!mj_ends_ci(name, ".pkg")) {
        st_ds_printf(err, "%s : un fichier .pkg (paquet de firmware Unicore) est attendu", name);
        free(name);
        return false;
    }
    uint8_t *b = nullptr;
    size_t n = 0;
    int e = mj_read_file(path, &b, &n);
    if (e) {
        ge_ds_cat(err, "lecture de ");
        ge_ds_cat(err, path);
        ge_ds_cat(err, ": ");
        sm_io_text(err, e);
        free(name);
        return false;
    }
    if (n == 0) {
        st_ds_printf(err, "%s : fichier vide", name);
    } else if ((uint64_t)n > ST_FWU_MAX_PKG_BYTES) {
        st_ds_printf(err, "%s : %llu octets, au-delà de %llu Mio", name, (unsigned long long)n,
                     (unsigned long long)(ST_FWU_MAX_PKG_BYTES >> 20));
    } else {
        char *prod = st_fwu_pkg_product(b, n);
        if (prod) {
            out->name = name;
            out->size = n;
            st_upd_sha256_hex(b, n, out->sha256);
            out->product = prod;
            out->bytes = b;
            return true;
        }
        st_ds_printf(err, "%s : en-tête de paquet Unicore absent (nombre magique, nom du produit)", name);
    }
    free(b);
    free(name);
    return false;
}

/* ==== Version ================================================================================ */
static void s_free(st_fw_s *x)
{
    free(x->p);
    *x = (st_fw_s){0};
}

static bool s_dup(st_fw_s *d, const char *p, size_t n)
{
    d->p = malloc(n + 1);
    if (!d->p) return false;
    if (n) memcpy(d->p, p, n);
    d->p[n] = 0;
    d->n = n;
    return true;
}

void st_fwu_version_free(st_fwu_version *v)
{
    s_free(&v->model);
    s_free(&v->firmware);
}

/* `trim().trim_matches('"')`. */
static ge_sv unquote(ge_sv s)
{
    s = ge_sv_trim(s);
    while (s.n && s.p[0] == '"') s.p++, s.n--;
    while (s.n && s.p[s.n - 1] == '"') s.n--;
    return s;
}

bool st_fwu_version_parse(const char *text, size_t n, st_fwu_version *out)
{
    *out = (st_fwu_version){0};
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    while (ge_lines_next(&it, &line)) {
        const char *at = sm_memmem(line.p, line.n, "#VERSIONA", 9);
        if (!at) continue;
        ge_sv l = ge_sv_of(at, line.n - (size_t)(at - line.p));
        ge_sv f = l;
        for (size_t i = l.n; i > 0; i--)
            if (l.p[i - 1] == ';') {
                f = ge_sv_of(l.p + i, l.n - i);
                break;
            }
        const char *c1 = memchr(f.p, ',', f.n);
        if (!c1) return false; /* `it.next()?` : la fonction rend None */
        ge_sv m = unquote(ge_sv_of(f.p, (size_t)(c1 - f.p)));
        ge_sv rest = ge_sv_of(c1 + 1, f.n - (size_t)(c1 - f.p) - 1);
        const char *c2 = memchr(rest.p, ',', rest.n);
        ge_sv fw = unquote(c2 ? ge_sv_of(rest.p, (size_t)(c2 - rest.p)) : rest);
        if (m.n && fw.n) {
            if (!s_dup(&out->model, m.p, m.n) || !s_dup(&out->firmware, fw.p, fw.n)) {
                st_fwu_version_free(out);
                return false;
            }
            return true;
        }
    }
    return false;
}

bool st_fwu_version_build(const st_fwu_version *v, uint64_t *b)
{
    const char *p = v->firmware.p ? sm_memmem(v->firmware.p, v->firmware.n, "Build", 5) : nullptr;
    if (!p) return false;
    const char *s = p + 5, *e = v->firmware.p + v->firmware.n;
    uint64_t x = 0;
    size_t k = 0;
    bool over = false;
    for (; s < e && *s >= '0' && *s <= '9'; s++, k++)
        if (ckd_mul(&x, x, (uint64_t)10) || ckd_add(&x, x, (uint64_t)(*s - '0'))) over = true;
    if (k == 0 || over) return false;
    *b = x;
    return true;
}

static bool version_eq(const st_fw_s *a, const st_fw_s *b) { return a->n == b->n && (a->n == 0 || !memcmp(a->p, b->p, a->n)); }

/* ==== XMODEM ================================================================================= */
uint8_t *st_fwu_packet(uint8_t seq, const uint8_t *data, size_t n, size_t *on)
{
    size_t len = 3 + (n < PKT_DATA ? PKT_DATA : n) + 1;
    uint8_t *p = calloc(1, len);
    if (!p) return nullptr;
    p[0] = STX;
    p[1] = seq;
    p[2] = (uint8_t)(0xFF - seq);
    if (n) memcpy(p + 3, data, n);
    if (n < PKT_DATA) p[3 + n] = 0x1A;
    uint8_t sum = 0;
    for (size_t i = 0; i + 1 < len; i++) sum = (uint8_t)(sum + p[i]);
    p[len - 1] = (uint8_t)(sum - 1);
    *on = len;
    return p;
}

/* ==== Rapport ================================================================================ */
st_fwu_options st_fwu_options_default(void)
{
    return (st_fwu_options){
        .version_ms = 3000, .menu_ms = 15000, .ack_ms = 30000, .verify_ms = 90000, .restart_ms = 60000};
}

void st_fwu_report_free(st_fwu_report *r)
{
    free(r->file);
    free(r->product);
    st_fwu_version_free(&r->before);
    st_fwu_version_free(&r->after);
    s_free(&r->message);
    *r = (st_fwu_report){0};
}

static void jstr(ge_ds *d, const char *s) { mj_json_str(d, s ? s : "", s ? strlen(s) : 0); }

static void jver(ge_ds *d, bool has, const st_fwu_version *v)
{
    if (!has) {
        ge_ds_cat(d, "null");
        return;
    }
    ge_ds_cat(d, "{\"model\":");
    mj_json_str(d, v->model.p ? v->model.p : "", v->model.n);
    ge_ds_cat(d, ",\"firmware\":");
    mj_json_str(d, v->firmware.p ? v->firmware.p : "", v->firmware.n);
    ge_ds_ch(d, '}');
}

void st_fwu_report_json(ge_ds *d, const st_fwu_report *r)
{
    ge_ds_cat(d, "{\"file\":");
    jstr(d, r->file);
    ge_ds_cat(d, ",\"size\":");
    st_ds_u(d, r->size);
    ge_ds_cat(d, ",\"sha256\":");
    jstr(d, r->sha256);
    ge_ds_cat(d, ",\"product\":");
    jstr(d, r->product);
    ge_ds_cat(d, ",\"before\":");
    jver(d, r->has_before, &r->before);
    ge_ds_cat(d, ",\"menu_ms\":");
    if (r->has_menu)
        st_ds_u(d, r->menu_ms);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"packets\":");
    st_ds_u(d, r->packets);
    ge_ds_cat(d, ",\"resent\":");
    st_ds_u(d, r->resent);
    ge_ds_cat(d, ",\"bytes_sent\":");
    st_ds_u(d, r->bytes_sent);
    ge_ds_cat(d, ",\"send_ms\":");
    st_ds_u(d, r->send_ms);
    ge_ds_cat(d, ",\"verified\":");
    ge_ds_cat(d, r->verified ? "true" : "false");
    ge_ds_cat(d, ",\"after\":");
    jver(d, r->has_after, &r->after);
    ge_ds_cat(d, ",\"ok\":");
    ge_ds_cat(d, r->ok ? "true" : "false");
    ge_ds_cat(d, ",\"message\":");
    mj_json_str(d, r->message.p ? r->message.p : "", r->message.n);
    ge_ds_ch(d, '}');
}

static sj *jfw(bool has, const st_fwu_version *v) { return has ? sj_strn(v->firmware.p ? v->firmware.p : "", v->firmware.n) : sj_null(); }

void st_fwu_journal(const char *base, const char *device, const st_fwu_report *r, int64_t at_utc_s)
{
    sj *o = sj_obj();
    if (!o) return;
    ge_ds at = {0};
    st_at_utc(&at, at_utc_s);
    bool ok = sj_set(o, "at_utc", sj_strn(at.s ? at.s : "", at.len)) && sj_set(o, "device", sj_str(device)) &&
              sj_set(o, "file", sj_str(r->file ? r->file : "")) && sj_set(o, "size", sj_u64(r->size)) &&
              sj_set(o, "sha256", sj_str(r->sha256)) && sj_set(o, "product", sj_str(r->product ? r->product : "")) &&
              sj_set(o, "before", jfw(r->has_before, &r->before)) && sj_set(o, "after", jfw(r->has_after, &r->after)) &&
              sj_set(o, "packets", sj_u64(r->packets)) && sj_set(o, "resent", sj_u64(r->resent)) &&
              sj_set(o, "bytes_sent", sj_u64(r->bytes_sent)) && sj_set(o, "verified", sj_bool(r->verified)) &&
              sj_set(o, "ok", sj_bool(r->ok)) &&
              sj_set(o, "message", sj_strn(r->message.p ? r->message.p : "", r->message.n));
    ge_ds_free(&at);
    if (ok) st_fw_journal_value(base, o);
    sj_free(o);
}

/* ==== Procédure ============================================================================== */
static int version_done(void *ctx, const char *t, size_t n)
{
    st_fwu_version *v = ctx;
    st_fwu_version_free(v);
    return st_fwu_version_parse(t, n, v) ? 1 : 0;
}

int st_fwu_version_query(st_rxlink *l, uint64_t timeout_ms, st_fwu_version *out, ge_ds *err)
{
    *out = (st_fwu_version){0};
    static const char C[] = "VERSIONA\r\n";
    int r = mj_write(l, C, sizeof C - 1, err);
    if (r) return r;
    r = mj_read_until(l, timeout_ms, version_done, out, err);
    if (r != 1) st_fwu_version_free(out);
    return r;
}

/* `wait_byte` : 1 et *got, 0 None, ST_LK_ERR, ST_LK_CANCEL. */
static int wait_byte(st_rxlink *l, const uint8_t *wanted, size_t nw, uint64_t timeout_ms, uint8_t *got, ge_ds *err)
{
    int64_t t0 = st_fw_mono_ns();
    uint64_t lim = mj_ms_ns(timeout_ms);
    for (;;) {
        uint64_t el = mj_elapsed_ns(t0);
        if (el >= lim) return 0;
        uint8_t b;
        int e = 0;
        int64_t dl = lim > (uint64_t)INT64_MAX / 2 ? INT64_MAX / 2 : t0 + (int64_t)lim;
        int n = l->read(l, &b, 1, dl, &e);
        if (n == ST_LK_CANCEL) return n;
        if (n == ST_LK_ERR) {
            sm_io_text(err, e);
            return n;
        }
        if (n <= 0) return 0;
        if (memchr(wanted, b, nw)) {
            *got = b;
            return 1;
        }
    }
}

static int text_done(void *ctx, const char *t, size_t n)
{
    const char *needle = ctx;
    ge_ds low = {0};
    mj_lower(&low, t, n);
    bool f = mj_contains(low.s ? low.s : "", low.len, needle);
    ge_ds_free(&low);
    return f;
}

/* `wait_text` (aiguille déjà en minuscules) : 1 vu, 0 non, ST_LK_ERR, ST_LK_CANCEL. */
static int wait_text(st_rxlink *l, const char *needle, uint64_t timeout_ms, ge_ds *err)
{
    return mj_read_until(l, timeout_ms, text_done, (void *)needle, err);
}

/* `enter_bootloader` : 1 menu atteint, 0 non, ST_LK_ERR, ST_LK_CANCEL. */
static int enter_bootloader(st_rxlink *l, uint64_t timeout_ms, ge_ds *err)
{
    static const char R[] = "RESET\r\n";
    int rc = mj_write(l, R, sizeof R - 1, err);
    if (rc) return rc;
    int64_t t0 = st_fw_mono_ns();
    uint64_t lim = mj_ms_ns(timeout_ms);
    const size_t nl = sizeof ST_FWU_MENU_PROMPT - 1;
    ge_ds win = {0};
    uint8_t b[256];
    rc = 0;
    while (mj_elapsed_ns(t0) < lim) {
        rc = mj_write(l, TRIGGER, sizeof TRIGGER - 1, err);
        if (rc) break;
        int e = 0;
        int n = l->read(l, b, sizeof b, st_fw_mono_ns() + 20000000, &e);
        if (n == ST_LK_CANCEL) {
            rc = n;
            break;
        }
        if (n == ST_LK_ERR) {
            sm_io_text(err, e);
            rc = n;
            break;
        }
        if (n == 0) {
            rc = 0;
            break;
        }
        if (n > 0) {
            mj_lower(&win, (const char *)b, (size_t)n);
            if (win.oom) {
                ge_ds_cat(err, "memory allocation failed");
                rc = ST_LK_ERR;
                break;
            }
            if (sm_memmem(win.s, win.len, ST_FWU_MENU_PROMPT, nl)) {
                rc = 1;
                break;
            }
            if (win.len > 4096) {
                size_t drop = win.len - nl;
                memmove(win.s, win.s + drop, nl);
                win.len = nl;
                win.s[nl] = 0;
            }
        }
        rc = 0;
    }
    ge_ds_free(&win);
    return rc;
}

static int leave_bootloader(st_rxlink *l, ge_ds *err)
{
    static const char Q[] = "6\r\n6\r\n6\r\n";
    return mj_write(l, Q, sizeof Q - 1, err);
}

/* `version_after_restart` : 1 Some, 0 None, ou < 0. */
static int version_after_restart(st_rxlink *l, const st_fwu_options *o, st_fwu_version *out, ge_ds *err)
{
    *out = (st_fwu_version){0};
    int rc = wait_text(l, "resetting the cpu", 10000, err);
    if (rc < 0) return rc;
    rc = wait_text(l, "$devicename", 8000, err);
    if (rc < 0) return rc;
    int64_t t0 = st_fw_mono_ns();
    for (;;) {
        rc = l->sleep(l, 1000);
        if (rc) return rc;
        rc = st_fwu_version_query(l, o->version_ms, out, err);
        if (rc != 0) return rc;
        if (mj_elapsed_ns(t0) >= mj_ms_ns(o->restart_ms)) return 0;
    }
}

typedef struct {
    int res; /* 1 succès, 0 échec */
} verify_ctx;

static int verify_done(void *ctx, const char *t, size_t n)
{
    verify_ctx *c = ctx;
    ge_ds low = {0};
    mj_lower(&low, t, n);
    const char *s = low.s ? low.s : "";
    int r = 0;
    if (mj_contains(s, low.len, "backup succeed")) {
        c->res = 1;
        r = 1;
    } else if (mj_contains(s, low.len, "backup fail") || mj_contains(s, low.len, "check error")) {
        c->res = 0;
        r = 1;
    }
    ge_ds_free(&low);
    return r;
}

static bool v_clone(st_fwu_version *d, const st_fwu_version *s)
{
    *d = (st_fwu_version){0};
    if (s_dup(&d->model, s->model.p ? s->model.p : "", s->model.n) &&
        s_dup(&d->firmware, s->firmware.p ? s->firmware.p : "", s->firmware.n))
        return true;
    st_fwu_version_free(d);
    return false;
}

static void cat_s(ge_ds *d, st_fw_s x) { ge_ds_catn(d, x.p ? x.p : "", x.p ? x.n : 0); }

/* Abandon pendant l'envoi : sortie du chargeur et relecture (`r.after = version_after_restart`). */
static int abort_send(st_rxlink *l, const st_fwu_options *o, st_fwu_report *r, int64_t t0, ge_ds *err)
{
    r->send_ms = mj_elapsed_ms(t0);
    int rc = leave_bootloader(l, err);
    if (rc) return rc;
    rc = version_after_restart(l, o, &r->after, err);
    if (rc < 0) return rc;
    r->has_after = rc == 1;
    return 0;
}

int st_fwu_upgrade(st_rxlink *l, const st_pkg *pkg, const st_fwu_options *o, st_fwu_report *r, ge_ds *err)
{
    *r = (st_fwu_report){.file = st_strdup(pkg->name ? pkg->name : ""),
                         .size = pkg->size,
                         .product = st_strdup(pkg->product ? pkg->product : "")};
    memcpy(r->sha256, pkg->sha256, sizeof r->sha256);
    ge_ds m = {0};
    int rc;
    st_fwu_version before = {0};
    /* 1. Le récepteur répond, et c'est le produit du paquet. */
    rc = st_fwu_version_query(l, o->version_ms, &before, err);
    if (rc < 0) goto fail;
    if (rc == 0) {
        ge_ds_cat(&m, "le récepteur ne répond pas à VERSIONA : rien n'a été envoyé");
        goto done;
    }
    if (!v_clone(&r->before, &before)) {
        ge_ds_cat(err, "memory allocation failed");
        rc = ST_LK_ERR;
        goto fail;
    }
    r->has_before = true;
    const char *prod = pkg->product ? pkg->product : "";
    if (!ge_sv_eq_ignore_ascii_case(ge_sv_of(before.model.p, before.model.n), ge_sv_cstr(prod))) {
        ge_ds_cat(&m, "le récepteur est un ");
        cat_s(&m, before.model);
        ge_ds_cat(&m, " et le paquet est fait pour ");
        ge_ds_cat(&m, prod);
        ge_ds_cat(&m, " : rien n'a été envoyé");
        goto done;
    }
    uint64_t bb;
    if (o->has_build && st_fwu_version_build(&before, &bb) && bb == o->expect_build) {
        st_ds_printf(&m, "build %llu déjà installé : rien n'a été envoyé", (unsigned long long)o->expect_build);
        goto done;
    }
    /* 2. Chargeur. */
    int64_t t0 = st_fw_mono_ns();
    r->command_started = true;
    rc = enter_bootloader(l, o->menu_ms, err);
    if (rc < 0) goto fail;
    if (rc == 0) {
        ge_ds_cat(&m, "menu du chargeur non atteint après RESET : le récepteur redémarre en mode normal, rien n'a été "
                      "envoyé");
        goto done;
    }
    r->has_menu = true;
    r->menu_ms = mj_elapsed_ms(t0);
    static const char TWO[] = "\r\n2\r\n";
    rc = mj_write(l, TWO, sizeof TWO - 1, err);
    if (rc) goto fail;
    rc = wait_text(l, "download to", 10000, err);
    if (rc < 0) goto fail;
    if (rc == 0) {
        ge_ds_cat(&m, "mode de téléchargement non entré (« download to » absent)");
        rc = leave_bootloader(l, err);
        if (rc) goto fail;
        goto done;
    }
    uint8_t got;
    static const uint8_t W_NAK[] = {NAK}, W_ANS[] = {ACK, NAK, CAN};
    rc = wait_byte(l, W_NAK, 1, 10000, &got, err);
    if (rc < 0) goto fail;
    if (rc == 0) {
        ge_ds_cat(&m, "le chargeur n'est pas prêt (pas de 0x15)");
        rc = leave_bootloader(l, err);
        if (rc) goto fail;
        goto done;
    }
    rc = l->sleep(l, 50);
    if (rc) goto fail;
    /* 3. Paquets. */
    t0 = st_fw_mono_ns();
    uint8_t seq = 1;
    for (uint64_t at = 0; at < pkg->size; at += PKT_DATA) {
        size_t k = pkg->size - at < PKT_DATA ? (size_t)(pkg->size - at) : PKT_DATA;
        size_t pn;
        uint8_t *p = st_fwu_packet(seq, pkg->bytes + at, k, &pn);
        if (!p) {
            ge_ds_cat(err, "memory allocation failed");
            rc = ST_LK_ERR;
            goto fail;
        }
        unsigned naks = 0, timeouts = 0;
        int verdict = 0; /* 0 suivant, 1 abandon */
        for (;;) {
            rc = mj_write(l, p, pn, err);
            if (rc) break;
            rc = wait_byte(l, W_ANS, 3, o->ack_ms, &got, err);
            if (rc < 0) break;
            if (rc == 1 && got == ACK) break;
            if (rc == 1 && got == CAN) {
                st_ds_printf(&m, "transfert annulé par le récepteur au paquet %u", r->packets + 1);
                verdict = 1;
                break;
            }
            if (rc == 1) {
                naks++;
                r->resent++;
                if (naks > 3) {
                    st_ds_printf(&m, "paquet %u refusé trois fois", r->packets + 1);
                    verdict = 1;
                    break;
                }
            } else {
                timeouts++;
                r->resent++;
                if (timeouts > 1) {
                    st_ds_printf(&m, "pas d'ACK du récepteur au paquet %u", r->packets + 1);
                    verdict = 1;
                    break;
                }
            }
        }
        free(p);
        if (rc < 0) goto fail;
        if (verdict) {
            rc = abort_send(l, o, r, t0, err);
            if (rc) goto fail;
            goto done;
        }
        r->packets++;
        r->bytes_sent += k;
        seq = (uint8_t)(seq + 1);
    }
    static const uint8_t E[] = {EOT};
    rc = mj_write(l, E, 1, err);
    if (rc) goto fail;
    r->send_ms = mj_elapsed_ms(t0);
    /* 4. Vérification et écriture par le récepteur. */
    verify_ctx vc = {0};
    rc = mj_read_until(l, o->verify_ms, verify_done, &vc, err);
    if (rc < 0) goto fail;
    r->verified = rc == 1 && vc.res == 1;
    if (!r->verified) ge_ds_cat(&m, "le récepteur n'a pas confirmé l'écriture (« backup succeed » absent)");
    /* 5. Sortie du chargeur et redémarrage. */
    rc = wait_text(l, ST_FWU_MENU_PROMPT, 10000, err);
    if (rc < 0) goto fail;
    rc = leave_bootloader(l, err);
    if (rc) goto fail;
    rc = version_after_restart(l, o, &r->after, err);
    if (rc < 0) goto fail;
    r->has_after = rc == 1;
    if (!r->has_after) {
        if (m.len == 0)
            st_ds_printf(&m, "paquet envoyé et confirmé, mais le récepteur ne répond pas à VERSIONA dans les %llu s",
                         (unsigned long long)(o->restart_ms / 1000));
        goto done;
    }
    if (!r->verified) goto done;
    bool changed = !version_eq(&r->after.firmware, &before.firmware);
    uint64_t ab;
    bool ok = o->has_build ? (st_fwu_version_build(&r->after, &ab) && ab == o->expect_build) : changed;
    r->ok = ok;
    m.len = 0;
    if (m.s) m.s[0] = 0;
    if (ok) {
        ge_ds_cat(&m, "firmware ");
        cat_s(&m, before.firmware);
        ge_ds_cat(&m, " → ");
        cat_s(&m, r->after.firmware);
        ge_ds_cat(&m, " ; relire la configuration du récepteur");
    } else {
        ge_ds_cat(&m, "version relue ");
        cat_s(&m, r->after.firmware);
        ge_ds_cat(&m, " (avant : ");
        cat_s(&m, before.firmware);
        ge_ds_ch(&m, ')');
        if (o->has_build) st_ds_printf(&m, ", build attendu %llu", (unsigned long long)o->expect_build);
        ge_ds_cat(&m, " : le récepteur n'a pas installé le paquet");
    }
done:
    st_fwu_version_free(&before);
    bool started = r->command_started;
    uint64_t confirmed = r->bytes_sent;
    if (m.oom || !r->file || !r->product || !s_dup(&r->message, m.s ? m.s : "", m.len)) {
        ge_ds_free(&m);
        ge_ds_cat(err, "memory allocation failed");
        st_fwu_report_free(r);
        r->command_started = started;
        r->bytes_sent = confirmed;
        return ST_LK_ERR;
    }
    ge_ds_free(&m);
    return 0;
fail:
    st_fwu_version_free(&before);
    ge_ds_free(&m);
    started = r->command_started;
    confirmed = r->bytes_sent;
    st_fwu_report_free(r);
    r->command_started = started;
    r->bytes_sent = confirmed;
    return rc;
}

/* ==== Dans un fil ============================================================================ */
struct st_fwu_job {
    st_rxlink link;
    int cancel[2], ready[2];
    pthread_t th;
    struct event *ev;
    const st_pkg *pkg;
    const st_fwu_options *o;
    st_fwu_done done;
    void *ctx;
    int rc;
    st_fwu_report r;
    ge_ds err;
};

static void *job_main(void *p)
{
    st_fwu_job *j = p;
    j->rc = st_fwu_upgrade(&j->link, j->pkg, j->o, &j->r, &j->err);
    char c = 'x';
    ssize_t w;
    do w = write(j->ready[1], &c, 1);
    while (w < 0 && errno == EINTR);
    return nullptr;
}

static void job_close(st_fwu_job *j)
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
    st_fwu_job *j = p;
    pthread_join(j->th, nullptr);
    j->done(j->ctx, j->rc, j->rc == 0 ? &j->r : nullptr, j->err.s ? j->err.s : "");
    st_fwu_report_free(&j->r);
    ge_ds_free(&j->err);
    job_close(j);
}

st_fwu_job *st_fwu_upgrade_start(struct event_base *base, int fd, const st_pkg *pkg, const st_fwu_options *o,
                                 st_fwu_done done, void *ctx)
{
    st_fwu_job *j = calloc(1, sizeof *j);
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
    j->pkg = pkg;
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

void st_fwu_job_cancel(st_fwu_job *j)
{
    char c = 'x';
    ssize_t w;
    do w = write(j->cancel[1], &c, 1);
    while (w < 0 && errno == EINTR);
}
