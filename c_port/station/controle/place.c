/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Place gardée libre pour les enregistrements : le disque est simulé (contenu réel des dossiers rapporté à
 * une capacité donnée), dans un dossier temporaire. */
#define _GNU_SOURCE
#include "station/st_place.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "station/st_rinex.h"
#include "station/st_serde.h"

static int errors;
#define CHECK(c)                                                  \
    do {                                                          \
        if (!(c)) {                                               \
            fprintf(stderr, "place : %s, ligne %d\n", #c, __LINE__); \
            errors++;                                             \
        }                                                         \
    } while (0)

#define JOUR_MS 86400000LL
/* 27 décembre 2026, 12 h UTC */
#define MIDI 1798372800000LL

/* Un « disque » par premier caractère du dossier (« a… », « b… ») : `autres` octets pris hors des
 * enregistrements. */
typedef struct {
    uint64_t taille, autres[2];
    uint64_t identite;
    uint64_t fichiers_libres; /* sur 100000 ; 0 : sans limite */
    bool absent, manquant, externe; /* externe : un autre disque que celui du système */
    unsigned retenu;    /* % des octets effacés dont la place ne revient pas */
    bool mange;         /* un autre programme prend aussitôt la place rendue */
    uint64_t vu_max[2], vu[2];
    st_place *occupe;   /* la sortie « nord » 0 commence à travailler sur `occupe_jour` pendant le passage */
    const char *occupe_jour;
    st_place *change; /* choix changé en « pause » pendant le passage */
} disques;

static uint64_t contenu(const char *dir)
{
    uint64_t t = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strcmp(e->d_name, ST_PLACE_MARQUE)) continue;
        char p[1024];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (lstat(p, &st)) continue;
        t += S_ISDIR(st.st_mode) ? contenu(p) : (uint64_t)st.st_size;
    }
    if (d) closedir(d);
    return t;
}

static bool la(const char *dir, const char *jour);

static bool mesurer(void *arg, const char *dir, st_place_mesure *m)
{
    disques *d = arg;
    const char *n = strrchr(dir, '/') + 1;
    int k = n[0] == 'b';
    if (d->absent) return false;
    if (d->occupe && la(dir, d->occupe_jour) && !la(dir, "20261201")) {
        char j[2][9] = {"", ""};
        memcpy(j[0], d->occupe_jour, 9);
        st_place_occupe(d->occupe, "nord", 0, (const char(*)[9])j, false);
    }
    if (d->change) st_place_vouloir(d->change, &(st_place_reglage){.choix = ST_PLACE_PAUSER, .seuil = 95});
    uint64_t pris = 0;
    char racine[512];
    snprintf(racine, sizeof racine, "%.*s", (int)(n - dir), dir);
    DIR *r = opendir(racine);
    if (!r) return false;
    for (struct dirent *e; (e = readdir(r));) {
        char p[1024];
        if (e->d_name[0] != (k ? 'b' : 'a')) continue;
        snprintf(p, sizeof p, "%s%s", racine, e->d_name);
        pris += contenu(p);
    }
    closedir(r);
    if (pris > d->vu_max[k]) d->vu_max[k] = pris;
    if (d->mange && pris < d->vu[k]) d->autres[k] += d->vu[k] - pris;
    d->vu[k] = pris;
    pris += (d->vu_max[k] - pris) * d->retenu / 100 + d->autres[k];
    *m = (st_place_mesure){(uint64_t)k + 1, (double)pris * 100.0 / (double)d->taille, pris < d->taille ? d->taille - pris : 0,
                           d->taille, d->identite + (uint64_t)k, d->fichiers_libres ? 100000 : 0,
                           d->fichiers_libres, d->manquant, !d->externe};
    return true;
}

static void ecrire(const char *dir, const char *jour, const char *nom, size_t n)
{
    char p[256];
    (void)mkdir(dir, 0755);
    snprintf(p, sizeof p, "%s/%s", dir, jour);
    (void)mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/%s/%s", dir, jour, nom);
    FILE *f = fopen(p, "w");
    if (!f) abort();
    for (size_t k = 0; k < n; k++) fputc('x', f);
    fclose(f);
}

/* Fichier RINEX publié ce jour par l'enregistrement de la chaîne « nord ». */
static void publier(const char *dir, const char *jour, size_t n)
{
    struct tm tm = {.tm_year = atoi(jour) / 10000 - 1900, .tm_mon = atoi(jour) / 100 % 100 - 1, .tm_mday = atoi(jour) % 100};
    char nom[128];
    ge_ds obs = {0}, nav = {0};
    st_rinex_file_names("NORD00FRA", (int64_t)timegm(&tm), ST_RINEX_DAILY, 30, &obs, &nav);
    snprintf(nom, sizeof nom, "%s.gz", obs.s ? obs.s : "");
    ge_ds_free(&obs);
    ge_ds_free(&nav);
    ecrire(dir, jour, nom, n);
}

/* Efface un fichier, ou un dossier et son contenu ; sans effet s'il n'existe pas. */
static void vider(const char *chemin)
{
    DIR *r = opendir(chemin);
    for (struct dirent *e; r && (e = readdir(r));) {
        char p[1024];
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", chemin, e->d_name);
        vider(p);
    }
    if (r) closedir(r);
    (void)remove(chemin);
}

static bool la(const char *dir, const char *jour)
{
    char p[256];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", dir, jour);
    return stat(p, &st) == 0;
}

/* Choix « effacer les jours les plus anciens », fait il y a longtemps. */
static st_place_jour *effacer(st_place *p, int64_t now, int64_t mono, uint32_t seuil, bool sure, size_t *n)
{
    return st_place_passe(p, now, mono, &(st_place_reglage){.choix = ST_PLACE_EFFACER, .seuil = seuil}, sure, n);
}

static size_t passe(st_place *p, int64_t now, int64_t mono, uint32_t seuil, bool sure)
{
    size_t n;
    st_place_jour *v = effacer(p, now, mono, seuil, sure, &n);
    st_place_jours_free(v, n);
    return n;
}

static st_output sortie(st_output_kind k, const char *dir)
{
    st_output o = {.kind = k, .enabled = true, .period = ST_RINEX_DAILY, .interval_s = 30, .gzip = true};
    o.dir = (char *)(uintptr_t)dir;
    return o;
}

/* Choix « mettre les enregistrements en pause ». */
static size_t pauser(st_place *p, int64_t now, int64_t mono)
{
    size_t n;
    st_place_jour *v = st_place_passe(p, now, mono, &(st_place_reglage){.choix = ST_PLACE_PAUSER, .seuil = 95}, true, &n);
    st_place_jours_free(v, n);
    return n;
}

/* Dossiers a1 (20 jours, du 1er au 20 décembre, 5 octets) et a2 (dépôt : le 1er jamais envoyé, le 2 envoyé). */
static void choix(st_config *cfg, const char *ici)
{
    static const int64_t H = ST_PLACE_DELAI_MS / 24;
    disques d = {.taille = 10000, .autres = {9482, 0}}; /* 95,7 % */
    st_place_opts o = {.mesurer = mesurer, .arg = &d, .reserve = 500}; /* pause à 95 % */
    st_place_etat e;
    bool grave;
    char jour[9];
    vider("a1");
    vider("a2");
    for (unsigned k = 1; k <= 20; k++) {
        snprintf(jour, sizeof jour, "202612%02u", k % 100u);
        ecrire("a1", jour, "00.rtcm3", 4);
    }
    ecrire("a2", "20261201", ".spool-1796083200.rtcm", 4);
    publier("a2", "20261202", 4);
    CHECK(ST_PLACE_REGLAGE_ORIGINE.choix == ST_PLACE_CHOIX_ORIGINE && ST_PLACE_REGLAGE_ORIGINE.seuil == 95);
    st_place *p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    /* « Pause » : rien n'est jamais effacé, aussi longtemps que dure l'avertissement, et ce que « effacer » ferait
     * perdre est compté. */
    size_t n = 0;
    for (int h = 0; h < 72; h++) n += pauser(p, MIDI, h * H);
    st_place_lire(p, &e);
    CHECK(n == 0 && la("a1", "20261201") && la("a2", "20261201") && la("a2", "20261202") && !la("a1", ST_PLACE_MARQUE));
    CHECK(e.niveau == ST_PLACE_EN_PAUSE && e.choix == ST_PLACE_PAUSER);
    char *t = st_place_alerte(&e, &grave);
    CHECK(t && grave && strstr(t, "la diffusion continue") && strstr(t, "aucun jour n'est effacé"));
    free(t);
    CHECK(!e.prevu.jours && e.libre == 430 && e.reserve == 500); /* tous les jours n'y suffiraient pas */
    /* Réserve plus petite : pas encore de pause, et ce que « effacer » ferait perdre. */
    st_place_free(p);
    o.reserve = 200;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    st_place_lire(p, &e);
    CHECK(!n && !st_place_pause(p, "nord", 0));
    CHECK(e.prevu.jours == 17 && e.prevu.octets == 72 && !e.prevu.attente && !strcmp(e.prevu.premier, "20261201") &&
          !strcmp(e.prevu.dernier, "20261217"));
    /* Reprise seule quand la place revient, sans alterner. */
    st_place_free(p);
    o.reserve = 500;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    d.autres[0] = 9330;
    n = pauser(p, MIDI, 72 * H);
    CHECK(st_place_pause(p, "nord", 0) && !n);
    d.autres[0] = 9000;
    n = pauser(p, MIDI, 73 * H);
    st_place_lire(p, &e);
    t = st_place_alerte(&e, &grave);
    CHECK(!st_place_pause(p, "nord", 0) && !n && e.niveau == ST_PLACE_PROCHE && t && !grave && strstr(t, "se mettront en pause") &&
          !e.prevu.jours);
    free(t);
    st_place_free(p);
    o.reserve = 200;

    /* « Effacer » choisi : l'avertissement part de ce choix, puis les jours jamais envoyés partent en dernier. */
    d.autres[0] = 9482;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0) + pauser(p, MIDI, 30 * H);
    size_t nv;
    st_place_reglage r = {.choix = ST_PLACE_EFFACER, .seuil = 95, .tour = 1};
    st_place_jour *v = st_place_passe(p, MIDI, 31 * H, &r, true, &nv);
    CHECK(!n && !nv && !st_place_pause(p, "nord", 0));
    st_place_jours_free(v, nv);
    v = st_place_passe(p, MIDI, 54 * H, &r, true, &nv);
    st_place_lire(p, &e);
    CHECK(!nv && e.niveau == ST_PLACE_PROCHE && e.prevu.jours == 17);
    st_place_jours_free(v, nv);
    /* Choix refait entre deux passages : 24 heures de nouveau. */
    r.tour = 2;
    v = st_place_passe(p, MIDI, 54 * H + 1, &r, true, &nv);
    st_place_jours_free(v, nv);
    CHECK(!nv && !la("a1", ST_PLACE_MARQUE));
    v = st_place_passe(p, MIDI, 78 * H, &r, true, &nv);
    st_place_jours_free(v, nv);
    CHECK(!nv && la("a1", "20261201"));
    d.autres[0] = 9486; /* tous les jours, sauf un */
    v = st_place_passe(p, MIDI, 78 * H + 1, &r, true, &nv);
    CHECK(nv == 19 && v && !strcmp(v[0].day, "20261201") && v[0].index == 0 && !strcmp(v[1].day, "20261202"));
    CHECK(!la("a1", "20261218") && la("a2", "20261201"));
    st_place_jours_free(v, nv);
    ecrire("a1", "20261226", "00.rtcm3", 4);
    ecrire("a1", "20261227", "00.rtcm3", 4);
    d.autres[0] = 9489;
    v = st_place_passe(p, MIDI, 78 * H + 2, &r, true, &nv);
    CHECK(nv == 3 && v && !strcmp(v[1].day, "20261220") && !v[1].attente && !strcmp(v[2].day, "20261201") && v[2].attente);
    CHECK(la("a1", "20261226") && la("a1", "20261227"));
    st_place_jours_free(v, nv);
    st_place_free(p);
    /* Une date de deux enregistrements compte pour un jour, envoyée d'un côté et pas de l'autre comprise. */
    ecrire("a1", "20261201", "00.rtcm3", 40);
    ecrire("a2", "20261201", ".spool-1796083200.rtcm", 40);
    d.autres[0] = 9480;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    st_place_lire(p, &e);
    CHECK(!n && e.prevu.jours == 1 && e.prevu.attente == 1 && e.prevu.octets == 80 && !strcmp(e.prevu.premier, "20261201"));
    st_place_free(p);
    st_place_jour dates[] = {{.day = "20261201"}, {.day = "20261202"}, {.day = "20261201"}};
    CHECK(st_place_dates(dates, 3) == 2 && !st_place_dates(nullptr, 0));
    vider("a1/20261201");
    vider("a2/20261201");
    d.autres[0] = 9489;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    v = st_place_passe(p, MIDI, 0, &r, true, &nv);
    st_place_jours_free(v, nv);
    v = st_place_passe(p, MIDI, 2 * H, &r, true, &nv);
    CHECK(!nv);
    st_place_jours_free(v, nv);
    st_place_free(p);
    /* Retour à « pause » : plus rien n'est effacé, l'avertissement est oublié. */
    ecrire("a1", "20261205", "00.rtcm3", 4);
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    CHECK(la("a1", ST_PLACE_MARQUE));
    n = pauser(p, MIDI, 0);
    CHECK(!n && la("a1", "20261205") && !la("a1", ST_PLACE_MARQUE));
    st_place_free(p);
}

