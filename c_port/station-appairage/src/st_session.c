/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrats 13 et 20. Une adresse unique et une seule requête provisoire, sans secret. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_provenance.h"
#include "station/st_appairage.h"
#include "station/st_version.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>

#include "station/st_netc.h"
#include "station/st_pairing.h"
#include "station/st_uiauth.h"
#include "station/st_url.h"
#include "../../station/src/st_util.h"

#define MAX_BODY (32u * 1024u)

#include <sys/stat.h>
#include "station/st_files.h"
#include "station/st_correction.h"
#include "station/st_etats.h"
#include "station/st_horloge.h"

/* Nom montré pour un hub trouvé dont l'annonce n'a pas de nom (ou d'avant l'annonce) : « RTKC Hub »
 * pour le programme unique (décision du propriétaire du 17/12/2026, tout renommer en rtkc), le texte
 * exact du Rust (« Hub de RTK Community ») pour les éditions (parité). Un hub qui annonce son nom garde le
 * sien, tel quel. Exportée pour l'essai (st_appairage.h). */
char *st_pair_hub_name(const sj *v)
{
    const sj *n = v ? sj_get(v, "name") : nullptr;
    const char *p = st_prov_texte("Hub de RTK Community", "RTKC Hub");
    size_t k = strlen(p);
    if (n) (void)sj_as_str(n, &p, &k);
    ge_sv t = ge_sv_take_chars((ge_sv){p, k}, 120);
    return st_strndup(t.p, t.n);
}

static bool text_of(const sj *v, const char *k, const char **p, size_t *n)
{
    const sj *x = v && v->kind == SJ_OBJ ? sj_get(v, k) : nullptr;
    return x && sj_as_str(x, p, n);
}

