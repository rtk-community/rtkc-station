/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Agent SNMP en marche (lot A, tranche 2) : port de `snmp::run` / `serve` sur libevent (UDP).
 * Communauté lue dans son secret et comparée en temps constant ; requête à la mauvaise
 * communauté ou d'une autre version ignorée ; requêtes bornées par seconde ; objets tirés de
 * l'état de la surveillance. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "station/st_snmp_run.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/crypto.h>

#include "station/st_snmp.h"
#include "station/st_uiauth.h"
#include "../../station/src/st_util.h"

#define VERSION ST_VERSION

struct st_snmp_agent {
    struct event *ev;
    int fd;
    uint8_t *community;
    size_t community_n;
    st_oid root;
    uint32_t max_rate;
    const char *edition;
    const st_mon_state *mon;
    uint64_t started_ns, window_ns;
    uint32_t count;
};

static void on_datagram(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    st_snmp_agent *a = arg;
    uint8_t buf[1500];
    struct sockaddr_storage peer;
    socklen_t pl = sizeof peer;
    ssize_t n = recvfrom(fd, buf, sizeof buf, 0, (struct sockaddr *)&peer, &pl);
    if (n < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            fprintf(stderr, "SNMP : réception : %s\n", strerror(errno));
        return;
    }
    uint64_t now = st_mono_ns();
    if (now - a->window_ns >= 1000000000ull) {
        a->window_ns = now;
        a->count = 0;
    }
    a->count++;
    if (a->count > a->max_rate) return;
    st_snmp_request r;
    if (!st_snmp_decode_request(buf, (size_t)n, &r)) return;
    if (!(r.version == 0 || r.version == 1) ||
        !st_snmp_same(r.community, r.community_n, a->community, a->community_n)) {
        st_snmp_request_free(&r);
        return;
    }
    uint64_t ms = (now - a->started_ns) / 1000000u;
    uint32_t ticks = ms / 10 > UINT32_MAX ? UINT32_MAX : (uint32_t)(ms / 10);
    const st_mon_host *h;
    const st_mon_pipe *p;
    size_t np;
    const st_mon_alerts *al;
    st_mon_view(a->mon, &h, &p, &np, &al);
    st_snmp_vb *objs;
    size_t no;
    if (st_snmp_objects(a->root.a, a->root.n, h, p, np, al, VERSION, a->edition, ticks, &objs, &no)) {
        ge_ds out = {0};
        if (st_snmp_answer(&r, objs, no, &out)) {
            if (sendto(fd, out.s, out.len, 0, (struct sockaddr *)&peer, pl) < 0)
                fprintf(stderr, "SNMP : envoi : %s\n", strerror(errno));
            ge_ds_free(&out);
        }
        st_snmp_vbs_free(objs, no);
    }
    st_snmp_request_free(&r);
}

/* « hôte:port » de Rust (SocketAddr) : IPv4 ou [IPv6]. */
static bool parse_listen(const char *l, struct sockaddr_storage *ss, socklen_t *len)
{
    const char *colon = strrchr(l, ':');
    if (!colon) return false;
    char host[128];
    size_t hn = (size_t)(colon - l);
    if (hn >= sizeof host) return false;
    memcpy(host, l, hn);
    host[hn] = 0;
    char *end;
    unsigned long port = strtoul(colon + 1, &end, 10);
    if (*end || port > 65535) return false;
    memset(ss, 0, sizeof *ss);
    if (hn >= 2 && host[0] == '[' && host[hn - 1] == ']') {
        host[hn - 1] = 0;
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)ss;
        s6->sin6_family = AF_INET6;
        s6->sin6_port = htons((uint16_t)port);
        if (inet_pton(AF_INET6, host + 1, &s6->sin6_addr) != 1) return false;
        *len = sizeof *s6;
        return true;
    }
    struct sockaddr_in *s4 = (struct sockaddr_in *)ss;
    s4->sin_family = AF_INET;
    s4->sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &s4->sin_addr) != 1) return false;
    *len = sizeof *s4;
    return true;
}

st_snmp_agent *st_snmp_agent_start(struct event_base *base, const st_snmp_config *cfg, const char *dir,
                                   const char *edition, const st_mon_state *mon, ge_ds *err)
{
    st_snmp_agent *a = calloc(1, sizeof *a);
    if (!a) return nullptr;
    a->fd = -1;
    st_secret sec = {cfg->community_file, cfg->community_env};
    ge_ds c = {0};
    int r = st_secret_load(&sec, dir, &c, err);
    if (r <= 0 || c.len == 0) {
        if (r >= 0) ge_ds_cat(err, "communauté SNMP vide");
        st_secret_free(&c);
        free(a);
        return nullptr;
    }
    a->community = malloc(c.len);
    if (a->community) memcpy(a->community, c.s, c.len);
    a->community_n = c.len;
    st_secret_free(&c);
    const char *ro = cfg->root_oid ? cfg->root_oid : ST_SNMP_DEFAULT_ROOT;
    if (!a->community || !st_snmp_parse_oid(ro, strlen(ro), &a->root, err)) goto fail;
    struct sockaddr_storage ss;
    socklen_t sl;
    if (!parse_listen(cfg->listen, &ss, &sl)) {
        st_ds_printf(err, "écoute SNMP sur %s: adresse illisible", cfg->listen);
        goto fail;
    }
    a->fd = socket(ss.ss_family, SOCK_DGRAM, 0);
    if (a->fd < 0 || evutil_make_socket_nonblocking(a->fd) || evutil_make_socket_closeonexec(a->fd) ||
        bind(a->fd, (struct sockaddr *)&ss, sl) != 0) {
        st_ds_printf(err, "écoute SNMP sur %s: %s (os error %d)", cfg->listen, strerror(errno), errno);
        goto fail;
    }
    a->max_rate = cfg->max_rate;
    a->edition = edition;
    a->mon = mon;
    a->started_ns = a->window_ns = st_mono_ns();
    a->ev = event_new(base, a->fd, EV_READ | EV_PERSIST, on_datagram, a);
    if (!a->ev || event_add(a->ev, nullptr)) {
        ge_ds_cat(err, "événement SNMP");
        goto fail;
    }
    fprintf(stderr, "agent SNMP (lecture seule, v1/v2c) sur udp://%s\n", cfg->listen);
    return a;
fail:
    st_snmp_agent_free(a);
    return nullptr;
}

void st_snmp_agent_free(st_snmp_agent *a)
{
    if (!a) return;
    if (a->ev) event_free(a->ev);
    if (a->fd >= 0) close(a->fd);
    if (a->community) {
        OPENSSL_cleanse(a->community, a->community_n);
        free(a->community);
    }
    st_oid_free(&a->root);
    free(a);
}
