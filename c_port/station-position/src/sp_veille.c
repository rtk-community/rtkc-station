/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Surveillance (include/station/st_service.h) : à la fin de chaque journée, les mesures à 30 s et les
 * éphémérides sont mises de côté, hors de la purge des enregistrements ; leur position est calculée quand les
 * données précises sont publiées, par le même service que le calcul à la main, et gardée dans une suite bornée.
 *
 * Aucun mouvement n'est signalé : les seuils et le nombre de jours ne sont pas encore choisis
 * (docs/pride/protocole-surveillance.md). Rien n'est appliqué ; l'envoi au hub est l'affaire
 * de l'appelant (env.calculee). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "gnss_engine/ge_time.h"
#include "station/st_files.h"
#include "station/st_service.h"
#include "../../station/src/st_util.h"

#define J_MS 86400000LL
#define CADENCE_S 60
#define AGE_DEFINITIVES 14 /* jours avant de calculer : les données définitives sont publiées */
#define AGE_RAPIDES 2
#define REPRISE_MS (6 * 3600000LL) /* après un échec */
#define ECHECS_MAX 3               /* de la même journée, pour une raison qui lui est propre */
#define SUITE_MAX ((size_t)64 << 10)
#define REFERENCE 14 /* premières journées retenues, gardées : la référence du mouvement */

struct st_veille {
    char *dossier, *extraits;
    st_svc_env service;
    st_veille_env env;
    st_svc *svc;
    struct event *tic;
    bool allumee, rapide;
    bool avis_lu; /* l'avis unique de l'Accueil, ou un choix sur l'interrupteur */
    const char *manque;
    sj *suite; /* {"format","chaine","empreinte","jours":[…]} */
    int64_t reprise_ms;
    pid_t extrait;          /* processus d'extraction en cours, ou 0 */
    char extrait_jour[16];  /* son dossier */
    int64_t extrait_ms;     /* pas de nouvel essai avant */
};

