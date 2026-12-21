/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/ubxcfg.rs (voir st_ubxcfg.h). */
#include "station/st_ubxcfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../engine/src/ge_json.h"
#include "station/st_json.h"
#include "st_util.h"

static void fletcher(const uint8_t *b, size_t n, uint8_t *a, uint8_t *c)
{
    uint8_t x = 0, y = 0;
    for (size_t k = 0; k < n; k++) {
        x = (uint8_t)(x + b[k]);
        y = (uint8_t)(y + x);
    }
    *a = x;
    *c = y;
}

uint8_t *st_ubx_frame(uint8_t cls, uint8_t id, const uint8_t *p, size_t n, size_t *out_n)
{
    uint8_t *f = malloc(n + 8);
    if (!f) return nullptr;
    f[0] = 0xB5;
    f[1] = 0x62;
    f[2] = cls;
    f[3] = id;
    f[4] = (uint8_t)(n & 0xFF); /* (len as u16) : repli */
    f[5] = (uint8_t)((n >> 8) & 0xFF);
    if (n) memcpy(f + 6, p, n);
    fletcher(f + 2, n + 4, &f[6 + n], &f[7 + n]);
    *out_n = n + 8;
    return f;
}

size_t st_ubx_key_size(uint32_t key)
{
    switch ((key >> 28) & 7) {
    case 1:
    case 2: return 1;
    case 3: return 2;
    case 4: return 4;
    case 5: return 8;
    default: return 0;
    }
}

static int64_t value_of(const uint8_t *raw, size_t n)
{
    uint64_t v = 0;
    for (size_t k = 0; k < n; k++) v |= (uint64_t)raw[k] << (8 * k);
    unsigned sh = 64 - 8 * (unsigned)n;
    if (sh == 64) return 0;
    return (int64_t)(v << sh) >> sh;
}

void st_ubx_key_name(ge_ds *d, uint32_t key)
{
    static const struct {
        uint32_t k;
        const char *n;
    } FIX[] = {
        {0x30210001, "CFG-RATE-MEAS (ms)"},          {0x20030001, "CFG-TMODE-MODE"},
        {0x20030002, "CFG-TMODE-POS_TYPE"},          {0x40030003, "CFG-TMODE-ECEF_X (cm)"},
        {0x40030004, "CFG-TMODE-ECEF_Y (cm)"},       {0x40030005, "CFG-TMODE-ECEF_Z (cm)"},
        {0x20030006, "CFG-TMODE-ECEF_X_HP (0,1 mm)"}, {0x20030007, "CFG-TMODE-ECEF_Y_HP (0,1 mm)"},
        {0x20030008, "CFG-TMODE-ECEF_Z_HP (0,1 mm)"}, {0x40030010, "CFG-TMODE-SVIN_MIN_DUR (s)"},
        {0x40030011, "CFG-TMODE-SVIN_ACC_LIMIT (0,1 mm)"}, {0x20110021, "CFG-NAVSPG-DYNMODEL (2 : stationnaire)"},
        {0x10740001, "CFG-UART1OUTPROT-UBX"},        {0x10760001, "CFG-UART2OUTPROT-UBX"},
        {0x10780001, "CFG-USBOUTPROT-UBX"},          {0x40520001, "CFG-UART1-BAUDRATE (bauds)"},
        {0x40530001, "CFG-UART2-BAUDRATE (bauds)"},
    };
    for (size_t k = 0; k < sizeof FIX / sizeof FIX[0]; k++)
        if (FIX[k].k == key) {
            ge_ds_cat(d, FIX[k].n);
            return;
        }
    static const struct {
        uint32_t u;
        const char *n;
    } UBX[] = {{0x209102A5, "UBX_RXM_RAWX"}, {0x20910232, "UBX_RXM_SFRBX"}, {0x20910007, "UBX_NAV_PVT"},
               {0x2091035A, "UBX_MON_RF"}},
      RTCM[] = {{0x209102BE, "1005"}, {0x2091035F, "1074"}, {0x209102CD, "1077"}, {0x20910364, "1084"},
                {0x209102D2, "1087"}, {0x20910369, "1094"}, {0x20910319, "1097"}, {0x2091036E, "1124"},
                {0x209102D7, "1127"}, {0x20910304, "1230"}};
    static const char *const PORTS[4] = {"UART1", "UART2", "USB", "SPI"};
    for (int pass = 0; pass < 2; pass++) {
        size_t nn = pass ? sizeof RTCM / sizeof RTCM[0] : sizeof UBX / sizeof UBX[0];
        for (size_t k = 0; k < nn; k++) {
            uint32_t u = pass ? RTCM[k].u : UBX[k].u;
            uint32_t delta = key - u;
            const char *port = delta < 4 ? PORTS[delta] : delta == UINT32_MAX ? "I2C" : nullptr;
            if (!port) continue;
            if (pass)
                st_ds_printf(d, "CFG-MSGOUT-RTCM_3X_TYPE%s_%s (époques)", RTCM[k].n, port);
            else
                st_ds_printf(d, "CFG-MSGOUT-%s_%s (époques)", UBX[k].n, port);
            return;
        }
    }
    st_ds_printf(d, "0x%08x", key);
}

