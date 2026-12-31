/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Un enregistrement dans son propre fil (voir st_enreg.h). */
#define _POSIX_C_SOURCE 200809L
#include "st_enreg.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "../../station/src/st_util.h"
#include "gnss_codec/gc_frame.h"
#include "st_fin.h"
#include "station/st_files.h"
#include "station/st_horloge.h"
#include "station/st_ntrip.h"
#include "station/st_route.h"

#define CREDIT ((uint64_t)4 << 20) /* place demandée d'un coup quand le fil mesure lui-même */
#define CREDIT_MS 10000
#define PILE ((size_t)8 << 20) /* celle de la boucle principale ; musl n'en donne que 128 Kio à un fil */

typedef enum { TRAME, ARRET, REPRISE } genre;

typedef struct {
    genre g;
    bool fin; /* dernière trame d'une époque, ou pas une mesure : la file peut se couper après elle */
    size_t n;
    const st_station_rewrite *voisine;
    int64_t at_ms, mono_ms;
    uint64_t tour;
    uint8_t *p;
} entree;

struct st_enreg {
    st_enreg_opts o;
    const char *id;
    bool rinex;
    pthread_t th;
    struct event_base *base;
    int reveil[2], dit[2];
    struct event *lu, *tic, *fini_ev;
    struct event *dit_ev; /* dans la boucle principale */
    _Atomic int64_t vie;
    atomic_bool fini;

    pthread_mutex_t v; /* de `q` à `pub` ; jamais tenu pendant un accès au disque */
    pthread_cond_t c;
    entree *q;
    size_t qh, qn, qcap, octets, arrets;
    bool deborde;      /* file pleine : trames perdues jusqu'à ce qu'elle ait de nouveau de la place */
    uint64_t perdues;
    unsigned demandes, faites; /* arrêts et reprises */
    bool voulu, finir, retard, reessayer;
    uint64_t tour;
    st_enreg_etat pub;

    /* Au fil seul. */
    uint64_t requis; /* passage de la place à attendre */
    int64_t depuis;  /* attente de la place */
    uint64_t credit;
    int64_t credit_fin, refus_fin;
    bool arrete;
    const char *etat;
    char *erreur;
    uint64_t n_octets, n_trames, last_write_ms, observe_ms;
    bool observe;
    /* RTCM */
    int fd;
    char cur_name[64], last_purge[40], hour[64], hour_file[72];
    /* RINEX */
    st_rinex_task *rt;
    st_rinex_status rst;
    const st_station_rewrite *voisine;
    bool presse; /* arrêt écourté par une reprise : la file attend la tâche suivante */
};

static void reveiller(int tube)
{
    ssize_t w;
    do w = write(tube, "x", 1); /* plein : l'autre fil a déjà de quoi se réveiller */
    while (w < 0 && errno == EINTR);
}

/* ---- Fil : place --------------------------------------------------------------------------- */

/* La place est-elle connue par un passage récent ? */
static bool place_sue(st_enreg *e)
{
    pthread_mutex_lock(&e->v);
    bool ok = !e->retard && e->tour >= e->requis;
    pthread_mutex_unlock(&e->v);
    return ok;
}

static bool peut_effacer(void *arg) { return place_sue(arg); }
static bool peut_ecrire(void *arg, uint64_t octets)
{
    const st_enreg *e = arg;
    return st_place_peut(e->o.place, e->id, e->o.index, octets);
}

/* Jours que la tâche commence ou finit de reprendre, de clore ou d'envoyer : le passage en cours ne les efface plus. */
static void rinex_jours(void *arg)
{
    const st_enreg *e = arg;
    char jours[2][9] = {0};
    const bool tout = e->rt && st_rinex_task_busy_days(e->rt, jours);
    if (e->rt) st_place_occupe(e->o.place, e->id, e->o.index, jours, tout);
}

