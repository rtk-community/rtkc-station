/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/uiauth.rs et actionsession.rs (lot A, tranche 2). Voir st_uiauth.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_uiauth.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_correction.h"
#include "station/st_etats.h"
#include "station/st_files.h"
#include "station/st_monitor.h"
#include "../../station/src/st_util.h"

/* ---- base64 ------------------------------------------------------------------------------ */
static const char STD[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char URL[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

void st_b64_encode(ge_ds *d, const void *p, size_t n, bool url_nopad)
{
    const uint8_t *b = p;
    const char *a = url_nopad ? URL : STD;
    size_t i = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t v = (uint32_t)b[i] << 16 | (uint32_t)b[i + 1] << 8 | b[i + 2];
        char q[4] = {a[v >> 18], a[(v >> 12) & 63], a[(v >> 6) & 63], a[v & 63]};
        ge_ds_catn(d, q, 4);
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)b[i] << 16;
        char q[4] = {a[v >> 18], a[(v >> 12) & 63], '=', '='};
        ge_ds_catn(d, q, url_nopad ? 2 : 4);
    } else if (n - i == 2) {
        uint32_t v = (uint32_t)b[i] << 16 | (uint32_t)b[i + 1] << 8;
        char q[4] = {a[v >> 18], a[(v >> 12) & 63], a[(v >> 6) & 63], '='};
        ge_ds_catn(d, q, url_nopad ? 3 : 4);
    }
}

