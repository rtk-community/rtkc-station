/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Commandes de profil de l'exécutable (crates/station/src/lib.rs : `apply_profile` pour
 * --apply-profile et --diff-profile, `restore_profile`/`restore_on`, `receiver_target`,
 * `base_setup`) et doublure u-blox (`simulate_receiver` pour --simulate-ublox,
 * `ubxcfg::Simulator::serve`/`run`), --upgrade-firmware (`upgrade_firmware`) et doublures
 * --simulate-septentrio et --simulate-unicore (`firmware::Simulator`,
 * `firmware_unicore::Simulator`) ; lot A, tranche 2, point 7. Liaison au récepteur : port
 * série (comme serialport 4.10 : exclusif, brut, 8N1, sans contrôle de flux) ou TCP (résolution
 * et messages d'erreur de std::net). */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "cli_int.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>

#include <openssl/crypto.h>

#include "station/st_etats.h"
#include "station/st_firmware_unicore.h"
#include "station/st_resolve.h"
#include "station/st_ubxcfg.h"
#include "../../station/src/st_util.h"
#include "../../station-majour/src/mj_rxlink.h"
#include "../../station-miseenroute/src/sm_util.h"

static const char *model_dbg(st_rx_model m)
{
    switch (m) {
    case ST_RX_UBLOX_X20P: return "UbloxX20p";
    case ST_RX_UBLOX_RAW: return "UbloxRaw";
    case ST_RX_UNICORE_UM980: return "UnicoreUm980";
    case ST_RX_SEPTENTRIO_MOSAIC: return "SeptentrioMosaic";
    }
    return "";
}

static const char *port_dbg(st_rx_port p)
{
    switch (p) {
    case ST_RXP_UART1: return "Uart1";
    case ST_RXP_UART2: return "Uart2";
    case ST_RXP_USB: return "Usb";
    case ST_RXP_USB2: return "Usb2";
    }
    return "";
}

/* Signal d'arrêt reçu par la doublure (relevé ensuite dans st_cli_term_signal). */
static volatile sig_atomic_t g_sig;
static void on_term(int sig) { g_sig = sig; }

/* ---- Liaison ----------------------------------------------------------------------------- */
typedef struct {
    int fd;
} fdlink;

static ssize_t fd_read(void *ctx, uint8_t *b, size_t n, int64_t ms)
{
    fdlink *l = ctx;
    int64_t end = st_rx_now_ms() + ms;
    for (;;) {
        int64_t left = end - st_rx_now_ms();
        if (left < 0) left = 0;
        struct pollfd p = {.fd = l->fd, .events = POLLIN};
        int r = poll(&p, 1, left > INT_MAX ? INT_MAX : (int)left);
        if (r < 0 && errno == EINTR && g_sig) return -2;
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return -1;
        if (r == 0) return -2;
        ssize_t k = read(l->fd, b, n);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        return k;
    }
}

static int fd_write(void *ctx, const uint8_t *p, size_t n)
{
    fdlink *l = ctx;
    while (n) {
        ssize_t k = write(l->fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && errno == EAGAIN) {
            struct pollfd q = {.fd = l->fd, .events = POLLOUT};
            (void)poll(&q, 1, -1);
            continue;
        }
        if (k < 0) return errno;
        if (k == 0) return EPIPE;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

/* `u16::from_str` (signe + accepté). */
static bool parse_u16(const char *s, size_t n, uint16_t *out)
{
    size_t i = 0;
    if (n && s[0] == '+') i = 1;
    if (i == n) return false;
    uint32_t v = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (uint32_t)(s[i] - '0');
        if (v > 65535) return false;
    }
    *out = (uint16_t)v;
    return true;
}

/* `SocketAddr::from_str` : « a.b.c.d:port » ou « [v6]:port ». */
static bool parse_sockaddr(const char *s, struct sockaddr_storage *ss, socklen_t *sl)
{
    size_t n = strlen(s);
    memset(ss, 0, sizeof *ss);
    if (n && s[0] == '[') {
        const char *rb = strchr(s, ']');
        if (!rb || rb[1] != ':') return false;
        char h[INET6_ADDRSTRLEN + 1];
        size_t hn = (size_t)(rb - s - 1);
        if (hn >= sizeof h) return false;
        memcpy(h, s + 1, hn);
        h[hn] = 0;
        uint16_t port;
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)ss;
        if (inet_pton(AF_INET6, h, &a->sin6_addr) != 1 || !parse_u16(rb + 2, strlen(rb + 2), &port)) return false;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons(port);
        *sl = sizeof *a;
        return true;
    }
    const char *c = strrchr(s, ':');
    if (!c) return false;
    char h[32];
    size_t hn = (size_t)(c - s);
    if (hn >= sizeof h) return false;
    memcpy(h, s, hn);
    h[hn] = 0;
    /* Ipv4Addr : quatre nombres décimaux sans zéro de tête. */
    int parts = 0;
    for (const char *p = h; *p;) {
        const char *q = p;
        while (*q >= '0' && *q <= '9') q++;
        if (q == p || q - p > 3 || (q - p > 1 && *p == '0')) return false;
        parts++;
        if (*q == '.') {
            p = q + 1;
            if (!*p) return false;
        } else if (*q) {
            return false;
        } else {
            p = q;
        }
    }
    uint16_t port;
    struct sockaddr_in *a = (struct sockaddr_in *)ss;
    if (parts != 4 || inet_pton(AF_INET, h, &a->sin_addr) != 1 || !parse_u16(c + 1, strlen(c + 1), &port)) return false;
    a->sin_family = AF_INET;
    a->sin_port = htons(port);
    *sl = sizeof *a;
    return true;
}

/* « hôte:port » : 1 adresse en chiffres (one), 0 nom à résoudre (*host, à libérer, et *port), ou -1 et e. */
static int split_target(const char *s, struct sockaddr_storage *one, socklen_t *onel, char **host, uint16_t *port,
                        st_err *e)
{
    if (parse_sockaddr(s, one, onel)) return 1;
    const char *c = strrchr(s, ':');
    if (!c) {
        st_err_set(e, "invalid socket address");
        return -1;
    }
    if (!parse_u16(c + 1, strlen(c + 1), port)) {
        st_err_set(e, "invalid port value");
        return -1;
    }
    *host = st_strndup(s, (size_t)(c - s));
    if (!*host) {
        st_err_set(e, "mémoire épuisée");
        return -1;
    }
    return 0;
}

/* Adresses de `to_socket_addrs(&str)` (tokio) : 0, ou -1 et e (texte de std::io::Error). Attend le
 * serveur de noms : commandes seulement, jamais la boucle ni un fil que la boucle attend. */
static int resolve(const char *s, struct addrinfo **res, struct sockaddr_storage *one, socklen_t *onel, st_err *e)
{
    *res = nullptr;
    char *host = nullptr;
    uint16_t port = 0;
    int k = split_target(s, one, onel, &host, &port, e);
    if (k != 0) return k;
    char ps[8];
    snprintf(ps, sizeof ps, "%u", port);
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM};
    int r = getaddrinfo(host, ps, &hints, res);
    free(host);
    if (r == EAI_SYSTEM) {
        st_err_io(e, errno);
        return -1;
    }
    if (r) {
        st_err_set(e, "failed to lookup address information: %s", gai_strerror(r));
        return -1;
    }
    return 0;
}