typedef enum { PASSE, PAUSE, ATTENDRE } avis;
static avis place_de(st_enreg *e, size_t n)
{
    if (place_sue(e)) return st_place_prendre(e->o.place, e->id, e->o.index, n) ? PASSE : PAUSE;
    pthread_mutex_lock(&e->v);
    const bool presser = e->finir || e->arrets || e->retard;
    pthread_mutex_unlock(&e->v);
    const int64_t mono = st_mono_ms();
    if (!presser && mono - e->depuis < ST_ENREG_PLACE_MS) return ATTENDRE;
    if (mono >= e->credit_fin || n > e->credit) {
        if (mono < e->refus_fin) return PAUSE;
        if (!peut_ecrire(e, CREDIT)) {
            e->refus_fin = mono + CREDIT_MS;
            return PAUSE;
        }
        e->credit = CREDIT;
        e->credit_fin = mono + CREDIT_MS;
    }
    e->credit -= n;
    return PASSE;
}

static const char *motif_pause(const st_enreg *e)
{
    const char *m = st_place_motif(e->o.place, e->id, e->o.index);
    return m ? m : st_place_absent(e->o.place, e->id, e->o.index) ? ST_PLACE_MOTIF_ABSENT : ST_PLACE_MOTIF_PLEIN;
}

/* ---- Fil : RTCM ----------------------------------------------------------------------------- */

static void dire(st_enreg *e, const char *etat, const char *erreur)
{
    if (etat) e->etat = etat;
    if (erreur && e->erreur && !strcmp(erreur, e->erreur)) return;
    free(e->erreur);
    e->erreur = erreur ? st_strdup(erreur) : nullptr;
}

static void fermer(st_enreg *e)
{
    if (e->fd >= 0) close(e->fd);
    e->fd = -1;
    e->cur_name[0] = 0;
}

/* Fichier de l'heure `name` (« AAAAMMJJ/HH.rtcm3 »). Heure pas encore sûre et fichier déjà là : « HH-2 »
 * (puis -3…), pour ne pas mêler deux moments (écart voulu : le Rust ajoute au fichier trouvé). Le choix
 * tient toute l'heure. */
static void pick_hour_file(st_enreg *e, const char *name)
{
    if (!strcmp(e->hour, name)) return;
    snprintf(e->hour, sizeof e->hour, "%s", name);
    snprintf(e->hour_file, sizeof e->hour_file, "%s", name);
    if (st_horloge_etat_noyau() != ST_HORLOGE_NON_SYNCHRO) return;
    for (int k = 2; k < 1000; k++) {
        struct stat st;
        ge_ds p = {0};
        st_ds_printf(&p, "%s/%s", e->o.dir, e->hour_file);
        bool taken = p.s && !p.oom && lstat(p.s, &st) == 0;
        ge_ds_free(&p);
        if (!taken) break;
        snprintf(e->hour_file, sizeof e->hour_file, "%.*s-%d.rtcm3", (int)(strlen(name) - 6), name, k);
    }
    if (strcmp(e->hour_file, name))
        fprintf(stderr, "WARN %s : heure pas encore sûre, %s existe déjà : suite dans %s\n", e->o.label, name,
                e->hour_file);
}

static bool ouvrir(st_enreg *e, const char *name)
{
    ge_ds path = {0};
    fermer(e);
    pick_hour_file(e, name);
    st_ds_printf(&path, "%s/%s", e->o.dir, e->hour_file);
    int fd = st_ad_append(path.s ? path.s : "");
    if (fd < 0) {
        ge_ds m = {0};
        st_ds_printf(&m, "%s: ", path.s ? path.s : "");
        st_io_text(&m, -fd);
        dire(e, "error", m.s);
        ge_ds_free(&m);
    } else {
        e->fd = fd;
        snprintf(e->cur_name, sizeof e->cur_name, "%s", name);
        dire(e, "writing", nullptr);
    }
    ge_ds_free(&path);
    return fd >= 0;
}