static int morsel(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int b64_err_byte(ge_ds *err, size_t at, uint8_t b)
{
    st_ds_printf(err, "Invalid symbol %u, offset %zu.", (unsigned)b, at);
    return -1;
}

/* Décodage de base64 0.22.1 (`GeneralPurpose::decode`, STANDARD : RequireCanonical, bits de fin
 * refusés), mêmes erreurs dans le même ordre. */
int st_b64_decode(const char *s, size_t n, uint8_t **out, size_t *nout, ge_ds *err)
{
    const uint8_t *in = (const uint8_t *)s;
    size_t rem = n % 4;
    if (rem == 1) {
        uint8_t last = in[n - 1];
        if (last != '=' && morsel(last) < 0) return b64_err_byte(err, n - 1, last);
    }
    size_t quads = n - rem;
    if (rem == 0) quads = quads >= 4 ? quads - 4 : 0;
    uint8_t *o = malloc(n / 4 * 3 + 4);
    if (!o) {
        ge_ds_cat(err, "mémoire épuisée");
        return -1;
    }
    size_t k = 0;
    for (size_t i = 0; i < quads; i += 4) {
        uint32_t v = 0;
        for (size_t j = 0; j < 4; j++) {
            int m = morsel(in[i + j]);
            if (m < 0) {
                free(o);
                return b64_err_byte(err, i + j, in[i + j]);
            }
            v = v << 6 | (uint32_t)m;
        }
        o[k++] = (uint8_t)(v >> 16);
        o[k++] = (uint8_t)(v >> 8);
        o[k++] = (uint8_t)v;
    }
    size_t nm = 0, pads = 0, first_pad = 0;
    uint8_t last_sym = 0, ms[4] = {0};
    for (size_t li = 0; quads + li < n; li++) {
        uint8_t b = in[quads + li];
        if (b == '=') {
            if (li < 2) {
                free(o);
                return b64_err_byte(err, quads + li, b);
            }
            if (pads == 0) first_pad = li;
            pads++;
            continue;
        }
        if (pads > 0) {
            free(o);
            return b64_err_byte(err, quads + first_pad, '=');
        }
        last_sym = b;
        int m = morsel(b);
        if (m < 0) {
            free(o);
            return b64_err_byte(err, quads + li, b);
        }
        ms[nm++] = (uint8_t)m;
    }
    if (n > 0 && nm < 2) {
        free(o);
        st_ds_printf(err, "Invalid input length: %zu", quads + nm);
        return -1;
    }
    if ((pads + nm) % 4 != 0) {
        free(o);
        ge_ds_cat(err, "Invalid padding");
        return -1;
    }
    size_t append = nm * 6 / 8;
    uint32_t num = (uint32_t)ms[0] << 26 | (uint32_t)ms[1] << 20 | (uint32_t)ms[2] << 14 | (uint32_t)ms[3] << 8;
    uint32_t mask = append * 8 >= 32 ? 0 : ~0u >> (append * 8);
    if (num & mask) {
        free(o);
        st_ds_printf(err, "Invalid last symbol %u, offset %zu.", (unsigned)last_sym, quads + nm - 1);
        return -1;
    }
    for (size_t i = 0; i < append; i++) {
        o[k++] = (uint8_t)(num >> 24);
        num <<= 8;
    }
    *out = o;
    *nout = k;
    return 0;
}

/* ---- uiauth.rs --------------------------------------------------------------------------- */
static const char ALG[] = "pbkdf2-sha256";

static void sha256(const void *p, size_t n, uint8_t out[32]) { SHA256(p, n, out); }

static void hexs(char *out, const uint8_t *b, size_t n)
{
    static const char H[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = H[b[i] >> 4];
        out[2 * i + 1] = H[b[i] & 15];
    }
    out[2 * n] = 0;
}

static size_t nchars(const char *s, size_t n) { return ge_sv_chars(ge_sv_of(s, n)); }

/* Empreinte PBKDF2 d'un mot de passe, sans règle de longueur. */
static bool empreinte(const char *pw, size_t pn, ge_ds *line, ge_ds *err)
{
    uint8_t salt[16], out[32];
    if (RAND_bytes(salt, sizeof salt) != 1) {
        ge_ds_cat(err, "générateur aléatoire indisponible");
        return false;
    }
    if (pn > (size_t)INT32_MAX ||
        PKCS5_PBKDF2_HMAC(pw, (int)pn, salt, sizeof salt, (int)ST_UI_ITERATIONS, EVP_sha256(), sizeof out, out) != 1) {
        ge_ds_cat(err, "calcul PBKDF2 impossible");
        return false;
    }
    st_ds_printf(line, "%s$%u$", ALG, ST_UI_ITERATIONS);
    st_b64_encode(line, salt, sizeof salt, false);
    ge_ds_ch(line, '$');
    st_b64_encode(line, out, sizeof out, false);
    OPENSSL_cleanse(out, sizeof out);
    return true;
}

bool st_hash_password(const char *pw, size_t pn, ge_ds *line, ge_ds *err)
{
    if (nchars(pw, pn) < 8) {
        ge_ds_cat(err, "mot de passe de l'interface : 8 caractères au moins");
        return false;
    }
    return empreinte(pw, pn, line, err);
}

/* `str::parse::<u32>` : 0, ou le texte de ParseIntError. */
static const char *parse_u32(ge_sv s, uint32_t *out)
{
    if (s.n == 0) return "cannot parse integer from empty string";
    size_t i = 0;
    if (s.p[0] == '+' || s.p[0] == '-') {
        if (s.n == 1) return "invalid digit found in string";
        if (s.p[0] == '+') i = 1;
    }
    uint32_t v = 0;
    for (; i < s.n; i++) {
        unsigned char c = (unsigned char)s.p[i];
        if (c < '0' || c > '9') return "invalid digit found in string";
        if (ckd_mul(&v, v, 10u) || ckd_add(&v, v, (uint32_t)(c - '0'))) return "number too large to fit in target type";
    }
    *out = v;
    return nullptr;
}

int st_verify_hash(const char *stored, size_t sn, const char *pw, size_t pn, ge_ds *err)
{
    if (sn > 1024) {
        ge_ds_cat(err, "secrets/ui-password : empreinte trop longue");
        return -1;
    }
    ge_sv t = ge_sv_trim(ge_sv_of(stored, sn));
    ge_sv part[5];
    size_t np = 0, a = 0;
    for (size_t i = 0; i <= t.n && np < 5; i++) {
        if (i < t.n && t.p[i] != '$') continue;
        part[np++] = ge_sv_of(t.p + a, i - a);
        a = i + 1;
    }
    if (np < 4) {
        ge_ds_cat(err, "secrets/ui-password : forme inattendue");
        return -1;
    }
    if (np > 4) {
        ge_ds_cat(err, "secrets/ui-password : champs supplémentaires");
        return -1;
    }
    if (!ge_sv_eq(part[0], ALG)) {
        ge_ds_cat(err, "secrets/ui-password : algorithme ");
        ge_ds_sv(err, part[0]);
        ge_ds_cat(err, " inconnu");
        return -1;
    }
    uint32_t iters;
    const char *pe = parse_u32(part[1], &iters);
    if (pe) {
        st_ds_printf(err, "secrets/ui-password : tours: %s", pe);
        return -1;
    }
    if (iters < 1000 || iters > 10000000) {
        ge_ds_cat(err, "secrets/ui-password : tours hors limites");
        return -1;
    }
    uint8_t *salt, *hash;
    size_t nsalt, nhash;
    ge_ds e = {0};
    if (st_b64_decode(part[2].p, part[2].n, &salt, &nsalt, &e)) {
        st_ds_printf(err, "secrets/ui-password : sel: %s", e.s ? e.s : "");
        ge_ds_free(&e);
        return -1;
    }
    if (st_b64_decode(part[3].p, part[3].n, &hash, &nhash, &e)) {
        st_ds_printf(err, "secrets/ui-password : empreinte: %s", e.s ? e.s : "");
        ge_ds_free(&e);
        free(salt);
        return -1;
    }
    int r;
    if (nsalt < 8 || nsalt > 64 || nhash != 32) {
        ge_ds_cat(err, "secrets/ui-password : taille de sel ou empreinte invalide");
        r = -1;
    } else {
        uint8_t out[32];
        if (pn > (size_t)INT32_MAX ||
            PKCS5_PBKDF2_HMAC(pw, (int)pn, salt, (int)nsalt, (int)iters, EVP_sha256(), sizeof out, out) != 1) {
            r = 0;
        } else {
            r = CRYPTO_memcmp(out, hash, 32) == 0;
        }
        OPENSSL_cleanse(out, sizeof out);
    }
    OPENSSL_cleanse(hash, nhash);
    free(salt);
    free(hash);
    return r;
}

bool st_parse_basic(const char *h, size_t n, char **user, size_t *un, char **pass, size_t *pn)
{
    if (n < 6 || (memcmp(h, "Basic ", 6) != 0 && memcmp(h, "basic ", 6) != 0)) return false;
    ge_sv b = ge_sv_trim(ge_sv_of(h + 6, n - 6));
    uint8_t *raw;
    size_t nr;
    ge_ds e = {0};
    if (st_b64_decode(b.p, b.n, &raw, &nr, &e)) {
        ge_ds_free(&e);
        return false;
    }
    const uint8_t *colon = nr && ge_utf8_valid((const char *)raw, nr) ? memchr(raw, ':', nr) : nullptr;
    bool ok = colon != nullptr;
    if (ok) {
        size_t ul = (size_t)(colon - raw);
        *user = st_strndup((const char *)raw, ul);
        *pass = st_strndup((const char *)colon + 1, nr - ul - 1);
        ok = *user && *pass;
        if (ok) {
            *un = ul;
            *pn = nr - ul - 1;
        } else {
            free(*user);
            free(*pass);
        }
    }
    OPENSSL_cleanse(raw, nr);
    free(raw);
    return ok;
}

struct st_login {
    char *file;
    char *base; /* dossier de station.toml ; nullptr : inconnu */
    char *stored; /* nullptr : aucun mot de passe */
    bool read_protected;
    bool origine; /* `stored` est l'empreinte du mot de passe d'origine */
    uint8_t admitted[16][32];
    size_t n_admitted;
    uint64_t *failures;
    size_t n_failures, cap_failures;
    bool has_locked;
    uint64_t locked_until;
};

uint64_t st_mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Mot de passe d'origine d'une Station neuve. Un mot de passe choisi a 8 caractères au moins : il ne peut
 * pas être confondu avec lui. */
static const char ORIGINE[] = "admin";

static bool est_origine(const char *line)
{
    if (!line || !line[0]) return false;
    ge_ds e = {0};
    bool o = st_verify_hash(line, strlen(line), ORIGINE, sizeof ORIGINE - 1, &e) == 1;
    ge_ds_free(&e);
    return o;
}

st_login *st_login_new(const char *file, const char *stored, bool read_protected)
{
    st_login *l = calloc(1, sizeof *l);
    if (!l) return nullptr;
    l->file = st_strdup(file ? file : "");
    l->stored = stored ? st_strdup(stored) : nullptr;
    l->read_protected = read_protected;
    if (!l->file || (stored && !l->stored)) {
        st_login_free(l);
        return nullptr;
    }
    l->origine = est_origine(l->stored);
    return l;
}

void st_login_free(st_login *l)
{
    if (!l) return;
    free(l->file);
    free(l->base);
    if (l->stored) {
        OPENSSL_cleanse(l->stored, strlen(l->stored));
        free(l->stored);
    }
    OPENSSL_cleanse(l->admitted, sizeof l->admitted);
    free(l->failures);
    free(l);
}

st_login *st_login_from_config(const char *password_file, bool has_user, const char *base)
{
    ge_ds path = {0};
    const char *f = password_file ? password_file : ST_UI_SECRET_FILE;
    if (f[0] != '/') {
        ge_ds_cat(&path, base);
        if (path.len && path.s[path.len - 1] != '/') ge_ds_ch(&path, '/');
    }
    ge_ds_cat(&path, f);
    ge_ds text = {0};
    int r = st_cf_read_secret(path.s ? path.s : "", 1024, &text);
    st_login *l;
    if (r == 0) {
        ge_ds e = {0};
        if (st_verify_hash(text.s ? text.s : "", text.len, "", 0, &e) < 0) {
            fprintf(stderr, "connexion : %s illisible (%s) : toute modification refusée\n", path.s, e.s ? e.s : "");
            l = st_login_new(path.s, "", has_user);
        } else {
            ge_sv t = ge_sv_trim(ge_sv_of(text.s ? text.s : "", text.len));
            char *line = st_strndup(t.p, t.n);
            l = line ? st_login_new(path.s, line, has_user) : nullptr;
            free(line);
        }
        ge_ds_free(&e);
    } else if (r == -ENOENT) {
        l = st_login_new(path.s, nullptr, has_user);
    } else {
        fprintf(stderr, "connexion : %s illisible (%s) : toute modification refusée\n", path.s, strerror(-r));
        l = st_login_new(path.s, "", has_user);
    }
    if (text.s) OPENSSL_cleanse(text.s, text.len);
    ge_ds_free(&text);
    ge_ds_free(&path);
    if (l && !(l->base = st_strdup(base))) {
        st_login_free(l);
        l = nullptr;
    }
    return l;
}

bool st_login_configured(const st_login *l) { return l->stored != nullptr; }
bool st_login_read_protected(const st_login *l) { return l->read_protected; }
const char *st_login_line(const st_login *l) { return l->stored; }
bool st_login_origine(const st_login *l) { return l->origine; }

/* Avec -c station.toml le dossier vaut « . ». Un nom de fichier sans
 * parent est refusé par st_cf_*. Conserver les mêmes contrôles pour
 * la lecture et l'écriture de la préférence. */
int st_acces_local_chemin(ge_ds *chemin, const char *dir)
{
    char cwd[PATH_MAX];
    if (!dir[0] || !strcmp(dir, ".")) {
        if (!getcwd(cwd, sizeof cwd)) return -errno;
        dir = cwd;
    }
    st_ds_printf(chemin, "%s/acces-local.json", dir);
    return chemin->oom ? -ENOMEM : 0;
}

void st_acces_local_libre(const char *dir)
{
    static const char corps[] = "{\"required\":false}\n";
    ge_ds p = {0};
    /* Un choix déjà enregistré reste (-EEXIST). Écriture impossible : le mot de passe sera demandé. */
    if (!st_acces_local_chemin(&p, dir)) (void)st_cf_publish(p.s, corps, sizeof corps - 1, false);
    ge_ds_free(&p);
}

bool st_login_premier_choix(const char *file)
{
    ge_ds t = {0};
    int r = st_cf_read_secret(file, 1024, &t);
    bool premier = r == -ENOENT || (!r && est_origine(t.s));
    if (t.s) OPENSSL_cleanse(t.s, t.len);
    ge_ds_free(&t);
    return premier;
}

static bool set_line(st_login *l, ge_ds *line, bool create, ge_ds *err)
{
    ge_ds body = {0};
    ge_ds_cat(&body, line->s ? line->s : "");
    ge_ds_ch(&body, '\n');
    int r = create ? st_cf_create_secret(l->file, body.s, body.len) : st_cf_replace_secret(l->file, body.s, body.len);
    ge_ds_free(&body);
    if (r) {
        st_ds_printf(err, "%s : écriture refusée: %s", l->file, strerror(-r));
        return false;
    }
    char *n = st_strdup(line->s ? line->s : "");
    if (!n) {
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    if (l->base && (!l->stored || l->origine)) st_acces_local_libre(l->base);
    free(l->stored);
    l->stored = n;
    l->n_admitted = 0;
    l->origine = est_origine(n);
    return true;
}

bool st_login_poser_origine(st_login *l, ge_ds *err)
{
    if (l->stored) {
        ge_ds_cat(err, "un mot de passe existe déjà");
        return false;
    }
    ge_ds line = {0};
    bool ok = empreinte(ORIGINE, sizeof ORIGINE - 1, &line, err) && set_line(l, &line, true, err);
    ge_ds_free(&line);
    return ok;
}

bool st_login_create(st_login *l, const char *pw, size_t pn, ge_ds *line, ge_ds *err)
{
    if (!st_hash_password(pw, pn, line, err)) return false;
    if (l->stored) {
        ge_ds_cat(err, "un mot de passe existe déjà : connectez-vous");
        return false;
    }
    return set_line(l, line, true, err);
}

bool st_login_change(st_login *l, const char *pw, size_t pn, ge_ds *line, ge_ds *err)
{
    if (!st_hash_password(pw, pn, line, err)) return false;
    return set_line(l, line, false, err);
}

st_verdict st_login_check_at(st_login *l, const char *pw, size_t pn, uint64_t now)
{
    if (!l->stored) return ST_VERDICT_REFUSED;
    uint8_t key[32];
    sha256(pw, pn, key);
    st_verdict v = ST_VERDICT_REFUSED;
    for (size_t i = 0; i < l->n_admitted; i++)
        if (CRYPTO_memcmp(l->admitted[i], key, 32) == 0) {
            v = ST_VERDICT_OK;
            goto out;
        }
    if (l->has_locked) {
        if (now < l->locked_until) {
            v = ST_VERDICT_LOCKED;
            goto out;
        }
        l->has_locked = false;
        l->n_failures = 0;
    }
    if (l->stored[0]) {
        ge_ds e = {0};
        int ok = st_verify_hash(l->stored, strlen(l->stored), pw, pn, &e);
        ge_ds_free(&e);
        if (ok == 1) {
            if (l->n_admitted >= 16) l->n_admitted = 0;
            memcpy(l->admitted[l->n_admitted++], key, 32);
            l->n_failures = 0;
            v = ST_VERDICT_OK;
            goto out;
        }
    }
    {
        size_t w = 0;
        for (size_t i = 0; i < l->n_failures; i++) {
            uint64_t t = l->failures[i];
            uint64_t d = now > t ? now - t : 0; /* duration_since sature à zéro */
            if (d < 60ull * 1000000000ull) l->failures[w++] = t;
        }
        l->n_failures = w;
        if (l->n_failures == l->cap_failures) {
            size_t nc = l->cap_failures ? l->cap_failures * 2 : 16;
            uint64_t *nf = realloc(l->failures, nc * sizeof *nf);
            if (nf) {
                l->failures = nf;
                l->cap_failures = nc;
            }
        }
        if (l->n_failures < l->cap_failures) l->failures[l->n_failures++] = now;
        if (l->n_failures >= ST_UI_LOCK_AFTER) {
            l->has_locked = true;
            l->locked_until = now + (uint64_t)ST_UI_LOCK_S * 1000000000ull;
            fprintf(stderr, "[connexion] %u échecs en une minute : connexion refusée %u s\n", ST_UI_LOCK_AFTER,
                    ST_UI_LOCK_S);
            v = ST_VERDICT_LOCKED;
        }
    }
out:
    OPENSSL_cleanse(key, sizeof key);
    return v;
}

st_verdict st_login_check(st_login *l, const char *pw, size_t pn) { return st_login_check_at(l, pw, pn, st_mono_ns()); }

st_verdict st_login_check_basic(st_login *l, const char *h, size_t n)
{
    char *u, *p;
    size_t un, pn;
    if (!h || !st_parse_basic(h, n, &u, &un, &p, &pn)) return ST_VERDICT_REFUSED;
    st_verdict v = st_login_check(l, p, pn);
    OPENSSL_cleanse(p, pn);
    free(u);
    free(p);
    return v;
}

/* ---- actionsession.rs -------------------------------------------------------------------- */
void st_sess_fingerprint(const char *line, char out[65])
{
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    uint8_t h[32];
    unsigned hn = 0;
    ge_sv t = ge_sv_trim(ge_sv_cstr(line ? line : ""));
    static const char TAG[] = "rtkc-session-v2";
    bool ok = c && EVP_DigestInit_ex(c, EVP_sha256(), nullptr) == 1 && EVP_DigestUpdate(c, TAG, sizeof TAG) == 1 &&
              EVP_DigestUpdate(c, t.p, t.n) == 1 && EVP_DigestFinal_ex(c, h, &hn) == 1;
    EVP_MD_CTX_free(c);
    if (!ok) memset(h, 0, sizeof h);
    hexs(out, h, 32);
}

bool st_sess_cookie_token(const char *h, size_t n, char **tok)
{
    size_t a = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && h[i] != ';') continue;
        ge_sv part = ge_sv_trim(ge_sv_of(h + a, i - a));
        a = i + 1;
        const char *eq = part.n ? memchr(part.p, '=', part.n) : nullptr;
        if (!eq) continue;
        ge_sv k = ge_sv_of(part.p, (size_t)(eq - part.p));
        ge_sv v = ge_sv_of(eq + 1, part.n - k.n - 1);
        if (ge_sv_eq(k, ST_SESS_COOKIE) && v.n) {
            *tok = st_strndup(v.p, v.n);
            return *tok != nullptr;
        }
    }
    return false;
}

