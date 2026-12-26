/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Seulement des structures en mémoire. Aucun serveur, corps, socket ou tunnel. */
#define bufferevent_getfd banc_descripteur
#define getsockname banc_destination
#define getpeername banc_visiteur
#define getifaddrs banc_interfaces
#define freeifaddrs banc_liberer
#include "../../station-reseau/src/st_cnx.c"
#undef bufferevent_getfd
#undef getsockname
#undef getpeername
#undef getifaddrs
#undef freeifaddrs
#include "station/st_json.h"
#include "station/st_shared.h"
#include <assert.h>
#include <limits.h>
#include <unistd.h>

/* La fonction par_tunnel reçoit les deux extrémités d'une connexion
 * fictive, sans interroger les interfaces de la machine de test. */
static struct ifaddrs *reseaux;
static const char *destination, *visiteur;

evutil_socket_t banc_descripteur(struct bufferevent *b)
{
    (void)b;
    return -1;
}

int banc_interfaces(struct ifaddrs **list)
{
    *list = reseaux;
    return 0;
}

void banc_liberer(struct ifaddrs *list) { assert(list == reseaux); }

static int adresse_fictive(const char *texte, struct sockaddr *sa, socklen_t *len)
{
    if (!texte) return -1;
    struct sockaddr_in quatre = {.sin_family = AF_INET};
    struct sockaddr_in6 six = {.sin6_family = AF_INET6};
    if (inet_pton(AF_INET, texte, &quatre.sin_addr) == 1) {
        assert(*len >= sizeof quatre);
        memcpy(sa, &quatre, sizeof quatre);
        *len = sizeof quatre;
    } else {
        assert(*len >= sizeof six && inet_pton(AF_INET6, texte, &six.sin6_addr) == 1);
        memcpy(sa, &six, sizeof six);
        *len = sizeof six;
    }
    return 0;
}

int banc_destination(int fd, struct sockaddr *sa, socklen_t *len)
{
    assert(fd == -1);
    return adresse_fictive(destination, sa, len);
}

int banc_visiteur(int fd, struct sockaddr *sa, socklen_t *len)
{
    assert(fd == -1);
    return adresse_fictive(visiteur, sa, len);
}

static bool passage(struct ifaddrs *list, const char *local, const char *distant)
{
    reseaux = list;
    destination = local;
    visiteur = distant;
    bool tunnel = par_tunnel(nullptr);
    reseaux = nullptr;
    return tunnel;
}

static void interfaces(void)
{
    struct sockaddr_in local = {.sin_family = AF_INET};
    assert(inet_pton(AF_INET, "10.99.0.1", &local.sin_addr) == 1);
    struct sockaddr_in masque = {.sin_family = AF_INET};
    assert(inet_pton(AF_INET, "255.255.255.0", &masque.sin_addr) == 1);
    struct ifaddrs f = {.ifa_name = "wg-station", .ifa_addr = (struct sockaddr *)(void *)&local,
                        .ifa_netmask = (struct sockaddr *)(void *)&masque};
    const char *lan = "192.168.88.1", *voisin = "192.168.88.8";
    assert(passage(&f, "10.99.0.1", voisin));
    assert(passage(&f, lan, "10.99.0.7"));
    f.ifa_name = "tun2";
    assert(passage(&f, "10.99.0.1", voisin));
    f.ifa_name = "eth0";
    assert(!passage(&f, "10.99.0.1", voisin));
    assert(!passage(&f, lan, "10.99.0.7"));
    f.ifa_name = "interconnexion";
    f.ifa_flags = IFF_POINTOPOINT;
    assert(passage(&f, "10.99.0.1", voisin));
    struct sockaddr_in pair = {.sin_family = AF_INET};
    assert(inet_pton(AF_INET, "10.88.0.2", &pair.sin_addr) == 1);
    f.ifa_dstaddr = (struct sockaddr *)(void *)&pair;
    assert(passage(&f, lan, "10.88.0.2"));
    f.ifa_flags = 0;
    f.ifa_name = "wg0";
    assert(passage(&f, "::ffff:192.168.88.1", "::ffff:10.99.0.7"));
    assert(!passage(&f, lan, voisin));
    assert(!passage(&f, lan, "10.99.1.7"));
    assert(inet_pton(AF_INET, "255.255.255.128", &masque.sin_addr) == 1);
    assert(passage(&f, lan, "10.99.0.127"));
    assert(!passage(&f, lan, "10.99.0.128"));
    assert(passage(&f, lan, nullptr));
    assert(!passage(&f, "127.0.0.1", "127.0.0.1"));
    struct sockaddr_in6 six = {.sin6_family = AF_INET6};
    assert(inet_pton(AF_INET6, "fd12::2", &six.sin6_addr) == 1);
    struct sockaddr_in6 masque6 = {.sin6_family = AF_INET6};
    assert(inet_pton(AF_INET6, "ffff:ffff:ffff:ffff::", &masque6.sin6_addr) == 1);
    f.ifa_name = "eth0";
    struct ifaddrs t = {.ifa_name = "wg0", .ifa_addr = (struct sockaddr *)(void *)&six,
                        .ifa_netmask = (struct sockaddr *)(void *)&masque6, .ifa_next = &f};
    assert(!passage(&t, "10.99.0.1", voisin));
    assert(passage(&t, "fd12::2", "fd99::3"));
    assert(passage(&t, "fd99::3", "fd12::15"));
    assert(!passage(&t, "fd99::3", "fd12:0:0:1::15"));
    t.ifa_netmask = nullptr;
    assert(passage(&t, "fd12::2", "fd99::3"));
}

