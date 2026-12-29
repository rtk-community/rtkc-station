/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Seulement des structures en mémoire. Aucun serveur, corps, socket ou tunnel. */
#define bufferevent_getfd banc_descripteur
#define getsockname banc_destination
#define getpeername banc_visiteur
#define getifaddrs banc_interfaces
#define freeifaddrs banc_liberer
#define if_nametoindex banc_numero
#include "../../station-reseau/src/st_cnx.c"
#undef bufferevent_getfd
#undef getsockname
#undef getpeername
#undef getifaddrs
#undef freeifaddrs
#undef if_nametoindex
#include "station/st_maint.h"
#include "station/st_sd.h"
#include "station/st_settings.h"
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

/* Numéros fictifs : 2 pour le réseau local, 7 pour tout tunnel. */
unsigned banc_numero(const char *nom) { return !strcmp(nom, "eth0") ? 2 : 7; }

void banc_liberer(struct ifaddrs *list) { assert(list == reseaux); }

static int adresse_fictive(const char *texte, struct sockaddr *sa, socklen_t *len)
{
    if (!texte) return -1;
    struct sockaddr_in quatre = {.sin_family = AF_INET};
    struct sockaddr_in6 six = {.sin6_family = AF_INET6};
    char nue[INET6_ADDRSTRLEN];
    size_t n = strcspn(texte, "%"); /* « fe80::8%2 » : interface 2 */
    assert(n < sizeof nue);
    memcpy(nue, texte, n);
    nue[n] = 0;
    if (texte[n]) six.sin6_scope_id = (uint32_t)(texte[n + 1] - '0');
    if (inet_pton(AF_INET, texte, &quatre.sin_addr) == 1) {
        assert(*len >= sizeof quatre);
        memcpy(sa, &quatre, sizeof quatre);
        *len = sizeof quatre;
    } else {
        assert(*len >= sizeof six && inet_pton(AF_INET6, nue, &six.sin6_addr) == 1);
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

static st_passage venu(struct ifaddrs *list, const char *distant)
{
    reseaux = list;
    visiteur = distant;
    st_passage p = provenance(nullptr);
    reseaux = nullptr;
    return p;
}

/* Provenance d'une adresse privée : réseau d'une interface, machine, routeur, autre réseau, conteneur. */
static void provenances(void)
{
    static const char *const absent[] = {"marque-absente", "marque-absente"};
    memcpy(marques_conteneur, absent, sizeof absent);
    assert(!unsetenv("KUBERNETES_SERVICE_HOST"));
    table_routes = "routes-fictives";
    FILE *f = fopen(table_routes, "w");
    uint32_t brut;
    assert(f && inet_pton(AF_INET, "192.168.1.254", &brut) == 1);
    assert(fprintf(f, "Iface\tDestination\tGateway \tFlags\neth0\t00000000\t%08X\t0003\t0\n"
                      "eth0\t0001A8C0\t00000000\t0001\t0\n", (unsigned)brut) > 0 && !fclose(f));
    table_routes6 = "routes-fictives-6";
    f = fopen(table_routes6, "w");
    static const char NUL32[] = "00000000000000000000000000000000";
    assert(f && fprintf(f, "%s 00 %s 00 fe8000000000000000000000000000fe 00000400 00000001 00000000 00000003     eth0\n"
                           "20010db8000000000000000000000000 20 %s 00 fd1200000000000000000000000000fe 00000400 00000001 00000000 00000003     eth0\n"
                           "fd120000000000000000000000000000 40 %s 00 %s 00000100 00000001 00000000 00000001     eth0\n",
                        NUL32, NUL32, NUL32, NUL32, NUL32) > 0 && !fclose(f));
    struct sockaddr_in ip = {.sin_family = AF_INET}, masque = {.sin_family = AF_INET};
    struct sockaddr_in6 six = {.sin6_family = AF_INET6}, masque6 = {.sin6_family = AF_INET6};
    assert(inet_pton(AF_INET, "192.168.1.10", &ip.sin_addr) == 1 && inet_pton(AF_INET, "255.255.255.0", &masque.sin_addr) == 1);
    assert(inet_pton(AF_INET6, "fd12::10", &six.sin6_addr) == 1 && inet_pton(AF_INET6, "ffff:ffff:ffff:ffff::", &masque6.sin6_addr) == 1);
    struct ifaddrs s = {.ifa_name = "eth0", .ifa_addr = (struct sockaddr *)(void *)&six, .ifa_netmask = (struct sockaddr *)(void *)&masque6};
    struct ifaddrs i = {.ifa_name = "eth0", .ifa_addr = (struct sockaddr *)(void *)&ip,
                        .ifa_netmask = (struct sockaddr *)(void *)&masque, .ifa_next = &s};
    assert(venu(&i, "192.168.1.20") == ST_PASSAGE_DIRECT);
    assert(venu(&i, "::ffff:192.168.1.20") == ST_PASSAGE_DIRECT);
    assert(venu(&i, "fd12::20") == ST_PASSAGE_DIRECT);
    assert(venu(&i, "fe80::20%2") == ST_PASSAGE_DIRECT);
    assert(venu(&i, "127.0.0.1") == ST_PASSAGE_PARTAGE);
    assert(venu(&i, "::1") == ST_PASSAGE_PARTAGE);
    assert(venu(&i, "192.168.1.10") == ST_PASSAGE_PARTAGE);
    assert(venu(&i, "fd12::10") == ST_PASSAGE_PARTAGE);
    assert(venu(&i, "192.168.1.254") == ST_PASSAGE_PARTAGE);
    assert(venu(&i, "fe80::fe%2") == ST_PASSAGE_PARTAGE);
    assert(venu(&i, "fd12::fe") == ST_PASSAGE_PARTAGE);
    assert(venu(&i, "192.168.2.20") == ST_PASSAGE_INCERTAIN);
    assert(venu(&i, "10.0.0.8") == ST_PASSAGE_INCERTAIN);
    assert(venu(&i, "fd13::20") == ST_PASSAGE_INCERTAIN);
    assert(venu(&i, nullptr) == ST_PASSAGE_INCERTAIN);
    static const char *const internes[] = {"docker0", "br-0123456789ab", "podman0", "virbr0", "veth12"};
    for (size_t k = 0; k < sizeof internes / sizeof *internes; k++) {
        i.ifa_name = (char *)internes[k];
        assert(venu(&i, "192.168.1.20") == ST_PASSAGE_INCERTAIN);
    }
    i.ifa_name = "br-lan"; /* vrai réseau local d'un routeur */
    assert(venu(&i, "192.168.1.20") == ST_PASSAGE_DIRECT);
    /* Réseaux déclarés : valeurs lues une à une, les autres ignorées. */
    assert(st_cnx_reseaux("192.168.2.0/24,fd13::/64 10.9.9.9") == 3);
    assert(venu(&i, "192.168.2.20") == ST_PASSAGE_DIRECT && venu(&i, "192.168.3.20") == ST_PASSAGE_INCERTAIN);
    assert(venu(&i, "fd13::20") == ST_PASSAGE_DIRECT && venu(&i, "fd13:0:0:1::20") == ST_PASSAGE_INCERTAIN);
    assert(venu(&i, "10.9.9.9") == ST_PASSAGE_DIRECT && venu(&i, "10.9.9.8") == ST_PASSAGE_INCERTAIN);
    assert(!st_cnx_reseaux("192.168.2.0/33, 192.168.2.0/, 192.168.2/24, /24, fd00::/129, 1.2.3.4/-1, nom"));
    assert(!st_cnx_reseaux(nullptr));
    /* Adresses données dans un lien : celles des réseaux de la machine, IPv4 d'abord. */
    char ips[3][ST_CNX_IP_MAX];
    i.ifa_flags = s.ifa_flags = IFF_UP;
    i.ifa_name = "eth0";
    reseaux = &i;
    assert(st_cnx_adresses(ips, 3) == 2 && !strcmp(ips[0], "192.168.1.10") && !strcmp(ips[1], "fd12::10"));
    assert(st_cnx_adresses(ips, 1) == 1 && !strcmp(ips[0], "192.168.1.10"));
    i.ifa_name = "docker0";
    s.ifa_name = "wg0";
    assert(!st_cnx_adresses(ips, 3));
    i.ifa_flags = 0;
    i.ifa_name = "eth0";
    assert(!st_cnx_adresses(ips, 3)); /* interface éteinte */
    reseaux = nullptr;
    s.ifa_name = "eth0";
    table_routes = "routes-absentes";
    assert(venu(&i, "192.168.1.20") == ST_PASSAGE_PARTAGE); /* table illisible : dans le doute */
    assert(venu(&i, "fd12::20") == ST_PASSAGE_DIRECT);
    table_routes6 = "routes-absentes";
    assert(venu(&i, "fd12::20") == ST_PASSAGE_PARTAGE && venu(&i, "fe80::20%2") == ST_PASSAGE_PARTAGE);
    table_routes6 = "routes-fictives-6";
    table_routes = "routes-fictives";
    marques_conteneur[1] = "routes-fictives";
    assert(venu(&i, "192.168.1.20") == ST_PASSAGE_INCERTAIN && venu(&i, "127.0.0.1") == ST_PASSAGE_INCERTAIN);
    marques_conteneur[1] = "marque-absente";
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
    /* Toutes les interfaces partagent fe80::/64 : seul leur numéro les distingue. */
    t.ifa_name = "tailscale0";
    assert(inet_pton(AF_INET6, "fe80::5", &six.sin6_addr) == 1);
    six.sin6_scope_id = 7;
    assert(inet_pton(AF_INET6, "ffff:ffff:ffff:ffff::", &masque6.sin6_addr) == 1);
    t.ifa_netmask = (struct sockaddr *)(void *)&masque6;
    assert(!passage(&t, "fe80::1%2", "fe80::8%2"));
    assert(passage(&t, "fe80::5%7", "fe80::8%7"));
    assert(passage(&t, "fe80::1%7", "fe80::8%7"));
    assert(passage(&t, "fe80::1", "fe80::8")); /* interface inconnue : se connecter */
    struct sockaddr_in6 bout = {.sin6_family = AF_INET6, .sin6_scope_id = 7};
    assert(inet_pton(AF_INET6, "fe80::8", &bout.sin6_addr) == 1);
    t.ifa_flags = IFF_POINTOPOINT;
    t.ifa_dstaddr = (struct sockaddr *)(void *)&bout;
    assert(!passage(&t, "fe80::1%2", "fe80::8%2"));
    assert(passage(&t, "fe80::5%7", "fe80::8%7"));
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

static const char *json(const void *ctx, const char *nom)
{
    (void)ctx;
    return !strcmp(nom, "content-type") ? "application/json" : !strcmp(nom, "host") ? "127.0.0.1" : nullptr;
}

/* Choix du mot de passe, puis en-têtes d'une demande de cette session. */
static void ouvrir_session(st_api *api, char *h, size_t cap)
{
    static const char corps[] = "{\"password\":\"essai-local-2026\"}";
    st_req req = {.method = "POST", .path = "/api/login/setup", .body = corps, .body_n = sizeof corps - 1,
                  .peer_ip = "127.0.0.1", .header = json};
    st_resp rep;
    st_api_handle(api, &req, &rep);
    assert(rep.status == 200);
    const char *c = nullptr;
    for (size_t i = 0; i < rep.nh; i++)
        if (!strcmp(rep.h[i].name, "set-cookie")) c = rep.h[i].value;
    assert(c);
    int n = snprintf(h, cap, "Host: 127.0.0.1\r\nOrigin: http://127.0.0.1\r\nCookie: %.*s\r\n", (int)strcspn(c, ";"), c);
    assert(n > 0 && (size_t)n < cap);
    st_resp_free(&rep);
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

/* Récepteur simulé en cours de réglage, sans port ni commande. */
static bool reglage;
static bool en_reglage(void *arg)
{
    (void)arg;
    return reglage;
}

typedef struct {
    struct event_base *base;
    st_maint *maint;
    bool verrou; /* un autre réglage a pu commencer pendant l'attente */
} fin_reglage;

static void sortie(void *arg, int code, const char *cause) { st_sd_exit(arg, ".", code, cause); }

static void finir(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    fin_reglage *f = arg;
    f->verrou = st_maint_rx_try_lock(f->maint);
    reglage = false;
}

static const char *avec_session(const void *cookie, const char *nom)
{
    return !strcmp(nom, "cookie") ? cookie : json(nullptr, nom);
}

/* Mot de passe choisi plus haut : le changement demande une session, le même passe avec elle. */
static void demander(st_api *api, const char *session)
{
    static const char corps[] = "{\"changes\":[{\"op\":\"station_name\",\"name\":\"Banc\"}]}";
    st_req req = {.method = "POST", .path = "/api/vigie/settings/apply", .body = corps, .body_n = sizeof corps - 1,
                  .peer_ip = "127.0.0.1", .header = json};
    st_resp rep;
    st_api_handle(api, &req, &rep);
    assert(rep.status == 401);
    st_resp_free(&rep);
    req.header = avec_session;
    req.hctx = session;
    st_api_handle(api, &req, &rep);
    if (rep.status != 202) fprintf(stderr, "%d %s\n", rep.status, rep.body.s ? rep.body.s : "");
    assert(rep.status == 202);
    st_resp_free(&rep);
}

/* La relance attend la fin du réglage. L'arrêt de la Station n'attend pas, et une relance encore en
 * attente est libérée avec l'API (vu par ASan et valgrind). */
static void relance(const st_config *cfg, const char *chemin, st_shared *partage, const char *session)
{
    for (int cas = 0; cas < 3; ++cas) {
        struct event_base *base = event_base_new();
        assert(base);
        st_api *api = st_api_new(base, cfg, chemin, ST_EDITION_STATION, partage);
        st_maint *maint = st_maint_new(nullptr);
        assert(api && maint);
        st_api_set_exit(api, sortie, base);
        st_sd_set_maint(st_api_sd(api), (st_sd_maint){.busy = en_reglage});
        demander(api, session);
        reglage = true;
        fin_reglage f = {.base = base, .maint = maint};
        const struct timeval fin = {3, 500000}, arret = {2, 500000};
        uint64_t debut = st_mono_ns();
        if (cas == 0) {
            assert(!event_base_once(base, -1, EV_TIMEOUT, finir, &f, &fin));
            event_base_dispatch(base);
            assert(!reglage && !f.verrou && st_sd_exit_code() == 76);
            assert(st_mono_ns() - debut >= 3400000000ull);
            assert(st_maint_rx_try_lock(maint));
        } else if (cas == 1) { /* arrêt pendant l'attente */
            event_base_loopexit(base, &arret);
            event_base_dispatch(base);
            assert(reglage && st_firmware_closed());
            st_sd_stop(base);
            assert(!st_firmware_closed());
        }
        reglage = false;
        st_maint_free(maint);
        st_api_free(api);
        event_base_free(base);
        st_write_permit_release();
    }
}

int main(int argc, char **argv)
{
    interfaces();
    provenances();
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
    limite(&a, "Host: 127.0.0.1\r\nOrigin: http://127.0.0.1\r\n", true); /* en local aussi, une session */
    char local[256];
    ouvrir_session(api, local, sizeof local);
    limite(&a, "Host: 127.0.0.1\r\nOrigin: http://exemple.invalid\r\n", true);
    limite(&a, "Host: exemple.invalid\r\n", true);
    limite(&a, "Host: 127.0.0.1\r\nSec-Fetch-Site: cross-site\r\n", true);
    limite(&a, "Host: 127.0.0.1\r\nVia: banc\r\n", true);
    a.tunnel = true;
    limite(&a, "Host: 127.0.0.1\r\nOrigin: http://127.0.0.1\r\n", true);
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
    FILE *f = fopen(chemin, "w");
    assert(f && fputs("version = 1\n[[pipeline]]\nid='banc'\n[[pipeline.input]]\nkind='serial'\ndevice='absent'\n", f) >= 0 && !fclose(f));
    const char *cookie = strstr(local, "Cookie: ");
    assert(cookie);
    local[strlen(local) - 2] = 0;
    relance(&cfg, chemin, partage, cookie + strlen("Cookie: "));
    st_shared_free(partage);
    st_config_free(&cfg);
    event_base_free(base);
    puts("Interfaces, hôte, origine et admission d'un seul envoi vérifiés sans corps de requête");
    puts("Relance remise à la fin du réglage, puis libérée");
    return 0;
}