static void rtcm_trame(st_enreg *e, const entree *x, avis a)
{
    const time_t t = (time_t)(x->at_ms / 1000);
    struct tm tm;
    gmtime_r(&t, &tm);
    char day[40], name[64];
    snprintf(day, sizeof day, "%04d%02d%02d", tm.tm_year + 1900, (tm.tm_mon + 1) % 100, tm.tm_mday % 100);
    snprintf(name, sizeof name, "%s/%02d.rtcm3", day, tm.tm_hour % 100);
    const char *motif = a == PASSE ? nullptr : motif_pause(e);
    /* Nouveau fichier : le disque a pu disparaître depuis le dernier passage. */
    if (!motif && (e->fd < 0 || strcmp(e->cur_name, name) != 0) && !peut_ecrire(e, x->n)) motif = motif_pause(e);
    /* Durée de conservation : place faite avant d'ouvrir le nouveau fichier (écart voulu : le Rust purge
     * après, et jamais si l'ouverture échoue, disque plein par exemple), et même pendant une pause. Disque absent :
     * le dossier à sa place n'est pas touché. Heure pas sûre : rien n'est effacé d'après elle, la purge reste due. */
    if (strcmp(e->last_purge, day) != 0 && (!motif || strcmp(motif, ST_PLACE_MOTIF_ABSENT)) && place_sue(e) &&
        st_horloge_etat_noyau() != ST_HORLOGE_NON_SYNCHRO) {
        snprintf(e->last_purge, sizeof e->last_purge, "%s", day);
        st_output_purge(e->o.dir, e->o.sortie->keep_days, (int64_t)time(nullptr));
    }
    if (motif) { /* réserve du disque, ou disque absent : le fichier reprend dès que possible */
        fermer(e);
        dire(e, "error", motif);
        return;
    }
    if ((e->fd < 0 || strcmp(e->cur_name, name) != 0) && !ouvrir(e, name)) return;
    for (size_t off = 0; off < x->n;) {
        ssize_t w = write(e->fd, x->p + off, x->n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0) {
            ge_ds m = {0};
            st_io_text(&m, errno);
            dire(e, "error", m.s);
            ge_ds_free(&m);
            fermer(e);
            return;
        }
        off += (size_t)w;
    }
    e->last_write_ms = (uint64_t)st_mono_ms();
    const uint16_t type = gc_frame_msg_type(x->p, x->n);
    if (st_is_observation(type) && !(type >= 1071 && (type % 10 == 0 || type % 10 > 7))) {
        e->observe = true;
        e->observe_ms = e->last_write_ms;
    }
    e->n_octets += x->n;
    e->n_trames++;
}

/* ---- Fil : RINEX ---------------------------------------------------------------------------- */

/* Un jour jamais envoyé au dépôt ne part, faute de place, qu'avec le choix de l'administrateur : st_place.c s'en charge,
 * après 24 heures d'avertissement. La tâche RINEX n'efface donc rien d'elle-même pour faire de la place. */
static bool jamais(void *arg, const char *dir)
{
    (void)arg;
    (void)dir;
    return false;
}

static st_horloge_etat kernel_clock(void *arg)
{
    (void)arg;
    return st_horloge_etat_noyau();
}

/* Appelé au milieu de la tâche : elle n'est libérée qu'au tour de boucle suivant. */
static void rinex_fini(void *arg)
{
    st_enreg *e = arg;
    event_active(e->fini_ev, EV_TIMEOUT, 0);
}

/* `finition` : enregistrement arrêté, seuls les tampons restés sur le disque sont publiés. */
static void rinex_demarrer(st_enreg *e, bool finition)
{
    const st_output *s = e->o.sortie;
    const st_pipeline *p = e->o.chaine;
    double v = 4.02;
    if (s->rinex_version && !ge_parse_f64(ge_sv_cstr(s->rinex_version), &v)) v = 4.02;
    ge_ds m = {0};
    if (s->marker)
        ge_ds_cat(&m, s->marker);
    else
        st_marker_from(&m, p->id, strlen(p->id));
    st_rinex_settings rs = {.dir = e->o.dir,
                            .version = v,
                            .period = s->period,
                            .interval_s = s->interval_s,
                            .keep_days = s->keep_days,
                            .gzip = s->gzip,
                            .hatanaka = s->hatanaka,
                            .push = s->push,
                            .marker = m.s && !m.oom ? m.s : "",
                            .station = p->has_station ? &p->station : nullptr,
                            .place = peut_ecrire,
                            .place_arg = e,
                            .jours = rinex_jours};
    st_rinex_task_opts opts = {.base = e->base, .cfg = &rs, .rclone = e->o.rclone, .status = &e->rst,
                               .label = e->o.label, .heure = kernel_clock, .done = rinex_fini, .done_arg = e,
                               .finition = finition, .low_space = jamais, .effacer = peut_effacer, .effacer_arg = e};
    e->voisine = nullptr;
    e->arrete = finition;
    e->rst.state = "waiting_data";
    e->rt = st_rinex_task_start(&opts);
    if (!e->rt) e->rst.state = "error";
    ge_ds_free(&m);
}

