/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Sauvegarde chiffrée, ce que le C fait mieux que le Rust de référence (écarts voulus, st_backup.h) :
 * la purge ne touche que les archives de cette Station, l'archive contient tout ce qu'elle annonce
 * ou dit ce qui manque, un dépôt en panne n'use pas l'historique local, rien ne reste derrière un
 * échec. Dossiers jetables, faux rclone (ST_FAUX_RCLONE_SAUVEGARDE) : aucun réseau. */
#define _GNU_SOURCE
#include "sd_th.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_backup.h"
#include "station/st_place.h"

void c_bk_purge(void);

#define ID "00112233445566aa"
#define AUTRE "ffeeddccbbaa9988"
#define EXT ".tar.gz.age"

static char D[256];
static ge_ds PUB;
static char *RECIPS[1];

[[gnu::format(printf, 1, 2)]] static const char *ch(const char *fmt, ...)
{
    static char t[8][512];
    static size_t k;
    char *p = t[k++ % 8];
    size_t n = (size_t)snprintf(p, 512, "%s/", D);
    va_list a;
    va_start(a, fmt);
    vsnprintf(p + n, 512 - n, fmt, a);
    va_end(a);
    return p;
}

static void pose(const char *path, const void *s, size_t n)
{
    FILE *f = fopen(path, "wb");
    C_CHECK(f && fwrite(s, 1, n, f) == n, "purge : fichier d'essai écrit");
    if (f) fclose(f);
}
static void texte(const char *path, const char *s) { pose(path, s, strlen(s)); }
static bool la(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static void vide(void)
{
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'/*", D);
    C_CHECK(system(cmd) == 0, "purge : dossier d'essai vidé");
    for (size_t k = 0; k < 6; k++) {
        static const char *const S[] = {"conf", "conf/secrets", "etat", "etat/receiver", "usb", "rclone"};
        (void)mkdir(ch("%s", S[k]), 0755);
    }
    texte(ch("conf/station.toml"), "# réglages\n");
    texte(ch("conf/secrets/jeton"), "J");
    texte(ch("etat/receiver/config.json"), "{}");
    texte(ch("etat/%s", "sauvegarde-id"), ID "\n");
    texte(ch("rclone/ctl"), "");
}

/* Droits des fichiers appliqués aussi à root (comme au compte du service), ou rendus. */
static void droits_ordinaires(bool oui)
{
    if (geteuid() != 0) return;
    struct __user_cap_header_struct h = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct d[2] = {0};
    const uint32_t b = 1u << CAP_DAC_OVERRIDE | 1u << CAP_DAC_READ_SEARCH;
    bool ok = syscall(SYS_capget, &h, d) == 0;
    d[0].effective = oui ? d[0].effective & ~b : d[0].effective | (d[0].permitted & b);
    C_CHECK(ok && syscall(SYS_capset, &h, d) == 0, "purge : droits de root retirés ou rendus");
}

/* Fichiers d'un dossier dont le nom contient `motif` ; le dernier dans `nom` (nullable). */
static size_t combien(const char *dir, const char *motif, char *nom, size_t cap)
{
    DIR *d = opendir(dir);
    size_t n = 0;
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (e->d_name[0] != '.' && strstr(e->d_name, motif)) {
            n++;
            if (nom) snprintf(nom, cap, "%s", e->d_name);
        }
    if (d) closedir(d);
    return n;
}

static struct {
    bool fini;
    bool ok, local, remote;
    uint64_t skipped;
    char file[256], error[1024];
    struct event_base *b;
} R;
static void fini(void *arg, const st_bk_status *st)
{
    (void)arg;
    R.fini = true;
    R.ok = st->ok;
    R.local = st->local;
    R.remote = st->remote;
    R.skipped = st->skipped;
    snprintf(R.file, sizeof R.file, "%s", st->file ? st->file : "");
    snprintf(R.error, sizeof R.error, "%s", st->error ? st->error : "");
    event_base_loopbreak(R.b);
}

static st_backup_config regle(const char *dir, const char *remote, uint64_t keep)
{
    return (st_backup_config){.dir = (char *)dir, .remote = (char *)remote, .recipients = RECIPS, .n_recipients = 1,
                              .every_h = 24, .keep = keep};
}

static void jouer(const st_backup_config *cfg, const char *station, const char *const *nommes, size_t n)
{
    memset(&R, 0, sizeof R);
    R.b = event_base_new();
    st_bk_run *r = st_backup_run_once(R.b, cfg, station, ch("conf"), ch("etat"), nullptr, 0, fini, nullptr);
    if (r && st_backup_run_files(r, nommes, n)) event_base_dispatch(R.b);
    event_base_free(R.b);
    C_CHECK(R.fini, "purge : sauvegarde terminée");
}

/* L'archive de `R` contient `rel`. */
static bool contient(const char *dir, const char *rel)
{
    char a[800];
    snprintf(a, sizeof a, "%s/%s", dir, R.file);
    sj *l = nullptr;
    ge_ds e = {0};
    bool yes = false;
    if (st_backup_list(a, ch("../%s.cle", strrchr(D, '/') + 1), &l, &e))
        for (size_t k = 0; k < sj_len(l) && !yes; k++) {
            const char *p;
            size_t n;
            yes = sj_as_str(sj_at(sj_at(l, k), 0), &p, &n) && n == strlen(rel) && !memcmp(p, rel, n);
        }
    sj_free(l);
    ge_ds_free(&e);
    return yes;
}

/* Archives d'autres Stations et fichiers proches dans le même dossier : jamais effacés. */
static const char *const ETRANGERS[] = {
    "rtkc-station-base-nord-20200101T000000Z" EXT,           /* nom qui commence pareil, ancien nom */
    "rtkc-station-base-nord-" ID "-20200101T000000Z" EXT,    /* id copié (carte recopiée), autre nom */
    "rtkc-station-base-2-" AUTRE "-20200101T000000Z" EXT,
    "rtkc-station-base-" AUTRE "-20200101T000000Z" EXT,      /* même nom, autre Station */
    "rtkc-station-base-20200109T000000Z" EXT,                /* même nom, ancien, pas au journal */
    "rtkc-station-base-" ID "-20200101T000000Z-copie" EXT,   /* date pas seule */
    "rtkc-station-base-" ID "-2020" EXT,
    "rtkc-station-base-" ID "-2020010aT000000Z" EXT,         /* bonne longueur, pas une date */
    "rtkc-station-base-" ID "-20200101T00000xZ" EXT,
    "rtkc-station-base-" ID "-20200101-000000Z" EXT,
    "rtkc-station-base-" ID "-20200101T000000Z" EXT ".vieux",
};
#define NE (sizeof ETRANGERS / sizeof ETRANGERS[0])

static void c_purge(void)
{
    for (int depot = 0; depot < 2; depot++) {
        vide();
        const char *dir = depot ? ch("rclone/depot/x") : ch("usb");
        (void)mkdir(ch("rclone/depot"), 0755);
        (void)mkdir(ch("rclone/depot/x"), 0755);
        char d[512];
        snprintf(d, sizeof d, "%s", dir);
        for (size_t k = 0; k < NE; k++) texte(ch("%s/%s", d + strlen(D) + 1, ETRANGERS[k]), "x");
        /* les siennes : deux avec l'identifiant, deux anciennes notées au journal */
        texte(ch("%s/rtkc-station-base-" ID "-20200103T000000Z" EXT, d + strlen(D) + 1), "x");
        texte(ch("%s/rtkc-station-base-" ID "-20200104T000000Z" EXT, d + strlen(D) + 1), "x");
        texte(ch("%s/rtkc-station-base-20200101T000000Z" EXT, d + strlen(D) + 1), "x");
        texte(ch("%s/rtkc-station-base-20200102T000000Z" EXT, d + strlen(D) + 1), "x");
        texte(ch("etat/backups.jsonl"),
                "{\"ok\":true,\"file\":\"rtkc-station-base-20200101T000000Z" EXT "\"}\npas du JSON\n"
                                        "{\"ok\":true,\"file\":\"rtkc-station-base-20200102T000000Z" EXT "\"}\n");
        st_backup_config cfg = depot ? regle(nullptr, "depot:x", 2) : regle(d, nullptr, 2);
        jouer(&cfg, "Base", nullptr, 0);
        C_CHECK(R.ok && !R.error[0], "purge : sauvegarde réussie, sans avis");
        size_t restent = 0;
        for (size_t k = 0; k < NE; k++) restent += la(ch("%s/%s", d + strlen(D) + 1, ETRANGERS[k]));
        C_CHECK(restent == NE, depot
                ? "purge du dépôt : les archives des autres restent" : "purge : les archives des autres restent");
        char neuf[800];
        snprintf(neuf, sizeof neuf, "%s/%s", d, R.file);
        C_CHECK(la(neuf) && strstr(R.file, "rtkc-station-base-" ID "-2") == R.file,
                "purge : l'archive neuve est là, avec l'identifiant");
        C_CHECK(la(ch("%s/rtkc-station-base-" ID "-20200104T000000Z" EXT, d + strlen(D) + 1)) &&
                    !la(ch("%s/rtkc-station-base-" ID "-20200103T000000Z" EXT, d + strlen(D) + 1)) &&
                    !la(ch("%s/rtkc-station-base-20200101T000000Z" EXT, d + strlen(D) + 1)) &&
                    !la(ch("%s/rtkc-station-base-20200102T000000Z" EXT, d + strlen(D) + 1)),
                "purge : des siennes, il reste les deux plus récentes");
    }
    /* Horloge revenue en arrière : des archives « du futur », et celle qu'on vient de faire reste. */
    vide();
    for (int k = 1; k < 4; k++) texte(ch("usb/rtkc-station-base-" ID "-2099010%dT000000Z" EXT, k), "x");
    char usb[512];
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    st_backup_config cfg = regle(usb, nullptr, 1);
    jouer(&cfg, "Base", nullptr, 0);
    C_CHECK(R.ok && la(ch("usb/%s", R.file)), "purge : l'archive neuve jamais effacée, même si l'heure a reculé");
}

/* Ce que la purge n'a pas pu effacer est dit, sans mettre la sauvegarde en échec. */
static void c_purge_impossible(void)
{
    vide();
    char usb[512];
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    (void)mkdir(ch("rclone/depot"), 0755);
    (void)mkdir(ch("rclone/depot/x"), 0755);
    texte(ch("rclone/depot/x/rtkc-station-base-" ID "-20200101T000000Z" EXT), "x");
    st_backup_config rem = regle(nullptr, "depot:x", 1);
    texte(ch("rclone/ctl"), "faillsf\n");
    jouer(&rem, "Base", nullptr, 0);
    C_CHECK(R.ok && R.remote && !strcmp(R.error, "purge du dépôt impossible : rclone lsf : lsf impossible"),
            "purge du dépôt sans droit de lister : signalée");
    texte(ch("rclone/ctl"), "faildelete\n");
    jouer(&rem, "Base", nullptr, 0);
    C_CHECK(R.ok && R.remote && strstr(R.error, "purge du dépôt impossible (") && strstr(R.error,
            "suppression impossible"),
            "purge du dépôt sans droit d'effacer : signalée");
    /* un dossier au nom d'une archive : il ne s'efface pas comme un fichier */
    (void)mkdir(ch("usb/rtkc-station-base-" ID "-20200101T000000Z" EXT), 0755);
    st_backup_config loc = regle(usb, nullptr, 1);
    jouer(&loc, "Base", nullptr, 0);
    C_CHECK(R.ok && R.local && strstr(R.error, "impossible (1 ancienne(s) archive(s) gardée(s))"),
            "purge locale en échec : signalée");
}

/* Deux Stations de même nom, chacune son état : identifiants tirés, différents, gardés. */
static void c_identifiant(void)
{
    vide();
    unlink(ch("etat/%s", "sauvegarde-id"));
    char usb[512], un[256], deux[256];
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    st_backup_config cfg = regle(usb, nullptr, 1);
    jouer(&cfg, "Ma base", nullptr, 0);
    snprintf(un, sizeof un, "%s", R.file);
    struct stat st;
    C_CHECK(R.ok && stat(ch("etat/%s", "sauvegarde-id"), &st) == 0 && st.st_size == 17, "identifiant : tiré et gardé");
    C_CHECK(!contient(usb, "etat/sauvegarde-id"), "identifiant : pas dans l'archive");
    unlink(ch("etat/%s", "sauvegarde-id"));
    unlink(ch("etat/backups.jsonl"));
    jouer(&cfg, "Ma base", nullptr, 0);
    snprintf(deux, sizeof deux, "%s", R.file);
    C_CHECK(strcmp(un, deux) && la(ch("usb/%s", un)) && la(ch("usb/%s", deux)),
            "identifiant : deux Stations de même nom gardent chacune la sienne");
    jouer(&cfg, "Ma base", nullptr, 0);
    C_CHECK(!strncmp(R.file, deux, strlen("rtkc-station-ma-base-") + 16),
            "identifiant : le même à la sauvegarde suivante");
    /* illisible : un neuf, la sauvegarde se fait */
    texte(ch("etat/%s", "sauvegarde-id"), "../../x\n");
    jouer(&cfg, "Ma base", nullptr, 0);
    C_CHECK(R.ok && !strstr(R.file, "/") &&
                strstr(R.error, "identifiant des sauvegardes illisible, remplacé") == R.error,
            "identifiant : fichier abîmé remplacé, et c'est dit");
    jouer(&cfg, "Ma base", nullptr, 0);
    C_CHECK(R.ok && !R.error[0], "identifiant : remplacement dit une seule fois");
    /* dossier d'état en lecture seule : un seul identifiant, gardé une fois la panne finie */
    vide();
    unlink(ch("etat/%s", "sauvegarde-id"));
    char noms[3][256];
    for (int k = 0; k < 3; k++) {
        if (k) usleep(1050000); /* nom daté à la seconde */
        (void)chmod(ch("etat"), k < 2 ? 0555 : 0755);
        droits_ordinaires(true);
        jouer(&cfg, "Ma base", nullptr, 0);
        droits_ordinaires(false);
        (void)chmod(ch("etat"), 0755);
        snprintf(noms[k], sizeof noms[k], "%s", R.file);
        C_CHECK(R.ok && !!strstr(R.error, "identifiant des sauvegardes non enregistré") == (k < 2),
                "identifiant : non enregistré, dit pendant la panne seulement");
    }
    size_t pre = strlen("rtkc-station-ma-base-") + 16;
    C_CHECK(!strncmp(noms[0], noms[1], pre) && !strncmp(noms[0], noms[2], pre) && la(ch("etat/%s", "sauvegarde-id")),
            "identifiant : le même pendant la panne et après");
    C_CHECK(combien(usb, EXT, nullptr, 0) == 1 && la(ch("usb/%s", noms[2])),
            "identifiant : les archives faites pendant la panne sont purgées");
}

/* Sous secrets/ et receiver/, rien n'est laissé de côté sans le dire. */
static void c_muets(void)
{
    vide();
    char usb[512];
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    st_backup_config b = regle(usb, nullptr, 9);
    /* dossier lisible mais non traversable : les noms se lisent, pas les fichiers */
    (void)chmod(ch("etat/receiver"), 0600);
    droits_ordinaires(true);
    jouer(&b, "Base", nullptr, 0);
    droits_ordinaires(false);
    (void)chmod(ch("etat/receiver"), 0755);
    C_CHECK(R.ok && R.skipped == 1 && strstr(R.error, "archive incomplète, 1 élément") &&
                strstr(R.error, "etat/receiver/config.json (") && contient(usb, "secrets/jeton"),
            "dossier non traversable : ses fichiers sont dits manquants");
    /* sous-dossier illisible */
    (void)mkdir(ch("conf/secrets/a"), 0755);
    texte(ch("conf/secrets/a/f"), "F");
    (void)chmod(ch("conf/secrets/a"), 0);
    droits_ordinaires(true);
    jouer(&b, "Base", nullptr, 0);
    droits_ordinaires(false);
    (void)chmod(ch("conf/secrets/a"), 0755);
    C_CHECK(R.ok && R.skipped == 1 && strstr(R.error, "secrets/a/ (") && contient(usb, "secrets/jeton"),
            "sous-dossier illisible : dit, le reste est archivé");
    /* dossier d'état inaccessible */
    vide();
    (void)mkdir(ch("clos"), 0755);
    (void)mkdir(ch("clos/etat"), 0755);
    (void)chmod(ch("clos"), 0);
    st_bk_collected c;
    ge_ds e = {0};
    droits_ordinaires(true);
    bool ok = st_backup_collect(ch("conf"), ch("clos/etat"), nullptr, 0, &c, &e);
    droits_ordinaires(false);
    (void)chmod(ch("clos"), 0755);
    C_CHECK(ok && c.ns == 1 && !strcmp(c.skipped[0].rel, "etat"), "dossier d'état inaccessible : dit");
    if (ok) st_bk_collected_free(&c);
    ge_ds_free(&e);
    /* écartés par nature */
    static const char *const REP[] = {"secrets/a", "secrets/a/b", "secrets/a/b/c", "secrets/.cache", ".git"};
    for (size_t k = 0; k < 5; k++) (void)mkdir(ch("conf/%s", REP[k]), 0755);
    static const char *const FIC[] = {"secrets/a/b/f", "secrets/a/b/c/f", "secrets/.cache/f", ".git/f", "secrets/k.part",
                                      "secrets/nomme.part", "secrets/x" EXT ".part", "x.part"};
    for (size_t k = 0; k < 8; k++) texte(ch("conf/%s", FIC[k]), "x");
    C_CHECK(mkfifo(ch("conf/secrets/tube"), 0600) == 0, "écarts : tube posé");
    const char *nomme = "secrets/nomme.part";
    jouer(&b, "Base", &nomme, 1);
    C_CHECK(R.ok && R.skipped == 4 && strstr(R.error, "archive incomplète, 4 élément") &&
                strstr(R.error, "secrets/.cache (dossier caché)") &&
                strstr(R.error, "secrets/a/b/c (sous-dossier trop profond)") &&
                strstr(R.error, "secrets/k.part (fichier inachevé)") &&
                strstr(R.error, "secrets/tube (pas un fichier ordinaire)"),
            "écarts : dossier caché, trop profond, .part et tube dits");
    C_CHECK(contient(usb, "secrets/a/b/f") && contient(usb, nomme), "écarts : le reste est pris, et le .part nommé");
}

/* Archives rangées dans le dossier de la configuration ou de l'état : rien ne manque. */
static void c_dossier(void)
{
    static const char *const OU[] = {"conf", "etat", "conf/secrets", "."};
    for (size_t k = 0; k < 4; k++) {
        vide();
        char d[512];
        snprintf(d, sizeof d, "%s", ch("%s", OU[k]));
        st_backup_config cfg = regle(d, nullptr, 3);
        jouer(&cfg, "Base", nullptr, 0);
        C_CHECK(R.ok && !R.error[0] && contient(d, "station.toml") && contient(d, "secrets/jeton") &&
                    contient(d, "etat/receiver/config.json"),
                "dossier des copies chez la configuration ou l'état : archive entière");
        texte(ch("%s/vieille" EXT, OU[k]), "x");
        jouer(&cfg, "Base", nullptr, 0);
        C_CHECK(R.ok && !contient(d, "secrets/vieille" EXT) && !contient(d, "vieille" EXT),
                "les archives n'entrent pas dans l'archive");
    }
    /* Même effet par une sortie de fichiers ; secrets/ lui-même en sortie : dit. */
    vide();
    st_bk_collected c;
    ge_ds e = {0};
    const char *ex[1] = {ch("conf")};
    bool ok = st_backup_collect(ch("conf"), ch("etat"), ex, 1, &c, &e);
    size_t vus = 0;
    for (size_t k = 0; ok && k < c.nf; k++) vus += !strcmp(c.files[k].rel, "secrets/jeton");
    C_CHECK(ok && vus == 1, "sortie de fichiers dans le dossier de la configuration : secrets/ pris");
    if (ok) st_bk_collected_free(&c);
    ex[0] = ch("conf/secrets");
    ok = st_backup_collect(ch("conf"), ch("etat"), ex, 1, &c, &e);
    C_CHECK(ok && c.ns == 1 && !strcmp(c.skipped[0].rel, "secrets"),
            "sortie de fichiers dans secrets/ : écart signalé");
    if (ok) st_bk_collected_free(&c);
    ge_ds_free(&e);
}

/* Fichiers nommés par la configuration, hors de secrets/. */
static void c_nommes(void)
{
    vide();
    (void)mkdir(ch("dehors"), 0755);
    texte(ch("dehors/ac.crt"), "AC");
    texte(ch("dehors/cible"), "S");
    texte(ch("conf/caster.pwd"), "motdepasse");
    C_CHECK(symlink(ch("dehors/cible"), ch("conf/secrets/lien")) == 0, "fichiers nommés : lien posé");
    (void)mkdir(ch("conf/rep"), 0755);
    char toml[2048];
    snprintf(toml, sizeof toml,
             "[station]\nname = \"Base\"\n[api]\npassword_file = \"secrets/jeton\"\n[[pipeline]]\nid = \"a\"\n"
             "[[pipeline.input]]\nkind = \"ntrip\"\nhost = \"h\"\nmountpoint = \"M\"\n"
             "user = \"u\"\npassword_file = \"./secrets/lien\"\n"
             "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"h\"\nport = 2101\n"
             "mountpoint = \"M\"\npassword_file = \"caster.pwd\"\n"
             "tls = true\nca_file = \"%s\"\n"
             "[hub]\nurl = \"http://127.0.0.1\"\ntoken_file = \"rep\"\nca_file = \"absent.crt\"\n",
             ch("dehors/ac.crt"));
    texte(ch("conf/ma-base.conf"), toml);
    st_config cfg;
    bool ok = st_config_parse(toml, strlen(toml), &cfg);
    C_CHECK(ok, "fichiers nommés : configuration lue");
    if (!ok) return;
    const char **v = nullptr;
    size_t n = 0;
    ok = st_backup_config_files(&cfg, ch("conf/ma-base.conf"), &v, &n);
    C_CHECK(ok && n == 7, "fichiers nommés : tous relevés");
    char usb[512];
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    st_backup_config b = regle(usb, nullptr, 3);
    jouer(&b, "Base", v, n);
    C_CHECK(R.ok && contient(usb, "caster.pwd") && contient(usb, "ma-base.conf") && contient(usb, "secrets/lien") &&
                contient(usb, "secrets/jeton"),
            "fichiers nommés : dans l'archive");
    /* lien nommé par son chemin complet ou par « .. », hors du dossier : au chemin écrit, pas à celui
     * de sa cible */
    C_CHECK(symlink("cible", ch("dehors/lien")) == 0, "fichiers nommés : lien hors du dossier posé");
    const char *w[] = {ch("dehors/lien"), "../dehors/ac.crt", ch("conf/secrets/lien")};
    st_bk_collected c;
    ge_ds e = {0};
    ok = st_backup_collect(ch("conf"), ch("etat"), nullptr, 0, &c, &e) &&
         st_backup_collect_named(ch("conf"), ch("etat"), w, 3, &c, &e);
    size_t vus = 0;
    for (size_t k = 0; ok && k < c.nf; k++)
        vus += !strncmp(c.files[k].rel, "ailleurs", 8) &&
               (!strcmp(c.files[k].rel + 8, w[0]) || !strcmp(c.files[k].rel + 8, ch("dehors/ac.crt")));
    for (size_t k = 0; ok && k < c.nf; k++) vus += !strcmp(c.files[k].rel, "secrets/lien");
    C_CHECK(ok && vus == 3 && c.ns == 0, "fichiers nommés : un lien garde le chemin écrit dans la configuration");
    if (ok) st_bk_collected_free(&c);
    ge_ds_free(&e);
    char rel[600];
    snprintf(rel, sizeof rel, "ailleurs%s", ch("dehors/ac.crt"));
    C_CHECK(contient(usb, rel), "fichiers nommés : fichier d'un autre dossier, sous ailleurs/");
    C_CHECK(R.skipped == 1 && strstr(R.error, "archive incomplète, 1 élément") && strstr(R.error,
            "rep (pas un fichier ordinaire)"),
            "fichiers nommés : ce qui manque est dit, un fichier absent non");
    free(v);
    st_config_free(&cfg);
}

/* Deux restaurations de la même archive ne doivent pas cloner la liaison d'une Station. */
static const char *const LOCAUX[] = {".station-ed25519", ".station-liaison.json",
                                     "secrets/liaison-base-token", "secrets/liaison-source-base-h-m"};
static const char *const COMMUNS[] = {"station.toml", "secrets/liaison-base-ca.pem", "secrets/pairing-base-token",
                                     "secrets/caster-base-h-m"};

static bool collecte_contient(const st_bk_collected *c, const char *nom)
{
    for (size_t i = 0; i < c->nf; ++i)
        if (!strcmp(c->files[i].rel, nom)) return true;
    return false;
}

static void restaurer_liaison(const char *archive, const char *dossier, size_t attendus)
{
    ge_ds e = {0};
    size_t n = 0;
    bool ok = st_backup_restore(archive, ch("../%s.cle", strrchr(D, '/') + 1), ch("%s", dossier), &n, &e);
    C_CHECK(ok && n == attendus, "archive chiffrée : restauration et décompte des fichiers effectivement posés");
    ge_ds_free(&e);
    for (size_t i = 0; i < sizeof LOCAUX / sizeof *LOCAUX; ++i)
        C_CHECK(!la(ch("%s/%s", dossier, LOCAUX[i])), "archive chiffrée : aucun identifiant de liaison restauré");
    C_CHECK(!la(ch("%s/etat/.station-liaison.json", dossier)), "archive chiffrée : aucune demande en attente");
    for (size_t i = 0; i < sizeof COMMUNS / sizeof *COMMUNS; ++i)
        C_CHECK(la(ch("%s/%s", dossier, COMMUNS[i])), "archive chiffrée : réglages, autorité et anciens secrets conservés");
}

static void c_liaison(void)
{
    vide();
    for (size_t i = 0; i < sizeof LOCAUX / sizeof *LOCAUX; ++i)
        texte(ch("conf/%s", LOCAUX[i]), "TEMOIN_NON_TRANSFERABLE");
    texte(ch("etat/.station-liaison.json"), "TEMOIN_NON_TRANSFERABLE");
    for (size_t i = 1; i < sizeof COMMUNS / sizeof *COMMUNS; ++i)
        texte(ch("conf/%s", COMMUNS[i]), "TEMOIN_A_GARDER");
    static const char toml[] =
        "[[pipeline]]\nid='base'\n[[pipeline.input]]\nkind='tcp'\naddress='127.0.0.1:9'\n"
        "[[pipeline.output]]\nkind='ntrip'\nhost='h'\nmountpoint='M'\n"
        "password_file='./secrets/liaison-source-base-h-m'\n"
        "[hub]\nurl='https://127.0.0.1'\ntoken_file='secrets/liaison-base-token'\n"
        "ca_file='secrets/liaison-base-ca.pem'\n";
    texte(ch("conf/station.toml"), toml);
    ge_ds e = {0};
    st_bk_collected c = {0};
    bool ok = st_backup_collect(ch("conf"), ch("etat"), nullptr, 0, &c, &e);
    C_CHECK(ok && !c.ns && !collecte_contient(&c, ".station-liaison.json") &&
                !collecte_contient(&c, "etat/.station-liaison.json") && !collecte_contient(&c, LOCAUX[2]) &&
                !collecte_contient(&c, LOCAUX[3]), "archive chiffrée : la collecte du dossier exclut la liaison");
    st_config cfg = {0};
    const char **v = nullptr;
    size_t n = 0;
    ok = ok && st_config_parse(toml, strlen(toml), &cfg) &&
         st_backup_config_files(&cfg, ch("conf/station.toml"), &v, &n) &&
         st_backup_collect_named(ch("conf"), ch("etat"), v, n, &c, &e);
    free(v);
    st_config_free(&cfg);
    C_CHECK(symlink("secrets/liaison-base-token", ch("conf/alias")) == 0, "archive chiffrée : lien fictif créé");
    const char *autres[] = {ch("conf/.station-ed25519"), ".station-liaison.json", "alias"};
    ok = ok && st_backup_collect_named(ch("conf"), ch("etat"), autres, 3, &c, &e);
    C_CHECK(ok && !c.ns, "archive chiffrée : références de configuration vérifiées sans fausse alerte");
    C_CHECK(!collecte_contient(&c, "alias"), "archive chiffrée : une référence indirecte garde l'identifiant local");
    for (size_t i = 0; i < sizeof LOCAUX / sizeof *LOCAUX; ++i)
        C_CHECK(!collecte_contient(&c, LOCAUX[i]), "archive chiffrée : une référence ne réintroduit pas un secret local");
    uint8_t (*pks)[32] = nullptr;
    ge_ds archive = {0};
    ok = ok && st_backup_recipients(RECIPS, 1, &pks, &e) &&
         st_backup_write_archive(&c, (const uint8_t(*)[32])pks, 1, "Base", 1766241120, &n, &archive, &e);
    C_CHECK(ok && n == c.nf, "archive chiffrée : écriture avec le manifeste ordinaire");
    if (ok) {
        char chemin[512];
        snprintf(chemin, sizeof chemin, "%s", ch("usb/essai" EXT));
        pose(chemin, archive.s, archive.len);
        restaurer_liaison(chemin, "premiere", n);
        restaurer_liaison(chemin, "seconde", n);
    }
    st_bk_collected_free(&c);
    ge_ds_free(&archive);
    /* Archive antérieure : sa liste est construite explicitement, sans passer par la collecte actuelle. */
    st_bk_file fichiers[8];
    for (size_t i = 0; i < 8; ++i) {
        const char *rel = i < 4 ? LOCAUX[i] : COMMUNS[i - 4];
        fichiers[i] = (st_bk_file){.path = (char *)ch("conf/%s", rel), .rel = (char *)rel};
    }
    st_bk_collected ancien = {.files = fichiers, .nf = 8};
    archive = (ge_ds){0};
    ok = pks && st_backup_write_archive(&ancien, (const uint8_t(*)[32])pks, 1, "Base", 1766241120, &n, &archive, &e);
    C_CHECK(ok && n == 8, "archive chiffrée antérieure : tous les fichiers témoins sont présents");
    if (ok) {
        char chemin[512];
        snprintf(chemin, sizeof chemin, "%s", ch("usb/ancienne" EXT));
        pose(chemin, archive.s, archive.len);
        restaurer_liaison(chemin, "ancienne", 4);
    }
    ge_ds_free(&archive);
    ge_ds_free(&e);
    free(pks);
}

/* Un fichier illisible n'arrête plus la sauvegarde ; il est dit. */
static void c_illisible(void)
{
    vide();
    texte(ch("conf/station.toml.vieux"), "x");
    st_bk_collected c;
    ge_ds e = {0}, a = {0};
    bool ok = st_backup_collect(ch("conf"), ch("etat"), nullptr, 0, &c, &e);
    C_CHECK(ok && c.nf == 4, "fichier illisible : quatre fichiers relevés");
    /* devenu un dossier : lecture refusée, même pour root */
    unlink(ch("conf/station.toml.vieux"));
    (void)mkdir(ch("conf/station.toml.vieux"), 0755);
    uint8_t(*pks)[32] = nullptr;
    size_t n = 0;
    ok = ok && st_backup_recipients(RECIPS, 1, &pks, &e) &&
         st_backup_write_archive(&c, (const uint8_t(*)[32])pks, 1, "x", 1700000000, &n, &a, &e);
    C_CHECK(ok && n == 3 && c.ns == 1 && !strcmp(c.skipped[0].rel, "station.toml.vieux"),
            "fichier illisible : écarté, les autres archivés");
    free(pks);
    st_bk_collected_free(&c);
    ge_ds_free(&e);
    ge_ds_free(&a);
    /* droits refusés */
    vide();
    texte(ch("conf/station.toml.vieux"), "x");
    (void)chmod(ch("conf/station.toml.vieux"), 0);
    char usb[512];
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    st_backup_config b = regle(usb, nullptr, 3);
    droits_ordinaires(true);
    jouer(&b, "Base", nullptr, 0);
    droits_ordinaires(false);
    C_CHECK(R.ok && R.skipped == 1 && strstr(R.error, "station.toml.vieux (") && contient(usb, "secrets/jeton"),
            "fichier d'un autre compte : écarté, sauvegarde faite et avis");
}

/* Restes : échec d'écriture, arrêt brutal, arrêt pendant l'envoi. */
static void c_restes(void)
{
    vide();
    char usb[512];
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    st_backup_config b = regle(usb, nullptr, 3);
    /* écriture refusée au-delà de 4 Kio (comme un disque plein) */
    static char gros[65536];
    uint32_t x = 12345;
    for (size_t k = 0; k < sizeof gros; k++) gros[k] = (char)((x = x * 1103515245u + 12345u) >> 16);
    pose(ch("conf/secrets/gros"), gros, sizeof gros);
    struct rlimit avant, lim;
    (void)getrlimit(RLIMIT_FSIZE, &avant);
    lim = avant;
    lim.rlim_cur = 4096;
    void (*sig)(int) = signal(SIGXFSZ, SIG_IGN);
    C_CHECK(setrlimit(RLIMIT_FSIZE, &lim) == 0, "restes : limite de taille posée");
    jouer(&b, "Base", nullptr, 0);
    (void)setrlimit(RLIMIT_FSIZE, &avant);
    (void)signal(SIGXFSZ, sig);
    C_CHECK(!R.ok && R.error[0] && combien(usb, "", nullptr, 0) == 0,
            "restes : échec d'écriture sans fichier .part laissé");
    unlink(ch("conf/secrets/gros"));
    /* « .part » d'un arrêt brutal ; celui d'une autre Station et celui d'une sauvegarde en cours restent */
    texte(ch("usb/rtkc-station-base-" ID "-20200101T000000Z" EXT ".part"), "x");
    texte(ch("usb/rtkc-station-base-" ID "-20200102T000000Z" EXT ".part"), "x");
    texte(ch("usb/rtkc-station-base-" AUTRE "-20200101T000000Z" EXT ".part"), "x");
    texte(ch("usb/rtkc-station-base-20200101T000000Z" EXT ".part"), "x");
    int tenu = open(ch("usb/rtkc-station-base-" ID "-20200102T000000Z" EXT ".part"), O_WRONLY | O_CLOEXEC);
    C_CHECK(tenu >= 0 && flock(tenu, LOCK_EX | LOCK_NB) == 0, "restes : sauvegarde en cours simulée");
    jouer(&b, "Base", nullptr, 0);
    if (tenu >= 0) close(tenu);
    C_CHECK(R.ok && !la(ch("usb/rtkc-station-base-" ID "-20200101T000000Z" EXT ".part")) && combien(usb, ".part",
            nullptr, 0) == 3,
            "restes : le sien, abandonné, est effacé ; pas les autres");
    /* envoi abandonné (arrêt de la Station), puis arrêt brutal : sauvegardes-envoi se vide */
    st_backup_config rem = regle(nullptr, "depot:x", 3);
    struct event_base *eb = event_base_new();
    R.b = eb;
    st_bk_run *r = st_backup_run_once(eb, &rem, "Base", ch("conf"), ch("etat"), nullptr, 0, fini, nullptr);
    /* l'archive est écrite dans un fil : l'envoi commence à un tour de boucle suivant */
    for (int k = 0; k < 3 && combien(ch("etat/sauvegardes-envoi"), EXT, nullptr, 0) == 0; k++) (void)event_base_loop(eb, EVLOOP_ONCE);
    C_CHECK(combien(ch("etat/sauvegardes-envoi"), EXT, nullptr, 0) == 1, "restes : envoi en cours");
    /* une autre sauvegarde (demandée à la main) pendant cet envoi ne lui retire pas son archive */
    jouer(&b, "Base", nullptr, 0);
    C_CHECK(R.ok && combien(ch("etat/sauvegardes-envoi"), EXT, nullptr, 0) == 1,
            "restes : archive en cours d'envoi gardée par une autre sauvegarde");
    R.b = eb;
    st_backup_run_cancel(r);
    event_base_free(eb);
    C_CHECK(combien(ch("etat/sauvegardes-envoi"), "", nullptr, 0) == 0, "restes : envoi abandonné, archive effacée");
    texte(ch("etat/sauvegardes-envoi/rtkc-station-ancien-nom-20200101T000000Z" EXT), "x");
    texte(ch("etat/sauvegardes-envoi/note.txt"), "x");
    jouer(&rem, "Base", nullptr, 0);
    C_CHECK(R.ok && R.remote && combien(ch("etat/sauvegardes-envoi"), EXT, nullptr, 0) == 0 &&
            la(ch("etat/sauvegardes-envoi/note.txt")),
            "restes : archive orpheline d'un arrêt brutal effacée à la sauvegarde suivante");
    /* copies rangées dans sauvegardes-envoi même : ce ne sont pas des restes */
    char env[512];
    snprintf(env, sizeof env, "%s", ch("etat/sauvegardes-envoi"));
    texte(ch("etat/sauvegardes-envoi/rtkc-station-base-" ID "-20200101T000000Z" EXT), "x");
    st_backup_config ici = regle(env, nullptr, 3);
    jouer(&ici, "Base", nullptr, 0);
    C_CHECK(R.ok && combien(env, EXT, nullptr, 0) == 2, "restes : copies gardées dans sauvegardes-envoi intactes");
}

/* ---- Dépôt en panne : la boucle renvoie la même archive ------------------------------------ */
typedef struct {
    st_bk_loop *l;
    struct event_base *b;
    struct event *moi;
    int n;
    struct event *minuteur;
    st_backup_config *cfg; /* réglage à remettre une fois la sauvegarde lancée, ou nullptr */
    uint32_t every_h;
} attente;

static void tic(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    attente *w = arg;
    if (!st_backup_loop_busy(w->l) || ++w->n > 1000) event_base_loopbreak(w->b);
}

static int trouve(const struct event_base *b, const struct event *e, void *arg)
{
    (void)b;
    attente *w = arg;
    if (e != w->moi) w->minuteur = (struct event *)(uintptr_t)e;
    return 0;
}

/* Le minuteur de la boucle échoit (sans attendre l'heure), puis la sauvegarde se termine. */
static void echeance(attente *w)
{
    w->minuteur = nullptr;
    w->n = 0;
    (void)event_base_foreach_event(w->b, trouve, w);
    C_CHECK(w->minuteur != nullptr, "dépôt en panne : minuteur de la boucle armé");
    if (!w->minuteur) return;
    event_active(w->minuteur, EV_TIMEOUT, 0);
    (void)event_base_loop(w->b, EVLOOP_ONCE);
    /* laissé à 0 (refusé dans station.toml), la boucle repartirait aussitôt, sans jamais être vue libre */
    if (w->cfg) w->cfg->every_h = w->every_h;
    if (st_backup_loop_busy(w->l)) (void)event_base_dispatch(w->b);
    C_CHECK(!st_backup_loop_busy(w->l), "dépôt en panne : sauvegarde terminée");
}

/* Archive la plus récente de `ID` dans un dossier. */
static void dernier(const char *dir, char *nom, size_t cap)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    nom[0] = 0;
    while (d && (e = readdir(d)))
        if (strstr(e->d_name, "-" ID "-") && strcmp(e->d_name, nom) > 0) snprintf(nom, cap, "%s", e->d_name);
    if (d) closedir(d);
}

