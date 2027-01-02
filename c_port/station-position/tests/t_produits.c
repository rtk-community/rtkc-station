/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Essais du téléchargement des données précises (include/station/st_produits.h) et du débit borné du client
 * HTTP (station/st_netc.h), face à un serveur HTTPS sur 127.0.0.1, dans la même boucle. Aucun vrai serveur :
 * position.mk lance ce programme sans réseau extérieur. Deux dossiers en mémoire en arguments, dont un de
 * 64 Kio. */
#define _DEFAULT_SOURCE 1
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/bufferevent_ssl.h>
#include <event2/event.h>
#include <event2/listener.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "station/st_calcul.h"
#include "station/st_netc.h"
#include "station/st_produits.h"
#include "../../station/src/st_util.h"

static int echecs, essais;
#define VERIFIE(c)                                                                                 \
    do {                                                                                           \
        essais++;                                                                                  \
        if (!(c)) {                                                                                \
            echecs++;                                                                              \
            fprintf(stderr, "%s:%d : échec : %s\n", __FILE__, __LINE__, #c);                       \
        }                                                                                          \
    } while (0)

static struct event_base *g_base;
static int64_t g_jour; /* 2026-12-26, jour 360 */
static char g_dir[256];

static double montre(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ==== Serveur ================================================================================= */
typedef enum { ENTIER, COUPE, MUET, GOUTTES } mode;
typedef struct {
    const char *chemin; /* fin du chemin demandé ; nullptr : tous */
    int fois;           /* réponses à donner ; négatif : toujours */
    int statut;
    const char *entetes; /* lignes finies par CRLF */
    size_t corps;
    mode m;
    bool sans_longueur;
} regle;

static regle g_regles[32];
static size_t g_nr;
static ge_ds g_vu;  /* un chemin par ligne */
static ge_ds g_tete; /* dernière requête reçue */
static int g_requetes, g_ouvertes, g_ouvertes_max, g_clair;
static unsigned g_port, g_port_clair;
static SSL_CTX *g_ssl;

typedef struct {
    struct bufferevent *b;
    struct event *ev;
    size_t reste;
    bool fermer;
} conn;
static conn *g_conns[16];

static uint8_t octet(size_t i) { return (uint8_t)((i * 31 + (i >> 8)) & 255); }

static void conn_fermer(conn *c)
{
    for (size_t k = 0; k < 16; k++)
        if (g_conns[k] == c) g_conns[k] = nullptr;
    if (c->ev) event_free(c->ev);
    bufferevent_free(c->b);
    free(c);
    g_ouvertes--;
}

static void c_evenement(struct bufferevent *b, short quoi, void *arg)
{
    (void)b;
    if (quoi & (BEV_EVENT_EOF | BEV_EVENT_ERROR)) conn_fermer(arg);
}
static void c_ecrit(struct bufferevent *b, void *arg)
{
    conn *c = arg;
    if (c->fermer && evbuffer_get_length(bufferevent_get_output(b)) == 0) conn_fermer(c);
}
static void c_goutte(evutil_socket_t fd, short quoi, void *arg)
{
    (void)fd;
    (void)quoi;
    conn *c = arg;
    if (c->reste) c->reste--, (void)bufferevent_write(c->b, "x", 1);
}

static void repondre(conn *c, const regle *r)
{
    struct evbuffer *o = bufferevent_get_output(c->b);
    (void)evbuffer_add_printf(o, "HTTP/1.1 %d Essai\r\n%s", r ? r->statut : 404, r && r->entetes ? r->entetes : "");
    size_t n = r ? r->corps : 0;
    if (!r || !r->sans_longueur) (void)evbuffer_add_printf(o, "Content-Length: %zu\r\n", n);
    (void)evbuffer_add(o, "\r\n", 2);
    if (r && r->m == MUET) return;
    if (r && r->m == GOUTTES) {
        c->reste = n;
        c->ev = event_new(g_base, -1, EV_PERSIST, c_goutte, c);
        struct timeval t = {0, 100000};
        event_add(c->ev, &t);
        return;
    }
    if (r && r->m == COUPE) n /= 2;
    uint8_t *b = malloc(n ? n : 1);
    if (!b) exit(2);
    for (size_t k = 0; k < n; k++) b[k] = octet(k);
    (void)evbuffer_add(o, b, n);
    free(b);
    c->fermer = r && (r->m == COUPE || r->sans_longueur);
}

static void c_lire(struct bufferevent *b, void *arg)
{
    struct evbuffer *in = bufferevent_get_input(b);
    struct evbuffer_ptr p = evbuffer_search(in, "\r\n\r\n", 4, nullptr);
    if (p.pos < 0) return;
    g_tete.len = 0;
    size_t n = (size_t)p.pos + 4;
    char *t = malloc(n + 1);
    if (!t) exit(2);
    (void)evbuffer_remove(in, t, n);
    t[n] = '\0';
    ge_ds_catn(&g_tete, t, n);
    char *fin = strncmp(t, "GET ", 4) ? nullptr : strchr(t + 4, ' ');
    if (!fin) exit(2);
    *fin = '\0';
    st_ds_printf(&g_vu, "%s\n", t + 4);
    g_requetes++;
    size_t l = strlen(t + 4);
    const regle *r = nullptr;
    for (size_t k = 0; !r && k < g_nr; k++) {
        size_t m = g_regles[k].chemin ? strlen(g_regles[k].chemin) : 0;
        if (!g_regles[k].fois || (m && (m > l || strcmp(t + 4 + l - m, g_regles[k].chemin) != 0))) continue;
        r = &g_regles[k];
        if (r->fois > 0) g_regles[k].fois--;
    }
    free(t);
    repondre(arg, r);
}

static void accepter(struct evconnlistener *l, evutil_socket_t fd, struct sockaddr *a, int n, void *arg)
{
    (void)l;
    (void)a;
    (void)n;
    conn *c = calloc(1, sizeof *c);
    if (!c) exit(2);
    if (arg) {
        SSL *s = SSL_new(g_ssl);
        c->b = s ? bufferevent_openssl_socket_new(g_base, fd, s, BUFFEREVENT_SSL_ACCEPTING, BEV_OPT_CLOSE_ON_FREE) : nullptr;
    } else {
        g_clair++;
        c->b = bufferevent_socket_new(g_base, fd, BEV_OPT_CLOSE_ON_FREE);
    }
    if (!c->b) exit(2);
    size_t k = 0;
    while (k < 16 && g_conns[k]) k++;
    if (k == 16) exit(2);
    g_conns[k] = c;
    if (++g_ouvertes > g_ouvertes_max) g_ouvertes_max = g_ouvertes;
    bufferevent_setcb(c->b, c_lire, c_ecrit, c_evenement, c);
    (void)bufferevent_enable(c->b, EV_READ | EV_WRITE);
}

static struct evconnlistener *ecouter(bool tls, unsigned *port)
{
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof a;
    static int oui;
    struct evconnlistener *l =
        evconnlistener_new_bind(g_base, accepter, tls ? &oui : nullptr, LEV_OPT_CLOSE_ON_FREE, 8, (struct sockaddr *)&a, sizeof a);
    if (!l || getsockname(evconnlistener_get_fd(l), (struct sockaddr *)&a, &n) != 0) exit(2);
    *port = ntohs(a.sin_port);
    return l;
}

/* Certificat d'essai de 127.0.0.1, fait à chaque fois ; rend les racines du client. */
static void *certificat(void)
{
    EVP_PKEY *k = EVP_EC_gen("P-256");
    X509 *x = X509_new();
    if (!k || !x) exit(2);
    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x), 3600);
    X509_set_pubkey(x, k);
    X509_NAME *nom = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(nom, "CN", MBSTRING_ASC, (const unsigned char *)"essai", -1, -1, 0);
    X509_set_issuer_name(x, nom);
    X509_EXTENSION *e = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, "IP:127.0.0.1");
    if (!e || !X509_add_ext(x, e, -1) || !X509_sign(x, k, EVP_sha256())) exit(2);
    X509_EXTENSION_free(e);
    g_ssl = SSL_CTX_new(TLS_server_method());
    if (!g_ssl || SSL_CTX_use_certificate(g_ssl, x) != 1 || SSL_CTX_use_PrivateKey(g_ssl, k) != 1) exit(2);
    BIO *b = BIO_new(BIO_s_mem());
    char *p;
    size_t n;
    if (!b || !PEM_write_bio_X509(b, x)) exit(2);
    long l = BIO_get_mem_data(b, &p);
    void *ca = st_netc_ca_new(p, (size_t)l, &n);
    if (!ca || n != 1) exit(2);
    BIO_free(b);
    X509_free(x);
    EVP_PKEY_free(k);
    return ca;
}

