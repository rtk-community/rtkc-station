/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag/network.rs : interfaces, routes par défaut, serveurs de noms,
 * essais vers les casters (résolution puis ouverture TCP, rien n'est envoyé), horloge, lignes du
 * domaine Réseau. */
#define _GNU_SOURCE
#include "sd_diag_int.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timex.h>
#include <time.h>
#include <unistd.h>

#include "sd_util.h"
#include "../../station/src/st_util.h"

/* ---- adresses ---------------------------------------------------------------------------- */
/* `Ipv6Addr` affiché comme Rust (RFC 5952, `::ffff:a.b.c.d` pour une adresse IPv4 projetée). */
static void v6_display(ge_ds *d, const uint8_t b[16])
{
    uint16_t seg[8];
    for (int i = 0; i < 8; i++) seg[i] = (uint16_t)(b[2 * i] << 8 | b[2 * i + 1]);
    bool mapped = true;
    for (int i = 0; i < 5; i++) mapped &= seg[i] == 0;
    if (mapped && seg[5] == 0xffff) {
        sd_dsfmt(d, "::ffff:%U.%U.%U.%U", (unsigned long long)b[12], (unsigned long long)b[13],
                 (unsigned long long)b[14], (unsigned long long)b[15]);
        return;
    }
    int ls = 0, ll = 0, cs = 0, cl = 0;
    for (int i = 0; i < 8; i++) {
        if (seg[i] == 0) {
            if (cl == 0) cs = i;
            cl++;
            if (cl > ll) {
                ll = cl;
                ls = cs;
            }
        } else {
            cl = 0;
        }
    }
    static const char HX[] = "0123456789abcdef";
    int i = 0;
    while (i < 8) {
        if (ll > 1 && i == ls) {
            ge_ds_cat(d, "::");
            i += ll;
            continue;
        }
        if (i > 0 && !(ll > 1 && i == ls + ll)) ge_ds_ch(d, ':');
        char t[5];
        int k = 4;
        t[k] = 0;
        unsigned v = seg[i];
        do {
            t[--k] = HX[v & 15];
            v >>= 4;
        } while (v);
        ge_ds_cat(d, t + k);
        i++;
    }
}

static void v4_display(ge_ds *d, const uint8_t b[4])
{
    sd_dsfmt(d, "%U.%U.%U.%U", (unsigned long long)b[0], (unsigned long long)b[1], (unsigned long long)b[2],
             (unsigned long long)b[3]);
}

typedef struct {
    char *name, *addr;
} ifaddr;

static void addresses(ifaddr **out, size_t *n)
{
    *out = nullptr;
    *n = 0;
    struct ifaddrs *ifap = nullptr;
    if (getifaddrs(&ifap) != 0) return;
    for (struct ifaddrs *c = ifap; c; c = c->ifa_next) {
        if (!c->ifa_addr) continue;
        ge_ds d = {0};
        if (c->ifa_addr->sa_family == AF_INET) {
            const struct sockaddr_in *a = (const struct sockaddr_in *)(const void *)c->ifa_addr;
            uint8_t b[4];
            memcpy(b, &a->sin_addr.s_addr, 4);
            v4_display(&d, b);
        } else if (c->ifa_addr->sa_family == AF_INET6) {
            const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)(const void *)c->ifa_addr;
            const uint8_t *b = a->sin6_addr.s6_addr;
            if ((((unsigned)b[0] << 8 | b[1]) & 0xffc0) == 0xfe80) continue;
            v6_display(&d, b);
        } else {
            continue;
        }
        ge_ds nm = {0};
        sd_lossy(&nm, c->ifa_name, strlen(c->ifa_name));
        ifaddr *nv = realloc(*out, (*n + 1) * sizeof *nv);
        if (!nv || !d.s || !nm.s) {
            ge_ds_free(&d);
            ge_ds_free(&nm);
            if (nv) *out = nv;
            break;
        }
        *out = nv;
        nv[(*n)++] = (ifaddr){st_ds_take(&nm), st_ds_take(&d)};
    }
    freeifaddrs(ifap);
}

void st_dg_ifaces_free(st_dg_iface *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].name);
        free(v[k].state);
        sd_sv_free(v[k].addresses, v[k].n_addresses);
    }
    free(v);
}

