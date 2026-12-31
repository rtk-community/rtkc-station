/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Fuzz (libFuzzer) du petit serveur local (demande, dans ts_main.c), système simulé. Le premier octet
 * choisit la forme : requête brute, ou bonne adresse et bon jeton suivis de hasard.
 * Règle tenue à chaque entrée : sans le jeton et l'hôte exacts, ou par GET, rien n'est jamais écrit. */
#define main ts_programme
#include "../src/ts_main.c"
#undef main

static int ecrits;
const ts_format ts_sys_format = TS_DESKTOP;
bool ts_sys_debut(void) { return true; }
int64_t ts_sys_ms(void) { return 0; }
bool ts_sys_hasard(uint8_t *b, size_t n) { memset(b, 0, n); return true; }
size_t ts_sys_cartes(ts_candidate v[TS_CANDIDATES_MAX], bool *autres)
{
    v[0] = (ts_candidate){.carte = {.ip = 0xC0A8010Au, .prefixe = 24}};
    *autres = true;
    return 1;
}
bool ts_sys_bureau(char *out, size_t cap) { return snprintf(out, cap, "/bureau") > 0; }
long ts_sys_lire(const char *chemin, char *b, size_t cap) { (void)b, (void)cap; return strncmp(chemin, "/bureau/RTKC Station", 20) == 0 ? -1 : (abort(), 0); }
bool ts_sys_ecrire(const char *chemin, const char *b, size_t n, bool remplacer)
{
    if (strncmp(chemin, "/bureau/RTKC Station", 20) != 0 || strchr(chemin + 20, '/') || n == 0 || !b || remplacer) abort();
    ecrits++;
    return true;
}
bool ts_sys_ouvrir(const char *url) { (void)url; return true; }
void ts_sys_message(const char *texte) { (void)texte; }

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t taille);
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t taille)
{
    static client c;
    static const char *const formes[] = {"%.0s", "GET /%s/", "POST /%s/", "POST /%s/creer/192.168.1.42:8080", "POST /%s/chercher/"};
    if (taille == 0 || taille > 3000) return 0;
    for (size_t k = 0; k < SONDES; k++) G.sondes[k].s = AUCUNE;
    memcpy(G.jeton, "00112233445566778899aabbccddeeff", 33);
    strcpy(G.hote, "127.0.0.1:5000");
    G.nstations = 1;
    G.stations[0] = (station){.ip = 0xC0A8012Au, .port = 8080, .nom = "\"\\\x01"};
    c = (client){.s = AUCUNE};
    unsigned forme = d[0] % 5;
    int l = snprintf(c.b, sizeof c.b, formes[forme], G.jeton);
    memcpy(c.b + l, d + 1, taille - 1);
    c.n = (size_t)l + taille - 1;
    c.n += (size_t)snprintf(c.b + c.n, sizeof c.b - c.n, "%s", forme && d[0] < 128 ? " HTTP/1.1\r\nHost: 127.0.0.1:5000\r\n\r\n" : "\r\n\r\n");
    if (strlen(c.b) != c.n) return 0; /* client_avance refuse un octet nul avant demande() */
    char copie[sizeof c.b];
    memcpy(copie, c.b, c.n + 1);
    ecrits = 0;
    demande(&c, 0);
    if (!c.out || c.total < 100) abort();
    bool permis = strncmp(copie, "POST /00112233445566778899aabbccddeeff/", 39) == 0 && strstr(copie, "\r\nHost: 127.0.0.1:5000\r\n");
    if (ecrits && !permis) abort();
    free(c.out);
    return 0;
}