static size_t limite(cnx *c, const char *h, bool rejet)
{
    char tete[512];
    int n = snprintf(tete, sizeof tete, "POST /api/update/upload HTTP/1.1\r\n%s"
                     "Content-Length: %zu\r\nExpect: 100-continue\r\n\r\n", h, ST_CNX_CORPS_MAX + 1);
    assert(n > 0 && (size_t)n < sizeof tete);
    bool refus;
    size_t max = st_cnx_corps_de(tete, (size_t)n, "10.99.0.7", limite_unique, c, &refus);
    assert(refus == rejet && (max == ST_CNX_CORPS_MAX) == rejet);
    return max;
}

static void protection(st_api *api)
{
    for (int i = 0; i < 2; ++i) {
        st_req req = {.method = "GET", .path = "/api/login", .body = "", .peer_ip = "10.99.0.7", .tunnel = i != 0};
        st_resp rep;
        st_api_handle(api, &req, &rep);
        sj *obj = sj_parse(rep.body.s, rep.body.len);
        bool libre, mdp;
        assert(rep.status == 200 && obj && sj_as_bool(sj_get(obj, "local_access"), &libre) && libre == !req.tunnel);
        assert(sj_as_bool(sj_get(obj, "local_password"), &mdp) && !mdp);
        sj_free(obj);
        st_resp_free(&rep);
    }
}

static void public(st_api *api, int n, char **routes)
{
    size_t vues = 0;
    for (int i = 0; i < n; ++i) {
        st_req req = {.method = "GET", .path = routes[i], .body = "", .peer_ip = "192.0.2.1"};
        st_resp rep;
        st_api_handle(api, &req, &rep);
        if (!strcmp(routes[i], "/api/config") || !strcmp(routes[i], "/api/settings") ||
            !strcmp(routes[i], "/api/diagnostics/report.txt")) {
            assert(rep.status == 200 && rep.body.len);
            ++vues;
        }
        if (rep.body.len && (strstr(rep.body.s, "TEMOIN_") || strstr(rep.body.s, "874569012"))) {
            fprintf(stderr, "Identifiant témoin sur %s\n", routes[i]);
            abort();
        }
        st_resp_free(&rep);
    }
    assert(n >= 50 && vues == 3);
    printf("%d routes GET sans identifiant témoin dans les réponses immédiates\n", n);
}

int main(int argc, char **argv)
{
    interfaces();
    assert(!setenv("STATION_DEV_DIR", "ports-fictifs", 1));
    assert(!setenv("STATION_SERIAL_BY_ID", "ports-fictifs", 1));
    assert(!setenv("STATION_SERIAL_BY_PATH", "ports-fictifs", 1));
    assert(!setenv("STATION_SYS_DIR", "ports-fictifs", 1));
    assert(!setenv("STATION_SERIAL_PATH", "ports-fictifs", 1));
    assert(!setenv("STATION_BASE_DIR", ".", 1));
    struct event_base *base = event_base_new();
    static const char donnees[] =
        "version = 1\n[notify]\nemail_user='TEMOIN_SMTP'\ntelegram_chat_id='874569012'\n"
        "[[pipeline]]\nid='banc'\n[[pipeline.input]]\nkind='ntrip'\nhost='127.0.0.1'\n"
        "mountpoint='BANCA'\nuser='TEMOIN_ENTREE'\n"
        "[[pipeline.output]]\nkind='ntrip'\nhost='127.0.0.1'\nmountpoint='BANCB'\nuser='TEMOIN_SORTIE'\n"
        "[[pipeline.output]]\nkind='ntrip_caster'\nlisten='127.0.0.1:61000'\nmountpoint='BANCC'\nuser='TEMOIN_LOCAL'\n";
    st_config cfg;
    assert(base && st_config_parse(donnees, sizeof donnees - 1, &cfg));
    char dossier[PATH_MAX], chemin[PATH_MAX];
    assert(getcwd(dossier, sizeof dossier));
    int n = snprintf(chemin, sizeof chemin, "%s/station.toml", dossier);
    assert(n > 0 && (size_t)n < sizeof chemin);
    st_shared *partage = st_shared_new(&cfg, dossier, ST_EDITION_STATION, 0);
    assert(partage);
    st_api *api = st_api_new(base, &cfg, chemin, ST_EDITION_STATION, partage);
    assert(api);
    protection(api);
    public(api, argc - 1, argv + 1);
    st_cnxs groupe = {.limite = st_api_corps_admis, .arg = api};
    cnx a = {.g = &groupe}, b = {.g = &groupe, .next = &a};
    groupe.l = &b;
    const char *local = "Host: 127.0.0.1\r\nOrigin: http://127.0.0.1\r\n";
    limite(&a, "Host: 127.0.0.1\r\nOrigin: http://exemple.invalid\r\n", true);
    limite(&a, "Host: exemple.invalid\r\n", true);
    limite(&a, "Host: 127.0.0.1\r\nSec-Fetch-Site: cross-site\r\n", true);
    limite(&a, "Host: 127.0.0.1\r\nVia: banc\r\n", true);
    a.tunnel = true;
    limite(&a, local, true);
    a.tunnel = false;
    a.corps = limite(&a, local, false);
    limite(&b, local, true);
    groupe.l = &b;
    b.next = nullptr; /* retrait de la première connexion */
    limite(&b, local, false);
    st_api_free(api);
    /* Même préférence, même résultat avec -c station.toml. */
    api = st_api_new(base, &cfg, "station.toml", ST_EDITION_STATION, partage);
    assert(api);
    protection(api);
    st_api_free(api);
    st_shared_free(partage);
    st_config_free(&cfg);
    event_base_free(base);
    puts("Interfaces, hôte, origine et admission d'un seul envoi vérifiés sans corps de requête");
    return 0;
}
