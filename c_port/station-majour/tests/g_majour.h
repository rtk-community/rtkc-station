/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle des mises à jour (oracle-station-majour), sans Rust (sortie
 * du Rust, étape 8 : c_port/station/gel-oracles/README.md). Outils communs aux fichiers
 * g_majour*.c : clés et signatures Ed25519 (m_update.rs : `cle`, `signe`), `json_aleatoire`,
 * valeurs JSON, octets tirés, scènes. Chaque tirage tient dans une instruction à part, dans l'ordre
 * d'évaluation de Rust (de gauche à droite ; pour `place = valeur`, la valeur d'abord). */
#ifndef MJ_G_MAJOUR_H
#define MJ_G_MAJOUR_H

#include "st_test/sgel_json.h"

#include <openssl/evp.h>

#include "station/st_keyrot.h"
#include "station/st_update.h"

extern sg_sortie MG_O;

static inline void mg_cas(const char *nom, sb_t *i) { sg_cas(&MG_O, nom, i); }

/* ---- Valeurs JSON ------------------------------------------------------------------------ */
static inline sj *mg_s(const char *s) { return sg_j(sj_str(s)); }
static inline sj *mg_sn(const void *p, size_t n) { return sg_j(sj_strn((const char *)p, n)); }
static inline sj *mg_u(uint64_t u) { return sg_j(sj_u64(u)); }
static inline sj *mg_i(int64_t i) { return sg_j(i >= 0 ? sj_u64((uint64_t)i) : sj_i64(i)); }
/* `v[k] = x` (v objet ; x pris). */
static inline void mg_set(sj *v, const char *k, sj *x) { sg_jset(v, k, x); }
static inline sj *mg_get(sj *v, const char *k)
{
    sj *r = sj_get_mut(v, k);
    if (!r) sg_panne("clé absente");
    return r;
}
/* `serde_json::to_string(v)`. */
static inline void mg_texte(sg_txt *t, const sj *v) { sg_jtexte(t, v, false); }
/* `serde_json::from_str(&to_string(v))` : valeur relue (les flottants ne font pas toujours
 * l'aller-retour). */
static inline sj *mg_relu(const sj *v)
{
    sg_txt t = {0};
    mg_texte(&t, v);
    sj *r = sj_parse(sg_str(&t), t.n);
    if (!r) sg_panne("relecture JSON");
    sg_free(&t);
    return r;
}
/* Jeton `x` du texte JSON de v. */
static inline void mg_xj(sb_t *b, const sj *v) { sg_sb_json(b, v); }

/* `json_aleatoire(g, prof)` de m_update.rs. */
static inline sj *mg_json_aleatoire(sg_rng *g, unsigned prof)
{
    static const char *const S[] = {"", "a", "\303\251\"\\\n\001", "\316\243", "\177", "x y", "\342\200\250"};
    static const char *const K[] = {"b", "a", "B", "aa", "", "\303\251", "Z", "size", "_", "10", "9"};
    switch (sg_below(g, prof > 3 ? 6 : 9)) {
    case 0:
        return sg_j(sj_null());
    case 1:
        return sg_j(sj_bool(sg_chance(g, 1, 2)));
    case 2: {
        uint64_t a = sg_next(g);
        uint64_t s = sg_below(g, 64);
        return mg_u(a >> s);
    }
    case 3: {
        uint64_t a = sg_next(g);
        uint64_t s = 1 + sg_below(g, 63);
        return sg_j(sj_i64(-(int64_t)(a >> s) - 1));
    }
    case 4:
        return sg_j(sj_f64(sg_f64_any(g)));
    case 5:
        return mg_s(SG_PICK(g, S));
    case 6: {
        sj *a = sg_j(sj_arr());
        uint64_t n = sg_below(g, 4);
        for (uint64_t k = 0; k < n; k++) sg_jpush(a, mg_json_aleatoire(g, prof + 1));
        return a;
    }
    default: {
        sj *m = sg_j(sj_obj());
        uint64_t n = sg_below(g, 5);
        for (uint64_t k = 0; k < n; k++) {
            const char *c = SG_PICK(g, K);
            mg_set(m, c, mg_json_aleatoire(g, prof + 1));
        }
        return m;
    }
    }
}

