/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Appairage automatique initial (`--enroll-invitation`) : station-core/src/enrollment.rs
 * (`run_with_attempts`, `retry_attempts`, `run`, `request`, `installed`, `save_journal`) sur une
 * boucle libevent par requête. Les parties pures (invitation, empreinte, contrôles du reçu) sont
 * celles de station-appairage. Journal de reprise `secrets/enrollment-<id>.json` (0600) : clé
 * ed25519 au format PKCS#8 v2 de ring (le C reprend un journal écrit par le Rust, et
 * inversement). Aucun secret n'est écrit dans le journal du terminal. */
#define _POSIX_C_SOURCE 200809L
#include "cli_int.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "station/st_appairage.h"
#include "station/st_files.h"
#include "station/st_netc.h"
#include "station/st_serde.h"
#include "station/st_settings.h"
#include "station/st_system.h"
#include "station/st_uiauth.h"
#include "station/st_url.h"
#include "station/st_valid.h"
#include "../../station/src/st_util.h"

#define MAX_BODY (32u * 1024u)
#define JOURNAL_MAX 65536u

/* ---- Clé : document PKCS#8 v2 de ring (`Ed25519KeyPair::generate_pkcs8`) -------------------- */
static const uint8_t P8_HEAD[] = {0x30, 0x51, 0x02, 0x01, 0x01, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70,
                                  0x04, 0x22, 0x04, 0x20};
/* [1] IMPLICIT BIT STRING (ring : ed25519_pkcs8_v2_template.der) */
static const uint8_t P8_MID[] = {0x81, 0x21, 0x00};
#define P8_LEN (sizeof P8_HEAD + 32 + sizeof P8_MID + 32)

static bool pub_of(const uint8_t seed[32], uint8_t pub[32])
{
    EVP_PKEY *p = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed, 32);
    size_t n = 32;
    bool ok = p && EVP_PKEY_get_raw_public_key(p, pub, &n) == 1 && n == 32;
    EVP_PKEY_free(p);
    return ok;
}

static bool p8_encode(const st_pair_key *k, uint8_t out[P8_LEN])
{
    uint8_t pub[32];
    if (!pub_of(k->seed, pub)) return false;
    memcpy(out, P8_HEAD, sizeof P8_HEAD);
    memcpy(out + sizeof P8_HEAD, k->seed, 32);
    memcpy(out + sizeof P8_HEAD + 32, P8_MID, sizeof P8_MID);
    memcpy(out + sizeof P8_HEAD + 32 + sizeof P8_MID, pub, 32);
    return true;
}

/* `Ed25519KeyPair::from_pkcs8` : document v2 exact, clé publique cohérente. */
static bool p8_decode(const uint8_t *d, size_t n, st_pair_key *k)
{
    if (n != P8_LEN || memcmp(d, P8_HEAD, sizeof P8_HEAD) || memcmp(d + sizeof P8_HEAD + 32, P8_MID, sizeof P8_MID))
        return false;
    memcpy(k->seed, d + sizeof P8_HEAD, 32);
    uint8_t pub[32];
    if (!pub_of(k->seed, pub) || memcmp(pub, d + sizeof P8_HEAD + 32 + sizeof P8_MID, 32)) {
        st_pair_key_clear(k);
        return false;
    }
    return true;
}

/* ---- Fichiers privés --------------------------------------------------------------------- */
static void snap_text(st_err *e, int r, uint64_t limit)
{
    if (r == -EINVAL)
        st_err_set(e, "fichier ordinaire de %llu octets au plus attendu", (unsigned long long)limit);
    else if (r == -EPERM)
        st_err_set(e, "journal de confiance non privé");
    else
        st_err_io(e, -r);
}

