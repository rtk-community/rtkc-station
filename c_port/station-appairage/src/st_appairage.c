/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de crates/pairing-protocol et des parties sans réseau de pairing.rs et enrollment.rs.
 * Voir st_appairage.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_provenance.h"
#include "station/st_appairage.h"

#include <math.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_keyrot.h"
#include "station/st_serde.h"
#include "station/st_uiauth.h"
#include "station/st_url.h"
#include "../../station/src/st_liaison_sortie.h"
#include "../../station/src/st_util.h"

void st_sha256_hex(const void *p, size_t n, char out[65])
{
    unsigned char h[32];
    unsigned int hn = 0;
    if (EVP_Digest(p, n, h, &hn, EVP_sha256(), nullptr) != 1) memset(h, 0, sizeof h);
    static const char X[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; i++) {
        out[2 * i] = X[h[i] >> 4];
        out[2 * i + 1] = X[h[i] & 15];
    }
    out[64] = 0;
}

static bool is_hex(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* STANDARD.decode, rendu possédé ; faux si refusé. */
static bool b64d(const char *s, size_t n, uint8_t **out, size_t *on)
{
    ge_ds e = {0};
    int r = st_b64_decode(s, n, out, on, &e);
    ge_ds_free(&e);
    return r == 0;
}

/* ---- pairing-protocol --------------------------------------------------------------------- */
bool st_pair_parse_pub(const char *s, size_t n, uint8_t out[32])
{
    if (n < 8 || memcmp(s, "ed25519:", 8) != 0) return false;
    uint8_t *b = nullptr;
    size_t bn = 0;
    if (!b64d(s + 8, n - 8, &b, &bn)) return false;
    bool ok = bn == 32;
    if (ok) memcpy(out, b, 32);
    free(b);
    return ok;
}

static bool nonce_ok(const char *s, size_t n)
{
    uint8_t *b = nullptr;
    size_t bn = 0;
    if (!b64d(s, n, &b, &bn)) return false;
    bool ok = false;
    if (bn == 16) {
        ge_ds e = {0};
        st_b64_encode(&e, b, bn, false);
        ok = !e.oom && e.len == n && memcmp(e.s, s, n) == 0;
        ge_ds_free(&e);
    }
    free(b);
    return ok;
}

bool st_pair_code(const char *fp, size_t fpn, const char *pub, size_t pn, const char *sn, size_t snn, const char *hn,
                  size_t hnn, char out[10], const char **err)
{
    char f[65];
    bool good = false;
    if (fpn == 95) {
        /* split(':') : chaque morceau, deux chiffres hexadécimaux */
        good = true;
        size_t k = 0, part = 0;
        for (size_t i = 0; i <= fpn && good; i++) {
            if (i == fpn || fp[i] == ':') {
                if (part != 2) good = false;
                part = 0;
            } else {
                if (!is_hex((unsigned char)fp[i]) || k >= 64) good = false;
                else f[k++] = fp[i];
                part++;
            }
        }
        good = good && k == 64;
    }
    if (!good && fpn == 64) {
        good = true;
        for (size_t i = 0; i < 64; i++)
            if (!is_hex((unsigned char)fp[i])) good = false;
        if (good) memcpy(f, fp, 64);
    }
    if (!good) {
        *err = "invalid CA fingerprint";
        return false;
    }
    for (size_t i = 0; i < 64; i++)
        if (f[i] >= 'A' && f[i] <= 'F') f[i] = (char)(f[i] - 'A' + 'a');
    f[64] = 0;
    uint8_t k[32];
    if (!st_pair_parse_pub(pub, pn, k)) {
        *err = "invalid station public key";
        return false;
    }
    if (!nonce_ok(sn, snn) || !nonce_ok(hn, hnn)) {
        *err = "invalid nonce";
        return false;
    }
    ge_ds m = {0};
    ge_ds_cat(&m, "rtkc-pairing-v1\n");
    ge_ds_catn(&m, f, 64);
    ge_ds_ch(&m, '\n');
    ge_ds_catn(&m, pub, pn);
    ge_ds_ch(&m, '\n');
    ge_ds_catn(&m, sn, snn);
    ge_ds_ch(&m, '\n');
    ge_ds_catn(&m, hn, hnn);
    unsigned char h[32];
    unsigned int hl = 0;
    bool ok = !m.oom && EVP_Digest(m.s, m.len, h, &hl, EVP_sha256(), nullptr) == 1;
    ge_ds_free(&m);
    if (!ok) {
        *err = "invalid nonce";
        return false;
    }
    uint64_t bits = 0;
    for (size_t i = 0; i < 5; i++) bits = (bits << 8) | h[i];
    static const char CROCKFORD[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    char s[8];
    for (int i = 7, j = 0; i >= 0; i--, j++) s[j] = CROCKFORD[(bits >> (i * 5)) & 31];
    memcpy(out, s, 4);
    out[4] = '-';
    memcpy(out + 5, s + 4, 4);
    out[9] = 0;
    return true;
}

/* HeaderValue::to_str : ASCII visible ou tabulation. */
static bool visible(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 32 && c < 127) || c == '\t')) return false;
    }
    return true;
}

