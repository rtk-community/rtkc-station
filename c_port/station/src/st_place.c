/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Place gardée libre pour les enregistrements : voir st_place.h. */
#define _GNU_SOURCE
#include "station/st_place.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "station/st_files.h"
#include "station/st_rinex.h"
#include "st_util.h"

typedef struct {
    char *pipeline, *dir, *marker;
    size_t index;
    bool envoi; /* sortie RINEX envoyée vers un dépôt : fichiers jamais envoyés nommés à l'effacement */
    st_rinex_settings r;
    bool pause, arret;
    /* passage en cours */
    bool lu, traite;
    st_place_mesure m;
    /* disque : gardé d'un passage à l'autre, recopié entre dossiers du même disque */
    bool proche;
    int64_t averti; /* durée de l'avertissement (ms de marche), ST_PLACE_DELAI_MS au plus ; -1 : pas encore lue */
    int64_t vu;     /* dernier passage (horloge monotone) */
    char occupes[2][9]; /* st_place_occupe */
    bool occupe;
} dossier;

struct st_place {
    st_place_opts o;
    dossier *v;
    size_t n;
    pthread_mutex_t verrou; /* `pause` de chaque dossier et `etat` */
    st_place_etat etat;
    st_place_reglage avant; /* du passage précédent ; seuil 0 : aucun */
};

#define HEURE_MS 3600000LL

typedef struct {
    size_t i; /* dossier */
    char day[9];
    const char *marker; /* de la sortie, emprunté */
    uint64_t octets;
    bool attente; /* fichiers jamais envoyés au dépôt */
} candidat;

const char *st_place_choix_nom(st_place_choix c) { return c == ST_PLACE_EFFACER ? "effacer" : "pause"; }

bool st_place_choix_de(const char *s, st_place_choix *c)
{
    if (strcmp(s, "pause") != 0 && strcmp(s, "effacer") != 0) return false;
    *c = s[0] == 'e' ? ST_PLACE_EFFACER : ST_PLACE_PAUSER;
    return true;
}

static bool mesurer_statvfs(void *arg, const char *dir, st_place_mesure *m)
{
    (void)arg;
    struct stat st;
    struct statvfs v;
    if (stat(dir, &st) != 0 || statvfs(dir, &v) != 0) return false;
    double used = (double)v.f_blocks - (double)v.f_bfree, all = used + (double)v.f_bavail;
    if (!(all > 0.0)) return false;
    *m = (st_place_mesure){(uint64_t)st.st_dev, used / all * 100.0, (uint64_t)v.f_bavail * (uint64_t)v.f_frsize,
                           (uint64_t)all * (uint64_t)v.f_frsize};
    return true;
}

static bool mesurer(const st_place *p, const char *dir, st_place_mesure *m)
{
    return (p->o.mesurer ? p->o.mesurer : mesurer_statvfs)(p->o.arg, dir, m);
}

st_place *st_place_new(const st_config *cfg, const char *base, const st_place_opts *o)
{
    st_place *p = calloc(1, sizeof *p);
    if (!p) return nullptr;
    if (pthread_mutex_init(&p->verrou, nullptr) != 0) {
        free(p);
        return nullptr;
    }
    if (o) p->o = *o;
    for (size_t i = 0; i < cfg->n_pipelines; i++) {
        const st_pipeline *q = &cfg->pipelines[i];
        for (size_t j = 0; j < q->n_outputs; j++) {
            const st_output *s = &q->outputs[j];
            if ((s->kind != ST_OUT_RINEX && s->kind != ST_OUT_FILE) || !s->dir) continue;
            dossier *v = realloc(p->v, (p->n + 1) * sizeof *v);
            if (!v) goto fail;
            p->v = v;
            ge_ds d = {0};
            if (s->dir[0] == '/')
                ge_ds_cat(&d, s->dir);
            else
                st_ds_printf(&d, "%s/%s", base, s->dir);
            ge_ds m = {0};
            if (s->marker)
                ge_ds_cat(&m, s->marker);
            else
                st_marker_from(&m, q->id ? q->id : "", q->id ? strlen(q->id) : 0);
            v[p->n] = (dossier){.pipeline = st_strdup(q->id ? q->id : ""), .dir = st_ds_take(&d), .marker = st_ds_take(&m),
                                .index = j, .averti = -1, .arret = !q->enabled || !st_output_enabled(s),
                                .envoi = s->kind == ST_OUT_RINEX && s->push && s->push[0],
                                .r = {.period = s->period, .interval_s = s->interval_s, .gzip = s->gzip,
                                      .hatanaka = s->hatanaka}};
            const dossier *x = &v[p->n++];
            if (!x->pipeline || !x->dir || !x->marker) goto fail;
        }
    }
    return p;
fail:
    st_place_free(p);
    return nullptr;
}

