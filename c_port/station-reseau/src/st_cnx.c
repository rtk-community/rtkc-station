/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Connexions de la page web : voir include/station/st_cnx.h. Propre au C.
 *
 * libevent 2.1 n'appelle le programme qu'une fois le corps lu. Les en-têtes sont donc recopiés au
 * passage, dans un rappel du tampon d'entrée appelé avant qu'evhttp les lise. Cette copie ne sert qu'à
 * choisir la limite de corps : la requête reste lue, puis contrôlée, comme avant.
 *
 * evhttp laisse dans ce même tampon, sans borne, ce qui arrive pendant une réponse, un corps jusqu'à son
 * dernier octet et une taille de morceau jusqu'à sa fin de ligne : la borne est donc posée ici. */
#define _DEFAULT_SOURCE /* strsep */
#include "station/st_cnx.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/http.h>
#include <event2/keyvalq_struct.h>
#include <event2/listener.h>
#include <openssl/crypto.h>

#include "station/st_system.h"
#include "station/st_uiauth.h"
#include "../../station/src/st_util.h"

typedef struct cnx cnx;
struct cnx {
    st_cnxs *g;
    cnx *next;
    struct bufferevent *bev; /* référence tenue jusqu'au rattachement */
    struct evhttp_connection *con;
    char *tete; /* en-têtes en cours de lecture */
    size_t n;
    size_t corps;  /* limite de corps de la requête en cours de lecture */
    bool tunnel;   /* adresse locale de tunnel ou visiteur de son sous-réseau */
    st_passage passage; /* provenance d'un visiteur à l'adresse privée */
    bool grand;    /* envoi admis, jusqu'à la fin de la réponse ou à la fermeture */
    bool lue;      /* en-têtes complets : on attend la fin de la requête */
    bool servie;   /* requête remise au programme, réponse pas encore partie en entier */
    bool coupee;   /* a débordé : fermée au prochain tour, rien n'est plus gardé */
    uint64_t vu;   /* dernier octet reçu ou envoyé (horloge monotone, ns) */
    bool a_la_fin; /* fn vaut aussi à la fin de la réponse */
    void (*fn)(struct evhttp_connection *con, void *arg);
    void *arg;
};

struct st_cnxs {
    st_cnxs *next;
    cnx *l;
    struct event *nouvelles, *reprise, *ronde;
    uint64_t silence_ns;
    struct evconnlistener *lev;
    st_cnx_limite_fn limite;
    void *arg;
    uint64_t refus_ns, accept_ns; /* dernière ligne de journal de chaque sorte */
};

/* Un seul serveur par programme en pratique ; la liste sert à retrouver une connexion. */
static st_cnxs *TOUS;

static bool une_par_minute(uint64_t *t)
{
    uint64_t now = st_mono_ns();
    if (*t && now - *t < 60u * 1000000000ull) return false;
    *t = now;
    return true;
}

static cnx *trouve(const struct evhttp_connection *con)
{
    for (st_cnxs *g = TOUS; g; g = g->next)
        for (cnx *c = g->l; c; c = c->next)
            if (con && c->con == con) return c;
    return nullptr;
}

static void tete_vide(cnx *c)
{
    if (c->tete) OPENSSL_cleanse(c->tete, c->n); /* cookie de session */
    free(c->tete);
    c->tete = nullptr;
    c->n = 0;
}

static void cnx_libere(cnx *c)
{
    for (cnx **p = &c->g->l; *p; p = &(*p)->next)
        if (*p == c) {
            *p = c->next;
            break;
        }
    if (c->bev) bufferevent_decref(c->bev);
    tete_vide(c);
    free(c);
}

static void fermee(struct evhttp_connection *con, void *arg)
{
    cnx *c = arg;
    void (*fn)(struct evhttp_connection *, void *) = c->fn;
    void *a = c->arg;
    cnx_libere(c);
    if (fn) fn(con, a);
}

void st_cnx_fermeture(struct evhttp_connection *con, void (*fn)(struct evhttp_connection *con, void *arg), void *arg)
{
    cnx *c = trouve(con);
    if (!c) return;
    c->fn = fn;
    c->arg = arg;
    c->a_la_fin = false;
}