/* Premier certificat (DER) vérifié contre l'AC reçue (racine seule) pour le nom de l'adresse. */
static bool leaf_ok(const uint8_t *der, size_t n, X509 *ca, const char *host)
{
    const unsigned char *p = der;
    X509 *leaf = d2i_X509(nullptr, &p, (long)n);
    X509_STORE *st = X509_STORE_new();
    X509_STORE_CTX *cx = X509_STORE_CTX_new();
    bool ok = leaf && st && cx && X509_STORE_add_cert(st, ca) == 1 && X509_STORE_CTX_init(cx, st, leaf, nullptr) == 1;
    if (ok) {
        X509_VERIFY_PARAM *vp = X509_STORE_CTX_get0_param(cx);
        X509_VERIFY_PARAM_set_hostflags(vp, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
        X509_VERIFY_PARAM_set_purpose(vp, X509_PURPOSE_SSL_SERVER);
        unsigned char ip[16];
        if (inet_pton(AF_INET, host, ip) == 1 || inet_pton(AF_INET6, host, ip) == 1)
            ok = X509_VERIFY_PARAM_set1_ip_asc(vp, host) == 1;
        else
            ok = X509_VERIFY_PARAM_set1_host(vp, host, 0) == 1;
        ok = ok && X509_verify_cert(cx) == 1;
    }
    X509_STORE_CTX_free(cx);
    X509_STORE_free(st);
    X509_free(leaf);
    return ok;
}

/* `CertificateDer::from_pem_slice` : premier élément CERTIFICATE (DER brut). */
static bool first_pem_cert(const char *pem, size_t n, uint8_t **der, size_t *dn)
{
    BIO *b = BIO_new_mem_buf(pem, (int)n);
    bool found = false;
    while (b && !found) {
        char *name = nullptr, *header = nullptr;
        unsigned char *data = nullptr;
        long len = 0;
        if (PEM_read_bio(b, &name, &header, &data, &len) != 1) break;
        if (strcmp(name, "CERTIFICATE") == 0) {
            *der = malloc(len > 0 ? (size_t)len : 1);
            if (*der) {
                memcpy(*der, data, (size_t)len);
                *dn = (size_t)len;
                found = true;
            }
        }
        OPENSSL_free(name);
        OPENSSL_free(header);
        OPENSSL_free(data);
    }
    BIO_free(b);
    return found;
}


/* Le normaliseur retire :443. Distinguer ce choix explicite de l'absence de port. */
bool st_pair_address(const char *input, ge_ds *url)
{
    ge_ds why = {0};
    ge_sv raw = ge_sv_trim(ge_sv_cstr(input));
    bool ok = st_pair_normalize(raw.p, raw.n, url, &why);
    ge_ds_free(&why);
    if (!ok || url->oom || !url->s) return false;
    const char *p = strstr(raw.p, "://");
    p = p ? p + 3 : raw.p;
    const char *end = raw.p + raw.n;
    if (end > p && end[-1] == '/') end--;
    if (*p == '[') {
        p = strchr(p, ']');
        if (!p) return false;
    }
    const char *port = strchr(p, ':');
    if (!port) st_ds_printf(url, ":%d", ST_PAIR_DEFAULT_PORT);
    else {
        unsigned n = 0;
        for (port++; port < end; port++) {
            if (*port < '0' || *port > '9') return false;
            n = n * 10 + (unsigned)(*port - '0');
            if (n > 65535) return false;
        }
        if (!n) return false;
        if (n == 443) ge_ds_cat(url, ":443");
    }
    bool tls = false;
    ge_ds norm = {0};
    ok = !url->oom && st_hub_check_url(url->s, url->len, &tls, &norm, &why) == 0 && tls;
    ge_ds_free(&norm);
    ge_ds_free(&why);
    return ok;
}

/* Un seul créateur, aucun écrasement, même si le fichier est illisible ou tronqué. */
static bool station_key(st_pair_key *key, const char *dir, bool create)
{
    ge_ds path = {0};
    st_ds_printf(&path, "%s/.station-ed25519", dir);
    int fd = path.oom ? -EINVAL : st_ad_read(path.s);
    if (fd == -ENOENT && create && st_pair_key_generate(key)) {
        int rc = st_cf_publish(path.s, key->seed, sizeof key->seed, false);
        st_pair_key_clear(key);
        if (!rc || rc == -EEXIST) fd = st_ad_read(path.s);
    }
    ge_ds_free(&path);
    if (fd < 0) return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600 &&
              st.st_uid == geteuid() && st.st_nlink == 1 && st.st_size == (off_t)sizeof key->seed &&
              read(fd, key->seed, sizeof key->seed) == (ssize_t)sizeof key->seed;
    close(fd);
    return ok;
}

void st_pair_clear(st_pair_session *s)
{
    st_pair_key_clear(&s->key);
    OPENSSL_cleanse(s->nonce, sizeof s->nonce);
    st_netc_ca_free(s->tls);
    free(s->ca);
    free(s->origin);
    free(s->host);
    free(s->opening);
    *s = (st_pair_session){0};
}

bool st_pair_init(st_pair_session *s, struct event_base *base, const char *dir, const char *url,
                  const char *ca, bool verified, bool create)
{
    *s = (st_pair_session){.base = base, .verified = verified};
    st_url u;
    if (st_url_parse(url, strlen(url), &u) != ST_URL_OK) return false;
    ge_sv h;
    if (st_url_host_str(&u, &h)) {
        if (h.n > 2 && h.p[0] == '[') h = ge_sv_of(h.p + 1, h.n - 2);
        s->host = st_strndup(h.p, h.n);
    }
    st_url_free(&u);
    s->origin = st_strdup(url);
    size_t count = 0;
    if (ca) {
        s->ca = st_strdup(ca);
        s->tls = st_netc_ca_new(ca, strlen(ca), &count);
    }
    if (s->host && s->origin && (!ca || (s->tls && count == 1 && s->ca)) && station_key(&s->key, dir, create))
        return true;
    st_pair_clear(s);
    return false;
}

static bool fingerprint(const sj *v, char hex[65])
{
    const char *p;
    size_t n;
    if (!text_of(v, "ca_fingerprint_sha256", &p, &n) || (n != 64 && n != 95)) return false;
    for (size_t j = 0; j < 64; j++) {
        if (n == 95 && j && j % 2 == 0 && *p++ != ':') return false;
        char c = *p++;
        if (c >= 'A' && c <= 'F') c = (char)(c + 32);
        if (!(c >= 'a' && c <= 'f') && !(c >= '0' && c <= '9')) return false;
        hex[j] = c;
    }
    hex[64] = 0;
    return true;
}

static bool deadline(const sj *v, const char *name, int64_t *ms)
{
    const char *p;
    size_t n;
    int32_t zone;
    return text_of(v, name, &p, &n) && st_parse_rfc3339(p, n, ms, &zone);
}

static bool same_field(const sj *v, const char *name, const char *value)
{
    const char *p;
    size_t n;
    return text_of(v, name, &p, &n) && n == strlen(value) && !memcmp(p, value, n);
}

static const char *check_open(st_pair_session *s, const st_http_result *r, const sj *v)
{
    const char *pem, *id, *hn;
    size_t n, len, hnn, dn = 0;
    char fp[65], claimed[65];
    uint8_t *der = nullptr;
    if (!r->peer_der || !text_of(v, "ca_pem", &pem, &n) || strlen(pem) != n ||
        !fingerprint(v, claimed) || !first_pem_cert(pem, n, &der, &dn))
        return "Certificat ou empreinte du hub illisible.";
    st_sha256_hex(der, dn, fp);
    const unsigned char *p = der;
    X509 *ca = d2i_X509(nullptr, &p, (long)dn);
    bool valid = ca && p == der + dn && X509_check_ca(ca) > 0 &&
                 leaf_ok(r->peer_der, r->peer_der_n, ca, s->host);
    free(der);
    X509_free(ca);
    if (!valid) return "Le certificat ne correspond pas à l’autorité ou à l’adresse du hub.";
    if (strcmp(fp, claimed) || (s->announced[0] && strcmp(fp, s->announced)))
        return "L’empreinte de l’autorité du hub ne correspond pas.";
    if (s->ca) {
        if (!first_pem_cert(s->ca, strlen(s->ca), &der, &dn)) return "Autorité illisible.";
        st_sha256_hex(der, dn, claimed);
        free(der);
        if (strcmp(claimed, fp)) return "Autorité du hub modifiée.";
    }
    if (!text_of(v, "id", &id, &len) || len <= 4 || len >= sizeof s->id || memcmp(id, "pr1.", 4) ||
        strspn(id, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_.") != len ||
        !text_of(v, "hub_nonce", &hn, &hnn) || !deadline(v, "expires_at", &s->expires) ||
        !deadline(v, "reveal_before", &s->reveal_before) || s->expires < s->reveal_before)
        return "Identifiant ou échéance d’appairage invalide.";
    s->legacy = s->expires - s->reveal_before <= 10 * 60 * 1000;
    ge_ds pub = {0}, nonce = {0};
    st_b64_encode(&nonce, s->nonce, sizeof s->nonce, false);
    const char *err = nullptr;
    bool ok = !nonce.oom && st_pair_key_public(&s->key, &pub) &&
              st_pair_code(fp, 64, pub.s, pub.len, nonce.s, nonce.len, hn, hnn, s->code, &err);
    ge_ds_free(&pub);
    ge_ds_free(&nonce);
    if (!ok) return "Réponse d’appairage incorrecte.";
    size_t count = 0;
    void *tls = st_netc_ca_new(pem, n, &count);
    if (!tls || count != 1) {
        st_netc_ca_free(tls);
        return "Autorité du hub invalide.";
    }
    st_netc_ca_free(s->tls);
    s->tls = tls;
    free(s->ca);
    s->ca = st_strndup(pem, n);
    if (!s->ca) return "Mémoire épuisée.";
    memcpy(s->id, id, len + 1);
    if (s->announced[0]) s->verified = true;
    return nullptr;
}

/* Une horloge que le noyau ne dit pas synchronisée peut être juste : pile d'horloge, heure réglée
 * à la main, réseau local sans serveur de temps. Attendre cinq minutes, puis essayer si la date est
 * plausible. Le hub garde le dernier mot : il refuse une signature décalée de plus de deux minutes,
 * et ce refus relance l'attente au lieu d'abandonner la demande. */
#define CLOCK_WAIT_MS 300000
#define CLOCK_OLDEST_MS 1796083200000LL /* 1er décembre 2026 */
static int64_t clock_after;

bool st_pair_clock_ok(void)
{
    st_horloge_etat e = st_horloge_etat_noyau();
    if (e == ST_HORLOGE_SYNCHRO) {
        clock_after = 0;
        return true;
    }
    int64_t now = st_mono_ms();
    if (!clock_after) clock_after = e == ST_HORLOGE_INCONNUE ? now : now + CLOCK_WAIT_MS;
    return now >= clock_after && st_now_ms() >= CLOCK_OLDEST_MS;
}

static const char clock_text[] = "En attente de la synchronisation de l’heure de la Station.";

static st_pair_result failure(st_pair_session *s, const st_http_result *r, const sj *v, const char **why)
{
    const char *k = v && sj_get(v, "code") ? "code" : "error";
    if ((r->status == 401 || r->cert == 3 || r->cert == 4) && st_horloge_etat_noyau() != ST_HORLOGE_SYNCHRO) {
        clock_after = st_mono_ms() + CLOCK_WAIT_MS;
        *why = clock_text;
        return ST_PAIR_CLOCK;
    }
    if (r->cert) {
        s->problem = "identity";
        *why = "Certificat du hub refusé. Faites vérifier son identité par l’exploitant.";
        return r->cert == 1 ? ST_PAIR_CA : ST_PAIR_STOP;
    }
    if (r->status == 429) {
        s->problem = "rate_limit";
        *why = "Trop de demandes en attente sur le hub. Attendez ou faites-les refuser par l’opérateur.";
        s->retry = r->has_retry_after && !r->retry_after_bad ? r->retry_after : 300;
        if (!s->retry) s->retry = 1;
        return ST_PAIR_LATER;
    }
    if (r->status == 409) {
        if (same_field(v, k, "ca_changed")) {
            *why = "Autorité du hub modifiée. Vérifiez son identité auprès de l’exploitant.";
            return ST_PAIR_CA;
        }
        if (same_field(v, k, "too_late")) return ST_PAIR_REOPEN;
        if (same_field(v, k, "bad_state") || same_field(v, k, "already_accepted")) return ST_PAIR_READ;
        *why = "Liaison indisponible. Demandez à l’exploitant de la vérifier.";
        return ST_PAIR_STOP;
    }
    if (r->status == 404 && s->op != ST_OPEN) return ST_PAIR_REOPEN;
    if (r->status == 503 && same_field(v, k, "tls_disabled")) {
        s->problem = "https";
        *why = "Demandez à l’exploitant d’activer le service HTTPS des Stations.";
        return ST_PAIR_STOP;
    }
    if (r->kind == ST_HTTP_REQUEST || r->status >= 500) {
        /* Tant qu’aucun hub n’a répondu à cette adresse, elle peut mener au port d’un autre service. */
        bool address = s->op == ST_OPEN && !s->ca && r->kind == ST_HTTP_REQUEST;
        s->problem = address ? "unreachable" : "retry";
        *why = address ? "Hub injoignable. La Station réessaiera automatiquement. Vérifiez aussi l’adresse et le port HTTPS des Stations."
             : "Hub injoignable. La Station réessaiera automatiquement.";
        s->retry = 30;
        return ST_PAIR_LATER;
    }
    s->problem = r->status == 401 ? "signature" : r->status == 403 ? "https" : "bad_reply";
    *why = r->status == 401 ? "Signature refusée. Vérifiez l’heure et la clé de la Station."
         : r->status == 403 ? "Vérifiez le nom du hub et le port HTTPS des Stations avec l’exploitant."
         : "Demande ou réponse d’appairage invalide. Vérifiez la version du logiciel.";
    return ST_PAIR_STOP;
}

static void received(void *arg, st_http_result *r)
{
    st_pair_session *s = arg;
    sj *v = r->body_ok && !r->too_large && r->body.len <= MAX_BODY ? sj_parse(r->body.s, r->body.len) : nullptr;
    const char *why = nullptr;
    st_pair_result result = ST_PAIR_OK;
    if ((r->status == 200 || r->status == 201) && !r->body_ok && !r->too_large && !r->cert) {
        s->retry = 30;
        s->problem = "interrupted";
        why = "Échange interrompu. La Station va réessayer.";
        result = ST_PAIR_LATER;
    } else if (r->kind != ST_HTTP_OK || r->status != (s->op == ST_OPEN ? 201 : 200))
        result = failure(s, r, v, &why);
    else if (!v || v->kind != SJ_OBJ)
        why = "Réponse d’appairage illisible.";
    else if (s->op == ST_WITHDRAW && (same_field(v, "state", "accepted") || same_field(v, "state", "done")))
        result = ST_PAIR_READ; /* déjà acceptée : comme le 409 « already_accepted » */
    else if (s->op == ST_WITHDRAW && !same_field(v, "state", "cancelled") && !same_field(v, "state", "refused") &&
             !same_field(v, "state", "expired"))
        why = "Retrait non confirmé par le hub."; /* seul un état clos vaut retrait */
    else if (s->op == ST_OPEN) {
        why = check_open(s, r, v);
        if (why) s->problem = "identity";
        if (why && s->ca) result = ST_PAIR_CA;
    } else if (s->op == ST_REVEAL && !same_field(v, "code", s->code)) {
        const char *p;
        size_t n;
        why = "La réponse du hub ne correspond pas à cette Station.";
        if (text_of(v, "code", &p, &n)) s->problem = "identity";
    } else if (s->op == ST_REVEAL && !same_field(v, "state", "pending") && !same_field(v, "state", "accepted"))
        why = "Réponse d’appairage illisible.";
    else if (s->op == ST_CONFIRM && !same_field(v, "state", "done"))
        why = "Confirmation non acquittée.";
    if (why && result == ST_PAIR_OK) result = ST_PAIR_STOP;
    /* Le hub ne connaît pas cette demande ou ne l’a jamais présentée : rien à y retirer. */
    if (result == ST_PAIR_REOPEN && s->op != ST_WITHDRAW) s->id[0] = 0;
    s->cb(s->arg, result, v, why);
    sj_free(v);
}

static bool clock_ready(st_pair_session *s)
{
    if (st_pair_clock_ok()) return true;
    s->cb(s->arg, ST_PAIR_CLOCK, nullptr, clock_text);
    return false;
}

static void open_post(st_pair_session *s)
{
    if (!clock_ready(s)) return;
    ge_ds url = {0};
    st_ds_printf(&url, "%s/api/v1/pairing", s->origin);
    if (!s->ca && !s->tls) s->tls = st_netc_insecure_new();
    st_kv h[] = {{"content-type", "application/json"}};
    st_http_req rq = {.method = "POST", .url = url.s, .h = h, .nh = 1, .accept_any = true, .has_body = true,
                      .body = s->opening, .n = strlen(s->opening), .timeout_s = 10, .tls_ctx = s->tls,
                      .limit = MAX_BODY, .no_user_agent = true};
    bool sent = !url.oom && s->tls && st_http_request(s->base, &rq, received, s);
    ge_ds_free(&url);
    if (!sent) s->cb(s->arg, ST_PAIR_STOP, nullptr, "Ouverture impossible.");
}

/* Le client HTTP ne suit aucune redirection. Seul le magasin système sert à cette lecture. */
static void announced(void *arg, st_http_result *r)
{
    st_pair_session *s = arg;
    sj *v = r->status == 200 && r->body_ok && !r->too_large ? sj_parse(r->body.s, r->body.len) : nullptr;
    bool bad = same_field(v, "service", "rtkc-hub") && sj_get(v, "ca_fingerprint_sha256") &&
               !fingerprint(v, s->announced);
    sj_free(v);
    if (s->closing || (r->chain.s && !strcmp(r->chain.s, "abandon")))
        s->cb(s->arg, ST_PAIR_LATER, nullptr, "Fermeture de la Station.");
    else if (bad) {
        s->problem = "identity";
        s->cb(s->arg, ST_PAIR_STOP, nullptr, "L’empreinte annoncée par le hub est mal formée.");
    }
    else open_post(s);
}

void st_pair_open(st_pair_session *s, const char *name, const sj *extra, st_pair_cb cb, void *arg)
{
    s->cb = cb;
    s->arg = arg;
    s->op = ST_OPEN;
    s->problem = "bad_reply";
    s->retry = 0;
    s->announced[0] = 0;
    s->id[0] = 0;
    if (!clock_ready(s)) return;
    ge_ds pub = {0}, js = {0};
    sj *body = sj_clone(extra);
    char commit[65];
    bool ok = body && RAND_bytes(s->nonce, 16) == 1 && st_pair_key_public(&s->key, &pub);
    st_sha256_hex(s->nonce, 16, commit);
    ge_sv nm = ge_sv_take_chars(ge_sv_cstr(name), 64);
    ok = ok && sj_set(body, "station_pub", sj_str(pub.s)) && sj_set(body, "commit", sj_str(commit)) &&
         sj_set(body, "name", sj_strn(nm.p, nm.n)) && sj_set(body, "wait", sj_bool(true)) &&
         sj_set(body, "version", sj_str(ST_VERSION)) && sj_get(body, "pipelines") && sj_len(sj_get(body, "pipelines"));
    if (ok) sj_write(&js, body);
    sj_free(body);
    ge_ds_free(&pub);
    free(s->opening);
    s->opening = st_ds_take(&js);
    if (!ok || !s->opening) {
        cb(arg, ST_PAIR_STOP, nullptr, "La Station ne peut pas préparer la demande.");
        return;
    }
    unsigned char ip[16];
    if (inet_pton(AF_INET, s->host, ip) == 1 || inet_pton(AF_INET6, s->host, ip) == 1) {
        open_post(s);
        return;
    }
    ge_ds url = {0};
    st_ds_printf(&url, "https://%s/.well-known/rtkc-hub", s->host);
    st_http_req rq = {.method = "GET", .url = url.s, .accept_any = true, .timeout_s = 4, .limit = MAX_BODY};
    bool sent = !url.oom && st_http_request(s->base, &rq, announced, s);
    ge_ds_free(&url);
    if (!sent) cb(arg, ST_PAIR_STOP, nullptr, "Lecture de l’annonce impossible.");
}

void st_pair_request(st_pair_session *s, st_pair_op op, st_pair_cb cb, void *arg)
{
    s->cb = cb;
    s->arg = arg;
    s->op = op;
    s->problem = "bad_reply";
    s->retry = 0;
    if (!clock_ready(s)) return;
    if (op == ST_REVEAL && st_now_ms() >= s->reveal_before) {
        cb(arg, ST_PAIR_REOPEN, nullptr, nullptr);
        return;
    }
    ge_ds path = {0}, url = {0}, body = {0}, msg = {0}, sig = {0};
    const char *suffix = op == ST_CONFIRM ? "/confirm" : op == ST_REVEAL ? "/reveal" :
                         op == ST_WITHDRAW ? "/withdraw" : "";
    const char *method = op == ST_POLL ? "GET" : "POST";
    st_ds_printf(&path, "/api/v1/pairing/%s%s", s->id, suffix);
    st_ds_printf(&url, "%s%s", s->origin, path.s ? path.s : "");
    if (op == ST_REVEAL) {
        ge_ds_cat(&body, "{\"station_nonce\":\"");
        st_b64_encode(&body, s->nonce, sizeof s->nonce, false);
        ge_ds_cat(&body, "\"}");
    } else if (op != ST_POLL) ge_ds_cat(&body, "{}");
    int64_t t = st_now_ms() / 1000;
    char tv[24];
    snprintf(tv, sizeof tv, "%lld", (long long)t);
    bool ok = s->tls && s->ca && s->id[0] && !path.oom && !body.oom && !url.oom &&
              st_pair_sign(&s->key, method, path.s, t, body.s ? body.s : "", body.len, &msg, &sig);
    st_kv h[] = {{"x-pairing-time", tv}, {"x-pairing-signature", sig.s}, {"content-type", "application/json"}};
    st_http_req rq = {.method = method, .url = url.s, .h = h, .nh = 3, .accept_any = true, .has_body = body.len > 0,
                      .body = body.s ? body.s : "", .n = body.len, .timeout_s = op != ST_WITHDRAW ? 10 : s->wait_s ? s->wait_s : 5,
                      .tls_ctx = s->tls, .limit = MAX_BODY, .no_user_agent = true};
    ok = ok && st_http_request(s->base, &rq, received, s);
    ge_ds_free(&path);
    ge_ds_free(&url);
    ge_ds_free(&body);
    ge_ds_free(&msg);
    ge_ds_free(&sig);
    if (!ok) cb(arg, ST_PAIR_STOP, nullptr, "Envoi de la demande impossible.");
}

void st_pair_remember(const char *base, const char *url)
{
    ge_ds p = {0};
    st_ds_printf(&p, "%s/%s", base, ST_PAIR_LAST_HUB);
    if (!p.oom && st_cf_publish(p.s, url, strlen(url), true) != 0)
        fprintf(stderr, "Adresse du hub non mémorisée.\n");
    ge_ds_free(&p);
}
