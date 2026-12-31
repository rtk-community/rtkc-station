/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Place gardée libre pour les enregistrements : voir st_place.h. */
#define _GNU_SOURCE
#include "station/st_place.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mntent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "station/st_files.h"
#include "station/st_json.h"
#include "station/st_rinex.h"
#include "st_util.h"

/* Jours effacés dont la place ne revient pas : attendue depuis `date`, puis un seul jour d'essai, puis plus rien. */
typedef struct {
    bool attente, essai, nul;
    uint64_t avant, attendu;
    int64_t date; /* horloge monotone */
} gain;

typedef struct {
    char *pipeline, *dir, *marker;
    size_t index;
    bool envoi; /* sortie RINEX envoyée vers un dépôt : fichiers jamais envoyés nommés à l'effacement */
    st_rinex_settings r;
    bool pause, arret, disque_absent;
    bool identifie, lien;    /* dossier trouvé (numéros dev et ino) ; c'est un lien, ou il ne s'ouvre pas */
    uint64_t dev, ino;
    uint64_t disque; /* mesuré au dernier passage : pour les autres fils, qui ne lisent jamais `m` ni `lu` */
    bool mesure;
    uint64_t libre; /* dernière mesure publiée sous le verrou */
    bool note, note_systeme, note_acceptee; /* disque noté pour ce dossier (ST_PLACE_DISQUES) ; celui du système, accepté */
    bool vu_une_fois, illisible; /* mesuré, ou essayé ; disque illisible : l'écriture dira elle-même pourquoi */
    uint64_t engage; /* st_place_engager */
    uint32_t garder;    /* keep_days */
    bool debit_connu;   /* par_jour mesuré */
    uint64_t par_jour, octets;
    uint32_t *jours;    /* âge (jours) et taille de chaque jour déjà là, au dernier relevé */
    uint64_t *tailles;
    size_t n_jours;
    uint64_t marge;  /* octets que les enregistrements peuvent encore prendre avant le passage suivant */
    /* passage en cours */
    bool lu, traite;
    st_place_mesure m;
    /* disque : gardé d'un passage à l'autre, recopié entre dossiers du même disque */
    bool proche;
    int64_t averti; /* durée de SON avertissement (ms de marche), ST_PLACE_DELAI_MS au plus ; -1 : pas encore lue */
    bool suspendu;  /* arrêté par quelqu'un au dernier passage : à la reprise, 24 heures nouvelles */
    int64_t neuf;   /* celle de ce passage */
    int64_t vu;     /* dernier passage (horloge monotone) */
    int64_t marque; /* dernière écriture de la marque (horloge monotone) */
    bool absent;    /* illisible au dernier passage : à son retour, l'avertissement repart */
    gain g;
    char occupes[2][9]; /* st_place_occupe */
    bool occupe;
} dossier;

struct st_place {
    st_place_opts o;
    sj *notes;  /* ST_PLACE_DISQUES */
    bool notes_neuves, accepte;
    int64_t releve;  /* dernier relevé des débits (horloge monotone) ; INT64_MIN : jamais */
    bool peu, tres_peu; /* moins de sept jours, moins de deux jours restants : déjà dit */
    char *base; /* dossier d'état de la Station */
    dossier *v;
    size_t n;
    pthread_mutex_t verrou; /* `pause` de chaque dossier et `etat` */
    st_place_etat etat;
    st_place_reglage avant; /* du passage précédent ; seuil 0 : aucun */
    int64_t avant_now, avant_mono;
    bool avant_sure;
    st_place_reglage voulu; /* st_place_vouloir ; seuil 0 : jamais dit */
};

#define HEURE_MS 3600000LL

typedef struct {
    size_t i; /* dossier */
    char day[9];
    const struct st_place *p; /* noms de station admis : ceux des sorties de ce dossier */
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
    char ou[4096];
    size_t l = strlen(dir);
    if (l >= sizeof ou) return false;
    memcpy(ou, dir, l + 1);
    /* Dossier pas encore créé : le disque où il le sera. */
    bool manquant = false;
    while (stat(ou, &st) != 0) {
        if (errno != ENOENT && errno != EACCES) return false; /* EACCES : point de montage vide et fermé au service */
        manquant = true;
        char *s = strrchr(ou, '/');
        if (!s) return false;
        s[s == ou] = 0;
        if (s == ou && !strcmp(ou, "/") && stat(ou, &st) != 0) return false;
    }
    if (statvfs(ou, &v) != 0) return false;
    double used = (double)v.f_blocks - (double)v.f_bfree, all = used + (double)v.f_bavail;
    if (!(all > 0.0)) return false;
    /* Un numéro propre au système de fichiers, pas au branchement ; à défaut, sa taille. */
    uint64_t id = v.f_fsid ? (uint64_t)v.f_fsid : (uint64_t)v.f_blocks * (uint64_t)v.f_frsize;
    *m = (st_place_mesure){(uint64_t)st.st_dev, used / all * 100.0, (uint64_t)v.f_bavail * (uint64_t)v.f_frsize,
                           (uint64_t)all * (uint64_t)v.f_frsize, id, (uint64_t)v.f_files,
                           (uint64_t)v.f_favail, manquant, false};
    return true;
}

uint64_t st_place_reserve(uint64_t taille, bool systeme)
{
    const uint64_t part = taille / 20;
    if (!systeme) return part < ST_PLACE_RESERVE_AUTRE ? part : ST_PLACE_RESERVE_AUTRE;
    const uint64_t r = part < ST_PLACE_RESERVE_MIN ? ST_PLACE_RESERVE_MIN : part > ST_PLACE_RESERVE_MAX ? ST_PLACE_RESERVE_MAX : part;
    return r < taille / 5 ? r : taille / 5;
}

uint64_t st_place_reprise(uint64_t reserve) { return reserve + reserve / 4; }
uint64_t st_place_effacement(uint64_t reserve) { return reserve + reserve / 2; }

static uint64_t reserve_de(const st_place *p, const st_place_mesure *m)
{
    return p->o.reserve ? p->o.reserve : st_place_reserve(m->taille, m->systeme);
}

/* ---- Disque de chaque dossier ---------------------------------------------------------------- */
/* Dossiers et leur disque : {"<dossier>": {"disque": "<identité>", "systeme": booléen}, …}. */
static void notes_lire(st_place *p)
{
    ge_ds f = {0}, t = {0};
    st_ds_printf(&f, "%s/" ST_PLACE_DISQUES, p->base);
    if (!f.oom && st_cf_read_secret(f.s, 65536, &t) == 0) p->notes = sj_parse(t.s ? t.s : "", t.len);
    ge_ds_free(&f);
    ge_ds_free(&t);
    if (!p->notes || p->notes->kind != SJ_OBJ || sj_len(p->notes) > 256) {
        sj_free(p->notes);
        p->notes = sj_obj();
    }
    for (size_t i = 0; i < p->n; i++) {
        const sj *o = sj_get(p->notes, p->v[i].dir);
        bool sys = false, acc = false;
        const bool lue = o && sj_as_bool(sj_get(o, "systeme"), &sys);
        if (!sj_as_bool(sj_get(o, "accepte"), &acc)) acc = false;
        pthread_mutex_lock(&p->verrou);
        p->v[i].note = lue;
        p->v[i].note_systeme = sys;
        p->v[i].note_acceptee = sys && acc;
        pthread_mutex_unlock(&p->verrou);
    }
}

static void notes_ecrire(st_place *p)
{
    ge_ds f = {0}, t = {0};
    st_ds_printf(&f, "%s/" ST_PLACE_DISQUES, p->base);
    sj_write(&t, p->notes);
    ge_ds_ch(&t, '\n');
    /* Pas écrit (disque plein) : nouvel essai au passage suivant. */
    if (!f.oom && !t.oom && st_cf_publish(f.s, t.s, t.len, true) == 0) p->notes_neuves = false;
    ge_ds_free(&f);
    ge_ds_free(&t);
}