/* `items` : 0 ou -1 (err). */
static int items(const uint8_t *p, size_t n, st_ubx_kv **out, size_t *nout, ge_ds *err)
{
    st_ubx_kv *v = malloc((n / 5 + 1) * sizeof *v);
    if (!v) return -1;
    size_t k = 0;
    while (n) {
        if (n < 4) {
            if (err) ge_ds_cat(err, "clé tronquée");
            free(v);
            return -1;
        }
        uint32_t key = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        size_t s = st_ubx_key_size(key);
        if (s == 0 || n < 4 + s) {
            if (err) st_ds_printf(err, "clé 0x%08x : taille invalide", key);
            free(v);
            return -1;
        }
        v[k++] = (st_ubx_kv){key, value_of(p + 4, s)};
        p += 4 + s;
        n -= 4 + s;
    }
    *out = v;
    *nout = k;
    return 0;
}

static int payload(const uint8_t *f, size_t n, uint8_t cls, uint8_t id, const uint8_t **p, size_t *pn, ge_ds *err)
{
    if (n < 8 || f[0] != 0xB5 || f[1] != 0x62) {
        ge_ds_cat(err, "trame UBX attendue");
        return -1;
    }
    size_t len = (size_t)f[4] | (size_t)f[5] << 8;
    if (n != len + 8) {
        ge_ds_cat(err, "longueur UBX incohérente");
        return -1;
    }
    uint8_t a, b;
    fletcher(f + 2, len + 4, &a, &b);
    if (a != f[6 + len] || b != f[7 + len]) {
        ge_ds_cat(err, "somme de contrôle UBX fausse");
        return -1;
    }
    if (f[2] != cls || f[3] != id) {
        st_ds_printf(err, "trame UBX %02X %02X inattendue", f[2], f[3]);
        return -1;
    }
    *p = f + 6;
    *pn = len;
    return 0;
}

int st_ubx_valset_items(const uint8_t *f, size_t n, st_ubx_kv **out, size_t *nout, ge_ds *err)
{
    const uint8_t *p;
    size_t pn;
    if (payload(f, n, 0x06, 0x8A, &p, &pn, err)) return -1;
    if (pn < 4 || p[0] != 0) {
        ge_ds_cat(err, "VALSET : version 0 attendue");
        return -1;
    }
    return items(p + 4, pn - 4, out, nout, err);
}