static int tcp_connect(const char *target, int *fd, st_err *e)
{
    struct addrinfo *res;
    struct sockaddr_storage one;
    socklen_t onel = 0;
    int r = resolve(target, &res, &one, &onel, e);
    if (r < 0) return -1;
    int last = 0;
    if (r == 1) {
        int s = socket(one.ss_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (s < 0) {
            st_err_io(e, errno);
            return -1;
        }
        if (connect(s, (struct sockaddr *)&one, onel) == 0) {
            *fd = s;
            return 0;
        }
        last = errno;
        close(s);
    } else {
        for (struct addrinfo *a = res; a; a = a->ai_next) {
            int s = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (s < 0) {
                last = errno;
                continue;
            }
            if (connect(s, a->ai_addr, a->ai_addrlen) == 0) {
                freeaddrinfo(res);
                *fd = s;
                return 0;
            }
            last = errno;
            close(s);
        }
        freeaddrinfo(res);
        if (!last) {
            st_err_set(e, "could not resolve to any address");
            return -1;
        }
    }
    st_err_io(e, last);
    return -1;
}

#ifdef __linux__
/* struct termios2 du noyau (asm-generic) : débit quelconque (BOTHER), comme serialport. */
struct k_termios2 {
    unsigned int c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_line, c_cc[19];
    unsigned int c_ispeed, c_ospeed;
};
#define K_TCGETS2 _IOR('T', 0x2A, struct k_termios2)
#define K_TCSETS2 _IOW('T', 0x2B, struct k_termios2)
#define K_CBAUD 0010017u
#define K_CIBAUD 002003600000u
#define K_BOTHER 0010000u
#endif

/* Texte de nix::Errno::desc (nix 0.26, celui de serialport), qui diffère parfois de strerror. */
static const char *nix_desc(int err)
{
    switch (err) {
#include "st_nixdesc.inc"
    default: return "Unknown errno";
    }
}

static void nix_err(st_err *e, int err) { st_err_set(e, "%s", nix_desc(err)); }

/* `open_serial(device, baud)` : comme serialport::TTYPort::open (puis mio-serial). */
static int serial_open(const char *dev, uint32_t baud, int *out, st_err *e)
{
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        nix_err(e, errno);
        return -1;
    }
    if (ioctl(fd, TIOCEXCL) < 0) {
        nix_err(e, errno);
        close(fd);
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        if (errno == EWOULDBLOCK)
            st_err_set(e, "Unable to acquire exclusive lock on serial port");
        else
            nix_err(e, errno);
        close(fd);
        return -1;
    }
    struct termios t, back;
    if (tcgetattr(fd, &t) < 0) {
        nix_err(e, errno);
        close(fd);
        return -1;
    }
    t.c_cflag |= CREAD | CLOCAL;
    cfmakeraw(&t);
    if (tcsetattr(fd, TCSANOW, &t) < 0 || tcgetattr(fd, &back) < 0) {
        nix_err(e, errno);
        close(fd);
        return -1;
    }
    if (back.c_iflag != t.c_iflag || back.c_oflag != t.c_oflag || back.c_lflag != t.c_lflag ||
        back.c_cflag != t.c_cflag) {
        st_err_set(e, "Settings did not apply correctly");
        close(fd);
        return -1;
    }
    if (fcntl(fd, F_SETFL, 0) < 0) {
        nix_err(e, errno);
        close(fd);
        return -1;
    }
#ifdef __linux__
    struct k_termios2 k;
    if (ioctl(fd, K_TCGETS2, &k) < 0) {
        nix_err(e, errno);
        close(fd);
        return -1;
    }
    k.c_cflag &= ~(unsigned)(PARENB | PARODD);
    k.c_iflag &= ~(unsigned)INPCK;
    k.c_iflag |= IGNPAR;
    k.c_cflag &= ~(unsigned)CRTSCTS;
    k.c_iflag &= ~(unsigned)(IXON | IXOFF | IXANY);
    k.c_cflag &= ~(unsigned)CSIZE;
    k.c_cflag |= CS8;
    k.c_cflag &= ~(unsigned)CSTOPB;
    k.c_cflag &= ~(K_CBAUD | K_CIBAUD);
    k.c_cflag |= K_BOTHER;
    k.c_ispeed = k.c_ospeed = baud;
    if (ioctl(fd, K_TCSETS2, &k) < 0) {
        nix_err(e, errno);
        close(fd);
        return -1;
    }
#else
    (void)baud;
#endif
    if (baud > 0) {
        int dtr = TIOCM_DTR;
        (void)ioctl(fd, TIOCMBIS, &dtr);
    }
    *out = fd;
    return 0;
}

/* ---- Liaisons de l'assistant (setup.rs : `open`, `open_rw`) -------------------------------- */
int st_rx_serial_open(const char *dev, uint32_t baud, int *fd, st_err *e) { return serial_open(dev, baud, fd, e); }

/* Une adresse : 0 relié, 1 refus (*err), 2 délai dépassé, 3 arrêt demandé. */
static int connect_one(const struct sockaddr *sa, socklen_t sl, int64_t end, int cancel_fd, int *fd, int *err)
{
    int s = socket(sa->sa_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) {
        *err = errno;
        return 1;
    }
    if (connect(s, sa, sl) < 0) {
        if (errno != EINPROGRESS) {
            *err = errno;
            close(s);
            return 1;
        }
        for (;;) {
            int64_t left = end - st_rx_now_ms();
            if (left <= 0) {
                close(s);
                return 2;
            }
            struct pollfd p[2] = {{.fd = s, .events = POLLOUT}, {.fd = cancel_fd, .events = POLLIN}};
            int r = poll(p, cancel_fd >= 0 ? 2 : 1, left > INT_MAX ? INT_MAX : (int)left);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) {
                *err = errno;
                close(s);
                return 1;
            }
            if (cancel_fd >= 0 && p[1].revents) {
                close(s);
                return 3;
            }
            if (r > 0 && p[0].revents) break;
        }
        int so = 0;
        socklen_t ol = sizeof so;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so, &ol) < 0) so = errno;
        if (so) {
            *err = so;
            close(s);
            return 1;
        }
    }
    int fl = fcntl(s, F_GETFL);
    if (fl >= 0) (void)fcntl(s, F_SETFL, fl & ~O_NONBLOCK);
    *fd = s;
    return 0;
}

int st_rx_tcp_open(const char *target, int64_t timeout_ms, int cancel_fd, int *fd, st_err *e)
{
    int64_t end = st_rx_now_ms() + timeout_ms;
    st_addrs ad = {.n = 1};
    char *host = nullptr, *why = nullptr;
    uint16_t port = 0;
    int r = split_target(target, &ad.a[0], &ad.l[0], &host, &port, e);
    if (r < 0) return -1;
    if (r == 0) {
        /* Le délai et l'arrêt valent aussi pour la résolution : la boucle attend parfois la fin de ce fil. */
        r = st_resolve_wait(host, port, timeout_ms, cancel_fd, &ad, &why);
        free(host);
        if (r == -1) st_err_set(e, "%s", why ? why : "mémoire épuisée");
        free(why);
        if (r < 0) return r;
    }
    /* Délai partagé : une adresse muette laisse à la suivante le temps de répondre. */
    int last = 0, k = 1;
    for (size_t i = 0; i < ad.n && (k == 1 || k == 2); i++) {
        int64_t t = st_rx_now_ms(), reste = end > t ? end - t : 0;
        int64_t fin = t + st_addrs_part_ms(ad.n, i, timeout_ms, reste);
        k = connect_one((struct sockaddr *)&ad.a[i], ad.l[i], fin < end ? fin : end, cancel_fd, fd, &last);
    }
    if (k == 1 && !last) {
        st_err_set(e, "could not resolve to any address");
        return -1;
    }
    if (k == 0) return 0;
    if (k >= 2) return -2;
    st_err_io(e, last);
    return -1;
}

/* ---- base_setup, receiver_target --------------------------------------------------------- */
static uint32_t SYSTEMS[] = {'G', 'R', 'E', 'C'};

static int base_setup(const st_cli_args *a, st_base_setup *s, st_err *e)
{
    *s = (st_base_setup){.port = ST_RXP_UART2,
                         .rate_hz = 1,
                         .msm = 7,
                         .systems = SYSTEMS,
                         .n_systems = 4,
                         .survey_s = 300,
                         .position_every_s = 10,
                         .ephemeris_every_s = 10,
                         .persist = a->persist};
    ge_ds m = {0};
    if (a->port && st_rx_port_parse(a->port, &s->port, &m)) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        return -1;
    }
    struct stat sb;
    if (stat(a->config, &sb) == 0) {
        st_config c;
        if (config_load_cli(a->config, &c, e)) return -1;
        if (c.n_pipelines && c.pipelines[0].has_station)
            s->has_ecef = st_station_position_ecef(&c.pipelines[0].station, s->ecef);
        st_config_free(&c);
    }
    return 0;
}

/* `receiver_target` : chemin ou adresse possédés dans *target. */
/* `match devices.as_slice()` : aucun, ou un seul chemin absolu. */
static int one_device(const st_cli_args *a, const char *what, const char **dev, st_err *e)
{
    *dev = nullptr;
    if (a->n_devices == 0) return 0;
    if (a->n_devices == 1 && a->devices[0][0] == '/') {
        *dev = a->devices[0];
        return 0;
    }
    st_err_set(e, "%s : un seul --device, chemin /dev/…", what);
    return -1;
}

static int receiver_target(const st_cli_args *a, const char *device, char **target, st_err *e)
{
    *target = nullptr;
    if (device && a->tcp) {
        st_err_set(e, "--device ou --tcp, pas les deux");
        return -1;
    }
    if (device || a->tcp) {
        *target = strdup(device ? device : a->tcp);
    } else {
        st_config c;
        if (config_load_cli(a->config, &c, e)) return -1;
        if (c.n_pipelines)
            for (size_t i = 0; i < c.pipelines[0].n_inputs && !*target; i++)
                if (c.pipelines[0].inputs[i].kind == ST_IN_SERIAL)
                    *target = strdup(c.pipelines[0].inputs[i].device ? c.pipelines[0].inputs[i].device : "");
        st_config_free(&c);
        if (!*target) {
            st_err_set(e, "aucun port série : --device /dev/serial/by-id/… ou --tcp hôte:port");
            return -1;
        }
    }
    if (!*target) {
        st_err_set(e, "mémoire épuisée");
        return -1;
    }
    if (!a->tcp) {
        ge_ds who = {0};
        st_rx_holders(*target, &who);
        if (who.len) {
            if (!a->force) {
                st_err_set(e, "%s est ouvert par %s : arrêter ce programme d'abord (ou --force)", *target, who.s);
                ge_ds_free(&who);
                free(*target);
                *target = nullptr;
                return -1;
            }
            fprintf(stderr, "attention : %s est aussi ouvert par %s\n", *target, who.s);
        }
        ge_ds_free(&who);
    }
    return 0;
}

static int open_link(const st_cli_args *a, const char *target, int *fd, st_err *e)
{
    signal(SIGPIPE, SIG_IGN);
    return a->tcp ? tcp_connect(target, fd, e) : serial_open(target, a->baud, fd, e);
}