void st_cnx_fin(struct evhttp_connection *con, void (*fn)(struct evhttp_connection *con, void *arg), void *arg)
{
    cnx *c = trouve(con);
    if (!c) return;
    st_cnx_fermeture(con, fn, arg);
    c->a_la_fin = true;
}

/* Réponse envoyée en entier. */
static void complete(struct evhttp_request *req, void *arg)
{
    (void)arg;
    struct evhttp_connection *con = evhttp_request_get_connection(req);
    cnx *c = trouve(con);
    if (!c) return;
    c->servie = false;
    c->grand = false;
    c->vu = st_mono_ns();
    if (!c->a_la_fin) return;
    void (*fn)(struct evhttp_connection *, void *) = c->fn;
    void *a = c->arg;
    st_cnx_fermeture(con, nullptr, nullptr);
    if (fn) fn(con, a);
}

/* Ferme les connexions silencieuses. */
static void ronde(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_cnxs *g = arg;
    uint64_t now = st_mono_ns();
    for (cnx *c = g->l; c;) {
        struct bufferevent *b = c->con ? evhttp_connection_get_bufferevent(c->con) : nullptr;
        bool attend = b && (!c->servie || evbuffer_get_length(bufferevent_get_output(b)));
        if (!attend || now - c->vu < g->silence_ns) {
            c = c->next;
            continue;
        }
        evhttp_connection_free(c->con);
        c = g->l; /* un rappel de fermeture peut en changer d'autres */
    }
}

/* ---- Nombre de connexions ----------------------------------------------------------------- */
/* Adresse sur 16 octets, IPv4 en ::ffff:a.b.c.d. */
static bool adresse_de(const struct sockaddr *sa, uint8_t a[16])
{
    memset(a, 0, 16);
    if (sa && sa->sa_family == AF_INET) {
        a[10] = a[11] = 0xff;
        memcpy(a + 12, &((const struct sockaddr_in *)(const void *)sa)->sin_addr, 4);
        return true;
    }
    if (sa && sa->sa_family == AF_INET6) {
        memcpy(a, &((const struct sockaddr_in6 *)(const void *)sa)->sin6_addr, 16);
        return true;
    }
    return false;
}

static bool adresse(struct evhttp_connection *con, uint8_t a[16])
{
    return adresse_de(evhttp_connection_get_addr(con), a);
}

static bool est_v4(const uint8_t a[16])
{
    static const uint8_t P[12] = {[10] = 0xff, [11] = 0xff};
    return memcmp(a, P, sizeof P) == 0;
}

static bool est_machine(const uint8_t a[16])
{
    static const uint8_t UN[16] = {[15] = 1};
    return memcmp(a, UN, sizeof UN) == 0 || (est_v4(a) && a[12] == 127);
}

/* Même en visant l'adresse Ethernet de la Station, un visiteur du
 * sous-réseau d'un tunnel doit se connecter. Utiliser le masque réel,
 * sans confondre les 12 octets de représentation d'IPv4 avec un masque. */
static bool sur_reseau(const struct ifaddrs *i, const uint8_t ip[16], const uint8_t visiteur[16])
{
    uint8_t masque[16], pair[16];
    if ((i->ifa_flags & IFF_POINTOPOINT) && adresse_de(i->ifa_dstaddr, pair) &&
        !memcmp(visiteur, pair, sizeof pair)) return true;
    if (est_v4(ip) != est_v4(visiteur) || !i->ifa_netmask || i->ifa_netmask->sa_family != i->ifa_addr->sa_family ||
        !adresse_de(i->ifa_netmask, masque)) return false;
    for (size_t j = i->ifa_addr->sa_family == AF_INET ? 12 : 0; j < 16; ++j)
        if ((visiteur[j] ^ ip[j]) & masque[j]) return false;
    return true;
}

static bool lien_local(const uint8_t a[16]) { return a[0] == 0xfe && (a[1] & 0xc0) == 0x80; }

static bool commence(const char *s, const char *debut) { return !strncmp(s, debut, strlen(debut)); }

static bool nom_tunnel(const char *nom)
{
    return commence(nom, "wg") || commence(nom, "tun") || commence(nom, "tap") || commence(nom, "tailscale") ||
           commence(nom, "utun");
}