void st_sess_set_cookie(ge_ds *d, const char *token, bool https)
{
    st_ds_printf(d, "%s=%s; Path=/; Max-Age=%llu; HttpOnly; SameSite=Strict%s", ST_SESS_COOKIE, token,
                 ST_SESS_COOKIE_MAX_AGE_S, https ? "; Secure" : "");
}

void st_sess_clear_cookie(ge_ds *d, bool https)
{
    st_ds_printf(d, "%s=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict%s", ST_SESS_COOKIE, https ? "; Secure" : "");
}

static void entry_free(st_sess_entry *e)
{
    free(e->id);
    free(e->token_sha256);
    free(e->created_utc);
    free(e->last_seen_utc);
    free(e->peer);
    free(e->agent);
}

void st_sessions_free(st_sessions *s)
{
    if (!s) return;
    for (size_t i = 0; i < s->n; i++) entry_free(&s->v[i]);
    free(s->v);
    free(s->path);
    free(s->fingerprint);
    *s = (st_sessions){0};
}

static bool same_str(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb) return false;
    return CRYPTO_memcmp(a, b, la) == 0;
}

static void now_utc(ge_ds *d, int64_t ms) { st_mon_rfc3339_secs_z(d, ms); }

static sj *entry_json(const st_sess_entry *e)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "id", sj_str(e->id)) && sj_set(o, "token_sha256", sj_str(e->token_sha256)) &&
        sj_set(o, "created_utc", sj_str(e->created_utc)) && sj_set(o, "last_seen_utc", sj_str(e->last_seen_utc)) &&
        sj_set(o, "peer", sj_str(e->peer)) && sj_set(o, "agent", sj_str(e->agent)))
        return o;
    sj_free(o);
    return nullptr;
}