/* ---- diff (VALGET) ------------------------------------------------------------------------ */
typedef struct {
    st_rxlink *io;
    int64_t timeout_ms;
    int err;
} xctx;

static uint8_t *exchange(void *ctx, const uint8_t *req, size_t n, size_t *rn)
{
    xctx *x = ctx;
    *rn = 0;
    if (x->err) return nullptr;
    int w = st_rx_write(x->io, req, n);
    if (w) {
        x->err = w;
        return nullptr;
    }
    int64_t t0 = st_rx_now_ms();
    uint8_t *rx = nullptr, buf[4096];
    size_t len = 0;
    for (;;) {
        if (len) {
            st_ubx_kv *v = nullptr;
            size_t nv = 0;
            st_seen s = st_ubx_find_valget_reply(rx, len, &v, &nv);
            free(v);
            if (s != ST_SEEN_NONE) {
                *rn = len;
                return rx;
            }
        }
        int64_t left = x->timeout_ms - (st_rx_now_ms() - t0);
        if (left <= 0) break;
        ssize_t k = st_rx_read(x->io, buf, sizeof buf, left);
        if (k == 0 || k == -2) break;
        if (k < 0) {
            x->err = errno ? errno : EIO;
            break;
        }
        uint8_t *nr = realloc(rx, len + (size_t)k);
        if (!nr) {
            x->err = ENOMEM;
            break;
        }
        rx = nr;
        memcpy(rx + len, buf, (size_t)k);
        len += (size_t)k;
        if (len > (size_t)1 << 16) {
            size_t keep = (size_t)1 << 15;
            memmove(rx, rx + len - keep, keep);
            len = keep;
        }
    }
    free(rx);
    return nullptr;
}

int st_rx_run_diff(st_rxlink *io, uint8_t *const *frames, const size_t *lens, size_t nf, st_ubx_diff *d,
                    st_err *e)
{
    xctx x = {.io = io, .timeout_ms = 3000};
    ge_ds m = {0};
    int r = st_ubx_diff_run((const uint8_t *const *)frames, lens, nf, exchange, &x, d, &m);
    if (x.err) {
        if (!r) st_ubx_diff_free(d);
        st_err_io(e, x.err);
        ge_ds_free(&m);
        return -1;
    }
    if (r) {
        st_err_set(e, "%s", m.s ? m.s : "");
        ge_ds_free(&m);
        return -1;
    }
    ge_ds_free(&m);
    return 0;
}

static void eprint_render(const st_ubx_diff *d)
{
    ge_ds t = {0};
    st_ubx_render(&t, d);
    fprintf(stderr, "%.*s", (int)t.len, t.s ? t.s : "");
    ge_ds_free(&t);
}

/* `std::io::stdin().read_line` puis `trim() == "oui"` : 1 oui, 0 non, -1 et e. */
static int ask_yes(st_err *e)
{
    fflush(stdout);
    ge_ds l = {0};
    for (;;) {
        char c;
        ssize_t k = read(0, &c, 1);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) {
            st_err_io(e, errno);
            ge_ds_free(&l);
            return -1;
        }
        if (k == 0) break;
        ge_ds_ch(&l, c);
        if (c == '\n') break;
    }
    if (!ge_utf8_valid(l.s ? l.s : "", l.len)) {
        st_err_set(e, "stream did not contain valid UTF-8");
        ge_ds_free(&l);
        return -1;
    }
    bool yes = ge_sv_eq(ge_sv_trim(ge_sv_of(l.s ? l.s : "", l.len)), "oui");
    ge_ds_free(&l);
    return yes;
}

static void utc_now(ge_ds *d, const char *fmt)
{
    time_t t = time(nullptr);
    struct tm tm;
    gmtime_r(&t, &tm);
    char b[64];
    strftime(b, sizeof b, fmt, &tm);
    ge_ds_cat(d, b);
}

static void print_steps(const st_rxreport *r, bool restore)
{
    for (size_t i = 0; i < r->n_steps; i++) {
        const st_rxstep *s = &r->steps[i];
        const char *c = s->command.s ? s->command.s : "";
        const char *t = s->detail.s ? s->detail.s : "";
        if (restore) {
            if (s->reply == ST_REPLY_ACK)
                printf("  ✓ %2zu. VALSET accusé (%llu ms)\n", s->index + 1, (unsigned long long)s->ms);
            else if (s->reply == ST_REPLY_REFUSED)
                printf("  ✗ %2zu. VALSET refusé (%s)\n", s->index + 1, t);
            else
                printf("  ✗ %2zu. VALSET sans accusé\n", s->index + 1);
        } else {
            if (s->reply == ST_REPLY_ACK)
                printf("  ✓ %2zu. %s (%llu ms)\n", s->index + 1, c, (unsigned long long)s->ms);
            else if (s->reply == ST_REPLY_REFUSED)
                printf("  ✗ %2zu. %s : refusée (%s)\n", s->index + 1, c, t);
            else
                printf("  ✗ %2zu. %s : pas d'accusé\n", s->index + 1, c);
        }
    }
}

/* Sauvegarde (`Backup::save(dir)`) : écart voulu, un lien posé à ce nom n'est pas suivi. */
int st_rx_backup_save(const st_ubx_backup *b, const char *dir, ge_ds *path, st_err *e)
{
    ge_ds name = {0}, json = {0};
    ge_ds_cat(&name, "ubx-config-avant-");
    utc_now(&name, "%Y%m%dT%H%M%SZ");
    ge_ds_cat(&name, ".json");
    st_rs_join(path, dir, name.s);
    ge_ds_free(&name);
    st_ubx_backup_json(&json, b);
    int fd = open(path->s, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0666);
    int r = 0;
    if (fd < 0) {
        st_err_io(e, errno);
        r = -1;
    } else {
        fdlink l = {fd};
        int w = fd_write(&l, (const uint8_t *)(json.s ? json.s : ""), json.len);
        if (close(fd) < 0 && !w) w = errno;
        if (w) {
            st_err_io(e, w);
            r = -1;
        }
    }
    ge_ds_free(&json);
    return r;
}

/* Sauvegarde à côté de la configuration (`config.parent()`, sinon « . »). */
static int backup_save(const st_ubx_backup *b, const char *config, ge_ds *path, st_err *e)
{
    ge_ds dir = {0};
    if (!st_rs_parent(config, &dir)) ge_ds_cat(&dir, ".");
    int r = st_rx_backup_save(b, dir.s ? dir.s : "", path, e);
    ge_ds_free(&dir);
    return r;
}