static void c_panne(void)
{
    vide();
    char usb[512], nom[256] = "", nom2[256] = "";
    snprintf(usb, sizeof usb, "%s", ch("usb"));
    for (int k = 1; k < 4; k++) texte(ch("usb/rtkc-station-base-" ID "-2020010%dT000000Z" EXT, k), "x");
    texte(ch("rclone/ctl"), "failcopy\n");
    st_backup_config cfg = regle(usb, "depot:x", 3);
    setenv("STATION_BACKUP_DELAY_S", "100000", 1);
    attente w = {.b = event_base_new()};
    w.l = st_backup_loop_start(w.b, &cfg, "Base", ch("conf"), ch("etat"), nullptr, 0);
    unsetenv("STATION_BACKUP_DELAY_S");
    w.moi = event_new(w.b, -1, EV_PERSIST, tic, &w);
    struct timeval tv = {0, 10000};
    C_CHECK(w.l && w.moi && event_add(w.moi, &tv) == 0, "dépôt en panne : boucle lancée");
    for (int k = 0; k < 4; k++) {
        echeance(&w);
        if (k < 2) usleep(1050000); /* nom daté à la seconde : une archive refaite serait vue */
    }
    C_CHECK(la(ch("usb/rtkc-station-base-" ID "-20200102T000000Z" EXT)) &&
            la(ch("usb/rtkc-station-base-" ID "-20200103T000000Z" EXT)) &&
                combien(usb, EXT, nullptr, 0) == 3,
            "dépôt en panne : une seule copie locale de plus, l'historique reste");
    DIR *d = opendir(usb);
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (strstr(e->d_name, EXT) && !strstr(e->d_name, "-2020010")) snprintf(nom, sizeof nom, "%s", e->d_name);
    if (d) closedir(d);
    /* dépôt revenu : cette archive part */
    texte(ch("rclone/ctl"), "");
    echeance(&w);
    C_CHECK(nom[0] && combien(ch("rclone/depot/x"), "", nom2, sizeof nom2) == 1 && !strcmp(nom, nom2) &&
                combien(usb, EXT, nullptr, 0) == 3,
            "dépôt revenu : la même archive est envoyée");
    /* l'essai suivant est une nouvelle sauvegarde */
    usleep(1050000);
    echeance(&w);
    C_CHECK(combien(ch("rclone/depot/x"), EXT, nullptr, 0) == 2, "sauvegarde suivante : une nouvelle archive");
    /* demandée à la main pendant une panne : toujours une neuve */
    texte(ch("rclone/ctl"), "failcopy\n");
    usleep(1050000);
    echeance(&w);
    usleep(1050000);
    ge_ds why = {0};
    C_CHECK(st_backup_loop_now(w.l, &why) == 1, "dépôt en panne : sauvegarde demandée à la main");
    w.n = 0;
    if (st_backup_loop_busy(w.l)) (void)event_base_dispatch(w.b);
    C_CHECK(!la(ch("usb/%s", nom)) && !la(ch("usb/rtkc-station-base-" ID "-20200103T000000Z" EXT)),
            "sauvegarde demandée à la main : une archive neuve");
    ge_ds_free(&why);
    /* panne plus longue que `every_h` : une archive neuve, pas toujours la même */
    char avant[256] = "", apres[256] = "";
    echeance(&w);
    dernier(usb, avant, sizeof avant);
    w.cfg = &cfg;
    w.every_h = cfg.every_h;
    cfg.every_h = 0;
    usleep(1050000);
    echeance(&w);
    dernier(usb, apres, sizeof apres);
    C_CHECK(avant[0] && strcmp(avant, apres) < 0, "dépôt en panne plus de every_h : une archive neuve est faite");
    st_backup_loop_stop(w.l);
    if (w.moi) event_free(w.moi);
    event_base_free(w.b);
}