static ge_sv trim_ascii(const char *s, size_t n)
{
    while (n && (*s == ' ' || *s == '\t')) {
        s++;
        n--;
    }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    return (ge_sv){s, n};
}

/* `str::parse::<i64>` */
static bool parse_i64(ge_sv s, int64_t *out)
{
    size_t i = 0;
    bool neg = false;
    if (s.n && (s.p[0] == '+' || s.p[0] == '-')) {
        neg = s.p[0] == '-';
        i = 1;
    }
    if (i == s.n) return false;
    int64_t v = 0;
    for (; i < s.n; i++) {
        unsigned char c = (unsigned char)s.p[i];
        if (c < '0' || c > '9') return false;
        if (ckd_mul(&v, v, 10)) return false;
        if (neg ? ckd_sub(&v, v, (int64_t)(c - '0')) : ckd_add(&v, v, (int64_t)(c - '0'))) return false;
    }
    *out = v;
    return true;
}

static bool ed_verify(const uint8_t *pk, size_t pkn, const void *msg, size_t mn, const uint8_t *sig, size_t sn)
{
    if (pkn != 32 || sn != 64) return false;
    EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pk, 32);
    if (!k) return false;
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    bool ok = c && EVP_DigestVerifyInit(c, nullptr, nullptr, nullptr, k) == 1 &&
              EVP_DigestVerify(c, sig, sn, msg, mn) == 1;
    EVP_MD_CTX_free(c);
    EVP_PKEY_free(k);
    return ok;
}

static void signed_message(ge_ds *m, const char *method, const char *path, int64_t t, const void *body, size_t bn)
{
    char h[65];
    st_sha256_hex(body, bn, h);
    st_ds_printf(m, "rtkc-pairing-v1 %s %s %lld %s", method, path, (long long)t, h);
}

const char *st_pair_verify(const uint8_t *pk, size_t pkn, const char *method, const char *path, const void *body,
                           size_t bn, const char *tv, size_t tvn, const char *sv, size_t svn, int64_t now)
{
    int64_t t;
    if (!tv || !visible(tv, tvn) || !parse_i64(trim_ascii(tv, tvn), &t)) return "X-Pairing-Time absent";
    uint64_t d = now >= t ? (uint64_t)now - (uint64_t)t : (uint64_t)t - (uint64_t)now;
    if (d > 120) return "horloge de la Station décalée de plus de 2 min";
    if (!sv || !visible(sv, svn)) return "X-Pairing-Signature absente";
    ge_sv s = trim_ascii(sv, svn);
    uint8_t *sig = nullptr;
    size_t sn = 0;
    if (!b64d(s.p, s.n, &sig, &sn)) return "X-Pairing-Signature absente";
    ge_ds m = {0};
    signed_message(&m, method, path, t, body, bn);
    bool ok = !m.oom && ed_verify(pk, pkn, m.s, m.len, sig, sn);
    ge_ds_free(&m);
    free(sig);
    return ok ? nullptr : "signature invalide";
}

/* ---- Clé de session ------------------------------------------------------------------------- */
bool st_pair_key_generate(st_pair_key *k) { return RAND_priv_bytes(k->seed, 32) == 1; }

void st_pair_key_clear(st_pair_key *k) { OPENSSL_cleanse(k->seed, sizeof k->seed); }

bool st_pair_key_public(const st_pair_key *k, ge_ds *out)
{
    EVP_PKEY *p = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, k->seed, 32);
    uint8_t pub[32];
    size_t n = 32;
    bool ok = p && EVP_PKEY_get_raw_public_key(p, pub, &n) == 1 && n == 32;
    EVP_PKEY_free(p);
    if (!ok) return false;
    ge_ds_cat(out, "ed25519:");
    st_b64_encode(out, pub, 32, false);
    return !out->oom;
}