void st_place_free(st_place *p)
{
    if (!p) return;
    for (size_t i = 0; i < p->n; i++) {
        free(p->v[i].pipeline);
        free(p->v[i].dir);
        free(p->v[i].marker);
    }
    free(p->v);
    pthread_mutex_destroy(&p->verrou);
    free(p);
}

void st_place_jours_free(st_place_jour *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(v[i].pipeline);
        free(v[i].attente);
    }
    free(v);
}

size_t st_place_dates(const st_place_jour *v, size_t n)
{
    size_t r = 0;
    for (size_t i = 0; i < n; i++) {
        size_t k = 0;
        while (k < i && strcmp(v[k].day, v[i].day) != 0) k++;
        r += k == i;
    }
    return r;
}

static int cmp_candidat(const void *a, const void *b)
{
    const candidat *x = a, *y = b;
    if (x->attente != y->attente) return x->attente ? 1 : -1; /* jamais envoyés : en dernier */
    int c = strcmp(x->day, y->day);
    return c ? c : x->i < y->i ? -1 : x->i > y->i;
}

void st_place_occupe(st_place *p, const char *pipeline, size_t index, const char jours[2][9], bool tout)
{
    for (size_t i = 0; i < p->n; i++) {
        dossier *d = &p->v[i];
        if (d->index != index || strcmp(d->pipeline, pipeline)) continue;
        memcpy(d->occupes, jours, sizeof d->occupes);
        d->occupe = tout;
    }
}

void st_place_arret(st_place *p, const char *pipeline, size_t index, bool arrete)
{
    pthread_mutex_lock(&p->verrou);
    for (size_t i = 0; i < p->n; i++)
        if (p->v[i].index == index && !strcmp(p->v[i].pipeline, pipeline)) p->v[i].arret = arrete;
    pthread_mutex_unlock(&p->verrou);
}

static bool arrete(st_place *p, size_t i)
{
    pthread_mutex_lock(&p->verrou);
    bool r = p->v[i].arret;
    pthread_mutex_unlock(&p->verrou);
    return r;
}

/* Fichiers d'un jour, au plus (comme la durée de conservation). */
#define JOUR_FICHIERS 4096

static bool nom_a_nous(void *arg, const char *nom)
{
    const candidat *c = arg;
    return st_rinex_day_file_ours(nom, c->day, c->marker);
}

/* Jour effaçable : une vraie date, un dossier plat, et rien que des fichiers écrits par la Station. `octets` : place
 * qu'il rendrait, comptée au plus juste (fichier creux : ce qu'il occupe). */
typedef enum { JOUR_A_NOUS, JOUR_VIDE, JOUR_ETRANGER } jour_genre;
static jour_genre jour_lire(int parent, candidat *c)
{
    c->octets = 0;
    int fd = st_ad_child(parent, c->day);
    DIR *r = fd >= 0 ? fdopendir(fd) : nullptr;
    struct stat dehors, dedans;
    if (!r || fstat(parent, &dehors) != 0 || fstat(fd, &dedans) != 0 || dedans.st_dev != dehors.st_dev) {
        if (r) closedir(r);
        else if (fd >= 0) close(fd);
        return JOUR_ETRANGER;
    }
    bool ok = true;
    size_t n = 0;
    const struct dirent *e;
    while (ok && (errno = 0, e = readdir(r))) {
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ok = n++ < JOUR_FICHIERS && fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode) &&
             nom_a_nous(c, e->d_name);
        if (!ok || st.st_nlink > 1) continue;
        uint64_t t = (uint64_t)st.st_size, b = (uint64_t)st.st_blocks * 512;
        c->octets += t < b ? t : b;
    }
    ok = ok && !errno;
    closedir(r);
    return !ok ? JOUR_ETRANGER : c->octets ? JOUR_A_NOUS : JOUR_VIDE;
}