uint8_t *st_ubx_valget_request(const uint32_t *keys, size_t nk, uint8_t layer, size_t *out_n)
{
    uint8_t *p = malloc(4 + 4 * nk);
    if (!p) return nullptr;
    p[0] = 0;
    p[1] = layer;
    p[2] = p[3] = 0;
    for (size_t k = 0; k < nk; k++)
        for (int b = 0; b < 4; b++) p[4 + 4 * k + (size_t)b] = (uint8_t)(keys[k] >> (8 * b));
    uint8_t *f = st_ubx_frame(0x06, 0x8B, p, 4 + 4 * nk, out_n);
    free(p);
    return f;
}

st_seen st_ubx_find_valget_reply(const uint8_t *rx, size_t n, st_ubx_kv **out, size_t *nout)
{
    for (size_t i = 0; i + 8 <= n; i++) {
        if (rx[i] != 0xB5 || rx[i + 1] != 0x62) continue;
        size_t len = (size_t)rx[i + 4] | (size_t)rx[i + 5] << 8;
        if (i + 8 + len > n) continue;
        const uint8_t *f = rx + i;
        uint8_t a, b;
        fletcher(f + 2, len + 4, &a, &b);
        if (a != f[6 + len] || b != f[7 + len]) continue;
        if (f[2] == 0x06 && f[3] == 0x8B && len >= 4 && f[6] == 1)
            return items(f + 10, len - 4, out, nout, nullptr) == 0 ? ST_SEEN_VALUES : ST_SEEN_NONE;
        if (f[2] == 0x05 && f[3] == 0x00 && len == 2 && f[6] == 0x06 && f[7] == 0x8B) return ST_SEEN_NAK;
    }
    return ST_SEEN_NONE;
}

bool st_ubx_valset_frames(const st_ubx_kv *it, size_t n, bool persist, uint8_t ***frames, size_t **lens, size_t *nf)
{
    size_t m = (n + 63) / 64;
    *frames = calloc(m + 1, sizeof **frames);
    *lens = calloc(m + 1, sizeof **lens);
    *nf = 0;
    if (!*frames || !*lens) return false;
    for (size_t c = 0; c < m; c++) {
        size_t a = c * 64, e = a + 64 < n ? a + 64 : n;
        uint8_t *p = malloc(4 + (e - a) * 12);
        if (!p) return false;
        size_t pn = 4;
        p[0] = 0;
        p[1] = persist ? 0x07 : 0x01;
        p[2] = p[3] = 0;
        for (size_t k = a; k < e; k++) {
            for (int b = 0; b < 4; b++) p[pn++] = (uint8_t)(it[k].key >> (8 * b));
            size_t s = st_ubx_key_size(it[k].key);
            for (size_t b = 0; b < s; b++) p[pn++] = (uint8_t)((uint64_t)it[k].value >> (8 * b));
        }
        (*frames)[c] = st_ubx_frame(0x06, 0x8A, p, pn, &(*lens)[c]);
        free(p);
        if (!(*frames)[c]) return false;
        (*nf)++;
    }
    return true;
}

/* ---- diff -------------------------------------------------------------------------------- */
void st_ubx_diff_free(st_ubx_diff *d)
{
    for (size_t k = 0; k < d->n_lines; k++) free(d->lines[k].name);
    free(d->lines);
    free(d->unknown);
    memset(d, 0, sizeof *d);
}

static st_seen read_chunk(const uint32_t *keys, size_t nk, st_ubx_exchange x, void *ctx, st_ubx_kv **out, size_t *nout)
{
    size_t rn;
    uint8_t *req = st_ubx_valget_request(keys, nk, 0, &rn);
    if (!req) return ST_SEEN_NONE;
    size_t n = 0;
    uint8_t *rx = x(ctx, req, rn, &n);
    free(req);
    st_seen s = rx ? st_ubx_find_valget_reply(rx, n, out, nout) : ST_SEEN_NONE;
    free(rx);
    return s;
}

typedef struct {
    st_ubx_kv *v;
    size_t n, cap;
} kvmap; /* BTreeMap<u32, i64> */