static void rinex_trame(st_enreg *e, const entree *x, avis a)
{
    if (!e->rt) return;
    if (a != PASSE) {
        /* Durée de conservation toujours suivie ; le fichier du jour garde ses mesures et reprend dès que la place
         * revient. */
        if (strcmp(motif_pause(e), ST_PLACE_MOTIF_ABSENT)) st_rinex_task_paused(e->rt, x->p, x->n);
        return;
    }
    /* Aux mesures seulement : un message d'attente émis entre deux bascules ne coupe rien. */
    bool ok = true;
    if (x->voisine != e->voisine && st_is_observation(gc_frame_msg_type(x->p, x->n))) {
        ok = st_rinex_task_station(e->rt, x->voisine) == 0;
        if (ok) e->voisine = x->voisine;
    }
    if (st_rinex_task_frame_at(e->rt, x->p, x->n, x->at_ms, x->mono_ms) != 0 || !ok)
        fprintf(stderr, "WARN rinex : mémoire épuisée\n");
}

/* ---- Fil : file ----------------------------------------------------------------------------- */

static void marche(st_enreg *e, const entree *x)
{
    if (x->g == ARRET) {
        e->arrete = true;
        if (e->rinex) {
            if (e->rt) st_rinex_task_stop(e->rt);
        } else {
            fermer(e);
            dire(e, "disabled", nullptr);
        }
        pthread_mutex_lock(&e->v);
        /* Ses jours sont gardés. Sous le verrou : une reprise demandée au même moment a le dernier mot. */
        if (!e->voulu) st_place_arret(e->o.place, e->id, e->o.index, true);
        pthread_mutex_unlock(&e->v);
        return;
    }
    e->requis = x->tour;
    e->depuis = st_mono_ms();
    e->credit_fin = e->refus_fin = 0;
    if (!e->rinex) {
        e->arrete = false;
        dire(e, "waiting_data", nullptr);
    } else if (e->rt) { /* l'arrêt n'a pas fini : la suite attend dans la file (fini_cb) */
        e->presse = true;
        st_rinex_task_hurry(e->rt);
    } else {
        rinex_demarrer(e, false);
    }
}

/* Signe de vie : la boucle tourne, et les fils de calcul de la tâche RINEX avancent. */
static void vivant(st_enreg *e)
{
    atomic_store(&e->vie, st_bg_avance());
}

/* Traite la file, au plus `max` entrées ; faux si elle doit attendre (place, fin de l'arrêt) ou est vide. */
static bool vider(st_enreg *e, size_t max)
{
    for (size_t k = 0; k < max; k++) {
        vivant(e);
        pthread_mutex_lock(&e->v);
        const bool rien = !e->qn || e->presse;
        entree x = rien ? (entree){0} : e->q[e->qh];
        pthread_mutex_unlock(&e->v);
        if (rien) return false;
        /* Après un arrêt, les trames ne servent qu'à confirmer l'heure : aucune place à demander. */
        avis a = x.g == TRAME && !e->arrete ? place_de(e, x.n) : PASSE;
        if (a == ATTENDRE) return false;
        pthread_mutex_lock(&e->v);
        e->qh = (e->qh + 1) % e->qcap;
        e->qn--;
        e->octets -= x.n;
        e->arrets -= x.g == ARRET;
        pthread_mutex_unlock(&e->v);
        if (x.g != TRAME)
            marche(e, &x);
        else if (e->rinex)
            rinex_trame(e, &x, a);
        else if (!e->arrete)
            rtcm_trame(e, &x, a);
        free(x.p);
        if (x.g != TRAME) {
            pthread_mutex_lock(&e->v);
            e->faites++;
            pthread_mutex_unlock(&e->v);
        }
    }
    return true;
}

static void lu_cb(evutil_socket_t fd, short what, void *arg)
{
    st_enreg *e = arg;
    uint8_t b[256];
    if (what & EV_READ)
        while (read((int)fd, b, sizeof b) == (ssize_t)sizeof b) {}
    pthread_mutex_lock(&e->v);
    const bool encore = e->reessayer;
    e->reessayer = false;
    pthread_mutex_unlock(&e->v);
    if (encore) (void)st_rinex_task_retry_now(e->rt);
    if (vider(e, 256)) event_active(e->lu, EV_TIMEOUT, 0);
}

