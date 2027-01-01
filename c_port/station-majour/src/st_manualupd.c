/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/manualupd.rs : `state`, `history_snapshot`, `install` (sauf
 * `extract`, dans st_mu_tar.c), `version_of` sur la boucle libevent, `confirm`. Voir
 * include/station/st_manualupd.h. POSIX.1-2008 (openat, mkdirat, unlinkat, fstatat, fdopendir). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "station/st_manualupd.h"
#include "station/st_provenance.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_correction.h"
#include "station/st_diffusion.h"
#include "station/st_etats.h"
#include "station/st_files.h"
#include "station/st_horloge.h"
#include "station/st_notify.h"
#include "station/st_state.h"
#include "station/st_system.h"
#include "station/st_update.h"
#include "../../station-miseenroute/src/sm_util.h"
#include "../../station/src/st_util.h"

static const char *bin_name(bool master) { return master ? "rtkc-station-master" : "rtkc-station"; }
static const char *edition_name(bool master) { return master ? "Station de RTK Community Master" : "Station de RTK Community"; }

bool st_mu_elf_machine(const uint8_t *b, size_t n, uint16_t *m)
{
    if (n < 20 || memcmp(b, "\x7f" "ELF", 4) != 0) return false;
    *m = b[5] == 2 ? (uint16_t)(b[18] << 8 | b[19]) : (uint16_t)(b[19] << 8 | b[18]);
    return true;
}

/* ---- std::str::Utf8Error ------------------------------------------------------------------- */
bool st_mu_utf8_error(const uint8_t *p, size_t n, ge_ds *err)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t w = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        size_t bad = 0; /* longueur de l'erreur (0 : séquence tronquée) */
        bool trunc = false;
        if (w == 0) {
            bad = 1;
        } else {
            uint8_t lo = 0x80, hi = 0xbf;
            if (c == 0xe0) lo = 0xa0;
            else if (c == 0xed) hi = 0x9f;
            else if (c == 0xf0) lo = 0x90;
            else if (c == 0xf4) hi = 0x8f;
            for (size_t k = 1; k < w; k++) {
                if (i + k >= n) {
                    trunc = true;
                    break;
                }
                uint8_t d = p[i + k];
                bool ok = k == 1 ? d >= lo && d <= hi : d >= 0x80 && d <= 0xbf;
                if (!ok) {
                    bad = k;
                    break;
                }
            }
            if (!trunc && !bad) {
                i += w;
                continue;
            }
        }
        if (trunc) st_ds_printf(err, "incomplete utf-8 byte sequence from index %zu", i);
        else st_ds_printf(err, "invalid utf-8 sequence of %zu bytes from index %zu", bad, i);
        return true;
    }
    return false;
}

/* `version_of` après la sortie : texte, préfixe de l'édition, caractères admis. */
bool st_mu_version_text(const uint8_t *out, size_t n, bool master, ge_ds *ver, ge_ds *err)
{
    ge_ds u = {0};
    if (st_mu_utf8_error(out, n, &u)) {
        ge_ds_cat(err, "réponse --version non UTF-8: ");
        ge_ds_catn(err, u.s, u.len);
        ge_ds_free(&u);
        return false;
    }
    size_t a, b;
    gc_str_trim((const char *)out, n, &a, &b);
    const char *t = (const char *)out + a;
    size_t tn = b - a;
    ge_ds pre = {0};
    st_ds_printf(&pre, "%s ", edition_name(master));
    bool ok = tn >= pre.len && memcmp(t, pre.s, pre.len) == 0;
    size_t prefix = pre.len;
    /* Le programme unique répond sous son nom actuel. Les paquets des
     * deux anciennes éditions gardent leur préfixe propre. */
    static const char name[] = "RTKC Station ";
    if (!master && tn >= sizeof name - 1 && !memcmp(t, name, sizeof name - 1)) {
        prefix = sizeof name - 1;
        ok = true;
    }
    const char *v = ok ? t + prefix : t;
    size_t vn = ok ? tn - prefix : 0;
    ge_ds_free(&pre);
    if (!ok || vn == 0 || memchr(v, ' ', vn)) {
        ge_ds_cat(err, "autre édition ou binaire inconnu : « ");
        ge_ds_catn(err, t, tn);
        ge_ds_cat(err, " »");
        return false;
    }
    for (size_t i = 0; i < vn; i++) {
        unsigned char c = (unsigned char)v[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' ||
              c == '+')) {
            ge_ds_cat(err, "version illisible : « ");
            ge_ds_catn(err, v, vn);
            ge_ds_cat(err, " »");
            return false;
        }
    }
    ge_ds_catn(ver, v, vn);
    return true;
}

