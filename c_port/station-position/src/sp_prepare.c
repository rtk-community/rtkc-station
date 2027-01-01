/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Préparation des fichiers du calcul de position (include/station/st_calcul.h). Tout vient de dehors :
 * lecture ligne à ligne, tailles bornées, et rien n'est rendu si un contrôle échoue. Les colonnes et
 * les nombres se lisent avec les fonctions du moteur (ge_text.h), pour voir ce qu'il verra. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <zlib.h>

#include "gnss_codec/gc_common.h"
#include "gnss_codec/gc_sat.h"
#include "gnss_engine/ge_crinex.h"
#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_time.h"
#include "station/st_calcul.h"
#include "../../station/src/st_util.h"
#include "sp_reserve.h"

#define MIO ((uint64_t)1 << 20)
/* Tailles décompressées. 24 h à 30 s : RINEX, moins de 40 Mio ; la table igs20 dépasse déjà 60 Mio. */
#define MAX_RINEX (64 * MIO)
#define MAX_HATANAKA (32 * MIO)
#define MAX_ANTENNES (256 * MIO)
#define MAX_ORBITES (64 * MIO)
#define MAX_HORLOGES (256 * MIO)
#define MAX_BIAIS (32 * MIO)
#define MAX_REDUITE ((size_t)16 << 20)
#define LIGNE_MAX 8192
#define BLOC 65536
#define JOUR_S 86400

static const struct {
    const char *code, *fr, *en;
} TEXTES[ST_PREP_N] = {
    [ST_PREP_OK] = {"ok", "fichiers prêts", "files ready"},
    [ST_PREP_MEMOIRE] = {"memoire", "la mémoire manque", "not enough memory"},
    [ST_PREP_LECTURE] = {"lecture", "un fichier ne se lit pas sur le disque", "a file cannot be read from the disk"},
    [ST_PREP_ECRITURE] = {"ecriture", "un fichier ne s'écrit pas sur le disque", "a file cannot be written to the disk"},
    [ST_PREP_PLACE] = {"place_insuffisante", "il n'y a plus de place sur le disque", "the disk is full"},
    [ST_PREP_TROP_GROS] = {"trop_gros", "un fichier est trop gros", "a file is too large"},
    [ST_PREP_INCOMPLET] = {"fichier_incomplet", "un fichier est incomplet", "a file is incomplete"},
    [ST_PREP_FORMAT] = {"fichier_illisible", "un fichier est abîmé ou n'est pas du type attendu",
                        "a file is damaged or is not of the expected type"},
    [ST_PREP_JOUR] = {"autre_jour", "les données précises sont celles d'un autre jour", "the precise data is for another day"},
    [ST_PREP_CENTRE] = {"centres_differents", "les données précises ne viennent pas toutes du même centre",
                        "the precise data does not all come from the same center"},
    [ST_PREP_SATELLITES] = {"peu_de_satellites", "les données précises ont trop peu de satellites",
                            "the precise data has too few satellites"},
    [ST_PREP_TABLE] = {"table_antennes_ancienne", "la table d'antennes ne connaît pas assez de satellites",
                       "the antenna table does not know enough satellites"},
    [ST_PREP_ANTENNE] = {"antenne_absente", "l'antenne déclarée n'est pas dans la table de l'IGS",
                         "the declared antenna is not in the IGS table"},
};

const char *st_prep_code(st_prep_err e) { return (unsigned)e < ST_PREP_N ? TEXTES[e].code : ""; }
const char *st_prep_texte(st_prep_err e, bool anglais)
{
    return (unsigned)e >= ST_PREP_N ? "" : anglais ? TEXTES[e].en : TEXTES[e].fr;
}

bool st_prep_jour(int annee, unsigned mois, unsigned jour, int64_t *j)
{
    if (annee < 1980 || annee > 2200 || mois < 1 || mois > 12 || jour < 1 || jour > 31) return false;
    int64_t v = ge_days_from_civil(annee, mois, jour), y;
    uint32_t m, d;
    ge_civil_from_days(v, &y, &m, &d);
    if (m != mois || d != jour) return false;
    *j = v;
    return true;
}

/* ==== Lecture ================================================================================= */
typedef struct {
    int fd;
    st_prep_err err;
    uint64_t total, limite;
    bool ouvert, gz, fin_fichier;
    bool entre;  /* entre deux membres gzip : le fichier peut finir ici */
    bool plein;  /* la dernière sortie était pleine : zlib peut en avoir encore */
    z_stream z;
    size_t e_pos, e_n;    /* entrée lue, pas encore donnée */
    const char *p;        /* morceau décompressé en cours */
    size_t pos, n, l_n;
    unsigned char entree[BLOC], sortie[BLOC];
    char ligne[LIGNE_MAX];
} lecteur;

static void lecteur_fermer(lecteur *l)
{
    if (!l) return;
    if (l->gz) inflateEnd(&l->z);
    if (l->fd >= 0) close(l->fd);
    free(l);
}

