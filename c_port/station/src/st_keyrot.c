/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de key_rotation.rs, update.rs (canonical, verify), key_rotation_state.rs,
 * key_rotation_journal.rs et de l'analyse relâchée de chrono (voir st_keyrot.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_keyrot.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/evp.h>

#include "station/st_intent.h"
#include "station/st_url.h"
#include "station/st_valid.h"
#include "st_util.h"

/* ---- chrono 0.4.45 : DateTime<Utc>::from_str ----------------------------------------------- */
#define E_RANGE "input is out of range"
#define E_IMPOSSIBLE "no possible date and time matching input"
#define E_NOT_ENOUGH "input is not enough for unique date and time"
#define E_INVALID "input contains invalid characters"
#define E_SHORT "premature end of input"
#define E_LONG "trailing input"

typedef struct {
    const char *p;
    size_t n;
} cs;

static bool uws(uint32_t c)
{
    return (c >= 9 && c <= 13) || c == ' ' || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

static void trim_start(cs *s)
{
    while (s->n) {
        uint32_t c;
        size_t l;
        if (!ge_sv_first_char((ge_sv){s->p, s->n}, &c, &l) || !uws(c)) return;
        s->p += l;
        s->n -= l;
    }
}

static const char *number(cs *s, size_t min, size_t max, int64_t *out)
{
    if (s->n < min) return E_SHORT;
    int64_t v = 0;
    size_t i = 0;
    for (; i < s->n && i < max; i++) {
        unsigned char c = (unsigned char)s->p[i];
        if (c < '0' || c > '9') {
            if (i < min) return E_INVALID;
            break;
        }
        if (ckd_mul(&v, v, 10) || ckd_add(&v, v, c - '0')) return E_RANGE;
    }
    s->p += i;
    s->n -= i;
    *out = v;
    return nullptr;
}

static const char *literal(cs *s, char c)
{
    if (s->n < 1) return E_SHORT;
    if (s->p[0] != c) return E_INVALID;
    s->p++;
    s->n--;
    return nullptr;
}

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

const char *st_chrono_parse_utc(const char *str, size_t len, st_utc *out)
{
    cs s = {str, len};
    const char *e;
    int64_t year, month, day, hour, minute, second, nano = -1;
    /* Année (signée : sans signe, 4 chiffres au plus). */
    trim_start(&s);
    if (s.n && (s.p[0] == '-' || s.p[0] == '+')) {
        bool neg = s.p[0] == '-';
        s.p++;
        s.n--;
        if ((e = number(&s, 1, SIZE_MAX, &year))) return e;
        if (neg) year = -year;
    } else if ((e = number(&s, 1, 4, &year))) {
        return e;
    }
    if (year < INT32_MIN || year > INT32_MAX) return E_RANGE;
    trim_start(&s);
    if ((e = literal(&s, '-'))) return e;
    trim_start(&s);
    if ((e = number(&s, 1, 2, &month))) return e;
    if (month < 1 || month > 12) return E_RANGE;
    trim_start(&s);
    if ((e = literal(&s, '-'))) return e;
    trim_start(&s);
    if ((e = number(&s, 1, 2, &day))) return e;
    if (day < 1 || day > 31) return E_RANGE;
    if (!s.n) return E_SHORT;
    if (s.p[0] != 't' && s.p[0] != 'T' && s.p[0] != ' ') return E_INVALID;
    s.p++;
    s.n--;
    trim_start(&s);
    if ((e = number(&s, 1, 2, &hour))) return e;
    if (hour > 23) return E_RANGE;
    trim_start(&s);
    if ((e = literal(&s, ':'))) return e;
    trim_start(&s);
    if ((e = number(&s, 1, 2, &minute))) return e;
    if (minute > 59) return E_RANGE;
    trim_start(&s);
    if ((e = literal(&s, ':'))) return e;
    trim_start(&s);
    if ((e = number(&s, 1, 2, &second))) return e;
    if (second > 60) return E_RANGE;
    if (s.n && s.p[0] == '.') {
        s.p++;
        s.n--;
        size_t before = s.n;
        int64_t v;
        if ((e = number(&s, 1, 9, &v))) return e;
        static const int64_t SCALE[10] = {0, 100000000, 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1};
        nano = v * SCALE[before - s.n];
        while (s.n && s.p[0] >= '0' && s.p[0] <= '9') {
            s.p++;
            s.n--;
        }
    }
    trim_start(&s);
    trim_start(&s);
    int64_t offset;
    if (s.n >= 3 && (s.p[0] | 32) == 'u' && (s.p[1] | 32) == 't' && (s.p[2] | 32) == 'c') {
        s.p += 3;
        s.n -= 3;
        offset = 0;
    } else if (s.n && (s.p[0] == 'Z' || s.p[0] == 'z')) {
        s.p++;
        s.n--;
        offset = 0;
    } else {
        bool neg;
        if (!s.n) return E_SHORT;
        if (s.p[0] == '+') {
            neg = false;
            s.p++;
            s.n--;
        } else if (s.p[0] == '-') {
            neg = true;
            s.p++;
            s.n--;
        } else if (s.n >= 3 && !memcmp(s.p, "\xE2\x88\x92", 3)) {
            neg = true;
            s.p += 3;
            s.n -= 3;
        } else {
            return E_INVALID;
        }
        if (s.n < 2) return E_SHORT;
        if (!(s.p[0] >= '0' && s.p[0] <= '9' && s.p[1] >= '0' && s.p[1] <= '9')) return E_INVALID;
        int64_t h = (s.p[0] - '0') * 10 + (s.p[1] - '0');
        s.p += 2;
        s.n -= 2;
        for (;;) {
            if (s.n && s.p[0] == ':') {
                s.p++;
                s.n--;
                continue;
            }
            uint32_t c;
            size_t l;
            if (s.n && ge_sv_first_char((ge_sv){s.p, s.n}, &c, &l) && uws(c)) {
                s.p += l;
                s.n -= l;
                continue;
            }
            break;
        }
        if (s.n < 2) return E_SHORT;
        unsigned char m1 = (unsigned char)s.p[0], m2 = (unsigned char)s.p[1];
        int64_t m;
        if (m1 >= '0' && m1 <= '5' && m2 >= '0' && m2 <= '9')
            m = (m1 - '0') * 10 + (m2 - '0');
        else if (m1 >= '6' && m1 <= '9' && m2 >= '0' && m2 <= '9')
            return E_RANGE;
        else
            return E_INVALID;
        s.p += 2;
        s.n -= 2;
        offset = h * 3600 + m * 60;
        if (neg) offset = -offset;
    }
    trim_start(&s);
    if (s.n) return E_LONG;
    /* to_datetime */
    static const unsigned MDAYS[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const int64_t MAX_YEAR = (INT32_MAX >> 13) - 1, MIN_YEAR = (INT32_MIN >> 13) + 1;
    bool date_ok = year >= MIN_YEAR && year <= MAX_YEAR &&
                   (uint64_t)day <= MDAYS[month - 1] + (month == 2 && leap(year) ? 1u : 0u);
    if (!date_ok) return E_RANGE;
    int64_t sec = second, ns = 0;
    if (second == 60) {
        sec = 59;
        ns = 1000000000;
    }
    if (nano >= 0) ns += nano;
    if (ns >= 2000000000 || (ns >= 1000000000 && sec != 59)) return E_RANGE;
    /* horodate : une seconde intercalaire (:60) vaut 59,999999999, fraction ignorée. */
    if (ns >= 1000000000) ns = 999999999;
    if (offset <= -86400 || offset >= 86400) return E_RANGE;
    int64_t days = days_from_civil(year, (unsigned)month, (unsigned)day);
    int64_t local = days * 86400 + hour * 3600 + minute * 60 + sec;
    int64_t utc = local - offset;
    /* checked_sub_offset : la date UTC doit rester dans [MIN, MAX]. */
    int64_t dmin = days_from_civil(MIN_YEAR, 1, 1), dmax = days_from_civil(MAX_YEAR, 12, 31);
    int64_t ud = utc >= 0 ? utc / 86400 : -((-utc + 86399) / 86400);
    if (ud < dmin || ud > dmax) return E_IMPOSSIBLE;
    out->secs = utc;
    out->nanos = (uint32_t)ns;
    return nullptr;
}

static int utc_cmp(st_utc a, st_utc b)
{
    if (a.secs != b.secs) return a.secs < b.secs ? -1 : 1;
    return a.nanos < b.nanos ? -1 : a.nanos > b.nanos;
}

/* ---- update.rs ---------------------------------------------------------------------------- */
void st_update_canonical(ge_ds *d, const sj *v) { sj_write(d, v); }

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* « ed25519: » + base64 STANDARD canonique (remplissage exigé, bits de fin nuls). */
static bool decode_key(const char *s, size_t len, uint8_t *out, size_t cap, size_t *n)
{
    if (len < 8 || memcmp(s, "ed25519:", 8) != 0) return false;
    s += 8;
    len -= 8;
    if (len % 4) return false;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 4) {
        int v[4];
        int pad = 0;
        for (int k = 0; k < 4; k++) {
            char c = s[i + k];
            if (c == '=') {
                if (i + 4 != len || k < 2) return false;
                v[k] = 0;
                pad++;
            } else {
                if (pad) return false;
                v[k] = b64v((unsigned char)c);
                if (v[k] < 0) return false;
            }
        }
        uint32_t w = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
        size_t nb = 3 - (size_t)pad;
        if (pad == 2 && (v[1] & 15)) return false;
        if (pad == 1 && (v[2] & 3)) return false;
        if (o + nb > cap) return false;
        for (size_t k = 0; k < nb; k++) out[o++] = (uint8_t)(w >> (16 - 8 * k));
    }
    *n = o;
    return true;
}

bool st_update_verify(const char *public_key, size_t kn, const sj *manifest, const char *signature, size_t gn)
{
    uint8_t pk[64], sig[96];
    size_t pn, sn;
    if (!decode_key(public_key, kn, pk, sizeof pk, &pn) || !decode_key(signature, gn, sig, sizeof sig, &sn)) return false;
    if (pn != 32 || sn != 64) return false;
    ge_ds m = {0};
    sj_write(&m, manifest ? manifest : &(sj){.kind = SJ_NULL});
    if (m.oom) return false;
    EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pk, 32);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = k && ctx && EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, k) == 1 &&
              EVP_DigestVerify(ctx, sig, 64, (const unsigned char *)(m.s ? m.s : ""), m.len) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(k);
    ge_ds_free(&m);
    return ok;
}