/* Durée d'avertissement gardée d'un démarrage à l'autre : la taille d'un petit fichier, un octet par heure.
 * Rien à relire de son contenu, et un octet de plus s'écrit même sur un disque plein. */
static int64_t marque_lire(const char *dir)
{
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat st;
    bool ok = fd >= 0 && fstatat(fd, ST_PLACE_MARQUE, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode);
    if (fd >= 0) close(fd);
    if (!ok) return 0;
    return st.st_size < ST_PLACE_DELAI_MS / HEURE_MS ? (int64_t)st.st_size * HEURE_MS : ST_PLACE_DELAI_MS;
}

static void marque_ecrire(const char *dir, int64_t averti)
{
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    if (averti <= 0) {
        (void)unlinkat(fd, ST_PLACE_MARQUE, 0);
    } else {
        int f = openat(fd, ST_PLACE_MARQUE, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0644);
        struct stat st;
        if (f >= 0 && fstat(f, &st) == 0 && S_ISREG(st.st_mode))
            for (int64_t k = st.st_size; k < averti / HEURE_MS && write(f, ".", 1) == 1;) k++;
        if (f >= 0) close(f);
    }
    close(fd);
}

/* Fichiers de ce jour jamais envoyés au dépôt, ajoutés à `noms` ; leur nombre. */
static size_t jamais_envoyes(const dossier *d, int fd, const char *day, ge_ds *noms)
{
    if (!d->envoi) return 0;
    st_rinex_settings r = d->r;
    r.dir = d->dir;
    r.marker = d->marker;
    return st_rinex_day_unsent(&r, fd, day, noms);
}

/* Jours du dossier `i` strictement avant `limite`, ajoutés à la liste ; *etrangers : ceux laissés pour un fichier qui
 * n'est pas de la Station. */
static bool lister(const dossier *d, size_t i, const char *limite, bool heure_sure, candidat **v, size_t *n,
                   uint64_t *etrangers)
{
    if (d->occupe) return true;
    int fd = open(d->dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *r = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!r) {
        if (fd >= 0) close(fd);
        return true;
    }
    size_t debut = *n;
    bool ok = true;
    char recents[2][9] = {"", ""}; /* les deux plus récents, [0] le plus récent */
    for (struct dirent *e; ok && (e = readdir(r));) {
        struct stat st;
        if (!st_ymd8_valid(e->d_name, strlen(e->d_name)) || fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode))
            continue;
        if (strcmp(e->d_name, recents[0]) > 0) {
            memcpy(recents[1], recents[0], 9);
            memcpy(recents[0], e->d_name, 9);
        } else if (strcmp(e->d_name, recents[1]) > 0) {
            memcpy(recents[1], e->d_name, 9);
        }
        if (strcmp(e->d_name, limite) >= 0 || !strcmp(e->d_name, d->occupes[0]) || !strcmp(e->d_name, d->occupes[1]))
            continue;
        candidat x = {.i = i, .marker = d->marker};
        memcpy(x.day, e->d_name, 9);
        jour_genre g = jour_lire(fd, &x);
        *etrangers += g == JOUR_ETRANGER;
        if (g != JOUR_A_NOUS) continue;
        candidat *w = realloc(*v, (*n + 1) * sizeof *w);
        if (!w) {
            ok = false;
            break;
        }
        *v = w;
        ge_ds noms = {0};
        x.attente = jamais_envoyes(d, fd, e->d_name, &noms) != 0;
        ge_ds_free(&noms);
        w[(*n)++] = x;
    }
    closedir(r);
    if (!heure_sure) {
        size_t k = debut;
        for (size_t a = debut; a < *n; a++)
            if (strcmp((*v)[a].day, recents[0]) && strcmp((*v)[a].day, recents[1])) (*v)[k++] = (*v)[a];
        *n = k;
    }
    return ok;
}