static void kv_put(kvmap *m, uint32_t k, int64_t v)
{
    for (size_t i = 0; i < m->n; i++)
        if (m->v[i].key == k) {
            m->v[i].value = v;
            return;
        }
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 16;
        st_ubx_kv *nv = realloc(m->v, m->cap * sizeof *nv);
        if (!nv) return;
        m->v = nv;
    }
    m->v[m->n++] = (st_ubx_kv){k, v};
}

int st_ubx_diff_run(const uint8_t *const *frames, const size_t *lens, size_t nf, st_ubx_exchange x, void *ctx,
                    st_ubx_diff *out, ge_ds *err)
{
    memset(out, 0, sizeof *out);
    st_ubx_kv *wanted = nullptr;
    size_t nw = 0;
    for (size_t f = 0; f < nf; f++) {
        st_ubx_kv *it;
        size_t ni;
        if (st_ubx_valset_items(frames[f], lens[f], &it, &ni, err)) {
            free(wanted);
            return -1;
        }
        st_ubx_kv *nv = realloc(wanted, (nw + ni + 1) * sizeof *nv);
        if (!nv) {
            free(it);
            free(wanted);
            return -1;
        }
        wanted = nv;
        if (ni) memcpy(wanted + nw, it, ni * sizeof *it);
        nw += ni;
        free(it);
    }
    kvmap cur = {0};
    uint32_t *keys = malloc((nw + 1) * sizeof *keys);
    out->unknown = malloc((nw + 1) * sizeof *out->unknown);
    if (!keys || !out->unknown) {
        free(keys);
        free(wanted);
        return -1;
    }
    for (size_t k = 0; k < nw; k++) keys[k] = wanted[k].key;
    int r = 0;
    for (size_t a = 0; a < nw && !r; a += 64) {
        size_t m = nw - a < 64 ? nw - a : 64;
        st_ubx_kv *v;
        size_t nv;
        st_seen s = read_chunk(keys + a, m, x, ctx, &v, &nv);
        if (s == ST_SEEN_VALUES) {
            for (size_t i = 0; i < nv; i++) kv_put(&cur, v[i].key, v[i].value);
            free(v);
        } else if (s == ST_SEEN_NAK) {
            for (size_t k = a; k < a + m; k++) {
                if (read_chunk(keys + k, 1, x, ctx, &v, &nv) == ST_SEEN_VALUES) {
                    for (size_t i = 0; i < nv; i++) kv_put(&cur, v[i].key, v[i].value);
                    free(v);
                } else {
                    out->unknown[out->n_unknown++] = keys[k];
                }
            }
        } else {
            ge_ds_cat(err, "le récepteur ne répond pas à UBX-CFG-VALGET");
            r = -1;
        }
    }
    free(keys);
    if (!r) {
        out->lines = calloc(nw + 1, sizeof *out->lines);
        for (size_t k = 0; out->lines && k < nw; k++) {
            st_ubx_line *l = &out->lines[k];
            l->key = wanted[k].key;
            ge_ds nm = {0};
            ge_ds_catn(&nm, "", 0);
            st_ubx_key_name(&nm, l->key);
            l->name = st_ds_take(&nm);
            for (size_t i = 0; i < cur.n; i++)
                if (cur.v[i].key == l->key) {
                    l->has_current = true;
                    l->current = cur.v[i].value;
                }
            l->wanted = wanted[k].value;
            l->changes = !(l->has_current && l->current == l->wanted);
            out->changed += l->changes;
            out->n_lines++;
        }
    }
    free(cur.v);
    free(wanted);
    if (r) st_ubx_diff_free(out);
    return r;
}

static void pad(ge_ds *d, const char *s, size_t w, bool right)
{
    ge_ds_pad(d, ge_sv_cstr(s), w, right, SIZE_MAX);
}

