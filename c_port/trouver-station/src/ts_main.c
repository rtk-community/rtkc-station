/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* « Trouver ma Station » : cherche les Stations du réseau local et pose un raccourci sur le bureau.
 *
 *   trouver-ma-station [--port N] [--sans-navigateur] [--essai-local]
 *
 * --essai-local : ne cherche que de 127.0.0.1 à 127.0.0.6, pour essayer sans toucher au réseau.
 *
 * Un fil, une boucle. D'un côté les sondes (GET sans mot de passe, sur les adresses privées des
 * cartes de cet ordinateur) ; de l'autre une page servie sur 127.0.0.1 seulement, à une adresse qui
 * porte un jeton tiré au hasard. Le programme s'arrête quand la page est fermée. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET prise;
#define poll WSAPoll
#define AUCUNE INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int prise;
#define AUCUNE (-1)
#define closesocket close
#endif
#include "ts.h"
#include "ts_page.h" /* fait par le Makefile : TS_PAGE[], TS_PAGE_N, TS_LICENCES[], TS_LICENCES_N */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAGES = 16, PAGE_ID = 13 };
enum { SONDES = 64, CLIENTS = 8, STATIONS = 16, ECART_MS = 10, CONNEXION_MS = 1500, REPONSE_MS = 4000 };
/* Une page laissée en arrière-plan n'est rappelée qu'une fois par minute par le navigateur. */
enum { SILENCE_MS = 180000, FERMEE_MS = 5000 };

typedef struct {
    prise s;
    uint32_t ip;
    uint16_t port;
    int etape;
    bool reliee;
    int64_t fin;
    size_t n;
    char b[TS_REPONSE_MAX];
} sonde;

typedef struct {
    prise s;
    int64_t fin;
    size_t n, envoye, total;
    char *out;
    char b[4096];
} client;

typedef struct {
    uint32_t ip;
    uint16_t port;
    char nom[TS_NOM_MAX];
} station;

static struct {
    ts_carte cartes[TS_CARTES_MAX];
    ts_plage plages[TS_CARTES_MAX];
    size_t ncartes, carte;
    uint16_t ports[2];
    size_t nports, ip_port;
    uint32_t rang, fait, total;
    sonde sondes[SONDES];
    station stations[STATIONS];
    size_t nstations;
    bool trop, inutilisable; /* plus de Stations que la liste n'en tient ; des cartes, mais aucune utilisable */
    char pages[PAGES][PAGE_ID];
    int64_t prochaine, arret;
    client clients[CLIENTS];
    char jeton[33], hote[32];
    bool essai_local;
} G;

static prise prise_neuve(void)
{
    prise s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == AUCUNE) return s;
#ifdef _WIN32
    u_long un = 1;
    bool ok = ioctlsocket(s, FIONBIO, &un) == 0;
#else
    bool ok = fcntl(s, F_SETFL, O_NONBLOCK) == 0 && fcntl(s, F_SETFD, FD_CLOEXEC) == 0;
#endif
    if (ok) return s;
    closesocket(s);
    return AUCUNE;
}

static bool plus_tard(void)
{
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR;
#endif
}

/* ---- Recherche --------------------------------------------------------------------------- */
static void sonde_finie(sonde *x)
{
    closesocket(x->s);
    x->s = AUCUNE;
}

static bool sonde_lance(sonde *x, uint32_t ip, uint16_t port, int etape)
{
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(ip);
    x->s = prise_neuve();
    if (x->s == AUCUNE) return false;
    x->ip = ip;
    x->port = port;
    x->etape = etape;
    x->reliee = false;
    x->n = 0;
    x->fin = ts_sys_ms() + CONNEXION_MS;
    if (connect(x->s, (const struct sockaddr *)&a, sizeof a) == 0 || plus_tard()) return true;
    sonde_finie(x);
    return false;
}

static station *station_de(uint32_t ip, uint16_t port)
{
    for (size_t k = 0; k < G.nstations; k++)
        if (G.stations[k].ip == ip && G.stations[k].port == port) return &G.stations[k];
    return nullptr;
}

