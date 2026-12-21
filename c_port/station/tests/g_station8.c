/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_files.rs, m_mode.rs,
 * m_ubx.rs. Les tirages de m_files.rs ne dépendent pas des fichiers créés (le Rust tire puis
 * agit) : aucun dossier n'est touché ici. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include "station/st_config.h"
#include "station/st_ubxcfg.h"

/* ---- m_files.rs -------------------------------------------------------------------------- */
static const char *const F_NOMS[14] = {"station.toml", "f",    "d",    "d/e",  "d/e/f", "secrets", "secrets/pw",
                                       "secrets/x",    "lien", "d/lien", "fifo", "dur",   "jour",    "jour/a"};

static void mise_en_place(sg_rng *g, sb_t *i)
{
    uint64_t n = sg_below(g, 8);
    sb_u(i, n);
    for (uint64_t k = 0; k < n; k++) {
        const char *r = SG_PICK(g, F_NOMS);
        switch (sg_below(g, 6)) {
        case 0: {
            static const uint32_t M[] = {0700, 0755, 0750};
            uint32_t mode = SG_PICK(g, M);
            sb_u(i, 0);
            sb_xs(i, r);
            sb_u(i, mode);
            break;
        }
        case 1:
        case 2: {
            char c[32];
            snprintf(c, sizeof c, "contenu %llu\n", (unsigned long long)sg_below(g, 100));
            static const uint32_t M[] = {0600, 0644, 0640};
            uint32_t mode = SG_PICK(g, M);
            sb_u(i, 1);
            sb_xs(i, r);
            sb_xs(i, c);
            sb_u(i, mode);
            break;
        }
        case 3: {
            static const char *const T[] = {"station.toml", "d", "..", "absent", "f"};
            const char *t = SG_PICK(g, T);
            sb_u(i, 2);
            sb_xs(i, r);
            sb_xs(i, t);
            break;
        }
        case 4: {
            static const char *const T[] = {"station.toml", "f"};
            const char *t = SG_PICK(g, T);
            sb_u(i, 3);
            sb_xs(i, r);
            sb_xs(i, t);
            break;
        }
        default:
            sb_u(i, 4);
            sb_xs(i, r);
            break;
        }
    }
}

void gs_files(void)
{
    sg_rng g = {0xF11E5ull};
    for (int k = 0; k < 2500; k++) {
        sb_t i = {0};
        mise_en_place(&g, &i);
        int64_t n = sg_range(&g, 1, 10);
        sb_i(&i, n);
        for (int64_t q = 0; q < n; q++) {
            const char *r = SG_PICK(&g, F_NOMS);
            uint64_t op = sg_below(&g, 20);
            sb_u(&i, op);
            sb_xs(&i, r);
            switch (op) {
            case 5:
                sb_b(&i, sg_chance(&g, 1, 4));
                break;
            case 6:
                sb_u(&i, sg_below(&g, 4));
                break;
            case 7: {
                static const uint64_t L[] = {0, 5, 1024, 4ull * 1024 * 1024, 4ull * 1024 * 1024 + 1};
                sb_u(&i, SG_PICK(&g, L));
                break;
            }
            case 12:
            case 13:
                sb_u(&i, sg_below(&g, 2));
                break;
            case 14:
            case 15: {
                uint64_t s = sg_below(&g, 2);
                static const char *const K[] = {"reglage", "conseil", "correction", "autre"};
                const char *kind = SG_PICK(&g, K);
                sb_u(&i, s);
                sb_xs(&i, kind);
                break;
            }
            case 16: {
                uint64_t s = sg_below(&g, 2);
                static const char *const N[] = {"station.toml.avant-1", "f.x", "station.toml.tmp", "station.toml.a/b", "autre"};
                const char *name = SG_PICK(&g, N);
                sb_u(&i, s);
                sb_xs(&i, name);
                break;
            }
            case 17:
            case 19:
                sb_u(&i, sg_below(&g, 2));
                break;
            default:
                break;
            }
        }
        gs_cas("st_files", &i);
        sg_sb_free(&i);
    }
}