static void tic_cb(evutil_socket_t fd, short what, void *arg)
{
    st_enreg *e = arg;
    vivant(e);
    if (!e->presse) lu_cb(fd, what & ~EV_READ, e);
}

static void fini_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_enreg *e = arg;
    if (!e->rt || !st_rinex_task_finished(e->rt)) return;
    st_rinex_task_free(e->rt);
    e->rt = nullptr;
    if (!e->presse) return;
    e->presse = false;
    rinex_demarrer(e, false);
    event_active(e->lu, EV_TIMEOUT, 0);
}

static void copie(char **a, const char *b)
{
    if (b == *a || (b && *a && !strcmp(b, *a))) return;
    free(*a);
    *a = b ? st_strdup(b) : nullptr;
}

static void copier(st_enreg_etat *a, const st_enreg_etat *b)
{
    char *erreur = a->erreur, *derniere = a->rinex.last_error, *echec = a->rinex.last_failure.message;
    *a = *b;
    a->erreur = erreur;
    a->rinex.last_error = derniere;
    a->rinex.last_failure.message = echec;
    copie(&a->erreur, b->erreur);
    copie(&a->rinex.last_error, b->rinex.last_error);
    copie(&a->rinex.last_failure.message, b->rinex.last_failure.message);
}

static bool autre(const char *a, const char *b) { return a != b && (!a || !b || strcmp(a, b) != 0); }

static void publier(st_enreg *e)
{
    st_enreg_etat x = {.etat = e->etat, .erreur = e->erreur, .octets = e->n_octets, .trames = e->n_trames,
                       .last_write_ms = e->last_write_ms, .observe = e->observe, .observe_ms = e->observe_ms, .arrete = e->arrete, .rinex = e->rst};
    if (e->rt) {
        x.stopping = e->presse ? "file" : st_rinex_task_stopping(e->rt);
        x.boucle = st_rinex_task_can_retry(e->rt);
        x.jour_epoques = st_rinex_task_open_day(e->rt, &x.jour_debut);
        x.a_publier = st_rinex_task_a_publier(e->rt);
        rinex_jours(e);
    }
    pthread_mutex_lock(&e->v);
    x.perdues = e->perdues;
    const st_enreg_etat *p = &e->pub;
    const bool change = x.arrete != p->arrete || autre(x.etat, p->etat) || autre(x.erreur, p->erreur) || autre(x.stopping, p->stopping) ||
                        autre(x.rinex.state, p->rinex.state) || autre(x.rinex.last_error, p->rinex.last_error);
    copier(&e->pub, &x);
    pthread_cond_broadcast(&e->c);
    pthread_mutex_unlock(&e->v);
    if (change) reveiller(e->dit[1]);
}

static void *fil(void *arg)
{
    st_enreg *e = arg;
    if (e->rinex) rinex_demarrer(e, !e->o.marche);
    for (bool finir = false; !finir;) {
        publier(e);
        if (event_base_loop(e->base, EVLOOP_ONCE) < 0) break;
        pthread_mutex_lock(&e->v);
        finir = e->finir;
        pthread_mutex_unlock(&e->v);
    }
    /* Ce que la file contient encore est écrit ; une reprise pas encore commencée a son tampon. */
    for (;;) {
        while (vider(e, 256)) {}
        if (!e->presse) break;
        st_rinex_task_abandon(e->rt);
        e->rt = nullptr;
        e->presse = false;
        rinex_demarrer(e, false);
    }
    st_rinex_task_abandon(e->rt);
    e->rt = nullptr;
    fermer(e);
    publier(e);
    atomic_store(&e->fini, true);
    return nullptr;
}

/* ---- Boucle principale ---------------------------------------------------------------------- */

static void dit_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    st_enreg *e = arg;
    uint8_t b[64];
    while (read((int)fd, b, sizeof b) == (ssize_t)sizeof b) {}
    e->o.change(e->o.arg);
}

/* Sous le verrou. */
static bool ajouter(st_enreg *e, entree x)
{
    if (e->qn == e->qcap) {
        size_t cap = e->qcap ? 2 * e->qcap : 64;
        entree *q = malloc(cap * sizeof *q);
        if (!q) return false;
        for (size_t k = 0; k < e->qn; k++) q[k] = e->q[(e->qh + k) % e->qcap];
        free(e->q);
        e->q = q;
        e->qh = 0;
        e->qcap = cap;
    }
    e->q[(e->qh + e->qn++) % e->qcap] = x;
    e->octets += x.n;
    e->arrets += x.g == ARRET;
    return true;
}

