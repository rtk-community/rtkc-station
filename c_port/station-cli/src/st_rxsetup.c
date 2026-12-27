/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Récepteur depuis l'assistant de mise en route (station-core/src/setup.rs : `sniff`, `gga_llh`,
 * `Sniff::protocol`, `advice`, `detect`, `read_for`, boucle de `survey_start`, `survey_get`,
 * `survey_stop`, `stop_survey`, `rx_profile`, `rx_notes`, `rx_warnings`, `open`, `open_rw`,
 * `rx_preview`, `rx_apply`, `rx_restore`, `diff_json`) ; lot A, tranche 2, point 7 (suite).
 *
 * Servi deux fois : par l'assistant autonome (sans station.toml) et par la maintenance de la
 * station en service (`setup::Maintenance`). Les attentes sur le récepteur (lecture, accusés,
 * vérification) tournent sur un fil POSIX, comme les tâches tokio : la boucle libevent reste libre
 * et répond aux autres requêtes (409 `busy` pendant un envoi, état de la moyenne). La fin d'un fil
 * est signalée par un tube lu sur la boucle ; l'arrêt du programme réveille tous les fils (tube
 * d'arrêt) et les attend. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "cli_int.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/crypto.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_nmea.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_sbf.h"
#include "gnss_engine/ge_ubx.h"
#include "station/st_rinex_run.h"
#include "station/st_system.h"
#include "../../station/src/st_util.h"
#include "../../station-miseenroute/src/sm_util.h"

/* ---- sniff ------------------------------------------------------------------------------- */
static bool is_from(const char *f, const char *w) { return f && !strcmp(f, w); }

bool st_gga_llh(const char *line, size_t n, double llh[3])
{
    gc_gga g;
    if (gc_parse_gga(line, n, &g) != GC_OK || g.quality == 0) return false;
    /* line.split(',').nth(11) */
    size_t k = 0, a = 0;
    bool found = false;
    const char *f = nullptr;
    size_t fl = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && line[i] != ',') continue;
        if (k == 11) {
            f = line + a;
            fl = i - a;
            found = true;
            break;
        }
        k++;
        a = i + 1;
    }
    double sep;
    if (!found || !gc_parse_f64(f, fl, &sep) || !g.has_alt) return false;
    llh[0] = g.lat;
    llh[1] = g.lon;
    llh[2] = g.alt_m + sep;
    return true;
}

void st_sniffx_free(st_sniffx *s)
{
    free(s->types);
    *s = (st_sniffx){0};
}

bool st_sniffx_buf(const uint8_t *b, size_t n, st_sniffx *s)
{
    *s = (st_sniffx){0};
    bool ok = st_sniff_buf(b, n, &s->c);
    bool *seen = calloc(4096, sizeof *seen);
    if (!seen) return false;
    gc_framer fr;
    gc_framer_init(&fr);
    if (gc_framer_push(&fr, b, n) != GC_OK) ok = false;
    gc_frame f;
    while (gc_framer_next_frame(&fr, &f) == GC_OK) {
        uint16_t t = gc_frame_msg_type(f.raw, f.len);
        seen[t & 4095] = true;
        if (t == 1005 || t == 1006) {
            size_t off, pl;
            gc_frame_payload(f.raw, f.len, &off, &pl);
            gc_station_position p;
            if (gc_decode_1005(f.raw + off, pl, &p) == GC_OK) {
                gc_llh l = gc_ecef_to_llh((gc_ecef){p.x, p.y, p.z});
                s->has_pos = true;
                s->pos[0] = l.lat;
                s->pos[1] = l.lon;
                s->pos[2] = l.h;
                s->from = "1005";
            }
        }
    }
    gc_framer_free(&fr);
    size_t nt = 0;
    for (size_t t = 0; t < 4096; t++) nt += seen[t];
    s->types = calloc(nt + 1, sizeof *s->types);
    if (!s->types) ok = false;
    for (size_t t = 0; s->types && t < 4096; t++)
        if (seen[t]) s->types[s->n_types++] = (uint16_t)t;
    free(seen);
    ge_ubx_deframer ud = {0};
    if (ge_ubx_deframer_push(&ud, b, n) != GC_OK) ok = false;
    uint8_t cl, id, *p = nullptr;
    size_t pn = 0;
    while (ge_ubx_deframer_next(&ud, &cl, &id, &p, &pn) == GC_OK) {
        double la, lo, h;
        if (cl == GE_UBX_NAV && id == GE_UBX_PVT && !is_from(s->from, "1005") &&
            ge_ubx_parse_nav_pvt(p, pn, &la, &lo, &h) == GC_OK) {
            s->has_pos = true;
            s->pos[0] = la;
            s->pos[1] = lo;
            s->pos[2] = h;
            s->from = "ubx";
        }
        free(p);
        p = nullptr;
    }
    ge_ubx_deframer_free(&ud);
    ge_sbf_deframer sd = {0};
    if (ge_sbf_deframer_push(&sd, b, n) != GC_OK) ok = false;
    ge_bytes blk = {0};
    while (ge_sbf_deframer_next(&sd, &blk) == GC_OK) {
        double la, lo, h;
        if (ge_sbf_block_id(blk.b, blk.n) == GE_SBF_PVT_GEODETIC && !is_from(s->from, "1005") &&
            ge_sbf_parse_pvt_geodetic(blk.b, blk.n, &la, &lo, &h) == GC_OK) {
            s->has_pos = true;
            s->pos[0] = la;
            s->pos[1] = lo;
            s->pos[2] = h;
            s->from = "sbf";
        }
        ge_bytes_free(&blk);
    }
    ge_sbf_deframer_free(&sd);
    ge_ds t = {0};
    st_utf8_lossy(&t, b, n);
    const char *x = t.s ? t.s : "";
    size_t a = 0;
    for (size_t i = 0; i <= t.len; i++) {
        if (i < t.len && x[i] != '\r' && x[i] != '\n') continue;
        ge_sv l = ge_sv_trim(ge_sv_of(x + a, i - a));
        a = i + 1;
        if (!(l.n > 6 && l.p[0] == '$' && memchr(l.p, '*', l.n))) continue;
        double llh[3];
        if (!is_from(s->from, "1005") && !is_from(s->from, "ubx") && !memcmp(l.p + 3, "GGA", 3) &&
            st_gga_llh(l.p, l.n, llh)) {
            s->has_pos = true;
            memcpy(s->pos, llh, sizeof llh);
            s->from = "gga";
        }
    }
    if (t.oom) ok = false;
    ge_ds_free(&t);
    return ok;
}

const char *st_sniff_protocol(const st_sniff *s)
{
    bool r = s->rtcm_frames >= 2, n = s->nmea_sentences >= 2, u = s->ubx_frames >= 2;
    if (!r && s->ubx_rawx >= 1) return "ubx_brut";
    if (!r && s->sbf_meas >= 1) return "sbf_brut";
    if (!r && s->sbf_blocks >= 2) return "sbf";
    if (r && !(n || u)) return "rtcm";
    if (r) return "mixte";
    if (u && !n) return "ubx";
    if (n || u) return "nmea";
    return "inconnu";
}

const char *st_sniff_advice(const st_sniff *s)
{
    const char *p = st_sniff_protocol(s);
    if (!strcmp(p, "rtcm") && s->has_observations) return "Flux RTCM 3 avec observations : prêt pour une base.";
    if (!strcmp(p, "rtcm"))
        return "Flux RTCM 3 sans observations (MSM) : configurez le récepteur pour émettre des MSM4 ou MSM7.";
    if (!strcmp(p, "mixte"))
        return "RTCM 3 mêlé de NMEA ou UBX : la station ne garde que le RTCM ; mieux vaut un port réservé au RTCM.";
    if (!strcmp(p, "nmea"))
        return "NMEA seulement : le récepteur doit être configuré en base RTCM 3 (MSM, 1005, éphémérides).";
    if (!strcmp(p, "ubx_brut"))
        return "Données brutes u-blox (UBX RAWX, comme avec RTKBase) : la station les convertit elle-même en RTCM 3 "
               "(MSM7 et éphémérides si le récepteur sort aussi SFRBX) ; prêt pour une base.";
    if (!strcmp(p, "ubx"))
        return "UBX sans mesures brutes : activez la sortie RXM-RAWX et RXM-SFRBX (données brutes, comme RTKBase) ou "
               "la sortie RTCM 3 du récepteur sur ce port.";
    if (!strcmp(p, "sbf_brut"))
        return "Données brutes Septentrio (SBF MeasEpoch, comme avec RTKBase) : la station les convertit elle-même en "
               "RTCM 3 (MSM7, et éphémérides si le récepteur sort aussi les trames de navigation brutes GPSRawCA, "
               "GALRawINAV, GLORawCA, BDSRaw) ; prêt pour une base.";
    if (!strcmp(p, "sbf"))
        return "SBF sans mesures : activez le bloc MeasEpoch et les trames de navigation brutes (réglage SBF de "
               "RTKBase) ou la sortie RTCM 3 du récepteur sur ce port.";
    return "";
}

/* ---- Moyenne de position : un morceau lu ------------------------------------------------- */
bool st_survey_feed_init(st_survey_feed *f)
{
    *f = (st_survey_feed){0};
    f->fr = calloc(1, sizeof(gc_framer));
    f->sbf = calloc(1, sizeof(ge_sbf_deframer));
    f->ubx = calloc(1, sizeof(ge_ubx_deframer));
    if (!f->fr || !f->sbf || !f->ubx) {
        free(f->fr);
        free(f->sbf);
        free(f->ubx);
        *f = (st_survey_feed){0};
        return false;
    }
    gc_framer_init(f->fr);
    return true;
}