/* ---- m_mode.rs --------------------------------------------------------------------------- */
void gs_mode(void)
{
    sg_rng g = {0x30DEull};
    int n = 0;
    while (n < 3000) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        gs_valid_document(&g, &t);
        st_config c;
        if (st_config_parse(sg_str(&t), t.n, &c)) {
            bool rejet = c.n_hub || c.has_backup || c.has_notify || c.has_snmp;
            st_config_free(&c);
            if (rejet) {
                sg_free(&t);
                continue;
            }
        }
        static const char *const PRE[] = {nullptr, "station\n", "master\n", "x"};
        const char *pre = SG_PICK(&g, PRE);
        bool absent = sg_chance(&g, 1, 30);
        bool master = sg_below(&g, 2) == 1;
        sb_t i = {0};
        gs_xt(&i, &t);
        sb_b(&i, absent);
        if (pre)
            sb_xs(&i, pre);
        else
            sb_none(&i);
        sb_b(&i, master);
        gs_cas("st_mode_load", &i);
        sg_sb_free(&i);
        sg_free(&t);
        n++;
    }
}

/* ---- m_ubx.rs ---------------------------------------------------------------------------- */
static const uint32_t CLES[26] = {
    0x30210001, 0x20030001, 0x20030002, 0x40030003, 0x40030004, 0x40030005, 0x20030006, 0x40030010, 0x40030011,
    0x20110021, 0x10740001, 0x10760001, 0x40520001, 0x40530001, 0x209102A5, 0x209102A4, 0x209102A8, 0x209102BE,
    0x209102BD, 0x209102C1, 0x20910304, 0x50000001, 0x00000001, 0x70000001, 0x20910007, 0x2091035A,
};

static uint32_t cle(sg_rng *g)
{
    if (sg_below(g, 4) == 0) return (uint32_t)sg_next(g);
    uint32_t k = CLES[sg_below(g, 26)];
    return k + (uint32_t)sg_range(g, -1, 4);
}

static int64_t val(sg_rng *g)
{
    switch (sg_below(g, 3)) {
    case 0:
        return (int64_t)sg_next(g);
    case 1:
        return sg_range(g, -200, 200);
    default:
        return (int64_t)sg_below(g, 3);
    }
}

typedef struct {
    st_ubx_kv *v;
    size_t n, cap;
} kvs;
static void kv_push(kvs *l, uint32_t k, int64_t v)
{
    if (l->n == l->cap) {
        size_t c = l->cap ? l->cap * 2 : 32;
        st_ubx_kv *q = realloc(l->v, c * sizeof *q);
        if (!q) sg_panne("mémoire");
        l->v = q;
        l->cap = c;
    }
    l->v[l->n++] = (st_ubx_kv){k, v};
}
/* BTreeMap::insert : remplace la valeur d'une clé présente, garde l'ordre des clés. */
static void kv_insert(kvs *l, uint32_t k, int64_t v)
{
    size_t a = 0;
    while (a < l->n && l->v[a].key < k) a++;
    if (a < l->n && l->v[a].key == k) {
        l->v[a].value = v;
        return;
    }
    kv_push(l, 0, 0);
    memmove(l->v + a + 1, l->v + a, (l->n - 1 - a) * sizeof *l->v);
    l->v[a] = (st_ubx_kv){k, v};
}

typedef struct {
    uint8_t **f;
    size_t *len, n;
} trames;
static void trames_de(const kvs *items, bool persist, trames *t)
{
    if (!st_ubx_valset_frames(items->v, items->n, persist, &t->f, &t->len, &t->n)) sg_panne("mémoire (valset_frames)");
}
static void trames_free(trames *t)
{
    for (size_t k = 0; k < t->n; k++) free(t->f[k]);
    free(t->f);
    free(t->len);
    *t = (trames){0};
}

static void cat_bytes(sg_txt *t, const void *p, size_t n) { sg_cat_n(t, p, n); }