bool st_pair_sign(const st_pair_key *k, const char *method, const char *path, int64_t t, const void *body, size_t bn,
                  ge_ds *msg, ge_ds *sig)
{
    signed_message(msg, method, path, t, body, bn);
    if (msg->oom) return false;
    EVP_PKEY *p = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, k->seed, 32);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    uint8_t s[64];
    size_t sn = sizeof s;
    bool ok = p && c && EVP_DigestSignInit(c, nullptr, nullptr, nullptr, p) == 1 &&
              EVP_DigestSign(c, s, &sn, (const unsigned char *)msg->s, msg->len) == 1 && sn == 64;
    EVP_MD_CTX_free(c);
    EVP_PKEY_free(p);
    if (!ok) return false;
    st_b64_encode(sig, s, 64, false);
    return !sig->oom;
}

/* ---- Session ----------------------------------------------------------------------------- */
static bool str_of(const sj *v, const char *k, const char **p, size_t *n)
{
    const sj *x = v && v->kind == SJ_OBJ ? sj_get(v, k) : nullptr;
    return x && sj_as_str(x, p, n);
}

static sj *take_chars(const char *p, size_t n, size_t k)
{
    ge_sv s = ge_sv_take_chars((ge_sv){p, n}, k);
    return sj_strn(s.p, s.n);
}

sj *st_pair_decision(const sj *v)
{
    sj *o = sj_obj();
    static const char *K[] = {"decided_by", "reason", "decided_at", "message"};
    for (size_t i = 0; o && i < 4; i++) {
        const char *p;
        size_t n;
        sj *x;
        if (!str_of(v, K[i], &p, &n))
            x = sj_null();
        else if (i == 0) {
            ge_sv s = ge_sv_take_chars((ge_sv){p, n}, 300);
            x = (ge_sv_eq(s, "admin") || ge_sv_eq(s, "auto")) ? sj_strn(s.p, s.n) : sj_null();
        } else
            x = take_chars(p, n, 300);
        if (!x || !sj_set(o, K[i], x)) {
            sj_free(o);
            return nullptr;
        }
    }
    return o;
}

static bool has_unicode_ws(const char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t k = gc_utf8_decode((const uint8_t *)p + i, n - i, &cp);
        if (!k) return false;
        if (gc_is_unicode_whitespace(cp)) return true;
        i += k;
    }
    return false;
}

bool st_pair_token_ok(const char *t, size_t n)
{
    return n >= 4 && memcmp(t, "st1.", 4) == 0 && n <= 4096 && !has_unicode_ws(t, n);
}

static bool mountpoint_valid(const char *m, size_t n, bool dots)
{
    if (n == 0 || n > 100) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)m[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              c == '_' || c == '-' || (dots && c == '.')))
            return false;
    }
    return true;
}

bool st_pair_mountpoint_ok(const char *m, size_t n) { return mountpoint_valid(m, n, false); }

void st_pair_binding_free(st_pair_binding *b)
{
    if (!b) return;
    free(b->url);
    free(b->mountpoint);
    if (b->token) OPENSSL_cleanse(b->token, strlen(b->token));
    free(b->token);
    free(b->ca_pem);
    free(b->update_signing_key);
    for (size_t i = 0; i < b->n_bases; i++) {
        st_pair_base *x = &b->bases[i];
        free(x->pipeline);
        free(x->mountpoint);
        if (x->token) OPENSSL_cleanse(x->token, strlen(x->token));
        free(x->token);
        free(x->source_user);
        if (x->source_password) OPENSSL_cleanse(x->source_password, strlen(x->source_password));
        free(x->source_password);
    }
    free(b->bases);
    *b = (st_pair_binding){0};
}

static bool eq_c(const char *p, size_t n, const char *s) { return n == strlen(s) && memcmp(p, s, n) == 0; }

