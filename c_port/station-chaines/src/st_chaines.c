/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Moteur des chaînes de la Station (lot A, tranche 2). Voir st_chaines.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "station/st_provenance.h"
#include "station/st_chaines.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/listener.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_msm.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sbf.h"
#include "gnss_engine/ge_time.h"
#include "gnss_engine/ge_ubx.h"
#include "st_capture.h"
#include "station/st_backoff.h"
#include "station/st_etats.h"
#include "station/st_files.h"
#include "st_imu.h"
#include "station/st_horloge.h"
#include "station/st_hub_run.h"
#include "station/st_lcaster.h"
#include "station/st_loops.h"
#include "station/st_osnma_bloc.h"
#include "station/st_ntrip.h"
#include "st_rover.h"
#include "station/st_pipeline.h"
#include "station/st_place.h"
#include "station/st_resolve.h"
#include "st_integrity.h"
#include "station/st_rinex.h"
#include "station/st_rinex_run.h"
#include "station/st_route.h"
#include "st_enreg.h"
#include "st_fin.h"
#include "st_profil.h"
#include "st_table.h"
#include "station/st_rover_gga.h"
#include "st_rtcm_sortie.h"
#include "st_releve.h"
#include "../../station/src/st_util.h"

/* Agent NTRIP : nouveau nom dans le programme unique (décision du 17/12/2026), ancien nom de l'oracle ailleurs. */
#define AGENT st_prov_texte("NTRIP RtkcStation/" ST_VERSION, "NTRIP RTKCStation/" ST_VERSION)
#define BTX_CAP 2048
#define RAW_CAP 512
#define INPUT_TIMEOUT_MS 30000
#define IDLE_DISCONNECT_MS 30000
#define WRITE_TIMEOUT_MS 15000

static uint64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void tv_ms(struct timeval *tv, uint64_t ms)
{
    tv->tv_sec = (time_t)(ms / 1000);
    tv->tv_usec = (suseconds_t)((ms % 1000) * 1000);
}

static void timer_in(struct event *e, uint64_t ms)
{
    struct timeval tv;
    tv_ms(&tv, ms);
    event_add(e, &tv);
}

static void warn(const char *target, ge_ds *msg)
{
    const char *m = msg->s ? msg->s : "";
    fprintf(stderr, "WARN %s: %s\n", target, m);
    st_hub_report("warning", target, m);
}

static void info(const char *m) { fprintf(stderr, "INFO %s\n", m); }

/* ---- broadcast ---------------------------------------------------------------------------- */

/* `t` : instant d'entrée dans la file de diffusion (horloge monotone, ms ; propre au C) : sert à
 * borner l'âge des données qu'une destination lente attend encore (voir « fraîcheur » plus bas). */
typedef struct {
    uint32_t refs;
    size_t n;
    uint64_t t;
    const st_station_rewrite *voisine; /* base voisine dont vient la trame (secours, propre au C) ; nullptr : aucune */
    uint8_t p[];
} bframe;

static void bf_unref(bframe *f)
{
    if (f && --f->refs == 0) free(f);
}

typedef struct bsub bsub;
typedef struct {
    bsub *head;
    size_t cap;
} bcast;

struct bsub {
    const st_shaper *filter;
    struct event *release;
    bframe *tail;
    st_fin_key tail_key;
    uint64_t tail_until, tail_wait; /* échéance, attente propre à la chaîne */
    bsub *prev, *next;
    bcast *ch;
    bframe **q;
    size_t head, len;
    uint64_t lagged;
    struct event *ev;
    void (*fn)(bsub *, void *);
    void *arg;
};

static void bsub_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    bsub *s = arg;
    s->fn(s, s->arg);
}

static bsub *bsub_new(struct event_base *base, bcast *ch, void (*fn)(bsub *, void *), void *arg)
{
    bsub *s = calloc(1, sizeof *s);
    if (!s) return nullptr;
    s->q = calloc(ch->cap, sizeof *s->q);
    s->ev = event_new(base, -1, 0, bsub_cb, s);
    if (!s->q || !s->ev) {
        if (s->ev) event_free(s->ev);
        free(s->q);
        free(s);
        return nullptr;
    }
    s->ch = ch;
    s->fn = fn;
    s->arg = arg;
    s->next = ch->head;
    if (ch->head) ch->head->prev = s;
    ch->head = s;
    return s;
}

static void bsub_free(bsub *s)
{
    if (!s) return;
    if (s->prev)
        s->prev->next = s->next;
    else
        s->ch->head = s->next;
    if (s->next) s->next->prev = s->prev;
    while (s->len) {
        bf_unref(s->q[s->head]);
        s->head = (s->head + 1) % s->ch->cap;
        s->len--;
    }
    if (s->release) event_free(s->release);
    bf_unref(s->tail);
    event_free(s->ev);
    free(s->q);
    free(s);
}

/* Trame suivante (prise par l'appelant, bf_unref) ; *lagged : pertes à signaler d'abord. */
static bframe *bsub_pop(bsub *s, uint64_t *lagged)
{
    *lagged = s->lagged;
    s->lagged = 0;
    if (*lagged) return nullptr;
    if (!s->len) return nullptr;
    bframe *f = s->q[s->head];
    s->head = (s->head + 1) % s->ch->cap;
    s->len--;
    return f;
}


/* Une référence par abonné. La trame retenue peut rester partagée jusqu'au
 * moment où cette destination seule doit refermer son époque. */
static void enqueue(bsub *s, bframe *f)
{
    if (s->len == s->ch->cap) {
        bf_unref(s->q[s->head]);
        s->head = (s->head + 1) % s->ch->cap;
        s->len--;
        s->lagged++;
    }
    s->q[(s->head + s->len) % s->ch->cap] = f;
    s->len++;
    event_active(s->ev, EV_TIMEOUT, 0);
}

static void release_tail(bsub *s, bool close_epoch)
{
    bframe *f = s->tail;
    if (!f) return;
    s->tail = nullptr;
    event_del(s->release);
    if (close_epoch) {
        bframe *copy = malloc(sizeof *copy + f->n + 1);
        if (copy) {
            memcpy(copy, f, sizeof *copy + f->n);
            copy->refs = 1;
            bf_unref(f);
            f = copy;
            st_fin_close(f->p, f->n);
        }
    }
    enqueue(s, f);
}

static void release_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    release_tail(arg, false);
}

static void deliver(bsub *s, bframe *f)
{
    const st_shaper *filter = s->filter;
    if (filter) {
        st_fin_key key = st_fin_read(f->p, f->n);
        uint16_t t = gc_frame_msg_type(f->p, f->n);
        bool pass = st_filter_passes(filter->drop, filter->nd, filter->keep, filter->nk, t);
        bool related = s->tail && s->tail->voisine == f->voisine && f->t < s->tail_until;
        if (s->tail && (!related || gc_msm_kind(t, nullptr, nullptr) == GC_OK)) {
            bool same = related && st_fin_same(s->tail_key, key);
            if (!same || pass || !key.more) release_tail(s, same && !pass && !key.more);
            else {
                uint64_t most = s->tail->t + ST_FIN_MAX_MS;
                s->tail_until = f->t + s->tail_wait < most ? f->t + s->tail_wait : most;
                timer_in(s->release, s->tail_until - f->t);
            }
        }
        if (!pass) {
            bf_unref(f);
            return;
        }
        if (key.more) {
            s->tail = f;
            s->tail_key = key;
            s->tail_until = f->t + s->tail_wait;
            timer_in(s->release, s->tail_wait);
            return;
        }
    }
    enqueue(s, f);
}

static void bcast_send(bcast *ch, const uint8_t *p, size_t n, const st_station_rewrite *voisine)
{
    if (!ch->head) return;
    size_t k = 0;
    for (bsub *s = ch->head; s; s = s->next) k++;
    bframe *f = malloc(sizeof *f + n + 1);
    if (!f) return;
    f->refs = (uint32_t)k;
    f->n = n;
    f->t = mono_ms();
    f->voisine = voisine;
    memcpy(f->p, p, n);
    for (bsub *s = ch->head; s; s = s->next) deliver(s, f);
}

/* Date de la plus vieille trame en attente dans la file d'un abonné ; faux si la file est vide. */
static bool bsub_oldest(const bsub *s, uint64_t *t)
{
    if (!s || !s->len) return false;
    *t = s->q[s->head]->t;
    return true;
}

/* Écarte de la tête de file les trames entrées avant `limit` ; rend leur nombre. Les pertes par
 * file pleine (`lagged`) restent à signaler par bsub_pop. */
static uint64_t bsub_drop_before(bsub *s, uint64_t limit)
{
    uint64_t n = 0;
    while (s && s->len && s->q[s->head]->t < limit) {
        bf_unref(s->q[s->head]);
        s->head = (s->head + 1) % s->ch->cap;
        s->len--;
        n++;
    }
    return n;
}

static void bcast_close(bcast *ch)
{
    while (ch->head) bsub_free(ch->head);
}

/* ---- structures ---------------------------------------------------------------------------- */

typedef struct pipe_rt pipe_rt;

typedef struct {
    char *id;
    bcast ch;
} rawch;

typedef enum { IN_IDLE, IN_WAIT, IN_SESSION, IN_FOLLOW } in_phase;


typedef struct in_rt {
    pipe_rt *pr;
    size_t idx;
    const st_input *in;
    st_input_status *st;
    char *err;
    bool running;
    in_phase phase;
    struct event *timer, *idle;
    uint64_t wait_ms;
    bool absent;
    uint64_t started;
    int next; /* action du minuteur : 0 boucle, 1 connexion, 2 fichier */
    bool has_sink;
    st_sink sk;
    st_tcp_try *tcp;
    st_ntrip_open *nopen;
    st_ntrip_conn *nconn;
    struct bufferevent *bev;
    int fd;
    /* rejeu de fichier */
    uint8_t *fbuf;
    size_t fpos, flen, since_pause, pass_bytes, sleeps;
    char *path;
    bsub *follow;
} in_rt;

/* Fraîcheur d'une connexion sortante (source NTRIP, client du serveur TCP ou du caster local ;
 * propre au C, constat N1) : chaque trame est datée à son entrée dans la file ; une trame qui y a
 * attendu plus que l'âge maximal est écartée ; la connexion est coupée (RST, pour que le pair ne
 * délivre pas ce qu'il garde) puis reprise si des trames sont écartées sans interruption pendant
 * l'âge maximal, ou si une trame sortie de la file dépasse cet âge (TLS a pu en prendre une partie :
 * l'écarter casserait le flux). Le noyau ne garde que peu de données non envoyées (NOTSENT_LOWAT). */
#define FRESH_RING 256
typedef struct {
    uint64_t end, t; /* fin (octets confiés au noyau depuis la connexion) et date d'une trame */
} fresh_mark;
typedef struct {
    uint64_t cur_t;      /* date de la trame en cours d'écriture (0 : aucune) */
    size_t cur_n;        /* octets comptés quand elle sera confiée au noyau */
    uint64_t late_since; /* première trame écartée de l'épisode de retard en cours (0 : à l'heure) */
    uint64_t handed;     /* octets confiés au noyau depuis la connexion */
    fresh_mark ring[FRESH_RING]; /* trames confiées au noyau, pas encore acquittées */
    size_t rh, rn;
    struct event *ev;    /* prochaine échéance : trame qui atteint l'âge maximal, ou coupure */
    uint64_t loss_t;     /* sortie série : dernière perte de l'épisode en cours */
} fresh; /* sortie série : `cur_t`, `late_since`, `loss_t` et `ev` seulement (voir ser_fresh) */

typedef struct client client;
typedef enum { SRC_SANS_MESURE, SRC_DEMARRAGE, SRC_RECONNEXION } src_phase;
typedef struct {
    src_phase phase;
    bool attend, observation_en_cours;
    uint64_t debut, delai;
} src_mesure;

typedef struct out_rt {
    pipe_rt *pr;
    size_t idx;
    const st_output *o;
    st_output_status *st;
    char *err;
    struct event *timer, *wtimer, *idle;
    /* source NTRIP */
    bcast adapted;
    st_rate *rate;
    struct event *rate_timer;
    st_shaper shaper;
    bool has_shaper;
    st_ntrip_ep ep;
    ge_ds pw, ca;
    char *user;
    st_ntrip_mode mode;
    st_sample *sample;
    st_backoff bo;
    bsub *sub;
    st_ntrip_open *open;
    st_ntrip_conn *conn;
    uint64_t since;
    bool prime;
    bool idled; /* session fermée faute de trames à envoyer, pas encore rouverte ni refusée */
    uint8_t *first;
    size_t first_n;
    uint64_t first_t;
    st_rtcm_tx rtcm; /* écritures de cette seule source NTRIP */
    src_mesure reprise;
    bool writing;
    size_t cur;
    fresh fr;
    uint16_t serial_type;
    bool wrote_rtcm;
    uint64_t last_rtcm_mono; /* dernière trame RTCM complète écrite sur la sortie */
    bool wrote_obs;
    uint64_t last_obs_mono; /* dernier envoi local de la sortie, même après déconnexion */
    /* fraîcheur (propre au C) : trames écartées car trop vieilles, coupures pour retard (sources
     * NTRIP et, cumulés sur leurs clients, serveurs TCP et casters locaux ; sortie série : jamais
     * de coupure) */
    uint64_t stale_frames, late_cuts;
    /* serveurs */
    struct evconnlistener *lis;
    st_resolve *res; /* adresse d'écoute donnée par un nom : recherche en cours */
    client *clients;
    size_t n_clients; /* places occupées, y compris pendant l'envoi du 200 NTRIP */
    size_t pending;
    st_lc_settings lc;
    st_table *table;
    ge_ds lc_user, lc_pw;
    st_lc_attempts att;
    /* série */
    int fd;
    struct bufferevent *bev;
    /* Enregistrement (fichiers RTCM ou RINEX) : tout son travail est dans son fil (st_enreg.h). */
    char *dir;
    st_enreg *enr;
    st_enreg_etat vu; /* dernière copie de son état */
    uint64_t perdues; /* trames perdues avant d'arriver à sa file */
    uint64_t tour;    /* repris : passage de la place à attendre */
    bool en_pause;    /* en pause faute de place au dernier passage (st_place.h) */
    uint64_t muet_depuis, muet_perdues; /* disque qui ne répond plus : depuis quand, trames déjà perdues alors ; 0 : il répond */
} out_rt;

struct client {
    client *prev, *next;
    out_rt *o;
    struct bufferevent *bev;
    bsub *sub;
    struct event *t;
    int phase; /* 0 en-tête, 1 réponse 200, 2 flux, 3 réponse sans flux */
    bool lc, v2, permit, place, writing;
    size_t cur;
    fresh fr;
    uint16_t pending_type;
    uint8_t ip[16];
    ge_ds head;
    char peer[64];
    /* propre au C (page Vigie, rovers connectés) : début de la session et dernière phrase GGA du
     * rover, en mémoire seulement (perdues quand le rover s'en va) */
    int64_t since_ms;
    st_rover_gga gga;
    int64_t gga_ms;
    bool wrote_obs;
    uint64_t last_obs_mono;
};

struct pipe_rt {
    st_capture *capture;
    st_chaines *c;
    size_t i;
    const st_pipeline *p;
    st_pipeline_status *ps;
    st_router *router;
    st_releve *releve;
    bcast btx;
    st_rtcm_types produced;
    st_rtcm_chain seen; /* pour le verdict « position de la base » seulement (lecture) */
    st_osnma_gate og; /* blocage OSNMA en option (propre au C) : état de la chaîne */
    st_imu *imu;
    bcast *raw;
    struct event *tick, *deadline;
    in_rt *ins;
    out_rt *outs;
    bsub **comp;
    size_t n_comp;
    st_sigqual_task *sq;
    bsub *sq_sub;
};

struct st_chaines {
    struct event_base *base;
    const st_config *cfg;
    char *dir;
    st_shared *sh;
    st_chaines_opts opts;
    rawch **raws; /* chaque canal à adresse fixe (abonnés)  */
    size_t n_raws;
    pipe_rt *pipes;
    size_t n;
    st_rover rover;
    uint64_t next_scan;
    bool sampling;
    bool stopping;
    struct rwatch **watch; /* abonnés extérieurs de `raw_tx` (st_chaines_raw_watch) */
    size_t n_watch;
    st_place *place; /* place des enregistrements (st_place.h) */
    struct event *place_ev;
    struct place_job *place_job; /* passage en cours, dans un fil */
    uint64_t place_tour; /* passages finis */
};

typedef struct rwatch {
    bsub *sub;
    st_chaines_raw_fn fn;
    void *arg;
} rwatch;

static void watch_free_all(st_chaines *c)
{
    for (size_t k = 0; k < c->n_watch; k++) {
        bsub_free(c->watch[k]->sub);
        free(c->watch[k]);
    }
    free(c->watch);
    c->watch = nullptr;
    c->n_watch = 0;
}

static bcast *raw_tx(st_chaines *c, const char *id)
{
    for (size_t i = 0; i < c->n_raws; i++)
        if (strcmp(c->raws[i]->id, id) == 0) return &c->raws[i]->ch;
    rawch **v = realloc(c->raws, (c->n_raws + 1) * sizeof *v);
    if (!v) return nullptr;
    c->raws = v;
    char *d = st_strdup(id);
    if (!d) return nullptr;
    rawch *ch = malloc(sizeof *ch);
    if (!ch) {
        free(d);
        return nullptr;
    }
    *ch = (rawch){.id = d, .ch = {.cap = RAW_CAP}};
    c->raws[c->n_raws++] = ch;
    return &ch->ch;
}

static char *abs_path(const char *base, const char *p)
{
    ge_ds d = {0};
    if (p[0] == '/')
        ge_ds_cat(&d, p);
    else
        st_ds_printf(&d, "%s/%s", base, p);
    return st_ds_take(&d);
}

/* ---- état d'une entrée -------------------------------------------------------------------- */

static void in_set_err(in_rt *r, const char *e)
{
    free(r->err);
    r->err = e ? st_strdup(e) : nullptr;
    r->st->last_error = r->err;
}

/* `set_state(st, idx, state, err)`. */
static void in_set_state(in_rt *r, const char *state, const char *err)
{
    if (strcmp(r->st->state, state) != 0) {
        r->st->has_state_since_ms = true;
        r->st->state_since_ms = st_now_ms();
    }
    r->st->state = state;
    if (err) in_set_err(r, err);
}