/* Réponse lue (fin de connexion, tampon plein ou délai passé) : étape suivante, ou rien. */
static void sonde_lue(sonde *x)
{
    int suite = -1;
    if (x->etape == 0 && ts_accueil_reconnu(x->b, x->n)) suite = 1;
    if (x->etape == 1 && ts_titre_reconnu(x->b, x->n) && !station_de(x->ip, x->port)) {
        if (G.nstations < STATIONS) {
            G.stations[G.nstations++] = (station){.ip = x->ip, .port = x->port};
            suite = 2;
        } else
            G.trop = true;
    }
    if (x->etape == 2) {
        station *t = station_de(x->ip, x->port);
        if (t) ts_nom_lu(x->b, x->n, t->nom);
    }
    sonde_finie(x);
    if (suite > 0) (void)sonde_lance(x, x->ip, x->port, suite);
}

static void sonde_avance(sonde *x, int64_t t, short ev)
{
    static const char *const chemins[] = {"/", "/vigie/accueil.html", "/api/status"};
    if (!x->reliee) {
        int e = 0;
        socklen_t l = sizeof e;
        if (!ev) {
            if (t >= x->fin) sonde_finie(x);
            return;
        }
        char q[160];
        if (getsockopt(x->s, SOL_SOCKET, SO_ERROR, (void *)&e, &l) != 0 || e != 0 || !(ev & POLLOUT)) {
            sonde_finie(x);
            return;
        }
        /* HTTP/1.0 : réponse d'un seul tenant, connexion fermée à la fin. */
        int n = snprintf(q, sizeof q, "GET %s HTTP/1.0\r\nHost: %u.%u.%u.%u:%u\r\nUser-Agent: trouver-station\r\n\r\n",
                         chemins[x->etape], (unsigned)(x->ip >> 24), (unsigned)(x->ip >> 16 & 255),
                         (unsigned)(x->ip >> 8 & 255), (unsigned)(x->ip & 255), (unsigned)x->port);
        if (n <= 0 || send(x->s, q, (size_t)n, 0) != n) {
            sonde_finie(x);
            return;
        }
        x->reliee = true;
        x->fin = t + REPONSE_MS;
        return;
    }
    if (ev) {
        auto k = recv(x->s, x->b + x->n, sizeof x->b - x->n, 0);
        if (k > 0) x->n += (size_t)k;
        else if (k == 0 || !plus_tard()) {
            sonde_lue(x);
            return;
        }
    }
    if (x->n == sizeof x->b || t >= x->fin) sonde_lue(x);
}

static void cherche(uint16_t autre)
{
    for (size_t k = 0; k < SONDES; k++)
        if (G.sondes[k].s != AUCUNE) sonde_finie(&G.sondes[k]);
    ts_candidate vues[TS_CANDIDATES_MAX];
    bool autres = false;
    G.ncartes = G.essai_local ? 1 : ts_cartes_choisies(vues, ts_sys_cartes(vues, &autres), G.cartes);
    G.inutilisable = !G.ncartes && autres;
    G.trop = false;
    G.ports[0] = TS_PORT;
    G.ports[1] = autre;
    G.nports = autre && autre != TS_PORT ? 2 : 1;
    G.carte = G.ip_port = G.nstations = 0;
    G.rang = G.fait = G.total = 0;
    if (G.essai_local) {
        G.cartes[0] = (ts_carte){.ip = INADDR_LOOPBACK, .prefixe = 29};
        G.plages[0] = (ts_plage){.premiere = INADDR_LOOPBACK, .nombre = 6};
        G.total = 6 * (uint32_t)G.nports;
        return;
    }
    for (size_t k = 0; k < G.ncartes; k++)
        if (ts_plage_de(G.cartes[k], &G.plages[k])) G.total += G.plages[k].nombre * (uint32_t)G.nports;
}

static bool fini(void)
{
    for (size_t k = 0; k < SONDES; k++)
        if (G.sondes[k].s != AUCUNE) return false;
    return G.fait == G.total;
}

