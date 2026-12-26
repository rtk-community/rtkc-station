/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/webrelay.rs (lot A, tranche 2) sur libevent : relais TCP vers
 * l'interface web du récepteur, ouvert à la demande pour une seule adresse cliente, 30 min au plus,
 * vers une adresse privée (RFC 1918 ou lien local), port 80, 443 ou 8080. Voir st_appairage.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_appairage.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/listener.h>

#include "../../station/src/st_util.h"

#define RELAY_PORT 8091
#define MAX_S 1800
#define MOSAIC_USB "192.168.3.1:80"

typedef struct pipe_t pipe_t;
struct pipe_t {
    struct bufferevent *a, *b;
    pipe_t *next;
};

static struct {
    bool open;
    struct sockaddr_in target;
    char target_s[40], client[INET6_ADDRSTRLEN];
    int64_t until_ms;
    uint64_t connections;
    struct evconnlistener *l;
    struct event *timer;
    pipe_t *pipes;
} R;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void pipe_close(pipe_t *p)
{
    for (pipe_t **q = &R.pipes; *q; q = &(*q)->next)
        if (*q == p) {
            *q = p->next;
            break;
        }
    if (p->a) bufferevent_free(p->a);
    if (p->b) bufferevent_free(p->b);
    free(p);
}

void st_webrelay_close(void)
{
    if (R.l) evconnlistener_free(R.l);
    if (R.timer) event_free(R.timer);
    while (R.pipes) pipe_close(R.pipes);
    R.l = nullptr;
    R.timer = nullptr;
    R.open = false;
}

sj *st_webrelay_status(void)
{
    int64_t now = now_ms();
    if (R.open && R.until_ms <= now) st_webrelay_close();
    sj *o = sj_obj();
    bool ok = o != nullptr;
    if (!R.open) {
        ok = ok && sj_set(o, "open", sj_bool(false)) && sj_set(o, "port", sj_u64(RELAY_PORT)) &&
             sj_set(o, "default_target", sj_str(MOSAIC_USB));
    } else {
        int64_t rem = R.until_ms - now;
        ok = ok && sj_set(o, "open", sj_bool(true)) && sj_set(o, "port", sj_u64(RELAY_PORT)) &&
             sj_set(o, "target", sj_str(R.target_s)) && sj_set(o, "client", sj_str(R.client)) &&
             sj_set(o, "remaining_s", sj_u64((uint64_t)(rem > 0 ? rem : 0) / 1000)) &&
             sj_set(o, "connections", sj_u64(R.connections));
    }
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* `check_target(t)` : vrai et l'adresse, faux et le texte du refus (`{e:#}`). */
bool st_webrelay_check_target(const char *t, struct sockaddr_in *out, ge_ds *err)
{
    ge_sv s = ge_sv_trim(ge_sv_cstr(t));
    char buf[64];
    bool ok = s.n < sizeof buf;
    const char *colon = nullptr;
    if (ok) {
        memcpy(buf, s.p, s.n);
        buf[s.n] = 0;
        colon = strrchr(buf, ':');
    }
    unsigned long port = 0;
    if (ok && colon && colon != buf && buf[0] != '[') {
        buf[colon - buf] = 0;
        const char *p = colon + 1;
        ok = *p != 0 && strlen(p) <= 5;
        for (const char *q = p; ok && *q; q++) ok = *q >= '0' && *q <= '9';
        if (ok) port = strtoul(p, nullptr, 10);
        ok = ok && port <= 65535 && inet_pton(AF_INET, buf, &out->sin_addr) == 1;
    } else if (ok && buf[0] == '[') {
        /* IPv6 : lue mais jamais admise */
        char *e = strchr(buf, ']');
        struct in6_addr a6;
        ok = e && e[1] == ':' && (*e = 0, inet_pton(AF_INET6, buf + 1, &a6) == 1);
        if (ok) {
            ge_ds_cat(err, "seules les adresses du réseau local sont admises (192.168.x.x, 10.x.x.x, 172.16–31.x.x)");
            return false;
        }
    } else {
        ok = false;
    }
    if (!ok) {
        st_ds_printf(err, "adresse « %s » : IPv4:port attendu (192.168.3.1:80): invalid socket address syntax", t);
        return false;
    }
    const uint8_t *b = (const uint8_t *)&out->sin_addr;
    bool priv = b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] <= 31) || (b[0] == 192 && b[1] == 168) ||
                (b[0] == 169 && b[1] == 254);
    if (!priv) {
        ge_ds_cat(err, "seules les adresses du réseau local sont admises (192.168.x.x, 10.x.x.x, 172.16–31.x.x)");
        return false;
    }
    if (port != 80 && port != 443 && port != 8080) {
        st_ds_printf(err, "port %lu : 80, 443 ou 8080 seulement", port);
        return false;
    }
    out->sin_family = AF_INET;
    out->sin_port = htons((uint16_t)port);
    return true;
}

