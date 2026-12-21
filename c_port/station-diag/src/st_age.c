/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Chiffrement age v1 de la sauvegarde (voir st_age.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_age.h"

#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "gnss_codec/gc_rs.h"
#include "../../station/src/st_util.h"

/* ---- Bech32 ------------------------------------------------------------------------------ */
static const char CS[] = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

static int fe32(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
    const char *p = c ? strchr(CS, c) : nullptr;
    return p ? (int)(p - CS) : -1;
}

static uint32_t polymod(uint32_t chk, uint8_t v)
{
    static const uint32_t GEN[5] = {0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
    uint8_t b = (uint8_t)(chk >> 25);
    chk = (chk & 0x1ffffff) << 5 ^ v;
    for (int i = 0; i < 5; i++)
        if (b >> i & 1) chk ^= GEN[i];
    return chk;
}

static uint32_t hrp_chk(const char *h, size_t hn)
{
    uint32_t chk = 1;
    for (size_t k = 0; k < hn; k++) {
        unsigned char c = (unsigned char)h[k];
        if (c >= 'A' && c <= 'Z') c += 32;
        chk = polymod(chk, c >> 5);
    }
    chk = polymod(chk, 0);
    for (size_t k = 0; k < hn; k++) {
        unsigned char c = (unsigned char)h[k];
        if (c >= 'A' && c <= 'Z') c += 32;
        chk = polymod(chk, c & 31);
    }
    return chk;
}

bool st_bech32_decode(const char *s, size_t n, ge_ds *hrp, ge_ds *data)
{
    /* check_characters : à rebours, caractères Unicode. */
    bool up = false, lo = false;
    size_t sep = SIZE_MAX, i = n;
    while (i > 0) {
        size_t a = i - 1;
        while (a > 0 && ((unsigned char)s[a] & 0xC0) == 0x80) a--;
        unsigned char c = (unsigned char)s[a];
        bool ascii1 = i - a == 1;
        if (ascii1 && c == '1' && sep == SIZE_MAX) sep = a;
        if (sep == SIZE_MAX && (!ascii1 || fe32(c) < 0)) return false;
        if (ascii1 && c >= 'A' && c <= 'Z') up = true;
        if (ascii1 && c >= 'a' && c <= 'z') lo = true;
        i = a;
    }
    if ((up && lo) || sep == SIZE_MAX) return false;
    /* Hrp::parse : 1 à 83 octets ASCII 33 à 126. */
    if (sep == 0 || sep > 83) return false;
    for (size_t k = 0; k < sep; k++) {
        unsigned char c = (unsigned char)s[k];
        if (c < 33 || c > 126) return false;
    }
    size_t dn = n - sep - 1;
    if (dn < 6) return false;
    uint32_t chk = hrp_chk(s, sep);
    for (size_t k = sep + 1; k < n; k++) chk = polymod(chk, (uint8_t)fe32((unsigned char)s[k]));
    if (chk != 1) return false;
    for (size_t k = 0; k < sep; k++) {
        char c = s[k];
        ge_ds_ch(hrp, (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c);
    }
    ge_ds_catn(data, "", 0);
    uint32_t acc = 0;
    int bits = 0;
    for (size_t k = sep + 1; k < n - 6; k++) {
        acc = acc << 5 | (uint32_t)fe32((unsigned char)s[k]);
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            ge_ds_ch(data, (char)(acc >> bits & 0xff));
        }
    }
    return true;
}

void st_bech32_encode(ge_ds *d, const char *hrp, const uint8_t *data, size_t n, bool upper)
{
    size_t hn = strlen(hrp);
    size_t from = d->len;
    ge_ds_cat(d, hrp);
    ge_ds_ch(d, '1');
    uint32_t chk = hrp_chk(hrp, hn);
    uint32_t acc = 0;
    int bits = 0;
    for (size_t k = 0; k < n; k++) {
        acc = acc << 8 | data[k];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            uint8_t v = (uint8_t)(acc >> bits & 31);
            chk = polymod(chk, v);
            ge_ds_ch(d, CS[v]);
        }
    }
    if (bits > 0) {
        uint8_t v = (uint8_t)(acc << (5 - bits) & 31);
        chk = polymod(chk, v);
        ge_ds_ch(d, CS[v]);
    }
    for (int k = 0; k < 6; k++) chk = polymod(chk, 0);
    chk ^= 1;
    for (int k = 0; k < 6; k++) ge_ds_ch(d, CS[(chk >> (5 * (5 - k))) & 31]);
    if (upper)
        for (size_t k = from; k < d->len; k++)
            if (d->s[k] >= 'a' && d->s[k] <= 'z') d->s[k] = (char)(d->s[k] - 32);
}

static const char *key_of(const char *s, size_t n, const char *want_hrp, const char *len_err, uint8_t out[32])
{
    ge_ds h = {0}, d = {0};
    const char *e = nullptr;
    if (!st_bech32_decode(s, n, &h, &d))
        e = "invalid Bech32 encoding";
    else if (!h.s || strcmp(h.s, want_hrp) != 0)
        e = "incorrect HRP";
    else if (d.len != 32)
        e = len_err;
    else
        memcpy(out, d.s, 32);
    if (d.s) OPENSSL_cleanse(d.s, d.len);
    ge_ds_free(&h);
    ge_ds_free(&d);
    return e;
}

const char *st_age_recipient(const char *s, size_t n, uint8_t pk[32])
{
    return key_of(s, n, "age", "incorrect pubkey length", pk);
}

const char *st_age_identity(const char *s, size_t n, uint8_t sk[32])
{
    return key_of(s, n, "age-secret-key-", "incorrect identity length", sk);
}

/* ---- Primitives -------------------------------------------------------------------------- */
static bool x25519(const uint8_t sk[32], const uint8_t pk[32], uint8_t out[32])
{
    EVP_PKEY *a = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, sk, 32);
    EVP_PKEY *b = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, pk, 32);
    EVP_PKEY_CTX *c = a ? EVP_PKEY_CTX_new(a, nullptr) : nullptr;
    size_t len = 32;
    bool ok = a && b && c && EVP_PKEY_derive_init(c) == 1 && EVP_PKEY_derive_set_peer(c, b) == 1 &&
              EVP_PKEY_derive(c, out, &len) == 1 && len == 32;
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(a);
    EVP_PKEY_free(b);
    return ok;
}