/* Une sonde neuve toutes les ECART_MS au plus : 100 par seconde. */
static void suivante(int64_t t)
{
    if (G.fait == G.total || t < G.prochaine) return;
    for (size_t k = 0; k < SONDES; k++) {
        if (G.sondes[k].s != AUCUNE) continue;
        uint32_t ip = G.plages[G.carte].premiere + G.rang;
        (void)sonde_lance(&G.sondes[k], ip, G.ports[G.ip_port], 0);
        G.fait++;
        G.prochaine = t + ECART_MS;
        if (++G.rang == G.plages[G.carte].nombre) {
            G.rang = 0;
            if (++G.carte == G.ncartes) {
                G.carte = 0;
                G.ip_port++;
            }
        }
        return;
    }
}

/* ---- Raccourci --------------------------------------------------------------------------- */
/* Le nom du fichier est fixe, l'adresse est celle de la prise de réseau : rien ne vient de la réponse. */
static void raccourci(const station *t, const char *mode, char *rep, size_t cap)
{
    static const char *const fin[] = {[TS_URL] = ".url", [TS_WEBLOC] = ".webloc", [TS_DESKTOP] = ".desktop"};
    char d[900], f[1000], neuf[TS_RACCOURCI_MAX], vieux[TS_RACCOURCI_MAX];
    size_t n = ts_raccourci(ts_sys_format, t->ip, t->port, neuf);
    if (!n || !ts_sys_bureau(d, sizeof d)) {
        snprintf(rep, cap, "{\"r\":\"sans-bureau\"}");
        return;
    }
    int l = strcmp(mode, "ajouter") == 0
                ? snprintf(f, sizeof f, "%s/RTKC Station %u-%u-%u-%u%s%.0u%s", d, (unsigned)(t->ip >> 24),
                           (unsigned)(t->ip >> 16 & 255), (unsigned)(t->ip >> 8 & 255), (unsigned)(t->ip & 255),
                           t->port == TS_PORT ? "" : " port ", t->port == TS_PORT ? 0u : (unsigned)t->port,
                           fin[ts_sys_format])
                : snprintf(f, sizeof f, "%s/RTKC Station%s", d, fin[ts_sys_format]);
    long k = l > 0 && (size_t)l < sizeof f ? ts_sys_lire(f, vieux, sizeof vieux) : -2;
    uint32_t ip = 0;
    uint16_t port = 0;
    if (k == (long)n && memcmp(vieux, neuf, n) == 0) {
        snprintf(rep, cap, "{\"r\":\"deja\"}");
        return;
    }
    bool nous = k >= 0 && ts_raccourci_lu(ts_sys_format, vieux, (size_t)k, &ip, &port);
    if (k != -1 && !(nous && strcmp(mode, "remplacer") == 0)) {
        if (nous)
            snprintf(rep, cap, "{\"r\":\"autre\",\"ancienne\":\"%u.%u.%u.%u:%u\"}", (unsigned)(ip >> 24),
                     (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 8 & 255), (unsigned)(ip & 255), (unsigned)port);
        else
            snprintf(rep, cap, "{\"r\":\"nom-pris\"}");
        return;
    }
    snprintf(rep, cap, "{\"r\":\"%s\"}", ts_sys_ecrire(f, neuf, n, k != -1) ? "fait" : "echec");
}

/* ---- Page locale ------------------------------------------------------------------------- */
static void reponse(client *c, const char *code, const char *type, const char *corps, size_t n)
{
    char h[768];
    int l = snprintf(h, sizeof h,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n"
                     "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
                     "Cross-Origin-Resource-Policy: same-origin\r\nCross-Origin-Opener-Policy: same-origin\r\n"
                     "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
                     "style-src 'unsafe-inline'; connect-src 'self'; base-uri 'none'; form-action 'none'; "
                     "frame-ancestors 'none'\r\n\r\n",
                     code, type, n);
    c->out = l > 0 && (size_t)l < sizeof h ? malloc((size_t)l + n) : nullptr;
    if (!c->out) return;
    memcpy(c->out, h, (size_t)l);
    memcpy(c->out + l, corps, n);
    c->total = (size_t)l + n;
}

typedef struct {
    char s[8192];
    size_t n;
} texte;

