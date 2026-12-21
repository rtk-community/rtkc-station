/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateurs des entrées des oracles de la Station (suite de st_test/sgel.h) : tirages partagés
 * de oracle-station/src/gen.rs (`chaine`, `valeur`, `texte_json`), valeurs JSON par st_json
 * (même écriture que serde_json), `String::from_utf8_lossy`, `Display` d'un f64 de Rust,
 * base64 et hexadécimal. */
#ifndef ST_TEST_SGEL_JSON_H
#define ST_TEST_SGEL_JSON_H

#include "st_test/sgel.h"

#include <math.h>

#include "station/st_json.h"
#include "station/st_uiauth.h"

static inline sj *sg_j(sj *v)
{
    if (!v) sg_panne("mémoire (JSON)");
    return v;
}
static inline void sg_jset(sj *o, const char *k, sj *v)
{
    if (!sj_set(o, k, sg_j(v))) sg_panne("mémoire (JSON)");
}
static inline void sg_jsetn(sj *o, const char *k, size_t n, sj *v)
{
    if (!sj_setn(o, k, n, sg_j(v))) sg_panne("mémoire (JSON)");
}
static inline void sg_jpush(sj *a, sj *v)
{
    if (!sj_push(a, sg_j(v))) sg_panne("mémoire (JSON)");
}
/* Texte compact (`to_string`) ou indenté (`to_string_pretty`) ajouté à t. */
static inline void sg_jtexte(sg_txt *t, const sj *v, bool joli)
{
    ge_ds d = {0};
    if (joli)
        sj_write_pretty(&d, v);
    else
        sj_write(&d, v);
    sg_cat_n(t, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}
static inline void sg_sb_json(sb_t *b, const sj *v)
{
    sg_txt t = {0};
    sg_jtexte(&t, v, false);
    sb_x(b, sg_str(&t), t.n);
    sg_free(&t);
}

/* ---- gen.rs ------------------------------------------------------------------------------ */
static const char *const SG_BOUTS[24] = {
    "a", "Z", "0", " ", "\xc3\xa9", "\xc3\xbc", "\xe3\x80\x80", "\xc2\xa0", "\xc2\x85", "\xe2\x80\x8b", "\xef\xbb\xbf",
    "\xf0\x9f\x98\x80", "\"", "\\", "/", "\n", "\t", "\r", "\x01", "\x1f", "\x7f", "=", ":", "x",
};

/* `gen::chaine(g, max)` ajoutée à t. */
static inline void sg_chaine(sg_rng *g, uint64_t max, sg_txt *t)
{
    uint64_t n = sg_below(g, max + 1);
    for (uint64_t k = 0; k < n; k++) {
        if (sg_chance(g, 1, 2)) {
            char c = (char)('a' + sg_below(g, 26));
            sg_cat_n(t, &c, 1);
        } else {
            sg_cat(t, SG_PICK(g, SG_BOUTS));
        }
    }
}

static inline double sg_f64_in(sg_rng *g, double m) { return (double)(int64_t)sg_next(g) / (double)INT64_MAX * m; }

/* `gen::nombre`. */
static inline sj *sg_nombre(sg_rng *g)
{
    static const double F[] = {0.1, 1e300, -1e-300, 5e-324, 2.5, 0.0, -0.0, 1e16, 1e15, 123456789.125};
    switch (sg_below(g, 8)) {
    case 0:
        return sg_j(sj_u64(sg_next(g)));
    case 1:
        return sg_j(sj_i64((int64_t)sg_next(g)));
    case 2:
        return sg_j(sj_i64(sg_range(g, -1000, 1000)));
    case 3:
        return sg_j(sj_f64(sg_f64_any(g)));
    case 4:
        return sg_j(sj_f64(sg_f64_in(g, 1e6)));
    case 5:
        return sg_j(sj_f64((double)sg_next(g) / 7.0));
    case 6:
        return sg_j(sj_f64(SG_PICK(g, F)));
    default:
        return sg_j(sj_u64(sg_below(g, 10)));
    }
}

/* `gen::valeur(g, prof)`. */
static inline sj *sg_valeur(sg_rng *g, unsigned prof)
{
    uint64_t k = prof >= 4 ? sg_below(g, 5) : sg_below(g, 8);
    switch (k) {
    case 0:
        return sg_j(sj_null());
    case 1:
        return sg_j(sj_bool(sg_chance(g, 1, 2)));
    case 2:
    case 3:
        return sg_nombre(g);
    case 4: {
        sg_txt t = {0};
        sg_chaine(g, 8, &t);
        sj *v = sg_j(sj_strn(sg_str(&t), t.n));
        sg_free(&t);
        return v;
    }
    case 5:
    case 6: {
        static const char *const K[] = {"id", "state", "inputs", "obs", "a", "b", "level"};
        uint64_t n = sg_below(g, 5);
        sj *m = sg_j(sj_obj());
        for (uint64_t q = 0; q < n; q++) {
            sg_txt key = {0};
            if (sg_chance(g, 1, 3))
                sg_chaine(g, 4, &key);
            else
                sg_cat(&key, SG_PICK(g, K));
            sj *v = sg_valeur(g, prof + 1);
            sg_jsetn(m, sg_str(&key), key.n, v);
            sg_free(&key);
        }
        return m;
    }
    default: {
        uint64_t n = sg_below(g, 5);
        sj *a = sg_j(sj_arr());
        for (uint64_t q = 0; q < n; q++) sg_jpush(a, sg_valeur(g, prof + 1));
        return a;
    }
    }
}

/* `gen::texte_json` ajouté à t. */
static inline void sg_texte_json(sg_rng *g, sg_txt *t)
{
    sj *v = sg_valeur(g, 0);
    sg_txt w = {0};
    bool compact = sg_chance(g, 1, 2);
    sg_jtexte(&w, v, !compact);
    sj_free(v);
    switch (sg_below(g, 10)) {
    case 0:
        if (w.n) {
            w.n = (size_t)sg_below(g, w.n);
            w.s[w.n] = 0;
        }
        break;
    case 1:
        if (w.n) {
            static const unsigned char P[] = {'"', ',', '}', ']', '\\', 0xff, '0', '.', 'e', '-', ' ', 0, 'u'};
            size_t i = (size_t)sg_below(g, w.n);
            w.s[i] = (char)SG_PICK(g, P);
        }
        break;
    case 2: {
        static const char *const INS[] = {" ", ",", "\t", "\xc3\xa9", "\xe9", "//", "\r\n", "x"};
        size_t i = (size_t)sg_below(g, w.n + 1);
        const char *ins = SG_PICK(g, INS);
        sg_txt r = {0};
        sg_cat_n(&r, w.s, i);
        sg_cat(&r, ins);
        sg_cat_n(&r, w.s + i, w.n - i);
        sg_free(&w);
        w = r;
        break;
    }
    default:
        break;
    }
    sg_cat_n(t, sg_str(&w), w.n);
    sg_free(&w);
}

/* ---- Outils de Rust ---------------------------------------------------------------------- */
/* `String::from_utf8_lossy` (remplacement des sous-parties maximales, comme la bibliothèque de
 * Rust). */
static inline void sg_utf8_lossy(const unsigned char *p, size_t n, sg_txt *t)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = p[i];
        if (c < 0x80) {
            sg_cat_n(t, p + i, 1);
            i++;
            continue;
        }
        size_t need;
        unsigned char lo = 0x80, hi = 0xbf;
        if (c >= 0xc2 && c <= 0xdf)
            need = 1;
        else if (c >= 0xe0 && c <= 0xef) {
            need = 2;
            if (c == 0xe0) lo = 0xa0;
            if (c == 0xed) hi = 0x9f;
        } else if (c >= 0xf0 && c <= 0xf4) {
            need = 3;
            if (c == 0xf0) lo = 0x90;
            if (c == 0xf4) hi = 0x8f;
        } else {
            sg_cat(t, "\xef\xbf\xbd");
            i++;
            continue;
        }
        size_t k = 1;
        bool ok = true;
        for (; k <= need; k++) {
            if (i + k >= n) {
                ok = false;
                break;
            }
            unsigned char d = p[i + k];
            unsigned char l = k == 1 ? lo : 0x80, h = k == 1 ? hi : 0xbf;
            if (d < l || d > h) {
                ok = false;
                break;
            }
        }
        if (ok) {
            sg_cat_n(t, p + i, need + 1);
            i += need + 1;
        } else {
            sg_cat(t, "\xef\xbf\xbd");
            i += k;
        }
    }
}