/* Enregistrement arrêté par quelqu'un, puis repris : ses jours restent tous, il n'est pas « en pause ». */
static void arret(st_config *cfg, const char *ici)
{
    static const int64_t H = ST_PLACE_DELAI_MS / 24;
    disques d = {.taille = 1000, .autres = {915, 0}};
    st_place_opts o = {.mesurer = mesurer, .arg = &d, .reserve = 20};
    st_place_etat e;
    vider("a1");
    vider("a2");
    ecrire("a1", "20261201", "00.rtcm3", 20);
    publier("a2", "20261203", 20);
    publier("a2", "20261204", 20);
    st_place *p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    size_t n = passe(p, MIDI, 0, 95, true);
    st_place_arret(p, "nord", 0, true);
    n += passe(p, MIDI, 23 * H, 95, true);
    CHECK(!n && la("a1", "20261201"));
    n = passe(p, MIDI, 24 * H, 95, true);
    CHECK(n == 2 && la("a1", "20261201") && !la("a2", "20261203") && !la("a2", "20261204"));
    /* Tout est arrêté : ni effacement, ni avertissement, ni pause, même disque plein. */
    st_place_arret(p, "nord", 1, true);
    st_place_arret(p, "sud", 0, true);
    publier("a2", "20261205", 20);
    d.autres[0] = 960;
    n = passe(p, MIDI, 25 * H, 95, true) + passe(p, MIDI, 60 * H, 95, true);
    st_place_lire(p, &e);
    CHECK(!n && !e.connu && la("a1", "20261201") && la("a2", "20261205") && !st_place_pause(p, "nord", 0));
    n = pauser(p, MIDI, 61 * H);
    CHECK(!n && !st_place_pause(p, "nord", 1));
    /* Reprise : le temps de l'arrêt ne compte pas dans l'avertissement. */
    d.autres[0] = 900;
    st_place_arret(p, "nord", 0, false);
    n = passe(p, MIDI, 62 * H, 95, true) + passe(p, MIDI, 85 * H, 95, true);
    CHECK(!n && la("a1", "20261201"));
    d.autres[0] = 915;
    n = passe(p, MIDI, 86 * H + 1, 95, true);
    CHECK(n == 1 && !la("a1", "20261201") && la("a2", "20261205"));
    st_place_free(p);
    /* Arrêté dans la configuration, dès le démarrage. */
    cfg->pipelines[0].outputs[1].enabled = false;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, 30 * H, 95, true);
    CHECK(!n && la("a2", "20261205"));
    cfg->pipelines[0].outputs[1].enabled = true;
    st_place_free(p);
}

/* Station neuve sur le disque de `d`, avertie depuis 24 heures ; jours effacés. */
static size_t averti(const st_config *cfg, const char *ici, disques *d, st_place_etat *e)
{
    st_place *p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = d, .reserve = 20});
    if (!p) abort();
    size_t n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, ST_PLACE_DELAI_MS, 95, true);
    st_place_lire(p, e);
    st_place_free(p);
    return n;
}

/* Seul ce que la Station a écrit s'efface : un jour qui porte autre chose reste entier, et ne compte pas. */
static void autres_fichiers(const st_config *cfg, const char *ici)
{
    /* Tout ce qu'elle écrit dans un jour. */
    static const char *const SIENS[] = {
        "00.rtcm3", "23.rtcm3", "07-2.rtcm3", "07-999.rtcm3", "heure-inconnue-0.rtcm3",
        "heure-inconnue-0a1b2c3d-1111-4222-8333-0123456789ab.rtcm3", ".station-0a1b2c3d-1111-4222-8333-0123456789ab.tmp",
        ".spool-1796083200.rtcm", ".spool-1796083200.meta", ".spool-1796086800-2.rtcm", ".spool-1796086800-2.meta",
        "NORD00FRA_R_20263350000_01D_30S_MO.rnx", "NORD00FRA_R_20263350000_01D_30S_MO.crx.gz",
        "NORD00FRA_R_20263350000_01D-2_01S_MO.crx", "NORD00FRA_R_20263350000_01D_MN.rnx.gz",
        "NORD00FRA_R_20263351300_01H_00U_MO.rnx.gz", "NORD00FRA_R_20263351300_01H-3_MN.rnx"};
    /* Le reste. */
    static const char *const AUTRES[] = {
        "notes.txt", "photo.jpg", "24.rtcm3", "7.rtcm3", "00.rtcm3.bak", "00-1.rtcm3", "00-02.rtcm3", "00-1000.rtcm3", "00-.rtcm3",
        "copie-00.rtcm3", "00.RTCM3", "x.rnx.gz", ".cache", "heure-inconnue-.rtcm3", "heure-inconnue-mardi.rtcm3", ".station-a.tmp",
        ".station-0a1b2c3d-1111-4222-8333-0123456789ax.tmp", ".spool-1796083201.rtcm", ".spool-1796169600.rtcm", ".spool-1796083200",
        ".spool-1796083200.txt", ".spool-1796083200-1.rtcm", ".spool-01796083200.rtcm",
        "BRST00FRA_R_20263350000_01D_30S_MO.crx.gz" /* autre station */, "NORD00FRA_R_20263360000_01D_30S_MO.rnx" /* autre jour */,
        "NORD00FRA_R_20263350100_01D_30S_MO.rnx", "NORD00FRA_R_20263352400_01H_30S_MO.rnx", "NORD00FRA_R_20263350030_01H_30S_MO.rnx",
        "NORD00FRA_R_20263350000_01D_30S_MO.rnx.gz.old", "NORD00FRA_R_20263350000_01D_30S_MO.csv", "NORD00FRA_R_20263350000_01D_30S_MN.rnx",
        "NORD00FRA_R_20263350000_01D_3 S_MO.rnx", "NORD00FRA_S_20263350000_01D_30S_MO.rnx", "NORD00FRA_R_20263350000_01D.rnx"};
    disques d = {.taille = 1000, .autres = {915, 0}};
    st_place_etat e;
    char p[256];
    struct stat st;
    for (size_t k = 0; k < sizeof SIENS / sizeof *SIENS + sizeof AUTRES / sizeof *AUTRES; k++) {
        bool sien = k < sizeof SIENS / sizeof *SIENS;
        const char *nom = sien ? SIENS[k] : AUTRES[k - sizeof SIENS / sizeof *SIENS];
        vider("a1");
        vider("a2");
        ecrire("a2", "20261201", "00.rtcm3", 20);
        ecrire("a2", "20261201", nom, 20);
        d.autres[0] = 945;
        size_t n = averti(cfg, ici, &d, &e);
        snprintf(p, sizeof p, "a2/20261201/%s", nom);
        bool la_encore = lstat(p, &st) == 0 && la("a2", "20261201/00.rtcm3");
        if (sien ? n != 1 || la("a2", "20261201") : n != 0 || !la_encore || e.prevu.jours) {
            fprintf(stderr, "place : « %s » %s\n", nom, sien ? "gardé" : "effacé");
            errors++;
        }
    }
    /* Dossiers au nom de 8 chiffres qui ne sont pas une date, jour avec un sous-dossier, un lien ou rien. */
    vider("a1");
    vider("a2");
    ecrire("a1", "12345678", "00.rtcm3", 20);
    (void)mkdir("a1/12345678/photos", 0755);
    ecrire("a1/12345678", "photos", "b", 20);
    ecrire("a1", "20261301", "00.rtcm3", 20);
    ecrire("a1", "20261001", "00.rtcm3", 20);
    ecrire("a1/20261001", "perso", "d", 20);
    ecrire("a1", "20261002", "00.rtcm3", 20);
    CHECK(symlink("../12345678", "a1/20261002/01.rtcm3") == 0);
    ecrire("a1", "20261003", "notes.txt", 20);
    CHECK(symlink("20261003", "a1/20261004") == 0 && mkdir("a1/20261005", 0755) == 0);
    ecrire("a1", "20261202", "00.rtcm3", 20);
    d.autres[0] = 780; /* 96 % */
    size_t n = averti(cfg, ici, &d, &e);
    CHECK(la("a1", "12345678/00.rtcm3") && la("a1", "12345678/photos/b") && la("a1", "20261301/00.rtcm3"));
    CHECK(la("a1", "20261001/perso/d") && la("a1", "20261001/00.rtcm3") && la("a1", "20261002/00.rtcm3"));
    CHECK(lstat("a1/20261002/01.rtcm3", &st) == 0 && la("a1", "20261003/notes.txt") && lstat("a1/20261004", &st) == 0 &&
          la("a1", "20261005"));
    CHECK(n == 1 && !la("a1", "20261202") && e.etrangers == 3);
    vider("a1");
    vider("a2");
}

/* L'avertissement de 24 heures vaut pour un choix, un seuil et un disque : au moindre changement, 24 heures nouvelles. */
typedef struct {
    st_place *p;
    disques d;
    const st_config *cfg;
    const char *ici;
} essai;

