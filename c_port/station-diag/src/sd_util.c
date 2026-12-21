/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outils internes du point 6 (voir sd_util.h). */
#define _POSIX_C_SOURCE 200809L
#include "sd_util.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "station/st_storage_lease.h"
#include "../../station/src/st_util.h"

void sd_civil(int64_t z, int64_t *y, unsigned *m, unsigned *dd)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *dd = (unsigned)(doy - (153 * mp + 2) / 5 + 1);
    *m = (unsigned)(mp < 10 ? mp + 3 : mp - 9);
    *y = yy + (*m <= 2);
}

int64_t sd_days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void year(ge_ds *d, int64_t y)
{
    if (y >= 0 && y <= 9999)
        st_ds_printf(d, "%04lld", (long long)y);
    else
        st_ds_printf(d, "%+05lld", (long long)y);
}

bool sd_date(ge_ds *d, int64_t ms, sd_datefmt f)
{
    int64_t secs = ms / 1000, milli = ms % 1000;
    if (milli < 0) {
        secs--;
        milli += 1000;
    }
    int64_t days = secs / 86400, rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    int64_t y;
    unsigned m, dd;
    sd_civil(days, &y, &m, &dd);
    /* chrono 0.4.45 : NaiveDate de -262143-01-01 à +262142-12-31. */
    if (y < -262143 || y > 262142) return false;
    unsigned hh = (unsigned)(rem / 3600), mi = (unsigned)(rem / 60 % 60), ss = (unsigned)(rem % 60);
    switch (f) {
    case SD_RFC3339_SECS:
    case SD_RFC3339_MILLIS:
        year(d, y);
        st_ds_printf(d, "-%02u-%02uT%02u:%02u:%02u", m, dd, hh, mi, ss);
        if (f == SD_RFC3339_MILLIS) st_ds_printf(d, ".%03u", (unsigned)milli);
        ge_ds_ch(d, 'Z');
        break;
    case SD_UTC_MINUTE:
        year(d, y);
        st_ds_printf(d, "-%02u-%02u %02u:%02u UTC", m, dd, hh, mi);
        break;
    case SD_COMPACT:
        year(d, y);
        st_ds_printf(d, "%02u%02uT%02u%02u%02uZ", m, dd, hh, mi, ss);
        break;
    case SD_DAY_MINUTE:
        year(d, y);
        st_ds_printf(d, "%02u%02u-%02u%02u", m, dd, hh, mi);
        break;
    }
    return true;
}

char *sd_read_utf8(const char *path, size_t limit, size_t *n)
{
    size_t len = 0;
    char *s = st_read_small(path, limit, &len);
    if (!s) return nullptr;
    if (!ge_utf8_valid(s, len)) {
        free(s);
        return nullptr;
    }
    if (n) *n = len;
    return s;
}

void sd_lossy(ge_ds *d, const void *pv, size_t n)
{
    const uint8_t *p = pv;
    size_t i = 0;
    ge_ds_catn(d, "", 0);
    while (i < n) {
        /* Plus longue séquence UTF-8 valide (règle de `from_utf8_lossy` : un préfixe valide
         * maximal d'une séquence mal formée est remplacé par une seule U+FFFD). */
        uint8_t b = p[i];
        size_t need = b < 0x80 ? 1 : (b >= 0xC2 && b <= 0xDF) ? 2 : (b >= 0xE0 && b <= 0xEF) ? 3
                                                                : (b >= 0xF0 && b <= 0xF4) ? 4 : 0;
        if (need == 1) {
            ge_ds_ch(d, (char)b);
            i++;
            continue;
        }
        if (need == 0) {
            ge_ds_cat(d, "\xef\xbf\xbd");
            i++;
            continue;
        }
        size_t k = 1;
        for (; k < need && i + k < n; k++) {
            uint8_t c = p[i + k];
            uint8_t lo = 0x80, hi = 0xBF;
            if (k == 1) {
                if (b == 0xE0) lo = 0xA0;
                if (b == 0xED) hi = 0x9F;
                if (b == 0xF0) lo = 0x90;
                if (b == 0xF4) hi = 0x8F;
            }
            if (c < lo || c > hi) break;
        }
        if (k == need) {
            ge_ds_catn(d, (const char *)p + i, need);
            i += need;
        } else {
            ge_ds_cat(d, "\xef\xbf\xbd");
            i += k;
        }
    }
}

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