static void out_set_err(out_rt *o, const char *e)
{
    free(o->err);
    o->err = e ? st_strdup(e) : nullptr;
    o->st->last_error = o->err;
}

static void route_input(pipe_rt *pr, size_t idx, uint64_t conn, const uint8_t *f, size_t n);

/* `Sink::push(data)` : rend le nombre de trames et les trames si demandé. */
static size_t sink_push(in_rt *r, const uint8_t *data, size_t n, st_frames *keep)
{
    st_sink *s = &r->sk;
    st_frames frames = {0};
    bool ok = st_sink_push(s, data, n, st_now_ms(), r->st, &frames);
    st_input_status *i = r->st;
    if (n && r->in->kind == ST_IN_SERIAL) i->serial_data = true;
    if (frames.n) {
        i->has_last_frame_ms = true;
        i->last_frame_ms = st_now_ms();
        i->has_last_frame_mono = true;
        i->last_frame_mono_ms = st_mono_ms();
        i->state = "receiving";
        in_set_err(r, nullptr);
    }
    if (!ok) fprintf(stderr, "WARN entrée : mémoire épuisée\n");
    size_t k = frames.n;
    for (size_t j = 0; j < frames.n; j++) route_input(r->pr, r->idx, s->connection, frames.v[j].p, frames.v[j].n);
    if (keep)
        *keep = frames;
    else
        st_frames_free(&frames);
    return k;
}

/* ---- entrées ------------------------------------------------------------------------------ */

static void in_loop(in_rt *r);
static void in_session_end(in_rt *r, const char *err);

static void in_close_session(in_rt *r)
{
    st_tcp_cancel(r->tcp);
    r->tcp = nullptr;
    st_ntrip_open_cancel(r->nopen);
    r->nopen = nullptr;
    st_ntrip_conn_free(r->nconn);
    r->nconn = nullptr;
    if (r->bev) {
        /* Sur un pseudo-terminal, l'autre extrémité peut rester ouverte :
         * rendre l'exclusivité avant de céder le port à la maintenance. */
        if (r->in->kind == ST_IN_SERIAL) (void)ioctl(bufferevent_getfd(r->bev), TIOCNXCL);
        bufferevent_free(r->bev);
    }
    r->bev = nullptr;
    if (r->fd >= 0) close(r->fd);
    r->fd = -1;
    free(r->fbuf);
    r->fbuf = nullptr;
    r->flen = r->fpos = 0;
    if (r->idle) event_del(r->idle);
    event_del(r->timer);
    if (r->has_sink) st_sink_free(&r->sk);
    r->has_sink = false;
}

static void in_new_sink(in_rt *r)
{
    if (r->has_sink) st_sink_free(&r->sk);
    st_sink_init(&r->sk, r->st->connections);
    r->has_sink = true;
}

static void in_idle_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    in_session_end(arg, "aucune donnée depuis 30 s");
}

static void in_arm_idle(in_rt *r) { timer_in(r->idle, INPUT_TIMEOUT_MS); }

/* Lecture d'un flux (série, TCP) : morceaux de 8 Kio comme `read_loop`. */
static void in_bev_read(struct bufferevent *bev, void *arg)
{
    in_rt *r = arg;
    struct evbuffer *in = bufferevent_get_input(bev);
    uint8_t buf[8192];
    size_t n;
    while (r->bev == bev && (n = evbuffer_get_length(in)) > 0) {
        int k = evbuffer_remove(in, buf, n < sizeof buf ? n : sizeof buf);
        if (k <= 0) break;
        in_arm_idle(r);
        (void)sink_push(r, buf, (size_t)k, nullptr);
    }
}

static void in_bev_event(struct bufferevent *bev, short what, void *arg)
{
    in_rt *r = arg;
    in_bev_read(bev, arg);
    if (r->bev != bev) return;
    if (what & BEV_EVENT_ERROR) {
        int e = EVUTIL_SOCKET_ERROR();
        ge_ds t = {0};
        st_io_text(&t, e ? e : EIO);
        in_session_end(r, t.s ? t.s : "");
        ge_ds_free(&t);
    } else if (what & BEV_EVENT_EOF) {
        in_session_end(r, nullptr);
    }
}

static void in_stream(in_rt *r, struct bufferevent *bev)
{
    r->bev = bev;
    bufferevent_setcb(bev, in_bev_read, nullptr, in_bev_event, r);
    bufferevent_setwatermark(bev, EV_READ, 0, 1 << 20);
    bufferevent_enable(bev, EV_READ);
    in_arm_idle(r);
}

/* Port série ouvert comme serialport (TTYPort::open) : lecture et écriture, exclusif, brut 8N1. */
static speed_t baud_of(uint32_t b, bool *ok)
{
    *ok = true;
    switch (b) {
    case 1200: return B1200;
    case 2400: return B2400;
    case 4800: return B4800;
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    case 460800: return B460800;
    case 921600: return B921600;
    default: *ok = false; return B0;
    }
}

static int open_serial(const char *dev, uint32_t baud)
{
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct termios t;
    bool ok;
    speed_t sp = baud_of(baud, &ok);
    if (ioctl(fd, TIOCEXCL) != 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    if (tcgetattr(fd, &t) != 0) {
        int e = errno;
        (void)ioctl(fd, TIOCNXCL);
        close(fd);
        return -e;
    }
    if (!ok) {
        (void)ioctl(fd, TIOCNXCL);
        close(fd);
        return -EINVAL;
    }
    t.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    t.c_oflag &= ~(tcflag_t)OPOST;
    t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | CSTOPB);
    t.c_cflag |= CS8 | CLOCAL | CREAD;
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (cfsetispeed(&t, sp) != 0 || cfsetospeed(&t, sp) != 0 || tcsetattr(fd, TCSANOW, &t) != 0) {
        int e = errno;
        (void)ioctl(fd, TIOCNXCL);
        close(fd);
        return -e;
    }
    return fd;
}

static bool exists(const char *p)
{
    struct stat sb;
    return stat(p, &sb) == 0;
}

static void in_tcp_done(void *arg, struct bufferevent *bev, const char *err)
{
    in_rt *r = arg;
    r->tcp = nullptr;
    if (!bev) {
        in_session_end(r, err ? err : "délai de connexion dépassé");
        return;
    }
    in_stream(r, bev);
}

static void in_ntrip_read(void *arg)
{
    in_rt *r = arg;
    uint8_t buf[8192];
    for (;;) {
        size_t got = 0;
        st_ntrip_err e = {0};
        int k = st_ntrip_conn_read(r->nconn, buf, sizeof buf, &got, &e);
        if (k == 1) {
            in_arm_idle(r);
            (void)sink_push(r, buf, got, nullptr);
            if (!r->nconn) return;
            continue;
        }
        if (k == -1) in_session_end(r, nullptr);
        if (k == -2) in_session_end(r, e.text.s ? e.text.s : "");
        st_ntrip_err_free(&e);
        return;
    }
}

static void in_ntrip_done(void *arg, st_ntrip_conn *c, st_ntrip_err *e)
{
    in_rt *r = arg;
    r->nopen = nullptr;
    if (!c) {
        in_session_end(r, e->text.s ? e->text.s : "");
        return;
    }
    r->nconn = c;
    st_ntrip_conn_watch(c, in_ntrip_read, nullptr, r);
    in_arm_idle(r);
    in_ntrip_read(r);
}

static void in_file_step(in_rt *r);

static void in_file_pass(in_rt *r)
{
    free(r->fbuf);
    r->fbuf = nullptr;
    r->fpos = r->flen = 0;
    r->since_pause = 0;
    r->pass_bytes = 0;
    int fd = open(r->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        ge_ds t = {0};
        st_io_text(&t, errno);
        in_session_end(r, t.s ? t.s : "");
        ge_ds_free(&t);
        return;
    }
    r->fd = fd;
    in_file_step(r);
}

/* Lecture du fichier par blocs de 8 Kio ; tranches de 256 octets et pauses d'une seconde en
 * temps réel. */
static void in_file_step(in_rt *r)
{
    const st_input *in = r->in;
    for (int rounds = 0; rounds < 64; rounds++) {
        if (r->fpos >= r->flen) {
            free(r->fbuf);
            r->fbuf = malloc(8192);
            if (!r->fbuf) {
                in_session_end(r, "Cannot allocate memory (os error 12)");
                return;
            }
            ssize_t n = read(r->fd, r->fbuf, 8192);
            if (n < 0) {
                ge_ds t = {0};
                st_io_text(&t, errno);
                in_session_end(r, t.s ? t.s : "");
                ge_ds_free(&t);
                return;
            }
            r->fpos = 0;
            r->flen = (size_t)n;
            if (n == 0) {
                close(r->fd);
                r->fd = -1;
                if (!in->repeat) return; /* reste « silencieux » */
                r->st->connections++;
                in_new_sink(r);
                if (r->pass_bytes == 0) {
                    r->next = 3;
                    timer_in(r->timer, 1000);
                    return;
                }
                in_file_pass(r);
                return;
            }
            r->pass_bytes += (size_t)n;
        }
        if (!in->realtime) {
            size_t n = r->flen - r->fpos;
            r->fpos = r->flen;
            (void)sink_push(r, r->fbuf + r->fpos - n, n, nullptr);
            if (r->fd < 0 && !r->fbuf) return;
            continue;
        }
        size_t n = r->flen - r->fpos < 256 ? r->flen - r->fpos : 256;
        st_frames fs = {0};
        r->fpos += n;
        (void)sink_push(r, r->fbuf + r->fpos - n, n, &fs);
        size_t sleeps = 0;
        for (size_t i = 0; i < fs.n; i++) {
            r->since_pause++;
            size_t off, pn;
            gc_frame_payload(fs.v[i].p, fs.v[i].n, &off, &pn);
            gc_msm_header h;
            bool end = gc_decode_msm_header(fs.v[i].p + off, pn, &h) == GC_OK && !h.multiple_message;
            if (end || r->since_pause >= 200) {
                sleeps++;
                r->since_pause = 0;
            }
        }
        st_frames_free(&fs);
        if (sleeps) {
            r->next = 2;
            timer_in(r->timer, 1000 * sleeps);
            return;
        }
    }
    r->next = 2;
    timer_in(r->timer, 0);
}

static void in_connect(in_rt *r)
{
    const st_input *in = r->in;
    st_chaines *c = r->pr->c;
    in_set_state(r, "connecting", nullptr);
    r->st->connections++;
    r->started = mono_ms();
    r->phase = IN_SESSION;
    in_new_sink(r);
    switch (in->kind) {
    case ST_IN_SERIAL: {
        r->st->serial_data = r->st->serial_observations = false;
        int fd = open_serial(in->device, in->baud);
        if (fd < 0) {
            in_session_end(r, strerror(-fd));
            return;
        }
        struct bufferevent *b = bufferevent_socket_new(c->base, fd, BEV_OPT_CLOSE_ON_FREE);
        if (!b) {
            (void)ioctl(fd, TIOCNXCL);
            close(fd);
            in_session_end(r, "Cannot allocate memory");
            return;
        }
        in_stream(r, b);
        return;
    }
    case ST_IN_TCP:
        r->tcp = st_tcp_connect(c->base, in->address, in_tcp_done, r);
        if (!r->tcp) in_session_end(r, "Cannot allocate memory (os error 12)");
        return;
    case ST_IN_NTRIP: {
        ge_ds ca = {0}, pw = {0}, e = {0};
        int k = in->tls ? st_tls_ca(c->dir, in->ca_file, &ca, &e) : 0;
        int s = k >= 0 ? st_secret_load(&in->secret, c->dir, &pw, &e) : 0;
        if (k < 0 || s < 0) {
            in_session_end(r, e.s ? e.s : "");
        } else {
            st_ntrip_ep ep = {.host = in->host,
                              .port = in->port,
                              .user = s == 1 ? (in->user ? in->user : "") : nullptr,
                              .password = s == 1 ? (pw.s ? pw.s : "") : nullptr,
                              .agent = AGENT,
                              .tls = in->tls,
                              .ca_pem = k == 1 ? (const uint8_t *)ca.s : nullptr,
                              .ca_len = ca.len};
            r->nopen = st_ntrip_connect(c->base, &ep, in->mountpoint, ST_NTRIP_CLIENT_V2, in_ntrip_done, r);
            if (!r->nopen) in_session_end(r, "Cannot allocate memory (os error 12)");
        }
        st_secret_free(&pw);
        ge_ds_free(&ca);
        ge_ds_free(&e);
        return;
    }
    case ST_IN_FILE:
        free(r->path);
        r->path = abs_path(c->dir, in->path);
        if (!r->path) {
            in_session_end(r, "Cannot allocate memory (os error 12)");
            return;
        }
        in_file_pass(r);
        return;
    case ST_IN_CHAIN: return;
    }
}

static void in_timer_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    in_rt *r = arg;
    switch (r->next) {
    case 0: in_loop(r); break;
    case 1: in_connect(r); break;
    case 2: in_file_step(r); break;
    case 3: in_file_pass(r); break;
    case 5: {
        /* recul écoulé : `wait = (wait * 2).min(30 s)` puis boucle */
        r->wait_ms = r->wait_ms * 2 < 30000 ? r->wait_ms * 2 : 30000;
        in_loop(r);
        break;
    }
    }
}

static void in_session_end(in_rt *r, const char *err)
{
    in_close_session(r);
    r->phase = IN_WAIT;
    if (r->in->kind == ST_IN_SERIAL && !exists(r->in->device)) {
        r->next = 0;
        timer_in(r->timer, 0);
        return;
    }
    ge_ds m = {0}, label = {0};
    ge_ds_cat(&m, err ? err : "fin de flux");
    st_input_label(&label, r->in);
    ge_ds w = {0};
    st_ds_printf(&w, "entrée %s : %s", label.s ? label.s : "", m.s ? m.s : "");
    warn("station_core::input", &w);
    in_set_state(r, "error", m.s ? m.s : "");
    if (mono_ms() - r->started > 60000) r->wait_ms = 2000;
    r->next = 5;
    timer_in(r->timer, r->wait_ms);
    ge_ds_free(&m);
    ge_ds_free(&label);
    ge_ds_free(&w);
}

static void in_loop(in_rt *r)
{
    const st_input *in = r->in;
    r->phase = IN_WAIT;
    if (in->kind == ST_IN_SERIAL) {
        if (!exists(in->device)) {
            if (!r->absent) {
                ge_ds label = {0}, m = {0};
                st_input_label(&label, in);
                st_ds_printf(&m, "entrée %s : récepteur débranché, la chaîne reprendra dès son retour",
                             label.s ? label.s : "");
                info(m.s ? m.s : "");
                ge_ds_free(&label);
                ge_ds_free(&m);
                in_set_state(r, "absent", "récepteur débranché : la chaîne reprend seule dès qu'il est rebranché");
                r->absent = true;
            }
            r->next = 0;
            timer_in(r->timer, 1000);
            return;
        }
        if (r->absent) {
            r->absent = false;
            r->wait_ms = 2000;
            r->next = 1;
            timer_in(r->timer, 800);
            return;
        }
    }
    in_connect(r);
}

/* ---- secours par une autre chaîne (`follow_chain`) ---------------------------------------- */

static void follow_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    in_rt *r = arg;
    if (strcmp(r->st->state, "waiting_data") != 0) {
        r->st->state = "waiting_data";
        ge_ds m = {0};
        st_ds_printf(&m, "le récepteur de la chaîne %s n'émet pas", r->in->id);
        in_set_err(r, m.s ? m.s : "");
        ge_ds_free(&m);
    }
    timer_in(r->timer, 5000);
}

static void follow_cb(bsub *s, void *arg)
{
    in_rt *r = arg;
    uint64_t lagged;
    bframe *f;
    while ((f = bsub_pop(s, &lagged)) != nullptr || lagged) {
        timer_in(r->timer, 5000);
        if (lagged) {
            r->st->discarded_bytes += lagged;
            continue;
        }
        r->st->bytes += f->n;
        r->st->frames++;
        r->st->has_last_frame_ms = true;
        r->st->last_frame_ms = st_now_ms();
        r->st->has_last_frame_mono = true;
        r->st->last_frame_mono_ms = st_mono_ms();
        r->st->state = "receiving";
        in_set_err(r, nullptr);
        route_input(r->pr, r->idx, 0, f->p, f->n);
        bf_unref(f);
        if (r->follow != s) return;
    }
}

/* Canal d'une autre chaîne ; en quarantaine (st_secours.h), un canal où rien n'est jamais envoyé. */
static const char *source_de(const st_chaines *c, const char *id)
{
    for (size_t i = 0; i < c->n; i++)
        if (c->pipes[i].p->quarantaine && !strcmp(c->pipes[i].p->id, id)) return "";
    return id;
}

static void in_start(in_rt *r)
{
    st_chaines *c = r->pr->c;
    r->running = true;
    r->wait_ms = 2000;
    r->absent = false;
    if (r->in->kind == ST_IN_CHAIN) {
        r->phase = IN_FOLLOW;
        bcast *ch = raw_tx(c, source_de(c, r->in->id));
        r->follow = ch ? bsub_new(c->base, ch, follow_cb, r) : nullptr;
        event_assign(r->timer, c->base, -1, 0, follow_timeout, r);
        in_set_state(r, "waiting_data", nullptr);
        timer_in(r->timer, 5000);
        return;
    }
    event_assign(r->timer, c->base, -1, 0, in_timer_cb, r);
    /* Dans la boucle, comme une tâche tokio : les sorties sont abonnées avant la première lecture. */
    r->next = 0;
    timer_in(r->timer, 0);
}

static void in_stop(in_rt *r)
{
    in_close_session(r);
    bsub_free(r->follow);
    r->follow = nullptr;
    event_del(r->timer);
    r->running = false;
}

/* ---- route --------------------------------------------------------------------------------- */

static void pipe_deadline(pipe_rt *pr)
{
    int64_t d;
    if (st_router_deadline(pr->router, &d)) {
        int64_t w = d - st_now_ms();
        timer_in(pr->deadline, w > 0 ? (uint64_t)w : 0);
    } else {
        event_del(pr->deadline);
    }
}

static void note_switch(pipe_rt *pr, uint64_t before)
{
    if (pr->ps->switches == before) return;
    ge_ds m = {0};
    if (pr->ps->has_active_input)
        st_ds_printf(&m, "chaîne %s : bascule vers l'entrée Some(%zu)", pr->p->id, pr->ps->active_input);
    else
        st_ds_printf(&m, "chaîne %s : bascule vers l'entrée None", pr->p->id);
    warn("station_core", &m);
    ge_ds_free(&m);
}