int st_pair_read_reply(bool durable, const sj *v, const char *code, const char *ca, const char *origin, char **state, sj **meta,
                       bool *has_binding, st_pair_binding *b, const char **err)
{
    static const char INC[] = "réponse d'appairage incomplète";
    *state = nullptr;
    *meta = nullptr;
    *has_binding = false;
    *b = (st_pair_binding){0};
    const char *p;
    size_t n;
    if (!str_of(v, "state", &p, &n)) return *err = INC, -1;
    static const char *ST[] = {"pending", "accepted", "refused", "expired", "done", "cancelled"};
    bool known = false;
    for (size_t i = 0; i < 6; i++) known |= eq_c(p, n, ST[i]);
    if (!known) return *err = "état d'appairage inconnu", -1;
    bool accepted = eq_c(p, n, "accepted");
    char *st = st_strndup(p, n);
    sj *m = st_pair_decision(v);
    if (!st || !m) goto oom;
    if (!accepted) {
        *state = st;
        *meta = m;
        return 0;
    }
    const char *why = nullptr;
    const sj *h;
    const char *tp, *mp, *kp;
    size_t tn, mn, kn;
    uint8_t kb[32];
    if (!str_of(v, "code", &p, &n)) why = INC;
    else if (!eq_c(p, n, code)) why = "code d'appairage modifié";
    else if (!(h = sj_get(v, "hub"))) why = "liaison absente";
    else if (!str_of(h, "ca_pem", &p, &n)) why = INC;
    else if (!eq_c(p, n, ca)) why = "AC modifiée";
    else if (!str_of(h, "update_signing_key", &kp, &kn)) why = INC;
    else if (!st_pair_parse_pub(kp, kn, kb)) why = "clé de publication invalide";
    else if (!str_of(h, "token", &tp, &tn)) why = INC;
    else if (!st_pair_token_ok(tp, tn)) why = "jeton invalide";
    else if (!str_of(h, "mountpoint", &mp, &mn)) why = INC;
    else if (!mountpoint_valid(mp, mn, durable)) why = "point de montage invalide";
    if (why) {
        free(st);
        sj_free(m);
        return *err = why, -1;
    }
    const sj *bs = h->kind == SJ_OBJ ? sj_get(h, "bases") : nullptr;
    size_t nb = bs && bs->kind == SJ_ARR ? bs->a.n : 0;
    if (nb > 16) nb = 16;
    b->bases = calloc(nb ? nb : 1, sizeof *b->bases);
    if (!b->bases) goto oom;
    for (size_t i = 0; i < nb; i++) {
        const sj *x = bs->a.v[i];
        const char *xm, *xt;
        size_t xmn, xtn;
        if (!str_of(x, "mountpoint", &xm, &xmn)) why = INC;
        else if (!mountpoint_valid(xm, xmn, durable)) why = "point de montage invalide";
        else if (!str_of(x, "token", &xt, &xtn)) why = INC;
        else if (!st_pair_token_ok(xt, xtn)) why = "jeton invalide";
        if (why) {
            st_pair_binding_free(b);
            free(st);
            sj_free(m);
            return *err = why, -1;
        }
        st_pair_base *l = &b->bases[b->n_bases++];
        const char *u, *pw, *pl;
        size_t un, pwn, pln;
        if (str_of(x, "source_user", &u, &un) && str_of(x, "source_password", &pw, &pwn) && un && un <= 100 && pwn &&
            pwn <= 200 && !has_unicode_ws(u, un) && !has_unicode_ws(pw, pwn)) {
            l->source_user = st_strndup(u, un);
            l->source_password = st_strndup(pw, pwn);
            if (!l->source_user || !l->source_password) goto oom;
        }
        if (str_of(x, "pipeline", &pl, &pln) && !(l->pipeline = st_strndup(pl, pln))) goto oom;
        l->mountpoint = st_strndup(xm, xmn);
        l->token = st_strndup(xt, xtn);
        if (!l->mountpoint || !l->token) goto oom;
    }
    if (b->n_bases == 0) {
        st_pair_base *l = &b->bases[b->n_bases++];
        l->mountpoint = st_strndup(mp, mn);
        l->token = st_strndup(tp, tn);
        if (!l->mountpoint || !l->token) goto oom;
    }
    const sj *cp = sj_get(h, "caster_port");
    uint64_t port;
    b->caster_port = cp && cp->kind == SJ_U64 && sj_as_u64(cp, &port) && port > 0 && port <= 65535 ? (uint16_t)port : 2101;
    b->url = st_strdup(origin);
    b->mountpoint = st_strndup(mp, mn);
    b->token = st_strndup(tp, tn);
    b->ca_pem = st_strdup(ca);
    b->update_signing_key = st_strndup(kp, kn);
    if (!b->url || !b->mountpoint || !b->token || !b->ca_pem || !b->update_signing_key) goto oom;
    *state = st;
    *meta = m;
    *has_binding = true;
    return 0;
oom:
    st_pair_binding_free(b);
    free(st);
    sj_free(m);
    return -2;
}

int st_pair_poll_reply(const sj *v, const char *code, const char *ca, const char *origin, char **state, sj **meta,
                       bool *bound, st_pair_binding *b, const char **err)
{
    return st_pair_read_reply(false, v, code, ca, origin, state, meta, bound, b, err);
}