/* ---- relais ------------------------------------------------------------------------------- */
static void relay_read(struct bufferevent *bev, void *arg)
{
    pipe_t *p = arg;
    struct bufferevent *other = bev == p->a ? p->b : p->a;
    if (other) bufferevent_write_buffer(other, bufferevent_get_input(bev));
}

static void relay_drained(struct bufferevent *bev, void *arg)
{
    if (!evbuffer_get_length(bufferevent_get_output(bev))) pipe_close(arg);
}

static void relay_event(struct bufferevent *bev, short what, void *arg)
{
    pipe_t *p = arg;
    if (what & (BEV_EVENT_ERROR | BEV_EVENT_TIMEOUT)) {
        pipe_close(p);
        return;
    }
    if (!(what & BEV_EVENT_EOF)) return;
    if (bev == p->b && p->a) {
        /* La fin de la réponse peut arriver avant sa transmission complète au navigateur. */
        relay_read(bev, p);
        if (evbuffer_get_length(bufferevent_get_output(p->a))) {
            bufferevent_disable(p->a, EV_READ);
            bufferevent_setcb(p->a, nullptr, relay_drained, relay_event, p);
            bufferevent_free(p->b);
            p->b = nullptr;
            struct timeval limit = {.tv_sec = 30};
            bufferevent_set_timeouts(p->a, nullptr, &limit);
            return;
        }
    }
    pipe_close(p);
}

static void up_event(struct bufferevent *bev, short what, void *arg)
{
    pipe_t *p = arg;
    if (what & BEV_EVENT_CONNECTED) {
        bufferevent_setcb(bev, relay_read, nullptr, relay_event, p);
        bufferevent_enable(bev, EV_READ | EV_WRITE);
        bufferevent_setcb(p->a, relay_read, nullptr, relay_event, p);
        bufferevent_enable(p->a, EV_READ | EV_WRITE);
        return;
    }
    pipe_close(p);
}

static void on_accept(struct evconnlistener *l, evutil_socket_t fd, struct sockaddr *sa, int len, void *arg)
{
    (void)len;
    (void)arg;
    char ip[INET6_ADDRSTRLEN] = "";
    if (sa->sa_family == AF_INET)
        inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)sa)->sin_addr, ip, sizeof ip);
    else if (sa->sa_family == AF_INET6)
        inet_ntop(AF_INET6, &((struct sockaddr_in6 *)(void *)sa)->sin6_addr, ip, sizeof ip);
    if (strcmp(ip, R.client) != 0) {
        fprintf(stderr, "relais du récepteur : connexion de %s refusée (ouvert pour %s)\n", ip, R.client);
        evutil_closesocket(fd);
        return;
    }
    R.connections++;
    struct event_base *base = evconnlistener_get_base(l);
    pipe_t *p = calloc(1, sizeof *p);
    if (!p) {
        evutil_closesocket(fd);
        return;
    }
    p->a = bufferevent_socket_new(base, fd, BEV_OPT_CLOSE_ON_FREE);
    p->b = bufferevent_socket_new(base, -1, BEV_OPT_CLOSE_ON_FREE);
    p->next = R.pipes;
    R.pipes = p;
    if (!p->a || !p->b) {
        if (!p->a) evutil_closesocket(fd);
        pipe_close(p);
        return;
    }
    bufferevent_setcb(p->b, nullptr, nullptr, up_event, p);
    if (bufferevent_socket_connect(p->b, (struct sockaddr *)&R.target, sizeof R.target) != 0) pipe_close(p);
}

static void deadline_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    (void)arg;
    st_webrelay_close();
    fprintf(stderr, "relais vers l'interface du récepteur fermé\n");
}

/* ---- ouverture ---------------------------------------------------------------------------- */
typedef struct {
    struct event_base *base;
    struct bufferevent *probe;
    struct event *timer;
    struct sockaddr_in target;
    char client[INET6_ADDRSTRLEN];
    uint64_t secs;
    st_webrelay_cb cb;
    void *arg;
    bool done;
} open_t;

static void open_end(open_t *o, sj *v, const char *err)
{
    if (o->probe) bufferevent_free(o->probe);
    if (o->timer) event_free(o->timer);
    st_webrelay_cb cb = o->cb;
    void *arg = o->arg;
    free(o);
    cb(arg, v, err);
}