[[noreturn]] static void rendre(int t, char c)
{
    _exit(write(t, &c, 1) != 1);
}

/* Place gardée pour le système et la Station : une archive qui l'entamerait n'est pas écrite, et c'est dit. Petit disque en
 * mémoire, dans un espace de montage à l'essai. */
static void c_reserve(void)
{
    vide();
    /* Le résultat passe par un tube : sous valgrind, le code de sortie d'un enfant dit autre chose. */
    int t[2];
    char dit = 'x';
    C_CHECK(pipe(t) == 0, "sauvegarde et réserve : tube");
    fflush(stdout);
    const pid_t f = fork();
    if (f == 0) {
        char m[64];
        const unsigned u = getuid(), g = getgid();
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) rendre(t[1], 'n');
        static const char *const F[] = {"/proc/self/setgroups", "/proc/self/uid_map", "/proc/self/gid_map"};
        for (int k = 0; k < 3; k++) {
            snprintf(m, sizeof m, k ? "0 %u 1" : "deny", k == 1 ? u : g);
            const int fd = open(F[k], O_WRONLY | O_CLOEXEC);
            if (fd < 0 || write(fd, m, strlen(m)) < 0) rendre(t[1], 'n');
            close(fd);
        }
        if (mount("tmpfs", ch("usb"), "tmpfs", 0, "size=40m") != 0) rendre(t[1], 'n');
        const st_backup_config cfg = regle(ch("usb"), nullptr, 3);
        /* 40 Mio : 2 Mo gardés ; il en reste 1. */
        const int plein = open(ch("usb/plein"), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        int r = plein < 0 || posix_fallocate(plein, 0, (40 << 20) - 1000000) != 0;
        close(plein);
        jouer(&cfg, "Base", nullptr, 0);
        r |= (R.ok || !strstr(R.error, "pas assez de place") || combien(ch("usb"), "rtkc-station", nullptr, 0)) << 1;
        r |= (unlink(ch("usb/plein")) != 0) << 2;
        jouer(&cfg, "Base", nullptr, 0);
        r |= (!R.ok || combien(ch("usb"), EXT, nullptr, 0) != 1) << 3;
        fflush(stdout);
        rendre(t[1], r ? 'x' : 'o');
    }
    int r = 0;
    C_CHECK(f > 0 && waitpid(f, &r, 0) == f && WIFEXITED(r), "sauvegarde et réserve : essai joué");
    close(t[1]);
    if (read(t[0], &dit, 1) != 1) dit = 'x';
    close(t[0]);
    if (dit == 'n') puts("sauvegarde et réserve : pas essayé (espace de montage refusé ici)");
    else C_CHECK(dit == 'o', "sauvegarde refusée quand elle entamerait la réserve, faite quand la place revient");
}