void st_survey_feed_free(st_survey_feed *f)
{
    if (f->fr) gc_framer_free(f->fr);
    if (f->sbf) ge_sbf_deframer_free(f->sbf);
    if (f->ubx) ge_ubx_deframer_free(f->ubx);
    free(f->fr);
    free(f->sbf);
    free(f->ubx);
    ge_ds_free(&f->text);
    *f = (st_survey_feed){0};
}

static void push_llh(st_survey_feed *f, double lat, double lon, double h)
{
    gc_ecef e = gc_llh_to_ecef((gc_llh){lat, lon, h});
    double p[3] = {e.x, e.y, e.z};
    st_accum_push(&f->pts, p);
}

void st_survey_feed_push(st_survey_feed *f, const uint8_t *b, size_t n)
{
    if (gc_framer_push(f->fr, b, n) != GC_OK) f->oom = true;
    gc_frame fm;
    while (gc_framer_next_frame(f->fr, &fm) == GC_OK) {
        uint16_t t = gc_frame_msg_type(fm.raw, fm.len);
        if (t != 1005 && t != 1006) continue;
        size_t off, pl;
        gc_frame_payload(fm.raw, fm.len, &off, &pl);
        gc_station_position p;
        if (gc_decode_1005(fm.raw + off, pl, &p) != GC_OK) continue;
        if (!is_from(f->from, "1005")) {
            f->pts = (st_accum){0};
            f->from = "1005";
        }
        double q[3] = {p.x, p.y, p.z};
        st_accum_push(&f->pts, q);
    }
    /* Septentrio en SBF : position du récepteur (PVTGeodetic), préférée au GGA. */
    if (!is_from(f->from, "1005")) {
        if (ge_sbf_deframer_push(f->sbf, b, n) != GC_OK) f->oom = true;
        ge_bytes blk = {0};
        while (ge_sbf_deframer_next(f->sbf, &blk) == GC_OK) {
            double la, lo, h;
            if (ge_sbf_parse_pvt_geodetic(blk.b, blk.n, &la, &lo, &h) == GC_OK) {
                if (!is_from(f->from, "sbf")) {
                    f->pts = (st_accum){0};
                    f->from = "sbf";
                }
                push_llh(f, la, lo, h);
            }
            ge_bytes_free(&blk);
        }
    }
    /* u-blox en sortie brute : position du récepteur (NAV-PVT), préférée au GGA. */
    if (!is_from(f->from, "1005") && !is_from(f->from, "sbf")) {
        if (ge_ubx_deframer_push(f->ubx, b, n) != GC_OK) f->oom = true;
        uint8_t cl, id, *p = nullptr;
        size_t pn = 0;
        while (ge_ubx_deframer_next(f->ubx, &cl, &id, &p, &pn) == GC_OK) {
            double la, lo, h;
            if (cl == GE_UBX_NAV && id == GE_UBX_PVT && ge_ubx_parse_nav_pvt(p, pn, &la, &lo, &h) == GC_OK) {
                if (!is_from(f->from, "ubx")) {
                    f->pts = (st_accum){0};
                    f->from = "ubx";
                }
                push_llh(f, la, lo, h);
            }
            free(p);
            p = nullptr;
        }
    }
    if (!is_from(f->from, "1005") && !is_from(f->from, "sbf") && !is_from(f->from, "ubx")) {
        st_utf8_lossy(&f->text, b, n);
        if (f->text.oom) f->oom = true;
        for (;;) {
            char *nl = f->text.len ? memchr(f->text.s, '\n', f->text.len) : nullptr;
            if (!nl) break;
            size_t k = (size_t)(nl - f->text.s) + 1;
            ge_sv l = ge_sv_trim(ge_sv_of(f->text.s, k));
            double llh[3];
            if (st_gga_llh(l.p, l.n, llh)) {
                push_llh(f, llh[0], llh[1], llh[2]);
                f->from = "gga";
            }
            memmove(f->text.s, f->text.s + k, f->text.len - k + 1);
            f->text.len -= k;
        }
        if (f->text.len > 8192) {
            f->text.len = 0;
            f->text.s[0] = 0;
        }
    }
}

/* ---- Requêtes ------------------------------------------------------------------------------ */
void st_setup_input_free(st_setup_input *i)
{
    free(i->device);
    free(i->address);
    *i = (st_setup_input){0};
}

void st_rxreq_free(st_rxreq *r)
{
    st_setup_input_free(&r->input);
    free(r->model);
    free(r->port);
    free(r->backup);
    free(r->user);
    if (r->password) {
        OPENSSL_cleanse(r->password, strlen(r->password));
        free(r->password);
    }
    *r = (st_rxreq){0};
}