void st_pair_explain(const char *all, const char **code, ge_ds *msg, bool *retry)
{
#define HAS(s) (strstr(all, (s)) != nullptr)
    if (HAS("hub injoignable")) {
        *code = "hub_unreachable";
        ge_ds_cat(msg, "Le hub ne répond pas à cette adresse. Vérifier l'adresse et le port (souvent 8443), que le hub "
                       "est allumé et que la station est sur le même réseau ou le même tunnel que lui.");
        *retry = true;
        return;
    }
    if (HAS("certificat") || HAS("AC ") || HAS("empreinte")) {
        *code = "hub_certificate";
        ge_ds_cat(msg, "Le hub a répondu, mais son certificat ne correspond pas à l'adresse saisie. Utiliser l'adresse "
                       "exacte indiquée par le hub (le nom ou l'adresse IP de son certificat).");
        *retry = true;
        return;
    }
    if (HAS("code du hub ne correspond pas")) {
        *code = "hub_code_mismatch";
        ge_ds_cat(msg, "Le code renvoyé par le hub n'est pas celui de cette station : demande abandonnée par sécurité. "
                       "Réessayer ; si cela se répète, un appareil s'intercale peut-être entre la station et le hub.");
        *retry = true;
        return;
    }
    const char *h = strstr(all, "HTTP ");
    if (h) {
        h += 5;
        /* split("HTTP ").nth(1) s'arrête au « HTTP » suivant ; get(..3) : trois octets entiers */
        const char *next = strstr(h, "HTTP ");
        size_t len = next ? (size_t)(next - h) : strlen(h);
        bool boundary = len == 3 || (len > 3 && ((unsigned char)h[3] & 0xC0) != 0x80);
        if (len >= 3 && boundary) {
            if (memcmp(h, "404", 3) == 0 || memcmp(h, "405", 3) == 0) {
                *code = "hub_not_found";
                st_ds_printf(msg, "Un serveur répond à cette adresse, mais ce n'est pas un %s (ou sa version "
                                  "est trop ancienne). Vérifier le port : le hub écoute en général sur 8443.", st_prov_texte("Hub de RTK Community", "RTKC Hub"));
                *retry = false;
            } else if (memcmp(h, "429", 3) == 0) {
                *code = "hub_busy";
                ge_ds_cat(msg, "Le hub reçoit trop de demandes pour l'instant : réessayer dans une minute.");
                *retry = true;
            } else if (memcmp(h, "403", 3) == 0) {
                *code = "hub_refused";
                ge_ds_cat(msg, "Le hub n'accepte pas de demande d'appairage pour l'instant : demander à son "
                               "administrateur d'ouvrir l'appairage des stations.");
                *retry = true;
            } else {
                *code = "hub_refused";
                ge_ds_cat(msg, "Le hub a refusé la demande (erreur ");
                ge_ds_catn(msg, h, 3);
                ge_ds_cat(msg, "). Réessayer dans un moment ; si cela se répète, prévenir l'administrateur du hub.");
                *retry = true;
            }
            return;
        }
    }
    if (HAS("illisible") || HAS("incomplète") || HAS("trop grande")) {
        *code = "hub_not_found";
        st_ds_printf(msg, "Un serveur répond à cette adresse, mais pas comme un %s. Vérifier l'adresse et le "
                          "port.", st_prov_texte("Hub de RTK Community", "RTKC Hub"));
        *retry = false;
        return;
    }
    *code = "pairing_failed";
    ge_ds_cat(msg, "La demande n'a pas pu être ouverte. Réessayer dans un moment ; le détail est dans le journal de "
                   "la station.");
    *retry = true;
#undef HAS
}

/* ---- Configuration -------------------------------------------------------------------------- */
static void propose(ge_ds *d, const st_pipeline *p, bool durable)
{
    const char *raw = nullptr;
    for (size_t i = 0; i < p->n_outputs && !raw; i++)
        if (p->outputs[i].kind == ST_OUT_NTRIP) raw = p->outputs[i].mountpoint ? p->outputs[i].mountpoint : "";
    ge_ds up = {0};
    if (!raw) {
        for (const char *s = p->id; *s; s++) ge_ds_ch(&up, (*s >= 'a' && *s <= 'z') ? (char)(*s - 32) : *s);
        raw = up.s ? up.s : "";
    }
    size_t n = strlen(raw), i = 0, k = 0, start = d->len;
    while (i < n && k < 100) {
        uint32_t cp;
        size_t l = gc_utf8_decode((const uint8_t *)raw + i, n - i, &cp);
        if (!l) l = 1;
        unsigned char c = (unsigned char)raw[i];
        bool keep = l == 1 && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                               c == '_' || c == '-' || (durable && c == '.'));
        ge_ds_ch(d, keep ? (char)c : '-');
        i += l;
        k++;
    }
    if (d->len == start) ge_ds_cat(d, "BASE");
    ge_ds_free(&up);
}

