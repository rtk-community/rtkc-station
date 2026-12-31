/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* « Trouver ma Station » : déclarations. ts_logique.c n'appelle pas le système (essais et fuzz) ;
 * ts_systeme.c porte tout ce qui change d'un système à l'autre ; ts_main.c fait le reste. */
#ifndef RTKC_TS_H
#define RTKC_TS_H
#include <stddef.h>
#include <stdint.h>

#define TS_PORT 8080u
#define TS_ADRESSES_MAX 1024u /* par carte ; un réseau plus grand est réduit aux 256 voisines */
#define TS_CARTES_MAX 8u
#define TS_CANDIDATES_MAX 32u
#define TS_REPONSE_MAX 4096u
#define TS_NOM_MAX 96u
#define TS_RACCOURCI_MAX 512u

typedef struct {
    uint32_t ip; /* ordre de la machine */
    uint8_t prefixe;
} ts_carte;

/* Une carte vue par le système. TS_REPLI (Hyper-V, ponts) et TS_VIRTUELLE (conteneurs, machines virtuelles)
 * sont écartées, sauf si elles portent la passerelle par défaut. */
typedef enum { TS_NORMALE, TS_REPLI, TS_VIRTUELLE, TS_VPN } ts_sorte;
typedef struct {
    ts_carte carte;
    ts_sorte sorte;
    bool passerelle;
} ts_candidate;

typedef struct {
    uint32_t premiere, nombre;
    bool reduite;
} ts_plage;

typedef enum { TS_URL, TS_WEBLOC, TS_DESKTOP } ts_format;

/* Logique. */
bool ts_ip_privee(uint32_t ip);
ts_sorte ts_sorte_de(const char *nom);
/* Cartes à essayer. Jamais un VPN ; Hyper-V et les ponts sans passerelle : seulement s'il ne reste rien. */
size_t ts_cartes_choisies(const ts_candidate *v, size_t n, ts_carte c[TS_CARTES_MAX]);
[[nodiscard]] bool ts_plage_de(ts_carte c, ts_plage *p);
[[nodiscard]] bool ts_port_lu(const char *s, size_t n, uint16_t *port);
bool ts_accueil_reconnu(const char *r, size_t n);
bool ts_titre_reconnu(const char *r, size_t n);
void ts_nom_lu(const char *r, size_t n, char nom[TS_NOM_MAX]);
void ts_json_texte(char *out, size_t cap, const char *s);
size_t ts_raccourci(ts_format f, uint32_t ip, uint16_t port, char out[TS_RACCOURCI_MAX]);
/* Vrai seulement si le contenu est, octet pour octet, un raccourci écrit par ce programme. */
[[nodiscard]] bool ts_raccourci_lu(ts_format f, const char *s, size_t n, uint32_t *ip, uint16_t *port);

/* Système. */
extern const ts_format ts_sys_format;
bool ts_sys_debut(void);
int64_t ts_sys_ms(void);
bool ts_sys_hasard(uint8_t *b, size_t n);
/* « autres » : une carte en service porte une adresse, utilisable ou non. */
size_t ts_sys_cartes(ts_candidate v[TS_CANDIDATES_MAX], bool *autres);
bool ts_sys_bureau(char *out, size_t cap); /* UTF-8, sans barre finale */
/* Octets lus ; -1 : absent ; -2 : illisible, trop grand, ou pas un fichier ordinaire. */
long ts_sys_lire(const char *chemin, char *b, size_t cap);
bool ts_sys_ecrire(const char *chemin, const char *b, size_t n, bool remplacer);
bool ts_sys_ouvrir(const char *url);
void ts_sys_message(const char *texte);
#endif