static int64_t maintenant(const st_veille *v)
{
    if (v->service.maintenant) return v->service.maintenant(v->service.ctx);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static char *sous(const char *d, const char *n)
{
    ge_ds c = {0};
    st_ds_printf(&c, "%s/%s", d, n);
    if (c.oom) {
        ge_ds_free(&c);
        return nullptr;
    }
    return c.s;
}

static void jour_nom(int64_t jour, const char *forme, char out[16])
{
    int64_t a;
    uint32_t m, d;
    ge_civil_from_days(jour, &a, &m, &d);
    snprintf(out, 16, forme, (int)a, (unsigned)m, (unsigned)d);
}

/* ==== Ce que le service de la surveillance demande ============================================ */
static void diffusion(void *ctx, st_svc_diffusion *d)
{
    st_veille *v = ctx;
    v->service.diffusion(v->service.ctx, d);
}
/* Il lit les extraits, pas les enregistrements. */
static bool dossier_extraits(void *ctx, const char *pipeline, ge_ds *dir)
{
    const st_veille *v = ctx;
    (void)pipeline;
    ge_ds_cat(dir, v->extraits);
    return !dir->oom;
}
static bool occupe(void *ctx)
{
    const st_veille *v = ctx;
    return v->env.manuel_occupe(v->env.ctx);
}
static int64_t horloge(void *ctx) { return maintenant(ctx); }

/* ==== Suite et réglages ======================================================================= */
static sj *lire_json(const char *dossier, const char *nom)
{
    char *c = sous(dossier, nom);
    int fd = c ? open(c, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    free(c);
    if (fd < 0) return nullptr;
    char *t = malloc(SUITE_MAX + 1);
    ssize_t n = t ? read(fd, t, SUITE_MAX + 1) : -1;
    close(fd);
    sj *o = n > 0 && (size_t)n <= SUITE_MAX ? sj_parse(t, (size_t)n) : nullptr;
    free(t);
    return o;
}

static bool ecrire_json(const char *dossier, const char *nom, const sj *o)
{
    ge_ds t = {0};
    sj_write(&t, o);
    char *c = sous(dossier, nom);
    bool ok = !t.oom && t.len <= SUITE_MAX && c && st_cf_publish(c, t.s, t.len, true) == 0;
    free(c);
    ge_ds_free(&t);
    return ok;
}

static bool suite_neuve(st_veille *v, const char *chaine, const char *empreinte)
{
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "format", sj_u64(1)) && sj_set(o, "chaine", sj_str(chaine)) && sj_set(o, "empreinte", sj_str(empreinte)) &&
              sj_set(o, "jours", sj_arr());
    if (!ok) {
        sj_free(o);
        return false;
    }
    sj_free(v->suite);
    v->suite = o;
    return true;
}

static bool texte_vaut(const sj *o, const char *cle, const char *val)
{
    const char *p;
    size_t n;
    return sj_as_str(sj_get(o, cle), &p, &n) && n == strlen(val) && !memcmp(p, val, n);
}

static bool deja_calcule(const st_veille *v, int64_t jour)
{
    char nom[16];
    jour_nom(jour, "%04d-%02u-%02u", nom);
    const sj *l = sj_get(v->suite, "jours");
    for (size_t k = 0; l && k < sj_len(l); k++)
        if (texte_vaut(sj_at(l, k), "jour", nom)) return true;
    return false;
}

static sj *trois(const double x[3])
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < 3; k++)
        if (!sj_push(a, sj_f64(x[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

/* La journée calculée entre dans la suite, à sa date ; pleine, les plus anciennes après la référence sortent. */
static bool noter(st_veille *v, const st_svc_bilan *b)
{
    char nom[16];
    jour_nom(b->jour, "%04d-%02u-%02u", nom);
    /* En désaccord avec PRIDE, ou refusé : la journée est notée, sans coordonnées. */
    bool retenu = b->fin == ST_SVC_PRET && strcmp(b->pride, "disagreed") != 0;
    sj *j = sj_obj(), *neuve = sj_arr();
    bool ok = j && neuve && sj_set(j, "jour", sj_str(nom)) && sj_set(j, "retenu", sj_bool(retenu)) &&
              sj_set(j, "pride", sj_str(b->pride)) && sj_set(j, "itrf2020", retenu ? trois(b->itrf_m) : sj_null()) &&
              sj_set(j, "etrf2000", retenu && b->etrf ? trois(b->etrf_m) : sj_null()) &&
              sj_set(j, "sigma_enu_m", retenu ? trois(b->sigma_m) : sj_null());
    const sj *l = sj_get(v->suite, "jours");
    size_t n = l ? sj_len(l) : 0, trop = n + 1 > ST_VEILLE_SUITE ? n + 1 - ST_VEILLE_SUITE : 0, reference = 0;
    bool mis = false;
    for (size_t k = 0; ok && k < n; k++) {
        /* Les plus anciennes sortent, après la référence. */
        bool r;
        if (reference < REFERENCE && sj_as_bool(sj_get(sj_at(l, k), "retenu"), &r) && r) {
            reference++;
        } else if (trop && reference >= REFERENCE) {
            trop--;
            continue;
        }
        const char *p;
        size_t pn;
        if (!mis && sj_as_str(sj_get(sj_at(l, k), "jour"), &p, &pn) && pn == 10 && memcmp(p, nom, 10) > 0) {
            ok = sj_push(neuve, j);
            j = nullptr;
            mis = true;
        }
        ok = ok && sj_push(neuve, sj_clone(sj_at(l, k)));
    }
    if (ok && !mis) {
        ok = sj_push(neuve, j);
        j = nullptr;
    }
    sj_free(j);
    if (!ok) {
        sj_free(neuve);
        return false;
    }
    return sj_set(v->suite, "jours", neuve) && ecrire_json(v->dossier, "suite.json", v->suite);
}

/* ==== Mouvement =============================================================================== */
#define MJD_1970 40587

static bool lire_trois(const sj *v, double x[3])
{
    return v && sj_len(v) == 3 && sj_as_f64(sj_at(v, 0), &x[0]) && sj_as_f64(sj_at(v, 1), &x[1]) && sj_as_f64(sj_at(v, 2), &x[2]);
}

/* La règle du protocole sur la suite. Sans seuils : rien n'est jugé. En Europe (toutes les positions
 * retenues ont leur ETRF2000), le mouvement de la plaque est déjà retiré. */
static const char *juger(const st_veille *v)
{
    const sj *l = sj_get(v->suite, "jours");
    size_t n = l ? sj_len(l) : 0, m = 0;
    if (!v->env.seuils || !n || n > ST_VEILLE_SUITE) return "not_enough";
    st_mv_jour *j = calloc(n, sizeof *j);
    if (!j) return "not_enough";
    bool europe = true;
    for (size_t k = 0; k < n; k++) {
        const sj *x = sj_at(l, k);
        const char *p;
        size_t pn;
        unsigned an, mois, jour;
        bool retenu = false;
        if (!sj_as_bool(sj_get(x, "retenu"), &retenu) || !retenu || !sj_as_str(sj_get(x, "jour"), &p, &pn) || pn != 10 ||
            sscanf(p, "%4u-%2u-%2u", &an, &mois, &jour) != 3 || !lire_trois(sj_get(x, "itrf2020"), j[m].itrf))
            continue;
        j[m].jour = (long)ge_days_from_civil((int64_t)an, mois, jour) + MJD_1970;
        j[m].retenu = true;
        europe = lire_trois(sj_get(x, "etrf2000"), j[m].etrf) && europe;
        m++;
    }
    for (size_t k = 0; k < m; k++) j[k].europe = europe;
    /* Hors d'Europe, la date de la position diffusée n'est pas connue : elle n'est pas comparée. */
    st_mv_diffusee d = {0};
    if (europe && m && v->env.diffusee && v->env.diffusee(v->env.ctx, d.xyz)) {
        d.presente = true;
        d.jour = j[m - 1].jour;
    }
    const st_mv_avis a = st_mv_evaluer(j, m, v->env.seuils, &d, 0);
    free(j);
    return a.etat == ST_MV_STABLE      ? "stable"
           : a.etat == ST_MV_MOUVEMENT ? "moved_suspected"
           : a.etat == ST_MV_PLAQUE_INCONNUE ? "plate_unknown"
                                             : "not_enough";
}

/* ==== Extraits ================================================================================ */
/* Retire le dossier d'une journée mise de côté : deux niveaux, sans suivre de lien. */
static void extrait_retirer(const st_veille *v, const char *nom)
{
    int p = open(v->extraits, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int d = p >= 0 ? openat(p, nom, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    DIR *h = d >= 0 ? fdopendir(d) : nullptr;
    if (h) {
        struct dirent *f;
        while ((f = readdir(h)) != nullptr)
            if (strcmp(f->d_name, ".") != 0 && strcmp(f->d_name, "..") != 0) (void)unlinkat(dirfd(h), f->d_name, 0);
        closedir(h);
        (void)unlinkat(p, nom, AT_REMOVEDIR);
    } else if (d >= 0) {
        close(d);
    }
    if (p >= 0) close(p);
}

static void extrait_retirer_jour(const st_veille *v, int64_t jour)
{
    char nom[16];
    jour_nom(jour, "%04d%02u%02u", nom);
    extrait_retirer(v, nom);
}

/* Octets déjà mis de côté. */
static uint64_t extraits_octets(const st_veille *v)
{
    uint64_t total = 0;
    DIR *h = opendir(v->extraits);
    struct dirent *j;
    while (h && (j = readdir(h)) != nullptr) {
        if (j->d_name[0] == '.') continue;
        int d = openat(dirfd(h), j->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        DIR *g = d >= 0 ? fdopendir(d) : nullptr;
        struct dirent *f;
        while (g && (f = readdir(g)) != nullptr) {
            struct stat s;
            if (f->d_name[0] != '.' && fstatat(dirfd(g), f->d_name, &s, AT_SYMLINK_NOFOLLOW) == 0) total += (uint64_t)s.st_size;
        }
        if (g) closedir(g);
        else if (d >= 0) close(d);
    }
    if (h) closedir(h);
    return total;
}

/* La place : nos bornes, la réserve de la carte pleine, et 500 Mo libres. */
static bool place(const st_veille *v, const char *chaine, uint64_t prevu)
{
    struct statvfs s;
    if (statvfs(v->extraits, &s) != 0 || !st_prod_place_ok((uint64_t)s.f_bavail * s.f_frsize, (uint64_t)s.f_blocks * s.f_frsize)) return false;
    return extraits_octets(v) + prevu <= ST_VEILLE_OCTETS && (!v->env.place || v->env.place(v->env.ctx, chaine, prevu));
}

/* Le processus d'extraction est-il fini ? Raté : le dossier part, nouvel essai une heure plus tard. */
static void extrait_suivre(st_veille *v, int64_t t)
{
    if (!v->extrait) return;
    int statut;
    pid_t w = waitpid(v->extrait, &statut, WNOHANG);
    if (!w || (w < 0 && errno == EINTR)) return;
    v->extrait = 0;
    if (w < 0 || !WIFEXITED(statut) || WEXITSTATUS(statut)) {
        extrait_retirer(v, v->extrait_jour);
        v->extrait_ms = t + 3600000;
    }
}

static void extrait_arreter(st_veille *v)
{
    if (!v->extrait) return;
    (void)kill(v->extrait, SIGKILL);
    int statut;
    while (waitpid(v->extrait, &statut, 0) < 0 && errno == EINTR) {}
    v->extrait = 0;
    extrait_retirer(v, v->extrait_jour);
}

/* Met la journée de côté : un extrait à 30 s, compressé, et les éphémérides. La purge des enregistrements ne
 * le touche pas. */
static void extraire(st_veille *v, const char *chaine, const char *source, int64_t jour, int64_t t)
{
    if (v->extrait || t < v->extrait_ms) return;
    char nom[16];
    jour_nom(jour, "%04d%02u%02u", nom);
    char *de = sous(source, nom), *vers = sous(v->extraits, nom), *obs = nullptr, *nav = nullptr, prefixe[64] = "", ephem[256] = "";
    DIR *h = de ? opendir(de) : nullptr;
    struct dirent *f;
    while (h && (f = readdir(h)) != nullptr) {
        const char *p = strstr(f->d_name, "_01D_");
        if (!p || f->d_name[0] == '.' || strlen(f->d_name) >= sizeof ephem) continue;
        if (st_svc_observations(f->d_name, "_01D_") && (size_t)(p - f->d_name) < sizeof prefixe) {
            free(obs);
            obs = sous(de, f->d_name);
            memcpy(prefixe, f->d_name, (size_t)(p - f->d_name));
            prefixe[p - f->d_name] = '\0';
        } else if (!strncmp(p, "_01D_MN.rnx", 11)) {
            free(nav);
            nav = sous(de, f->d_name);
            memcpy(ephem, f->d_name, strlen(f->d_name) + 1);
        }
    }
    if (h) closedir(h);
    struct stat so;
    /* Extrait prévu : au plus le trentième d'un fichier à 1 s, avec une marge. */
    if (obs && nav && vers && lstat(obs, &so) == 0 && place(v, chaine, (uint64_t)so.st_size / 4 + (1 << 20)) && mkdir(vers, 0700) == 0) {
        char *n = sous(vers, ephem);
        ge_ds o = {0};
        st_ds_printf(&o, "%s/%s_01D_30S_MO.rnx.gz", vers, prefixe);
        char *const argv[] = {(char *)(uintptr_t)v->service.programme, (char *)"--extraire-journee", obs, o.s, nullptr};
        pid_t p = n && !o.oom && st_svc_poser(nav, n) ? st_svc_processus(nullptr, argv) : -1;
        if (p > 0) {
            v->extrait = p;
            memcpy(v->extrait_jour, nom, sizeof v->extrait_jour);
        } else {
            extrait_retirer(v, nom);
        }
        free(n);
        ge_ds_free(&o);
    }
    free(obs);
    free(nav);
    free(de);
    free(vers);
}

/* Journées de côté : retire les calculées et les trop vieilles, rend leur nombre et la plus ancienne à
 * calculer. */
static unsigned extraits_trier(st_veille *v, int64_t aujourdhui, int64_t age, int64_t *a_calculer)
{
    DIR *h = opendir(v->extraits);
    unsigned n = 0;
    *a_calculer = 0;
    if (!h) return 0;
    struct dirent *f;
    while ((f = readdir(h)) != nullptr) {
        unsigned an, m, d;
        int lu = 0;
        int64_t jour;
        if (sscanf(f->d_name, "%4u%2u%2u%n", &an, &m, &d, &lu) != 3 || lu != 8 || f->d_name[8]) continue;
        jour = ge_days_from_civil((int64_t)an, m, d);
        if (jour <= aujourdhui - ST_VEILLE_EXTRAITS || deja_calcule(v, jour)) {
            extrait_retirer(v, f->d_name);
            continue;
        }
        n++;
        if (jour <= aujourdhui - age && (!*a_calculer || jour < *a_calculer)) *a_calculer = jour;
    }
    closedir(h);
    return n;
}

/* Une Station tuée pendant une extraction laisse un dossier sans observations : il part, la journée pourra être
 * refaite. L'extrait, lui, n'existe que complet (renommé à la fin). */
static void extraits_nettoyer(const st_veille *v)
{
    DIR *h = opendir(v->extraits);
    struct dirent *f;
    while (h && (f = readdir(h)) != nullptr) {
        if (f->d_name[0] == '.') continue;
        int d = openat(dirfd(h), f->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        DIR *g = d >= 0 ? fdopendir(d) : nullptr;
        struct dirent *x;
        bool complet = false;
        while (g && (x = readdir(g)) != nullptr) complet = complet || st_svc_observations(x->d_name, "_01D_");
        if (g) {
            closedir(g);
            if (!complet) extrait_retirer(v, f->d_name);
        } else if (d >= 0) {
            close(d);
        }
    }
    if (h) closedir(h);
}

/* La raison tient-elle à la journée elle-même ? Le réseau, les données précises, la diffusion, la mémoire et la
 * place ne la condamnent pas. */
static bool raison_de_la_journee(const char *r)
{
    static const char *const R[] = {"extrait",        "journee_trop_grosse", "journee_absente", "journee_incomplete",
                                    "journee_trop_courte", "mesures_absentes", "panne",           "duree",
                                    "demande",        "coupures"};
    for (size_t k = 0; k < sizeof R / sizeof *R; k++)
        if (!strcmp(r, R[k])) return true;
    return false;
}

/* Compte un échec de plus de cette journée, gardé avec la suite ; rend le total. */
static unsigned echec_compter(st_veille *v, int64_t jour)
{
    char nom[16];
    jour_nom(jour, "%04d-%02u-%02u", nom);
    const sj *avant = sj_get(v->suite, "echec");
    double n = 0;
    if (!texte_vaut(avant, "jour", nom) || !sj_as_f64(sj_get(avant, "n"), &n) || !(n >= 0 && n < ECHECS_MAX)) n = 0;
    sj *o = sj_obj();
    if (!o || !sj_set(o, "jour", sj_str(nom)) || !sj_set(o, "n", sj_u64((uint64_t)n + 1))) {
        sj_free(o);
        return 0;
    }
    if (!sj_set(v->suite, "echec", o)) return 0;
    (void)ecrire_json(v->dossier, "suite.json", v->suite);
    return (unsigned)n + 1;
}

/* ==== Tour ==================================================================================== */
void st_veille_tic(st_veille *v)
{
    if (!v->svc || !st_svc_possible(v->svc)) return;
    st_svc_tic(v->svc);
    st_svc_bilan b;
    st_svc_resume(v->svc, &b);
    if (!v->allumee) {
        if (b.fin == ST_SVC_ATTEND) st_svc_oublier(v->svc);
        return;
    }
    int64_t t = maintenant(v), aujourdhui = t / J_MS;
    st_svc_demande d = {0};
    ge_ds source = {0};
    v->manque = v->env.chaine(v->env.ctx, &d, &source);
    if (v->manque) {
        ge_ds_free(&source);
        return;
    }
    /* Une autre antenne, hauteur ou récepteur : la suite repart de zéro, les journées de côté aussi. */
    ge_ds emp = {0};
    st_ds_printf(&emp, "%s|%s|%.4f|%s", d.antenne, d.radome ? d.radome : "", d.hauteur_m, d.recepteur ? d.recepteur : "");
    if (!emp.s || emp.oom) {
        ge_ds_free(&emp);
        ge_ds_free(&source);
        return;
    }
    if (!v->suite || !texte_vaut(v->suite, "chaine", d.pipeline) || !texte_vaut(v->suite, "empreinte", emp.s)) {
        bool avait = v->suite != nullptr;
        if (suite_neuve(v, d.pipeline, emp.s)) (void)ecrire_json(v->dossier, "suite.json", v->suite);
        DIR *h = avait ? opendir(v->extraits) : nullptr;
        struct dirent *f;
        while (h && (f = readdir(h)) != nullptr)
            if (f->d_name[0] != '.') extrait_retirer(v, f->d_name);
        if (h) closedir(h);
        st_svc_oublier(v->svc);
    }
    ge_ds_free(&emp);
    if (!v->suite) {
        ge_ds_free(&source);
        return;
    }
    /* La veille, dix minutes après sa fin. */
    extrait_suivre(v, t);
    if (t >= aujourdhui * J_MS + 10 * 60000 && !deja_calcule(v, aujourdhui - 1)) extraire(v, d.pipeline, source.s, aujourdhui - 1, t);
    ge_ds_free(&source);

    st_svc_resume(v->svc, &b);
    if (b.fin == ST_SVC_PRET || b.fin == ST_SVC_REFUSE) {
        if (!deja_calcule(v, b.jour)) {
            if (!noter(v, &b)) return;
            const sj *l = sj_get(v->suite, "jours");
            unsigned retenues = 0;
            for (size_t k = 0; l && k < sj_len(l); k++) {
                bool r;
                retenues += sj_as_bool(sj_get(sj_at(l, k), "retenu"), &r) && r;
            }
            if (v->env.calculee) v->env.calculee(v->env.ctx, v->svc, &d, retenues, juger(v));
        }
        extrait_retirer_jour(v, b.jour);
        st_svc_oublier(v->svc);
        st_svc_resume(v->svc, &b);
    }
    int64_t jour;
    (void)extraits_trier(v, aujourdhui, v->rapide ? AGE_RAPIDES : AGE_DEFINITIVES, &jour);
    if (b.fin == ST_SVC_ATTEND) return;
    if (b.fin == ST_SVC_ECHEC) {
        if (!v->reprise_ms) v->reprise_ms = t + REPRISE_MS;
        if (t < v->reprise_ms) return;
    }
    v->reprise_ms = 0;
    if (!jour || v->extrait || v->env.manuel_occupe(v->env.ctx)) return;
    /* Une journée qui échoue à chaque fois ne retient pas les suivantes. */
    if (b.fin == ST_SVC_ECHEC && raison_de_la_journee(b.raison) && echec_compter(v, b.jour) >= ECHECS_MAX) {
        if (!deja_calcule(v, b.jour) && !noter(v, &b)) return;
        extrait_retirer_jour(v, b.jour);
        st_svc_oublier(v->svc);
        return;
    }
    d.jour = jour;
    d.definitives = !v->rapide;
    d.final = false;
    d.antenne_en_place = false;
    st_svc_issue r = st_svc_lancer(v->svc, &d);
    (void)r;
}

static void tic(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_veille_tic(arg);
}

/* ==== Appels ================================================================================== */
st_veille *st_veille_new(struct event_base *base, const char *dossier, const st_svc_env *service, const st_veille_env *env)
{
    st_veille *v = calloc(1, sizeof *v);
    if (!v) return nullptr;
    v->service = *service;
    v->env = *env;
    v->allumee = ST_VEILLE_DEFAUT;
    v->dossier = st_strdup(dossier);
    v->extraits = sous(dossier, "extraits");
    if (!v->dossier || !v->extraits) {
        st_veille_free(v);
        return nullptr;
    }
    st_svc_env e = *service;
    e.diffusion = diffusion;
    e.dossier_rinex = dossier_extraits;
    e.occupe = occupe;
    e.maintenant = horloge;
    e.ctx = v;
    v->svc = st_svc_new(base, dossier, &e);
    if (!v->svc) {
        st_veille_free(v);
        return nullptr;
    }
    (void)mkdir(v->extraits, 0700);
    extraits_nettoyer(v);
    sj *r = lire_json(dossier, "veille.json");
    bool b;
    if (sj_as_bool(sj_get(r, "allumee"), &b)) v->allumee = b;
    if (sj_as_bool(sj_get(r, "rapide"), &b)) v->rapide = b;
    if (sj_as_bool(sj_get(r, "avis_lu"), &b)) v->avis_lu = b;
    sj_free(r);
    v->suite = lire_json(dossier, "suite.json");
    v->tic = event_new(base, -1, EV_PERSIST, tic, v);
    const struct timeval tv = {service->tic_ms ? (time_t)(service->tic_ms / 1000) : CADENCE_S, 0};
    if (v->tic) (void)event_add(v->tic, &tv);
    return v;
}

void st_veille_free(st_veille *v)
{
    if (!v) return;
    if (v->tic) event_free(v->tic);
    extrait_arreter(v);
    st_svc_free(v->svc);
    sj_free(v->suite);
    free(v->dossier);
    free(v->extraits);
    free(v);
}

bool st_veille_travaille(const st_veille *v) { return v->svc && st_svc_travaille(v->svc); }

void st_veille_ceder(st_veille *v)
{
    /* La journée reste de côté : elle sera reprise. */
    if (st_veille_travaille(v)) st_svc_oublier(v->svc);
}

static bool reglages_ecrire(const st_veille *v, bool allumee, bool rapide)
{
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "format", sj_u64(1)) && sj_set(o, "allumee", sj_bool(allumee)) && sj_set(o, "rapide", sj_bool(rapide)) &&
              sj_set(o, "avis_lu", sj_bool(true)) && ecrire_json(v->dossier, "veille.json", o);
    sj_free(o);
    return ok;
}

bool st_veille_regler(st_veille *v, bool allumee, bool rapide)
{
    if (!reglages_ecrire(v, allumee, rapide)) return false;
    bool change = v->rapide != rapide || (v->allumee && !allumee);
    v->avis_lu = true;
    v->allumee = allumee;
    v->rapide = rapide;
    if (change && v->svc) st_svc_oublier(v->svc);
    return true;
}

bool st_veille_avis_lu(st_veille *v)
{
    if (!reglages_ecrire(v, v->allumee, v->rapide)) return false;
    v->avis_lu = true;
    return true;
}

sj *st_veille_vue(const st_veille *v)
{
    sj *o = sj_obj();
    const sj *l = sj_get(v->suite, "jours");
    unsigned n = 0;
    DIR *h = opendir(v->extraits);
    struct dirent *f;
    while (h && (f = readdir(h)) != nullptr) n += f->d_name[0] != '.';
    if (h) closedir(h);
    bool ok = o && sj_set(o, "allumee", sj_bool(v->allumee)) && sj_set(o, "rapide", sj_bool(v->rapide)) &&
              sj_set(o, "avis", sj_bool(v->allumee && !v->avis_lu && !v->manque && v->suite)) &&
              sj_set(o, "manque", v->allumee && v->manque ? sj_str(v->manque) : sj_null()) && sj_set(o, "extraits", sj_u64(n)) &&
              sj_set(o, "etat", sj_str(juger(v))) &&
              sj_set(o, "jours", l ? sj_clone(l) : sj_arr());
    if (ok) return o;
    sj_free(o);
    return nullptr;
}