/* ==== Outils ================================================================================== */
#define LOT_A "Last-Modified: Sun, 27 Dec 2026 16:05:00 GMT\r\n"
#define LOT_B "Last-Modified: Sun, 27 Dec 2026 16:19:59 GMT\r\n"
#define LOT_C "Last-Modified: Sun, 27 Dec 2026 16:20:00 GMT\r\n"

static void regler(const regle *r, size_t n)
{
    if (n > sizeof g_regles / sizeof *g_regles) exit(2);
    memcpy(g_regles, r, n * sizeof *r);
    g_nr = n;
    g_requetes = 0;
    g_ouvertes_max = g_ouvertes;
    g_vu.len = 0;
    if (g_vu.s) g_vu.s[0] = '\0';
}
/* Une règle : chemin, fois, statut, en-têtes, puis au besoin corps, mode, sans_longueur (nuls sinon). */
#define R_(c, f, s, e, n, mo, sl, ...) {c, f, s, e, n, mo, sl}
#define R(...) R_(__VA_ARGS__, 0, 0, 0, 0)
#define REGLER(...) regler((const regle[]){__VA_ARGS__}, sizeof((const regle[]){__VA_ARGS__}) / sizeof(regle))

static const char *ch(const char *nom)
{
    static char b[2][400];
    static unsigned k;
    k ^= 1;
    snprintf(b[k], sizeof b[k], "%s/%s", g_dir, nom);
    return b[k];
}

/* Nombre de fichiers de « travail ». */
static int restes(void)
{
    DIR *d = opendir(ch("travail"));
    int n = 0;
    if (!d) exit(2);
    while (readdir(d)) n++;
    closedir(d);
    return n - 2;
}

static void vider(void)
{
    DIR *d = opendir(ch("travail"));
    struct dirent *f;
    if (!d) exit(2);
    while ((f = readdir(d)) != nullptr)
        if (f->d_name[0] != '.') (void)unlinkat(dirfd(d), f->d_name, 0);
    closedir(d);
}