/* ---- --apply-profile, --diff-profile ------------------------------------------------------ */
int st_cli_apply_profile(const st_cli_args *a, bool diff_only, st_err *e)
{
    st_rx_model model;
    ge_ds m = {0};
    const char *device;
    if (one_device(a, "--apply-profile", &device, e)) return -1;
    if (st_rx_model_parse(diff_only ? a->diff_model : a->apply_model, &model, &m)) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        return -1;
    }
    st_base_setup s;
    if (base_setup(a, &s, e)) return -1;
    ge_ds dir = {0};
    if (!st_rs_parent(a->config, &dir)) ge_ds_cat(&dir, ".");
    st_rxlogin login = {0};
    int lr = st_rxlogin_load(&login, dir.s ? dir.s : "", &m);
    if (lr < 0) {
        /* `Self::parse(&text).with_context(|| p.display())` : le chemin, puis la cause. */
        ge_ds lp = {0};
        st_rs_join(&lp, dir.s ? dir.s : "", "secrets/septentrio-login");
        const char *alt = m.s ? m.s : "";
        if (lp.s && !strncmp(alt, lp.s, lp.len) && alt[lp.len] == ':' && alt[lp.len + 1] == ' ') {
            st_err_from_alt(e, alt + lp.len + 2);
            st_err_context(e, "%s", lp.s);
        } else {
            st_err_from_alt(e, alt);
        }
        ge_ds_free(&lp);
        ge_ds_free(&dir);
        ge_ds_free(&m);
        return -1;
    }
    ge_ds_free(&dir);
    st_rxcmds cmds = {0};
    char *target = nullptr;
    int fd = -1, rc = -1;
    st_ubx_diff d = {0};
    bool have_diff = false, have_backup = false;
    st_ubx_backup backup = {0};
    uint8_t **frames = nullptr;
    size_t *lens = nullptr, nf = 0;
    st_rxreport rep = {0};
    if (st_rx_commands(model, &s, lr == 1 ? &login : nullptr, &cmds, &m)) {
        st_err_from_alt(e, m.s ? m.s : "");
        goto out;
    }
    if (receiver_target(a, device, &target, e)) goto out;
    if (open_link(a, target, &fd, e)) goto out;
    fdlink link = {fd};
    st_rxlink_ms lm;
    st_rxlink_ms_init(&lm, &link, fd_read, fd_write);
    st_rxlink *io = &lm.link;
    if (st_rx_model_is_ublox(model)) {
        frames = calloc(cmds.n + 1, sizeof *frames);
        lens = calloc(cmds.n + 1, sizeof *lens);
        if (!frames || !lens) goto out;
        for (size_t i = 0; i < cmds.n; i++)
            if (cmds.v[i].kind == ST_RXCMD_UBX) {
                frames[nf] = (uint8_t *)cmds.v[i].text.s;
                lens[nf++] = cmds.v[i].text.len;
            }
        if (st_rx_run_diff(io, frames, lens, nf, &d, e)) goto out;
        have_diff = true;
        fprintf(stderr, "# configuration en vigueur du récepteur (VALGET) et profil :\n");
        eprint_render(&d);
        if (diff_only) {
            if (d.changed > 0) {
                rc = 3;
                goto out;
            }
            printf("le récepteur est déjà conforme au profil\n");
            rc = 0;
            goto out;
        }
        if (d.changed == 0 && d.n_unknown == 0 && !a->persist) {
            printf("le récepteur est déjà conforme au profil : rien à envoyer\n");
            rc = 0;
            goto out;
        }
        ge_ds at = {0};
        utc_now(&at, "%Y-%m-%dT%H:%M:%SZ");
        have_backup = st_ubx_backup_from_diff(&d, target, at.s, &backup);
        ge_ds_free(&at);
        if (!have_backup) goto out;
    } else if (diff_only) {
        st_err_set(e, "--diff-profile : aperçu disponible pour u-blox seulement (Unicore et Septentrio : relire la "
                      "configuration avec CONFIG ou lstConfigFile)");
        goto out;
    }
    char baud[32] = "";
    if (!a->tcp) snprintf(baud, sizeof baud, " (%u bauds)", a->baud);
    fprintf(stderr, "# profil %s vers %s%s, port du récepteur %s, %s, %s\n", model_dbg(model), target, baud,
            port_dbg(s.port), s.has_ecef ? "position déclarée" : "levé automatique de 300 s",
            a->persist ? "configuration GRAVÉE à la fin" : "rien n'est gravé : couper l'alimentation défait l'essai");
    for (size_t i = 0; i < cmds.n; i++) {
        ge_ds l = {0};
        st_rxcmd_label(&cmds.v[i], &l);
        fprintf(stderr, "  %2zu. %.*s\n", i + 1, (int)l.len, l.s ? l.s : "");
        ge_ds_free(&l);
    }
    fprintf(stderr, "# clés et commandes marquées « à confirmer » dans la documentation : premier essai en "
                    "présence du propriétaire\n");
    if (!a->yes) {
        fprintf(stderr, "Taper oui pour envoyer ces %zu commandes au récepteur : ", cmds.n);
        int y = ask_yes(e);
        if (y < 0) goto out;
        if (!y) {
            fprintf(stderr, "abandon : rien n'a été envoyé\n");
            rc = 2;
            goto out;
        }
    }
    if (have_backup) {
        ge_ds p = {0};
        if (backup_save(&backup, a->config, &p, e)) {
            ge_ds_free(&p);
            goto out;
        }
        printf("configuration en vigueur sauvegardée : %s (retour arrière : --restore-profile %s)\n", p.s, p.s);
        ge_ds_free(&p);
    }
    uint16_t expected[64];
    size_t ne = st_rx_expected_for(model, &s, expected);
    fflush(stdout);
    int err = 0;
    if (st_rx_apply(io, model, cmds.v, cmds.n, expected, ne, 1500, 12000, &rep, &err)) {
        st_err_io(e, err);
        goto out;
    }
    print_steps(&rep, false);
    if (!rep.completed) {
        printf("envoi arrêté : %zu commande(s) non envoyée(s)%s\n", cmds.n - rep.n_steps,
               a->persist ? "" : " ; couper l'alimentation du récepteur rétablit sa configuration");
        rc = 4;
        goto out;
    }
    if (rep.has_verification) {
        printf("sortie lue %.0f s : %zu trames RTCM 3 (", rep.seconds, rep.frames);
        bool first = true;
        for (size_t t = 0; t < 4096; t++)
            if (rep.types[t]) {
                printf("%s%zu×%zu", first ? "" : " ", t, rep.types[t]);
                first = false;
            }
        printf(")\n");
        if (model == ST_RX_UBLOX_RAW) {
            printf("données brutes : %zu mesures RXM-RAWX, %zu trames de navigation RXM-SFRBX%s\n", rep.rawx, rep.sfrbx,
                   rep.sfrbx == 0 ? " (sans elles, pas d'éphémérides converties)" : "");
            if (!rep.ok) {
                printf("aucune mesure RXM-RAWX lue : sortie brute absente\n");
                rc = 5;
                goto out;
            }
        }
        if (!rep.ok) {
            printf("messages attendus absents : [");
            for (size_t i = 0; i < rep.n_missing; i++) printf("%s%u", i ? ", " : "", rep.missing[i]);
            printf("]\n");
            rc = 5;
            goto out;
        }
    }
    printf("profil appliqué et vérifié\n");
    rc = 0;
out:
    st_rxreport_free(&rep);
    if (have_backup) st_ubx_backup_free(&backup);
    if (have_diff) st_ubx_diff_free(&d);
    free(frames);
    free(lens);
    if (fd >= 0) close(fd);
    free(target);
    st_rxcmds_free(&cmds);
    if (lr == 1) st_rxlogin_free(&login);
    ge_ds_free(&m);
    if (rc < 0 && !e->msg.len && !e->n) st_err_set(e, "mémoire épuisée");
    return rc;
}

/* ---- --restore-profile -------------------------------------------------------------------- */
int st_rx_read_all(const char *path, ge_ds *out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    struct stat sb;
    if (fstat(fd, &sb) == 0 && S_ISDIR(sb.st_mode)) {
        close(fd);
        return EISDIR;
    }
    char b[65536];
    for (;;) {
        ssize_t k = read(fd, b, sizeof b);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) {
            int er = errno;
            close(fd);
            return er;
        }
        if (k == 0) break;
        ge_ds_catn(out, b, (size_t)k);
    }
    close(fd);
    return 0;
}

int st_cli_restore_profile(const st_cli_args *a, st_err *e)
{
    ge_ds text = {0}, m = {0};
    const char *device;
    if (one_device(a, "--restore-profile", &device, e)) return -1;
    int r = st_rx_read_all(a->restore, &text);
    if (r) {
        ge_ds_free(&text);
        st_err_io(e, r);
        return -1;
    }
    st_ubx_backup b;
    int lr = st_ubx_backup_load(text.s ? text.s : "", text.len, a->restore, &b, &m);
    ge_ds_free(&text);
    if (lr == -2) {
        /* Écart voulu : le texte de serde_json (ligne, colonne) n'est pas reproduit. */
        st_err_set(e, "%s : sauvegarde illisible (JSON)", a->restore);
        ge_ds_free(&m);
        return -1;
    }
    if (lr) {
        st_err_set(e, "%s", m.s ? m.s : "");
        ge_ds_free(&m);
        return -1;
    }
    char *target = nullptr;
    int fd = -1, rc = -1;
    uint8_t **frames = nullptr;
    size_t *lens = nullptr, nf = 0;
    st_ubx_diff d = {0}, after = {0};
    bool have_d = false, have_after = false;
    st_rxreport rep = {0};
    st_rxcmds cmds = {0};
    if (receiver_target(a, device, &target, e)) goto out;
    fprintf(stderr, "# retour arrière u-blox : %zu valeurs sauvegardées le %s (%s), vers %s ; %s\n", b.n, b.at_utc,
            b.device, target,
            a->persist ? "valeurs GRAVÉES"
                       : "couche RAM seulement (couper l'alimentation revient à la configuration gravée)");
    if (!st_ubx_valset_frames(b.values, b.n, a->persist, &frames, &lens, &nf)) goto out;
    if (open_link(a, target, &fd, e)) goto out;
    fdlink link = {fd};
    st_rxlink_ms lm;
    st_rxlink_ms_init(&lm, &link, fd_read, fd_write);
    st_rxlink *io = &lm.link;
    if (st_rx_run_diff(io, frames, lens, nf, &d, e)) goto out;
    have_d = true;
    fprintf(stderr, "# configuration en vigueur (VALGET) et valeurs sauvegardées :\n");
    eprint_render(&d);
    if (d.changed == 0) {
        printf("le récepteur porte déjà les valeurs sauvegardées : rien à envoyer\n");
        rc = 0;
        goto out;
    }
    if (!a->yes) {
        fprintf(stderr, "Taper oui pour renvoyer ces %zu valeurs au récepteur : ", d.n_lines);
        int y = ask_yes(e);
        if (y < 0) goto out;
        if (!y) {
            fprintf(stderr, "abandon : rien n'a été envoyé\n");
            rc = 2;
            goto out;
        }
    }
    cmds.v = calloc(nf + 1, sizeof *cmds.v);
    if (!cmds.v) goto out;
    for (size_t i = 0; i < nf; i++) {
        cmds.v[i].kind = ST_RXCMD_UBX;
        ge_ds_catn(&cmds.v[i].text, (const char *)frames[i], lens[i]);
        cmds.n++;
    }
    int err = 0;
    fflush(stdout);
    if (st_rx_apply(io, ST_RX_UBLOX_X20P, cmds.v, cmds.n, nullptr, 0, 1500, 0, &rep, &err)) {
        st_err_io(e, err);
        goto out;
    }
    print_steps(&rep, true);
    if (!rep.completed) {
        printf("retour arrière arrêté\n");
        rc = 4;
        goto out;
    }
    if (st_rx_run_diff(io, frames, lens, nf, &after, e)) goto out;
    have_after = true;
    if (after.changed != 0) {
        eprint_render(&after);
        printf("valeurs relues différentes des valeurs sauvegardées\n");
        rc = 5;
        goto out;
    }
    printf("retour arrière fait : %zu valeurs relues conformes\n", after.n_lines);
    rc = 0;
out:
    st_rxcmds_free(&cmds);
    st_rxreport_free(&rep);
    if (have_d) st_ubx_diff_free(&d);
    if (have_after) st_ubx_diff_free(&after);
    for (size_t i = 0; i < nf; i++) free(frames[i]);
    free(frames);
    free(lens);
    if (fd >= 0) close(fd);
    free(target);
    st_ubx_backup_free(&b);
    ge_ds_free(&m);
    if (rc < 0 && !e->msg.len && !e->n) st_err_set(e, "mémoire épuisée");
    return rc;
}