void st_ubx_render(ge_ds *d, const st_ubx_diff *df)
{
    for (size_t k = 0; k < df->n_lines; k++) {
        const st_ubx_line *l = &df->lines[k];
        char cur[32];
        if (l->has_current)
            snprintf(cur, sizeof cur, "%lld", (long long)l->current);
        ge_ds_cat(d, "  ");
        ge_ds_cat(d, l->changes ? "≠" : "=");
        ge_ds_ch(d, ' ');
        pad(d, l->name, 42, false);
        ge_ds_ch(d, ' ');
        pad(d, l->has_current ? cur : "(inconnue du récepteur)", 12, true);
        st_ds_printf(d, " → %lld\n", (long long)l->wanted);
    }
    st_ds_printf(d, "  %zu clé(s) sur %zu changent", df->changed, df->n_lines);
    if (df->n_unknown) st_ds_printf(d, " ; %zu clé(s) inconnue(s) du récepteur", df->n_unknown);
    ge_ds_ch(d, '\n');
}

void st_ubx_diff_json(ge_ds *d, const st_ubx_diff *df)
{
    ge_ds_cat(d, "{\"lines\":[");
    for (size_t k = 0; k < df->n_lines; k++) {
        const st_ubx_line *l = &df->lines[k];
        if (k) ge_ds_ch(d, ',');
        st_ds_printf(d, "{\"key\":%u,\"name\":", l->key);
        ge_json_str(d, l->name, strlen(l->name));
        ge_ds_cat(d, ",\"current\":");
        if (l->has_current)
            st_ds_printf(d, "%lld", (long long)l->current);
        else
            ge_ds_cat(d, "null");
        st_ds_printf(d, ",\"wanted\":%lld,\"changes\":%s}", (long long)l->wanted, l->changes ? "true" : "false");
    }
    ge_ds_cat(d, "],\"unknown\":[");
    for (size_t k = 0; k < df->n_unknown; k++) st_ds_printf(d, "%s%u", k ? "," : "", df->unknown[k]);
    st_ds_printf(d, "],\"changed\":%zu}", df->changed);
}

/* ---- Backup ------------------------------------------------------------------------------ */
void st_ubx_backup_free(st_ubx_backup *b)
{
    free(b->kind);
    free(b->at_utc);
    free(b->device);
    for (size_t k = 0; b->names && b->names[k]; k++) free(b->names[k]); /* tableau terminé par nullptr */
    free(b->names);
    free(b->values);
    memset(b, 0, sizeof *b);
}

bool st_ubx_backup_from_diff(const st_ubx_diff *d, const char *device, const char *at_utc, st_ubx_backup *out)
{
    memset(out, 0, sizeof *out);
    out->kind = st_strdup("ublox_config_backup");
    out->at_utc = st_strdup(at_utc);
    out->device = st_strdup(device);
    out->values = malloc((d->n_lines + 1) * sizeof *out->values);
    out->names = calloc(d->n_lines + 1, sizeof *out->names);
    if (!out->kind || !out->at_utc || !out->device || !out->values || !out->names) {
        st_ubx_backup_free(out);
        return false;
    }
    for (size_t k = 0; k < d->n_lines; k++) {
        if (!d->lines[k].has_current) continue;
        out->values[out->n] = (st_ubx_kv){d->lines[k].key, d->lines[k].current};
        out->names[out->n++] = st_strdup(d->lines[k].name);
    }
    return true;
}

void st_ubx_backup_json(ge_ds *d, const st_ubx_backup *b)
{
    ge_ds_cat(d, "{\n  \"kind\": ");
    ge_json_str(d, b->kind, strlen(b->kind));
    ge_ds_cat(d, ",\n  \"at_utc\": ");
    ge_json_str(d, b->at_utc, strlen(b->at_utc));
    ge_ds_cat(d, ",\n  \"device\": ");
    ge_json_str(d, b->device, strlen(b->device));
    ge_ds_cat(d, ",\n  \"values\": [");
    for (size_t k = 0; k < b->n; k++) {
        st_ds_printf(d, "%s\n    {\n      \"key\": %u,\n      \"name\": ", k ? "," : "", b->values[k].key);
        ge_json_str(d, b->names[k], strlen(b->names[k]));
        st_ds_printf(d, ",\n      \"value\": %lld\n    }", (long long)b->values[k].value);
    }
    ge_ds_cat(d, b->n ? "\n  ]\n}" : "]\n}");
}

