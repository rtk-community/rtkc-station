/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Service du calcul de position (include/station/st_service.h). Chaque tour regarde l'étape gardée et fait le
 * pas suivant ; l'état est enregistré avant d'agir. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <jansson.h>

#include "gnss_engine/ge_time.h"
#include "station/st_files.h"
#include "station/st_pride.h"
#include "station/st_service.h"
#include "station/st_suivi.h"
#include "station/st_system.h"
#include "../../station/src/st_rinex_compte.h"
#include "../../leve/leve_adoption_texte.h"
#include "../../station/src/st_util.h"

#define H_MS (3600 * 1000LL)
#define J_MS (24 * H_MS)
#define DIFFUSION_MS 10000       /* la diffusion est regardée toutes les 10 s */
#define PERTES_MS (10 * 60000LL) /* une sortie qui perdait déjà avant n'est pas comptée */
#define CALCUL_MAX_MS (2 * H_MS)
#define SECOND_MAX_MS (30 * 60000LL)
#define PRIDE_MAX_MS (150 * 60000LL)
#define EPOQUES_MIN 1440 /* 12 h à 30 s : en dessous, la règle refuse ; 24 h conseillées */
#define JOURNEES_MAX 7   /* journées incomplètes avant d'abandonner */
#define REGLAGES "reglages.json"
#define NAVIGATION "navigation.rnx.gz"

typedef enum { FILS_AUCUN, FILS_CALCUL, FILS_SECOND, FILS_EXTRAIT } fils_quoi;
typedef enum { PRIDE_AUCUN, PRIDE_ROTATION, PRIDE_PREPARE, PRIDE_ATTEND } pride_pas;

struct st_svc {
    struct event_base *base;
    char *dossier, *travail;
    st_svc_env env;
    st_prod *prod;
    struct event *tic;
    st_suivi e;
    bool possible, pride;

    fils_quoi fils;
    pid_t pid;
    int64_t fils_ms;

    pride_pas pas;
    int64_t pride_ms;
    char rotation[ST_PROD_NOM + 1];

    bool voisine; /* de la journée en cours d'extraction */

    int64_t regarde_ms, pertes_ms;
    uint64_t perdues;
    bool perdues_vues;
    unsigned mauvais;
    unsigned journees;
};