/* ---- --simulate-ublox --------------------------------------------------------------------- */
static void fletcher(const uint8_t *p, size_t n, uint8_t *a, uint8_t *b)
{
    *a = *b = 0;
    for (size_t i = 0; i < n; i++) {
        *a = (uint8_t)(*a + p[i]);
        *b = (uint8_t)(*b + *a);
    }
}

/* Défaut du Rust reproduit (Simulator::run, ubxcfg.rs:541 et 560) : une trame VALGET ou VALSET
 * valable de moins de 4 octets utiles fait paniquer la doublure (`p[4..]`), donc tout le
 * programme (code 101). Le C écrit le même message, libère tout et rend 101. */
static void sim_panic(bool valget, size_t len)
{
    fflush(stdout);
    fprintf(stderr,
            "\nthread 'main' (%ld) panicked at crates/station-core/src/ubxcfg.rs:%s:\n"
            "range start index 4 out of range for slice of length %zu\n"
            "note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace\n",
            (long)getpid(), valget ? "541:47" : "560:51", len);
}

/* Une trame de tête du tampon (`Simulator::run`) : 0 il faut plus d'octets, 1 trame traitée
 * (réponses dans *out), 2 panique du Rust (VALGET ou VALSET de moins de 4 octets utiles). */
int st_cli_sim_next(st_ubx_sim *s, uint8_t *rx, size_t *rn, uint8_t **out, size_t *on, bool *valget, size_t *plen)
{
    *out = nullptr;
    *on = 0;
    size_t start = SIZE_MAX;
    for (size_t i = 0; i + 1 < *rn; i++)
        if (rx[i] == 0xB5 && rx[i + 1] == 0x62) {
            start = i;
            break;
        }
    if (start == SIZE_MAX) {
        *rn = 0;
        return 0;
    }
    memmove(rx, rx + start, *rn - start);
    *rn -= start;
    if (*rn < 8) return 0;
    size_t len = (size_t)rx[4] | (size_t)rx[5] << 8;
    if (*rn < 8 + len) return 0;
    uint8_t a, b;
    fletcher(rx + 2, len + 4, &a, &b);
    bool ok = a == rx[6 + len] && b == rx[7 + len];
    if (ok && rx[2] == 0x06 && (rx[3] == 0x8B || rx[3] == 0x8A) && len < 4) {
        *valget = rx[3] == 0x8B;
        *plen = len;
        return 2;
    }
    if (ok) *out = st_ubx_sim_handle(s, rx, 8 + len, on);
    memmove(rx, rx + 8 + len, *rn - 8 - len);
    *rn -= 8 + len;
    return 1;
}

/* Une connexion (`Simulator::run`) : 0 fin, -101 panique, sinon errno. */
static int sim_run(st_ubx_sim *s, int fd)
{
    uint8_t buf[4096];
    uint8_t *rx = nullptr;
    size_t rn = 0;
    int ret = 0;
    fdlink link = {fd};
    for (;;) {
        ssize_t k = fd_read(&link, buf, sizeof buf, 1000);
        if (g_sig) break;
        if (k == -2) {
            size_t on = 0;
            uint8_t *o = st_ubx_sim_tick(s, &on);
            int w = o && on ? fd_write(&link, o, on) : 0;
            free(o);
            if (w) {
                ret = w;
                break;
            }
            continue;
        }
        if (k < 0) {
            ret = errno ? errno : EIO;
            break;
        }
        if (k == 0) break;
        uint8_t *nr = realloc(rx, rn + (size_t)k);
        if (!nr) {
            ret = ENOMEM;
            break;
        }
        rx = nr;
        memcpy(rx + rn, buf, (size_t)k);
        rn += (size_t)k;
        for (;;) {
            uint8_t *o = nullptr;
            size_t on = 0, plen = 0;
            bool valget = false;
            int f = st_cli_sim_next(s, rx, &rn, &o, &on, &valget, &plen);
            if (f == 2) {
                sim_panic(valget, plen);
                ret = -101;
                break;
            }
            int w = o && on ? fd_write(&link, o, on) : 0;
            free(o);
            if (w) {
                ret = w;
                break;
            }
            if (f == 0) break;
        }
        if (ret) break;
    }
    free(rx);
    return ret;
}


int st_cli_simulate_ublox(const char *addr, st_err *e)
{
    fprintf(stderr, "doublure u-blox sur %s : configuration vide, VALGET/VALSET\n", addr);
    signal(SIGPIPE, SIG_IGN);
    struct addrinfo *res;
    struct sockaddr_storage one;
    socklen_t onel = 0;
    int r = resolve(addr, &res, &one, &onel, e);
    if (r < 0) return -1;
    int l = -1, last = 0;
    for (struct addrinfo *a = r == 1 ? nullptr : res;; a = a->ai_next) {
        const struct sockaddr *sa = r == 1 ? (const struct sockaddr *)&one : a ? a->ai_addr : nullptr;
        if (!sa) break;
        socklen_t sl = r == 1 ? onel : a->ai_addrlen;
        int s = socket(sa->sa_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        int on = 1;
        if (s >= 0 && setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) == 0 && bind(s, sa, sl) == 0 &&
            listen(s, 1024) == 0) {
            l = s;
            break;
        }
        last = errno;
        if (s >= 0) close(s);
        if (r == 1) break;
    }
    if (r == 0) freeaddrinfo(res);
    if (l < 0) {
        if (last)
            st_err_io(e, last);
        else
            st_err_set(e, "could not resolve to any address");
        return -1;
    }
    /* SIGTERM, SIGINT : tout est libéré, puis le signal est relevé par st_cli_main (le Rust
     * meurt du signal). */
    struct sigaction sa = {.sa_handler = on_term};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    st_ubx_sim sim = {0};
    int rc = -1;
    while (!g_sig) {
        int c = accept(l, nullptr, nullptr);
        if (c < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            st_err_io(e, errno);
            break;
        }
        int er = sim_run(&sim, c);
        close(c);
        if (er == -101) {
            rc = 101;
            break;
        }
        if (er && !g_sig)
            fprintf(stderr, "doublure u-blox : connexion terminée (%s (os error %d))\n", strerror(er), er);
    }
    if (g_sig) {
        st_cli_term_signal = g_sig;
        rc = 0;
    }
    st_ubx_sim_free(&sim);
    close(l);
    return rc;
}

/* ==== --upgrade-firmware (lib.rs : `upgrade_firmware`) ======================================== */

/* `Path::extension()` de `file_name` (déjà texte) : faux pour None. */
static bool rs_extension(const char *name, const char **ext)
{
    if (!strcmp(name, "..")) return false;
    const char *d = strrchr(name, '.');
    if (!d || d == name) return false;
    *ext = d + 1;
    return true;
}

static void err_from_text(st_err *e, const ge_ds *m) { st_err_from_alt(e, m->s ? m->s : ""); }

/* `RxLogin::load(base)?` : 0, ou -1 et e (chemin du fichier, puis la cause). */
static int login_load(const char *dir, st_rxlogin *login, bool *has, st_err *e)
{
    ge_ds m = {0};
    int lr = st_rxlogin_load(login, dir, &m);
    *has = lr == 1;
    if (lr >= 0) {
        ge_ds_free(&m);
        return 0;
    }
    ge_ds lp = {0};
    st_rs_join(&lp, dir, "secrets/septentrio-login");
    const char *alt = m.s ? m.s : "";
    if (lp.s && !strncmp(alt, lp.s, lp.len) && alt[lp.len] == ':' && alt[lp.len + 1] == ' ') {
        st_err_from_alt(e, alt + lp.len + 2);
        st_err_context(e, "%s", lp.s);
    } else {
        st_err_from_alt(e, alt);
    }
    ge_ds_free(&lp);
    ge_ds_free(&m);
    return -1;
}

static void put_opt(const st_fw_s *s, const char *none)
{
    if (s->p)
        fwrite(s->p, 1, s->n, stdout);
    else
        fputs(none, stdout);
}

/* `--expect-version` d'un paquet Unicore : « R4.10Build20739 » ou « 20739 ». */
static int expect_build(const char *v, uint64_t *b, st_err *e)
{
    const char *s = strstr(v, "Build");
    s = s ? s + 5 : v;
    uint64_t x = 0;
    size_t k = 0;
    bool over = false;
    for (; s[k] >= '0' && s[k] <= '9'; k++)
        if (ckd_mul(&x, x, 10u) || ckd_add(&x, x, (uint64_t)(s[k] - '0'))) over = true;
    if (!k || over) {
        st_err_set(e, "--expect-version : « R4.10Build20739 » ou « 20739 » attendu");
        return -1;
    }
    *b = x;
    return 0;
}