bool st_dg_parse_wireless(const char *s, size_t n, const char *iface, double *q)
{
    ge_lines it;
    ge_lines_init(&it, s, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        ge_sv t = ge_sv_trim(l);
        const char *c = memchr(t.p, ':', t.n);
        if (!c) continue;
        ge_sv nm = ge_sv_of(t.p, (size_t)(c - t.p));
        if (!ge_sv_eq(nm, iface)) continue;
        ge_ws_iter w = ge_ws(ge_sv_of(c + 1, t.n - (size_t)(c - t.p) - 1));
        ge_sv tok;
        if (!ge_ws_next(&w, &tok) || !ge_ws_next(&w, &tok)) continue;
        while (tok.n && tok.p[tok.n - 1] == '.') tok.n--;
        if (ge_parse_f64(tok, q)) return true;
    }
    return false;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(((const st_dg_iface *)a)->name, ((const st_dg_iface *)b)->name);
}

static bool exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

bool st_dg_interfaces(const char *sys, st_dg_iface **out, size_t *n)
{
    *out = nullptr;
    *n = 0;
    ifaddr *ad;
    size_t nad;
    addresses(&ad, &nad);
    size_t wn = 0;
    char *wl = sd_read_utf8("/proc/net/wireless", (size_t)64 << 20, &wn);
    ge_ds dir = {0};
    sd_join(&dir, sys, "class/net");
    DIR *d = dir.s ? opendir(dir.s) : nullptr;
    bool ok = true;
    st_dg_iface *v = nullptr;
    size_t nv = 0;
    struct dirent *e;
    while (ok && d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ge_ds nm = {0};
        sd_lossy(&nm, e->d_name, strlen(e->d_name));
        const char *name = nm.s ? nm.s : "";
        static const char *const SKIP[] = {"veth", "docker", "br-", "virbr", "tailscale", "zt"};
        bool skip = !strcmp(name, "lo");
        for (int k = 0; k < 6 && !skip; k++) skip = !strncmp(name, SKIP[k], strlen(SKIP[k]));
        if (skip) {
            ge_ds_free(&nm);
            continue;
        }
        ge_ds p = {0};
        sd_join(&p, dir.s, e->d_name);
        st_dg_iface f = {0};
        char *q = sd_fmt("%s/operstate", p.s);
        f.state = q ? sd_rd_trim(q) : nullptr;
        free(q);
        if (!f.state) f.state = st_strdup("unknown");
        q = sd_fmt("%s/carrier", p.s);
        char *cr = q ? sd_rd_trim(q) : nullptr;
        free(q);
        if (cr) {
            f.has_carrier = true;
            f.carrier = !strcmp(cr, "1");
            free(cr);
        }
        q = sd_fmt("%s/wireless", p.s);
        char *q2 = sd_fmt("%s/phy80211", p.s);
        f.wireless = (q && exists(q)) || (q2 && exists(q2));
        free(q);
        free(q2);
        for (size_t k = 0; ok && k < nad; k++)
            if (!strcmp(ad[k].name, name)) ok = sd_sv_push(&f.addresses, &f.n_addresses, ad[k].addr);
        q = sd_fmt("%s/speed", p.s);
        char *sp = q ? sd_rd_trim(q) : nullptr;
        free(q);
        int64_t s;
        if (sp && ge_parse_int(ge_sv_cstr(sp), INT64_MIN, INT64_MAX, &s) && s > 0) {
            f.has_speed = true;
            f.speed_mbps = s;
        }
        free(sp);
        f.has_wifi = st_dg_parse_wireless(wl ? wl : "", wl ? wn : 0, name, &f.wifi_quality);
        f.name = st_ds_take(&nm);
        ge_ds_free(&p);
        st_dg_iface *nvv = f.name && f.state ? realloc(v, (nv + 1) * sizeof *nvv) : nullptr;
        if (!nvv) {
            free(f.name);
            free(f.state);
            sd_sv_free(f.addresses, f.n_addresses);
            ok = false;
            break;
        }
        v = nvv;
        v[nv++] = f;
    }
    if (d) closedir(d);
    ge_ds_free(&dir);
    free(wl);
    for (size_t k = 0; k < nad; k++) {
        free(ad[k].name);
        free(ad[k].addr);
    }
    free(ad);
    if (!ok) {
        st_dg_ifaces_free(v, nv);
        return false;
    }
    if (nv > 1) qsort(v, nv, sizeof *v, by_name);
    *out = v;
    *n = nv;
    return true;
}