static st_prep_err lecteur_ouvrir(const char *chemin, uint64_t limite, lecteur **out)
{
    *out = nullptr;
    if (!chemin) return ST_PREP_LECTURE;
    lecteur *l = calloc(1, sizeof *l);
    if (!l) return ST_PREP_MEMOIRE;
    l->limite = limite;
    /* O_NONBLOCK : un tube ne bloque pas l'ouverture ; il est refusé ensuite. */
    l->fd = open(chemin, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    struct stat s;
    if (l->fd < 0 || fstat(l->fd, &s) != 0 || !S_ISREG(s.st_mode)) {
        lecteur_fermer(l);
        return ST_PREP_LECTURE;
    }
    *out = l;
    return ST_PREP_OK;
}

static int echec(lecteur *l, st_prep_err e)
{
    if (l->err == ST_PREP_OK) l->err = e;
    return -1;
}

/* Entrée suivante du fichier : vrai s'il y a des octets à donner. */
static bool remplir(lecteur *l)
{
    if (l->e_pos < l->e_n) return true;
    if (l->fin_fichier) return false;
    ssize_t r;
    do r = read(l->fd, l->entree, sizeof l->entree);
    while (r < 0 && errno == EINTR);
    if (r <= 0) {
        l->fin_fichier = true;
        if (r < 0) (void)echec(l, ST_PREP_LECTURE);
        return false;
    }
    l->e_pos = 0;
    l->e_n = (size_t)r;
    return true;
}

/* Morceau décompressé suivant dans p[0..n[ : 1, 0 à la fin, -1 et l->err. */
static int morceau(lecteur *l)
{
    l->pos = l->n = 0;
    if (!l->ouvert) {
        l->ouvert = true;
        if (remplir(l) && l->e_n >= 2 && l->entree[0] == 0x1f && l->entree[1] == 0x8b) {
            int r = inflateInit2(&l->z, 15 + 16);
            if (r != Z_OK) return echec(l, r == Z_MEM_ERROR ? ST_PREP_MEMOIRE : ST_PREP_FORMAT);
            l->gz = true;
        }
    }
    while (l->n == 0) {
        bool a = remplir(l);
        if (l->err) return -1;
        if (!l->gz) {
            if (!a) return 0;
            l->p = (const char *)l->entree;
            l->n = l->e_n;
            l->e_pos = l->e_n;
            break;
        }
        if (!a && l->entre) return 0;
        if (!a && !l->plein) return echec(l, ST_PREP_INCOMPLET);
        if (l->entre && inflateReset(&l->z) != Z_OK) return echec(l, ST_PREP_FORMAT);
        l->entre = false;
        l->z.next_in = l->entree + l->e_pos;
        l->z.avail_in = (uInt)(l->e_n - l->e_pos);
        l->z.next_out = l->sortie;
        l->z.avail_out = sizeof l->sortie;
        int r = inflate(&l->z, Z_NO_FLUSH);
        l->e_pos = l->e_n - l->z.avail_in;
        l->plein = l->z.avail_out == 0;
        if (r == Z_STREAM_END) {
            l->entre = true;
            l->plein = false;
        } else if (r == Z_MEM_ERROR) {
            return echec(l, ST_PREP_MEMOIRE);
        } else if (r != Z_OK && r != Z_BUF_ERROR) {
            return echec(l, ST_PREP_FORMAT);
        }
        l->p = (const char *)l->sortie;
        l->n = sizeof l->sortie - l->z.avail_out;
    }
    l->total += l->n;
    return l->total > l->limite ? echec(l, ST_PREP_TROP_GROS) : 1;
}

static ge_sv sans_retour(ge_sv l)
{
    while (l.n && l.p[l.n - 1] == '\r') l.n--;
    return l;
}

/* Ligne suivante sans sa fin (« \n », et les « \r » qui précèdent), valable jusqu'au prochain appel : 1, 0 à la fin, -1. */
static int ligne(lecteur *l, ge_sv *out)
{
    if (l->err) return -1;
    l->l_n = 0;
    for (;;) {
        if (l->pos == l->n) {
            int r = morceau(l);
            if (r < 0) return -1;
            if (r == 0) {
                *out = sans_retour((ge_sv){l->ligne, l->l_n});
                return l->l_n > 0;
            }
        }
        const char *d = l->p + l->pos, *f = memchr(d, '\n', l->n - l->pos);
        size_t n = f ? (size_t)(f - d) : l->n - l->pos;
        if (n > LIGNE_MAX - l->l_n) return echec(l, ST_PREP_FORMAT);
        l->pos += n + (f != nullptr);
        if (f && l->l_n == 0) {
            *out = (ge_sv){d, n};
        } else {
            memcpy(l->ligne + l->l_n, d, n);
            l->l_n += n;
            *out = (ge_sv){l->ligne, l->l_n};
        }
        if (!f) continue;
        *out = sans_retour(*out);
        return 1;
    }
}

/* ==== Écriture ================================================================================ */
/* Tout va dans « vers.part » ; le nom demandé n'apparaît qu'à la fin, si rien n'a échoué. */
typedef struct {
    int fd;
    st_prep_err err;
    const char *vers;
    char *part;
    size_t n;
    char tampon[BLOC];
} ecrivain;

static st_prep_err err_ecriture(int e)
{
    return e == ENOSPC || e == EDQUOT ? ST_PREP_PLACE : e == EFBIG ? ST_PREP_TROP_GROS : ST_PREP_ECRITURE;
}

static st_prep_err ecrivain_ouvrir(const char *vers, ecrivain **out)
{
    *out = nullptr;
    if (!vers) return ST_PREP_ECRITURE;
    ecrivain *e = calloc(1, sizeof *e);
    ge_ds d = {0};
    st_ds_printf(&d, "%s.part", vers);
    char *part = st_ds_take(&d);
    if (!e || !part) {
        free(e);
        free(part);
        return ST_PREP_MEMOIRE;
    }
    e->vers = vers;
    e->part = part;
    (void)unlink(part);
    e->fd = open(part, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (e->fd < 0) {
        st_prep_err r = err_ecriture(errno);
        free(part);
        free(e);
        return r;
    }
    *out = e;
    return ST_PREP_OK;
}

static void vider(ecrivain *e, const char *p, size_t n)
{
    /* La carte garde sa réserve : le calcul ne la remplit pas. */
    if (e->err == ST_PREP_OK && n && !mh_reserve_permet(e->part, n)) e->err = ST_PREP_PLACE;
    while (n && e->err == ST_PREP_OK) {
        ssize_t w = write(e->fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            e->err = w < 0 ? err_ecriture(errno) : ST_PREP_ECRITURE;
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

static void ecrire(ecrivain *e, const char *p, size_t n)
{
    if (n > sizeof e->tampon - e->n) {
        vider(e, e->tampon, e->n);
        e->n = 0;
    }
    if (n > sizeof e->tampon) {
        vider(e, p, n);
    } else if (n) {
        memcpy(e->tampon + e->n, p, n);
        e->n += n;
    }
}

static void ecrire_ligne(ecrivain *e, ge_sv l)
{
    ecrire(e, l.p, l.n);
    ecrire(e, "\n", 1);
}

/* Ferme ; `err` : résultat de la préparation. Rend le premier échec. */
static st_prep_err ecrivain_finir(ecrivain *e, st_prep_err err)
{
    if (!e) return err;
    if (err == ST_PREP_OK) vider(e, e->tampon, e->n);
    if (close(e->fd) != 0 && e->err == ST_PREP_OK) e->err = err_ecriture(errno);
    if (err == ST_PREP_OK) err = e->err;
    if (err == ST_PREP_OK && rename(e->part, e->vers) != 0) err = err_ecriture(errno);
    if (err != ST_PREP_OK) (void)unlink(e->part);
    free(e->part);
    free(e);
    return err;
}

static st_prep_err ouvrir(const char *de, const char *vers, uint64_t limite, lecteur **l, ecrivain **e)
{
    *e = nullptr;
    if (vers) (void)unlink(vers); /* un ancien fichier ne passe jamais pour le nouveau */
    st_prep_err r = lecteur_ouvrir(de, limite, l);
    if (r == ST_PREP_OK) r = ecrivain_ouvrir(vers, e);
    return r;
}

static st_prep_err fermer(lecteur *l, ecrivain *e, st_prep_err r)
{
    if (r == ST_PREP_OK && l) r = l->err;
    lecteur_fermer(l);
    return ecrivain_finir(e, r);
}

/* ==== Satellites, dates et centres ============================================================ */
/* Case d'un satellite GPS ou Galileo ; nul pour les autres constellations. */
static uint64_t *case_sat(st_prep_sats *s, gc_sat sat)
{
    if (sat.prn < 1 || sat.prn > 63) return nullptr;
    return sat.sys == GC_GPS ? &s->gps : sat.sys == GC_GALILEO ? &s->gal : nullptr;
}

static bool sat_ajouter(st_prep_sats *s, gc_sat sat)
{
    uint64_t *c = case_sat(s, sat);
    if (c) *c |= (uint64_t)1 << sat.prn;
    return c != nullptr;
}

static bool sat_present(st_prep_sats s, gc_sat sat)
{
    const uint64_t *c = case_sat(&s, sat);
    return c && (*c >> sat.prn & 1);
}

static bool sat_lire(ge_sv s, gc_sat *sat) { return gc_sat_parse(s.p, s.n, sat) == GC_OK; }

static unsigned compter(uint64_t v)
{
    unsigned n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

/* Secondes depuis le début du jour demandé, d'une date en six champs. ST_PREP_JOUR : hors de ce jour
 * (minuit du lendemain compris dans le jour). */
static st_prep_err date_lire(const ge_sv c[6], int64_t jour, double *t)
{
    uint64_t v[5];
    double s;
    for (size_t k = 0; k < 5; k++)
        if (!ge_parse_uint(ge_sv_trim(c[k]), 9999, &v[k])) return ST_PREP_FORMAT;
    int64_t j;
    if (!st_prep_jour((int)v[0], (unsigned)v[1], (unsigned)v[2], &j) || v[3] > 23 || v[4] > 59 ||
        !ge_parse_f64(ge_sv_trim(c[5]), &s) || !(s >= 0.0 && s < 60.0))
        return ST_PREP_FORMAT;
    *t = (double)((j - jour) * JOUR_S + (int64_t)v[3] * 3600 + (int64_t)v[4] * 60) + s;
    return *t >= 0.0 && *t <= (double)JOUR_S ? ST_PREP_OK : ST_PREP_JOUR;
}

/* Première partie du nom de centre, en majuscules. L'université de Berne signe AIUB dans ses orbites
 * et COD dans ses horloges et ses biais. */
static void centre_lire(ge_sv s, char out[8])
{
    ge_ws_iter w = ge_ws(s);
    ge_sv t;
    memset(out, 0, 8);
    if (!ge_ws_next(&w, &t) || t.n > 7) return;
    for (size_t k = 0; k < t.n; k++) {
        char c = t.p[k];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            memset(out, 0, 8);
            return;
        }
        out[k] = c;
    }
    if (strcmp(out, "AIUB") == 0) memcpy(out, "COD", 4);
}

/* ==== RINEX d'observations ==================================================================== */
/* « RINEX VERSION / TYPE », version 3 ou 4, observations. */
static bool rinex_obs(ge_sv l)
{
    double v;
    return ge_sv_eq(ge_sv_trim(ge_field(l, 60, 20)), "RINEX VERSION / TYPE") &&
           ge_parse_f64(ge_sv_trim(ge_field(l, 0, 9)), &v) && v >= 3.0 && v < 5.0 && ge_sv_eq(ge_field(l, 20, 1), "O");
}

/* Époques du jour demandé seulement, avec leurs mesures. */
typedef struct {
    int64_t jour;
    st_prep_bilan *bilan;
    bool entete, garder;
    uint32_t gardees;
    ge_ds epoque;
    uint64_t annonces, lus, retenus;
    bool observer, omettre;
} rinex;

/* Une époque à la fois, sans déplacer les événements ni modifier le temps du récepteur. */
static st_prep_err finir_epoque(rinex *x, ecrivain *e)
{
    if (!x->observer) return ST_PREP_OK;
    x->observer = false;
    if (x->lus != x->annonces) return ST_PREP_INCOMPLET;
    if (x->retenus != x->annonces) {
        char n[4];
        if (snprintf(n, sizeof n, "%3u", (unsigned)x->retenus) != 3) return ST_PREP_FORMAT;
        memcpy(x->epoque.s + 32, n, 3);
    }
    ecrire(e, x->epoque.s, x->epoque.len);
    x->epoque.len = 0;
    return e->err;
}

static st_prep_err rinex_ligne(rinex *x, ecrivain *e, ge_sv s)
{
    if (x->entete) {
        ge_sv tag = ge_sv_trim(ge_field(s, 60, 20));
        st_prep_bilan *b = x->bilan;
        if (ge_sv_eq(tag, "END OF HEADER")) x->entete = false;
        if (b && ge_sv_eq(tag, "ANT # / TYPE")) {
            ge_sv v = ge_sv_trim(ge_field(s, 0, 20));
            for (size_t i = 0; i < v.n; i++)
                if (v.p[i] < ' ' || v.p[i] > '~') return ST_PREP_FORMAT;
            if (v.n) memcpy(b->serie, v.p, v.n);
            b->serie[v.n] = '\0';
        }
        if (b && ge_sv_eq(tag, "ANTENNA: DELTA H/E/N")) {
            ge_sv v = ge_sv_trim(ge_field(s, 0, 14));
            if (v.n && (!ge_parse_f64(v, &b->hauteur_m) || !isfinite(b->hauteur_m))) return ST_PREP_FORMAT;
            b->hauteur_lue = v.n > 0;
        }
    } else if (ge_sv_starts_with(s, ">")) {
        st_prep_err termine = finir_epoque(x, e);
        if (termine != ST_PREP_OK) return termine;
        x->garder = true;
        ge_sv marque = ge_field(s, 31, 1);
        /* 2 à 5 : événement (matériel changé…), parfois sans date : gardé, le jugement le lit. */
        if (!(marque.n && marque.p[0] >= '2' && marque.p[0] <= '5')) {
            const ge_sv c[6] = {ge_field(s, 2, 4),  ge_field(s, 7, 2),  ge_field(s, 10, 2),
                                ge_field(s, 13, 2), ge_field(s, 16, 2), ge_field(s, 18, 11)};
            double t = 0.0;
            st_prep_err r = date_lire(c, x->jour, &t);
            if (r != ST_PREP_OK && r != ST_PREP_JOUR) return r;
            x->garder = r == ST_PREP_OK && t < (double)JOUR_S;
            x->gardees += x->garder;
            if (x->garder && marque.n && (marque.p[0] == '0' || marque.p[0] == '1')) {
                if (s.n < 35 || !ge_parse_uint(ge_sv_trim(ge_field(s, 32, 3)), 999, &x->annonces)) return ST_PREP_FORMAT;
                x->lus = x->retenus = 0;
                x->observer = true;
                x->omettre = false;
            }
        }
    } else if (x->observer && s.n >= 3 && s.p[0] >= 'A' && s.p[0] <= 'Z') {
        if (++x->lus > x->annonces) return ST_PREP_FORMAT;
        x->omettre = s.p[0] != 'G' && s.p[0] != 'E';
        if (!x->omettre) x->retenus++;
    }
    if (x->observer) {
        if (!x->omettre) {
            if (x->epoque.len + s.n >= 2 * MIO) return ST_PREP_TROP_GROS;
            ge_ds_sv(&x->epoque, s);
            ge_ds_ch(&x->epoque, '\n');
        }
        return x->epoque.oom ? ST_PREP_MEMOIRE : ST_PREP_OK;
    }
    if (x->garder) ecrire_ligne(e, s);
    return e->err;
}

static st_prep_err hatanaka(lecteur *l, ge_sv premiere, rinex *x, ecrivain *e)
{
    ge_ds crx = {0};
    ge_sv s = premiere;
    int r = 1;
    l->limite = MAX_HATANAKA;
    for (; r > 0; r = ligne(l, &s)) {
        ge_ds_sv(&crx, s);
        ge_ds_ch(&crx, '\n');
        if (crx.oom) (void)echec(l, ST_PREP_MEMOIRE);
    }
    ge_string rnx = {0};
    ge_crx_error ce = {0};
    st_prep_err res = l->err;
    if (res == ST_PREP_OK) {
        int d = ge_crx_decompress_limited(crx.s, crx.len, MAX_RINEX, &rnx, &ce);
        res = d == GC_OK ? ST_PREP_OK : d == GC_ERR_NOMEM ? ST_PREP_MEMOIRE : ST_PREP_FORMAT;
    }
    ge_ds_free(&crx);
    if (res == ST_PREP_OK) {
        ge_lines it;
        ge_lines_init(&it, rnx.s ? rnx.s : "", rnx.len);
        bool suite = ge_lines_next(&it, &s) && rinex_obs(s);
        if (!suite) res = ST_PREP_FORMAT;
        for (; suite && res == ST_PREP_OK; suite = ge_lines_next(&it, &s)) res = rinex_ligne(x, e, s);
    }
    ge_string_free(&rnx);
    ge_crx_error_free(&ce);
    return res;
}

static st_prep_err preparer_rinex(const char *de, const char *vers, int64_t jour, st_prep_bilan *bilan)
{
    lecteur *l;
    ecrivain *e;
    rinex x = {.bilan = bilan, .jour = jour, .entete = true, .garder = true};
    st_prep_err r = ouvrir(de, vers, MAX_RINEX, &l, &e);
    ge_sv s;
    if (r == ST_PREP_OK && ligne(l, &s) > 0) {
        if (ge_sv_starts_with(ge_field(s, 60, 20), "CRINEX VERS")) {
            r = hatanaka(l, s, &x, e);
        } else if (rinex_obs(s)) {
            do r = rinex_ligne(&x, e, s);
            while (r == ST_PREP_OK && ligne(l, &s) > 0);
        } else {
            r = ST_PREP_FORMAT;
        }
        /* En-tête coupé, ou aucune mesure ce jour-là. */
        if (r == ST_PREP_OK && (x.entete || !x.gardees)) r = ST_PREP_INCOMPLET;
    } else if (r == ST_PREP_OK && l->err == ST_PREP_OK) {
        r = ST_PREP_FORMAT; /* vide */
    }
    if (r == ST_PREP_OK) r = finir_epoque(&x, e);
    ge_ds_free(&x.epoque);
    /* Un fichier coupé ou trop gros se dit tel, même si le contrôle a échoué avant. */
    if (l && l->err) r = l->err;
    return fermer(l, e, r);
}

st_prep_err st_prep_rinex(const char *de, const char *vers, int64_t jour)
{
    return preparer_rinex(de, vers, jour, nullptr);
}

/* ==== Table d'antennes ======================================================================== */
/* Bloc utile : satellite GPS ou Galileo, sinon antenne du type voulu, avec son radôme ou sans. */
static st_prep_err antenne_garder(ge_sv l, const ge_string *type, const ge_string *radome, bool *garder)
{
    gc_sat sat;
    *garder = false;
    if (sat_lire(ge_sv_trim(ge_field(l, 20, 20)), &sat)) {
        *garder = sat.sys == GC_GPS || sat.sys == GC_GALILEO;
        return ST_PREP_OK;
    }
    ge_sv nom = ge_sv_trim(ge_field(l, 0, 20));
    ge_string t = {0}, r = {0};
    if (ge_antenna_key(nom.p, nom.n, &t, &r) != GC_OK) return ST_PREP_MEMOIRE;
    *garder = t.len == type->len && memcmp(t.s, type->s, t.len) == 0 &&
              ((r.len == radome->len && memcmp(r.s, radome->s, r.len) == 0) || (r.len == 4 && memcmp(r.s, "NONE", 4) == 0));
    ge_string_free(&t);
    ge_string_free(&r);
    return ST_PREP_OK;
}

static st_prep_err antennes_reduire(lecteur *l, ecrivain *e, const ge_string *type, const ge_string *radome)
{
    bool premiere = true, entete = true, dans = false, garder = false, nommee = false;
    ge_sv s;
    while (e->err == ST_PREP_OK && ligne(l, &s) > 0) {
        ge_sv lab = ge_sv_trim(ge_field(s, 60, 20));
        if (premiere && !ge_sv_eq(lab, "ANTEX VERSION / SYST")) return ST_PREP_FORMAT;
        premiere = false;
        if (entete) {
            ecrire_ligne(e, s);
            if (ge_sv_eq(lab, "END OF HEADER")) entete = false;
        } else if (ge_sv_eq(lab, "START OF ANTENNA")) {
            if (dans) return ST_PREP_FORMAT;
            dans = true;
            garder = nommee = false;
        } else if (dans && !nommee && ge_sv_eq(lab, "TYPE / SERIAL NO")) {
            nommee = true;
            st_prep_err r = antenne_garder(s, type, radome, &garder);
            if (r != ST_PREP_OK) return r;
            if (!garder) continue;
            char debut[82];
            int n = snprintf(debut, sizeof debut, "%60s%-20s\n", "", "START OF ANTENNA");
            ecrire(e, debut, (size_t)n);
            ecrire_ligne(e, s);
        } else if (dans && !nommee && ge_sv_eq(lab, "COMMENT")) {
            continue;
        } else if (dans) {
            /* Le nom suit l'ouverture (ANTEX 1.4) ; aucun nom, ou deux : bloc abîmé. */
            if (!nommee || ge_sv_eq(lab, "TYPE / SERIAL NO")) return ST_PREP_FORMAT;
            if (garder) ecrire_ligne(e, s);
            if (ge_sv_eq(lab, "END OF ANTENNA")) dans = false;
        }
    }
    if (l->err) return l->err;
    if (e->err) return e->err;
    return premiere ? ST_PREP_FORMAT : entete || dans ? ST_PREP_INCOMPLET : ST_PREP_OK;
}

/* Relit la table réduite avec le moteur : c'est lui qui choisit l'étalonnage. */
static st_prep_err antennes_lire(const char *table, const char *nom, const char *serie, int64_t jour, st_prep_table *t)
{
    size_t n = 0;
    char *texte = st_read_small(table, MAX_REDUITE, &n);
    if (!texte) return ST_PREP_LECTURE;
    ge_antex a;
    int r = ge_parse_antex(texte, n, &a);
    free(texte);
    if (r != GC_OK) return ST_PREP_MEMOIRE;
    const ge_epoch debut = {jour * JOUR_S - GE_GPS_EPOCH_UNIX, 0.0}, fin = {debut.sec + JOUR_S - 30, 0.0};
    for (size_t i = 0; i < a.n_sats; i++) {
        const ge_antenna_model *m = ge_antex_satellite(&a, a.sats[i].sat, debut);
        if (m && m == ge_antex_satellite(&a, a.sats[i].sat, fin)) (void)sat_ajouter(&t->sats, a.sats[i].sat);
    }
    ge_antenna_match comment = GE_ANTENNA_MATCH_EXACT;
    const ge_antenna_model *m = ge_antex_receiver_or_no_radome(&a, nom, strlen(nom), serie, strlen(serie), &comment);
    st_prep_err res = m ? ST_PREP_OK : ST_PREP_ANTENNE;
    if (m) {
        const ge_ant_pco *g1 = ge_antenna_pco(m, (ge_ant_key){'G', 1});
        t->sans_radome = comment == GE_ANTENNA_MATCH_NO_RADOME;
        t->l1 = g1 != nullptr;
        if (g1) memcpy(t->l1_neu_m, g1->v, sizeof t->l1_neu_m);
        t->l2 = ge_antenna_pco(m, (ge_ant_key){'G', 2}) != nullptr;
        t->l5 = ge_antenna_pco(m, (ge_ant_key){'G', 5}) || ge_antenna_pco(m, (ge_ant_key){'E', 5});
        if (!t->sats.gps || !t->sats.gal) res = ST_PREP_TABLE;
    }
    ge_antex_free(&a);
    return res;
}

/* Rien, ou « NULLANTENNA » dans le nom (« ADVNULLANTENNA »). */
static bool antenne_nulle(ge_sv nom)
{
    static const char NUL[] = "NULLANTENNA";
    const size_t m = sizeof NUL - 1;
    if (!nom.n) return true;
    for (size_t i = 0; i + m <= nom.n; i++)
        if (ge_sv_eq_ignore_ascii_case((ge_sv){nom.p + i, m}, (ge_sv){NUL, m})) return true;
    return false;
}

st_prep_err st_prep_antennes(const char *de, const char *vers, const char *nom, const char *serie, int64_t jour,
                             st_prep_table *t)
{
    *t = (st_prep_table){0};
    if (vers) (void)unlink(vers);
    if (!nom || antenne_nulle(ge_sv_trim((ge_sv){nom, strlen(nom)}))) return ST_PREP_ANTENNE;
    ge_string type, radome;
    if (ge_antenna_key(nom, strlen(nom), &type, &radome) != GC_OK) return ST_PREP_MEMOIRE;
    lecteur *l;
    ecrivain *e;
    st_prep_err r = ouvrir(de, vers, MAX_ANTENNES, &l, &e);
    if (r == ST_PREP_OK) r = antennes_reduire(l, e, &type, &radome);
    r = fermer(l, e, r);
    ge_string_free(&type);
    ge_string_free(&radome);
    if (r != ST_PREP_OK) return r;
    r = antennes_lire(vers, nom, serie ? serie : "", jour, t);
    if (r != ST_PREP_OK) (void)unlink(vers);
    return r;
}

/* ==== Orbites (SP3) =========================================================================== */
static st_prep_err orbites_lire(lecteur *l, ecrivain *e, int64_t jour, st_prep_fichier *f)
{
    ge_sv s;
    bool premiere = true, echelle = false, fin = false;
    double pas = 0.0, t = -1.0;
    while (e->err == ST_PREP_OK && ligne(l, &s) > 0) {
        if (premiere) {
            if (!ge_sv_starts_with(s, "#") || ge_sv_starts_with(s, "##")) return ST_PREP_FORMAT;
            centre_lire(ge_field(s, 56, 4), f->centre);
            premiere = false;
        } else if (fin && ge_sv_trim(s).n) {
            return ST_PREP_FORMAT;
        } else if (ge_sv_starts_with(s, "##")) {
            if (!ge_parse_f64(ge_sv_trim(ge_field(s, 24, 14)), &pas) || !(pas >= 1.0 && pas <= 3600.0)) return ST_PREP_FORMAT;
        } else if (ge_sv_starts_with(s, "%c") && !echelle) {
            /* Dates en temps GPS, ou Galileo, qui lui est égal ici. */
            ge_sv x = ge_sv_trim(ge_field(s, 9, 3));
            if (!ge_sv_eq(x, "GPS") && !ge_sv_eq(x, "GAL")) return ST_PREP_FORMAT;
            echelle = true;
        } else if (ge_sv_starts_with(s, "*")) {
            const ge_sv c[6] = {ge_field(s, 3, 4),  ge_field(s, 8, 2),  ge_field(s, 11, 2),
                                ge_field(s, 14, 2), ge_field(s, 17, 2), ge_field(s, 20, 11)};
            double avant = t;
            st_prep_err r = date_lire(c, jour, &t);
            if (r != ST_PREP_OK) return r;
            if (t <= avant) return ST_PREP_FORMAT;
            f->derniere_s = t;
            if (t < (double)JOUR_S) f->epoques++;
        } else if (ge_sv_starts_with(s, "P") && t >= 0.0) {
            gc_sat sat;
            double x[3];
            bool lu = sat_lire(ge_field(s, 1, 3), &sat);
            for (size_t k = 0; k < 3 && lu; k++) lu = ge_parse_f64(ge_sv_trim(ge_field(s, 4 + 14 * k, 14)), &x[k]);
            /* 0 0 0 : position inconnue. */
            if (lu && (x[0] != 0.0 || x[1] != 0.0 || x[2] != 0.0)) (void)sat_ajouter(&f->sats, sat);
        } else if (ge_sv_eq(ge_sv_trim(s), "EOF")) {
            fin = true;
        }
        ecrire_ligne(e, s);
    }
    if (l->err) return l->err;
    if (e->err) return e->err;
    if (premiere) return ST_PREP_FORMAT;
    if (!fin) return ST_PREP_INCOMPLET;
    if (pas == 0.0 || !echelle) return ST_PREP_FORMAT;
    return f->epoques * 100.0 >= ST_PREP_ORBITES_POUR_CENT * ((double)JOUR_S / pas) ? ST_PREP_OK : ST_PREP_INCOMPLET;
}

st_prep_err st_prep_orbites(const char *de, const char *vers, int64_t jour, st_prep_fichier *f)
{
    *f = (st_prep_fichier){0};
    lecteur *l;
    ecrivain *e;
    st_prep_err r = ouvrir(de, vers, MAX_ORBITES, &l, &e);
    if (r == ST_PREP_OK) r = orbites_lire(l, e, jour, f);
    return fermer(l, e, r);
}

/* ==== Horloges (RINEX) ======================================================================== */
/* Étiquette d'en-tête : colonne 61, ou 66 depuis la version 3.04. Le texte qui précède est rendu. */
static bool etiquette(ge_sv l, const char *nom, ge_sv *avant)
{
    ge_sv s = ge_sv_trim_end(l);
    size_t m = strlen(nom);
    if (s.n < 60 + m || memcmp(s.p + s.n - m, nom, m) != 0) return false;
    *avant = ge_sv_trim((ge_sv){s.p, s.n - m});
    return true;
}

static st_prep_err horloges_lire(lecteur *l, ecrivain *e, int64_t jour, const st_prep_sats *antennes, st_prep_fichier *f)
{
    ge_sv s, x;
    bool premiere = true, entete = true;
    double t = -1.0;
    while (e->err == ST_PREP_OK && ligne(l, &s) > 0) {
        if (entete) {
            /* Version puis type « C » : la colonne du type a changé avec la version 3.04. */
            if (premiere) {
                ge_sv v;
                if (!etiquette(s, "RINEX VERSION / TYPE", &x)) return ST_PREP_FORMAT;
                ge_ws_iter w = ge_ws(x);
                if (!ge_ws_next(&w, &v) || !ge_ws_next(&w, &v) || !ge_sv_starts_with(v, "C")) return ST_PREP_FORMAT;
            }
            premiere = false;
            if (etiquette(s, "ANALYSIS CENTER", &x)) centre_lire(x, f->centre);
            if (etiquette(s, "TIME SYSTEM ID", &x) && !ge_sv_eq(x, "GPS") && !ge_sv_eq(x, "GAL")) return ST_PREP_FORMAT;
            ecrire_ligne(e, s);
            if (ge_sv_eq(ge_sv_trim(ge_field(s, 60, 20)), "END OF HEADER")) entete = false;
            continue;
        }
        if (!ge_sv_starts_with(s, "AS")) continue;
        ge_sv m[8];
        size_t n = 0;
        ge_ws_iter w = ge_ws(s);
        while (n < 8 && ge_ws_next(&w, &m[n])) n++;
        gc_sat sat;
        st_prep_sats aucun = {0};
        if (n < 2 || !sat_lire(m[1], &sat) || !sat_ajouter(&aucun, sat)) continue;
        if (n < 8) return ST_PREP_FORMAT;
        double avant = t;
        st_prep_err r = date_lire(m + 2, jour, &t);
        if (r != ST_PREP_OK) return r;
        if (t != avant && t < (double)JOUR_S) f->epoques++;
        if (t > f->derniere_s) f->derniere_s = t;
        (void)sat_ajouter(antennes && !sat_present(*antennes, sat) ? &f->ecartes : &f->sats, sat);
        ecrire_ligne(e, s);
    }
    if (l->err) return l->err;
    if (e->err) return e->err;
    if (premiere) return ST_PREP_FORMAT;
    return !entete && f->derniere_s >= ST_PREP_HORLOGES_FIN_S ? ST_PREP_OK : ST_PREP_INCOMPLET;
}

st_prep_err st_prep_horloges(const char *de, const char *vers, int64_t jour, const st_prep_sats *antennes,
                             st_prep_fichier *f)
{
    *f = (st_prep_fichier){0};
    lecteur *l;
    ecrivain *e;
    st_prep_err r = ouvrir(de, vers, MAX_HORLOGES, &l, &e);
    if (r == ST_PREP_OK) r = horloges_lire(l, e, jour, antennes, f);
    return fermer(l, e, r);
}

/* ==== Biais (SINEX) =========================================================================== */
/* « AAAA:JJJ:SSSSS » en secondes depuis le début du jour demandé. */
static bool sinex_date(ge_sv s, int64_t jour, int64_t *t)
{
    uint64_t a, j, sec;
    s = ge_sv_trim(s);
    if (s.n != 14 || s.p[4] != ':' || s.p[8] != ':' || !ge_parse_uint((ge_sv){s.p, 4}, 9999, &a) ||
        !ge_parse_uint((ge_sv){s.p + 5, 3}, 366, &j) || !ge_parse_uint((ge_sv){s.p + 9, 5}, JOUR_S, &sec) || j < 1)
        return false;
    int64_t premier;
    if (!st_prep_jour((int)a, 1, 1, &premier)) return false;
    *t = (premier + (int64_t)j - 1 - jour) * JOUR_S + (int64_t)sec;
    return true;
}

static st_prep_err biais_lire(lecteur *l, ecrivain *e, int64_t jour, st_prep_fichier *f)
{
    ge_sv s;
    bool premiere = true, dans = false, fin = false;
    uint32_t valeurs = 0;
    uint16_t bandes[2][64] = {0}; /* biais de phase : GPS, Galileo */
    while (e->err == ST_PREP_OK && ligne(l, &s) > 0) {
        if (premiere) {
            ge_ws_iter w = ge_ws(s);
            ge_sv m;
            if (!ge_sv_starts_with(s, "%=BIA")) return ST_PREP_FORMAT;
            /* « %=BIA », version, centre qui a fait le fichier. */
            if (ge_ws_next(&w, &m) && ge_ws_next(&w, &m) && ge_ws_next(&w, &m)) centre_lire(m, f->centre);
            premiere = false;
        } else if (fin && ge_sv_trim(s).n) {
            return ST_PREP_FORMAT;
        } else if (ge_sv_starts_with(s, "%=ENDBIA")) {
            if (dans) return ST_PREP_FORMAT;
            fin = true;
        } else if (ge_sv_starts_with(s, "+BIAS/SOLUTION")) {
            dans = true;
        } else if (ge_sv_starts_with(s, "-BIAS/SOLUTION")) {
            dans = false;
        } else if (dans && ge_sv_starts_with(s, " ") && ge_sv_eq(ge_sv_trim(ge_field(s, 1, 4)), "OSB") &&
                   !ge_sv_trim(ge_field(s, 15, 9)).n) {
            gc_sat sat;
            st_prep_sats aucun = {0};
            int64_t a, b;
            if (sat_lire(ge_sv_trim(ge_field(s, 11, 3)), &sat) && sat_ajouter(&aucun, sat)) {
                if (!sinex_date(ge_field(s, 35, 14), jour, &a) || !sinex_date(ge_field(s, 50, 14), jour, &b)) return ST_PREP_FORMAT;
                /* Période habituelle : de 0 h à 0 h le lendemain, comprise. */
                if (a < 0 || a >= JOUR_S || b > JOUR_S) return ST_PREP_JOUR;
                if (b <= a) return ST_PREP_FORMAT;
                valeurs++;
                if ((double)b > f->derniere_s) f->derniere_s = (double)b;
                ge_sv obs = ge_sv_trim(ge_field(s, 25, 4));
                if (obs.n >= 2 && obs.p[0] == 'L' && obs.p[1] >= '1' && obs.p[1] <= '9') {
                    const uint16_t bande = (uint16_t)(1u << (obs.p[1] - '0'));
                    uint16_t *x = &bandes[sat.sys == GC_GALILEO][sat.prn];
                    *x |= bande;
                    if (*x & (*x - 1)) (void)sat_ajouter(&f->sats, sat); /* deux bandes au moins */
                    *(sat.sys == GC_GALILEO ? &f->bandes_gal : &f->bandes_gps) |= bande;
                }
            }
        }
        ecrire_ligne(e, s);
    }
    if (l->err) return l->err;
    if (e->err) return e->err;
    if (premiere) return ST_PREP_FORMAT;
    if (!fin) return ST_PREP_INCOMPLET;
    return valeurs ? ST_PREP_OK : ST_PREP_FORMAT;
}

st_prep_err st_prep_biais(const char *de, const char *vers, int64_t jour, st_prep_fichier *f)
{
    *f = (st_prep_fichier){0};
    lecteur *l;
    ecrivain *e;
    st_prep_err r = ouvrir(de, vers, MAX_BIAIS, &l, &e);
    if (r == ST_PREP_OK) r = biais_lire(l, e, jour, f);
    return fermer(l, e, r);
}

/* ==== Ensemble ================================================================================ */
unsigned st_prep_sans_antenne(const st_prep_bilan *b)
{
    return compter(b->orbites.sats.gps & b->horloges.ecartes.gps) + compter(b->orbites.sats.gal & b->horloges.ecartes.gal);
}

st_prep_err st_prep_accord(const st_prep_bilan *b, bool table_reprise)
{
    const st_prep_fichier *o = &b->orbites, *h = &b->horloges, *x = &b->biais;
    if (!o->centre[0] || strcmp(o->centre, h->centre) != 0 || strcmp(o->centre, x->centre) != 0) return ST_PREP_CENTRE;
    if (!table_reprise && st_prep_sans_antenne(b) > ST_PREP_MAX_ECARTES) return ST_PREP_TABLE;
    /* Utilisable : orbite et horloge. */
    if (compter(o->sats.gps & h->sats.gps) < ST_PREP_MIN_GPS || compter(o->sats.gal & h->sats.gal) < ST_PREP_MIN_GAL)
        return ST_PREP_SATELLITES;
    return ST_PREP_OK;
}

const char *st_prep_nom(st_prep_quoi q)
{
    /* Un seul « .atx » dans le dossier : le calcul lit toutes les tables voisines de la sienne. */
    static const char *const NOMS[ST_PREP_F_N] = {"antennes.atx", "orbites.sp3", "horloges.clk", "biais.bia", "mesures.rnx"};
    return (unsigned)q < ST_PREP_F_N ? NOMS[q] : "";
}

st_prep_err st_prep_tout(const st_prep_demande *d, st_prep_bilan *b)
{
    *b = (st_prep_bilan){0};
    char *vers[ST_PREP_F_N] = {nullptr};
    st_prep_err r = ST_PREP_OK;
    for (int q = 0; q < ST_PREP_F_N; q++) {
        ge_ds s = {0};
        st_ds_printf(&s, "%s/%s", d->dossier, st_prep_nom((st_prep_quoi)q));
        vers[q] = st_ds_take(&s);
        if (!vers[q]) r = ST_PREP_MEMOIRE;
    }
    for (int q = 0; q < ST_PREP_F_N && r == ST_PREP_OK; q++) {
        const char *de = d->source[q];
        b->quoi = (st_prep_quoi)q;
        switch (b->quoi) {
        case ST_PREP_F_ANTENNES: r = st_prep_antennes(de, vers[q], d->antenne, d->serie, d->jour, &b->table); break;
        case ST_PREP_F_ORBITES: r = st_prep_orbites(de, vers[q], d->jour, &b->orbites); break;
        case ST_PREP_F_HORLOGES: r = st_prep_horloges(de, vers[q], d->jour, &b->table.sats, &b->horloges); break;
        case ST_PREP_F_BIAIS:
            r = st_prep_biais(de, vers[q], d->jour, &b->biais);
            if (r == ST_PREP_OK && (r = st_prep_accord(b, d->table_reprise)) != ST_PREP_OK) b->quoi = ST_PREP_F_N;
            break;
        case ST_PREP_F_RINEX: r = preparer_rinex(de, vers[q], d->jour, b); break;
        case ST_PREP_F_N: break;
        }
    }
    if (r == ST_PREP_OK) b->quoi = ST_PREP_F_N;
    for (int q = 0; q < ST_PREP_F_N; q++) {
        if (r != ST_PREP_OK && vers[q]) (void)unlink(vers[q]);
        free(vers[q]);
    }
    return r;
}
