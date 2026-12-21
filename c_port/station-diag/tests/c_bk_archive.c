/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aller-retour des archives de sauvegarde en C (sortie du Rust, étape 7).
 *
 * Le cas sd_bk_archive de l'oracle du diagnostic est mis à part du gel : l'oracle tire ses clés age
 * et chiffre au hasard (clé de fichier, nonces), son entrée porte l'archive Rust ; le gel ne peut
 * pas la refaire. Tant que le Rust est là, sd_bk_archive reste comparé au Rust (le C déchiffre
 * l'archive Rust et refait le même tar). Sans le Rust, ce contrôle rejoue les mêmes 40 scénarios
 * (mêmes arborescences, même tirage que m_backup.rs::archives) et vérifie, sur l'archive écrite par
 * le C :
 *   - déchiffrement par la première clé (et par la seconde si elle est destinataire) ; le tar
 *     relu est celui que st_backup_tar refait à la même date, octet pour octet ;
 *   - la liste (`list`) est celle du tar ; chaque fichier collecté y est, avec sa taille sur le
 *     disque, après MANIFEST.json ;
 *   - la restauration rend le nombre de fichiers collectés, et chaque fichier restauré a le
 *     contenu et les droits de l'original ;
 *   - les altérations de l'oracle (archive tronquée au hasard, un bit changé, dernier octet
 *     retiré, autre clé, fichier de clé invalide ou absent, restauration par-dessus un dossier
 *     non vide) sont refusées par `list` et par `restore`, avec la classe d'erreur attendue
 *     (« No matching keys » pour l'autre clé, texte de clé pour le fichier invalide,
 *     « n'est pas vide ») et sans rien écrire hors du dossier visé.
 * ST_BACKUP_SCENARIOS : nombre de scénarios (40, comme l'oracle). */
#define _DEFAULT_SOURCE
#include "sd_th.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "st_test/sgel.h"
#include "station/st_backup.h"

void c_bk_aller_retour(void);

static char B[256];

static void rmrf(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        chmod(p, 0700);
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char q[4096];
                snprintf(q, sizeof q, "%s/%s", p, e->d_name);
                rmrf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else
        unlink(p);
}
static void mkp(const char *p)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(b, 0755);
            *s = '/';
        }
    mkdir(b, 0755);
}
static bool ecrire(const char *p, const void *d, size_t n)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    char *s = strrchr(b, '/');
    if (s) {
        *s = 0;
        mkp(b);
    }
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    bool ok = !n || fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}
static uint8_t *lire(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb");
    if (!f) return nullptr;
    ge_ds d = {0};
    char buf[65536];
    size_t m;
    while ((m = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&d, buf, m);
    fclose(f);
    *n = d.len;
    if (!d.s) {
        d.s = malloc(1);
        if (!d.s) return nullptr;
    }
    return (uint8_t *)d.s;
}

/* Arborescence de m_backup.rs::arbre (mêmes tirages), posée sous B. */
typedef struct {
    char *p;
    uint8_t *d;
    size_t n;
    unsigned mode;
    int64_t mt;
} fic;
typedef struct {
    fic f[128];
    size_t nf;
    char *dirs[16];
    size_t nd;
    const char *links[3][2];
    size_t nl;
} arbre_t;

static void arbre(sg_rng *g, size_t k, arbre_t *a)
{
    *a = (arbre_t){0};
    static const char *const HAUT[] = {"station.toml", "station.toml.avant-correction-20261104", "corrections.jsonl", "etat.json",
                                       "ca.pem", "autre.txt", "x.toml.bak", "notes", "vieille.tar.gz.age", "envoi.part",
                                       "b.jsonl.tmp", ".cache.json"};
    static const unsigned M1[] = {0600, 0644, 0640, 0755};
    for (size_t i = 0; i < SG_N(HAUT); i++)
        if (sg_chance(g, 2, 3)) {
            size_t len = (size_t)sg_below(g, 300);
            fic *f = &a->f[a->nf++];
            f->n = len;
            f->d = malloc(len ? len : 1);
            if (!f->d) return;
            sg_bytes(g, f->d, len);
            f->mode = SG_PICK(g, M1);
            f->mt = 1700000000 + (int64_t)sg_below(g, 1u << 24);
            char p[256];
            snprintf(p, sizeof p, "conf/%s", HAUT[i]);
            f->p = strdup(p);
        }
    static const char *const DIRS[] = {"secrets", "receiver", "bin/history", "sauvegardes", ".git", "secrets/.cache",
                                       "receiver/a/b/c/d", "rtcm"};
    static const unsigned M2[] = {0600, 0400, 0644};
    char longn[160] = "";
    for (int i = 0; i < 30; i++) strcat(longn, "long-");
    const char *const NOMS[] = {"jeton", "um980.pkg", "x", "é.txt", longn, "f.tar.gz.age", "g.part"};
    for (size_t i = 0; i < SG_N(DIRS); i++)
        if (sg_chance(g, 2, 3)) {
            char p[256];
            snprintf(p, sizeof p, "conf/%s", DIRS[i]);
            a->dirs[a->nd++] = strdup(p);
            uint64_t nj = sg_below(g, 3);
            for (uint64_t j = 0; j < nj; j++) {
                size_t len = sg_chance(g, 1, 12) ? (4u << 20) + 1 : (size_t)sg_below(g, 2000);
                fic *f = &a->f[a->nf++];
                f->n = len;
                f->d = malloc(len ? len : 1);
                if (!f->d) return;
                const char *nom = NOMS[sg_below(g, SG_N(NOMS))];
                sg_bytes(g, f->d, len);
                f->mode = SG_PICK(g, M2);
                f->mt = 1600000000 + (int64_t)sg_below(g, 1u << 20);
                char q[512];
                snprintf(q, sizeof q, "conf/%s/%s%llu", DIRS[i], nom, (unsigned long long)j);
                f->p = strdup(q);
            }
        }
    if (sg_chance(g, 1, 3)) {
        a->links[a->nl][0] = "conf/lien.toml";
        a->links[a->nl++][1] = "station.toml";
    }
    if (sg_chance(g, 1, 4)) {
        a->links[a->nl][0] = "conf/secrets/lien";
        a->links[a->nl++][1] = "/etc/passwd";
    }
    if (sg_chance(g, 1, 4)) {
        a->links[a->nl][0] = "conf/receiver";
        a->links[a->nl++][1] = "secrets";
        size_t w = 0;
        for (size_t i = 0; i < a->nd; i++) {
            if (!strcmp(a->dirs[i], "conf/receiver") || !strncmp(a->dirs[i], "conf/receiver/", 14))
                free(a->dirs[i]);
            else
                a->dirs[w++] = a->dirs[i];
        }
        a->nd = w;
        w = 0;
        for (size_t i = 0; i < a->nf; i++) {
            if (!strncmp(a->f[i].p, "conf/receiver/", 14)) {
                free(a->f[i].p);
                free(a->f[i].d);
            } else
                a->f[w++] = a->f[i];
        }
        a->nf = w;
    }
    if (k % 3 == 1) {
        a->dirs[a->nd++] = strdup("etat/secrets");
        a->f[a->nf++] = (fic){strdup("etat/backups.jsonl"), (uint8_t *)strdup("{}\n"), 3, 0644, 1700000000};
        a->f[a->nf++] = (fic){strdup("etat/secrets/k"), (uint8_t *)strdup("k"), 1, 0600, 1700000000};
    }
    if (k % 11 == 5)
        for (int j = 0; j < 17; j++) {
            char p[64];
            snprintf(p, sizeof p, "conf/secrets/gros%d", j);
            uint8_t *d = malloc(4u << 20);
            if (d) memset(d, 7, 4u << 20);
            a->f[a->nf++] = (fic){strdup(p), d, 4u << 20, 0600, 1700000000};
        }
    a->dirs[a->nd++] = strdup("conf");
}

static bool poser(const arbre_t *a)
{
    char p[4096];
    for (size_t i = 0; i < a->nd; i++) {
        snprintf(p, sizeof p, "%s/%s", B, a->dirs[i]);
        mkp(p);
    }
    for (size_t i = 0; i < a->nf; i++) {
        snprintf(p, sizeof p, "%s/%s", B, a->f[i].p);
        if (!a->f[i].d || !ecrire(p, a->f[i].d, a->f[i].n)) return false;
        chmod(p, a->f[i].mode);
        struct timespec ts[2] = {{(time_t)a->f[i].mt, 0}, {(time_t)a->f[i].mt, 0}};
        utimensat(AT_FDCWD, p, ts, 0);
    }
    for (size_t i = 0; i < a->nl; i++) {
        snprintf(p, sizeof p, "%s/%s", B, a->links[i][0]);
        char d[4096];
        snprintf(d, sizeof d, "%s", p);
        char *s = strrchr(d, '/');
        *s = 0;
        mkp(d);
        if (symlink(a->links[i][1], p) != 0) return false;
    }
    return true;
}

static void arbre_free(arbre_t *a)
{
    for (size_t i = 0; i < a->nf; i++) {
        free(a->f[i].p);
        free(a->f[i].d);
    }
    for (size_t i = 0; i < a->nd; i++) free(a->dirs[i]);
    *a = (arbre_t){0};
}

/* Octal d'un champ tar. */
static uint64_t oct(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    for (size_t k = 0; k < n && p[k] >= '0' && p[k] <= '7'; k++) v = v * 8 + (uint64_t)(p[k] - '0');
    return v;
}

static bool commence(const ge_ds *e, const char *lit) { return e->s && !strncmp(e->s, lit, strlen(lit)); }

/* `list` et `restore` refusés (archive ou clé altérée) ; rien d'écrit dans `to` au-delà de lui. */
static void refus(const char *ap, const char *kp, const char *to, const char *quoi, const char *debut)
{
    sj *l = nullptr;
    ge_ds le = {0}, re = {0};
    bool lok = st_backup_list(ap, kp, &l, &le);
    size_t rn = 0;
    bool rok = st_backup_restore(ap, kp, to, &rn, &re);
    char m[160];
    snprintf(m, sizeof m, "sauvegarde (aller-retour) : %s refusée par list", quoi);
    C_CHECK(!lok && le.len > 0, m);
    snprintf(m, sizeof m, "sauvegarde (aller-retour) : %s refusée par restore", quoi);
    C_CHECK(!rok && re.len > 0, m);
    if (debut) {
        snprintf(m, sizeof m, "sauvegarde (aller-retour) : %s, texte de l'erreur", quoi);
        C_CHECK(commence(&le, debut) && (commence(&re, debut) || strstr(re.s ? re.s : "", "n'est pas vide")), m);
    }
    sj_free(l);
    ge_ds_free(&le);
    ge_ds_free(&re);
}

void c_bk_aller_retour(void)
{
    sg_rng g = {0xa2c1};
    snprintf(B, sizeof B, "/tmp/essai-0/sd-c-allerretour-%d", (int)getpid());
    size_t n_sc = 40;
    const char *e = getenv("ST_BACKUP_SCENARIOS");
    if (e && *e) n_sc = (size_t)strtoull(e, nullptr, 10);
    size_t archives = 0, refusees = 0;
    for (size_t k = 0; k < n_sc; k++) {
        rmrf(B);
        mkp(B);
        arbre_t a;
        arbre(&g, k, &a);
        C_CHECK(poser(&a), "sauvegarde (aller-retour) : arborescence posée");
        bool state_sep = k % 3 == 1;
        char cd[512], sd[512], ex1[512], ex2[512];
        snprintf(cd, sizeof cd, "%s/conf", B);
        snprintf(sd, sizeof sd, "%s/%s", B, state_sep ? "etat" : "conf");
        snprintf(ex1, sizeof ex1, "%s/conf/sauvegardes", B);
        snprintf(ex2, sizeof ex2, "%s/conf/rtcm", B);
        const char *ex[] = {ex1, ex2};
        st_bk_collected c;
        ge_ds err = {0};
        if (!st_backup_collect(cd, sd, ex, 2, &c, &err)) {
            /* l'oracle passe au scénario suivant sans autre tirage */
            C_CHECK(err.len > 0, "sauvegarde (aller-retour) : refus de collect expliqué");
            refusees++;
            ge_ds_free(&err);
            arbre_free(&a);
            continue;
        }
        char k1[600], k2[600], kinv[600], kabs[600], ap[600], to[600];
        snprintf(k1, sizeof k1, "%s/cle1.txt", B);
        snprintf(k2, sizeof k2, "%s/cle2.txt", B);
        snprintf(kinv, sizeof kinv, "%s/cle-invalide.txt", B);
        snprintf(kabs, sizeof kabs, "%s/cle-absente.txt", B);
        snprintf(ap, sizeof ap, "%s/a.tar.gz.age", B);
        snprintf(to, sizeof to, "%s/restaure", B);
        ge_ds p1 = {0}, p2 = {0};
        bool ok = st_backup_keygen(k1, &p1, &err) && st_backup_keygen(k2, &p2, &err);
        C_CHECK(ok, "sauvegarde (aller-retour) : deux paires de clés");
        bool both = sg_chance(&g, 1, 3);
        static const char *const ST[] = {"Base é", "x", "", "\"guillemets\" \\ et \n ligne"};
        const char *station = SG_PICK(&g, ST);
        char *rl[2] = {p1.s, p2.s};
        uint8_t(*pks)[32] = nullptr;
        ok = ok && st_backup_recipients(rl, both ? 2 : 1, &pks, &err);
        ge_ds arch = {0};
        size_t n = 0;
        int64_t maintenant = (int64_t)time(nullptr);
        ok = ok && st_backup_write_archive(&c, (const uint8_t(*)[32])pks, both ? 2 : 1, station, maintenant, &n, &arch, &err);
        free(pks);
        C_CHECK(ok && n == c.nf, "sauvegarde (aller-retour) : archive écrite, tous les fichiers collectés");
        if (!ok) {
            ge_ds_free(&p1);
            ge_ds_free(&p2);
            ge_ds_free(&err);
            ge_ds_free(&arch);
            st_bk_collected_free(&c);
            arbre_free(&a);
            continue;
        }
        archives++;
        C_CHECK(ecrire(ap, arch.s, arch.len), "sauvegarde (aller-retour) : archive posée");
        /* déchiffrement et tar refait à la même date */
        ge_ds tar = {0}, te = {0};
        bool dok = st_backup_open(ap, k1, &tar, &te);
        C_CHECK(dok && tar.len >= 1024, "sauvegarde (aller-retour) : archive du C déchiffrée (première clé)");
        if (dok && tar.len >= 1024) {
            const uint8_t *h = (const uint8_t *)tar.s;
            int64_t mtime = (int64_t)oct(h + 136, 11);
            uint64_t msz = oct(h + 124, 11);
            C_CHECK(!strncmp(tar.s, "MANIFEST.json", 14), "sauvegarde (aller-retour) : MANIFEST.json en tête");
            const char *cu = memmem(tar.s + 512, msz, "\"created_utc\": \"", 16);
            int64_t created = mtime;
            if (cu) {
                int y, mo, d, hh, mi, ss;
                if (sscanf(cu + 16, "%4d-%2d-%2dT%2d:%2d:%2dZ", &y, &mo, &d, &hh, &mi, &ss) == 6) {
                    struct tm t = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = hh, .tm_min = mi, .tm_sec = ss};
                    created = (int64_t)timegm(&t);
                }
            }
            C_CHECK(cu && created >= maintenant - 5 && created <= maintenant + 5,
                    "sauvegarde (aller-retour) : date du manifeste lue");
            ge_ds mine = {0};
            size_t nm = 0;
            bool rok = st_backup_tar(&c, station, created, mtime, &nm, &mine, &te);
            C_CHECK(rok && nm == n && mine.len == tar.len && !memcmp(mine.s, tar.s, tar.len),
                    "sauvegarde (aller-retour) : tar relu identique au tar refait");
            ge_ds_free(&mine);
            /* liste : celle du tar ; fichiers collectés, tailles du disque */
            sj *lt = nullptr, *ll = nullptr;
            ge_ds le = {0};
            bool lok = st_backup_tar_list((const uint8_t *)tar.s, tar.len, &lt, &le) && st_backup_list(ap, k1, &ll, &le);
            C_CHECK(lok && sj_eq(lt, ll), "sauvegarde (aller-retour) : list = entrées du tar");
            if (lok) {
                size_t nl = sj_len(ll);
                C_CHECK(nl == c.nf + 1, "sauvegarde (aller-retour) : list = manifeste + fichiers collectés");
                for (size_t i = 0; i < c.nf && i + 1 < nl; i++) {
                    const sj *x = sj_at(ll, i + 1);
                    const char *pp;
                    size_t pn;
                    uint64_t sz = 0;
                    struct stat st;
                    bool same = sj_as_str(sj_at(x, 0), &pp, &pn) && sj_as_u64(sj_at(x, 1), &sz) && pn == strlen(c.files[i].rel) &&
                                !memcmp(pp, c.files[i].rel, pn) && stat(c.files[i].path, &st) == 0 && (uint64_t)st.st_size == sz;
                    C_CHECK(same, "sauvegarde (aller-retour) : fichier listé (chemin, taille)");
                }
            }
            sj_free(lt);
            sj_free(ll);
            ge_ds_free(&le);
        }
        ge_ds_free(&tar);
        ge_ds_free(&te);
        if (both) {
            ge_ds t2 = {0}, e2 = {0};
            C_CHECK(st_backup_open(ap, k2, &t2, &e2), "sauvegarde (aller-retour) : seconde clé destinataire");
            ge_ds_free(&t2);
            ge_ds_free(&e2);
        } else
            refus(ap, k2, to, "clé non destinataire", "déchiffrement : No matching keys");
        /* restauration */
        size_t rn = 0;
        ge_ds re = {0};
        bool rok = st_backup_restore(ap, k1, to, &rn, &re);
        C_CHECK(rok && rn == c.nf, "sauvegarde (aller-retour) : restauration complète");
        for (size_t i = 0; rok && i < c.nf; i++) {
            char rp[4096];
            snprintf(rp, sizeof rp, "%s/%s", to, c.files[i].rel);
            size_t an = 0, bn = 0;
            uint8_t *x = lire(rp, &an), *y = lire(c.files[i].path, &bn);
            struct stat sa, sb;
            bool same = x && y && an == bn && !memcmp(x, y, an) && stat(rp, &sa) == 0 && stat(c.files[i].path, &sb) == 0 &&
                        (sa.st_mode & 07777) == (sb.st_mode & 07777);
            C_CHECK(same, "sauvegarde (aller-retour) : fichier restauré (contenu, droits)");
            free(x);
            free(y);
        }
        ge_ds_free(&re);
        rmrf(to);
        /* par-dessus un dossier non vide (k % 5 == 4 dans l'oracle) */
        if (k % 5 == 4) {
            size_t n2 = 0;
            ge_ds e2 = {0};
            bool r2 = st_backup_restore(ap, k1, cd, &n2, &e2);
            C_CHECK(!r2 && strstr(e2.s ? e2.s : "", "n'est pas vide"), "sauvegarde (aller-retour) : dossier non vide refusé");
            ge_ds_free(&e2);
        }
        /* altérations de l'oracle */
        size_t alter = k % 7;
        if (alter >= 1 && alter <= 3) {
            uint8_t *b = (uint8_t *)arch.s;
            size_t bn = arch.len;
            if (alter == 1)
                bn = (size_t)sg_below(&g, bn);
            else if (alter == 2) {
                size_t p = (size_t)sg_below(&g, bn);
                b[p] ^= (uint8_t)(1u << sg_below(&g, 8));
            } else
                bn--;
            C_CHECK(ecrire(ap, b, bn), "sauvegarde (aller-retour) : archive altérée posée");
            refus(ap, k1, to, alter == 1 ? "archive tronquée" : alter == 2 ? "archive à un bit changé" : "archive sans son dernier octet",
                  nullptr);
        } else if (alter == 5) {
            C_CHECK(ecrire(kinv, "# commentaire\n\nAGE-SECRET-KEY-PASBON\n", 37), "sauvegarde (aller-retour) : clé invalide posée");
            sj *l = nullptr;
            ge_ds le = {0};
            bool lok = st_backup_list(ap, kinv, &l, &le);
            C_CHECK(!lok && (commence(&le, "clé ") || commence(&le, "identity file")), "sauvegarde (aller-retour) : clé invalide refusée");
            sj_free(l);
            ge_ds_free(&le);
            refus(ap, kinv, to, "clé invalide", nullptr);
        } else if (alter == 6)
            refus(ap, kabs, to, "clé absente", nullptr);
        struct stat st;
        C_CHECK(lstat(to, &st) != 0 || S_ISDIR(st.st_mode), "sauvegarde (aller-retour) : rien d'autre qu'un dossier écrit");
        rmrf(to);
        ge_ds_free(&arch);
        ge_ds_free(&p1);
        ge_ds_free(&p2);
        ge_ds_free(&err);
        st_bk_collected_free(&c);
        arbre_free(&a);
    }
    C_CHECK(n_sc < 40 || (archives >= 30 && refusees >= 1), "sauvegarde (aller-retour) : scénarios joués");
    fprintf(stderr, "sauvegarde, aller-retour en C : %zu archives écrites et relues, %zu arborescences refusées par collect\n",
            archives, refusees);
    rmrf(B);
}
