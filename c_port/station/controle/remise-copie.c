/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Remettre une copie quand station.toml ne peut pas recevoir de second nom : fichier d'un autre compte, ou carte
 * sans liens. Le refus du noyau est simulé ; lancé par root, le vrai cas est joué aussi. */
#define _GNU_SOURCE
#include <errno.h>
#include <unistd.h>

static int refus; /* errno rendu par linkat ; 0 : le vrai */
static int lien(int a, const char *b, int c, const char *d, int e)
{
    if (!refus) return linkat(a, b, c, d, e);
    errno = refus;
    return -1;
}
static bool panne; /* la publication échoue */
static int publier(const char *path, const void *p, size_t n, bool replace);

#include "station/st_files.h"
#define linkat lien
#define st_cf_publish publier
#include "../src/st_secours.c"
#undef linkat
#undef st_cf_publish

#include <dirent.h>

static int publier(const char *path, const void *p, size_t n, bool replace)
{
    return panne ? -ENOSPC : st_cf_publish(path, p, n, replace);
}

static int echecs;
static void controle(bool ok, const char *nom)
{
    printf("%s %s\n", ok ? "ok   " : "ÉCHEC", nom);
    echecs += !ok;
}

static const char BON[] = "version = 1\n[api]\nlisten = \"127.0.0.1:28080\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\n"
                          "kind = \"tcp\"\naddress = \"127.0.0.1:9\"\n";
static const char REFUSE[] = "[station\n";

static void ecrire(const char *path, const char *s, mode_t droits)
{
    FILE *f = fopen(path, "w");
    if (!f || fputs(s, f) < 0 || fclose(f) != 0 || chmod(path, droits) != 0) exit(2);
}

static bool contient_texte(const char *path, const char *s)
{
    char b[512] = {0};
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b - 1, f);
    (void)fclose(f);
    return n == strlen(s) && !memcmp(b, s, n);
}

/* Fichiers refusés gardés ; `texte` : tous ont ce contenu (nullptr : contenu non lu). */
static int gardes(const char *dir, const char *texte, bool effacer)
{
    int n = 0;
    DIR *d = opendir(dir);
    if (!d) exit(2);
    for (struct dirent *e; (e = readdir(d));) {
        if (strncmp(e->d_name, "station.toml.refusee-", 21)) continue;
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        n += !texte || contient_texte(p, texte) ? 1 : 100;
        if (effacer) (void)unlink(p);
    }
    closedir(d);
    return n;
}

static bool remettre(const char *path, const char *dir)
{
    st_config c;
    st_secours_mode m;
    ge_ds e = {0};
    if (!st_secours_charger(path, dir, ST_MODE_PRO, &c, &m, &e)) exit(2);
    st_config_free(&c);
    e.len = 0;
    bool ok = m == ST_SECOURS_BONNE && st_secours_remettre(path, dir, ST_MODE_PRO, BONNE, &e);
    if (!ok) printf("      %s\n", e.s ? e.s : "");
    ge_ds_free(&e);
    st_secours_clear();
    return ok;
}

int main(void)
{
    char dir[] = "/tmp/remise-XXXXXX", path[64], copie[64];
    if (!mkdtemp(dir)) return 2;
    snprintf(path, sizeof path, "%s/station.toml", dir);
    snprintf(copie, sizeof copie, "%s/.station.toml.derniere-bonne", dir);
    ecrire(copie, BON, 0600);

    static const int R[] = {0, EPERM, EOPNOTSUPP};
    static const char *const NOM[] = {"fichier à la Station : copie remise, fichier refusé gardé",
                                      "fichier d'un autre compte : copie remise, fichier refusé gardé",
                                      "carte sans liens : copie remise, fichier refusé gardé"};
    for (size_t k = 0; k < 3; k++) {
        refus = R[k];
        ecrire(path, REFUSE, 0600);
        bool ok = remettre(path, dir);
        controle(ok && contient_texte(path, BON) && gardes(dir, REFUSE, true) == 1, NOM[k]);
    }
    /* L'écriture échoue ensuite (carte pleine) : tout reste comme avant. */
    refus = EPERM;
    panne = true;
    ecrire(path, REFUSE, 0600);
    bool ok = remettre(path, dir);
    controle(!ok && contient_texte(path, REFUSE) && gardes(dir, nullptr, false) == 0, "écriture impossible : fichier laissé en place");
    refus = 0;
    panne = false;

    enum { AUTRE = 65534 };
    if (geteuid() == 0 && chown(dir, AUTRE, (gid_t)-1) == 0 && chown(copie, AUTRE, (gid_t)-1) == 0 && seteuid(AUTRE) == 0) {
        ok = remettre(path, dir); /* station.toml 0600 à root */
        controle(ok && contient_texte(path, BON) && gardes(dir, nullptr, false) == 1, "service sous son compte, fichier à root : copie remise");
        if (seteuid(0) != 0) return 2;
        (void)gardes(dir, nullptr, true);
    } else {
        printf("      fichier à root et service sous un autre compte : non joué ici (il faut root)\n");
    }
    char reste[2][96];
    snprintf(reste[0], sizeof reste[0], "%s/mode-transition/legacy-edition", dir);
    snprintf(reste[1], sizeof reste[1], "%s/mode-transition", dir);
    (void)unlink(path);
    (void)unlink(copie);
    (void)unlink(reste[0]);
    (void)rmdir(reste[1]);
    if (rmdir(dir) != 0) printf("      dossier d'essai resté : %s\n", dir);
    printf("remise d'une copie : %d échec(s)\n", echecs);
    return echecs ? 1 : 0;
}