bool st_age_public(const uint8_t sk[32], uint8_t pk[32])
{
    EVP_PKEY *a = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, sk, 32);
    size_t len = 32;
    bool ok = a && EVP_PKEY_get_raw_public_key(a, pk, &len) == 1 && len == 32;
    EVP_PKEY_free(a);
    return ok;
}

bool st_age_generate(uint8_t sk[32]) { return RAND_bytes(sk, 32) == 1; }

static bool hmac(const uint8_t *key, size_t kn, const uint8_t *d, size_t n, uint8_t out[32])
{
    size_t ol = 0;
    return EVP_Q_mac(nullptr, "HMAC", nullptr, "SHA256", nullptr, key, kn, d, n, out, 32, &ol) && ol == 32;
}

/* HKDF-SHA256 (RFC 5869), 32 octets : `age_core::primitives::hkdf(salt, label, ikm)`. */
static bool hkdf(const uint8_t *salt, size_t sn, const char *label, const uint8_t *ikm, size_t in, uint8_t out[32])
{
    uint8_t zero[32] = {0}, prk[32], t[64];
    bool ok = hmac(sn ? salt : zero, sn ? sn : 32, ikm, in, prk);
    size_t ln = strlen(label);
    if (ok && ln + 1 <= sizeof t) {
        memcpy(t, label, ln);
        t[ln] = 1;
        ok = hmac(prk, 32, t, ln + 1, out);
    } else {
        ok = false;
    }
    OPENSSL_cleanse(prk, sizeof prk);
    return ok;
}

/* ChaCha20-Poly1305 ; out reçoit n + 16 octets (chiffrement) ou n - 16 (déchiffrement). */
static bool aead(bool enc, const uint8_t key[32], const uint8_t nonce[12], const uint8_t *in, size_t n, uint8_t *out)
{
    if (!enc && n < 16) return false;
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int l = 0;
    size_t body = enc ? n : n - 16;
    bool ok = c && (enc ? EVP_EncryptInit_ex(c, EVP_chacha20_poly1305(), nullptr, key, nonce)
                        : EVP_DecryptInit_ex(c, EVP_chacha20_poly1305(), nullptr, key, nonce)) == 1;
    if (ok && !enc) ok = EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16, (void *)(in + body)) == 1;
    if (ok && body > 0)
        ok = (enc ? EVP_EncryptUpdate(c, out, &l, in, (int)body) : EVP_DecryptUpdate(c, out, &l, in, (int)body)) == 1 &&
             (size_t)l == body;
    int f = 0;
    if (ok) ok = (enc ? EVP_EncryptFinal_ex(c, out + body, &f) : EVP_DecryptFinal_ex(c, out + body, &f)) == 1;
    if (ok && enc) ok = EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 16, out + body) == 1;
    EVP_CIPHER_CTX_free(c);
    return ok;
}

