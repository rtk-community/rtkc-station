/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Données précises du calcul de position (station-position/README.md) : orbites, horloges et biais de CODE,
 * table d'antennes de l'IGS. Reçues en HTTPS seulement, un fichier à la fois et à débit limité, dans
 * <dossier>/travail. La Station écrit ces octets et en calcule l'empreinte : elle ne les ouvre ni ne les
 * décompresse jamais, c'est le travail du processus de calcul (st_calcul.h).
 * Rien ne part sans un appel de st_prod_lancer_lot ou de st_prod_lancer_table. */
#ifndef ST_PRODUITS_H
#define ST_PRODUITS_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"

struct event_base;

typedef enum { ST_PROD_ORBITES, ST_PROD_BIAIS, ST_PROD_HORLOGES, ST_PROD_LOT } st_prod_quoi; /* ordre de réception */

#define ST_PROD_NOM 64
#define ST_PROD_ADRESSE 256

#define ST_PROD_CODE "https://www.aiub.unibe.ch/download/CODE/"
#define ST_PROD_TABLE_ADRESSE "https://files.igs.org/pub/station/general/igs20.atx.gz"
#define ST_PROD_TABLE "igs20.atx.gz" /* dans le dossier du calcul ; le lot va dans ST_PROD_TRAVAIL */
#define ST_PROD_TRAVAIL "travail"

#define ST_PROD_DEBIT (200u * 1024)            /* octets par seconde */
#define ST_PROD_DELAI_S (15u * 60)             /* par fichier */
#define ST_PROD_SANS_PROGRES_S 60u
#define ST_PROD_REDIRECTIONS 5
#define ST_PROD_LOT_ECART_MS (15LL * 60 * 1000) /* à confirmer avant la sortie */
#define ST_PROD_PLACE_LIBRE (500ull * 1000 * 1000)
#define ST_PROD_PLACE_PCT 90u                  /* disque rempli à moins de */

/* Fichier reçu, tel qu'il est gardé dans l'état. */
typedef struct {
    char nom[ST_PROD_NOM + 1];         /* nom dans le dossier ; vide : pas de fichier */
    char adresse[ST_PROD_ADRESSE + 1]; /* adresse demandée, avant toute redirection */
    uint64_t taille;
    int64_t date_ms; /* Last-Modified du serveur ; 0 : non donnée */
    int64_t recu_ms;
    char sha256[65];
} st_prod_fichier;

/* Nom chez CODE du fichier `q` du jour `jour` (jours depuis 1970), sans « .gz ». Faux hors de 1980-2200. */
[[nodiscard]] bool st_prod_nom(st_prod_quoi q, int64_t jour, bool final, char out[ST_PROD_NOM + 1]);
/* Son adresse sous `base` (nullptr : ST_PROD_CODE), avec ou sans « .gz ». */
[[nodiscard]] bool st_prod_adresse(const char *base, st_prod_quoi q, int64_t jour, bool final, bool gz,
                                   char out[ST_PROD_ADRESSE + 1]);
/* Date HTTP (« Sat, 26 Dec 2026 16:05:00 GMT ») en ms Unix ; faux si elle n'a pas cette forme. */
[[nodiscard]] bool st_prod_date_http(const char *s, int64_t *ms);
/* Adresse suivante d'une redirection reçue en réponse à `de`. Faux : refusée (autre chose que HTTPS,
 * identifiant dans l'adresse, trop longue, illisible). */
[[nodiscard]] bool st_prod_redirection(const char *de, const char *location, char *out, size_t cap);
/* Les trois fichiers viennent-ils du même lot ? Une date absente vaut non. */
[[nodiscard]] bool st_prod_meme_lot(const st_prod_fichier f[ST_PROD_LOT]);
/* Assez de place pour recevoir : libres et total en octets. */
[[nodiscard]] bool st_prod_place_ok(uint64_t libres, uint64_t total);