/* `zone` : interface d'arrivée d'un visiteur en fe80::/10. Toutes les interfaces ont ce même
 * sous-réseau, seul leur numéro les distingue ; inconnu (0), le visiteur doit se connecter. */
static bool point_tunnel(const uint8_t local[16], const uint8_t visiteur[16], uint32_t zone, const struct ifaddrs *list)
{
    for (const struct ifaddrs *i = list; i; i = i->ifa_next) {
        uint8_t ip[16];
        const char *nom = i->ifa_name;
        bool tunnel = (i->ifa_flags & IFF_POINTOPOINT) ||
                      (nom && nom_tunnel(nom));
        if (tunnel && lien_local(visiteur)) {
            if (!zone || !nom || if_nametoindex(nom) == zone) return true;
            continue;
        }
        if (tunnel && adresse_de(i->ifa_addr, ip) &&
            (!memcmp(local, ip, sizeof ip) || sur_reseau(i, ip, visiteur))) return true;
    }
    return false;
}

static bool par_tunnel(struct bufferevent *b)
{
    struct sockaddr_storage sa;
    socklen_t len = sizeof sa;
    uint8_t ip[16], visiteur[16];
    evutil_socket_t fd = bufferevent_getfd(b);
    if (getsockname(fd, (struct sockaddr *)(void *)&sa, &len) ||
        !adresse_de((const struct sockaddr *)(const void *)&sa, ip)) return true;
    len = sizeof sa;
    if (getpeername(fd, (struct sockaddr *)(void *)&sa, &len) ||
        !adresse_de((const struct sockaddr *)(const void *)&sa, visiteur)) return true;
    if (est_machine(ip) && est_machine(visiteur)) return false;
    uint32_t zone = sa.ss_family == AF_INET6 ? ((const struct sockaddr_in6 *)(const void *)&sa)->sin6_scope_id : 0;
    struct ifaddrs *list = nullptr;
    if (getifaddrs(&list)) return true; /* en cas de doute, exiger la connexion */
    bool tunnel = point_tunnel(ip, visiteur, zone, list);
    freeifaddrs(list);
    return tunnel;
}

/* ---- Provenance d'un visiteur à l'adresse privée --------------------------------------------- */
static struct {
    uint8_t ip[16];
    unsigned bits;
} declares[ST_CNX_RESEAUX_MAX];
static size_t n_declares;

size_t st_cnx_reseaux(const char *texte)
{
    n_declares = 0;
    for (const char *p = texte ? texte : ""; *p;) {
        size_t n = strcspn(p, ", \t");
        char t[INET6_ADDRSTRLEN + 5];
        if (n && n < sizeof t) {
            memcpy(t, p, n);
            t[n] = 0;
            char *barre = strchr(t, '/');
            if (barre) *barre++ = 0;
            uint8_t ip[16] = {[10] = 0xff, [11] = 0xff};
            bool v4 = inet_pton(AF_INET, t, ip + 12) == 1;
            bool ok = v4 || inet_pton(AF_INET6, t, ip) == 1;
            unsigned max = v4 ? 32 : 128, bits = max;
            if (ok && barre) {
                bits = 0;
                ok = *barre && strlen(barre) <= 3;
                for (; ok && *barre; barre++) {
                    ok = *barre >= '0' && *barre <= '9';
                    bits = bits * 10 + (unsigned)(*barre - '0');
                }
            }
            if (ok && bits <= max && n_declares < ST_CNX_RESEAUX_MAX) {
                memcpy(declares[n_declares].ip, ip, sizeof ip);
                declares[n_declares++].bits = bits + 128 - max;
            } else {
                st_log("warn", "station_core::api", "STATION_LOCAL_NETWORKS : une valeur est ignorée (réseau attendu, comme 192.168.2.0/24)");
            }
        } else if (n) {
            st_log("warn", "station_core::api", "STATION_LOCAL_NETWORKS : une valeur est ignorée (réseau attendu, comme 192.168.2.0/24)");
        }
        p += n;
        p += strspn(p, ", \t");
    }
    return n_declares;
}

static bool meme_reseau(const uint8_t a[16], const uint8_t b[16], unsigned bits)
{
    size_t entiers = bits / 8;
    if (memcmp(a, b, entiers) != 0) return false;
    unsigned reste = bits % 8;
    return !reste || !((a[entiers] ^ b[entiers]) >> (8 - reste));
}