/* `load_private(path)` : 0 et le texte, ou -1 et err. */
static int load_private(const char *path, ge_ds *out, st_err *e)
{
    st_snapshot s;
    int r = st_snapshot_open_bounded(&s, path, JOURNAL_MAX);
    if (!r) r = st_snapshot_require_private(&s);
    if (r) {
        st_snapshot_close(&s);
        snap_text(e, r, JOURNAL_MAX);
        return -1;
    }
    ge_ds_catn(out, s.text.s ? s.text.s : "", s.text.len);
    if (!out->s) ge_ds_cat(out, "");
    st_snapshot_close(&s);
    return 0;
}

/* ---- Journal ----------------------------------------------------------------------------- */
typedef struct {
    uint64_t schema;
    char *invitation_hash, *pkcs8, *expected_config;
    sj *binding; /* nullptr : None */
    bool confirmed;
} journal;

static void journal_free(journal *j)
{
    free(j->invitation_hash);
    if (j->pkcs8) OPENSSL_cleanse(j->pkcs8, strlen(j->pkcs8));
    free(j->pkcs8);
    free(j->expected_config);
    sj_free(j->binding);
    *j = (journal){0};
}

/* `serde_json::to_string(&journal)`. */
static void journal_text(ge_ds *d, const journal *j)
{
    st_ds_printf(d, "{\"schema\":%llu,\"invitation_hash\":", (unsigned long long)j->schema);
    sj *s = sj_str(j->invitation_hash);
    sj_write(d, s);
    sj_free(s);
    ge_ds_cat(d, ",\"pkcs8\":");
    s = sj_str(j->pkcs8);
    sj_write(d, s);
    sj_free(s);
    ge_ds_cat(d, ",\"expected_config\":");
    s = sj_str(j->expected_config);
    sj_write(d, s);
    sj_free(s);
    ge_ds_cat(d, ",\"binding\":");
    if (j->binding)
        sj_write(d, j->binding);
    else
        ge_ds_cat(d, "null");
    st_ds_printf(d, ",\"confirmed\":%s}", j->confirmed ? "true" : "false");
}

/* `serde_json::from_str::<Journal>` (deny_unknown_fields). Écart voulu : un journal abîmé est
 * refusé avec un texte court, sans la ligne et la colonne de serde_json. */
static int journal_parse(const char *t, size_t n, journal *j, st_err *e)
{
    *j = (journal){0};
    sj *v = sj_parse_multi(t, n);
    static const char *const K[] = {"schema", "invitation_hash", "pkcs8", "expected_config", "binding", "confirmed"};
    bool ok = v && v->kind == SJ_OBJ;
    for (size_t i = 0; ok && i < v->o.n; i++) {
        bool known = false;
        for (size_t k = 0; k < 6; k++) known |= !strcmp(v->o.m[i].k, K[k]);
        ok = known && sj_count_key(v, v->o.m[i].k) == 1;
    }
    const char *p;
    size_t pn;
    const sj *x;
    ok = ok && (x = sj_get(v, "schema")) && sj_as_u64(x, &j->schema) && j->schema <= UINT32_MAX;
    ok = ok && sj_as_str(sj_get(v, "invitation_hash"), &p, &pn) && (j->invitation_hash = st_strndup(p, pn));
    ok = ok && sj_as_str(sj_get(v, "pkcs8"), &p, &pn) && (j->pkcs8 = st_strndup(p, pn));
    ok = ok && sj_as_str(sj_get(v, "expected_config"), &p, &pn) && (j->expected_config = st_strndup(p, pn));
    ok = ok && sj_as_bool(sj_get(v, "confirmed"), &j->confirmed);
    if (ok) {
        const sj *b = sj_get(v, "binding");
        if (b && !sj_is_null(b)) {
            j->binding = sj_clone(b);
            ok = j->binding != nullptr;
        }
    }
    sj_free(v);
    if (!ok) {
        journal_free(j);
        st_err_set(e, "journal de reprise illisible");
        return -1;
    }
    return 0;
}