/* ---- Base64 ------------------------------------------------------------------------------ */
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void st_b64_nopad(ge_ds *d, const uint8_t *p, size_t n)
{
    ge_ds_catn(d, "", 0);
    size_t i = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8 | p[i + 2];
        for (int k = 3; k >= 0; k--) ge_ds_ch(d, B64[v >> (6 * k) & 63]);
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)p[i] << 16;
        ge_ds_ch(d, B64[v >> 18 & 63]);
        ge_ds_ch(d, B64[v >> 12 & 63]);
    } else if (n - i == 2) {
        uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8;
        ge_ds_ch(d, B64[v >> 18 & 63]);
        ge_ds_ch(d, B64[v >> 12 & 63]);
        ge_ds_ch(d, B64[v >> 6 & 63]);
    }
}

static int b64v(char c)
{
    const char *p = c ? strchr(B64, c) : nullptr;
    return p ? (int)(p - B64) : -1;
}

bool st_b64_nopad_decode(const char *s, size_t n, ge_ds *out)
{
    if (n % 4 == 1) return false;
    ge_ds_catn(out, "", 0);
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64v(s[i]);
        if (v < 0) return false;
        acc = (acc << 6 | (uint32_t)v) & 0xffffff;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            ge_ds_ch(out, (char)(acc >> bits & 0xff));
        }
    }
    /* canonique : les bits restants sont nuls */
    return bits == 0 || (acc & ((1u << bits) - 1)) == 0;
}

/* ---- Chiffrement ------------------------------------------------------------------------- */
#define CHUNK 65536

static void stanza_body(ge_ds *h, const uint8_t *b, size_t n)
{
    ge_ds e = {0};
    st_b64_nopad(&e, b, n);
    size_t i = 0;
    for (; i + 64 <= e.len; i += 64) {
        ge_ds_catn(h, e.s + i, 64);
        ge_ds_ch(h, '\n');
    }
    ge_ds_catn(h, e.s ? e.s + i : "", e.len - i);
    ge_ds_ch(h, '\n');
    ge_ds_free(&e);
}

static bool rnd_u(uint32_t lo, uint32_t hi_excl, uint32_t *out)
{
    uint32_t r;
    if (RAND_bytes((uint8_t *)&r, sizeof r) != 1) return false;
    *out = lo + r % (hi_excl - lo);
    return true;
}

/* `gen_arbitrary_string` : 1 à 8 caractères ASCII 33 à 126. */
static bool arbitrary(ge_ds *d)
{
    uint32_t len, c;
    if (!rnd_u(1, 9, &len)) return false;
    for (uint32_t k = 0; k < len; k++) {
        if (!rnd_u(33, 127, &c)) return false;
        ge_ds_ch(d, (char)c);
    }
    return true;
}