[[gnu::format(printf, 2, 3)]] static void ajoute(texte *t, const char *f, ...)
{
    va_list a;
    va_start(a, f);
    int k = vsnprintf(t->s + t->n, sizeof t->s - t->n, f, a);
    va_end(a);
    if (k > 0 && (size_t)k < sizeof t->s - t->n) t->n += (size_t)k;
}

static void etat(client *c)
{
    texte t = {0};
    ajoute(&t, "{\"fini\":%s,\"fait\":%u,\"total\":%u,\"trop\":%s,\"inutilisable\":%s,\"cartes\":[",
           fini() ? "true" : "false", (unsigned)G.fait, (unsigned)G.total, G.trop ? "true" : "false",
           G.inutilisable ? "true" : "false");
    for (size_t k = 0; k < G.ncartes; k++) {
        uint32_t i = G.cartes[k].ip;
        ajoute(&t, "%s{\"ip\":\"%u.%u.%u.%u\",\"reduite\":%s}", k ? "," : "", (unsigned)(i >> 24),
               (unsigned)(i >> 16 & 255), (unsigned)(i >> 8 & 255), (unsigned)(i & 255),
               G.plages[k].reduite ? "true" : "false");
    }
    ajoute(&t, "],\"stations\":[");
    for (size_t k = 0; k < G.nstations; k++) {
        const station *s = &G.stations[k];
        char nom[2 * TS_NOM_MAX + 8];
        ts_json_texte(nom, sizeof nom, s->nom);
        ajoute(&t, "%s{\"ip\":\"%u.%u.%u.%u\",\"port\":%u,\"nom\":\"%s\"}", k ? "," : "", (unsigned)(s->ip >> 24),
               (unsigned)(s->ip >> 16 & 255), (unsigned)(s->ip >> 8 & 255), (unsigned)(s->ip & 255), (unsigned)s->port,
               nom);
    }
    ajoute(&t, "]}");
    reponse(c, "200 OK", "application/json", t.s, t.n);
}

/* « 192.168.1.42:8080 » : une Station de la liste, ou rien. L'adresse demandée n'est que comparée. */
static const station *station_nommee(const char *s)
{
    for (size_t k = 0; k < G.nstations; k++) {
        const station *t = &G.stations[k];
        char a[32];
        snprintf(a, sizeof a, "%u.%u.%u.%u:%u", (unsigned)(t->ip >> 24), (unsigned)(t->ip >> 16 & 255),
                 (unsigned)(t->ip >> 8 & 255), (unsigned)(t->ip & 255), (unsigned)t->port);
        if (strcmp(a, s) == 0) return t;
    }
    return nullptr;
}

/* Les pages ouvertes se nomment dans leurs demandes : fermer un onglet ne doit pas arrêter le programme tant
 * qu'un autre est ouvert. Une page en arrière-plan n'est rappelée que rarement par le navigateur. */
static bool page_nommee(const char *id)
{
    size_t n = strlen(id);
    return n > 0 && n < PAGE_ID && strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789") == n;
}

static void page_vue(const char *id)
{
    size_t libre = PAGES;
    for (size_t k = 0; k < PAGES; k++) {
        if (strcmp(G.pages[k], id) == 0) return;
        if (!*G.pages[k] && libre == PAGES) libre = k;
    }
    if (libre < PAGES) strcpy(G.pages[libre], id);
}

static bool page_fermee(const char *id)
{
    bool reste = false;
    for (size_t k = 0; k < PAGES; k++) {
        if (strcmp(G.pages[k], id) == 0) G.pages[k][0] = '\0';
        reste = reste || *G.pages[k];
    }
    return reste;
}

/* Hôte exact (contre un nom de domaine détourné vers 127.0.0.1) et jeton dans le chemin. Les gestes
 * sont des POST, tout tient dans la première ligne. */