void st_pair_proposed_mountpoint(ge_ds *d, const st_pipeline *p) { propose(d, p, false); }

static const st_pipeline *find_pipe(const st_config *cfg, const char *id)
{
    for (size_t i = 0; i < cfg->n_pipelines; i++)
        if (strcmp(cfg->pipelines[i].id, id) == 0) return &cfg->pipelines[i];
    return nullptr;
}

sj *st_pair_proposals(const st_config *cfg, char *const *ids, size_t n, bool durable)
{
    const st_pipeline *p = n ? find_pipe(cfg, ids[0]) : nullptr;
    double e[3];
    bool has = p && p->has_station && st_station_position_ecef(&p->station, e);
    sj *v = sj_obj(), *rx = sj_arr(), *mounts = sj_arr();
    ge_ds *ms = calloc(n ? n : 1, sizeof *ms);
    bool ok = v && rx && mounts && ms;
    if (ok && has) {
        gc_llh l = gc_ecef_to_llh((gc_ecef){e[0], e[1], e[2]});
        ok = sj_set(v, "lat", sj_f64(round(l.lat * 100.0) / 100.0)) && sj_set(v, "lon", sj_f64(round(l.lon * 100.0) / 100.0));
    } else if (ok) {
        ok = sj_set(v, "lat", sj_null()) && sj_set(v, "lon", sj_null());
    }
    for (size_t i = 0; ok && i < n; i++) {
        const st_pipeline *q = find_pipe(cfg, ids[i]);
        if (q) {
            const char *r = q->has_station && q->station.receiver ? q->station.receiver : q->id;
            ok = sj_push(rx, sj_str(r));
        }
    }
    for (size_t i = 0; ok && i < n; i++) {
        const st_pipeline *q = find_pipe(cfg, ids[i]);
        if (q) propose(&ms[i], q, durable);
        for (size_t j = 0; j < i; j++)
            if (ms[j].len == ms[i].len && (ms[i].len == 0 || memcmp(ms[j].s, ms[i].s, ms[i].len) == 0)) {
                st_ds_printf(&ms[i], "-%zu", i + 1);
                break;
            }
        ok = !ms[i].oom && sj_push(mounts, sj_strn(ms[i].s ? ms[i].s : "", ms[i].len));
    }
    for (size_t i = 0; ms && i < n; i++) ge_ds_free(&ms[i]);
    free(ms);
    ok = ok && sj_set(v, "receivers", rx);
    if (!ok) sj_free(rx);
    rx = nullptr;
    ok = ok && sj_set(v, "mountpoints", mounts);
    if (!ok) sj_free(mounts);
    mounts = nullptr;
    if (ok && (durable || n > 1)) {
        sj *a = sj_arr();
        for (size_t i = 0; a && i < n; i++)
            if (!sj_push(a, sj_str(ids[i]))) {
                sj_free(a);
                a = nullptr;
            }
        ok = a && sj_set(v, "pipelines", a);
    }
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

sj *st_pair_request_extra(const st_config *cfg, char *const *ids, size_t n)
{
    return st_pair_proposals(cfg, ids, n, false);
}

bool st_config_fingerprint(const st_config *cfg, char out[65])
{
    ge_ds d = {0};
    st_config_json(&d, cfg);
    bool ok = !d.oom;
    if (ok) st_sha256_hex(d.s ? d.s : "", d.len, out);
    ge_ds_free(&d);
    return ok;
}

void st_hub_paired_free(st_hub_paired *p)
{
    if (!p) return;
    free(p->pipeline);
    free(p->url);
    if (p->token) OPENSSL_cleanse(p->token, strlen(p->token));
    free(p->token);
    free(p->ca_pem);
    free(p->signing_key);
    free(p->expected_config);
    for (size_t i = 0; i < p->n_more; i++) {
        free(p->more_id[i]);
        if (p->more_token[i]) OPENSSL_cleanse(p->more_token[i], strlen(p->more_token[i]));
        free(p->more_token[i]);
    }
    free(p->more_id);
    free(p->more_token);
    for (size_t i = 0; i < p->n_casters; i++) {
        st_hub_caster *c = &p->casters[i];
        free(c->pipeline);
        free(c->host);
        free(c->mountpoint);
        free(c->user);
        if (c->password) OPENSSL_cleanse(c->password, strlen(c->password));
        free(c->password);
    }
    free(p->casters);
    *p = (st_hub_paired){0};
}

static int paired_change(const st_config *cfg, st_mode edition_mode, char *const *pipelines, size_t np, bool replace,
                         const char *expected, const st_pair_binding *b, st_hub_paired *out, bool local)
{
    *out = (st_hub_paired){0};
    size_t nl = b->n_bases;
    const char **ids = calloc(nl ? nl : 1, sizeof *ids);
    if (!ids) return -2;
    for (size_t i = 0; i < nl; i++) {
        const char *pl = b->bases[i].pipeline, *id = nullptr;
        if (pl) {
            for (size_t j = 0; j < np; j++)
                if (strcmp(pipelines[j], pl) == 0) id = pipelines[j];
        } else if (i == 0 && np) {
            id = pipelines[0];
        }
        for (size_t j = 0; id && j < i; j++)
            if (strcmp(ids[j], id) == 0) id = nullptr;
        if (!id) {
            free(ids);
            return 0;
        }
        ids[i] = id;
    }
    /* hôte de l'adresse (crochets d'IPv6 retirés) */
    st_url u;
    ge_sv hs;
    if (st_url_parse(b->url, strlen(b->url), &u) != ST_URL_OK) {
        free(ids);
        return 0;
    }
    if (!st_url_host_str(&u, &hs)) {
        st_url_free(&u);
        free(ids);
        return 0;
    }
    while (hs.n && hs.p[0] == '[') {
        hs.p++;
        hs.n--;
    }
    while (hs.n && hs.p[hs.n - 1] == ']') hs.n--;
    char *host = st_strndup(hs.p, hs.n);
    st_url_free(&u);
    if (!host) {
        free(ids);
        return -2;
    }
    st_mode mode = st_config_mode(cfg, edition_mode);
    bool simple = mode == ST_MODE_SIMPLE;
    out->casters = calloc(nl ? nl : 1, sizeof *out->casters);
    out->more_id = calloc(nl ? nl : 1, sizeof *out->more_id);
    out->more_token = calloc(nl ? nl : 1, sizeof *out->more_token);
    if (!out->casters || !out->more_id || !out->more_token) goto oom;
    for (size_t i = 0; i < nl; i++) {
        const st_pair_base *l = &b->bases[i];
        if (!l->source_user) continue;
        const st_pipeline *p = find_pipe(cfg, ids[i]);
        if (!p) continue;
        bool same = false;
        size_t n = 0;
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_output *o = &p->outputs[j];
            if (o->kind != ST_OUT_NTRIP) continue;
            n++;
            if (o->host && strcmp(o->host, host) == 0 && o->port == b->caster_port && o->mountpoint &&
                strcmp(o->mountpoint, l->mountpoint) == 0)
                same = true;
        }
        if (simple && !same && n >= ST_MAX_STATION_OUTPUTS && local && replace) {
            int found = st_previous_caster(cfg, p, host, b->caster_port, l->mountpoint, nullptr);
            if (found == -2) goto oom;
            if (found < 0) goto invalid;
            same = found != 0;
        }
        if (simple && !same && n >= ST_MAX_STATION_OUTPUTS) {
            fprintf(stderr, "%s : sortie vers le caster du hub non ajoutée (trois casters déjà)\n", ids[i]);
            continue;
        }
        st_hub_caster *c = &out->casters[out->n_casters++];
        *c = (st_hub_caster){st_strdup(ids[i]), st_strdup(host), b->caster_port, st_strdup(l->mountpoint),
                             st_strdup(l->source_user), st_strdup(l->source_password)};
        if (!c->pipeline || !c->host || !c->mountpoint || !c->user || !c->password) goto oom;
    }
    if (nl == 0) goto invalid;
    out->pipeline = st_strdup(ids[0]);
    out->url = st_strdup(b->url);
    out->token = st_strdup(b->bases[0].token);
    out->ca_pem = st_strdup(b->ca_pem);
    out->signing_key = st_strdup(b->update_signing_key);
    out->replace = replace;
    out->local_identity = local;
    out->expected_config = st_strdup(expected);
    if (!out->pipeline || !out->url || !out->token || !out->ca_pem || !out->signing_key || !out->expected_config)
        goto oom;
    for (size_t i = 1; i < nl; i++) {
        out->more_id[out->n_more] = st_strdup(ids[i]);
        out->more_token[out->n_more] = st_strdup(b->bases[i].token);
        out->n_more++;
        if (!out->more_id[out->n_more - 1] || !out->more_token[out->n_more - 1]) goto oom;
    }
    free(host);
    free(ids);
    return 1;
invalid:
    free(host);
    free(ids);
    st_hub_paired_free(out);
    return 0;
oom:
    free(host);
    free(ids);
    st_hub_paired_free(out);
    return -2;
}