static void relancer(essai *x)
{
    st_place_free(x->p);
    x->p = st_place_new(x->cfg, x->ici, &(st_place_opts){.mesurer = mesurer, .arg = &x->d, .reserve = 20});
    if (!x->p) abort();
}

static size_t tour(essai *x, int64_t now, int64_t mono, st_place_reglage r)
{
    size_t n;
    st_place_jour *v = st_place_passe(x->p, now, mono, &r, true, &n);
    st_place_jours_free(v, n);
    return n;
}

/* Jours a1 du 1er et du 2 décembre, averti 24 heures à 92 %, puis disque à 95,5 %. Station encore en marche. */
static const st_place_reglage CHOIX = {.choix = ST_PLACE_EFFACER, .seuil = 95, .choisi = 1700000000000};
static void annonce(essai *x, const st_config *cfg, const char *ici)
{
    *x = (essai){.d = {.taille = 1000, .autres = {880, 0}, .identite = 77}, .cfg = cfg, .ici = ici};
    vider("a1");
    vider("a2");
    ecrire("a1", "20261201", "00.rtcm3", 20);
    ecrire("a1", "20261202", "00.rtcm3", 20);
    relancer(x);
    size_t n = tour(x, MIDI, 0, CHOIX) + tour(x, MIDI + JOUR_MS, JOUR_MS, CHOIX);
    CHECK(!n && la("a1", ST_PLACE_MARQUE));
    x->d.autres[0] = 915;
}

static const int64_t H24 = ST_PLACE_DELAI_MS, LA = MIDI + JOUR_MS;

/* Rien maintenant ni avant 24 heures ; ensuite le plus ancien jour seulement. `mono` : de ce passage. */
static void attend(essai *x, const char *quoi, int64_t now, int64_t mono, st_place_reglage r)
{
    size_t a = tour(x, now, mono, r), b = tour(x, now + 1000, mono + 1000, r) + tour(x, now + H24 - 1000, mono + H24 - 1000, r);
    bool tous = la("a1", "20261201") && la("a1", "20261202");
    size_t c = tour(x, now + H24, mono + H24, r);
    if (a || b || !tous || c != 1 || la("a1", "20261201") || !la("a1", "20261202")) {
        fprintf(stderr, "place : %s : %zu effacé(s) tout de suite, %zu avant 24 heures, %zu après\n", quoi, a, b, c);
        errors++;
    }
    st_place_free(x->p);
    x->p = nullptr;
}

static void marquer(const char *mode, const char *texte)
{
    FILE *f = fopen("a1/" ST_PLACE_MARQUE, mode);
    if (!f) abort();
    fputs(texte, f);
    fclose(f);
}

static void nouveau_delai(const st_config *cfg, const char *ici)
{
    essai x;
    annonce(&x, cfg, ici);
    size_t n = tour(&x, LA, H24, CHOIX);
    CHECK(n == 1); /* averti : effacé */
    st_place_free(x.p);
    /* Redémarrage sans rien changer : le délai déjà passé compte. */
    annonce(&x, cfg, ici);
    relancer(&x);
    n = tour(&x, LA, 5, CHOIX);
    CHECK(n == 1);
    st_place_free(x.p);
    /* Seuil changé, dans un sens ou dans l'autre, puis redémarrage avant le passage suivant. */
    st_place_reglage r = CHOIX;
    r.seuil = 94;
    annonce(&x, cfg, ici);
    relancer(&x);
    attend(&x, "seuil baissé puis redémarrage", LA, 5, r);
    r.seuil = 90;
    annonce(&x, cfg, ici);
    vider("a1/" ST_PLACE_MARQUE);
    x.d.autres[0] = 830; /* 87 %, averti à 85 */
    relancer(&x);
    n = tour(&x, MIDI, 0, r) + tour(&x, LA, H24, r);
    CHECK(!n && la("a1", ST_PLACE_MARQUE));
    x.d.autres[0] = 915;
    relancer(&x);
    attend(&x, "seuil monté puis redémarrage", LA, 5, CHOIX);
    /* Même choix et même seuil, mais choisis de nouveau : fichier de réglages repris, ou aller et retour. */
    r = CHOIX;
    r.choisi++;
    annonce(&x, cfg, ici);
    relancer(&x);
    attend(&x, "réglages repris d'un fichier", LA, 5, r);
    annonce(&x, cfg, ici);
    attend(&x, "choix refait en marche", LA, H24 + 5, r);
    /* Disque absent, puis rebranché avec sa marque. */
    annonce(&x, cfg, ici);
    x.d.absent = true;
    n = tour(&x, LA, H24 + 10, CHOIX);
    x.d.absent = false;
    attend(&x, "disque débranché puis rebranché", LA, H24 + 20, CHOIX);
    CHECK(!n);
    annonce(&x, cfg, ici);
    relancer(&x);
    x.d.absent = true;
    n = tour(&x, LA, 5, CHOIX);
    x.d.absent = false;
    attend(&x, "disque branché après le démarrage", LA, 20, CHOIX);
    CHECK(!n);
    /* Le même, débranché pendant que son enregistrement était arrêté. */
    annonce(&x, cfg, ici);
    st_place_arret(x.p, "nord", 0, true);
    st_place_arret(x.p, "nord", 1, true);
    st_place_arret(x.p, "sud", 0, true);
    x.d.absent = true;
    n = tour(&x, LA, H24 + 10, CHOIX);
    x.d.absent = false;
    n += tour(&x, LA, H24 + 20, CHOIX);
    st_place_arret(x.p, "nord", 0, false);
    attend(&x, "disque débranché pendant l'arrêt de l'enregistrement", LA, H24 + 30, CHOIX);
    CHECK(!n);
    /* Autre disque à la même place, en marche ou pendant un arrêt, même avec une copie de la marque. */
    annonce(&x, cfg, ici);
    x.d.identite = 88;
    attend(&x, "disque remplacé en marche", LA, H24 + 10, CHOIX);
    annonce(&x, cfg, ici);
    relancer(&x);
    x.d.identite = 88;
    attend(&x, "disque remplacé puis redémarrage", LA, 5, CHOIX);
    /* Dossier recopié sur le même disque. */
    annonce(&x, cfg, ici);
    relancer(&x);
    CHECK(rename("a1", "c9") == 0);
    ecrire("a1", "20261201", "00.rtcm3", 20);
    ecrire("a1", "20261202", "00.rtcm3", 20);
    CHECK(rename("c9/" ST_PLACE_MARQUE, "a1/" ST_PLACE_MARQUE) == 0);
    vider("c9");
    attend(&x, "marque venue d'un autre dossier", LA, 5, CHOIX);
    /* Marque d'avant ces données, abîmée, d'une autre forme, ou qui est un lien. */
    static const char *const MAUVAISES[] = {"........................", "", "2", "\n", "2 effacer 95\n........................",
                                            "2 effacer 95 1700000000000 4d 0\n........................", "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"};
    for (size_t k = 0; k < sizeof MAUVAISES / sizeof *MAUVAISES; k++) {
        annonce(&x, cfg, ici);
        relancer(&x);
        marquer("w", MAUVAISES[k]);
        attend(&x, "marque illisible", LA, 5, CHOIX);
    }
    annonce(&x, cfg, ici);
    relancer(&x);
    marquer("a", "x");
    attend(&x, "marque abîmée", LA, 5, CHOIX);
    annonce(&x, cfg, ici);
    relancer(&x);
    CHECK(rename("a1/" ST_PLACE_MARQUE, "marque") == 0 && symlink("../marque", "a1/" ST_PLACE_MARQUE) == 0);
    attend(&x, "marque qui est un lien", LA, 5, CHOIX);
    vider("marque");
    /* Heure avancée ou reculée, en marche ou pendant un arrêt. */
    static const int64_t ECARTS[] = {3 * JOUR_MS, -3 * JOUR_MS, 31 * 3600000LL, -2 * 3600000LL};
    for (size_t k = 0; k < sizeof ECARTS / sizeof *ECARTS; k++) {
        annonce(&x, cfg, ici);
        attend(&x, "heure changée en marche", LA + ECARTS[k], H24 + 10, CHOIX);
        annonce(&x, cfg, ici);
        relancer(&x);
        attend(&x, "heure changée, ou Station arrêtée plus d'un jour", LA + ECARTS[k], 5, CHOIX);
    }
    /* Averti depuis longtemps, sans atteindre le seuil : la marque reste bonne après un redémarrage. */
    annonce(&x, cfg, ici);
    x.d.autres[0] = 880;
    n = 0;
    for (int64_t h = 1; h <= 100; h++) n += tour(&x, LA + h * 3600000, H24 + h * 3600000, CHOIX);
    x.d.autres[0] = 915;
    relancer(&x);
    n += tour(&x, LA + 101 * 3600000, 5, CHOIX);
    CHECK(n == 1);
    st_place_free(x.p);
    /* « Pause » choisi pendant un passage : il n'efface plus rien. */
    annonce(&x, cfg, ici);
    x.d.change = x.p;
    n = tour(&x, LA, H24, CHOIX);
    CHECK(!n && la("a1", "20261201"));
    st_place_free(x.p);
    vider("a1");
    vider("a2");
}