static void route_input(pipe_rt *pr, size_t idx, uint64_t conn, const uint8_t *f, size_t n)
{
    uint64_t sw = pr->ps->switches;
    uint16_t t = gc_frame_msg_type(f, n);
    bool rx = st_input_role_of(&pr->p->inputs[idx]) == ST_ROLE_RECEIVER;
    if (pr->ins && pr->p->inputs[idx].kind == ST_IN_SERIAL && st_is_observation(t))
        pr->ins[idx].st->serial_observations = true;
    if (rx) st_rtcm_heard(&pr->seen, st_is_observation(t), (int64_t)mono_ms());
    int64_t mur = st_now_ms(), mono = (int64_t)mono_ms();
    if (!st_router_input_mono(pr->router, idx, conn, f, n, mur, mono)) fprintf(stderr, "WARN route : mémoire épuisée\n");
    if (rx) st_releve_pas(pr->releve, pr->router, pr->ps, mur, mono);
    if (rx && pr->ps->has_active_input && pr->ps->active_input == idx) st_rtcm_mark(&pr->seen.received, t);
    note_switch(pr, sw);
    pipe_deadline(pr);
}

/* ---- Blocage OSNMA en option (propre au C, st_osnma_bloc.h) -------------------------------------
 * Agit seulement sur la copie sortante vers un caster ou un hub (sortie « ntrip »), sur celle du caster
 * local, du serveur TCP et de la sortie série ; jamais sur les enregistrements, jamais sur le récepteur. Désactivé par défaut. */
static void osnma_gate_journal(pipe_rt *pr, int64_t now)
{
    uint64_t on, off;
    st_osnma_gate_events(&pr->og, &on, &off);
    pr->ps->osnma_blocked = pr->og.blocked;
    pr->ps->osnma_dropped_msgs = pr->og.dropped_msgs;
    pr->ps->osnma_rewritten_msgs = pr->og.rewritten_msgs;
    pr->ps->osnma_dropped_sats = pr->og.dropped_sats;
    for (int k = 0; k < 2; k++) {
        uint64_t m = k ? off : on;
        if (!m) continue;
        char sats[400], why[480];
        st_osnma_sats_text(m, sats, sizeof sats);
        snprintf(why, sizeof why, "%s : %s", k ? "satellites Galileo repris" : "satellites Galileo écartés de la copie sortante", sats);
        char title[160];
        snprintf(title, sizeof title, k ? "Blocage OSNMA levé sur la chaîne %s" : "Blocage OSNMA sur la chaîne %s", pr->p->id);
        fprintf(stderr, "%s %s\n", k ? "INFO" : "WARN", title);
        ge_ds at = {0};
        st_rfc3339(&at, now / 1000, (uint32_t)(now % 1000) * 1000000u);
        st_etats_record_event_at(pr->c->dir, "Station", k ? "good" : "warn", title, why,
                                 "option « bloquer » : seule la copie transmise est filtrée, rien n'est commandé au récepteur",
                                 k ? "" : "vérifier l'antenne et les alentours (brouillage, leurrage possible)", now, at.s ? at.s : "");
        ge_ds_free(&at);
    }
}

/* Une trame de la copie sortante : 1 = à envoyer (*p, *n ; possédé et à libérer si *own), 0 = rien. */
static int osnma_copie(pipe_rt *pr, uint8_t *p, size_t n, uint8_t **own, uint8_t **q, size_t *qn)
{
    *own = nullptr;
    *q = p;
    *qn = n;
    st_osnma_settings s;
    st_osnma_current(&s);
    if (!s.actif || !s.bloquer) {
        if (pr->og.blocked) {
            st_osnma_gate_release_all(&pr->og);
            osnma_gate_journal(pr, st_now_ms());
        }
        return 1;
    }
    const st_input_status *in = st_osnma_input_of(pr->ps);
    int64_t now = st_now_ms();
    uint8_t *o = nullptr;
    size_t on = 0;
    int r = st_osnma_gate_frame(&pr->og, p, n, in ? &in->osnma : nullptr, &s, now, &o, &on);
    osnma_gate_journal(pr, now);
    if (r == ST_GATE_DROPPED) return 0;
    if (r == ST_GATE_REWRITTEN) {
        *own = *q = o;
        *qn = on;
    }
    return 1; /* PASS, ou mémoire épuisée : la trame passe telle quelle (on ne coupe pas pour une panne) */
}

/* Mesures seulement : ni position, ni antenne, ni éphéméride (types MSM 1 à 7). */
static bool type_observation(uint16_t t)
{
    return st_is_observation(t) && (t < 1071 || (t % 10 >= 1 && t % 10 <= 7));
}

/* Le récepteur peut continuer à émettre sans voir de satellite. Seule l'horloge de
 * surveillance de la chaîne dépend de ce contrôle, jamais la transmission des trames. */
static bool observation_utile(uint16_t t, const uint8_t *f, size_t n)
{
    if (!type_observation(t)) return false;
    size_t off, len;
    gc_frame_payload(f, n, &off, &len);
    if (t >= 1071) {
        gc_msm_header h;
        return gc_decode_msm_header(f + off, len, &h) == GC_OK && h.n_satellites > 0;
    }
    /* Type, station, époque GPS (30 bits) ou GLONASS (27), synchronisation, puis 5 bits de comptage. */
    gc_bitreader r;
    gc_br_init(&r, f + off, len);
    uint64_t satellites;
    return gc_br_skip(&r, 12 + 12 + (t <= 1004 ? 30 : 27) + 1) && gc_br_u(&r, 5, &satellites) && satellites > 0;
}

static bcast *destination(out_rt *o)
{
    return o->adapted.cap ? &o->adapted : &o->pr->btx;
}

/* Le caster local a un flux commun à ses rovers. Pour une source, conserver
 * les types d'origine tant que les filtres de la destination n'ont pas joué. */
static void dispatch(void *arg, const uint8_t *f, size_t n, const void *source)
{
    out_rt *o = arg;
    gc_frame compact;
    if (o->o->kind == ST_OUT_NTRIP_CASTER && (o->o->msm_profile & 1) && st_to_msm4(f, n, &compact)) {
        f = compact.raw;
        n = compact.len;
    }
    if (o->table) {
        /* Évaluer la copie sortante, y compris sans rover. Une copie de la
         * porte évite de changer la décision appliquée aux connexions. */
        st_osnma_gate gate = o->pr->og;
        st_osnma_settings settings;
        st_osnma_current(&settings);
        const st_input_status *in = st_osnma_input_of(o->pr->ps);
        uint8_t *copy = nullptr;
        size_t len = 0;
        int decision = ST_GATE_PASS;
        if (settings.actif && settings.bloquer)
            decision = st_osnma_gate_frame(&gate, f, n, in ? &in->osnma : nullptr, &settings,
                                           st_now_ms(), &copy, &len);
        if (decision != ST_GATE_DROPPED)
            st_table_note(o->table, copy ? copy : f, copy ? len : n, mono_ms(), source);
        free(copy);
    }
    bcast_send(&o->adapted, f, n, source);
}

static void rate_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    out_rt *o = arg;
    st_rate_flush(o->rate, dispatch, o);
}

static void adapt(out_rt *o, const uint8_t *f, size_t n, const st_station_rewrite *source)
{
    if (!o->rate) {
        dispatch(o, f, n, source);
        return;
    }
    uint64_t now = mono_ms();
    st_rate_feed(o->rate, f, n, now, source, dispatch, o);
    if (o->rate->count) timer_in(o->rate_timer, ST_FIN_MS - (now - o->rate->since));
    else event_del(o->rate_timer);
}

static void route_emit(void *arg, const uint8_t *f, size_t n)
{
    pipe_rt *pr = arg;
    /* La réécriture peut avoir changé le type sur le fil (1005 en 1006 avec hauteur). */
    uint16_t t = gc_frame_msg_type(f, n);
    int64_t now = (int64_t)mono_ms();
    st_rtcm_mark(&pr->produced, t);
    if (pr->capture) st_capture_frame(pr->capture, (uint64_t)now, pr->ps->switches, f, n);
    st_rtcm_made(&pr->seen, t, now);
    if (observation_utile(t, f, n)) {
        pr->ps->has_last_obs_mono = true;
        pr->ps->last_obs_mono_ms = now;
    }
    bcast_send(&pr->btx, f, n, st_mode_herite() ? nullptr : st_router_voisine(pr->router));
    for (size_t j = 0; j < pr->p->n_outputs; j++)
        if (pr->outs[j].adapted.cap) adapt(pr->outs + j, f, n, st_router_voisine(pr->router));
}
static void route_raw(void *arg, const uint8_t *f, size_t n)
{
    pipe_rt *pr = arg;
    if (pr->raw) bcast_send(pr->raw, f, n, nullptr);
}

static void enreg_maj(out_rt *o);

/* Servir l'échéance la plus ancienne, même si plusieurs casters restent muets. */
static void check_next(st_chaines *c, uint64_t now)
{
    if (c->rover.active || now < c->next_scan || c->stopping) return;
    c->next_scan = now + 500;
    out_rt *next = nullptr;
    for (size_t i = 0; i < c->n; i++) {
        pipe_rt *p = c->pipes + i;
        for (size_t j = 0; p->outs && j < p->p->n_outputs; j++) {
            out_rt *o = p->outs + j;
            if (o->conn && o->sample && o->sample->cursor && o->sample->next <= now &&
                (!next || next->sample->next > o->sample->next)) next = o;
        }
    }
    if (next)
        st_rover_start(&c->rover, next->sample, c->base, &next->ep, next->o->mountpoint,
                       next->mode == ST_NTRIP_SOURCE_V1, now);
}

static void tick_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    pipe_rt *pr = arg;
    uint64_t sw = pr->ps->switches;
    if (pr->capture) st_capture_tick(pr->capture, mono_ms());
    if (pr->c->sampling) check_next(pr->c, mono_ms());
    int64_t mur = st_now_ms(), mono = (int64_t)mono_ms();
    if (!st_router_tick_mono(pr->router, mur, mono)) fprintf(stderr, "WARN route : mémoire épuisée\n");
    st_releve_pas(pr->releve, pr->router, pr->ps, mur, mono);
    if (pr->imu) st_imu_poll(pr->imu, mono_ms());
    note_switch(pr, sw);
    pipe_deadline(pr);
    for (size_t j = 0; pr->outs && j < pr->p->n_outputs; j++) enreg_maj(&pr->outs[j]);
}

static void deadline_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    pipe_rt *pr = arg;
    if (!st_router_timeout(pr->router, st_now_ms())) fprintf(stderr, "WARN route : mémoire épuisée\n");
    pipe_deadline(pr);
}

static void comp_cb(bsub *s, void *arg)
{
    pipe_rt *pr = arg;
    uint64_t lagged;
    bframe *f;
    while ((f = bsub_pop(s, &lagged)) != nullptr || lagged) {
        if (!f) continue;
        if (!st_router_other(pr->router, f->p, f->n, st_now_ms())) fprintf(stderr, "WARN route : mémoire épuisée\n");
        bf_unref(f);
        pipe_deadline(pr);
    }
}

static void sq_cb(bsub *s, void *arg)
{
    pipe_rt *pr = arg;
    uint64_t lagged;
    bframe *f;
    while ((f = bsub_pop(s, &lagged)) != nullptr || lagged) {
        if (!f) continue;
        if (pr->sq && !st_sigqual_task_frame(pr->sq, f->p, f->n)) fprintf(stderr, "WARN sigqual : mémoire épuisée\n");
        bf_unref(f);
    }
}

/* ---- sorties : écrivain commun ------------------------------------------------------------- */

static void client_free(client *k);

/* Une référence ou une éphéméride ne rajeunit pas les observations.
 * Un serveur peut avoir plusieurs clients : dernière écriture sur la sortie,
 * pas une garantie pour chacun des rovers. Pas de date GPS ou murale. */
static void observation_written(out_rt *o, uint16_t type)
{
    if (!type) return; /* Aucun type lu, ou écriture écartée. */
    const uint64_t now = mono_ms();
    o->last_rtcm_mono = now;
    o->wrote_rtcm = true;
    if (type_observation(type)) {
        o->last_obs_mono = now;
        o->wrote_obs = true;
        st_releve_ecrit(o->pr->releve, o->idx, (int64_t)now);
    }
}

static void out_count(out_rt *o, size_t n)
{
    o->st->bytes_sent += n;
    o->st->frames_sent++;
}

/* ---- fraîcheur des sorties réseau (propre au C, constat N1) ------------------------------- */

/* Ce que le noyau garde au plus sans l'avoir envoyé, par connexion sortante (TCP_NOTSENT_LOWAT ;
 * avec TLS, borne du tampon chiffré en attente) : 1 Kio, soit moins de 2 s du flux d'une base
 * (≈ 0,5 à 5 ko/s). Le reste attend dans la file de la Station, où il est daté et contrôlé. */
#define NOTSENT_LOWAT 1024

/* Âge maximal en vigueur (réglage relu à chaque contrôle). */
static uint64_t max_age_of(const st_chaines *c)
{
    uint64_t v = c->opts.max_age_ms ? c->opts.max_age_ms(c->opts.max_age_arg) : 0;
    return st_chaines_max_age_ok(v) ? v : ST_CHAINES_MAX_AGE_MS;
}

/* TCP_NODELAY en plus (déjà posé sur les connexions sortantes) : sans lui, l'algorithme de Nagle
 * retiendrait une trame en attendant l'accusé de la précédente, et ce qui est retenu compte dans la
 * limite ci-dessus. */
static void out_limit_send(struct bufferevent *bev)
{
    int fd = (int)bufferevent_getfd(bev);
    int lowat = NOTSENT_LOWAT, one = 1;
    if (fd >= 0) {
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof lowat);
    }
    struct bufferevent *u = bufferevent_get_underlying(bev);
    if (u) bufferevent_setwatermark(u, EV_WRITE, 0, NOTSENT_LOWAT);
}

/* Coupure par RST (SO_LINGER nul) : le pair jette ce qu'il n'a pas encore lu, au lieu de délivrer
 * des données périmées après la reprise. */
static void out_abort(struct bufferevent *bev)
{
    int fd = (int)bufferevent_getfd(bev);
    struct linger l = {.l_onoff = 1, .l_linger = 0};
    if (fd >= 0) (void)setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof l);
}

/* Octets acquittés par la destination parmi ceux confiés au noyau (TIOCOUTQ : octets non acquittés,
 * envoyés ou non). Avec TLS, les octets du noyau sont chiffrés, un peu plus nombreux que ceux comptés
 * ici : l'âge calculé est alors un peu surestimé, jamais sous-estimé. */
static uint64_t fresh_acked_bytes(const fresh *f, struct bufferevent *bev)
{
    int fd = bev ? (int)bufferevent_getfd(bev) : -1, q = 0;
    if (fd < 0 || ioctl(fd, TIOCOUTQ, &q) != 0 || q < 0) q = 0;
    return f->handed > (uint64_t)q ? f->handed - (uint64_t)q : 0;
}

/* Date de la plus vieille trame confiée au noyau et pas encore acquittée ; 0 si aucune. */
static uint64_t fresh_unacked(const fresh *f, struct bufferevent *bev)
{
    if (!f->rn) return 0;
    uint64_t acked = fresh_acked_bytes(f, bev);
    for (size_t k = 0; k < f->rn; k++) {
        const fresh_mark *m = &f->ring[(f->rh + k) % FRESH_RING];
        if (m->end > acked) return m->t;
    }
    return 0;
}

/* Oublie les trames acquittées. */
static void fresh_acked(fresh *f, struct bufferevent *bev)
{
    if (!f->rn) return;
    uint64_t acked = fresh_acked_bytes(f, bev);
    while (f->rn && f->ring[f->rh].end <= acked) {
        f->rh = (f->rh + 1) % FRESH_RING;
        f->rn--;
    }
}

/* Âge de la plus vieille donnée pas encore reçue par la destination : file, trame en cours
 * d'écriture, octets confiés au noyau et non acquittés. */
static uint64_t fresh_pending(const fresh *f, const bsub *s, struct bufferevent *bev, bool writing, uint64_t now)
{
    uint64_t t = fresh_unacked(f, bev), h;
    if (!t) t = UINT64_MAX;
    if (writing && f->cur_t && f->cur_t < t) t = f->cur_t;
    if (bsub_oldest(s, &h) && h < t) t = h;
    return t == UINT64_MAX || t > now ? 0 : now - t;
}

/* Trame confiée au tampon de sortie : `len` octets ajoutés (0 : déjà pris par TLS), `n` octets à
 * compter ; une trame donnée à moins de la moitié de l'âge maximal met fin à l'épisode de retard. */
static void fresh_write(fresh *f, uint64_t t, size_t len, size_t n, uint64_t now, uint64_t max)
{
    f->cur_t = t;
    f->cur_n = len ? len : n;
    if (now - t <= max / 2) f->late_since = 0;
}

/* Trame en cours entièrement confiée au noyau : marquée (fin, date) jusqu'à son acquittement. Si
 * les marques sont pleines, la dernière s'étend (sa date, plus vieille, est gardée). */
static void fresh_handed(fresh *f)
{
    if (!f->cur_t) return;
    f->handed += f->cur_n;
    if (f->rn == FRESH_RING)
        f->ring[(f->rh + f->rn - 1) % FRESH_RING].end = f->handed;
    else
        f->ring[(f->rh + f->rn++) % FRESH_RING] = (fresh_mark){.end = f->handed, .t = f->cur_t};
    f->cur_t = 0;
    f->cur_n = 0;
}

/* Contrôle : écarte de la file les trames de plus de `max` ms. *dropped : trames écartées ;
 * *started : début d'un épisode de retard. Vrai si la connexion est à couper : retard qui dure depuis
 * `max` ms, ou donnée de plus de `max` ms déjà sortie de la file (en cours d'écriture ou confiée au système). */
static bool fresh_check(fresh *f, bsub *s, struct bufferevent *bev, bool writing, uint64_t now, uint64_t max,
                        uint64_t *dropped, bool *started)
{
    uint64_t n = now > max ? bsub_drop_before(s, now - max) : 0;
    fresh_acked(f, bev);
    *dropped = n;
    *started = n && !f->late_since;
    if (*started) f->late_since = now;
    uint64_t h, u = fresh_unacked(f, bev);
    /* tout est arrivé (rien en cours, file vide, tout acquitté) : la destination a rattrapé le flux */
    if (!n && !writing && !u && !bsub_oldest(s, &h)) f->late_since = 0;
    if ((writing && f->cur_t && now - f->cur_t > max) || (u && now - u > max)) {
        if (!f->late_since) f->late_since = now;
        return true;
    }
    return f->late_since && now - f->late_since >= max;
}

