/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* sp_crx.h. Mêmes règles que engine/src/ge_crinex.c, avec des tables de taille fixe : au plus SATS
 * satellites par époque et OBS types d'observation par système. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "sp_crx.h"

#define SATS 256
#define OBS 64
#define ORDRE 10

typedef struct {
    bool est;
    int64_t d[ORDRE];
    size_t n, max;
} serie;

typedef struct {
    unsigned char id[3];
    bool pris;
    size_t nt;
    serie v[OBS];
    char drapeaux[2 * OBS];
} satellite;

typedef enum { TETE, EPOQUE, SATELLITE, EVENEMENT, FINI } etat;

struct sp_crx {
    sp_crx_source source;
    void *ctx;
    etat e;
    unsigned lignes; /* de l'en-tête déjà lues */
    size_t types[256];
    bool connu[256];
    serie horloge;
    char texte[SP_CRX_LIGNE]; /* dernière ligne d'époque reconstituée */
    size_t texte_n;
    bool a_texte;
    char lue[SP_CRX_LIGNE], suite[SP_CRX_LIGNE];
    unsigned nsat, k, restant; /* satellites de l'époque, rang ; lignes de l'événement */
    satellite *avant, *apres;
    size_t n_avant, n_apres;
};

sp_crx *sp_crx_new(sp_crx_source source, void *ctx)
{
    sp_crx *c = calloc(1, sizeof *c);
    if (!c) return nullptr;
    c->source = source;
    c->ctx = ctx;
    c->avant = calloc(SATS, sizeof *c->avant);
    c->apres = calloc(SATS, sizeof *c->apres);
    if (c->avant && c->apres) return c;
    sp_crx_free(c);
    return nullptr;
}

void sp_crx_free(sp_crx *c)
{
    if (!c) return;
    free(c->avant);
    free(c->apres);
    free(c);
}

/* ---- Séries de différences ------------------------------------------------------------------- */
static serie serie_debut(int64_t v, uint64_t ordre)
{
    serie s = {.est = true, .max = ordre < 1 ? 1 : ordre > 9 ? 9 : (size_t)ordre};
    s.d[0] = v;
    return s;
}

static int64_t serie_appliquer(serie *s, int64_t diff)
{
    size_t n = s->n + 1 < s->max ? s->n + 1 : s->max;
    int64_t nd[ORDRE] = {0};
    nd[n] = diff;
    for (size_t k = n; k-- > 0;) nd[k] = gc_wrap_add(nd[k + 1], s->d[k]);
    memcpy(s->d, nd, sizeof nd);
    s->n = n;
    return nd[0];
}

/* ---- Texte ------------------------------------------------------------------------------------ */
/* `diff` appliqué à `ancien` : longueur du résultat, au plus `cap` (sinon 0 avec *trop). */
static size_t appliquer(const char *diff, size_t dn, const char *ancien, size_t an, char *out, size_t cap, bool *trop)
{
    size_t n = dn > an ? dn : an;
    if (n > cap) {
        *trop = true;
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (i < dn && diff[i] == '&')
            out[i] = ' ';
        else if (i >= dn || diff[i] == ' ')
            out[i] = i < an ? ancien[i] : ' ';
        else
            out[i] = diff[i];
    }
    return n;
}

/* Entier sans signe, ou signé, sur exactement [p, p+n) débarrassé de ses blancs. */
static bool entier(const char *p, size_t n, bool signe, int64_t *v)
{
    while (n && (*p == ' ' || *p == '\t')) p++, n--;
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    bool moins = false;
    if (n && (*p == '+' || (signe && *p == '-'))) moins = *p == '-', p++, n--;
    if (!n) return false;
    int64_t r = 0;
    for (size_t i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9' || ckd_mul(&r, r, 10) || ckd_add(&r, r, moins ? -(p[i] - '0') : p[i] - '0')) return false;
    }
    *v = r;
    return true;
}

/* `v` avec `decimales` chiffres après le point, cadré à droite sur `largeur`. */
static size_t fixe(char *out, size_t cap, int64_t v, int decimales, int largeur)
{
    uint64_t p = 1;
    for (int i = 0; i < decimales; i++) p *= 10;
    uint64_t a = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    char b[64];
    (void)snprintf(b, sizeof b, "%s%llu.%0*llu", v < 0 ? "-" : "", (unsigned long long)(a / p), decimales, (unsigned long long)(a % p));
    int k = snprintf(out, cap, "%*s", largeur, b);
    return k < 0 || (size_t)k >= cap ? 0 : (size_t)k;
}

static int lire(sp_crx *c, char *l, size_t *n) { return c->source(c->ctx, l, SP_CRX_LIGNE, n); }