/* `persist(sessions)` : 0 ou -errno. */
static int persist(const st_sessions *s, const st_sess_entry *v, size_t n, bool *publie)
{
    if (!s->path[0]) return 0;
    sj *root = sj_obj(), *arr = sj_arr();
    bool ok = root && arr;
    for (size_t i = 0; ok && i < n; i++)
        if (!v[i].temporaire) ok = sj_push(arr, entry_json(&v[i]));
    if (ok) {
        ok = sj_set(root, "fingerprint", sj_str(s->fingerprint)) && sj_set(root, "sessions", arr);
        arr = nullptr;
    }
    sj_free(arr);
    int r = -ENOMEM;
    if (ok) {
        ge_ds t = {0};
        sj_write_pretty(&t, root);
        ge_ds_ch(&t, '\n');
        r = t.oom ? -ENOMEM : st_cf_replace_secret_suivi(s->path, t.s, t.len, publie);
        ge_ds_free(&t);
    }
    sj_free(root);
    return r;
}

/* Champ chaîne d'une structure serde : 1 présent, 0 absent, -1 refusé (doublon, type). */
static int str_field(const sj *o, const char *k, char **out)
{
    size_t c = sj_count_key(o, k);
    if (c == 0) return 0;
    const char *p;
    size_t n;
    if (c > 1 || !sj_as_str(sj_get(o, k), &p, &n)) return -1;
    *out = st_strndup(p, n);
    return *out ? 1 : -1;
}