/* Prochaine échéance : la plus vieille donnée atteint `max` (trame à écarter, ou coupure si elle
 * est déjà en partie partie), ou la coupure si le retard dure. Une échéance atteinte depuis le dernier
 * fresh_check demande un réveil dès la prochaine milliseconde. */
static void fresh_arm(fresh *f, const bsub *s, struct bufferevent *bev, bool writing, uint64_t now, uint64_t max)
{
    uint64_t due = UINT64_MAX, h, u = fresh_unacked(f, bev);
    if (writing && f->cur_t) due = f->cur_t + max + 1;
    if (u && u + max + 1 < due) due = u + max + 1;
    if (bsub_oldest(s, &h) && h + max + 1 < due) due = h + max + 1;
    if (f->late_since && f->late_since + max < due) due = f->late_since + max;
    if (due == UINT64_MAX) {
        event_del(f->ev);
        return;
    }
    timer_in(f->ev, due > now ? due - now : 1);
}

static void fresh_reset(fresh *f)
{
    struct event *ev = f->ev;
    *f = (fresh){.ev = ev};
    if (ev) event_del(ev);
}

/* Trames écartées pour retard : comptées ; le début d'un épisode est noté au journal. */
static void out_stale(out_rt *o, uint64_t n, bool started, const char *who)
{
    if (ckd_add(&o->stale_frames, o->stale_frames, n)) o->stale_frames = UINT64_MAX;
    if (!started) return;
    ge_ds w = {0};
    st_ds_printf(&w, "%s : destination en retard, données de plus de %llu s écartées", who,
                 (unsigned long long)(max_age_of(o->pr->c) / 1000));
    warn("station_core::output", &w);
    ge_ds_free(&w);
}

/* ---- source NTRIP ------------------------------------------------------------------------- */

static void src_wait(out_rt *o);
static void src_backoff(out_rt *o, st_cause cause);
static void src_connected(void *arg, st_ntrip_conn *c, st_ntrip_err *e);
static void src_pump(out_rt *o);

static void src_end_session(out_rt *o, const char *end)
{
    event_del(o->wtimer);
    event_del(o->idle);
    fresh_reset(&o->fr);
    st_ntrip_conn_free(o->conn);
    o->conn = nullptr;
    if (o->sample) {
        if (o->pr->c->rover.active == o->sample) st_rover_stop(&o->pr->c->rover);
        uint64_t next = o->sample->next;
        *o->sample = (st_sample){.next = next};
    }
    if (o->writing) st_rtcm_missed(&o->rtcm, o->rtcm.current, ST_RTCM_FAILED);
    o->writing = false;
    o->st->has_connected_since_ms = false;
    out_set_err(o, end);
    ge_ds w = {0};
    st_ds_printf(&w, "source %s:%u/%s : %s", o->o->host, (unsigned)o->o->port, o->o->mountpoint, end);
    warn("station_core::output", &w);
    ge_ds_free(&w);
    uint64_t now = mono_ms();
    /* Plusieurs tentatives sans observation utile font partie de la même reprise. */
    if (!o->reprise.attend) {
        o->reprise = (src_mesure){.phase = SRC_RECONNEXION, .attend = true, .debut = now};
    }
    uint64_t el = now - o->since;
    st_backoff_session_ended(&o->bo, (st_dur){.secs = el / 1000, .nanos = (uint32_t)(el % 1000) * 1000000u});
    src_backoff(o, ST_CAUSE_DISCONNECT);
}

static void src_backoff(out_rt *o, st_cause cause)
{
    bsub_free(o->sub);
    o->sub = nullptr;
    uint32_t r32 = 0;
    (void)RAND_bytes((unsigned char *)&r32, sizeof r32);
    double jitter = 0.5 + 0.5 * ((double)r32 / 4294967295.0);
    st_backoff_decision d = st_backoff_next(&o->bo, cause, jitter);
    o->st->state = cause == ST_CAUSE_CONFLICT       ? "conflict"
                   : cause == ST_CAUSE_UNAUTHORIZED ? "auth_refused"
                   : cause == ST_CAUSE_NOT_FOUND    ? "not_found"
                                                    : "retry";
    uint64_t ms = d.wait.secs * 1000u + d.wait.nanos / 1000000u;
    o->st->has_next_retry_ms = true;
    o->st->next_retry_ms = st_now_ms() + (int64_t)ms;
    o->st->conflict_hint = d.conflict_hint;
    if (d.conflict_hint) {
        ge_ds w = {0};
        st_ds_printf(&w,
                     "%s : refus 409 depuis plus de 75 s, une autre machine alimente sans doute ce point de montage",
                     o->o->mountpoint);
        warn("station_core::output", &w);
        ge_ds_free(&w);
    }
    timer_in(o->timer, ms);
}

static void src_timer(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    src_wait(arg);
}

static void src_wtimeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    out_rt *o = arg;
    /* RST (propre au C, constat N1) : le caster ne délivre pas ce qu'il garde encore */
    if (o->conn) out_abort(st_ntrip_conn_bev(o->conn));
    src_end_session(o, "écriture bloquée depuis 15 s");
}

static void src_idle(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    out_rt *o = arg;
    src_end_session(o, "plus de données à envoyer depuis 30 s");
    o->idled = true;
}

static void src_write(out_rt *o, const uint8_t *p, size_t n, uint64_t t)
{
    gc_frame compact;
    if ((o->o->msm_profile & 1) && st_to_msm4(p, n, &compact)) {
        p = compact.raw;
        n = compact.len;
    }
    event_del(o->idle);
    o->rtcm.current = gc_frame_msg_type(p, n);
    struct evbuffer *ob = bufferevent_get_output(st_ntrip_conn_bev(o->conn));
    size_t before = evbuffer_get_length(ob);
    if (!st_ntrip_conn_send(o->conn, p, n)) {
        st_rtcm_missed(&o->rtcm, o->rtcm.current, ST_RTCM_FAILED);
        src_end_session(o, "coupure : Cannot allocate memory (os error 12)");
        return;
    }
    if (o->sample) st_sample_sent(o->sample, p, n);
    size_t after = evbuffer_get_length(ob);
    fresh_write(&o->fr, t, after > before ? after - before : 0, n, mono_ms(), max_age_of(o->pr->c));
    o->writing = true;
    o->cur = n;
    o->reprise.observation_en_cours = o->reprise.attend && observation_utile(o->rtcm.current, p, n);
    timer_in(o->wtimer, WRITE_TIMEOUT_MS);
}

/* Contrôle de fraîcheur d'une source NTRIP reliée ; vrai si la session a été coupée. */
static bool src_fresh(out_rt *o)
{
    uint64_t now = mono_ms(), max = max_age_of(o->pr->c), n;
    bool started;
    bool cut = fresh_check(&o->fr, o->sub, st_ntrip_conn_bev(o->conn), o->writing, now, max, &n, &started);
    if (n || cut) {
        ge_ds who = {0};
        st_ds_printf(&who, "source %s:%u/%s", o->o->host, (unsigned)o->o->port, o->o->mountpoint);
        if (n) out_stale(o, n, started, who.s ? who.s : "");
        ge_ds_free(&who);
    }
    if (!cut) return false;
    if (ckd_add(&o->late_cuts, o->late_cuts, 1)) o->late_cuts = UINT64_MAX;
    out_abort(st_ntrip_conn_bev(o->conn));
    ge_ds m = {0};
    st_ds_printf(&m, "destination trop lente : données en retard de plus de %llu s, session coupée puis reprise",
                 (unsigned long long)(max / 1000));
    src_end_session(o, m.s ? m.s : "destination trop lente");
    ge_ds_free(&m);
    return true;
}

static void src_fresh_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    src_pump(arg);
}

static void src_event(void *arg)
{
    out_rt *o = arg;
    int e;
    if (o->conn && st_ntrip_conn_failed(o->conn, &e)) {
        ge_ds t = {0};
        ge_ds_cat(&t, "coupure : ");
        if (e)
            st_io_text(&t, e);
        else
            st_io_text(&t, EPIPE);
        src_end_session(o, t.s ? t.s : "");
        ge_ds_free(&t);
    }
}

static void src_drained(void *arg)
{
    out_rt *o = arg;
    if (!o->conn || !o->writing) return;
    /* L'écrivain ne confie qu'une trame à la fois au tampon, en-tête NTRIP compris. */
    size_t left = evbuffer_get_length(bufferevent_get_output(st_ntrip_conn_bev(o->conn)));
    uint64_t now = mono_ms();
    if (!st_rtcm_drained(&o->rtcm, &o->writing, left, st_now_ms(), (int64_t)now)) return;
    if (o->reprise.attend && o->reprise.observation_en_cours && now >= o->reprise.debut) {
        o->reprise.delai = now - o->reprise.debut;
        o->reprise.attend = false;
    }
    observation_written(o, o->rtcm.current);
    fresh_handed(&o->fr);
    event_del(o->wtimer);
    out_count(o, o->cur);
    timer_in(o->idle, IDLE_DISCONNECT_MS);
    src_pump(o);
}

/* Avant le premier envoi de la session seulement. Déplacer une référence
 * déjà en file ou en ajouter une copie, sans évincer de trame en attente.
 * Le chemin ordinaire applique les filtres et la correction d'antenne. */
static void prime_references(pipe_rt *pr, bsub *s)
{
    if (!s || st_mode_herite()) return;
    int64_t now = st_now_ms();
    bool borrowed;
    st_router_prime(pr->router, now);
    const st_station_rewrite *st = st_router_station(pr->router, &borrowed);
    for (size_t j = ST_REFERENCES; j > 0; j--) {
        const gc_frame *ref = st_router_reference(pr->router, j - 1, now);
        if (!ref) continue;
        size_t cap = s->ch->cap;
        bframe *f = nullptr;
        for (size_t i = 0; i < s->len; i++) {
            bframe *q = s->q[(s->head + i) % cap];
            if (q->n != ref->len || memcmp(q->p, ref->raw, q->n)) continue;
            f = q;
            for (; i; i--) s->q[(s->head + i) % cap] = s->q[(s->head + i - 1) % cap];
            break;
        }
        if (!f) {
            if (s->len == cap) continue;
            f = malloc(sizeof *f + ref->len);
            if (!f) continue;
            f->n = ref->len;
            f->refs = 1;
            f->voisine = borrowed ? st : nullptr;
            f->t = mono_ms();
            memcpy(f->p, ref->raw, ref->len);
            s->head = (s->head + cap - 1) % cap;
            s->len++;
        }
        s->q[s->head] = f;
    }
    if (s->len) event_active(s->ev, EV_TIMEOUT, 0);
}

static void src_pump(out_rt *o)
{
    if (!o->conn || !o->sub) return;
    if (src_fresh(o)) return;
    uint64_t lagged;
    bframe *f;
    while (!o->writing && ((f = bsub_pop(o->sub, &lagged)) != nullptr || lagged)) {
        timer_in(o->idle, IDLE_DISCONNECT_MS);
        if (lagged) {
            o->st->lagged_frames += lagged;
            continue;
        }
        uint8_t *sh = nullptr;
        size_t sn = 0;
        uint64_t ft = f->t;
        int k = st_shaper_from(&o->shaper, f->voisine, f->p, f->n, &sh, &sn);
        bf_unref(f);
        if (k != 1) continue;
        uint8_t *own, *q;
        size_t qn;
        if (!osnma_copie(o->pr, sh, sn, &own, &q, &qn)) {
            st_rtcm_missed(&o->rtcm, gc_frame_msg_type(sh, sn), ST_RTCM_OSNMA);
            free(sh);
            continue;
        }
        src_write(o, q, qn, ft);
        free(own);
        free(sh);
        if (!o->conn) return; /* session terminée (mémoire) */
    }
    fresh_arm(&o->fr, o->sub, st_ntrip_conn_bev(o->conn), o->writing, mono_ms(), max_age_of(o->pr->c));
}

static void src_sub_cb(bsub *s, void *arg)
{
    out_rt *o = arg;
    (void)s;
    if (o->conn) {
        src_pump(o);
        return;
    }
    if (o->open || o->first) return;
    if (o->prime) {
        o->prime = false;
        prime_references(o->pr, o->sub);
    }
    /* `first_frame` : la première trame que le Shaper laisse passer. */
    uint64_t lagged;
    bframe *f;
    while ((f = bsub_pop(o->sub, &lagged)) != nullptr || lagged) {
        if (!f) continue;
        uint8_t *sh = nullptr;
        size_t sn = 0;
        uint64_t ft = f->t;
        int k = st_shaper_from(&o->shaper, f->voisine, f->p, f->n, &sh, &sn);
        bf_unref(f);
        if (k != 1) continue;
        uint8_t *own, *q;
        size_t qn;
        if (!osnma_copie(o->pr, sh, sn, &own, &q, &qn)) {
            st_rtcm_missed(&o->rtcm, gc_frame_msg_type(sh, sn), ST_RTCM_OSNMA);
            free(sh);
            continue;
        }
        if (own) {
            free(sh);
            sh = own;
            sn = qn;
        }
        o->first = sh;
        o->first_n = sn;
        o->first_t = ft;
        break;
    }
    if (!o->first) return;
    o->st->state = "connecting";
    o->open = st_ntrip_connect(o->pr->c->base, &o->ep, o->o->mountpoint, o->mode, src_connected, o);
    if (!o->open) {
        st_rtcm_missed(&o->rtcm, gc_frame_msg_type(o->first, o->first_n), ST_RTCM_FAILED);
        free(o->first);
        o->first = nullptr;
        o->idled = false;
        out_set_err(o, "Cannot allocate memory (os error 12)");
        src_backoff(o, ST_CAUSE_DISCONNECT);
    }
}

static void src_connected(void *arg, st_ntrip_conn *c, st_ntrip_err *e)
{
    out_rt *o = arg;
    o->open = nullptr;
    o->idled = false;
    uint8_t *first = o->first;
    size_t fn = o->first_n;
    o->first = nullptr;
    if (!c) {
        out_set_err(o, e->text.s ? e->text.s : "");
        st_rtcm_missed(&o->rtcm, gc_frame_msg_type(first, fn), ST_RTCM_FAILED);
        free(first);
        src_backoff(o, st_backoff_classify(e->kind, e->detail.s ? e->detail.s : ""));
        return;
    }
    o->conn = c;
    o->since = mono_ms();
    o->st->state = "connected";
    o->st->has_connected_since_ms = true;
    o->st->connected_since_ms = st_now_ms();
    o->st->sessions++;
    o->st->conflict_hint = false;
    out_set_err(o, nullptr);
    ge_ds m = {0};
    st_ds_printf(&m, "source %s:%u/%s reliée", o->o->host, (unsigned)o->o->port, o->o->mountpoint);
    info(m.s ? m.s : "");
    ge_ds_free(&m);
    st_ntrip_conn_watch(c, src_event, src_drained, o);
    out_limit_send(st_ntrip_conn_bev(c));
    uint64_t now = mono_ms(), max = max_age_of(o->pr->c);
    if (now - o->first_t > max) {
        /* connexion lente à s'établir : la première trame est périmée, jamais envoyée */
        st_rtcm_missed(&o->rtcm, gc_frame_msg_type(first, fn), ST_RTCM_FAILED);
        free(first);
        if (ckd_add(&o->stale_frames, o->stale_frames, 1)) o->stale_frames = UINT64_MAX;
        timer_in(o->idle, IDLE_DISCONNECT_MS);
        src_pump(o);
        return;
    }
    src_write(o, first, fn, o->first_t);
    free(first);
    src_pump(o); /* Armer l'échéance de fraîcheur dès la première écriture. */
}

static void src_wait(out_rt *o)
{
    o->prime = true;
    o->st->state = "waiting_data";
    o->st->has_next_retry_ms = false;
    o->sub = bsub_new(o->pr->c->base, destination(o), src_sub_cb, o);
    const st_shaper *sh = &o->shaper;
    if (o->sub && !st_mode_herite() && st_fin_filter(sh->drop, sh->nd, sh->keep, sh->nk)) {
        o->sub->release = evtimer_new(o->pr->c->base, release_cb, o->sub);
        o->sub->tail_wait = ST_FIN_MS + (o->pr->p->has_complete ? ST_COMPLETE_HOLD_MS : 0);
        if (o->sub->release) o->sub->filter = sh;
    }
}

static void src_start(out_rt *o)
{
    st_chaines *c = o->pr->c;
    const st_output *out = o->o;
    const st_pipeline *p = o->pr->p;
    if (!st_shaper_init(&o->shaper, out->drop_types, out->n_drop, out->keep_types, out->n_keep,
                        out->antenna == ST_ANT_NULL, p->has_station ? &p->station : nullptr)) {
        out_set_err(o, "Cannot allocate memory (os error 12)");
        o->st->state = "error";
        return;
    }
    o->has_shaper = true;
    ge_ds e = {0};
    int k = out->tls ? st_tls_ca(c->dir, out->ca_file, &o->ca, &e) : 0;
    if (k < 0) {
        o->st->state = "error";
        out_set_err(o, e.s ? e.s : "");
        ge_ds_free(&e);
        return;
    }
    int s = st_secret_load(&out->secret, c->dir, &o->pw, &e);
    if (s < 0) {
        o->st->state = "error";
        out_set_err(o, e.s ? e.s : "");
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    if (s == 1) {
        /* `source_user(user, mountpoint)` */
        ge_sv u = ge_sv_trim(ge_sv_cstr(out->user ? out->user : ""));
        o->user = st_strdup(out->user && u.n ? out->user : out->mountpoint);
    }
    o->ep = (st_ntrip_ep){.host = out->host,
                          .port = out->port,
                          .user = s == 1 ? o->user : nullptr,
                          .password = s == 1 ? (o->pw.s ? o->pw.s : "") : nullptr,
                          .agent = AGENT,
                          .tls = out->tls,
                          .ca_pem = k == 1 ? (const uint8_t *)o->ca.s : nullptr,
                          .ca_len = o->ca.len};
    o->mode = out->version == 1 ? ST_NTRIP_SOURCE_V1 : ST_NTRIP_SOURCE_V2;
    if (out->rover_check) {
        o->sample = calloc(1, sizeof *o->sample);
        if (o->sample) c->sampling = true;
    }
    st_backoff_init(&o->bo);
    event_assign(o->timer, c->base, -1, 0, src_timer, o);
    event_assign(o->wtimer, c->base, -1, 0, src_wtimeout, o);
    event_assign(o->idle, c->base, -1, 0, src_idle, o);
    o->reprise = (src_mesure){.phase = SRC_DEMARRAGE, .attend = true, .debut = mono_ms()};
    src_wait(o);
}

/* ---- serveur TCP et caster local ---------------------------------------------------------- */

static void cl_pump(client *k);
static void cl_sub_cb(bsub *s, void *arg);

static void client_free(client *k)
{
    out_rt *o = k->o;
    if (k->prev)
        k->prev->next = k->next;
    else
        o->clients = k->next;
    if (k->next) k->next->prev = k->prev;
    if (k->permit) o->pending--;
    if (k->place) {
        o->n_clients--;
        if (k->phase == 2) o->st->clients--;
        if (k->lc) {
            ge_ds m = {0};
            st_ds_printf(&m, "caster local %s : rover %s parti", o->o->listen, k->peer);
            info(m.s ? m.s : "");
            ge_ds_free(&m);
        }
    }
    bsub_free(k->sub);
    if (k->bev) bufferevent_free(k->bev);
    if (k->t) event_free(k->t);
    if (k->fr.ev) event_free(k->fr.ev);
    ge_ds_free(&k->head);
    free(k);
}

static void cl_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    client *k = arg;
    /* écriture bloquée en plein flux : RST (propre au C, constat N1), le client ne lit rien de périmé */
    if (k->phase == 2 && k->bev) out_abort(k->bev);
    client_free(k);
}