sj *st_rx_err_json(const char *code, const char *msg)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "error", sj_str(msg)) && sj_set(o, "code", sj_str(code)) && sj_set(o, "retryable", sj_bool(false)) &&
        sj_set(o, "retry_after_s", sj_null()) && sj_set(o, "request_id", sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

/* `json!(i64)` : PosInt ou NegInt. */
static sj *sj_int(int64_t v) { return v < 0 ? sj_i64(v) : sj_u64((uint64_t)v); }

/* ---- Hôte ------------------------------------------------------------------------------------ */
typedef struct rxjob rxjob;

typedef struct {
    bool running;
    uint64_t seconds, elapsed_s, samples;
    const char *from;
    bool has_mean;
    double mean[3], std[3];
    char *error;
} survey_t;

struct st_rxhost {
    struct event_base *base;
    char *config_path;
    bool (*try_lock)(void *);
    void (*unlock)(void *);
    void *lock_arg;
    bool busy;
    int stop[2]; /* tube d'arrêt : lisible quand le programme s'arrête */
    rxjob *jobs;
    pthread_mutex_t mu;
    survey_t sv;
    bool sv_task; /* poignée de la tâche (Some), même terminée */
    pthread_t sv_th;
    int sv_cancel[2];
    st_setup_input sv_in;
    uint64_t sv_seconds;
};

st_rxhost *st_rxhost_new(struct event_base *base, const char *config_path, bool (*try_lock)(void *),
                         void (*unlock)(void *), void *lock_arg)
{
    st_rxhost *h = calloc(1, sizeof *h);
    if (!h) return nullptr;
    h->base = base;
    h->config_path = st_strdup(config_path);
    h->try_lock = try_lock;
    h->unlock = unlock;
    h->lock_arg = lock_arg;
    h->stop[0] = h->stop[1] = -1;
    if (!h->config_path || pipe(h->stop) != 0 || pthread_mutex_init(&h->mu, nullptr) != 0) {
        if (h->stop[0] >= 0) {
            close(h->stop[0]);
            close(h->stop[1]);
        }
        free(h->config_path);
        free(h);
        return nullptr;
    }
    (void)fcntl(h->stop[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(h->stop[1], F_SETFD, FD_CLOEXEC);
    return h;
}

static bool host_lock(st_rxhost *h)
{
    if (h->try_lock) return h->try_lock(h->lock_arg);
    if (h->busy) return false;
    h->busy = true;
    return true;
}

static void host_unlock(st_rxhost *h)
{
    if (h->unlock)
        h->unlock(h->lock_arg);
    else
        h->busy = false;
}

bool st_rxhost_busy(st_rxhost *h) { return h->busy; }

/* `config_dir` : parent de la configuration, sinon « . ». */
static void config_dir(const st_rxhost *h, ge_ds *d)
{
    if (!st_rs_parent(h->config_path, d) || !d->len) {
        ge_ds_free(d);
        ge_ds_cat(d, ".");
    }
}

/* ---- Liaison ----------------------------------------------------------------------------------- */
typedef struct {
    int fd, cancel;
} lk_t;

/* Lecture avec délai ; arrêt demandé : -1 et ECANCELED. */
static ssize_t lk_read(void *ctx, uint8_t *b, size_t n, int64_t ms)
{
    lk_t *l = ctx;
    int64_t end = st_rx_now_ms() + ms;
    for (;;) {
        int64_t left = end - st_rx_now_ms();
        if (left < 0) left = 0;
        struct pollfd p[2] = {{.fd = l->fd, .events = POLLIN}, {.fd = l->cancel, .events = POLLIN}};
        int r = poll(p, 2, left > INT_MAX ? INT_MAX : (int)left);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return -1;
        if (p[1].revents) {
            errno = ECANCELED;
            return -1;
        }
        if (r == 0) return -2;
        ssize_t k = read(l->fd, b, n);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        return k;
    }
}

static int lk_write(void *ctx, const uint8_t *p, size_t n)
{
    lk_t *l = ctx;
    while (n) {
        struct pollfd cancel = {.fd = l->cancel, .events = POLLIN};
        if (poll(&cancel, 1, 0) != 0) return ECANCELED;
        ssize_t k = write(l->fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && errno == EAGAIN) {
            struct pollfd q[2] = {{.fd = l->fd, .events = POLLOUT}, {.fd = l->cancel, .events = POLLIN}};
            int ready = poll(q, 2, 1500);
            if (ready < 0 && errno != EINTR) return errno;
            if (!ready) return ETIMEDOUT;
            if (q[1].revents) return ECANCELED;
            continue;
        }
        if (k < 0) return errno;
        if (k == 0) return EPIPE;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

/* Fermeture comme `TTYPort::drop` de serialport : exclusivité levée (TIOCNXCL), puis close ; sur
 * une socket, l'ioctl échoue sans effet. */
static void lk_close(int fd)
{
    (void)ioctl(fd, TIOCNXCL);
    close(fd);
}

/* `open(i, baud)` (lecture seule) : 0, ou -1 et le texte `{:#}`. */
static int open_ro(const st_setup_input *in, uint32_t baud, int cancel, int *fd, ge_ds *err)
{
    st_err e = {0};
    int r;
    if (in->tcp) {
        r = st_rx_tcp_open(in->address, 8000, cancel, fd, &e);
        if (r == -2) {
            st_err_free(&e);
            ge_ds_cat(err, "délai de connexion dépassé");
            return -1;
        }
    } else {
        r = st_rx_serial_open(in->device, baud, fd, &e);
        if (r) st_err_context(&e, "ouverture de %s", in->device);
    }
    if (r) st_err_alt(err, &e);
    st_err_free(&e);
    return r ? -1 : 0;
}

/* `open_rw(i)` : refus si un autre programme tient le port série ; target : « … à N bauds » ou
 * « réseau … ». */
static int open_rw(const st_setup_input *in, int cancel, int *fd, ge_ds *target, ge_ds *err)
{
    if (!in->tcp) {
        ge_ds who = {0};
        st_rx_holders(in->device, &who);
        if (who.len) {
            st_ds_printf(err, "%s est ouvert par %s : arrêtez ce programme avant de configurer le récepteur", in->device,
                         who.s);
            ge_ds_free(&who);
            return -1;
        }
        ge_ds_free(&who);
        uint32_t b = in->has_baud ? in->baud : 115200;
        if (open_ro(in, b, cancel, fd, err)) return -1;
        st_ds_printf(target, "%s à %u bauds", in->device, (unsigned)b);
        return 0;
    }
    if (open_ro(in, 0, cancel, fd, err)) return -1;
    st_ds_printf(target, "réseau %s", in->address);
    return 0;
}

/* `read_for(r, d, max)` : jusqu'au délai, à la fin, à une erreur ou à max octets (par 4 096). */
static void read_for(lk_t *l, int64_t ms, size_t max, ge_ds *out)
{
    int64_t end = st_rx_now_ms() + ms;
    uint8_t buf[4096];
    while (out->len < max) {
        int64_t left = end - st_rx_now_ms();
        ssize_t k = lk_read(l, buf, sizeof buf, left < 0 ? 0 : left);
        if (k <= 0) break;
        ge_ds_catn(out, (const char *)buf, (size_t)k);
    }
}

/* ---- Fils ---------------------------------------------------------------------------------------- */
typedef struct {
    st_rx_model model;
    uint32_t systems[4];
    st_base_setup setup;
    st_rxlogin login;
    bool has_login;
    st_rxcmds cmds;
    bool has_baud;
    uint32_t nb;
    ge_ds bframe;
} rxplan;

struct rxjob {
    st_rxhost *h;
    int op; /* 0 aperçu, 1 envoi, 2 retour arrière, 3 détection, 4 réglage conseillé */
    st_rxreq req;
    rxplan *plan;
    sj *out; /* aperçu : réponse à compléter */
    bool locked;
    st_rxhost_done done;
    void *arg;
    int status;
    sj *body;
    ge_ds log;
    pthread_t th;
    bool th_live;
    int pipe[2];
    struct event *ev;
    rxjob *next;
};

static void plan_free(rxplan *p)
{
    if (!p) return;
    st_rxcmds_free(&p->cmds);
    if (p->has_login) st_rxlogin_free(&p->login);
    ge_ds_free(&p->bframe);
    free(p);
}

static void job_free(rxjob *j)
{
    if (j->ev) event_free(j->ev);
    if (j->pipe[0] >= 0) close(j->pipe[0]);
    if (j->pipe[1] >= 0) close(j->pipe[1]);
    st_rxreq_free(&j->req);
    plan_free(j->plan);
    sj_free(j->out);
    sj_free(j->body);
    ge_ds_free(&j->log);
    free(j);
}

static void set_result(rxjob *j, int status, sj *body)
{
    j->status = status;
    j->body = body;
}

static void set_err(rxjob *j, int status, const char *code, const char *msg)
{
    set_result(j, status, st_rx_err_json(code, msg));
}

static void run_detect(rxjob *j);
static void run_preview(rxjob *j);
static void run_apply(rxjob *j);
static void run_restore(rxjob *j);

static void *job_main(void *arg)
{
    rxjob *j = arg;
    switch (j->op) {
    case 0: run_preview(j); break;
    case 1:
    case 4: run_apply(j); break;
    case 2: run_restore(j); break;
    default: run_detect(j); break;
    }
    ssize_t w;
    do w = write(j->pipe[1], "x", 1);
    while (w < 0 && errno == EINTR);
    return nullptr;
}

static void job_unlink(rxjob *j)
{
    for (rxjob **p = &j->h->jobs; *p; p = &(*p)->next)
        if (*p == j) {
            *p = j->next;
            return;
        }
}

static void job_ready(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    rxjob *j = arg;
    pthread_join(j->th, nullptr);
    j->th_live = false;
    job_unlink(j);
    if (j->locked) host_unlock(j->h);
    if (j->log.len) st_log("info", "station_core::setup", "%s", j->log.s);
    sj *b = j->body;
    j->body = nullptr;
    if (!b) {
        j->status = 500;
        b = st_rx_err_json("internal", "mémoire épuisée");
    }
    j->done(j->arg, j->status, b);
    job_free(j);
}

/* Lance le fil ; faux (job libéré, verrou rendu) si le système refuse. */
static bool job_start(rxjob *j)
{
    st_rxhost *h = j->h;
    j->pipe[0] = j->pipe[1] = -1;
    if (pipe(j->pipe) != 0) goto fail;
    (void)fcntl(j->pipe[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(j->pipe[1], F_SETFD, FD_CLOEXEC);
    j->ev = event_new(h->base, j->pipe[0], EV_READ, job_ready, j);
    if (!j->ev || event_add(j->ev, nullptr) != 0) goto fail;
    if (pthread_create(&j->th, nullptr, job_main, j) != 0) goto fail;
    j->th_live = true;
    j->next = h->jobs;
    h->jobs = j;
    return true;
fail:
    if (j->locked) host_unlock(h);
    job_free(j);
    return false;
}

static rxjob *job_new(st_rxhost *h, int op, st_rxhost_done done, void *arg)
{
    rxjob *j = calloc(1, sizeof *j);
    if (!j) return nullptr;
    j->h = h;
    j->op = op;
    j->done = done;
    j->arg = arg;
    j->pipe[0] = j->pipe[1] = -1;
    return j;
}

/* ---- Moyenne -------------------------------------------------------------------------------------- */
static void *survey_main(void *arg)
{
    st_rxhost *h = arg;
    int cancel = h->sv_cancel[0];
    uint32_t baud = h->sv_in.tcp ? 0 : h->sv_in.has_baud ? h->sv_in.baud : 115200;
    int fd = -1;
    ge_ds e = {0};
    if (open_ro(&h->sv_in, baud, cancel, &fd, &e)) {
        struct pollfd q = {.fd = cancel, .events = POLLIN};
        bool cancelled = poll(&q, 1, 0) > 0;
        if (!cancelled) {
            pthread_mutex_lock(&h->mu);
            h->sv.running = false;
            free(h->sv.error);
            h->sv.error = st_strdup(e.s ? e.s : "");
            pthread_mutex_unlock(&h->mu);
        }
        ge_ds_free(&e);
        return nullptr;
    }
    st_survey_feed f;
    lk_t l = {fd, cancel};
    bool cancelled = false;
    if (st_survey_feed_init(&f)) {
        int64_t t0 = st_rx_now_ms();
        uint8_t buf[4096];
        uint64_t limit_ms = h->sv_seconds * 1000;
        while ((uint64_t)(st_rx_now_ms() - t0) < limit_ms) {
            ssize_t k = lk_read(&l, buf, sizeof buf, 5000);
            size_t n = 0;
            if (k < 0 && errno == ECANCELED) {
                cancelled = true;
                break;
            }
            if (k == 0 || k == -1) {
                pthread_mutex_lock(&h->mu);
                free(h->sv.error);
                h->sv.error = st_strdup("le récepteur ne répond plus");
                pthread_mutex_unlock(&h->mu);
                break;
            }
            if (k > 0) n = (size_t)k;
            st_survey_feed_push(&f, buf, n);
            double llh[3], sd[3];
            bool has = st_accum_result(&f.pts, llh, sd);
            pthread_mutex_lock(&h->mu);
            h->sv.elapsed_s = (uint64_t)(st_rx_now_ms() - t0) / 1000;
            h->sv.samples = f.pts.n;
            h->sv.from = f.from;
            if (has) {
                h->sv.has_mean = true;
                memcpy(h->sv.mean, llh, sizeof llh);
                memcpy(h->sv.std, sd, sizeof sd);
            }
            pthread_mutex_unlock(&h->mu);
        }
        st_survey_feed_free(&f);
    }
    lk_close(fd);
    if (!cancelled) {
        pthread_mutex_lock(&h->mu);
        h->sv.running = false;
        pthread_mutex_unlock(&h->mu);
    }
    return nullptr;
}

/* `t.abort()` sur la poignée gardée : vrai s'il y en avait une. */
static bool survey_abort(st_rxhost *h)
{
    if (!h->sv_task) return false;
    ssize_t w;
    do w = write(h->sv_cancel[1], "x", 1);
    while (w < 0 && errno == EINTR);
    pthread_join(h->sv_th, nullptr);
    close(h->sv_cancel[0]);
    close(h->sv_cancel[1]);
    st_setup_input_free(&h->sv_in);
    h->sv_task = false;
    return true;
}

void st_rxhost_survey_stop(st_rxhost *h)
{
    (void)survey_abort(h);
    pthread_mutex_lock(&h->mu);
    h->sv.running = false;
    pthread_mutex_unlock(&h->mu);
}

/* `stop_survey` des opérations sur le récepteur. */
static void stop_survey(st_rxhost *h)
{
    if (survey_abort(h)) {
        pthread_mutex_lock(&h->mu);
        h->sv.running = false;
        pthread_mutex_unlock(&h->mu);
    }
}

bool st_rxhost_survey_start(st_rxhost *h, const st_setup_input *in, uint64_t seconds)
{
    (void)survey_abort(h);
    pthread_mutex_lock(&h->mu);
    free(h->sv.error);
    h->sv = (survey_t){.running = true, .seconds = seconds};
    pthread_mutex_unlock(&h->mu);
    const char *src = in->tcp ? in->address : in->device;
    h->sv_in = (st_setup_input){.tcp = in->tcp, .has_baud = in->has_baud, .baud = in->baud};
    char *dup = st_strdup(src ? src : "");
    if (in->tcp)
        h->sv_in.address = dup;
    else
        h->sv_in.device = dup;
    h->sv_seconds = seconds;
    if (!dup || pipe(h->sv_cancel) != 0) {
        st_setup_input_free(&h->sv_in);
        return false;
    }
    if (pthread_create(&h->sv_th, nullptr, survey_main, h) != 0) {
        close(h->sv_cancel[0]);
        close(h->sv_cancel[1]);
        st_setup_input_free(&h->sv_in);
        return false;
    }
    h->sv_task = true;
    return true;
}

static void w_f64(ge_ds *d, double v)
{
    sj *x = sj_f64(v);
    if (x)
        sj_write(d, x);
    else
        ge_ds_cat(d, "null");
    sj_free(x);
}

static void w_str(ge_ds *d, const char *s)
{
    sj *x = sj_str(s);
    if (x) sj_write(d, x);
    sj_free(x);
}

/* `Json(Survey)` : champs dans l'ordre de la structure. */
void st_rxhost_survey_json(st_rxhost *h, ge_ds *d)
{
    pthread_mutex_lock(&h->mu);
    survey_t s = h->sv;
    st_ds_printf(d, "{\"running\":%s,\"seconds\":%llu,\"elapsed_s\":%llu,\"samples\":%llu,\"from\":",
                 s.running ? "true" : "false", (unsigned long long)s.seconds, (unsigned long long)s.elapsed_s,
                 (unsigned long long)s.samples);
    if (s.from)
        w_str(d, s.from);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"mean\":");
    if (s.has_mean) {
        ge_ds_cat(d, "{\"lat\":");
        w_f64(d, s.mean[0]);
        ge_ds_cat(d, ",\"lon\":");
        w_f64(d, s.mean[1]);
        ge_ds_cat(d, ",\"h\":");
        w_f64(d, s.mean[2]);
        ge_ds_cat(d, "}");
    } else {
        ge_ds_cat(d, "null");
    }
    ge_ds_cat(d, ",\"std_enu_m\":");
    if (s.has_mean) {
        for (int i = 0; i < 3; i++) {
            ge_ds_cat(d, i ? "," : "[");
            w_f64(d, s.std[i]);
        }
        ge_ds_cat(d, "]");
    } else {
        ge_ds_cat(d, "null");
    }
    ge_ds_cat(d, ",\"error\":");
    if (s.error)
        w_str(d, s.error);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, "}");
    pthread_mutex_unlock(&h->mu);
}

void st_rxhost_free(st_rxhost *h)
{
    if (!h) return;
    ssize_t w;
    do w = write(h->stop[1], "x", 1);
    while (w < 0 && errno == EINTR);
    (void)survey_abort(h);
    while (h->jobs) {
        rxjob *j = h->jobs;
        h->jobs = j->next;
        if (j->th_live) pthread_join(j->th, nullptr);
        sj_free(j->body);
        j->body = nullptr;
        j->done(j->arg, -1, nullptr);
        job_free(j);
    }
    close(h->stop[0]);
    close(h->stop[1]);
    pthread_mutex_destroy(&h->mu);
    free(h->sv.error);
    free(h->config_path);
    free(h);
}

/* ---- detect ------------------------------------------------------------------------------------------ */
static const uint32_t BAUDS[] = {115200, 460800, 230400, 921600, 38400, 57600, 9600};

static sj *u64_arr16(const uint16_t *v, size_t n)
{
    sj *a = sj_arr();
    for (size_t i = 0; a && i < n; i++)
        if (!sj_push(a, sj_u64(v[i]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

static sj *llh_json(const double p[3])
{
    sj *o = sj_obj();
    if (o && sj_set(o, "lat", sj_f64(p[0])) && sj_set(o, "lon", sj_f64(p[1])) && sj_set(o, "h", sj_f64(p[2]))) return o;
    sj_free(o);
    return nullptr;
}

static void run_detect(rxjob *j)
{
    st_rxhost *h = j->h;
    const st_setup_input *in = &j->req.input;
    uint32_t one;
    const uint32_t *bauds = BAUDS;
    size_t nb = sizeof BAUDS / sizeof BAUDS[0];
    if (in->tcp) {
        one = 0;
        bauds = &one;
        nb = 1;
    } else if (in->has_baud) {
        one = in->baud;
        bauds = &one;
        nb = 1;
    }
    sj *tried = sj_arr();
    ge_ds last_err = {0};
    bool has_err = false;
    for (size_t i = 0; tried && i < nb; i++) {
        uint32_t b = bauds[i];
        int fd = -1;
        ge_ds e = {0};
        if (open_ro(in, b, h->stop[0], &fd, &e)) {
            ge_ds_free(&last_err);
            last_err = e;
            has_err = true;
            break;
        }
        lk_t l = {fd, h->stop[0]};
        ge_ds buf = {0};
        read_for(&l, in->tcp ? 5000 : 3000, 256 * 1024, &buf);
        /* Flux reconnu mais pas encore de position : la 1005 n'arrive souvent que toutes les 10 s. */
        st_sniffx first;
        bool ok1 = st_sniffx_buf((const uint8_t *)(buf.s ? buf.s : ""), buf.len, &first);
        if (ok1 && strcmp(st_sniff_protocol(&first.c), "inconnu") != 0 && !first.has_pos) {
            ge_ds more = {0};
            read_for(&l, 11000, 256 * 1024, &more);
            ge_ds_catn(&buf, more.s ? more.s : "", more.len);
            ge_ds_free(&more);
        }
        st_sniffx_free(&first);
        lk_close(fd);
        st_sniffx s;
        bool ok = st_sniffx_buf((const uint8_t *)(buf.s ? buf.s : ""), buf.len, &s) && !buf.oom;
        ge_ds_free(&buf);
        const char *p = st_sniff_protocol(&s.c);
        sj *t = sj_obj();
        bool tk = ok && sj_set(t, "baud", sj_u64(b)) && sj_set(t, "bytes", sj_u64(s.c.bytes)) &&
                  sj_set(t, "protocol", sj_str(p));
        if (!tk) sj_free(t);
        if (!tk || !sj_push(tried, t)) {
            st_sniffx_free(&s);
            sj_free(tried);
            tried = nullptr;
            break;
        }
        if (strcmp(p, "inconnu") != 0) {
            sj *o = sj_obj();
            bool good = sj_set(o, "tried", tried) && sj_set(o, "found", sj_bool(true)) &&
                        sj_set(o, "baud", b > 0 ? sj_u64(b) : sj_null()) &&
                        sj_set(o, "protocol", sj_str(p)) && sj_set(o, "rtcm_types", u64_arr16(s.types, s.n_types)) &&
                        sj_set(o, "has_observations", sj_bool(s.c.has_observations)) &&
                        sj_set(o, "nmea_sentences", sj_u64(s.c.nmea_sentences)) &&
                        sj_set(o, "ubx_frames", sj_u64(s.c.ubx_frames)) && sj_set(o, "ubx_rawx", sj_u64(s.c.ubx_rawx)) &&
                        sj_set(o, "sbf_blocks", sj_u64(s.c.sbf_blocks)) && sj_set(o, "sbf_meas", sj_u64(s.c.sbf_meas)) &&
                        sj_set(o, "position", s.has_pos ? llh_json(s.pos) : sj_null()) &&
                        sj_set(o, "position_from", s.from ? sj_str(s.from) : sj_null()) &&
                        sj_set(o, "advice", sj_str(st_sniff_advice(&s.c)));
            st_sniffx_free(&s);
            ge_ds_free(&last_err);
            if (good)
                set_result(j, 200, o);
            else
                sj_free(o);
            return;
        }
        st_sniffx_free(&s);
    }
    sj *o = sj_obj();
    if (sj_set(o, "tried", tried) && sj_set(o, "found", sj_bool(false)) &&
        sj_set(o, "error", has_err ? sj_str(last_err.s ? last_err.s : "") : sj_null()) &&
        sj_set(o, "advice", sj_str("Vérifiez le câble, l'alimentation et la vitesse du port. Un récepteur neuf ou muet "
                                   "se règle avec « Configurer mon récepteur » (vitesse choisie d'abord pour un port "
                                   "série).")))
        set_result(j, 200, o);
    else
        sj_free(o);
    ge_ds_free(&last_err);
}

bool st_rxhost_detect(st_rxhost *h, st_setup_input *in, st_rxhost_done done, void *arg)
{
    rxjob *j = job_new(h, 3, done, arg);
    if (!j) {
        st_setup_input_free(in);
        return false;
    }
    j->req.input = *in;
    *in = (st_setup_input){0};
    return job_start(j);
}

/* ---- Profil -------------------------------------------------------------------------------------------- */
static int rx_profile(const st_rxhost *h, const st_rxreq *r, rxplan *p, ge_ds *err)
{
    if (st_rx_model_parse(r->model, &p->model, err)) return -1;
    st_rx_port port;
    if (st_rx_port_parse(r->port, &port, err)) return -1;
    p->systems[0] = 'G';
    p->systems[1] = 'R';
    p->systems[2] = 'E';
    p->systems[3] = 'C';
    p->setup = (st_base_setup){.port = port,
                               .rate_hz = r->rate_hz,
                               .msm = 7,
                               .systems = p->systems,
                               .n_systems = 4,
                               .survey_s = 300,
                               .position_every_s = 10,
                               .ephemeris_every_s = 10,
                               .persist = r->persist};
    if (p->model == ST_RX_SEPTENTRIO_MOSAIC) {
        if (r->has_login) {
            if (!st_rxlogin_new(&p->login, r->user, strlen(r->user), r->password, strlen(r->password), err)) return -1;
            p->has_login = true;
        } else {
            ge_ds dir = {0};
            config_dir(h, &dir);
            int lr = st_rxlogin_load(&p->login, dir.s, err);
            ge_ds_free(&dir);
            if (lr < 0) return -1;
            p->has_login = lr == 1;
        }
    }
    if (st_rx_commands(p->model, &p->setup, p->has_login ? &p->login : nullptr, &p->cmds, err)) return -1;
    if (r->has_uart_baud) {
        if (!st_rx_model_is_ublox(p->model)) {
            ge_ds_cat(err, "changement de débit : récepteur u-blox seulement");
            return -1;
        }
        /* Une passerelle réseau a son propre débit : rien à rouvrir ici. */
        if (r->input.tcp) {
            ge_ds_cat(err, "changement de débit : récepteur relié par un port série seulement");
            return -1;
        }
        if (!(r->input.has_baud && r->input.baud == r->uart_baud)) {
            st_rx_list l = {0};
            if (st_rx_ublox_uart_baud(port, r->uart_baud, r->persist, &l, err)) return -1;
            if (l.n) {
                p->bframe = l.v[0];
                l.v[0] = (ge_ds){0};
            }
            st_rx_list_free(&l);
            p->has_baud = true;
            p->nb = r->uart_baud;
        }
    }
    return 0;
}

static bool arr_str(sj *a, const char *s) { return sj_push(a, sj_str(s)); }

static sj *rx_notes(st_rx_model m, const st_rxreq *r)
{
    sj *v = sj_arr();
    if (!v) return nullptr;
    const char *first = "";
    switch (m) {
    case ST_RX_UBLOX_RAW:
        first = "Sortie brute comme RTKBase : mesures RXM-RAWX, navigation RXM-SFRBX et position NAV-PVT à chaque "
                "époque, état de l'antenne MON-RF toutes les 10 s, modèle stationnaire. La station en fait elle-même du "
                "RTCM 3 (MSM7, éphémérides) et ajoute la position déclarée (1005). Rien d'autre n'est touché (NMEA, "
                "RTCM, signaux, débit du port).";
        break;
    case ST_RX_UBLOX_X20P:
        first = "RTCM 3 natif : MSM7 des quatre constellations, 1005 et 1230, levé automatique de 5 minutes dans le "
                "récepteur (la station remplace ensuite sa 1005 par la position déclarée). Le récepteur ne sort pas "
                "d'éphémérides en RTCM.";
        break;
    case ST_RX_UNICORE_UM980:
        first = "RTCM 3 natif : MSM7, 1005, éphémérides et 1230, levé automatique de 5 minutes dans le récepteur (la "
                "station remplace ensuite sa 1005 par la position déclarée).";
        break;
    case ST_RX_SEPTENTRIO_MOSAIC:
        first = "RTCM 3 natif : MSM7, 1005, éphémérides et 1230, levé automatique dans le récepteur (la station "
                "remplace ensuite sa 1005 par la position déclarée).";
        break;
    }
    bool ok = arr_str(v, first) &&
              arr_str(v, r->persist ? "Configuration GRAVÉE à la fin : elle survit à une coupure d'alimentation."
                                    : "Rien n'est gravé : couper l'alimentation du récepteur défait l'essai. Gravez une "
                                      "fois l'essai réussi.");
    if (ok && st_rx_model_is_ublox(m))
        ok = arr_str(v, "Les valeurs en vigueur sont relues (UBX-CFG-VALGET, lecture seule) et sauvegardées avant "
                        "l'envoi : un bouton permet ensuite de revenir en arrière.");
    if (ok && m == ST_RX_SEPTENTRIO_MOSAIC)
        ok = arr_str(v, "Firmware 4.15 ou plus récent : le récepteur exige un utilisateur ; donnez-le si l'envoi est "
                        "refusé (« Not authorized »).");
    if (ok)
        ok = arr_str(v, "Clés et commandes encore « à confirmer » sur ce modèle : restez présent au premier envoi ; "
                        "chaque commande attend l'accusé du récepteur, l'envoi s'arrête au premier refus.");
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

static sj *rx_warnings(st_rx_model m, const st_rxreq *r)
{
    sj *v = sj_arr();
    if (!v) return nullptr;
    bool ok = true;
    if (!r->input.tcp && r->input.has_baud) {
        uint32_t b = r->input.baud;
        bool uart = !(strlen(r->port) >= 3 && (r->port[0] | 32) == 'u' && (r->port[1] | 32) == 's' &&
                      (r->port[2] | 32) == 'b');
        bool raised = r->has_uart_baud && r->uart_baud >= 115200;
        if (m == ST_RX_UBLOX_RAW && uart && b < 115200 && !raised) {
            ge_ds t = {0};
            st_ds_printf(&t,
                         "Port série à %u bauds : les données brutes de quatre constellations (3 à 4 ko/s à 1 Hz) n'y "
                         "tiennent pas. Cochez « Passer le port du récepteur à 115 200 bauds », ou branchez le "
                         "récepteur en USB.",
                         (unsigned)b);
            ok = arr_str(v, t.s ? t.s : "");
            ge_ds_free(&t);
        }
    }
    if (ok && r->rate_hz > 1) {
        ge_ds t = {0};
        st_ds_printf(&t, "%u Hz : plus de données pour le caster et les rovers ; 1 Hz suffit à une base.",
                     (unsigned)r->rate_hz);
        ok = arr_str(v, t.s ? t.s : "");
        ge_ds_free(&t);
    }
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

/* Trames VALSET d'un plan (commandes u-blox, puis changement de débit). */
static bool plan_frames(const rxplan *p, uint8_t ***frames, size_t **lens, size_t *nf)
{
    *frames = calloc(p->cmds.n + 2, sizeof **frames);
    *lens = calloc(p->cmds.n + 2, sizeof **lens);
    *nf = 0;
    if (!*frames || !*lens) {
        free(*frames);
        free(*lens);
        *frames = nullptr;
        *lens = nullptr;
        return false;
    }
    for (size_t i = 0; i < p->cmds.n; i++)
        if (p->cmds.v[i].kind == ST_RXCMD_UBX) {
            (*frames)[*nf] = (uint8_t *)p->cmds.v[i].text.s;
            (*lens)[(*nf)++] = p->cmds.v[i].text.len;
        }
    if (p->has_baud) {
        (*frames)[*nf] = (uint8_t *)p->bframe.s;
        (*lens)[(*nf)++] = p->bframe.len;
    }
    return true;
}

static sj *diff_json(const st_ubx_diff *d)
{
    sj *o = sj_obj(), *u = sj_arr(), *ls = sj_arr();
    bool ok = true;
    for (size_t i = 0; ok && i < d->n_unknown; i++) {
        ge_ds n = {0};
        st_ubx_key_name(&n, d->unknown[i]);
        ok = sj_push(u, sj_str(n.s ? n.s : ""));
        ge_ds_free(&n);
    }
    for (size_t i = 0; ok && i < d->n_lines; i++) {
        const st_ubx_line *l = &d->lines[i];
        sj *x = sj_obj();
        ok = sj_set(x, "name", sj_str(l->name ? l->name : "")) &&
             sj_set(x, "current", l->has_current ? sj_int(l->current) : sj_null()) &&
             sj_set(x, "wanted", sj_int(l->wanted)) && sj_set(x, "changes", sj_bool(l->changes));
        if (!ok)
            sj_free(x);
        else
            ok = sj_push(ls, x);
    }
    /* u et ls sont pris par sj_set, même en cas d'échec */
    bool r1 = sj_set(o, "unknown", u), r2 = sj_set(o, "lines", ls);
    if (ok && r1 && r2 && sj_set(o, "changed", sj_u64(d->changed))) return o;
    sj_free(o);
    return nullptr;
}

static sj *steps_json(const st_rxstep *s, size_t n)
{
    sj *a = sj_arr();
    for (size_t i = 0; a && i < n; i++) {
        sj *o = sj_obj(), *rp = sj_obj();
        const char *kind = s[i].reply == ST_REPLY_ACK ? "ack" : s[i].reply == ST_REPLY_REFUSED ? "refused" : "timeout";
        bool ok = sj_set(rp, "kind", sj_str(kind)) &&
                  (s[i].reply != ST_REPLY_REFUSED ||
                   sj_set(rp, "detail", sj_strn(s[i].detail.s ? s[i].detail.s : "", s[i].detail.len)));
        bool r1 = sj_set(o, "reply", rp); /* rp pris */
        ok = ok && r1 && sj_set(o, "index", sj_u64(s[i].index)) &&
             sj_set(o, "command", sj_strn(s[i].command.s ? s[i].command.s : "", s[i].command.len)) &&
             sj_set(o, "ms", sj_u64(s[i].ms));
        if (!ok) sj_free(o);
        if (!ok || !sj_push(a, o)) {
            sj_free(a);
            return nullptr;
        }
    }
    return a;
}

static sj *verif_json(const st_rxreport *r)
{
    if (!r->has_verification) return sj_null();
    sj *o = sj_obj(), *t = sj_obj(), *m = sj_arr();
    bool ok = true;
    for (size_t k = 0; ok && k < 4096; k++)
        if (r->types && r->types[k]) {
            char key[8];
            snprintf(key, sizeof key, "%zu", k);
            ok = sj_set(t, key, sj_u64(r->types[k]));
        }
    for (size_t k = 0; ok && k < r->n_missing; k++) ok = sj_push(m, sj_u64(r->missing[k]));
    bool r1 = sj_set(o, "types", t), r2 = sj_set(o, "missing", m); /* t, m pris */
    if (ok && r1 && r2 && sj_set(o, "seconds", sj_f64(r->seconds)) && sj_set(o, "frames", sj_u64(r->frames)) &&
        sj_set(o, "ubx_rawx", sj_u64(r->rawx)) && sj_set(o, "ubx_sfrbx", sj_u64(r->sfrbx)) &&
        sj_set(o, "ok", sj_bool(r->ok)))
        return o;
    sj_free(o);
    return nullptr;
}

static void err_alt_text(ge_ds *d, st_err *e)
{
    st_err_alt(d, e);
    st_err_free(e);
}

/* ---- rx_preview (u-blox : lecture VALGET) -------------------------------------------------------- */
static void run_preview(rxjob *j)
{
    st_rxhost *h = j->h;
    rxplan *p = j->plan;
    sj *out = j->out;
    j->out = nullptr;
    uint8_t **frames = nullptr;
    size_t *lens = nullptr, nf = 0;
    int fd = -1;
    ge_ds target = {0}, e = {0};
    st_ubx_diff d = {0};
    bool have = false;
    if (!plan_frames(p, &frames, &lens, &nf)) {
        sj_free(out);
        return;
    }
    if (!open_rw(&j->req.input, h->stop[0], &fd, &target, &e)) {
        lk_t l = {fd, h->stop[0]};
        st_rxlink_ms io;
        st_rxlink_ms_init(&io, &l, lk_read, lk_write);
        st_err ee = {0};
        if (st_rx_run_diff(&io.link, frames, lens, nf, &d, &ee))
            err_alt_text(&e, &ee);
        else
            have = true;
        lk_close(fd);
    }
    bool ok;
    if (have) {
        ok = sj_set(out, "diff", diff_json(&d));
        st_ubx_diff_free(&d);
    } else {
        ge_ds m = {0};
        st_ds_printf(&m, "%s : vitesse du port, ou récepteur qui n'est pas un u-blox ?", e.s ? e.s : "");
        ok = sj_set(out, "diff_error", sj_str(m.s ? m.s : ""));
        ge_ds_free(&m);
    }
    free(frames);
    free(lens);
    ge_ds_free(&target);
    ge_ds_free(&e);
    if (ok)
        set_result(j, 200, out);
    else
        sj_free(out);
}

/* create_dir_all */
static int mkdir_all(const char *dir)
{
    struct stat sb;
    if (!*dir || (stat(dir, &sb) == 0 && S_ISDIR(sb.st_mode))) return 0;
    char *c = st_strdup(dir);
    if (!c) return ENOMEM;
    size_t n = strlen(c);
    while (n > 1 && c[n - 1] == '/') c[--n] = 0;
    char *slash = strrchr(c, '/');
    int r = 0;
    if (slash && slash != c) {
        *slash = 0;
        r = mkdir_all(c);
        *slash = '/';
    }
    if (!r && mkdir(c, 0777) != 0 && errno != EEXIST) r = errno;
    if (!r && (stat(c, &sb) != 0 || !S_ISDIR(sb.st_mode))) r = EEXIST;
    free(c);
    return r;
}

/* ---- rx_apply ------------------------------------------------------------------------------------- */
#include "st_rxquick.inc"

static bool complete_keys(const st_ubx_diff *d)
{
    if (!d->n_lines || d->n_unknown) return false;
    for (size_t k = 0; k < d->n_lines; k++)
        if (!d->lines[k].has_current) return false;
    return true;
}

/* Même ouverture pour l'identification, la relecture des valeurs temporaires,
 * les mesures et la confirmation. Aucune sauvegarde de remplacement. */
static bool pending_matches(st_rxlink *io, const sj *saved, rxplan *plan, ge_ds *e)
{
    const char *key = pending_str(saved, "identity"), *model, *port;
    rx_identity identity;
    if (!key || st_rx_identify(io, &model, e, &port, &identity) != 1 ||
        strcmp(model, pending_str(saved, "model")) || (port && strcmp(port, pending_str(saved, "port"))))
        return false;
    if (!st_rx_model_is_ublox(plan->model)) return !strcmp(identity.key, key);
    if (rxid_ubx(io, nullptr, &identity, e) != 1 || strcmp(identity.key, key)) return false;
    uint8_t **frames = nullptr;
    size_t *lens = nullptr, nf = 0;
    st_ubx_diff d = {0};
    st_err err = {0};
    bool ok = false;
    if (plan_frames(plan, &frames, &lens, &nf) && !st_rx_run_diff(io, frames, lens, nf, &d, &err)) {
        ok = complete_keys(&d) && !d.changed;
        st_ubx_diff_free(&d);
    }
    st_err_free(&err);
    free(frames);
    free(lens);
    return ok;
}

static void run_apply(rxjob *j)
{
    st_rxhost *h = j->h;
    rxplan *p = j->plan;
    st_rxreq *r = &j->req;
    bool quick = j->op == 4;
    sj *saved = nullptr;
    const char *model = nullptr;
    rx_listen listen = {0};
    int fd = -1, cancel = h->stop[0];
    ge_ds target = {0}, e = {0}, dir = {0};
    uint8_t **frames = nullptr;
    size_t *lens = nullptr, nf = 0;
    st_ubx_diff d = {0};
    bool have_d = false;
    st_rxreport rep = {0};
    char *backup_name = nullptr;
    bool has_new_baud = false;
    if (quick && !r->save_only && r->observed) {
        quick_result(j, nullptr, nullptr, 200, nullptr, nullptr, nullptr);
        return;
    }
    config_dir(h, &dir);
    if (open_rw(&r->input, cancel, &fd, &target, &e)) goto fail;
    lk_t l = {fd, cancel};
    st_rxlink_ms io;
    if (quick && fcntl(fd, F_SETFL, O_NONBLOCK) < 0) goto fail;
    if (quick && r->save_only) {
        saved = pending_read(dir.s, r->input.device, r->input.baud);
        if (!saved) {
            pending_clear(dir.s, &r->input);
            quick_result(j, nullptr, nullptr, 409, "no_pending", "aucun réglage en attente", nullptr);
            goto out;
        }
        model = pending_str(saved, "model");
        free(r->port);
        r->port = st_strdup(pending_str(saved, "port"));
        r->model = st_strdup(!strncmp(model, "ublox_", 6) ? "ublox_brut" : model);
        if (!r->port || !r->model || rx_profile(h, r, p, &e)) goto fail;
        st_rxlink_ms_init(&io, &l, lk_read, lk_write);
        if (!pending_matches(&io.link, saved, p, &e)) {
            pending_clear(dir.s, &r->input);
            quick_result(j, nullptr, nullptr, 409, "receiver_changed", "récepteur ou réglage non confirmé", nullptr);
            goto out;
        }
        const char *name = pending_str(saved, "backup");
        if (name) backup_name = st_strdup(name);
        st_rxcmds none = {0};
        int check_err = 0;
        if (st_rx_apply_checked(&io.link, p->model, &none, &rep, &check_err)) goto fail;
        if (!rep.ok)
            quick_result(j, model, backup_name, 422, "no_measurements", "aucune mesure reçue", &rep);
        else
            quick_save(j, &io.link, &l, &e, dir.s, model, backup_name, &rep);
        goto out;
    }
    if (quick) {
        listen.l = &l;
        listen.baud = r->input.baud;
        st_rxlink_ms_init(&io, &listen, listen_read, listen_write);
        if (!quick_profile(j, &io.link, &listen, &model, &e)) {
            if (j->body) goto out;
            goto fail;
        }
    } else {
        st_rxlink_ms_init(&io, &l, lk_read, lk_write);
    }
    if (st_rx_model_is_ublox(p->model)) {
        if (!plan_frames(p, &frames, &lens, &nf)) goto oom;
        st_err ee = {0};
        if (st_rx_run_diff(&io.link, frames, lens, nf, &d, &ee)) {
            st_err_context(&ee, "lecture de la configuration en vigueur (rien n'a été envoyé)");
            err_alt_text(&e, &ee);
            goto fail;
        }
        have_d = true;
        if (quick) {
            if (!listening_ok(&listen)) goto fail;
            if (!complete_keys(&d)) {
                quick_result(j, model, nullptr, 502, "backup_failed", "lecture incomplète des réglages", nullptr);
                goto out;
            }
        }
        if (!quick && d.changed == 0 && d.n_unknown == 0 && !r->persist) {
            sj *o = sj_obj();
            if (o && sj_set(o, "already", sj_bool(true)) && sj_set(o, "completed", sj_bool(true)) &&
                sj_set(o, "diff", diff_json(&d)))
                set_result(j, 200, o);
            else
                sj_free(o);
            goto out;
        }
        int mr = mkdir_all(dir.s);
        if (mr) {
            ee = (st_err){0};
            st_err_io(&ee, mr);
            err_alt_text(&e, &ee);
            goto fail;
        }
        char at[32];
        time_t now = time(nullptr);
        struct tm tm;
        gmtime_r(&now, &tm);
        strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%SZ", &tm);
        st_ubx_backup b;
        if (!st_ubx_backup_from_diff(&d, target.s, at, &b)) goto oom;
        ge_ds path = {0};
        int sr = st_rx_backup_save(&b, dir.s, &path, &ee);
        st_ubx_backup_free(&b);
        if (sr) {
            ge_ds_free(&path);
            st_err_context(&ee, "sauvegarde des valeurs en vigueur (rien n'a été envoyé)");
            err_alt_text(&e, &ee);
            goto fail;
        }
        const char *slash = path.s ? strrchr(path.s, '/') : nullptr;
        backup_name = st_strdup(slash ? slash + 1 : path.s ? path.s : "");
        ge_ds_free(&path);
        if (!backup_name) goto oom;
    }
    if (quick) {
        if (!listening_ok(&listen) || rx_stopping(&l)) goto fail;
        if (!listen.identity.key[0]) {
            pending_clear(dir.s, &r->input);
        } else if (!pending_write(dir.s, r, model, backup_name, &listen.identity)) {
            quick_result(j, model, backup_name, 500, "backup_failed", "suivi du réglage impossible", nullptr);
            goto out;
        }
        st_rxlink_ms_init(&io, &l, lk_read, lk_write);
    }
    uint16_t expected[64];
    size_t ne = st_rx_expected_for(p->model, &p->setup, expected);
    int er = 0;
    int rc = quick ? st_rx_apply_checked(&io.link, p->model, &p->cmds, &rep, &er)
                   : st_rx_apply(&io.link, p->model, p->cmds.v, p->cmds.n, expected, ne, 1500,
                                 p->has_baud ? 0 : 12000, &rep, &er);
    if (rc) {
        st_err ee = {0};
        st_err_io(&ee, er);
        err_alt_text(&e, &ee);
        goto fail;
    }
    /* Le profil confirmé dans Entretien remplace le choix de l'Accueil,
     * même s'il est temporaire ou si la réouverture au nouveau débit échoue. */
    if (!quick && rep.completed && rep.n_steps) pending_clear(dir.s, &r->input);
    if (p->has_baud && rep.completed) {
        /* Le récepteur peut accuser à l'ancien débit, ou changer de débit avant : un silence n'est
         * pas un refus. Seul un refus explicite (ACK-NAK) arrête. */
        st_rxcmd bc = {.kind = ST_RXCMD_UBX, .text = p->bframe};
        st_rxreport b = {0};
        if (st_rx_apply(&io.link, p->model, &bc, 1, nullptr, 0, 600, 0, &b, &er)) {
            st_err ee = {0};
            st_err_io(&ee, er);
            err_alt_text(&e, &ee);
            goto fail;
        }
        bool refused = false;
        for (size_t i = 0; i < b.n_steps; i++) refused |= b.steps[i].reply == ST_REPLY_REFUSED;
        st_rxstep *ns = realloc(rep.steps, (rep.n_steps + b.n_steps + 1) * sizeof *ns);
        if (!ns) {
            st_rxreport_free(&b);
            goto oom;
        }
        rep.steps = ns;
        for (size_t i = 0; i < b.n_steps; i++) {
            st_rxstep s = b.steps[i];
            s.index = p->cmds.n;
            if (s.reply == ST_REPLY_TIMEOUT) s.reply = ST_REPLY_ACK;
            rep.steps[rep.n_steps++] = s;
        }
        free(b.steps);
        b.steps = nullptr;
        b.n_steps = 0;
        st_rxreport_free(&b);
        lk_close(fd);
        fd = -1;
        if (refused) {
            rep.completed = false;
        } else {
            struct timespec ts = {0, 300000000};
            nanosleep(&ts, nullptr);
            st_setup_input at = r->input;
            at.has_baud = true;
            at.baud = p->nb;
            ge_ds t2 = {0};
            if (open_rw(&at, cancel, &fd, &t2, &e)) {
                ge_ds_free(&t2);
                goto fail;
            }
            ge_ds_free(&t2);
            l.fd = fd;
            st_rxreport v = {0};
            if (st_rx_apply(&io.link, p->model, nullptr, 0, expected, ne, 1500, 12000, &v, &er)) {
                st_err ee = {0};
                st_err_io(&ee, er);
                err_alt_text(&e, &ee);
                goto fail;
            }
            /* rep.verification = v.verification */
            free(rep.types);
            rep.types = v.types;
            v.types = nullptr;
            rep.has_verification = v.has_verification;
            rep.seconds = v.seconds;
            rep.frames = v.frames;
            memcpy(rep.missing, v.missing, sizeof rep.missing);
            rep.n_missing = v.n_missing;
            rep.rawx = v.rawx;
            rep.sfrbx = v.sfrbx;
            rep.ok = v.ok;
            st_rxreport_free(&v);
            has_new_baud = true;
        }
    }
    /* Utilisateur Septentrio accepté : rangé si demandé (jamais affiché ni journalisé). */
    bool login_saved = false;
    if (r->has_login && rep.n_steps && r->login_save && rep.steps[0].reply == ST_REPLY_ACK && p->cmds.n &&
        p->cmds.v[0].kind == ST_RXCMD_LOGIN) {
        st_rxlogin nl;
        ge_ds m = {0}, lp = {0};
        if (!st_rxlogin_new(&nl, r->user, strlen(r->user), r->password, strlen(r->password), &m)) {
            ge_ds_catn(&e, m.s ? m.s : "", m.len);
            ge_ds_free(&m);
            goto fail;
        }
        bool sv = st_rxlogin_save(&nl, dir.s, &lp, &m);
        st_rxlogin_free(&nl);
        ge_ds_free(&lp);
        if (!sv) {
            ge_ds_catn(&e, m.s ? m.s : "", m.len);
            ge_ds_free(&m);
            goto fail;
        }
        ge_ds_free(&m);
        login_saved = true;
    }
    bool unauthorized = false;
    size_t acks = 0;
    for (size_t i = 0; i < rep.n_steps; i++) {
        acks += rep.steps[i].reply == ST_REPLY_ACK;
        unauthorized |= refused_login(&rep.steps[i]);
    }
    if (quick) {
        bool login_refused = rep.n_steps && p->cmds.n && p->cmds.v[0].kind == ST_RXCMD_LOGIN &&
                             rep.steps[0].reply == ST_REPLY_REFUSED;
        if ((rep.n_steps == 1 && rep.steps[0].reply == ST_REPLY_REFUSED) || login_refused)
            pending_clear(dir.s, &r->input);
        if (login_refused)
            quick_result(j, model, backup_name, 403, "login_refused_mosaic", "connexion refusée", nullptr);
        else if (unauthorized && p->model == ST_RX_SEPTENTRIO_MOSAIC)
            quick_result(j, model, backup_name, 403, "login_required_mosaic", "utilisateur requis", nullptr);
        else if (!rep.completed && rep.n_steps && rep.steps[rep.n_steps - 1].reply == ST_REPLY_REFUSED)
            quick_result(j, model, backup_name, 502, "command_refused", "commande refusée", nullptr);
        else if (!rep.completed)
            quick_result(j, model, backup_name, 502, "receiver", "pas de réponse à la commande", nullptr);
        else if (!rep.ok)
            quick_result(j, model, backup_name, 422, "no_measurements", "aucune mesure reçue", &rep);
        else
            quick_save(j, &io.link, &l, &e, dir.s, model, backup_name, &rep);
        goto out;
    }
    st_ds_printf(&j->log, "assistant : profil %s envoyé à %s : %zu commande(s) accusée(s) sur %zu%s",
                 st_rx_model_name(p->model), target.s ? target.s : "", acks, p->cmds.n,
                 r->persist ? ", gravé" : "");
    size_t total = p->cmds.n + (p->has_baud ? 1 : 0);
    sj *o = sj_obj();
    if (o && sj_set(o, "completed", sj_bool(rep.completed)) && sj_set(o, "steps", steps_json(rep.steps, rep.n_steps)) &&
        sj_set(o, "not_sent", sj_u64(total > rep.n_steps ? total - rep.n_steps : 0)) &&
        sj_set(o, "verification", verif_json(&rep)) &&
        sj_set(o, "new_baud", has_new_baud ? sj_u64(p->nb) : sj_null()) &&
        sj_set(o, "backup", backup_name ? sj_str(backup_name) : sj_null()) &&
        sj_set(o, "persist", sj_bool(r->persist)) && sj_set(o, "login_saved", sj_bool(login_saved)) &&
        sj_set(o, "unauthorized", sj_bool(unauthorized)))
        set_result(j, 200, o);
    else
        sj_free(o);
    goto out;
oom:
    ge_ds_cat(&e, "mémoire épuisée");
fail:
    if (quick && r->save_only) pending_clear(dir.s, &r->input);
    if (quick && listen.observations && listen.baud != r->input.baud)
        quick_baud(j, model, listen.baud);
    else if (quick && listen.observations)
        quick_result(j, model, nullptr, 200, nullptr, nullptr, nullptr);
    else if (quick)
        quick_result(j, model, backup_name, 502, "receiver", "liaison interrompue", nullptr);
    else
        set_err(j, 502, "receiver", e.s ? e.s : "");
out:
    sj_free(saved);
    ge_ds_free(&listen.bytes);
    if (fd >= 0) lk_close(fd);
    if (have_d) st_ubx_diff_free(&d);
    st_rxreport_free(&rep);
    free(frames);
    free(lens);
    free(backup_name);
    ge_ds_free(&target);
    ge_ds_free(&e);
    ge_ds_free(&dir);
}

/* ---- rx_restore ---------------------------------------------------------------------------------- */
#define UART1_BAUDRATE 0x40520001u
#define UART2_BAUDRATE 0x40530001u

static void run_restore(rxjob *j)
{
    st_rxhost *h = j->h;
    const st_rxreq *r = &j->req;
    int fd = -1, cancel = h->stop[0];
    ge_ds dir = {0}, path = {0}, text = {0}, e = {0}, target = {0};
    st_ubx_backup b = {0};
    bool have_b = false;
    st_ubx_kv *items = nullptr;
    size_t ni = 0;
    uint8_t **frames = nullptr;
    size_t *lens = nullptr, nf = 0;
    st_ubx_diff before = {0}, after = {0};
    bool have_before = false, have_after = false;
    st_rxreport rep = {0};
    st_rxcmd *cmds = nullptr;
    config_dir(h, &dir);
    st_rs_join(&path, dir.s, r->backup);
    int rr = st_rx_read_all(path.s, &text);
    if (rr) {
        st_err ee = {0};
        st_err_io(&ee, rr);
        err_alt_text(&e, &ee);
        goto fail;
    }
    ge_ds m = {0};
    int lr = st_ubx_backup_load(text.s ? text.s : "", text.len, path.s, &b, &m);
    if (lr == -2) {
        /* Écart voulu : le texte de serde_json (ligne, colonne) n'est pas reproduit. */
        st_ds_printf(&e, "%s : sauvegarde illisible (JSON)", path.s);
        ge_ds_free(&m);
        goto fail;
    }
    if (lr) {
        ge_ds_catn(&e, m.s ? m.s : "", m.len);
        ge_ds_free(&m);
        goto fail;
    }
    ge_ds_free(&m);
    have_b = true;
    /* Le débit du port reste tel quel : le remettre couperait la liaison en cours. */
    items = calloc(b.n + 1, sizeof *items);
    if (!items) goto oom;
    for (size_t i = 0; i < b.n; i++)
        if (b.values[i].key != UART1_BAUDRATE && b.values[i].key != UART2_BAUDRATE) items[ni++] = b.values[i];
    bool baud_kept = ni < b.n;
    if (!ni) {
        ge_ds_cat(&e, "sauvegarde sans autre valeur que le débit du port");
        goto fail;
    }
    if (!st_ubx_valset_frames(items, ni, r->persist, &frames, &lens, &nf)) goto oom;
    if (open_rw(&r->input, cancel, &fd, &target, &e)) goto fail;
    lk_t l = {fd, cancel};
    st_rxlink_ms io;
        st_rxlink_ms_init(&io, &l, lk_read, lk_write);
    st_err ee = {0};
    if (st_rx_run_diff(&io.link, frames, lens, nf, &before, &ee)) {
        err_alt_text(&e, &ee);
        goto fail;
    }
    have_before = true;
    if (before.changed == 0) {
        pending_restored(dir.s, r);
        sj *o = sj_obj();
        if (o && sj_set(o, "already", sj_bool(true)) && sj_set(o, "completed", sj_bool(true)) &&
            sj_set(o, "conform", sj_bool(true)) && sj_set(o, "baud_kept", sj_bool(baud_kept)))
            set_result(j, 200, o);
        else
            sj_free(o);
        goto out;
    }
    cmds = calloc(nf + 1, sizeof *cmds);
    if (!cmds) goto oom;
    for (size_t i = 0; i < nf; i++) {
        cmds[i].kind = ST_RXCMD_UBX;
        cmds[i].text = (ge_ds){.s = (char *)frames[i], .len = lens[i], .cap = lens[i]};
    }
    int er = 0;
    if (st_rx_apply(&io.link, ST_RX_UBLOX_X20P, cmds, nf, nullptr, 0, 1500, 0, &rep, &er)) {
        st_err_io(&ee, er);
        err_alt_text(&e, &ee);
        goto fail;
    }
    if (rep.completed) {
        if (st_rx_run_diff(&io.link, frames, lens, nf, &after, &ee)) {
            err_alt_text(&e, &ee);
            goto fail;
        }
        have_after = true;
    }
    if (have_after && !after.changed) pending_restored(dir.s, r);
    sj *o = sj_obj();
    if (o && sj_set(o, "completed", sj_bool(rep.completed)) && sj_set(o, "steps", steps_json(rep.steps, rep.n_steps)) &&
        sj_set(o, "conform", sj_bool(have_after && after.changed == 0)) && sj_set(o, "values", sj_u64(ni)) &&
        sj_set(o, "baud_kept", sj_bool(baud_kept)))
        set_result(j, 200, o);
    else
        sj_free(o);
    goto out;
oom:
    ge_ds_cat(&e, "mémoire épuisée");
fail:
    set_err(j, 502, "receiver", e.s ? e.s : "");
out:
    if (fd >= 0) lk_close(fd);
    free(cmds);
    for (size_t i = 0; frames && i < nf; i++) free(frames[i]);
    free(frames);
    free(lens);
    free(items);
    if (have_before) st_ubx_diff_free(&before);
    if (have_after) st_ubx_diff_free(&after);
    st_rxreport_free(&rep);
    if (have_b) st_ubx_backup_free(&b);
    ge_ds_free(&dir);
    ge_ds_free(&path);
    ge_ds_free(&text);
    ge_ds_free(&e);
    ge_ds_free(&target);
}

/* ---- Garde et lancement des opérations sur le récepteur -------------------------------------------- */
static bool backup_name_ok(const char *n)
{
    size_t l = strlen(n);
    return l >= 17 + 5 && !strncmp(n, "ubx-config-avant-", 17) && !strcmp(n + l - 5, ".json") && !strchr(n, '/') &&
           !strchr(n, '\\') && !strstr(n, "..");
}

bool st_rxhost_receiver(st_rxhost *h, int op, st_rxreq *r, st_rxhost_done done, void *arg, int *status, sj **body)
{
    *body = nullptr;
    *status = 500;
    if (op != 0 && !r->confirm) {
        *status = 400;
        *body = st_rx_err_json("not_confirmed", "confirmation du propriétaire attendue : rien n'a été envoyé");
        st_rxreq_free(r);
        return false;
    }
    if (op == 2 && !backup_name_ok(r->backup ? r->backup : "")) {
        *status = 400;
        *body = st_rx_err_json("bad_backup", "sauvegarde inconnue");
        st_rxreq_free(r);
        return false;
    }
    if (!host_lock(h)) {
        *status = 409;
        *body = st_rx_err_json("busy", "une opération est déjà en cours sur le récepteur");
        st_rxreq_free(r);
        return false;
    }
    rxjob *j = job_new(h, op, done, arg);
    if (!j) {
        host_unlock(h);
        st_rxreq_free(r);
        *body = st_rx_err_json("internal", "mémoire épuisée");
        return false;
    }
    j->locked = true;
    j->req = *r;
    *r = (st_rxreq){0};
    if (op != 2) {
        j->plan = calloc(1, sizeof *j->plan);
        ge_ds e = {0};
        if (!j->plan || (op != 4 && rx_profile(h, &j->req, j->plan, &e))) {
            *status = 400;
            *body = st_rx_err_json("bad_profile", e.s ? e.s : "mémoire épuisée");
            ge_ds_free(&e);
            host_unlock(h);
            job_free(j);
            return false;
        }
        ge_ds_free(&e);
    }
    if (op == 0) {
        rxplan *p = j->plan;
        sj *labels = sj_arr(), *o = sj_obj();
        bool ok = labels && o;
        for (size_t i = 0; ok && i < p->cmds.n; i++) {
            ge_ds l = {0};
            st_rxcmd_label(&p->cmds.v[i], &l);
            ok = sj_push(labels, sj_str(l.s ? l.s : ""));
            ge_ds_free(&l);
        }
        if (ok && p->has_baud) {
            st_rxcmd bc = {.kind = ST_RXCMD_UBX, .text = p->bframe};
            ge_ds l = {0};
            st_rxcmd_label(&bc, &l);
            ok = sj_push(labels, sj_str(l.s ? l.s : ""));
            ge_ds_free(&l);
        }
        if (ok) {
            ok = sj_set(o, "commands", labels);
            labels = nullptr;
        }
        ok = ok && sj_set(o, "model", sj_str(st_rx_model_name(p->model))) &&
             sj_set(o, "baud_change", p->has_baud ? sj_u64(p->nb) : sj_null()) &&
             sj_set(o, "notes", rx_notes(p->model, &j->req)) && sj_set(o, "warnings", rx_warnings(p->model, &j->req)) &&
             sj_set(o, "persist", sj_bool(j->req.persist)) &&
             sj_set(o, "restore", sj_bool(st_rx_model_is_ublox(p->model)));
        sj_free(labels);
        if (!ok) {
            sj_free(o);
            host_unlock(h);
            job_free(j);
            *body = st_rx_err_json("internal", "mémoire épuisée");
            return false;
        }
        if (!st_rx_model_is_ublox(p->model)) {
            host_unlock(h);
            job_free(j);
            *status = 200;
            *body = o;
            return false;
        }
        j->out = o;
    }
    stop_survey(h);
    if (!job_start(j)) {
        *body = st_rx_err_json("internal", "mémoire épuisée");
        return false;
    }
    return true;
}
