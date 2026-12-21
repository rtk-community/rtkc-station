/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer du moteur des chaînes. FZ_CIBLE choisit l'entrée lue :
 *   0 sc_lcaster : requête d'un rover au caster local (en-tête, autorisation), table des sources
 *   1 sc_sink    : octets quelconques d'un récepteur (RTCM, UBX, SBF) en morceaux, `Sink`
 *   2 sc_route   : suite de trames et d'événements reçus par la boucle `route` (choix de l'entrée,
 *                  complément de constellations, éphémérides d'appoint, entrée de secours)
 *   3 sc_ntrip   : réponse d'un caster NTRIP (client v2, source v1 ou v2) lue sur 127.0.0.1
 *   4 sc_hotplug : octets écoutés sur un port série (comptes de `sniff`, format), noms stables
 *   5 sc_receivers : trame VALSET et lignes ASCII relues par les récepteurs simulés
 *   6 sc_lc_requete : équivalent C de la cible Rust fuzz/fuzz_targets/localcaster_request.rs :
 *                  en-tête de requête reçu par le caster local, s'il est de l'UTF-8 valide
 *                  (`std::str::from_utf8`), lu par st_lc_parse_request (`parse_request`) seul
 */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <event2/event.h>

#include "gnss_codec/gc_frame.h"
#include "station/st_hotplug.h"
#include "station/st_lcaster.h"
#include "station/st_receivers.h"
#include "station/st_ntrip.h"
#include "station/st_rinex_run.h"
#include "station/st_route.h"
#include "../../engine/src/ge_text.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if FZ_CIBLE == 6
/* aiguille (n octets) présente dans t (tn octets) */
static bool dans(const char *t, size_t tn, const char *a, size_t n)
{
    for (size_t i = 0; i + n <= tn; i++)
        if (memcmp(t + i, a, n) == 0) return true;
    return false;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* Texte copié à sa taille exacte, sans zéro final (comme un &str) : ASan voit toute lecture
     * au-delà. */
    if (!ge_utf8_valid((const char *)data, size)) return 0;
    char *t = malloc(size ? size : 1);
    if (!t) abort();
    if (size) memcpy(t, data, size);
    st_lc_request rq;
    if (st_lc_parse_request(t, size, &rq)) {
        /* chemin : premier mot après GET, non vide, pris dans le texte (octets nuls compris) */
        if (!rq.path || !rq.path_len || rq.path_len > size || !dans(t, size, rq.path, rq.path_len)) abort();
        if (rq.authorization && (rq.authorization_len > size ||
                                 (rq.authorization_len && !dans(t, size, rq.authorization, rq.authorization_len))))
            abort();
        st_lc_request_free(&rq);
    }
    free(t);
    return 0;
}
#elif FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    ge_ds t = {0};
    st_utf8_lossy(&t, data, size);
    st_lc_request rq;
    st_lc_settings s = {.mountpoint = "MP", .name = t.s ? t.s : "", .user = "u", .password = "p"};
    if (st_lc_parse_request(t.s ? t.s : "", t.len, &rq)) {
        (void)st_lc_authorized(&s, rq.authorization);
        st_lc_request_free(&rq);
    }
    (void)st_lc_authorized(&s, t.s ? t.s : "");
    ge_ds d = {0};
    st_lc_sourcetable_response(&d, &s, size & 1);
    st_lc_simple(&d, size & 2, "401 Unauthorized", "X: y\r\n");
    ge_ds_free(&d);
    ge_ds_free(&t);
    return 0;
}
#elif FZ_CIBLE == 1
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!size) return 0;
    st_sink s;
    st_sink_init(&s, 1);
    st_input_status st = {.state = "connecting"};
    size_t step = (size_t)data[0] * 7 + 1, pos = 1;
    int64_t now = 1763700000000;
    while (pos < size) {
        size_t n = size - pos < step ? size - pos : step;
        st_frames fs = {0};
        (void)st_sink_push(&s, data + pos, n, now, &st, &fs);
        st_frames_free(&fs);
        pos += n;
        now += 61000;
    }
    st_sink_free(&s);
    return 0;
}
#elif FZ_CIBLE == 2
static const char TOML[] = "[[pipeline]]\nid = \"base\"\nfailover_after_s = 2\n"
                           "[pipeline.station]\nstation_id = 7\necef = [4201000.5, 177000.25, 4779000.75]\n"
                           "antenna_group = \"g\"\n[pipeline.complete]\nfrom = [\"autre\"]\n"
                           "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n"
                           "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:10\"\n"
                           "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:11\"\nrole = \"ephemeris\"\n"
                           "[[pipeline.input]]\nkind = \"chain\"\nid = \"autre\"\n"
                           "[[pipeline]]\nid = \"autre\"\n[pipeline.station]\nstation_id = 9\n"
                           "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:12\"\n";