/* File pleine : l'époque commencée est retirée en entier (la première entrée est peut-être en cours d'écriture). */
static void couper(st_enreg *e)
{
    while (e->qn > 1) {
        entree *x = &e->q[(e->qh + e->qn - 1) % e->qcap];
        if (x->g != TRAME || x->fin) return;
        free(x->p);
        e->octets -= x->n;
        e->qn--;
        e->perdues++;
    }
}

void st_enreg_trame(st_enreg *e, const uint8_t *p, size_t n, const st_station_rewrite *voisine, int64_t at_ms)
{
    const st_fin_key k = st_fin_read(p, n);
    entree x = {.g = TRAME, .fin = !k.valid || !k.more, .n = n, .voisine = voisine, .at_ms = at_ms, .mono_ms = st_mono_ms()};
    pthread_mutex_lock(&e->v);
    if (!e->deborde && (e->octets + n > ST_ENREG_OCTETS || e->qn >= ST_ENREG_TRAMES)) {
        e->deborde = true;
        couper(e);
    }
    bool ok = !e->deborde && (x.p = malloc(n ? n : 1)) != nullptr;
    if (ok) {
        memcpy(x.p, p, n);
        ok = ajouter(e, x);
    }
    if (!ok) {
        free(x.p);
        e->perdues++;
        /* Reprise à la fin d'une époque, une fois la file à moitié vide. */
        if (e->deborde && x.fin && e->octets <= ST_ENREG_OCTETS / 2 && e->qn <= ST_ENREG_TRAMES / 2) e->deborde = false;
    }
    const bool premier = ok && e->qn == 1;
    pthread_mutex_unlock(&e->v);
    if (premier) reveiller(e->reveil[1]);
}

void st_enreg_marche(st_enreg *e, bool oui, uint64_t tour)
{
    pthread_mutex_lock(&e->v);
    if (e->voulu != oui && ajouter(e, (entree){.g = oui ? REPRISE : ARRET, .fin = true, .tour = tour})) {
        e->voulu = oui;
        e->demandes++;
        if (oui) st_place_arret(e->o.place, e->id, e->o.index, false);
    }
    pthread_mutex_unlock(&e->v);
    reveiller(e->reveil[1]);
}

void st_enreg_place(st_enreg *e, uint64_t tour, bool retard)
{
    pthread_mutex_lock(&e->v);
    e->tour = tour;
    e->retard = retard;
    pthread_mutex_unlock(&e->v);
    reveiller(e->reveil[1]);
}

void st_enreg_reessayer(st_enreg *e)
{
    pthread_mutex_lock(&e->v);
    e->reessayer = true;
    pthread_mutex_unlock(&e->v);
    reveiller(e->reveil[1]);
}

void st_enreg_lire(st_enreg *e, st_enreg_etat *x)
{
    pthread_mutex_lock(&e->v);
    copier(x, &e->pub);
    x->perdues = e->perdues;
    x->arrete = x->arrete && e->faites == e->demandes;
    pthread_mutex_unlock(&e->v);
}

void st_enreg_attendre(st_enreg *e, unsigned ms)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += (long)ms * 1000000;
    t.tv_sec += t.tv_nsec / 1000000000;
    t.tv_nsec %= 1000000000;
    pthread_mutex_lock(&e->v);
    while ((e->faites != e->demandes || e->pub.arrete == e->voulu) && pthread_cond_timedwait(&e->c, &e->v, &t) == 0) {}
    pthread_mutex_unlock(&e->v);
}

bool st_enreg_muet(const st_enreg *e)
{
    return !atomic_load(&e->fini) && st_mono_ms() - atomic_load(&e->vie) >= ST_ENREG_MUET_MS;
}

void st_enreg_finir(st_enreg *e)
{
    pthread_mutex_lock(&e->v);
    e->finir = true;
    pthread_mutex_unlock(&e->v);
    reveiller(e->reveil[1]);
}

bool st_enreg_fini(const st_enreg *e) { return atomic_load(&e->fini); }

