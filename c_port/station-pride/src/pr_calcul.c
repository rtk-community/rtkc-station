/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Second calcul : contrôles d'abord, dossier de travail neuf, lancement de PRIDE, puis réussite lue dans le
 * fichier qu'il rend. Son code de sortie vaut 0 même en échec : il n'est jamais regardé. */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "gnss_codec/gc_geo.h"
#include "station/st_pride.h"
#include "../../station/src/st_util.h"
#include "../../engine/src/ge_text.h"
#include "station/st_files.h"

#define MIO ((uint64_t)1 << 20)
#define MEMOIRE_LIBRE (500 * MIO)
#define MEMOIRE_MAX (600 * MIO)
#define ADRESSES_MAX (1200 * MIO) /* « lsq » réserve 750 Mio de tableaux et en emploie 280 */
#define DISQUE_LIBRE (500 * MIO)
#define DISQUE_MIN (200 * MIO) /* pendant le calcul : la Station continue d'enregistrer */
#define FICHIER_MAX (256 * MIO)
#define DUREE_S 7200.0
#define JOURNAL_MAX 262144
#define CHEMIN 512
#define REGLAGES "/etc/rtkc-station/station.toml"

static const struct {
    const char *code, *fr, *en;
} ERREURS[ST_PRIDE_N] = {
    [ST_PRIDE_OK] = {"ok", "second calcul terminé", "second calculation done"},
    [ST_PRIDE_ABSENT] = {"moteur_absent", "PRIDE PPP-AR n'est pas installé", "PRIDE PPP-AR is not installed"},
    [ST_PRIDE_MOTEUR_INCOMPLET] = {"moteur_incomplet", "l'installation de PRIDE PPP-AR est incomplète", "the PRIDE PPP-AR installation is incomplete"},
    [ST_PRIDE_DEMANDE] = {"demande_invalide", "la demande ne correspond pas à l'enregistrement (antenne ou hauteur)", "the request does not match the recording (antenna or height)"},
    [ST_PRIDE_ANTENNE] = {"antenne_non_etalonnee", "votre antenne n'a pas d'étalonnage", "your antenna has no calibration"},
    [ST_PRIDE_PRODUIT_ABSENT] = {"produit_absent", "les données précises sont indisponibles", "precise data is unavailable"},
    [ST_PRIDE_PRODUIT] = {"produit_invalide", "un fichier de données précises est abîmé ou d'un autre jour", "a precise data file is damaged or for another day"},
    [ST_PRIDE_MESURES] = {"mesures_invalides", "l'enregistrement ne convient pas à ce calcul", "the recording does not suit this calculation"},
    [ST_PRIDE_COURT] = {"trop_court", "l'enregistrement est trop court", "the recording is too short"},
    [ST_PRIDE_MEMOIRE] = {"memoire_insuffisante", "il n'y a pas assez de mémoire libre", "there is not enough free memory"},
    [ST_PRIDE_DISQUE] = {"disque_insuffisant", "il n'y a pas assez de place sur la carte", "there is not enough space on the card"},
    [ST_PRIDE_ISOLEMENT] = {"isolement_impossible", "le calcul n'a pas pu être isolé du reste de la Station", "the calculation could not be isolated from the rest of the Station"},
    [ST_PRIDE_OCCUPE] = {"occupe", "un autre calcul est en cours", "another calculation is in progress"},
    [ST_PRIDE_DUREE] = {"duree_depassee", "le calcul a dépassé la durée permise", "the calculation took too long"},
    [ST_PRIDE_ARRET] = {"arrete", "le calcul a été arrêté", "the calculation was stopped"},
    [ST_PRIDE_ECHEC] = {"calcul_echoue", "PRIDE PPP-AR n'a pas rendu de position", "PRIDE PPP-AR returned no position"},
    [ST_PRIDE_REFUS] = {"resultat_refuse", "la position rendue n'a pas passé nos contrôles", "the returned position did not pass our checks"},
    [ST_PRIDE_PANNE] = {"panne", "erreur de lecture, d'écriture ou de lancement", "read, write or start error"},
};
const char *st_pride_code(st_pride_err e)
{
    return e < ST_PRIDE_N ? ERREURS[e].code : "panne";
}
const char *st_pride_texte(st_pride_err e, bool anglais)
{
    if (e >= ST_PRIDE_N) e = ST_PRIDE_PANNE;
    return anglais ? ERREURS[e].en : ERREURS[e].fr;
}