/* `serde_json::from_str::<Stored>` (forme objet) : faux si refusé. */
static bool parse_stored(const char *t, size_t n, char **fp, st_sess_entry **v, size_t *nv)
{
    *fp = nullptr;
    *v = nullptr;
    *nv = 0;
    sj *j = sj_parse_multi(t, n);
    if (!j || j->kind != SJ_OBJ) {
        sj_free(j);
        return false;
    }
    bool ok = str_field(j, "fingerprint", fp) >= 0;
    size_t cs = sj_count_key(j, "sessions");
    if (ok && cs > 1) ok = false;
    if (ok && cs == 1) {
        const sj *a = sj_get(j, "sessions");
        if (!a || a->kind != SJ_ARR) ok = false;
        if (ok && a->a.n) {
            *v = calloc(a->a.n, sizeof **v);
            ok = *v != nullptr;
        }
        for (size_t i = 0; ok && i < a->a.n; i++) {
            const sj *e = a->a.v[i];
            st_sess_entry *x = &(*v)[i];
            if (e->kind != SJ_OBJ) {
                ok = false;
                break;
            }
            ok = str_field(e, "id", &x->id) == 1 && str_field(e, "token_sha256", &x->token_sha256) == 1 &&
                 str_field(e, "created_utc", &x->created_utc) == 1 &&
                 str_field(e, "last_seen_utc", &x->last_seen_utc) == 1 && str_field(e, "peer", &x->peer) >= 0 &&
                 str_field(e, "agent", &x->agent) >= 0;
            if (ok && !x->peer) ok = (x->peer = st_strdup("")) != nullptr;
            if (ok && !x->agent) ok = (x->agent = st_strdup("")) != nullptr;
            *nv = i + 1;
        }
    }
    sj_free(j);
    if (ok && !*fp) ok = (*fp = st_strdup("")) != nullptr;
    if (!ok) {
        for (size_t i = 0; *v && i < *nv; i++) entry_free(&(*v)[i]);
        free(*v);
        free(*fp);
        *v = nullptr;
        *nv = 0;
        *fp = nullptr;
    }
    return ok;
}