int st_pair_paired_change(const st_config *cfg, st_mode edition_mode, char *const *pipelines, size_t np, bool replace,
                          const char *expected, const st_pair_binding *b, st_hub_paired *out)
{
    return paired_change(cfg, edition_mode, pipelines, np, replace, expected, b, out, false);
}

int st_pair_paired_local(const st_config *cfg, st_mode edition_mode, char *const *pipelines, size_t np, bool replace,
                         const char *expected, const st_pair_binding *b, st_hub_paired *out)
{
    return paired_change(cfg, edition_mode, pipelines, np, replace, expected, b, out, true);
}

/* ---- enrollment.rs ----------------------------------------------------------------------- */
static const sf_field INV[] = {
    {"id", SF_STRING, false},  {"station_id", SF_STRING, false}, {"pipeline", SF_STRING, false},
    {"mountpoint", SF_STRING, false}, {"url", SF_STRING, false}, {"ca_pem", SF_STRING, false},
    {"secret", SF_STRING, false},
};

int st_invitation_parse(const char *text, size_t n, st_invitation *out)
{
    *out = (st_invitation){0};
    sf_value v[7] = {0};
    ge_ds m = {0};
    int r = st_serde_struct_deny(text, n, "Invitation", INV, 7, v, &m);
    ge_ds_free(&m);
    if (r < 0) return -2;
    if (r > 0) return 1;
    char **f[7] = {&out->id, &out->station_id, &out->pipeline, &out->mountpoint, &out->url, &out->ca_pem, &out->secret};
    for (size_t i = 0; i < 7; i++) {
        *f[i] = v[i].s;
        v[i].s = nullptr;
    }
    st_serde_values_free(v, 7);
    return 0;
}

