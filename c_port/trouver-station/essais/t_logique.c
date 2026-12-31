/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Essais des décisions (ts_logique.c). */
#include "ts.h"
#include <stdio.h>
#include <string.h>

static int faux, vus;
#define V(x) (vus++, (x) ? (void)0 : (void)(faux++, printf("FAUX %s:%d %s\n", __FILE__, __LINE__, #x)))
#define IP(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))

static bool acc(const char *s) { return ts_accueil_reconnu(s, strlen(s)); }
static bool port(const char *s, uint16_t *p) { return ts_port_lu(s, strlen(s), p); }

int main(void)
{
    ts_plage p;
    V(ts_plage_de((ts_carte){IP(192, 168, 1, 42), 24}, &p) && p.premiere == IP(192, 168, 1, 1) && p.nombre == 254 && !p.reduite);
    V(ts_plage_de((ts_carte){IP(192, 168, 5, 42), 22}, &p) && p.premiere == IP(192, 168, 4, 1) && p.nombre == 1022 && !p.reduite);
    V(ts_plage_de((ts_carte){IP(10, 9, 8, 7), 8}, &p) && p.premiere == IP(10, 9, 8, 0) && p.nombre == 256 && p.reduite);
    V(ts_plage_de((ts_carte){IP(172, 31, 0, 1), 30}, &p) && p.nombre == 2);
    V(!ts_plage_de((ts_carte){IP(8, 8, 8, 8), 24}, &p) && !ts_plage_de((ts_carte){IP(100, 64, 0, 1), 24}, &p));
    V(!ts_plage_de((ts_carte){IP(169, 254, 1, 1), 16}, &p) && !ts_plage_de((ts_carte){IP(172, 32, 0, 1), 24}, &p));
    V(!ts_plage_de((ts_carte){IP(10, 0, 0, 1), 31}, &p) && !ts_plage_de((ts_carte){IP(10, 0, 0, 1), 0}, &p));
    V(ts_sorte_de("tun0") == TS_VPN && ts_sorte_de("utun3") == TS_VPN && ts_sorte_de("TAP-Windows Adapter V9") == TS_VPN);
    V(ts_sorte_de("Fortinet Virtual Ethernet Adapter") == TS_VPN && ts_sorte_de("docker0") == TS_VIRTUELLE);
    V(ts_sorte_de("Hyper-V Virtual Ethernet Adapter") == TS_REPLI && ts_sorte_de("Microsoft Hyper-V Network Adapter") == TS_REPLI);
    V(ts_sorte_de("br-lan") == TS_REPLI && ts_sorte_de("bridge0") == TS_REPLI && ts_sorte_de("VMware Virtual Adapter") == TS_VIRTUELLE);
    V(ts_sorte_de("eth0") == TS_NORMALE && ts_sorte_de("enp3s0") == TS_NORMALE && ts_sorte_de("en0") == TS_NORMALE);
    V(ts_sorte_de("Intel(R) Wi-Fi 6 AX201 160MHz") == TS_NORMALE && ts_sorte_de("Realtek PCIe GbE Family Controller") == TS_NORMALE);

    /* Quelles cartes essayer. */
    ts_carte c[TS_CARTES_MAX];
#define CARTE(net, s, g) {.carte = {IP(192, 168, net, 10), 24}, .sorte = (s), .passerelle = (g)}
    ts_candidate a1[] = {CARTE(1, TS_NORMALE, false), CARTE(2, TS_REPLI, false), CARTE(3, TS_VIRTUELLE, false), CARTE(4, TS_VPN, true)};
    V(ts_cartes_choisies(a1, 4, c) == 1 && c[0].ip == IP(192, 168, 1, 10)); /* ni repli, ni conteneur, ni VPN */
    ts_candidate a2[] = {CARTE(1, TS_NORMALE, false), CARTE(2, TS_REPLI, true), CARTE(3, TS_VIRTUELLE, true)};
    V(ts_cartes_choisies(a2, 3, c) == 3); /* la passerelle par défaut fait garder une carte virtuelle */
    ts_candidate a3[] = {CARTE(3, TS_VIRTUELLE, false), CARTE(2, TS_REPLI, false), CARTE(4, TS_VPN, false)};
    V(ts_cartes_choisies(a3, 3, c) == 1 && c[0].ip == IP(192, 168, 2, 10)); /* il ne reste rien : Hyper-V, ponts */
    ts_candidate a4[] = {CARTE(4, TS_VPN, true), CARTE(3, TS_VIRTUELLE, false)};
    V(ts_cartes_choisies(a4, 2, c) == 0);
    ts_candidate a5[] = {{.carte = {IP(169, 254, 1, 1), 16}}, CARTE(2, TS_REPLI, false), CARTE(2, TS_REPLI, false)};
    V(ts_cartes_choisies(a5, 3, c) == 1); /* la carte ordinaire inutilisable ne compte pas ; doublon écarté */

    uint16_t n = 0;
    V(port("8080", &n) && n == 8080 && port("65535", &n) && n == 65535);
    V(!port("0", &n) && !port("", &n) && !port("65536", &n) && !port("80a", &n) && !port("080", &n) && !port("123456", &n));

    V(acc("HTTP/1.1 302 Found\r\nlocation: /vigie/accueil.html\r\ncache-control: no-store\r\n\r\n"));
    V(acc("HTTP/1.0 302 Moved\r\nA: b\r\nLocation:/vigie/accueil.html\r\n\r\n"));
    V(!acc("HTTP/1.1 302 Found\r\nLocation: http://evil/vigie/accueil.html\r\n\r\n"));
    V(!acc("HTTP/1.1 302 Found\r\nLocation: /vigie/accueil.html?x\r\n\r\n"));
    V(!acc("HTTP/1.1 200 OK\r\nLocation: /vigie/accueil.html\r\n\r\n"));
    V(!acc("HTTP/1.1 302 Found\r\n\r\nLocation: /vigie/accueil.html\r\n\r\n"));
    V(!acc("HTTP/1.1 302 Found\r\nLocation: /vigie/accueil.html\r\n") && !acc(""));

    char nom[TS_NOM_MAX], j[2 * TS_NOM_MAX + 8];
#define NOM(s) (ts_nom_lu("HTTP/1.1 200 OK\r\n\r\n" s, sizeof("HTTP/1.1 200 OK\r\n\r\n" s) - 1, nom), nom)
    V(strcmp(NOM("{\"edition_name\":\"X\",\"name\":\"EXA\",\"a\":1"), "EXA") == 0);
    V(strcmp(NOM("{\"a\":1,\"name\":\"L'\\\"été\\\" <b>\"}"), "L'\"été\" <b>") == 0);
    V(!*NOM("{\"a\":1,\"name\":\"a\\u0000b\"}") && !*NOM("{\"a\":1,\"name\":\"a\nb\"}") && !*NOM("{\"a\":1,\"name\":\"coupé"));
    ts_json_texte(j, sizeof j, "a\"b\\c\x01");
    V(strcmp(j, "a\\\"b\\\\c\\u0001") == 0);

    for (int f = 0; f < 3; f++) {
        char s[TS_RACCOURCI_MAX + 1];
        uint32_t ip = 0;
        size_t l = ts_raccourci((ts_format)f, IP(192, 168, 1, 42), 8080, s);
        s[l] = '\0';
        V(l && strstr(s, "http://192.168.1.42:8080/"));
        V(ts_raccourci_lu((ts_format)f, s, l, &ip, &n) && ip == IP(192, 168, 1, 42) && n == 8080);
        V(!ts_raccourci_lu((ts_format)f, s, l - 1, &ip, &n));
        s[l] = 'x';
        V(!ts_raccourci_lu((ts_format)f, s, l + 1, &ip, &n)); /* modifié par la personne : plus à nous */
        s[l] = '\0';
        *strstr(s, "192.") = '0';
        V(!ts_raccourci_lu((ts_format)f, s, l, &ip, &n));
    }
    printf("t_logique : %d vérifications, %d fausses\n", vus, faux);
    return faux != 0;
}