/* Le fichier du disque est celui du serveur, et son empreinte est la bonne. */
static bool pareil(const char *nom, const st_prod_fichier *f, size_t n)
{
    size_t m = 0;
    char *t = st_read_small(ch(nom), (size_t)64 << 20, &m), hex[65];
    bool ok = t && m == n && f->taille == n;
    for (size_t k = 0; ok && k < n; k++) ok = (uint8_t)t[k] == octet(k);
    unsigned char h[32];
    unsigned l;
    ok = ok && EVP_Digest(t, m, h, &l, EVP_sha256(), nullptr) == 1;
    for (unsigned k = 0; ok && k < 32; k++) snprintf(hex + 2 * k, 3, "%02x", h[k]);
    ok = ok && !strcmp(hex, f->sha256);
    free(t);
    return ok;
}

static st_prod_fin g_fin;
static int g_fins;
static void fini(void *ctx, const st_prod_fin *f)
{
    (void)ctx;
    g_fin = *f;
    g_fins++;
    event_base_loopbreak(g_base);
}
static void trop(evutil_socket_t fd, short quoi, void *arg)
{
    (void)fd;
    (void)quoi;
    *(bool *)arg = true;
    event_base_loopbreak(g_base);
}

/* Laisse tourner la boucle `ms`, ou jusqu'à la fin de la demande si `fin`. */
static bool tourner(int ms, bool fin)
{
    bool delai = false;
    int avant = g_fins;
    struct event *e = evtimer_new(g_base, trop, &delai);
    struct timeval t = {ms / 1000, (suseconds_t)(ms % 1000) * 1000};
    if (!e || evtimer_add(e, &t) != 0) exit(2);
    do (void)event_base_dispatch(g_base);
    while (!delai && !(fin && g_fins != avant));
    event_free(e);
    return !delai;
}

static st_prod_issue attendre(void)
{
    if (!tourner(120000, true)) {
        fputs("aucune fin après deux minutes\n", stderr);
        exit(2);
    }
    /* Une seule fin par demande. */
    (void)tourner(20, false);
    return g_fin.issue;
}
static st_prod_issue lot(st_prod *p, bool final)
{
    g_fins = 0;
    if (!st_prod_lancer_lot(p, g_jour, final, fini, nullptr)) exit(2);
    st_prod_issue i = attendre();
    VERIFIE(g_fins == 1 && !g_fin.table && (i == ST_PROD_OK ? restes() == 3 : restes() == 0));
    vider();
    return i;
}

/* ==== Essais ================================================================================== */
static void t_noms(void)
{
    char n[ST_PROD_NOM + 1], a[ST_PROD_ADRESSE + 1];
    VERIFIE(st_prod_nom(ST_PROD_ORBITES, g_jour, false, n) && !strcmp(n, "COD0OPSRAP_20263600000_01D_05M_ORB.SP3"));
    VERIFIE(st_prod_nom(ST_PROD_HORLOGES, g_jour, false, n) && !strcmp(n, "COD0OPSRAP_20263600000_01D_30S_CLK.CLK"));
    VERIFIE(st_prod_nom(ST_PROD_BIAIS, g_jour, true, n) && !strcmp(n, "COD0OPSFIN_20263600000_01D_01D_OSB.BIA"));
    VERIFIE(st_prod_adresse(nullptr, ST_PROD_ORBITES, g_jour, false, false, a) &&
            !strcmp(a, "https://www.aiub.unibe.ch/download/CODE/COD0OPSRAP_20263600000_01D_05M_ORB.SP3"));
    VERIFIE(st_prod_adresse(nullptr, ST_PROD_BIAIS, g_jour, true, true, a) &&
            !strcmp(a, "https://www.aiub.unibe.ch/download/CODE/2026/COD0OPSFIN_20263600000_01D_01D_OSB.BIA.gz"));
    int64_t j;
    VERIFIE(st_prep_jour(2028, 12, 31, &j) && st_prod_nom(ST_PROD_BIAIS, j, false, n) && strstr(n, "_20283660000_"));
    VERIFIE(st_prep_jour(2027, 1, 1, &j) && st_prod_nom(ST_PROD_BIAIS, j, false, n) && strstr(n, "_20270010000_"));
    VERIFIE(!st_prod_nom(ST_PROD_LOT, g_jour, false, n) && !st_prod_nom(ST_PROD_BIAIS, -1, false, n) && !st_prod_nom(ST_PROD_BIAIS, INT64_MAX, false, n));

    int64_t t = 0;
    VERIFIE(st_prod_date_http("Sun, 27 Dec 2026 16:05:07 GMT", &t) && t == ((g_jour + 1) * 86400 + 16 * 3600 + 5 * 60 + 7) * 1000);
    static const char *const FAUX[] = {"", "Sat, 27 Dec 2026 16:05:07 GMT", "Sun, 27 dec 2026 16:05:07 GMT", "Sun, 27 Dec 2026 24:05:07 GMT",
                                       "Sun, 27 Dec 2026 16:05:07 UTC", "Sun, 31 Feb 2026 16:05:07 GMT", "Sunday, 27-Dec-26 16:05:07 GMT", "3600",
                                       "Sun, 27 Dec 2026 16:05:07 GMT "};
    for (size_t k = 0; k < sizeof FAUX / sizeof *FAUX; k++) VERIFIE(!st_prod_date_http(FAUX[k], &t));
    VERIFIE(!st_prod_date_http(nullptr, &t));

    static const struct {
        const char *vers, *v;
    } R[] = {{"https://autre.invalid/x?y=1", "https://autre.invalid/x?y=1"}, {"/z", "https://a.invalid:8443/z"},
             {"//b.invalid/z", "https://b.invalid/z"}, {"http://a.invalid/x", nullptr}, {"HTTP://a.invalid/x", nullptr},
             {"ftp://a.invalid/x", nullptr}, {"file:///etc/passwd", nullptr}, {"x", nullptr}, {"", nullptr}, {"https://moi@a.invalid/", nullptr},
             {"https://moi:secret@a.invalid/", nullptr}, {"https://", nullptr}, {"https://a.invalid/\xff", nullptr}};
    char u[64];
    for (size_t k = 0; k < sizeof R / sizeof *R; k++) {
        bool ok = st_prod_redirection("https://a.invalid:8443/de", R[k].vers, u, sizeof u);
        VERIFIE(ok == (R[k].v != nullptr) && (!ok || !strcmp(u, R[k].v)));
    }
    VERIFIE(!st_prod_redirection("https://a.invalid/", "https://a.invalid/une-adresse-qui-ne-tient-pas-dans-la-place-donnee", u, sizeof u));

    VERIFIE(st_prod_place_ok(500000000, 1000000000) && !st_prod_place_ok(499999999, 1000000000));
    VERIFIE(!st_prod_place_ok(1000000000, 10000000000) && st_prod_place_ok(1010000000, 10000000000) && !st_prod_place_ok(2, 1) && !st_prod_place_ok(0, 0));
}