/* ==== Outils ================================================================================== */
static int64_t maintenant(const st_svc *s)
{
    if (s->env.maintenant) return s->env.maintenant(s->env.ctx);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static uint32_t hasard(void)
{
    uint32_t v = 0;
    if (getrandom(&v, sizeof v, GRND_NONBLOCK) != (ssize_t)sizeof v) v = (uint32_t)time(nullptr) * 2654435761u;
    return v;
}

static char *sous(const char *dossier, const char *nom)
{
    ge_ds d = {0};
    st_ds_printf(&d, "%s/%s", dossier, nom);
    if (d.oom) {
        ge_ds_free(&d);
        return nullptr;
    }
    return d.s;
}

static bool enregistrer(st_svc *s)
{
    bool ok = st_suivi_ecrire(s->dossier, &s->e);
    if (!ok) st_log("warn", "station_core::position", "état du calcul de position non enregistré");
    return ok;
}

/* Lien dur, sinon copie (dossiers sur deux disques). */
bool st_svc_poser(const char *de, const char *vers)
{
    (void)unlink(vers);
    if (link(de, vers) == 0) return true;
    int a = open(de, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (a < 0 || fstat(a, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (a >= 0) close(a);
        return false;
    }
    int b = open(vers, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = b >= 0;
    static char t[65536];
    while (ok) {
        ssize_t k = read(a, t, sizeof t);
        if (k <= 0) {
            ok = k == 0;
            break;
        }
        ok = write(b, t, (size_t)k) == k;
    }
    /* Les marques du fichier suivent la copie (voisine, époques) ; un volume sans attributs les perd. */
    static const char *const MARQUES[] = {ST_RINEX_VOISINE, ST_RINEX_COMPTE};
    for (size_t k = 0; ok && k < 2; k++) {
        char v[64];
        ssize_t n = fgetxattr(a, MARQUES[k], v, sizeof v);
        if (n > 0) (void)fsetxattr(b, MARQUES[k], v, (size_t)n, 0);
    }
    close(a);
    if (b >= 0) ok = close(b) == 0 && ok;
    if (!ok) (void)unlink(vers);
    return ok;
}

/* ==== Diffusion =============================================================================== */
/* Regarde la diffusion toutes les 10 s. Rend le nombre de fois de suite où elle allait mal. */
static unsigned regarder(st_svc *s, int64_t t)
{
    if (s->regarde_ms && t - s->regarde_ms < DIFFUSION_MS && t >= s->regarde_ms) return s->mauvais;
    st_svc_diffusion d = {0};
    s->env.diffusion(s->env.ctx, &d);
    bool perd = s->perdues_vues && d.perdues > s->perdues;
    bool perdait = s->pertes_ms && t - s->pertes_ms < PERTES_MS;
    s->perdues = d.perdues;
    s->perdues_vues = true;
    s->regarde_ms = t;
    s->mauvais = d.retard || (perd && s->fils != FILS_AUCUN && !perdait) ? s->mauvais + 1 : 0;
    if (perd && s->fils == FILS_AUCUN) s->pertes_ms = t;
    return s->mauvais;
}

/* ==== Processus à part ======================================================================== */
static void fils_tuer(st_svc *s)
{
    if (s->fils == FILS_AUCUN) return;
    (void)kill(s->pid, SIGKILL);
    int st;
    while (waitpid(s->pid, &st, 0) < 0 && errno == EINTR) {}
    s->fils = FILS_AUCUN;
}

pid_t st_svc_processus(const char *erreur, char *const argv[])
{
    pid_t p = fork();
    if (p != 0) return p;
    int nul = open("/dev/null", O_RDWR), err = erreur ? open(erreur, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600) : nul;
    if (nul < 0 || err < 0 || dup2(nul, 0) < 0 || dup2(nul, 1) < 0 || dup2(err, 2) < 0) _exit(127);
    long max = sysconf(_SC_OPEN_MAX);
    for (int fd = 3; fd < (max > 0 && max < 65536 ? (int)max : 65536); fd++) (void)close(fd);
    /* Le noyau tue ce processus avant la diffusion. */
    int o = open("/proc/self/oom_score_adj", O_WRONLY);
    if (o >= 0) {
        ssize_t k = write(o, "1000", 4);
        (void)k;
        (void)close(o);
    }
    sigset_t vide;
    sigemptyset(&vide);
    sigprocmask(SIG_SETMASK, &vide, nullptr);
    char *const envp[] = {nullptr};
    execve(argv[0], argv, envp);
    _exit(127);
}

static bool fils_lancer(st_svc *s, fils_quoi quoi, char *const argv[])
{
    char *erreur = sous(s->travail, "erreur.txt");
    if (!erreur) return false;
    (void)unlink(erreur);
    pid_t p = st_svc_processus(erreur, argv);
    free(erreur);
    if (p < 0) return false;
    s->fils = quoi;
    s->pid = p;
    s->fils_ms = maintenant(s);
    s->mauvais = 0;
    return true;
}

/* Première ligne d'erreur du processus (64 Kio au plus lus). */
static void fils_erreur(const st_svc *s, char *out, size_t cap)
{
    out[0] = '\0';
    char *c = sous(s->travail, "erreur.txt");
    int fd = c ? open(c, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
    free(c);
    if (fd < 0) return;
    ssize_t n = read(fd, out, cap - 1);
    close(fd);
    out[n > 0 ? n : 0] = '\0';
    out[strcspn(out, "\n")] = '\0';
}

/* ==== Journée de mesures ====================================================================== */
typedef enum { JOUR_PAS_ENCORE, JOUR_PRET, JOUR_INCOMPLET, JOUR_COURT, JOUR_ABSENT } jour_etat;

static bool finit_par(const char *nom, const char *fin)
{
    size_t n = strlen(nom), m = strlen(fin);
    return n >= m && !strcmp(nom + n - m, fin);
}

bool st_svc_observations(const char *nom, const char *motif)
{
    const char *p = strstr(nom, motif);
    if (!p) return false;
    p += strlen(motif);
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9' || p[2] != 'S') return false;
    int pas = (p[0] - '0') * 10 + (p[1] - '0');
    if (!pas || 30 % pas || strncmp(p + 3, "_MO", 3) != 0) return false;
    p += 6;
    return !strcmp(p, ".rnx") || !strcmp(p, ".rnx.gz") || !strcmp(p, ".crx") || !strcmp(p, ".crx.gz");
}

/* La journée `jour` de la chaîne : fichiers publiés d'une seule pièce, au moins 12 h d'époques. */
static jour_etat journee(const st_svc *s, int64_t jour, int64_t t, ge_ds *obs, ge_ds *nav, bool *voisine)
{
    int64_t a, premier;
    uint32_t m, d;
    ge_civil_from_days(jour, &a, &m, &d);
    ge_ds dir = {0};
    if (t < (jour + 1) * J_MS + 10 * 60000 || !st_prep_jour((int)a, 1, 1, &premier)) return JOUR_PAS_ENCORE;
    jour_etat absent = t < (jour + 3) * J_MS ? JOUR_PAS_ENCORE : JOUR_ABSENT;
    if (!s->env.dossier_rinex(s->env.ctx, s->e.pipeline, &dir) || !dir.s) {
        ge_ds_free(&dir);
        return JOUR_ABSENT;
    }
    st_ds_printf(&dir, "/%04d%02u%02u", (int)a, (unsigned)m, (unsigned)d);
    DIR *h = dir.oom ? nullptr : opendir(dir.s);
    if (!h) {
        ge_ds_free(&dir);
        return absent;
    }
    char motif_o[48], motif_n[32];
    snprintf(motif_o, sizeof motif_o, "_R_%04d%03d0000_01D_", (int)a, (int)(jour - premier + 1));
    snprintf(motif_n, sizeof motif_n, "_R_%04d%03d0000_01D_MN.rnx", (int)a, (int)(jour - premier + 1));
    char fo[256] = "", fn[256] = "";
    unsigned n_obs = 0;
    bool parties = false;
    struct dirent *f;
    while ((f = readdir(h)) != nullptr) {
        if (f->d_name[0] == '.' || finit_par(f->d_name, ".tmp") || strlen(f->d_name) >= sizeof fo) continue;
        if (strstr(f->d_name, "_01D-")) parties = true;
        if (st_svc_observations(f->d_name, motif_o)) {
            memcpy(fo, f->d_name, strlen(f->d_name) + 1);
            n_obs++;
        }
        const char *p = strstr(f->d_name, motif_n);
        if (p && (!p[strlen(motif_n)] || !strcmp(p + strlen(motif_n), ".gz"))) memcpy(fn, f->d_name, strlen(f->d_name) + 1);
    }
    closedir(h);
    jour_etat r = absent;
    if (parties || n_obs > 1) {
        r = JOUR_INCOMPLET;
    } else if (n_obs == 1 && fn[0]) {
        st_ds_printf(obs, "%s/%s", dir.s, fo);
        st_ds_printf(nav, "%s/%s", dir.s, fn);
        struct stat so;
        st_rinex_compte c;
        r = !obs->oom && !nav->oom && lstat(obs->s, &so) == 0 && S_ISREG(so.st_mode) ? JOUR_PRET : JOUR_INCOMPLET;
        if (r == JOUR_PRET && getxattr(obs->s, ST_RINEX_COMPTE, &c, sizeof c) == (ssize_t)sizeof c &&
            c.taille == (uint64_t)so.st_size && c.attendues && c.epoques * 2880 < (uint64_t)EPOQUES_MIN * c.attendues)
            r = JOUR_COURT;
        char v;
        *voisine = r == JOUR_PRET && getxattr(obs->s, ST_RINEX_VOISINE, &v, 1) >= 0;
    }
    ge_ds_free(&dir);
    return r;
}

static void attendre_fichier(st_svc *s, int64_t t)
{
    ge_ds obs = {0}, nav = {0};
    bool voisine = false;
    jour_etat r = journee(s, s->e.jour, t, &obs, &nav, &voisine);
    if (r == JOUR_PRET) {
        /* La diffusion passe avant : l'extrait attend qu'elle aille bien. */
        char *m = sous(s->dossier, ST_SUIVI_MESURES), *n = sous(s->dossier, NAVIGATION);
        if (regarder(s, t) == 0) {
            char *argv[] = {(char *)(uintptr_t)s->env.programme, (char *)"--extraire-journee", obs.s, m, nullptr};
            s->voisine = voisine;
            if (!(m && n && st_svc_poser(nav.s, n) && fils_lancer(s, FILS_EXTRAIT, argv)) && st_suivi_echouer(&s->e, t, "disque"))
                (void)enregistrer(s);
        }
        free(m);
        free(n);
    } else if (r == JOUR_ABSENT) {
        ge_ds d = {0};
        bool sortie = s->env.dossier_rinex(s->env.ctx, s->e.pipeline, &d);
        ge_ds_free(&d);
        if (st_suivi_echouer(&s->e, t, sortie ? "journee_absente" : "enregistrement_absent")) (void)enregistrer(s);
    } else if (r == JOUR_INCOMPLET || r == JOUR_COURT) {
        if (++s->journees >= JOURNEES_MAX) {
            if (st_suivi_echouer(&s->e, t, "journee_absente")) (void)enregistrer(s);
        } else {
            s->e.jour++;
            snprintf(s->e.raison, sizeof s->e.raison, "%s", r == JOUR_COURT ? "journee_trop_courte" : "journee_incomplete");
            (void)enregistrer(s);
        }
    }
    ge_ds_free(&obs);
    ge_ds_free(&nav);
}

/* ==== Fin d'un calcul ========================================================================= */
static bool fin_de_calcul(const st_suivi *e)
{
    return e->etape != ST_ETAPE_TELECHARGEMENT && e->etape != ST_ETAPE_CALCUL && e->etape != ST_ETAPE_CONTROLE;
}

/* Vide « travail » ; la journée part quand plus aucun calcul ne la relira. */
static void ranger(st_svc *s, int64_t t)
{
    if (!fin_de_calcul(&s->e)) return;
    (void)st_suivi_vider_travail(s->dossier);
    s->rotation[0] = '\0';
    if (s->e.etape != ST_ETAPE_ATTENTE_FICHIER && !st_suivi_mesures_utiles(&s->e, t)) {
        char *m = sous(s->dossier, ST_SUIVI_MESURES), *n = sous(s->dossier, NAVIGATION);
        if (m) (void)unlink(m);
        if (n) (void)unlink(n);
        free(m);
        free(n);
    }
}

/* ==== Contrôle par PRIDE ====================================================================== */
static void pride_finir(st_svc *s, int64_t t, const char *pourquoi, const st_pride_comparaison *c)
{
    int q = s->e.vise_final ? ST_FINAL : ST_RAPIDE;
    s->pas = PRIDE_AUCUN;
    bool mesure = c && c->mesure && (c->avis == ST_PRIDE_AVIS_ACCORD || c->avis == ST_PRIDE_AVIS_EXAMINER);
    snprintf(s->e.raison_pride[q], sizeof s->e.raison_pride[q], "%s", mesure || !pourquoi ? "" : pourquoi);
    if (st_suivi_controle_fini(&s->e, t, mesure, mesure ? c->plat_mm / 1000.0 : 0, mesure ? c->haut_mm / 1000.0 : 0))
        (void)enregistrer(s);
    ranger(s, t);
}

/* Notre résultat, tel que la comparaison l'attend. */
static bool nous_lire(const st_svc *s, st_pride_nous *n)
{
    const sj *r = s->e.resultat[s->e.vise_final ? ST_FINAL : ST_RAPIDE];
    const sj *arp = sj_get(sj_get(r, "itrf2020"), "arp");
    const char *p;
    size_t k;
    *n = (st_pride_nous){.bas_antenne = true, .itrf2020 = true};
    if (!r || !arp || sj_len(arp) != 3) return false;
    for (size_t i = 0; i < 3; i++)
        if (!sj_as_f64(sj_at(arp, i), &n->ecef_m[i])) return false;
    if (!sj_as_str(sj_get(r, "verdict"), &p, &k)) return false;
    n->verdict = !strcmp(p, "ok") ? ST_PRIDE_NOUS_ACCEPTE : !strcmp(p, "confirm") ? ST_PRIDE_NOUS_CONFIRMER : ST_PRIDE_NOUS_REFUSE;
    if (!sj_as_str(sj_get(sj_get(r, "mesures_n"), "antenne"), &p, &k) || k >= sizeof n->antenne) return false;
    memcpy(n->antenne, p, k);
    if (!sj_as_f64(sj_get(r, "hauteur_m"), &n->hauteur_m)) return false;
    int64_t a;
    uint32_t m, d;
    ge_civil_from_days(s->e.jour, &a, &m, &d);
    n->annee = (int)a;
    n->mois = m;
    n->jour = d;
    return true;
}

static bool session_lire(const st_svc *s, double *debut, double *fin, unsigned *utc)
{
    char *c = sous(s->travail, ST_SECOND_DOSSIER "/" ST_SECOND_SESSION);
    char t[512];
    int fd = c ? open(c, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
    free(c);
    if (fd < 0) return false;
    ssize_t n = read(fd, t, sizeof t - 1);
    close(fd);
    sj *o = n > 0 ? sj_parse(t, (size_t)n) : nullptr;
    uint64_t u = 0;
    bool ok = o && sj_as_f64(sj_get(o, "debut_mjd"), debut) && sj_as_f64(sj_get(o, "fin_mjd"), fin) &&
              sj_as_u64(sj_get(o, "gps_utc_s"), &u) && u >= 1 && u <= 60;
    *utc = (unsigned)u;
    sj_free(o);
    return ok;
}

static void pride_preparer(st_svc *s, int64_t t)
{
    int q = s->e.vise_final ? ST_FINAL : ST_RAPIDE;
    const st_prod_fichier *lot = s->e.produits[q];
    char *m = sous(s->travail, ST_SUIVI_MESURES), *nav = sous(s->travail, NAVIGATION);
    char *m0 = sous(s->dossier, ST_SUIVI_MESURES), *nav0 = sous(s->dossier, NAVIGATION);
    bool ok = m && nav && m0 && nav0 && st_svc_poser(m0, m) && st_svc_poser(nav0, nav);
    free(m);
    free(nav);
    free(m0);
    free(nav0);
    char *argv[] = {(char *)(uintptr_t)s->env.programme, (char *)"--preparer-second", s->travail,
                    (char *)ST_SUIVI_MESURES, (char *)NAVIGATION, (char *)(uintptr_t)lot[ST_PROD_ORBITES].nom,
                    (char *)(uintptr_t)lot[ST_PROD_HORLOGES].nom, (char *)(uintptr_t)lot[ST_PROD_BIAIS].nom, s->rotation,
                    (char *)ST_PROD_TABLE, nullptr};
    if (!ok || !fils_lancer(s, FILS_SECOND, argv)) {
        pride_finir(s, t, "pride_panne", nullptr);
        return;
    }
    s->pas = PRIDE_PREPARE;
}

static void pride_deposer(st_svc *s, int64_t t)
{
    int q = s->e.vise_final ? ST_FINAL : ST_RAPIDE;
    double debut, fin;
    st_pride_demande d = {.final = q == ST_FINAL};
    const sj *r = s->e.resultat[q];
    const char *p;
    size_t n;
    int64_t a;
    uint32_t m, j;
    bool ok = session_lire(s, &debut, &fin, &d.gps_utc_s);
    memcpy(d.id, s->e.id, sizeof d.id);
    ge_civil_from_days(s->e.jour, &a, &m, &j);
    d.annee = (int)a;
    d.mois = m;
    d.jour = j;
    ok = ok && sj_as_str(sj_get(r, "antenne"), &p, &n) && n < sizeof d.antenne && sj_as_f64(sj_get(r, "hauteur_m"), &d.hauteur_m);
    if (ok) memcpy(d.antenne, p, n);
    if (ok && sj_as_str(sj_get(r, "radome"), &p, &n) && n < sizeof d.radome) memcpy(d.radome, p, n);
    char *src[ST_PRIDE_F_N] = {nullptr};
    for (int k = 0; ok && k < ST_PRIDE_F_N; k++) {
        if (k == ST_PRIDE_F_MAREE) continue;
        ge_ds c = {0};
        st_ds_printf(&c, "%s/" ST_SECOND_DOSSIER "/%s", s->travail, st_pride_fichier_nom((st_pride_fichier)k));
        src[k] = c.s;
        ok = !c.oom;
    }
    st_pride_err err = ok ? st_pride_deposer(s->env.pride_echange, &d, (const char *const *)src) : ST_PRIDE_PANNE;
    for (int k = 0; k < ST_PRIDE_F_N; k++) free(src[k]);
    if (err) {
        pride_finir(s, t, st_pride_code(err), nullptr);
        return;
    }
    s->pas = PRIDE_ATTEND;
    s->pride_ms = t;
}

static void pride_attendre(st_svc *s, int64_t t)
{
    st_pride_second second;
    st_pride_etat etat = st_pride_relire(s->env.pride_sortie, s->e.id, &second);
    if (etat == ST_PRIDE_ATTENTE && t - s->pride_ms < PRIDE_MAX_MS) return;
    if (etat != ST_PRIDE_FAIT) {
        (void)st_pride_arreter(s->env.pride_echange);
        pride_finir(s, t, etat == ST_PRIDE_ATTENTE ? "duree" : "pride_illisible", nullptr);
        return;
    }
    st_pride_nous nous;
    double debut, fin;
    unsigned utc;
    if (second.err) {
        pride_finir(s, t, st_pride_code(second.err), nullptr);
    } else if (!nous_lire(s, &nous) || !session_lire(s, &debut, &fin, &utc)) {
        pride_finir(s, t, "pride_panne", nullptr);
    } else {
        nous.debut_mjd = debut;
        nous.fin_mjd = fin;
        st_pride_comparaison c = st_pride_comparer(&nous, &second);
        pride_finir(s, t, "pride_non_comparable", &c);
    }
}

static void rotation_recue(void *ctx, const st_prod_fin *f)
{
    st_svc *s = ctx;
    if (s->e.etape != ST_ETAPE_CONTROLE || s->pas != PRIDE_ROTATION) return;
    int64_t t = maintenant(s);
    if (f->issue != ST_PROD_OK) {
        pride_finir(s, t, "produits_absents", nullptr);
        return;
    }
    memcpy(s->rotation, f->erp.nom, sizeof s->rotation);
    pride_preparer(s, t);
}

static void controler(st_svc *s, int64_t t)
{
    if (s->pas == PRIDE_AUCUN) {
        s->pas = PRIDE_ROTATION;
        if (!st_prod_lancer_rotation(s->prod, s->e.jour, s->e.vise_final, rotation_recue, s)) pride_finir(s, t, "pride_panne", nullptr);
        return;
    }
    if (regarder(s, t) >= 2) {
        fils_tuer(s);
        st_prod_arreter(s->prod);
        if (s->pas == PRIDE_ATTEND) (void)st_pride_arreter(s->env.pride_echange);
        pride_finir(s, t, "diffusion", nullptr);
        return;
    }
    if (s->pas == PRIDE_ATTEND) pride_attendre(s, t);
}

/* ==== Calcul ================================================================================== */
static bool demande_ecrire(st_svc *s)
{
    const st_suivi *e = &s->e;
    const st_prod_fichier *lot = e->produits[e->vise_final];
    char jour[32];
    int64_t a;
    uint32_t m, d;
    ge_civil_from_days(e->jour, &a, &m, &d);
    snprintf(jour, sizeof jour, "%04d-%02u-%02u", (int)a, (unsigned)m, (unsigned)d);
    sj *o = sj_obj(), *f = sj_obj(), *x = e->provenance.autonome ? sj_arr() : sj_null();
    bool ok = o && f && x;
    for (size_t k = 0; ok && e->provenance.autonome && k < 3; k++) ok = sj_push(x, sj_f64(e->provenance.autonome_ecef_m[k]));
    ok = ok && sj_set(f, "mesures", sj_str(ST_SUIVI_MESURES)) && sj_set(f, "orbites", sj_str(lot[ST_PROD_ORBITES].nom)) &&
         sj_set(f, "horloges", sj_str(lot[ST_PROD_HORLOGES].nom)) && sj_set(f, "biais", sj_str(lot[ST_PROD_BIAIS].nom)) &&
         sj_set(f, "antennes", sj_str(ST_PROD_TABLE));
    if (!ok) {
        sj_free(o);
        sj_free(f);
        sj_free(x);
        return false;
    }
    ok = sj_set(o, "format", sj_u64(1)) && sj_set(o, "id", sj_str(e->id)) && sj_set(o, "jour", sj_str(jour)) &&
         sj_set(o, "produits", sj_str(e->vise_final ? "final" : "rapide")) && sj_set(o, "antenne", sj_str(e->saisie.antenne)) &&
         sj_set(o, "radome", sj_str(e->saisie.radome)) && sj_set(o, "serie", sj_str(e->saisie.serie)) &&
         sj_set(o, "hauteur_m", sj_f64(e->saisie.hauteur_m)) && sj_set(o, "antenne_confirmee", sj_bool(e->saisie.antenne_confirmee)) &&
         sj_set(o, "voisine", sj_bool(e->provenance.voisine == ST_VOISINE_OUI)) && sj_set(o, "table_reprise", sj_bool(e->table_reprise));
    ok = sj_set(o, "autonome_ecef_m", x) && ok;
    ok = sj_set(o, "fichiers", f) && ok;
    ge_ds t = {0};
    if (ok) sj_write(&t, o);
    sj_free(o);
    char *c = sous(s->travail, ST_CALC_DEMANDE), *m0 = sous(s->dossier, ST_SUIVI_MESURES), *m1 = sous(s->travail, ST_SUIVI_MESURES),
         *a0 = sous(s->dossier, ST_PROD_TABLE), *a1 = sous(s->travail, ST_PROD_TABLE);
    ok = ok && !t.oom && c && m0 && m1 && a0 && a1 && st_cf_publish(c, t.s, t.len, true) == 0 && st_svc_poser(m0, m1) && st_svc_poser(a0, a1);
    free(c);
    free(m0);
    free(m1);
    free(a0);
    free(a1);
    ge_ds_free(&t);
    return ok;
}

static void calcul_lancer(st_svc *s, int64_t t)
{
    if (!st_suivi_calculer(&s->e, t)) return;
    /* Le numéro d'essai est sur la carte avant que le calcul ne parte. */
    if (!enregistrer(s)) return;
    char *argv[] = {(char *)(uintptr_t)s->env.programme, (char *)"--calculer-position", s->travail, nullptr};
    if (!demande_ecrire(s) || !fils_lancer(s, FILS_CALCUL, argv)) {
        if (st_suivi_echouer(&s->e, t, "disque")) (void)enregistrer(s);
        ranger(s, t);
    }
}

static void calcul_fini(st_svc *s, int code, int64_t t)
{
    char ligne[256];
    fils_erreur(s, ligne, sizeof ligne);
    bool change = false;
    if (code == ST_SORTIE_VERDICT) {
        st_calc_resultat r = {0};
        bool controle = s->pride && st_pride_installe(s->env.pride_moteur);
        change = st_calc_resultat_lire(s->travail, s->e.id, st_calc_raison_regle, &r) &&
                 st_suivi_verdict(&s->e, t, hasard(), &r, controle && r.verdict != ST_VERDICT_REFUSE && !r.raison_inconnue);
        sj_free(r.o);
        if (change && s->e.etape == ST_ETAPE_PRET && st_suivi_accepte(&s->e, s->e.vise_final && !s->e.prochain_ms) && !controle) {
            int q = s->e.resultat[ST_FINAL] ? ST_FINAL : ST_RAPIDE;
            snprintf(s->e.raison_pride[q], sizeof s->e.raison_pride[q], "%s", s->pride ? "pride_absent" : "pride_eteint");
        }
        if (!change) change = st_suivi_echouer(&s->e, t, "panne");
    } else if (code == ST_SORTIE_PRODUITS) {
        change = strncmp(ligne, "table_antennes_ancienne", 23) == 0 ? st_suivi_table_ancienne(&s->e, t, hasard())
                                                                    : st_suivi_produits_mauvais(&s->e, t, hasard());
    } else {
        change = st_suivi_echouer(&s->e, t, code == ST_SORTIE_LIMITE ? "memoire" : code == ST_SORTIE_DEMANDE ? "demande" : "panne");
    }
    if (change) (void)enregistrer(s);
    ranger(s, t);
}

/* ==== Téléchargements ========================================================================= */
static void table_recue(void *ctx, const st_prod_fin *f)
{
    st_svc *s = ctx;
    int64_t t = maintenant(s);
    if (f->issue == ST_PROD_OK) {
        st_prod_fichier table = f->antennes;
        table.recu_ms = t; /* une seule horloge pour l'âge de la table */
        st_suivi_table_recue(&s->e, &table);
        (void)enregistrer(s);
    } else if (!s->e.table.nom[0] && s->e.etape == ST_ETAPE_ATTENTE_PRODUITS) {
        /* Sans table, pas de calcul : on réessaie plus tard. */
        if (st_suivi_retenir(&s->e, t, st_suivi_issue_code(f->issue))) (void)enregistrer(s);
    }
}

static void lot_recu(void *ctx, const st_prod_fin *f)
{
    st_svc *s = ctx;
    int64_t t = maintenant(s);
    if (!st_suivi_lot_fini(&s->e, t, hasard(), f)) return;
    (void)enregistrer(s);
    if (f->issue == ST_PROD_OK)
        calcul_lancer(s, t);
    else
        ranger(s, t);
}

static void telecharger(st_svc *s, int64_t t)
{
    st_prod_avance a;
    st_prod_avancement(s->prod, &a);
    if (a.en_cours || (s->env.occupe && s->env.occupe(s->env.ctx))) return;
    /* La diffusion et la mémoire d'abord : rien n'est téléchargé pour un calcul qui ne partirait pas. */
    if (regarder(s, t) > 0) {
        if (st_suivi_retenir(&s->e, t, "diffusion")) (void)enregistrer(s);
        return;
    }
    if (st_suivi_table_perimee(&s->e, t)) {
        if (!st_prod_lancer_table(s->prod, table_recue, s) && st_suivi_retenir(&s->e, t, "panne")) (void)enregistrer(s);
        return;
    }
    if (!st_suivi_telecharger(&s->e, t)) return;
    if (enregistrer(s) && st_prod_lancer_lot(s->prod, s->e.jour, s->e.vise_final, lot_recu, s)) return;
    if (st_suivi_echouer(&s->e, t, "panne")) (void)enregistrer(s);
}

/* ==== Tour ==================================================================================== */
void st_svc_tic(st_svc *s)
{
    if (!s->possible) return;
    int64_t t = maintenant(s);
    if (s->fils != FILS_AUCUN) {
        fils_quoi quoi = s->fils;
        int statut;
        pid_t w = waitpid(s->pid, &statut, WNOHANG);
        if (w == s->pid || (w < 0 && errno != EINTR)) {
            s->fils = FILS_AUCUN;
            int code = w == s->pid && WIFEXITED(statut) ? WEXITSTATUS(statut) : -1;
            if (quoi == FILS_CALCUL) {
                calcul_fini(s, code, t);
            } else if (quoi == FILS_EXTRAIT) {
                st_suivi_provenance p = s->e.provenance;
                p.voisine = s->voisine ? ST_VOISINE_OUI : ST_VOISINE_NON;
                if (code == 0 ? st_suivi_fichier_pret(&s->e, &p, t, hasard()) : st_suivi_echouer(&s->e, t, code == ST_EXTRAIT_TROP_GROS ? "journee_trop_grosse" : "extrait"))
                    (void)enregistrer(s);
            } else if (s->e.etape == ST_ETAPE_CONTROLE) {
                if (code == 0)
                    pride_deposer(s, t);
                else
                    pride_finir(s, t, "pride_preparation", nullptr);
            }
        } else if (quoi == FILS_CALCUL && regarder(s, t) >= 2) {
            fils_tuer(s);
            if (st_suivi_remettre_plus_tard(&s->e, t)) (void)enregistrer(s);
            ranger(s, t);
        } else if (quoi == FILS_EXTRAIT && regarder(s, t) >= 2) {
            fils_tuer(s); /* reprise quand la diffusion ira bien */
        } else if (t - s->fils_ms >= (quoi == FILS_CALCUL ? CALCUL_MAX_MS : SECOND_MAX_MS)) {
            fils_tuer(s);
            if (quoi == FILS_EXTRAIT) {
                if (st_suivi_echouer(&s->e, t, "duree")) (void)enregistrer(s);
            } else if (quoi == FILS_CALCUL) {
                if (st_suivi_echouer(&s->e, t, "duree")) (void)enregistrer(s);
                ranger(s, t);
            } else {
                pride_finir(s, t, "duree", nullptr);
            }
        } else if (quoi == FILS_SECOND) {
            controler(s, t);
        }
        return;
    }
    (void)regarder(s, t);
    switch (s->e.etape) {
    case ST_ETAPE_ATTENTE_FICHIER: attendre_fichier(s, t); break;
    case ST_ETAPE_ATTENTE_PRODUITS:
    case ST_ETAPE_PRET:
        if (st_suivi_heure_venue(&s->e, t)) telecharger(s, t);
        else ranger(s, t);
        break;
    case ST_ETAPE_CONTROLE: controler(s, t); break;
    case ST_ETAPE_INACTIF:
    case ST_ETAPE_TELECHARGEMENT:
    case ST_ETAPE_CALCUL:
    case ST_ETAPE_REFUSE:
    case ST_ETAPE_ECHEC:
    case ST_ETAPE_N: break;
    }
}

static void tic(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_svc_tic(arg);
}

/* ==== Appels ================================================================================== */
static void reglages_lire(st_svc *s)
{
    s->pride = true; /* allumé d'origine */
    char *c = sous(s->dossier, REGLAGES);
    int fd = c ? open(c, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    free(c);
    if (fd < 0) return;
    char t[256];
    ssize_t n = read(fd, t, sizeof t);
    close(fd);
    sj *o = n > 0 && (size_t)n < sizeof t ? sj_parse(t, (size_t)n) : nullptr;
    bool v;
    if (o && sj_as_bool(sj_get(o, "pride"), &v)) s->pride = v;
    sj_free(o);
}

st_svc *st_svc_new(struct event_base *base, const char *dossier, const st_svc_env *env)
{
    st_svc *s = calloc(1, sizeof *s);
    if (!s) return nullptr;
    s->base = base;
    s->env = *env;
    s->dossier = st_strdup(dossier);
    s->travail = sous(dossier, ST_PROD_TRAVAIL);
    if (!s->dossier || !s->travail) {
        st_svc_free(s);
        return nullptr;
    }
    st_suivi_ouverture o = st_suivi_ouvrir(dossier, maintenant(s), st_calc_raison_regle, &s->e);
    if (o == ST_SUIVI_DE_COTE) st_log("warn", "station_core::position", "état du calcul de position illisible : mis de côté");
    if (o == ST_SUIVI_PANNE) {
        st_log("warn", "station_core::position", "dossier du calcul de position inutilisable : pas de calcul");
        return s;
    }
    reglages_lire(s);
    s->prod = st_prod_new(base, dossier, env->produits);
    s->tic = event_new(base, -1, EV_PERSIST, tic, s);
    unsigned ms = env->tic_ms ? env->tic_ms : 1000;
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000};
    s->possible = s->prod && s->tic && event_add(s->tic, &tv) == 0;
    return s;
}

static void interrompre(st_svc *s)
{
    fils_tuer(s);
    if (s->prod) st_prod_arreter(s->prod);
    if (s->pas == PRIDE_ATTEND) (void)st_pride_arreter(s->env.pride_echange);
    s->pas = PRIDE_AUCUN;
}

void st_svc_free(st_svc *s)
{
    if (!s) return;
    if (s->possible) {
        interrompre(s);
        if (st_suivi_arret_service(&s->e, maintenant(s))) (void)enregistrer(s);
    }
    if (s->tic) event_free(s->tic);
    st_prod_free(s->prod);
    st_suivi_liberer(&s->e);
    free(s->dossier);
    free(s->travail);
    free(s);
}

bool st_svc_json(const st_svc *s, ge_ds *out) { return st_suivi_json(&s->e, out); }
const char *st_svc_raison(const st_svc *s, bool anglais) { return st_suivi_raison_texte(s->e.raison, anglais); }
bool st_svc_possible(const st_svc *s) { return s->possible; }

bool st_svc_jugement(const st_svc *s, bool anglais, ge_ds *out)
{
    const sj *r = s->e.resultat[s->e.resultat[ST_FINAL] ? ST_FINAL : ST_RAPIDE];
    const sj *mesures = sj_get(r, "mesures_n");
    if (!mesures) return false;
    ge_ds t = {0};
    sj_write(&t, mesures);
    json_t *j = t.oom ? nullptr : json_loadb(t.s, t.len, 0, nullptr);
    ge_ds_free(&t);
    if (!j) return false;
    mh_leve_mesures m = mh_leve_mesures_vides();
    mh_leve_mesures_relire(j, &m);
    const mh_leve_decision d = mh_leve_controler(&m);
    mh_buf b = {0};
    if (d.verdict != MH_LEVE_ACCEPTE) mh_leve_texte(&m, &d, anglais, &b);
    bool ok = b.len > 0 && !b.failed;
    if (ok) ge_ds_catn(out, b.data, b.len);
    mh_buf_free(&b);
    json_decref(j);
    return ok && !out->oom;
}

void st_svc_avancement(const st_svc *s, st_prod_avance *a)
{
    *a = (st_prod_avance){0};
    if (s->prod) st_prod_avancement(s->prod, a);
}

st_svc_issue st_svc_lancer(st_svc *s, const st_svc_demande *d)
{
    if (!s->possible) return ST_SVC_PANNE;
    int64_t t = maintenant(s);
    st_suivi_etape et = s->e.etape;
    if (et != ST_ETAPE_INACTIF && et != ST_ETAPE_PRET && et != ST_ETAPE_REFUSE && et != ST_ETAPE_ECHEC) return ST_SVC_EN_COURS;
    char id[32];
    snprintf(id, sizeof id, "calc-%lld-%08x", (long long)(t / 1000), (unsigned)hasard());
    st_suivi_demande n = {.id = id, .pipeline = d->pipeline, .jour = d->jour, .final = d->final, .definitives = d->definitives,
                          .saisie = {.hauteur_m = d->hauteur_m, .antenne_confirmee = d->antenne_en_place}};
    if ((size_t)snprintf(n.saisie.antenne, sizeof n.saisie.antenne, "%s", d->antenne ? d->antenne : "") >= sizeof n.saisie.antenne ||
        (size_t)snprintf(n.saisie.radome, sizeof n.saisie.radome, "%s", d->radome ? d->radome : "") >= sizeof n.saisie.radome ||
        (size_t)snprintf(n.saisie.serie, sizeof n.saisie.serie, "%s", d->serie ? d->serie : "") >= sizeof n.saisie.serie)
        return ST_SVC_INVALIDE;
    /* Le récepteur n'est qu'un libellé : un nom trop long est laissé de côté. */
    if ((size_t)snprintf(n.saisie.recepteur, sizeof n.saisie.recepteur, "%s", d->recepteur ? d->recepteur : "") >= sizeof n.saisie.recepteur)
        n.saisie.recepteur[0] = '\0';
    interrompre(s);
    if (!st_suivi_lancer(&s->e, &n, t, hasard())) return ST_SVC_INVALIDE;
    s->journees = 0;
    (void)st_suivi_vider_travail(s->dossier);
    return enregistrer(s) ? ST_SVC_OK : ST_SVC_PANNE;
}

void st_svc_arreter(st_svc *s)
{
    if (!s->possible) return;
    int64_t t = maintenant(s);
    interrompre(s);
    if (st_suivi_arreter(&s->e, t)) (void)enregistrer(s);
    ranger(s, t);
}

static bool trois(const sj *v, double out[3])
{
    if (!v || sj_len(v) != 3) return false;
    for (size_t k = 0; k < 3; k++)
        if (!sj_as_f64(sj_at(v, k), &out[k])) return false;
    return true;
}

static bool mot(const sj *o, const char *cle, char *out, size_t cap)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, cle), &p, &n) || n >= cap || memchr(p, 0, n)) return false;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

bool st_svc_choisir(const st_svc *s, bool final, st_svc_choix *c)
{
    const st_suivi *e = &s->e;
    int q = final ? ST_FINAL : ST_RAPIDE;
    *c = (st_svc_choix){0};
    if (!s->possible || e->etape != ST_ETAPE_PRET || !st_suivi_accepte(e, q)) return false;
    const sj *r = e->resultat[q];
    char verdict[16];
    double annee;
    if (!mot(r, "verdict", verdict, sizeof verdict) || !mot(r, "repere", c->apres.repere, sizeof c->apres.repere) ||
        !sj_as_f64(sj_get(r, "epoch_year"), &annee) || !(annee > 1980 && annee < 2200))
        return false;
    bool etrf = !strncmp(c->apres.repere, "ETRF2000", 8);
    if (!trois(sj_get(sj_get(r, etrf ? "etrf2000" : "itrf2020"), "arp"), c->apres.ecef_m)) return false;
    memcpy(c->id, e->id, sizeof c->id);
    memcpy(c->pipeline, e->pipeline, sizeof c->pipeline);
    c->confirmer = strcmp(verdict, "ok") != 0;
    c->desaccord = e->controle[q].etat == ST_CTRL_ECART;
    double neu[3];
    if (trois(sj_get(sj_get(sj_get(r, "antenna"), "pco_neu"), "G1"), neu)) {
        c->pco = true;
        for (int k = 0; k < 3; k++) c->pco_neu_mm[k] = neu[k] * 1000.0;
    }
    int64_t a;
    uint32_t m, d;
    ge_civil_from_days(e->jour, &a, &m, &d);
    snprintf(c->apres.origine, sizeof c->apres.origine, "Station, calcul PPP du %04d-%02u-%02u, CODE %s, époque %.2f", (int)a,
             (unsigned)m, (unsigned)d, final ? "final" : "provisoire", annee);
    memcpy(c->antenne, e->saisie.antenne, sizeof c->antenne);
    memcpy(c->radome, e->saisie.radome, sizeof c->radome);
    memcpy(c->serie, e->saisie.serie, sizeof c->serie);
    c->hauteur_m = e->saisie.hauteur_m;
    return true;
}

sj *st_svc_envoi(const st_svc *s, bool final)
{
    const st_suivi *e = &s->e;
    int q = final ? ST_FINAL : ST_RAPIDE;
    const sj *r = e->resultat[q];
    double heures;
    char verdict[16], genre[16];
    if (!s->possible || !r || (e->etape != ST_ETAPE_PRET && e->etape != ST_ETAPE_REFUSE) || !mot(r, "verdict", verdict, sizeof verdict) ||
        !mot(r, "products_kind", genre, sizeof genre) || (strcmp(genre, "rapid") != 0 && strcmp(genre, "final") != 0) ||
        !sj_as_f64(sj_get(r, "hours"), &heures) || !(heures >= 12))
        return nullptr;
    const st_suivi_controle *c = &e->controle[q];
    bool desaccord = c->etat == ST_CTRL_ECART, accord = c->etat == ST_CTRL_ACCORD;
    double xyz[3], sigma[3], annee;
    bool etrf = trois(sj_get(sj_get(r, "etrf2000"), "arp"), xyz);
    bool retenu = e->etape == ST_ETAPE_PRET && !desaccord && strcmp(verdict, "refuse") != 0 &&
                  (etrf || trois(sj_get(sj_get(r, "itrf2020"), "arp"), xyz)) && trois(sj_get(r, "sigma_enu"), sigma);
    int64_t a;
    uint32_t m, d;
    ge_civil_from_days(e->jour, &a, &m, &d);
    char jour[32];
    snprintf(jour, sizeof jour, "%04d-%02u-%02u", (int)a, (unsigned)m, (unsigned)d);
    if (!sj_as_f64(sj_get(r, "epoch_year"), &annee)) annee = (double)a + (double)(e->jour - ge_days_from_civil(a, 1, 1)) / 365.25;
    const char *pourquoi = e->raison_pride[q][0] ? e->raison_pride[q] : s->pride ? "absent" : "off";
    const sj *raisons = sj_get(r, "raisons");
    sj *o = sj_obj(), *pride = sj_obj(), *ant = sj_obj(), *pos = retenu ? sj_arr() : sj_null(), *ec = retenu ? sj_arr() : sj_null();
    bool ok = o && pride && ant && pos && ec;
    for (size_t k = 0; ok && retenu && k < 3; k++) ok = sj_push(pos, sj_f64(xyz[k])) && sj_push(ec, sj_f64(sigma[k]));
    /* Seuil non éprouvé : les écarts partent, pas de verdict. La position d'un calcul en désaccord reste
     * retenue sur la Station (« retained » faux) : cela ne dépend pas de ce qui est dit au hub. */
    bool juge = s->env.seuil_eprouve;
    ok = ok && sj_set(pride, "status", sj_str(juge && accord ? "agreed" : juge && desaccord ? "disagreed" : "not_checked")) &&
         sj_set(pride, "reason", !(accord || desaccord) ? sj_str(pourquoi) : juge ? sj_null() : sj_str("threshold_unproven")) &&
         sj_set(pride, "horizontal_m", accord || desaccord ? sj_f64(c->plat_m) : sj_null()) &&
         sj_set(pride, "up_m", accord || desaccord ? sj_f64(c->haut_m) : sj_null()) &&
         sj_set(ant, "igs_type", sj_str(e->saisie.antenne)) && sj_set(ant, "radome", sj_str(e->saisie.radome[0] ? e->saisie.radome : "NONE")) &&
         sj_set(ant, "arp_height_m", sj_f64(e->saisie.hauteur_m));
    ok = ok && sj_set(o, "computation_id", sj_str(e->id)) && sj_set(o, "retained", sj_bool(retenu)) && sj_set(o, "point", sj_str("arp")) &&
         sj_set(o, "ref_frame", sj_str(etrf ? "ETRF2000" : "ITRF2020")) && sj_set(o, "epoch_year", sj_f64(annee)) &&
         sj_set(o, "observed_day", sj_str(jour)) && sj_set(o, "duration_h", sj_f64(heures > 24 ? 24 : heures)) &&
         sj_set(o, "products", sj_str(genre)) &&
         /* « refuse » n'accompagne qu'un résultat non retenu ; un désaccord de PRIDE se lit dans « pride ». */
         sj_set(o, "verdict", sj_str(retenu && !strcmp(verdict, "refuse") ? "confirm" : verdict)) &&
         sj_set(o, "reasons", raisons ? sj_clone(raisons) : sj_arr());
    if (ok) ok = sj_set(o, "ecef_m", pos), pos = nullptr;
    if (ok) ok = sj_set(o, "sigma_enu_m", ec), ec = nullptr;
    if (ok) ok = sj_set(o, "pride", pride), pride = nullptr;
    if (ok) ok = sj_set(o, "antenna", ant), ant = nullptr;
    sj_free(pride);
    sj_free(ant);
    sj_free(pos);
    sj_free(ec);
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

static st_suivi_position vers_suivi(const st_svc_position *p)
{
    st_suivi_position r = {.pco = p->pco};
    memcpy(r.ecef_m, p->ecef_m, sizeof r.ecef_m);
    memcpy(r.repere, p->repere, sizeof r.repere);
    memcpy(r.origine, p->origine, sizeof r.origine);
    memcpy(r.pco_mm, p->pco_mm, sizeof r.pco_mm);
    return r;
}

bool st_svc_appliquer(st_svc *s, bool final, const st_svc_position *apres, const st_svc_position *avant)
{
    st_suivi_position n = vers_suivi(apres), o = avant ? vers_suivi(avant) : (st_suivi_position){0};
    return s->possible && st_suivi_appliquer(&s->e, maintenant(s), final, &n, avant ? &o : nullptr) && enregistrer(s);
}

bool st_svc_remise(const st_svc *s, const char *id, const st_svc_position *en_service, st_svc_position *avant)
{
    st_suivi_position n = vers_suivi(en_service);
    if (!s->possible || strcmp(s->e.applique.id, id) != 0 || !st_suivi_remise_possible(&s->e, &n)) return false;
    const st_suivi_position *a = &s->e.applique.avant;
    *avant = (st_svc_position){.pco = a->pco};
    memcpy(avant->ecef_m, a->ecef_m, sizeof avant->ecef_m);
    memcpy(avant->repere, a->repere, sizeof avant->repere);
    memcpy(avant->origine, a->origine, sizeof avant->origine);
    memcpy(avant->pco_mm, a->pco_mm, sizeof avant->pco_mm);
    return true;
}

bool st_svc_remise_faite(st_svc *s)
{
    if (!s->possible) return false;
    st_suivi_remise_faite(&s->e);
    return enregistrer(s);
}

void st_svc_oublier(st_svc *s)
{
    if (!s->possible) return;
    interrompre(s);
    st_prod_fichier table = s->e.table;
    st_suivi_liberer(&s->e);
    s->e.table = table;
    (void)enregistrer(s);
    ranger(s, maintenant(s));
}

bool st_svc_travaille(const st_svc *s)
{
    st_prod_avance a;
    st_svc_avancement(s, &a);
    return a.en_cours || s->fils != FILS_AUCUN || s->e.etape == ST_ETAPE_TELECHARGEMENT || s->e.etape == ST_ETAPE_CALCUL ||
           s->e.etape == ST_ETAPE_CONTROLE;
}

void st_svc_resume(const st_svc *s, st_svc_bilan *b)
{
    const st_suivi *e = &s->e;
    *b = (st_svc_bilan){.jour = e->jour, .pride = "not_checked", .raison = e->raison};
    switch (e->etape) {
    case ST_ETAPE_INACTIF: return;
    case ST_ETAPE_REFUSE: b->fin = ST_SVC_REFUSE; return;
    case ST_ETAPE_ECHEC: b->fin = ST_SVC_ECHEC; return;
    case ST_ETAPE_PRET: break;
    default: b->fin = ST_SVC_ATTEND; return;
    }
    int q = e->resultat[ST_FINAL] ? ST_FINAL : ST_RAPIDE;
    const sj *r = e->resultat[q];
    b->fin = trois(sj_get(sj_get(r, "itrf2020"), "arp"), b->itrf_m) ? ST_SVC_PRET : ST_SVC_REFUSE;
    b->etrf = trois(sj_get(sj_get(r, "etrf2000"), "arp"), b->etrf_m);
    (void)trois(sj_get(r, "sigma_enu"), b->sigma_m);
    if (e->controle[q].etat == ST_CTRL_ACCORD) b->pride = "agreed";
    if (e->controle[q].etat == ST_CTRL_ECART) b->pride = "disagreed";
}

bool st_svc_pride_allume(const st_svc *s) { return s->pride; }
bool st_svc_pride_installe(const st_svc *s) { return st_pride_installe(s->env.pride_moteur); }

bool st_svc_pride_regler(st_svc *s, bool allume)
{
    static const char OUI[] = "{\"format\":1,\"pride\":true}\n", NON[] = "{\"format\":1,\"pride\":false}\n";
    char *c = sous(s->dossier, REGLAGES);
    bool ok = c && st_cf_publish(c, allume ? OUI : NON, strlen(allume ? OUI : NON), true) == 0;
    free(c);
    if (ok) s->pride = allume;
    return ok;
}