/* Réserve : place que les enregistrements ne prennent jamais, quel que soit le remplissage. */
static void reserve(const st_config *cfg, const char *ici)
{
    static const uint64_t GO = 1000000000ull, MO = 1000000ull;
    static const struct {
        uint64_t taille, reserve, autre; /* disque du système ; disque réservé aux enregistrements */
    } R[] = {{0, 0, 0}, {300 * MO, 60 * MO, 15 * MO}, {4 * GO, 800 * MO, 200 * MO}, {8 * GO, GO, 400 * MO}, {16 * GO, GO, 512 * MO},
             {32 * GO, 1600 * MO, 512 * MO}, {64 * GO, 2 * GO, 512 * MO}, {4000 * GO, 2 * GO, 512 * MO}};
    for (size_t k = 0; k < sizeof R / sizeof *R; k++)
        CHECK(st_place_reserve(R[k].taille, true) == R[k].reserve && st_place_reserve(R[k].taille, false) == R[k].autre);
    vider("a1");
    vider("a2");
    ecrire("a1", "20261201", "00.rtcm3", 20);
    st_place_etat e;
    for (size_t k = 1; k < sizeof R / sizeof *R; k++) {
        const uint64_t t = R[k].taille, r = R[k].reserve;
        const struct {
            uint64_t libre;
            bool pause, proche;
        } P[] = {{t, false, false}, {r * 2 + r / 2, false, false}, {r * 2 - 1, false, true}, {r, false, true}, {r - 1, true, true},
                 {r + r / 5, true, true}, {r + r / 4 - 1, true, true}, {r + r / 4, false, true}, {r, false, true}, {0, true, true},
                 {r * 2 + r / 10, false, true}, {r * 3, false, false}};
        disques d = {.taille = t};
        st_place *p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d});
        if (!p) abort();
        CHECK(!st_place_prendre(p, "nord", 0, 1)); /* pas encore mesuré : rien ne s'écrit */
        for (size_t i = 0; i < sizeof P / sizeof *P; i++) {
            d.autres[0] = P[i].libre >= t ? 0 : t - P[i].libre - 20;
            size_t n = pauser(p, MIDI, (int64_t)i);
            st_place_lire(p, &e);
            if (n || st_place_pause(p, "nord", 0) != P[i].pause || (e.niveau != ST_PLACE_BIEN) != P[i].proche) {
                fprintf(stderr, "place : disque de %llu, %llu libres : %s\n", (unsigned long long)t, (unsigned long long)P[i].libre,
                        st_place_niveau_nom(e.niveau));
                errors++;
            }
        }
        st_place_free(p);
    }
    /* Entre deux passages : chaque écriture se retire de la marge, commune aux enregistrements du disque. */
    disques d = {.taille = 100000, .autres = {88800 - 20, 0}}; /* 11200 libres, réserve 10000, 200 pour les blocs */
    st_place_opts dix = {.mesurer = mesurer, .arg = &d, .reserve = 10000};
    st_place *p = st_place_new(cfg, ici, &dix);
    if (!p) abort();
    size_t n = pauser(p, MIDI, 0);
    CHECK(!n && st_place_prendre(p, "nord", 0, 600) && st_place_prendre(p, "nord", 1, 400) && !st_place_pause(p, "nord", 0));
    CHECK(st_place_prendre(p, "sud", 0, 60000)); /* autre disque */
    CHECK(!st_place_prendre(p, "nord", 1, 1) && st_place_pause(p, "nord", 0) && st_place_pause(p, "nord", 1) && !st_place_pause(p, "sud", 0));
    CHECK(!st_place_prendre(p, "nord", 0, 0));
    /* Gros fichier : la réserve reste entière. */
    CHECK(st_place_peut(p, "nord", 0, 1200) && !st_place_peut(p, "nord", 0, 1201));
    n = pauser(p, MIDI, 1); /* 11200 libres : sous la reprise */
    CHECK(!n && st_place_pause(p, "nord", 0));
    d.autres[0] = 87000;
    n = pauser(p, MIDI, 2);
    CHECK(!n && st_place_prendre(p, "nord", 0, 1));
    /* Trop de fichiers sur le disque : pause aussi. */
    d.fichiers_libres = 900;
    n = pauser(p, MIDI, 3);
    CHECK(!n && st_place_pause(p, "nord", 0));
    d.fichiers_libres = 2000;
    n = pauser(p, MIDI, 4);
    CHECK(!n && !st_place_pause(p, "nord", 0));
    st_place_free(p);
    /* « Effacer » : rien avant 24 heures, pause en attendant ; puis assez de jours pour reprendre, pas plus. */
    d = (disques){.taille = 1000};
    dix.reserve = 100;
    vider("a1");
    char jour[9];
    for (unsigned k = 1; k <= 20; k++) {
        snprintf(jour, sizeof jour, "202612%02u", k % 100u);
        ecrire("a1", jour, "00.rtcm3", 5);
    }
    d.autres[0] = 810; /* 90 libres, réserve 100 */
    p = st_place_new(cfg, ici, &dix);
    if (!p) abort();
    n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, ST_PLACE_DELAI_MS - 1, 95, true);
    st_place_lire(p, &e);
    CHECK(!n && e.niveau == ST_PLACE_EN_PAUSE && e.prevu.jours == 12 && la("a1", "20261201"));
    n = passe(p, MIDI, ST_PLACE_DELAI_MS, 95, true);
    CHECK(n == 12 && !st_place_pause(p, "nord", 0) && la("a1", "20261213"));
    /* Place prise par le reste : aucun jour effacé pour rien, pause. */
    d.autres[0] = 930;
    n = passe(p, MIDI, ST_PLACE_DELAI_MS + 1, 95, true);
    CHECK(!n && st_place_pause(p, "nord", 0) && la("a1", "20261213"));
    st_place_free(p);
    /* Place promise à un fichier à finir : la marge des autres écritures la laisse, et la pause aussi. */
    d.autres[0] = 700;
    p = st_place_new(cfg, ici, &dix);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    st_place_lire(p, &e);
    CHECK(!n && !st_place_pause(p, "nord", 0) && !e.engage);
    st_place_engager(p, "nord", 1, 200);
    n = pauser(p, MIDI, 1);
    st_place_lire(p, &e);
    CHECK(!n && st_place_pause(p, "nord", 0) && e.engage == 200 && st_place_peut(p, "nord", 1, 140));
    st_place_engager(p, "nord", 1, 0);
    n = pauser(p, MIDI, 2);
    CHECK(!n && !st_place_pause(p, "nord", 0));
    st_place_free(p);
    vider("a1");
}

/* Disque externe absent : rien ne s'écrit à sa place sur celui du système, jusqu'à son retour ou jusqu'à l'accord. */
static void disque(const st_config *cfg, const char *ici)
{
    char fstab[600];
    disques d = {.taille = 1000000, .identite = 5, .externe = true};
    st_place_opts o = {.mesurer = mesurer, .arg = &d, .fstab = "fstab-vide"};
    st_place_etat e;
    bool grave;
    for (int k = 0; k < 2; k++) vider(k ? "a2" : "a1");
    vider(ST_PLACE_DISQUES);
    ecrire("a1", "20261201", "00.rtcm3", 20);
    st_place *p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    size_t n = pauser(p, MIDI, 0);
    CHECK(!n && !st_place_pause(p, "nord", 0) && st_place_peut(p, "nord", 0, 1) && la(".", ST_PLACE_DISQUES));
    /* Débranché : le même chemin est maintenant sur la carte. Vu dès l'ouverture d'un fichier, sans attendre le passage. */
    d.externe = false;
    d.identite = 77;
    CHECK(st_place_absent(p, "nord", 0) && !st_place_peut(p, "nord", 0, 1));
    n = passe(p, MIDI, 1, 95, true);
    st_place_lire(p, &e);
    char *t = st_place_alerte(&e, &grave);
    const char *m = st_place_motif(p, "nord", 0);
    CHECK(!n && e.niveau == ST_PLACE_ABSENT && !strcmp(st_place_niveau_nom(e.niveau), "absent") && strstr(e.absent, "/a1") && grave && t &&
          strstr(t, "/a1") && m && !strcmp(m, ST_PLACE_MOTIF_ABSENT) && !st_place_prendre(p, "nord", 0, 1));
    free(t);
    /* Redémarrage sans lui, et dossier disparu : toujours en pause. */
    st_place_free(p);
    d.manquant = true;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    CHECK(!n && st_place_pause(p, "nord", 0) && !st_place_prendre(p, "nord", 0, 1));
    st_place_free(p);
    /* Démarrage sans lui : connu absent avant même le premier passage. */
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    CHECK(st_place_absent(p, "nord", 0) && !st_place_peut(p, "nord", 0, 1));
    n = pauser(p, MIDI, 0);
    CHECK(!n);
    /* Il revient : reprise seule. Un autre disque externe à sa place sert aussi. */
    d.manquant = false;
    d.externe = true;
    d.identite = 5;
    n = pauser(p, MIDI, 1);
    st_place_lire(p, &e);
    CHECK(!n && !st_place_pause(p, "nord", 0) && st_place_prendre(p, "nord", 0, 1) && e.niveau == ST_PLACE_BIEN && !e.absent[0]);
    d.identite = 6;
    n = pauser(p, MIDI, 2);
    CHECK(!n && !st_place_pause(p, "nord", 0));
    /* Accord donné : enregistrement sur la carte, gardé au démarrage suivant. */
    d.externe = false;
    n = pauser(p, MIDI, 3);
    CHECK(!n && st_place_pause(p, "nord", 0));
    st_place_accepter(p);
    n = pauser(p, MIDI, 4);
    CHECK(!n && !st_place_pause(p, "nord", 0) && st_place_prendre(p, "nord", 0, 1));
    st_place_free(p);
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    CHECK(!n && !st_place_pause(p, "nord", 0));
    st_place_free(p);
    /* Installation neuve sur la carte : rien ne change. Notes perdues ou abîmées : les montages prévus le disent encore. */
    for (int k = 0; k < 3; k++) {
        vider(ST_PLACE_DISQUES);
        FILE *f = fopen("fstab", "w");
        if (!f) abort();
        fprintf(f, "# montages\nUUID=1 / ext4 defaults 0 1\nUUID=2 none swap sw 0 0\nUUID=3 %s%s ext4 nofail 0 2\n", ici, k == 1 ? "/a1" : "/ailleurs");
        fclose(f);
        if (k == 2 && (f = fopen(ST_PLACE_DISQUES, "w"))) {
            fputs("{\"", f);
            fclose(f);
        }
        snprintf(fstab, sizeof fstab, "%s/fstab", ici);
        o.fstab = fstab;
        p = st_place_new(cfg, ici, &o);
        if (!p) abort();
        n = pauser(p, MIDI, 0);
        CHECK(!n && st_place_pause(p, "nord", 0) == (k == 1) && !st_place_pause(p, "nord", 1));
        st_place_free(p);
    }
    vider("a1");
    vider(ST_PLACE_DISQUES);
}