static int rendre(const char *p, size_t n, char *out, size_t cap, size_t *rn)
{
    if (n >= cap) return -1;
    memcpy(out, p, n);
    out[n] = '\0';
    *rn = n;
    return 1;
}

/* ---- En-tête --------------------------------------------------------------------------------- */
static int tete(sp_crx *c, char *out, size_t cap, size_t *rn)
{
    for (;;) {
        size_t n;
        if (lire(c, c->lue, &n) != 1) return -1;
        const char *l = c->lue;
        unsigned i = c->lignes++;
        if (i == 0 && (strncmp(l, "3.0", 3) != 0 || !strstr(l, "CRINEX VERS"))) return -1;
        bool fin = n >= 60 && !strncmp(l + 60, "END OF HEADER", 13);
        if (i < 2) {
            if (fin) return -1;
            continue;
        }
        if (i > 4096) return -1;
        int64_t nt;
        if (n > 60 && !strncmp(l + 60, "SYS / # / OBS TYPES", 19) && l[0] != ' ' && entier(l + 3, 3, false, &nt)) {
            if (nt < 0 || nt > OBS) return -1;
            c->types[(unsigned char)l[0]] = (size_t)nt;
            c->connu[(unsigned char)l[0]] = true;
        }
        if (fin) c->e = EPOQUE;
        return rendre(l, n, out, cap, rn);
    }
}

/* ---- Époque ---------------------------------------------------------------------------------- */
static int epoque(sp_crx *c, char *out, size_t cap, size_t *rn)
{
    size_t n;
    int r;
    do {
        if ((r = lire(c, c->lue, &n)) != 1) return r;
    } while (n && c->lue[0] == '&');
    bool pleine = n && c->lue[0] == '>';
    if (pleine && n >= 35 && c->lue[31] >= '2' && c->lue[31] <= '6') {
        int64_t lignes;
        if (!entier(c->lue + 32, 3, false, &lignes) || lignes < 0) return -1;
        c->restant = (unsigned)lignes;
        c->a_texte = false;
        c->e = c->restant ? EVENEMENT : EPOQUE;
        return rendre(c->lue, n, out, cap, rn);
    }
    bool trop = false;
    if (pleine) {
        c->n_avant = 0;
        c->horloge.est = false;
        memcpy(c->texte, c->lue, n);
        c->texte_n = n;
    } else {
        if (!c->a_texte) return -1;
        c->texte_n = appliquer(c->lue, n, c->texte, c->texte_n, c->suite, SP_CRX_LIGNE, &trop);
        if (trop) return -1;
        memcpy(c->texte, c->suite, c->texte_n);
    }
    c->a_texte = true;
    int64_t nsat;
    if (c->texte_n < 35 || !entier(c->texte + 32, 3, false, &nsat) || nsat < 0 || nsat > SATS) return -1;
    c->nsat = (unsigned)nsat;
    c->k = 0;
    c->n_apres = 0;

    size_t hn;
    if (lire(c, c->suite, &hn) != 1) return -1;
    const char *h = c->suite, *fin = h + hn;
    while (h < fin && (*h == ' ' || *h == '\t')) h++;
    bool a_horloge = false;
    int64_t horloge = 0;
    if (h == fin) {
        c->horloge.est = false;
    } else {
        const char *et = memchr(c->suite, '&', hn);
        int64_t v;
        if (et) {
            int64_t ordre;
            if (!entier(c->suite, (size_t)(et - c->suite), false, &ordre) || ordre < 0 ||
                !entier(et + 1, (size_t)(fin - et - 1), true, &horloge))
                return -1;
            c->horloge = serie_debut(horloge, (uint64_t)ordre);
        } else {
            if (!entier(c->suite, hn, true, &v) || !c->horloge.est) return -1;
            horloge = serie_appliquer(&c->horloge, v);
        }
        a_horloge = true;
    }
    size_t m = c->texte_n < 41 ? c->texte_n : 41;
    while (m && (c->texte[m - 1] == ' ' || c->texte[m - 1] == '\t')) m--;
    if (cap < 64) return -1;
    memcpy(out, c->texte, m);
    if (a_horloge) {
        while (m < 41) out[m++] = ' ';
        size_t k = fixe(out + m, cap - m, horloge, 12, 15);
        if (!k) return -1;
        m += k;
    }
    out[m] = '\0';
    *rn = m;
    c->e = SATELLITE;
    if (!c->nsat) {
        c->n_avant = 0;
        c->e = EPOQUE;
    }
    return 1;
}