/* Champ d'une structure serde : objet (sans doublon de champ connu) ou séquence. */
static const sj *field(const sj *o, const char *name, size_t idx)
{
    if (o->kind == SJ_OBJ) return sj_get(o, name);
    return sj_at(o, idx);
}

static bool shape_ok(const sj *o, const char *const *names, size_t nn)
{
    if (o->kind == SJ_OBJ) {
        for (size_t k = 0; k < nn; k++)
            if (sj_count_key(o, names[k]) != 1) return false;
        return true;
    }
    return o->kind == SJ_ARR && o->a.n == nn;
}

static bool str_of(const sj *v, char **out)
{
    const char *p;
    size_t n;
    if (!sj_as_str(v, &p, &n)) return false;
    *out = st_strndup(p, n);
    return *out != nullptr;
}

int st_ubx_backup_load(const char *text, size_t n, const char *path, st_ubx_backup *out, ge_ds *err)
{
    memset(out, 0, sizeof *out);
    static const char *const BF[4] = {"kind", "at_utc", "device", "values"};
    static const char *const VF[3] = {"key", "name", "value"};
    sj *v = sj_parse_multi(text, n);
    bool ok = v && shape_ok(v, BF, 4) && str_of(field(v, "kind", 0), &out->kind) &&
              str_of(field(v, "at_utc", 1), &out->at_utc) && str_of(field(v, "device", 2), &out->device);
    const sj *vals = ok ? field(v, "values", 3) : nullptr;
    ok = ok && vals && vals->kind == SJ_ARR;
    if (ok) {
        out->values = malloc((vals->a.n + 1) * sizeof *out->values);
        out->names = calloc(vals->a.n + 1, sizeof *out->names);
        ok = out->values && out->names;
        for (size_t k = 0; ok && k < vals->a.n; k++) {
            const sj *e = vals->a.v[k];
            uint64_t key;
            int64_t val;
            const sj *kv = field(e, "key", 0), *vv = field(e, "value", 2);
            ok = (e->kind == SJ_OBJ || e->kind == SJ_ARR) && shape_ok(e, VF, 3) && kv && kv->kind == SJ_U64 &&
                 sj_as_u64(kv, &key) && key <= UINT32_MAX && str_of(field(e, "name", 1), &out->names[k]) && vv &&
                 (vv->kind == SJ_U64 || vv->kind == SJ_I64) && sj_as_i64(vv, &val);
            if (ok) {
                out->values[k] = (st_ubx_kv){(uint32_t)key, val};
                out->n++;
            }
        }
    }
    sj_free(v);
    if (!ok) {
        st_ubx_backup_free(out);
        ge_ds_cat(err, "serde");
        return -2;
    }
    int r = 0;
    if (strcmp(out->kind, "ublox_config_backup") != 0) {
        st_ds_printf(err, "%s : sauvegarde de configuration u-blox attendue", path);
        r = -1;
    } else if (out->n == 0) {
        st_ds_printf(err, "%s : sauvegarde vide", path);
        r = -1;
    } else {
        for (size_t k = 0; k < out->n; k++)
            if (!st_ubx_key_size(out->values[k].key)) {
                st_ds_printf(err, "%s : clé 0x%08x invalide", path, out->values[k].key);
                r = -1;
                break;
            }
    }
    if (r) st_ubx_backup_free(out);
    return r;
}

/* ---- Doublure ---------------------------------------------------------------------------- */
void st_ubx_sim_free(st_ubx_sim *s)
{
    free(s->values);
    free(s->unknown);
    free(s->rx);
    memset(s, 0, sizeof *s);
}

static int cmp_kv(const void *a, const void *b)
{
    uint32_t x = ((const st_ubx_kv *)a)->key, y = ((const st_ubx_kv *)b)->key;
    return x < y ? -1 : x > y;
}