bool st_cnx_declare(const uint8_t a[16])
{
    for (size_t i = 0; i < n_declares; i++)
        if (meme_reseau(a, declares[i].ip, declares[i].bits)) return true;
    return false;
}

/* Réseaux internes de conteneurs et de machines virtuelles (« br- » suivi de 12 chiffres hexadécimaux
 * pour Docker ; « br-lan » reste un vrai réseau local). */
static bool interface_interne(const char *nom)
{
    static const char *const DEBUTS[] = {"docker", "podman", "cni", "flannel", "virbr", "lxcbr", "lxdbr",
                                         "incusbr", "veth", "vmnet", "vboxnet", "zt"};
    for (size_t i = 0; i < sizeof DEBUTS / sizeof *DEBUTS; i++)
        if (commence(nom, DEBUTS[i])) return true;
    return commence(nom, "br-") && strlen(nom) == 15 && strspn(nom + 3, "0123456789abcdef") == 12;
}

/* Dans un conteneur, l'adresse vue peut toujours être celle de la passerelle du conteneur. */
static const char *marques_conteneur[] = {"/.dockerenv", "/run/.containerenv"};
static bool conteneur(void)
{
    for (size_t i = 0; i < sizeof marques_conteneur / sizeof *marques_conteneur; i++)
        if (access(marques_conteneur[i], F_OK) == 0) return true;
    return getenv("KUBERNETES_SERVICE_HOST") != nullptr;
}

/* Routeur d'une route de la machine, par l'adresse que donne cette route : en IPv6 c'est presque
 * toujours son adresse de lien (fe80::). Table illisible : dans le doute, vrai. */
static const char *table_routes = "/proc/net/route";
static const char *table_routes6 = "/proc/net/ipv6_route";
static bool est_routeur(const uint8_t a[16])
{
    bool v4 = est_v4(a);
    FILE *f = fopen(v4 ? table_routes : table_routes6, "re");
    if (!f) return true;
    char ligne[512], voulue[33] = "";
    for (size_t i = 0; i < 16; i++) (void)snprintf(voulue + 2 * i, 3, "%02x", a[i]);
    bool oui = false;
    while (!oui && fgets(ligne, sizeof ligne, f)) {
        if (!v4) { /* destination, longueur, source, longueur, puis passerelle en 32 chiffres */
            char passerelle6[33];
            oui = sscanf(ligne, "%*32s %*2s %*32s %*2s %32s", passerelle6) == 1 && !strcmp(passerelle6, voulue);
            continue;
        }
        unsigned passerelle;
        if (sscanf(ligne, "%*63s %*8x %8x", &passerelle) != 1 || !passerelle) continue;
        uint32_t brut = passerelle; /* déjà dans l'ordre du réseau, écrite comme un nombre */
        oui = memcmp(&brut, a + 12, sizeof brut) == 0;
    }
    fclose(f);
    return oui;
}

size_t st_cnx_adresses(char (*ip)[ST_CNX_IP_MAX], size_t max)
{
    struct ifaddrs *list = nullptr;
    if (conteneur() || getifaddrs(&list)) return 0;
    size_t n = 0;
    for (int famille = 0; famille < 2; famille++)
        for (const struct ifaddrs *i = list; i && n < max; i = i->ifa_next) {
            uint8_t a[16];
            if (!i->ifa_name || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT)) ||
                interface_interne(i->ifa_name) || nom_tunnel(i->ifa_name) || !adresse_de(i->ifa_addr, a) ||
                est_v4(a) != (famille == 0) || est_machine(a) || lien_local(a)) continue;
            if (inet_ntop(famille ? AF_INET6 : AF_INET, famille ? a : a + 12, ip[n], ST_CNX_IP_MAX)) n++;
        }
    freeifaddrs(list);
    return n;
}