/* `save_journal(path, expected, journal)` : texte écrit dans out. */
static int save_journal(const char *path, const char *expected, const journal *j, ge_ds *out, st_err *e)
{
    st_snapshot s;
    int r = st_snapshot_open_bounded(&s, path, JOURNAL_MAX);
    if (!r) r = st_snapshot_require_private(&s);
    if (r) {
        st_snapshot_close(&s);
        snap_text(e, r, JOURNAL_MAX);
        return -1;
    }
    if (s.text.len != strlen(expected) || memcmp(s.text.s ? s.text.s : "", expected, s.text.len)) {
        st_snapshot_close(&s);
        st_err_set(e, "journal modifié par une autre reprise");
        return -1;
    }
    ge_ds t = {0}, bak = {0};
    journal_text(&t, j);
    r = t.oom ? -ENOMEM : st_snapshot_commit(&s, t.s, t.len, "reglage", &bak);
    st_snapshot_close(&s);
    ge_ds_free(&bak);
    if (r) {
        ge_ds m = {0};
        st_snapshot_err(&m, r);
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        OPENSSL_cleanse(t.s, t.len);
        ge_ds_free(&t);
        return -1;
    }
    ge_ds_free(out);
    *out = t;
    return 0;
}

/* ---- Requêtes ---------------------------------------------------------------------------- */
typedef struct {
    struct event_base *base;
    st_http_result r;
    bool done;
} wait_t;

static void got(void *arg, st_http_result *r)
{
    wait_t *w = arg;
    w->r = *r;
    *r = (st_http_result){0};
    w->done = true;
    event_base_loopbreak(w->base);
}

/* Erreur d'envoi de reqwest découpée en causes (`{:?}` d'anyhow). */
static void reqwest_chain(st_err *e, const st_http_result *r)
{
    ge_ds top = {0};
    st_http_error_text(&top, r, false);
    if (r->url) {
        ge_ds_free(&top);
        if (r->kind == ST_HTTP_BUILDER)
            ge_ds_cat(&top, "builder error");
        else
            st_ds_printf(&top, "error sending request for url (%s)", r->url);
    }
    /* causes jointes par « : » ; « invalid peer certificate: X » est un seul message (rustls). */
    const char *c = r->chain.s ? r->chain.s : "";
    size_t n = r->chain.len;
    const char **parts = calloc(n / 2 + 2, sizeof *parts);
    size_t *lens = calloc(n / 2 + 2, sizeof *lens);
    size_t np = 0;
    if (parts && lens && n) {
        size_t a = 0;
        for (size_t i = 0; i + 1 < n; i++) {
            if (c[i] != ':' || c[i + 1] != ' ') continue;
            static const char PEER[] = "invalid peer certificate";
            if (i - a == sizeof PEER - 1 && !memcmp(c + a, PEER, i - a)) continue;
            parts[np] = c + a;
            lens[np++] = i - a;
            a = i + 2;
            i++;
        }
        parts[np] = c + a;
        lens[np++] = n - a;
    }
    st_err_set(e, "%s", np ? "" : "");
    /* construction de bas en haut */
    st_err_free(e);
    if (np) {
        st_err_set(e, "%.*s", (int)lens[np - 1], parts[np - 1]);
        for (size_t k = np - 1; k-- > 0;) st_err_context(e, "%.*s", (int)lens[k], parts[k]);
        st_err_context(e, "%s", top.s ? top.s : "");
    } else {
        st_err_set(e, "%s", top.s ? top.s : "");
    }
    free(parts);
    free(lens);
    ge_ds_free(&top);
}

/* `request(client, key, url, path, value)` : 0 et la valeur ; 1 erreur passagère (err) ; -1
 * erreur définitive (err). */