static void noter(st_place *p, dossier *d, bool accepte)
{
    char id[24];
    const char *deja = "";
    size_t n = 0;
    snprintf(id, sizeof id, "%llx", (unsigned long long)d->m.identite);
    const sj *o = sj_get(p->notes, d->dir);
    /* Le disque revenu, l'acceptation s'oublie. */
    const bool acceptee = d->m.systeme && (accepte || d->note_acceptee);
    if (d->note && d->note_systeme == d->m.systeme && d->note_acceptee == acceptee && sj_as_str(sj_get(o, "disque"), &deja, &n) && n == strlen(id) && !memcmp(deja, id, n))
        return;
    sj *x = sj_obj();
    if (x && sj_set(x, "disque", sj_str(id)) && sj_set(x, "systeme", sj_bool(d->m.systeme)) &&
        (!acceptee || sj_set(x, "accepte", sj_bool(true)))) {
        if (sj_set(p->notes, d->dir, x)) p->notes_neuves = true;
    } else {
        sj_free(x);
    }
    pthread_mutex_lock(&p->verrou);
    d->note = true;
    d->note_systeme = d->m.systeme;
    d->note_acceptee = acceptee;
    pthread_mutex_unlock(&p->verrou);
}

/* ---- Montages --------------------------------------------------------------------------------- */
static FILE *table(const char *essai, const char *vraie) { return setmntent(essai ? essai : vraie, "r"); }

/* `dir` est-il ce point de montage, ou dessous ? *n : longueur du point. */
static bool dessous(const char *dir, const struct mntent *e, size_t *n)
{
    *n = strlen(e->mnt_dir);
    while (*n > 1 && e->mnt_dir[*n - 1] == '/') --*n;
    return e->mnt_dir[0] == '/' && !strncmp(dir, e->mnt_dir, *n) && (*n == 1 || dir[*n] == '/' || !dir[*n]);
}

/* Chemin sans lien de `dir`, même pas encore créé ; possédé. */
static char *chemin_reel(const char *dir)
{
    char *debut = st_strdup(dir);
    for (size_t n = debut ? strlen(debut) : 0; n; n--) {
        if (dir[n] && dir[n] != '/') continue;
        debut[n] = 0;
        char *r = realpath(debut, nullptr);
        if (!r) continue;
        ge_ds d = {0};
        ge_ds_cat(&d, r);
        ge_ds_cat(&d, dir + n);
        free(r);
        free(debut);
        return st_ds_take(&d);
    }
    free(debut);
    return st_strdup(dir);
}

/* Périphérique (« /dev/… ») qui porte `dir` ; faux : aucun, ou pas un vrai périphérique. */
static bool peripherique(const st_place *p, const char *dir, char nom[256])
{
    char *reel = chemin_reel(dir), b[8192];
    FILE *f = reel ? table(p->o.montages, "/proc/self/mounts") : nullptr;
    struct mntent e;
    size_t n, mieux = 0;
    nom[0] = 0;
    while (f && getmntent_r(f, &e, b, sizeof b)) {
        if (!dessous(reel, &e, &n) || n < mieux) continue;
        mieux = n;
        snprintf(nom, 256, "%s", !strncmp(e.mnt_fsname, "/dev/", 5) ? e.mnt_fsname : "");
    }
    if (f) endmntent(f);
    free(reel);
    return nom[0] != 0;
}

static bool est_monte(const st_place *p, const char *point)
{
    char *reel = chemin_reel(point), b[8192];
    FILE *f = reel ? table(p->o.montages, "/proc/self/mounts") : nullptr;
    struct mntent e;
    size_t n;
    bool oui = !f; /* pas de quoi juger */
    while (!oui && getmntent_r(f, &e, b, sizeof b)) oui = dessous(reel, &e, &n) && !reel[n];
    if (f) endmntent(f);
    free(reel);
    return oui;
}

/* Un montage prévu dans fstab pour `dir` manque-t-il ? Montage lié : aussi quand sa source est sous un montage qui manque ;
 * il réussit alors, mais mène à un dossier du disque du système. */
static bool montage_manque(const st_place *p, const char *dir, int niveau)
{
    char *reel = chemin_reel(dir), b[8192];
    FILE *f = reel ? table(p->o.fstab, "/etc/fstab") : nullptr;
    struct mntent e;
    size_t n;
    bool oui = false;
    while (f && !oui && getmntent_r(f, &e, b, sizeof b)) {
        if (!(dessous(dir, &e, &n) || dessous(reel, &e, &n)) || n < 2) continue;
        oui = !est_monte(p, e.mnt_dir) || (niveau < 4 && (hasmntopt(&e, "bind") || hasmntopt(&e, "rbind")) &&
                                          montage_manque(p, e.mnt_fsname, niveau + 1));
    }
    if (f) endmntent(f);
    free(reel);
    return oui;
}

/* Le disque de ce dossier manque-t-il ? Rien n'est jamais écrit à sa place sur celui du système. */
typedef struct {
    bool lue, systeme, acceptee;
} note_disque;

static bool disque_absent(const st_place *p, const char *dir, note_disque n, const st_place_mesure *m)
{
    if (!m->systeme || n.acceptee) return false;
    /* Noté sur le disque du système, ou jamais noté : un montage a pu être prévu depuis. */
    return (n.lue && !n.systeme) || montage_manque(p, dir, 0);
}

static bool mesurer(const st_place *p, const char *dir, st_place_mesure *m);

bool st_place_laisse(const char *base, const char *dir, uint64_t octets)
{
    char *b = st_strdup(base);
    const st_place p = {.base = b};
    st_place_mesure m;
    /* Pas mesurable : l'écriture dira elle-même pourquoi elle échoue. */
    const bool ok = !b || !mesurer(&p, dir, &m) || (m.libre >= octets && m.libre - octets >= st_place_reserve(m.taille, m.systeme));
    free(b);
    return ok;
}

void st_place_accepter(st_place *p)
{
    pthread_mutex_lock(&p->verrou);
    p->accepte = true;
    pthread_mutex_unlock(&p->verrou);
}

/* Un disque peut manquer de fichiers avant de manquer de place. */
static bool manque_fichiers(const st_place_mesure *m, bool pause)
{
    uint64_t r = m->fichiers / 100 < ST_PLACE_RESERVE_FICHIERS ? m->fichiers / 100 : ST_PLACE_RESERVE_FICHIERS;
    return m->fichiers && m->fichiers_libres < (pause ? st_place_reprise(r) : r);
}

static bool mesurer(const st_place *p, const char *dir, st_place_mesure *m)
{
    if (p->o.mesurer) return p->o.mesurer(p->o.arg, dir, m);
    struct stat st;
    if (!mesurer_statvfs(nullptr, dir, m)) return false;
    const char *const A[] = {p->base, "/"};
    for (size_t k = 0; k < 2 && !m->systeme; k++) {
        if (stat(A[k], &st) != 0) continue;
        m->systeme = (uint64_t)st.st_dev == m->disque;
        /* Sous-volume du même disque : autre numéro, même périphérique. Il ne compte pas à part. */
        char ici[256], autre[256];
        if (!m->systeme && peripherique(p, dir, ici) && peripherique(p, A[k], autre) && !strcmp(ici, autre)) {
            m->systeme = true;
            m->disque = (uint64_t)st.st_dev;
        }
    }
    return true;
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
    p->releve = INT64_MIN;
    p->base = st_strdup(base);
    if (!p->base) goto fail;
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
                                .garder = s->keep_days,
                                .envoi = s->kind == ST_OUT_RINEX && s->push && s->push[0],
                                .r = {.period = s->period, .interval_s = s->interval_s, .gzip = s->gzip,
                                      .hatanaka = s->hatanaka}};
            const dossier *x = &v[p->n++];
            if (!x->pipeline || !x->dir || !x->marker) goto fail;
        }
    }
    notes_lire(p); /* avant toute écriture : un disque absent se reconnaît dès le premier contrôle */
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
        free(p->v[i].jours);
        free(p->v[i].tailles);
    }
    free(p->v);
    free(p->base);
    sj_free(p->notes);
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
        if (v[i].partiel) continue;
        while (k < i && (v[k].partiel || strcmp(v[k].day, v[i].day) != 0)) k++;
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
    pthread_mutex_lock(&p->verrou);
    for (size_t i = 0; i < p->n; i++) {
        dossier *d = &p->v[i];
        if (d->index != index || strcmp(d->pipeline, pipeline)) continue;
        memcpy(d->occupes, jours, sizeof d->occupes);
        d->occupe = tout;
    }
    pthread_mutex_unlock(&p->verrou);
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

