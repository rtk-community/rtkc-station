/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Banc Linux, deux exécutables réels, une même série de corrections sur la boucle locale. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_time.h"

#ifndef LENGTH
#define LENGTH 120
#endif
static_assert(LENGTH >= 5 && LENGTH <= 86400);
typedef struct {
    pid_t pid;
    int rx, rover;
    uint64_t latency[LENGTH], cpu, peak, written;
    char dir[64];
} sample;

static sample pair[2];

static int discard(const char *p, const struct stat *st, int type, struct FTW *info)
{
    (void)st;
    (void)type;
    (void)info;
    return remove(p);
}

static void cleanup(void)
{
    for (unsigned i = 0; i < 2; i++) {
        sample *s = &pair[i];
        if (s->pid > 0) {
            kill(s->pid, SIGKILL);
            waitpid(s->pid, nullptr, 0);
        }
        if (*s->dir) nftw(s->dir, discard, 12, FTW_DEPTH | FTW_PHYS);
    }
}

static void check(bool ok, const char *why)
{
    if (!ok) {
        fprintf(stderr, "Banc interrompu (%s)\n", why);
        exit(1);
    }
}

static uint64_t us(void)
{
    struct timespec t;
    check(clock_gettime(CLOCK_MONOTONIC, &t) == 0, "horloge");
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static int listener(struct sockaddr_in *address)
{
    *address = (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    socklen_t len = sizeof *address;
    check(fd >= 0 && !bind(fd, (struct sockaddr *)address, len) && !listen(fd, 1) &&
          !getsockname(fd, (struct sockaddr *)address, &len), "écoute");
    return fd;
}

static bool header_ok(const char *p, size_t n)
{
    return n >= 4 && !memcmp(p + n - 4, "\r\n\r\n", 4);
}

static void launch(sample *s, const char *bin)
{
    char *exe = realpath(bin, nullptr);
    char path[] = "/tmp/st-ressources-XXXXXX";
    check(exe && mkdtemp(path), "exécutable ou répertoire temporaire");
    strcpy(s->dir, path);
    struct sockaddr_in rx, caster, api;
    int input = listener(&rx), output = listener(&caster), web = listener(&api);
    char cfg[128];
    snprintf(cfg, sizeof cfg, "%s/station.toml", path);
    FILE *f = fopen(cfg, "wx");
    check(f != nullptr, "configuration");
    fprintf(f, "[station]\nname=\"banc\"\n[api]\nlisten=\"127.0.0.1:%u\"\n"
            "[[pipeline]]\nid=\"rtcm\"\n[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:%u\"\n"
            "[[pipeline.output]]\nkind=\"ntrip_caster\"\nlisten=\"127.0.0.1:%u\"\nmountpoint=\"BANC\"\n",
            ntohs(api.sin_port), ntohs(rx.sin_port), ntohs(caster.sin_port));
#ifdef ARCHIVE
    fputs("[[pipeline.output]]\nkind=\"file\"\ndir=\"archive\"\n", f);
#endif
    check(!fclose(f), "configuration");
    close(output);
    close(web);
    pid_t parent = getpid();
    s->pid = fork();
    if (!s->pid) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent || chdir(path)) _exit(125);
        char *const env[] = {"PATH=/usr/bin:/bin", "LC_ALL=C", "TZ=UTC", nullptr};
        execle(exe, exe, "--config", cfg, (char *)nullptr, env);
        _exit(126);
    }
    free(exe);
    check(s->pid > 0, "lancement");
    struct timeval limit = {5, 0};
    check(!setsockopt(input, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit), "délai");
    s->rx = accept4(input, nullptr, nullptr, SOCK_CLOEXEC);
    close(input);
    check(s->rx >= 0, "récepteur");
    s->rover = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    check(s->rover >= 0 && !connect(s->rover, (struct sockaddr *)&caster, sizeof caster) &&
          !setsockopt(s->rover, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit), "rover");
    static const char get[] = "GET /BANC HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\nHost: localhost\r\n\r\n";
    check(send(s->rover, get, sizeof get - 1, MSG_NOSIGNAL) == (ssize_t)sizeof get - 1, "demande NTRIP");
    char header[4096] = {0};
    for (size_t i = 0; i < sizeof header - 1; i++) {
        check(read(s->rover, header + i, 1) == 1, "en-tête NTRIP");
        if (header_ok(header, i + 1)) {
            check(!memcmp(header, "HTTP/1.1 200", 12), "réponse NTRIP");
            return;
        }
    }
    check(false, "réponse trop longue");
}