/* ==== Moteur ==================================================================================== */
static const char *const TABLES[] = {"file_name", "gpt3_1.grd", "orography_ell", "orography_ell_1x1", "sat_parameters"};

static bool la(const char *moteur, const char *nom, int mode)
{
    char p[CHEMIN];
    return (size_t)snprintf(p, sizeof p, "%s/%s", moteur, nom) < sizeof p && access(p, mode) == 0;
}

static st_pride_err moteur_la(const char *moteur)
{
    static const char *const BIN[] = {"bin/arsig", "bin/get_ctrl", "bin/lsq", "bin/mhm", "bin/pdp3", "bin/redig", "bin/sp3orb",
                                      "bin/spp", "bin/tedit", "outils/otl", "outils/curl", "outils/wget"};
    if (!st_pride_installe(moteur)) return ST_PRIDE_ABSENT;
    for (size_t i = 0; i < sizeof BIN / sizeof *BIN; i++)
        if (!la(moteur, BIN[i], X_OK)) return ST_PRIDE_MOTEUR_INCOMPLET;
    char t[64];
    for (size_t i = 0; i < sizeof TABLES / sizeof *TABLES; i++) {
        snprintf(t, sizeof t, "table/%s", TABLES[i]);
        if (!la(moteur, t, R_OK)) return ST_PRIDE_MOTEUR_INCOMPLET;
    }
    return la(moteur, "table/config_template", R_OK) && la(moteur, "table/oceanload", R_OK) ? ST_PRIDE_OK
                                                                                           : ST_PRIDE_MOTEUR_INCOMPLET;
}

/* PRIDE passe ses chemins à un interpréteur de commandes et les range dans 128 caractères. */
static bool chemin_simple(const char *p)
{
    if (p[0] != '/' || strlen(p) > 96) return false;
    for (; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("/._-", *p))) return false;
    return true;
}