static void t_lot(st_prod *p)
{
    char a[2 * ST_PROD_ADRESSE];
    REGLER(R("ORB.SP3", -1, 200, LOT_A, 30000), R("OSB.BIA", -1, 200, LOT_A, 7), R("CLK.CLK", -1, 200, LOT_B, 200001));
    g_fins = 0;
    st_prod_avance av;
    st_prod_avancement(p, &av);
    VERIFIE(!av.en_cours);
    VERIFIE(st_prod_lancer_lot(p, g_jour, false, fini, nullptr) && !g_fins);
    st_prod_avancement(p, &av);
    VERIFIE(av.en_cours && !av.table && av.n == 1 && av.total == 3 && !av.recus);
    VERIFIE(!st_prod_lancer_lot(p, g_jour, false, fini, nullptr) && !st_prod_lancer_table(p, fini, nullptr)); /* une seule demande */
    VERIFIE(attendre() == ST_PROD_OK && g_fins == 1 && g_fin.statut == 200 && restes() == 3);
    VERIFIE(pareil("travail/COD0OPSRAP_20263600000_01D_05M_ORB.SP3", &g_fin.f[ST_PROD_ORBITES], 30000));
    VERIFIE(pareil("travail/COD0OPSRAP_20263600000_01D_01D_OSB.BIA", &g_fin.f[ST_PROD_BIAIS], 7));
    VERIFIE(pareil("travail/COD0OPSRAP_20263600000_01D_30S_CLK.CLK", &g_fin.f[ST_PROD_HORLOGES], 200001));
    snprintf(a, sizeof a, "https://127.0.0.1:%u/CODE/COD0OPSRAP_20263600000_01D_30S_CLK.CLK", g_port);
    VERIFIE(!strcmp(g_fin.f[ST_PROD_HORLOGES].adresse, a) && g_fin.f[ST_PROD_HORLOGES].date_ms == ((g_jour + 1) * 86400 + 16 * 3600 + 19 * 60 + 59) * 1000);
    VERIFIE(g_requetes == 3 && g_ouvertes_max == 1); /* un fichier à la fois */
    /* Client nommé, sans version, une seule fois. */
    const char *ua = strstr(g_tete.s, "user-agent: RTKC-Station\r\n");
    VERIFIE(ua && !strstr(ua + 1, "user-agent") && !strstr(g_tete.s, "User-Agent") && !strstr(g_tete.s, "uthorization") && !strstr(g_tete.s, "ookie"));
    struct stat s;
    VERIFIE(stat(ch("travail/COD0OPSRAP_20263600000_01D_01D_OSB.BIA"), &s) == 0 && (s.st_mode & 07777) == 0600);
    vider();
    /* Rapides : « .gz » seulement après un 404 ; finals : l'inverse. */
    REGLER(R("CLK.CLK.gz", -1, 200, LOT_A, 9), R("ORB.SP3", -1, 200, LOT_A, 9), R("BIA", -1, 200, LOT_A, 9));
    VERIFIE(lot(p, false) == ST_PROD_OK && !strcmp(g_fin.f[ST_PROD_HORLOGES].nom, "COD0OPSRAP_20263600000_01D_30S_CLK.CLK.gz") &&
            !strcmp(g_fin.f[ST_PROD_ORBITES].nom, "COD0OPSRAP_20263600000_01D_05M_ORB.SP3") && g_requetes == 4);
    REGLER(R("SP3.gz", -1, 200, LOT_A, 9), R("BIA.gz", -1, 200, LOT_A, 9), R("CLK", -1, 200, LOT_A, 9));
    VERIFIE(lot(p, true) == ST_PROD_OK && g_requetes == 4 &&
            !strcmp(g_vu.s, "/CODE/2026/COD0OPSFIN_20263600000_01D_05M_ORB.SP3.gz\n/CODE/2026/COD0OPSFIN_20263600000_01D_01D_OSB.BIA.gz\n"
                            "/CODE/2026/COD0OPSFIN_20263600000_01D_30S_CLK.CLK.gz\n/CODE/2026/COD0OPSFIN_20263600000_01D_30S_CLK.CLK\n"));
    /* Pas publié : deux demandes, et rien ne reste des fichiers déjà reçus. */
    REGLER(R("ORB.SP3", -1, 200, LOT_A, 9), R("BIA", -1, 200, LOT_A, 9));
    VERIFIE(lot(p, false) == ST_PROD_ABSENT && g_requetes == 4 && g_fin.statut == 404 && !g_fin.f[0].nom[0]);
    /* Un reste d'une réception coupée ne gêne pas. */
    int fd = open(ch("travail/COD0OPSRAP_20263600000_01D_05M_ORB.SP3.part"), O_WRONLY | O_CREAT, 0644);
    VERIFIE(fd >= 0 && close(fd) == 0);
    REGLER(R(nullptr, -1, 200, LOT_A, 5));
    VERIFIE(lot(p, false) == ST_PROD_OK && g_fin.f[0].taille == 5);
}