/* ---- key_rotation::audit ------------------------------------------------------------------ */
void st_candidate_free(st_candidate *c)
{
    free(c->key);
    *c = (st_candidate){0};
}

static int kerr(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return err->oom ? -2 : -1;
}

static const char *str_or_empty(const sj *v)
{
    const char *p;
    size_t n;
    return sj_as_str(v, &p, &n) ? p : "";
}

int st_key_audit(const char *pinned, uint64_t last_seq, const sj *chain, st_utc now, st_candidate *out, ge_ds *err)
{
    *out = (st_candidate){0};
    if (!st_public_key_valid(pinned)) return kerr(err, "ancre locale invalide");
    if (!chain || chain->kind != SJ_ARR) return kerr(err, "chaîne absente");
    if (chain->a.n > 32) return kerr(err, "chaîne trop longue");
    const char *key = pinned;
    uint64_t seq_now = last_seq;
    size_t steps = 0;
    const char *visited[34];
    size_t nv = 0;
    visited[nv++] = pinned;
    bool has_prev = false;
    st_utc prev = {0};
    for (size_t i = 0; i < chain->a.n; i++) {
        const sj *entry = chain->a.v[i];
        if (entry->kind != SJ_OBJ) return kerr(err, "enveloppe invalide");
        if (entry->o.n != 3 || !sj_get(entry, "statement") || !sj_get(entry, "signature_old") ||
            !sj_get(entry, "signature_new"))
            return kerr(err, "enveloppe ambiguë");
        const sj *st = sj_get(entry, "statement");
        if (st->kind != SJ_OBJ) return kerr(err, "déclaration invalide");
        if (st->o.n != 6) return kerr(err, "champs de déclaration inattendus");
        const char *kind;
        size_t kn;
        if (!sj_as_str(sj_get(st, "kind"), &kind, &kn) || kn != sizeof "rtkc-update-key-rotation" - 1 || memcmp(kind, "rtkc-update-key-rotation", kn))
            return kerr(err, "type de déclaration incorrect");
        const char *inst;
        size_t in = 0;
        if (!sj_as_str(sj_get(st, "hub_instance_id"), &inst, &in)) in = 0;
        if (!in || in > 128) return kerr(err, "instance informative invalide");
        uint64_t seq;
        if (!sj_as_u64(sj_get(st, "seq"), &seq)) return kerr(err, "séquence invalide");
        if (!(seq > seq_now && seq <= (uint64_t)INT64_MAX)) return kerr(err, "rejeu ou recul de séquence");
        const char *old = str_or_empty(sj_get(st, "old_key")), *nw = str_or_empty(sj_get(st, "new_key"));
        if (strcmp(old, key) || !st_public_key_valid(nw)) return kerr(err, "chaîne non reliée à l'ancre");
        for (size_t k = 0; k < nv; k++)
            if (!strcmp(visited[k], nw)) return kerr(err, "cycle ou réutilisation de clé");
        visited[nv++] = nw;
        const char *stamp;
        size_t sn;
        if (!sj_as_str(sj_get(st, "rotated_at_utc"), &stamp, &sn)) {
            stamp = "";
            sn = 0;
        }
        if (sn > 40) return kerr(err, "date trop longue");
        st_utc at;
        const char *pe = st_chrono_parse_utc(stamp, sn, &at);
        if (pe) return kerr(err, pe);
        if (utc_cmp(at, now) > 0 || (has_prev && utc_cmp(at, prev) < 0)) return kerr(err, "date future ou recul temporel");
        const char *os = str_or_empty(sj_get(entry, "signature_old")), *ns = str_or_empty(sj_get(entry, "signature_new"));
        if (strlen(os) != 96 || strlen(ns) != 96) return kerr(err, "signatures malformées");
        if (!st_update_verify(old, strlen(old), st, os, 96) || !st_update_verify(nw, strlen(nw), st, ns, 96)) return kerr(err, "deux signatures requises");
        key = nw;
        seq_now = seq;
        steps++;
        prev = at;
        has_prev = true;
    }
    out->key = st_strdup(key);
    out->seq = seq_now;
    out->steps = steps;
    return out->key ? 0 : -2;
}