/* ---- Octets ----------------------------------------------------------------------------- */
typedef struct {
    uint8_t *p;
    size_t n;
} mg_oct;
static inline void mg_oct_free(mg_oct *o)
{
    free(o->p);
    *o = (mg_oct){0};
}
/* `g.bytes(n)`. */
static inline mg_oct mg_bytes(sg_rng *g, size_t n)
{
    mg_oct o = {.p = malloc(n ? n : 1), .n = n};
    if (!o.p) sg_panne("mémoire");
    sg_bytes(g, o.p, n);
    return o;
}
/* `nb(g, max)` : g.bytes(g.below(max)). */
static inline mg_oct mg_nb(sg_rng *g, uint64_t max)
{
    size_t n = (size_t)sg_below(g, max);
    return mg_bytes(g, n);
}
static inline void mg_sha(const void *p, size_t n, char out[65]) { st_upd_sha256_hex(p, n, out); }

/* ---- Ed25519 (`cle`, `signe` de m_update.rs) --------------------------------------------- */
typedef struct {
    EVP_PKEY *k;
    char pk[64]; /* "ed25519:" + base64 de la clé publique */
} mg_cle;
static inline mg_cle mg_cle_tirer(sg_rng *g)
{
    uint8_t seed[32];
    sg_bytes(g, seed, 32);
    mg_cle c = {0};
    c.k = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed, 32);
    if (!c.k) sg_panne("clé Ed25519");
    uint8_t pub[32];
    size_t l = 32;
    if (EVP_PKEY_get_raw_public_key(c.k, pub, &l) != 1 || l != 32) sg_panne("clé publique Ed25519");
    sg_txt t = {0};
    sg_cat(&t, "ed25519:");
    sg_b64(&t, pub, 32);
    snprintf(c.pk, sizeof c.pk, "%s", sg_str(&t));
    sg_free(&t);
    return c;
}
static inline void mg_cle_free(mg_cle *c)
{
    EVP_PKEY_free(c->k);
    c->k = nullptr;
}
/* Signature brute de canonical(m). */
static inline void mg_signe_brut(const mg_cle *c, const sj *m, uint8_t sig[64])
{
    ge_ds d = {0};
    st_update_canonical(&d, m);
    EVP_MD_CTX *x = EVP_MD_CTX_new();
    if (!x) sg_panne("mémoire");
    size_t sl = 64;
    if (EVP_DigestSignInit(x, nullptr, nullptr, nullptr, c->k) != 1 ||
        EVP_DigestSign(x, sig, &sl, (const uint8_t *)(d.s ? d.s : ""), d.len) != 1 || sl != 64)
        sg_panne("signature Ed25519");
    EVP_MD_CTX_free(x);
    ge_ds_free(&d);
}
/* `signe(k, m)` : "ed25519:" + base64. */
static inline void mg_signe(const mg_cle *c, const sj *m, sg_txt *out)
{
    uint8_t sig[64];
    mg_signe_brut(c, m, sig);
    sg_cat(out, "ed25519:");
    sg_b64(out, sig, 64);
}

/* ---- Texte ------------------------------------------------------------------------------- */
/* `s.replace(a, b)` (toutes les occurrences, de gauche à droite). */
static inline void mg_replace(sg_txt *out, const char *s, size_t n, const char *a, const char *b)
{
    size_t la = strlen(a);
    size_t i = 0;
    while (i < n) {
        if (la && i + la <= n && memcmp(s + i, a, la) == 0) {
            sg_cat(out, b);
            i += la;
        } else {
            sg_cat_n(out, s + i, 1);
            i++;
        }
    }
}
static inline void mg_hex(sg_txt *t, const void *p, size_t n) { sg_hex(t, (const uint8_t *)p, n, false, nullptr); }
static inline void mg_hexs(sg_txt *t, const char *s) { mg_hex(t, s, strlen(s)); }

/* Familles (g_majour*.c). */
void mg_update(void);
void mg_manualupd(void);
void mg_firmware(void);
void mg_rxjob(void);
void mg_unicore(void);

#endif