/* Jours restants, au débit des jours complets, avec ce que la durée de conservation efface. */
static void jours(st_config *cfg, const char *ici)
{
    disques d = {.taille = 100000};
    st_place_opts o = {.mesurer = mesurer, .arg = &d, .reserve = 1000};
    st_place_etat e;
    bool grave;
    char jour[9];
    st_output *s1 = cfg->pipelines[0].outputs;
    s1[0].keep_days = s1[1].keep_days = 30;
    vider("a1");
    vider("a2");
    /* Premier jour, commencé en route : débit inconnu, aucun nombre. */
    ecrire("a1", "20261226", "10.rtcm3", 3);
    ecrire("a1", "20261227", "00.rtcm3", 7);
    d.autres[0] = 98000;
    st_place *p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    size_t n = pauser(p, MIDI, 0);
    st_place_lire(p, &e);
    CHECK(!n && !e.debit_connu && e.niveau == ST_PLACE_PROCHE); /* proche par la place seule */
    st_place_free(p);
    /* 100 octets par jour complet ; le jour en cours et le premier ne comptent pas. */
    for (unsigned k = 20; k <= 27; k++) {
        snprintf(jour, sizeof jour, "202612%02u", k % 100u);
        ecrire("a1", jour, "00.rtcm3", k == 20 ? 1 : k == 27 ? 40 : 100);
    }
    vider("a1/20261226/10.rtcm3");
    const struct {
        uint64_t avant; /* octets avant la réserve */
        uint32_t jours, garder;
        bool proche, alerter;
    } C[] = {{5000, 50, 60, false, false}, {5000, ST_PLACE_JOURS_MAX, 30, false, false}, {850, 8, 60, true, false}, {720, 7, 60, true, false},
             {720, 9, 7, true, false} /* la purge rend déjà un jour sur neuf */, {290, 2, 60, true, true}, {90, 0, 60, true, true}};
    for (size_t k = 0; k < sizeof C / sizeof *C; k++) {
        s1[0].keep_days = C[k].garder;
        d.autres[0] = 0;
        const uint64_t ici_octets = contenu("a1");
        d.autres[0] = d.taille - o.reserve - C[k].avant - ici_octets;
        p = st_place_new(cfg, ici, &o);
        if (!p) abort();
        n = pauser(p, MIDI, 0);
        st_place_lire(p, &e);
        uint64_t debit, octets;
        bool su = st_place_debit(p, "nord", 0, &debit, &octets);
        if (n || !e.debit_connu || e.par_jour != 100 || !su || debit != 100 || octets != ici_octets || (C[k].garder != 7 && e.restants != C[k].jours) ||
            e.alerter != C[k].alerter) {
            fprintf(stderr, "place : %llu octets avant la réserve, %u jours gardés : %u jours restants, %llu par jour\n",
                    (unsigned long long)C[k].avant, (unsigned)C[k].garder, (unsigned)e.restants, (unsigned long long)e.par_jour);
            errors++;
        }
        char *t = st_place_alerte(&e, &grave);
        if (C[k].jours <= 7) CHECK(e.niveau == ST_PLACE_PROCHE && t && strstr(t, "jour(s) avant cela") && !grave);
        free(t);
        st_place_free(p);
    }
    /* Durée réglée trop longue pour ce disque : dite par le nombre de jours possibles. */
    s1[0].keep_days = 60;
    d.autres[0] = 100000 - 1000 - 2000 - contenu("a1");
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    st_place_lire(p, &e);
    CHECK(!n && e.possibles == (2000 + contenu("a1")) / 100 && e.demandes == 60 && e.possibles < e.demandes);
    /* Pas d'aller et retour autour de sept jours ; heure pas sûre : aucun nombre. */
    d.autres[0] = 100000 - 1000 - 710 - contenu("a1");
    n = pauser(p, MIDI, 1);
    st_place_lire(p, &e);
    CHECK(!n && e.restants == 7 && e.niveau == ST_PLACE_PROCHE);
    st_place_free(p);
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    st_place_jour *v = st_place_passe(p, MIDI, 0, &ST_PLACE_REGLAGE_ORIGINE, false, &n);
    st_place_jours_free(v, n);
    st_place_lire(p, &e);
    CHECK(!n && !e.debit_connu);
    st_place_free(p);
    vider("a1");
    s1[0].keep_days = s1[1].keep_days = 0;
    /* Dossier déjà plein de sa durée de conservation : chaque jour rend la place du suivant. */
    vider("a1");
    s1[0].keep_days = 10;
    for (unsigned k = 17; k <= 26; k++) {
        snprintf(jour, sizeof jour, "202612%02u", k % 100u);
        ecrire("a1", jour, "00.rtcm3", 100);
    }
    d.autres[0] = 97500;
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    st_place_lire(p, &e);
    CHECK(!n && e.debit_connu && e.par_jour == 100 && e.restants == ST_PLACE_JOURS_MAX);
    st_place_free(p);
    s1[0].keep_days = 30;
    vider("a1");
}

/* Deux enregistrements dans le même dossier, sous un seul nom ou deux ; dossier qui est un lien. */
static void meme_dossier(st_config *cfg, const char *ici)
{
    disques d = {.taille = 1000};
    st_place_etat e;
    st_output *s1 = cfg->pipelines[0].outputs;
    char *avant = s1[1].dir;
    bool grave;
    for (int cas = 0; cas < 4; cas++) {
        vider("a1");
        vider("a2");
        ecrire("a1", "20261201", "00.rtcm3", 20);
        ecrire("a1", "20261202", "00.rtcm3", 20);
        char meme[] = "a1", autrement[] = "./a1";
        s1[1].dir = cas == 1 ? autrement : meme;
        s1[1].enabled = cas != 2;
        cfg->pipelines[0].outputs[0].enabled = cas != 3;
        d.autres[0] = 920; /* 96 % : un seul jour suffit */
        st_place *p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 20});
        if (!p) abort();
        size_t n = passe(p, MIDI, 0, 95, true);
        st_place_lire(p, &e);
        CHECK(!n && e.prevu.octets == (cas < 2 ? 20 : 0));
        n = passe(p, MIDI, ST_PLACE_DELAI_MS, 95, true);
        CHECK(cas < 2 ? n == 1 && !la("a1", "20261201") && la("a1", "20261202") : !n && la("a1", "20261201") && la("a1", "20261202"));
        st_place_free(p);
        s1[0].enabled = s1[1].enabled = true;
    }
    /* Deux jours à effacer, dans un dossier partagé : lus une fois, pas deux. */
    char partage[] = "a1";
    s1[1].dir = partage;
    vider("a1");
    ecrire("a1", "20261201", "00.rtcm3", 20);
    ecrire("a1", "20261202", "00.rtcm3", 20);
    d.autres[0] = 940;
    st_place *p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 10});
    if (!p) abort();
    size_t n = passe(p, MIDI, 0, 95, true);
    st_place_lire(p, &e);
    CHECK(!n && e.prevu.jours == 2 && e.prevu.octets == 40 && !strcmp(e.prevu.dernier, "20261202"));
    st_place_free(p);
    s1[1].dir = avant;
    /* Heure pas sûre : les deux jours les plus récents restent. Fichier qui a un second nom : l'effacer ne rendrait rien. */
    p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 10});
    if (!p) abort();
    n = passe(p, MIDI, 0, 95, false) + passe(p, MIDI, ST_PLACE_DELAI_MS, 95, false);
    CHECK(!n && la("a1", "20261201") && la("a1", "20261202"));
    st_place_free(p);
    vider("a1/" ST_PLACE_MARQUE);
    CHECK(link("a1/20261201/00.rtcm3", "second-nom") == 0);
    p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 10});
    if (!p) abort();
    n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, ST_PLACE_DELAI_MS, 95, true);
    CHECK(!n && la("a1", "20261201"));
    st_place_free(p);
    (void)unlink("second-nom");
    /* Lien : rien n'est effacé, ni écrit derrière lui, et le motif est juste. */
    vider("a1");
    vider("a2");
    ecrire("a2", "20261201", "00.rtcm3", 20);
    CHECK(symlink("a2", "a1") == 0);
    s1[1].enabled = false;
    d.autres[0] = 930;
    p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 20});
    if (!p) abort();
    n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, 2 * ST_PLACE_DELAI_MS, 95, true);
    st_place_lire(p, &e);
    char *x = st_place_alerte(&e, &grave);
    CHECK(!n && la("a2", "20261201") && !la("a2", ST_PLACE_MARQUE) && e.lien && x && strstr(x, "lien"));
    free(x);
    st_place_free(p);
    s1[1].enabled = true;
    /* Le même dossier, par son vrai chemin et par un lien : rien non plus. */
    char *premier = s1[0].dir, vrai[] = "a2", lie[] = "a1";
    d.autres[0] = 920; /* le disque simulé compte le dossier deux fois */
    s1[0].dir = vrai;
    s1[1].dir = lie;
    p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 20});
    if (!p) abort();
    n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, ST_PLACE_DELAI_MS, 95, true);
    CHECK(!n && la("a2", "20261201"));
    st_place_free(p);
    s1[0].dir = premier;
    s1[1].dir = avant;
    vider("a1");
    (void)unlink("a1");
    vider("a2");
}

/* L'avertissement est celui de chaque dossier : repris ou ajouté, il a ses propres 24 heures. D'ici là ses jours sont
 * annoncés, mais seuls les autres dossiers s'effacent, et les siens ne comptent pas pour dire que cela suffit. */
static void par_dossier(st_config *cfg, const char *ici)
{
    static const int64_t H = ST_PLACE_DELAI_MS / 24, D = 24 * H;
    for (int ajoute = 0; ajoute < 2; ajoute++) {
        disques d = {.taille = 1000, .autres = {870, 0}};
        st_place_opts o = {.mesurer = mesurer, .arg = &d, .reserve = 2};
        st_output *b = &cfg->pipelines[0].outputs[1];
        st_place_etat e;
        char jour[9];
        vider("a1");
        vider("a2");
        for (unsigned k = 11; k <= 17; k++) {
            snprintf(jour, sizeof jour, "202612%02u", k % 100u);
            ecrire("a1", jour, "00.rtcm3", 10);
        }
        ecrire("a2", "20260901", "00.rtcm3", 10);
        ecrire("a2", "20260902", "00.rtcm3", 10);
        if (ajoute) vider("a2"), d.autres[0] += 20;
        b->enabled = false;
        st_place *p = st_place_new(cfg, ici, &o);
        if (!p) abort();
        /* A en marche et averti : à 96 %, deux de ses jours partent. */
        size_t n = passe(p, MIDI, 0, 95, true);
        CHECK(!n);
        n = passe(p, MIDI, D, 95, true);
        CHECK(n == 2 && !la("a1", "20261212") && la("a1", "20261213"));
        /* B entre, avec des jours plus vieux : annoncés tout de suite. */
        b->enabled = true;
        if (ajoute) {
            ecrire("a2", "20260901", "00.rtcm3", 10);
            ecrire("a2", "20260902", "00.rtcm3", 10);
            d.autres[0] -= 20;
            st_place_free(p);
            p = st_place_new(cfg, ici, &o);
            if (!p) abort();
        } else {
            st_place_arret(p, "nord", 1, false);
        }
        n = passe(p, MIDI, D + 10000, 95, true);
        st_place_lire(p, &e);
        CHECK(!n && e.niveau == ST_PLACE_PROCHE && e.prevu.jours == 1 && !strcmp(e.prevu.premier, "20260901"));
        /* Il manque de la place : A en donne, B non. */
        d.autres[0] += 20;
        n = passe(p, MIDI, D + 20000, 95, true);
        CHECK(n == 2 && la("a2", "20260901") && !la("a1", "20261214") && la("a1", "20261215"));
        /* A n'y suffit plus : rien ne part, et c'est annoncé avec les jours de B. */
        d.autres[0] += 40;
        n = passe(p, MIDI, D + 30000, 95, true) + passe(p, MIDI, 2 * D, 95, true);
        st_place_lire(p, &e);
        CHECK(!n && la("a2", "20260901") && la("a1", "20261215") && e.niveau == ST_PLACE_PROCHE && e.prevu.jours == 4);
        /* Ses 24 heures passées, le plus ancien d'abord. */
        n = passe(p, MIDI, 2 * D + 10000, 95, true);
        CHECK(n == 4 && !la("a2", "20260901") && !la("a2", "20260902") && !la("a1", "20261216") && la("a1", "20261217"));
        st_place_free(p);
        /* Suspendu, puis repris : l'avertissement d'avant ne vaut plus, même encore noté dans son dossier. */
        vider("a1/20261217");
        ecrire("a2", "20260903", "00.rtcm3", 10);
        d.autres[0] += 10;
        CHECK(la("a2", ST_PLACE_MARQUE));
        p = st_place_new(cfg, ici, &o);
        if (!p) abort();
        st_place_arret(p, "nord", 1, true);
        n = passe(p, MIDI, 0, 95, true);
        st_place_arret(p, "nord", 1, false);
        n += passe(p, MIDI, 10000, 95, true) + passe(p, MIDI, D, 95, true);
        CHECK(!n && la("a2", "20260903"));
        n = passe(p, MIDI, D + 10000, 95, true);
        CHECK(n == 1 && !la("a2", "20260903"));
        st_place_free(p);
    }
    vider("a1");
    vider("a2");
}