/* ==== Dossiers et fichiers ====================================================================== */
static int effacer_un(const char *p, const struct stat *s, int type, struct FTW *f)
{
    (void)s;
    (void)type;
    (void)f;
    (void)remove(p);
    return 0;
}
static void effacer(const char *dossier)
{
    (void)nftw(dossier, effacer_un, 16, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
}

/* Fichier ordinaire de `dir`, sans suivre de lien, de taille bornée. */
static FILE *ouvrir(int dir, const char *nom, uint64_t max, bool *absent)
{
    *absent = false;
    int fd = openat(dir, nom, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        *absent = errno == ENOENT;
        return nullptr;
    }
    struct stat s;
    FILE *f = nullptr;
    if (fstat(fd, &s) == 0 && S_ISREG(s.st_mode) && s.st_size > 0 && (uint64_t)s.st_size <= max) f = fdopen(fd, "rb");
    if (!f) close(fd);
    return f;
}

static char *lire(int dir, const char *nom, size_t max, size_t *n)
{
    bool absent;
    FILE *f = ouvrir(dir, nom, max, &absent);
    if (!f) return nullptr;
    char *t = malloc(max + 1);
    *n = t ? fread(t, 1, max + 1, f) : 0;
    bool ok = t && !ferror(f) && *n <= max;
    fclose(f);
    if (!ok) {
        free(t);
        return nullptr;
    }
    t[*n] = '\0';
    return t;
}

/* Nouveau fichier du dossier de travail. */
static FILE *creer(const char *travail, const char *nom)
{
    char p[CHEMIN];
    if ((size_t)snprintf(p, sizeof p, "%s/%s", travail, nom) >= sizeof p) return nullptr;
    int fd = open(p, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    return fd < 0 ? nullptr : fdopen(fd, "wb");
}

/* Ferme ; une écriture ratée est une carte pleine ou une panne. */
static st_pride_err fermer(FILE *f)
{
    bool mal = ferror(f) != 0;
    errno = 0;
    if (fclose(f) != 0) mal = true;
    return !mal ? ST_PRIDE_OK : errno == ENOSPC || errno == EDQUOT ? ST_PRIDE_DISQUE : ST_PRIDE_PANNE;
}

static bool sous_dossier(const char *travail, const char *nom)
{
    char p[CHEMIN];
    return (size_t)snprintf(p, sizeof p, "%s/%s", travail, nom) < sizeof p && mkdir(p, 0700) == 0;
}

static bool memoire_libre(uint64_t *octets)
{
    size_t n;
    char *t = st_read_small("/proc/meminfo", 65536, &n);
    const char *q = t ? strstr(t, "MemAvailable:") : nullptr;
    unsigned long long k = 0;
    bool ok = q && sscanf(q + 13, "%llu kB", &k) == 1;
    free(t);
    *octets = k * 1024;
    return ok;
}

/* ==== Préparation =============================================================================== */
typedef struct {
    char orbites[72], horloges[72], biais[72], rotation[72], ephemerides[48], resultat[120];
} noms;

static void nommer(const st_pride_demande *d, noms *n)
{
    long j0 = 0, j = 0;
    (void)!st_pride_mjd(d->annee, 1, 1, &j0);
    (void)!st_pride_mjd(d->annee, d->mois, d->jour, &j);
    unsigned doy = (unsigned)(j - j0 + 1) % 1000;
    const char *s = d->final ? "FIN" : "RAP";
    snprintf(n->orbites, sizeof n->orbites, "COD0OPS%s_%04d%03u0000_01D_05M_ORB.SP3", s, d->annee, doy);
    snprintf(n->horloges, sizeof n->horloges, "COD0OPS%s_%04d%03u0000_01D_30S_CLK.CLK", s, d->annee, doy);
    snprintf(n->biais, sizeof n->biais, "COD0OPS%s_%04d%03u0000_01D_01D_OSB.BIA", s, d->annee, doy);
    snprintf(n->rotation, sizeof n->rotation, "COD0OPS%s_%04d%03u0000_01D_01D_ERP.ERP", s, d->annee, doy);
    snprintf(n->ephemerides, sizeof n->ephemerides, "brdm%03u0.%02dp", doy, d->annee % 100);
    snprintf(n->resultat, sizeof n->resultat, "calcul/%04d/%03u/pos_%04d%03u_base", d->annee, doy, d->annee, doy);
}

static const uint64_t TAILLES[ST_PRIDE_F_N] = {512 * MIO, 64 * MIO, 64 * MIO, 128 * MIO, 64 * MIO, MIO, 128 * MIO, 4 * MIO};

static st_pride_err un_fichier(int entree, const char *travail, st_pride_fichier q, const char *vers, st_pride_resultat *r)
{
    bool absent;
    snprintf(r->fichier, sizeof r->fichier, "%s", st_pride_fichier_nom(q));
    FILE *de = ouvrir(entree, st_pride_fichier_nom(q), TAILLES[q], &absent);
    if (!de) return absent ? ST_PRIDE_PRODUIT_ABSENT : q == ST_PRIDE_F_MESURES ? ST_PRIDE_MESURES : ST_PRIDE_PRODUIT;
    FILE *f = creer(travail, vers);
    if (!f) {
        fclose(de);
        return errno == ENOSPC || errno == EDQUOT ? ST_PRIDE_DISQUE : ST_PRIDE_PANNE;
    }
    st_pride_err err = ST_PRIDE_PANNE;
    const st_pride_demande *d = &r->demande;
    switch (q) {
    case ST_PRIDE_F_MESURES: err = st_pride_net_mesures(de, f, d, &r->bilan); break;
    case ST_PRIDE_F_EPHEMERIDES: err = st_pride_net_ephemerides(de, f, d); break;
    case ST_PRIDE_F_ORBITES: err = st_pride_net_orbites(de, f, d); break;
    case ST_PRIDE_F_HORLOGES: err = st_pride_net_horloges(de, f, d, &r->bilan); break;
    case ST_PRIDE_F_BIAIS: err = st_pride_net_biais(de, f, d); break;
    case ST_PRIDE_F_ROTATION: err = st_pride_net_rotation(de, f, d); break;
    case ST_PRIDE_F_ANTENNES: err = st_pride_net_antennes(de, f, d, &r->bilan); break;
    default: break;
    }
    int e = errno;
    fclose(de);
    st_pride_err e2 = fermer(f);
    if (err == ST_PRIDE_PANNE && (e == ENOSPC || e == EDQUOT)) err = ST_PRIDE_DISQUE;
    if (!err) err = e2;
    if (!err) r->fichier[0] = '\0';
    return err;
}

/* Réglages de PRIDE : son propre modèle, lu dans son dossier, où nous ne changeons que nos lignes. */
static st_pride_err reglages(const char *moteur, const char *travail, const noms *n)
{
    char p[CHEMIN], table[CHEMIN], produits[CHEMIN];
    if ((size_t)snprintf(p, sizeof p, "%s/table/config_template", moteur) >= sizeof p ||
        (size_t)snprintf(table, sizeof table, "%s/table", travail) >= sizeof table ||
        (size_t)snprintf(produits, sizeof produits, "%s/produits", travail) >= sizeof produits)
        return ST_PRIDE_PANNE;
    size_t taille;
    char *t = st_read_small(p, 65536, &taille);
    if (!t) return ST_PRIDE_MOTEUR_INCOMPLET;
    const struct {
        const char *cle, *valeur;
    } C[] = {{"Table directory", table},     {"Product directory", produits}, {"Satellite orbit", n->orbites},
             {"Satellite clock", n->horloges}, {"ERP", n->rotation},           {"Quaternions", "NONE"},
             {"Code/phase bias", n->biais}};
    const size_t nc = sizeof C / sizeof *C;
    unsigned vus = 0;
    FILE *f = creer(travail, "reglages");
    if (!f) {
        free(t);
        return ST_PRIDE_PANNE;
    }
    ge_lines it;
    ge_lines_init(&it, t, taille);
    for (ge_sv l; ge_lines_next(&it, &l);) {
        const char *q = memchr(l.p, '=', l.n);
        ge_sv cle = q ? ge_sv_trim((ge_sv){l.p, (size_t)(q - l.p)}) : (ge_sv){"", 0};
        size_t i = 0;
        while (i < nc && !ge_sv_eq(cle, C[i].cle)) i++;
        if (i < nc) {
            vus |= 1u << i;
            fprintf(f, "%-23s= %s\n", C[i].cle, C[i].valeur);
        } else {
            fprintf(f, "%.*s\n", (int)l.n, l.p);
        }
    }
    free(t);
    st_pride_err err = fermer(f);
    return err ? err : vus == (1u << nc) - 1 ? ST_PRIDE_OK : ST_PRIDE_MOTEUR_INCOMPLET;
}

static st_pride_err tables(const char *moteur, const char *travail, const st_pride_demande *d, const st_pride_bilan *b)
{
    char de[CHEMIN], vers[CHEMIN];
    for (size_t i = 0; i < sizeof TABLES / sizeof *TABLES; i++) {
        if ((size_t)snprintf(de, sizeof de, "%s/table/%s", moteur, TABLES[i]) >= sizeof de ||
            (size_t)snprintf(vers, sizeof vers, "%s/table/%s", travail, TABLES[i]) >= sizeof vers || symlink(de, vers) != 0)
            return ST_PRIDE_PANNE;
    }
    /* Lus par « otl » seul, que nous ne prenons pas : PRIDE contrôle seulement qu'ils existent. */
    static const char *const VIDES[] = {"table/FES2004S1.dat", "table/Love_load_cm.dat"};
    for (int i = 0; i < 2; i++) {
        FILE *f = creer(travail, VIDES[i]);
        if (!f || fclose(f) != 0) return ST_PRIDE_PANNE;
    }
    FILE *f = creer(travail, "table/oceanload");
    if (!f) return ST_PRIDE_PANNE;
    (void)!st_pride_maree_ecrire(f, b);
    st_pride_err err = fermer(f);
    if (err) return err;
    /* Secondes intercalaires depuis 2017, valables jusqu'aux jours du calcul : la table de PRIDE s'arrête en 2025. */
    long j = 0;
    (void)!st_pride_mjd(d->annee, d->mois, d->jour, &j);
    if (!(f = creer(travail, "table/leap.sec"))) return ST_PRIDE_PANNE;
    fprintf(f, "+leap sec *\n 57753  %u\n %ld  %u\n-leap sec\n", d->gps_utc_s + 19, j + 3, d->gps_utc_s + 20);
    return fermer(f);
}

/* ==== Contrôles du résultat ===================================================================== */
const char *st_pride_verifier(const st_pride_pos *p, const st_pride_demande *d, const st_pride_bilan *b)
{
    noms n;
    nommer(d, &n);
    if (strcmp(p->station, "base") != 0) return "station";
    if (strcmp(p->mode, "Static") != 0) return "mode";
    /* PRIDE peut écarter quelques époques au bord ; un écart de plus de 10 min n'est plus la même session. */
    if (fabs(p->debut_mjd - b->debut_mjd) > 600 / 86400.0 || fabs(p->fin_mjd - b->fin_mjd) > 600 / 86400.0 || p->pas_s != 30)
        return "dates";
    if (strcmp(p->orbites, n.orbites) != 0 || strcmp(p->horloges, n.horloges) != 0 || strcmp(p->biais, n.biais) != 0 ||
        strcmp(p->rotation, n.rotation) != 0)
        return "produits";
    char demandee[21];
    snprintf(demandee, sizeof demandee, "%-16s%-4s", d->antenne, d->radome[0] ? d->radome : "NONE");
    ge_sv nom = ge_sv_cstr(p->antenne);
    if (!ge_sv_eq_sv(nom, ge_sv_trim(ge_sv_cstr(b->antenne))) && !ge_sv_eq_sv(nom, ge_sv_trim(ge_sv_cstr(demandee)))) return "antenne";
    if (fabs(p->enh_m[0]) > 1e-4 || fabs(p->enh_m[1]) > 1e-4 || fabs(p->enh_m[2] - d->hauteur_m) > 1.01e-4) return "hauteur_antenne";
    for (int c = 0; c < ST_PRIDE_SYS; c++) {
        if (c == ST_PRIDE_E && !p->fixees[c]) continue;
        for (int k = 0; k < 2; k++) {
            const double *v = p->pco_mm[c][k];
            /* Une antenne inconnue de PRIDE a des corrections toutes nulles, et une hauteur fausse. */
            if (!p->pco_lu[c][k] || (v[0] == 0 && v[1] == 0 && v[2] == 0)) return "antenne_nulle";
            for (int i = 0; b->pco_lu[c][k] && i < 3; i++)
                if (fabs(v[i] - b->pco_mm[c][k][i]) > 0.011) return "etalonnage";
        }
    }
    /* PRIDE écrit l'édition lue dans la table : celle des horloges (« IGS20_2425 »), ou une plus récente du même repère. */
    if (strcmp(p->table, b->table) != 0
        && (strcmp(p->table, b->table_lue) != 0 || memcmp(b->table_lue, b->table, 6) != 0
            || strcmp(b->table_lue + 6, b->table + 6) < 0)) return "table_antennes";
    if (!p->maree_solide || !p->maree_pole || p->maree_ocean != b->maree) return "marees";
    if (!p->ambiguites || !p->fixees[ST_PRIDE_G]) return "ambiguites";
    if (p->mesures < 4 * b->epoques) return "mesures";
    double x = p->ecef_m[0] - b->approx_m[0], y = p->ecef_m[1] - b->approx_m[1], z = p->ecef_m[2] - b->approx_m[2];
    if (!(x * x + y * y + z * z < 25e6)) return "eloignement"; /* 5 km de la position de l'enregistrement */
    return nullptr;
}

/* ==== Calcul ==================================================================================== */
/* Journal de PRIDE, sans séquences d'écran, borné. */
static void journal(int sortie, const char *travail)
{
    char p[CHEMIN];
    size_t n;
    if ((size_t)snprintf(p, sizeof p, "%s/journal", travail) >= sizeof p) return;
    FILE *de = fopen(p, "rb");
    if (!de) return;
    char *t = malloc(JOURNAL_MAX);
    n = t ? fread(t, 1, JOURNAL_MAX, de) : 0;
    fclose(de);
    (void)unlinkat(sortie, "journal.txt", 0);
    int fd = openat(sortie, "journal.txt", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0640);
    FILE *f = fd < 0 ? nullptr : fdopen(fd, "wb");
    for (size_t i = 0; f && i < n; i++) {
        unsigned char c = (unsigned char)t[i];
        if (c == 27) {
            while (i < n && t[i] != 'm') i++;
        } else if (c == '\n' || (c >= ' ' && c != 127)) {
            putc(c, f);
        }
    }
    if (f) fclose(f);
    else if (fd >= 0) close(fd);
    free(t);
}

static st_pride_err dans_travail(const char *moteur, int entree, const char *travail, st_pride_resultat *r)
{
    static const char *const D[] = {"obs", "produits", "produits/common", "table", "tmp", "calcul", "maison"};
    for (size_t i = 0; i < sizeof D / sizeof *D; i++)
        if (!sous_dossier(travail, D[i])) return ST_PRIDE_PANNE;
    const st_pride_demande *d = &r->demande;
    noms n;
    nommer(d, &n);
    char p[CHEMIN];
    st_pride_err err;
    /* L'antenne d'abord : c'est le refus le plus courant, et il ne demande pas les gros fichiers. */
    if ((err = un_fichier(entree, travail, ST_PRIDE_F_ANTENNES, "antennes", r))) return err;
    if ((err = un_fichier(entree, travail, ST_PRIDE_F_MESURES, "obs/base.rnx", r))) return err;
    const struct {
        st_pride_fichier q;
        const char *dossier, *nom;
    } F[] = {{ST_PRIDE_F_ROTATION, "produits/common", n.rotation},
             {ST_PRIDE_F_BIAIS, "produits/common", n.biais},
             {ST_PRIDE_F_ORBITES, "produits/common", n.orbites},
             {ST_PRIDE_F_EPHEMERIDES, "obs", n.ephemerides},
             {ST_PRIDE_F_HORLOGES, "produits/common", n.horloges}};
    for (size_t i = 0; i < sizeof F / sizeof *F; i++) {
        snprintf(p, sizeof p, "%s/%s", F[i].dossier, F[i].nom);
        if ((err = un_fichier(entree, travail, F[i].q, p, r))) return err;
    }
    size_t taille = 0;
    struct stat st;
    if (fstatat(entree, "maree.blq", &st, AT_SYMLINK_NOFOLLOW) == 0) {
        snprintf(r->fichier, sizeof r->fichier, "maree.blq");
        char *t = lire(entree, "maree.blq", (size_t)TAILLES[ST_PRIDE_F_MAREE], &taille);
        err = t ? st_pride_maree_blq(t, taille, d->maree, &r->bilan) : ST_PRIDE_PRODUIT;
        free(t);
        if (err) return err;
        r->fichier[0] = '\0';
    } else {
        snprintf(p, sizeof p, "%.200s/table/oceanload", moteur);
        FILE *f = fopen(p, "rb");
        if (!f) return ST_PRIDE_MOTEUR_INCOMPLET;
        st_pride_maree_table(f, &r->bilan);
        fclose(f);
    }
    if ((err = tables(moteur, travail, d, &r->bilan)) || (err = reglages(moteur, travail, &n))) return err;
    /* La table d'antennes prend le nom que les horloges annoncent : PRIDE la cherche sous ce nom. */
    char de[CHEMIN], vers[CHEMIN], edition[21];
    size_t k = 0;
    for (; r->bilan.table[k]; k++) edition[k] = r->bilan.table[k] == 'I' ? 'i' : r->bilan.table[k] == 'G' ? 'g' : r->bilan.table[k] == 'S' ? 's' : r->bilan.table[k];
    edition[k] = '\0';
    if ((size_t)snprintf(de, sizeof de, "%s/antennes", travail) >= sizeof de ||
        (size_t)snprintf(vers, sizeof vers, "%s/table/%s.atx", travail, edition) >= sizeof vers || rename(de, vers) != 0)
        return ST_PRIDE_PANNE;

    char pdp3[CHEMIN], config[CHEMIN], rinex[CHEMIN], calcul[CHEMIN], jrn[CHEMIN], e_path[2 * CHEMIN], e_home[CHEMIN], e_tmp[CHEMIN];
    snprintf(pdp3, sizeof pdp3, "%.200s/bin/pdp3", moteur);
    snprintf(config, sizeof config, "%.200s/reglages", travail);
    snprintf(rinex, sizeof rinex, "%.200s/obs/base.rnx", travail);
    snprintf(calcul, sizeof calcul, "%.200s/calcul", travail);
    snprintf(jrn, sizeof jrn, "%.200s/journal", travail);
    snprintf(e_path, sizeof e_path, "PATH=%.200s/outils:%.200s/bin:/usr/bin:/bin", moteur, moteur);
    snprintf(e_home, sizeof e_home, "HOME=%.200s/maison", travail);
    snprintf(e_tmp, sizeof e_tmp, "TMPDIR=%.200s/tmp", travail);
    char a_cfg[] = "-cfg", a_m[] = "-m", a_s[] = "S", a_sys[] = "-sys", a_ge[] = "GE", a_g[] = "G", a_n[] = "-n", a_base[] = "base",
         a_toff[] = "-toff", a_o[] = "O", e_lc[] = "LC_ALL=C.UTF-8", e_tz[] = "TZ=UTC";
    char *argv[14] = {pdp3, a_cfg, config, a_m, a_s, a_sys, r->bilan.galileo ? a_ge : a_g, a_n, a_base};
    size_t na = 9;
    if (!r->bilan.maree) {
        argv[na++] = a_toff;
        argv[na++] = a_o;
    }
    argv[na++] = rinex;
    char *envp[] = {e_path, e_home, e_tmp, e_lc, e_tz, nullptr};
    const st_pride_lancement l = {.dossier = calcul, .argv = argv, .envp = envp, .journal = jrn, .arret_fd = entree,
                                  .duree_s = DUREE_S, .memoire = MEMOIRE_MAX, .adresses = ADRESSES_MAX,
                                  .fichier = FICHIER_MAX, .disque_min = DISQUE_MIN};
    if ((err = st_pride_lancer(&l))) return err;

    int t = open(travail, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (t < 0) return ST_PRIDE_PANNE;
    char *texte = lire(t, n.resultat, ST_PRIDE_POS_MAX, &taille);
    close(t);
    if (!texte) return ST_PRIDE_ECHEC;
    bool lu = st_pride_pos_lire(texte, taille, &r->pos);
    free(texte);
    r->controle = lu ? st_pride_verifier(&r->pos, d, &r->bilan) : "lecture";
    return r->controle ? ST_PRIDE_REFUS : ST_PRIDE_OK;
}

/* Restes d'un calcul coupé net : personne d'autre ne calcule ici, le verrou est tenu. */
static void restes(const char *sortie)
{
    char p[CHEMIN];
    if ((size_t)snprintf(p, sizeof p, "%s/travail", sortie) < sizeof p) effacer(p);
}

static bool reponse(int sortie, const st_pride_resultat *r)
{
    sj *o = st_pride_resultat_json(r);
    ge_ds t = {0};
    if (!o) return false;
    sj_write_pretty(&t, o);
    sj_free(o);
    ge_ds_ch(&t, '\n');
    (void)unlinkat(sortie, "resultat.tmp", 0);
    int fd = t.oom ? -1 : openat(sortie, "resultat.tmp", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0640);
    bool ok = fd >= 0 && write(fd, t.s, t.len) == (ssize_t)t.len && fsync(fd) == 0;
    if (fd >= 0 && close(fd) != 0) ok = false;
    ge_ds_free(&t);
    if (ok && renameat(sortie, "resultat.tmp", sortie, "resultat.json") == 0) return true;
    (void)unlinkat(sortie, "resultat.tmp", 0);
    return false;
}

void st_pride_calculer(const char *moteur, const char *entree, const char *sortie, st_pride_resultat *r)
{
    *r = (st_pride_resultat){0};
    int s = open(sortie, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), e = -1;
    if (s < 0) {
        r->err = ST_PRIDE_PANNE;
        return;
    }
    if (flock(s, LOCK_EX | LOCK_NB) != 0) {
        r->err = ST_PRIDE_OCCUPE; /* sans toucher à la réponse de l'autre calcul */
        close(s);
        return;
    }
    /* Après le verrou seulement : même en cas d’arrêt brutal ou de manque de place,
     * le lecteur ne doit pas prendre l’ancienne réponse pour le nouveau calcul. */
    if (unlinkat(s, "resultat.json", 0) != 0 && errno != ENOENT) {
        r->err = ST_PRIDE_PANNE;
        close(s);
        return;
    }
    char reel_m[PATH_MAX], reel_s[PATH_MAX], travail[CHEMIN] = "";
    struct statvfs v;
    uint64_t libre;
    size_t n = 0;
    char *t = nullptr;
    e = open(entree, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (e >= 0) t = lire(e, "demande.json", 4096, &n);
    if (!t || !st_pride_demande_lire(t, n, &r->demande)) r->err = ST_PRIDE_DEMANDE;
    else if (!st_pride_compte_separe(geteuid(), REGLAGES)) r->err = ST_PRIDE_ISOLEMENT;
    else if ((r->err = moteur_la(moteur)) != ST_PRIDE_OK) {}
    else if (!realpath(moteur, reel_m) || !realpath(sortie, reel_s) || !chemin_simple(reel_m) || !chemin_simple(reel_s)) r->err = ST_PRIDE_PANNE;
    else if (!memoire_libre(&libre) || libre < MEMOIRE_LIBRE) r->err = ST_PRIDE_MEMOIRE;
    else {
        restes(reel_s);
        if (fstatvfs(s, &v) != 0 || (uint64_t)v.f_bavail * v.f_frsize < DISQUE_LIBRE) r->err = ST_PRIDE_DISQUE;
        else if ((size_t)snprintf(travail, sizeof travail, "%s/travail", reel_s) >= sizeof travail || mkdir(travail, 0700) != 0)
            r->err = ST_PRIDE_PANNE;
        else {
            r->err = dans_travail(reel_m, e, travail, r);
            journal(s, travail);
            effacer(travail);
        }
    }
    free(t);
    if (e >= 0) close(e);
    if (!reponse(s, r) && !r->err) r->err = ST_PRIDE_PANNE;
    close(s);
}

static sj *triplet(const double v[3])
{
    sj *a = sj_arr();
    for (int i = 0; a && i < 3; i++)
        if (!sj_push(a, sj_f64(v[i]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

sj *st_pride_resultat_json(const st_pride_resultat *r)
{
    const st_pride_demande *d = &r->demande;
    char jour[32];
    snprintf(jour, sizeof jour, "%04d-%02u-%02u", d->annee, d->mois, d->jour);
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "version", sj_u64(1)) && sj_set(o, "id", sj_str(d->id)) &&
              sj_set(o, "code", sj_str(st_pride_code(r->err)));
    if (ok && r->fichier[0]) ok = sj_set(o, "fichier", sj_str(r->fichier));
    if (ok && r->controle) ok = sj_set(o, "controle", sj_str(r->controle));
    if (ok && !r->err) {
        /* Aucune coordonnée hors d'un résultat accepté. L'écart-type de PRIDE n'est pas donné : il est trop flatteur. */
        ok = sj_set(o, "jour", sj_str(jour)) && sj_set(o, "final", sj_bool(d->final)) &&
             sj_set(o, "antenne", sj_str(r->bilan.antenne)) && sj_set(o, "sans_radome", sj_bool(r->bilan.sans_radome)) &&
             sj_set(o, "hauteur_m", sj_f64(d->hauteur_m)) && sj_set(o, "ecef_m", triplet(r->pos.ecef_m)) &&
             sj_set(o, "point", sj_str("repere_sol")) && sj_set(o, "repere", sj_str("ITRF2020")) &&
             sj_set(o, "debut_mjd", sj_f64(r->pos.debut_mjd)) && sj_set(o, "fin_mjd", sj_f64(r->pos.fin_mjd)) &&
             sj_set(o, "gps_seul", sj_bool(!r->bilan.galileo || !r->pos.fixees[ST_PRIDE_E])) &&
             sj_set(o, "sans_maree", sj_bool(!r->bilan.maree)) && sj_set(o, "table_antennes", sj_str(r->pos.table)) &&
             sj_set(o, "epoques", sj_u64(r->bilan.epoques)) && sj_set(o, "mesures", sj_u64(r->pos.mesures)) &&
             sj_set(o, "ambiguites_gps", sj_u64(r->pos.fixees[ST_PRIDE_G])) &&
             sj_set(o, "ambiguites_galileo", sj_u64(r->pos.fixees[ST_PRIDE_E]));
    }
    if (ok) return o;
    sj_free(o);
    return nullptr;
}
