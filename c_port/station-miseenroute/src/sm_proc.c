/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Commande en tâche de fond : voir sm_proc.h. */
#define _POSIX_C_SOURCE 200809L
#include "sm_proc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct {
    pid_t pid;
    int fd[2]; /* sortie, erreurs ; -1 une fois fermé */
    struct event *ev[2], *timer, *reap;
    sm_proc_result r;
    sm_proc_cb cb;
    void *arg;
} job;

static void finish(job *j)
{
    for (int k = 0; k < 2; k++) {
        if (j->ev[k]) event_free(j->ev[k]);
        if (j->fd[k] >= 0) close(j->fd[k]);
    }
    if (j->timer) event_free(j->timer);
    if (j->reap) event_free(j->reap);
    j->cb(j->arg, &j->r);
    ge_ds_free(&j->r.out);
    ge_ds_free(&j->r.err);
    free(j);
}

static void on_reap(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    job *j = arg;
    int st;
    pid_t w = waitpid(j->pid, &st, WNOHANG);
    if (w == 0) {
        struct timeval tv = {0, 20000};
        (void)evtimer_add(j->reap, &tv);
        return;
    }
    j->r.success = w == j->pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    finish(j);
}

static void on_read(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    job *j = arg;
    int k = fd == j->fd[0] ? 0 : 1;
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n > 0) {
        ge_ds_catn(k ? &j->r.err : &j->r.out, buf, (size_t)n);
        return;
    }
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
    event_del(j->ev[k]);
    close(j->fd[k]);
    j->fd[k] = -1;
    if (j->fd[0] < 0 && j->fd[1] < 0) {
        event_del(j->timer);
        on_reap(-1, 0, j);
    }
}

static void on_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    job *j = arg;
    j->r.timed_out = true;
    kill(j->pid, SIGKILL);
    (void)waitpid(j->pid, nullptr, 0);
    finish(j);
}

bool sm_proc_run(struct event_base *base, const char *const *argv, bool c_locale, int timeout_s, sm_proc_cb cb,
                 void *arg)
{
    job *j = calloc(1, sizeof *j);
    if (!j) return false;
    j->cb = cb;
    j->arg = arg;
    j->fd[0] = j->fd[1] = -1;
    int po[2] = {-1, -1}, pe[2] = {-1, -1}, px[2] = {-1, -1};
    if (pipe(po) || pipe(pe) || pipe(px)) goto fail;
    if (fcntl(px[1], F_SETFD, FD_CLOEXEC)) goto fail;
    /* Environnement du fils : celui du processus, LANG et LC_ALL remplacés par C. */
    char **envp = nullptr;
    if (c_locale) {
        size_t ne = 0;
        while (environ[ne]) ne++;
        envp = calloc(ne + 3, sizeof *envp);
        if (!envp) goto fail;
        size_t k = 0;
        for (size_t i = 0; i < ne; i++)
            if (strncmp(environ[i], "LANG=", 5) && strncmp(environ[i], "LC_ALL=", 7)) envp[k++] = environ[i];
        envp[k++] = (char *)"LANG=C";
        envp[k++] = (char *)"LC_ALL=C";
        envp[k] = nullptr;
    }
    pid_t pid = fork();
    if (pid > 0 || pid < 0) free(envp);
    if (pid < 0) goto fail;
    if (pid == 0) {
        dup2(po[1], 1);
        dup2(pe[1], 2);
        close(po[0]);
        close(po[1]);
        close(pe[0]);
        close(pe[1]);
        close(px[0]);
        if (envp) environ = envp; /* préparé avant fork : rien d'autre qu'une affectation ici */
        execvp(argv[0], (char *const *)argv);
        int e = errno;
        ssize_t w = write(px[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }
    close(po[1]);
    close(pe[1]);
    close(px[1]);
    po[1] = pe[1] = px[1] = -1;
    /* Erreur de lancement : le tube se ferme sans rien (exec réussi) ou porte errno. */
    int e = 0;
    ssize_t n;
    do n = read(px[0], &e, sizeof e);
    while (n < 0 && errno == EINTR);
    close(px[0]);
    px[0] = -1;
    j->pid = pid;
    j->fd[0] = po[0];
    j->fd[1] = pe[0];
    if (n == (ssize_t)sizeof e) {
        (void)waitpid(pid, nullptr, 0);
        j->r.spawn_errno = e ? e : ENOENT;
        close(j->fd[0]);
        close(j->fd[1]);
        j->fd[0] = j->fd[1] = -1;
        j->cb(arg, &j->r);
        free(j);
        return true;
    }
    for (int k = 0; k < 2; k++) {
        (void)fcntl(j->fd[k], F_SETFL, O_NONBLOCK);
        j->ev[k] = event_new(base, j->fd[k], EV_READ | EV_PERSIST, on_read, j);
    }
    j->timer = evtimer_new(base, on_timeout, j);
    j->reap = evtimer_new(base, on_reap, j);
    struct timeval tv = {timeout_s, 0};
    if (!j->ev[0] || !j->ev[1] || !j->timer || !j->reap || event_add(j->ev[0], nullptr) ||
        event_add(j->ev[1], nullptr) || evtimer_add(j->timer, &tv)) {
        kill(pid, SIGKILL);
        (void)waitpid(pid, nullptr, 0);
        j->r.spawn_errno = ENOMEM;
        finish(j);
    }
    return true;
fail:
    for (int k = 0; k < 2; k++) {
        if (po[k] >= 0) close(po[k]);
        if (pe[k] >= 0) close(pe[k]);
        if (px[k] >= 0) close(px[k]);
    }
    free(j);
    return false;
}