/* ---- serde : Record (key_rotation_state), Document (key_rotation_journal) ----------------- */
static bool fields(const sj *v, const char *const *names, size_t n, const sj **out)
{
    for (size_t i = 0; i < n; i++) out[i] = nullptr;
    if (!v) return false;
    if (v->kind == SJ_ARR) {
        if (v->a.n != n) return false;
        for (size_t i = 0; i < n; i++) out[i] = v->a.v[i];
        return true;
    }
    if (v->kind != SJ_OBJ) return false;
    for (size_t m = 0; m < v->o.n; m++) {
        size_t j = n;
        for (size_t i = 0; i < n; i++)
            if (strlen(names[i]) == v->o.m[m].kn && !memcmp(names[i], v->o.m[m].k, v->o.m[m].kn)) j = i;
        if (j == n || out[j]) return false;
        out[j] = v->o.m[m].v;
    }
    for (size_t i = 0; i < n; i++)
        if (!out[i]) return false;
    return true;
}

static sj *value_of(const sj *v)
{
    ge_ds t = {0};
    sj_write(&t, v);
    sj *r = t.oom ? nullptr : sj_parse(t.s, t.len);
    ge_ds_free(&t);
    return r;
}

typedef struct {
    char *endpoint, *anchor;
    sj *chain;
    uint64_t seq;
} krec;