static int request(void *tls, const st_pair_key *k, const char *origin, const char *path, const char *body, sj **v,
                   st_err *e)
{
    *v = nullptr;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    int64_t t = (int64_t)ts.tv_sec;
    char tv[24];
    snprintf(tv, sizeof tv, "%lld", (long long)t);
    ge_ds msg = {0}, sig = {0}, url = {0};
    st_ds_printf(&url, "%s%s", origin, path);
    bool ok = st_pair_sign(k, "POST", path, t, body, strlen(body), &msg, &sig) && !url.oom;
    ge_ds_free(&msg);
    struct event_base *base = ok ? event_base_new() : nullptr;
    wait_t w = {.base = base};
    if (base) {
        st_kv h[3] = {{"x-pairing-time", tv}, {"x-pairing-signature", sig.s}, {"content-type", "application/json"}};
        st_http_req rq = {.method = "POST", .url = url.s, .h = h, .nh = 3, .accept_any = true, .has_body = true,
                          .body = body, .n = strlen(body), .timeout_s = 10, .tls_ctx = tls, .limit = MAX_BODY + 1,
                          .no_user_agent = true};
        if (st_http_request(base, &rq, got, &w) && !w.done) event_base_dispatch(base);
    }
    ge_ds_free(&sig);
    ge_ds_free(&url);
    if (base) event_base_free(base);
    if (!w.done) {
        st_err_set(e, "mémoire épuisée");
        return -1;
    }
    st_http_result *r = &w.r;
    int rc = 0;
    if (r->kind == ST_HTTP_BUILDER || r->kind == ST_HTTP_REQUEST) {
        reqwest_chain(e, r);
        st_err_context(e, "hub d'appairage injoignable");
        /* `is_connect() || is_timeout() || is_body()` : erreurs de connexion et délais. */
        rc = r->kind == ST_HTTP_REQUEST && r->chain.s &&
                     (strstr(r->chain.s, "(Connect)") || strstr(r->chain.s, "operation timed out") ||
                      strstr(r->chain.s, "error decoding response body"))
                 ? 1
                 : -1;
    } else if (r->status >= 500 || r->status == 429) {
        st_err_set(e, "hub temporairement indisponible (HTTP %d)", r->status);
        rc = 1;
    } else if (r->kind != ST_HTTP_OK) {
        st_err_set(e, "appairage refusé (HTTP %d)", r->status);
        rc = -1;
    } else if (r->too_large || r->body.len > MAX_BODY) {
        st_err_set(e, "réponse d'appairage trop grande");
        rc = -1;
    } else if (!r->body_ok) {
        /* corps interrompu : erreur de reqwest (`is_body`), passagère */
        st_err_set(e, "error decoding response body");
        rc = 1;
    } else {
        *v = sj_parse(r->body.s ? r->body.s : "", r->body.len);
        if (!*v) {
            /* cause : texte de serde_json (celui de l'extracteur commun, sans le préfixe d'axum) */
            sf_value none[1];
            ge_ds m = {0};
            (void)st_serde_struct(r->body.s ? r->body.s : "", r->body.len, "Value", nullptr, 0, none, &m);
            const char *t = m.s ? m.s : "";
            static const char PRE[] = "Failed to parse the request body as JSON: ";
            if (!strncmp(t, PRE, sizeof PRE - 1)) t += sizeof PRE - 1;
            st_err_set(e, "%s", t);
            st_err_context(e, "réponse d'appairage illisible");
            ge_ds_free(&m);
            rc = -1;
        }
    }
    st_http_result_free(r);
    return rc;
}

/* ---- Lecture de l'invitation ------------------------------------------------------------- */
static const sf_field INV[] = {
    {"id", SF_STRING, false},     {"station_id", SF_STRING, false}, {"pipeline", SF_STRING, false},
    {"mountpoint", SF_STRING, false}, {"url", SF_STRING, false},     {"ca_pem", SF_STRING, false},
    {"secret", SF_STRING, false},
};