void gs_ubx(void)
{
    sg_rng g = {0x0BC5ull};
    for (int k = 0; k < 4000; k++) {
        uint32_t c = cle(&g);
        sb_t i = {0};
        sb_u(&i, c);
        gs_cas("st_ubx_key", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 4000; k++) {
        kvs items = {0};
        uint64_t m = sg_below(&g, 80);
        for (uint64_t q = 0; q < m; q++) {
            uint32_t c = cle(&g);
            int64_t v = val(&g);
            if (st_ubx_key_size(c) > 0) kv_push(&items, c, v);
        }
        bool persist = sg_chance(&g, 1, 2);
        trames fr;
        trames_de(&items, persist, &fr);
        sb_t i = {0};
        sb_u(&i, items.n);
        for (size_t q = 0; q < items.n; q++) {
            sb_u(&i, items.v[q].key);
            sb_i(&i, items.v[q].value);
        }
        sb_b(&i, persist);
        gs_cas("st_ubx_valset_frames", &i);
        for (size_t q = 0; q < fr.n; q++) {
            sg_txt f = {0};
            sg_cat_n(&f, "", 0);
            cat_bytes(&f, fr.f[q], fr.len[q]);
            uint64_t a = sg_below(&g, 5);
            if (a == 0 && f.n) {
                size_t kk = (size_t)sg_below(&g, f.n);
                unsigned b = (unsigned)sg_below(&g, 8);
                f.s[kk] = (char)((unsigned char)f.s[kk] ^ (1u << b));
            } else if (a == 1) {
                f.n = (size_t)sg_below(&g, f.n + 1);
            }
            gs_xt(&i, &f);
            gs_cas("st_ubx_valset_items", &i);
            sg_free(&f);
        }
        sg_sb_free(&i);
        trames_free(&fr);
        free(items.v);
    }
    for (int k = 0; k < 1500; k++) {
        kvs wanted = {0};
        int64_t m = sg_range(&g, 1, 140);
        for (int64_t q = 0; q < m; q++) {
            uint32_t c = CLES[sg_below(&g, 26)];
            int64_t v = val(&g);
            if (st_ubx_key_size(c) > 0) kv_push(&wanted, c, v);
        }
        kvs values = {0};
        for (size_t q = 0; q < wanted.n; q++) {
            if (sg_chance(&g, 1, 2)) {
                int64_t v = sg_chance(&g, 1, 2) ? wanted.v[q].value : val(&g);
                kv_insert(&values, wanted.v[q].key, v);
            }
        }
        sb_t i = {0};
        sb_u(&i, values.n);
        for (size_t q = 0; q < values.n; q++) {
            sb_u(&i, values.v[q].key);
            sb_i(&i, values.v[q].value);
        }
        uint32_t *unk = calloc(wanted.n + 1, sizeof *unk);
        if (!unk) sg_panne("mémoire");
        size_t nu = 0;
        for (size_t q = 0; q < wanted.n; q++)
            if (sg_chance(&g, 1, 12)) unk[nu++] = wanted.v[q].key;
        sb_u(&i, nu);
        for (size_t q = 0; q < nu; q++) sb_u(&i, unk[q]);
        trames fr;
        trames_de(&wanted, false, &fr);
        sb_u(&i, fr.n);
        for (size_t q = 0; q < fr.n; q++) sb_x(&i, fr.f[q], fr.len[q]);
        gs_cas("st_ubx_diff", &i);
        sg_sb_free(&i);
        trames_free(&fr);
        free(unk);
        free(wanted.v);
        free(values.v);
    }
    /* Chemins : /tmp/essai-0/station-oracle-ubx-<pid>, l'oracle tournant sous le pid 1. */
    for (int k = 0; k < 2000; k++) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        switch (sg_below(&g, 6)) {
        case 0:
            sg_cat(&t, "{\"kind\":\"ublox_config_backup\",\"at_utc\":\"x\",\"device\":\"d\",\"values\":[{\"key\":807469057,\"name\":\"n\",\"value\":1}]}");
            break;
        case 1:
            sg_cat(&t, "{\"kind\":\"autre\",\"at_utc\":\"x\",\"device\":\"d\",\"values\":[{\"key\":1,\"name\":\"n\",\"value\":1}]}");
            break;
        case 2:
            sg_cat(&t, "{\"kind\":\"ublox_config_backup\",\"at_utc\":\"x\",\"device\":\"d\",\"values\":[]}");
            break;
        case 3: {
            uint32_t c = cle(&g);
            int64_t v = val(&g);
            sg_catf(&t, "[\"ublox_config_backup\",\"x\",\"d\",[[%u,\"n\",%lld]]]", c, (long long)v);
            break;
        }
        case 4: {
            static const char *const K[] = {"1", "-1", "4294967296", "1.0", "805306369"};
            static const char *const V[] = {"1", "-9223372036854775808", "9223372036854775808", "\"1\""};
            const char *kk = SG_PICK(&g, K);
            const char *vv = SG_PICK(&g, V);
            sg_catf(&t, "{\"kind\":\"ublox_config_backup\",\"at_utc\":\"x\",\"device\":\"d\",\"values\":[{\"key\":%s,\"name\":\"n\",\"value\":%s}],\"plus\":1}",
                    kk, vv);
            break;
        }
        default: {
            sg_txt b = {0};
            sg_cat_n(&b, "", 0);
            sg_texte_json(&g, &b);
            sg_utf8_lossy((const unsigned char *)sg_str(&b), b.n, &t);
            sg_free(&b);
            break;
        }
        }
        char p[96];
        snprintf(p, sizeof p, "/tmp/essai-0/station-oracle-ubx-1/b%d.json", k);
        sb_t i = {0};
        gs_xt(&i, &t);
        sb_xs(&i, p);
        gs_cas("st_ubx_backup_load", &i);
        sg_sb_free(&i);
        sg_free(&t);
    }
    for (int k = 0; k < 3000; k++) {
        sg_txt rx = {0};
        sg_cat_n(&rx, "", 0);
        uint64_t m = sg_below(&g, 4);
        for (uint64_t q = 0; q < m; q++) {
            switch (sg_below(&g, 4)) {
            case 0: {
                static const uint8_t P[] = {0x8B, 0x8A};
                uint8_t pl[2] = {0x06, SG_PICK(&g, P)};
                size_t fn;
                uint8_t *f = st_ubx_frame(0x05, 0x00, pl, 2, &fn);
                if (!f) sg_panne("mémoire (trame)");
                cat_bytes(&rx, f, fn);
                free(f);
                break;
            }
            case 1: {
                static const uint8_t P[] = {1, 0};
                sg_txt p = {0};
                uint8_t h[4] = {SG_PICK(&g, P), 0, 0, 0};
                cat_bytes(&p, h, 4);
                uint64_t nk = sg_below(&g, 4);
                for (uint64_t z = 0; z < nk; z++) {
                    uint32_t c = cle(&g);
                    uint8_t le[8];
                    for (int b = 0; b < 4; b++) le[b] = (uint8_t)(c >> (8 * b));
                    cat_bytes(&p, le, 4);
                    size_t ks = st_ubx_key_size(c);
                    size_t w2 = (size_t)sg_below(&g, 3);
                    size_t w = ks > w2 ? ks : w2;
                    int64_t v = val(&g);
                    for (int b = 0; b < 8; b++) le[b] = (uint8_t)((uint64_t)v >> (8 * b));
                    if (w > 8) sg_panne("taille de clé");
                    cat_bytes(&p, le, w);
                }
                size_t fn;
                uint8_t *f = st_ubx_frame(0x06, 0x8B, (const uint8_t *)sg_str(&p), p.n, &fn);
                if (!f) sg_panne("mémoire (trame)");
                cat_bytes(&rx, f, fn);
                free(f);
                sg_free(&p);
                break;
            }
            case 2: {
                size_t mm = (size_t)sg_below(&g, 12);
                uint8_t b[12];
                sg_bytes(&g, b, mm);
                cat_bytes(&rx, b, mm);
                break;
            }
            default: {
                static const uint8_t S[2] = {0xB5, 0x62};
                cat_bytes(&rx, S, 2);
                break;
            }
            }
        }
        sb_t i = {0};
        gs_xt(&i, &rx);
        gs_cas("st_ubx_find_valget", &i);
        sg_sb_free(&i);
        sg_free(&rx);
    }
}
