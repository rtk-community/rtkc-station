/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Ce qui dépend du système : cartes réseau, dossier Bureau, fichiers, navigateur. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/random.h>
#endif
#endif
#include "ts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t note(ts_candidate v[TS_CANDIDATES_MAX], size_t n, uint32_t ip, unsigned prefixe, const char *nom,
                   bool passerelle)
{
    if (n >= TS_CANDIDATES_MAX || prefixe > 32) return n;
    v[n] = (ts_candidate){.carte = {.ip = ip, .prefixe = (uint8_t)prefixe}, .sorte = ts_sorte_de(nom),
                          .passerelle = passerelle};
    return n + 1;
}

#ifdef _WIN32
const ts_format ts_sys_format = TS_URL;

static bool large(const char *s, wchar_t *w, int cap) { return MultiByteToWideChar(CP_UTF8, 0, s, -1, w, cap) > 0; }

bool ts_sys_debut(void)
{
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
}

int64_t ts_sys_ms(void) { return (int64_t)GetTickCount64(); }

bool ts_sys_hasard(uint8_t *b, size_t n)
{
    return BCryptGenRandom(nullptr, b, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

size_t ts_sys_cartes(ts_candidate v[TS_CANDIDATES_MAX], bool *autres)
{
    size_t n = 0;
    *autres = false;
    ULONG t = 32768;
    IP_ADAPTER_ADDRESSES *l = nullptr;
    ULONG r = ERROR_BUFFER_OVERFLOW;
    for (int k = 0; k < 4 && r == ERROR_BUFFER_OVERFLOW; k++) {
        free(l);
        l = malloc(t);
        if (!l) return 0;
        r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER |
                                     GAA_FLAG_INCLUDE_GATEWAYS,
                                 nullptr, l, &t);
    }
    for (IP_ADAPTER_ADDRESSES *a = r == NO_ERROR ? l : nullptr; a; a = a->Next) {
        char d[256] = "";
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        bool local = a->IfType == IF_TYPE_ETHERNET_CSMACD || a->IfType == IF_TYPE_IEEE80211, passerelle = false;
        for (IP_ADAPTER_GATEWAY_ADDRESS_LH *g = a->FirstGatewayAddress; g; g = g->Next) {
            const struct sockaddr_in *s = (const void *)g->Address.lpSockaddr;
            if (s->sin_family == AF_INET && s->sin_addr.s_addr != 0) passerelle = true;
        }
        WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, d, sizeof d - 1, nullptr, nullptr);
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
            const struct sockaddr_in *s = (const void *)u->Address.lpSockaddr;
            if (s->sin_family != AF_INET) continue;
            *autres = true;
            if (local) n = note(v, n, ntohl(s->sin_addr.s_addr), u->OnLinkPrefixLength, d, passerelle);
        }
    }
    free(l);
    return n;
}

/* Le vrai dossier Bureau : traduit, déplacé ou repris par OneDrive. */
bool ts_sys_bureau(char *out, size_t cap)
{
    PWSTR w = nullptr;
    bool ok = SHGetKnownFolderPath(&FOLDERID_Desktop, 0, nullptr, &w) == S_OK &&
              WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, nullptr, nullptr) > 0;
    CoTaskMemFree(w);
    return ok;
}

long ts_sys_lire(const char *chemin, char *b, size_t cap)
{
    wchar_t w[1024];
    DWORD n = 0;
    if (!large(chemin, w, 1024)) return -2;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? -1 : -2;
    }
    bool ok = GetFileType(h) == FILE_TYPE_DISK && ReadFile(h, b, (DWORD)cap, &n, nullptr) && n < cap;
    CloseHandle(h);
    return ok ? (long)n : -2;
}