bool st_ubx_sim_set(st_ubx_sim *s, uint32_t key, int64_t v)
{
    for (size_t k = 0; k < s->n; k++)
        if (s->values[k].key == key) {
            s->values[k].value = v;
            return true;
        }
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        st_ubx_kv *nv = realloc(s->values, s->cap * sizeof *nv);
        if (!nv) return false;
        s->values = nv;
    }
    s->values[s->n++] = (st_ubx_kv){key, v};
    qsort(s->values, s->n, sizeof *s->values, cmp_kv);
    return true;
}

static int64_t sim_get(const st_ubx_sim *s, uint32_t key)
{
    for (size_t k = 0; k < s->n; k++)
        if (s->values[k].key == key) return s->values[k].value;
    return 0;
}

static bool is_unknown(const st_ubx_sim *s, uint32_t k)
{
    for (size_t i = 0; i < s->n_unknown; i++)
        if (s->unknown[i] == k) return true;
    return false;
}

static void out_frame(ge_ds *o, uint8_t cls, uint8_t id, const uint8_t *p, size_t n)
{
    size_t fn;
    uint8_t *f = st_ubx_frame(cls, id, p, n, &fn);
    if (!f) {
        o->oom = true;
        return;
    }
    ge_ds_catn(o, (const char *)f, fn);
    free(f);
}