void st_invitation_free(st_invitation *i)
{
    if (!i) return;
    if (i->secret) OPENSSL_cleanse(i->secret, strlen(i->secret));
    char *f[7] = {i->id, i->station_id, i->pipeline, i->mountpoint, i->url, i->ca_pem, i->secret};
    for (size_t k = 0; k < 7; k++) free(f[k]);
    *i = (st_invitation){0};
}

bool st_enroll_identifier(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n > 80) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

bool st_invitation_hash(const st_invitation *i, char out[65])
{
    sj *o = sj_obj();
    const char *k[7] = {"id", "station_id", "pipeline", "mountpoint", "url", "ca_pem", "secret"};
    const char *v[7] = {i->id, i->station_id, i->pipeline, i->mountpoint, i->url, i->ca_pem, i->secret};
    bool ok = o != nullptr;
    for (size_t j = 0; ok && j < 7; j++) ok = sj_set(o, k[j], sj_str(v[j]));
    ge_ds d = {0};
    if (ok) st_update_canonical(&d, o);
    ok = ok && !d.oom;
    if (ok) st_sha256_hex(d.s ? d.s : "", d.len, out);
    if (d.s) OPENSSL_cleanse(d.s, d.len);
    ge_ds_free(&d);
    sj_free(o);
    return ok;
}

static bool val_is(const sj *v, const char *k, const char *s)
{
    const char *p;
    size_t n;
    return str_of(v, k, &p, &n) && eq_c(p, n, s);
}

const char *st_enroll_claim_check(const sj *r, const st_invitation *i, sj **binding)
{
    *binding = nullptr;
    if (!(val_is(r, "state", "claimed") && val_is(r, "station_id", i->station_id) && val_is(r, "invitation_id", i->id)))
        return "identité de reçu invalide";
    const sj *b = sj_get(r, "hub");
    if (!(val_is(b, "mountpoint", i->mountpoint) && val_is(b, "ca_pem", i->ca_pem)))
        return "autorité ou point de montage modifié";
    const char *p;
    size_t n;
    bool key = false;
    if (str_of(b, "update_signing_key", &p, &n) && n == 52 && memcmp(p, "ed25519:", 8) == 0) {
        uint8_t *d = nullptr;
        size_t dn = 0;
        key = b64d(p + 8, n - 8, &d, &dn) && dn == 32;
        free(d);
    }
    if (!key) return "clé de publication invalide";
    if (!(str_of(b, "token", &p, &n) && st_pair_token_ok(p, n))) return "jeton invalide";
    *binding = sj_clone(b);
    return *binding ? nullptr : "mémoire épuisée";
}

void st_uuid_v4(char out[37])
{
    uint8_t r[16];
    if (RAND_bytes(r, 16) != 1) memset(r, 0, 16);
    r[6] = (uint8_t)((r[6] & 0x0f) | 0x40);
    r[8] = (uint8_t)((r[8] & 0x3f) | 0x80);
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3],
             r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
}