/* Un jour effacé, ajouté au compte rendu ; faux si rien n'a été libéré. */
static bool effacer(st_place *p, candidat *c, st_place_jour **out, size_t *n)
{
    if (arrete(p, c->i)) return false;
    const dossier *d = &p->v[c->i];
    int fd = open(d->dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    ge_ds noms = {0};
    size_t a = jamais_envoyes(d, fd, c->day, &noms);
    /* Relu juste avant : son contenu a pu changer depuis la liste. */
    bool ok = jour_lire(fd, c) == JOUR_A_NOUS && st_ad_remove_flat_day_if(fd, c->day, JOUR_FICHIERS, nom_a_nous, c) == 0;
    close(fd);
    st_place_jour *v = ok ? realloc(*out, (*n + 1) * sizeof *v) : nullptr;
    if (v) {
        *out = v;
        v[*n] = (st_place_jour){.pipeline = st_strdup(d->pipeline), .index = d->index, .octets = c->octets,
                                .attente = a && noms.s ? st_strdup(noms.s) : nullptr};
        memcpy(v[(*n)++].day, c->day, 9);
    }
    ge_ds_free(&noms);
    return ok;
}

/* Jours à effacer pour passer de `m` sous `cible`, ajoutés à l'état (effacés ou non, selon le choix). Liste
 * triée par cmp_candidat : une même date se suit, sauf entre jours envoyés et jamais envoyés. */
static void prevoir(st_place_etat *e, const st_place_mesure *m, double cible, const candidat *c, size_t n)
{
    double pct = m->pct;
    for (size_t k = 0; k < n && pct >= cible && cible > 0.0; k++) {
        pct -= m->taille ? (double)c[k].octets * 100.0 / (double)m->taille : 0.0;
        e->prevu.octets += c[k].octets;
        bool neuf = !k || c[k].attente != c[k - 1].attente || strcmp(c[k].day, c[k - 1].day) != 0;
        if (!neuf) continue;
        e->prevu.attente += c[k].attente;
        for (size_t i = 0; neuf && c[k].attente && i < k && !c[i].attente; i++) neuf = strcmp(c[i].day, c[k].day) != 0;
        if (!e->prevu.jours || strcmp(c[k].day, e->prevu.premier) < 0) memcpy(e->prevu.premier, c[k].day, 9);
        if (!e->prevu.jours || strcmp(c[k].day, e->prevu.dernier) > 0) memcpy(e->prevu.dernier, c[k].day, 9);
        e->prevu.jours += neuf;
    }
}

st_place_jour *st_place_passe(st_place *p, int64_t now_ms, int64_t mono_ms, const st_place_reglage *r,
                              bool heure_sure, size_t *n)
{
    *n = 0;
    st_place_jour *out = nullptr;
    const bool effacer_oui = r->choix == ST_PLACE_EFFACER;
    uint32_t seuil = r->seuil;
    if (seuil < ST_PLACE_SEUIL_MIN || seuil > ST_PLACE_SEUIL_MAX) seuil = ST_PLACE_SEUIL_DEFAUT;
    /* La veille à 0 h UTC : ce jour et les suivants ne sont pas des candidats. */
    char limite[9] = "";
    time_t veille = (time_t)(now_ms / 1000 - 86400);
    struct tm tm;
    if (!gmtime_r(&veille, &tm) || strftime(limite, sizeof limite, "%Y%m%d", &tm) != 8) limite[0] = 0;
    st_place_etat e = {.seuil = seuil, .choix = effacer_oui ? ST_PLACE_EFFACER : ST_PLACE_PAUSER};
    /* « Effacer » choisi, ou seuil baissé : ce qui était annoncé change, l'avertissement repart du début. */
    const bool repart = p->avant.seuil && (seuil < p->avant.seuil || r->tour != p->avant.tour || e.choix != p->avant.choix);
    for (size_t i = 0; i < p->n; i++) {
        p->v[i].traite = p->v[i].lu = false;
        if (arrete(p, i)) {
            /* Hors du compte. À la reprise, seul l'avertissement déjà noté dans son dossier vaut encore. */
            if (repart || !effacer_oui) marque_ecrire(p->v[i].dir, 0);
            p->v[i].averti = -1;
            p->v[i].proche = false;
            pthread_mutex_lock(&p->verrou);
            p->v[i].pause = false;
            pthread_mutex_unlock(&p->verrou);
            continue;
        }
        p->v[i].lu = mesurer(p, p->v[i].dir, &p->v[i].m);
        if (!p->v[i].lu || p->v[i].averti >= 0) continue;
        p->v[i].averti = marque_lire(p->v[i].dir);
        p->v[i].proche = p->v[i].averti > 0;
        p->v[i].vu = mono_ms;
    }
    for (size_t i = 0; repart && i < p->n; i++) {
        if (p->v[i].averti > 0) marque_ecrire(p->v[i].dir, 0);
        p->v[i].averti = p->v[i].averti > 0 ? 0 : p->v[i].averti;
        p->v[i].vu = mono_ms;
    }
    p->avant = (st_place_reglage){.choix = e.choix, .seuil = seuil, .tour = r->tour};
    for (size_t i = 0; i < p->n; i++) {
        dossier *d = &p->v[i];
        if (d->traite || !d->lu) continue;
        st_place_mesure m = d->m;
        /* Même disque : même avertissement, le plus long compte. */
        bool proche = false, pause = false;
        int64_t averti = 0;
        for (size_t k = i; k < p->n; k++) {
            if (!p->v[k].lu || p->v[k].m.disque != m.disque) continue;
            int64_t a = p->v[k].averti + (mono_ms > p->v[k].vu ? mono_ms - p->v[k].vu : 0);
            if (p->v[k].proche && a > averti) averti = a;
            proche = proche || p->v[k].proche;
            pause = pause || p->v[k].pause;
        }
        double avant = (double)(effacer_oui ? seuil : ST_PLACE_GARDE_PCT) - (double)ST_PLACE_AVANCE;
        proche = m.pct >= (proche ? avant - 2.0 : avant);
        if (!proche || !effacer_oui) averti = 0;
        if (averti > ST_PLACE_DELAI_MS) averti = ST_PLACE_DELAI_MS;
        size_t avant_n = *n;
        double cible = 0.0; /* effacer jusqu'à repasser dessous ; 0 : rien à effacer */
        if (m.pct >= (double)seuil) {
            candidat *c = nullptr;
            size_t nc = 0;
            for (size_t k = i; k < p->n; k++)
                if (p->v[k].lu && p->v[k].m.disque == m.disque && !lister(&p->v[k], k, limite, heure_sure, &c, &nc, &e.etrangers))
                    break;
            if (nc) qsort(c, nc, sizeof *c, cmp_candidat);
            uint64_t octets = 0;
            for (size_t k = 0; k < nc; k++) octets += c[k].octets;
            double au_mieux = m.pct - (m.taille ? (double)octets * 100.0 / (double)m.taille : 0.0);
            if (nc && au_mieux < (double)seuil)
                cible = (double)seuil;
            else if (nc && m.pct >= (double)ST_PLACE_URGENCE && au_mieux < (double)ST_PLACE_URGENCE)
                cible = (double)ST_PLACE_URGENCE;
            if (!effacer_oui || averti < ST_PLACE_DELAI_MS)
                prevoir(&e, &m, cible, c, nc);
            else
                for (size_t k = 0; k < nc && m.pct >= cible && cible > 0.0; k++)
                    if (effacer(p, &c[k], &out, n) && !mesurer(p, d->dir, &m)) break;
            free(c);
        }
        /* Reprise un peu plus bas que la pause, pour ne pas alterner. */
        double plein = (double)(effacer_oui ? ST_PLACE_PAUSE_PCT : ST_PLACE_GARDE_PCT);
        pause = pause ? m.pct >= plein - 1.0 && m.libre < ST_PLACE_PAUSE_OCTETS / 4 * 5
                      : m.pct >= plein && m.libre < ST_PLACE_PAUSE_OCTETS;
        st_place_niveau niveau = pause ? ST_PLACE_EN_PAUSE : *n > avant_n ? ST_PLACE_EFFACE
                                 : effacer_oui && m.pct >= (double)seuil &&
                                   (!(cible > 0.0) || averti >= ST_PLACE_DELAI_MS) ? ST_PLACE_REMPLI
                                 : proche ? ST_PLACE_PROCHE : ST_PLACE_BIEN;
        if (!e.connu || niveau > e.niveau || (niveau == e.niveau && m.pct > e.pct)) {
            e.niveau = niveau;
            e.pct = m.pct;
        }
        e.connu = true;
        pthread_mutex_lock(&p->verrou);
        for (size_t k = i; k < p->n; k++) {
            if (!p->v[k].lu || p->v[k].m.disque != d->m.disque) continue;
            if (averti / HEURE_MS != p->v[k].averti / HEURE_MS || (!proche && p->v[k].proche))
                marque_ecrire(p->v[k].dir, averti);
            p->v[k].proche = proche;
            p->v[k].averti = averti;
            p->v[k].vu = mono_ms;
            p->v[k].pause = pause;
            p->v[k].traite = true;
        }
        pthread_mutex_unlock(&p->verrou);
    }
    pthread_mutex_lock(&p->verrou);
    e.jours = p->etat.jours + st_place_dates(out, *n);
    memcpy(e.dernier, *n ? out[*n - 1].day : p->etat.dernier, 9);
    p->etat = e;
    pthread_mutex_unlock(&p->verrou);
    return out;
}

bool st_place_pause(const st_place *p, const char *pipeline, size_t index)
{
    if (!p) return false;
    pthread_mutex_t *v = (pthread_mutex_t *)&p->verrou;
    bool r = false;
    pthread_mutex_lock(v);
    for (size_t i = 0; i < p->n && !r; i++)
        r = p->v[i].pause && !p->v[i].arret && p->v[i].index == index && !strcmp(p->v[i].pipeline, pipeline);
    pthread_mutex_unlock(v);
    return r;
}

void st_place_lire(const st_place *p, st_place_etat *e)
{
    *e = (st_place_etat){0};
    if (!p) return;
    pthread_mutex_t *v = (pthread_mutex_t *)&p->verrou;
    pthread_mutex_lock(v);
    *e = p->etat;
    pthread_mutex_unlock(v);
}

const char *st_place_niveau_nom(st_place_niveau n)
{
    static const char *const N[] = {"bien", "proche", "efface", "rempli", "pause"};
    return (unsigned)n < sizeof N / sizeof N[0] ? N[n] : N[0];
}

char *st_place_alerte(const st_place_etat *e, bool *grave)
{
    *grave = false;
    ge_ds d = {0};
    if (!e->connu || e->niveau == ST_PLACE_BIEN) return nullptr;
    if (e->niveau == ST_PLACE_EN_PAUSE) {
        *grave = true;
        ge_ds_cat(&d, "enregistrements en pause : le disque est presque plein ; la diffusion continue. Libérez de la place");
        if (e->choix == ST_PLACE_PAUSER)
            ge_ds_cat(&d, " ou changez le choix dans Système › Disques et données : aucun jour n'est effacé pour faire de la place");
    } else if (e->choix == ST_PLACE_PAUSER) {
        ge_ds_cat(&d, "disque des enregistrements bientôt plein : ils se mettront en pause, aucun jour n'est effacé pour faire "
                      "de la place. Libérez de la place");
    } else if (e->niveau == ST_PLACE_REMPLI) {
        st_ds_printf(&d, "disque des enregistrements rempli à %.0f %%, surtout par d'autres fichiers ou par des enregistrements "
                     "arrêtés : effacer les anciens jours ne suffirait pas à repasser sous %u %%, ils sont gardés. Libérez de "
                     "la place",
                     e->pct, (unsigned)e->seuil);
    } else if (e->niveau == ST_PLACE_EFFACE) {
        st_ds_printf(&d, "disque des enregistrements rempli à %u %% : les jours les plus anciens sont effacés",
                     (unsigned)e->seuil);
    } else {
        st_ds_printf(&d, "disque des enregistrements bientôt rempli : à %u %%, les jours les plus anciens seront effacés",
                     (unsigned)e->seuil);
    }
    return st_ds_take(&d);
}