static void cl_write_done(struct bufferevent *bev, void *arg)
{
    (void)bev;
    client *k = arg;
    if (!k->writing) return;
    k->writing = false;
    event_del(k->t);
    if (k->phase == 1) {
        /* réponse 200 partie : le client entre en flux */
        out_rt *o = k->o;
        k->phase = 2;
        o->st->clients++;
        o->st->sessions++;
        k->since_ms = st_now_ms();
        ge_ds m = {0};
        st_ds_printf(&m, "caster local %s : rover %s sur %s (NTRIP %s)", o->o->listen, k->peer, o->o->mountpoint,
                     k->v2 ? "2" : "1");
        info(m.s ? m.s : "");
        ge_ds_free(&m);
        k->sub = bsub_new(o->pr->c->base, destination(o), cl_sub_cb, k);
        if (!k->sub) {
            client_free(k);
            return;
        }
        prime_references(o->pr, k->sub);
        return;
    }
    if (k->phase == 3) {
        client_free(k);
        return;
    }
    observation_written(k->o, k->pending_type);
    /* Un autre client du même caster peut avoir une file différente. */
    if (k->lc && type_observation(k->pending_type)) {
        k->wrote_obs = true;
        k->last_obs_mono = k->o->last_obs_mono;
    }
    fresh_handed(&k->fr);
    out_count(k->o, k->cur);
    cl_pump(k);
}

static void cl_event(struct bufferevent *bev, short what, void *arg)
{
    (void)bev;
    (void)what;
    client_free(arg);
}

/* Ce que le rover envoie (GGA) est lu : la dernière phrase GGA d'un rover du caster local est
 * gardée en mémoire (page Vigie, propre au C), le reste est jeté ; une fin termine la session. */
static void cl_read_ignore(struct bufferevent *bev, void *arg)
{
    client *k = arg;
    struct evbuffer *in = bufferevent_get_input(bev);
    if (k && k->lc && k->phase == 2) {
        uint8_t buf[512];
        int r;
        while ((r = evbuffer_remove(in, buf, sizeof buf)) > 0)
            if (st_rover_gga_feed(&k->gga, buf, (size_t)r)) k->gga_ms = st_now_ms();
        return;
    }
    (void)evbuffer_drain(in, evbuffer_get_length(in));
}

/* Contrôle de fraîcheur d'un client en flux ; vrai si le client a été coupé (libéré). */
static bool cl_fresh(client *k)
{
    out_rt *o = k->o;
    uint64_t now = mono_ms(), max = max_age_of(o->pr->c), n;
    bool started;
    bool cut = fresh_check(&k->fr, k->sub, k->bev, k->writing, now, max, &n, &started);
    if (n || cut) {
        ge_ds who = {0};
        st_ds_printf(&who, "%s %s : client %s", k->lc ? "caster local" : "serveur tcp", o->o->listen, k->peer);
        if (n) out_stale(o, n, started, who.s ? who.s : "");
        if (cut) {
            if (ckd_add(&o->late_cuts, o->late_cuts, 1)) o->late_cuts = UINT64_MAX;
            ge_ds w = {0};
            st_ds_printf(&w, "%s : client trop lent, données en retard de plus de %llu s, client coupé", who.s ? who.s : "",
                         (unsigned long long)(max / 1000));
            warn(k->lc ? "station_core::localcaster" : "station_core::output", &w);
            ge_ds_free(&w);
        }
        ge_ds_free(&who);
    }
    if (!cut) return false;
    out_abort(k->bev);
    client_free(k);
    return true;
}

static void cl_fresh_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    cl_pump(arg);
}

static void cl_pump(client *k)
{
    if (!k->sub) return;
    if (cl_fresh(k)) return;
    out_rt *o = k->o;
    uint64_t lagged;
    bframe *f;
    struct evbuffer *ob = bufferevent_get_output(k->bev);
    while (!k->writing && ((f = bsub_pop(k->sub, &lagged)) != nullptr || lagged)) {
        if (lagged) {
            o->st->lagged_frames += lagged;
            continue;
        }
        uint8_t *own, *q;
        size_t qn;
        if (!osnma_copie(o->pr, f->p, f->n, &own, &q, &qn)) {
            bf_unref(f);
            continue;
        }
        size_t before = evbuffer_get_length(ob);
        if (k->lc && k->v2) {
            char h[24];
            int hl = snprintf(h, sizeof h, "%zX\r\n", qn);
            (void)bufferevent_write(k->bev, h, (size_t)hl);
            (void)bufferevent_write(k->bev, q, qn);
            (void)bufferevent_write(k->bev, "\r\n", 2);
        } else {
            (void)bufferevent_write(k->bev, q, qn);
        }
        k->cur = qn;
        size_t after = evbuffer_get_length(ob);
        k->pending_type = after >= before && after - before >= qn ? gc_frame_msg_type(q, qn) : 0;
        fresh_write(&k->fr, f->t, after > before ? after - before : 0, qn, mono_ms(), max_age_of(o->pr->c));
        free(own);
        bf_unref(f);
        k->writing = true;
        timer_in(k->t, k->lc ? 10000 : WRITE_TIMEOUT_MS);
    }
    fresh_arm(&k->fr, k->sub, k->bev, k->writing, mono_ms(), max_age_of(o->pr->c));
}

static void cl_sub_cb(bsub *s, void *arg)
{
    (void)s;
    cl_pump(arg);
}

static void lc_reply(client *k, const char *text, size_t n, int phase)
{
    k->phase = phase;
    (void)bufferevent_write(k->bev, text, n);
    k->writing = true;
    timer_in(k->t, 10000);
}

static bool has_blank_line(const char *s, size_t n)
{
    for (size_t i = 0; i + 4 <= n; i++)
        if (memcmp(s + i, "\r\n\r\n", 4) == 0) return true;
    return false;
}

static void lc_head(struct bufferevent *bev, void *arg)
{
    client *k = arg;
    out_rt *o = k->o;
    if (k->phase != 0) {
        cl_read_ignore(bev, arg);
        return;
    }
    struct evbuffer *in = bufferevent_get_input(bev);
    for (;;) {
        size_t n = evbuffer_get_length(in);
        if (!n) return;
        char buf[1024];
        int r = evbuffer_remove(in, buf, n < sizeof buf ? n : sizeof buf);
        ge_ds_catn(&k->head, buf, (size_t)r);
        if (k->head.len > 8192) {
            client_free(k);
            return;
        }
        if (has_blank_line(k->head.s, k->head.len)) break;
    }
    event_del(k->t);
    ge_ds txt = {0}, resp = {0};
    st_utf8_lossy(&txt, k->head.s, k->head.len);
    st_lc_request rq;
    if (!st_lc_parse_request(txt.s ? txt.s : "", txt.len, &rq)) {
        st_lc_simple(&resp, false, "400 Bad Request", "");
        lc_reply(k, resp.s, resp.len, 3);
        goto out;
    }
    k->v2 = rq.v2;
    ge_ds want = {0};
    st_ds_printf(&want, "/%s", o->o->mountpoint);
    /* comparaisons sur toute la longueur : un chemin à octet nul ne vaut jamais « /<point> » */
    if (!(rq.path_len == want.len && memcmp(rq.path, want.s, want.len) == 0)) {
        if ((rq.path_len == 1 && rq.path[0] == '/') || !rq.v2)
            st_table_response(&resp, &o->lc, rq.v2, o->table, mono_ms());
        else
            st_lc_simple(&resp, true, "404 Not Found", "");
        lc_reply(k, resp.s, resp.len, 3);
    } else {
        int allowed = 1;
        if (o->lc.user) allowed = st_lc_attempts_allow(&o->att, k->ip, (int64_t)mono_ms());
        if (allowed != 1) {
            st_lc_simple(&resp, rq.v2, "429 Too Many Requests", "Retry-After: 60\r\n");
            lc_reply(k, resp.s, resp.len, 3);
        } else if (!st_lc_authorized_n(&o->lc, rq.authorization, rq.authorization_len)) {
            ge_ds realm = {0};
            st_ds_printf(&realm, "WWW-Authenticate: Basic realm=\"%s\"\r\n", want.s);
            st_lc_simple(&resp, rq.v2, "401 Unauthorized", realm.s);
            ge_ds_free(&realm);
            lc_reply(k, resp.s, resp.len, 3);
        } else if (o->n_clients >= o->o->max_clients) {
            st_lc_simple(&resp, rq.v2, "503 Service Unavailable", "");
            lc_reply(k, resp.s, resp.len, 3);
        } else {
            o->n_clients++;
            k->place = true;
            k->permit = false;
            o->pending--;
            if (rq.v2)
                st_ds_printf(&resp,
                             "HTTP/1.1 200 OK\r\nNtrip-Version: Ntrip/2.0\r\nServer: %s\r\n"
                             "Content-Type: gnss/data\r\nTransfer-Encoding: chunked\r\nCache-Control: no-store, "
                             "no-cache, private\r\nConnection: close\r\n\r\n",
                             st_prov_texte("RTK Community-Station/" ST_VERSION, "RTKC-Station/" ST_VERSION));
            else
                ge_ds_cat(&resp, "ICY 200 OK\r\n\r\n");
            lc_reply(k, resp.s, resp.len, 1);
        }
    }
    ge_ds_free(&want);
    st_lc_request_free(&rq);
out:
    ge_ds_free(&txt);
    ge_ds_free(&resp);
}

static void on_accept(struct evconnlistener *l, evutil_socket_t fd, struct sockaddr *sa, int len, void *arg)
{
    (void)l;
    (void)len;
    out_rt *o = arg;
    bool lc = o->o->kind == ST_OUT_NTRIP_CASTER;
    if (lc) {
        if (o->pending >= 32) {
            close(fd);
            return;
        }
    } else if (o->n_clients >= o->o->max_clients) {
        close(fd);
        return;
    }
    client *k = calloc(1, sizeof *k);
    struct bufferevent *b = k ? bufferevent_socket_new(o->pr->c->base, fd, BEV_OPT_CLOSE_ON_FREE) : nullptr;
    if (!b) {
        free(k);
        close(fd);
        return;
    }
    k->o = o;
    k->bev = b;
    k->lc = lc;
    k->t = evtimer_new(o->pr->c->base, cl_timeout, k);
    k->fr.ev = evtimer_new(o->pr->c->base, cl_fresh_cb, k);
    if (!k->t || !k->fr.ev) {
        if (k->t) event_free(k->t);
        if (k->fr.ev) event_free(k->fr.ev);
        bufferevent_free(b);
        free(k);
        return;
    }
    out_limit_send(b);
    k->next = o->clients;
    if (o->clients) o->clients->prev = k;
    o->clients = k;
    /* adresse du pair, forme canonique (IPv4 projetée en IPv6 ramenée à l'IPv4) */
    char host[INET6_ADDRSTRLEN] = "?";
    unsigned port = 0;
    if (sa->sa_family == AF_INET) {
        struct sockaddr_in *a = (struct sockaddr_in *)sa;
        memset(k->ip, 0, 10);
        k->ip[10] = k->ip[11] = 0xff;
        memcpy(k->ip + 12, &a->sin_addr, 4);
        inet_ntop(AF_INET, &a->sin_addr, host, sizeof host);
        port = ntohs(a->sin_port);
        snprintf(k->peer, sizeof k->peer, "%s:%u", host, port);
    } else if (sa->sa_family == AF_INET6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)sa;
        memcpy(k->ip, &a->sin6_addr, 16);
        inet_ntop(AF_INET6, &a->sin6_addr, host, sizeof host);
        port = ntohs(a->sin6_port);
        snprintf(k->peer, sizeof k->peer, "[%s]:%u", host, port);
    }
    bufferevent_setcb(b, lc ? lc_head : cl_read_ignore, cl_write_done, cl_event, k);
    if (lc) {
        o->pending++;
        k->permit = true;
        bufferevent_enable(b, EV_READ | EV_WRITE);
        timer_in(k->t, 10000);
        return;
    }
    /* serveur TCP : rien n'est lu (le Rust n'en lit rien), fin vue à l'écriture */
    bufferevent_enable(b, EV_WRITE);
    o->n_clients++;
    k->place = true;
    o->st->clients = o->n_clients;
    o->st->sessions++;
    k->phase = 2;
    ge_ds m = {0};
    st_ds_printf(&m, "serveur tcp %s : client %s", o->o->listen, k->peer);
    info(m.s ? m.s : "");
    ge_ds_free(&m);
    k->sub = bsub_new(o->pr->c->base, destination(o), cl_sub_cb, k);
    if (!k->sub) client_free(k);
}

static void on_accept_error(struct evconnlistener *l, void *arg)
{
    out_rt *o = arg;
    int e = EVUTIL_SOCKET_ERROR();
    ge_ds m = {0}, t = {0};
    st_io_text(&t, e);
    st_ds_printf(&m, "%s %s : accept : %s", o->o->kind == ST_OUT_NTRIP_CASTER ? "caster local" : "serveur TCP",
                 o->o->listen, t.s ? t.s : "");
    warn(o->o->kind == ST_OUT_NTRIP_CASTER ? "station_core::localcaster" : "station_core::output", &m);
    ge_ds_free(&m);
    ge_ds_free(&t);
    evconnlistener_disable(l);
    timer_in(o->timer, 500);
}

static void server_bind(out_rt *o);

static void lis_resume(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    out_rt *o = arg;
    if (o->pr->c->stopping) return;
    if (o->lis) evconnlistener_enable(o->lis);
    else if (!o->res) server_bind(o);
}

/* `TcpListener::bind(listen)` : première adresse libre, SO_REUSEADDR ; fd ou -1 et le texte. */
static int bind_listen(const st_addrs *a, ge_ds *err)
{
    int last = 0;
    for (size_t i = 0; i < a->n; i++) {
        int fd = socket(a->a[i].ss_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) {
            last = errno;
            continue;
        }
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, (const struct sockaddr *)&a->a[i], a->l[i]) == 0 && listen(fd, 1024) == 0) return fd;
        last = errno;
        close(fd);
    }
    st_io_text(err, last ? last : EADDRNOTAVAIL);
    return -1;
}

static void server_err(out_rt *o, const char *e)
{
    o->st->state = "error";
    ge_ds m = {0};
    st_ds_printf(&m, "écoute sur %s : %s", o->o->listen, e);
    out_set_err(o, m.s);
    ge_ds_free(&m);
    if (!o->pr->c->stopping) timer_in(o->timer, 5000);
}

static void server_listen(out_rt *o, const st_addrs *a)
{
    ge_ds err = {0};
    int fd = bind_listen(a, &err);
    if (fd < 0) {
        server_err(o, err.s ? err.s : "");
        ge_ds_free(&err);
        return;
    }
    o->lis = evconnlistener_new(o->pr->c->base, on_accept, o, LEV_OPT_CLOSE_ON_FREE, -1, fd);
    if (!o->lis) {
        close(fd);
        server_err(o, "écoute indisponible");
        return;
    }
    out_set_err(o, nullptr);
    evconnlistener_set_error_cb(o->lis, on_accept_error);
    o->st->state = "listening";
}

static void server_resolu(void *arg, const st_addrs *a, const char *err)
{
    out_rt *o = arg;
    o->res = nullptr;
    if (a) server_listen(o, a);
    else server_err(o, err ? err : "pas de réponse du serveur de noms");
}

/* « hôte:port » : une adresse en chiffres écoute aussitôt ; un nom est cherché hors de la boucle. */
static void server_bind(out_rt *o)
{
    const char *addr = o->o->listen, *colon = strrchr(addr, ':');
    if (!colon) {
        server_err(o, "invalid socket address");
        return;
    }
    char *host = st_strndup(addr, (size_t)(colon - addr));
    if (!host) {
        server_err(o, "");
        return;
    }
    size_t hl = strlen(host);
    if (hl > 2 && host[0] == '[' && host[hl - 1] == ']') {
        memmove(host, host + 1, hl - 2);
        host[hl - 2] = 0;
    }
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICHOST};
    struct addrinfo *res = nullptr;
    char *end = nullptr;
    unsigned long port = colon[1] >= '0' && colon[1] <= '9' ? strtoul(colon + 1, &end, 10) : 0;
    if (getaddrinfo(host, colon + 1, &hints, &res) == 0) {
        st_addrs a = {.n = 1, .l = {res->ai_addrlen}};
        memcpy(&a.a[0], res->ai_addr, res->ai_addrlen);
        freeaddrinfo(res);
        server_listen(o, &a);
    } else if (!end || *end || port > 65535) {
        server_err(o, "invalid port value");
    } else {
        o->res = st_resolve_start(o->pr->c->base, host, (uint16_t)port, 10, server_resolu, o);
        if (!o->res) server_err(o, "mémoire épuisée");
    }
    free(host);
}