static void krec_free(krec *r)
{
    free(r->endpoint);
    free(r->anchor);
    sj_free(r->chain);
    *r = (krec){0};
}

static bool str_dup_of(const sj *v, char **out)
{
    const char *p;
    size_t n;
    if (!sj_as_str(v, &p, &n)) return false;
    *out = st_strndup(p, n);
    return *out != nullptr;
}

/* `read` : 0 et *r. */
static int krec_read(const char *record, const char *endpoint, const char *pinned, st_utc now, krec *r, ge_ds *err)
{
    *r = (krec){0};
    if (strlen(record) > 65536) return kerr(err, "historique de clés trop long");
    sj *v = sj_parse_multi(record, strlen(record));
    static const char *const N[] = {"schema", "endpoint", "anchor", "chain", "seq"};
    const sj *f[5];
    bool ok = v && fields(v, N, 5, f) && f[0]->kind == SJ_U64 && f[0]->u <= UINT32_MAX && str_dup_of(f[1], &r->endpoint) &&
              str_dup_of(f[2], &r->anchor) && f[3]->kind == SJ_ARR && f[4]->kind == SJ_U64 &&
              (r->chain = value_of(f[3])) != nullptr;
    uint64_t schema = ok ? f[0]->u : 0;
    if (ok) r->seq = f[4]->u;
    sj_free(v);
    if (!ok) {
        krec_free(r);
        ge_ds_cat(err, "historique de clés : JSON refusé");
        return ST_K_JSON;
    }
    if (!(schema == 1 && !strcmp(r->endpoint, endpoint))) {
        krec_free(r);
        return kerr(err, "historique d'une autre autorité");
    }
    st_candidate c;
    int x = st_key_audit(r->anchor, 0, r->chain, now, &c, err);
    if (x) {
        krec_free(r);
        return x;
    }
    bool same = !strcmp(c.key, pinned) && c.seq == r->seq;
    st_candidate_free(&c);
    if (!same) {
        krec_free(r);
        return kerr(err, "clé et historique incohérents");
    }
    return 0;
}