bool st_age_encrypt(const uint8_t (*pks)[32], size_t n_pk, const uint8_t *pt, size_t len, ge_ds *out)
{
    uint8_t file_key[16], nonce[16], mac_key[32], payload_key[32], mac[32];
    ge_ds h = {0};
    bool ok = n_pk > 0 && RAND_bytes(file_key, 16) == 1 && RAND_bytes(nonce, 16) == 1;
    ge_ds_cat(&h, "age-encryption.org/v1\n");
    for (size_t k = 0; ok && k < n_pk; k++) {
        uint8_t esk[32], epk[32], shared[32], salt[64], wrap[32], body[32];
        ok = st_age_generate(esk) && st_age_public(esk, epk) && x25519(esk, pks[k], shared);
        uint8_t z = 0;
        for (int i = 0; ok && i < 32; i++) z |= shared[i];
        ok = ok && z != 0;
        if (ok) {
            memcpy(salt, epk, 32);
            memcpy(salt + 32, pks[k], 32);
            static const uint8_t ZN[12] = {0};
            ok = hkdf(salt, 64, "age-encryption.org/v1/X25519", shared, 32, wrap) &&
                 aead(true, wrap, ZN, file_key, 16, body);
        }
        if (ok) {
            ge_ds_cat(&h, "-> X25519 ");
            st_b64_nopad(&h, epk, 32);
            ge_ds_ch(&h, '\n');
            stanza_body(&h, body, 32);
        }
        OPENSSL_cleanse(esk, sizeof esk);
        OPENSSL_cleanse(shared, sizeof shared);
        OPENSSL_cleanse(wrap, sizeof wrap);
    }
    /* `grease_the_joint` : étiquette « …-grease », 0 à 4 arguments, corps de 0 à 99 octets. */
    if (ok) {
        uint32_t nargs, blen;
        ge_ds_cat(&h, "-> ");
        ok = arbitrary(&h) && rnd_u(0, 5, &nargs) && rnd_u(0, 100, &blen);
        ge_ds_cat(&h, "-grease");
        for (uint32_t k = 0; ok && k < nargs; k++) {
            ge_ds_ch(&h, ' ');
            ok = arbitrary(&h);
        }
        ge_ds_ch(&h, '\n');
        uint8_t gb[100];
        ok = ok && (blen == 0 || RAND_bytes(gb, (int)blen) == 1);
        if (ok) stanza_body(&h, gb, blen);
    }
    ge_ds_cat(&h, "---");
    ok = ok && hkdf(nullptr, 0, "header", file_key, 16, mac_key) && hmac(mac_key, 32, (const uint8_t *)h.s, h.len, mac) &&
         hkdf(nonce, 16, "payload", file_key, 16, payload_key);
    if (ok) {
        ge_ds_ch(&h, ' ');
        st_b64_nopad(&h, mac, 32);
        ge_ds_ch(&h, '\n');
        ge_ds_catn(out, h.s, h.len);
        ge_ds_catn(out, (const char *)nonce, 16);
        uint8_t *buf = malloc(CHUNK + 16);
        ok = buf != nullptr;
        uint64_t counter = 0;
        size_t off = 0;
        do {
            size_t m = len - off > CHUNK ? CHUNK : len - off;
            bool last = off + m == len;
            uint8_t sn[12] = {0};
            for (int i = 0; i < 8; i++) sn[3 + i] = (uint8_t)(counter >> (8 * (7 - i)));
            sn[11] = last ? 1 : 0;
            ok = ok && aead(true, payload_key, sn, pt + off, m, buf);
            if (ok) ge_ds_catn(out, (const char *)buf, m + 16);
            off += m;
            counter++;
            if (last) break;
        } while (ok);
        free(buf);
    }
    OPENSSL_cleanse(file_key, sizeof file_key);
    OPENSSL_cleanse(mac_key, sizeof mac_key);
    OPENSSL_cleanse(payload_key, sizeof payload_key);
    ge_ds_free(&h);
    return ok;
}

/* ---- Déchiffrement ----------------------------------------------------------------------- */
typedef struct {
    const char *line; /* première ligne de la strophe, après « -> » */
    size_t line_n;
    ge_ds body;
} stanza;

/* Ligne terminée par LF à partir de `*i` ; faux si absente. */
static bool next_line(const uint8_t *in, size_t n, size_t *i, const char **l, size_t *ln)
{
    const uint8_t *e = memchr(in + *i, '\n', n - *i);
    if (!e) return false;
    *l = (const char *)in + *i;
    *ln = (size_t)(e - (in + *i));
    *i = (size_t)(e - in) + 1;
    return true;
}

static bool vchar_args(const char *p, size_t n)
{
    /* arguments séparés par une espace, chacun de 1 caractère ASCII 33 à 126 ou plus */
    if (!n) return false;
    bool prev_sp = true;
    for (size_t k = 0; k < n; k++) {
        if (p[k] == ' ') {
            if (prev_sp) return false;
            prev_sp = true;
        } else if ((unsigned char)p[k] < 33 || (unsigned char)p[k] > 126) {
            return false;
        } else {
            prev_sp = false;
        }
    }
    return !prev_sp;
}