bool ts_sys_ecrire(const char *chemin, const char *b, size_t n, bool remplacer)
{
    wchar_t w[1024], t[1024];
    char tmp[1024];
    int l = snprintf(tmp, sizeof tmp, "%s.%lu", chemin, GetCurrentProcessId());
    if (l < 0 || (size_t)l >= sizeof tmp || !large(chemin, w, 1024) || !large(tmp, t, 1024)) return false;
    HANDLE h = CreateFileW(t, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD e = 0;
    bool ok = WriteFile(h, b, (DWORD)n, &e, nullptr) && e == n;
    ok = CloseHandle(h) && ok;
    ok = ok && MoveFileExW(t, w, remplacer ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!ok) DeleteFileW(t);
    return ok;
}

bool ts_sys_ouvrir(const char *url)
{
    wchar_t w[256];
    return large(url, w, 256) && (INT_PTR)ShellExecuteW(nullptr, L"open", w, nullptr, nullptr, SW_SHOWNORMAL) > 32;
}

void ts_sys_message(const char *texte)
{
    wchar_t w[1024];
    fprintf(stderr, "%s\n", texte);
    if (large(texte, w, 1024)) MessageBoxW(nullptr, w, L"Trouver ma Station", MB_OK | MB_ICONINFORMATION);
}
#else
extern char **environ;
#ifdef __APPLE__
const ts_format ts_sys_format = TS_WEBLOC;
#else
const ts_format ts_sys_format = TS_DESKTOP;
#endif

bool ts_sys_debut(void) { return signal(SIGPIPE, SIG_IGN) != SIG_ERR; }

int64_t ts_sys_ms(void)
{
    struct timespec t = {0};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

bool ts_sys_hasard(uint8_t *b, size_t n) { return getentropy(b, n) == 0; }

/* La carte porte-t-elle la passerelle par défaut ? (Linux ; macOS : inconnu.) */
static bool passerelle(const char *nom)
{
#ifndef __APPLE__
    FILE *f = fopen("/proc/net/route", "r");
    char ligne[256], carte[32];
    bool oui = false;
    while (f && !oui && fgets(ligne, sizeof ligne, f)) {
        unsigned long dest = 1, saut = 0, masque = 1;
        unsigned drapeaux = 0;
        oui = sscanf(ligne, "%31s %lx %lx %x %*s %*s %*s %lx", carte, &dest, &saut, &drapeaux, &masque) == 5 &&
              strcmp(carte, nom) == 0 && dest == 0 && masque == 0 && (drapeaux & 3u) == 3u;
    }
    if (f) fclose(f);
    return oui;
#else
    (void)nom;
    return false;
#endif
}

size_t ts_sys_cartes(ts_candidate v[TS_CANDIDATES_MAX], bool *autres)
{
    struct ifaddrs *l = nullptr;
    size_t n = 0;
    *autres = false;
    if (getifaddrs(&l) != 0) return 0;
    for (const struct ifaddrs *a = l; a; a = a->ifa_next) {
        const unsigned veut = IFF_UP | IFF_RUNNING | IFF_BROADCAST;
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || (a->ifa_flags & IFF_LOOPBACK) ||
            (a->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING))
            continue;
        *autres = true;
        if (!a->ifa_netmask || (a->ifa_flags & veut) != veut || (a->ifa_flags & IFF_POINTOPOINT)) continue;
        struct sockaddr_in s, m;
        memcpy(&s, a->ifa_addr, sizeof s);
        memcpy(&m, a->ifa_netmask, sizeof m);
        unsigned px = 0;
        for (uint32_t x = ntohl(m.sin_addr.s_addr); x & 0x80000000u; x <<= 1) px++;
        n = note(v, n, ntohl(s.sin_addr.s_addr), px, a->ifa_name, passerelle(a->ifa_name));
    }
    freeifaddrs(l);
    return n;
}

/* Lance un programme du système, sans interpréteur de commandes ; SIGPIPE lui est rendu. */
static bool lance(char *const arg[])
{
    pid_t p;
    posix_spawnattr_t a;
    sigset_t s;
    if (posix_spawnattr_init(&a) != 0) return false;
    sigemptyset(&s);
    sigaddset(&s, SIGPIPE);
    bool ok = posix_spawnattr_setsigdefault(&a, &s) == 0 && posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGDEF) == 0 &&
              posix_spawnp(&p, arg[0], nullptr, &a, arg, environ) == 0;
    posix_spawnattr_destroy(&a);
    return ok;
}