/* Deux sorties peuvent écrire dans le même dossier, sous un seul nom ou deux : il compte une fois. */
static bool meme_dossier(const st_place *p, size_t a, size_t b)
{
    const dossier *x = &p->v[a], *y = &p->v[b];
    return a == b || (x->identifie && y->identifie && x->dev == y->dev && x->ino == y->ino);
}

/* Première sortie mesurée de ce dossier : c'est elle qui le lit. */
static bool premiere(const st_place *p, size_t i)
{
    for (size_t k = 0; k < i; k++)
        if (p->v[k].lu && meme_dossier(p, i, k)) return false;
    return true;
}

/* Rien ne s'efface dans un dossier dont une sortie est arrêtée, relit tout, ou y passe par un lien. */
static bool intouchable(st_place *p, size_t i)
{
    bool r = false;
    pthread_mutex_lock(&p->verrou);
    for (size_t k = 0; k < p->n && !r; k++) r = meme_dossier(p, i, k) && (p->v[k].arret || p->v[k].occupe || p->v[k].lien);
    pthread_mutex_unlock(&p->verrou);
    return r;
}

/* Ses jours ne sont pas annoncés tant qu'une sortie de ce dossier est arrêtée, ou y passe par un lien. */
static bool jamais_annonces(st_place *p, size_t i)
{
    for (size_t k = 0; k < p->n; k++)
        if (meme_dossier(p, i, k) && (arrete(p, k) || p->v[k].lien)) return true;
    return false;
}

static void identifier(dossier *d)
{
    struct stat st, ouvert;
    d->identifie = stat(d->dir, &st) == 0;
    d->lien = false;
    if (!d->identifie) return;
    d->dev = (uint64_t)st.st_dev;
    d->ino = (uint64_t)st.st_ino;
    int fd = st_ad_open(d->dir);
    d->lien = fd < 0 || fstat(fd, &ouvert) != 0 || ouvert.st_dev != st.st_dev || ouvert.st_ino != st.st_ino;
    if (fd >= 0) close(fd);
}

/* Fichiers d'un jour, au plus (comme la durée de conservation). */
#define JOUR_FICHIERS 4096

static bool nom_a_nous(void *arg, const char *nom)
{
    const candidat *c = arg;
    for (size_t k = 0; k < c->p->n; k++)
        if (meme_dossier(c->p, c->i, k) && st_rinex_day_file_ours(nom, c->day, c->p->v[k].marker)) return true;
    return false;
}