typedef enum {
    ST_PROD_OK = 0,
    ST_PROD_ABSENT,      /* 404 sous les deux formes : pas encore publié */
    ST_PROD_REFUSE,      /* 403 ou 429 */
    ST_PROD_SERVEUR,     /* autre réponse, ou trop de redirections */
    ST_PROD_REDIRIGE,    /* redirection vers une adresse refusée */
    ST_PROD_RESEAU,      /* serveur injoignable, certificat refusé, trop lent */
    ST_PROD_ABIME,       /* reçu incomplet ou page web, deux fois de suite */
    ST_PROD_TROP_GROS,
    ST_PROD_MELANGE,     /* fichiers de lots différents, deux fois de suite */
    ST_PROD_SANS_PLACE,
    ST_PROD_DISQUE,      /* écriture impossible */
    ST_PROD_INTERNE,     /* mémoire */
    ST_PROD_N
} st_prod_issue;

typedef struct {
    st_prod_issue issue;
    int statut;             /* dernière réponse HTTP, 0 : aucune */
    bool attendre;          /* le serveur a donné une attente (Retry-After) */
    uint64_t attendre_s;    /* une attente illisible vaut 24 h */
    bool table;             /* demande de la table d'antennes, sinon du lot */
    st_prod_fichier f[ST_PROD_LOT]; /* lot complet, si ST_PROD_OK */
    st_prod_fichier antennes;       /* table, si ST_PROD_OK */
    bool rotation;                  /* demande de la rotation de la Terre seule */
    st_prod_fichier erp;            /* son fichier, si ST_PROD_OK */
} st_prod_fin;

/* Fin d'une demande, appelée une fois depuis la boucle. Une demande qui échoue ne laisse aucun fichier ;
 * une ancienne table d'antennes reste alors en place. */
typedef void (*st_prod_cb)(void *ctx, const st_prod_fin *fin);

/* Ce que les essais remplacent ; nullptr partout, 0 partout : service. HTTPS reste exigé. */
typedef struct {
    const char *code, *table; /* début des adresses de CODE ; adresse de la table */
    void *tls_ctx;            /* st_netc_ca_new */
    unsigned debit, delai_s, sans_progres_s;
    uint64_t taille_max;
    bool (*place)(void *arg, uint64_t *libres, uint64_t *total);
    void *place_arg;
} st_prod_essai;

typedef struct st_prod st_prod;
/* `dossier` : celui du calcul, déjà créé, avec son sous-dossier « travail » (st_suivi_ouvrir). nullptr : mémoire. */
[[nodiscard]] st_prod *st_prod_new(struct event_base *base, const char *dossier, const st_prod_essai *essai);
/* Arrête puis libère. Permis dans st_prod_cb. */
void st_prod_free(st_prod *p);
/* Une seule demande à la fois : faux si une autre est en cours, si le jour est hors bornes ou sans mémoire
 * (cb n'est alors jamais appelé). */
[[nodiscard]] bool st_prod_lancer_lot(st_prod *p, int64_t jour, bool final, st_prod_cb cb, void *ctx);
[[nodiscard]] bool st_prod_lancer_table(st_prod *p, st_prod_cb cb, void *ctx);
/* Rotation de la Terre du même jour (PRIDE seulement : notre calcul ne s'en sert pas), dans « travail ». */
[[nodiscard]] bool st_prod_lancer_rotation(st_prod *p, int64_t jour, bool final, st_prod_cb cb, void *ctx);
/* Arrêt immédiat : liaison fermée, fichiers de la demande retirés, cb jamais appelé. Sans effet sinon. */
void st_prod_arreter(st_prod *p);

typedef struct {
    bool en_cours, table;
    unsigned n, total;    /* fichier n sur total, à partir de 1 */
    uint64_t recus;       /* octets du fichier en cours */
} st_prod_avance;
void st_prod_avancement(const st_prod *p, st_prod_avance *a);

#endif