/* ---- state ----------------------------------------------------------------------------------- */
typedef struct {
    int64_t s;
    long ns;
    char *name;
} hent;

static int hcmp(const void *x, const void *y)
{
    const hent *a = x, *b = y;
    /* ordre décroissant de (date, nom) */
    if (a->s != b->s) return a->s < b->s ? 1 : -1;
    if (a->ns != b->ns) return a->ns < b->ns ? 1 : -1;
    int c = strcmp(a->name, b->name);
    return c < 0 ? 1 : c > 0 ? -1 : 0;
}

/* `history_snapshot(path, limit)` : noms (au plus 8), partiel, erreur. */
static void history(const char *path, size_t limit, sj *names, bool *partial, const char **error)
{
    *partial = false;
    *error = nullptr;
    int fd = st_ad_open(path);
    hent sel[9];
    size_t ns = 0;
    int e = 0;
    if (fd < 0) {
        e = -fd;
        goto fin;
    }
    int d2 = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = d2 >= 0 ? fdopendir(d2) : nullptr;
    if (!dir) {
        e = errno;
        if (d2 >= 0) close(d2);
        close(fd);
        goto fin;
    }
    size_t index = 0;
    for (;;) {
        errno = 0;
        struct dirent *de = readdir(dir);
        if (!de) {
            e = errno;
            break;
        }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (index++ >= limit) {
            *partial = true;
            break;
        }
        struct stat st;
        if (fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            e = errno;
            break;
        }
        if (!S_ISREG(st.st_mode)) continue;
        size_t nl = strlen(de->d_name);
        if (!ge_utf8_valid(de->d_name, nl)) continue;
        if (nl < 5 || strcmp(de->d_name + nl - 5, ".json") != 0) continue;
        char *nm = st_strdup(de->d_name);
        if (!nm) {
            e = ENOMEM;
            break;
        }
        sel[ns++] = (hent){(int64_t)st.st_mtim.tv_sec, st.st_mtim.tv_nsec, nm};
        qsort(sel, ns, sizeof *sel, hcmp);
        if (ns > 8) free(sel[--ns].name);
    }
    closedir(dir);
    close(fd);
fin:
    if (e) {
        for (size_t i = 0; i < ns; i++) free(sel[i].name);
        ns = 0;
        if (e == ENOENT) {
            *partial = false;
        } else {
            *partial = true;
            *error = "historique illisible";
        }
    }
    for (size_t i = 0; i < ns; i++) {
        (void)sj_push(names, sj_str(sel[i].name));
        free(sel[i].name);
    }
}

static char *join(const char *a, const char *b)
{
    ge_ds d = {0};
    size_t n = strlen(a);
    ge_ds_cat(&d, a);
    if (n && a[n - 1] != '/') ge_ds_ch(&d, '/');
    ge_ds_cat(&d, b);
    return st_ds_take(&d);
}