/* Fichier que le système refuse d'effacer, et noyau qui ne sait pas dire qu'un dossier est un montage. */
int __real_unlinkat(int d, const char *n, int f);
int __wrap_unlinkat(int d, const char *n, int f);
int __real_statx(int d, const char *n, int f, unsigned m, struct statx *x);
int __wrap_statx(int d, const char *n, int f, unsigned m, struct statx *x);
static bool refuse, vieux_noyau;
int __wrap_unlinkat(int d, const char *n, int f)
{
    static int vus;
    if (!refuse || f) return __real_unlinkat(d, n, f);
    if (++vus < 4) return __real_unlinkat(d, n, f); /* trois fichiers partent, puis plus aucun */
    errno = EPERM;
    return -1;
}
int __wrap_statx(int d, const char *n, int f, unsigned m, struct statx *x)
{
    if (!vieux_noyau) return __real_statx(d, n, f, m, x);
    errno = ENOSYS;
    return -1;
}

/* Effacement interrompu au milieu d'un jour ; jour repris par sa sortie pendant le passage. */
static void interrompu(const st_config *cfg, const char *ici)
{
    disques d = {.taille = 1000, .autres = {850, 0}};
    st_place_opts o = {.mesurer = mesurer, .arg = &d, .reserve = 2};
    st_place_etat e;
    for (int cas = 0; cas < 2; cas++) {
        vider("a1");
        vider("a2");
        for (int h = 0; h < 6; h++) {
            char n[32];
            snprintf(n, sizeof n, "%02d.rtcm3", h);
            ecrire("a1", "20261201", n, 10);
        }
        for (int k = 2; k <= 6; k++) {
            char j[24];
            snprintf(j, sizeof j, "202612%02d", k % 100);
            ecrire("a1", j, "00.rtcm3", 10);
        }
        st_place *p = st_place_new(cfg, ici, &o);
        if (!p) abort();
        d.autres[0] = 850; /* 96 % */
        size_t n = passe(p, MIDI, 0, 95, true);
        CHECK(!n);
        if (cas == 0) {
            refuse = true;
            const uint64_t avant = contenu("a1");
            st_place_jour *v = effacer(p, MIDI, ST_PLACE_DELAI_MS, 95, true, &n);
            refuse = false;
            const uint64_t partis = avant - contenu("a1");
            st_place_lire(p, &e);
            uint64_t dits = 0;
            for (size_t k = 0; k < n; k++) dits += v[k].octets;
            /* Rien ne part sans être dit, et un jour entamé n'est pas compté comme effacé. */
            CHECK(la("a1", "20261201") && dits == partis && st_place_dates(v, n) == 0 && !e.jours);
            CHECK(partis == 30 && n == 1 && v[0].partiel && !strcmp(v[0].day, "20261201"));
            /* Ces octets comptent : le jour suivant n'est pas pris en plus. */
            CHECK(la("a1", "20261202"));
            st_place_jours_free(v, n);
        } else {
            /* Deux jours nécessaires ; le second est repris par sa sortie juste après le départ du premier. */
            d.autres[0] = 903;
            d.occupe = p;
            d.occupe_jour = "20261202";
            n = passe(p, MIDI, ST_PLACE_DELAI_MS, 95, true);
            CHECK(!la("a1", "20261201") && la("a1", "20261202") && !la("a1", "20261203") && n == 2);
            d.occupe = nullptr;
        }
        st_place_free(p);
    }
    vider("a1");
}

[[noreturn]] static void rendre(int t, char c)
{
    _exit(write(t, &c, 1) != 1);
}

/* Jour qui est un montage du même disque : laissé entier, à sa source aussi. Dans un espace de montage à l'essai. */
static void jour_monte(const st_config *cfg, const char *ici)
{
    /* Le résultat passe par un tube : sous valgrind, le code de sortie d'un enfant dit autre chose. */
    int t[2];
    char dit = 'x';
    if (pipe(t) != 0) abort();
    fflush(stdout);
    const pid_t f = fork();
    if (f == 0) {
        char m[64];
        const unsigned u = getuid(), g = getgid();
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) rendre(t[1], 'n');
        const struct {
            const char *f;
            unsigned v;
        } I[] = {{"/proc/self/setgroups", 0}, {"/proc/self/uid_map", u}, {"/proc/self/gid_map", g}};
        for (size_t k = 0; k < 3; k++) {
            snprintf(m, sizeof m, k ? "0 %u 1" : "deny", I[k].v);
            const int fd = open(I[k].f, O_WRONLY | O_CLOEXEC);
            if (fd < 0 || write(fd, m, strlen(m)) < 0) rendre(t[1], 'n');
            close(fd);
        }
        errors = 0;
        for (int vieux = 0; vieux < 2; vieux++) {
            vieux_noyau = vieux;
            disques d = {.taille = 1000, .autres = {920, 0}};
            st_place_etat e;
            vider("a1");
            vider("a2");
            vider("camp");
            ecrire("camp", "20261201", "00.rtcm3", 20);
            ecrire("a1", "20261201", "x", 0);
            vider("a1/20261201/x");
            ecrire("a1", "20261202", "00.rtcm3", 20);
            if (mount("camp/20261201", "a1/20261201", "none", MS_BIND, nullptr) != 0) rendre(t[1], 'n');
            st_place *p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 2});
            if (!p) abort();
            size_t n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, ST_PLACE_DELAI_MS, 95, true);
            st_place_lire(p, &e);
            CHECK(n == 1 && !la("a1", "20261202") && la("camp/20261201", "00.rtcm3") && la("a1/20261201", "00.rtcm3"));
            d.autres[0] = 940;
            n = passe(p, MIDI, ST_PLACE_DELAI_MS + 10000, 95, true);
            st_place_lire(p, &e);
            CHECK(!n && e.etrangers == 1 && la("camp/20261201", "00.rtcm3"));
            st_place_free(p);
            (void)umount2("a1/20261201", MNT_DETACH);
        }
        fflush(stderr);
        rendre(t[1], errors ? 'x' : 'o');
    }
    int r = 0;
    if (f < 0 || waitpid(f, &r, 0) != f) abort();
    close(t[1]);
    if (read(t[0], &dit, 1) != 1) dit = 'x';
    close(t[0]);
    if (dit == 'n') puts("place : jour monté pas essayé (espace de montage refusé ici)");
    else CHECK(dit == 'o');
    vider("a1");
    vider("camp");
}

/* Autre grosse écriture : la même réserve, sur le vrai disque de l'essai. */
static void autre_ecriture(void)
{
    struct statvfs v;
    if (statvfs(".", &v) != 0) abort();
    const uint64_t libre = (uint64_t)v.f_bavail * v.f_frsize, taille = (uint64_t)(v.f_blocks - v.f_bfree + v.f_bavail) * v.f_frsize,
                   reserve = st_place_reserve(taille, true), marge = 200000000;
    if (libre > reserve + 2 * marge) CHECK(st_place_laisse(".", ".", libre - reserve - marge));
    CHECK(!st_place_laisse(".", ".", libre > reserve ? libre - reserve + marge : marge) && !st_place_laisse(".", ".", UINT64_MAX));
}

/* L'alerte dit la vraie règle : le seuil, ou la place libre, atteinte plus tôt sur une petite carte. */
static void regle(void)
{
    static const struct {
        uint64_t reserve, engage;
        const char *dit;
    } C[] = {{1000000000, 0, "moins de 1,5 Go libres"}, {1600000000, 0, "moins de 2,4 Go libres"}, {2000000000, 0, "moins de 3 Go libres"},
             {500000000, 0, "moins de 750 Mo libres"}, {1000000000, 200000000, "moins de 1,7 Go libres"}};
    for (size_t k = 0; k < sizeof C / sizeof C[0]; k++) {
        bool grave;
        char *t = st_place_alerte(&(st_place_etat){.connu = true, .niveau = ST_PLACE_PROCHE, .choix = ST_PLACE_EFFACER, .seuil = 95,
                                                   .reserve = C[k].reserve, .engage = C[k].engage}, &grave);
        CHECK(t && !grave && strstr(t, "à 95 %, ou dès qu'il restera") && strstr(t, C[k].dit));
        free(t);
    }
}