bool st_dg_route_v4(const char *s, size_t n, char **iface, char **gw)
{
    ge_lines it;
    ge_lines_init(&it, s, n);
    ge_sv l;
    bool first = true;
    while (ge_lines_next(&it, &l)) {
        if (first) {
            first = false;
            continue;
        }
        ge_ws_iter w = ge_ws(l);
        ge_sv f[3];
        int k = 0;
        while (k < 3 && ge_ws_next(&w, &f[k])) k++;
        if (k < 3 || !ge_sv_eq(f[1], "00000000")) continue;
        /* u32::from_str_radix(f[2], 16) */
        ge_sv h = f[2];
        if (h.n && h.p[0] == '+') {
            h.p++;
            h.n--;
        }
        if (!h.n) continue;
        uint64_t g = 0;
        bool good = true;
        for (size_t i = 0; i < h.n && good; i++) {
            char c = h.p[i];
            int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (v < 0) good = false;
            g = g * 16 + (uint64_t)(v < 0 ? 0 : v);
            if (g > UINT32_MAX) good = false;
        }
        if (!good) continue;
        uint8_t b[4] = {(uint8_t)g, (uint8_t)(g >> 8), (uint8_t)(g >> 16), (uint8_t)(g >> 24)};
        ge_ds d = {0};
        v4_display(&d, b);
        *iface = sd_strn(f[0].p, f[0].n);
        *gw = d.s ? st_ds_take(&d) : nullptr;
        if (*iface && *gw) return true;
        free(*iface);
        free(*gw);
        return false;
    }
    return false;
}

bool st_dg_route_v6(const char *s, size_t n, char **iface)
{
    ge_lines it;
    ge_lines_init(&it, s, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        ge_ws_iter w = ge_ws(l);
        ge_sv f[10];
        int k = 0;
        while (k < 10 && ge_ws_next(&w, &f[k])) k++;
        if (k < 10) continue;
        bool zeros = true;
        for (size_t i = 0; i < f[0].n; i++) zeros &= f[0].p[i] == '0';
        if (zeros && ge_sv_eq(f[1], "00") && !ge_sv_eq(f[9], "lo")) {
            *iface = sd_strn(f[9].p, f[9].n);
            return *iface != nullptr;
        }
    }
    return false;
}

bool st_dg_nameservers(const char *s, size_t n, char ***out, size_t *nout)
{
    *out = nullptr;
    *nout = 0;
    ge_lines it;
    ge_lines_init(&it, s, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        ge_sv t = ge_sv_trim(l);
        if (!ge_sv_starts_with(t, "nameserver")) continue;
        ge_sv x = ge_sv_trim(ge_sv_of(t.p + 10, t.n - 10));
        char *c = sd_strn(x.p, x.n);
        bool ok = c && sd_sv_push(out, nout, c);
        free(c);
        if (!ok) {
            sd_sv_free(*out, *nout);
            *out = nullptr;
            *nout = 0;
            return false;
        }
    }
    return true;
}

bool st_dg_host_port(const char *url, char **host, uint16_t *port)
{
    const char *sep = strstr(url, "://");
    if (!sep) return false;
    size_t sl = (size_t)(sep - url);
    const char *rest = sep + 3;
    size_t an = strcspn(rest, "/");
    const char *auth = rest;
    for (size_t i = an; i > 0; i--)
        if (rest[i - 1] == '@') {
            auth = rest + i;
            break;
        }
    an -= (size_t)(auth - rest);
    uint16_t dflt = (sl == 5 && !memcmp(url, "https", 5)) ? 443 : 80;
    uint64_t v;
    if (an && auth[0] == '[') {
        const char *r = auth + 1;
        const char *cb = memchr(r, ']', an - 1);
        if (!cb) return false;
        const char *p = cb + 1;
        size_t pn = an - (size_t)(p - auth);
        *port = dflt;
        if (pn && p[0] == ':' && ge_parse_uint(ge_sv_of(p + 1, pn - 1), 65535, &v)) *port = (uint16_t)v;
        *host = sd_strn(r, (size_t)(cb - r));
        return *host != nullptr;
    }
    const char *colon = nullptr;
    for (size_t i = an; i > 0; i--)
        if (auth[i - 1] == ':') {
            colon = auth + i - 1;
            break;
        }
    if (colon) {
        if (!ge_parse_uint(ge_sv_of(colon + 1, an - (size_t)(colon - auth) - 1), 65535, &v)) return false;
        *port = (uint16_t)v;
        *host = sd_strn(auth, (size_t)(colon - auth));
    } else {
        *port = dflt;
        *host = sd_strn(auth, an);
    }
    return *host != nullptr;
}