/* `format!("{}", v)` d'un f64 fini (Display de Rust : chiffres les plus courts qui relisent la
 * même valeur, jamais d'exposant, pas de « .0 » pour un entier). */
static inline void sg_f64_display(sg_txt *t, double v)
{
    if (v == 0.0) {
        sg_cat(t, signbit(v) ? "-0" : "0");
        return;
    }
    char b[64];
    int p = 1;
    for (; p <= 17; p++) {
        snprintf(b, sizeof b, "%.*e", p - 1, v);
        if (strtod(b, nullptr) == v) break;
    }
    /* b : [-]d.ddde±x */
    const char *q = b;
    bool neg = *q == '-';
    if (neg) q++;
    char dig[32];
    int nd = 0;
    for (; *q && *q != 'e'; q++)
        if (*q != '.') dig[nd++] = *q;
    while (nd > 1 && dig[nd - 1] == '0') nd--;
    int e = atoi(q + 1);
    if (neg) sg_cat(t, "-");
    if (e >= nd - 1) {
        sg_cat_n(t, dig, (size_t)nd);
        for (int z = 0; z < e - (nd - 1); z++) sg_cat(t, "0");
    } else if (e >= 0) {
        sg_cat_n(t, dig, (size_t)e + 1);
        sg_cat(t, ".");
        sg_cat_n(t, dig + e + 1, (size_t)(nd - e - 1));
    } else {
        sg_cat(t, "0.");
        for (int z = 0; z < -e - 1; z++) sg_cat(t, "0");
        sg_cat_n(t, dig, (size_t)nd);
    }
}

static inline void sg_hex(sg_txt *t, const uint8_t *p, size_t n, bool maj, const char *sep)
{
    for (size_t k = 0; k < n; k++) {
        if (k && sep) sg_cat(t, sep);
        sg_catf(t, maj ? "%02X" : "%02x", p[k]);
    }
}
static inline void sg_b64(sg_txt *t, const uint8_t *p, size_t n)
{
    ge_ds d = {0};
    st_b64_encode(&d, p, n, false);
    sg_cat_n(t, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}

#endif