static void t_refus(st_prod *p)
{
    static const struct {
        int statut;
        const char *entetes;
        st_prod_issue i;
        bool attendre;
        uint64_t min, max;
    } T[] = {{403, nullptr, ST_PROD_REFUSE, false, 0, 0},
             {429, "Retry-After: 120\r\n", ST_PROD_REFUSE, true, 120, 120},
             {403, "Retry-After: bientot\r\n", ST_PROD_REFUSE, true, 86400, 86400},
             {429, "Retry-After: Wed, 01 Jan 2020 00:00:00 GMT\r\n", ST_PROD_REFUSE, true, 0, 0},
             {503, "Retry-After: Mon, 01 Jan 2125 00:00:00 GMT\r\n", ST_PROD_SERVEUR, true, 86400ull * 365 * 90, 86400ull * 365 * 200},
             {503, "Retry-After: 99999999999999999999\r\n", ST_PROD_SERVEUR, true, 86400, 86400},
             {500, nullptr, ST_PROD_SERVEUR, false, 0, 0},
             {410, nullptr, ST_PROD_SERVEUR, false, 0, 0},
             {206, nullptr, ST_PROD_SERVEUR, false, 0, 0},
             {204, nullptr, ST_PROD_SERVEUR, false, 0, 0},
             {304, nullptr, ST_PROD_SERVEUR, false, 0, 0},
             {302, nullptr, ST_PROD_SERVEUR, false, 0, 0}};
    for (size_t k = 0; k < sizeof T / sizeof *T; k++) {
        REGLER(R(nullptr, -1, T[k].statut, T[k].entetes, 10));
        VERIFIE(lot(p, false) == T[k].i && g_fin.statut == T[k].statut);
        VERIFIE(g_requetes == 1); /* jamais insisté */
        VERIFIE(g_fin.attendre == T[k].attendre && g_fin.attendre_s >= T[k].min && g_fin.attendre_s <= T[k].max);
    }
}

static void t_redirections(st_prod *p)
{
    char l[7][128];
    for (int k = 0; k < 7; k++) {
        if (k & 1)
            snprintf(l[k], sizeof l[k], "Location: /r%d\r\n", k);
        else
            snprintf(l[k], sizeof l[k], "Location: https://127.0.0.1:%u/r%d\r\n", g_port, k);
    }
    /* Cinq passent, pour chaque fichier. */
    REGLER(R("r0", -1, 301, l[1], 3), R("r1", -1, 302, l[2]), R("r2", -1, 307, l[3]), R("r3", -1, 308, l[4]), R("r4", -1, 200, LOT_A, 100),
           R(nullptr, -1, 303, l[0]));
    VERIFIE(lot(p, false) == ST_PROD_OK && g_requetes == 18 && g_fin.f[0].taille == 100 && strstr(g_fin.f[0].adresse, "ORB.SP3"));
    VERIFIE(strstr(g_tete.s, "user-agent: RTKC-Station\r\n"));
    REGLER(R("r0", -1, 301, l[1]), R("r1", -1, 302, l[2]), R("r2", -1, 307, l[3]), R("r3", -1, 308, l[4]), R("r4", -1, 302, l[5]),
           R("r5", -1, 200, LOT_A, 100), R(nullptr, -1, 303, l[0]));
    VERIFIE(lot(p, false) == ST_PROD_SERVEUR && g_requetes == 6);
    /* Vers http : refusée, et personne n'est appelé. */
    char clair[128];
    snprintf(clair, sizeof clair, "Location: http://127.0.0.1:%u/x\r\n", g_port_clair);
    g_clair = 0;
    REGLER(R(nullptr, -1, 302, clair));
    VERIFIE(lot(p, false) == ST_PROD_REDIRIGE && g_requetes == 1 && g_clair == 0);
    /* Pas trouvé après une redirection : l'autre forme est demandée au premier serveur. */
    REGLER(R("r0", -1, 404, nullptr), R(".SP3", -1, 302, l[0]), R(nullptr, -1, 200, LOT_A, 4));
    VERIFIE(lot(p, false) == ST_PROD_OK && g_requetes == 5 && strstr(g_fin.f[0].nom, ".SP3.gz"));
}