/* ---- essais ------------------------------------------------------------------------------ */
void st_dg_probes_free(st_dg_probe *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].name);
        free(v[k].host);
        free(v[k].dns_error);
        free(v[k].tcp_error);
    }
    free(v);
}

static char *dupnull(const char *s) { return s ? st_strdup(s) : nullptr; }

bool st_dg_probe_clone(st_dg_probe *dst, const st_dg_probe *s)
{
    *dst = *s;
    dst->name = st_strdup(s->name);
    dst->host = st_strdup(s->host);
    dst->dns_error = dupnull(s->dns_error);
    dst->tcp_error = dupnull(s->tcp_error);
    return dst->name && dst->host && (!s->dns_error || dst->dns_error) && (!s->tcp_error || dst->tcp_error);
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Résolution dans un fil à part, attendue 5 s au plus (le fil abandonné finit seul). */
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int refs;
    bool done;
    char *host;
    int rc, err;
    struct addrinfo *res;
} gai_job;

static void gai_unref(gai_job *j)
{
    pthread_mutex_lock(&j->mu);
    bool last = --j->refs == 0;
    pthread_mutex_unlock(&j->mu);
    if (!last) return;
    if (j->res) freeaddrinfo(j->res);
    free(j->host);
    pthread_mutex_destroy(&j->mu);
    pthread_cond_destroy(&j->cv);
    free(j);
}

static void *gai_run(void *arg)
{
    gai_job *j = arg;
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM};
    struct addrinfo *res = nullptr;
    int rc = getaddrinfo(j->host, nullptr, &hints, &res);
    int err = errno;
    pthread_mutex_lock(&j->mu);
    j->rc = rc;
    j->err = err;
    j->res = res;
    j->done = true;
    pthread_cond_signal(&j->cv);
    pthread_mutex_unlock(&j->mu);
    gai_unref(j);
    return nullptr;
}

/* Adresse IP écrite telle quelle (`IpAddr::from_str`) : pas de résolution. */
static bool ip_literal(const char *h, struct sockaddr_storage *ss, socklen_t *len, uint16_t port)
{
    struct sockaddr_in a4 = {.sin_family = AF_INET, .sin_port = htons(port)};
    struct sockaddr_in6 a6 = {.sin6_family = AF_INET6, .sin6_port = htons(port)};
    if (inet_pton(AF_INET, h, &a4.sin_addr) == 1) {
        memcpy(ss, &a4, sizeof a4);
        *len = sizeof a4;
        return true;
    }
    if (inet_pton(AF_INET6, h, &a6.sin6_addr) == 1) {
        memcpy(ss, &a6, sizeof a6);
        *len = sizeof a6;
        return true;
    }
    return false;
}

static char *os_err(int e) { return sd_fmt("%s (os error %I)", strerror(e), (long long)e); }