/* `fd`, ouvert sous `parent`, est-il un montage à lui, même du même disque ? Vrai aussi quand rien ne permet de le dire. */
#ifndef STATX_ATTR_MOUNT_ROOT
#define STATX_ATTR_MOUNT_ROOT 0x2000
#endif
static long montage_de(int fd)
{
    char p[64], l[128];
    snprintf(p, sizeof p, "/proc/self/fdinfo/%d", fd);
    FILE *f = fopen(p, "re");
    long id = -1;
    while (f && id < 0 && fgets(l, sizeof l, f)) (void)sscanf(l, "mnt_id: %ld", &id);
    if (f) fclose(f);
    return id;
}
static bool est_montage(int parent, int fd)
{
    struct statx x;
    if (statx(fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS, &x) == 0 && (x.stx_attributes_mask & STATX_ATTR_MOUNT_ROOT))
        return x.stx_attributes & STATX_ATTR_MOUNT_ROOT;
    /* Noyau plus ancien : même montage que le dossier au-dessus ? */
    const long a = montage_de(parent), b = montage_de(fd);
    return a < 0 || b < 0 || a != b;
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
    if (!r || fstat(parent, &dehors) != 0 || fstat(fd, &dedans) != 0 || dedans.st_dev != dehors.st_dev ||
        est_montage(parent, fd)) {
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

/* Avertissement gardé d'un démarrage à l'autre, dans chaque dossier d'enregistrement : une ligne qui dit pour quel
 * choix, quel seuil et quel disque il a été donné (`tete`), puis un point par heure. Un point de plus s'écrit même sur
 * un disque plein. Sa date est celle du dernier passage. Tout écart, et il ne vaut plus rien. */
#define MARQUE_TETE 128
#define MARQUE_ECART_MS HEURE_MS /* écart d'heure toléré */

static void marque_tete(char t[MARQUE_TETE], const st_place *p, const dossier *d, const struct stat *dir)
{
    snprintf(t, MARQUE_TETE, "2 %s %u %llu %llx %llx\n", st_place_choix_nom(p->avant.choix), (unsigned)p->avant.seuil,
             (unsigned long long)p->avant.choisi, (unsigned long long)d->m.identite, (unsigned long long)dir->st_ino);
}

/* Heures notées dans la marque ouverte `f` ; -1 : illisible, ou pour un autre choix, un autre seuil, un autre disque. */
static int marque_heures(int f, const char *tete)
{
    char b[MARQUE_TETE + 64];
    struct stat st;
    if (fstat(f, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1) return -1;
    ssize_t n = pread(f, b, sizeof b, 0);
    size_t t = strlen(tete);
    if (n < (ssize_t)t || n == (ssize_t)sizeof b || memcmp(b, tete, t)) return -1;
    for (size_t k = t; k < (size_t)n; k++)
        if (b[k] != '.') return -1;
    return (int)((size_t)n - t);
}

static int64_t marque_lire(const st_place *p, const dossier *d, int64_t now_ms)
{
    int fd = st_ad_open(d->dir), f = fd < 0 ? -1 : openat(fd, ST_PLACE_MARQUE, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat dir, st;
    char tete[MARQUE_TETE];
    int64_t h = 0;
    if (f >= 0 && fstat(fd, &dir) == 0 && fstat(f, &st) == 0) {
        marque_tete(tete, p, d, &dir);
        h = marque_heures(f, tete);
        /* Station arrêtée plus d'un jour, disque resté débranché ou heure changée. */
        int64_t age = now_ms - (int64_t)st.st_mtim.tv_sec * 1000;
        if (h < 0 || age < -MARQUE_ECART_MS || age > ST_PLACE_DELAI_MS) h = 0;
    }
    if (f >= 0) close(f);
    if (fd >= 0) close(fd);
    return h * HEURE_MS < ST_PLACE_DELAI_MS ? h * HEURE_MS : ST_PLACE_DELAI_MS;
}

static void marque_effacer(const dossier *d)
{
    int fd = st_ad_open(d->dir);
    if (fd < 0) return;
    (void)unlinkat(fd, ST_PLACE_MARQUE, 0);
    close(fd);
}

static void marque_ecrire(const st_place *p, const dossier *d, int64_t averti, int64_t now_ms)
{
    if (averti < HEURE_MS) {
        marque_effacer(d);
        return;
    }
    int fd = st_ad_open(d->dir);
    struct stat dir;
    if (fd < 0 || fstat(fd, &dir) != 0) {
        if (fd >= 0) close(fd);
        return;
    }
    char tete[MARQUE_TETE];
    marque_tete(tete, p, d, &dir);
    for (int essai = 0; essai < 2; essai++) {
        int f = openat(fd, ST_PLACE_MARQUE, O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0644);
        struct stat st;
        bool ok = f >= 0;
        if (ok && fstat(f, &st) == 0 && st.st_size == 0) ok = write(f, tete, strlen(tete)) == (ssize_t)strlen(tete);
        int64_t h = ok ? marque_heures(f, tete) : -1;
        ok = h >= 0;
        for (; ok && h < averti / HEURE_MS; h++) ok = write(f, ".", 1) == 1;
        const struct timespec t[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_sec = (time_t)(now_ms / 1000)}};
        ok = ok && futimens(f, t) == 0;
        if (f >= 0) close(f);
        if (ok || h >= 0) break;
        /* Marque d'un autre choix ou abîmée : refaite, une fois. */
        if (unlinkat(fd, ST_PLACE_MARQUE, 0) != 0) break;
    }
    close(fd);
}

/* Fichiers de ce jour jamais envoyés au dépôt, ajoutés à `noms` ; leur nombre. */
static size_t jamais_envoyes(const st_place *p, size_t i, int fd, const char *day, ge_ds *noms)
{
    size_t n = 0;
    for (size_t k = 0; k < p->n && !n; k++) {
        const dossier *d = &p->v[k];
        if (!d->envoi || !meme_dossier(p, i, k)) continue;
        st_rinex_settings r = d->r;
        r.dir = d->dir;
        r.marker = d->marker;
        n = st_rinex_day_unsent(&r, fd, day, noms);
    }
    return n;
}

/* Une sortie travaille-t-elle sur ce jour ? */
static bool jour_occupe(st_place *p, size_t i, const char *day)
{
    bool r = false;
    pthread_mutex_lock(&p->verrou);
    for (size_t k = 0; k < p->n && !r; k++)
        r = meme_dossier(p, i, k) && (!strcmp(day, p->v[k].occupes[0]) || !strcmp(day, p->v[k].occupes[1]));
    pthread_mutex_unlock(&p->verrou);
    return r;
}

/* Jours du dossier `i` strictement avant `limite`, ajoutés à la liste ; *etrangers : ceux laissés pour un fichier qui
 * n'est pas de la Station. */
static bool lister(st_place *p, size_t i, const char *limite, bool heure_sure, candidat **v, size_t *n,
                   uint64_t *etrangers)
{
    if (!premiere(p, i) || intouchable(p, i)) return true;
    int fd = st_ad_open(p->v[i].dir);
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
        if (strcmp(e->d_name, limite) >= 0 || jour_occupe(p, i, e->d_name)) continue;
        candidat x = {.i = i, .p = p};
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
        x.attente = jamais_envoyes(p, i, fd, e->d_name, &noms) != 0;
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

static bool memes(const st_place_reglage *a, const st_place_reglage *b)
{
    return a->choix == b->choix && a->seuil == b->seuil && a->tour == b->tour && a->choisi == b->choisi;
}

static uint32_t seuil_borne(uint32_t s) { return s < ST_PLACE_SEUIL_MIN || s > ST_PLACE_SEUIL_MAX ? ST_PLACE_SEUIL_DEFAUT : s; }

void st_place_vouloir(st_place *p, const st_place_reglage *r)
{
    pthread_mutex_lock(&p->verrou);
    p->voulu = *r;
    p->voulu.seuil = seuil_borne(r->seuil);
    pthread_mutex_unlock(&p->verrou);
}

/* Le passage en cours a-t-il encore les réglages en vigueur ? */
static bool toujours_voulu(st_place *p)
{
    pthread_mutex_lock(&p->verrou);
    bool r = !p->voulu.seuil || memes(&p->voulu, &p->avant);
    pthread_mutex_unlock(&p->verrou);
    return r;
}

/* Un jour effacé, ajouté au compte rendu ; faux si rien n'a été libéré. Interrompu en route : le jour est noté « en partie »,
 * avec ce qui est vraiment parti (c->octets). */
static bool effacer(st_place *p, candidat *c, st_place_jour **out, size_t *n)
{
    /* La sortie a pu commencer à le reprendre ou à l'envoyer depuis la liste. */
    if (intouchable(p, c->i) || jour_occupe(p, c->i, c->day) || !toujours_voulu(p)) return false;
    const dossier *d = &p->v[c->i];
    int fd = st_ad_open(d->dir);
    struct stat ici;
    if (fd < 0 || fstat(fd, &ici) != 0 || (uint64_t)ici.st_dev != d->dev || (uint64_t)ici.st_ino != d->ino) {
        if (fd >= 0) close(fd);
        return false; /* autre dossier depuis la liste */
    }
    ge_ds noms = {0};
    size_t a = jamais_envoyes(p, c->i, fd, c->day, &noms);
    /* Relu juste avant : son contenu a pu changer depuis la liste. */
    st_ad_partis partis = {0};
    bool entier = false, ok = jour_lire(fd, c) == JOUR_A_NOUS;
    if (ok) {
        entier = st_ad_remove_flat_day_if(fd, c->day, JOUR_FICHIERS, nom_a_nous, c, &partis) == 0;
        if (!entier) c->octets = partis.octets;
        ok = entier || partis.fichiers;
    }
    close(fd);
    st_place_jour *v = ok ? realloc(*out, (*n + 1) * sizeof *v) : nullptr;
    if (v) {
        *out = v;
        v[*n] = (st_place_jour){.pipeline = st_strdup(d->pipeline), .index = d->index, .octets = c->octets, .partiel = !entier,
                                .attente = a && noms.s ? st_strdup(noms.s) : nullptr};
        memcpy(v[(*n)++].day, c->day, 9);
    }
    ge_ds_free(&noms);
    return ok;
}

/* ---- Débit et jours restants ----------------------------------------------------------------- */
/* Jour UTC (depuis 1970) d'un nom « AAAAMMJJ » valide. */
static int64_t jour_de(const char *day)
{
    struct tm tm = {.tm_year = (day[0] - '0') * 1000 + (day[1] - '0') * 100 + (day[2] - '0') * 10 + day[3] - '0' - 1900,
                    .tm_mon = (day[4] - '0') * 10 + day[5] - '0' - 1,
                    .tm_mday = (day[6] - '0') * 10 + day[7] - '0'};
    return (int64_t)timegm(&tm) / 86400;
}

static uint64_t jour_taille(int parent, const char *day)
{
    int fd = st_ad_child(parent, day);
    DIR *r = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!r) {
        if (fd >= 0) close(fd);
        return 0;
    }
    uint64_t t = 0;
    for (const struct dirent *e; (e = readdir(r));) {
        struct stat st;
        if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode)) t += (uint64_t)st.st_size;
    }
    closedir(r);
    return t;
}

/* Jours de ce dossier, et débit : moyenne des jours complets parmi les sept derniers. Le jour en cours et le tout premier,
 * commencé en route, ne comptent pas. */
static void debit_relever(st_place *p, size_t i, int64_t auj)
{
    dossier *d = &p->v[i];
    uint32_t *j = nullptr;
    uint64_t *v = nullptr, somme = 0, total = 0;
    size_t n = 0, pleins = 0;
    int64_t premier = INT64_MAX;
    int fd = premiere(p, i) ? st_ad_open(d->dir) : -1, l = fd >= 0 ? fcntl(fd, F_DUPFD_CLOEXEC, 0) : -1;
    DIR *r = l >= 0 ? fdopendir(l) : nullptr;
    if (!r && l >= 0) close(l);
    for (const struct dirent *e; r && n < 4096 && (e = readdir(r));) {
        if (!st_ymd8_valid(e->d_name, strlen(e->d_name))) continue;
        int64_t age = auj - jour_de(e->d_name);
        if (age < 0 || age > 40000) continue;
        uint64_t o = jour_taille(fd, e->d_name);
        uint32_t *nj = realloc(j, (n + 1) * sizeof *j);
        if (nj) j = nj;
        uint64_t *nv = realloc(v, (n + 1) * sizeof *v);
        if (nv) v = nv;
        if (!nj || !nv) break;
        if (!o) continue;
        j[n] = (uint32_t)age;
        v[n++] = o;
        total += o;
        if (auj - age < premier) premier = auj - age;
    }
    if (r) closedir(r);
    if (fd >= 0) close(fd);
    for (size_t k = 0; k < n; k++)
        if (j[k] >= 1 && j[k] <= 7 && auj - (int64_t)j[k] != premier) somme += v[k], pleins++;
    free(d->jours);
    free(d->tailles);
    d->jours = j;
    d->tailles = v;
    d->n_jours = n;
    pthread_mutex_lock(&p->verrou);
    d->debit_connu = pleins != 0;
    d->par_jour = pleins ? somme / pleins : 0;
    d->octets = total;
    pthread_mutex_unlock(&p->verrou);
}

/* Jours avant que `libre` octets soient pris, au débit mesuré, en comptant ce que la durée de conservation efface chaque
 * jour. */
static uint32_t jours_restants(const st_place *p, uint64_t disque, uint64_t libre)
{
    double reste = (double)libre;
    for (uint32_t k = 1; k <= ST_PLACE_JOURS_MAX; k++) {
        bool stable = true;
        for (size_t i = 0; i < p->n; i++) {
            const dossier *d = &p->v[i];
            if (!d->lu || d->m.disque != disque) continue;
            reste -= (double)d->par_jour;
            /* La purge du jour k efface le jour qui dépasse la durée ; d'abord ceux déjà là, puis ceux d'ici là. */
            if (k > d->garder) {
                reste += (double)d->par_jour;
            } else {
                stable = false;
                for (size_t a = 0; a < d->n_jours; a++)
                    if (d->jours[a] + k == d->garder + 1) reste += (double)d->tailles[a];
            }
        }
        if (reste < 0) return k - 1;
        if (stable) return ST_PLACE_JOURS_MAX;
    }
    return ST_PLACE_JOURS_MAX;
}

/* Seule la copie faite par le fil des mesures est lue. Aucun accès au disque ici. */
bool st_place_libre(const st_place *p, const char *pipeline, size_t index, uint64_t *libre)
{
    if (!p || !pipeline || !libre) return false;
    bool ok = false;
    pthread_mutex_t *v = (pthread_mutex_t *)&p->verrou;
    pthread_mutex_lock(v);
    for (size_t i = 0; i < p->n; i++) {
        const dossier *d = &p->v[i];
        if (d->index != index || strcmp(d->pipeline, pipeline)) continue;
        ok = d->mesure && !d->arret && !d->disque_absent && !d->illisible;
        if (ok) *libre = d->libre;
        break;
    }
    pthread_mutex_unlock(v);
    return ok;
}

bool st_place_debit(const st_place *p, const char *pipeline, size_t index, uint64_t *par_jour, uint64_t *octets)
{
    bool r = false;
    *par_jour = *octets = 0;
    if (!p) return false;
    pthread_mutex_t *v = (pthread_mutex_t *)&p->verrou;
    pthread_mutex_lock(v);
    for (size_t i = 0; i < p->n; i++) {
        const dossier *d = &p->v[i];
        if (d->index != index || strcmp(d->pipeline, pipeline)) continue;
        r = d->debit_connu;
        *par_jour = d->par_jour;
        *octets = d->octets;
    }
    pthread_mutex_unlock(v);
    return r;
}

/* Place attendue après un effacement : une heure, puis un seul jour d'essai (disque à instantanés, fichier encore ouvert,
 * disque réseau). */
#define GAIN_ATTENTE_MS HEURE_MS

/* Ce qu'effacer doit atteindre : disque rempli à moins de `pct` et au moins `libre` octets. */
typedef struct {
    double pct;
    uint64_t libre;
} but;

static bool atteint(const st_place_mesure *m, uint64_t rendu, const but *b)
{
    return m->pct - (m->taille ? (double)rendu * 100.0 / (double)m->taille : 0.0) < b->pct && m->libre + rendu >= b->libre;
}

/* Jours à effacer pour passer de `m` à `cible`, ajoutés à l'état (effacés ou non, selon le choix). Liste
 * triée par cmp_candidat : une même date se suit, sauf entre jours envoyés et jamais envoyés. */
static void prevoir(st_place_etat *e, const st_place_mesure *m, const but *cible, const candidat *c, size_t n)
{
    uint64_t rendu = 0;
    for (size_t k = 0; k < n && !atteint(m, rendu, cible); k++) {
        rendu += c[k].octets;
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

/* Ce que ces jours permettent d'atteindre : le seuil réglé, sinon le strict nécessaire ; nullptr : ni l'un ni l'autre. */
static const but *choisir(const st_place_mesure *m, const candidat *c, size_t n, const but *voulu, const but *strict)
{
    uint64_t octets = 0;
    for (size_t k = 0; k < n; k++) octets += c[k].octets;
    if (n && atteint(m, octets, voulu)) return voulu;
    return n && !atteint(m, 0, strict) && atteint(m, octets, strict) ? strict : nullptr;
}

/* Avertissement du dossier `i` ; partagé entre plusieurs sorties, le plus court. */
static int64_t averti_de(const st_place *p, size_t i)
{
    int64_t a = INT64_MAX;
    for (size_t k = 0; k < p->n; k++)
        if (p->v[k].lu && meme_dossier(p, i, k) && p->v[k].neuf < a) a = p->v[k].neuf;
    return a == INT64_MAX ? 0 : a;
}

/* Rien à effacer pour l'instant, mais un dossier attend ses 24 heures : le prochain jour à partir est annoncé dès maintenant. */
static void prochain(st_place *p, size_t i, const st_place_mesure *m, const char *limite, bool heure_sure, st_place_etat *e)
{
    bool prets = false, attend = false;
    for (size_t k = i; k < p->n; k++) {
        if (!p->v[k].lu || p->v[k].m.disque != m->disque || intouchable(p, k)) continue;
        if (averti_de(p, k) >= ST_PLACE_DELAI_MS) prets = true;
        else attend = true;
    }
    if (!prets || !attend) return;
    candidat *c = nullptr;
    size_t n = 0;
    uint64_t etrangers = 0;
    for (size_t k = i; k < p->n; k++)
        if (p->v[k].lu && p->v[k].m.disque == m->disque && !lister(p, k, limite, heure_sure, &c, &n, &etrangers)) break;
    if (n) qsort(c, n, sizeof *c, cmp_candidat);
    if (n) prevoir(e, m, &(but){1000.0, m->libre + 1}, c, n);
    free(c);
}

st_place_jour *st_place_passe(st_place *p, int64_t now_ms, int64_t mono_ms, const st_place_reglage *r,
                              bool heure_sure, size_t *n)
{
    *n = 0;
    st_place_jour *out = nullptr;
    const bool effacer_oui = r->choix == ST_PLACE_EFFACER;
    const uint32_t seuil = seuil_borne(r->seuil);
    /* La veille à 0 h UTC : ce jour et les suivants ne sont pas des candidats. */
    char limite[9] = "";
    time_t veille = (time_t)(now_ms / 1000 - 86400);
    struct tm tm;
    if (!gmtime_r(&veille, &tm) || strftime(limite, sizeof limite, "%Y%m%d", &tm) != 8) limite[0] = 0;
    st_place_etat e = {.seuil = seuil, .choix = effacer_oui ? ST_PLACE_EFFACER : ST_PLACE_PAUSER};
    /* Choix ou seuil changé : ce qui était annoncé change, l'avertissement repart du début. De même si l'heure, qui
     * était sûre, a sauté : elle dit quels jours sont anciens. */
    const st_place_reglage neuf = {.choix = e.choix, .seuil = seuil, .tour = r->tour, .choisi = r->choisi};
    const int64_t saut = now_ms - p->avant_now;
    const bool saute = p->avant_sure && (saut < -MARQUE_ECART_MS || saut - (mono_ms - p->avant_mono) > MARQUE_ECART_MS);
    const bool nouveau = p->avant.seuil && !memes(&neuf, &p->avant), repart = nouveau || (p->avant.seuil && saute);
    pthread_mutex_lock(&p->verrou);
    p->avant = neuf;
    pthread_mutex_unlock(&p->verrou);
    p->avant_now = now_ms;
    p->avant_mono = mono_ms;
    p->avant_sure = heure_sure;
    if (!p->notes) notes_lire(p);
    if (!p->notes) return out; /* mémoire épuisée */
    pthread_mutex_lock(&p->verrou);
    const bool accepte = p->accepte;
    p->accepte = false;
    pthread_mutex_unlock(&p->verrou);
    for (size_t i = 0; i < p->n; i++) {
        dossier *d = &p->v[i];
        const uint64_t identite = d->m.identite;
        const bool connu = d->averti >= 0, revenu = d->absent;
        d->traite = false;
        d->lu = mesurer(p, d->dir, &d->m);
        identifier(d);
        const bool lisible = d->lu, sans = d->lu && disque_absent(p, d->dir, (note_disque){d->note, d->note_systeme, d->note_acceptee}, &d->m);
        const bool manque = sans && !accepte;
        if (d->lu && !manque) noter(p, d, sans);
        if (manque) d->lu = false;
        d->absent = !d->lu || d->m.manquant;
        const bool change = repart || revenu || d->suspendu || (connu && identite != d->m.identite), perdu = change || !effacer_oui;
        pthread_mutex_lock(&p->verrou);
        d->illisible = !lisible;
        d->disque = d->m.disque;
        d->mesure = d->lu && !d->arret;
        if (d->mesure) d->libre = d->m.libre;
        if (d->disque_absent || !lisible) d->pause = false;
        d->disque_absent = manque;
        if (manque) d->pause = true;
        pthread_mutex_unlock(&p->verrou);
        if (arrete(p, i)) {
            /* Hors du compte. Ses jours ne sont plus annoncés : à la reprise, l'avertissement repart du début. */
            if (d->lu && !d->suspendu) marque_effacer(d);
            d->suspendu = true;
            d->averti = -1;
            d->proche = d->lu = false;
            pthread_mutex_lock(&p->verrou);
            d->pause = false;
            pthread_mutex_unlock(&p->verrou);
            continue;
        }
        if (manque && !e.absent[0]) {
            snprintf(e.absent, sizeof e.absent, "%s", d->dir);
            e.niveau = ST_PLACE_ABSENT;
            e.connu = true;
            e.pct = d->m.pct;
            e.libre = d->m.libre;
            e.reserve = reserve_de(p, &d->m);
        }
        e.lien = e.lien || (d->lu && d->lien);
        if (nouveau || (d->lu && change && !saute)) d->g = (gain){0};
        if (!d->lu || (connu && !change)) continue;
        if (perdu) marque_effacer(d);
        d->averti = perdu ? 0 : marque_lire(p, d, now_ms);
        d->suspendu = false;
        d->proche = d->averti > 0;
        d->vu = d->marque = mono_ms;
    }
    /* Débits : une fois par heure, et dès que l'heure devient sûre. */
    const bool relever = heure_sure && (p->releve == INT64_MIN || mono_ms - p->releve >= HEURE_MS || mono_ms < p->releve);
    if (relever) p->releve = mono_ms;
    for (size_t i = 0; relever && i < p->n; i++)
        if (p->v[i].lu && !p->v[i].m.manquant) debit_relever(p, i, now_ms / 86400000);
    bool peu = false, tres_peu = false;
    for (size_t i = 0; i < p->n; i++) {
        dossier *d = &p->v[i];
        if (d->traite || !d->lu) continue;
        st_place_mesure m = d->m;
        bool proche = false, pause = false;
        for (size_t k = i; k < p->n; k++) {
            if (!p->v[k].lu || p->v[k].m.disque != m.disque) continue;
            proche = proche || p->v[k].proche;
            pthread_mutex_lock(&p->verrou);
            pause = pause || p->v[k].pause;
            pthread_mutex_unlock(&p->verrou);
        }
        /* `engage` : place promise aux fichiers RINEX à finir, en plus de la réserve. */
        uint64_t blocs = 0, engage = 0;
        pthread_mutex_lock(&p->verrou);
        for (size_t k = i; k < p->n; k++) {
            if (!p->v[k].lu || p->v[k].m.disque != m.disque) continue;
            blocs += 8192;
            engage += p->v[k].engage;
        }
        pthread_mutex_unlock(&p->verrou);
        const uint64_t reserve = reserve_de(p, &m), reprise = st_place_reprise(reserve) + engage,
                       loin = st_place_effacement(reserve) + engage;
        const double avant = (double)seuil - (double)ST_PLACE_AVANCE;
        /* Jours restants, si chaque enregistrement en marche qui a déjà des fichiers a un jour complet. */
        uint64_t par_jour = 0, deja = 0;
        uint32_t demandes = 0;
        bool connu = true;
        for (size_t k = i; k < p->n; k++) {
            const dossier *x = &p->v[k];
            if (!x->lu || x->m.disque != m.disque) continue;
            connu = connu && (x->debit_connu || !x->n_jours);
            par_jour += x->par_jour;
            deja += x->octets;
            if (x->par_jour && x->garder > demandes) demandes = x->garder;
        }
        connu = connu && par_jour && p->releve != INT64_MIN;
        const uint64_t bas = effacer_oui ? loin : reserve + engage;
        uint64_t avant_bas = m.libre > bas ? m.libre - bas : 0;
        if (effacer_oui) { /* le seuil réglé peut arriver plus tôt */
            const double s = ((double)seuil - m.pct) / 100.0 * (double)m.taille;
            if (s < (double)avant_bas) avant_bas = s > 0 ? (uint64_t)s : 0;
        }
        const uint32_t restants = connu ? jours_restants(p, m.disque, avant_bas) : ST_PLACE_JOURS_MAX;
        const bool court = connu && restants <= (p->peu ? ST_PLACE_JOURS_AVERTIR + 1 : ST_PLACE_JOURS_AVERTIR);
        const bool tres_court = connu && restants <= (p->tres_peu ? ST_PLACE_JOURS_ALERTER + 1 : ST_PLACE_JOURS_ALERTER);
        peu = peu || court;
        tres_peu = tres_peu || tres_court;
        proche = court || m.libre < engage + (proche ? reserve * 2 + reserve / 5 : reserve * 2) ||
                 (effacer_oui && m.pct >= (proche ? avant - 2.0 : avant));
        /* Chaque dossier a son avertissement : un dossier repris, ajouté ou revenu ne profite pas de celui des autres. */
        for (size_t k = i; k < p->n; k++) {
            dossier *x = &p->v[k];
            if (!x->lu || x->m.disque != m.disque) continue;
            const int64_t a = x->averti + (mono_ms > x->vu ? mono_ms - x->vu : 0);
            x->neuf = !proche || !effacer_oui || !x->proche || jamais_annonces(p, k) ? 0 : a > ST_PLACE_DELAI_MS ? ST_PLACE_DELAI_MS : a;
        }
        size_t avant_n = *n;
        gain g = d->g;
        for (size_t k = i + 1; k < p->n && !g.attente && !g.nul; k++)
            if (p->v[k].lu && p->v[k].m.disque == m.disque) g = p->v[k].g;
        if (g.attente && m.libre >= g.avant + g.attendu / 2) g = (gain){0}; /* elle est revenue, plus tard */
        if (g.attente && g.essai && mono_ms - g.date >= GAIN_ATTENTE_MS) g = (gain){.nul = true};
        const but voulu = {(double)seuil, loin}, strict = {1000.0, loin};
        /* nullptr : rien à effacer, ou les anciens jours ne suffiraient pas. `tous` : dossiers pas encore avertis compris. */
        const but *cible = nullptr, *tous = nullptr;
        if (!atteint(&m, 0, &voulu)) {
            candidat *c = nullptr;
            size_t nc = 0;
            for (size_t k = i; k < p->n; k++)
                if (p->v[k].lu && p->v[k].m.disque == m.disque && !lister(p, k, limite, heure_sure, &c, &nc, &e.etrangers))
                    break;
            if (nc) qsort(c, nc, sizeof *c, cmp_candidat);
            tous = choisir(&m, c, nc, &voulu, &strict);
            /* Effaçables : les jours des dossiers avertis depuis 24 heures, et eux seuls. */
            size_t na = 0;
            candidat *prets = nc && effacer_oui ? malloc(nc * sizeof *prets) : nullptr;
            for (size_t k = 0; prets && k < nc; k++)
                if (averti_de(p, c[k].i) >= ST_PLACE_DELAI_MS) prets[na++] = c[k];
            cible = choisir(&m, prets, na, &voulu, &strict);
            if (tous && (!cible || na < nc)) prevoir(&e, &m, tous, c, nc);
            if (cible && !g.nul && (!g.attente || mono_ms - g.date >= GAIN_ATTENTE_MS)) {
                /* Pas plus de jours que prévu d'après leur taille, que la place revienne tout de suite ou non ; sans gain
                 * depuis une heure, un seul. */
                const st_place_mesure debut = m;
                const bool essai = g.attente;
                uint64_t rendu = 0;
                for (size_t k = 0; k < na && !(essai && rendu) && !atteint(&debut, rendu, cible) && !atteint(&m, 0, cible); k++) {
                    if (!effacer(p, &prets[k], &out, n)) continue;
                    rendu += prets[k].octets;
                    if (!mesurer(p, d->dir, &m)) break;
                }
                g = (gain){0};
                if (rendu && m.libre < debut.libre + rendu / 2)
                    g = (gain){.attente = true, .essai = essai, .avant = debut.libre, .attendu = rendu, .date = mono_ms};
            }
            free(prets);
            free(c);
        } else if (effacer_oui && proche) {
            prochain(p, i, &m, limite, heure_sure, &e);
        }
        /* Reprise un peu plus haut que la pause, pour ne pas alterner. */
        pause = m.libre < (pause ? reprise : reserve + engage) || manque_fichiers(&m, pause);
        st_place_niveau niveau = pause ? ST_PLACE_EN_PAUSE : *n > avant_n ? ST_PLACE_EFFACE
                                 : effacer_oui && !atteint(&m, 0, &voulu) && (!tous || cible || g.attente || g.nul) ? ST_PLACE_REMPLI
                                 : proche ? ST_PLACE_PROCHE : ST_PLACE_BIEN;
        if (!e.connu || niveau > e.niveau || (niveau == e.niveau && m.pct > e.pct)) {
            e.niveau = niveau;
            e.pct = m.pct;
            e.libre = m.libre;
            e.reserve = reserve;
            e.engage = engage;
            e.debit_connu = connu;
            e.par_jour = par_jour;
            e.restants = restants;
            e.demandes = demandes;
            const uint64_t place = m.libre + deja > reserve ? m.libre + deja - reserve : 0;
            e.possibles = connu && place / par_jour < ST_PLACE_JOURS_MAX ? (uint32_t)(place / par_jour) : ST_PLACE_JOURS_MAX;
            e.alerter = tres_court;
            e.gain = niveau != ST_PLACE_REMPLI && niveau != ST_PLACE_EN_PAUSE ? ST_PLACE_GAIN_NORMAL : g.nul ? ST_PLACE_GAIN_NUL : g.attente ? ST_PLACE_GAIN_ATTENDU : ST_PLACE_GAIN_NORMAL;
        }
        e.connu = true;
        /* Un fichier prend des blocs entiers : la marge en tient compte. */
        const uint64_t garde = reserve + engage + (blocs < reserve / 50 ? blocs : reserve / 50);
        for (size_t k = i; k < p->n; k++) {
            if (!p->v[k].lu || p->v[k].m.disque != d->m.disque) continue;
            /* Place qui ne revient pas : la marque s'en va. Après un redémarrage, rien ne s'efface avant 24 heures nouvelles. */
            if (g.attente || g.nul) {
                if (!p->v[k].g.attente && !p->v[k].g.nul) marque_effacer(&p->v[k]);
            } else if (p->v[k].neuf / HEURE_MS != p->v[k].averti / HEURE_MS || (!proche && p->v[k].proche) ||
                (p->v[k].neuf >= HEURE_MS && mono_ms - p->v[k].marque >= HEURE_MS)) {
                marque_ecrire(p, &p->v[k], p->v[k].neuf, now_ms);
                p->v[k].marque = mono_ms;
            }
            p->v[k].proche = proche;
            p->v[k].averti = p->v[k].neuf;
            p->v[k].vu = mono_ms;
            p->v[k].traite = true;
            p->v[k].g = g;
            /* Rien d'autre sous le verrou : la diffusion lit la pause, elle n'attend jamais le disque. */
            pthread_mutex_lock(&p->verrou);
            p->v[k].pause = pause;
            p->v[k].libre = m.libre;
            p->v[k].vu_une_fois = true;
            p->v[k].marge = m.libre > garde ? m.libre - garde : 0;
            pthread_mutex_unlock(&p->verrou);
        }
    }
    p->peu = peu;
    p->tres_peu = tres_peu;
    if (p->notes_neuves) notes_ecrire(p);
    pthread_mutex_lock(&p->verrou);
    const bool pause = e.niveau == ST_PLACE_EN_PAUSE || e.niveau == ST_PLACE_ABSENT;
    e.depuis = !pause || !heure_sure ? 0 : p->etat.depuis && !saute ? p->etat.depuis : now_ms;
    e.jours = p->etat.jours + st_place_dates(out, *n);
    memcpy(e.dernier, p->etat.dernier, 9);
    for (size_t k = 0; k < *n; k++)
        if (!out[k].partiel) memcpy(e.dernier, out[k].day, 9);
    p->etat = e;
    pthread_mutex_unlock(&p->verrou);
    return out;
}

bool st_place_prendre(st_place *p, const char *pipeline, size_t index, uint64_t octets)
{
    if (!p) return true;
    bool ok = true;
    pthread_mutex_lock(&p->verrou);
    for (size_t i = 0; i < p->n; i++) {
        dossier *d = &p->v[i];
        if (d->index != index || strcmp(d->pipeline, pipeline)) continue;
        if (d->illisible) break;
        ok = d->vu_une_fois && !d->arret && !d->pause && octets <= d->marge;
        /* Une seule marge par disque ; épuisée avant le passage suivant : pause. */
        for (size_t k = 0; d->mesure && k < p->n; k++) {
            if (!p->v[k].mesure || p->v[k].disque != d->disque) continue;
            if (ok) p->v[k].marge -= octets < p->v[k].marge ? octets : p->v[k].marge;
            else if (d->vu_une_fois && !d->arret && !p->v[k].arret) p->v[k].pause = true;
        }
        break;
    }
    pthread_mutex_unlock(&p->verrou);
    return ok;
}

void st_place_engager(st_place *p, const char *pipeline, size_t index, uint64_t octets)
{
    pthread_mutex_lock(&p->verrou);
    for (size_t i = 0; i < p->n; i++) {
        dossier *d = &p->v[i];
        if (d->index != index || strcmp(d->pipeline, pipeline)) continue;
        d->engage = octets;
    }
    pthread_mutex_unlock(&p->verrou);
}

/* Dossier de cet enregistrement, mesuré maintenant ; nullptr : inconnu ou illisible. *absent : son disque manque. */
static const dossier *mesurer_un(const st_place *p, const char *pipeline, size_t index, st_place_mesure *m, bool *absent)
{
    for (size_t i = 0; p && i < p->n; i++) {
        const dossier *d = &p->v[i];
        if (d->index != index || strcmp(d->pipeline, pipeline)) continue;
        if (!mesurer(p, d->dir, m)) return nullptr;
        pthread_mutex_t *v = (pthread_mutex_t *)&p->verrou;
        pthread_mutex_lock(v);
        const note_disque copie = {d->note, d->note_systeme, d->note_acceptee};
        const bool accepte = p->accepte;
        pthread_mutex_unlock(v);
        *absent = !accepte && disque_absent(p, d->dir, copie, m);
        return d;
    }
    return nullptr;
}

bool st_place_absent(const st_place *p, const char *pipeline, size_t index)
{
    st_place_mesure m;
    bool absent;
    return mesurer_un(p, pipeline, index, &m, &absent) && absent;
}

bool st_place_prevision(st_place *p, const char *pipeline, size_t index, st_place_volume *v)
{
    if (!p) return false;
    st_place_mesure m = {0};
    bool absent = false;
    const dossier *d = pipeline ? mesurer_un(p, pipeline, index, &m, &absent) : nullptr;
    if (pipeline ? !d || absent : !mesurer(p, p->base, &m)) return false;
    if (m.manquant || !m.taille) return false;
    /* Un repli sur le disque parent donnerait une prévision trompeuse si le montage manque. */
    char *reel = chemin_reel(d ? d->dir : p->base);
    FILE *f = reel ? table(p->o.montages, "/proc/self/mounts") : nullptr;
    char b[8192];
    struct mntent e;
    size_t n;
    bool connu = false;
    while (f && !connu && getmntent_r(f, &e, b, sizeof b)) connu = dessous(reel, &e, &n);
    if (f) endmntent(f);
    free(reel);
    if (!connu) return false;
    *v = (st_place_volume){.disque = m.disque, .libre = m.libre, .reserve = reserve_de(p, &m), .systeme = m.systeme};
    if (d) {
        pthread_mutex_lock(&p->verrou);
        v->actif = !d->arret;
        v->depot = d->envoi;
        v->engage = d->engage;
        pthread_mutex_unlock(&p->verrou);
    }
    return true;
}

bool st_place_peut(const st_place *p, const char *pipeline, size_t index, uint64_t octets)
{
    st_place_mesure m;
    bool absent;
    if (!mesurer_un(p, pipeline, index, &m, &absent)) return true; /* illisible : l'écriture dira pourquoi elle échoue */
    const uint64_t reserve = reserve_de(p, &m);
    return !absent && m.libre >= reserve && m.libre - reserve >= octets && !manque_fichiers(&m, false);
}

const char *st_place_motif(const st_place *p, const char *pipeline, size_t index)
{
    if (!p) return nullptr;
    pthread_mutex_t *v = (pthread_mutex_t *)&p->verrou;
    const char *r = nullptr;
    pthread_mutex_lock(v);
    for (size_t i = 0; i < p->n && !r; i++)
        if (p->v[i].pause && !p->v[i].arret && p->v[i].index == index && !strcmp(p->v[i].pipeline, pipeline))
            r = p->v[i].disque_absent ? ST_PLACE_MOTIF_ABSENT : ST_PLACE_MOTIF_PLEIN;
    pthread_mutex_unlock(v);
    return r;
}

bool st_place_pause(const st_place *p, const char *pipeline, size_t index) { return st_place_motif(p, pipeline, index) != nullptr; }

void st_place_lire(const st_place *p, st_place_etat *e)
{
    *e = (st_place_etat){0};
    if (!p) return;
    pthread_mutex_t *v = (pthread_mutex_t *)&p->verrou;
    pthread_mutex_lock(v);
    *e = p->etat;
    pthread_mutex_unlock(v);
}

const char *st_place_gain_nom(st_place_gain g)
{
    return g == ST_PLACE_GAIN_ATTENDU ? "attendu" : g == ST_PLACE_GAIN_NUL ? "nul" : "normal";
}

const char *st_place_niveau_nom(st_place_niveau n)
{
    static const char *const N[] = {"bien", "proche", "efface", "rempli", "pause", "absent"};
    return (unsigned)n < sizeof N / sizeof N[0] ? N[n] : N[0];
}

/* « 1,5 Go », « 750 Mo ». */
static void taille_dire(ge_ds *d, uint64_t o)
{
    const uint64_t mo = (o + 500000) / 1000000, dixiemes = (o + 50000000) / 100000000;
    if (mo < 1000) st_ds_printf(d, "%llu Mo", (unsigned long long)mo);
    else if (dixiemes % 10) st_ds_printf(d, "%llu,%llu Go", (unsigned long long)(dixiemes / 10), (unsigned long long)(dixiemes % 10));
    else st_ds_printf(d, "%llu Go", (unsigned long long)(dixiemes / 10));
}

char *st_place_alerte(const st_place_etat *e, bool *grave)
{
    *grave = false;
    ge_ds d = {0};
    if (!e->connu || e->niveau == ST_PLACE_BIEN) return nullptr;
    if (e->niveau == ST_PLACE_ABSENT) {
        *grave = true;
        st_ds_printf(&d, "enregistrements en pause : le disque de « %s » est absent, et rien n'est écrit à sa place ; la diffusion "
                     "continue. Rebranchez-le, ou choisissez le disque du système dans Système › Disques et données", e->absent);
    } else if (e->niveau == ST_PLACE_EN_PAUSE) {
        *grave = true;
        ge_ds_cat(&d, "enregistrements en pause : le disque est presque plein ; la diffusion continue. Libérez de la place");
        if (e->choix == ST_PLACE_PAUSER)
            ge_ds_cat(&d, " ou changez le choix dans Système › Disques et données : aucun jour n'est effacé pour faire de la place");
    } else if (e->choix == ST_PLACE_PAUSER) {
        ge_ds_cat(&d, "disque des enregistrements bientôt plein : ils se mettront en pause, aucun jour n'est effacé pour faire "
                      "de la place. Libérez de la place");
    } else if (e->niveau == ST_PLACE_REMPLI) {
        if (e->gain != ST_PLACE_GAIN_NORMAL)
            st_ds_printf(&d, "disque des enregistrements rempli à %.0f %%. Libérez de la place", e->pct);
        else if (e->lien)
            st_ds_printf(&d, "disque des enregistrements rempli à %.0f %% : effacer ce qui peut l'être ne suffirait pas à repasser sous "
                         "%u %%. Libérez de la place", e->pct, (unsigned)e->seuil);
        else
            st_ds_printf(&d, "disque des enregistrements rempli à %.0f %%, surtout par d'autres fichiers ou par des enregistrements "
                     "arrêtés : effacer les anciens jours ne suffirait pas à repasser sous %u %%, ils sont gardés. Libérez de "
                     "la place",
                     e->pct, (unsigned)e->seuil);
    } else if (e->niveau == ST_PLACE_EFFACE) {
        ge_ds_cat(&d, "disque des enregistrements presque plein : les jours les plus anciens sont effacés");
    } else {
        st_ds_printf(&d, "disque des enregistrements bientôt plein : les jours les plus anciens seront effacés à %u %%, ou dès qu'il "
                         "restera moins de ", (unsigned)e->seuil);
        taille_dire(&d, st_place_effacement(e->reserve) + e->engage);
        ge_ds_cat(&d, " libres");
    }
    if (e->choix == ST_PLACE_EFFACER && e->lien && e->niveau != ST_PLACE_ABSENT)
        ge_ds_cat(&d, ". Un dossier d'enregistrement est un lien, ou ne s'ouvre pas : rien n'y est effacé");
    if (e->gain == ST_PLACE_GAIN_ATTENDU)
        ge_ds_cat(&d, ". La place des jours effacés n'est pas encore revenue : rien de plus n'est effacé pour l'instant");
    else if (e->gain == ST_PLACE_GAIN_NUL)
        ge_ds_cat(&d, ". Effacer ne rend pas de place sur ce disque : plus aucun jour n'est effacé");
    if (e->debit_connu && e->restants < ST_PLACE_JOURS_MAX && e->niveau == ST_PLACE_PROCHE)
        st_ds_printf(&d, ". Au débit mesuré, il reste %u jour(s) avant cela", (unsigned)e->restants);
    return st_ds_take(&d);
}
