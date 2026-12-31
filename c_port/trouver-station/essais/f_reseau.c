/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Fuzz (libFuzzer) de tout ce qui lit une réponse du réseau, et de la lecture d'un raccourci. Le premier
 * octet choisit un début valable, pour que le hasard porte aussi sur la suite. */
#include "ts.h"
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t taille);
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t taille)
{
    static const char *const debuts[] = {
        "", "HTTP/1.1 302 Found\r\n", "HTTP/1.0 302 Found\r\nlocation:", "HTTP/1.1 200 OK\r\n\r\n",
        "HTTP/1.1 200 OK\r\n\r\n{\"a\":1,\"name\":\"", "[InternetShortcut]\r\nURL=http://"};
    if (taille == 0) return 0;
    const char *debut = debuts[d[0] % (sizeof debuts / sizeof *debuts)];
    size_t l = strlen(debut), n = l + taille - 1;
    char *s = malloc(n ? n : 1), nom[TS_NOM_MAX], j[2 * TS_NOM_MAX + 8]; /* taille juste : ASan voit un octet de trop */
    if (!s) return 0;
    memcpy(s, debut, l);
    memcpy(s + l, d + 1, taille - 1);
    (void)ts_accueil_reconnu(s, n);
    (void)ts_titre_reconnu(s, n);
    ts_nom_lu(s, n, nom);
    if (strlen(nom) >= sizeof nom) abort();
    ts_json_texte(j, sizeof j, nom);
    bool echappe = false;
    for (const char *p = j; *p; p++) {
        if ((unsigned char)*p < 0x20 || (*p == '"' && !echappe)) abort();
        echappe = *p == '\\' && !echappe;
    }
    if (echappe) abort();
    for (int f = 0; f < 3; f++) {
        uint32_t ip;
        uint16_t port;
        char o[TS_RACCOURCI_MAX];
        if (ts_raccourci_lu((ts_format)f, s, n, &ip, &port) &&
            (ts_raccourci((ts_format)f, ip, port, o) != n || memcmp(o, s, n) != 0))
            abort();
    }
    free(s);
    return 0;
}