static int invitation_parse(const char *t, size_t n, st_invitation *i, st_err *e)
{
    sf_value v[7] = {0};
    ge_ds m = {0};
    int r = st_serde_struct_deny(t, n, "Invitation", INV, 7, v, &m);
    if (r) {
        /* Texte de serde_json : celui d'axum sans son préfixe ni le chemin du champ. */
        const char *s = m.s ? m.s : "";
        static const char *const PRE[] = {"Failed to deserialize the JSON body into the target type: ",
                                          "Failed to parse the request body as JSON: "};
        for (size_t k = 0; k < 2; k++)
            if (!strncmp(s, PRE[k], strlen(PRE[k]))) s += strlen(PRE[k]);
        /* chemin de serde_path_to_error : nom du champ (connu ou inconnu) devant le texte */
        const char *c = strstr(s, ": ");
        if (c && c > s && !memchr(s, ' ', (size_t)(c - s)) && !memchr(s, '`', (size_t)(c - s))) s = c + 2;
        st_err_set(e, "%s", r < 0 ? "mémoire épuisée" : s);
        ge_ds_free(&m);
        st_serde_values_free(v, 7);
        return -1;
    }
    ge_ds_free(&m);
    char **f[7] = {&i->id, &i->station_id, &i->pipeline, &i->mountpoint, &i->url, &i->ca_pem, &i->secret};
    for (size_t k = 0; k < 7; k++) {
        *f[k] = v[k].s;
        v[k].s = nullptr;
    }
    st_serde_values_free(v, 7);
    return 0;
}

static const char *str_at(const sj *v, const char *k)
{
    const char *p;
    size_t n;
    const sj *x = v && v->kind == SJ_OBJ ? sj_get(v, k) : nullptr;
    return x && sj_as_str(x, &p, &n) && strlen(p) == n ? p : nullptr;
}

static bool val_is(const sj *v, const char *k, const char *s)
{
    const char *p;
    size_t n;
    const sj *x = v && v->kind == SJ_OBJ ? sj_get(v, k) : nullptr;
    return x && sj_as_str(x, &p, &n) && n == strlen(s) && !memcmp(p, s, n);
}

static size_t trim_slash(const char *s)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == '/') n--;
    return n;
}

/* `installed(config, base, i, b)` : 1, 0, ou -1 et err. */
static int installed(const st_config *c, const char *base, const st_invitation *i, const sj *b, st_err *e)
{
    const char *first = c->n_pipelines ? c->pipelines[0].id : "";
    const st_hub_config *h = nullptr;
    for (size_t k = 0; k < c->n_hub && !h; k++)
        if (!strcmp(c->hub[k].pipeline ? c->hub[k].pipeline : first, i->pipeline)) h = &c->hub[k];
    if (!h) return 0;
    size_t a = trim_slash(h->url), bn = trim_slash(i->url);
    const char *key = str_at(b, "update_signing_key");
    bool keys_eq = (!h->update_signing_key && !key) || (h->update_signing_key && key && !strcmp(h->update_signing_key, key));
    if (a != bn || memcmp(h->url, i->url, a) || !keys_eq) return 0;
    ge_ds p = {0}, tok = {0};
    st_rs_join(&p, base, h->token_file ? h->token_file : "");
    int r = load_private(p.s, &tok, e);
    ge_ds_free(&p);
    if (r) {
        st_secret_free(&tok);
        return -1;
    }
    if (!h->ca_file) {
        st_secret_free(&tok);
        return 0;
    }
    ge_ds ca = {0};
    st_rs_join(&p, base, h->ca_file);
    r = load_private(p.s, &ca, e);
    ge_ds_free(&p);
    if (r) {
        st_secret_free(&tok);
        ge_ds_free(&ca);
        return -1;
    }
    ge_sv t = ge_sv_trim(ge_sv_of(tok.s, tok.len));
    const char *want = str_at(b, "token");
    bool same = want && t.n == strlen(want) && !memcmp(t.p, want, t.n) && ca.len == strlen(i->ca_pem) &&
                !memcmp(ca.s, i->ca_pem, ca.len);
    st_secret_free(&tok);
    ge_ds_free(&ca);
    return same ? 1 : 0;
}