static st_passage passage_de(const uint8_t visiteur[16], const struct ifaddrs *list)
{
    if (st_cnx_declare(visiteur)) return ST_PASSAGE_DIRECT;
    if (conteneur()) return ST_PASSAGE_INCERTAIN;
    if (est_machine(visiteur)) return ST_PASSAGE_PARTAGE;
    bool voisin = lien_local(visiteur);
    for (const struct ifaddrs *i = list; i; i = i->ifa_next) {
        uint8_t ip[16];
        if (!adresse_de(i->ifa_addr, ip)) continue;
        if (!memcmp(ip, visiteur, sizeof ip)) return ST_PASSAGE_PARTAGE;
        if (!(i->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT)) && i->ifa_name && !interface_interne(i->ifa_name) &&
            sur_reseau(i, ip, visiteur)) voisin = true;
    }
    return !voisin ? ST_PASSAGE_INCERTAIN : est_routeur(visiteur) ? ST_PASSAGE_PARTAGE : ST_PASSAGE_DIRECT;
}

static st_passage provenance(struct bufferevent *b)
{
    struct sockaddr_storage sa;
    socklen_t len = sizeof sa;
    uint8_t visiteur[16];
    if (getpeername(bufferevent_getfd(b), (struct sockaddr *)(void *)&sa, &len) ||
        !adresse_de((const struct sockaddr *)(const void *)&sa, visiteur)) return ST_PASSAGE_INCERTAIN;
    struct ifaddrs *list = nullptr;
    if (getifaddrs(&list)) return ST_PASSAGE_INCERTAIN;
    st_passage p = passage_de(visiteur, list);
    freeifaddrs(list);
    return p;
}

bool st_cnx_sur_tunnel(const struct evhttp_connection *con)
{
    const cnx *c = trouve(con);
    return !c || c->tunnel;
}

st_passage st_cnx_passage(const struct evhttp_connection *con)
{
    const cnx *c = trouve(con);
    return c ? c->passage : ST_PASSAGE_INCERTAIN;
}

bool st_cnx_trop(const uint8_t (*l)[16], size_t n, const uint8_t a[16])
{
    if (n >= ST_CNX_MAX) return true;
    if (est_machine(a)) return false;
    size_t meme = 0, reseau = 0;
    for (size_t i = 0; i < n; i++) {
        if (memcmp(l[i], a, 16) == 0) meme++;
        if (!est_v4(a) && memcmp(l[i], a, 8) == 0) reseau++;
    }
    return meme >= ST_CNX_MAX_ADRESSE || reseau >= ST_CNX_MAX_RESEAU;
}

static bool trop(cnx *c)
{
    static const uint8_t MACHINE[16] = {[15] = 1};
    uint8_t a[16], l[ST_CNX_MAX][16];
    size_t n = 0;
    for (cnx *x = c->g->l; x && n < ST_CNX_MAX; x = x->next)
        if (x != c && x->con) (void)adresse(x->con, l[n++]);
    return st_cnx_trop(l, n, adresse(c->con, a) ? a : MACHINE); /* inconnue : limite totale seule */
}

/* evhttp crée sa connexion juste après avoir demandé le tampon : elle est l'argument de ses propres
 * rappels, seul accès public avant la première requête. Faux : connexion close et c libéré. */
static bool rattache(cnx *c)
{
    void *con = nullptr;
    bufferevent_getcb(c->bev, nullptr, nullptr, nullptr, &con);
    if (!con) { /* evhttp l'a déjà fermée */
        cnx_libere(c);
        return false;
    }
    c->con = con;
    struct bufferevent *b = c->bev;
    bool exces = trop(c);
    if (!exces) {
        c->tunnel = par_tunnel(b);
        c->passage = provenance(b);
    }
    c->bev = nullptr;
    evhttp_connection_set_closecb(c->con, fermee, c);
    bufferevent_decref(b);
    if (!exces) return true;
    if (une_par_minute(&c->g->refus_ns)) {
        char ip[ST_CNX_IP_MAX];
        st_cnx_ip(c->con, ip);
        st_log("warn", "station_core::api", "page web : trop de connexions ouvertes, celle de %s est refusée", ip);
    }
    evhttp_connection_free(c->con);
    return false;
}

static void nouvelles(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_cnxs *g = arg;
    for (cnx *c = g->l, *s; c; c = s) {
        s = c->next;
        if (!c->con) (void)rattache(c);
    }
    for (cnx *c = g->l; c;) {
        if (!c->con || !c->coupee) {
            c = c->next;
            continue;
        }
        evhttp_connection_free(c->con);
        c = g->l; /* un rappel de fermeture peut en changer d'autres */
    }
}