bool st_sessions_load(st_sessions *s, const char *base, const char *fingerprint)
{
    *s = (st_sessions){0};
    ge_ds p = {0};
    ge_ds_cat(&p, base);
    if (p.len && p.s[p.len - 1] != '/') ge_ds_ch(&p, '/');
    ge_ds_cat(&p, ST_SESS_FILE);
    s->path = st_ds_take(&p);
    s->fingerprint = st_strdup(fingerprint);
    if (!s->path || !s->fingerprint) {
        st_sessions_free(s);
        return false;
    }
    bool rewrite = false;
    ge_ds text = {0};
    int r = st_cf_read_secret(s->path, 256 * 1024, &text);
    if (r == 0) {
        char *fp;
        st_sess_entry *v;
        size_t nv;
        if (parse_stored(text.s ? text.s : "", text.len, &fp, &v, &nv)) {
            if (same_str(fp, fingerprint)) {
                s->v = v;
                s->n = nv;
            } else {
                for (size_t i = 0; i < nv; i++) entry_free(&v[i]);
                free(v);
                rewrite = true;
            }
            free(fp);
        } else {
            fprintf(stderr, "connexion : %s illisible ; tous les appareils devront se reconnecter\n", ST_SESS_FILE);
            rewrite = true;
        }
    } else if (r != -ENOENT) {
        fprintf(stderr, "connexion : %s illisible (%s) ; tous les appareils devront se reconnecter\n", ST_SESS_FILE,
                strerror(-r));
    }
    ge_ds_free(&text);
    while (s->n > ST_SESS_MAX) entry_free(&s->v[--s->n]);
    if (rewrite) {
        int e = persist(s, s->v, s->n, nullptr);
        if (e) fprintf(stderr, "sessions d'action : %s non réécrit (%s)\n", ST_SESS_FILE, strerror(-e));
    }
    return true;
}