static void t_abimes(st_prod *p, st_prod *lent)
{
    /* Coupé une fois : repris ; deux fois : rendu, sans rien laisser. */
    REGLER(R("CLK", 1, 200, LOT_A, 50000, COUPE), R(nullptr, -1, 200, LOT_A, 50000));
    VERIFIE(lot(p, false) == ST_PROD_OK && g_requetes == 4 && g_fin.f[ST_PROD_HORLOGES].taille == 50000);
    REGLER(R("CLK", 2, 200, LOT_A, 50000, COUPE), R(nullptr, -1, 200, LOT_A, 50000));
    VERIFIE(lot(p, false) == ST_PROD_ABIME && g_requetes == 4);
    /* Page d'accueil d'un réseau d'hôtel, ou fichier vide. */
    REGLER(R(nullptr, -1, 200, "Content-Type: Text/HTML; charset=utf-8\r\n" LOT_A, 500));
    VERIFIE(lot(p, false) == ST_PROD_ABIME && g_requetes == 2);
    REGLER(R(nullptr, -1, 200, LOT_A, 0));
    VERIFIE(lot(p, false) == ST_PROD_ABIME && g_requetes == 2);
    /* Muet, puis au compte-gouttes : les deux délais. */
    double t = montre();
    REGLER(R(nullptr, -1, 200, LOT_A, 500, MUET));
    VERIFIE(lot(lent, false) == ST_PROD_RESEAU && montre() - t >= 0.9);
    t = montre();
    REGLER(R(nullptr, -1, 200, LOT_A, 500, GOUTTES));
    VERIFIE(lot(lent, false) == ST_PROD_RESEAU && montre() - t >= 1.9 && g_requetes == 1);
    /* Publiés ensemble : à moins de 15 min. */
    REGLER(R("CLK", -1, 200, LOT_C, 5), R(nullptr, -1, 200, LOT_A, 5));
    VERIFIE(lot(p, false) == ST_PROD_MELANGE && g_requetes == 6);
    REGLER(R("CLK", 1, 200, LOT_C, 5), R(nullptr, -1, 200, LOT_A, 5));
    VERIFIE(lot(p, false) == ST_PROD_OK && g_requetes == 6);
    REGLER(R("CLK", -1, 200, nullptr, 5), R(nullptr, -1, 200, LOT_A, 5));
    VERIFIE(lot(p, false) == ST_PROD_MELANGE);
    REGLER(R(nullptr, -1, 200, "Last-Modified: hier\r\n", 5));
    VERIFIE(lot(p, false) == ST_PROD_MELANGE); /* aucune date lisible : rien ne dit qu'ils vont ensemble */
}

static bool place_fausse(void *arg, uint64_t *libres, uint64_t *total)
{
    *libres = *(uint64_t *)arg;
    *total = 100000000000;
    return *libres != 0;
}

static void t_disque(const st_prod_essai *o, const char *plein)
{
    uint64_t libres = 5000000000;
    st_prod_essai s = *o;
    s.place = place_fausse;
    s.place_arg = &libres;
    s.taille_max = 100000;
    st_prod *p = st_prod_new(g_base, g_dir, &s);
    if (!p) exit(2);
    REGLER(R(nullptr, -1, 200, LOT_A, 100000));
    VERIFIE(lot(p, false) == ST_PROD_SANS_PLACE && g_requetes == 0); /* disque rempli à 95 % : rien n'est demandé */
    libres = 0;
    VERIFIE(lot(p, false) == ST_PROD_DISQUE && g_requetes == 0);
    libres = 50000000000;
    VERIFIE(lot(p, false) == ST_PROD_OK);
    REGLER(R(nullptr, -1, 200, LOT_A, 100001));
    VERIFIE(lot(p, false) == ST_PROD_TROP_GROS && g_requetes == 1);
    REGLER(R(nullptr, -1, 200, LOT_A, 100001, ENTIER, true)); /* taille non annoncée */
    VERIFIE(lot(p, false) == ST_PROD_TROP_GROS);
    st_prod_free(p);
    /* La carte se remplit pendant la réception. */
    char garde[sizeof g_dir];
    memcpy(garde, g_dir, sizeof garde);
    snprintf(g_dir, sizeof g_dir, "%s", plein);
    if (mkdir(ch("travail"), 0700) != 0) exit(2);
    p = st_prod_new(g_base, g_dir, &s);
    if (!p) exit(2);
    REGLER(R(nullptr, -1, 200, LOT_A, 90000));
    VERIFIE(lot(p, false) == ST_PROD_SANS_PLACE);
    st_prod_free(p);
    /* Dossier disparu. */
    p = st_prod_new(g_base, "/dev/null/position", &s);
    if (!p) exit(2);
    REGLER(R(nullptr, -1, 200, LOT_A, 9));
    VERIFIE(lot(p, false) == ST_PROD_DISQUE && g_requetes == 0);
    st_prod_free(p);
    memcpy(g_dir, garde, sizeof garde);
}