/* Jours effacés dont la place ne revient pas, ou pas tout de suite : jamais plus de jours que prévu, puis presque aucun. */
static void gains(const st_config *cfg, const char *ici)
{
    static const int64_t H = ST_PLACE_DELAI_MS / 24;
    static const st_place_reglage R = {.choix = ST_PLACE_EFFACER, .seuil = 95};
    enum { JAMAIS, PLUS_TARD, MOITIE, AUTRE, TOUT };
    for (int cas = JAMAIS; cas <= TOUT; cas++) {
        disques d = {.taille = 1000, .autres = {765, 0}, .mange = cas == AUTRE}; /* 200 octets en 20 jours : 96,5 % */
        st_place_opts o = {.mesurer = mesurer, .arg = &d, .reserve = 20};
        st_place_etat e;
        bool grave;
        char jour[9];
        vider("a1");
        vider("a2");
        for (unsigned k = 1; k <= 20; k++) {
            snprintf(jour, sizeof jour, "202612%02u", k % 100u);
            ecrire(k % 2 ? "a1" : "a2", jour, "00.rtcm3", 10);
        }
        st_place *p = st_place_new(cfg, ici, &o);
        if (!p) abort();
        size_t n = passe(p, MIDI, 0, 95, true);
        CHECK(!n);
        if (cas < AUTRE) d.retenu = cas == MOITIE ? 50 : 100;
        /* Deux jours suffiraient, d'après leur taille : pas un de plus, ni à ce passage ni aux suivants. */
        n = passe(p, MIDI, 24 * H, 95, true);
        CHECK(n == 2 && !la("a1", "20261201") && !la("a2", "20261202") && la("a1", "20261203"));
        st_place_lire(p, &e);
        CHECK(e.gain == ST_PLACE_GAIN_NORMAL || (cas != MOITIE && cas != TOUT));
        for (int k = 1; k < 4; k++) n += passe(p, MIDI, 24 * H + k * 10000, 95, true);
        st_place_lire(p, &e);
        if (cas == MOITIE) {
            /* Place rendue à moitié : le reste vient d'autres jours, comptés de même. */
            CHECK(n == 4 && e.gain == ST_PLACE_GAIN_NORMAL && e.niveau != ST_PLACE_REMPLI);
        } else if (cas == TOUT) {
            CHECK(n == 2 && e.gain == ST_PLACE_GAIN_NORMAL && e.niveau != ST_PLACE_REMPLI);
        } else {
            char *t = st_place_alerte(&e, &grave);
            CHECK(n == 2 && e.gain == ST_PLACE_GAIN_ATTENDU && e.niveau == ST_PLACE_REMPLI && t && strstr(t, "pas encore revenue"));
            free(t);
            if (cas == PLUS_TARD) {
                /* Elle revient, puis manque de nouveau : l'effacement suit son cours, sans attendre l'heure. */
                d.retenu = 0;
                n += passe(p, MIDI, 24 * H + 40000, 95, true);
                CHECK(n == 2);
                d.autres[0] += 20;
                n = passe(p, MIDI, 24 * H + 50000, 95, true);
                CHECK(n == 2 && !la("a1", "20261203") && !la("a2", "20261204"));
            }
            for (int k = 4; k < 350; k += 5) n += passe(p, MIDI, 24 * H + k * 10000, 95, true);
            st_place_lire(p, &e);
            CHECK(n == 2 && (e.gain == ST_PLACE_GAIN_NORMAL) == (cas == PLUS_TARD) && (e.niveau != ST_PLACE_REMPLI) == (cas == PLUS_TARD));
        }
        if (cas == JAMAIS) {
            /* Station relancée pendant l'attente : elle ne recommence pas à effacer, l'avertissement repart du début. */
            CHECK(!la("a1", ST_PLACE_MARQUE) && !la("a2", ST_PLACE_MARQUE));
            st_place *q = st_place_new(cfg, ici, &o);
            if (!q) abort();
            size_t nq = passe(q, MIDI, 0, 95, true) + passe(q, MIDI, 10000, 95, true) + passe(q, MIDI, 24 * H - 1, 95, true);
            CHECK(!nq && la("a1", "20261203"));
            st_place_free(q);
        }
        if (cas == JAMAIS || cas == AUTRE) {
            /* Une heure plus tard : un seul jour ; toujours rien : plus aucun, même des jours après. */
            n = passe(p, MIDI, 25 * H, 95, true) + passe(p, MIDI, 25 * H + 10000, 95, true) + passe(p, MIDI, 26 * H - 1, 95, true);
            CHECK(n == 1 && !la("a1", "20261203") && la("a2", "20261204"));
            for (int h = 26; h < 80; h++) n += passe(p, MIDI, h * H, 95, true);
            st_place_lire(p, &e);
            char *t = st_place_alerte(&e, &grave);
            CHECK(n == 1 && e.gain == ST_PLACE_GAIN_NUL && e.niveau == ST_PLACE_REMPLI && t && strstr(t, "Effacer ne rend pas de place sur ce disque"));
            free(t);
            /* La pause fait le reste. */
            const uint64_t autres = d.autres[0];
            d.autres[0] += 30;
            n = passe(p, MIDI, 80 * H, 95, true);
            st_place_lire(p, &e);
            CHECK(!n && e.niveau == ST_PLACE_EN_PAUSE && e.gain == ST_PLACE_GAIN_NUL && st_place_pause(p, "nord", 0));
            d.autres[0] = autres;
            /* Choix refait, disque réparé : 24 heures d'avertissement, puis l'effacement reprend. */
            d.retenu = 0;
            d.mange = false;
            d.autres[0] = 795;
            st_place_reglage r = R;
            r.tour = 1;
            size_t nv;
            st_place_jour *v = st_place_passe(p, MIDI, 81 * H, &r, true, &nv);
            st_place_jours_free(v, nv);
            CHECK(!nv);
            v = st_place_passe(p, MIDI, 105 * H, &r, true, &nv);
            st_place_lire(p, &e);
            CHECK(nv == 2 && e.gain == ST_PLACE_GAIN_NORMAL);
            st_place_jours_free(v, nv);
        }
        st_place_free(p);
    }
    /* Un enregistrement repris pendant l'attente ne la lève pas pour son disque. */
    disques d = {.taille = 1000, .autres = {915, 0}, .retenu = 100};
    for (int k = 0; k < 2; k++) vider(k ? "a2" : "a1");
    for (unsigned k = 1; k <= 5; k++) {
        char jour[9];
        snprintf(jour, sizeof jour, "202612%02u", k % 100u);
        ecrire(k == 1 ? "a1" : "a2", jour, "00.rtcm3", 10);
    }
    st_place *p = st_place_new(cfg, ici, &(st_place_opts){.mesurer = mesurer, .arg = &d, .reserve = 20});
    if (!p) abort();
    st_place_arret(p, "nord", 0, true);
    size_t n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, 24 * H, 95, true);
    CHECK(n == 2 && la("a1", "20261201"));
    st_place_arret(p, "nord", 0, false);
    n = passe(p, MIDI, 24 * H + 10000, 95, true) + passe(p, MIDI, 24 * H + 20000, 95, true);
    CHECK(!n && la("a1", "20261201"));
    st_place_free(p);
    vider("a1");
    vider("a2");
}

/* Montages prévus : dossier déjà noté sur la carte, montage lié, et dossier d'un autre volume du même disque. */
static void table(const char *nom, const char *texte)
{
    FILE *f = fopen(nom, "w");
    if (!f) abort();
    fputs(texte, f);
    fclose(f);
}

static void montages(const st_config *cfg, const char *ici)
{
    disques d = {.taille = 1000000, .identite = 9};
    st_place_opts o = {.mesurer = mesurer, .arg = &d, .fstab = "tables/fstab", .montages = "tables/montages"};
    st_place_etat e;
    char prevu[1200], fait[1600];
    vider("a1");
    vider("a2");
    vider(ST_PLACE_DISQUES);
    (void)mkdir("tables", 0755);
    table("tables/fstab", "UUID=1 / ext4 defaults 0 1\n");
    table("tables/montages", "/dev/carte / ext4 rw 0 0\n");
    ecrire("a1", "20261201", "00.rtcm3", 20);
    st_place *p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    size_t n = pauser(p, MIDI, 0);
    CHECK(!n && !st_place_pause(p, "nord", 0) && la(".", ST_PLACE_DISQUES));
    /* Le montage est prévu ensuite, et son disque manque : en marche, puis au démarrage. */
    snprintf(prevu, sizeof prevu, "UUID=1 / ext4 defaults 0 1\nUUID=3 %s/a1 ext4 nofail 0 2\n", ici);
    table("tables/fstab", prevu);
    CHECK(st_place_absent(p, "nord", 0) && !st_place_peut(p, "nord", 0, 1));
    st_place_free(p);
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    CHECK(!n && st_place_pause(p, "nord", 0) && !st_place_pause(p, "nord", 1) && !st_place_prendre(p, "nord", 0, 1));
    /* La carte acceptée : gardé d'un démarrage à l'autre. */
    st_place_accepter(p);
    n = pauser(p, MIDI, 1);
    CHECK(!n && !st_place_pause(p, "nord", 0) && !st_place_absent(p, "nord", 0));
    st_place_free(p);
    p = st_place_new(cfg, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0) + pauser(p, MIDI, 1);
    CHECK(!n && !st_place_pause(p, "nord", 0) && st_place_peut(p, "nord", 0, 1));
    /* Le disque revenu, l'accord s'oublie. */
    d.externe = true;
    n = pauser(p, MIDI, 2);
    d.externe = false;
    n += pauser(p, MIDI, 3);
    CHECK(!n && st_place_pause(p, "nord", 0));
    st_place_free(p);
    /* Montage lié, rien de noté : point monté, mais sa source est sous un montage qui manque. */
    for (int cas = 0; cas < 4; cas++) {
        vider(ST_PLACE_DISQUES);
        char ligne[1400];
        snprintf(ligne, sizeof ligne, "UUID=3 /mnt/ssd ext4 nofail 0 2\n/mnt/ssd/a/enr %s/a1 none %s,nofail 0 0\n", ici, cas == 3 ? "rbind" : "bind");
        table("tables/fstab", ligne);
        snprintf(fait, sizeof fait, "/dev/carte / ext4 rw 0 0\n%s", cas == 1 ? "/dev/ssd /mnt/ssd ext4 rw 0 0\n" : "");
        if (cas) snprintf(fait + strlen(fait), sizeof fait - strlen(fait), "/dev/%s %s/a1 ext4 rw 0 0\n", cas == 1 ? "ssd" : "carte", ici);
        table("tables/montages", fait);
        p = st_place_new(cfg, ici, &o);
        if (!p) abort();
        n = pauser(p, MIDI, 0);
        CHECK(!n && st_place_pause(p, "nord", 0) == (cas != 1) && !st_place_pause(p, "nord", 1));
        st_place_free(p);
    }
    /* Dossier atteint par un lien : comparé à son vrai chemin. */
    char vrai[1000], lie[1000];
    snprintf(vrai, sizeof vrai, "%s/tables", ici);
    snprintf(lie, sizeof lie, "%s/a9", ici);
    vider(ST_PLACE_DISQUES);
    CHECK(symlink(vrai, lie) == 0);
    snprintf(prevu, sizeof prevu, "UUID=3 %s/b2 ext4 nofail 0 2\n", vrai);
    table("tables/fstab", prevu);
    st_output s = sortie(ST_OUT_FILE, "a9/b2");
    st_pipeline q = {.id = (char[]){"nord"}, .enabled = true, .outputs = &s, .n_outputs = 1};
    st_config c = {.pipelines = &q, .n_pipelines = 1};
    p = st_place_new(&c, ici, &o);
    if (!p) abort();
    n = pauser(p, MIDI, 0);
    CHECK(!n && st_place_pause(p, "nord", 0));
    st_place_free(p);
    (void)unlink(lie);

    /* Autre volume du même disque : son numéro diffère, sa réserve est celle du disque du système. */
    struct stat a, b;
    char autre[] = "/dev/shm/place-XXXXXX";
    if (stat(".", &a) == 0 && stat("/dev/shm", &b) == 0 && a.st_dev != b.st_dev && mkdtemp(autre)) {
        for (int meme = 0; meme < 2; meme++) {
            vider(ST_PLACE_DISQUES);
            table("tables/fstab", "");
            snprintf(fait, sizeof fait, "/dev/carte / btrfs rw 0 0\n/dev/%s /dev/shm btrfs rw 0 0\n", meme ? "carte" : "autre");
            table("tables/montages", fait);
            s = sortie(ST_OUT_FILE, autre);
            struct statvfs v;
            CHECK(statvfs(autre, &v) == 0);
            const uint64_t taille = (uint64_t)(v.f_blocks - v.f_bfree + v.f_bavail) * v.f_frsize;
            p = st_place_new(&c, ici, &(st_place_opts){.fstab = "tables/fstab", .montages = "tables/montages"});
            if (!p) abort();
            n = pauser(p, MIDI, 0);
            st_place_lire(p, &e);
            CHECK(!n && e.connu && e.reserve == st_place_reserve(taille, meme == 1));
            st_place_free(p);
        }
        (void)rmdir(autre);
    }
    vider(ST_PLACE_DISQUES);
    vider("tables");
    vider("a1");
}

