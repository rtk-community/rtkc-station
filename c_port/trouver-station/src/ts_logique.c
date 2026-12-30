/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Décisions du programme, sans appel au système. Tout ce qui vient du réseau passe ici : une
 * réponse n'est jamais que comparée ; ni adresse, ni chemin, ni commande n'en sont tirés. */
#include "ts.h"
#include <stdio.h>
#include <string.h>

bool ts_ip_privee(uint32_t ip)
{
    return ip >> 24 == 10u || ip >> 20 == 0xAC1u || ip >> 16 == 0xC0A8u;
}

/* VPN, conteneurs et machines virtuelles : nom de la carte (Linux, macOS) ou description (Windows). */
bool ts_carte_virtuelle(const char *nom)
{
    static const char *const debuts[] = {"tun", "tap", "wg", "utun", "ppp", "docker", "br-", "veth", "virbr", "vmnet",
                                         "vmenet", "vboxnet", "bridge", "tailscale", "zt", "lxc", "lxd", "incus",
                                         "podman", "cni", "nordlynx", "proton"};
    static const char *const mots[] = {"tap-", "vpn", "wireguard", "wintun", "tailscale", "zerotier", "hyper-v",
                                       "vmware", "virtualbox", "docker", "anyconnect", "fortinet"};
    char m[256];
    size_t n = 0;
    for (; nom[n] && n + 1 < sizeof m; n++) m[n] = (char)(nom[n] >= 'A' && nom[n] <= 'Z' ? nom[n] + 32 : nom[n]);
    m[n] = '\0';
    for (size_t k = 0; k < sizeof debuts / sizeof *debuts; k++)
        if (strncmp(m, debuts[k], strlen(debuts[k])) == 0) return true;
    for (size_t k = 0; k < sizeof mots / sizeof *mots; k++)
        if (strstr(m, mots[k])) return true;
    return false;
}

bool ts_plage_de(ts_carte c, ts_plage *p)
{
    if (!ts_ip_privee(c.ip) || c.prefixe < 8 || c.prefixe > 30) return false;
    unsigned px = c.prefixe;
    p->reduite = (UINT32_C(1) << (32 - px)) > TS_ADRESSES_MAX;
    if (p->reduite) px = 24;
    uint32_t taille = UINT32_C(1) << (32 - px), reseau = c.ip & ~(taille - 1);
    p->premiere = p->reduite ? reseau : reseau + 1;
    p->nombre = p->reduite ? taille : taille - 2;
    return true;
}

bool ts_port_lu(const char *s, size_t n, uint16_t *port)
{
    uint32_t v = 0;
    if (n == 0 || n > 5 || s[0] == '0') return false;
    for (size_t k = 0; k < n; k++) {
        if (s[k] < '0' || s[k] > '9') return false;
        v = v * 10 + (uint32_t)(s[k] - '0');
    }
    if (v > 65535) return false;
    *port = (uint16_t)v;
    return true;
}

static const char *cherche(const char *r, size_t n, const char *m)
{
    size_t l = strlen(m);
    for (size_t k = 0; k + l <= n; k++)
        if (memcmp(r + k, m, l) == 0) return r + k;
    return nullptr;
}

static bool statut(const char *r, size_t n, const char *code)
{
    return n > 13 && memcmp(r, "HTTP/1.", 7) == 0 && (r[7] == '0' || r[7] == '1') && r[8] == ' ' &&
           memcmp(r + 9, code, 3) == 0 && r[12] == ' ';
}

/* « / » d'une Station : 302 vers « /vigie/accueil.html », exactement. L'adresse n'est pas suivie. */
bool ts_accueil_reconnu(const char *r, size_t n)
{
    static const char cle[] = "\r\nlocation:";
    if (!statut(r, n, "302")) return false;
    const char *fin = cherche(r, n, "\r\n\r\n");
    if (!fin) return false;
    size_t h = (size_t)(fin - r) + 2;
    for (size_t k = 0; k + sizeof cle - 1 <= h; k++) {
        size_t j = 0;
        while (j < sizeof cle - 1 && (r[k + j] >= 'A' && r[k + j] <= 'Z' ? r[k + j] + 32 : r[k + j]) == cle[j]) j++;
        if (j < sizeof cle - 1) continue;
        k += j;
        while (k < h && r[k] == ' ') k++;
        static const char but[] = "/vigie/accueil.html\r\n";
        return h - k >= sizeof but - 1 && memcmp(r + k, but, sizeof but - 1) == 0;
    }
    return false;
}