static void t_table(st_prod *p)
{
    REGLER(R("igs20.atx.gz", -1, 200, LOT_A, 70000));
    g_fins = 0;
    VERIFIE(st_prod_lancer_table(p, fini, nullptr) && attendre() == ST_PROD_OK && g_fin.table && !strcmp(g_fin.antennes.nom, "igs20.atx.gz") &&
            pareil("igs20.atx.gz", &g_fin.antennes, 70000) && restes() == 0 && !g_fin.f[0].nom[0]);
    st_prod_fichier f = g_fin.antennes;
    /* Une reprise ratée garde l'ancienne, et l'autre forme n'est pas demandée. */
    REGLER(R(nullptr, 0, 0, nullptr, 0));
    VERIFIE(st_prod_lancer_table(p, fini, nullptr) && attendre() == ST_PROD_ABSENT && g_requetes == 1 && pareil("igs20.atx.gz", &f, 70000));
    REGLER(R(nullptr, -1, 200, LOT_A, 60000, COUPE));
    VERIFIE(st_prod_lancer_table(p, fini, nullptr) && attendre() == ST_PROD_ABIME && g_requetes == 2 && pareil("igs20.atx.gz", &f, 70000) && restes() == 0);
    REGLER(R(nullptr, -1, 200, nullptr, 60000));
    VERIFIE(st_prod_lancer_table(p, fini, nullptr) && attendre() == ST_PROD_OK && !g_fin.antennes.date_ms && pareil("igs20.atx.gz", &g_fin.antennes, 60000));
}

static void relancer(void *ctx, const st_prod_fin *f)
{
    st_prod *p = ctx;
    if (++g_fins == 1) {
        VERIFIE(f->issue == ST_PROD_OK && st_prod_lancer_lot(p, g_jour, false, relancer, p));
        return;
    }
    g_fin = *f;
    st_prod_free(p);
    event_base_loopbreak(g_base);
}

static void t_arret(const st_prod_essai *o, st_prod *p)
{
    st_prod_avance av;
    g_fins = 0;
    st_prod_arreter(p); /* rien en cours : sans effet */
    /* À tout moment : avant la connexion, pendant TLS, pendant la réception, entre deux fichiers, à la fin. */
    REGLER(R(nullptr, -1, 200, LOT_A, 30000));
    for (int k = 0; k < 60; k++) {
        VERIFIE(st_prod_lancer_lot(p, g_jour, false, fini, nullptr));
        for (int i = 0; i < k && !g_fins; i++) (void)event_base_loop(g_base, EVLOOP_ONCE);
        if (g_fins) break;
        st_prod_arreter(p);
        st_prod_avancement(p, &av);
        if (av.en_cours || restes() != 0) VERIFIE(!"arrêt : il reste quelque chose");
    }
    (void)tourner(50, false);
    VERIFIE(g_fins <= 1);
    vider();
    /* Serveur muet : l'arrêt n'attend personne. */
    REGLER(R(nullptr, -1, 200, LOT_A, 30000, MUET));
    double t = montre();
    g_fins = 0;
    VERIFIE(st_prod_lancer_lot(p, g_jour, false, fini, nullptr) && !tourner(200, true));
    st_prod_arreter(p);
    VERIFIE(montre() - t < 10 && !tourner(100, true) && !g_fins && restes() == 0 && g_ouvertes == 0);
    /* Arrêt du service : tous les appels sont abandonnés, la demande finit en échec de réseau. */
    VERIFIE(st_prod_lancer_lot(p, g_jour, false, fini, nullptr) && !tourner(200, true));
    st_netc_abort_all();
    VERIFIE(attendre() == ST_PROD_RESEAU && g_fins == 1 && restes() == 0);
    /* Une fin peut relancer, puis libérer. */
    st_prod *q = st_prod_new(g_base, g_dir, o);
    if (!q) exit(2);
    REGLER(R(nullptr, -1, 200, LOT_A, 300));
    g_fins = 0;
    VERIFIE(st_prod_lancer_lot(q, g_jour, false, relancer, q));
    while (g_fins < 2) (void)event_base_dispatch(g_base);
    VERIFIE(g_fin.issue == ST_PROD_OK && restes() == 3);
    vider();
    /* Libérer en pleine réception. */
    q = st_prod_new(g_base, g_dir, o);
    if (!q || !st_prod_lancer_lot(q, g_jour, false, fini, nullptr)) exit(2);
    (void)event_base_loop(g_base, EVLOOP_ONCE);
    st_prod_free(q);
    st_prod_free(nullptr);
    (void)tourner(50, false);
    VERIFIE(restes() == 0);
}

static void t_adresses(const st_prod_essai *o)
{
    st_prod_essai s = *o;
    /* HTTPS exigé, même pour un essai ; certificat inconnu refusé. */
    s.code = "http://127.0.0.1/";
    VERIFIE(!st_prod_new(g_base, g_dir, &s));
    s = *o;
    s.table = "http://127.0.0.1/";
    VERIFIE(!st_prod_new(g_base, g_dir, &s));
    s = *o;
    s.tls_ctx = nullptr;
    st_prod *p = st_prod_new(g_base, g_dir, &s);
    if (!p) exit(2);
    REGLER(R(nullptr, -1, 200, LOT_A, 300));
    VERIFIE(lot(p, false) == ST_PROD_RESEAU && g_requetes == 0);
    VERIFIE(!st_prod_lancer_lot(p, -5, false, fini, nullptr));
    st_prod_free(p);
    /* Personne au bout. */
    s = *o;
    s.code = "https://127.0.0.1:9/";
    p = st_prod_new(g_base, g_dir, &s);
    if (!p) exit(2);
    VERIFIE(lot(p, false) == ST_PROD_RESEAU);
    st_prod_free(p);
}