int st_keyrot_validate(const st_hub_config *h, st_utc now, ge_ds *err)
{
    if (!h->update_key_history) return 0;
    bool tls;
    ge_ds ep = {0};
    if (st_hub_check_url(h->url ? h->url : "", strlen(h->url ? h->url : ""), &tls, &ep, err)) {
        ge_ds_free(&ep);
        return err->oom ? -2 : -1;
    }
    if (!h->update_signing_key) {
        ge_ds_free(&ep);
        return kerr(err, "clé absente");
    }
    krec r;
    int x = krec_read(h->update_key_history, ep.s ? ep.s : "", h->update_signing_key, now, &r, err);
    ge_ds_free(&ep);
    if (!x) krec_free(&r);
    return x;
}

int st_keyrot_advance(const st_hub_config *h, const sj *remote, st_utc now, bool *has, ge_ds *key, ge_ds *text,
                      ge_ds *err)
{
    *has = false;
    const char *pinned = h->update_signing_key;
    if (!pinned) return kerr(err, "clé locale absente");
    bool tls;
    ge_ds ep = {0};
    if (st_hub_check_url(h->url ? h->url : "", strlen(h->url ? h->url : ""), &tls, &ep, err)) {
        ge_ds_free(&ep);
        return err->oom ? -2 : -1;
    }
    int ret = -1;
    krec r = {0};
    st_candidate cand = {0}, whole = {0};
    sj *added = nullptr;
    if (!remote || remote->kind != SJ_ARR) {
        ret = kerr(err, "chaîne absente");
        goto out;
    }
    if (remote->a.n > 32) {
        ret = kerr(err, "chaîne trop longue");
        goto out;
    }
    if (h->update_key_history) {
        ret = krec_read(h->update_key_history, ep.s ? ep.s : "", pinned, now, &r, err);
        if (ret) goto out;
        ret = -1;
    } else {
        r.endpoint = st_strdup(ep.s ? ep.s : "");
        r.anchor = st_strdup(pinned);
        r.chain = sj_arr();
        if (!r.endpoint || !r.anchor || !r.chain) {
            ret = -2;
            goto out;
        }
    }
    size_t saved = r.chain->a.n;
    if (!remote->a.n) {
        ret = saved ? kerr(err, "historique distant en recul") : 0;
        goto out;
    }
    size_t start = SIZE_MAX;
    for (size_t i = 0; i < remote->a.n && start == SIZE_MAX; i++) {
        const char *ok;
        size_t on;
        if (sj_as_str(sj_get(sj_get(remote->a.v[i], "statement"), "old_key"), &ok, &on) && on == strlen(r.anchor) &&
            !memcmp(ok, r.anchor, on))
            start = i;
    }
    if (start == SIZE_MAX) {
        ret = saved ? kerr(err, "ancre historique distante absente") : 0;
        goto out;
    }
    size_t sl = remote->a.n - start;
    bool prefix = sl >= saved;
    for (size_t i = 0; prefix && i < saved; i++) prefix = sj_eq(remote->a.v[start + i], r.chain->a.v[i]);
    if (!prefix) {
        ret = kerr(err, "historique distant changé ou tronqué");
        goto out;
    }
    if (sl == saved) {
        ret = 0;
        goto out;
    }
    added = sj_arr();
    for (size_t i = start + saved; added && i < remote->a.n; i++)
        if (!sj_push(added, sj_clone(remote->a.v[i]))) {
            sj_free(added);
            added = nullptr;
        }
    if (!added) {
        ret = -2;
        goto out;
    }
    ret = st_key_audit(pinned, r.seq, added, now, &cand, err);
    if (ret) goto out;
    sj *nc = sj_arr();
    for (size_t i = start; nc && i < remote->a.n; i++)
        if (!sj_push(nc, sj_clone(remote->a.v[i]))) {
            sj_free(nc);
            nc = nullptr;
        }
    if (!nc) {
        ret = -2;
        goto out;
    }
    sj_free(r.chain);
    r.chain = nc;
    ret = st_key_audit(r.anchor, 0, r.chain, now, &whole, err);
    if (ret) goto out;
    if (strcmp(whole.key, cand.key)) {
        ret = kerr(err, "chaîne incohérente");
        goto out;
    }
    r.seq = cand.seq;
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "schema", sj_u64(1)) && sj_set(o, "endpoint", sj_str(r.endpoint)) &&
              sj_set(o, "anchor", sj_str(r.anchor)) && sj_set(o, "chain", r.chain) && (r.chain = nullptr, true) &&
              sj_set(o, "seq", sj_u64(r.seq));
    if (!ok) {
        sj_free(o);
        ret = -2;
        goto out;
    }
    ge_ds t = {0};
    sj_write(&t, o);
    sj_free(o);
    if (t.len > 65536) {
        ge_ds_free(&t);
        ret = kerr(err, "historique trop long");
        goto out;
    }
    ge_ds_catn(text, t.s, t.len);
    ge_ds_free(&t);
    ge_ds_cat(key, cand.key);
    *has = true;
    ret = text->oom || key->oom ? -2 : 0;