static void server_start(out_rt *o)
{
    st_chaines *c = o->pr->c;
    const st_output *out = o->o;
    event_assign(o->timer, c->base, -1, 0, lis_resume, o);
    if (out->kind == ST_OUT_NTRIP_CASTER) {
        ge_ds e = {0};
        int s = out->user ? st_secret_load(&out->secret, c->dir, &o->lc_pw, &e) : 0;
        if (s < 0) {
            o->st->state = "error";
            out_set_err(o, e.s ? e.s : "");
            ge_ds_free(&e);
            return;
        }
        ge_ds_free(&e);
        const st_pipeline *p = o->pr->p;
        o->lc = (st_lc_settings){.mountpoint = out->mountpoint, .name = p->id};
        if (out->auto_description) o->table = calloc(1, sizeof *o->table);
        if (s == 1) {
            o->lc.user = out->user;
            o->lc.password = o->lc_pw.s ? o->lc_pw.s : "";
        }
        double ecef[3];
        if (p->has_station && st_station_position_ecef(&p->station, ecef)) {
            gc_llh l = gc_ecef_to_llh((gc_ecef){ecef[0], ecef[1], ecef[2]});
            o->lc.has_approx = true;
            o->lc.lat = round(l.lat * 10.0) / 10.0;
            o->lc.lon = round(l.lon * 10.0) / 10.0;
        }
    }
    server_bind(o);
}

/* ---- sortie série ------------------------------------------------------------------------- */

/* Fraîcheur (propre au C, écart voulu) : l'âge de chaque trame est contrôlé à la sortie de la file.
 * Une trame de plus que l'âge maximal est écartée et comptée, celle en cours d'écriture aussi tant
 * que rien n'en est parti ; commencée, elle est finie, même en retard : la couper ferait perdre au
 * rover la trame suivante. Le port n'est jamais refermé pour retard.
 * Ce que le port a déjà pris ne se retire pas et s'ajoute à cet âge. libevent ne lui donne une trame
 * que quand il se dit prêt ; un pilote série de Linux le fait sous 256 octets en attente : il tient
 * alors au plus 256 octets et une trame, soit moins de 1,5 s à 9600 bauds. Un pseudo-terminal ne sait
 * pas ce qu'il tient (TIOCOUTQ y vaut 0) et en prend bien plus.
 * Pertes : toutes dans `stale_frames` (âge) ou `lagged_frames` (file pleine, port en erreur). */
#define SER_CALM_MS 10000 /* sans perte pendant ce temps, l'épisode de retard peut finir */
static void ser_open(out_rt *o);

static void ser_retry(out_rt *o)
{
    /* propre au C : les trames qui attendaient sont perdues avec le port, donc comptées */
    if (o->sub) o->st->lagged_frames += o->sub->lagged + o->sub->len;
    if (o->writing) o->st->lagged_frames++;
    if (o->bev) bufferevent_free(o->bev);
    o->bev = nullptr;
    bsub_free(o->sub);
    o->sub = nullptr;
    fresh_reset(&o->fr);
    o->writing = false;
    timer_in(o->timer, 5000);
}

/* Retire du tampon de sortie la trame en cours si rien n'en est parti. libevent gèle la tête de ce
 * tampon hors de ses propres écritures : sans le dégel, evbuffer_drain échoue. */
static bool ser_retire(out_rt *o)
{
    struct evbuffer *ob = bufferevent_get_output(o->bev);
    if (evbuffer_get_length(ob) != o->cur) return false;
    bool ok = evbuffer_unfreeze(ob, 1) == 0 && evbuffer_drain(ob, o->cur) == 0;
    (void)evbuffer_freeze(ob, 1);
    if (ok) o->writing = false;
    return ok;
}

/* Le port accepte-t-il des octets ? (Faux : arrêté, ou il en tient trop.) */
static bool ser_ready(const out_rt *o)
{
    struct pollfd p = {.fd = (int)bufferevent_getfd(o->bev), .events = POLLOUT};
    return poll(&p, 1, 0) > 0 && (p.revents & POLLOUT);
}

/* Écarte et compte les trames de plus de `max` ms ; compte celles qu'une file pleine a perdues. Un
 * épisode de retard, noté une fois au journal, finit quand le port accepte des octets, que rien
 * n'attend depuis plus de la moitié de l'âge maximal et que rien n'a été perdu depuis SER_CALM_MS. */
static void ser_fresh(out_rt *o, uint64_t now, uint64_t max)
{
    fresh *f = &o->fr;
    uint64_t n = 0, full = o->sub->lagged;
    o->sub->lagged = 0;
    o->st->lagged_frames += full;
    if (o->writing && now - f->cur_t > max && ser_retire(o)) n++;
    if (now > max) n += bsub_drop_before(o->sub, now - max);
    if (n || full) {
        bool started = !f->late_since;
        if (started) f->late_since = now;
        f->loss_t = now;
        ge_ds who = {0};
        st_ds_printf(&who, "sortie série %s", o->o->device);
        if (n) {
            out_stale(o, n, started, who.s ? who.s : "sortie série");
        } else if (started) {
            st_ds_printf(&who, " : destination en retard, file d'attente pleine, trames perdues");
            warn("station_core::output", &who);
        }
        ge_ds_free(&who);
    } else if (f->late_since && now - f->loss_t >= SER_CALM_MS && ser_ready(o) &&
               fresh_pending(f, o->sub, o->bev, o->writing, now) <= max / 2) {
        f->late_since = 0;
    }
}

/* Prochain contrôle : quand la plus vieille trame encore à écarter atteint l'âge maximal ; chaque
 * seconde pendant un épisode de retard, pour en voir la fin même si plus aucune trame n'arrive. */
static void ser_arm(out_rt *o, uint64_t now, uint64_t max)
{
    uint64_t t, due = o->fr.late_since ? now + 1000 : UINT64_MAX;
    if (o->writing && o->fr.cur_t + max >= now) {
        t = o->fr.cur_t;
    } else if (!bsub_oldest(o->sub, &t)) {
        t = UINT64_MAX;
    }
    /* dans le futur : ser_fresh a écarté les plus vieilles */
    if (t != UINT64_MAX && t + max + 1 < due) due = t + max + 1;
    if (due == UINT64_MAX)
        event_del(o->fr.ev);
    else
        timer_in(o->fr.ev, due - now);
}

static void ser_pump(out_rt *o)
{
    if (!o->sub || !o->bev) return;
    uint64_t now = mono_ms(), max = max_age_of(o->pr->c), lagged;
    ser_fresh(o, now, max);
    bframe *f;
    /* `lagged` est nul ici : ser_fresh vient de compter ces pertes */
    while (!o->writing && (f = bsub_pop(o->sub, &lagged)) != nullptr) {
        uint8_t *own, *q;
        size_t qn;
        if (!osnma_copie(o->pr, f->p, f->n, &own, &q, &qn)) {
            bf_unref(f);
            continue;
        }
        if (bufferevent_write(o->bev, q, qn) == 0) {
            o->cur = qn;
            o->writing = true;
            o->serial_type = gc_frame_msg_type(q, qn);
            o->fr.cur_t = f->t;
        } else {
            o->st->lagged_frames++; /* mémoire épuisée : trame perdue */
        }
        free(own);
        bf_unref(f);
    }
    ser_arm(o, now, max);
}

static void ser_sub(bsub *s, void *arg)
{
    (void)s;
    ser_pump(arg);
}

static void ser_fresh_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    ser_pump(arg);
}

static void ser_drained(struct bufferevent *bev, void *arg)
{
    (void)bev;
    out_rt *o = arg;
    if (!o->writing) return;
    o->writing = false;
    observation_written(o, o->serial_type);
    out_count(o, o->cur);
    ser_pump(o);
}

static void ser_event(struct bufferevent *bev, short what, void *arg)
{
    (void)bev;
    out_rt *o = arg;
    if (!(what & BEV_EVENT_ERROR)) return;
    int e = EVUTIL_SOCKET_ERROR();
    ge_ds t = {0}, m = {0};
    st_io_text(&t, e ? e : EIO);
    st_ds_printf(&m, "écriture sur %s : %s", o->o->device, t.s ? t.s : "");
    o->st->state = "retry";
    out_set_err(o, m.s);
    ge_ds_free(&t);
    ge_ds_free(&m);
    ser_retry(o);
}

static void ser_timer(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    ser_open(arg);
}

static void ser_open(out_rt *o)
{
    int fd = open_serial(o->o->device, o->o->baud);
    if (fd < 0) {
        o->st->state = "retry";
        ge_ds m = {0};
        st_ds_printf(&m, "ouverture de %s : %s", o->o->device, strerror(-fd));
        out_set_err(o, m.s);
        ge_ds_free(&m);
        timer_in(o->timer, 5000);
        return;
    }
    o->bev = bufferevent_socket_new(o->pr->c->base, fd, BEV_OPT_CLOSE_ON_FREE);
    if (!o->bev) {
        close(fd);
        timer_in(o->timer, 5000);
        return;
    }
    o->st->state = "writing";
    out_set_err(o, nullptr);
    o->st->sessions++;
    bufferevent_setcb(o->bev, nullptr, ser_drained, ser_event, o);
    bufferevent_enable(o->bev, EV_WRITE);
    o->sub = bsub_new(o->pr->c->base, &o->pr->btx, ser_sub, o);
}

/* ---- enregistrements ----------------------------------------------------------------------- */

static bool enregistre(const out_rt *o) { return o->o->kind == ST_OUT_FILE || o->o->kind == ST_OUT_RINEX; }

/* Arrêt demandé, pas encore fini : ce qu'il attend. */
static const char *out_stopping(const out_rt *o)
{
    if (!o->enr || st_output_enabled(o->o)) return nullptr;
    const char *s = o->vu.arrete ? o->vu.stopping : "file";
    return s && o->muet_depuis ? "silent" : s;
}

static void enreg_prendre(out_rt *o, bsub *s, bool prendre)
{
    uint64_t lagged;
    bframe *f;
    const int64_t mur = st_now_ms(), mono = (int64_t)mono_ms();
    while ((f = bsub_pop(s, &lagged)) != nullptr || lagged) {
        o->perdues += lagged;
        if (lagged) continue;
        if (prendre) st_enreg_trame(o->enr, f->p, f->n, f->voisine, mur - (mono - (int64_t)f->t));
        bf_unref(f);
    }
}

static void enreg_cb(bsub *s, void *arg)
{
    out_rt *o = arg;
    /* Arrêté : le flux ne sert plus qu'à confirmer l'heure, par ses éphémérides. */
    const char *attend = out_stopping(o);
    enreg_prendre(o, s, st_output_enabled(o->o) || (attend && !strcmp(attend, "clock")));
}

/* Disque qui ne répond plus, puis qui répond : au journal du service et à celui des états. */
static void enreg_muet(out_rt *o)
{
    const bool muet = st_enreg_muet(o->enr);
    if (muet == (o->muet_depuis != 0)) return;
    const int64_t now = st_now_ms();
    ge_ds quoi = {0}, at = {0};
    if (muet) {
        o->muet_depuis = mono_ms();
        o->muet_perdues = o->vu.perdues;
        st_ds_printf(&quoi, "%s : les mesures attendent en mémoire, la diffusion continue", o->st->label);
    } else {
        st_ds_printf(&quoi, "%s : %llu s sans réponse, %llu trames perdues", o->st->label,
                     (unsigned long long)((mono_ms() - o->muet_depuis + ST_ENREG_MUET_MS) / 1000),
                     (unsigned long long)(o->vu.perdues - o->muet_perdues));
        o->muet_depuis = 0;
    }
    const char *titre = muet ? "Disque des enregistrements : il ne répond plus" : "Disque des enregistrements : il répond de nouveau";
    fprintf(stderr, "WARN %s ; %s\n", titre, quoi.s ? quoi.s : "");
    st_rfc3339(&at, now / 1000, (uint32_t)(now % 1000) * 1000000u);
    st_etats_record_event_at(o->pr->c->dir, "Station", muet ? "bad" : "good", titre, quoi.s ? quoi.s : "", "", "", now, at.s ? at.s : "");
    ge_ds_free(&quoi);
    ge_ds_free(&at);
}

/* État de la sortie d'après la dernière copie publiée par son fil. */
static void enreg_maj(out_rt *o)
{
    if (!o->enr) return;
    /* Jamais libérés : l'erreur d'un enregistrement est à sa copie. */
    static char plein[] = ST_PLACE_MOTIF_PLEIN, absent[] = ST_PLACE_MOTIF_ABSENT, muet[] = ST_PLACE_MUET;
    const bool rinex = o->o->kind == ST_OUT_RINEX, on = st_output_enabled(o->o);
    st_enreg_lire(o->enr, &o->vu);
    enreg_muet(o);
    const st_enreg_etat *x = &o->vu;
    /* Arrêté exprès : « disabled » une fois le fichier en cours fermé, « writing » jusque-là. Aucune erreur à
     * signaler (un envoi en échec reste au journal et dans `last_failure`). */
    o->st->state = on ? (rinex ? x->rinex.state : x->etat) : out_stopping(o) ? "writing" : "disabled";
    o->st->last_error = !on ? nullptr : rinex ? x->rinex.last_error : x->erreur;
    const char *motif = on && rinex ? st_place_motif(o->pr->c->place, o->pr->p->id ? o->pr->p->id : "", o->idx) : nullptr;
    if (motif) {
        o->st->state = "error";
        o->st->last_error = strcmp(motif, ST_PLACE_MOTIF_ABSENT) ? plein : absent;
    }
    if (on && o->muet_depuis) {
        o->st->state = "error";
        o->st->last_error = muet;
    }
    o->st->bytes_sent = rinex ? x->rinex.bytes_sent : x->octets;
    o->st->frames_sent = rinex ? x->rinex.frames_sent : x->trames;
    o->st->lagged_frames = o->perdues + x->perdues;
    o->wrote_rtcm = !rinex && x->trames > 0;
    o->last_rtcm_mono = x->last_write_ms;
    o->wrote_obs = x->observe;
    o->last_obs_mono = x->observe_ms;
}

static void enreg_change(void *arg) { enreg_maj(arg); }

static void enreg_start(out_rt *o)
{
    st_chaines *c = o->pr->c;
    if (!o->dir) o->dir = abs_path(c->dir, o->o->dir);
    const st_enreg_opts opts = {.sortie = o->o, .chaine = o->pr->p, .index = o->idx, .label = o->st->label, .dir = o->dir,
                                .rclone = c->opts.rclone, .place = c->place, .marche = st_output_enabled(o->o), .tour = o->tour,
                                .boucle = c->base, .change = enreg_change, .arg = o};
    o->enr = o->dir ? st_enreg_new(&opts) : nullptr;
    if (!o->enr) {
        o->st->state = "error";
        return;
    }
    st_enreg_place(o->enr, c->place_tour, false);
    if (!o->sub) o->sub = bsub_new(c->base, &o->pr->btx, enreg_cb, o);
}

/* ---- place des enregistrements ------------------------------------------------------------- */
/* Un passage toutes les 10 s (st_place.h) dans un fil : un effacement lent ne retient jamais la diffusion.
 * Chaînes libérées pendant un passage : `c` est vidé et le passage libère lui-même `place`. */
typedef struct place_job {
    st_chaines *c;
    st_place *place;
    int64_t now, mono;
    st_place_reglage r;
    bool heure_sure;
    st_place_jour *jours;
    size_t n;
} place_job;

static void place_work(void *arg)
{
    place_job *j = arg;
    j->jours = st_place_passe(j->place, j->now, j->mono, &j->r, j->heure_sure, &j->n);
}

/* Jours effacés : journal du service, et une ligne au journal des états. */
static void place_dire(const st_chaines *c, const st_place_jour *v, size_t n, int64_t now)
{
    uint64_t octets = 0;
    size_t attente = 0, partiels = 0;
    const char *premier = n ? v[0].day : "", *dernier = premier;
    ge_ds noms = {0}; /* jours jamais envoyés, les dix premiers */
    for (size_t k = 0; k < n; k++) {
        octets += v[k].octets;
        partiels += v[k].partiel;
        if (strcmp(v[k].day, premier) < 0) premier = v[k].day;
        if (strcmp(v[k].day, dernier) > 0) dernier = v[k].day;
        if (v[k].attente && attente++ < 10) st_ds_printf(&noms, "%s%s", noms.len ? ", " : "", v[k].day);
        fprintf(stderr, "WARN enregistrements : place insuffisante, jour %s de la chaîne %s effacé%s (%llu octets)%s%s\n",
                v[k].day, v[k].pipeline ? v[k].pipeline : "?", v[k].partiel ? " en partie, le reste ne s'efface pas" : "", (unsigned long long)v[k].octets,
                v[k].attente ? " ; jamais envoyé(s) au dépôt : " : "", v[k].attente ? v[k].attente : "");
    }
    if (!n) return;
    ge_ds why = {0}, at = {0};
    st_ds_printf(&why, "%zu jour(s) effacé(s), du %s au %s, %llu Mo libérés", st_place_dates(v, n), premier, dernier,
                 (unsigned long long)(octets / 1000000));
    if (partiels) st_ds_printf(&why, " ; %zu jour(s) effacé(s) en partie seulement : un fichier ne s'efface pas", partiels);
    if (attente) st_ds_printf(&why, " ; %zu avec des fichiers jamais envoyés au dépôt : %s%s", attente,
                              noms.s ? noms.s : "", attente > 10 ? "…" : "");
    st_rfc3339(&at, now / 1000, (uint32_t)(now % 1000) * 1000000u);
    st_etats_record_event_at(c->dir, "Station", "warn", "Anciens enregistrements effacés pour garder de la place",
                             why.s ? why.s : "", "le disque a atteint le seuil choisi, avec le choix « Effacer les plus anciens »",
                             "Système › Disques et données : mise en pause, durée de conservation, ou disque plus grand", now,
                             at.s ? at.s : "");
    ge_ds_free(&why);
    ge_ds_free(&at);
    ge_ds_free(&noms);
}