/* ---- En-têtes ------------------------------------------------------------------------------ */
/* Longueur des en-têtes, ligne vide comprise ; 0 : incomplets. */
static size_t fin_tete(const char *t, size_t n, size_t depuis)
{
    for (size_t i = depuis > 3 ? depuis - 3 : 0; i + 1 < n; i++) {
        if (t[i] != '\n') continue;
        if (t[i + 1] == '\n') return i + 2;
        if (i + 2 < n && t[i + 1] == '\r' && t[i + 2] == '\n') return i + 3;
    }
    return 0;
}

/* Lit t (n octets, modifié sur place). Faux : quoi que ce soit d'inhabituel. */
static bool tete_lit(char *t, size_t n, st_req *r, struct evkeyvalq *h)
{
    if (memchr(t, 0, n)) return false;
    t[n - 1] = 0; /* à la place du dernier retour à la ligne */
    char *reste = t, *l = strsep(&reste, "\n");
    size_t ln = strlen(l);
    if (ln && l[ln - 1] == '\r') l[ln - 1] = 0;
    char *uri = strchr(l, ' ');
    if (!uri) return false;
    *uri++ = 0;
    char *v = strrchr(uri, ' ');
    if (!v || strncmp(v, " HTTP/1.", 8) != 0) return false;
    *v = 0;
    char *q = strchr(uri, '?');
    if (q) *q++ = 0;
    r->method = l;
    r->path = uri;
    r->query = q;
    while ((l = strsep(&reste, "\n"))) {
        ln = strlen(l);
        while (ln && (l[ln - 1] == '\r' || l[ln - 1] == ' ' || l[ln - 1] == '\t')) l[--ln] = 0;
        if (!ln) continue;
        char *d = strchr(l, ':');
        if (!d || l[0] == ' ' || l[0] == '\t') return false;
        *d++ = 0;
        d += strspn(d, " \t");
        if (evhttp_add_header(h, l, d) != 0) return false;
    }
    return true;
}

size_t st_cnx_corps_de(char *tete, size_t n, const char *ip, st_cnx_limite_fn limite, void *arg, bool *refus)
{
    *refus = false;
    struct evkeyvalq h;
    h.tqh_first = nullptr;
    h.tqh_last = &h.tqh_first;
    st_req r = {.body = "", .peer_ip = ip, .header = st_cnx_entete, .hctx = &h};
    size_t m = ST_CNX_CORPS_MAX;
    if (n && tete_lit(tete, n, &r, &h)) {
        const char *cl = evhttp_find_header(&h, "Content-Length");
        char *fin = nullptr;
        unsigned long long annonce = cl ? strtoull(cl, &fin, 10) : 0;
        if (evhttp_find_header(&h, "Transfer-Encoding") || (cl && fin != cl && !*fin && annonce > m))
            m = limite(arg, &r);
        if (m < ST_CNX_CORPS_MAX) m = ST_CNX_CORPS_MAX;
        const char *e = evhttp_find_header(&h, "Expect");
        *refus = cl && fin != cl && !*fin && annonce > m && e && !strcasecmp(e, "100-continue");
    }
    evhttp_clear_headers(&h);
    return m;
}

/* Le délai part aussi du début d'une réponse : sa préparation a pu durer plus que lui. */
static void depart(struct evbuffer *b, const struct evbuffer_cb_info *info, void *arg)
{
    (void)b;
    cnx *c = arg;
    if (info->n_deleted || (info->n_added && !info->orig_size)) c->vu = st_mono_ns();
}

/* Au-delà de la borne, jette tout ce qui est gardé ; la connexion est fermée au prochain tour, hors du
 * rappel de son propre tampon. Vrai : plus rien à lire. */
static bool deborde(cnx *c, struct evbuffer *b)
{
    if (!c->coupee) {
        if (evbuffer_get_length(b) <= (c->servie ? 0 : c->corps) + ST_CNX_AVANCE) return false;
        c->coupee = true;
        event_active(c->g->nouvelles, EV_TIMEOUT, 0);
    }
    (void)evbuffer_drain(b, evbuffer_get_length(b));
    return true;
}

/* Un client qui attend l'accord avant d'envoyer un corps refusé : evhttp ne lui répondrait rien avant le
 * corps entier. La réponse part donc d'ici, sans passer par le tampon de sortie, dont evhttp prendrait la
 * fin pour celle d'une réponse à lui ; ce tampon est vide. Un corps envoyé quand même est jeté. */