static void demande(client *c, int64_t t)
{
    char l[256], attendu[80];
    const char *fin = strstr(c->b, "\r\n");
    size_t n = (size_t)(fin - c->b), q = strlen(G.jeton);
    snprintf(attendu, sizeof attendu, "\r\nHost: %s\r\n", G.hote);
    const char *p = l;
    if (n >= sizeof l || !strstr(c->b, attendu)) goto refus;
    memcpy(l, c->b, n);
    l[n] = '\0';
    char *v = strstr(l, " HTTP/1.1");
    if (!v || v[9]) goto refus;
    *v = '\0';
    bool post = strncmp(p, "POST /", 6) == 0;
    if (!post && strncmp(p, "GET /", 5) != 0) goto refus;
    p += post ? 6 : 5;
    unsigned dif = 0;
    if (strlen(p) <= q) goto refus;
    for (size_t k = 0; k < q; k++) dif |= (unsigned char)(p[k] ^ G.jeton[k]);
    if (dif || p[q] != '/') goto refus;
    p += q + 1;
    G.arret = t + SILENCE_MS;
    if (!post && !*p) {
        reponse(c, "200 OK", "text/html; charset=utf-8", (const char *)TS_PAGE, TS_PAGE_N);
        return;
    }
    if (!post && strcmp(p, "licences") == 0) {
        reponse(c, "200 OK", "text/plain; charset=utf-8", (const char *)TS_LICENCES, TS_LICENCES_N);
        return;
    }
    if (!post && strcmp(p, "etat") == 0) {
        etat(c);
        return;
    }
    if (!post && strncmp(p, "etat/", 5) == 0 && page_nommee(p + 5)) {
        page_vue(p + 5);
        etat(c);
        return;
    }
    if (post && (strcmp(p, "fermee") == 0 || (strncmp(p, "fermee/", 7) == 0 && page_nommee(p + 7)))) {
        if (!page_fermee(p[6] ? p + 7 : "")) G.arret = t + FERMEE_MS;
        reponse(c, "200 OK", "application/json", "{}", 2);
        return;
    }
    if (post && strncmp(p, "chercher/", 9) == 0) {
        uint16_t port = 0;
        if (p[9] && (!ts_port_lu(p + 9, strlen(p + 9), &port))) goto refus;
        cherche(port);
        reponse(c, "200 OK", "application/json", "{}", 2);
        return;
    }
    static const char *const modes[] = {"creer/", "remplacer/", "ajouter/"};
    for (size_t k = 0; post && k < 3; k++) {
        size_t m = strlen(modes[k]);
        const station *x = strncmp(p, modes[k], m) == 0 ? station_nommee(p + m) : nullptr;
        if (!x) continue;
        char mode[16], r[96];
        snprintf(mode, sizeof mode, "%.*s", (int)(m - 1), modes[k]);
        raccourci(x, mode, r, sizeof r);
        reponse(c, "200 OK", "application/json", r, strlen(r));
        return;
    }
refus:
    reponse(c, "404 Not Found", "text/plain", "404", 3);
}

static void client_fini(client *c)
{
    closesocket(c->s);
    free(c->out);
    c->out = nullptr;
    c->s = AUCUNE;
}

static void client_avance(client *c, int64_t t, short ev)
{
    if (t >= c->fin) {
        client_fini(c);
        return;
    }
    if (!ev) return;
    if (!c->out) {
        auto k = recv(c->s, c->b + c->n, sizeof c->b - 1 - c->n, 0);
        if (k <= 0) {
            if (k == 0 || !plus_tard()) client_fini(c);
            return;
        }
        c->n += (size_t)k;
        c->b[c->n] = '\0';
        if (strlen(c->b) != c->n || (!strstr(c->b, "\r\n\r\n") && c->n == sizeof c->b - 1)) {
            client_fini(c);
            return;
        }
        if (!strstr(c->b, "\r\n\r\n")) return;
        demande(c, t);
        if (!c->out) client_fini(c);
        return;
    }
    auto k = send(c->s, c->out + c->envoye, c->total - c->envoye, 0);
    if (k > 0) c->envoye += (size_t)k;
    if ((k < 0 && !plus_tard()) || c->envoye == c->total) client_fini(c);
}