int st_cli_upgrade_firmware(const st_cli_args *a, st_err *e)
{
    const char *device;
    if (one_device(a, "--upgrade-firmware", &device, e)) return -1;
    char *fname = mj_file_name(a->upgrade);
    if (!fname) {
        st_err_set(e, "mémoire épuisée");
        return -1;
    }
    const char *ext = "";
    (void)rs_extension(fname, &ext);
    ge_ds low = {0}, m = {0}, dir = {0};
    mj_lower(&low, ext, strlen(ext));
    bool sept = low.s && !strcmp(low.s, "suf"), uni = low.s && !strcmp(low.s, "pkg");
    free(fname);
    ge_ds_free(&low);
    if (!sept && !uni) {
        st_err_set(e, "fichier .suf (Septentrio) ou .pkg (Unicore) attendu");
        return -1;
    }
    st_suf suf = {0};
    st_pkg pkg = {0};
    st_fw_report rs = {0};
    st_fwu_report ru = {0};
    st_rxlogin login = {0};
    bool has_login = false, have_rs = false, have_ru = false;
    char *target = nullptr;
    int fd = -1, rc = -1;
    if (sept ? !st_fw_load_suf(a->upgrade, &suf, &m) : !st_fwu_load_pkg(a->upgrade, &pkg, &m)) {
        err_from_text(e, &m);
        goto out;
    }
    const char *name = sept ? suf.name : pkg.name, *sha = sept ? suf.sha256 : pkg.sha256;
    uint64_t size = sept ? suf.size : pkg.size;
    if (!st_rs_parent(a->config, &dir)) ge_ds_cat(&dir, ".");
    const char *base = dir.s ? dir.s : "";
    if (receiver_target(a, device, &target, e)) goto out;
    char bauds[48] = "";
    if (!a->tcp) snprintf(bauds, sizeof bauds, " (%u bauds)", (unsigned)a->baud);
    fprintf(stderr, "# firmware %s %s (%llu octets, SHA-256 %.16s) vers %s%s ; version attendue : %s\n",
            sept ? "Septentrio" : "Unicore", name, (unsigned long long)size, sha, target, bauds,
            a->expect_version ? a->expect_version : "(différente de l'actuelle)");
    fprintf(stderr, "# le récepteur sera identifié d'abord, puis passé en mode mise à jour ; ne pas couper "
                    "l'alimentation ; sa configuration peut être effacée : la relire ensuite\n");
    if (!a->yes) {
        fprintf(stderr, "Taper oui pour envoyer ce fichier au récepteur : ");
        int y = ask_yes(e);
        if (y < 0) goto out;
        if (!y) {
            fprintf(stderr, "abandon : rien n'a été envoyé\n");
            rc = 2;
            goto out;
        }
    }
    bool ok;
    uint64_t sent;
    const st_fw_s *msg;
    if (sept) {
        st_fw_options o = st_fw_options_default();
        o.expect_version = a->expect_version;
        if (login_load(base, &login, &has_login, e)) goto out;
        o.login = has_login ? &login : nullptr;
        if (open_link(a, target, &fd, e)) goto out;
        st_rxlink l;
        st_rxlink_fd(&l, fd, -1);
        have_rs = true;
        int r = st_fw_upgrade(&l, &suf, &o, &rs, &m);
        if (r != 0) {
            err_from_text(e, &m);
            goto out;
        }
        st_fw_journal(base, target, &rs, -1);
        fputs("avant : ", stdout);
        put_opt(&rs.before.product, "?");
        fputc(' ', stdout);
        put_opt(&rs.before.firmware, "(version inconnue)");
        fputc('\n', stdout);
        if (rs.has_ready)
            printf("mode mise à jour accepté en %llu ms ; %llu octets envoyés en %.1f s\n",
                   (unsigned long long)rs.ready_ms, (unsigned long long)rs.bytes_sent, (double)rs.send_ms / 1000.0);
        if (rs.has_after) {
            fputs("après : ", stdout);
            put_opt(&rs.after.product, "?");
            fputc(' ', stdout);
            put_opt(&rs.after.firmware, "(version inconnue)");
            printf(" (redémarrage en %.0f s)\n", (double)(rs.has_restart ? rs.restart_ms : 0) / 1000.0);
        }
        ok = rs.ok;
        sent = rs.bytes_sent;
        msg = &rs.message;
    } else {
        st_fwu_options o = st_fwu_options_default();
        if (a->expect_version) {
            if (expect_build(a->expect_version, &o.expect_build, e)) goto out;
            o.has_build = true;
        }
        if (open_link(a, target, &fd, e)) goto out;
        st_rxlink l;
        st_rxlink_fd(&l, fd, -1);
        have_ru = true;
        int r = st_fwu_upgrade(&l, &pkg, &o, &ru, &m);
        if (r != 0) {
            err_from_text(e, &m);
            goto out;
        }
        st_fwu_journal(base, target, &ru, -1);
        if (ru.has_before) {
            fputs("avant : ", stdout);
            fwrite(ru.before.model.p, 1, ru.before.model.n, stdout);
            fputc(' ', stdout);
            fwrite(ru.before.firmware.p, 1, ru.before.firmware.n, stdout);
            fputc('\n', stdout);
        }
        if (ru.has_menu)
            printf("chargeur atteint en %llu ms ; %u paquets (%u renvoyés), %llu octets en %.1f s ; écriture "
                   "confirmée : %s\n",
                   (unsigned long long)ru.menu_ms, (unsigned)ru.packets, (unsigned)ru.resent,
                   (unsigned long long)ru.bytes_sent, (double)ru.send_ms / 1000.0, ru.verified ? "oui" : "non");
        if (ru.has_after) {
            fputs("après : ", stdout);
            fwrite(ru.after.model.p, 1, ru.after.model.n, stdout);
            fputc(' ', stdout);
            fwrite(ru.after.firmware.p, 1, ru.after.firmware.n, stdout);
            fputc('\n', stdout);
        }
        ok = ru.ok;
        sent = ru.bytes_sent;
        msg = &ru.message;
    }
    if (msg->p) fwrite(msg->p, 1, msg->n, stdout);
    fputc('\n', stdout);
    if (ok) {
        ge_ds j = {0};
        st_rs_join(&j, base, ST_FW_JOURNAL_FILE);
        printf("firmware mis à jour (journal : %s)\n", j.s ? j.s : "");
        ge_ds_free(&j);
        rc = 0;
    } else {
        rc = sent == 0 ? 6 : 7;
    }
    fflush(stdout);
out:
    fflush(stdout);
    if (fd >= 0) close(fd);
    free(target);
    if (have_rs) st_fw_report_free(&rs);
    if (have_ru) st_fwu_report_free(&ru);
    if (has_login) st_rxlogin_free(&login);
    st_suf_free(&suf);
    st_pkg_free(&pkg);
    ge_ds_free(&m);
    ge_ds_free(&dir);
    return rc;
}

/* ==== Doublures Septentrio et Unicore (firmware.rs, firmware_unicore.rs : `Simulator`) ========= */

/* Écoute TCP comme `TcpListener::bind` : descripteur, ou -1 et e. */
static int sim_listen(const char *addr, st_err *e)
{
    struct addrinfo *res;
    struct sockaddr_storage one;
    socklen_t onel = 0;
    int r = resolve(addr, &res, &one, &onel, e);
    if (r < 0) return -1;
    int l = -1, last = 0;
    for (struct addrinfo *a = r == 1 ? nullptr : res;; a = a->ai_next) {
        const struct sockaddr *sa = r == 1 ? (const struct sockaddr *)&one : a ? a->ai_addr : nullptr;
        if (!sa) break;
        socklen_t sl = r == 1 ? onel : a->ai_addrlen;
        int s = socket(sa->sa_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        int on = 1;
        if (s >= 0 && setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) == 0 && bind(s, sa, sl) == 0 &&
            listen(s, 1024) == 0) {
            l = s;
            break;
        }
        last = errno;
        if (s >= 0) close(s);
        if (r == 1) break;
    }
    if (r == 0) freeaddrinfo(res);
    if (l < 0) {
        if (last)
            st_err_io(e, last);
        else
            st_err_set(e, "could not resolve to any address");
    }
    return l;
}

/* Lecture bloquante : > 0, 0 (fin), ou -errno (EINTR : signal d'arrêt). */
static ssize_t sm_rd(int fd, uint8_t *b, size_t n)
{
    for (;;) {
        ssize_t k = read(fd, b, n);
        if (k >= 0) return k;
        if (errno == EINTR && !g_sig) continue;
        return -errno;
    }
}

/* Délais des doublures ramenés à 1 ms (fuzz). */
bool st_cli_sim_fast;
static int64_t sim_ms(int64_t ms) { return st_cli_sim_fast && ms > 1 ? 1 : ms; }

/* Lecture bornée (`tokio::time::timeout`) : > 0, 0 (fin), -ETIMEDOUT (délai), ou -errno. */
static ssize_t sm_rd_ms(int fd, uint8_t *b, size_t n, int ms)
{
    int64_t end = st_rx_now_ms() + sim_ms(ms);
    for (;;) {
        int64_t left = end - st_rx_now_ms();
        if (left <= 0) return -ETIMEDOUT;
        struct pollfd p = {.fd = fd, .events = POLLIN};
        int r = poll(&p, 1, (int)left);
        if (r < 0 && errno == EINTR && !g_sig) continue;
        if (r < 0) return -errno;
        if (r == 0) return -ETIMEDOUT;
        return sm_rd(fd, b, n);
    }
}