/* `run(config, invitation, edition)` : 0, 1 (erreur passagère), -1. */
static int run_once(const char *config, const char *inv_path, bool master, st_err *e)
{
    ge_ds text = {0};
    if (load_private(inv_path, &text, e)) {
        st_secret_free(&text);
        return -1;
    }
    st_invitation i = {0};
    int r = invitation_parse(text.s, text.len, &i, e);
    st_secret_free(&text);
    if (r) return -1;
    int rc = -1;
    st_config cfg = {0}, cur = {0};
    bool cfg_ok = false, cur_ok = false;
    void *tls = nullptr;
    journal j = {0};
    ge_ds origin = {0}, base = {0}, jpath = {0}, jtext = {0}, m = {0}, path = {0};
    st_pair_key key = {0};
    char hash[65], fp[65];
    if (!st_enroll_identifier(i.id) || !st_enroll_identifier(i.station_id) || !st_enroll_identifier(i.pipeline)) {
        st_err_set(e, "identité d'invitation invalide");
        goto out;
    }
    {
        uint8_t *sec = nullptr;
        size_t sn = 0;
        if (st_b64_decode(i.secret, strlen(i.secret), &sec, &sn, &m)) {
            st_err_set(e, "%s", m.s ? m.s : "");
            goto out;
        }
        OPENSSL_cleanse(sec, sn);
        free(sec);
        if (sn != 32) {
            st_err_set(e, "secret d'invitation invalide");
            goto out;
        }
    }
    {
        bool is_tls = false;
        if (st_hub_check_url(i.url, strlen(i.url), &is_tls, &origin, &m)) {
            st_err_set(e, "%s", m.s ? m.s : "");
            goto out;
        }
        if (strncmp(origin.s, "https://", 8)) {
            st_err_set(e, "invitation HTTPS obligatoire");
            goto out;
        }
        /* `check_url` rend l'adresse sans la barre finale : le chemin s'y ajoute. */
        if (origin.len && origin.s[origin.len - 1] == '/') origin.s[--origin.len] = 0;
    }
    {
        size_t nc = 0;
        tls = st_netc_ca_new(i.ca_pem, strlen(i.ca_pem), &nc);
        /* `Certificate::from_pem` (rustls) : bloc de certificat illisible refusé ; sans aucun bloc,
         * le client n'a aucune racine (le hub est refusé à la connexion). */
        if (!tls || (!nc && strstr(i.ca_pem, "-----BEGIN CERTIFICATE-----"))) {
            if (tls) {
                st_err_set(e, "invalid peer certificate: BadEncoding");
                st_err_context(e, "builder error");
            } else {
                st_err_set(e, "builder error");
            }
            goto out;
        }
    }
    if (config_load_cli(config, &cfg, e)) goto out;
    cfg_ok = true;
    if (cli_validate(&cfg, st_edition_mode(master), e)) goto out;
    {
        bool found = false;
        for (size_t k = 0; k < cfg.n_pipelines; k++) found |= !strcmp(cfg.pipelines[k].id, i.pipeline);
        if (!found) {
            st_err_set(e, "chaîne inconnue");
            goto out;
        }
    }
    if (!st_rs_parent(config, &base)) {
        st_err_set(e, "configuration sans dossier");
        goto out;
    }
    if (!base.s) ge_ds_cat(&base, "");
    {
        ge_ds sec = {0};
        st_rs_join(&sec, base.s, "secrets");
        char name[160];
        snprintf(name, sizeof name, "enrollment-%s.json", i.id);
        st_rs_join(&jpath, sec.s, name);
        ge_ds_free(&sec);
    }
    if (!st_invitation_hash(&i, hash) || !st_config_fingerprint(&cfg, fp)) {
        st_err_set(e, "mémoire épuisée");
        goto out;
    }
    struct stat sb;
    if (lstat(jpath.s, &sb) != 0 && errno == ENOENT) {
        const char *first = cfg.n_pipelines ? cfg.pipelines[0].id : "";
        for (size_t k = 0; k < cfg.n_hub; k++)
            if (!strcmp(cfg.hub[k].pipeline ? cfg.hub[k].pipeline : first, i.pipeline)) {
                st_err_set(e, "liaison déjà configurée : remplacement hors appairage initial");
                goto out;
            }
        st_pair_key nk;
        uint8_t doc[P8_LEN];
        if (!st_pair_key_generate(&nk) || !p8_encode(&nk, doc)) {
            st_pair_key_clear(&nk);
            st_err_set(e, "création de clé impossible");
            goto out;
        }
        st_pair_key_clear(&nk);
        ge_ds b64 = {0};
        st_b64_encode(&b64, doc, P8_LEN, false);
        OPENSSL_cleanse(doc, sizeof doc);
        journal nj = {.schema = 1, .invitation_hash = hash, .pkcs8 = b64.s, .expected_config = fp};
        ge_ds t = {0};
        journal_text(&t, &nj);
        st_secret_free(&b64);
        int w = st_cf_create_secret(jpath.s, t.s, t.len);
        st_secret_free(&t);
        if (w) {
            st_err_io(e, -w);
            goto out;
        }
    }
    if (load_private(jpath.s, &jtext, e)) goto out;
    if (journal_parse(jtext.s, jtext.len, &j, e)) goto out;
    if (!(j.schema == 1 && !strcmp(j.invitation_hash, hash))) {
        st_err_set(e, "journal d'une autre invitation");
        goto out;
    }
    {
        uint8_t *d = nullptr;
        size_t dn = 0;
        if (st_b64_decode(j.pkcs8, strlen(j.pkcs8), &d, &dn, &m)) {
            st_err_set(e, "%s", m.s ? m.s : "");
            goto out;
        }
        bool ok = p8_decode(d, dn, &key);
        OPENSSL_cleanse(d, dn);
        free(d);
        if (!ok) {
            st_err_set(e, "clé de reprise invalide");
            goto out;
        }
    }
    st_ds_printf(&path, "/api/v1/station-enrollment/%s", i.id);
    if (!j.binding) {
        if (strcmp(fp, j.expected_config)) {
            st_err_set(e, "configuration modifiée avant activation");
            goto out;
        }
        ge_ds pub = {0}, body = {0};
        if (!st_pair_key_public(&key, &pub)) {
            st_err_set(e, "mémoire épuisée");
            goto out;
        }
        /* json!({"secret", "station_pub"}) : clés triées. */
        sj *o = sj_obj();
        if (o) {
            (void)sj_set(o, "secret", sj_str(i.secret));
            (void)sj_set(o, "station_pub", sj_str(pub.s));
            sj_write(&body, o);
            sj_free(o);
        }
        ge_ds_free(&pub);
        sj *res = nullptr;
        int q = request(tls, &key, origin.s, path.s, body.s ? body.s : "{}", &res, e);
        st_secret_free(&body);
        if (q) {
            rc = q > 0 ? 1 : -1;
            goto out;
        }
        sj *b = nullptr;
        const char *why = st_enroll_claim_check(res, &i, &b);
        sj_free(res);
        if (why) {
            st_err_set(e, "%s", why);
            goto out;
        }
        j.binding = b;
        if (save_journal(jpath.s, jtext.s, &j, &jtext, e)) goto out;
    }
    if (config_load_cli(config, &cur, e)) goto out;
    cur_ok = true;
    int ins = installed(&cur, base.s, &i, j.binding, e);
    if (ins < 0) goto out;
    if (!ins) {
        if (j.confirmed) {
            st_err_set(e, "liaison confirmée modifiée localement");
            goto out;
        }
        if (!st_write_permit_acquire()) {
            st_err_set(e, "autre écriture en cours");
            goto out;
        }
        const char *tok = str_at(j.binding, "token");
        const char *sk = str_at(j.binding, "update_signing_key");
        if (!tok || !sk) {
            st_write_permit_release();
            st_err_set(e, tok ? "clé absente" : "jeton absent");
            goto out;
        }
        st_hub_paired p = {.pipeline = i.pipeline, .url = origin.s, .token = (char *)tok, .ca_pem = i.ca_pem,
                           .signing_key = (char *)sk, .replace = false, .expected_config = j.expected_config};
        ge_ds bak = {0}, what = {0}, re = {0};
        int w = st_settings_rewrite_paired(config, st_edition_mode(master), &p, &bak, &what, &re);
        ge_ds_free(&bak);
        ge_ds_free(&what);
        if (w) {
            st_write_permit_release();
            st_err_from_alt(e, re.len ? re.s : "mémoire épuisée");
            ge_ds_free(&re);
            goto out;
        }
        ge_ds_free(&re);
        /* `permit.commit()` : redémarrage en attente, le permis reste pris. */
    }
    if (!j.confirmed) {
        sj *res = nullptr;
        int q = request(tls, &key, origin.s, (ge_ds_cat(&path, "/confirm"), path.s), "{}", &res, e);
        if (q) {
            rc = q > 0 ? 1 : -1;
            goto out;
        }
        bool conf = val_is(res, "state", "confirmed");
        sj_free(res);
        if (!conf) {
            st_err_set(e, "confirmation non reçue");
            goto out;
        }
        j.confirmed = true;
        if (save_journal(jpath.s, jtext.s, &j, &jtext, e)) goto out;
    }
    rc = 0;
out:
    st_pair_key_clear(&key);
    st_invitation_free(&i);
    if (cfg_ok) st_config_free(&cfg);
    if (cur_ok) st_config_free(&cur);
    if (tls) st_netc_ca_free(tls);
    journal_free(&j);
    ge_ds_free(&origin);
    ge_ds_free(&base);
    ge_ds_free(&jpath);
    st_secret_free(&jtext);
    ge_ds_free(&m);
    ge_ds_free(&path);
    return rc;
}