uint8_t *st_ubx_sim_handle(st_ubx_sim *s, const uint8_t *in, size_t n, size_t *out_n)
{
    ge_ds o = {0};
    ge_ds_catn(&o, "", 0);
    if (s->rx_n + n > s->rx_cap) {
        size_t nc = (s->rx_n + n) * 2 + 16;
        uint8_t *nr = realloc(s->rx, nc);
        if (!nr) return nullptr;
        s->rx = nr;
        s->rx_cap = nc;
    }
    if (n) memcpy(s->rx + s->rx_n, in, n);
    s->rx_n += n;
    for (;;) {
        size_t start = SIZE_MAX;
        for (size_t i = 0; i + 1 < s->rx_n; i++)
            if (s->rx[i] == 0xB5 && s->rx[i + 1] == 0x62) {
                start = i;
                break;
            }
        if (start == SIZE_MAX) {
            s->rx_n = 0;
            break;
        }
        memmove(s->rx, s->rx + start, s->rx_n - start);
        s->rx_n -= start;
        if (s->rx_n < 8) break;
        size_t len = (size_t)s->rx[4] | (size_t)s->rx[5] << 8;
        if (s->rx_n < 8 + len) break;
        uint8_t *f = malloc(8 + len);
        if (!f) break;
        memcpy(f, s->rx, 8 + len);
        memmove(s->rx, s->rx + 8 + len, s->rx_n - 8 - len);
        s->rx_n -= 8 + len;
        uint8_t a, b;
        fletcher(f + 2, len + 4, &a, &b);
        if (a == f[6 + len] && b == f[7 + len]) {
            const uint8_t *p = f + 6;
            if (f[2] == 0x06 && f[3] == 0x8B && len >= 4) {
                size_t nk = (len - 4) / 4;
                bool unk = false;
                for (size_t k = 0; k < nk; k++) {
                    const uint8_t *q = p + 4 + 4 * k;
                    unk |= is_unknown(s, (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24);
                }
                if (unk) {
                    const uint8_t nak[2] = {0x06, 0x8B};
                    out_frame(&o, 0x05, 0x00, nak, 2);
                } else {
                    uint8_t *r = malloc(4 + nk * 12);
                    size_t rn = 4;
                    if (r) {
                        r[0] = 1;
                        r[1] = p[1];
                        r[2] = r[3] = 0;
                        for (size_t k = 0; k < nk; k++) {
                            const uint8_t *q = p + 4 + 4 * k;
                            uint32_t key = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24;
                            int64_t v = sim_get(s, key);
                            memcpy(r + rn, q, 4);
                            rn += 4;
                            for (size_t z = 0; z < st_ubx_key_size(key); z++) r[rn++] = (uint8_t)((uint64_t)v >> (8 * z));
                        }
                        out_frame(&o, 0x06, 0x8B, r, rn);
                        free(r);
                    }
                }
            } else if (f[2] == 0x06 && f[3] == 0x8A && len >= 4) {
                st_ubx_kv *kv = nullptr;
                size_t nkv = 0;
                bool ok = items(p + 4, len - 4, &kv, &nkv, nullptr) == 0;
                for (size_t k = 0; ok && k < nkv; k++) ok = !is_unknown(s, kv[k].key);
                const uint8_t ack[2] = {0x06, 0x8A};
                if (ok) {
                    for (size_t k = 0; k < nkv; k++) (void)st_ubx_sim_set(s, kv[k].key, kv[k].value);
                    out_frame(&o, 0x05, 0x01, ack, 2);
                } else {
                    out_frame(&o, 0x05, 0x00, ack, 2);
                }
                free(kv);
            }
        }
        free(f);
    }
    if (o.oom) {
        ge_ds_free(&o);
        return nullptr;
    }
    *out_n = o.len;
    return (uint8_t *)st_ds_take(&o);
}

static void rtcm_frame(ge_ds *o, uint16_t t)
{
    uint8_t f[8] = {0xD3, 0, 2, (uint8_t)(t >> 4), (uint8_t)((t & 0xF) << 4)};
    uint32_t crc = 0;
    for (int k = 0; k < 5; k++) {
        crc ^= (uint32_t)f[k] << 16;
        for (int z = 0; z < 8; z++) {
            crc <<= 1;
            if (crc & 0x1000000) crc ^= 0x1864CFB;
        }
    }
    f[5] = (uint8_t)(crc >> 16);
    f[6] = (uint8_t)(crc >> 8);
    f[7] = (uint8_t)crc;
    ge_ds_catn(o, (const char *)f, 8);
}

uint8_t *st_ubx_sim_tick(const st_ubx_sim *s, size_t *out_n)
{
    static const struct {
        uint32_t u;
        uint16_t t;
    } R[] = {{0x209102BE, 1005}, {0x2091035F, 1074}, {0x209102CD, 1077}, {0x20910364, 1084}, {0x209102D2, 1087},
             {0x20910369, 1094}, {0x20910319, 1097}, {0x2091036E, 1124}, {0x209102D7, 1127}, {0x20910304, 1230}};
    ge_ds o = {0};
    ge_ds_catn(&o, "", 0);
    for (size_t k = 0; k < sizeof R / sizeof R[0]; k++) {
        bool on = false;
        for (uint32_t z = 0; z < 5; z++) on |= sim_get(s, R[k].u + z) > 0;
        if (on) rtcm_frame(&o, R[k].t);
    }
    bool on1 = false, on2 = false, on3 = false;
    for (uint32_t z = 0; z < 3; z++) {
        on1 |= sim_get(s, 0x209102A5 + z) > 0;
        on2 |= sim_get(s, 0x20910232 + z) > 0;
        on3 |= sim_get(s, 0x20910007 + z) > 0;
    }
    uint8_t zero[92] = {0};
    if (on1) out_frame(&o, 0x02, 0x15, zero, 16);
    if (on2) out_frame(&o, 0x02, 0x13, zero, 8);
    if (on3) {
        uint8_t p[92] = {0};
        p[20] = 3;
        p[21] = 0x01;
        int32_t vals[4] = {10000000, 470000000, 150000, 100000};
        for (int k = 0; k < 4; k++)
            for (int b = 0; b < 4; b++) p[24 + 4 * k + b] = (uint8_t)((uint32_t)vals[k] >> (8 * b));
        out_frame(&o, 0x01, 0x07, p, 92);
    }
    *out_n = o.len;
    return (uint8_t *)st_ds_take(&o);
}