static void place_done(void *arg)
{
    place_job *j = arg;
    if (j->c) {
        st_chaines *c = j->c;
        place_dire(c, j->jours, j->n, j->now);
        c->place_job = nullptr;
        c->place_tour++;
        for (size_t i = 0; !c->stopping && i < c->n; i++)
            for (size_t k = 0; c->pipes[i].outs && k < c->pipes[i].p->n_outputs; k++) {
                out_rt *o = &c->pipes[i].outs[k];
                if (!o->enr) continue;
                st_enreg_place(o->enr, c->place_tour, false);
                if (o->tour > c->place_tour) event_active(c->place_ev, EV_TIMEOUT, 0); /* repris pendant ce passage */
                /* Place revenue : les fichiers remis se font tout de suite. */
                bool pause = st_place_pause(c->place, o->pr->p->id ? o->pr->p->id : "", o->idx);
                if (o->en_pause && !pause) st_enreg_reessayer(o->enr);
                o->en_pause = pause;
            }
    } else {
        st_place_free(j->place);
    }
    st_place_jours_free(j->jours, j->n);
    free(j);
}

#define PLACE_RETARD_MS 30000
static void place_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_chaines *c = arg;
    if (c->stopping) return;
    for (size_t i = 0; i < c->n; i++)
        for (size_t k = 0; k < c->pipes[i].p->n_outputs; k++) {
            const st_pipeline *p = c->pipes[i].p;
            /* Un enregistrement en marche dit lui-même quand son arrêt est fait : sa file passe avant. */
            if (!c->pipes[i].outs || !c->pipes[i].outs[k].enr)
                st_place_arret(c->place, p->id ? p->id : "", k, !p->enabled || !st_output_enabled(&p->outputs[k]));
        }
    const st_place_reglage r = c->opts.place ? c->opts.place(c->opts.place_arg) : ST_PLACE_REGLAGE_ORIGINE;
    st_place_vouloir(c->place, &r);
    if (c->place_job) { /* un disque le retient peut-être : les autres enregistrements mesurent alors le leur */
        for (size_t i = 0; (int64_t)mono_ms() - c->place_job->mono >= PLACE_RETARD_MS && i < c->n; i++)
            for (size_t k = 0; c->pipes[i].outs && k < c->pipes[i].p->n_outputs; k++)
                if (c->pipes[i].outs[k].enr) st_enreg_place(c->pipes[i].outs[k].enr, c->place_tour, true);
        return;
    }
    place_job *j = calloc(1, sizeof *j);
    if (!j) return;
    *j = (place_job){.c = c, .place = c->place, .now = st_now_ms(), .mono = (int64_t)mono_ms(),
                     .r = r,
                     .heure_sure = st_horloge_etat_noyau() != ST_HORLOGE_NON_SYNCHRO};
    for (size_t i = 0; i < c->n; i++)
        for (size_t k = 0; c->pipes[i].outs && k < c->pipes[i].p->n_outputs; k++) {
            out_rt *s = &c->pipes[i].outs[k];
            if (!s->enr) continue;
            st_enreg_lire(s->enr, &s->vu);
            st_place_engager(c->place, c->pipes[i].p->id ? c->pipes[i].p->id : "", s->idx, s->vu.a_publier);
        }
    c->place_job = j;
    if (st_bg_run(c->base, place_work, place_done, j) != 0) {
        c->place_job = nullptr;
        free(j);
    }
}

/* ---- démarrage ----------------------------------------------------------------------------- */

static void out_start(out_rt *o)
{
    st_chaines *c = o->pr->c;
    if (o->o->msm_profile || o->o->auto_description) o->adapted.cap = BTX_CAP;
    if (o->o->msm_profile & 2) {
        o->rate_timer = evtimer_new(c->base, rate_timeout, o);
        if (o->rate_timer) o->rate = calloc(1, sizeof *o->rate);
    }
    switch (o->o->kind) {
    case ST_OUT_NTRIP: src_start(o); break;
    case ST_OUT_TCP_SERVER:
    case ST_OUT_NTRIP_CASTER: server_start(o); break;
    case ST_OUT_SERIAL:
        event_assign(o->timer, c->base, -1, 0, ser_timer, o);
        event_assign(o->fr.ev, c->base, -1, 0, ser_fresh_cb, o);
        ser_open(o);
        break;
    case ST_OUT_FILE:
    case ST_OUT_RINEX: enreg_start(o); break;
    }
}

/* Enregistrement arrêté ou repris sans rien relancer d'autre : les entrées et les diffusions continuent. */
bool st_chaines_recording_apply(st_chaines *c, const char *pipeline, size_t idx)
{
    pipe_rt *pr = nullptr;
    for (size_t i = 0; c && i < c->n && !pr; i++)
        if (!strcmp(c->pipes[i].p->id, pipeline)) pr = &c->pipes[i];
    if (!pr || c->stopping || idx >= pr->p->n_outputs) return false;
    const st_output *s = &pr->p->outputs[idx];
    if (s->kind != ST_OUT_RINEX && s->kind != ST_OUT_FILE) return false;
    if (!pr->p->enabled) return true; /* récepteur suspendu : rien ne tourne */
    if (!pr->outs) return false;
    out_rt *o = &pr->outs[idx];
    const bool on = st_output_enabled(s);
    if (o->enr && o->sub) enreg_prendre(o, o->sub, !on); /* déjà reçues : écrites avant l'arrêt */
    if (on) {
        /* La place de ce dossier n'était plus suivie : mesurée avant la première trame. */
        st_place_arret(c->place, pr->p->id ? pr->p->id : "", idx, false);
        o->tour = c->place_tour + (c->place_job ? 2 : 1);
        event_active(c->place_ev, EV_TIMEOUT, 0);
    }
    if (o->enr)
        st_enreg_marche(o->enr, on, o->tour);
    else if (on)
        enreg_start(o);
    if (!o->enr) return true;
    /* Un fichier RTCM se ferme aussitôt, sauf si son disque ne répond plus. */
    if (s->kind == ST_OUT_FILE) st_enreg_attendre(o->enr, 100);
    enreg_maj(o);
    return true;
}

static void sync_cb(void *arg)
{
    st_chaines *c = arg;
    for (size_t i = 0; i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        for (size_t j = 0; pr->outs && j < pr->p->n_outputs; j++) {
            out_rt *o = &pr->outs[j];
            enreg_maj(o);
        }
    }
}

/* Fraîcheur d'une sortie réseau ou série dans `/api/status` (propre au C, écart voulu, constat N1) :
 * objet `freshness` présent seulement quand il y a quelque chose à dire (retard en cours, trames
 * écartées ou coupures pour retard depuis le démarrage) ; absent, la sortie est à l'heure. */
static bool freshness_json(const st_chaines *c, const out_rt *o, sj *json)
{
    const st_output *out = o->o;
    if (out->kind != ST_OUT_NTRIP && out->kind != ST_OUT_TCP_SERVER && out->kind != ST_OUT_NTRIP_CASTER &&
        out->kind != ST_OUT_SERIAL)
        return true;
    uint64_t now = mono_ms(), max = max_age_of(c), pending = 0;
    bool late = false;
    if (out->kind == ST_OUT_NTRIP) {
        if (o->conn) {
            pending = fresh_pending(&o->fr, o->sub, st_ntrip_conn_bev(o->conn), o->writing, now);
            late = o->fr.late_since != 0;
        }
    } else if (out->kind == ST_OUT_SERIAL) {
        if (o->bev) {
            pending = fresh_pending(&o->fr, o->sub, o->bev, o->writing, now);
            late = o->fr.late_since != 0;
        }
    } else {
        for (const client *k = o->clients; k; k = k->next) {
            if (k->phase != 2 || !k->sub) continue;
            uint64_t p = fresh_pending(&k->fr, k->sub, k->bev, k->writing, now);
            if (p > pending) pending = p;
            late = late || k->fr.late_since != 0;
        }
    }
    late = late || pending > max / 2;
    if (!late && !o->stale_frames && !o->late_cuts) return true;
    sj *f = sj_obj();
    if (!f || !sj_set(f, "late", sj_bool(late)) || !sj_set(f, "pending_age_ms", sj_u64(pending)) ||
        !sj_set(f, "max_age_ms", sj_u64(max)) || !sj_set(f, "stale_frames", sj_u64(o->stale_frames)) ||
        !sj_set(f, "late_cuts", sj_u64(o->late_cuts))) {
        sj_free(f);
        return false;
    }
    return sj_set(json, "freshness", f);
}

/* Types des trames qui attendent encore leur écriture sur une sortie NTRIP. */
static void out_pending(const out_rt *o, st_rtcm_types *pending)
{
    const bsub *s = o ? o->sub : nullptr;
    for (size_t k = 0; s && k < s->len; k++) {
        const bframe *f = s->q[(s->head + k) % s->ch->cap];
        st_rtcm_mark(pending, gc_frame_msg_type(f->p, f->n));
    }
    if (o && o->first) st_rtcm_mark(pending, gc_frame_msg_type(o->first, o->first_n));
    if (o && o->writing) st_rtcm_mark(pending, o->rtcm.current);
}

/* Verdict « position de la base » d'une sortie NTRIP. */
static st_rtcm_pos out_position(const pipe_rt *pr, size_t j, const st_rtcm_tx *tx, const st_rtcm_types *pending)
{
    const out_rt *o = pr->outs ? &pr->outs[j] : nullptr;
    st_rtcm_pos_ctx c = {.produced = &pr->produced, .pending = pending, .seen = &pr->seen,
                         .station = pr->p->has_station ? &pr->p->station : nullptr};
    if (pr->router) c.station = st_router_station(pr->router, &c.borrowed);
    /* Une session fermée faute de trames à envoyer se rouvre à la prochaine : ce n'est pas une panne. */
    c.linked = o && (o->conn || o->idled);
    c.linked_ms = o ? (int64_t)o->since : 0;
    return st_rtcm_position(tx, pr->p, j, &c, (int64_t)mono_ms());
}

/* Position de la base dans `/api/status` (propre au C, écart voulu, constat A7) : objet
 * `base_position` sur une sortie NTRIP, présent seulement quand un réglage (sélection de messages
 * de la sortie, filtre de la chaîne) empêche d'envoyer la position ; absent dans tous les autres
 * cas. Le verdict complet de chaque sortie est dans `/api/vigie/rtcm`. */
static bool position_json(const pipe_rt *pr, size_t j, sj *json)
{
    if (pr->p->outputs[j].kind != ST_OUT_NTRIP) return true;
    const out_rt *o = &pr->outs[j];
    st_rtcm_types pending = {0};
    out_pending(o, &pending);
    st_rtcm_pos v = out_position(pr, j, &o->rtcm, &pending);
    return !st_rtcm_pos_setting(&v) || sj_set(json, "base_position", st_rtcm_pos_json(&v));
}

/* Champs propres au C d'une sortie dans `/api/status` : sorties RINEX (durées des clôtures, dernière
 * erreur ; écart voulu, voir st_rinex_run.h) ; sorties réseau et série (fraîcheur, voir
 * freshness_json) ; sorties NTRIP (position de la base retirée par un réglage, voir position_json). */
static bool extra_cb(void *arg, const st_output_status *os, sj *json)
{
    st_chaines *c = arg;
    for (size_t i = 0; i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        for (size_t j = 0; pr->outs && j < pr->p->n_outputs; j++) {
            const out_rt *o = &pr->outs[j];
            if (o->st != os) continue;
            if (enregistre(o)) {
                const char *s = out_stopping(o);
                return (o->o->kind != ST_OUT_RINEX || st_rinex_status_c_fields(&o->vu.rinex, json)) &&
                       (!s || sj_set(json, "stopping", sj_str(s))) &&
                       (!o->muet_depuis || sj_set(json, "disk_silent", sj_bool(true)));
            }
            return freshness_json(c, o, json) && position_json(pr, j, json);
        }
    }
    return true;
}

sj *st_chaines_recording_days(void *arg)
{
    const st_chaines *c = arg;
    sj *days = sj_arr();
    if (!days) return nullptr;
    for (size_t i = 0; i < c->n; i++) {
        const pipe_rt *pr = &c->pipes[i];
        for (size_t j = 0; pr->outs && j < pr->p->n_outputs; j++) {
            if (!st_output_enabled(pr->outs[j].o)) continue;
            const int64_t start = pr->outs[j].vu.jour_debut;
            const uint64_t epochs = pr->outs[j].vu.jour_epoques;
            if (!epochs) continue;
            sj *d = sj_obj();
            if (!d || !sj_set(d, "pipeline", sj_str(pr->p->id)) || !sj_set(d, "index", sj_u64(j)) ||
                !sj_set(d, "start_ms", sj_i64(start * 1000)) || !sj_set(d, "epochs", sj_u64(epochs))) {
                sj_free(d);
                goto fail;
            }
            if (!sj_push(days, d)) goto fail;
        }
    }
    return days;
fail:
    sj_free(days);
    return nullptr;
}

static bool correction_json(sj *list, const char *chain, size_t index, const out_rt *o, uint64_t now)
{
    sj *item = sj_obj();
    bool known = o && o->wrote_obs && now >= o->last_obs_mono;
    bool wrote = o && o->wrote_rtcm && now >= o->last_rtcm_mono;
    if (!item || !sj_set(item, "chain", sj_str(chain)) || !sj_set(item, "index", sj_u64(index)) ||
        !sj_set(item, "correction_age_ms", known ? sj_u64(now - o->last_obs_mono) : sj_null()) ||
        !sj_set(item, "rtcm_age_ms", wrote ? sj_u64(now - o->last_rtcm_mono) : sj_null())) {
        sj_free(item);
        return false;
    }
    return sj_push(list, item);
}

/* Dernière phase démarrage/reconnexion d'une source NTRIP, au temps de la Station.
 * La durée mesure l'attente de la première observation avec des satellites,
 * jusqu'à l'écriture complète locale. Le transport ne confirme pas sa réception. */
static bool reprise_json(sj *out, const out_rt *o, uint64_t now)
{
    if (!o || o->reprise.phase == SRC_SANS_MESURE || now < o->reprise.debut) return true;
    const src_mesure *r = &o->reprise;
    sj *mesure = sj_obj();
    if (!mesure ||
        !sj_set(mesure, "phase", sj_str(r->phase == SRC_DEMARRAGE ? "startup" : "reconnect")) ||
        !sj_set(mesure, "pending", sj_bool(r->attend)) ||
        !sj_set(mesure, "duration_ms", sj_u64(r->attend ? now - r->debut : r->delai))) {
        sj_free(mesure);
        return false;
    }
    return sj_set(out, "recovery", mesure);
}

/* Photographier la file à la demande dans la boucle des chaînes. Une trame écartée pour
 * retard, perdue ou abandonnée à la coupure ne peut ainsi rester affichée en attente. */