int st_age_decrypt(const uint8_t *in, size_t n, const uint8_t (*sks)[32], size_t n_sk, ge_ds *pt, ge_ds *err)
{
    size_t i = 0;
    const char *l;
    size_t ln;
    static const char V1[] = "age-encryption.org/v1";
    if (!next_line(in, n, &i, &l, &ln)) {
        ge_ds_cat(err, "failed to fill whole buffer");
        return ST_AGE_E_HEADER;
    }
    if (!(ln == sizeof V1 - 1 && !memcmp(l, V1, ln))) {
        if (ln >= 19 && !memcmp(l, "age-encryption.org/", 19)) {
            ge_ds_cat(err, "Unknown age format.\nHave you tried upgrading to the latest version?");
        } else {
            ge_ds_cat(err, "Header is invalid");
        }
        return ST_AGE_E_HEADER;
    }
    stanza *st = nullptr;
    size_t nst = 0;
    int rc = ST_AGE_E_HEADER;
    size_t mac_at = 0;
    ge_ds mac = {0};
    for (;;) {
        size_t start = i;
        if (!next_line(in, n, &i, &l, &ln)) {
            ge_ds_cat(err, "failed to fill whole buffer");
            goto out;
        }
        if (ln >= 3 && !memcmp(l, "---", 3)) {
            if (ln != 3 + 1 + 43 || l[3] != ' ' || !st_b64_nopad_decode(l + 4, 43, &mac) || mac.len != 32) {
                ge_ds_cat(err, "Header is invalid");
                goto out;
            }
            mac_at = start + 3;
            break;
        }
        if (!(ln >= 4 && !memcmp(l, "-> ", 3) && vchar_args(l + 3, ln - 3))) {
            ge_ds_cat(err, "Header is invalid");
            goto out;
        }
        stanza *nv = realloc(st, (nst + 1) * sizeof *nv);
        if (!nv) {
            rc = ST_AGE_E_MEM;
            goto out;
        }
        st = nv;
        st[nst] = (stanza){l + 3, ln - 3, {0}};
        ge_ds_catn(&st[nst].body, "", 0);
        nst++;
        /* corps : lignes pleines de 64 caractères, puis une ligne plus courte (vide possible) */
        for (;;) {
            if (!next_line(in, n, &i, &l, &ln)) {
                ge_ds_cat(err, "failed to fill whole buffer");
                goto out;
            }
            if (ln > 64) {
                ge_ds_cat(err, "Header is invalid");
                goto out;
            }
            ge_ds part = {0};
            bool okb = st_b64_nopad_decode(l, ln, &part);
            if (okb) ge_ds_catn(&st[nst - 1].body, part.s ? part.s : "", part.len);
            ge_ds_free(&part);
            if (!okb) {
                ge_ds_cat(err, "Header is invalid");
                goto out;
            }
            if (ln < 64) break;
        }
    }
    if (n - i < 16) {
        ge_ds_cat(err, "failed to fill whole buffer");
        goto out;
    }
    const uint8_t *nonce = in + i;
    i += 16;
    /* Strophes X25519 : un seul argument (32 octets en base64 canonique), corps de 32 octets. */
    uint8_t file_key[16];
    bool found = false;
    rc = ST_AGE_E_KEY;
    for (size_t k = 0; k < nst && !found; k++) {
        const char *a = st[k].line;
        size_t an = st[k].line_n;
        if (!(an >= 7 && !memcmp(a, "X25519", 6) && (an == 6 || a[6] == ' '))) continue;
        ge_ds epk = {0};
        bool valid = an > 7 && !memchr(a + 7, ' ', an - 7) && an - 7 == 43 && st_b64_nopad_decode(a + 7, 43, &epk) &&
                     epk.len == 32 && st[k].body.len == 32;
        if (!valid) {
            ge_ds_free(&epk);
            ge_ds_cat(err, "Header is invalid");
            goto out;
        }
        for (size_t j = 0; j < n_sk && !found; j++) {
            uint8_t pk[32], shared[32], salt[64], wrap[32];
            bool ok = st_age_public(sks[j], pk) && x25519(sks[j], (const uint8_t *)epk.s, shared);
            uint8_t z = 0;
            for (int q = 0; ok && q < 32; q++) z |= shared[q];
            if (ok && z == 0) {
                OPENSSL_cleanse(shared, sizeof shared);
                ge_ds_free(&epk);
                ge_ds_cat(err, "Header is invalid");
                goto out;
            }
            if (ok) {
                memcpy(salt, epk.s, 32);
                memcpy(salt + 32, pk, 32);
                static const uint8_t ZN[12] = {0};
                found = hkdf(salt, 64, "age-encryption.org/v1/X25519", shared, 32, wrap) &&
                        aead(false, wrap, ZN, (const uint8_t *)st[k].body.s, 32, file_key);
            }
            OPENSSL_cleanse(shared, sizeof shared);
            OPENSSL_cleanse(wrap, sizeof wrap);
        }
        ge_ds_free(&epk);
    }
    if (!found) {
        ge_ds_cat(err, "No matching keys found");
        goto out;
    }
    uint8_t mac_key[32], got[32], payload_key[32];
    bool ok = hkdf(nullptr, 0, "header", file_key, 16, mac_key) && hmac(mac_key, 32, in, mac_at, got);
    if (!ok || CRYPTO_memcmp(got, mac.s, 32) != 0) {
        OPENSSL_cleanse(file_key, sizeof file_key);
        OPENSSL_cleanse(mac_key, sizeof mac_key);
        ge_ds_cat(err, "Header MAC is invalid");
        goto out;
    }
    ok = hkdf(nonce, 16, "payload", file_key, 16, payload_key);
    OPENSSL_cleanse(file_key, sizeof file_key);
    OPENSSL_cleanse(mac_key, sizeof mac_key);
    rc = ST_AGE_E_STREAM;
    uint8_t *buf = malloc(CHUNK + 16);
    uint64_t counter = 0;
    bool last_seen = false;
    size_t produced = 0;
    while (ok && buf) {
        size_t m = n - i > CHUNK + 16 ? CHUNK + 16 : n - i;
        if (m == 0) {
            if (!last_seen) {
                ge_ds_cat(err, "age file is truncated");
                ok = false;
            }
            break;
        }
        if (last_seen) {
            /* données après le dernier morceau */
            ge_ds_cat(err, "last chunk has been processed");
            ok = false;
            break;
        }
        bool last = m < CHUNK + 16;
        uint8_t sn[12] = {0};
        for (int q = 0; q < 8; q++) sn[3 + q] = (uint8_t)(counter >> (8 * (7 - q)));
        sn[11] = last ? 1 : 0;
        bool d = aead(false, payload_key, sn, in + i, m, buf);
        if (!d && !last) {
            sn[11] = 1;
            d = aead(false, payload_key, sn, in + i, m, buf);
            last = true;
        }
        if (!d) {
            ge_ds_cat(err, "decryption error");
            ok = false;
            break;
        }
        if (m == 16 && produced > 0) {
            ge_ds_cat(err, "Last STREAM chunk is empty. Please report this, and/or try an older rage version.");
            ok = false;
            break;
        }
        ge_ds_catn(pt, (const char *)buf, m - 16);
        produced += m - 16;
        i += m;
        counter++;
        last_seen = last;
    }
    if (buf) OPENSSL_cleanse(buf, CHUNK + 16);
    free(buf);
    OPENSSL_cleanse(payload_key, sizeof payload_key);
    if (ok && !buf) rc = ST_AGE_E_MEM;
    else if (ok) rc = ST_AGE_OK;
out:
    for (size_t k = 0; k < nst; k++) ge_ds_free(&st[k].body);
    free(st);
    ge_ds_free(&mac);
    return rc;
}