out:
    sj_free(added);
    st_candidate_free(&cand);
    st_candidate_free(&whole);
    krec_free(&r);
    ge_ds_free(&ep);
    return ret;
}

/* ---- key_rotation_journal ----------------------------------------------------------------- */
#define KJ_MAX (64u * 1024u)

void st_binding_free(st_binding *b)
{
    free(b->endpoint);
    free(b->anchor);
    *b = (st_binding){0};
}

int st_binding_new(const char *endpoint, const char *anchor, st_binding *out, ge_ds *err)
{
    *out = (st_binding){0};
    bool tls;
    ge_ds c = {0};
    if (st_hub_check_url(endpoint, strlen(endpoint), &tls, &c, err)) {
        ge_ds_free(&c);
        return err->oom ? -2 : -1;
    }
    if (!st_public_key_valid(anchor)) {
        ge_ds_free(&c);
        return kerr(err, "ancre invalide");
    }
    out->endpoint = st_strdup(c.s ? c.s : "");
    out->anchor = st_strdup(anchor);
    ge_ds_free(&c);
    if (!out->endpoint || !out->anchor) {
        st_binding_free(out);
        return -2;
    }
    return 0;
}

/* Texte canonique du Document {schema: 1, binding, chain}. */
static bool doc_text(ge_ds *t, const st_binding *b, const sj *chain)
{
    sj *o = sj_obj(), *bd = sj_obj();
    bool ok = o && bd && sj_set(bd, "endpoint", sj_str(b->endpoint)) && sj_set(bd, "anchor", sj_str(b->anchor)) &&
              sj_set(o, "schema", sj_u64(1)) && sj_set(o, "binding", bd) && (bd = nullptr, true) &&
              sj_set(o, "chain", sj_clone(chain));
    if (ok) sj_write(t, o);
    sj_free(o);
    sj_free(bd);
    return ok && !t->oom;
}