static void opened_ok(open_t *o)
{
    char ts[32];
    inet_ntop(AF_INET, &o->target.sin_addr, ts, sizeof ts);
    char target_s[40];
    snprintf(target_s, sizeof target_s, "%s:%u", ts, (unsigned)ntohs(o->target.sin_port));
    st_webrelay_close();
    struct sockaddr_in any = {.sin_family = AF_INET, .sin_port = htons(RELAY_PORT)};
    struct evconnlistener *l = evconnlistener_new_bind(o->base, on_accept, nullptr,
                                                       LEV_OPT_CLOSE_ON_FREE | LEV_OPT_REUSEABLE | LEV_OPT_CLOSE_ON_EXEC,
                                                       128, (struct sockaddr *)&any, sizeof any);
    if (!l) {
        int e = errno;
        ge_ds m = {0};
        st_ds_printf(&m, "port %d déjà pris sur la station: %s (os error %d)", RELAY_PORT, strerror(e), e);
        open_end(o, nullptr, m.s ? m.s : "");
        ge_ds_free(&m);
        return;
    }
    R.l = l;
    R.open = true;
    R.target = o->target;
    snprintf(R.target_s, sizeof R.target_s, "%s", target_s);
    snprintf(R.client, sizeof R.client, "%s", o->client);
    R.until_ms = now_ms() + (int64_t)o->secs * 1000;
    R.connections = 0;
    R.timer = evtimer_new(o->base, deadline_cb, nullptr);
    struct timeval tv = {(time_t)o->secs, 0};
    if (R.timer) evtimer_add(R.timer, &tv);
    fprintf(stderr, "relais vers l'interface du récepteur %s ouvert pour %s, %llu s\n", target_s, o->client,
            (unsigned long long)o->secs);
    open_end(o, st_webrelay_status(), nullptr);
}

static void probe_event(struct bufferevent *bev, short what, void *arg)
{
    (void)bev;
    open_t *o = arg;
    if (what & BEV_EVENT_CONNECTED) {
        opened_ok(o);
        return;
    }
    int e = EVUTIL_SOCKET_ERROR();
    char ts[32];
    inet_ntop(AF_INET, &o->target.sin_addr, ts, sizeof ts);
    ge_ds m = {0};
    st_ds_printf(&m, "%s:%u refuse la connexion: %s (os error %d)", ts, (unsigned)ntohs(o->target.sin_port),
                 strerror(e), e);
    open_end(o, nullptr, m.s ? m.s : "");
    ge_ds_free(&m);
}

static void probe_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    open_t *o = arg;
    char ts[32];
    inet_ntop(AF_INET, &o->target.sin_addr, ts, sizeof ts);
    ge_ds m = {0};
    st_ds_printf(&m, "%s:%u ne répond pas (récepteur branché, interface USB réseau active ?): deadline has elapsed", ts,
                 (unsigned)ntohs(o->target.sin_port));
    open_end(o, nullptr, m.s ? m.s : "");
    ge_ds_free(&m);
}

void st_webrelay_open(struct event_base *base, const char *target, const char *client, uint64_t minutes,
                      st_webrelay_cb cb, void *arg)
{
    open_t *o = calloc(1, sizeof *o);
    ge_ds err = {0};
    if (!o) {
        cb(arg, nullptr, "mémoire épuisée");
        return;
    }
    if (!st_webrelay_check_target(target, &o->target, &err)) {
        free(o);
        cb(arg, nullptr, err.s ? err.s : "");
        ge_ds_free(&err);
        return;
    }
    o->base = base;
    o->cb = cb;
    o->arg = arg;
    snprintf(o->client, sizeof o->client, "%s", client);
    /* `(minutes.max(1) * 60).min(MAX_S)` : produit replié comme le Rust en version optimisée */
    uint64_t m = (minutes ? minutes : 1) * 60u;
    o->secs = m < MAX_S ? m : MAX_S;
    o->probe = bufferevent_socket_new(base, -1, BEV_OPT_CLOSE_ON_FREE);
    o->timer = evtimer_new(base, probe_timeout, o);
    struct timeval tv = {3, 0};
    if (!o->probe || !o->timer || evtimer_add(o->timer, &tv) != 0) {
        open_end(o, nullptr, "mémoire épuisée");
        return;
    }
    bufferevent_setcb(o->probe, nullptr, nullptr, probe_event, o);
    if (bufferevent_socket_connect(o->probe, (struct sockaddr *)&o->target, sizeof o->target) != 0) {
        /* échec immédiat (réseau injoignable) : rendu comme le Rust, depuis la boucle */
        probe_event(o->probe, BEV_EVENT_ERROR, o);
    }
}