void c_bk_purge(void)
{
    const char *rclone = getenv("ST_FAUX_RCLONE_SAUVEGARDE"), *tmp = getenv("TMPDIR");
    C_CHECK(rclone != nullptr, "purge : faux rclone donné (ST_FAUX_RCLONE_SAUVEGARDE)");
    if (!rclone) return;
    /* Disque de l'essai plein exprès (essai_mesure_fixe.py) : les sauvegardes y seraient refusées, à raison. Elles se jouent
     * alors sur le petit disque de mesure-fixe.sh. */
    const char *petit = getenv("SD_STOCKAGE_DOSSIER");
    if (!tmp || !*tmp) tmp = "/tmp";
    if (petit && !st_place_laisse(tmp, tmp, 1000000)) tmp = petit;
    snprintf(D, sizeof D, "%s/c-diag-purge-XXXXXX", tmp);
    if (!mkdtemp(D)) {
        C_CHECK(false, "purge : dossier d'essai créé");
        return;
    }
    char cle[300], rc[300], cmd[700];
    snprintf(cle, sizeof cle, "%s.cle", D);
    snprintf(rc, sizeof rc, "%s/rclone", D);
    ge_ds e = {0};
    C_CHECK(st_backup_keygen(cle, &PUB, &e), "purge : paire de clés");
    ge_ds_free(&e);
    RECIPS[0] = PUB.s;
    setenv("STATION_RCLONE", rclone, 1);
    setenv("FAUX_RCLONE_DIR", rc, 1);
    if (PUB.s) {
        c_purge();
        c_purge_impossible();
        c_identifiant();
        c_dossier();
        c_nommes();
        c_liaison();
        c_illisible();
        c_muets();
        c_restes();
        c_panne();
        c_reserve();
    }
    unsetenv("STATION_RCLONE");
    unsetenv("FAUX_RCLONE_DIR");
    ge_ds_free(&PUB);
    PUB = (ge_ds){0};
    snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s'", D, cle);
    C_CHECK(system(cmd) == 0, "purge : dossier d'essai effacé");
}