static size_t epoch(uint8_t frame[46], uint64_t tow)
{
    uint8_t payload[40] = {0};
    gc_bitwriter w;
    gc_bw_init(&w, payload, sizeof payload);
    gc_bw_u(&w, 1077, 12);
    gc_bw_u(&w, 1, 12);
    gc_bw_u(&w, tow, 30);
    gc_bw_u(&w, 0, 19);
    gc_bw_u(&w, UINT64_C(1) << 63, 64);
    gc_bw_u(&w, 1u << 30, 32);
    gc_bw_bool(&w, true);
    gc_bw_u(&w, 70, 8);
    gc_bw_u(&w, 0, 28);
    gc_bw_u(&w, 0, 55);
    gc_bw_u(&w, 640, 10);
    gc_bw_u(&w, 0, 15);
    size_t n = 0;
    check(gc_encode_frame(payload, gc_bw_len_bytes(&w), frame, 46, &n) == GC_OK, "encodage");
    return n;
}

static int compare(const void *p, const void *q)
{
    uint64_t a = *(const uint64_t *)p, b = *(const uint64_t *)q;
    return (a > b) - (a < b);
}

static uint64_t micros(struct timeval v) { return (uint64_t)v.tv_sec * 1000000 + v.tv_usec; }

static void finish(sample *s, unsigned id)
{
    struct rusage ru;
    int status;
    pid_t child = 0;
    for (unsigned k = 0; k < 500 && !child; k++) {
        child = wait4(s->pid, &status, WNOHANG, &ru);
        if (!child) usleep(10000);
    }
    check(child == s->pid, "arrêt");
    s->pid = 0;
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "code retour");
    close(s->rx);
    close(s->rover);
    s->cpu = micros(ru.ru_utime) + micros(ru.ru_stime);
    s->peak = (uint64_t)ru.ru_maxrss;
    s->written = (uint64_t)ru.ru_oublock * 512;
    qsort(s->latency, LENGTH, sizeof(uint64_t), compare);
    printf("%c,%d,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
           'A' + id, LENGTH, s->cpu, s->peak, s->written, s->latency[(LENGTH * 99 + 99) / 100 - 1]);
}

int main(int argc, char **argv)
{
    check(argc == 3 && !atexit(cleanup), "deux chemins requis");
    launch(&pair[0], argv[1]);
    launch(&pair[1], argv[2]);
    uint64_t start = us();
    int64_t wall = (int64_t)time(nullptr) * 1000;
    for (unsigned k = 0; k < LENGTH; k++) {
        uint64_t due = start + (uint64_t)k * 1000000;
        struct timespec ts = {(time_t)(due / 1000000), (long)(due % 1000000) * 1000};
        check(!clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr), "cadence");
        uint8_t frame[46];
        size_t n = epoch(frame, (uint64_t)gc_gps_tow_ms(wall + 1000 * k));
        check(us() < due + 100000, "banc surchargé");
        for (unsigned i = 0; i < 2; i++) {
            sample *s = &pair[(i + k) % 2];
            uint64_t at = us();
            check(send(s->rx, frame, n, MSG_NOSIGNAL) == (ssize_t)n, "entrée");
            /* Le caster local livre chaque trame NTRIP 2 dans son bloc HTTP. */
            char prefix[8], block[64];
            int len = snprintf(prefix, sizeof prefix, "%zX\r\n", n);
            size_t total = (size_t)len + n + 2;
            check(total <= sizeof block &&
                  recv(s->rover, block, total, MSG_WAITALL) == (ssize_t)total &&
                  !memcmp(block, prefix, (size_t)len) &&
                  !memcmp(block + len, frame, n) &&
                  !memcmp(block + total - 2, "\r\n", 2), "époque altérée");
            s->latency[k] = us() - at;
        }
    }
    for (unsigned i = 0; i < 2; i++) check(!kill(pair[i].pid, SIGTERM), "signal");
    puts("version,epochs,cpu_us,peak_kib,linux_write_bytes,p99_us");
    for (unsigned i = 0; i < 2; i++) finish(&pair[i], i);
    /* Seuils choisis pour le banc de la machine cible, en valeur absolue. */
#ifdef MAX_CPU_US
    if (pair[1].cpu > pair[0].cpu + MAX_CPU_US) return 2;
#endif
#ifdef MAX_RSS_KIB
    if (pair[1].peak > pair[0].peak + MAX_RSS_KIB) return 2;
#endif
#ifdef MAX_WRITE_BYTES
    if (pair[1].written > pair[0].written + MAX_WRITE_BYTES) return 2;
#endif
#ifdef MAX_P99_US
    if (pair[1].latency[(LENGTH * 99 + 99) / 100 - 1] > MAX_P99_US) return 2;
#endif
    return 0;
}