/* `write_all` : 0 ou errno. */
static int sm_wr(int fd, const void *pv, size_t n)
{
    const uint8_t *p = pv;
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR && !g_sig) continue;
        if (k < 0) return errno;
        if (k == 0) return EPIPE;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int sm_wrs(int fd, const char *s) { return sm_wr(fd, s, strlen(s)); }

/* `tokio::time::sleep` : 0, ou EINTR si un signal d'arrêt arrive. */
static int sm_sleep(int64_t ms)
{
    ms = sim_ms(ms);
    struct timespec ts = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000};
    while (nanosleep(&ts, &ts) != 0) {
        if (errno != EINTR) return 0;
        if (g_sig) return EINTR;
    }
    return 0;
}

/* `String::from_utf8_lossy(&line).trim().to_string()`. */
static void sim_cmd(const uint8_t *p, size_t n, ge_ds *cmd)
{
    ge_ds t = {0};
    mj_lossy(&t, p, n);
    ge_sv s = ge_sv_trim(ge_sv_of(t.s ? t.s : "", t.len));
    cmd->len = 0;
    ge_ds_catn(cmd, s.p, s.n);
    ge_ds_free(&t);
}

static bool starts(const ge_ds *low, const char *lit) { return low->len >= strlen(lit) && !memcmp(low->s, lit, strlen(lit)); }

typedef struct {
    char *product, *firmware, *new_firmware, *prompt;
    uint8_t *expected;
    size_t n_expected;
    int64_t restart_ms;
} sep_sim;

#define SM_TRY(x)                                                                                                      \
    do {                                                                                                               \
        int er_ = (x);                                                                                                 \
        if (er_) {                                                                                                     \
            rc = er_;                                                                                                  \
            goto out;                                                                                                  \
        }                                                                                                              \
    } while (0)

/* `Simulator::run` (firmware.rs) : 0 (fin de connexion) ou errno. */
static int sep_run(sep_sim *s, int fd)
{
    uint8_t buf[4096], chunk[4096];
    ge_ds line = {0}, cmd = {0}, low = {0}, w = {0};
    uint8_t *got = nullptr;
    int rc = 0;
    bool logged = true; /* `login: None` */
    for (;;) {
        ssize_t n = sm_rd(fd, buf, sizeof buf);
        if (n == 0) break;
        if (n < 0) {
            rc = (int)-n;
            break;
        }
        memcpy(chunk, buf, (size_t)n);
        for (ssize_t i = 0; i < n; i++) {
            uint8_t b = chunk[i];
            if (b != '\n') {
                if (b != '\r') ge_ds_ch(&line, (char)b);
                continue;
            }
            sim_cmd((const uint8_t *)(line.s ? line.s : ""), line.len, &cmd);
            line.len = 0;
            low.len = 0;
            mj_lower(&low, cmd.s ? cmd.s : "", cmd.len);
            w.len = 0;
            if (starts(&low, "lif")) {
                static const uint8_t rtcm[8] = {0xD3, 0x00, 0x02, 0x3E, 0xD0, 0x11, 0x22, 0x33};
                SM_TRY(sm_wr(fd, rtcm, sizeof rtcm));
                st_ds_printf(&w,
                             "$R: lif, Identification\r\nProduct: %s\r\nSerial number: 3081234\r\nFirmware version: "
                             "%s\r\nhwplatform: %s\r\n%s",
                             s->product, s->firmware, s->product, s->prompt);
                SM_TRY(sm_wr(fd, w.s, w.len));
            } else if (starts(&low, "login")) {
                /* sans identifiant attendu : toujours refusé */
                logged |= false;
                st_ds_printf(&w, "$R? login: Invalid user name or password!\r\n%s", s->prompt);
                SM_TRY(sm_wr(fd, w.s, w.len));
            } else if (starts(&low, "exe") && !logged) {
                /* inatteignable sans identifiant attendu (`logged` reste vrai) */
            } else if (starts(&low, "exeresetreceiver, upgrade")) {
                SM_TRY(sm_wrs(fd, "$R: exeResetReceiver, Upgrade, none\r\nReady for SUF download...\r\n"));
                size_t gn = 0, gcap = 0;
                while (gn < s->n_expected) {
                    ssize_t k = sm_rd(fd, buf, sizeof buf);
                    if (k == 0) goto out;
                    if (k < 0) SM_TRY((int)-k);
                    if (gn + (size_t)k > gcap) {
                        size_t nc = gcap ? gcap * 2 : 65536;
                        while (nc < gn + (size_t)k) nc *= 2;
                        uint8_t *ng = realloc(got, nc);
                        if (!ng) SM_TRY(ENOMEM);
                        got = ng;
                        gcap = nc;
                    }
                    memcpy(got + gn, buf, (size_t)k);
                    gn += (size_t)k;
                }
                SM_TRY(sm_sleep(s->restart_ms));
                bool same = gn == s->n_expected && (gn == 0 || memcmp(got, s->expected, gn) == 0);
                free(got);
                got = nullptr;
                if (same) {
                    char *nf = strdup(s->new_firmware);
                    if (!nf) SM_TRY(ENOMEM);
                    free(s->firmware);
                    s->firmware = nf;
                    SM_TRY(sm_wrs(fd, "Upgrade successful, restarting...\r\n"));
                } else {
                    SM_TRY(sm_wrs(fd, "Invalid upgrade file, restarting in normal mode\r\n"));
                }
            } else if (starts(&low, "exeresetreceiver")) {
                SM_TRY(sm_wrs(fd, "$R? exeResetReceiver: Invalid argument\r\n"));
            } else if (cmd.len) {
                ge_ds_cat(&w, "$R? ");
                ge_ds_catn(&w, cmd.s, cmd.len);
                ge_ds_cat(&w, ": Unknown command\r\n");
                SM_TRY(sm_wr(fd, w.s, w.len));
            }
        }
    }
out:
    free(got);
    ge_ds_free(&line);
    ge_ds_free(&cmd);
    ge_ds_free(&low);
    ge_ds_free(&w);
    return rc;
}

typedef struct {
    char *model, *firmware, *new_firmware;
    uint8_t *expected;
    size_t n_expected;
} uni_sim;

#define U_PKT_DATA 1024
#define U_STX 0x02
#define U_EOT 0x04
#define U_ACK 0x06
#define U_NAK 0x15
static const char U_MENU[] = "\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> ";

/* Octets ajoutés à un tampon extensible ; faux si mémoire épuisée. */
static bool vec_add(uint8_t **v, size_t *n, size_t *cap, const uint8_t *p, size_t k)
{
    if (*n + k > *cap) {
        size_t nc = *cap ? *cap * 2 : 8192;
        while (nc < *n + k) nc *= 2;
        uint8_t *nv = realloc(*v, nc);
        if (!nv) return false;
        *v = nv;
        *cap = nc;
    }
    if (k) memcpy(*v + *n, p, k);
    *n += k;
    return true;
}

/* `Simulator::bootloader` (firmware_unicore.rs) : 0 (Ok) ou errno. */
static int uni_boot(uni_sim *s, int fd, uint8_t *buf, size_t bn)
{
    int rc = 0;
    uint8_t *pending = nullptr, *got = nullptr, *pkt = nullptr;
    size_t pn = 0, pc = 0, gn = 0, gc = 0, kn = 0, kc = 0;
    SM_TRY(sm_wrs(fd, U_MENU));
    for (;;) {
        ssize_t n = sm_rd(fd, buf, bn);
        if (n == 0) goto out;
        if (n < 0) SM_TRY((int)-n);
        if (!vec_add(&pending, &pn, &pc, buf, (size_t)n)) SM_TRY(ENOMEM);
        if (memchr(pending, '6', pn)) {
            SM_TRY(sm_wrs(fd, "resetting the cpu\r\n"));
            SM_TRY(sm_sleep(300));
            SM_TRY(sm_wrs(fd, "$devicename,COM1*67\r\n"));
            goto out;
        }
        if (memchr(pending, '2', pn)) break;
    }
    SM_TRY(sm_wrs(fd, "download to flash, waiting for file\r\n"));
    uint8_t seq = 1;
    bool ok = true;
    for (;;) {
        ssize_t n = sm_rd_ms(fd, buf, bn, 300);
        if (n == -ETIMEDOUT) {
            if (gn == 0 && kn == 0) SM_TRY(sm_wr(fd, &(uint8_t){U_NAK}, 1));
            continue;
        }
        if (n < 0) SM_TRY((int)-n);
        if (n == 0) goto out;
        if (!vec_add(&pkt, &kn, &kc, buf, (size_t)n)) SM_TRY(ENOMEM);
        for (;;) {
            if (kn && pkt[0] == U_EOT) {
                memmove(pkt, pkt + 1, --kn);
                size_t size = s->n_expected;
                bool installed = ok && gn >= size && (size == 0 || memcmp(got, s->expected, size) == 0);
                SM_TRY(sm_sleep(300));
                if (installed) {
                    char *nf = strdup(s->new_firmware);
                    if (!nf) SM_TRY(ENOMEM);
                    free(s->firmware);
                    s->firmware = nf;
                    SM_TRY(sm_wrs(fd, "backup succeed\r\n"));
                } else {
                    SM_TRY(sm_wrs(fd, "backup failed, image check error\r\n"));
                }
                SM_TRY(sm_wrs(fd, U_MENU));
                for (;;) {
                    ssize_t k = sm_rd(fd, buf, bn);
                    if (k < 0) SM_TRY((int)-k);
                    if (k == 0 || memchr(buf, '6', (size_t)k)) break;
                }
                SM_TRY(sm_wrs(fd, "resetting the cpu\r\n"));
                SM_TRY(sm_sleep(300));
                SM_TRY(sm_wrs(fd, "$devicename,COM1*67\r\n"));
                goto out;
            }
            if (kn < 3 + U_PKT_DATA + 1) break;
            uint8_t p[3 + U_PKT_DATA + 1];
            memcpy(p, pkt, sizeof p);
            kn -= sizeof p;
            memmove(pkt, pkt + sizeof p, kn);
            uint8_t sum = 0;
            for (size_t i = 0; i < 3 + U_PKT_DATA; i++) sum = (uint8_t)(sum + p[i]);
            sum = (uint8_t)(sum - 1);
            if (p[0] != U_STX || p[1] != seq || p[2] != (uint8_t)(0xFF - p[1]) || p[3 + U_PKT_DATA] != sum) {
                SM_TRY(sm_wr(fd, &(uint8_t){U_NAK}, 1));
                continue;
            }
            if (!vec_add(&got, &gn, &gc, p + 3, U_PKT_DATA)) SM_TRY(ENOMEM);
            seq = (uint8_t)(seq + 1);
            if (gn > s->n_expected + U_PKT_DATA) ok = false;
            SM_TRY(sm_wr(fd, &(uint8_t){U_ACK}, 1));
        }
    }
out:
    free(pending);
    free(got);
    free(pkt);
    return rc;
}

