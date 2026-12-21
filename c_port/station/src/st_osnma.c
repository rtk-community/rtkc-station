/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* OSNMA en lecture seule, fonction propre au C. Voir st_osnma.h (format supposé, non vérifié). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_osnma.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gnss_codec/gc_rs.h"
#include "../../station/src/st_util.h"

static atomic_bool g_on, g_alert, g_block;
static atomic_uint g_delay = ST_OSNMA_DELAY_DEFAULT_S;
void st_osnma_publish(const st_osnma_settings *s)
{
    atomic_store_explicit(&g_alert, s->alerte, memory_order_relaxed);
    atomic_store_explicit(&g_block, s->bloquer, memory_order_relaxed);
    atomic_store_explicit(&g_delay, s->delai_s, memory_order_relaxed);
    atomic_store_explicit(&g_on, s->actif, memory_order_relaxed);
}
void st_osnma_current(st_osnma_settings *out)
{
    out->actif = atomic_load_explicit(&g_on, memory_order_relaxed);
    out->alerte = atomic_load_explicit(&g_alert, memory_order_relaxed);
    out->bloquer = atomic_load_explicit(&g_block, memory_order_relaxed);
    out->delai_s = atomic_load_explicit(&g_delay, memory_order_relaxed);
}
bool st_osnma_enabled(void) { return atomic_load_explicit(&g_on, memory_order_relaxed); }