static sj *imu_view(const pipe_rt *pr)
{
    const st_imu *s = pr->imu;
    sj *o = sj_obj();
    uint64_t now = mono_ms();
    bool fresh = st_imu_fresh(s, now);
    bool angle = fresh && s->stable_ms && now >= s->stable_ms && now - s->stable_ms <= 3000;
    const st_auto_view *v = &pr->ps->autonomous_position;
    int64_t wall = st_now_ms();
    bool check = s->antenna && fresh && s->alarm && pr->ps->has_autonomous &&
                 v->n_solutions >= 60 && v->last_solution_ms > 0 && wall >= v->last_solution_ms && wall - v->last_solution_ms < 30000;
    if (!o || !sj_set(o, "pipeline", sj_str(pr->p->id)) ||
        !sj_set(o, "location", sj_str(s->antenna ? "antenna" : "case")) ||
        !sj_set(o, "fresh", sj_bool(fresh)) || !sj_set(o, "samples", sj_u64(s->samples)) ||
        !sj_set(o, "rejected", sj_u64(s->rejected)) || !sj_set(o, "shocks", sj_u64(s->shocks)) ||
        !sj_set(o, "angle_deg", angle ? sj_f64(s->angle) : sj_null()) ||
        !sj_set(o, "tilt", angle ? sj_bool(s->alarm) : sj_null()) ||
        !sj_set(o, "gnss_warning", check ? sj_bool(st_auto_view_warning(v)) : sj_null())) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

static sj *rtcm_cb(void *arg)
{
    const st_chaines *c = arg;
    sj *r = sj_obj();
    if (!r || !sj_set(r, "known", sj_bool(true)) || !sj_set(r, "since_ms", sj_i64(st_shared_started_ms(c->sh))) ||
        !sj_set(r, "integrity", sj_arr()) || !sj_set(r, "outputs", sj_arr()) || !sj_set(r, "corrections", sj_arr()))
        goto fail;
    for (size_t i = 0; i < c->n; i++)
        if (c->pipes[i].imu && !sj_set(r, "imu", imu_view(&c->pipes[i]))) goto fail;
    uint64_t mono = mono_ms();
    sj *ages = sj_get_mut(r, "corrections");
    sj *outs = sj_get_mut(r, "outputs");
    for (size_t i = 0; i < c->n; i++) {
        const pipe_rt *pr = &c->pipes[i];
        sj *diag = st_integrity_json(pr->router);
        if (!diag || !sj_set(diag, "chain", sj_str(pr->p->id)) || !sj_set(diag, "active", sj_bool(pr->router != nullptr))) {
            sj_free(diag);
            goto fail;
        }
        if (!sj_push(sj_get_mut(r, "integrity"), diag)) goto fail;
        for (size_t j = 0; j < pr->p->n_outputs; j++) {
            const st_output *spec = &pr->p->outputs[j];
            if (spec->kind == ST_OUT_RINEX) continue;
            const out_rt *o = pr->outs ? &pr->outs[j] : nullptr;
            if (!correction_json(ages, pr->p->id, j, o, mono)) goto fail;
            if (spec->kind != ST_OUT_NTRIP) continue;
            st_rtcm_types pending = {0};
            out_pending(o, &pending);
            const st_rtcm_tx *tx = o ? &o->rtcm : &(const st_rtcm_tx){0};
            sj *out = st_rtcm_output(tx, pr->p, j, &pr->produced, &pending);
            st_rtcm_pos pos = out_position(pr, j, tx, &pending);
            sj *b = st_rtcm_pos_json(&pos);
            /* Âge en horloge monotone : juste même après une remise à l'heure. */
            if (b && !sj_set(b, "age_ms", pos.count ? sj_i64(pos.age_ms) : sj_null())) {
                sj_free(b);
                b = nullptr;
            }
            if (!sj_set(out, "base_position", b)) { /* `b` pris, ou libéré si `out` manque */
                sj_free(out);
                out = nullptr;
            }
            if (out && (!reprise_json(out, o, mono) ||
                        (o && o->sample && !sj_set(out, "rover_check", st_sample_json(o->sample))))) {
                sj_free(out);
                goto fail;
            }
            if (!sj_push(outs, out)) goto fail;
        }
    }
    return r;
fail:
    sj_free(r);
    return nullptr;
}

static sj *releves_cb(void *arg)
{
    const st_chaines *c = arg;
    int64_t mono = (int64_t)mono_ms();
    sj *liste = sj_arr();
    if (!liste) return nullptr;
    for (size_t i = 0; i < c->n; ++i)
        if (!st_releve_ajouter(c->pipes[i].releve, liste, mono)) {
            sj_free(liste);
            return nullptr;
        }
    return liste;
}

bool st_chaines_max_age_ok(uint64_t ms) { return ms >= ST_CHAINES_MAX_AGE_MIN_MS && ms <= ST_CHAINES_MAX_AGE_MAX_MS; }

st_chaines *st_chaines_start(struct event_base *base, const st_config *cfg, const char *dir, st_shared *shared,
                             const st_chaines_opts *opts)
{
    st_chaines *c = calloc(1, sizeof *c);
    if (!c) return nullptr;
    c->base = base;
    c->cfg = cfg;
    c->sh = shared;
    c->dir = st_strdup(dir);
    if (opts) c->opts = *opts;
    c->n = cfg->n_pipelines;
    c->pipes = calloc(c->n + 1, sizeof *c->pipes);
    if (!c->dir || !c->pipes) goto fail;
    for (size_t i = 0; i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        pr->c = c;
        pr->i = i;
        pr->p = &cfg->pipelines[i];
        pr->ps = st_shared_pipeline_mut(shared, i);
        pr->btx.cap = BTX_CAP;
        const char *imu_id = getenv("RTKC_IMU_PIPELINE");
        if (pr->p->enabled && imu_id && !strcmp(imu_id, pr->p->id)) {
            const char *where = getenv("RTKC_IMU_POSITION");
            pr->imu = st_imu_open(getenv("RTKC_IMU_FIFO"), where && !strcmp(where, "antenna"));
            if (!pr->imu) fprintf(stderr, "WARN IMU : tube de mesures indisponible\n");
        }
    }
    /* Avant les enregistrements : leurs fils demandent la place. */
    c->place = st_place_new(cfg, c->dir, nullptr);
    if (!c->place) goto fail;
    st_shared_set_sync(shared, sync_cb, c);
    st_shared_set_extra(shared, extra_cb, c);
    st_shared_set_rtcm(shared, rtcm_cb, c);
    st_shared_set_releves(shared, releves_cb, c);
    for (size_t i = 0; i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        const st_pipeline *p = pr->p;
        if (!p->enabled) continue; /* chaîne suspendue : montrée, rien n'est lu ni envoyé */
        const char *spec = getenv("RTKC_CAPTURE");
        const char *dir = st_capture_target(spec, p->id);
        /* Une directive explicite, même vide, remplace l’ancien couple. */
        if (!spec) {
            const char *legacy = getenv("RTKC_CAPTURE_PIPELINE");
            if (legacy && *legacy && !strcmp(legacy, p->id)) dir = getenv("RTKC_CAPTURE_DIR");
        }
        if (dir && *dir) {
            pr->capture = st_capture_open(dir);
            if (!pr->capture) fprintf(stderr, "WARN capture RTCM : volume dédié indisponible\n");
        }
        pr->raw = raw_tx(c, p->id);
        pr->router = st_router_new(cfg, p, pr->ps, route_emit, route_raw, pr);
        pr->releve = st_releve_new(p);
        pr->tick = event_new(base, -1, EV_PERSIST, tick_cb, pr);
        pr->deadline = evtimer_new(base, deadline_cb, pr);
        pr->ins = calloc(p->n_inputs + 1, sizeof *pr->ins);
        pr->outs = calloc(p->n_outputs + 1, sizeof *pr->outs);
        if (!pr->raw || !pr->router || !pr->tick || !pr->deadline || !pr->ins || !pr->outs) goto fail;
        for (size_t j = 0; j < p->n_inputs; j++) {
            in_rt *r = &pr->ins[j];
            *r = (in_rt){.pr = pr, .idx = j, .in = &p->inputs[j], .st = st_shared_input_mut(shared, i, j), .fd = -1};
            r->timer = evtimer_new(base, in_timer_cb, r);
            r->idle = evtimer_new(base, in_idle_cb, r);
            if (!r->timer || !r->idle) goto fail;
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            out_rt *o = &pr->outs[j];
            *o = (out_rt){.pr = pr, .idx = j, .o = &p->outputs[j], .st = st_shared_output_mut(shared, i, j), .fd = -1};
            o->timer = evtimer_new(base, src_timer, o);
            o->wtimer = evtimer_new(base, src_wtimeout, o);
            o->idle = evtimer_new(base, src_idle, o);
            o->fr.ev = evtimer_new(base, src_fresh_cb, o);
            if (!o->timer || !o->wtimer || !o->idle || !o->fr.ev) goto fail;
        }
        if (p->has_complete) {
            pr->comp = calloc(p->n_complete_from + 1, sizeof *pr->comp);
            if (!pr->comp) goto fail;
            for (size_t k = 0; k < p->n_complete_from; k++) {
                bcast *ch = raw_tx(c, source_de(c, p->complete_from[k]));
                pr->comp[k] = ch ? bsub_new(base, ch, comp_cb, pr) : nullptr;
                if (!pr->comp[k]) goto fail;
                pr->n_comp++;
            }
        }
    }
    /* Tâches lancées dans l'ordre de `start_pipeline` : entrées, sorties, route ; puis sigqual. */
    for (size_t i = 0; i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        if (!pr->p->enabled) continue;
        for (size_t j = 0; j < pr->p->n_inputs; j++) in_start(&pr->ins[j]);
        for (size_t j = 0; j < pr->p->n_outputs; j++)
            if (st_output_enabled(&pr->p->outputs[j]) || pr->p->outputs[j].kind == ST_OUT_RINEX) out_start(&pr->outs[j]);
        struct timeval one = {1, 0};
        event_add(pr->tick, &one);
        event_active(pr->tick, EV_TIMEOUT, 0);
    }
    c->place_ev = event_new(base, -1, EV_PERSIST, place_cb, c);
    if (!c->place_ev) goto fail;
    struct timeval passage = {ST_PLACE_PASSE_S, 0};
    event_add(c->place_ev, &passage);
    event_active(c->place_ev, EV_TIMEOUT, 0);
    st_shared_set_place(shared, c->place);
    for (size_t i = 0; c->opts.sigqual && i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        const st_pipeline *p = pr->p;
        if (!p->enabled || (p->n_inputs && p->inputs[0].kind == ST_IN_CHAIN)) continue;
        double e[3];
        bool has = p->has_station && st_station_position_ecef(&p->station, e);
        pr->sq = st_sigqual_task_start(base, p->id, has ? e : nullptr, nullptr, nullptr, 0);
        if (pr->sq && pr->raw) pr->sq_sub = bsub_new(base, pr->raw, sq_cb, pr);
    }
    return c;
fail:
    st_chaines_free(c);
    return nullptr;
}

void st_chaines_stop(st_chaines *c)
{
    if (!c || c->stopping) return;
    c->stopping = true;
    st_rover_stop(&c->rover);
    if (c->sh) st_shared_set_rtcm(c->sh, nullptr, nullptr);
    if (c->sh) st_shared_set_releves(c->sh, nullptr, nullptr);
    if (c->sh) st_shared_set_place(c->sh, nullptr);
    if (c->place_ev) event_del(c->place_ev);
    watch_free_all(c);
    for (size_t i = 0; i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        if (!pr->router) continue;
        for (size_t j = 0; pr->ins && j < pr->p->n_inputs; j++) in_stop(&pr->ins[j]);
        for (size_t j = 0; pr->outs && j < pr->p->n_outputs; j++) {
            out_rt *o = &pr->outs[j];
            if (o->enr) {
                if (o->sub) enreg_prendre(o, o->sub, st_output_enabled(o->o));
                st_enreg_finir(o->enr);
            }
            st_ntrip_open_cancel(o->open);
            o->open = nullptr;
            st_ntrip_conn_free(o->conn);
            o->conn = nullptr;
            while (o->clients) client_free(o->clients);
            if (o->lis) evconnlistener_free(o->lis);
            o->lis = nullptr;
            st_resolve_cancel(o->res);
            o->res = nullptr;
            if (o->bev) bufferevent_free(o->bev);
            o->bev = nullptr;
            if (o->timer) event_del(o->timer);
            if (o->wtimer) event_del(o->wtimer);
            if (o->idle) event_del(o->idle);
            if (o->fr.ev) event_del(o->fr.ev);
        }
        st_capture_tick(pr->capture, UINT64_MAX);
        if (pr->tick) event_del(pr->tick);
        if (pr->deadline) event_del(pr->deadline);
    }
}

/* Fils des enregistrements tous finis ? `muets` : ceux qui restent attendent-ils tous un disque qui ne répond plus ? */
static bool enregs_finis(const st_chaines *c, bool *muets)
{
    bool finis = true;
    if (muets) *muets = true;
    for (size_t i = 0; i < c->n; i++)
        for (size_t j = 0; c->pipes[i].outs && j < c->pipes[i].p->n_outputs; j++) {
            const st_enreg *e = c->pipes[i].outs[j].enr;
            if (!e || st_enreg_fini(e)) continue;
            finis = false;
            if (muets && !st_enreg_muet(e)) *muets = false;
        }
    return finis;
}

bool st_chaines_finished(const st_chaines *c)
{
    for (size_t i = 0; c && i < c->n; i++)
        if (!st_capture_done(c->pipes[i].capture)) return false;
    return !c || (!c->place_job && enregs_finis(c, nullptr));
}

bool st_chaines_free(st_chaines *c)
{
    if (!c) return true;
    st_chaines_stop(c);
    /* Les enregistrements finissent d'écrire. Un disque qui ne répond plus ne retient pas l'arrêt : rien n'est alors libéré,
     * son fil s'en sert encore. */
    bool muets;
    for (int k = 0; !enregs_finis(c, &muets); k++) {
        if (muets && k >= 2000) return false;
        if (event_base_loop(c->base, EVLOOP_NONBLOCK) < 0) break;
        nanosleep(&(struct timespec){0, 1000000}, nullptr);
    }
    if (c->sh) {
        st_shared_set_sync(c->sh, nullptr, nullptr);
        st_shared_set_extra(c->sh, nullptr, nullptr);
    }
    if (c->place_ev) event_free(c->place_ev);
    /* Passage en cours : ce qu'il a effacé va au journal. 2 s au plus, un disque lent ne retient pas l'arrêt. */
    for (int k = 0; c->place_job && k < 2000; k++) {
        if (event_base_loop(c->base, EVLOOP_NONBLOCK) < 0) break;
        if (c->place_job) nanosleep(&(struct timespec){0, 1000000}, nullptr);
    }
    for (size_t i = 0; c->pipes && i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        for (size_t j = 0; pr->ins && j < pr->p->n_inputs; j++) {
            in_rt *r = &pr->ins[j];
            in_stop(r);
            if (r->timer) event_free(r->timer);
            if (r->idle) event_free(r->idle);
            free(r->err);
            free(r->path);
            if (r->st) r->st->last_error = nullptr;
        }
        for (size_t j = 0; pr->outs && j < pr->p->n_outputs; j++) {
            out_rt *o = &pr->outs[j];
            bsub_free(o->sub);
            st_enreg_free(o->enr);
            st_enreg_etat_free(&o->vu);
            if (enregistre(o)) o->st->last_error = nullptr;
            if (o->timer) event_free(o->timer);
            if (o->wtimer) event_free(o->wtimer);
            if (o->idle) event_free(o->idle);
            if (o->fr.ev) event_free(o->fr.ev);
            if (o->rate_timer) event_free(o->rate_timer);
            free(o->table);
            free(o->rate);
            bcast_close(&o->adapted);
            if (o->has_shaper) st_shaper_free(&o->shaper);
            free(o->sample);
            free(o->rtcm.stats);
            free(o->first);
            st_secret_free(&o->pw);
            ge_ds_free(&o->ca);
            st_secret_free(&o->lc_pw);
            st_lc_attempts_free(&o->att);
            free(o->user);
            free(o->dir);
            free(o->err);
            if (o->st) o->st->last_error = nullptr;
        }
        for (size_t k = 0; k < pr->n_comp; k++) bsub_free(pr->comp[k]);
        free(pr->comp);
        bsub_free(pr->sq_sub);
        st_imu_free(pr->imu);
        st_sigqual_task_free(pr->sq);
        free(pr->ins);
        free(pr->outs);
        bcast_close(&pr->btx);
        if (pr->tick) event_free(pr->tick);
        if (pr->deadline) event_free(pr->deadline);
        st_capture_free(pr->capture);
        st_router_free(pr->router);
        st_releve_free(pr->releve);
    }
    for (size_t i = 0; i < c->n_raws; i++) {
        bcast_close(&c->raws[i]->ch);
        free(c->raws[i]->id);
        free(c->raws[i]);
    }
    free(c->raws);
    /* Après les tâches RINEX : leurs fils demandent la place jusqu'au bout. */
    if (c->place_job)
        c->place_job->c = nullptr; /* le passage libère `place` */
    else
        st_place_free(c->place);
    free(c->pipes);
    free(c->dir);
    free(c);
    return true;
}

/* ---- InputCtl ------------------------------------------------------------------------------ */

static in_rt *find_input(st_chaines *c, const char *pipeline, size_t idx)
{
    for (size_t i = 0; c && i < c->n; i++)
        if (c->pipes[i].ins && strcmp(c->pipes[i].p->id, pipeline) == 0 && idx < c->pipes[i].p->n_inputs)
            return &c->pipes[i].ins[idx];
    return nullptr;
}

bool st_chaines_input_pause(st_chaines *c, const char *pipeline, size_t idx)
{
    in_rt *r = find_input(c, pipeline, idx);
    if (!r) return false;
    if (r->running) in_stop(r);
    r->st->state = "maintenance";
    in_set_err(r, nullptr);
    return true;
}

bool st_chaines_input_resume(st_chaines *c, const char *pipeline, size_t idx)
{
    in_rt *r = find_input(c, pipeline, idx);
    if (!r) return false;
    if (!r->running) in_start(r);
    return true;
}

static void watch_cb(bsub *s, void *arg)
{
    rwatch *w = arg;
    uint64_t lagged;
    bframe *f;
    while ((f = bsub_pop(s, &lagged)) != nullptr || lagged) {
        if (!f) continue; /* `RecvError::Lagged(_) => continue` */
        w->fn(w->arg, f->p, f->n);
        bf_unref(f);
    }
}

bool st_chaines_raw_watch(st_chaines *c, const char *chain, st_chaines_raw_fn fn, void *arg)
{
    if (c->stopping) return false;
    bcast *ch = raw_tx(c, chain);
    rwatch *w = ch ? calloc(1, sizeof *w) : nullptr;
    rwatch **v = w ? realloc(c->watch, (c->n_watch + 1) * sizeof *v) : nullptr;
    if (!v) {
        free(w);
        return false;
    }
    c->watch = v;
    *w = (rwatch){.fn = fn, .arg = arg};
    w->sub = bsub_new(c->base, ch, watch_cb, w);
    if (!w->sub) {
        free(w);
        return false;
    }
    c->watch[c->n_watch++] = w;
    return true;
}

/* Propre au C (données Vigie, bouton « Relancer la liaison ») : chaque source NTRIP qui attend
 * sa prochaine tentative repart tout de suite, attente remise à zéro. Une sortie connectée ou en
 * cours de connexion n'est pas touchée. */
size_t st_chaines_reconnect_now(st_chaines *c)
{
    size_t n = 0;
    for (size_t i = 0; c && i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        if (!pr->p->enabled || !pr->outs) continue; /* chaîne suspendue : rien ne tourne */
        for (size_t j = 0; j < pr->p->n_outputs; j++) {
            out_rt *o = &pr->outs[j];
            if (o->o->kind != ST_OUT_NTRIP || !st_output_enabled(o->o) || o->conn || o->open || o->sub || !o->timer ||
                !event_pending(o->timer, EV_TIMEOUT, nullptr))
                continue;
            event_del(o->timer);
            st_backoff_init(&o->bo);
            o->st->has_next_retry_ms = true;
            o->st->next_retry_ms = st_now_ms();
            timer_in(o->timer, 0);
            n++;
        }
    }
    return n;
}

/* ---- Vigie, groupe « état » (propre au C) : rovers servis par les casters locaux ---------------- */
size_t st_chaines_rovers(st_chaines *c, st_chaines_rover_fn fn, void *arg)
{
    size_t n = 0;
    uint64_t now = mono_ms();
    for (size_t i = 0; c && i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        if (!pr->outs) continue;
        for (size_t j = 0; j < pr->p->n_outputs; j++) {
            out_rt *o = &pr->outs[j];
            if (o->o->kind != ST_OUT_NTRIP_CASTER) continue;
            for (client *k = o->clients; k; k = k->next) {
                if (!k->lc || k->phase != 2 || !k->place) continue;
                st_chaines_rover r = {.pipeline = pr->p->id, .mountpoint = o->o->mountpoint, .peer = k->peer,
                                      .since_ms = k->since_ms, .gga = k->gga.last_n ? k->gga.last : nullptr,
                                      .gga_n = k->gga.last_n, .gga_ms = k->gga_ms};
                if (k->wrote_obs && k->last_obs_mono <= now) {
                    r.wrote_obs = true;
                    r.obs_age_ms = now - k->last_obs_mono;
                }
                if (fn) fn(arg, &r);
                n++;
            }
        }
    }
    return n;
}

/* Propre au C (page Vigie Enregistrements, bouton « Réessayer ») : chaque sortie RINEX qui envoie
 * vers un dépôt relance tout de suite sa passe de reprise (renvoi des périodes en échec). */
size_t st_chaines_push_retry_now(st_chaines *c)
{
    size_t n = 0;
    for (size_t i = 0; c && i < c->n; i++) {
        pipe_rt *pr = &c->pipes[i];
        if (!pr->p->enabled || !pr->outs) continue;
        for (size_t j = 0; j < pr->p->n_outputs; j++) {
            out_rt *o = &pr->outs[j];
            if (!o->enr || !o->vu.boucle || !o->o->push) continue;
            st_enreg_reessayer(o->enr);
            n++;
        }
    }
    return n;
}

bool st_chaines_input_paused(st_chaines *c, const char *pipeline, size_t idx, bool *paused)
{
    in_rt *r = find_input(c, pipeline, idx);
    if (!r) return false;
    *paused = !r->running;
    return true;
}
