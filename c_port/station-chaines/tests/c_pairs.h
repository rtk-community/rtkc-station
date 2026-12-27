/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Banc TCP et NTRIP v1 sur ports éphémères, dans la boucle de la Station. */
#ifndef C_PAIRS_H
#define C_PAIRS_H
#include <arpa/inet.h>
#include <event2/event.h>
#include <event2/util.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "gc_test/harness.h"
#include "gnss_codec/gc_frame.h"
#include "station/st_chaines.h"
#include "station/st_shared.h"

typedef struct {
    int listener, fd;
    unsigned port;
} peer;

static bool listen_local(peer *p)
{
    p->listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof addr;
    if (p->listener < 0 || evutil_make_socket_nonblocking(p->listener) ||
        bind(p->listener, (struct sockaddr *)&addr, len) || listen(p->listener, 1) ||
        getsockname(p->listener, (struct sockaddr *)&addr, &len)) return false;
    p->port = ntohs(addr.sin_port);
    return true;
}

static void close_local(peer *p)
{
    if (p->fd >= 0) close(p->fd);
    if (p->listener >= 0) close(p->listener);
}

static void pump(struct event_base *base)
{
    event_base_loop(base, EVLOOP_NONBLOCK);
    nanosleep(&(struct timespec){.tv_nsec = 1000000}, nullptr);
}

static bool connected(struct event_base *base, peer *p, bool caster)
{
    char header[1024] = {0};
    size_t n = 0;
    for (int i = 0; i < 3000 && n < sizeof header - 1; i++) {
        pump(base);
        if (p->fd < 0) p->fd = accept(p->listener, nullptr, nullptr);
        if (p->fd < 0) continue;
        if (!caster) return true;
        ssize_t got = recv(p->fd, header + n, sizeof header - n - 1, MSG_DONTWAIT);
        if (!got) return false;
        if (got < 0) continue;
        n += (size_t)got;
        if (strstr(header, "\r\n\r\n"))
            return !strncmp(header, "SOURCE ", 7) && send(p->fd, "ICY 200 OK\r\n", 12, MSG_NOSIGNAL) == 12;
    }
    return false;
}

static bool read_bytes(struct event_base *base, peer *p, uint8_t *buf, size_t n)
{
    for (int i = 0; i < 3000 && n; i++) {
        pump(base);
        ssize_t got = recv(p->fd, buf, n, MSG_DONTWAIT);
        if (!got) return false;
        if (got > 0) {
            buf += got;
            n -= (size_t)got;
        }
    }
    return !n;
}

static void stop_local(struct event_base *base, st_chaines *ch, st_shared *sh)
{
    if (ch) {
        st_chaines_stop(ch);
        for (int i = 0; i < 100 && !st_chaines_finished(ch); i++) pump(base);
        st_chaines_free(ch);
    }
    if (sh) st_shared_free(sh);
    if (base) event_base_free(base);
}
#endif