static void refuse(cnx *c)
{
    static const char R[] = "HTTP/1.1 413 Request Entity Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
    struct bufferevent *b = evhttp_connection_get_bufferevent(c->con);
    if (c->servie || !b || evbuffer_get_length(bufferevent_get_output(b))) return;
    (void)send(bufferevent_getfd(b), R, sizeof R - 1, MSG_DONTWAIT | MSG_NOSIGNAL);
}

/* La boucle libevent décide en série. Un envoi en cours ne bloque pas
 * les petites requêtes. La liste ne contient que les connexions vivantes. */
static size_t limite_unique(void *arg, const st_req *r)
{
    cnx *c = arg;
    if (c->servie) return ST_CNX_CORPS_MAX;
    for (const cnx *p = c->g->l; p; p = p->next)
        if (p->grand) return ST_CNX_CORPS_MAX;
    st_req requete = *r;
    requete.tunnel = c->tunnel;
    size_t max = c->g->limite(c->g->arg, &requete);
    if (max > ST_CNX_CORPS_MAX) c->grand = true;
    return max;
}

static void arrivee(struct evbuffer *b, const struct evbuffer_cb_info *info, void *arg)
{
    cnx *c = arg;
    if (!info->n_added || (!c->con && !rattache(c)) || deborde(c, b)) return;
    c->vu = st_mono_ns();
    if (c->lue || !c->g->limite) return;
    size_t n = evbuffer_get_length(b), k = info->n_added < n ? info->n_added : n;
    if (k > ST_CNX_ENTETES_MAX) k = ST_CNX_ENTETES_MAX;
    struct evbuffer_ptr p;
    char *t = c->n + k <= 2 * ST_CNX_ENTETES_MAX ? realloc(c->tete, c->n + k) : nullptr;
    if (!t || evbuffer_ptr_set(b, &p, n - (info->n_added < n ? info->n_added : n), EVBUFFER_PTR_SET) != 0) {
        if (t) c->tete = t;
        c->lue = true; /* trop long (evhttp le refusera) ou mémoire épuisée : petite limite */
        tete_vide(c);
        return;
    }
    c->tete = t;
    size_t depuis = c->n;
    ev_ssize_t lu = evbuffer_copyout_from(b, &p, c->tete + c->n, k);
    c->n += lu > 0 ? (size_t)lu : 0;
    size_t f = fin_tete(c->tete, c->n, depuis);
    if (!f) return;
    c->lue = true;
    char ip[ST_CNX_IP_MAX];
    st_cnx_ip(c->con, ip);
    bool refus;
    c->corps = st_cnx_corps_de(c->tete, f, ip, limite_unique, c, &refus);
    evhttp_connection_set_max_body_size(c->con, (ev_ssize_t)c->corps);
    tete_vide(c);
    if (refus) {
        c->grand = false;
        refuse(c);
    }
}

void st_cnx_requete(struct evhttp_request *req)
{
    struct evhttp_connection *con = evhttp_request_get_connection(req);
    cnx *c = trouve(con);
    if (!c) return;
    c->servie = true;
    evhttp_request_set_on_complete_cb(req, complete, nullptr);
    c->lue = false;
    c->corps = ST_CNX_CORPS_MAX;
    tete_vide(c);
    evhttp_connection_set_max_body_size(con, (ev_ssize_t)ST_CNX_CORPS_MAX);
}

/* ---- Serveur ------------------------------------------------------------------------------- */
static struct bufferevent *tampon(struct event_base *base, void *arg)
{
    st_cnxs *g = arg;
    /* mêmes options que le tampon qu'evhttp se crée : il ferme lui-même la socket */
    struct bufferevent *b = bufferevent_socket_new(base, -1, 0);
    cnx *c = b ? calloc(1, sizeof *c) : nullptr;
    if (!c) return b;
    c->g = g;
    c->bev = b;
    c->corps = ST_CNX_CORPS_MAX;
    c->vu = st_mono_ns();
    if (!evbuffer_add_cb(bufferevent_get_input(b), arrivee, c)) {
        free(c);
        return b;
    }
    if (!evbuffer_add_cb(bufferevent_get_output(b), depart, c)) {
        (void)evbuffer_remove_cb(bufferevent_get_input(b), arrivee, c);
        free(c);
        return b;
    }
    bufferevent_incref(b);
    c->next = g->l;
    g->l = c;
    event_active(g->nouvelles, EV_TIMEOUT, 0);
    return b;
}