static bool dossier(const char *p)
{
    struct stat s;
    return stat(p, &s) == 0 && S_ISDIR(s.st_mode);
}

bool ts_sys_bureau(char *out, size_t cap)
{
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') return false;
#ifndef __APPLE__
    /* Nom traduit : XDG_DESKTOP_DIR="$HOME/Bureau". Réglé à $HOME/ : pas de bureau. */
    const char *cfg = getenv("XDG_CONFIG_HOME");
    char f[1024], ligne[1024];
    int l = cfg && cfg[0] == '/' ? snprintf(f, sizeof f, "%s/user-dirs.dirs", cfg)
                                 : snprintf(f, sizeof f, "%s/.config/user-dirs.dirs", home);
    FILE *d = l > 0 && (size_t)l < sizeof f ? fopen(f, "r") : nullptr;
    if (d) {
        static const char cle[] = "XDG_DESKTOP_DIR=\"";
        bool lu = false, ok = false;
        while (!lu && fgets(ligne, sizeof ligne, d)) {
            if (strncmp(ligne, cle, sizeof cle - 1) != 0) continue;
            lu = true;
            char *v = ligne + sizeof cle - 1, *fin = strchr(v, '"');
            if (!fin) break;
            *fin = '\0';
            bool rel = strncmp(v, "$HOME/", 6) == 0;
            if (rel) v += 6;
            size_t t = strlen(v);
            while (t && v[t - 1] == '/') v[--t] = '\0';
            if (!t || (!rel && v[0] != '/') || strpbrk(v, "$`\\")) break;
            int k = rel ? snprintf(out, cap, "%s/%s", home, v) : snprintf(out, cap, "%s", v);
            ok = k > 0 && (size_t)k < cap && dossier(out);
        }
        fclose(d);
        if (lu) return ok;
    }
#endif
    int k = snprintf(out, cap, "%s/Desktop", home);
    return k > 0 && (size_t)k < cap && dossier(out);
}

long ts_sys_lire(const char *chemin, char *b, size_t cap)
{
    struct stat s;
    int fd = open(chemin, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? -1 : -2;
    size_t n = 0;
    ssize_t k = fstat(fd, &s) == 0 && S_ISREG(s.st_mode) ? 1 : -1;
    while (k > 0 && n < cap)
        if ((k = read(fd, b + n, cap - n)) > 0) n += (size_t)k;
    close(fd);
    return k == 0 && n < cap ? (long)n : -2;
}

/* Fichier neuf à côté puis mise en place d'un coup ; sans « remplacer », link() refuse un nom pris. */
bool ts_sys_ecrire(const char *chemin, const char *b, size_t n, bool remplacer)
{
    char tmp[1100];
    int l = snprintf(tmp, sizeof tmp, "%s.%ld", chemin, (long)getpid());
    if (l < 0 || (size_t)l >= sizeof tmp) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, ts_sys_format == TS_DESKTOP ? 0755 : 0644);
    if (fd < 0) return false;
    bool ok = write(fd, b, n) == (ssize_t)n;
    ok = close(fd) == 0 && ok;
    ok = ok && (remplacer ? rename(tmp, chemin) : link(tmp, chemin)) == 0;
    if (!ok || !remplacer) unlink(tmp);
#ifndef __APPLE__
    /* GNOME n'ouvre un raccourci du bureau que s'il est marqué « de confiance ». */
    if (ok) (void)lance((char *[]){"gio", "set", (char *)chemin, "metadata::trusted", "true", nullptr});
#endif
    return ok;
}

bool ts_sys_ouvrir(const char *url)
{
#ifdef __APPLE__
    char *a[] = {"/usr/bin/open", (char *)url, nullptr};
#else
    char *a[] = {"xdg-open", (char *)url, nullptr};
#endif
    return lance(a);
}

void ts_sys_message(const char *texte) { fprintf(stderr, "%s\n", texte); }
#endif