/* `inspect(text, binding, now)` : 0, la chaîne (si demandée) et le point de reprise. */
static int inspect(const char *text, size_t n, const st_binding *b, st_utc now, sj **chain_out, st_checkpoint *cp,
                   ge_ds *err)
{
    if (n > KJ_MAX) return kerr(err, "journal trop long");
    sj *v = sj_parse_multi(text, n);
    static const char *const N[] = {"schema", "binding", "chain"}, *const NB[] = {"endpoint", "anchor"};
    const sj *f[3], *fb[2];
    bool ok = v && fields(v, N, 3, f) && f[0]->kind == SJ_U64 && f[0]->u <= UINT32_MAX && fields(f[1], NB, 2, fb) &&
              fb[0]->kind == SJ_STR && fb[1]->kind == SJ_STR;
    if (!ok) {
        sj_free(v);
        ge_ds_cat(err, "journal : JSON refusé");
        return ST_K_JSON;
    }
    bool same = f[0]->u == 1 && fb[0]->s.n == strlen(b->endpoint) && !memcmp(fb[0]->s.p, b->endpoint, fb[0]->s.n) &&
                fb[1]->s.n == strlen(b->anchor) && !memcmp(fb[1]->s.p, b->anchor, fb[1]->s.n);
    sj *chain = value_of(f[2]);
    sj_free(v);
    if (!chain) return -2;
    if (!same) {
        sj_free(chain);
        return kerr(err, "journal d'une autre autorité");
    }
    st_candidate c;
    int x = st_key_audit(b->anchor, 0, chain, now, &c, err);
    if (x) {
        sj_free(chain);
        return x;
    }
    ge_ds t = {0};
    if (!doc_text(&t, b, chain)) {
        ge_ds_free(&t);
        sj_free(chain);
        st_candidate_free(&c);
        return -2;
    }
    cp->seq = c.seq;
    st_digest_hex(t.s, t.len, cp->digest);
    ge_ds_free(&t);
    st_candidate_free(&c);
    if (chain_out)
        *chain_out = chain;
    else
        sj_free(chain);
    return 0;
}

static int snap_err(ge_ds *err, int r, uint64_t limit)
{
    if (r == -EINVAL) {
        st_ds_printf(err, "fichier ordinaire de %llu octets au plus attendu", (unsigned long long)limit);
        return -1;
    }
    if (r == -EPERM) return kerr(err, "journal de confiance non privé");
    st_ds_printf(err, "%s (os error %d)", strerror(-r), -r);
    return -3;
}

int st_kjournal_initialize(const char *path, const st_binding *b, st_utc now, st_checkpoint *out, ge_ds *err)
{
    st_binding c;
    int r = st_binding_new(b->endpoint, b->anchor, &c, err);
    if (r) return r;
    bool same = !strcmp(c.endpoint, b->endpoint) && !strcmp(c.anchor, b->anchor);
    st_binding_free(&c);
    if (!same) return kerr(err, "liaison non canonique");
    sj *chain = sj_arr();
    ge_ds t = {0};
    if (!chain || !doc_text(&t, b, chain)) {
        sj_free(chain);
        ge_ds_free(&t);
        return -2;
    }
    sj_free(chain);
    r = inspect(t.s, t.len, b, now, nullptr, out, err);
    if (!r) {
        int e = st_cf_create_secret(path, t.s, t.len);
        if (e) {
            st_ds_printf(err, "%s (os error %d)", strerror(-e), -e);
            r = -3;
        }
    }
    ge_ds_free(&t);
    return r;
}

void st_kjournal_close(st_kjournal *j)
{
    st_snapshot_close(&j->snap);
    st_binding_free(&j->binding);
    sj_free(j->chain);
    free(j->parent);
    *j = (st_kjournal){0};
    j->snap.lock = j->snap.source = j->snap.dir = -1;
}