bool st_dg_probe_run(const char *name, const char *host, uint16_t port, st_dg_probe *p)
{
    *p = (st_dg_probe){.port = port, .at_ms = wall_ms()};
    p->name = st_strdup(name);
    p->host = st_strdup(host);
    if (!p->name || !p->host) return false;
    int64_t t0 = mono_ms();
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    if (!ip_literal(host, &ss, &sl, port)) {
        gai_job *j = calloc(1, sizeof *j);
        if (!j) return false;
        pthread_mutex_init(&j->mu, nullptr);
        pthread_cond_init(&j->cv, nullptr);
        j->refs = 2;
        j->host = st_strdup(host);
        pthread_t th;
        if (!j->host || pthread_create(&th, nullptr, gai_run, j) != 0) {
            j->refs = 1;
            gai_unref(j);
            return false;
        }
        pthread_detach(th);
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 5;
        pthread_mutex_lock(&j->mu);
        while (!j->done)
            if (pthread_cond_timedwait(&j->cv, &j->mu, &dl) == ETIMEDOUT) break;
        bool done = j->done;
        int rc = j->rc, err = j->err;
        if (done && rc == 0) {
            if (j->res) {
                memcpy(&ss, j->res->ai_addr, j->res->ai_addrlen);
                sl = j->res->ai_addrlen;
            }
        }
        pthread_mutex_unlock(&j->mu);
        gai_unref(j);
        if (!done) {
            p->dns_error = st_strdup("pas de réponse du serveur de noms en 5 s");
            return p->dns_error != nullptr;
        }
        if (rc != 0) {
            char *why = rc == EAI_SYSTEM ? os_err(err) : sd_fmt("failed to lookup address information: %s", gai_strerror(rc));
            p->dns_error = why ? sd_fmt("nom introuvable (%s)", why) : nullptr;
            free(why);
            return p->dns_error != nullptr;
        }
        if (sl == 0) {
            p->has_dns = true;
            p->dns_ms = (uint64_t)(mono_ms() - t0);
            p->dns_error = st_strdup("aucune adresse");
            return p->dns_error != nullptr;
        }
        if (ss.ss_family == AF_INET)
            ((struct sockaddr_in *)(void *)&ss)->sin_port = htons(port);
        else if (ss.ss_family == AF_INET6)
            ((struct sockaddr_in6 *)(void *)&ss)->sin6_port = htons(port);
    }
    p->has_dns = true;
    p->dns_ms = (uint64_t)(mono_ms() - t0);
    int64_t t1 = mono_ms();
    int fd = socket(ss.ss_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int err = 0;
    bool timeout = false;
    if (fd < 0) {
        err = errno;
    } else if (connect(fd, (struct sockaddr *)&ss, sl) != 0) {
        if (errno != EINPROGRESS) {
            err = errno;
        } else {
            struct pollfd pf = {.fd = fd, .events = POLLOUT};
            int left = 5000;
            for (;;) {
                int64_t s0 = mono_ms();
                int r = poll(&pf, 1, left);
                if (r > 0) {
                    socklen_t el = sizeof err;
                    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0) err = errno;
                    break;
                }
                if (r == 0) {
                    timeout = true;
                    break;
                }
                if (errno != EINTR) {
                    err = errno;
                    break;
                }
                left -= (int)(mono_ms() - s0);
                if (left <= 0) {
                    timeout = true;
                    break;
                }
            }
        }
    }
    if (fd >= 0) close(fd);
    if (timeout) {
        p->tcp_error = st_strdup("pas de réponse en 5 s");
        return p->tcp_error != nullptr;
    }
    if (err == ECONNREFUSED) {
        p->tcp_error = st_strdup("connexion refusée (port fermé)");
        return p->tcp_error != nullptr;
    }
    if (err) {
        p->tcp_error = os_err(err);
        return p->tcp_error != nullptr;
    }
    p->has_tcp = true;
    p->tcp_ms = (uint64_t)(mono_ms() - t1);
    return true;
}

sj *st_dg_probe_json(const st_dg_probe *p)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "name", sj_str(p->name)) && sj_set(o, "host", sj_str(p->host)) &&
        sj_set(o, "port", sj_u64(p->port)) && sj_set(o, "dns_ms", p->has_dns ? sj_u64(p->dns_ms) : sj_null()) &&
        sj_set(o, "dns_error", p->dns_error ? sj_str(p->dns_error) : sj_null()) &&
        sj_set(o, "tcp_ms", p->has_tcp ? sj_u64(p->tcp_ms) : sj_null()) &&
        sj_set(o, "tcp_error", p->tcp_error ? sj_str(p->tcp_error) : sj_null()) && sj_set(o, "at_ms", sj_i64(p->at_ms)))
        return o;
    sj_free(o);
    return nullptr;
}

bool st_dg_clock(bool *synced, int64_t *maxerror)
{
    struct timex t = {0};
    int r = adjtimex(&t);
    if (r < 0) return false;
    *synced = r != TIME_ERROR && (t.status & STA_UNSYNC) == 0;
    *maxerror = (int64_t)t.maxerror;
    return true;
}

const char *st_dg_time_daemon(void)
{
    if (exists("/run/systemd/timesync")) return "systemd-timesyncd";
    if (exists("/run/chrony") || exists("/var/run/chrony")) return "chrony";
    if (exists("/run/ntpd.pid")) return "ntpd";
    return "inconnu";
}

void st_dg_outviews_free(st_dg_outview *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].chain);
        free(v[k].name);
        free(v[k].host);
        free(v[k].last_error);
    }
    free(v);
}