/* ---- Débit borné ----------------------------------------------------------------------------- */
typedef struct {
    size_t n;
    bool ok;
} recu;
static bool avaler(void *arg, const uint8_t *p, size_t n)
{
    (void)p;
    ((recu *)arg)->n += n;
    return true;
}
static void debit_fini(void *arg, st_http_result *r)
{
    ((recu *)arg)->ok = r->kind == ST_HTTP_OK && r->body_ok && !r->timed_out;
    g_fins++;
    event_base_loopbreak(g_base);
}
static double debit(void *ca, bool tls, size_t n, unsigned max)
{
    char u[64];
    recu r = {0};
    REGLER(R(nullptr, -1, 200, nullptr, n));
    snprintf(u, sizeof u, "%s://127.0.0.1:%u/x", tls ? "https" : "http", tls ? g_port : g_port_clair);
    void *appel = nullptr;
    st_http_req q = {.method = "GET", .url = u, .timeout_s = 60, .idle_s = 20, .tls_ctx = ca, .limit = n, .sink = avaler, .sink_arg = &r,
                     .debit_max = max, .appel = &appel};
    double t = montre();
    VERIFIE(st_http_request(g_base, &q, debit_fini, &r) && appel && tourner(60000, true) && !appel && r.ok && r.n == n);
    return montre() - t;
}
static void t_debit(void *ca, const st_prod_essai *o)
{
    for (int tls = 0; tls < 2; tls++) {
        double sans = debit(ca, tls, 400000, 0), avec = debit(ca, tls, 400000, 200000);
        VERIFIE(avec >= 1.6 && avec < 20 && sans < avec);
        printf("débit %s : 400 ko en %.2f s à 200 ko/s, %.2f s sans limite\n", tls ? "HTTPS" : "HTTP", avec, sans);
    }
    /* Réglage de service : 200 Kio/s. */
    st_prod_essai s = *o;
    s.debit = 0;
    st_prod *p = st_prod_new(g_base, g_dir, &s);
    if (!p) exit(2);
    REGLER(R("CLK", -1, 200, LOT_A, 600000), R(nullptr, -1, 200, LOT_A, 10));
    double t = montre();
    VERIFIE(lot(p, false) == ST_PROD_OK);
    t = montre() - t;
    VERIFIE(t >= 2.4 && t < 30);
    /* Un seul appel abandonné, les autres continuent. */
    recu r = {0}, r2 = {0};
    char u[64];
    snprintf(u, sizeof u, "https://127.0.0.1:%u/x", g_port);
    void *a = nullptr;
    st_http_req q = {.method = "GET", .url = u, .timeout_s = 60, .tls_ctx = ca, .limit = 1 << 20, .sink = avaler, .sink_arg = &r, .debit_max = 50000, .appel = &a};
    st_http_req q2 = q;
    q2.sink_arg = &r2;
    q2.debit_max = 0;
    q2.appel = nullptr;
    REGLER(R(nullptr, -1, 200, nullptr, 300000));
    g_fins = 0;
    VERIFIE(st_http_request(g_base, &q, debit_fini, &r) && st_http_request(g_base, &q2, debit_fini, &r2) && tourner(30000, true) && r2.ok && a);
    st_http_annuler(a);
    VERIFIE(!a);
    st_http_annuler(nullptr);
    VERIFIE(!tourner(200, true) && g_fins == 1 && !r.ok);
    st_prod_free(p);
}

int main(int argc, char **argv)
{
    if (argc != 3 || !st_prep_jour(2026, 12, 26, &g_jour)) {
        fputs("usage : test_station_produits <dossier vide> <dossier de 64 Kio>\n", stderr);
        return 2;
    }
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    if (mkdir(ch("travail"), 0700) != 0) exit(2);
    g_base = event_base_new();
    if (!g_base) exit(2);
    void *ca = certificat();
    struct evconnlistener *l = ecouter(true, &g_port), *l2 = ecouter(false, &g_port_clair);
    char code[64], table[64];
    snprintf(code, sizeof code, "https://127.0.0.1:%u/CODE/", g_port);
    snprintf(table, sizeof table, "https://127.0.0.1:%u/pub/igs20.atx.gz", g_port);
    /* Débit large, pour des essais courts ; le débit de service a le sien. */
    st_prod_essai o = {.code = code, .table = table, .tls_ctx = ca, .debit = 100u << 20}, o2 = o;
    o2.sans_progres_s = 1;
    o2.delai_s = 2;
    st_prod *p = st_prod_new(g_base, g_dir, &o), *lent = st_prod_new(g_base, g_dir, &o2);
    if (!p || !lent) exit(2);
    t_noms();
    t_lot(p);
    t_refus(p);
    t_redirections(p);
    t_abimes(p, lent);
    t_disque(&o, argv[2]);
    t_table(p);
    t_arret(&o, p);
    t_adresses(&o);
    t_debit(ca, &o);
    st_prod_free(p);
    st_prod_free(lent);
    evconnlistener_free(l);
    evconnlistener_free(l2);
    (void)tourner(50, false);
    for (size_t k = 0; k < 16; k++)
        if (g_conns[k]) conn_fermer(g_conns[k]);
    (void)event_base_loop(g_base, EVLOOP_NONBLOCK);
    st_netc_ca_free(ca);
    st_netc_cleanup();
    SSL_CTX_free(g_ssl);
    ge_ds_free(&g_vu);
    ge_ds_free(&g_tete);
    event_base_free(g_base);
    printf("données précises : %d vérifications, %d échec(s)\n", essais, echecs);
    return echecs != 0;
}