bool ts_titre_reconnu(const char *r, size_t n)
{
    return statut(r, n, "200") && cherche(r, n, "<title>RTKC Station — ") != nullptr;
}

/* Champ « name » de /api/status, pour l'affichage seulement ; vide s'il manque ou s'il est coupé. */
void ts_nom_lu(const char *r, size_t n, char nom[TS_NOM_MAX])
{
    static const char cle[] = ",\"name\":\"";
    nom[0] = '\0';
    const char *p = statut(r, n, "200") ? cherche(r, n, cle) : nullptr;
    if (!p) return;
    char t[TS_NOM_MAX];
    size_t o = 0;
    for (p += sizeof cle - 1; p < r + n; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') {
            memcpy(nom, t, o);
            nom[o] = '\0';
            return;
        }
        if (c == '\\') { /* seuls \" \\ \/ sont rendus ; un autre échappement : pas de nom */
            if (++p >= r + n || (*p != '"' && *p != '\\' && *p != '/')) return;
            c = (unsigned char)*p;
        }
        if (c < 0x20 || c == 0x7f || o + 1 >= sizeof t) return;
        t[o++] = (char)c;
    }
}

void ts_json_texte(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    for (; *s && o + 7 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20) {
            o += (size_t)snprintf(out + o, cap - o, "\\u%04x", (unsigned)c);
            continue;
        }
        if (c == '"' || c == '\\') out[o++] = '\\';
        out[o++] = (char)c;
    }
    out[o] = '\0';
}

static const char *const AVANT[] = {
    [TS_URL] = "[InternetShortcut]\r\nURL=http://",
    [TS_WEBLOC] = ("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                  "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                  "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                  "<plist version=\"1.0\"><dict><key>URL</key><string>http://"),
    [TS_DESKTOP] = ("[Desktop Entry]\nType=Application\nName=RTKC Station\nIcon=web-browser\nTerminal=false\n"
                   "Exec=xdg-open http://"),
};
static const char *const APRES[] = {
    [TS_URL] = "/\r\n",
    [TS_WEBLOC] = "/</string></dict></plist>\n",
    [TS_DESKTOP] = "/\n",
};

size_t ts_raccourci(ts_format f, uint32_t ip, uint16_t port, char out[TS_RACCOURCI_MAX])
{
    int n = snprintf(out, TS_RACCOURCI_MAX, "%s%u.%u.%u.%u:%u%s", AVANT[f], (unsigned)(ip >> 24),
                     (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 8 & 255), (unsigned)(ip & 255), (unsigned)port, APRES[f]);
    return n > 0 && (size_t)n < TS_RACCOURCI_MAX ? (size_t)n : 0;
}

bool ts_raccourci_lu(ts_format f, const char *s, size_t n, uint32_t *ip, uint16_t *port)
{
    size_t k = strlen(AVANT[f]);
    if (n <= k || memcmp(s, AVANT[f], k) != 0) return false;
    uint32_t v = 0;
    for (int q = 0; q < 4; q++) {
        uint32_t o = 0;
        size_t d = k;
        while (k < n && k < d + 3 && s[k] >= '0' && s[k] <= '9') o = o * 10 + (uint32_t)(s[k++] - '0');
        if (k == d || o > 255 || k >= n || s[k++] != (q < 3 ? '.' : ':')) return false;
        v = v << 8 | o;
    }
    size_t d = k;
    while (k < n && s[k] >= '0' && s[k] <= '9') k++;
    uint16_t p;
    if (!ts_port_lu(s + d, k - d, &p)) return false;
    char t[TS_RACCOURCI_MAX];
    size_t m = ts_raccourci(f, v, p, t);
    if (m == 0 || m != n || memcmp(t, s, n) != 0) return false;
    *ip = v;
    *port = p;
    return true;
}