static void reprise(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_cnxs *g = arg;
    if (g->lev) (void)evconnlistener_enable(g->lev);
}

static void accept_refuse(struct evconnlistener *lev, void *arg)
{
    (void)arg; /* celui d'evhttp */
    int e = EVUTIL_SOCKET_ERROR();
    for (st_cnxs *g = TOUS; g; g = g->next) {
        if (g->lev != lev) continue;
        if (une_par_minute(&g->accept_ns))
            st_log("warn", "station_core::api", "page web : connexion non acceptée (%s), nouvel essai dans %d ms",
                   evutil_socket_error_to_string(e), ST_CNX_PAUSE_MS);
        struct timeval tv = {ST_CNX_PAUSE_MS / 1000, ST_CNX_PAUSE_MS % 1000 * 1000};
        if (event_add(g->reprise, &tv) == 0) (void)evconnlistener_disable(lev);
    }
}

st_cnxs *st_cnxs_new(struct event_base *base, struct evhttp *http, uint32_t silence_ms,
                     st_cnx_limite_fn limite, void *arg)
{
    st_cnxs *g = calloc(1, sizeof *g);
    if (!g) return nullptr;
    g->limite = limite;
    g->arg = arg;
    g->nouvelles = event_new(base, -1, 0, nouvelles, g);
    g->reprise = event_new(base, -1, 0, reprise, g);
    g->ronde = event_new(base, -1, EV_PERSIST, ronde, g);
    g->silence_ns = silence_ms * 1000000ull;
    uint32_t pas = silence_ms / 8;
    struct timeval tv = {pas / 1000, pas % 1000 * 1000};
    g->next = TOUS;
    TOUS = g;
    if (!g->nouvelles || !g->reprise || !g->ronde || event_add(g->ronde, &tv) != 0) {
        st_cnxs_free(g);
        return nullptr;
    }
    evhttp_set_max_body_size(http, (ev_ssize_t)ST_CNX_CORPS_MAX);
    evhttp_set_max_headers_size(http, (ev_ssize_t)ST_CNX_ENTETES_MAX);
    /* corps refusé : le reste est lu et jeté, sinon le client voit une coupure et non la réponse 413 */
    (void)evhttp_set_flags(http, EVHTTP_SERVER_LINGERING_CLOSE);
    evhttp_set_bevcb(http, tampon, g);
    return g;
}

void st_cnxs_ecoute(st_cnxs *g, struct evhttp_bound_socket *s)
{
    g->lev = evhttp_bound_socket_get_listener(s);
    if (g->lev) evconnlistener_set_error_cb(g->lev, accept_refuse);
}

void st_cnxs_free(st_cnxs *g)
{
    if (!g) return;
    for (st_cnxs **p = &TOUS; *p; p = &(*p)->next)
        if (*p == g) {
            *p = g->next;
            break;
        }
    while (g->l) cnx_libere(g->l);
    if (g->nouvelles) event_free(g->nouvelles);
    if (g->reprise) event_free(g->reprise);
    if (g->ronde) event_free(g->ronde);
    free(g);
}

void st_cnx_ip(struct evhttp_connection *con, char ip[ST_CNX_IP_MAX])
{
    snprintf(ip, ST_CNX_IP_MAX, "0.0.0.0");
    const struct sockaddr *sa = con ? evhttp_connection_get_addr(con) : nullptr;
    if (sa && sa->sa_family == AF_INET)
        inet_ntop(AF_INET, &((const struct sockaddr_in *)(const void *)sa)->sin_addr, ip, ST_CNX_IP_MAX);
    else if (sa && sa->sa_family == AF_INET6)
        inet_ntop(AF_INET6, &((const struct sockaddr_in6 *)(const void *)sa)->sin6_addr, ip, ST_CNX_IP_MAX);
}

const char *st_cnx_entete(const void *q, const char *name) { return evhttp_find_header((const struct evkeyvalq *)q, name); }