/* ---- Satellite ------------------------------------------------------------------------------- */
static int satellite_ligne(sp_crx *c, char *out, size_t cap, size_t *rn)
{
    size_t n;
    if (lire(c, c->lue, &n) != 1) return -1;
    unsigned char id[3];
    for (size_t j = 0; j < 3; j++) {
        size_t at = 41 + 3 * (size_t)c->k + j;
        id[j] = at < c->texte_n ? (unsigned char)c->texte[at] : ' ';
    }
    if (!c->connu[id[0]]) return -1;
    size_t nt = c->types[id[0]], deux = nt * 2;
    satellite *st = nullptr;
    for (size_t i = 0; i < c->n_avant && !st; i++)
        if (!c->avant[i].pris && !memcmp(c->avant[i].id, id, 3)) st = &c->avant[i];
    if (st) st->pris = true;
    satellite *ns = &c->apres[c->n_apres];
    memset(ns, 0, sizeof *ns);
    memcpy(ns->id, id, 3);
    ns->nt = nt;

    /* Les nt premières espaces séparent les champs ; le reste, ce sont les indicateurs. */
    const char *champ[OBS];
    size_t long_champ[OBS];
    const char *reste = c->lue;
    size_t rl = n;
    for (size_t q = 0; q < nt; q++) {
        const char *esp = memchr(reste, ' ', rl);
        champ[q] = reste;
        long_champ[q] = esp ? (size_t)(esp - reste) : rl;
        size_t pris = long_champ[q] + (esp != nullptr);
        reste += pris;
        rl -= pris;
    }
    char vides[2 * OBS], drapeaux[SP_CRX_LIGNE];
    memset(vides, ' ', sizeof vides);
    bool trop = false;
    size_t fl = appliquer(reste, rl, st ? st->drapeaux : vides, st ? st->nt * 2 : deux, drapeaux, sizeof drapeaux, &trop);
    if (trop) return -1;
    for (size_t q = fl; q < deux; q++) drapeaux[q] = ' ';
    memcpy(ns->drapeaux, drapeaux, deux);

    size_t m = 0;
    if (cap < 3 + 16 * nt + 1) return -1;
    memcpy(out, id, 3);
    m = 3;
    for (size_t q = 0; q < nt; q++) {
        serie avant = {0};
        if (st && q < st->nt && st->v[q].est) {
            avant = st->v[q];
            st->v[q].est = false;
        }
        const char *f = champ[q];
        size_t len = long_champ[q];
        bool a_valeur = false;
        int64_t v = 0;
        if (len) {
            const char *et = memchr(f, '&', len);
            if (et) {
                int64_t ordre;
                if (!entier(f, (size_t)(et - f), false, &ordre) || ordre < 0 || !entier(et + 1, len - (size_t)(et - f) - 1, true, &v))
                    return -1;
                ns->v[q] = serie_debut(v, (uint64_t)ordre);
            } else {
                int64_t d;
                if (!entier(f, len, true, &d) || !avant.est) return -1;
                v = serie_appliquer(&avant, d);
                ns->v[q] = avant;
            }
            a_valeur = true;
        }
        if (a_valeur) {
            size_t k = fixe(out + m, cap - m, v, 3, 14);
            if (!k || m + k + 2 >= cap) return -1;
            m += k;
        } else {
            if (m + 16 >= cap) return -1;
            memset(out + m, ' ', 14);
            m += 14;
        }
        out[m++] = drapeaux[2 * q];
        out[m++] = drapeaux[2 * q + 1];
    }
    while (m && (out[m - 1] == ' ' || out[m - 1] == '\t' || out[m - 1] == '\r')) m--;
    out[m] = '\0';
    *rn = m;
    c->n_apres++;
    if (++c->k == c->nsat) {
        /* La table de l'époque remplace la précédente ; un identifiant répété garde sa dernière ligne. */
        size_t garde = 0;
        for (size_t i = 0; i < c->n_apres; i++) {
            bool plus_loin = false;
            for (size_t j = i + 1; j < c->n_apres && !plus_loin; j++) plus_loin = !memcmp(c->apres[i].id, c->apres[j].id, 3);
            if (plus_loin) continue;
            if (garde != i) c->apres[garde] = c->apres[i];
            garde++;
        }
        satellite *t = c->avant;
        c->avant = c->apres;
        c->apres = t;
        c->n_avant = garde;
        c->e = EPOQUE;
    }
    return 1;
}

int sp_crx_ligne(sp_crx *c, char *ligne, size_t cap, size_t *n)
{
    int r = -1;
    size_t lu;
    switch (c->e) {
    case TETE: r = tete(c, ligne, cap, n); break;
    case EPOQUE: r = epoque(c, ligne, cap, n); break;
    case SATELLITE: r = satellite_ligne(c, ligne, cap, n); break;
    case EVENEMENT:
        if (lire(c, c->lue, &lu) != 1) break;
        if (!--c->restant) c->e = EPOQUE;
        r = rendre(c->lue, lu, ligne, cap, n);
        break;
    case FINI: return -1;
    }
    if (r < 0) c->e = FINI;
    return r;
}
