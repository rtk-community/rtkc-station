/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rinex.rs, parties réseau et en arrière-plan (voir st_rinex_run.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_rinex_run.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>

#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_msm.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_json.h"
#include "station/st_files.h"
#include "station/st_storage_lease.h"
#include "station/st_valid.h"
#include "../../station/src/st_util.h"
#include "st_attente.h"

extern char **environ;


/* Texte de `std::io::Error` d'un errno. */
static void io_text(ge_ds *d, int e)
{
    if (e < 0) e = -e;
    st_ds_printf(d, "%s (os error %d)", strerror(e), e);
}

/* ==== Fil de fond =========================================================================== */
typedef struct bg {
    struct event_base *base;
    st_bg_fn work, done;
    void *ctx;
    int pipe[2];
    pthread_t th;
    bool threaded, mesurable;
    struct event *ev;
    clockid_t horloge;   /* temps de processeur du fil */
    int64_t cpu, depuis; /* au dernier relevé, et depuis quand il ne bouge plus */
    struct bg *suivant;
} bg_t;

static atomic_int bg_actifs; /* fils de fond pas encore finis, tout le programme */
int st_bg_actifs(void) { return atomic_load(&bg_actifs); }

/* Fils de fond lancés par ce fil-ci et pas encore rendus. */
static thread_local bg_t *bg_liste;

int64_t st_bg_avance(void)
{
    const int64_t mono = st_mono_ms();
    int64_t r = mono;
    for (bg_t *b = bg_liste; b; b = b->suivant) {
        struct timespec c;
        if (!b->mesurable || clock_gettime(b->horloge, &c) != 0) continue;
        const int64_t cpu = (int64_t)c.tv_sec * 1000000000 + c.tv_nsec;
        if (cpu != b->cpu) {
            b->cpu = cpu;
            b->depuis = mono;
        }
        if (b->depuis < r) r = b->depuis;
    }
    return r;
}

static void *bg_main(void *p)
{
    bg_t *b = p;
    b->work(b->ctx);
    char c = 'x';
    ssize_t w;
    do w = write(b->pipe[1], &c, 1);
    while (w < 0 && errno == EINTR);
    atomic_fetch_sub(&bg_actifs, 1);
    return nullptr;
}

static void bg_ready(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    bg_t *b = p;
    for (bg_t **q = &bg_liste; *q; q = &(*q)->suivant)
        if (*q == b) {
            *q = b->suivant;
            break;
        }
    if (b->threaded) {
        pthread_join(b->th, nullptr);
        close(b->pipe[0]);
        close(b->pipe[1]);
    }
    event_free(b->ev);
    st_bg_fn done = b->done;
    void *ctx = b->ctx;
    free(b);
    done(ctx);
}

int st_bg_run(struct event_base *base, st_bg_fn work, st_bg_fn done, void *ctx)
{
    bg_t *b = calloc(1, sizeof *b);
    if (!b) return -2;
    *b = (bg_t){.base = base, .work = work, .done = done, .ctx = ctx, .pipe = {-1, -1}};
    if (pipe(b->pipe) == 0) {
        for (int k = 0; k < 2; k++) (void)fcntl(b->pipe[k], F_SETFD, FD_CLOEXEC);
        b->ev = event_new(base, b->pipe[0], EV_READ, bg_ready, b);
        if (b->ev && event_add(b->ev, nullptr) == 0) {
            atomic_fetch_add(&bg_actifs, 1);
            if (pthread_create(&b->th, nullptr, bg_main, b) == 0) {
                b->threaded = true;
                b->mesurable = pthread_getcpuclockid(b->th, &b->horloge) == 0;
                b->cpu = -1;
                b->depuis = st_mono_ms();
                b->suivant = bg_liste;
                bg_liste = b;
                return 0;
            }
            atomic_fetch_sub(&bg_actifs, 1);
            event_del(b->ev);
        }
        if (b->ev) event_free(b->ev);
        close(b->pipe[0]);
        close(b->pipe[1]);
    }
    /* Sans fil : sur place, puis `done` au tour suivant. */
    b->ev = event_new(base, -1, 0, bg_ready, b);
    if (!b->ev) {
        free(b);
        return -2;
    }
    work(ctx);
    event_active(b->ev, EV_TIMEOUT, 0);
    return 0;
}

/* ==== Textes ================================================================================= */
static bool cont(uint8_t b) { return b >= 0x80 && b <= 0xBF; }

void st_utf8_lossy(ge_ds *d, const void *pv, size_t n)
{
    const uint8_t *p = pv;
    size_t i = 0;
    while (i < n) {
        uint8_t b = p[i];
        size_t len = 0, bad = 1;
        if (b < 0x80) {
            len = 1;
        } else if (b >= 0xC2 && b <= 0xDF) {
            if (i + 1 < n && cont(p[i + 1])) len = 2;
        } else if (b >= 0xE0 && b <= 0xEF) {
            uint8_t lo = 0x80, hi = 0xBF;
            if (b == 0xE0) lo = 0xA0;
            if (b == 0xED) hi = 0x9F;
            if (i + 1 < n && p[i + 1] >= lo && p[i + 1] <= hi) {
                bad = 2;
                if (i + 2 < n && cont(p[i + 2])) len = 3;
            }
        } else if (b >= 0xF0 && b <= 0xF4) {
            uint8_t lo = 0x80, hi = 0xBF;
            if (b == 0xF0) lo = 0x90;
            if (b == 0xF4) hi = 0x8F;
            if (i + 1 < n && p[i + 1] >= lo && p[i + 1] <= hi) {
                bad = 2;
                if (i + 2 < n && cont(p[i + 2])) {
                    bad = 3;
                    if (i + 3 < n && cont(p[i + 3])) len = 4;
                }
            }
        }
        if (len) {
            ge_ds_catn(d, (const char *)p + i, len);
            i += len;
        } else {
            ge_ds_cat(d, "\xEF\xBF\xBD");
            i += bad;
        }
    }
}

/* « AAAA-MM-JJTHH:MM:SSZ » (`to_rfc3339_opts(Secs, true)`) d'un instant en ms. */
static void rfc3339_secs(ge_ds *d, int64_t ms)
{
    time_t s = (time_t)(ms >= 0 ? ms / 1000 : -((-ms + 999) / 1000));
    struct tm tm;
    char buf[64];
    if (!gmtime_r(&s, &tm) || !strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm)) {
        ge_ds_cat(d, "1970-01-01T00:00:00Z");
        return;
    }
    ge_ds_cat(d, buf);
}