/* `Simulator::run` (firmware_unicore.rs) : 0 (fin de connexion) ou errno. */
static int uni_run(uni_sim *s, int fd)
{
    uint8_t buf[4096], chunk[4096];
    ge_ds line = {0}, cmd = {0}, up = {0}, w = {0};
    uint8_t *got = nullptr;
    size_t gn = 0, gc = 0;
    int rc = 0;
    for (;;) {
        ssize_t n = sm_rd(fd, buf, sizeof buf);
        if (n == 0) break;
        if (n < 0) {
            rc = (int)-n;
            break;
        }
        memcpy(chunk, buf, (size_t)n);
        for (ssize_t i = 0; i < n; i++) {
            uint8_t b = chunk[i];
            if (b != '\n') {
                if (b != '\r') ge_ds_ch(&line, (char)b);
                continue;
            }
            sim_cmd((const uint8_t *)(line.s ? line.s : ""), line.len, &cmd);
            line.len = 0;
            up.len = 0;
            for (size_t k = 0; k < cmd.len; k++) {
                char c = cmd.s[k];
                ge_ds_ch(&up, c >= 'a' && c <= 'z' ? (char)(c - 32) : c);
            }
            w.len = 0;
            bool is = up.len == 8 && !memcmp(up.s, "VERSIONA", 8);
            if (is) {
                st_ds_printf(&w,
                             "#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;\"%s\",\"%s\",\"ff3bac1f0b56c5a5\","
                             "\"2023/01/19\",\"00:35:59\"*a2d9\r\n",
                             s->model, s->firmware);
                SM_TRY(sm_wr(fd, w.s, w.len));
            } else if (up.len == 5 && !memcmp(up.s, "RESET", 5)) {
                SM_TRY(sm_wrs(fd, "\r\nbooting...\r\n"));
                gn = 0;
                int64_t t0 = st_rx_now_ms();
                bool triggered = false;
                while (st_rx_now_ms() - t0 < sim_ms(800)) {
                    ssize_t k = sm_rd_ms(fd, buf, sizeof buf, 50);
                    if (k == -EINTR && g_sig) SM_TRY(EINTR);
                    if (k < 0) continue;
                    if (!vec_add(&got, &gn, &gc, buf, (size_t)k)) SM_TRY(ENOMEM);
                    bool hit = false;
                    for (size_t q = 0; q + 1 < gn && !hit; q++) hit = got[q] == 'T' && got[q + 1] == '@';
                    if (hit) {
                        triggered = true;
                        break;
                    }
                }
                if (!triggered) {
                    SM_TRY(sm_wrs(fd, "$devicename,COM1*67\r\n"));
                    continue;
                }
                SM_TRY(uni_boot(s, fd, buf, sizeof buf));
            } else if (cmd.len && !sm_memmem(cmd.s, cmd.len, "T@", 2)) {
                ge_ds_cat(&w, "$command,");
                ge_ds_catn(&w, cmd.s, cmd.len);
                ge_ds_cat(&w, ",response: PARSING FAILD NO MATCHING FUNC  ");
                ge_ds_catn(&w, cmd.s, cmd.len);
                ge_ds_cat(&w, "*00\r\n");
                SM_TRY(sm_wr(fd, w.s, w.len));
            }
        }
    }
out:
    free(got);
    ge_ds_free(&line);
    ge_ds_free(&cmd);
    ge_ds_free(&up);
    ge_ds_free(&w);
    return rc;
}

/* `simulate_receiver` pour --simulate-septentrio et --simulate-unicore : `serve`, une connexion
 * après l'autre ; ne rend la main que sur erreur ou signal d'arrêt. */
int st_cli_simulate_firmware(const char *const *a, size_t n, st_err *e)
{
    signal(SIGPIPE, SIG_IGN);
    bool uni = !strcmp(a[0], "--simulate-unicore");
    int rc = -1;
    uint8_t *expected = nullptr;
    size_t en = 0;
    int r = mj_read_file(a[2], &expected, &en);
    if (r) {
        st_err_io(e, r);
        return -1;
    }
    sep_sim ss = {0};
    uni_sim us = {0};
    if (uni) {
        char *model = st_fwu_pkg_product(expected, en);
        us = (uni_sim){model ? model : strdup("UM980"), strdup(n > 3 ? a[3] : "R4.10Build11833"),
                       strdup(n > 4 ? a[4] : "R4.10Build20739"), expected, en};
        if (!us.model || !us.firmware || !us.new_firmware) goto oom;
        fprintf(stderr, "doublure Unicore %s sur %s : paquet attendu de %zu octets\n", us.model, a[1], en);
    } else {
        ss = (sep_sim){strdup("mosaic-X5"), strdup(n > 3 ? a[3] : "4.14.10.1"), strdup(n > 4 ? a[4] : "4.15.0"),
                       strdup("USB1>"), expected, en, 3000};
        if (!ss.product || !ss.firmware || !ss.new_firmware || !ss.prompt) goto oom;
        fprintf(stderr, "doublure Septentrio sur %s : fichier attendu de %zu octets\n", a[1], en);
    }
    rc = -1;
    int l = sim_listen(a[1], e);
    if (l >= 0) {
        struct sigaction sa = {.sa_handler = on_term};
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, nullptr);
        sigaction(SIGINT, &sa, nullptr);
        while (!g_sig) {
            int c = accept(l, nullptr, nullptr);
            if (c < 0) {
                if (errno == EINTR || errno == ECONNABORTED) continue;
                st_err_io(e, errno);
                break;
            }
            int er = uni ? uni_run(&us, c) : sep_run(&ss, c);
            close(c);
            if (er && !g_sig)
                fprintf(stderr, "doublure %s : connexion terminée (%s (os error %d))\n", uni ? "Unicore" : "Septentrio",
                        strerror(er), er);
        }
        if (g_sig) {
            st_cli_term_signal = g_sig;
            rc = 0;
        }
        close(l);
    }
    if (0) {
    oom:
        st_err_set(e, "mémoire épuisée");
    }
    free(ss.product);
    free(ss.firmware);
    free(ss.new_firmware);
    free(ss.prompt);
    free(us.model);
    free(us.firmware);
    free(us.new_firmware);
    free(expected);
    return rc;
}

/* Une connexion sur fd avec les doublures par défaut (fuzz) : 0 ou errno. */
int st_cli_sim_conversation(bool uni, int fd, const uint8_t *expected, size_t n)
{
    uint8_t *x = malloc(n ? n : 1);
    if (!x) return ENOMEM;
    if (n) memcpy(x, expected, n);
    int r = ENOMEM;
    if (uni) {
        char *model = st_fwu_pkg_product(x, n);
        uni_sim us = {model ? model : strdup("UM980"), strdup("R4.10Build11833"), strdup("R4.10Build20739"), x, n};
        if (us.model && us.firmware && us.new_firmware) r = uni_run(&us, fd);
        free(us.model);
        free(us.firmware);
        free(us.new_firmware);
    } else {
        sep_sim ss = {strdup("mosaic-X5"), strdup("4.14.10.1"), strdup("4.15.0"), strdup("USB1>"), x, n, 3000};
        if (ss.product && ss.firmware && ss.new_firmware && ss.prompt) r = sep_run(&ss, fd);
        free(ss.product);
        free(ss.firmware);
        free(ss.new_firmware);
        free(ss.prompt);
    }
    free(x);
    return r;
}