int st_kjournal_open(st_kjournal *j, const char *path, const st_binding *b, const st_checkpoint *expected, st_utc now,
                     ge_ds *err)
{
    *j = (st_kjournal){0};
    int r = st_snapshot_open_bounded(&j->snap, path, KJ_MAX);
    if (r) {
        st_snapshot_close(&j->snap);
        return snap_err(err, r, KJ_MAX);
    }
    r = st_snapshot_require_private(&j->snap);
    if (r) {
        st_snapshot_close(&j->snap);
        return snap_err(err, r, KJ_MAX);
    }
    st_checkpoint cp;
    r = inspect(j->snap.text.s ? j->snap.text.s : "", j->snap.text.len, b, now, &j->chain, &cp, err);
    if (r) {
        st_snapshot_close(&j->snap);
        return r;
    }
    if (cp.seq != expected->seq || strcmp(cp.digest, expected->digest)) {
        sj_free(j->chain);
        st_snapshot_close(&j->snap);
        *j = (st_kjournal){0};
        return kerr(err, "journal en recul, en avance non acquittée ou changé : réconciliation requise");
    }
    j->checkpoint = cp;
    j->binding.endpoint = st_strdup(b->endpoint);
    j->binding.anchor = st_strdup(b->anchor);
    const char *sl = strrchr(path, '/');
    j->parent = sl ? st_strndup(path, (size_t)(sl - path)) : st_strdup("");
    if (!j->binding.endpoint || !j->binding.anchor || !j->parent) {
        st_kjournal_close(j);
        return -2;
    }
    return 0;
}

void st_kprepared_free(st_kprepared *p)
{
    ge_ds_free(&p->text);
    *p = (st_kprepared){0};
}

int st_kjournal_prepare(const st_kjournal *j, const sj *complete, st_utc now, st_kprepared *out, ge_ds *err)
{
    *out = (st_kprepared){0};
    const sj *saved = j->chain;
    if (!complete || complete->kind != SJ_ARR) return kerr(err, "historique absent");
    bool ok = complete->a.n > saved->a.n;
    for (size_t i = 0; ok && i < saved->a.n; i++) ok = sj_eq(complete->a.v[i], saved->a.v[i]);
    if (!ok) return kerr(err, "historique tronqué, divergent ou inchangé");
    st_candidate c;
    int r = st_key_audit(j->binding.anchor, 0, complete, now, &c, err);
    if (r) return r;
    st_candidate_free(&c);
    if (!doc_text(&out->text, &j->binding, complete)) {
        st_kprepared_free(out);
        return -2;
    }
    st_checkpoint cp;
    r = inspect(out->text.s, out->text.len, &j->binding, now, nullptr, &cp, err);
    if (r) {
        st_kprepared_free(out);
        return r;
    }
    if (!(cp.seq > j->checkpoint.seq)) {
        st_kprepared_free(out);
        return kerr(err, "séquence non croissante");
    }
    out->checkpoint = cp;
    out->previous = j->checkpoint;
    return 0;
}

int st_kjournal_commit(st_kjournal *j, st_kprepared *p, st_checkpoint *out, ge_ds *err)
{
    int ret;
    if (p->previous.seq != j->checkpoint.seq || strcmp(p->previous.digest, j->checkpoint.digest)) {
        ret = kerr(err, "préparation d'un autre état");
        goto out;
    }
    DIR *d = opendir(j->parent);
    if (!d) {
        st_ds_printf(err, "%s (os error %d)", strerror(errno), errno);
        ret = -3;
        goto out;
    }
    size_t count = 0;
    struct dirent *e;
    bool full = false;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (count >= 126) {
            full = true;
            break;
        }
        count++;
    }
    closedir(d);
    if (full) {
        ret = kerr(err, "dossier du journal plein : revue locale requise");
        goto out;
    }
    ge_ds bk = {0};
    int r = st_snapshot_commit(&j->snap, p->text.s, p->text.len, "reglage", &bk);
    ge_ds_free(&bk);
    if (r) {
        st_snapshot_err(err, r);
        ret = r == -EINVAL || r == -EAGAIN ? -1 : -3;
        goto out;
    }
    *out = p->checkpoint;
    ret = 0;
out:
    st_kprepared_free(p);
    st_kjournal_close(j);
    return ret;
}