static int64_t real_clock_ms(void *arg)
{
    (void)arg;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ==== rclone ================================================================================ */
struct st_rclone {
    struct event_base *base;
    pid_t pid;
    int fd[2]; /* sortie, erreurs */
    struct event *ev[2], *timer, *reap;
    ge_ds buf[2];
    bool eof[2];
    char *op;
    st_rclone_cb cb;
    void *arg;
};

static void rc_close(st_rclone *r)
{
    for (int k = 0; k < 2; k++) {
        if (r->ev[k]) event_free(r->ev[k]);
        r->ev[k] = nullptr;
        if (r->fd[k] >= 0) close(r->fd[k]);
        r->fd[k] = -1;
    }
    if (r->timer) event_free(r->timer);
    if (r->reap) event_free(r->reap);
    r->timer = r->reap = nullptr;
}

static void rc_free(st_rclone *r)
{
    rc_close(r);
    ge_ds_free(&r->buf[0]);
    ge_ds_free(&r->buf[1]);
    free(r->op);
    free(r);
}

static void rc_kill(st_rclone *r)
{
    if (r->pid > 0) {
        kill(r->pid, SIGKILL);
        while (waitpid(r->pid, nullptr, 0) < 0 && errno == EINTR) {
        }
        r->pid = -1;
    }
}

static void rc_finish(st_rclone *r, int rc, const char *text, size_t n)
{
    rc_close(r);
    st_rclone_cb cb = r->cb;
    void *arg = r->arg;
    cb(arg, rc, text, n);
    rc_free(r);
}

static void rc_fail(st_rclone *r, const char *msg)
{
    rc_kill(r);
    rc_finish(r, -1, msg, strlen(msg));
}

int st_rclone_outcome(bool success, const char *op, const void *out, size_t nout, const void *err, size_t nerr,
                      ge_ds *text)
{
    if (success) {
        st_utf8_lossy(text, out, nout);
        return text->oom ? -2 : 0;
    }
    ge_ds e = {0};
    st_utf8_lossy(&e, err, nerr);
    ge_lines it;
    ge_lines_init(&it, e.s ? e.s : "", e.len);
    ge_sv line, last = {nullptr, 0};
    bool any = false;
    while (ge_lines_next(&it, &line)) {
        last = line;
        any = true;
    }
    st_ds_printf(text, "rclone %s : ", op);
    if (any)
        ge_ds_sv(text, ge_sv_trim(last));
    else
        ge_ds_cat(text, "échec");
    bool oom = e.oom;
    ge_ds_free(&e);
    return oom || text->oom ? -2 : -1;
}

static void rc_exited(st_rclone *r, int status)
{
    r->pid = -1;
    ge_ds t = {0};
    int rc = st_rclone_outcome(WIFEXITED(status) && WEXITSTATUS(status) == 0, r->op, r->buf[0].s ? r->buf[0].s : "",
                               r->buf[0].len, r->buf[1].s ? r->buf[1].s : "", r->buf[1].len, &t);
    rc_finish(r, rc, t.s ? t.s : "", t.len);
    ge_ds_free(&t);
}

static void rc_try_reap(st_rclone *r)
{
    int status;
    pid_t w;
    do w = waitpid(r->pid, &status, WNOHANG);
    while (w < 0 && errno == EINTR);
    if (w == r->pid) {
        rc_exited(r, status);
        return;
    }
    if (w < 0) { /* déjà attendu ailleurs : succès inconnu */
        r->pid = -1;
        rc_finish(r, -1, "rclone : attente impossible", strlen("rclone : attente impossible"));
        return;
    }
    struct timeval tv = {0, 5000};
    event_add(r->reap, &tv);
}

static void rc_reap_cb(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    rc_try_reap(p);
}

static void rc_timeout_cb(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    st_rclone *r = p;
    ge_ds m = {0};
    st_ds_printf(&m, "rclone %s : plus de 30 min", r->op);
    rc_kill(r);
    rc_finish(r, m.oom ? -2 : -1, m.s ? m.s : "", m.len);
    ge_ds_free(&m);
}

static void rc_read_cb(evutil_socket_t fd, short what, void *p)
{
    (void)what;
    st_rclone *r = p;
    int k = fd == r->fd[0] ? 0 : 1;
    size_t limit = k == 0 ? ST_RCLONE_STDOUT_MAX : ST_RCLONE_STDERR_MAX;
    char buf[16384];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) {
            size_t room = limit + 1 - r->buf[k].len;
            size_t take = (size_t)n < room ? (size_t)n : room;
            ge_ds_catn(&r->buf[k], buf, take);
            if (r->buf[k].oom) {
                rc_kill(r);
                rc_finish(r, -2, "", 0);
                return;
            }
            if (r->buf[k].len > limit) {
                rc_fail(r, "sortie rclone trop volumineuse");
                return;
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        break; /* fin ou erreur */
    }
    event_free(r->ev[k]);
    r->ev[k] = nullptr;
    close(r->fd[k]);
    r->fd[k] = -1;
    r->eof[k] = true;
    if (r->eof[0] && r->eof[1]) rc_try_reap(r);
}

st_rclone *st_rclone_start(struct event_base *base, const char *bin, const char *const *args, size_t nargs,
                           uint32_t timeout_ms, st_rclone_cb cb, void *arg, ge_ds *err)
{
    st_rclone *r = calloc(1, sizeof *r);
    char **argv = calloc(nargs + 2, sizeof *argv);
    if (!r || !argv) {
        free(r);
        free(argv);
        return nullptr;
    }
    *r = (st_rclone){.base = base, .pid = -1, .fd = {-1, -1}, .cb = cb, .arg = arg};
    r->op = st_strdup(nargs ? args[0] : "commande");
    argv[0] = (char *)bin;
    for (size_t k = 0; k < nargs; k++) argv[k + 1] = (char *)args[k];
    int po[2] = {-1, -1}, pe[2] = {-1, -1};
    int e = 0;
    if (!r->op) e = ENOMEM;
    if (!e && (pipe(po) != 0 || pipe(pe) != 0)) e = errno;
    for (int k = 0; k < 2 && !e; k++) {
        (void)fcntl(po[k], F_SETFD, FD_CLOEXEC);
        (void)fcntl(pe[k], F_SETFD, FD_CLOEXEC);
    }
    /* fork + exec, erreur d'exec rendue par un tube fermé à l'exec (comme std::process) ; le
     * PATH est parcouru dans le parent, le fils n'appelle que des fonctions sûres. */
    char **cand = nullptr;
    size_t nc = 0;
    if (!e) {
        if (strchr(bin, '/')) {
            cand = calloc(1, sizeof *cand);
            if (cand && (cand[0] = st_strdup(bin))) nc = 1;
        } else {
            const char *path = getenv("PATH");
            if (!path) path = "/usr/local/bin:/usr/bin:/bin";
            size_t parts = 1;
            for (const char *q = path; *q; q++) parts += *q == ':';
            cand = calloc(parts, sizeof *cand);
            for (const char *q = path; cand;) {
                const char *c = strchr(q, ':');
                size_t l = c ? (size_t)(c - q) : strlen(q);
                ge_ds d = {0};
                if (l)
                    ge_ds_catn(&d, q, l);
                else
                    ge_ds_ch(&d, '.');
                ge_ds_ch(&d, '/');
                ge_ds_cat(&d, bin);
                if (d.oom) {
                    ge_ds_free(&d);
                    break;
                }
                cand[nc++] = st_ds_take(&d);
                if (!c) break;
                q = c + 1;
            }
        }
        if (!nc) e = ENOMEM;
    }
    int ep[2] = {-1, -1};
    long maxfd = sysconf(_SC_OPEN_MAX);
    if (maxfd < 0 || maxfd > 4096) maxfd = 4096;
    if (!e && pipe(ep) != 0) e = errno;
    if (!e) {
        (void)fcntl(ep[0], F_SETFD, FD_CLOEXEC);
        (void)fcntl(ep[1], F_SETFD, FD_CLOEXEC);
        pid_t pid = fork();
        if (pid < 0) {
            e = errno;
        } else if (pid == 0) {
            int dn = open("/dev/null", O_RDONLY);
            if (dn < 0 || dup2(dn, 0) < 0 || dup2(po[1], 1) < 0 || dup2(pe[1], 2) < 0) {
                int x = errno;
                (void)!write(ep[1], &x, sizeof x);
                _exit(127);
            }
            /* Descripteurs hérités fermés : le fils n'agit pas sur ceux du parent (sauf les baux de
             * stockage, hérités comme en Rust). */
            for (int fd = 3; fd < (int)maxfd; fd++)
                if (fd != ep[1] && !st_storage_lease_fd(fd)) close(fd);
            struct sigaction sa = {0};
            sa.sa_handler = SIG_DFL;
            sigemptyset(&sa.sa_mask);
            (void)sigaction(SIGPIPE, &sa, nullptr);
            sigset_t none;
            sigemptyset(&none);
            (void)sigprocmask(SIG_SETMASK, &none, nullptr);
            int last = ENOENT;
            bool acces = false;
            for (size_t k = 0; k < nc; k++) {
                execve(cand[k], argv, environ);
                last = errno;
                if (last == EACCES) acces = true;
                if (last != ENOENT && last != ENOTDIR && last != EACCES) break;
            }
            if (acces && (last == ENOENT || last == ENOTDIR)) last = EACCES;
            (void)!write(ep[1], &last, sizeof last);
            _exit(127);
        } else {
            close(ep[1]);
            ep[1] = -1;
            int x;
            ssize_t got;
            do got = read(ep[0], &x, sizeof x);
            while (got < 0 && errno == EINTR);
            if (got == (ssize_t)sizeof x) {
                e = x;
                while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
                }
            } else {
                r->pid = pid;
            }
        }
    }
    if (ep[0] >= 0) close(ep[0]);
    if (ep[1] >= 0) close(ep[1]);
    for (size_t k = 0; k < nc; k++) free(cand[k]);
    free(cand);
    free(argv);
    if (po[1] >= 0) close(po[1]);
    if (pe[1] >= 0) close(pe[1]);
    r->fd[0] = po[0];
    r->fd[1] = pe[0];
    if (e) {
        st_ds_printf(err, "%s introuvable (paquet rclone, puis « rclone config »): ", bin);
        io_text(err, e);
        rc_free(r);
        return nullptr;
    }
    for (int k = 0; k < 2; k++) {
        int fl = fcntl(r->fd[k], F_GETFL);
        (void)fcntl(r->fd[k], F_SETFL, fl | O_NONBLOCK);
        r->ev[k] = event_new(base, r->fd[k], EV_READ | EV_PERSIST, rc_read_cb, r);
    }
    r->timer = evtimer_new(base, rc_timeout_cb, r);
    r->reap = evtimer_new(base, rc_reap_cb, r);
    struct timeval tv = {(time_t)((timeout_ms ? timeout_ms : ST_RCLONE_TIMEOUT_MS) / 1000),
                         (suseconds_t)((timeout_ms ? timeout_ms : ST_RCLONE_TIMEOUT_MS) % 1000) * 1000};
    if (!r->ev[0] || !r->ev[1] || !r->timer || !r->reap || event_add(r->ev[0], nullptr) ||
        event_add(r->ev[1], nullptr) || event_add(r->timer, &tv)) {
        rc_kill(r);
        rc_free(r);
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    return r;
}

void st_rclone_cancel(st_rclone *r)
{
    if (!r) return;
    rc_kill(r);
    rc_free(r);
}

/* ==== push_files ============================================================================ */
struct st_push {
    struct event_base *base;
    char *bin, *base_remote, *day, *journal;
    char **files;
    size_t n, k;
    char **errs;
    size_t nerr;
    bool oom;
    int fd;
    char *name, *target;
    st_rclone *rc;
    uint32_t timeout_ms;
    st_push_cb cb;
    void *arg;
    bool *finished; /* rappel fait pendant st_push_files */
};

static void push_free(st_push *p)
{
    free(p->bin);
    free(p->base_remote);
    free(p->day);
    free(p->journal);
    for (size_t k = 0; k < p->n; k++) free(p->files[k]);
    free(p->files);
    for (size_t k = 0; k < p->nerr; k++) free(p->errs[k]);
    free(p->errs);
    if (p->fd >= 0) close(p->fd);
    free(p->name);
    free(p->target);
    free(p);
}

static void push_err(st_push *p, ge_ds *m)
{
    char *s = m->oom ? nullptr : st_ds_take(m);
    ge_ds_free(m);
    char **v = s ? realloc(p->errs, (p->nerr + 1) * sizeof *v) : nullptr;
    if (!v) {
        free(s);
        p->oom = true;
        return;
    }
    p->errs = v;
    p->errs[p->nerr++] = s;
}

static void push_done(st_push *p)
{
    st_push_cb cb = p->cb;
    void *arg = p->arg;
    char **errs = p->errs;
    size_t n = p->nerr;
    bool oom = p->oom;
    if (p->finished) *p->finished = true;
    p->errs = nullptr;
    p->nerr = 0;
    push_free(p);
    cb(arg, oom ? -2 : 0, errs, n);
    for (size_t k = 0; k < n; k++) free(errs[k]);
    free(errs);
}

static void push_next(st_push *p);
static void log_line(const char *level, const char *msg);

/* Résultat d'un fichier : ligne du journal, puis erreurs. */
static void push_result(st_push *p, bool ok, const char *e, size_t en)
{
    if (p->fd >= 0) close(p->fd);
    p->fd = -1;
    ge_ds at = {0};
    rfc3339_secs(&at, real_clock_ms(nullptr));
    sj *line = sj_obj();
    if (line) {
        bool g = sj_set(line, "at_utc", sj_str(at.s ? at.s : "")) && sj_set(line, "file", sj_str(p->name)) &&
                 sj_set(line, "to", sj_str(p->target)) && sj_set(line, "ok", sj_bool(ok)) &&
                 sj_set(line, "error", ok ? sj_null() : sj_strn(e, en));
        if (!g) {
            sj_free(line);
            line = nullptr;
        }
    }
    ge_ds_free(&at);
    if (!line) {
        p->oom = true;
    } else {
        ge_ds je = {0};
        int r = st_rinex_push_journal_rotate(p->journal, line, &je);
        sj_free(line);
        if (r == -2) p->oom = true;
        if (r && r != -2) {
            ge_ds m = {0};
            st_ds_printf(&m, "%s : journal d'envoi indisponible : %s", p->name, je.s ? je.s : "");
            if (ok) { /* fichier arrivé au dépôt : le renvoyer n'y changerait rien */
                if (m.s && !m.oom) log_line("warn", m.s);
                ge_ds_free(&m);
            } else {
                push_err(p, &m);
            }
        }
        ge_ds_free(&je);
    }
    if (!ok) {
        ge_ds m = {0};
        st_ds_printf(&m, "%s : ", p->name);
        ge_ds_catn(&m, e, en);
        push_err(p, &m);
    }
    free(p->name);
    free(p->target);
    p->name = p->target = nullptr;
    p->k++;
    push_next(p);
}

static void push_rc_cb(void *arg, int rc, const char *text, size_t n)
{
    st_push *p = arg;
    p->rc = nullptr;
    if (rc == -2) p->oom = true;
    push_result(p, rc == 0, text, n);
}

static void push_next(st_push *p)
{
    while (p->k < p->n) {
        const char *f = p->files[p->k];
        const char *sl = strrchr(f, '/');
        const char *nm = sl ? sl + 1 : f;
        if (!*nm || !strcmp(nm, "..") || !strcmp(nm, ".")) nm = "fichier";
        p->name = st_strdup(nm);
        ge_ds t = {0};
        size_t bl = strlen(p->base_remote);
        if (bl && p->base_remote[bl - 1] == ':')
            st_ds_printf(&t, "%s%s/%s", p->base_remote, p->day, nm);
        else
            st_ds_printf(&t, "%s/%s/%s", p->base_remote, p->day, nm);
        p->target = t.oom ? nullptr : st_ds_take(&t);
        ge_ds_free(&t);
        if (!p->name || !p->target) {
            p->oom = true;
            free(p->name);
            free(p->target);
            p->name = p->target = nullptr;
            p->k++;
            continue;
        }
        int fd = st_ad_read(f);
        if (fd < 0) {
            ge_ds m = {0};
            io_text(&m, fd);
            push_result(p, false, m.s ? m.s : "", m.len);
            ge_ds_free(&m);
            return;
        }
        p->fd = fd;
        char src[64];
        snprintf(src, sizeof src, "/proc/%ld/fd/%d", (long)getpid(), fd);
        const char *args[] = {"copyto", src, p->target, "--copy-links"};
        ge_ds se = {0};
        p->rc = st_rclone_start(p->base, p->bin, args, 4, p->timeout_ms, push_rc_cb, p, &se);
        if (!p->rc) {
            push_result(p, false, se.s ? se.s : "", se.len);
            ge_ds_free(&se);
        }
        return;
    }
    push_done(p);
}

st_push *st_push_files(struct event_base *base, const char *bin, const char *remote, const char *day,
                       const char *const *files, size_t n, const char *journal_dir, uint32_t timeout_ms, st_push_cb cb,
                       void *arg)
{
    if (!st_check_remote(remote) || !st_ymd8_valid(day, strlen(day))) {
        char *m = st_strdup("destination ou jour d'envoi invalide");
        char *v[1] = {m};
        cb(arg, m ? 0 : -2, m ? v : nullptr, m ? 1 : 0);
        free(m);
        return nullptr;
    }
    st_push *p = calloc(1, sizeof *p);
    if (!p) {
        cb(arg, -2, nullptr, 0);
        return nullptr;
    }
    *p = (st_push){.base = base, .fd = -1, .cb = cb, .arg = arg, .timeout_ms = timeout_ms};
    p->bin = st_strdup(bin);
    size_t rl = strlen(remote);
    while (rl && remote[rl - 1] == '/') rl--;
    p->base_remote = st_strndup(remote, rl);
    p->day = st_strdup(day);
    p->journal = st_strdup(journal_dir);
    p->files = calloc(n ? n : 1, sizeof *p->files);
    bool ok = p->bin && p->base_remote && p->day && p->journal && p->files;
    for (size_t k = 0; ok && k < n; k++) {
        p->files[k] = st_strdup(files[k]);
        if (!p->files[k]) ok = false;
        p->n = k + 1;
    }
    if (!ok) {
        push_free(p);
        cb(arg, -2, nullptr, 0);
        return nullptr;
    }
    /* Tous les envois peuvent finir sur place (fichiers absents, rclone introuvable…) : le
     * rappel est alors déjà fait et on rend nullptr. */
    bool finished = false;
    p->finished = &finished;
    push_next(p);
    if (finished) return nullptr;
    p->finished = nullptr;
    return p;
}

void st_push_cancel(st_push *p)
{
    if (!p) return;
    st_rclone_cancel(p->rc);
    p->rc = nullptr;
    push_free(p);
}

/* ==== Rapports d'état ======================================================================= */
void st_rinex_status_free(st_rinex_status *s)
{
    free(s->last_error);
    s->last_error = nullptr;
    free(s->last_failure.message);
    s->last_failure.message = nullptr;
}

/* Texte de `last_error` d'un échec : « RINEX : {error:#} ». */
static void report_text(ge_ds *m, const st_rinex_result *r)
{
    ge_ds_cat(m, "RINEX : ");
    if (r->rc == -2 && !r->err.len)
        ge_ds_cat(m, "mémoire épuisée");
    else
        ge_ds_catn(m, r->err.s ? r->err.s : "", r->err.len);
}

void st_rinex_apply_report(st_rinex_status *s, const st_rinex_result *r)
{
    if (r->rc == 0) {
        if (r->bytes > 0) s->bytes_sent = r->bytes;
        s->state = "writing";
        free(s->last_error);
        s->last_error = nullptr;
        return;
    }
    ge_ds m = {0};
    report_text(&m, r);
    s->state = "error";
    free(s->last_error);
    s->last_error = m.oom ? nullptr : st_ds_take(&m);
    ge_ds_free(&m);
}

void st_rinex_apply_background_report(st_rinex_status *s, const st_rinex_result *r, uint64_t revision,
                                      uint64_t ticket)
{
    if (r->rc != 0 || revision == ticket) st_rinex_apply_report(s, r);
}

static void result_ok(st_rinex_result *r, uint64_t bytes) { *r = (st_rinex_result){.rc = 0, .bytes = bytes}; }
static void result_err(st_rinex_result *r, int rc, const char *m, size_t n)
{
    *r = (st_rinex_result){.rc = rc ? rc : -1};
    ge_ds_catn(&r->err, m, n);
}

/* ==== Purge ================================================================================= */
/* `(now - Duration::days(keep_days)).format("%Y%m%d")` ; faux si chrono déborde (le Rust
 * panique : voir README, défauts). */
static bool purge_limit(int64_t now_s, uint32_t keep_days, char out[16])
{
    int64_t t = now_s - (int64_t)keep_days * 86400;
    /* Bornes de chrono : années −262143 à 262142. */
    if (t < -8334601228800LL || t > 8210266876799LL) return false;
    ge_ds d = {0};
    st_rinex_day_of(t, &d);
    bool ok = !d.oom && d.len < 16;
    if (ok) memcpy(out, d.s, d.len + 1);
    ge_ds_free(&d);
    return ok;
}

/* Jour à garder malgré son âge ? (`parent` : dossier des jours, ouvert) */
typedef bool (*purge_keep)(void *arg, int parent, const char *day);

static void purge_days(const char *dir, uint32_t keep_days, int64_t now_s, size_t entry_budget, size_t day_budget,
                       size_t file_budget, purge_keep keep, void *arg)
{
    char limit[16];
    if (!purge_limit(now_s, keep_days, limit)) return;
    int fd = st_ad_open(dir);
    if (fd < 0) return;
    int lfd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    DIR *d = lfd >= 0 ? fdopendir(lfd) : nullptr;
    if (!d) {
        if (lfd >= 0) close(lfd);
        close(fd);
        return;
    }
    size_t examined = 0, days = 0;
    struct dirent *e;
    for (;;) {
        errno = 0;
        e = readdir(d);
        if (!e) break;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (examined == entry_budget || days == day_budget) break; /* purge partielle */
        examined++;
        const char *n = e->d_name;
        size_t nl = strlen(n);
        if (nl != 8 || !st_ymd8_valid(n, nl) || strcmp(n, limit) >= 0) continue;
        struct stat st;
        if (fstatat(fd, n, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (keep && keep(arg, fd, n)) continue;
        days++;
        (void)st_ad_remove_flat_day(fd, n, file_budget);
    }
    closedir(d);
    close(fd);
}

void st_output_purge_limited(const char *dir, uint32_t keep_days, int64_t now_s, size_t entry_budget,
                             size_t day_budget, size_t file_budget)
{
    purge_days(dir, keep_days, now_s, entry_budget, day_budget, file_budget, nullptr, nullptr);
}

void st_output_purge(const char *dir, uint32_t keep_days, int64_t now_s)
{
    st_output_purge_limited(dir, keep_days, now_s, 16384, 32, 4096);
}

/* ==== Durées des clôtures et dernière erreur (propre au C) =================================== */
static st_rinex_log_fn g_log;

void st_rinex_set_logger(st_rinex_log_fn fn) { g_log = fn; }

static void log_line(const char *level, const char *msg)
{
    if (g_log) {
        g_log(level, msg);
        return;
    }
    char lv[8] = {0};
    for (size_t k = 0; k < 7 && level[k]; k++)
        lv[k] = (char)(level[k] >= 'a' && level[k] <= 'z' ? level[k] - 32 : level[k]);
    fprintf(stderr, "%5s station_core::rinex: %s\n", lv, msg);
}

/* « AAAA-MM-JJTHH:MM:SS.mmmZ » d'un instant en ms. */
static void rfc3339_ms(ge_ds *d, int64_t ms)
{
    int64_t r = ms % 1000;
    if (r < 0) r += 1000;
    ge_ds s = {0};
    rfc3339_secs(&s, ms - r);
    if (s.oom || s.len < 1) {
        ge_ds_free(&s);
        d->oom = true;
        return;
    }
    ge_ds_catn(d, s.s, s.len - 1);
    st_ds_printf(d, ".%03dZ", (int)r);
    ge_ds_free(&s);
}

static int64_t ns_to_ms(int64_t ns) { return ns > 0 ? ns / 1000000 : 0; }

/* « snapshot 0 ms, ecriture 812 ms… » (étapes vues, dans l'ordre). */
static void phases_text(ge_ds *d, const st_rinex_closure *c)
{
    bool first = true;
    for (int k = 0; k < ST_RXP_TIMED; k++) {
        if (!c->phase_seen[k]) continue;
        st_ds_printf(d, "%s%s %lld ms", first ? "" : ", ", st_rinex_phase_name(k), (long long)ns_to_ms(c->phase_ns[k]));
        first = false;
    }
    if (first) ge_ds_cat(d, "aucune étape");
}

static sj *closure_json(const st_rinex_closure *c)
{
    if (!c->has) return sj_null();
    sj *o = sj_obj(), *ph = sj_obj();
    ge_ds p = {0}, a = {0};
    rfc3339_secs(&p, c->period_start * 1000);
    rfc3339_ms(&a, c->started_at_ms);
    bool ok = o && ph && !p.oom && !a.oom;
    for (int k = 0; ok && k < ST_RXP_TIMED; k++)
        if (c->phase_seen[k]) ok = sj_set(ph, st_rinex_phase_name(k), sj_i64(ns_to_ms(c->phase_ns[k])));
    if (ok) {
        ok = sj_set(o, "phases_ms", ph); /* ph pris, même en cas d'échec */
        ph = nullptr;
    }
    const char *fp = c->ok ? nullptr : st_rinex_phase_name(c->failed_phase);
    ok = ok && sj_set(o, "origin", sj_str(c->origin)) && sj_set(o, "period_start", sj_str(p.s)) &&
         sj_set(o, "started_at", sj_str(a.s)) && sj_set(o, "duration_ms", sj_i64(ns_to_ms(c->duration_ns))) &&
         sj_set(o, "outcome", sj_str(c->ok ? "ok" : "error")) && sj_set(o, "failed_phase", fp ? sj_str(fp) : sj_null());
    ge_ds_free(&p);
    ge_ds_free(&a);
    sj_free(ph);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

bool st_rinex_status_c_fields(const st_rinex_status *s, sj *output)
{
    if (s->closures || s->recoveries) {
        sj *c = sj_obj();
        sj *last = closure_json(&s->last_closure), *rec = closure_json(&s->last_recovery);
        bool ok = c && last && rec;
        if (ok) {
            bool a = sj_set(c, "last", last); /* pris, même en cas d'échec */
            bool b = sj_set(c, "last_recovery", rec);
            ok = a && b;
            last = rec = nullptr;
        }
        ok = ok && sj_set(c, "count", sj_u64(s->closures)) && sj_set(c, "failed", sj_u64(s->failed_closures)) &&
             sj_set(c, "recoveries", sj_u64(s->recoveries)) &&
             sj_set(c, "failed_recoveries", sj_u64(s->failed_recoveries));
        sj_free(last);
        sj_free(rec);
        if (!ok || !sj_set(output, "closure", c)) {
            if (!ok) sj_free(c);
            return false;
        }
    }
    const st_rinex_failure *f = &s->last_failure;
    if (f->message) {
        sj *o = sj_obj();
        ge_ds a = {0}, p = {0};
        rfc3339_ms(&a, f->at_ms);
        if (f->has_period) rfc3339_secs(&p, f->period_start * 1000);
        const char *ph = st_rinex_phase_name(f->phase);
        bool ok = o && !a.oom && !p.oom && sj_set(o, "at", sj_str(a.s)) && sj_set(o, "origin", sj_str(f->origin)) &&
                  sj_set(o, "phase", ph ? sj_str(ph) : sj_null()) &&
                  sj_set(o, "period_start", f->has_period ? sj_str(p.s) : sj_null()) &&
                  sj_set(o, "message", sj_str(f->message));
        ge_ds_free(&a);
        ge_ds_free(&p);
        if (!ok) {
            sj_free(o);
            return false;
        }
        if (!sj_set(output, "last_failure", o)) return false;
    }
    return true;
}

/* ==== Tâche de sortie ======================================================================= */
/* Déclaration recopiée (propre au C) : antenne, récepteur, position. */
typedef struct decl_t decl_t;
struct decl_t {
    decl_t *next;
    st_station_rewrite st;
};

typedef struct {
    uint8_t *p; /* nullptr : pas une trame, mais la déclaration `st` des trames suivantes */
    size_t n;
    int64_t at_ms, mono_ms; /* réception : horloge de la tâche, horloge monotone (propre au C) */
    const st_station_rewrite *st;
    bool voisine;
} qframe;

typedef enum { PH_INIT, PH_LOOP, PH_FINAL, PH_DONE } phase_t;

typedef struct job job;
typedef struct deliver_t deliver_t;

/* Période (ou partie de période) publiée dont l'envoi a échoué (propre au C) : tant que son tampon et ses
 * fichiers n'ont pas changé, la reprise renvoie les fichiers sans les recalculer ni les réécrire. En
 * mémoire seulement : après un redémarrage, la première reprise recalcule. */
typedef struct {
    int64_t start;
    unsigned part;
    struct stat spool, files[2];
    st_rinex_published pub;
} unsent_t;
#define UNSENT_MAX 1024 /* au-delà, les plus anciennes notées sont recalculées */

struct st_rinex_task {
    struct event_base *base;
    st_rinex_settings cfg;
    st_station_rewrite st;
    char *rclone;
    st_rinex_status *status;
    st_rinex_clock clock;
    void *clock_arg;
    uint32_t flush_ms, rclone_timeout_ms, debut_ms;
    void (*done)(void *);
    void *done_arg;

    ge_feeder feeder;
    bool has_current;
    int64_t current;
    uint64_t current_epochs; /* depuis la reprise de la période par ce service */
    int spool;
    /* Propre au C (parties d'une période, st_rinex.h) : partie ouverte, numéro de station du flux. */
    unsigned part;
    unsigned from; /* première partie permise à la dernière ouverture : la même si elle est à refaire */
    bool has_id, mixed; /* mixed : deux numéros mêlés dans le flux, plus de coupure avant la période suivante */
    uint16_t id;
    int64_t cut_ms; /* dernier changement de numéro, heure de la trame */
    /* Propre au C : GLONASS seul ne porte pas la date. Vu depuis l'ouverture de la partie : une mesure datée par
     * la semaine ; une époque de la période ; une époque de la suivante. */
    bool dated, own, next;
    /* Propre au C (heure sûre, st_rinex_run.h). */
    st_horloge_sonde heure;
    void *heure_arg;
    bool sure, wait_failed, wait_told;
    uint64_t eph_near[3]; /* satellites (GPS, BeiDou, Galileo) qui confirment l'heure */
    int64_t wait_since; /* horloge monotone, ms ; 0 : pas d'attente */
    st_attente attente;
    /* Déclarations de station. cfg.station : celle des trames écrites (un autre temps pendant la relecture,
     * une base voisine pendant un secours) ; live : celle des trames reçues maintenant. Toutes gardées
     * jusqu'à la fin de la tâche : une publication en cours peut lire celle d'avant. */
    const st_station_rewrite *declared; /* configuration ; nullptr : aucune */
    const st_station_rewrite *live;
    bool live_voisine;
    decl_t *decls;
    bool wait_noted; /* déclaration `live` inscrite dans l'attente par cette tâche */
    /* Relecture de l'attente : aucune trame lue n'est perdue si le disque est plein. */
    bool draining;
    bool sans_place;     /* relecture de l'attente arrêtée à la réserve du disque */
    uint64_t perdues;    /* trames que le tampon n'a pas prises, depuis son ouverture */
    int64_t perdues_ms;  /* dernière ligne de journal qui le dit (horloge monotone) ; 0 : aucune */
    uint64_t remis;      /* taille prévue des fichiers remis, faute de place */
    size_t owed; /* trames lues, les dernières de l'époque (epoch_frame), que le tampon n'a pas prises */
    uint64_t drain_prev, drain_at; /* places dans l'attente : première trame de l'époque d'avant, de l'époque */
    bool drain_next;               /* l'époque est finie : la trame suivante en ouvre une autre */
    job *busy;
    bool spool_failed;
    uint64_t revision;
    bool has_last;
    ge_epoch last;
    st_epoch_frames cur, prev;
    /* Propre au C. Une époque est rendue à l'arrivée de sa dernière trame, qui se trouve donc en tête de
     * `cur` : nombre de trames, en tête de chaque liste, qui sont d'une époque déjà finie. */
    st_epoch_frames older; /* avant `prev` */
    size_t cur_skip, prev_skip, older_skip;
    bool prev_valid;
    char last_purge[16];
    /* Purge décidée au changement de jour, refaite après la clôture, la reprise ou la réécriture en
     * cours, dont les jours sont laissés de côté (écart voulu avec le Rust : course purge/publication). */
    bool purge_due;
    bool again; /* propre au C : passe de reprise à lancer dès la publication en cours finie */
    int64_t purge_s;
    /* Propre au C : jours trop vieux gardés car jamais envoyés, heure du dernier contrôle (tampon à
     * rouvrir, place), périodes à renvoyer telles quelles, reprises espacées quand le dépôt est en panne. */
    size_t kept_days;
    char stuck[9]; /* jour le plus récent dont l'effacement impossible est déjà au journal */
    int64_t check_ms;
    bool listing;    /* inventaire des tampons en cours (fil de fond) : aucune purge */
    bool recovering; /* reprise en cours de la période `recovered` (calcul ou envoi) */
    int64_t recovered;
    unsent_t *unsent;
    size_t n_unsent, next_unsent;
    bool pass_sent, pass_failed; /* envois de la passe de reprise en cours */
    unsigned failed_passes, skip_ticks;
    bool (*low_space)(void *, const char *);
    void *low_space_arg;
    bool (*effacer)(void *);
    void *effacer_arg;
    int64_t cursor;
    struct event *tick, *pump;
    qframe *q;
    size_t qh, qn, qcap;
    phase_t phase;
    bool closing;
    bool arret, suite; /* arrêt par l'utilisateur ; la liste des tampons n'est pas épuisée */
    unsigned passe;    /* arrêt : 0, fermeture ; 1, publication des tampons restés ; 2, envois au dépôt */
    const char *manque; /* arrêt : le disque a empêché de publier un fichier (st_rinex_task_stopping) */
    const char *retenu; /* arrêt : le même motif, rien n'est fini tant que ce fichier n'est pas publié (arret_refaire) */
    bool rate;          /* arrêt : le fichier en cours n'a pas pu s'écrire à la fermeture */
    size_t vus;         /* tampons vus à la passe 1 */
    uint64_t libre;    /* place libre à ce moment-là, et heure (horloge monotone) */
    int64_t libre_ms;
    bool refus;        /* la réserve du disque l'a refusé (ST_RINEX_SANS_PLACE) */
    bool a_envoyer;    /* un envoi au dépôt a été remis à la dernière passe (deliver_later) */
    job *debut;        /* reprise du démarrage qui finit en tâche de fond (init_envoi) */
    bool abandon; /* arrêt du programme : rien n est publié, le tampon reste pour la reprise */
    size_t pending; /* opérations asynchrones en cours (reprises, publications, envois) */
    /* Envoi rclone en cours (un seul à la fois) et la livraison qui l'attend. */
    st_push *push;
    deliver_t *sending;
    char *label;    /* journal des clôtures */
    st_rinex_mono mono;
    void *mono_arg;
};

static int64_t now_ms(st_rinex_task *t) { return t->clock(t->clock_arg); }
static int64_t now_s(st_rinex_task *t)
{
    int64_t ms = now_ms(t);
    return ms >= 0 ? ms / 1000 : -((-ms + 999) / 1000);
}

static void report(st_rinex_task *t, const st_rinex_result *r) { st_rinex_apply_report(t->status, r); }

/* ---- Dernière erreur et durées des clôtures (propre au C) ---------------------------------- */
/* Contexte d'une erreur : d'où elle vient, à quelle étape, pour quelle période. */
typedef struct {
    const char *origin;
    int phase;
    bool has_period;
    int64_t period;
} fctx;

static fctx ctx_of(const char *origin, int phase, bool has_period, int64_t period)
{
    return (fctx){origin, phase, has_period, period};
}

static const char *task_label(const st_rinex_task *t) { return t->label ? t->label : t->cfg.dir; }
static int64_t mono_now(const st_rinex_task *t)
{
    return t->mono ? t->mono(t->mono_arg) : st_rinex_mono_default(nullptr);
}

/* Dernière erreur gardée (même texte que last_error), puis ligne `warn` si `log`. */
static void note_failure(st_rinex_task *t, fctx f, const st_rinex_result *r, bool log)
{
    ge_ds m = {0};
    report_text(&m, r);
    if (m.oom) {
        ge_ds_free(&m);
        return;
    }
    st_rinex_failure *lf = &t->status->last_failure;
    free(lf->message);
    *lf = (st_rinex_failure){.message = st_ds_take(&m), .origin = f.origin, .phase = f.phase, .at_ms = now_ms(t),
                             .has_period = f.has_period, .period_start = f.period};
    ge_ds_free(&m);
    if (!log || !lf->message) return;
    ge_ds l = {0}, p = {0};
    if (f.has_period) rfc3339_secs(&p, f.period * 1000);
    const char *ph = st_rinex_phase_name(f.phase);
    st_ds_printf(&l, "[rinex] %s : erreur (%s, étape %s%s%s) : %s", task_label(t), f.origin, ph ? ph : "?",
                 f.has_period ? ", période " : "", f.has_period && p.s ? p.s : "", lf->message);
    if (!l.oom && l.s) log_line("warn", l.s);
    ge_ds_free(&l);
    ge_ds_free(&p);
}

/* Fin d'une clôture : durées gardées, compteurs, dernière erreur, une ligne de journal. L'étape
 * en échec est celle en cours dans `tm` à l'instant de l'erreur. */
static void note_closure(st_rinex_task *t, st_rinex_timing *tm, const char *origin, int64_t period,
                         int64_t started_at_ms, const st_rinex_result *r)
{
    int64_t total = st_rinex_timing_stop(tm);
    bool recovery = strcmp(origin, "recovery") == 0;
    st_rinex_status *s = t->status;
    st_rinex_closure *c = recovery ? &s->last_recovery : &s->last_closure;
    *c = (st_rinex_closure){.has = true, .origin = origin, .period_start = period, .started_at_ms = started_at_ms,
                            .duration_ns = total, .ok = r->rc == 0, .failed_phase = r->rc == 0 ? ST_RXP_NONE : tm->cur};
    memcpy(c->phase_ns, tm->ns, sizeof c->phase_ns);
    memcpy(c->phase_seen, tm->seen, sizeof c->phase_seen);
    uint64_t *n = recovery ? &s->recoveries : &s->closures;
    uint64_t *nf = recovery ? &s->failed_recoveries : &s->failed_closures;
    if (*n < UINT64_MAX) ++*n;
    if (r->rc && *nf < UINT64_MAX) ++*nf;
    if (r->rc) note_failure(t, ctx_of(origin, tm->cur, true, period), r, false);
    ge_ds l = {0}, p = {0}, ph = {0};
    rfc3339_secs(&p, period * 1000);
    phases_text(&ph, c);
    if (r->rc == 0) {
        st_ds_printf(&l, "[rinex] %s : période %s clôturée en %lld ms (%s ; %s)", task_label(t), p.s ? p.s : "",
                     (long long)ns_to_ms(total), origin, ph.s ? ph.s : "");
    } else {
        const char *fp = st_rinex_phase_name(c->failed_phase);
        st_ds_printf(&l, "[rinex] %s : clôture de la période %s en échec à l'étape %s après %lld ms (%s ; %s) : %s",
                     task_label(t), p.s ? p.s : "", fp ? fp : "?", (long long)ns_to_ms(total), origin,
                     ph.s ? ph.s : "", s->last_failure.message ? s->last_failure.message : "");
    }
    if (!l.oom && l.s) log_line(r->rc == 0 ? "info" : "warn", l.s);
    ge_ds_free(&l);
    ge_ds_free(&p);
    ge_ds_free(&ph);
}

/* Erreur hors d'une clôture : état de la sortie (comme le Rust), puis dernière erreur. */
static void report_fail(st_rinex_task *t, fctx f, int rc, const char *m, size_t n)
{
    st_rinex_result r;
    result_err(&r, rc, m, n);
    report(t, &r);
    note_failure(t, f, &r, true);
    ge_ds_free(&r.err);
}
static void report_err(st_rinex_task *t, fctx f, int rc, const ge_ds *e)
{
    report_fail(t, f, rc, e->s ? e->s : "", e->len);
}
static void report_msg(st_rinex_task *t, fctx f, const char *m) { report_fail(t, f, -1, m, strlen(m)); }
static void report_io(st_rinex_task *t, fctx f, int e)
{
    ge_ds m = {0};
    io_text(&m, e);
    report_err(t, f, -3, &m);
    ge_ds_free(&m);
}

/* Clôture qui échoue avant d'avoir commencé (tampon refusé, publication occupée). */
static void closure_refused(st_rinex_task *t, st_rinex_timing *tm, int phase, const char *origin, int64_t period,
                            int64_t at_ms, int rc, const char *m, size_t n)
{
    st_rinex_result r;
    result_err(&r, rc, m, n);
    report(t, &r);
    st_rinex_timing_enter(tm, phase);
    note_closure(t, tm, origin, period, at_ms, &r);
    ge_ds_free(&r.err);
}

static const char *rclone_bin(const st_rinex_task *t)
{
    if (t->rclone) return t->rclone;
    const char *e = getenv("STATION_RCLONE");
    return e ? e : "rclone";
}

/* `NavStore::clone`. */
static bool nav_clone(ge_nav_store *d, const ge_nav_store *s)
{
    *d = *s;
    d->lists = nullptr;
    d->n_lists = d->cap_lists = 0;
    if (!s->n_lists) return true;
    d->lists = calloc(s->n_lists, sizeof *d->lists);
    if (!d->lists) return false;
    d->cap_lists = s->n_lists;
    for (size_t k = 0; k < s->n_lists; k++) {
        ge_nav_list l = s->lists[k];
        l.list = nullptr;
        l.cap = l.n;
        if (l.n) {
            l.list = malloc(l.n * sizeof *l.list);
            if (!l.list) {
                ge_nav_store_free(d);
                return false;
            }
            memcpy(l.list, s->lists[k].list, l.n * sizeof *l.list);
        }
        d->lists[d->n_lists++] = l;
    }
    return true;
}

/* ---- deliver_closed ------------------------------------------------------------------------ */
typedef void (*result_cb)(void *arg, st_rinex_result *r);

struct deliver_t {
    st_rinex_task *t;
    int64_t start;
    unsigned part;
    st_rinex_published pub;
    st_rinex_held held;
    st_rinex_timing *tm; /* durées de la clôture (propre au C) ; nullptr : aucune */
    result_cb cb;
    void *arg;
};

static void deliver_finish(deliver_t *d, st_rinex_result *r)
{
    st_rinex_held_free(&d->held);
    result_cb cb = d->cb;
    void *arg = d->arg;
    free(d);
    cb(arg, r);
    ge_ds_free(&r->err);
}

static void deliver_fail_io(deliver_t *d, int e)
{
    st_rinex_result r;
    ge_ds m = {0};
    io_text(&m, e);
    result_err(&r, -3, m.s ? m.s : "", m.len);
    ge_ds_free(&m);
    deliver_finish(d, &r);
}

static void deliver_retained(deliver_t *d)
{
    st_rinex_result r;
    st_rinex_held *h = &d->held;
    if (h->file < 0) {
        result_ok(&r, d->pub.bytes);
        deliver_finish(d, &r);
        return;
    }
    st_rinex_timing_enter(d->tm, ST_RXP_NETTOYAGE);
    struct stat held, cur;
    if (fstat(h->file, &held) != 0) {
        deliver_fail_io(d, errno);
        return;
    }
    if (fstatat(h->dir, h->name, &cur, AT_SYMLINK_NOFOLLOW) != 0) {
        deliver_fail_io(d, errno);
        return;
    }
    if (!(S_ISREG(cur.st_mode) && cur.st_dev == held.st_dev && cur.st_ino == held.st_ino &&
          (uint64_t)cur.st_size == h->len && (uint64_t)held.st_size == h->len)) {
        const char *m = "tampon changé pendant l'envoi, conservé";
        result_err(&r, -1, m, strlen(m));
        deliver_finish(d, &r);
        return;
    }
    int e = st_rinex_spool_unlink(h->dir, h->name);
    if (e) {
        deliver_fail_io(d, e);
        return;
    }
    result_ok(&r, d->pub.bytes);
    deliver_finish(d, &r);
}

/* Même fichier, au même contenu (publication par renommage, tampon écrit en ajout). */
static bool same_stat(const struct stat *a, const struct stat *b)
{
    return S_ISREG(b->st_mode) && a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
           a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
}

/* `stat` des fichiers publiés d'une période (0 pour la navigation absente) ; faux s'il en manque un. */
static bool stat_published(const st_rinex_settings *cfg, int64_t start, unsigned part, const st_rinex_published *pub,
                           struct stat out[2])
{
    st_rinex_settings c = *cfg;
    c.part = part;
    ge_ds day = {0}, files[2] = {{0}, {0}};
    size_t n = 0;
    st_rinex_published_files(&c, start, pub->navigation, &day, files, &n);
    bool ok = n > 0;
    memset(out, 0, 2 * sizeof *out);
    for (size_t k = 0; ok && k < n; k++) ok = files[k].s && !files[k].oom && lstat(files[k].s, &out[k]) == 0;
    ge_ds_free(&day);
    ge_ds_free(&files[0]);
    ge_ds_free(&files[1]);
    return ok;
}

static unsent_t *unsent_find(st_rinex_task *t, int64_t start, unsigned part)
{
    for (size_t k = 0; k < t->n_unsent; k++)
        if (t->unsent[k].start == start && t->unsent[k].part == part) return &t->unsent[k];
    return nullptr;
}

/* Envoi en échec : la période est notée, si son tampon et ses fichiers se lisent. */
static void unsent_note(deliver_t *d)
{
    st_rinex_task *t = d->t;
    unsent_t u = {.start = d->start, .part = d->part, .pub = d->pub};
    if (d->held.file < 0 || fstat(d->held.file, &u.spool) != 0 || (uint64_t)u.spool.st_size != d->held.len ||
        !stat_published(&t->cfg, d->start, d->part, &d->pub, u.files))
        return;
    unsent_t *at = unsent_find(t, d->start, d->part);
    if (!at && t->n_unsent < UNSENT_MAX) {
        unsent_t *v = realloc(t->unsent, (t->n_unsent + 1) * sizeof *v);
        if (!v) return;
        t->unsent = v;
        at = &v[t->n_unsent++];
    } else if (!at) {
        at = &t->unsent[t->next_unsent++ % UNSENT_MAX];
    }
    *at = u;
}

static void unsent_forget(st_rinex_task *t, int64_t start, unsigned part)
{
    unsent_t *u = unsent_find(t, start, part);
    if (u) *u = t->unsent[--t->n_unsent];
}

/* Envoi arrêté ou pas commencé parce que la Station s'arrête : le tampon reste, la période est
 * renvoyée par la reprise du démarrage suivant. */
static void deliver_stopped(deliver_t *d)
{
    static const char m[] = "envoi : interrompu par l'arrêt de la Station, repris au prochain démarrage";
    st_rinex_result r;
    result_err(&r, -1, m, sizeof m - 1);
    deliver_finish(d, &r);
}

/* Arrêt par l'utilisateur : un dépôt qui ne répond pas ne retient pas la fermeture du fichier en cours. Tout est
 * d'abord publié sur place ; le tampon reste, et l'envoi suit à la dernière passe. */
static void deliver_later(deliver_t *d)
{
    st_rinex_task *t = d->t;
    t->a_envoyer = true;
    unsent_note(d);
    ge_ds l = {0}, p = {0};
    rfc3339_secs(&p, d->start * 1000);
    st_ds_printf(&l, "[rinex] %s : période %s publiée sur place, envoi au dépôt remis après l'arrêt de l'enregistrement",
                 task_label(t), p.s ? p.s : "");
    if (l.s && !l.oom) log_line("info", l.s);
    ge_ds_free(&l);
    ge_ds_free(&p);
    st_rinex_result r;
    result_ok(&r, d->pub.bytes);
    deliver_finish(d, &r);
}

static void deliver_pushed(void *arg, int rc, char **errs, size_t n)
{
    deliver_t *d = arg;
    st_rinex_task *t = d->t;
    t->pending--;
    t->push = nullptr;
    t->sending = nullptr;
    if (rc == -2 || n) {
        t->pass_failed = true;
        unsent_note(d);
        st_rinex_result r = {.rc = rc == -2 ? -2 : -1};
        ge_ds_cat(&r.err, "envoi : ");
        for (size_t k = 0; k < n; k++) {
            if (k) ge_ds_cat(&r.err, " ; ");
            ge_ds_cat(&r.err, errs[k]);
        }
        deliver_finish(d, &r);
        return;
    }
    /* Le dépôt répond : les reprises ne sont plus espacées. */
    t->pass_sent = true;
    t->failed_passes = t->skip_ticks = 0;
    unsent_forget(t, d->start, d->part);
    deliver_retained(d);
}

/* `deliver_closed(cfg, start, result)` ; le tampon retenu est repris. */
static void deliver_closed(st_rinex_task *t, int64_t start, unsigned part, const st_rinex_published *pub,
                           st_rinex_held *held, st_rinex_timing *tm, result_cb cb, void *arg)
{
    deliver_t *d = calloc(1, sizeof *d);
    if (!d) {
        st_rinex_held_free(held);
        st_rinex_result r;
        result_err(&r, -2, "mémoire épuisée", strlen("mémoire épuisée"));
        cb(arg, &r);
        ge_ds_free(&r.err);
        return;
    }
    *d = (deliver_t){.t = t, .start = start, .part = part, .pub = *pub, .held = *held, .tm = tm, .cb = cb, .arg = arg};
    *held = (st_rinex_held){-1, -1, nullptr, 0};
    if (!t->cfg.push) {
        deliver_retained(d);
        return;
    }
    if (t->arret && (t->abandon || t->passe < 2)) {
        deliver_later(d);
        return;
    }
    if (t->abandon) {
        st_rinex_timing_enter(tm, ST_RXP_ENVOI);
        deliver_stopped(d);
        return;
    }
    ge_ds day = {0}, files[2] = {{0}, {0}};
    size_t nf = 0;
    st_rinex_settings c = t->cfg;
    c.part = part;
    st_rinex_published_files(&c, start, pub->navigation, &day, files, &nf);
    const char *fv[2] = {files[0].s ? files[0].s : "", files[1].s ? files[1].s : ""};
    st_rinex_timing_enter(tm, ST_RXP_ENVOI);
    if (t->phase == PH_INIT && !event_pending(t->tick, EV_TIMEOUT, nullptr))
        event_add(t->tick, &(struct timeval){t->debut_ms / 1000, (suseconds_t)(t->debut_ms % 1000) * 1000}); /* init_envoi */
    t->pending++;
    t->sending = d;
    st_push *p = st_push_files(t->base, rclone_bin(t), t->cfg.push, day.s ? day.s : "", fv, nf, t->cfg.dir,
                               t->rclone_timeout_ms, deliver_pushed, d);
    if (p) t->push = p; /* sinon le rappel est déjà fait */
    ge_ds_free(&day);
    ge_ds_free(&files[0]);
    ge_ds_free(&files[1]);
}

/* ---- recover ------------------------------------------------------------------------------- */
/* Propre au C : les jours occupés viennent de changer. */
static void jours_dire(const st_rinex_task *t)
{
    if (t->cfg.jours) t->cfg.jours(t->cfg.place_arg);
}

typedef void (*bool_cb)(void *arg, bool ok);

typedef struct {
    st_rinex_task *t;
    st_rinex_settings cfg; /* celle de la tâche, avec la station de la chaîne, même pendant un secours */
    int64_t now_period, after;
    int irc;
    ge_ds ierr;
    st_rinex_candidate *c;
    size_t n, i;
    bool partial, successful;
    uint64_t remis; /* taille prévue des fichiers remis pendant cette passe */
    int prc;
    ge_ds perr;
    st_rinex_published pub;
    st_rinex_held held;
    bool_cb cb;
    void *arg;
    /* Durées (propre au C) : inventaire de la passe, clôture du candidat en cours. */
    int64_t inv_t0, inv_ns, started_at_ms;
    st_rinex_timing tm;
    /* Candidat déjà publié, envoi seul à refaire (propre au C). */
    bool has_known;
    unsent_t known;
} recover_t;

static void recover_next(recover_t *r);
static void purge_if_due(st_rinex_task *t);

static uint32_t tick_ms(const st_rinex_task *t)
{
    return t->flush_ms ? t->flush_ms : (t->cfg.period == ST_RINEX_DAILY ? 3600000u : 60000u);
}

/* Fin d'une passe de reprise : quand tous ses envois ont échoué, la suivante attend 1, 3, 7… tours
 * de plus, sans dépasser une demi-heure (propre au C). Un envoi réussi ou « Réessayer » annule l'attente. */
static void space_passes(st_rinex_task *t)
{
    if (!t->pass_failed || t->pass_sent) return;
    if (t->failed_passes < 16) t->failed_passes++;
    unsigned want = (1u << (t->failed_passes - 1)) - 1, most = 1800000u / tick_ms(t);
    t->skip_ticks = want < most ? want : most;
}

static void recover_end(recover_t *r)
{
    space_passes(r->t);
    r->t->remis = r->remis;
    st_rinex_candidates_free(r->c, r->n);
    ge_ds_free(&r->ierr);
    bool ok = r->successful;
    bool_cb cb = r->cb;
    void *arg = r->arg;
    r->t->pending--;
    free(r);
    cb(arg, ok);
}

/* Jour du candidat effacé (« Supprimer le jour ») pendant son calcul ou son envoi : la période est
 * abandonnée sans erreur, et le dossier que le calcul a pu recréer est retiré. */
static bool day_deleted(st_rinex_task *t, const st_rinex_candidate *c)
{
    struct stat st;
    if (fstat(c->directory, &st) != 0 || st.st_nlink) return false;
    ge_ds day = {0}, files[2] = {{0}, {0}}, l = {0}, p = {0};
    size_t n = 0;
    st_rinex_settings cfg = t->cfg;
    cfg.part = c->part;
    st_rinex_published_files(&cfg, c->start, true, &day, files, &n);
    for (size_t k = 0; k < n; k++)
        if (files[k].s && !files[k].oom) (void)unlink(files[k].s);
    st_rinex_spool_path(&cfg, c->start, &p);
    char *sl = p.s && !p.oom ? strrchr(p.s, '/') : nullptr;
    if (sl) {
        *sl = 0;
        (void)rmdir(p.s); /* refusé s'il contient autre chose */
    }
    unsent_forget(t, c->start, c->part);
    st_ds_printf(&l, "[rinex] %s : jour %s supprimé pendant sa reprise, période abandonnée", task_label(t),
                 day.s ? day.s : "");
    if (l.s && !l.oom) log_line("info", l.s);
    ge_ds_free(&day);
    ge_ds_free(&files[0]);
    ge_ds_free(&files[1]);
    ge_ds_free(&l);
    ge_ds_free(&p);
    return true;
}

/* Écriture remise, faute de place : pas la peine de recommencer à chaque tour. */
static bool sans_place(const st_rinex_result *r) { return r->rc && r->err.s && strstr(r->err.s, ST_RINEX_SANS_PLACE); }

/* Le disque est-il en cause ? « space » : réserve du disque, disque plein, ou quota atteint ; « error » : autre erreur
 * (lecture seule, écriture refusée) ; nullptr : non. */
static const char *disque_motif(const char *m)
{
    if (!m) return nullptr;
    if (strstr(m, ST_RINEX_SANS_PLACE) || strstr(m, "(os error 28)") || strstr(m, "(os error 122)")) return "space";
    return strstr(m, "(os error ") ? "error" : nullptr;
}

/* À l'arrêt, un fichier que le disque empêche de publier garde son tampon, et l'arrêt n'est pas fini. */
static void manque_note(st_rinex_task *t, const st_rinex_result *r)
{
    const char *m = r->rc ? disque_motif(r->err.s) : nullptr;
    if (!t->arret || t->passe > 1 || !m) return;
    if (!t->passe) t->rate = true;
    t->manque = m;
    t->refus = sans_place(r);
}

static void recover_delivered(void *arg, st_rinex_result *res)
{
    recover_t *r = arg;
    bool ok = res->rc == 0;
    manque_note(r->t, res);
    if (sans_place(res)) {
        const st_rinex_candidate *cand = &r->c[r->i];
        struct stat st;
        r->t->pass_failed = true;
        if (fstatat(cand->directory, cand->name, &st, AT_SYMLINK_NOFOLLOW) == 0)
            r->remis += st_rinex_taille_prevue(&r->cfg, (uint64_t)st.st_size);
    }
    if (!ok && day_deleted(r->t, &r->c[r->i])) {
        r->i++;
        recover_next(r);
        return;
    }
    r->successful &= ok;
    if (r->successful || !ok) report(r->t, res);
    note_closure(r->t, &r->tm, "recovery", r->c[r->i].start, r->started_at_ms, res);
    r->i++;
    recover_next(r);
}

/* Candidat déjà publié et inchangé : tampon retenu pour l'envoi, rien n'est réécrit. */
static bool hold_known(recover_t *r)
{
    const st_rinex_settings *c = &r->cfg;
    const st_rinex_candidate *cand = &r->c[r->i];
    struct stat sp, f[2];
    if (!r->has_known || !c->push || !stat_published(c, cand->start, cand->part, &r->known.pub, f) ||
        !same_stat(&r->known.files[0], &f[0]) || (r->known.pub.navigation && !same_stat(&r->known.files[1], &f[1])))
        return false;
    int fd = st_ad_read_child(cand->directory, cand->name);
    if (fd < 0) return false;
    int dir = fcntl(cand->directory, F_DUPFD_CLOEXEC, 0);
    char *name = st_strdup(cand->name);
    if (dir < 0 || !name || fstat(fd, &sp) != 0 || !same_stat(&r->known.spool, &sp)) {
        close(fd);
        if (dir >= 0) close(dir);
        free(name);
        return false;
    }
    r->held = (st_rinex_held){fd, dir, name, (uint64_t)sp.st_size};
    r->pub = r->known.pub;
    return true;
}

static void recover_one_work(void *p)
{
    recover_t *r = p;
    r->pub = (st_rinex_published){0};
    r->held = (st_rinex_held){-1, -1, nullptr, 0};
    r->perr = (ge_ds){0};
    r->prc = 0;
    if (hold_known(r)) return;
    r->prc = st_rinex_recover_one_held_timed(&r->cfg, &r->c[r->i], &r->pub, &r->held, &r->tm, &r->perr);
}

static void recover_one_done(void *p)
{
    recover_t *r = p;
    if (r->prc) {
        st_rinex_held_free(&r->held);
        if (r->pub.empty && r->c[r->i].part > 1 && !st_rinex_spool_unlink(r->c[r->i].directory, r->c[r->i].name)) {
            /* Partie trop courte pour le pas d'enregistrement : rien à publier, rien à garder. */
            st_rinex_result none;
            result_ok(&none, 0);
            ge_ds_free(&r->perr);
            recover_delivered(r, &none);
            return;
        }
        st_rinex_result res;
        result_err(&res, r->prc, r->perr.s ? r->perr.s : "", r->perr.len);
        ge_ds_free(&r->perr);
        recover_delivered(r, &res);
        ge_ds_free(&res.err);
        return;
    }
    ge_ds_free(&r->perr);
    deliver_closed(r->t, r->c[r->i].start, r->c[r->i].part, &r->pub, &r->held, &r->tm, recover_delivered, r);
}

/* Tampon effacé depuis l'inventaire (purge ou « Supprimer le jour » pendant un envoi) : rien à reprendre. */
static bool spool_gone(const st_rinex_candidate *c)
{
    struct stat st;
    return fstatat(c->directory, c->name, &st, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT;
}

static void recover_next(recover_t *r)
{
    while (r->i < r->n && spool_gone(&r->c[r->i])) r->i++;
    /* Arrêt : les périodes restantes attendent le démarrage, ou que le fichier en cours soit fermé. */
    r->t->recovering = r->i < r->n && !r->t->abandon && !(r->t->arret && !r->t->passe);
    if (r->t->recovering) r->t->recovered = r->c[r->i].start;
    jours_dire(r->t);
    if (!r->t->recovering) {
        recover_end(r);
        return;
    }
    /* Durées de ce candidat : l'inventaire de la passe compté en `reprise`. */
    st_rinex_timing_start(&r->tm, r->t->mono, r->t->mono_arg, ST_RXP_SNAPSHOT);
    r->tm.ns[ST_RXP_REPRISE] = r->inv_ns;
    r->tm.seen[ST_RXP_REPRISE] = true;
    r->tm.extra_ns = r->inv_ns;
    r->started_at_ms = now_ms(r->t);
    const unsent_t *known = unsent_find(r->t, r->c[r->i].start, r->c[r->i].part);
    r->has_known = known != nullptr;
    if (known) r->known = *known;
    if (st_bg_run(r->t->base, recover_one_work, recover_one_done, r)) {
        st_rinex_result res;
        result_err(&res, -2, "mémoire épuisée", strlen("mémoire épuisée"));
        recover_delivered(r, &res);
        ge_ds_free(&res.err);
    }
}

static void inventory_work(void *p)
{
    recover_t *r = p;
    r->irc = st_rinex_inventory(&r->cfg, r->now_period, 16384, 32, r->after, &r->c, &r->n, &r->partial, &r->ierr);
}

static void inventory_done(void *p)
{
    recover_t *r = p;
    st_rinex_task *t = r->t;
    int64_t now = mono_now(t);
    r->inv_ns = now > r->inv_t0 ? now - r->inv_t0 : 0;
    t->listing = false;
    jours_dire(t);
    purge_if_due(t); /* demandée pendant l'inventaire */
    fctx f = ctx_of("recovery", ST_RXP_REPRISE, false, 0);
    if (t->passe == 1) t->vus += r->n;
    if (r->irc) {
        if (t->arret && t->passe == 1 && disque_motif(r->ierr.s)) t->manque = "unreadable";
        report_err(t, f, r->irc, &r->ierr);
        r->c = nullptr;
        r->n = 0;
        r->successful = false;
        recover_end(r);
        return;
    }
    if (r->partial) report_msg(t, f, "inventaire de reprise partiel : budget atteint");
    t->cursor = r->n ? r->c[r->n - 1].start : -1;
    t->suite = r->partial && r->n;
    r->successful = !r->partial;
    r->i = 0;
    recover_next(r);
}

/* `recover(cfg, now_period, idx, st, cursor)` : rappel avec `successful`. */
static void recover(st_rinex_task *t, int64_t now_period, bool_cb cb, void *arg)
{
    recover_t *r = calloc(1, sizeof *r);
    if (!r) {
        cb(arg, false);
        return;
    }
    *r = (recover_t){.t = t, .now_period = now_period, .after = t->cursor, .held = {-1, -1, nullptr, 0},
                     .cb = cb, .arg = arg, .cfg = t->cfg};
    r->cfg.station = t->declared;
    r->cfg.voisine = false;
    r->inv_t0 = mono_now(t);
    t->pass_sent = t->pass_failed = false;
    t->pending++;
    t->listing = true;
    jours_dire(t);
    if (st_bg_run(t->base, inventory_work, inventory_done, r)) {
        t->listing = false;
        jours_dire(t);
        t->pending--;
        free(r);
        cb(arg, false);
    }
}

/* ---- Publications (tâche unique `busy`) ---------------------------------------------------- */
typedef enum { JOB_TICK, JOB_RECOVER, JOB_CLOSED, JOB_FINAL } job_kind;

struct job {
    st_rinex_task *t;
    job_kind kind;
    int64_t start;
    st_rinex_settings cfg; /* celle de la tâche, partie ouverte au lancement */
    bool cut;              /* période coupée : une partie sans rien à garder n'est pas une erreur */
    uint64_t ticket;
    ge_nav_store nav;
    bool has_nav;
    bool recovered;
    int fd;
    char *spool;
    int rc;
    uint64_t bytes;
    ge_ds err;
    st_rinex_published pub;
    st_rinex_held held;
    /* Durées de la clôture (JOB_CLOSED, JOB_FINAL ; propre au C). */
    st_rinex_timing tm;
    int64_t started_at_ms;
};

static void final_step(st_rinex_task *t);
static void finish_task(st_rinex_task *t);

/* ---- Purge (propre au C : jours jamais envoyés, place) ------------------------------------- */
/* Une sortie avec dépôt garde les jours plus vieux que keep_days dont un fichier publié n'a jamais été
 * envoyé (écart voulu : le Rust les efface sans rien dire), tant que la place le permet. Quand le disque
 * est rempli à 97 % (seuil de l'alerte « disque plein »), les plus anciens sont effacés un par un, et le
 * journal nomme les fichiers perdus. Les jours de keep_days et le jour en cours ne sont jamais touchés ici :
 * la place de tous les enregistrements d'un disque est tenue par st_place.c. Dans la Station, même ces jours-là ne partent,
 * faute de place, qu'avec le choix de l'administrateur : son `low_space` rend toujours faux.
 * Un dépôt qui ne répond pas peut tenir un envoi une demi-heure : la purge n'attend pas la fin de la
 * passe, elle laisse seulement de côté les jours sur lesquels la tâche de fond travaille. */
static bool low_space_default(void *arg, const char *dir)
{
    (void)arg;
    struct statvfs v;
    if (statvfs(dir, &v) != 0) return false;
    double used = (double)v.f_blocks - (double)v.f_bfree, all = used + (double)v.f_bavail;
    return all > 0.0 && used >= 0.97 * all;
}

static bool low_space(const st_rinex_task *t)
{
    return (t->low_space ? t->low_space : low_space_default)(t->low_space_arg, t->cfg.dir);
}

typedef struct {
    const st_rinex_task *t;
    char current[16], closed[16]; /* jours en cours d'écriture ou de publication : jamais purgés */
    char job[16], recovered[16];  /* jours de la tâche de fond : pas purgés maintenant */
    char (*days)[9];
    size_t n, later; /* jours jamais envoyés : effaçables ; en cours de reprise ou d'envoi */
} keep_t;

static void day_name(int64_t start, char out[16])
{
    ge_ds d = {0};
    st_rinex_day_of(start, &d);
    out[0] = 0;
    if (d.s && !d.oom && d.len < 16) memcpy(out, d.s, d.len + 1);
    ge_ds_free(&d);
}

/* Jours de la tâche de fond (clôture, reprise, envoi). */
static void busy_days(const st_rinex_task *t, char job[16], char recovered[16])
{
    job[0] = recovered[0] = 0;
    if (t->busy) day_name(t->busy->start, job);
    if (t->recovering) day_name(t->recovered, recovered);
}

uint64_t st_rinex_task_a_publier(const st_rinex_task *t)
{
    struct stat st;
    uint64_t tampon = t->spool >= 0 && fstat(t->spool, &st) == 0 ? (uint64_t)st.st_size : 0;
    uint64_t attente = t->attente.fd >= 0 && t->attente.len > t->attente.rd ? t->attente.len - t->attente.rd : 0;
    return (tampon || attente ? st_rinex_taille_prevue(&t->cfg, tampon + attente) + attente : 0) + t->remis;
}

bool st_rinex_task_busy_days(const st_rinex_task *t, char jours[2][9])
{
    char j[2][16];
    busy_days(t, j[0], j[1]);
    for (int k = 0; k < 2; k++) {
        bool ok = strlen(j[k]) == 8;
        memcpy(jours[k], ok ? j[k] : "\0\0\0\0\0\0\0\0", 9);
    }
    return t->listing;
}

static bool keep_day(void *arg, int parent, const char *day)
{
    keep_t *k = arg;
    if (!strcmp(day, k->current) || !strcmp(day, k->closed)) return true;
    bool busy = !strcmp(day, k->job) || !strcmp(day, k->recovered);
    if (!k->t->cfg.push) return busy;
    ge_ds names = {0};
    size_t n = st_rinex_day_unsent(&k->t->cfg, parent, day, &names);
    ge_ds_free(&names);
    if (busy) {
        k->later += n != 0;
        return true;
    }
    if (!n) return false;
    char(*v)[9] = realloc(k->days, (k->n + 1) * sizeof *v);
    if (v) {
        k->days = v;
        memcpy(v[k->n++], day, 9);
    }
    return true;
}

static int cmp_day(const void *a, const void *b) { return strcmp(a, b); }

/* Place insuffisante : jour jamais envoyé effacé, fichiers nommés au journal. Un jour impossible à
 * effacer n'y est dit qu'une fois (les jours passent du plus ancien au plus récent). */
static bool erase_unsent(st_rinex_task *t, const char *day)
{
    int fd = st_ad_open(t->cfg.dir);
    if (fd < 0) return false;
    ge_ds names = {0}, l = {0};
    size_t n = st_rinex_day_unsent(&t->cfg, fd, day, &names);
    int r = st_ad_remove_flat_day(fd, day, 4096);
    close(fd);
    bool said = r && strcmp(day, t->stuck) <= 0;
    if (r && !said) memcpy(t->stuck, day, sizeof t->stuck);
    st_ds_printf(&l, "[rinex] %s : place insuffisante, jour %s %s ; %zu fichier(s) jamais envoyé(s) au dépôt : %s",
                 task_label(t), day, r ? "à effacer, effacement en échec" : "effacé", n, names.s ? names.s : "");
    if (!said && l.s && !l.oom) log_line("warn", l.s);
    ge_ds_free(&names);
    ge_ds_free(&l);
    return r == 0;
}

static void purge_now(st_rinex_task *t, const int64_t *closed)
{
    if (t->effacer && !t->effacer(t->effacer_arg)) return; /* la purge reste due */
    keep_t k = {.t = t};
    if (t->has_current) day_name(t->current, k.current);
    if (closed) day_name(*closed, k.closed);
    busy_days(t, k.job, k.recovered);
    purge_days(t->cfg.dir, t->cfg.keep_days, t->purge_s, 16384, 32, 4096, keep_day, &k);
    if (k.n) qsort(k.days, k.n, sizeof *k.days, cmp_day);
    size_t gone = 0;
    for (size_t i = 0; i < k.n && low_space(t); i++) gone += erase_unsent(t, k.days[i]);
    size_t kept = k.n - gone + k.later;
    if (kept && kept != t->kept_days) {
        ge_ds l = {0};
        st_ds_printf(&l, "[rinex] %s : %zu jour(s) de plus de %u jours gardé(s), des fichiers n'ont jamais été "
                         "envoyés au dépôt", task_label(t), kept, t->cfg.keep_days);
        if (l.s && !l.oom) log_line("warn", l.s);
        ge_ds_free(&l);
    }
    t->kept_days = kept;
    free(k.days);
}

/* Purge en attente. Pendant une tâche de fond (clôture, reprise, réécriture), ses jours sont laissés de
 * côté et la purge reste due : le jour fermé est purgé après sa publication et son envoi, jamais
 * pendant. Même limite que si la purge avait tourné au changement de jour (heure relevée alors). */
static void purge_if_due(st_rinex_task *t)
{
    if (!t->purge_due || t->listing || (t->effacer && !t->effacer(t->effacer_arg))) return;
    t->purge_due = t->busy != nullptr;
    purge_now(t, nullptr);
}

static void job_end(job *j)
{
    st_rinex_task *t = j->t;
    if (j->has_nav) ge_nav_store_free(&j->nav);
    if (j->fd >= 0) close(j->fd);
    free(j->spool);
    ge_ds_free(&j->err);
    st_rinex_held_free(&j->held);
    bool final = j->kind == JOB_FINAL;
    if (t->busy == j) t->busy = nullptr;
    jours_dire(t);
    t->pending--;
    free(j);
    purge_if_due(t);
    if (final) {
        finish_task(t);
        return;
    }
    if (t->phase == PH_FINAL && !t->busy) final_step(t);
    if (t->phase == PH_LOOP && t->sure && t->attente.fd >= 0) event_active(t->pump, EV_TIMEOUT, 0);
    if (t->phase == PH_LOOP && !t->closing && !t->busy && t->again) {
        t->again = false;
        t->skip_ticks = 0; /* partie jamais publiée : pas d'attente, même avec un dépôt en panne */
        event_active(t->tick, 0, 0);
    }
}

static void job_report(job *j, st_rinex_result *r)
{
    if (j->kind == JOB_FINAL)
        report(j->t, r);
    else
        st_rinex_apply_background_report(j->t->status, r, j->t->revision, j->ticket);
}

static job *job_new(st_rinex_task *t, job_kind k)
{
    job *j = calloc(1, sizeof *j);
    if (!j) return nullptr;
    *j = (job){.t = t, .kind = k, .fd = -1, .held = {-1, -1, nullptr, 0}};
    j->cfg = t->cfg;
    j->cfg.part = t->part;
    t->pending++;
    return j;
}

/* Tic : reprise, puis réécriture de la période en cours depuis son tampon. */
static void tick_write_work(void *p)
{
    job *j = p;
    j->rc = st_rinex_write_period_spool(&j->cfg, j->spool, j->start, &j->nav, &j->bytes, &j->err);
}

static void tick_write_done(void *p)
{
    job *j = p;
    if (j->recovered || j->rc) {
        st_rinex_result r = {.rc = j->rc, .bytes = j->bytes, .err = j->err};
        j->err = (ge_ds){0};
        job_report(j, &r);
        /* Remise faute de place : dite une fois au journal, pas à chaque tour. */
        const char *dite = j->t->status->last_failure.message;
        bool encore = sans_place(&r) && dite && strstr(dite, ST_RINEX_SANS_PLACE);
        if (r.rc) note_failure(j->t, ctx_of("tick", ST_RXP_ECRITURE, true, j->start), &r, !encore);
        ge_ds_free(&r.err);
    }
    job_end(j);
}

static void tick_recovered(void *arg, bool ok)
{
    job *j = arg;
    j->recovered = ok;
    if (j->t->abandon || j->t->arret) { /* arrêt : pas de réécriture, le tampon suffit à la reprise */
        job_end(j);
        return;
    }
    ge_ds sp = {0};
    st_rinex_spool_path(&j->cfg, j->start, &sp);
    j->spool = sp.oom ? nullptr : st_ds_take(&sp);
    ge_ds_free(&sp);
    if (!j->spool || st_bg_run(j->t->base, tick_write_work, tick_write_done, j)) {
        j->rc = -2;
        ge_ds_cat(&j->err, "mémoire épuisée");
        tick_write_done(j);
    }
}

static void recover_only_done(void *arg, bool ok)
{
    (void)ok;
    job_end(arg);
}

/* Période fermée (ou fin du flux) : publication depuis le tampon, puis envoi. */
static const char *job_origin(const job *j) { return j->kind == JOB_FINAL ? "end_of_stream" : "rotation"; }

static void closed_delivered(void *arg, st_rinex_result *r)
{
    job *j = arg;
    job_report(j, r);
    note_closure(j->t, &j->tm, job_origin(j), j->start, j->started_at_ms, r);
    job_end(j);
}

static void closed_work(void *p)
{
    job *j = p;
    int fd = j->fd;
    j->fd = -1;
    j->rc = st_rinex_write_closed_timed(&j->cfg, fd, j->start, &j->nav, &j->pub, &j->held, &j->tm, &j->err);
}

/* Partie trop courte pour le pas d'enregistrement : aucune époque à garder, tampon effacé. */
static bool drop_empty(const st_rinex_settings *c, int64_t start)
{
    ge_ds p = {0};
    st_rinex_spool_path(c, start, &p);
    char *sl = p.oom || !p.s ? nullptr : strrchr(p.s, '/');
    bool ok = false;
    if (sl) {
        *sl = 0;
        int d = st_ad_open(p.s);
        ok = d >= 0 && st_rinex_spool_unlink(d, sl + 1) == 0;
        if (d >= 0) close(d);
    }
    ge_ds_free(&p);
    return ok;
}

static void closed_done(void *p)
{
    job *j = p;
    if (j->rc && (j->cut || j->cfg.part > 1) && j->pub.empty && drop_empty(&j->cfg, j->start)) {
        j->rc = 0;
        st_rinex_result r;
        result_ok(&r, 0);
        closed_delivered(j, &r);
        return;
    }
    if (j->rc) {
        st_rinex_held_free(&j->held);
        st_rinex_result r = {.rc = j->rc, .err = j->err};
        j->err = (ge_ds){0};
        ge_ds sp = {0};
        struct stat st;
        st_rinex_spool_path(&j->cfg, j->start, &sp);
        if (sans_place(&r) && sp.s && !sp.oom && stat(sp.s, &st) == 0)
            j->t->remis += st_rinex_taille_prevue(&j->cfg, (uint64_t)st.st_size);
        ge_ds_free(&sp);
        manque_note(j->t, &r);
        job_report(j, &r);
        note_closure(j->t, &j->tm, job_origin(j), j->start, j->started_at_ms, &r);
        ge_ds_free(&r.err);
        job_end(j);
        return;
    }
    deliver_closed(j->t, j->start, j->cfg.part, &j->pub, &j->held, &j->tm, closed_delivered, j);
}

static void job_closed(st_rinex_task *t, job *j, int fd, int64_t start, const st_rinex_timing *tm, int64_t at_ms)
{
    j->tm = *tm;
    j->started_at_ms = at_ms;
    j->fd = fd;
    j->start = start;
    j->has_nav = nav_clone(&j->nav, &t->feeder.nav);
    if (!j->has_nav || st_bg_run(t->base, closed_work, closed_done, j)) {
        j->rc = -2;
        ge_ds_cat(&j->err, "mémoire épuisée");
        closed_done(j);
    }
}

/* ---- Boucle -------------------------------------------------------------------------------- */
/* Tour sans passe de reprise : dépôt en panne, essais espacés (voir space_passes). */
static bool skip_pass(st_rinex_task *t)
{
    if (!t->skip_ticks) return false;
    t->skip_ticks--;
    return true;
}

static void init_envoi(st_rinex_task *t);
static void arret_refaire(st_rinex_task *t);
static void tick_cb(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    st_rinex_task *t = p;
    if (t->phase == PH_INIT) init_envoi(t);
    if (t->retenu) arret_refaire(t);
    if (t->phase != PH_LOOP || t->closing) return;
    /* L'horloge peut se régler pendant que le récepteur est muet. */
    if (t->attente.fd >= 0) event_active(t->pump, EV_TIMEOUT, 0);
    if (t->has_current && t->spool >= 0) {
        if (t->spool_failed || t->busy) return;
        job *j = job_new(t, JOB_TICK);
        if (!j) return;
        j->start = t->current;
        j->ticket = t->revision;
        j->has_nav = nav_clone(&j->nav, &t->feeder.nav);
        if (!j->has_nav) {
            t->pending--;
            free(j);
            return;
        }
        t->busy = j;
        jours_dire(t);
        if (skip_pass(t))
            tick_recovered(j, false);
        else
            recover(t, t->current, tick_recovered, j);
    } else if (!t->has_current && !t->busy && !skip_pass(t)) {
        job *j = job_new(t, JOB_RECOVER);
        if (!j) return;
        t->busy = j;
        jours_dire(t);
        int64_t cutoff = st_rinex_period_start(ge_epoch_from_unix_utc((double)now_s(t), nullptr), t->cfg.period);
        recover(t, cutoff, recover_only_done, j);
    }
}

/* Première trame d'amorçage à garder. GLONASS seul, sortie journalière : la trame qui finit l'époque de la
 * veille n'entre pas dans le nouveau jour, rien n'y dirait sa date (écart voulu avec le Rust). */
static size_t seed_first(const st_rinex_task *t)
{
    return t->cfg.period == ST_RINEX_DAILY && !t->dated ? t->prev_skip : 0;
}

/* `again` : nouvel essai dans la même période. L'époque d'avant, reçue pendant que le tampon manquait, y va
 * entière ; `prev` seul n'en a que la dernière trame. */
static int open_spool(st_rinex_task *t, int64_t key, unsigned from, bool again, int *fd, ge_ds *err)
{
    t->check_ms = now_ms(t);
    t->from = from;
    size_t skip = again ? 0 : seed_first(t);
    if (skip > t->prev.n) skip = t->prev.n;
    const ge_sv *seed = skip ? t->prev.frames + skip : t->prev.frames;
    size_t n = t->prev.n - skip, k = again && t->older.n > t->older_skip ? t->older.n - t->older_skip : 0;
    ge_sv *all = k ? malloc((k + n) * sizeof *all) : nullptr;
    if (all) {
        memcpy(all, t->older.frames + t->older_skip, k * sizeof *all);
        if (n) memcpy(all + k, seed, n * sizeof *all);
        seed = all;
        n += k;
    }
    /* Le disque a pu se remplir ou disparaître depuis le dernier passage de st_place.c. */
    int r = 0;
    if (t->cfg.place && !t->cfg.place(t->cfg.place_arg, 65536)) {
        ge_ds_cat(err, ST_RINEX_SANS_PLACE);
        r = -3;
    }
    if (!r) r = st_rinex_open_part(&t->cfg, key, t->has_id ? &t->id : nullptr, from, seed, n, fd, &t->part, err);
    free(all);
    if (!r) t->perdues = 0;
    if (!r && t->part > 1) {
        ge_ds l = {0}, p = {0};
        rfc3339_secs(&p, key * 1000);
        st_ds_printf(&l, "[rinex] %s : période %s, partie %u : fichiers « -%u », rangés à côté des précédents",
                     task_label(t), p.s ? p.s : "", t->part, t->part);
        if (!l.oom) log_line("info", l.s);
        ge_ds_free(&l);
        ge_ds_free(&p);
    }
    return r;
}

/* Écriture entière, ou errno. */
static int write_all(int fd, const uint8_t *b, size_t n)
{
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, b + off, n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return w < 0 ? errno : EIO;
        off += (size_t)w;
    }
    return 0;
}

/* La dernière trame reçue finit-elle une époque ? */
static bool epoch_closed(const st_rinex_task *t) { return t->cur.n == 1 && t->cur_skip == 1; }

/* Trames de l'époque de la dernière trame reçue, elle comprise ; epoch_frame(0) est la dernière. */
static size_t epoch_count(const st_rinex_task *t)
{
    if (epoch_closed(t)) return 1 + (t->prev.n > t->prev_skip ? t->prev.n - t->prev_skip : 0);
    return t->cur.n > t->cur_skip ? t->cur.n - t->cur_skip : 0;
}

static const ge_sv *epoch_frame(const st_rinex_task *t, size_t k)
{
    return k < t->cur.n ? &t->cur.frames[t->cur.n - 1 - k] : &t->prev.frames[t->prev.n - 1 - (k - t->cur.n)];
}

/* Relecture de l'attente : le tampon, long de `size` octets, a l'époque en cours sauf ses `missing`
 * dernières trames. Il revient à la fin de l'époque d'avant, pour qu'aucune ne soit partagée entre deux
 * fichiers après un arrêt ; l'époque entière reste due. */
static bool epoch_back(st_rinex_task *t, uint64_t size, size_t missing)
{
    size_t n = epoch_count(t);
    uint64_t cut = 0;
    for (size_t k = missing; k < n; k++) cut += epoch_frame(t, k)->n;
    if (cut > size) {
        cut = 0;
        n = missing;
    }
    size -= cut;
    if (ftruncate(t->spool, (off_t)size) != 0) return false;
    t->owed = n > missing ? n : missing;
    return true;
}

static void spool_write(st_rinex_task *t, const uint8_t *b, size_t n)
{
    struct stat st;
    bool sized = t->draining && fstat(t->spool, &st) == 0;
    int e = write_all(t->spool, b, n);
    if (!e) return;
    /* Une trame perdue par ligne en ferait des milliers : une ligne, puis une par minute, avec leur nombre. */
    int64_t mono = mono_now(t) / 1000000 + 1;
    t->perdues++;
    if (t->perdues_ms && mono - t->perdues_ms < 60000) {
        if (sized && epoch_back(t, (uint64_t)st.st_size, 1)) {
            t->wait_told = true;
        } else if (!t->spool_failed) {
            t->spool_failed = true;
            t->revision++;
        }
        return;
    }
    if (t->perdues > 1 && t->perdues_ms) {
        ge_ds l = {0};
        st_ds_printf(&l, "[rinex] %s : écriture en échec, %llu trames perdues depuis la première erreur", task_label(t),
                     (unsigned long long)t->perdues);
        if (l.s && !l.oom) log_line("warn", l.s);
        ge_ds_free(&l);
    }
    t->perdues_ms = mono;
    fctx f = ctx_of("stream", ST_RXP_TAMPON, t->has_current, t->current);
    if (sized && epoch_back(t, (uint64_t)st.st_size, 1)) {
        t->wait_told = true; /* trame relue de l'attente : elle sera écrite plus tard */
        report_io(t, f, e);
        return;
    }
    t->spool_failed = true;
    t->revision++;
    report_io(t, f, e);
}

/* Tampon qui n'a pas pu être ouvert : nouvel essai, pour la même période et la même partie. */
static void reopen_spool(st_rinex_task *t)
{
    ge_ds err = {0};
    int fd;
    int r = open_spool(t, t->current, t->from, true, &fd, &err);
    st_rinex_result res;
    if (r)
        result_err(&res, r, err.s ? err.s : "", err.len);
    else
        result_ok(&res, 0);
    report(t, &res);
    if (r) {
        /* Déjà au journal à la première erreur : pas une ligne par minute. */
        note_failure(t, ctx_of("stream", ST_RXP_TAMPON, true, t->current), &res, false);
    } else {
        t->spool = fd;
        ge_ds l = {0};
        st_ds_printf(&l, "[rinex] %s : tampon rouvert, l'enregistrement reprend", task_label(t));
        if (l.s && !l.oom) log_line("info", l.s);
        ge_ds_free(&l);
    }
    ge_ds_free(&res.err);
    ge_ds_free(&err);
}

/* Au plus une fois par minute. */
static bool minute_passed(st_rinex_task *t)
{
    int64_t now = now_ms(t);
    if (now >= t->check_ms && now - t->check_ms < 60000) return false;
    t->check_ms = now;
    return true;
}

/* Le tampon ouvert est-il encore celui de son chemin ? Non si son disque est parti : ce qui s'y écrit serait perdu. */
static bool spool_there(const st_rinex_task *t)
{
    st_rinex_settings c = t->cfg;
    ge_ds p = {0};
    struct stat a, b;
    c.part = t->part;
    st_rinex_spool_path(&c, t->current, &p);
    bool ok = p.oom || !p.s || fstat(t->spool, &a) != 0 || (lstat(p.s, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino);
    ge_ds_free(&p);
    return ok;
}

/* Une fois par minute au plus, à la fin d'une époque (propre au C) : un jour gardé car jamais envoyé
 * est effacé si la place manque ; un tampon qui n'a pas pu être ouvert est rouvert, après une purge, et
 * l'enregistrement reprend à cette époque au lieu d'attendre la période suivante. */
static void minute_check(st_rinex_task *t)
{
    if (!minute_passed(t)) return;
    if (t->has_current && t->spool >= 0 && !spool_there(t)) {
        close(t->spool);
        t->spool = -1;
        t->spool_failed = false;
    }
    bool reopen = t->has_current && t->spool < 0;
    if (reopen || (t->kept_days && low_space(t))) {
        t->purge_due = true;
        t->purge_s = now_s(t);
    }
    purge_if_due(t);
    if (reopen) reopen_spool(t);
}

/* Trames d'amorçage d'avant la coupure : jamais dans le tampon d'après. */
static void forget_frames(st_rinex_task *t)
{
    st_epoch_frames none;
    (void)st_epoch_frames_rotate(&t->cur, &none);
    st_epoch_frames_free(&none);
    st_epoch_frames_free(&t->prev);
    st_epoch_frames_free(&t->older);
    t->cur_skip = t->prev_skip = t->older_skip = 0;
    t->prev_valid = true;
}

/* Partie ouverte juste après la fin du jour `day`, avant qu'une époque du lendemain soit gardée : toutes ses
 * époques sont du lendemain. GLONASS seul ne le dit pas à la relecture, qui les daterait du matin de ce jour :
 * tampon effacé ici, comme la relecture efface celui des autres flux. */
static bool drop_foreign(const st_rinex_task *t, int64_t day)
{
    if (t->part < 2 || t->own || !t->next || t->dated || t->cfg.period != ST_RINEX_DAILY) return false;
    st_rinex_settings c = t->cfg;
    c.part = t->part;
    return drop_empty(&c, day);
}

/* Le numéro de station du flux, ou l'antenne, change : la partie ouverte est close et publiée, avec la
 * station `was`, la suite de la période va dans une nouvelle partie (st_rinex.h). */
static void cut_part(st_rinex_task *t, const st_station_rewrite *was)
{
    int64_t at_ms = now_ms(t);
    st_rinex_timing tm;
    st_rinex_timing_start(&tm, t->mono, t->mono_arg, ST_RXP_SNAPSHOT);
    int fd = t->spool;
    unsigned next = t->part + 1;
    t->spool = -1;
    t->revision++;
    ge_ds err = {0};
    int r = st_rinex_finish_spool(fd, !t->spool_failed, &err);
    if (r) closure_refused(t, &tm, ST_RXP_SNAPSHOT, "rotation", t->current, at_ms, r, err.s ? err.s : "", err.len);
    ge_ds_free(&err);
    /* Publication déjà en cours : le tampon attend la reprise, après la fin de la période. */
    job *j = r || t->busy ? nullptr : job_new(t, JOB_CLOSED);
    if (!j) {
        close(fd);
    } else {
        j->ticket = t->revision;
        j->cut = true;
        j->cfg.station = was;
        t->busy = j;
        jours_dire(t);
        job_closed(t, j, fd, t->current, &tm, at_ms);
    }
    t->spool_failed = false;
    err = (ge_ds){0};
    r = open_spool(t, t->current, next, false, &fd, &err);
    if (r)
        report_err(t, ctx_of("stream", ST_RXP_TAMPON, true, t->current), r, &err);
    else
        t->spool = fd;
    ge_ds_free(&err);
    t->own = t->dated = t->next = false;
}

/* Trame RTCM entière, au CRC juste. */
static bool frame_ok(const uint8_t *b, size_t n)
{
    return n >= 6 && b[0] == GC_PREAMBLE && n == (size_t)((b[1] & 3u) << 8 | b[2]) + 6 &&
           gc_crc24q(b, n - 3) == ((uint32_t)b[n - 3] << 16 | (uint32_t)b[n - 2] << 8 | b[n - 1]);
}

/* Numéro de station d'une trame MSM ; `glo` : GLONASS. */
static bool msm_id(const uint8_t *b, size_t n, uint16_t *id, bool *glo)
{
    size_t po, pl;
    gc_msm_header h;
    if (!frame_ok(b, n)) return false;
    gc_frame_payload(b, n, &po, &pl);
    if (gc_decode_msm_header(b + po, pl, &h) != GC_OK) return false;
    *id = h.station_id;
    *glo = h.constellation == GC_GLONASS;
    return true;
}

static void watch_id(st_rinex_task *t, const uint8_t *b, size_t n, int64_t at)
{
    uint16_t id;
    bool glo;
    if (!msm_id(b, n, &id, &glo)) return;
    if (t->mixed || (t->has_id && t->id == id)) {
        t->dated |= !glo;
        return;
    }
    bool changed = t->has_id;
    uint16_t was = t->id;
    t->has_id = true;
    t->id = id;
    if (!changed) {
        t->dated |= !glo;
        return;
    }
    ge_ds l = {0};
    int64_t since = at - t->cut_ms;
    t->cut_ms = at;
    if (since >= 0 && since < 1000) {
        /* Deux changements dans la même seconde : le flux mêle deux bases. Couper à chaque trame ne
         * donnerait que des miettes ; le tampon est gardé, sa publication sera refusée (comme le Rust). */
        t->mixed = true;
        st_ds_printf(&l, "[rinex] %s : numéros de station %u et %u mêlés dans le flux, période laissée entière",
                     task_label(t), (unsigned)was, (unsigned)id);
        if (!l.oom) log_line("warn", l.s);
        ge_ds_free(&l);
        return;
    }
    forget_frames(t);
    st_ds_printf(&l, "[rinex] %s : numéro de station du flux changé (%u, puis %u)", task_label(t), (unsigned)was,
                 (unsigned)id);
    if (!l.oom) log_line("info", l.s);
    ge_ds_free(&l);
    if (t->has_current && t->spool >= 0) cut_part(t, t->cfg.station);
    t->dated |= !glo;
}

uint64_t st_rinex_task_open_day(const st_rinex_task *t, int64_t *start)
{
    if (!t || !t->has_current || t->spool < 0 || t->spool_failed || t->cfg.period != ST_RINEX_DAILY ||
        t->cfg.interval_s != 30.0 || t->cfg.version != 3.04)
        return 0;
    *start = t->current;
    return t->current_epochs;
}

/* Corps de la boucle pour une trame datée `at` ; `seen` : sa réception, pour l'écart entre deux
 * changements de numéro (une trame peut avoir attendu dans la file la fin de la reprise). */
static void process(st_rinex_task *t, const uint8_t *b, size_t n, int64_t at, int64_t seen)
{
    watch_id(t, b, n, seen);
    ge_epoch now = ge_epoch_from_unix_utc((double)at / 1000.0, nullptr);
    ge_epoch_obs *eps = nullptr;
    size_t ne = 0;
    (void)ge_feeder_push(&t->feeder, b, n, now, &eps, &ne);
    if (ne) {
        st_epoch_frames closed;
        bool valid = st_epoch_frames_rotate(&t->cur, &closed);
        st_epoch_frames_free(&t->older);
        t->older = t->prev;
        t->older_skip = t->prev_skip;
        t->prev_skip = valid ? t->cur_skip : 0;
        t->cur_skip = t->feeder.assembler.n_open == 0;
        t->prev_valid = valid;
        if (valid)
            t->prev = closed;
        else
            st_epoch_frames_new(&t->prev, 0, 0);
    }
    bool oom;
    (void)st_epoch_frames_push(&t->cur, b, n, &oom); /* dépassement : avertissement seulement */
    bool has_new = false;
    int64_t new_key = 0;
    for (size_t k = 0; k < ne; k++) {
        const ge_epoch_obs *e = &eps[k];
        int64_t of = st_rinex_period_start(e->t, t->cfg.period);
        t->own |= t->has_current && of == t->current;
        t->next |= t->has_current && of > t->current;
        if (!st_rinex_keep(&t->cfg, e, t->has_last ? &t->last : nullptr)) continue;
        t->last = e->t;
        t->has_last = true;
        int64_t key = st_rinex_period_start(e->t, t->cfg.period);
        if (!t->prev_valid && !(t->has_current && t->current == key)) continue;
        if (!t->has_current) {
            t->has_current = t->own = true;
            t->current = key;
            /* Place faite avant le premier fichier (propre au C) : disque plein au démarrage. */
            t->purge_due = true;
            t->purge_s = now_s(t);
            purge_if_due(t);
            ge_ds err = {0};
            int fd;
            int r = open_spool(t, key, 1, false, &fd, &err);
            if (r)
                report_err(t, ctx_of("stream", ST_RXP_TAMPON, true, key), r, &err);
            else
                t->spool = fd;
            ge_ds_free(&err);
        } else if (t->current != key) {
            if (!has_new || new_key != key) t->current_epochs = 0;
            has_new = true;
            new_key = key;
        }
        t->current_epochs++;
        t->status->frames_sent++;
    }
    for (size_t k = 0; k < ne; k++) ge_epoch_obs_free(&eps[k]);
    free(eps);
    if (ne && !has_new) minute_check(t);
    if (t->spool >= 0) spool_write(t, b, n);
    if (!has_new) return;
    /* Changement de période : l'ancienne publiée une dernière fois, la nouvelle ouverte. */
    int64_t closed = t->current;
    t->current = new_key;
    t->mixed = false;
    t->revision++;
    int closed_fd = -1;
    unsigned closed_part = t->part;
    /* Durées de la clôture (propre au C) : depuis la fermeture du tampon. */
    st_rinex_timing tm;
    st_rinex_timing_start(&tm, t->mono, t->mono_arg, ST_RXP_SNAPSHOT);
    int64_t at_ms = now_ms(t);
    if (t->spool >= 0) {
        int fd = t->spool;
        t->spool = -1;
        ge_ds err = {0};
        int r = st_rinex_finish_spool(fd, !t->spool_failed, &err);
        if (r) {
            closure_refused(t, &tm, ST_RXP_SNAPSHOT, "rotation", closed, at_ms, r, err.s ? err.s : "", err.len);
            close(fd);
        } else {
            closed_fd = fd;
        }
        ge_ds_free(&err);
    }
    if (closed_fd >= 0 && drop_foreign(t, closed)) {
        close(closed_fd);
        closed_fd = -1;
    }
    t->spool_failed = false;
    t->owed = 0; /* la trame qui ouvre la période va dans le nouveau tampon */
    /* Changement de jour : la place est faite AVANT d'ouvrir le nouveau fichier et quelle que soit
     * l'issue de la clôture, sinon un disque plein arrête l'enregistrement pour de bon (écart voulu :
     * le Rust purge après, seulement si la clôture commence). Le jour qui se ferme n'est pas touché ici :
     * il est purgé, s'il doit l'être, après sa publication (`purge_due` reste posé, voir job_end). */
    int64_t s = now_s(t);
    ge_ds day = {0};
    st_rinex_day_of(s, &day);
    if (!day.oom && day.len < sizeof t->last_purge && strcmp(t->last_purge, day.s)) {
        memcpy(t->last_purge, day.s, day.len + 1);
        t->purge_due = true;
        t->purge_s = s;
        if (!t->listing) purge_now(t, &closed);
    }
    ge_ds_free(&day);
    {
        ge_ds err = {0};
        int fd;
        int r = open_spool(t, new_key, 1, false, &fd, &err);
        if (r) {
            report_err(t, ctx_of("stream", ST_RXP_TAMPON, true, new_key), r, &err);
        } else {
            t->spool = fd;
            spool_write(t, b, n);
        }
        ge_ds_free(&err);
        t->own = true;
        t->dated = t->next = false;
    }
    if (closed_fd < 0) return;
    if (t->busy && t->busy->cut) {
        /* Coupure juste avant la fin de la période (propre au C) : sa première partie se publie encore.
         * Rien n'est perdu ni refusé, celle-ci est publiée dès que l'autre l'est. */
        close(closed_fd);
        t->again = true;
    } else if (t->busy) {
        close(closed_fd);
        const char *m = "publication occupee : tampon ferme conserve pour reprise périodique";
        closure_refused(t, &tm, ST_RXP_OCCUPEE, "rotation", closed, at_ms, -1, m, strlen(m));
    } else {
        job *j = job_new(t, JOB_CLOSED);
        if (!j) {
            close(closed_fd);
        } else {
            j->ticket = t->revision;
            j->cfg.part = closed_part;
            t->busy = j;
            jours_dire(t);
            job_closed(t, j, closed_fd, closed, &tm, at_ms);
        }
    }
}

/* ---- Heure sûre (propre au C, voir st_rinex_run.h) ------------------------------------------ */
/* Les éphémérides du flux confirment l'heure : 4 satellites au moins dont le t0e (toe), avec le numéro de
 * semaine du message lui-même, est à moins de 6 h de l'horloge. Un t0e plus loin dans l'avenir prouve
 * une horloge en retard : tout est à refaire. GLONASS ne compte pas : pas de semaine dans son message. */
#define EPH_NEAR_S 21600.0

static void check_eph(st_rinex_task *t, const uint8_t *p, size_t n, ge_epoch now)
{
    static const struct {
        uint16_t type;
        uint8_t sys, week_bits, toe_bits, toe_s;
        uint16_t week0, toe_at; /* semaine GPS de la semaine 0 ; bit où commence le t0e */
        double lag_s;           /* temps GPS moins temps de la constellation */
    } kinds[] = {
        {1019, 0, 10, 16, 16, 0, 288, 0.0},     /* GPS */
        {1042, 1, 13, 17, 8, 1356, 299, 14.0},  /* BeiDou */
        {1045, 2, 12, 14, 60, 1024, 294, 0.0},  /* Galileo F/NAV */
        {1046, 2, 12, 14, 60, 1024, 294, 0.0},  /* Galileo I/NAV */
    };
    uint16_t type = gc_msg_type(p, n);
    int64_t now_week;
    double now_sow;
    ge_epoch_to_gps(now, &now_week, &now_sow);
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++) {
        if (kinds[k].type != type) continue;
        gc_bitreader r;
        uint64_t sat, week, toe;
        gc_br_init(&r, p, n);
        if (!gc_br_skip(&r, 12) || !gc_br_u(&r, 6, &sat) || !gc_br_u(&r, kinds[k].week_bits, &week) ||
            !gc_br_skip(&r, kinds[k].toe_at - 18u - kinds[k].week_bits) || !gc_br_u(&r, kinds[k].toe_bits, &toe))
            return;
        double sow = (double)toe * kinds[k].toe_s;
        /* Début de semaine : le message peut encore porter la semaine d'avant. Un démarrage à ce moment attend
         * donc jusqu'à 6 h environ (dit dans docs/station/INSTALLATION.md). */
        if (sow < EPH_NEAR_S) return;
        int64_t span = (int64_t)1 << kinds[k].week_bits;
        int64_t d = ((int64_t)week + kinds[k].week0 - now_week) % span;
        if (d < 0) d += span;
        if (d >= span / 2) d -= span;
        double ahead = (double)d * 604800.0 + sow + kinds[k].lag_s - now_sow;
        if (ahead > EPH_NEAR_S)
            memset(t->eph_near, 0, sizeof t->eph_near);
        else if (ahead > -EPH_NEAR_S)
            t->eph_near[kinds[k].sys] |= (uint64_t)1 << sat;
        return;
    }
}

static bool eph_confirms(const st_rinex_task *t)
{
    int near = 0;
    for (size_t s = 0; s < 3; s++)
        for (uint64_t m = t->eph_near[s]; m; m &= m - 1) near++;
    return near >= 4;
}

static void check_clock(st_rinex_task *t, const uint8_t *b, size_t n)
{
    int64_t ms = now_ms(t);
    size_t po, pl;
    bool sure = !t->heure || t->heure(t->heure_arg) != ST_HORLOGE_NON_SYNCHRO;
    if (!sure && ms >= 1767225600000LL && frame_ok(b, n)) { /* 2026 : avant, l'horloge n'a jamais été réglée */
        gc_frame_payload(b, n, &po, &pl);
        check_eph(t, b + po, pl, ge_epoch_from_unix_utc((double)ms / 1000.0, nullptr));
        sure = eph_confirms(t);
    }
    if (!sure) return;
    t->sure = true;
    if (!t->heure) return;
    ge_ds day = {0}, l = {0};
    st_rinex_day_of(now_s(t), &day);
    size_t aside = day.oom ? 0 : st_attente_put_aside(t->cfg.dir, day.s);
    if (aside) {
        st_ds_printf(&l,
                     "[rinex] %s : %zu enregistrement(s) d'un démarrage précédent, reçus sans heure sûre, impossibles "
                     "à dater : rangés dans %s sous « heure-inconnue-… », sans fichier RINEX",
                     task_label(t), aside, day.s);
        if (!l.oom) log_line("warn", l.s);
    }
    ge_ds_free(&day);
    ge_ds_free(&l);
}

/* Place faite à une trame ou à une antenne, au besoin aux dépens des démarrages précédents. */
static int keep_waiting(st_rinex_task *t, const uint8_t *b, size_t n, int64_t mono, bool antenna)
{
    int r = st_attente_put(&t->attente, b, n, mono, antenna);
    while (r == -EFBIG && st_attente_drop_oldest(&t->attente, t->cfg.dir)) {
        ge_ds l = {0};
        st_ds_printf(&l,
                     "[rinex] %s : attente pleine, l'enregistrement sans heure le plus ancien d'un démarrage "
                     "précédent, impossible à dater, est effacé",
                     task_label(t));
        if (!l.oom) log_line("warn", l.s);
        ge_ds_free(&l);
        r = st_attente_put(&t->attente, b, n, mono, antenna);
    }
    return r;
}

/* Déclaration des trames reçues, inscrite avant la première que cette tâche met en attente, et à chaque changement. */
static int note_waiting(st_rinex_task *t, int64_t mono)
{
    if (t->wait_noted) return 0;
    ge_ds d = {0};
    int r = st_rinex_antenna_text(t->live, t->live_voisine, &d) ? keep_waiting(t, (const uint8_t *)d.s, d.len, mono, true) : -ENOMEM;
    ge_ds_free(&d);
    t->wait_noted = r == 0;
    return r;
}

/* Relecture arrêtée : le tampon n'a pas pu être ouvert, ou écrit (disque plein), ou la réserve du disque est atteinte. */
static bool drain_stuck(const st_rinex_task *t) { return t->sans_place || t->owed || (t->has_current && t->spool < 0); }

static void hold(st_rinex_task *t, const uint8_t *b, size_t n, int64_t mono)
{
    if (!t->wait_since) {
        t->wait_since = mono ? mono : 1;
        ge_ds l = {0};
        st_ds_printf(&l, "[rinex] %s : heure pas encore sûre, trames gardées en attente, rien n'est publié",
                     task_label(t));
        if (!l.oom) log_line("info", l.s);
        ge_ds_free(&l);
    }
    int r = t->attente.fd < 0 ? st_attente_open(&t->attente, t->cfg.dir) : 0;
    if (!r) r = note_waiting(t, mono);
    if (!r) r = keep_waiting(t, b, n, mono, false);
    fctx f = ctx_of("stream", ST_RXP_TAMPON, false, 0);
    if (r && !t->wait_failed) {
        if (r == -EFBIG)
            report_msg(t, f, "heure toujours pas sûre : attente pleine, trames suivantes perdues");
        else
            report_io(t, f, r);
    } else if (!r && !t->sure && !t->wait_told && mono - t->wait_since >= ST_RINEX_HEURE_ALERTE_MS) {
        t->wait_told = true;
        report_msg(t, f,
                   "heure pas sûre (ni serveur de temps, ni éphémérides du récepteur) : trames gardées en attente, "
                   "rien n'est publié");
    }
    if (!r && t->wait_failed && !drain_stuck(t)) {
        /* Place revenue : les trames sont de nouveau gardées. L'alerte de l'heure peut suivre. */
        st_rinex_result ok;
        result_ok(&ok, 0);
        report(t, &ok);
        t->wait_told = false;
    } else {
        t->wait_told |= r != 0;
    }
    t->wait_failed = r != 0;
}

static void use_antenna(st_rinex_task *t, const st_station_rewrite *now, bool voisine);

/* Trame reçue : traitée si l'heure est sûre et que rien n'attend avant elle ; ou changement de station. */
static void take(st_rinex_task *t, const qframe *f)
{
    if (!f->p) {
        t->live = f->st;
        t->live_voisine = f->voisine;
        t->wait_noted = false;
        if (t->attente.fd < 0) use_antenna(t, t->live, t->live_voisine); /* sinon, à son tour dans l'attente */
        return;
    }
    if (!t->sure) check_clock(t, f->p, f->n);
    if (t->sure && t->attente.fd < 0)
        process(t, f->p, f->n, now_ms(t), f->at_ms);
    else
        hold(t, f->p, f->n, f->mono_ms);
}

static char *dup_field(const char *s, bool *ok)
{
    if (!s) return nullptr;
    char *d = st_strdup(s);
    if (!d) *ok = false;
    return d;
}

/* Copie de `s` gardée jusqu'à la fin de la tâche, une seule par déclaration ; nullptr : mémoire. */
static const st_station_rewrite *decl_keep(st_rinex_task *t, const st_station_rewrite *s)
{
    for (const decl_t *d = t->decls; d; d = d->next)
        if (st_rinex_same_station(&d->st, s)) return &d->st;
    decl_t *d = calloc(1, sizeof *d);
    if (!d) return nullptr;
    bool ok = true;
    if (s) {
        d->st.antenna = dup_field(s->antenna, &ok);
        d->st.antenna_serial = dup_field(s->antenna_serial, &ok);
        d->st.receiver = dup_field(s->receiver, &ok);
        d->st.has_antenna_height = s->has_antenna_height;
        d->st.antenna_height_m = s->antenna_height_m;
        d->st.has_ecef = st_station_position_ecef(s, d->st.ecef);
    }
    if (!ok) {
        st_rinex_antenna_free(&d->st);
        free(d);
        return nullptr;
    }
    d->next = t->decls;
    t->decls = d;
    return &d->st;
}

/* Les trames suivantes sont de la station `now` (gardée par la tâche) ; `voisine` : une base prise en secours. */
static void use_antenna(st_rinex_task *t, const st_station_rewrite *now, bool voisine)
{
    const st_station_rewrite *was = t->cfg.station;
    bool open = t->has_current && t->spool >= 0, secours = voisine || t->cfg.voisine;
    bool cut = secours ? voisine != t->cfg.voisine || !st_rinex_same_station(was, now)
                       : st_rinex_antenna_changed(was, now);
    t->cfg.station = now;
    t->cfg.voisine = voisine;
    if (cut) forget_frames(t);
    /* Le numéro du flux change avec la base : déjà coupé ici, il ne coupe pas une seconde fois. */
    if (cut && secours) t->has_id = false;
    if (!open) return;
    if (cut) {
        ge_ds l = {0};
        st_ds_printf(&l, "[rinex] %s : %s", task_label(t),
                     !secours  ? "antenne changée pendant l'attente de l'heure"
                     : voisine ? "base voisine en secours : ses fichiers portent son antenne et sa position"
                               : "fin du secours : antenne et position de la chaîne");
        if (!l.oom) log_line("info", l.s);
        ge_ds_free(&l);
        cut_part(t, was);
    } else {
        st_rinex_settings c = t->cfg;
        c.part = t->part;
        st_rinex_antenna_note(&c, t->current);
    }
}

/* Trames lues de l'attente que le tampon n'a pas encore prises : toutes, ou aucune. */
static void write_owed(st_rinex_task *t)
{
    size_t left = t->cur.valid && t->owed <= t->cur.n + t->prev.n ? t->owed : 0;
    struct stat st;
    t->owed = 0;
    if (!left) return;
    int e = fstat(t->spool, &st) ? errno : 0;
    bool sized = !e;
    for (size_t k = left; !e && k--;) {
        const ge_sv *f = epoch_frame(t, k);
        e = write_all(t->spool, (const uint8_t *)f->p, f->n);
    }
    if (!e) return;
    if (!sized) {
        t->owed = left; /* rien d'écrit */
    } else if (!epoch_back(t, (uint64_t)st.st_size, left)) {
        t->spool_failed = true;
        t->revision++;
    }
    t->wait_told = true;
    report_io(t, ctx_of("stream", ST_RXP_TAMPON, true, t->current), e);
}

/* Une fois par minute au plus, pendant la relecture : place faite si le disque est plein, même quand
 * une publication la suspend ; puis nouvel essai si elle est arrêtée. */
static void drain_check(st_rinex_task *t)
{
    bool stuck = drain_stuck(t);
    if (!(stuck && t->closing) && !minute_passed(t)) return;
    if (stuck || low_space(t)) {
        t->purge_due = true;
        t->purge_s = now_s(t);
        purge_if_due(t);
    }
    if (!stuck) return;
    if (t->spool < 0) {
        reopen_spool(t);
        if (t->spool < 0) return;
        t->owed = t->cur.n;
    }
    write_owed(t);
    if (t->owed) return;
    st_rinex_result ok;
    result_ok(&ok, 0);
    report(t, &ok);
}

/* Position de lecture inscrite. Relecture arrêtée, ou tampon pas encore ouvert : c'est la première trame
 * de l'époque que le tampon n'a pas ; elle sera relue entière après un arrêt, et celle d'avant jamais. */
static void drain_mark(st_rinex_task *t)
{
    uint64_t rd = t->attente.rd;
    if (t->drain_at && drain_stuck(t))
        t->attente.rd = t->spool < 0 && t->prev.n && !epoch_closed(t) ? t->drain_prev : t->drain_at;
    else if (t->drain_at && !t->has_current && t->cur.n > t->cur_skip)
        t->attente.rd = t->drain_at;
    st_attente_mark(&t->attente);
    t->attente.rd = rd;
}

/* Trame lue à la place `at` : début de son époque. */
static void drain_note(st_rinex_task *t, uint64_t at)
{
    if (t->drain_next || (t->cur.n == 1 && (!t->cur_skip || !t->prev.n))) {
        t->drain_prev = t->drain_at;
        t->drain_at = at;
    }
    t->drain_next = epoch_closed(t);
}

/* Antenne lue : les trames d'avant ne seront pas relues. */
static void drain_border(st_rinex_task *t)
{
    t->drain_prev = t->drain_at = t->attente.rd;
    t->cur_skip = t->cur.n;
}

/* Arrêt du programme au milieu de la relecture : l'époque commencée quitte le tampon, elle sera relue
 * entière. Sinon, la reprise publierait son début, et la suite irait dans une autre partie. */
static void drain_stop(st_rinex_task *t)
{
    struct stat st;
    if (!t->sure || t->attente.fd < 0 || !t->drain_at || t->spool < 0 || t->owed || t->spool_failed ||
        t->cur.n <= t->cur_skip || fstat(t->spool, &st) != 0)
        return;
    t->attente.rd = t->drain_at;
    st_attente_mark(&t->attente);
    (void)epoch_back(t, (uint64_t)st.st_size, 0);
}

/* Un tour de relecture (voir drain). */
static void drain_frames(st_rinex_task *t)
{
    drain_check(t);
    int64_t mono = st_mono_ms(), wall = now_ms(t), ms;
    uint8_t b[ST_ATTENTE_TRAME_MAX];
    size_t n;
    bool antenna;
    for (int k = 0; k < 256 && !t->busy && !drain_stuck(t); k++) {
        uint64_t at = t->attente.rd;
        if (!st_attente_next(&t->attente, b, &n, &ms, &antenna)) break;
        st_station_rewrite m;
        bool voisine;
        if (!antenna) {
            process(t, b, n, wall - (mono - ms), wall - (mono - ms));
            drain_note(t, at);
        } else {
            if (st_rinex_antenna_parse((const char *)b, n, &m, &voisine)) {
                /* Même antenne que la chaîne : sa position corrigée depuis vaut aussi pour ces trames. */
                const st_station_rewrite *s =
                    !voisine && st_rinex_same_antenna(&m, t->declared) ? t->declared : decl_keep(t, &m);
                if (s || !t->declared) use_antenna(t, s, voisine);
                st_rinex_antenna_free(&m);
            }
            drain_border(t);
        }
    }
    drain_mark(t);
    if (st_attente_left(&t->attente) || drain_stuck(t)) return;
    if (t->cfg.station != t->live || t->cfg.voisine != t->live_voisine) { /* relu en entier : station du moment */
        if (t->busy) return;             /* rappelé par job_end */
        use_antenna(t, t->live, t->live_voisine);
        drain_border(t);
        if (drain_stuck(t)) return;
    }
    st_attente_close(&t->attente, t->cfg.dir);
    t->wait_since = 0;
    t->wait_noted = false;
    ge_ds l = {0};
    st_ds_printf(&l, "[rinex] %s : heure sûre, trames en attente datées et enregistrées", task_label(t));
    if (!l.oom) log_line("info", l.s);
    ge_ds_free(&l);
    if (t->wait_told && t->spool >= 0) {
        st_rinex_result ok;
        result_ok(&ok, 0);
        report(t, &ok);
    }
    t->wait_told = t->wait_failed = false;
}

/* Trames en attente, l'heure devenue sûre : datées par leur âge, au plus 256 à la fois, jamais
 * pendant une publication (la clôture d'une heure relue ne doit pas être refusée). Disque plein : la
 * relecture s'arrête et reprend à la même trame. */
static void drain(st_rinex_task *t)
{
    if (!t->sure || t->attente.fd < 0) return;
    /* La relecture écrit une seconde fois ce que l'attente garde déjà : place demandée à chaque tour. Refusée : l'attente
     * reste entière, et la relecture reprend à la même trame. */
    t->sans_place = t->cfg.place && !t->cfg.place(t->cfg.place_arg, (uint64_t)256 * 2048);
    if (t->sans_place) return;
    t->draining = true;
    drain_frames(t);
    t->draining = false;
}

#define ARRET_PLACE_S 10
#define ARRET_PLACE_MAX_MS 600000
#define ARRET_ERREUR_MS 60000

static uint64_t place_libre(const st_rinex_task *t)
{
    struct statvfs v;
    return statvfs(t->cfg.dir, &v) == 0 ? (uint64_t)v.f_bavail * (uint64_t)v.f_frsize : 0;
}

/* Arrêt par l'utilisateur : les tampons restés sur le disque sont publiés aussi, période en cours comprise
 * (récepteur muet depuis le démarrage : cette tâche ne l'a pas ouvert), jusqu'au bout de la liste. */
static void arret_passe(void *arg, bool ok)
{
    (void)ok;
    st_rinex_task *t = arg;
    if (!t->suite) { /* passe finie */
        t->cursor = -1;
        /* Le fichier en cours a échoué et son tampon ne se voit plus : disque parti. */
        if (t->passe == 1 && t->rate && !t->vus) t->manque = "unreadable";
        t->vus = 0;
        if (t->manque && t->passe == 1 && !t->abandon) {
            t->retenu = t->manque;
            t->manque = nullptr;
            t->libre = place_libre(t);
            t->libre_ms = st_mono_ms();
            event_add(t->tick, &(struct timeval){ARRET_PLACE_S, 0});
            return;
        }
        t->passe++;
        t->manque = nullptr;
    }
    if (t->abandon || t->passe > (t->a_envoyer ? 2 : 1)) {
        finish_task(t);
        return;
    }
    t->suite = false;
    recover(t, INT64_MAX, arret_passe, t);
}

/* Arrêt retenu par le disque : tout est refait quand il a rendu de la place, et de temps en temps. */
static void arret_refaire(st_rinex_task *t)
{
    if (!t->abandon && (t->refus ? t->cfg.place && !t->cfg.place(t->cfg.place_arg, t->remis)
                                 : place_libre(t) < t->libre + 65536 &&
                                       st_mono_ms() - t->libre_ms < (strcmp(t->retenu, "space") ? ARRET_ERREUR_MS : ARRET_PLACE_MAX_MS)))
        return;
    t->refus = false;
    t->retenu = nullptr;
    event_del(t->tick);
    if (t->abandon) {
        finish_task(t);
        return;
    }
    t->suite = false;
    recover(t, INT64_MAX, arret_passe, t);
}

static void finish_task(st_rinex_task *t)
{
    if (t->arret && !t->passe && !t->abandon) {
        t->suite = false;
        arret_passe(t, true);
        return;
    }
    t->phase = PH_DONE;
    if (t->done) t->done(t->done_arg);
}

/* Fin du flux : publication en cours attendue, puis dernière écriture. */
static void final_step(st_rinex_task *t)
{
    if (t->busy) return; /* rappelé par job_end */
    if (t->abandon) {
        drain_stop(t);
        if (t->spool >= 0) (void)drop_foreign(t, t->current);
        if (t->spool >= 0) close(t->spool);
        t->spool = -1;
        finish_task(t);
        return;
    }
    if (t->has_current && t->spool >= 0 && drop_foreign(t, t->current)) {
        close(t->spool);
        t->spool = -1;
    }
    if (t->has_current && t->spool >= 0) {
        int fd = t->spool;
        t->spool = -1;
        st_rinex_timing tm;
        st_rinex_timing_start(&tm, t->mono, t->mono_arg, ST_RXP_SNAPSHOT);
        int64_t at_ms = now_ms(t);
        ge_ds err = {0};
        int r = st_rinex_finish_spool(fd, !t->spool_failed, &err);
        if (r) {
            closure_refused(t, &tm, ST_RXP_SNAPSHOT, "end_of_stream", t->current, at_ms, r, err.s ? err.s : "",
                            err.len);
            ge_ds_free(&err);
            close(fd);
            finish_task(t);
            return;
        }
        ge_ds_free(&err);
        job *j = job_new(t, JOB_FINAL);
        if (j) {
            t->busy = j;
            jours_dire(t);
            job_closed(t, j, fd, t->current, &tm, at_ms);
            return;
        }
        close(fd);
    }
    finish_task(t);
}

/* Enregistrement arrêté alors que des trames attendent encore l'heure sûre. */
static bool attend_heure(const st_rinex_task *t)
{
    return t->arret && !t->abandon && t->phase == PH_LOOP && !t->sure && t->attente.fd >= 0;
}

static void pump_cb(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    st_rinex_task *t = p;
    if (t->phase != PH_LOOP) return;
    size_t k = 0;
    while (t->qn && k < 256) {
        qframe f = t->q[t->qh];
        t->qh = (t->qh + 1) % t->qcap;
        t->qn--;
        take(t, &f);
        free(f.p);
        k++;
    }
    if (t->qn) {
        event_active(t->pump, EV_TIMEOUT, 0);
        return;
    }
    if (!t->abandon) {
        if (!t->sure && (t->arret || t->attente.fd >= 0)) check_clock(t, nullptr, 0);
        if (attend_heure(t)) { /* arrêt : les trames gardées seront datées, puis publiées */
            event_add(t->pump, &(struct timeval){1, 0});
            return;
        }
        drain(t);
        if (t->sure && t->attente.fd >= 0) {
            bool stuck = drain_stuck(t);
            if (!t->busy && !stuck) event_active(t->pump, EV_TIMEOUT, 0); /* sinon rappelé par job_end */
            if (stuck && t->arret) event_add(t->pump, &(struct timeval){ARRET_PLACE_S, 0});
            /* Disque plein : repris à une trame reçue ou au tour suivant ; à la fin du flux, l'attente reste. */
            if (t->busy || !stuck || !t->closing || t->arret) return;
        }
    }
    if (t->closing) {
        t->phase = PH_FINAL;
        event_del(t->tick);
        final_step(t);
    }
}

static void init_loop(st_rinex_task *t)
{
    uint32_t ms = tick_ms(t);
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000};
    event_add(t->tick, &tv);
    t->status->state = "writing";
    t->phase = PH_LOOP;
    event_active(t->pump, EV_TIMEOUT, 0);
}

/* Propre au C : la reprise du démarrage envoie depuis `debut_ms`. Un dépôt peut la tenir une demi-heure par fichier :
 * la boucle commence sans l'attendre, et les trames reçues vont sur le disque ; la reprise finit comme celle d'un tour
 * ordinaire. */
static void init_envoi(st_rinex_task *t)
{
    t->debut = job_new(t, JOB_RECOVER);
    if (!t->debut) return; /* mémoire : la boucle attend, comme avant */
    t->busy = t->debut;
    init_loop(t);
}

static void init_recovered(void *arg, bool ok)
{
    (void)ok;
    st_rinex_task *t = arg;
    t->pending--;
    if (t->debut)
        job_end(t->debut);
    else
        init_loop(t);
    t->debut = nullptr;
}

st_rinex_task *st_rinex_task_start(const st_rinex_task_opts *o)
{
    st_rinex_task *t = calloc(1, sizeof *t);
    if (!t) return nullptr;
    *t = (st_rinex_task){.base = o->base, .status = o->status, .clock = o->clock ? o->clock : real_clock_ms,
                         .clock_arg = o->clock_arg, .flush_ms = o->flush_ms, .rclone_timeout_ms = o->rclone_timeout_ms,
                         .debut_ms = o->debut_ms ? o->debut_ms : 30000,
                         .done = o->done, .done_arg = o->done_arg, .spool = -1, .prev_valid = true, .cursor = -1,
                         .part = 1, .from = 1, .heure = o->heure, .heure_arg = o->heure_arg, .attente = {.fd = -1},
                         .mono = o->mono, .mono_arg = o->mono_arg, .low_space = o->low_space,
                         .low_space_arg = o->low_space_arg, .effacer = o->effacer, .effacer_arg = o->effacer_arg};
    bool ok = true;
    t->label = dup_field(o->label, &ok);
    t->cfg = *o->cfg;
    t->cfg.dir = dup_field(o->cfg->dir ? o->cfg->dir : "", &ok);
    t->cfg.push = dup_field(o->cfg->push, &ok);
    t->cfg.marker = dup_field(o->cfg->marker ? o->cfg->marker : "", &ok);
    t->cfg.station = nullptr;
    t->cfg.voisine = false;
    t->rclone = dup_field(o->rclone, &ok);
    if (o->cfg->station) {
        const st_station_rewrite *s = o->cfg->station;
        t->st = *s;
        char **f[] = {&t->st.frame,    &t->st.origin,   &t->st.antenna,         &t->st.antenna_serial,
                      &t->st.receiver, &t->st.firmware, &t->st.receiver_serial, &t->st.antenna_group};
        for (size_t k = 0; k < sizeof f / sizeof *f; k++) *f[k] = dup_field(*f[k], &ok);
        t->cfg.station = t->declared = t->live = &t->st;
    }
    ge_feeder_new(&t->feeder);
    st_epoch_frames_new(&t->cur, 1024 * 1024, 4096);
    st_epoch_frames_new(&t->prev, 0, 0);
    st_epoch_frames_new(&t->older, 0, 0);
    t->tick = event_new(t->base, -1, EV_PERSIST, tick_cb, t);
    t->pump = event_new(t->base, -1, 0, pump_cb, t);
    if (!ok || !t->tick || !t->pump) {
        t->phase = PH_DONE;
        st_rinex_task_free(t);
        return nullptr;
    }
    if (t->heure && st_attente_resume(&t->attente, t->cfg.dir)) t->wait_since = st_mono_ms();
    if (o->finition) st_rinex_task_stop(t);
    int64_t np = st_rinex_period_start(ge_epoch_from_unix_utc((double)now_s(t), nullptr), t->cfg.period);
    t->pending++;
    recover(t, np, init_recovered, t);
    return t;
}

/* `f` en fin de file ; faux : mémoire. */
static bool enqueue(st_rinex_task *t, qframe f)
{
    if (t->qn == t->qcap) {
        size_t nc = t->qcap ? 2 * t->qcap : 64;
        qframe *q = malloc(nc * sizeof *q);
        if (!q) return false;
        for (size_t k = 0; k < t->qn; k++) q[k] = t->q[(t->qh + k) % t->qcap];
        free(t->q);
        t->q = q;
        t->qh = 0;
        t->qcap = nc;
    }
    if (!f.mono_ms) {
        f.at_ms = now_ms(t);
        f.mono_ms = st_mono_ms();
    }
    t->q[(t->qh + t->qn) % t->qcap] = f;
    t->qn++;
    if (t->phase == PH_LOOP) event_active(t->pump, EV_TIMEOUT, 0);
    return true;
}

int st_rinex_task_frame(st_rinex_task *t, const uint8_t *p, size_t n) { return st_rinex_task_frame_at(t, p, n, 0, 0); }

int st_rinex_task_frame_at(st_rinex_task *t, const uint8_t *p, size_t n, int64_t at_ms, int64_t mono_ms)
{
    if (attend_heure(t)) { /* ses éphémérides peuvent confirmer l'heure ; rien n'est enregistré */
        check_clock(t, p, n);
        if (t->sure) event_active(t->pump, EV_TIMEOUT, 0);
    }
    if (t->closing || t->phase == PH_DONE) return 0;
    uint8_t *c = malloc(n ? n : 1);
    if (!c) return -2;
    if (n) memcpy(c, p, n);
    if (enqueue(t, (qframe){.p = c, .n = n, .at_ms = at_ms, .mono_ms = mono_ms})) return 0;
    free(c);
    return -2;
}

/* Période finie pendant une pause : son tampon est fermé, et la reprise le publie dès que la place le permet. Elle
 * rend alors la place du tampon ; attendre la trame suivante laisserait le disque plein. */
static void close_paused(st_rinex_task *t)
{
    if (!t->has_current || t->busy || t->attente.fd >= 0 ||
        t->current >= st_rinex_period_start(ge_epoch_from_unix_utc((double)now_s(t), nullptr), t->cfg.period))
        return;
    if (t->spool >= 0 && !drop_foreign(t, t->current)) {
        ge_ds err = {0};
        int r = st_rinex_finish_spool(t->spool, !t->spool_failed, &err);
        if (r) report_err(t, ctx_of("stream", ST_RXP_TAMPON, true, t->current), r, &err);
        ge_ds_free(&err);
    }
    if (t->spool >= 0) close(t->spool);
    t->spool = -1;
    t->spool_failed = false;
    t->has_current = false;
    t->current_epochs = 0;
    t->mixed = t->own = t->dated = t->next = false;
    t->owed = 0;
    t->revision++;
    forget_frames(t);
    (void)st_rinex_task_retry_now(t);
}

void st_rinex_task_paused(st_rinex_task *t, const uint8_t *p, size_t n)
{
    if (t->phase != PH_LOOP || t->closing) return;
    if (!t->sure) check_clock(t, p, n);
    if (!t->sure || !minute_passed(t)) return;
    close_paused(t);
    int64_t s = now_s(t);
    ge_ds day = {0};
    st_rinex_day_of(s, &day);
    bool neuf = !day.oom && day.len < sizeof t->last_purge && strcmp(t->last_purge, day.s) != 0;
    if (neuf) memcpy(t->last_purge, day.s, day.len + 1);
    ge_ds_free(&day);
    if (neuf || (t->kept_days && low_space(t))) {
        t->purge_due = true;
        t->purge_s = s;
    }
    purge_if_due(t);
}

int st_rinex_task_station(st_rinex_task *t, const st_station_rewrite *voisine)
{
    if (t->closing || t->phase == PH_DONE) return 0;
    const st_station_rewrite *s = voisine ? decl_keep(t, voisine) : t->declared;
    if (voisine && !s) return -2;
    return enqueue(t, (qframe){.st = s, .voisine = voisine != nullptr}) ? 0 : -2;
}

void st_rinex_task_lagged(st_rinex_task *t, uint64_t n)
{
    uint64_t s;
    if (ckd_add(&s, t->status->lagged_frames, n)) s = UINT64_MAX;
    t->status->lagged_frames = s;
}

/* ---- Enregistrements (page Vigie), propre au C ---------------------------------------------- */
/* Bouton « Réessayer » : la passe de reprise, qui republie et renvoie les périodes passées restées
 * en tampon (envoi en échec, tampon gardé), part tout de suite au lieu d'attendre le prochain tour
 * (`flush_ms` : 1 min en horaire, 1 h en journalier) ; le tour suivant repart de maintenant. Une
 * reprise déjà en cours finit d'abord (le tour la saute, comme un tour ordinaire). */
bool st_rinex_task_can_retry(const st_rinex_task *t)
{
    return t && (t->retenu || (t->phase == PH_LOOP && !t->closing));
}

bool st_rinex_task_retry_now(st_rinex_task *t)
{
    if (t && t->retenu) {
        t->libre = 0; /* demandé : sans attendre que la place change */
        event_active(t->tick, 0, 0);
        return true;
    }
    if (!t || t->phase != PH_LOOP || t->closing || !t->tick) return false;
    /* Passe complète, sans l'attente posée par les échecs précédents. */
    t->skip_ticks = t->failed_passes = 0;
    t->cursor = -1;
    t->check_ms = 0; /* tampon contrôlé dès l'époque suivante */
    event_active(t->tick, 0, 0);
    return true;
}

void st_rinex_task_close(st_rinex_task *t)
{
    if (t->closing || t->phase == PH_DONE) return;
    t->closing = true;
    if (t->phase == PH_LOOP) event_active(t->pump, EV_TIMEOUT, 0);
}

/* Envoi en cours coupé (rclone tué) : l'arrêt et la relance ne l'attendent pas. */
static void couper_envoi(st_rinex_task *t)
{
    if (!t->push) return;
    deliver_t *d = t->sending;
    st_push_cancel(t->push);
    t->push = nullptr;
    t->sending = nullptr;
    t->pending--;
    if (t->arret)
        deliver_later(d);
    else
        deliver_stopped(d);
}

void st_rinex_task_stop(st_rinex_task *t)
{
    if (!t || t->closing || t->phase == PH_DONE) return;
    t->arret = true;
    st_rinex_task_close(t);
    couper_envoi(t);
}

const char *st_rinex_task_stopping(const st_rinex_task *t)
{
    if (!t->arret || t->phase == PH_DONE || t->passe > 1) return nullptr;
    if (t->retenu) return t->retenu;
    if (t->phase == PH_LOOP && t->sure && t->attente.fd >= 0 && drain_stuck(t)) {
        const char *m = t->sans_place ? nullptr : disque_motif(t->status->last_error);
        return m ? m : "space";
    }
    return attend_heure(t) ? "clock" : "file";
}

bool st_rinex_task_idle(const st_rinex_task *t)
{
    return t->phase == PH_DONE || (!t->pending && !t->qn && !(t->sure && t->attente.fd >= 0 && !drain_stuck(t)));
}

bool st_rinex_task_finished(const st_rinex_task *t) { return t->phase == PH_DONE; }

void st_rinex_task_hurry(st_rinex_task *t)
{
    if (!t || t->phase == PH_DONE) return;
    t->abandon = true;
    st_rinex_task_close(t);
    if (t->phase == PH_LOOP) event_active(t->pump, EV_TIMEOUT, 0); /* ni l'heure sûre */
    couper_envoi(t);
    if (t->retenu) arret_refaire(t); /* ni la place */
}

void st_rinex_task_abandon(st_rinex_task *t)
{
    st_rinex_task_hurry(t);
    st_rinex_task_free(t);
}

void st_rinex_task_free(st_rinex_task *t)
{
    if (!t) return;
    if (t->phase != PH_DONE) {
        if (t->arret) st_rinex_task_hurry(t);
        st_rinex_task_close(t);
        t->done = nullptr;
        while (t->phase != PH_DONE)
            if (event_base_loop(t->base, EVLOOP_ONCE) < 0) break;
    }
    if (t->tick) event_free(t->tick);
    if (t->pump) event_free(t->pump);
    for (size_t k = 0; k < t->qn; k++) free(t->q[(t->qh + k) % t->qcap].p);
    free(t->q);
    if (t->spool >= 0) close(t->spool);
    st_attente_close(&t->attente, nullptr);
    ge_feeder_free(&t->feeder);
    st_epoch_frames_free(&t->cur);
    st_epoch_frames_free(&t->prev);
    st_epoch_frames_free(&t->older);
    free((char *)t->cfg.dir);
    free((char *)t->cfg.push);
    free((char *)t->cfg.marker);
    while (t->decls) {
        decl_t *d = t->decls;
        t->decls = d->next;
        st_rinex_antenna_free(&d->st);
        free(d);
    }
    if (t->declared) {
        char *f[] = {t->st.frame,    t->st.origin,   t->st.antenna,         t->st.antenna_serial,
                     t->st.receiver, t->st.firmware, t->st.receiver_serial, t->st.antenna_group};
        for (size_t k = 0; k < sizeof f / sizeof *f; k++) free(f[k]);
    }
    free(t->rclone);
    free(t->label);
    free(t->unsent);
    free(t);
}