static void accueille(prise ecoute, int64_t t)
{
    prise s = accept(ecoute, nullptr, nullptr);
    if (s == AUCUNE) return;
#ifdef _WIN32
    u_long un = 1;
    bool ok = ioctlsocket(s, FIONBIO, &un) == 0;
#else
    bool ok = fcntl(s, F_SETFL, O_NONBLOCK) == 0 && fcntl(s, F_SETFD, FD_CLOEXEC) == 0;
#endif
    for (size_t k = 0; ok && k < CLIENTS; k++) {
        client *c = &G.clients[k];
        if (c->s != AUCUNE) continue;
        c->s = s;
        c->fin = t + 10000;
        c->n = c->envoye = c->total = 0;
        return;
    }
    closesocket(s);
}

int main(int argc, char **argv)
{
    uint16_t port = 0;
    bool navigateur = true;
    for (int k = 1; k < argc; k++) {
        if (strcmp(argv[k], "--sans-navigateur") == 0) navigateur = false;
        else if (strcmp(argv[k], "--essai-local") == 0) G.essai_local = true;
        else if (strcmp(argv[k], "--port") == 0 && k + 1 < argc && ts_port_lu(argv[k + 1], strlen(argv[k + 1]), &port)) k++;
        else {
            ts_sys_message("trouver-ma-station [--port N] [--sans-navigateur] [--essai-local]");
            return 2;
        }
    }
    for (size_t k = 0; k < SONDES; k++) G.sondes[k].s = AUCUNE;
    for (size_t k = 0; k < CLIENTS; k++) G.clients[k].s = AUCUNE;
    uint8_t h[16];
    struct sockaddr_in a = {.sin_family = AF_INET};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t l = sizeof a;
    if (!ts_sys_debut() || !ts_sys_hasard(h, sizeof h)) return 1;
    prise ecoute = prise_neuve();
    if (ecoute == AUCUNE || bind(ecoute, (const struct sockaddr *)&a, sizeof a) != 0 || listen(ecoute, 16) != 0 ||
        getsockname(ecoute, (struct sockaddr *)&a, &l) != 0) {
        ts_sys_message("Impossible d'ouvrir la page sur cet ordinateur.\nThe page cannot be opened on this computer.");
        return 1;
    }
    for (size_t k = 0; k < sizeof h; k++) snprintf(G.jeton + 2 * k, 3, "%02x", (unsigned)h[k]);
    snprintf(G.hote, sizeof G.hote, "127.0.0.1:%u", (unsigned)ntohs(a.sin_port));
    char url[128];
    snprintf(url, sizeof url, "http://%s/%s/", G.hote, G.jeton);
    printf("%s\n", url);
    fflush(stdout);
    G.arret = ts_sys_ms() + SILENCE_MS;
    cherche(port);
    if (navigateur && !ts_sys_ouvrir(url)) {
        char m[256];
        snprintf(m, sizeof m, 
                 "Ouvrez cette adresse dans votre navigateur, sur cet ordinateur :\n"
                 "Open this address in your browser, on this computer:\n%s", url);
        ts_sys_message(m);
    }
    for (int64_t t; (t = ts_sys_ms()) < G.arret;) {
        struct pollfd p[1 + SONDES + CLIENTS];
        size_t qui[1 + SONDES + CLIENTS], n = 1;
        suivante(t);
        p[0] = (struct pollfd){.fd = ecoute, .events = POLLIN};
        for (size_t k = 0; k < SONDES + CLIENTS; k++) {
            bool so = k < SONDES;
            prise s = so ? G.sondes[k].s : G.clients[k - SONDES].s;
            if (s == AUCUNE) continue;
            bool ecrit = so ? !G.sondes[k].reliee : G.clients[k - SONDES].out != nullptr;
            qui[n] = k;
            p[n++] = (struct pollfd){.fd = s, .events = ecrit ? POLLOUT : POLLIN};
        }
        bool actif = G.fait < G.total || n > 1;
        if (poll(p, (unsigned)n, actif ? ECART_MS : 500) < 0) continue;
        t = ts_sys_ms();
        for (size_t k = 1; k < n; k++) {
            if (qui[k] < SONDES) sonde_avance(&G.sondes[qui[k]], t, p[k].revents);
            else client_avance(&G.clients[qui[k] - SONDES], t, p[k].revents);
        }
        if (p[0].revents) accueille(ecoute, t);
    }
    return 0;
}