void st_enreg_etat_free(st_enreg_etat *x)
{
    free(x->erreur);
    st_rinex_status_free(&x->rinex);
    *x = (st_enreg_etat){0};
}

static void liberer(st_enreg *e)
{
    for (size_t k = 0; k < e->qn; k++) free(e->q[(e->qh + k) % e->qcap].p);
    free(e->q);
    if (e->lu) event_free(e->lu);
    if (e->tic) event_free(e->tic);
    if (e->fini_ev) event_free(e->fini_ev);
    if (e->dit_ev) event_free(e->dit_ev);
    if (e->base) event_base_free(e->base);
    for (int k = 0; k < 2; k++) {
        if (e->reveil[k] >= 0) close(e->reveil[k]);
        if (e->dit[k] >= 0) close(e->dit[k]);
    }
    st_enreg_etat_free(&e->pub);
    st_rinex_status_free(&e->rst);
    free(e->erreur);
    free((char *)e->o.label);
    free((char *)e->o.dir);
    free((char *)e->o.rclone);
    pthread_mutex_destroy(&e->v);
    pthread_cond_destroy(&e->c);
    free(e);
}

void st_enreg_free(st_enreg *e)
{
    if (!e) return;
    pthread_join(e->th, nullptr);
    liberer(e);
}

st_enreg *st_enreg_new(const st_enreg_opts *o)
{
    st_enreg *e = calloc(1, sizeof *e);
    if (!e) return nullptr;
    *e = (st_enreg){.o = *o, .id = o->chaine->id ? o->chaine->id : "", .rinex = o->sortie->kind == ST_OUT_RINEX,
                    .reveil = {-1, -1}, .dit = {-1, -1}, .voulu = o->marche, .arrete = !o->marche, .requis = o->tour ? o->tour : 1, .fd = -1,
                    .depuis = st_mono_ms(), .etat = "waiting_data"};
    e->rst.state = "waiting_data";
    atomic_init(&e->vie, e->depuis);
    atomic_init(&e->fini, false);
    pthread_mutex_init(&e->v, nullptr);
    pthread_cond_init(&e->c, nullptr);
    e->o.label = st_strdup(o->label ? o->label : "");
    e->o.dir = st_strdup(o->dir);
    e->o.rclone = o->rclone ? st_strdup(o->rclone) : nullptr;
    bool ok = e->o.label && e->o.dir && (!o->rclone || e->o.rclone) && pipe(e->reveil) == 0 && pipe(e->dit) == 0;
    for (int k = 0; ok && k < 2; k++) {
        (void)fcntl(e->reveil[k], F_SETFD, FD_CLOEXEC);
        (void)fcntl(e->reveil[k], F_SETFL, O_NONBLOCK);
        (void)fcntl(e->dit[k], F_SETFD, FD_CLOEXEC);
        (void)fcntl(e->dit[k], F_SETFL, O_NONBLOCK);
    }
    e->base = ok ? event_base_new() : nullptr;
    if (e->base) {
        e->lu = event_new(e->base, e->reveil[0], EV_READ | EV_PERSIST, lu_cb, e);
        e->tic = event_new(e->base, -1, EV_PERSIST, tic_cb, e);
        e->fini_ev = event_new(e->base, -1, 0, fini_cb, e);
        e->dit_ev = event_new(o->boucle, e->dit[0], EV_READ | EV_PERSIST, dit_cb, e);
    }
    ok = e->lu && e->tic && e->fini_ev && e->dit_ev && event_add(e->dit_ev, nullptr) == 0 && event_add(e->lu, nullptr) == 0 && event_add(e->tic, &(struct timeval){1, 0}) == 0;
    if (ok) publier(e);
    /* Les signaux sont à la boucle principale. */
    sigset_t tous, avant;
    sigfillset(&tous);
    pthread_sigmask(SIG_SETMASK, &tous, &avant);
    pthread_attr_t at;
    if (ok && pthread_attr_init(&at) == 0) {
        ok = pthread_attr_setstacksize(&at, PILE) == 0 && pthread_create(&e->th, &at, fil, e) == 0;
        pthread_attr_destroy(&at);
    } else {
        ok = false;
    }
    pthread_sigmask(SIG_SETMASK, &avant, nullptr);
    if (ok) return e;
    liberer(e);
    return nullptr;
}