static sj *link_json(const char *bin, const char *name)
{
    char *p = join(bin, name);
    char buf[4097];
    ssize_t k = p ? readlink(p, buf, sizeof buf - 1) : -1;
    free(p);
    if (k < 0) return sj_null();
    ge_ds d = {0};
    size_t cap = 3 * (size_t)k + 1, len = 0;
    char *o = malloc(cap);
    if (o && gc_utf8_lossy((const uint8_t *)buf, (size_t)k, o, cap, &len) == 0) ge_ds_catn(&d, o, len);
    free(o);
    sj *v = sj_strn(d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    return v;
}

static sj *marker_json(const char *bin, const char *name)
{
    char *p = join(bin, name);
    sj *v = p ? st_upd_read_json(p) : nullptr;
    free(p);
    return v ? v : sj_null();
}

sj *st_mu_state(const char *base_dir, bool master)
{
    char *bin = join(base_dir, "bin");
    char *hp = bin ? join(bin, "history") : nullptr;
    sj *o = sj_obj(), *names = sj_arr();
    if (!bin || !hp || !o || !names) {
        free(bin);
        free(hp);
        sj_free(o);
        sj_free(names);
        return nullptr;
    }
    bool partial;
    const char *herr;
    history(hp, 4096, names, &partial, &herr);
    char arch[32];
    const char *ed = st_upd_identity(master, arch);
    bool ok = sj_set(o, "edition", sj_str(ed)) && sj_set(o, "arch", sj_str(arch)) &&
              sj_set(o, "version", sj_str(ST_UPD_VERSION)) && sj_set(o, "current", link_json(bin, "current")) &&
              sj_set(o, "previous", link_json(bin, "previous")) && sj_set(o, "pending", marker_json(bin, "pending.json")) &&
              sj_set(o, "rollback", marker_json(bin, "rollback.json")) && sj_set(o, "history", names) &&
              sj_set(o, "history_partial", sj_bool(partial)) &&
              sj_set(o, "history_error", herr ? sj_str(herr) : sj_null()) &&
              sj_set(o, "history_order", sj_str("file_modified_desc"));
    if (!sj_get(o, "history")) sj_free(names);
    free(bin);
    free(hp);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ---- install --------------------------------------------------------------------------------- */
struct st_mu_job {
    struct event_base *base;
    char *base_dir;
    bool master;
    ge_ds bin;
    char sha[65], got[65];
    char *version;
    int vdir; /* bin/ (ancre de l'essai) */
    int trial_fd;
    char trial[64];
    st_mu_cb cb;
    void *arg;
    /* essai --version */
    pid_t pid;
    int out;
    struct event *rd, *timer, *reap;
    uint8_t buf[1025];
    size_t nbuf;
    bool reaping;
};
typedef struct st_mu_job inst_t;

static void inst_free(inst_t *t)
{
    if (t->rd) event_free(t->rd);
    if (t->timer) event_free(t->timer);
    if (t->reap) event_free(t->reap);
    if (t->out >= 0) close(t->out);
    if (t->trial_fd >= 0) close(t->trial_fd);
    if (t->vdir >= 0) close(t->vdir);
    ge_ds_free(&t->bin);
    free(t->base_dir);
    free(t->version);
    free(t);
}

static void io_err(ge_ds *e, int no) { sm_io_text(e, no); }

/* Fin : nettoyage de l'essai, contrôle de la version, bascule, rappel. */
static void finish(inst_t *t, const char *ver, size_t vn, const char *verr)
{
    (void)unlinkat(t->trial_fd, bin_name(t->master), 0);
    (void)unlinkat(t->vdir, t->trial, AT_REMOVEDIR);
    ge_ds e = {0};
    sj *res = nullptr;
    if (verr) {
        ge_ds_cat(&e, verr);
    } else if (vn != strlen(t->version) || memcmp(ver, t->version, vn) != 0) {
        ge_ds_cat(&e, "version du programme différente du manifeste signé");
    } else {
        ge_ds dir = {0};
        ge_ds_catn(&dir, ver, vn);
        ge_ds_ch(&dir, '-');
        ge_ds_catn(&dir, t->sha, 8);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ge_ds at = {0};
        {
            time_t s = ts.tv_sec;
            struct tm tm;
            gmtime_r(&s, &tm);
            st_ds_printf(&at, "%04d-%02d-%02dT%02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                         tm.tm_hour, tm.tm_min, tm.tm_sec);
            long ns = ts.tv_nsec;
            if (ns % 1000000000L == 0) {
            } else if (ns % 1000000L == 0) {
                st_ds_printf(&at, ".%03ld", ns / 1000000L);
            } else if (ns % 1000L == 0) {
                st_ds_printf(&at, ".%06ld", ns / 1000L);
            } else {
                st_ds_printf(&at, ".%09ld", ns);
            }
            ge_ds_cat(&at, "+00:00");
        }
        sj *p = sj_obj();
        bool ok = p && sj_set(p, "update_id", sj_u64(0)) && sj_set(p, "origin", sj_str("manual")) &&
                  sj_set(p, "version", sj_strn(ver, vn)) && sj_set(p, "sha256", sj_str(t->sha)) &&
                  sj_set(p, "attempts", sj_u64(0)) && sj_set(p, "confirm_within_s", sj_u64(300)) &&
                  sj_set(p, "applied_at_utc", sj_str(at.s ? at.s : ""));
        ge_ds_free(&at);
        if (!ok) {
            ge_ds_cat(&e, "mémoire épuisée");
        } else if (st_upd_apply(t->base_dir, dir.s, dir.len, (const uint8_t *)t->bin.s, t->bin.len, p, nullptr,
                                nullptr, &e)) {
            res = sj_obj();
            if (!res || !sj_set(res, "version", sj_strn(ver, vn)) || !sj_set(res, "dir", sj_strn(dir.s, dir.len)) ||
                !sj_set(res, "sha256", sj_str(t->sha)) || !sj_set(res, "uploaded_sha256", sj_str(t->got))) {
                sj_free(res);
                res = nullptr;
                ge_ds_cat(&e, "mémoire épuisée");
            }
        }
        sj_free(p);
        ge_ds_free(&dir);
    }
    st_mu_cb cb = t->cb;
    void *arg = t->arg;
    inst_free(t);
    cb(arg, res, res ? nullptr : (e.s ? e.s : ""));
    ge_ds_free(&e);
}

/* Fin du processus d'essai : sortie lue, état de sortie connu. */
static void trial_exited(inst_t *t, int status)
{
    if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
        finish(t, nullptr, 0, "le nouveau binaire a échoué à --version");
        return;
    }
    ge_ds v = {0}, e = {0};
    if (st_mu_version_text(t->buf, t->nbuf, t->master, &v, &e)) finish(t, v.s, v.len, nullptr);
    else finish(t, nullptr, 0, e.s ? e.s : "");
    ge_ds_free(&v);
    ge_ds_free(&e);
}

static void on_reap(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    inst_t *t = arg;
    int st;
    pid_t w = waitpid(t->pid, &st, WNOHANG);
    if (w == 0) {
        struct timeval tv = {0, 20000};
        (void)evtimer_add(t->reap, &tv);
        return;
    }
    event_del(t->timer);
    trial_exited(t, w == t->pid ? st : -1);
}

static void kill_child(inst_t *t)
{
    kill(t->pid, SIGKILL);
    (void)waitpid(t->pid, nullptr, 0);
}

static void on_out(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    inst_t *t = arg;
    ssize_t n = read(fd, t->buf + t->nbuf, sizeof t->buf - t->nbuf);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
    if (n > 0) {
        t->nbuf += (size_t)n;
        if (t->nbuf < sizeof t->buf) return;
        /* 1 025 octets : réponse trop longue, le processus est tué */
        event_del(t->rd);
        event_del(t->timer);
        kill_child(t);
        finish(t, nullptr, 0, "réponse --version trop longue");
        return;
    }
    /* fin de la sortie : attente de la fin du processus (toujours sous le délai) */
    event_del(t->rd);
    close(t->out);
    t->out = -1;
    on_reap(-1, 0, t);
}

static void on_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    inst_t *t = arg;
    if (t->rd) event_del(t->rd);
    if (t->reap) event_del(t->reap);
    kill_child(t);
    finish(t, nullptr, 0, "le nouveau binaire ne répond pas à --version: deadline has elapsed");
}

/* `version_of(trial)` : lancement (environnement vide, entrée /dev/null, erreurs jetées). */
static bool trial_start(inst_t *t)
{
    char path[128];
    snprintf(path, sizeof path, "/proc/self/fd/%d/%s/%s", t->vdir, t->trial, bin_name(t->master));
    int po[2] = {-1, -1}, px[2] = {-1, -1};
    int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (nul < 0 || pipe2(po, O_CLOEXEC) || pipe2(px, O_CLOEXEC)) {
        int e = errno;
        if (nul >= 0) close(nul);
        for (int k = 0; k < 2; k++) {
            if (po[k] >= 0) close(po[k]);
            if (px[k] >= 0) close(px[k]);
        }
        ge_ds m = {0};
        ge_ds_cat(&m, "le nouveau binaire ne démarre pas sur cette machine: ");
        io_err(&m, e);
        finish(t, nullptr, 0, m.s);
        ge_ds_free(&m);
        return false;
    }
    char *argv[] = {path, (char *)"--version", nullptr};
    char *envp[] = {nullptr};
    pid_t pid = fork();
    if (pid == 0) {
        dup2(nul, 0);
        dup2(po[1], 1);
        dup2(nul, 2);
        execve(path, argv, envp);
        int e = errno;
        ssize_t w = write(px[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }
    int fe = errno;
    close(nul);
    close(po[1]);
    close(px[1]);
    if (pid < 0) {
        close(po[0]);
        close(px[0]);
        ge_ds m = {0};
        ge_ds_cat(&m, "le nouveau binaire ne démarre pas sur cette machine: ");
        io_err(&m, fe);
        finish(t, nullptr, 0, m.s);
        ge_ds_free(&m);
        return false;
    }
    int e = 0;
    ssize_t n;
    do n = read(px[0], &e, sizeof e);
    while (n < 0 && errno == EINTR);
    close(px[0]);
    if (n == (ssize_t)sizeof e) {
        (void)waitpid(pid, nullptr, 0);
        close(po[0]);
        ge_ds m = {0};
        ge_ds_cat(&m, "le nouveau binaire ne démarre pas sur cette machine: ");
        io_err(&m, e ? e : ENOENT);
        finish(t, nullptr, 0, m.s);
        ge_ds_free(&m);
        return false;
    }
    t->pid = pid;
    t->out = po[0];
    (void)fcntl(t->out, F_SETFL, O_NONBLOCK);
    t->rd = event_new(t->base, t->out, EV_READ | EV_PERSIST, on_out, t);
    t->timer = evtimer_new(t->base, on_timeout, t);
    t->reap = evtimer_new(t->base, on_reap, t);
    struct timeval tv = {15, 0};
    if (!t->rd || !t->timer || !t->reap || event_add(t->rd, nullptr) || evtimer_add(t->timer, &tv)) {
        kill_child(t);
        finish(t, nullptr, 0, "mémoire épuisée");
        return false;
    }
    return true;
}

void st_mu_abandon(st_mu_job *t)
{
    if (!t) return;
    if (t->rd) event_del(t->rd);
    if (t->timer) event_del(t->timer);
    if (t->reap) event_del(t->reap);
    kill_child(t);
    inst_free(t);
}

static bool alnum(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static bool hexdig(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

/* SHA-256 de l'exécutable en cours : machine ELF (lecture de son début seulement). */
static bool ours_machine(uint16_t *m)
{
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    uint8_t h[20];
    size_t got = 0;
    while (got < sizeof h) {
        ssize_t k = read(fd, h + got, sizeof h - got);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        got += (size_t)k;
    }
    close(fd);
    return st_mu_elf_machine(h, got, m);
}

/* Les essais interrompus ne contiennent que le binaire temporaire.
 * Un répertoire verrouillé appartient à une autre installation en cours. */
static void stale_trials(int bin)
{
    int fd = openat(bin, ".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *name = entry->d_name;
        if (strncmp(name, ".essai-", 7)) continue;
        int trial = openat(bin, name, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (trial < 0) continue;
        if (!flock(trial, LOCK_EX | LOCK_NB)) {
            (void)unlinkat(trial, "rtkc-station", 0);
            (void)unlinkat(trial, "rtkc-station-master", 0);
            (void)unlinkat(bin, name, AT_REMOVEDIR);
        }
        close(trial);
    }
    closedir(dir);
}

st_mu_job *st_mu_install(struct event_base *base, const char *base_dir, bool master, const uint8_t *up, size_t n,
                         const char *sha, size_t shan, const char *key, const sj *release, st_mu_cb cb, void *arg)
{
    ge_ds e = {0};
    const char *motif = st_upd_suspension();
    if (motif) {
        cb(arg, nullptr, motif);
        return nullptr;
    }
    inst_t *t = calloc(1, sizeof *t);
    if (!t) {
        cb(arg, nullptr, "mémoire épuisée");
        return nullptr;
    }
    t->base = base;
    t->master = master;
    t->cb = cb;
    t->arg = arg;
    t->trial_fd = t->vdir = t->out = -1;
    t->base_dir = st_strdup(base_dir);
    if (!t->base_dir) {
        ge_ds_cat(&e, "mémoire épuisée");
        goto fail;
    }
    if (!key || !key[0]) {
        ge_ds_cat(&e, "clé de publication non configurée");
        goto fail;
    }
    {
        const sj *manifest = release ? sj_get(release, "manifest") : nullptr;
        sj *null = sj_null();
        const char *sig = "";
        size_t sn = 0;
        const sj *sv = release ? sj_get(release, "signature") : nullptr;
        if (!sv || !sj_as_str(sv, &sig, &sn)) {
            sig = "";
            sn = 0;
        }
        bool good = st_update_verify(key, strlen(key), manifest ? manifest : null, sig, sn);
        sj_free(null);
        if (!good) {
            ge_ds_cat(&e, "signature du manifeste invalide");
            goto fail;
        }
        char arch[32];
        const char *ed = st_upd_identity(master, arch);
        const char *s;
        size_t sl;
        const sj *f = sj_get(manifest, "edition");
        /* Programme unique : une ancienne Master accepte aussi le manifeste « station » ; le
         * membre de l'archive, le nom de l'essai et le --version attendu suivent alors
         * l'édition du manifeste (st_prov_update_edition). */
        if (f && sj_as_str(f, &s, &sl)) {
            const char *use = st_prov_update_edition(master, s, sl);
            if (use && strcmp(use, ed) != 0) {
                ed = use;
                master = t->master = false;
            }
        }
        bool same = f && sj_as_str(f, &s, &sl) && sl == strlen(ed) && !memcmp(s, ed, sl);
        f = sj_get(manifest, "arch");
        same = same && f && sj_as_str(f, &s, &sl) && sl == strlen(arch) && !memcmp(s, arch, sl);
        if (!same) {
            ge_ds_cat(&e, "édition ou architecture du manifeste étrangère");
            goto fail;
        }
        f = sj_get(manifest, "version");
        bool vok = f && sj_as_str(f, &s, &sl) && sl > 0 && sl <= 128;
        for (size_t i = 0; vok && i < sl; i++) {
            unsigned char c = (unsigned char)s[i];
            vok = alnum(c) || c == '.' || c == '-' || c == '+';
        }
        if (!vok) {
            ge_ds_cat(&e, "version du manifeste invalide");
            goto fail;
        }
        t->version = st_strndup(s, sl);
        if (!t->version) {
            ge_ds_cat(&e, "mémoire épuisée");
            goto fail;
        }
        st_upd_sha256_hex(up, n, t->got);
        if (sha) {
            size_t a, b;
            gc_str_trim(sha, shan, &a, &b);
            if (b > a) {
                bool hex = b - a == 64;
                char want[65];
                for (size_t i = 0; hex && i < 64; i++) {
                    unsigned char c = (unsigned char)sha[a + i];
                    hex = hexdig(c);
                    want[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
                }
                /* `to_ascii_lowercase` puis 64 octets tous hexadécimaux */
                if (!hex) {
                    ge_ds_cat(&e, "SHA-256 attendu : 64 chiffres hexadécimaux");
                    goto fail;
                }
                want[64] = 0;
                if (memcmp(want, t->got, 64) != 0) {
                    ge_ds_cat(&e, "SHA-256 différent de celui donné : fichier abîmé ou autre fichier");
                    goto fail;
                }
            }
        }
        if (!st_mu_extract(up, n, master, ST_MU_MAX_BYTES, ST_MU_MAX_ARCHIVE, &t->bin, &e)) goto fail;
        if (!st_upd_check_binary((const uint8_t *)t->bin.s, t->bin.len, manifest, &e)) goto fail;
        uint16_t mine, theirs;
        bool has_ours = ours_machine(&mine);
        if (!st_mu_elf_machine((const uint8_t *)t->bin.s, t->bin.len, &theirs)) {
            ge_ds_cat(&e, "pas un exécutable ELF");
            goto fail;
        }
        if (has_ours && theirs != mine) {
            st_ds_printf(&e, "binaire d'une autre architecture que cette machine (ELF %u ≠ %u)", theirs, mine);
            goto fail;
        }
    }
    st_upd_sha256_hex(t->bin.s, t->bin.len, t->sha);
    t->vdir = st_upd_versions(base_dir);
    if (t->vdir < 0) {
        io_err(&e, -t->vdir);
        t->vdir = -1;
        goto fail;
    }
    {
        char id[37];
        st_upd_uuid4(id);
        stale_trials(t->vdir);
        snprintf(t->trial, sizeof t->trial, ".essai-%s", id);
        if (mkdirat(t->vdir, t->trial, 0777) != 0) {
            io_err(&e, errno);
            goto fail;
        }
        t->trial_fd = openat(t->vdir, t->trial, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
        if (t->trial_fd < 0 || flock(t->trial_fd, LOCK_EX | LOCK_NB)) {
            io_err(&e, errno);
            goto fail;
        }
        int fd = openat(t->trial_fd, bin_name(master), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0700);
        int werr = fd < 0 ? errno : sm_write_all(fd, t->bin.s, t->bin.len);
        if (!werr && fsync(fd) != 0) werr = errno;
        if (fd >= 0) close(fd);
        if (werr) {
            ge_ds m = {0};
            io_err(&m, werr);
            finish(t, nullptr, 0, m.s ? m.s : "");
            ge_ds_free(&m);
            ge_ds_free(&e);
            return nullptr;
        }
    }
    ge_ds_free(&e);
    return trial_start(t) ? t : nullptr;
fail:
    inst_free(t);
    cb(arg, nullptr, e.s ? e.s : "");
    ge_ds_free(&e);
    return nullptr;
}

typedef struct {
    bool done, ok;
    sj *out;
    ge_ds *err;
} wait_t;

static void wait_cb(void *arg, sj *installed, const char *err)
{
    wait_t *w = arg;
    w->done = true;
    w->ok = installed != nullptr;
    w->out = installed;
    if (!installed) ge_ds_cat(w->err, err ? err : "");
}

bool st_mu_install_wait(const char *base_dir, bool master, const uint8_t *up, size_t n, const char *sha, size_t shan,
                        const char *key, const sj *release, sj **out, ge_ds *err)
{
    struct event_base *base = event_base_new();
    if (!base) {
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    wait_t w = {.err = err};
    (void)st_mu_install(base, base_dir, master, up, n, sha, shan, key, release, wait_cb, &w);
    while (!w.done) event_base_loop(base, EVLOOP_ONCE);
    event_base_free(base);
    *out = w.out;
    return w.ok;
}

/* ---- confirm --------------------------------------------------------------------------------- */
struct st_mu_confirm {
    struct event_base *base;
    st_shared *shared;
    char *base_dir;
    sj *pending;
    st_diffusion *avant;
    char *ver;
    struct event *timer;
    struct timespec started;
    st_mu_exit_fn exit_fn;
    void *ctx;
};

static void confirm_arm(st_mu_confirm *c)
{
    struct timeval tv = {10, 0};
    event_base_update_cache_time(c->base);
    (void)evtimer_add(c->timer, &tv);
}

static void confirm_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_mu_confirm *c = arg;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t el = (int64_t)(now.tv_sec - c->started.tv_sec) - (now.tv_nsec < c->started.tv_nsec ? 1 : 0);
    bool receiving = false, all_off = true, connected = false;
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(c->shared, &np);
    for (size_t i = 0; i < np; i++) {
        const st_pipeline_status *p = &ps[i];
        for (size_t j = 0; j < p->n_inputs; j++)
            if (p->inputs[j].state && !strcmp(p->inputs[j].state, "receiving")) receiving = true;
        bool coupee = p->n_inputs > 0; /* propre au C : chaîne coupée dans les réglages */
        for (size_t j = 0; j < p->n_inputs; j++) coupee = coupee && p->inputs[j].state && !strcmp(p->inputs[j].state, "disabled");
        if (!st_unplugged(p) && !coupee) all_off = false;
        for (size_t j = 0; j < p->n_outputs; j++) {
            const char *s = p->outputs[j].state ? p->outputs[j].state : "";
            if (!strcmp(s, "connected") || !strcmp(s, "listening") || !strcmp(s, "writing")) connected = true;
        }
    }
    bool comme_avant = st_diffusion_comme_avant(c->avant, ps, np, st_mono_ms());
    if (comme_avant && ((el >= 60 && (receiving || all_off)) ||
                        (el >= 240 && (connected || st_diffusion_deja_muette(c->avant))))) {
        ge_ds e = {0};
        if (!st_upd_archive(c->base_dir, "pending", c->pending, &e)) {
            st_log("error", "station_core::manualupd", "mise à jour manuelle %s : archivage refusé : %s", c->ver,
                   e.s ? e.s : "");
            ge_ds m = {0};
            st_ds_printf(&m, "mise à jour %s : confirmation non enregistrée ; vérifier le stockage", c->ver);
            st_notify_publish("update", "update", "warning", m.s ? m.s : "");
            ge_ds_free(&m);
        } else {
            st_log("info", "station_core::manualupd", "mise à jour manuelle %s confirmée", c->ver);
            ge_ds m = {0};
            st_ds_printf(&m, "mise à jour %s installée et confirmée", c->ver);
            st_notify_publish("update", "update", "info", m.s ? m.s : "");
            ge_ds_free(&m);
        }
        ge_ds_free(&e);
        return;
    }
    if (el > 300) {
        st_log("error", "station_core::manualupd", "mise à jour manuelle %s : %s après 5 min ; arrêt pour retour arrière",
               c->ver, comme_avant ? "rien ne marche" : "la base ne diffuse plus comme avant");
        if (c->exit_fn) c->exit_fn(c->ctx, ST_UPD_EXIT_RESTART, "mise à jour installée");
        return;
    }
    confirm_arm(c);
}

st_mu_confirm *st_mu_confirm_start(struct event_base *base, st_shared *shared, const char *base_dir,
                                   const char *config_dir, sj *pending, st_mu_exit_fn exit_fn, void *ctx)
{
    st_mu_confirm *c = calloc(1, sizeof *c);
    if (!c) {
        sj_free(pending);
        return nullptr;
    }
    c->base = base;
    c->shared = shared;
    c->pending = pending;
    c->exit_fn = exit_fn;
    c->ctx = ctx;
    c->base_dir = st_strdup(base_dir);
    const sj *v = sj_get(pending, "version");
    const char *s;
    size_t sl;
    c->ver = v && sj_as_str(v, &s, &sl) ? st_strndup(s, sl) : st_strdup("?");
    c->timer = evtimer_new(base, confirm_tick, c);
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(shared, &np);
    int64_t applied = st_now_ms();
    int32_t decalage;
    if (sj_as_str(sj_get(pending, "applied_at_utc"), &s, &sl)) (void)st_parse_rfc3339(s, sl, &applied, &decalage);
    c->avant = st_diffusion_new(base_dir, config_dir, ps, np, applied);
    if (!c->base_dir || !c->ver || !c->timer || !c->avant) {
        st_mu_confirm_free(c);
        return nullptr;
    }
    st_log("info", "station_core::manualupd", "mise à jour manuelle %s : confirmation après une minute de marche saine",
           c->ver);
    clock_gettime(CLOCK_MONOTONIC, &c->started);
    confirm_arm(c);
    return c;
}

void st_mu_confirm_free(st_mu_confirm *c)
{
    if (!c) return;
    if (c->timer) event_free(c->timer);
    st_diffusion_free(c->avant);
    sj_free(c->pending);
    free(c->base_dir);
    free(c->ver);
    free(c);
}