static void nop(void *arg, const uint8_t *f, size_t n)
{
    (void)arg;
    (void)f;
    (void)n;
}
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static st_config cfg;
    static bool init;
    if (!init) {
        if (!st_config_parse(TOML, sizeof TOML - 1, &cfg)) return 0;
        init = true;
    }
    st_pipeline_status ps = {.id = "base"};
    int64_t sw[256];
    ps.switch_times_ms = sw;
    st_router *r = st_router_new(&cfg, &cfg.pipelines[0], &ps, nop, nop, nullptr);
    if (!r) return 0;
    int64_t now = 1763700000000;
    size_t pos = 0;
    while (pos + 3 <= size) {
        uint8_t op = data[pos], dt = data[pos + 1], len = data[pos + 2];
        pos += 3;
        size_t n = size - pos < len ? size - pos : len;
        now += (int64_t)dt * 50;
        uint8_t f[GC_MAX_FRAME];
        size_t fl = 0;
        if (gc_encode_frame(data + pos, n, f, sizeof f, &fl) != GC_OK || !fl) fl = 0;
        pos += n;
        switch (op % 6) {
        case 0:
        case 1:
        case 2:
        case 3:
            if (fl) (void)st_router_input(r, (size_t)(op / 6) % 5, op & 0x40 ? 2 : 1, f, fl, now);
            break;
        case 4:
            if (fl) (void)st_router_other(r, f, fl, now);
            break;
        default:
            (void)st_router_timeout(r, now);
            (void)st_router_tick(r, now);
        }
    }
    st_router_free(r);
    return 0;
}
#elif FZ_CIBLE == 5
/* Commandes relues par les récepteurs simulés : une trame u-blox (VALSET) et des lignes ASCII. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_rx_list l = {0};
    st_sim_state st;
    ge_ds e = {0};
    ge_ds f = {0};
    ge_ds_catn(&f, (const char *)data, size);
    l.v = &f;
    l.n = 1;
    (void)st_rx_sim_ublox(&l, (st_rx_port)(size % 4), &st, &e);
    ge_ds_free(&e);
    st_rx_list lines = {0};
    ge_ds v[16] = {0};
    size_t a = 0;
    for (size_t i = 0; i <= size && lines.n < 16; i++) {
        if (i < size && data[i] != '\n') continue;
        ge_ds_catn(&v[lines.n], (const char *)data + a, i - a);
        if (!v[lines.n].s) ge_ds_cat(&v[lines.n], "");
        lines.n++;
        a = i + 1;
    }
    lines.v = v;
    (void)st_rx_sim_unicore(&lines, &st, &e);
    ge_ds_free(&e);
    (void)st_rx_sim_septentrio(&lines, &st, &e);
    ge_ds_free(&e);
    for (size_t i = 0; i < 16; i++) ge_ds_free(&v[i]);
    ge_ds_free(&f);
    return 0;
}
#elif FZ_CIBLE == 4
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_sniff s;
    (void)st_sniff_buf(data, size, &s);
    bool u;
    (void)st_hotplug_classify(&s, &u);
    ge_ds l = {0}, d = {0};
    st_utf8_lossy(&l, data, size < 200 ? size : 200);
    char *ex[2] = {(char *)"ublox", (char *)"rx-0001"};
    st_hotplug_chain_id(&d, l.s ? l.s : "", ex, 2);
    ge_ds_free(&d);
    st_hotplug_device_key(&d, l.s ? l.s : "");
    (void)st_hotplug_native_usb(l.s ? l.s : "", l.s);
    ge_ds_free(&d);
    ge_ds_free(&l);
    return 0;
}
#else
typedef struct {
    bool done;
    st_ntrip_conn *c;
} res_t;
static void nop_cb(void *arg) { (void)arg; }
static void on_conn(void *arg, st_ntrip_conn *c, st_ntrip_err *e)
{
    (void)e;
    res_t *r = arg;
    r->done = true;
    r->c = c;
}
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static int lis = -1;
    static uint16_t port;
    if (lis < 0) {
        lis = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
        socklen_t l = sizeof a;
        if (lis < 0 || bind(lis, (struct sockaddr *)&a, sizeof a) != 0 || listen(lis, 16) != 0 ||
            getsockname(lis, (struct sockaddr *)&a, &l) != 0)
            return 0;
        port = ntohs(a.sin_port);
    }
    if (!size) return 0;
    struct event_base *base = event_base_new();
    if (!base) return 0;
    st_ntrip_mode modes[] = {ST_NTRIP_CLIENT_V2, ST_NTRIP_SOURCE_V2, ST_NTRIP_SOURCE_V1};
    st_ntrip_ep ep = {.host = "127.0.0.1", .port = port, .user = "u", .password = "p", .agent = "fz"};
    res_t r = {0};
    st_ntrip_open *o = st_ntrip_connect(base, &ep, "MP", modes[data[0] % 3], on_conn, &r);
    int srv = -1;
    for (int k = 0; k < 2000 && !r.done; k++) {
        event_base_loop(base, EVLOOP_NONBLOCK | EVLOOP_ONCE);
        if (srv < 0) {
            srv = accept(lis, nullptr, nullptr);
            if (srv >= 0) {
                (void)!write(srv, data + 1, size - 1);
                shutdown(srv, SHUT_WR);
            }
        }
    }
    if (!r.done) st_ntrip_open_cancel(o);
    if (r.c) {
        st_ntrip_conn_watch(r.c, nop_cb, nullptr, nullptr);
        uint8_t buf[4096];
        for (int k = 0; k < 2000; k++) {
            event_base_loop(base, EVLOOP_NONBLOCK | EVLOOP_ONCE);
            size_t got;
            st_ntrip_err e = {0};
            int x = st_ntrip_conn_read(r.c, buf, sizeof buf, &got, &e);
            st_ntrip_err_free(&e);
            if (x < 0) break;
        }
        st_ntrip_conn_free(r.c);
    }
    if (srv >= 0) close(srv);
    event_base_free(base);
    return 0;
}
#endif