/* ---- Lecture du bloc ---------------------------------------------------------------------------- */
static uint16_t u2(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u4(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u8(const uint8_t *p) { return (uint64_t)u4(p) | (uint64_t)u4(p + 4) << 32; }

bool st_osnma_parse(const uint8_t *blk, size_t n, st_osnma_view *v)
{
    if (!blk || !v || n < 16 || blk[0] != '$' || blk[1] != '@') return false;
    if (ge_sbf_block_id(blk, n) != ST_OSNMA_SBF_ID) return false;
    size_t len = u2(blk + 6);
    if (len < 16 || len > n) return false;
    st_osnma_view t = *v;
    t.code = (uint8_t)(u2(blk + 8 + 6) & 7);
    t.has_time_delta = false;
    t.time_delta_s = 0.0f;
    t.has_auth = t.has_spoof = false;
    t.auth_mask = t.spoof_mask = 0;
    if (len >= 20) {
        uint32_t raw = u4(blk + 16);
        float f;
        memcpy(&f, &raw, 4);
        if (isfinite(f) && f > ST_OSNMA_DNU_F4 / 2.0f) {
            t.has_time_delta = true;
            t.time_delta_s = f;
        }
    }
    if (len >= 28) {
        t.has_auth = true;
        t.auth_mask = u8(blk + 20);
    }
    if (len >= 36) {
        t.has_spoof = true;
        t.spoof_mask = u8(blk + 28);
    }
    *v = t;
    return true;
}

/* ---- Prise sur le flux ---------------------------------------------------------------------------- */
bool st_osnma_tap_push(st_osnma_tap *t, const uint8_t *data, size_t n, int64_t now_ms)
{
    if (!t || (!data && n)) return false;
    if (ge_sbf_deframer_push(&t->d, data, n) != GC_OK) {
        t->oom = true;
        return false;
    }
    ge_bytes blk;
    int r;
    while ((r = ge_sbf_deframer_next(&t->d, &blk)) == GC_OK) {
        st_osnma_view nv = t->v;
        if (st_osnma_parse(blk.b, blk.n, &nv)) {
            if (!t->v.seen || t->v.code != nv.code) nv.code_since_ms = now_ms;
            nv.seen = true;
            nv.last_ms = now_ms;
            nv.blocks = t->v.blocks + 1;
            t->v = nv;
        }
        ge_bytes_free(&blk);
    }
    if (r != GC_NONE) {
        t->oom = true;
        return false;
    }
    return true;
}

void st_osnma_tap_free(st_osnma_tap *t)
{
    if (!t) return;
    ge_sbf_deframer_free(&t->d);
    *t = (st_osnma_tap){0};
}

/* ---- Présentation ------------------------------------------------------------------------------------ */
const char *st_osnma_state_name(const st_osnma_view *v, int64_t now_ms)
{
    if (!v->seen) return "non_disponible";
    if (now_ms - v->last_ms > ST_OSNMA_STALE_MS) return "perime";
    switch (v->code) {
    case ST_OSNMA_C_OFF: return "desactive";
    case ST_OSNMA_C_INIT: return "initialisation";
    case ST_OSNMA_C_TIME: return "attente_heure";
    case ST_OSNMA_C_ACTIVE: return "en_service";
    case ST_OSNMA_C_FAILED: return "echec";
    default: return "inconnu";
    }
}

st_osnma_alert st_osnma_alert_of(const st_osnma_view *v, const st_osnma_settings *s, int64_t now_ms)
{
    st_osnma_alert a = {false, nullptr};
    if (!s->alerte || !v->seen || now_ms - v->last_ms > ST_OSNMA_STALE_MS) return a;
    if (v->code == ST_OSNMA_C_FAILED) return (st_osnma_alert){true, "echec"};
    if (v->has_spoof && v->spoof_mask) return (st_osnma_alert){true, "usurpation"};
    if (v->code != ST_OSNMA_C_ACTIVE && v->code != ST_OSNMA_C_OFF && now_ms - v->code_since_ms >= (int64_t)s->delai_s * 1000)
        return (st_osnma_alert){true, "non_authentifie"};
    return a;
}

static sj *sats_json(uint64_t mask)
{
    sj *a = sj_arr();
    if (!a) return nullptr;
    for (unsigned i = 0; i < 64; i++) {
        if (!(mask >> i & 1)) continue;
        char b[8];
        snprintf(b, sizeof b, "E%02u", i + 1);
        if (!sj_push(a, sj_str(b))) {
            sj_free(a);
            return nullptr;
        }
    }
    return a;
}

sj *st_osnma_view_json(const st_osnma_view *v, const st_osnma_settings *s, int64_t now_ms)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    st_osnma_alert al = st_osnma_alert_of(v, s, now_ms);
    sj *a = sj_obj();
    bool ok = a && sj_set(a, "active", sj_bool(al.active)) && sj_set(a, "reason", al.reason ? sj_str(al.reason) : sj_null());
    if (ok) {
        ok = sj_set(o, "alert", a);
        a = nullptr;
    }
    sj_free(a);
    ok = ok && sj_set(o, "state", sj_str(st_osnma_state_name(v, now_ms)));
    ok = ok && sj_set(o, "code", v->seen ? sj_u64(v->code) : sj_null());
    ok = ok && sj_set(o, "age_s", v->seen ? sj_f64(floor((double)(now_ms - v->last_ms) / 100.0) / 10.0) : sj_null());
    ok = ok && sj_set(o, "since_s", v->seen ? sj_f64(floor((double)(now_ms - v->code_since_ms) / 1000.0)) : sj_null());
    ok = ok && sj_set(o, "authenticated_sats", v->seen && v->has_auth ? sats_json(v->auth_mask) : sj_null());
    ok = ok && sj_set(o, "spoofed_sats", v->seen && v->has_spoof ? sats_json(v->spoof_mask) : sj_null());
    ok = ok && sj_set(o, "time_delta_s", v->seen && v->has_time_delta ? sj_f64((double)v->time_delta_s) : sj_null());
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ---- Réglages ---------------------------------------------------------------------------------------- */
void st_osnma_settings_default(st_osnma_settings *s) { *s = (st_osnma_settings){false, false, ST_OSNMA_DELAY_DEFAULT_S, false}; }

bool st_osnma_settings_patch(st_osnma_settings *s, const sj *patch, ge_ds *err)
{
    if (!patch || patch->kind != SJ_OBJ) {
        ge_ds_cat(err, "réglages : un objet JSON est attendu");
        return false;
    }
    st_osnma_settings n = *s;
    for (size_t i = 0; i < patch->o.n; i++) {
        const sj_member *m = &patch->o.m[i];
        bool b;
        uint64_t u;
        if (!strcmp(m->k, "actif") || !strcmp(m->k, "alerte") || !strcmp(m->k, "bloquer")) {
            if (!sj_as_bool(m->v, &b)) {
                st_ds_printf(err, "réglage %s : vrai ou faux attendu", m->k);
                return false;
            }
            if (!strcmp(m->k, "actif")) n.actif = b;
            else if (!strcmp(m->k, "alerte")) n.alerte = b;
            else n.bloquer = b;
        } else if (!strcmp(m->k, "delai_s")) {
            if (!sj_as_u64(m->v, &u) || u < ST_OSNMA_DELAY_MIN_S || u > ST_OSNMA_DELAY_MAX_S) {
                st_ds_printf(err, "réglage delai_s : entier de %d à %d secondes attendu", ST_OSNMA_DELAY_MIN_S, ST_OSNMA_DELAY_MAX_S);
                return false;
            }
            n.delai_s = (uint32_t)u;
        } else {
            ge_ds_cat(err, "réglage inconnu : ");
            ge_ds_catn(err, m->k, m->kn > 64 ? 64 : m->kn);
            return false;
        }
    }
    *s = n;
    return true;
}

sj *st_osnma_settings_json(const st_osnma_settings *s)
{
    sj *o = sj_obj();
    if (!o || !sj_set(o, "actif", sj_bool(s->actif)) || !sj_set(o, "alerte", sj_bool(s->alerte)) || !sj_set(o, "bloquer", sj_bool(s->bloquer)) ||
        !sj_set(o, "delai_s", sj_u64(s->delai_s))) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* Fichier ordinaire entier (65 536 octets au plus), sans suivre de lien ; nullptr si absent
 * (*absent) ou refusé. */
static char *read_small(int d, const char *name, size_t *n, bool *absent)
{
    *absent = false;
    int fd = openat(d, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        *absent = errno == ENOENT;
        return nullptr;
    }
    char *b = malloc(65537);
    size_t got = 0;
    ssize_t k = 0;
    while (b && got < 65537 && (k = read(fd, b + got, 65537 - got)) != 0) {
        if (k < 0) {
            if (errno == EINTR) continue;
            break;
        }
        got += (size_t)k;
    }
    close(fd);
    if (!b || k < 0 || got > 65536) {
        free(b);
        return nullptr;
    }
    *n = got;
    return b;
}

bool st_osnma_settings_load(const char *dir, st_osnma_settings *s, ge_ds *err)
{
    st_osnma_settings_default(s);
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0) return true;
    size_t n = 0;
    bool absent;
    char *b = read_small(d, ST_OSNMA_FILE, &n, &absent);
    close(d);
    if (!b) {
        if (absent) return true;
        ge_ds_cat(err, ST_OSNMA_FILE " illisible (lien, trop gros ou droits)");
        return false;
    }
    sj *v = sj_parse(b, n);
    free(b);
    if (!v) {
        ge_ds_cat(err, ST_OSNMA_FILE " : JSON illisible");
        return false;
    }
    bool ok = st_osnma_settings_patch(s, v, err);
    sj_free(v);
    if (!ok) st_osnma_settings_default(s);
    return ok;
}

bool st_osnma_settings_save(const char *dir, const st_osnma_settings *s)
{
    sj *o = st_osnma_settings_json(s);
    if (!o) return false;
    ge_ds t = {0};
    sj_write_pretty(&t, o);
    ge_ds_ch(&t, '\n');
    sj_free(o);
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool ok = d >= 0 && t.s;
    if (ok) {
        const char *tmp = "." ST_OSNMA_FILE ".tmp";
        (void)unlinkat(d, tmp, 0);
        int fd = openat(d, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        size_t off = 0;
        ok = fd >= 0;
        while (ok && off < t.len) {
            ssize_t k = write(fd, t.s + off, t.len - off);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) ok = false;
            else off += (size_t)k;
        }
        ok = ok && fsync(fd) == 0;
        if (fd >= 0) ok = close(fd) == 0 && ok;
        ok = ok && renameat(d, tmp, d, ST_OSNMA_FILE) == 0;
        if (!ok) (void)unlinkat(d, tmp, 0);
    }
    if (d >= 0) close(d);
    ge_ds_free(&t);
    return ok;
}