static void sha256_hex(const void *p, size_t n, char out[65])
{
    uint8_t h[32];
    sha256(p, n, h);
    hexs(out, h, 32);
}

/* `chars().take(k)` avec un filtre facultatif (`!is_control`). */
static char *take_chars(const char *s, size_t k, bool no_control)
{
    ge_ds d = {0};
    size_t i = 0, n = strlen(s), c = 0;
    while (i < n && c < k) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (w == 0) w = 1;
        bool ctl = cp < 0x20 || (cp >= 0x7f && cp <= 0x9f);
        if (!(no_control && ctl)) {
            ge_ds_catn(&d, s + i, w);
            c++;
        }
        i += w;
    }
    return st_ds_take(&d);
}

bool st_sessions_create(st_sessions *s, const char *peer, const char *agent, char **token, char **id, ge_ds *err)
{
    uint8_t raw[32], idb[6];
    if (RAND_bytes(raw, sizeof raw) != 1 || RAND_bytes(idb, sizeof idb) != 1) {
        ge_ds_cat(err, "générateur aléatoire indisponible");
        return false;
    }
    ge_ds t = {0};
    st_b64_encode(&t, raw, sizeof raw, true);
    OPENSSL_cleanse(raw, sizeof raw);
    char idh[13], th[65];
    hexs(idh, idb, sizeof idb);
    sha256_hex(t.s, t.len, th);
    ge_ds now = {0};
    now_utc(&now, st_now_ms());
    st_sess_entry e = {st_strdup(idh), st_strdup(th), st_strdup(now.s ? now.s : ""), st_strdup(now.s ? now.s : ""),
                       take_chars(peer ? peer : "", 64, false), take_chars(agent ? agent : "", 160, true), false};
    ge_ds_free(&now);
    st_sess_entry *next = malloc((s->n + 1) * sizeof *next);
    if (!e.id || !e.token_sha256 || !e.created_utc || !e.last_seen_utc || !e.peer || !e.agent || !next || t.oom) {
        entry_free(&e);
        free(next);
        ge_ds_free(&t);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    if (s->n) memcpy(next, s->v, s->n * sizeof *next);
    next[s->n] = e;
    size_t nn = s->n + 1;
    /* Le plus anciennement vu cède sa place (le premier des égaux, comme `min_by`). */
    bool dropped[ST_SESS_MAX + 2] = {0};
    size_t live = nn;
    while (live > ST_SESS_MAX) {
        size_t m = SIZE_MAX;
        for (size_t i = 0; i < nn; i++)
            if (!dropped[i] && (m == SIZE_MAX || strcmp(next[i].last_seen_utc, next[m].last_seen_utc) < 0)) m = i;
        dropped[m] = true;
        live--;
    }
    size_t w = 0;
    st_sess_entry *gone = malloc((nn - live + 1) * sizeof *gone);
    size_t ng = 0;
    for (size_t i = 0; i < nn; i++) {
        if (dropped[i]) {
            if (gone) gone[ng++] = next[i];
        } else {
            next[w++] = next[i];
        }
    }
    bool publie = false;
    int r = gone ? persist(s, next, w, &publie) : -ENOMEM;
    if ((r == -ENOSPC || r == -EDQUOT) && !publie && !dropped[nn - 1]) {
        /* La dernière entrée est la nouvelle. Si une ancienne session durable
         * a dû sortir, elle ne doit pas revenir après le redémarrage. */
        bool retire = false;
        for (size_t i = 0; i < ng; ++i) retire |= !gone[i].temporaire;
        if (!retire || st_cf_remove_secret(s->path) >= 0) {
            for (size_t i = retire ? 0 : w - 1; i < w; ++i) next[i].temporaire = true;
            r = 0;
        }
    }
    if (r) {
        st_ds_printf(err, "%s : écriture refusée: %s", s->path, strerror(-r));
        entry_free(&e);
        free(next);
        free(gone);
        ge_ds_free(&t);
        return false;
    }
    for (size_t i = 0; i < ng; i++) entry_free(&gone[i]);
    free(gone);
    free(s->v);
    s->v = next;
    s->n = w;
    *token = st_ds_take(&t);
    for (size_t i = 0; i < s->n; i++)
        if (strcmp(s->v[i].id, idh) == 0) *id = st_strdup(idh);
    return *token != nullptr;
}

const char *st_sessions_validate_at(st_sessions *s, const char *token, size_t n, int64_t now_ms)
{
    if (n < 20 || n > 128) return nullptr;
    char h[65];
    sha256_hex(token, n, h);
    size_t pos = SIZE_MAX;
    for (size_t i = 0; i < s->n && pos == SIZE_MAX; i++)
        if (same_str(s->v[i].token_sha256, h)) pos = i;
    if (pos == SIZE_MAX) return nullptr;
    int64_t t_ms;
    int32_t off;
    const char *ls = s->v[pos].last_seen_utc;
    bool stale = true;
    if (st_parse_rfc3339(ls, strlen(ls), &t_ms, &off)) stale = (now_ms - t_ms) / 1000 >= ST_SESS_SEEN_WRITE_EVERY_S;
    if (stale) {
        ge_ds d = {0};
        now_utc(&d, now_ms);
        char *nv = st_ds_take(&d);
        if (nv) {
            free(s->v[pos].last_seen_utc);
            s->v[pos].last_seen_utc = nv;
            int e = persist(s, s->v, s->n, nullptr);
            if (e) fprintf(stderr, "connexion : dernière visite non notée (%s)\n", strerror(-e));
        }
    }
    return s->v[pos].id;
}

const char *st_sessions_validate(st_sessions *s, const char *token, size_t n)
{
    return st_sessions_validate_at(s, token, n, st_now_ms());
}

/* `remove_where(keep)` : garde les entrées pour lesquelles keep rend vrai. */
static size_t remove_where(st_sessions *s, bool (*keep)(const st_sess_entry *, const void *), const void *ctx)
{
    size_t w = 0, before = s->n;
    bool durable = false;
    for (size_t i = 0; i < s->n; i++) {
        if (keep(&s->v[i], ctx))
            s->v[w++] = s->v[i];
        else {
            durable |= !s->v[i].temporaire;
            entry_free(&s->v[i]);
        }
    }
    s->n = w;
    size_t gone = before - w;
    if (gone && durable) {
        int e = persist(s, s->v, s->n, nullptr);
        if ((e == -ENOSPC || e == -EDQUOT) && st_cf_remove_secret(s->path) >= 0) {
            for (size_t i = 0; i < s->n; ++i) s->v[i].temporaire = true;
            e = 0;
        }
        if (e) fprintf(stderr, "connexion : déconnexion non écrite sur le disque (%s)\n", strerror(-e));
    }
    return gone;
}

bool st_session_temporaire(const st_sessions *s, const char *id)
{
    for (size_t i = 0; id && i < s->n; ++i)
        if (!strcmp(s->v[i].id, id)) return s->v[i].temporaire;
    return false;
}

static bool keep_not_hash(const st_sess_entry *e, const void *h) { return !same_str(e->token_sha256, h); }
static bool keep_not_id(const st_sess_entry *e, const void *id) { return strcmp(e->id, id) != 0; }
static bool keep_none(const st_sess_entry *e, const void *x)
{
    (void)e;
    (void)x;
    return false;
}

bool st_sessions_revoke_token(st_sessions *s, const char *token, size_t n)
{
    char h[65];
    sha256_hex(token, n, h);
    return remove_where(s, keep_not_hash, h) > 0;
}

bool st_sessions_revoke_id(st_sessions *s, const char *id) { return remove_where(s, keep_not_id, id) > 0; }
size_t st_sessions_revoke_all(st_sessions *s) { return remove_where(s, keep_none, nullptr); }

size_t st_sessions_rekey(st_sessions *s, const char *fingerprint)
{
    size_t n = s->n;
    for (size_t i = 0; i < s->n; i++) entry_free(&s->v[i]);
    s->n = 0;
    char *f = st_strdup(fingerprint);
    if (f) {
        free(s->fingerprint);
        s->fingerprint = f;
    }
    int e = persist(s, s->v, 0, nullptr);
    if (e) fprintf(stderr, "connexion : déconnexion non écrite sur le disque (%s)\n", strerror(-e));
    return n;
}

sj *st_sessions_list(const st_sessions *s, const char *current)
{
    size_t *ix = malloc((s->n + 1) * sizeof *ix);
    sj *arr = sj_arr();
    if (!ix || !arr) {
        free(ix);
        sj_free(arr);
        return nullptr;
    }
    for (size_t i = 0; i < s->n; i++) ix[i] = i;
    /* tri stable, le plus récemment vu d'abord */
    for (size_t i = 1; i < s->n; i++) {
        size_t x = ix[i], j = i;
        while (j > 0 && strcmp(s->v[ix[j - 1]].last_seen_utc, s->v[x].last_seen_utc) < 0) {
            ix[j] = ix[j - 1];
            j--;
        }
        ix[j] = x;
    }
    bool ok = true;
    for (size_t k = 0; ok && k < s->n; k++) {
        const st_sess_entry *e = &s->v[ix[k]];
        sj *o = sj_obj();
        ok = o && sj_set(o, "id", sj_str(e->id)) && sj_set(o, "created_utc", sj_str(e->created_utc)) &&
             sj_set(o, "last_seen_utc", sj_str(e->last_seen_utc)) && sj_set(o, "peer", sj_str(e->peer)) &&
             sj_set(o, "agent", sj_str(e->agent)) &&
             sj_set(o, "current", sj_bool(current && strcmp(current, e->id) == 0));
        if (ok)
            ok = sj_push(arr, o);
        else
            sj_free(o);
    }
    free(ix);
    if (!ok) {
        sj_free(arr);
        return nullptr;
    }
    return arr;
}