int sd_create_dir_all(const char *p)
{
    if (!p[0]) return 0;
    if (mkdir(p, 0777) == 0) return 0;
    int e = errno;
    if (e != ENOENT) return is_dir(p) ? 0 : e;
    /* `Path::parent` : sans les « / » de fin, jusqu'au dernier « / » */
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') n--;
    size_t k = n;
    while (k > 0 && p[k - 1] != '/') k--;
    if (k > 0) {
        while (k > 1 && p[k - 1] == '/') k--;
        char *par = st_strndup(p, k);
        if (!par) return ENOMEM;
        int r = strcmp(par, "/") == 0 ? 0 : sd_create_dir_all(par);
        free(par);
        if (r) return r;
    }
    if (mkdir(p, 0777) == 0) return 0;
    e = errno;
    return is_dir(p) ? 0 : e;
}

void sd_join(ge_ds *d, const char *a, const char *b)
{
    if (b[0] == '/') {
        ge_ds_cat(d, b);
        return;
    }
    ge_ds_cat(d, a);
    if (a[0] && a[strlen(a) - 1] != '/') ge_ds_ch(d, '/');
    ge_ds_cat(d, b);
}

void sd_cmd_free(sd_cmd *r)
{
    ge_ds_free(&r->out);
    ge_ds_free(&r->err);
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int sd_cmd_run(const char *const *argv, int64_t timeout_ms, size_t limit, bool want_err, sd_cmd *r)
{
    *r = (sd_cmd){0};
    int po[2] = {-1, -1}, pe[2] = {-1, -1}, px[2] = {-1, -1};
    if (pipe(po) || pipe(pe) || pipe(px)) {
        r->errno_out = errno;
        for (int k = 0; k < 2; k++) {
            if (po[k] >= 0) close(po[k]);
            if (pe[k] >= 0) close(pe[k]);
            if (px[k] >= 0) close(px[k]);
        }
        return -1;
    }
    fcntl(px[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        r->errno_out = errno;
        close(po[0]), close(po[1]), close(pe[0]), close(pe[1]), close(px[0]), close(px[1]);
        return -1;
    }
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) dup2(nul, 0);
        dup2(po[1], 1);
        if (want_err)
            dup2(pe[1], 2);
        else if (nul >= 0)
            dup2(nul, 2);
        /* Descripteurs hérités fermés, sauf les baux de stockage (hérités comme en Rust). */
        for (int fd = 3; fd < 4096; fd++)
            if (fd != px[1] && !st_storage_lease_fd(fd)) close(fd);
        signal(SIGPIPE, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        execvp(argv[0], (char *const *)argv);
        int e = errno;
        ssize_t w = write(px[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }
    close(po[1]);
    close(pe[1]);
    close(px[1]);
    int e = 0;
    ssize_t got = read(px[0], &e, sizeof e);
    close(px[0]);
    if (got == (ssize_t)sizeof e) {
        close(po[0]);
        close(pe[0]);
        waitpid(pid, nullptr, 0);
        r->errno_out = e;
        return e == ENOENT ? 1 : -1;
    }
    int64_t end = mono_ms() + timeout_ms;
    bool open_o = true, open_e = true;
    char buf[65536];
    int rc = 0;
    while (open_o || open_e) {
        int64_t left = end - mono_ms();
        if (left <= 0) {
            rc = 2;
            break;
        }
        struct pollfd fds[2];
        nfds_t nf = 0;
        if (open_o) fds[nf++] = (struct pollfd){po[0], POLLIN, 0};
        if (open_e) fds[nf++] = (struct pollfd){pe[0], POLLIN, 0};
        int pr = poll(fds, nf, (int)(left > 1000 ? 1000 : left));
        if (pr < 0 && errno == EINTR) continue;
        if (pr < 0) {
            rc = 2;
            break;
        }
        for (nfds_t k = 0; k < nf; k++) {
            if (!(fds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t m = read(fds[k].fd, buf, sizeof buf);
            bool is_o = fds[k].fd == po[0];
            if (m <= 0) {
                if (m < 0 && errno == EINTR) continue;
                if (is_o)
                    open_o = false;
                else
                    open_e = false;
                continue;
            }
            ge_ds *t = is_o ? &r->out : &r->err;
            size_t keep = t->len < limit ? limit - t->len : 0;
            if (is_o && (size_t)m > keep) r->out_over = true;
            ge_ds_catn(t, buf, (size_t)m < keep ? (size_t)m : keep);
        }
    }
    close(po[0]);
    close(pe[0]);
    if (rc == 2) {
        kill(pid, SIGKILL);
        waitpid(pid, nullptr, 0);
        return 2;
    }
    int st;
    for (;;) {
        int64_t left = end - mono_ms();
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) {
            st = 0;
            break;
        }
        if (left <= 0) {
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            return 2;
        }
        struct timespec ts = {0, 5000000};
        nanosleep(&ts, nullptr);
    }
    r->signaled = WIFSIGNALED(st);
    r->code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return 0;
}