sj *st_dg_outview_json(const st_dg_outview *o)
{
    sj *j = sj_obj();
    if (j && sj_set(j, "chain", sj_str(o->chain)) && sj_set(j, "name", sj_str(o->name)) &&
        sj_set(j, "host", sj_str(o->host)) && sj_set(j, "port", sj_u64(o->port)) && sj_set(j, "state", sj_str(o->state)) &&
        sj_set(j, "sessions", sj_u64(o->sessions)) && sj_set(j, "bps", o->has_bps ? sj_f64(o->bps) : sj_null()) &&
        sj_set(j, "last_error", o->last_error ? sj_str(o->last_error) : sj_null()))
        return j;
    sj_free(j);
    return nullptr;
}

/* ---- lignes ------------------------------------------------------------------------------ */
typedef struct {
    st_dg_check *v;
    size_t n;
    bool ok;
} cvec;

static void cpush(cvec *c, st_dg_check *x)
{
    st_dg_check *nv = c->ok ? realloc(c->v, (c->n + 1) * sizeof *nv) : nullptr;
    if (!nv) {
        c->ok = false;
        st_dg_check_free(x);
        return;
    }
    c->v = nv;
    c->v[c->n++] = *x;
}

#define T(x) do { if (!(x)) ok = false; } while (0)