int st_cli_enroll(const char *config, const char *invitation, bool master, unsigned attempts, st_err *err)
{
    unsigned delay = 10;
    {
        uint8_t r[4];
        if (RAND_bytes(r, 4) == 1) delay = 10 + (unsigned)(((uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 |
                                                            (uint32_t)r[2] << 8 | r[3]) % 21u);
    }
    if (attempts < 1 || attempts > 6) {
        st_err_set(err, "1 à 6 tentatives requises");
        return -1;
    }
    for (unsigned n = 1; n <= attempts; n++) {
        st_err_free(err);
        int r = run_once(config, invitation, master, err);
        st_netc_cleanup();
        if (r == 0) return 0;
        if (r > 0 && n < attempts) {
            st_log("warn", "station_core::enrollment", "appairage temporairement indisponible ; reprise bornée attempt=%u",
                   n);
            sleep(delay);
            continue;
        }
        return -1;
    }
    return -1;
}

int st_cli_invitation_check(const char *t, size_t n)
{
    st_invitation i = {0};
    st_err e = {0};
    int r = invitation_parse(t, n, &i, &e);
    if (!r) {
        char h[65];
        (void)st_invitation_hash(&i, h);
        r = st_enroll_identifier(i.id) ? 0 : -1;
    }
    st_invitation_free(&i);
    st_err_free(&e);
    return r;
}

int st_cli_journal_check(const char *t, size_t n)
{
    journal j;
    st_err e = {0};
    int r = journal_parse(t, n, &j, &e);
    if (!r) {
        ge_ds d = {0};
        journal_text(&d, &j);
        uint8_t *k = nullptr;
        size_t kn = 0;
        st_pair_key key;
        if (st_b64_decode(j.pkcs8, strlen(j.pkcs8), &k, &kn, &d) == 0 && p8_decode(k, kn, &key)) st_pair_key_clear(&key);
        free(k);
        ge_ds_free(&d);
        journal_free(&j);
    }
    st_err_free(&e);
    return r;
}