/* ---- Fichier d'identités ----------------------------------------------------------------- */
void st_age_keys_free(uint8_t (*sks)[32], size_t n)
{
    if (sks) OPENSSL_cleanse(sks, n * 32);
    free(sks);
}

bool st_age_identity_file(const char *text, size_t n, uint8_t (**sks)[32], size_t *n_sk, ge_ds *err)
{
    *sks = nullptr;
    *n_sk = 0;
    if (n > (1u << 24)) {
        ge_ds_cat(err, "reader exceeded size limit");
        return false;
    }
    uint8_t(*v)[32] = nullptr;
    size_t k = 0, a = 0, line = 0;
    while (a < n) {
        const char *e = memchr(text + a, '\n', n - a);
        size_t end = e ? (size_t)(e - text) : n;
        size_t ln = end - a;
        if (ln && text[a + ln - 1] == '\r' && e) ln--;
        line++;
        if (!ge_utf8_valid(text + a, ln)) {
            ge_ds_cat(err, "stream did not contain valid UTF-8");
            st_age_keys_free(v, k);
            return false;
        }
        if (ln && text[a] != '#') {
            uint8_t sk[32];
            if (st_age_identity(text + a, ln, sk)) {
                OPENSSL_cleanse(sk, sizeof sk);
                st_ds_printf(err, "identity file contains non-identity data on line %zu", line);
                st_age_keys_free(v, k);
                return false;
            }
            uint8_t(*nv)[32] = realloc(v, (k + 1) * sizeof *nv);
            if (!nv) {
                OPENSSL_cleanse(sk, sizeof sk);
                st_age_keys_free(v, k);
                ge_ds_cat(err, "mémoire épuisée");
                return false;
            }
            v = nv;
            memcpy(v[k++], sk, 32);
            OPENSSL_cleanse(sk, sizeof sk);
        }
        a = end + 1;
    }
    *sks = v;
    *n_sk = k;
    return true;
}