bool st_dg_net_checks(const st_dg_facts *f, st_dg_check **out, size_t *nout)
{
    cvec v = {.ok = true};
    bool ok = true;
    st_dg_check c;
    /* Interfaces */
    T(st_dg_check_init(&c, "interfaces", "Interfaces réseau"));
    ge_ds det = {0};
    bool any_up_addr = false;
    const st_dg_iface *weak = nullptr;
    for (size_t k = 0; k < f->n_ifaces; k++) {
        const st_dg_iface *i = &f->ifaces[k];
        if (k) ge_ds_cat(&det, " ; ");
        sd_dsfmt(&det, "%s %s", i->name, !strcmp(i->state, "up") ? "active" : "inactive");
        if (!i->n_addresses) {
            ge_ds_cat(&det, " (sans adresse)");
        } else {
            ge_ds_ch(&det, ' ');
            for (size_t j = 0; j < i->n_addresses; j++) {
                if (j) ge_ds_cat(&det, ", ");
                ge_ds_cat(&det, i->addresses[j]);
            }
        }
        if (i->has_wifi) sd_dsfmt(&det, ", Wi-Fi %.0f %%", i->wifi_quality / 70.0 * 100.0);
        bool up = !strcmp(i->state, "up") || (i->has_carrier && i->carrier && i->n_addresses);
        if (up && i->n_addresses) any_up_addr = true;
        if (up && !weak && i->has_wifi && i->wifi_quality < 30.0) weak = i;
    }
    if (ok) st_dg_set(&c.detail, det.s ? st_ds_take(&det) : st_strdup(""));
    ge_ds_free(&det);
    if (ok && any_up_addr) {
        c.level = "ok";
        if (weak) {
            c.level = "warning";
            st_dg_set(&c.cause, sd_fmt("signal Wi-Fi faible sur %s : coupures probables", weak->name));
            T(st_dg_check_add(&c, "Rapprocher la borne Wi-Fi ou passer en câble Ethernet"));
        }
    } else if (ok) {
        c.level = "critical";
        if (!c.detail || !c.detail[0]) st_dg_set(&c.detail, st_strdup("aucune interface réseau"));
        st_dg_set(&c.cause,
                  st_strdup("câble Ethernet débranché, Wi-Fi non connecté, box éteinte ou pas d'adresse (DHCP)"));
        T(st_dg_check_add(&c, "Vérifier le câble réseau et les voyants de la prise"));
        T(st_dg_check_add(&c, "Redémarrer la box ou le commutateur"));
    }
    cpush(&v, &c);
    /* Route */
    T(st_dg_check_init(&c, "route", "Passerelle (route par défaut)"));
    if (f->route4_iface) {
        c.level = "ok";
        st_dg_set(&c.detail, sd_fmt("par %s sur %s", f->route4_gw, f->route4_iface));
    } else if (f->route6) {
        c.level = "ok";
        st_dg_set(&c.detail, sd_fmt("IPv6 seulement, sur %s", f->route6));
    } else {
        c.level = "critical";
        st_dg_set(&c.detail, st_strdup("aucune route par défaut : la station ne peut pas sortir du réseau local"));
        st_dg_set(&c.cause, st_strdup("box injoignable, DHCP sans passerelle, ou adresse fixe mal réglée"));
        T(st_dg_check_add(&c, "Vérifier la configuration réseau de la machine (DHCP)"));
    }
    cpush(&v, &c);
    /* DNS */
    T(st_dg_check_init(&c, "dns", "Résolution des noms (DNS)"));
    size_t nfail = 0, nok = 0;
    uint64_t worst = 0;
    for (size_t k = 0; k < f->n_probes; k++) {
        if (f->probes[k].dns_error) nfail++;
        if (f->probes[k].has_dns) {
            nok++;
            if (f->probes[k].dns_ms > worst) worst = f->probes[k].dns_ms;
        }
    }
    ge_ds sv = {0};
    if (!f->n_dns) {
        ge_ds_cat(&sv, "aucun serveur déclaré");
    } else {
        ge_ds_cat(&sv, "serveurs ");
        for (size_t k = 0; k < f->n_dns; k++) {
            if (k) ge_ds_cat(&sv, ", ");
            ge_ds_cat(&sv, f->dns[k]);
        }
    }
    const char *servers = sv.s ? sv.s : "";
    if (!f->n_probes) {
        c.level = "unknown";
        st_dg_set(&c.detail, sd_fmt("%s ; aucun nom à résoudre (pas de caster configuré)", servers));
    } else if (!nok) {
        c.level = "critical";
        ge_ds x = {0};
        bool first = true;
        for (size_t k = 0; k < f->n_probes; k++)
            if (f->probes[k].dns_error) {
                if (!first) ge_ds_cat(&x, " ; ");
                first = false;
                sd_dsfmt(&x, "%s : %s", f->probes[k].host, f->probes[k].dns_error);
            }
        st_dg_set(&c.detail, sd_fmt("%s ; aucun nom résolu (%s)", servers, x.s ? x.s : ""));
        ge_ds_free(&x);
        st_dg_set(&c.cause, st_strdup("serveur de noms injoignable ou mal réglé, ou accès Internet coupé"));
        T(st_dg_check_add(&c, "Vérifier /etc/resolv.conf (ou les DNS distribués par la box)"));
    } else if (nfail) {
        c.level = "warning";
        ge_ds x = {0};
        bool first = true;
        for (size_t k = 0; k < f->n_probes; k++)
            if (f->probes[k].dns_error) {
                if (!first) ge_ds_cat(&x, ", ");
                first = false;
                ge_ds_cat(&x, f->probes[k].host);
            }
        st_dg_set(&c.detail, sd_fmt("%s ; introuvable : %s", servers, x.s ? x.s : ""));
        ge_ds_free(&x);
        st_dg_set(&c.cause, st_strdup("nom de caster mal saisi, ou nom retiré par son exploitant"));
        T(st_dg_check_add(&c, "Vérifier l'adresse du caster (Réglages)"));
    } else {
        c.level = "ok";
        st_dg_set(&c.detail, sd_fmt("%s ; %U nom(s) résolu(s), le plus lent en %U ms", servers,
                                    (unsigned long long)nok, (unsigned long long)worst));
    }
    ge_ds_free(&sv);
    cpush(&v, &c);
    /* Internet */
    T(st_dg_check_init(&c, "internet", "Accès à Internet"));
    if (f->has_internet && f->internet) {
        c.level = "ok";
        st_dg_set(&c.detail, st_strdup("joignable"));
    } else if (f->has_internet) {
        c.level = "critical";
        st_dg_set(&c.detail, st_strdup("aucun caster ni serveur public joignable"));
        st_dg_set(&c.cause,
                  st_strdup("box sans connexion, pare-feu qui bloque les sorties, ou panne de l'opérateur"));
        T(st_dg_check_add(&c, "Vérifier la box (voyant Internet)"));
        T(st_dg_check_add(&c, "Les enregistrements locaux continuent : rien n'est perdu"));
    } else {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("premier essai en cours"));
    }
    cpush(&v, &c);
    /* Casters */
    for (size_t k = 0; k < f->n_probes; k++) {
        const st_dg_probe *p = &f->probes[k];
        char *key = sd_fmt("caster:%s:%U", p->host, (unsigned long long)p->port);
        char *title = sd_fmt("Caster %s", p->name);
        T(key && title && st_dg_check_init(&c, key, title));
        free(key);
        free(title);
        ge_ds state = {0};
        bool first = true, flapping = false;
        for (size_t j = 0; j < f->n_outputs; j++) {
            const st_dg_outview *o = &f->outputs[j];
            if (strcmp(o->host, p->host) || o->port != p->port) continue;
            if (!first) ge_ds_cat(&state, " ; ");
            first = false;
            const char *s = o->state;
            const char *fr = !strcmp(s, "connected")      ? "reliée"
                             : !strcmp(s, "retry")        ? "nouvel essai"
                             : !strcmp(s, "auth_refused") ? "mot de passe refusé"
                             : !strcmp(s, "not_found")    ? "point de montage inconnu"
                             : !strcmp(s, "conflict")     ? "point occupé"
                             : !strcmp(s, "connecting")   ? "connexion…"
                             : !strcmp(s, "waiting_data") ? "attend le récepteur"
                                                          : s;
            sd_dsfmt(&state, "%s %s (%U reconnexion(s) depuis le démarrage", o->chain, fr,
                     (unsigned long long)(o->sessions ? o->sessions - 1 : 0));
            if (o->has_bps) sd_dsfmt(&state, ", envoi %.2f ko/s", o->bps / 1000.0);
            ge_ds_ch(&state, ')');
            if (o->sessions > 20) flapping = true;
        }
        char *target = sd_fmt("%s:%U", p->host, (unsigned long long)p->port);
        if (p->dns_error) {
            c.level = "critical";
            st_dg_set(&c.detail, sd_fmt("%s : %s", target, p->dns_error));
            st_dg_set(&c.cause, st_strdup("nom du caster introuvable"));
        } else if (p->tcp_error) {
            c.level = "critical";
            st_dg_set(&c.detail, sd_fmt("%s injoignable : %s", target, p->tcp_error));
            st_dg_set(&c.cause, st_strdup("caster en panne, port fermé, ou pare-feu qui bloque ce port en sortie"));
            T(st_dg_check_add(&c, "Vérifier l'adresse et le port du caster (Réglages)"));
            T(st_dg_check_add(&c, "Essayer depuis un autre réseau (partage de connexion du téléphone)"));
        } else {
            uint64_t ms = p->has_tcp ? p->tcp_ms : 0;
            c.level = ms > 1000 ? "warning" : "ok";
            st_dg_set(&c.detail, sd_fmt("%s joignable en %U ms", target, (unsigned long long)ms));
            if (ms > 1000)
                st_dg_set(&c.cause,
                          st_strdup("liaison lente ou saturée (Wi-Fi faible, 4G, envoi d'autres données)"));
        }
        free(target);
        if (state.len) st_dg_set(&c.detail, sd_fmt("%s ; %s", c.detail ? c.detail : "", state.s));
        ge_ds_free(&state);
        if (flapping && !strcmp(c.level, "ok")) {
            c.level = "info";
            st_dg_set(&c.cause,
                      st_strdup("nombreuses reconnexions : liaison instable ou caster qui coupe les sources"));
        }
        cpush(&v, &c);
    }
    /* Horloge */
    T(st_dg_check_init(&c, "ntp", "Horloge (NTP)"));
    if (f->has_synced && f->synced) {
        c.level = "ok";
        ge_ds x = {0};
        sd_dsfmt(&x, "synchronisée par %s", f->daemon);
        if (f->has_maxerror) sd_dsfmt(&x, ", erreur maximale %.0f ms", (double)f->maxerror / 1000.0);
        st_dg_set(&c.detail, x.s ? st_ds_take(&x) : nullptr);
        ge_ds_free(&x);
    } else if (f->has_synced) {
        c.level = "warning";
        st_dg_set(&c.detail, sd_fmt("non synchronisée (service : %s)", f->daemon));
        st_dg_set(&c.cause, st_strdup("serveur de temps injoignable (port UDP 123 bloqué), service de temps arrêté, "
                                      "ou pas d'Internet"));
        T(st_dg_check_add(&c, "Sur la machine : timedatectl status"));
    } else {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("non mesurable sous ce système"));
    }
    cpush(&v, &c);
    if (!ok || !v.ok) {
        st_dg_checks_free(v.v, v.n);
        return false;
    }
    *out = v.v;
    *nout = v.n;
    return true;
}