int main(void)
{
    char ici[400];
    if (!getcwd(ici, sizeof ici)) return 1;
    st_output s1[] = {sortie(ST_OUT_FILE, "a1"), sortie(ST_OUT_RINEX, "a2")}, s2[] = {sortie(ST_OUT_FILE, "b1")};
    char id1[] = "nord", id2[] = "sud";
    st_pipeline pp[] = {{.id = id1, .enabled = true, .outputs = s1, .n_outputs = 2}, {.id = id2, .enabled = true, .outputs = s2, .n_outputs = 1}};
    st_config cfg = {.pipelines = pp, .n_pipelines = 2};
    disques d = {.taille = 1000};
    st_place_opts o = {.mesurer = mesurer, .arg = &d, .reserve = 20}; /* pause à 98 % */
    size_t n;
    bool grave;
    st_place_etat e;

    /* 90 % : avertissement seulement ; 95 % : rien d'effacé le premier jour, puis le plus ancien d'abord,
     * toutes sorties du même disque réunies, et pas plus que nécessaire. */
    ecrire("a1", "20261201", "00.rtcm3", 20);
    ecrire("a1", "20261203", "00.rtcm3", 20);
    ecrire("a1", "20261226", "00.rtcm3", 20);
    ecrire("a1", "20261227", "00.rtcm3", 20);
    publier("a2", "20261202", 20);
    ecrire("a2", "notes", "gardees.txt", 5);
    ecrire("b1", "20261101", "00.rtcm3", 20);
    st_place *p = st_place_new(&cfg, ici, &o);
    if (!p) return 1;
    st_place_lire(p, &e);
    CHECK(!e.connu && !st_place_alerte(&e, &grave));
    n = passe(p, MIDI, 0, 95, true);
    st_place_lire(p, &e);
    CHECK(n == 0 && e.connu && e.niveau == ST_PLACE_BIEN && !st_place_alerte(&e, &grave));
    d.autres[0] = 810; /* 91,5 % */
    n = passe(p, MIDI, 0, 95, true);
    st_place_lire(p, &e);
    char *t = st_place_alerte(&e, &grave);
    CHECK(n == 0 && e.niveau == ST_PLACE_PROCHE && t && strstr(t, "95 %") && !grave);
    free(t);
    d.autres[0] = 860; /* 96,5 % */
    n = passe(p, MIDI, 1000, 95, true);
    CHECK(n == 0 && la("a1", "20261201")); /* avertissement commencé depuis une seconde seulement */
    st_place_jour *v = effacer(p, MIDI, ST_PLACE_DELAI_MS, 95, true, &n);
    CHECK(n == 1 && v && !strcmp(v[0].day, "20261201") && !strcmp(v[0].pipeline, "nord") && v[0].index == 0 &&
          v[0].octets == 20 && !v[0].attente);
    st_place_jours_free(v, n);
    CHECK(!la("a1", "20261201") && la("a2", "20261202") && la("a1", "20261203") && la("b1", "20261101"));
    st_place_lire(p, &e);
    CHECK(e.jours == 1 && !strcmp(e.dernier, "20261201") && e.niveau == ST_PLACE_EFFACE);

    /* L'avertissement a eu lieu : la suite n'attend plus. Le reste du dossier n'est pas touché. */
    d.autres[0] = 895;
    v = effacer(p, MIDI, ST_PLACE_DELAI_MS + 1, 95, true, &n);
    CHECK(n == 2 && v && !strcmp(v[0].day, "20261202") && v[0].index == 1 && !strcmp(v[1].day, "20261203"));
    st_place_jours_free(v, n);
    CHECK(la("a1", "20261226") && la("a1", "20261227") && la("a2", "notes") && la("b1", "20261101"));
    /* La veille et le jour en cours restent. Plus rien à effacer et disque plein : pause des enregistrements de
     * ce disque seulement. */
    d.autres[0] = 960;
    n = passe(p, MIDI, ST_PLACE_DELAI_MS + 1, 95, true);
    CHECK(n == 0 && la("a1", "20261226") && la("a1", "20261227"));
    st_place_lire(p, &e);
    t = st_place_alerte(&e, &grave);
    CHECK(e.niveau == ST_PLACE_EN_PAUSE && grave && t && strstr(t, "la diffusion continue"));
    free(t);
    CHECK(st_place_pause(p, "nord", 0) && st_place_pause(p, "nord", 1) && !st_place_pause(p, "sud", 0));
    d.autres[0] = 935; /* 98 % : la pause dure */
    n = passe(p, MIDI, ST_PLACE_DELAI_MS + 2, 95, true);
    CHECK(n == 0 && st_place_pause(p, "nord", 0));
    d.autres[0] = 915; /* 96 % : reprise, plus rien à effacer, dit clairement */
    n = passe(p, MIDI, ST_PLACE_DELAI_MS + 3, 95, true);
    st_place_lire(p, &e);
    t = st_place_alerte(&e, &grave);
    CHECK(!st_place_pause(p, "nord", 0) && e.niveau == ST_PLACE_REMPLI && !grave && t);
    free(t);
    d.autres[0] = 100;
    n = passe(p, MIDI, ST_PLACE_DELAI_MS + 4, 95, true);
    st_place_lire(p, &e);
    CHECK(e.niveau == ST_PLACE_BIEN);

    /* Disque voisin, seuil choisi plus bas, heure pas encore sûre : les deux jours les plus récents restent. */
    ecrire("b1", "20261102", "00.rtcm3", 20);
    ecrire("b1", "20261103", "00.rtcm3", 20);
    d.autres[1] = 555;
    n = passe(p, MIDI, 0, 60, false);
    CHECK(n == 0 && la("b1", "20261101"));
    v = effacer(p, MIDI, ST_PLACE_DELAI_MS, 60, false, &n);
    CHECK(n == 1 && v && !strcmp(v[0].day, "20261101") && !strcmp(v[0].pipeline, "sud"));
    st_place_jours_free(v, n);
    CHECK(la("b1", "20261102") && la("b1", "20261103"));
    /* Horloge en retard : les jours à venir ne sont pas des candidats. */
    d.autres[1] = 570;
    n = passe(p, MIDI - 60 * JOUR_MS, ST_PLACE_DELAI_MS + 1, 60, true);
    CHECK(n == 0 && la("b1", "20261102"));
    st_place_free(p);

    /* Sortie envoyée à un dépôt : les fichiers jamais envoyés sont nommés. */
    d = (disques){.taille = 1000, .autres = {900, 0}};
    s1[1].push = (char *)(uintptr_t)"depot:";
    ecrire("a2", "20261205", ".spool-1796428800.rtcm", 20);
    p = st_place_new(&cfg, ici, &o);
    if (!p) return 1;
    n = passe(p, MIDI, 0, 95, true);
    CHECK(n == 0 && la("a2", "20261205"));
    v = effacer(p, MIDI, ST_PLACE_DELAI_MS, 95, true, &n);
    CHECK(n == 1 && v && !strcmp(v[0].day, "20261205") && v[0].attente && *v[0].attente);
    st_place_jours_free(v, n);
    st_place_free(p);

    /* Disque pris par d'autres fichiers : les anciens jours ne suffiraient pas, ils restent tous, même après
     * l'avertissement, et c'est dit. */
    s1[1].push = nullptr;
    vider("a1");
    vider("a2");
    d = (disques){.taille = 10000, .autres = {9550, 0}};
    o.reserve = 201; /* pause à 98 %, écartée en redescendant sous 97 % */
    char jour[9];
    for (unsigned k = 1; k <= 20; k++) {
        snprintf(jour, sizeof jour, "202612%02u", k % 100u);
        ecrire("a1", jour, "00.rtcm3", 5);
    }
    p = st_place_new(&cfg, ici, &o);
    if (!p) return 1;
    n = passe(p, MIDI, 0, 95, true) + passe(p, MIDI, 2 * ST_PLACE_DELAI_MS, 95, true);
    st_place_lire(p, &e);
    t = st_place_alerte(&e, &grave);
    CHECK(n == 0 && la("a1", "20261201") && e.niveau == ST_PLACE_REMPLI && t && strstr(t, "ils sont gardés"));
    free(t);
    /* Seuil choisi plus bas que la place prise par le reste : rien non plus. */
    n = passe(p, MIDI, 2 * ST_PLACE_DELAI_MS + 1, 60, true);
    CHECK(n == 0 && la("a1", "20261201"));
    st_place_free(p);
    vider("a1/" ST_PLACE_MARQUE);

    /* Station mise à jour sur un disque déjà à 97,5 % : averti d'abord, une journée de marche entière,
     * redémarrages compris ; puis le strict nécessaire pour redescendre sous 97 %. */
    d.autres[0] = 9650;
    vider("a1/" ST_PLACE_MARQUE);
    vider("a2/" ST_PLACE_MARQUE);
    p = st_place_new(&cfg, ici, &o);
    if (!p) return 1;
    n = passe(p, MIDI, 5000, 95, true) + passe(p, MIDI, 15000, 95, true) +
        passe(p, MIDI, 15000 + 13 * ST_PLACE_DELAI_MS / 24, 95, true);
    st_place_lire(p, &e);
    CHECK(n == 0 && e.niveau == ST_PLACE_PROCHE);
    st_place_free(p);
    p = st_place_new(&cfg, ici, &o);
    if (!p) return 1;
    n = passe(p, MIDI, 7, 95, true) + passe(p, MIDI, 7 + 10 * ST_PLACE_DELAI_MS / 24, 95, true);
    CHECK(n == 0 && la("a1", "20261201"));
    /* Un jour en cours de reprise ou d'envoi est laissé de côté ; un dossier en cours de relecture aussi. */
    st_place_occupe(p, "nord", 0, (const char[2][9]){"20261201", ""}, true);
    n = passe(p, MIDI, 7 + 11 * ST_PLACE_DELAI_MS / 24, 95, true);
    CHECK(n == 0 && la("a1", "20261201"));
    st_place_occupe(p, "nord", 0, (const char[2][9]){"20261201", "20261203"}, false);
    v = effacer(p, MIDI, 8 + 11 * ST_PLACE_DELAI_MS / 24, 95, true, &n);
    CHECK(n == 11 && v && !strcmp(v[0].day, "20261202") && !strcmp(v[1].day, "20261204"));
    CHECK(la("a1", "20261201") && la("a1", "20261203") && la("a1", "20261214"));
    st_place_jours_free(v, n);
    /* Seuil baissé plus tard : annoncé une journée entière avant d'effacer davantage. */
    d.autres[0] = 7957;
    n = passe(p, MIDI, 9 + 11 * ST_PLACE_DELAI_MS / 24, 80, true) + passe(p, MIDI, 9 + 30 * ST_PLACE_DELAI_MS / 24, 80, true);
    CHECK(n == 0 && la("a1", "20261201"));
    n = passe(p, MIDI, 9 + 35 * ST_PLACE_DELAI_MS / 24, 80, true);
    CHECK(n == 1 && la("a1", "20261201") && !la("a1", "20261214"));
    /* Place revenue : l'avertissement suivant repart du début. */
    d.autres[0] = 100;
    n = passe(p, MIDI, 9 + 36 * ST_PLACE_DELAI_MS / 24, 95, true);
    CHECK(n == 0 && !la("a1", ST_PLACE_MARQUE));
    st_place_free(p);

    s1[1].push = (char *)(uintptr_t)"depot:";
    choix(&cfg, ici);
    s1[1].push = nullptr;
    arret(&cfg, ici);
    autres_fichiers(&cfg, ici);
    nouveau_delai(&cfg, ici);
    reserve(&cfg, ici);
    disque(&cfg, ici);
    jours(&cfg, ici);
    meme_dossier(&cfg, ici);
    par_dossier(&cfg, ici);
    regle();
    interrompu(&cfg, ici);
    jour_monte(&cfg, ici);
    autre_ecriture();
    gains(&cfg, ici);
    montages(&cfg, ici);

    if (!errors) puts("place des enregistrements : tout est bon");
    return errors != 0;
}
