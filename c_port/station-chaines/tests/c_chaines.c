/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C du moteur des chaînes : plafonds d'`AuthAttempts` (10 essais par
 * adresse et par minute, 1 024 adresses), champs NTRIP refusés, `Selector` sans récepteur. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "gc_test/harness.h"
#include "../src/st_capture.h"
#include "station/st_lcaster.h"
#include "../src/st_profil.h"
#include "../src/st_table.h"
#include "gnss_codec/gc_bits.h"
#include "../src/st_imu.h"
#include <fcntl.h>
#include "station/st_ntrip.h"
#include "station/st_route.h"
#include "station/st_chaines.h"
#include "station/st_shared.h"
#include "../src/st_rover.h"
#include "gnss_codec/gc_time.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_time.h"
#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_station.h"

#define CHECK(what, cond) ((cond) ? c_ok() : c_fail(what, #cond))

#include "../src/st_integrity.h"
#include "gnss_codec/gc_time.h"

static void check_integrity(void)
{
    st_integrity v = {0};
    gc_msm_header h = {.constellation = GC_GPS, .epoch.tow = 604799000};
    st_integrity_msm(&v, &h);
    h.epoch.tow = 0;
    h.multiple_message = true;
    st_integrity_msm(&v, &h);
    h.epoch = (gc_msm_epoch){.kind = GC_EPOCH_BDS_TOW, .tow = 604786000};
    h.constellation = GC_BEIDOU;
    st_integrity_msm(&v, &h);
    h.constellation = GC_GLONASS;
    h.epoch = (gc_msm_epoch){.kind = GC_EPOCH_GLONASS, .tod_ms = 10800000 - gc_current_gps_utc_leap_s()*1000};
    st_integrity_msm(&v, &h);
    CHECK("semaine, minuit et échelles de temps", !v.backwards && !v.mixed && v.msm == 4);
    h.multiple_message = false;
    h.constellation = GC_GALILEO;
    h.epoch = (gc_msm_epoch){.tow = 1000};
    st_integrity_msm(&v, &h);
    h.epoch.tow = 500;
    st_integrity_msm(&v, &h);
    CHECK("écart entre constellations et retour de temps", v.mixed == 1 && v.backwards == 1);
    h.station_id++;
    h.epoch.tow = 0;
    st_integrity_msm(&v, &h);
    CHECK("nouvel identifiant", v.backwards == 1);
    gc_station_position p = {.x = 4000000};
    st_integrity_position(&v, &p, 0);
    p.x += 0.1;
    st_integrity_position(&v, &p, 1000);
    CHECK("attendre une confirmation", !v.changes);
    p.itrf_year++;
    st_integrity_position(&v, &p, 6000);
    CHECK("durée bornée par les observations", v.confirmed && v.last_offset_ms - v.first_offset_ms == 5000);
    CHECK("différence persistante et repère", v.changes == 1 && v.frames == 1);
    st_integrity_position(&v, &p, 5000);
    CHECK("horloge en recul, nouvelle série", !v.confirmed);
    p.station_id++;
    st_integrity_position(&v, &p, 7000);
    CHECK("autre base", v.changes == 1 && !v.displaced);
}

void c_rtcm_sortie(void);
void c_continuite_ntrip(void);
void c_secours(void);

static void sink(void *arg, const uint8_t *f, size_t n)
{
    (void)arg;
    (void)f;
    (void)n;
}

/* Trame 1033 complète annoncée par un récepteur. */
static size_t frame_1033(const char *model, const char *fw, uint8_t *out, size_t cap)
{
    gc_receiver_info *i = calloc(1, sizeof *i);
    uint8_t pl[GC_1033_MAX_LEN];
    size_t pn = 0, n = 0;
    if (!i) return 0;
    i->station_id = 7;
    gc_rtcm_str_set(&i->antenna, "TRM57971.00", 11);
    gc_rtcm_str_set(&i->receiver, model, strlen(model));
    gc_rtcm_str_set(&i->firmware, fw, strlen(fw));
    if (gc_encode_1033(i, pl, sizeof pl, &pn) != GC_OK || gc_encode_frame(pl, pn, out, cap, &n) != GC_OK) n = 0;
    free(i);
    return n;
}

typedef struct {
    int count;
    bool closed, valid;
    uint16_t last;
} receipt;

static void inspect(void *arg, const uint8_t *f, size_t n)
{
    receipt *v = arg;
    v->count++;
    v->last = gc_frame_msg_type(f, n);
    v->closed = n > 9 && !(f[9] & 2);
    v->valid = n >= 6 && gc_crc24q(f, n) == 0;
}

void c_fin_ntrip(void);

static bool msm(st_router *r, unsigned type, unsigned epoch, bool more, int64_t now)
{
    uint8_t pl[22] = {0}, f[28];
    gc_bitwriter w;
    gc_bw_init(&w, pl, sizeof pl);
    gc_bw_u(&w, type, 12);
    gc_bw_u(&w, 7, 12);
    gc_bw_u(&w, epoch, 30);
    gc_bw_bool(&w, more);
    size_t n;
    return gc_encode_frame(pl, sizeof pl, f, sizeof f, &n) == GC_OK && st_router_input(r, 0, 1, f, n, now);
}

static void c_interleaved(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\n[pipeline.filter]\ndrop_types=[1097,1127]\n"
                               "[pipeline.station]\nstation_id=7\necef=[6378137.0,0.0,0.0]\n"
                               "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:9\"\n";
    st_config cfg;
    st_pipeline_status ps = {.id = "base"};
    receipt v = {0};
    st_mode_herite_set(false);
    bool ok = st_config_parse(toml, sizeof toml - 1, &cfg);
    CHECK("messages intercalés, configuration", ok);
    if (!ok) goto end;
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, inspect, sink, &v);
    CHECK("messages intercalés, routeur", r);
    if (r) {
        const uint16_t types[] = {1230, 1019, 1005};
        int64_t now = 1790000000000LL;
        for (size_t j = 0; j < 3; j++, now += 1000) {
            v = (receipt){0};
            CHECK("1077 retenue", msm(r, 1077, 15000, true, now) && !v.count);
            if (types[j] == 1005) {
                CHECK("injection", st_router_tick(r, now + 1));
            } else {
                uint8_t pl[61] = {0}, f[67];
                size_t n;
                pl[0] = (uint8_t)(types[j] >> 4);
                pl[1] = (uint8_t)(types[j] << 4);
                pl[2] = 7;
                CHECK("message intermédiaire", gc_encode_frame(pl, j ? 61 : 4, f, sizeof f, &n) == GC_OK &&
                      st_router_input(r, 0, 1, f, n, now + 1));
            }
            CHECK("message transmis seul devant la 1077", v.count == 1 && v.last == types[j] && v.valid);
            CHECK("1127 écartée, fin sur la 1077", msm(r, 1127, 1000, false, now + 2) &&
                  v.count == 2 && v.last == 1077 && v.closed && v.valid);
        }
        unsigned tod = 10801000u - 1000u * (unsigned)gc_current_gps_utc_leap_s();
        for (unsigned j = 0; j < 3; j++, now += 1000) {
            v = (receipt){0};
            unsigned day = j == 2 ? 0u : 7u;
            CHECK("1087 GLONASS retenue", msm(r, 1087, (day << 27) | tod, true, now) && !v.count);
            CHECK("jour inconnu, heure différente ou jour connu différent",
                  msm(r, 1097, 86401000u + (j == 1), false, now + 1) &&
                  v.count == 1 && v.last == 1087 && v.closed == (j == 0) && v.valid);
        }
        st_router_free(r);
    }
    st_config_free(&cfg);
end:
    st_mode_herite_set(true);
}

static void c_tail(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\n[pipeline.filter]\ndrop_types=[1097,1127]\n"
                               "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:9\"\n";
    st_config cfg;
    st_pipeline_status ps = {0};
    receipt v = {0};
    st_mode_herite_set(false);
    bool ok = st_config_parse(toml, sizeof toml - 1, &cfg);
    CHECK("fin MSM, configuration", ok);
    if (!ok) goto end;
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, inspect, sink, &v);
    CHECK("fin MSM, routeur", r);
    if (r) {
        uint8_t pl[22] = {0x43, 0x50, 7, 0, 0, 15, 162}, f[64];
        size_t n;
        for (int j = 0; j < 3; j++) {
            v = (receipt){0};
            int64_t now = 1000 + j * 1000;
            pl[0] = 0x43; pl[1] = 0x50; pl[2] = 7; pl[6] = 162;
            CHECK("fin MSM, première", gc_encode_frame(pl, sizeof pl, f, sizeof f, &n) == GC_OK &&
                  st_router_input(r, 0, 1, f, n, now));
            pl[0] = 0x44; pl[1] = 0x90; pl[2] = j == 1 ? 8 : 7; pl[6] = 160;
            if (j != 2)
                CHECK("fin MSM, dernière", gc_encode_frame(pl, sizeof pl, f, sizeof f, &n) == GC_OK &&
                      st_router_input(r, 0, 1, f, n, now + 1));
            CHECK("fin MSM, délai", st_router_timeout(r, now + 500));
            CHECK("DF393 et CRC après filtrage, autre station ou silence", v.count == 1 && v.valid && v.closed == (j == 0));
        }
        st_router_free(r);
    }
    st_config_free(&cfg);
end:
    st_mode_herite_set(true);
}

/* Sur une liaison lente, la fin de l'époque arrive plus de 180 ms après la trame gardée ; un complément en
 * retard peut aussi la retenir. L'attente totale reste bornée. */
static void c_tail_slow(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\n[pipeline.filter]\ndrop_types=[1097,1127]\n"
                               "[pipeline.complete]\nfrom=[\"B\"]\n"
                               "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:9\"\n"
                               "[[pipeline]]\nid=\"B\"\n[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10\"\n";
    st_mode_herite_set(false);
    for (int complete = 0; complete < 2; complete++) {
        st_config cfg;
        st_pipeline_status ps = {.id = "base"};
        receipt v = {0};
        bool ok = st_config_parse(toml, sizeof toml - 1, &cfg);
        CHECK("fin MSM lente, configuration", ok);
        if (!ok) break;
        cfg.pipelines[0].has_complete = complete;
        st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, inspect, sink, &v);
        CHECK("fin MSM lente, routeur", r);
        const int64_t t0 = 1790000000000LL;
        for (int j = 0; r && j < 6; j++) {
            int64_t now = t0 + j * 1000, d;
            unsigned tow = (unsigned)gc_gps_tow_ms(now), late = complete ? 10 : 150;
            v = (receipt){0};
            ok = msm(r, 1077, tow, true, now) && (complete || msm(r, 1097, tow, true, now + late)) &&
                 !v.count && st_router_deadline(r, &d) && d >= now + late + 180 &&
                 st_router_timeout(r, now + 200) && !v.count &&
                 msm(r, 1127, tow - 14000, false, now + (complete ? 10 : 260)) &&
                 st_router_timeout(r, now + 320);
            CHECK("fin MSM lente, époque refermée", ok && v.count == 1 && v.last == 1077 && v.closed && v.valid);
            uint8_t pl[22] = {0x43, 0xf0, 8, (uint8_t)(tow >> 22), (uint8_t)(tow >> 14), (uint8_t)(tow >> 6),
                              (uint8_t)((tow & 0x3f) << 2)}, f[28];
            size_t n;
            if (complete)
                CHECK("fin MSM lente, complément", gc_encode_frame(pl, sizeof pl, f, sizeof f, &n) == GC_OK &&
                      st_router_other(r, f, n, now + 350));
        }
        if (r && !complete) {
            int64_t now = t0 + 10000;
            unsigned tow = (unsigned)gc_gps_tow_ms(now);
            v = (receipt){0};
            ok = msm(r, 1077, tow, true, now);
            for (int k = 1; k < 5; k++) ok = ok && msm(r, 1097, tow, true, now + k * 120) && !v.count;
            CHECK("fin MSM lente, attente bornée", ok && st_router_timeout(r, now + 500) && v.count == 1 && !v.closed);
        }
        if (r) st_router_free(r);
        st_config_free(&cfg);
    }
    st_mode_herite_set(true);
}

/* Propre au C (données Vigie) : matériel annoncé dans le 1033 du récepteur, lu avant réécriture. */
static void c_announced(void)
{
    static const char T[] = "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"serial\"\n"
                            "device = \"/dev/ttyACM0\"\nbaud = 115200\n";
    st_config cfg;
    CHECK("annonce : configuration", st_config_parse(T, sizeof T - 1, &cfg));
    st_pipeline_status ps = {.id = "base"};
    int64_t sw[256];
    ps.switch_times_ms = sw;
    st_router *r = st_router_new(&cfg, &cfg.pipelines[0], &ps, sink, sink, nullptr);
    CHECK("annonce : routeur", r != nullptr);
    uint8_t f[GC_MAX_FRAME];
    size_t n = frame_1033("SEPT MOSAIC-X5\x01  ", "4.14.4", f, sizeof f);
    CHECK("annonce : trame", n > 0);
    CHECK("annonce : rien avant", !ps.announced.has);
    /* Une époque d'observations (MSM4 sans satellite) rend l'entrée active. */
    static const uint8_t MSM[] = {0x43, 0x20, 0x07, 0x00, 0x00, 0x0f, 0xa0, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t m[64];
    size_t mn = 0;
    CHECK("annonce : époque", gc_encode_frame(MSM, sizeof MSM, m, sizeof m, &mn) == GC_OK);
    if (r && n && mn) {
        (void)st_router_input(r, 0, 1, m, mn, 900);
        (void)st_router_input(r, 0, 1, f, n, 1000);
        CHECK("annonce : modèle, micrologiciel, antenne",
              ps.announced.has && ps.announced.at_ms == 1000 && !strcmp(ps.announced.receiver, "SEPT MOSAIC-X5") &&
                  !strcmp(ps.announced.firmware, "4.14.4") && !strcmp(ps.announced.antenna, "TRM57971.00") &&
                  !ps.announced.receiver_serial[0]);
        n = frame_1033("U-BLOX ZED-F9P", "HPG 1.32", f, sizeof f);
        (void)st_router_input(r, 0, 1, f, n, 2000);
        CHECK("annonce : remplacée", !strcmp(ps.announced.receiver, "U-BLOX ZED-F9P") && ps.announced.at_ms == 2000);
        uint8_t ref[19] = {0x3e, 0xd0, 7};
        CHECK("intégrité : référence reçue", gc_encode_frame(ref, sizeof ref, f, sizeof f, &n) == GC_OK &&
              st_router_input(r, 0, 1, f, n, 2100));
        sj *diag = st_integrity_json(r);
        uint64_t refs;
        CHECK("intégrité : référence comptée une seule fois",
              sj_as_u64(sj_get(diag, "references"), &refs) && refs == 1);
        sj_free(diag);
        CHECK("intégrité : nouvelle session", st_router_input(r, 0, 2, m, mn, 2200));
        diag = st_integrity_json(r);
        CHECK("intégrité : ancienne référence oubliée",
              sj_as_u64(sj_get(diag, "references"), &refs) && refs == 0);
        sj_free(diag);
    }
    st_router_free(r);
    st_config_free(&cfg);
}

typedef struct {
    uint16_t ids[3];
    unsigned flags;
    size_t input;
    bool bad;
} id_trace;

static void check_id(void *arg, const uint8_t *f, size_t n)
{
    id_trace *v = arg;
    if (n < 9 || gc_crc24q(f, n)) {
        v->bad = true;
        return;
    }
    unsigned flag = gc_frame_msg_type(f, n) == 1005 ? 1u : 2u;
    uint16_t id = (uint16_t)(((f[4] & 15u) << 8) | f[5]);
    if (v->ids[v->input] != UINT16_MAX && v->ids[v->input] != id) v->bad = true;
    v->ids[v->input] = id;
    v->flags |= flag;
}

/* Deux ou trois entrées directes sans identifiant imposé. Laisser expirer
 * la sélection entre les passages pour vérifier aussi le retour de chacune. */
static bool distinct_ids(uint16_t first, uint16_t second, uint16_t third)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10243\"\n";
    st_config cfg;
    if (!st_config_parse(toml, sizeof toml - 1, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "base", .switch_times_ms = sw};
    id_trace v = {.ids = {UINT16_MAX, UINT16_MAX, UINT16_MAX}};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, check_id, sink, &v);
    uint16_t ids[] = {first, second, third};
    bool ok = r != nullptr;
    for (int step = 0; ok && step < 6; step++) {
        v.input = (size_t)step % 3;
        v.flags = 0;
        int64_t now = 1000 + step * 20000;
        uint16_t id = ids[v.input];
        uint8_t f[64], pl[32] = {0x43, (uint8_t)(0x50 | (id >> 8)), (uint8_t)id};
        size_t n, pn;
        gc_station_position pos = {.msg_type = 1005, .station_id = id, .x = 6378137, .y = 500 * (double)v.input};
        ok = st_router_tick(r, now - 1) &&
             gc_encode_frame(pl, 22, f, sizeof f, &n) == GC_OK &&
             st_router_input(r, v.input, 1, f, n, now) &&
             gc_encode_1005(&pos, pl, sizeof pl, &pn) == GC_OK &&
             gc_encode_frame(pl, pn, f, sizeof f, &n) == GC_OK &&
             st_router_input(r, v.input, 1, f, n, now + 1) &&
             v.flags == 3 && !v.bad;
    }
    ok = ok && v.ids[0] == first && v.ids[0] != v.ids[1] && v.ids[0] != v.ids[2] &&
         v.ids[1] != v.ids[2];
    if (first == 8 && second == 10) ok = ok && v.ids[1] == 11 && v.ids[2] == 14;
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

/* Le premier récepteur entendu prend son numéro habituel (annoncé + rang), même si c'est le secours : le
 * principal en prend alors un autre, sans collision, et chacun garde le sien au fil des bascules.
 * `position` : numéro des 1005 du principal, différent de celui de ses MSM chez certains récepteurs. */
typedef struct { uint16_t msm[2], pos[2]; size_t input; bool bad; } id_ordre;
static void noter_ordre(void *arg, const uint8_t *f, size_t n)
{
    id_ordre *v = arg;
    uint16_t t = gc_frame_msg_type(f, n), id = (uint16_t)((f[4] & 15) << 8 | f[5]);
    uint16_t *own = t == 1005 ? &v->pos[v->input] : &v->msm[v->input];
    if (*own != UINT16_MAX && *own != id) v->bad = true;
    *own = id;
}

/* `type` : 1077, ou 1004 (observations d'un récepteur RTCM 3.0). */
static bool ordre_ids(unsigned type, bool secours_dabord, uint16_t position, uint16_t principal, uint16_t secours)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n";
    st_config cfg;
    if (!st_config_parse(toml, sizeof toml - 1, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "base", .switch_times_ms = sw};
    id_ordre v = {{UINT16_MAX, UINT16_MAX}, {UINT16_MAX, UINT16_MAX}, 0, false};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, noter_ordre, sink, &v);
    bool ok = r != nullptr;
    for (int step = 0; ok && step < 8; step++) {
        v.input = (size_t)((step + secours_dabord) % 2);
        int64_t now = 1000 + step * 20000;
        uint16_t id = v.input ? 7 : 8;
        ok = st_router_tick(r, now - 1);
        /* Deux époques, chacune suivie de la position : la dernière trame avant la coupure est une 1005. */
        for (int j = 0; ok && j < 2; j++) {
            uint8_t f[64], pl[32] = {(uint8_t)(type >> 4), (uint8_t)(type << 4), (uint8_t)id};
            size_t n, pn;
            gc_station_position pos = {.msg_type = 1005, .station_id = v.input ? id : position, .x = 6378137};
            ok = gc_encode_frame(pl, 22, f, sizeof f, &n) == GC_OK &&
                 st_router_input(r, v.input, 1, f, n, now + j * 1000) &&
                 gc_encode_1005(&pos, pl, sizeof pl, &pn) == GC_OK &&
                 gc_encode_frame(pl, pn, f, sizeof f, &n) == GC_OK &&
                 st_router_input(r, v.input, 1, f, n, now + j * 1000 + 1);
        }
    }
    ok = ok && !v.bad && v.msm[0] == principal && v.msm[1] == secours && v.pos[1] == secours;
    if (!ok) fprintf(stderr, "numéros : principal %u, secours %u\n", v.msm[0], v.msm[1]);
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

static void c_identifiants(void)
{
    st_mode_herite_set(false);
    CHECK("identifiants distincts malgré 8, 7, 6", distinct_ids(8, 7, 6));
    CHECK("identifiants sur douze bits", distinct_ids(0, 4095, 4094));
    CHECK("pas de collision, numérotation inchangée", distinct_ids(8, 10, 12));
    CHECK("principal entendu d'abord : il garde 8", ordre_ids(1077, false, 8, 8, 9));
    CHECK("secours entendu d'abord : il part sous 8 (7 + 1), le principal sous 9", ordre_ids(1077, true, 8, 9, 8));
    CHECK("position du principal sous un autre numéro : pas de collision", ordre_ids(1077, false, 0, 8, 9));
    CHECK("observations 1004, position sous un autre numéro : pas de collision", ordre_ids(1004, false, 0, 8, 9));
    st_mode_herite_set(true);
}

/* Relance des sources NTRIP (`POST /api/outputs/reconnect`) : un fichier rejoué en boucle
 * alimente une source NTRIP vers un port fermé ; elle passe en attente (`retry`), la relance
 * remet l'attente à zéro. */
typedef struct {
    st_chaines *ch;
    st_shared *sh;
    struct event_base *base;
    int step;
    size_t relaunched;
    int64_t retry_before, retry_after;
    bool waited;
} rc_t;

static void rc_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    rc_t *t = arg;
    st_output_status *os = st_shared_output_mut(t->sh, 0, 0);
    t->step++;
    if (!t->waited && os && os->state && !strcmp(os->state, "retry") && os->has_next_retry_ms) {
        t->waited = true;
        t->retry_before = os->next_retry_ms;
        t->relaunched = st_chaines_reconnect_now(t->ch);
        t->retry_after = os->has_next_retry_ms ? os->next_retry_ms : -1;
    }
    if (t->waited || t->step > 200) event_base_loopbreak(t->base);
}

void c_vigie_reprise(void);

static bool nouvelle_base(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:9\"\n"
        "[[pipeline.output]]\nkind=\"ntrip_caster\"\nlisten=\"127.0.0.1:8\"\nmountpoint=\"B\"\n";
    st_config cfg;
    if (!st_config_parse(toml, sizeof toml - 1, &cfg)) return false;
    st_pipeline_status ps = {.id = "base"};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, sink, sink, nullptr);
    bool ok = r != nullptr;
    /* 1005 puis MSM de 7, de 8, retour à 7 sans position, puis reconnexion de 8. */
    uint8_t f[64], pos[64], pl[22] = {0};
    size_t n, pn = 0;
    for (int i = 0; ok && i < 4; i++) {
        uint8_t id = (uint8_t)(7 + i % 2);
        int64_t now = 1000 + 1000 * i;
        if (i < 2) {
            pl[0] = 0x3e; pl[1] = 0xd0; pl[2] = id;
            ok = gc_encode_frame(pl, 19, pos, sizeof pos, &pn) == GC_OK &&
                 st_router_input(r, 0, 1, pos, pn, now);
            if (i == 1) ok = ok && !st_router_reference(r, 0, now);
        }
        pl[0] = 0x43; pl[1] = 0x50; pl[2] = id;
        ok = ok && gc_encode_frame(pl, sizeof pl, f, sizeof f, &n) == GC_OK &&
             st_router_input(r, 0, i == 3 ? 2 : 1, f, n, now + 1);
        st_router_prime(r, now + 2);
        const gc_frame *v = st_router_reference(r, 0, now + 2);
        ok = ok && (i < 2 ? v && v->len == pn && !memcmp(v->raw, pos, pn) : !v);
    }
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

static void c_position_initiale(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\n[pipeline.station]\n"
                               "station_id=7\necef=[6378137.0,0.0,0.0]\nantenna_height_m=0.25\n"
                               "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:9\"\n"
                               "[[pipeline.output]]\nkind=\"ntrip_caster\"\nlisten=\"127.0.0.1:8\"\nmountpoint=\"B\"\n";
    st_config cfg;
    st_mode_herite_set(false);
    bool ok = st_config_parse(toml, sizeof toml - 1, &cfg);
    CHECK("nouvelle base, conserver uniquement sa 1005", nouvelle_base());
    CHECK("références, configuration", ok);
    if (!ok) goto end;
    st_pipeline_status ps = {.id = "base"};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, sink, sink, nullptr);
    CHECK("références, routeur", r);
    if (r) {
        uint8_t f[64], pl[22] = {0x3e, 0xd0, 7};
        size_t n;
        CHECK("références, position avant MSM", gc_encode_frame(pl, 19, f, sizeof f, &n) == GC_OK &&
              st_router_input(r, 0, 1, f, n, 1000));
        pl[0] = 0x43; pl[1] = 0x20;
        CHECK("références, activation", gc_encode_frame(pl, sizeof pl, f, sizeof f, &n) == GC_OK &&
              st_router_input(r, 0, 1, f, n, 1010));
        CHECK("références, type réellement émis", ps.n_types == 2 && ps.types[0].type == 1006 && ps.rewritten);
        CHECK("références, disponible", st_router_reference(r, 0, 1011));
        CHECK("références, silence", !st_router_reference(r, 0, 31011));
        CHECK("références, autre connexion", st_router_input(r, 0, 2, f, n, 1020) &&
              !st_router_reference(r, 0, 1020));
        st_router_free(r);
    }
    st_config_free(&cfg);
end:
    st_mode_herite_set(true);
}

static void c_reconnect(void)
{
    char dir[] = "/tmp/c-chaines-relance-XXXXXX";
    if (!mkdtemp(dir)) return;
    static const uint8_t MSM[] = {0x43, 0x20, 0x07, 0x00, 0x00, 0x0f, 0xa0, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t m[64];
    size_t mn = 0;
    char path[256];
    snprintf(path, sizeof path, "%s/flux.rtcm3", dir);
    FILE *f = fopen(path, "wb");
    if (f && gc_encode_frame(MSM, sizeof MSM, m, sizeof m, &mn) == GC_OK)
        for (int k = 0; k < 50; k++) fwrite(m, 1, mn, f);
    if (f) fclose(f);
    char toml[2048];
    snprintf(toml, sizeof toml,
             "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"file\"\npath = \"%s\"\n"
             "realtime = true\nrepeat = true\n[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"127.0.0.1\"\n"
             "port = 9\nmountpoint = \"RELANCE\"\n[[pipeline]]\nid = \"suspendue\"\nenabled = false\n"
             "[[pipeline.input]]\nkind = \"file\"\npath = \"%s\"\n[[pipeline.output]]\nkind = \"ntrip\"\n"
             "host = \"127.0.0.1\"\nport = 9\nmountpoint = \"ARRET\"\n",
             path, path);
    st_config cfg;
    bool ok = st_config_parse(toml, strlen(toml), &cfg);
    CHECK("relance : configuration", ok);
    if (!ok) return;
    rc_t t = {.base = event_base_new()};
    t.sh = t.base ? st_shared_new(&cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts co = {0};
    t.ch = t.sh ? st_chaines_start(t.base, &cfg, dir, t.sh, &co) : nullptr;
    CHECK("relance : chaînes lancées", t.ch != nullptr);
    CHECK("relance : rien en attente au départ", st_chaines_reconnect_now(t.ch) == 0);
    CHECK("relance : sans moteur", st_chaines_reconnect_now(nullptr) == 0);
    /* Enregistrements (page Vigie) : aucune sortie RINEX avec envoi dans ces chaînes. */
    CHECK("renvoi RINEX : aucune sortie RINEX avec envoi", st_chaines_push_retry_now(t.ch) == 0);
    CHECK("renvoi RINEX : sans moteur", st_chaines_push_retry_now(nullptr) == 0);
    struct event *tick = t.ch ? event_new(t.base, -1, EV_PERSIST, rc_tick, &t) : nullptr;
    struct timeval tv = {0, 50000};
    if (tick && event_add(tick, &tv) == 0) event_base_dispatch(t.base);
    CHECK("relance : source en attente après un refus", t.waited);
    if (t.sh) {
        sj *v = st_shared_rtcm(t.sh);
        const sj *outs = sj_get(v, "outputs");
        const sj *types = sj_get(sj_at(outs, 0), "types");
        bool known = false;
        CHECK("RTCM : sortie active et chaîne suspendue", sj_as_bool(sj_get(v, "known"), &known) && known &&
                                                     sj_len(outs) == 2 && sj_len(types) == 4);
        const sj *last = sj_at(types, 3);
        uint64_t type, sent;
        bool produced, pending;
        CHECK("RTCM : une connexion refusée ne crédite aucune trame et ne laisse pas de fausse attente",
              sj_as_u64(sj_get(last, "type"), &type) && type == 1074 &&
              sj_as_bool(sj_get(last, "produced"), &produced) && produced &&
              sj_as_bool(sj_get(last, "pending"), &pending) && !pending &&
              sj_as_u64(sj_get(last, "sent"), &sent) && !sent && sj_is_null(sj_get(last, "last_ms")));
        sj_free(v);
    }
    CHECK("relance : une source relancée, attente remise à zéro",
          t.relaunched == 1 && t.retry_after >= 0 && t.retry_after <= t.retry_before);
    if (tick) event_free(tick);
    if (t.ch) {
        st_chaines_stop(t.ch);
        for (int k = 0; k < 100 && !st_chaines_finished(t.ch); k++) event_base_loop(t.base, EVLOOP_NONBLOCK);
        st_chaines_free(t.ch);
    }
    if (t.sh) {
        sj *v = st_shared_rtcm(t.sh);
        bool known;
        CHECK("RTCM : le moteur arrêté ne donne plus de relevé",
              sj_as_bool(sj_get(v, "known"), &known) && !known && sj_len(sj_get(v, "outputs")) == 0);
        sj_free(v);
    }
    st_shared_free(t.sh);
    if (t.base) event_base_free(t.base);
    st_config_free(&cfg);
    unlink(path);
    rmdir(dir);
}

/* Sortie RTCM brute : le vieux jour est purgé AVANT d'ouvrir le fichier du jour, donc même quand
 * l'ouverture échoue (disque plein ; ici, un fichier à la place du dossier du jour). */
typedef struct {
    struct event_base *base;
    st_shared *sh;
    int step;
    const char *vieux; /* heure pas sûre au départ : elle le devient ensuite, le vieux jour doit être encore là */
    bool garde, sure;
} fp_t;

static void fp_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    fp_t *t = arg;
    const st_output_status *os = st_shared_output_mut(t->sh, 0, 0);
    if (t->vieux) {
        struct stat sb;
        ++t->step;
        if (!t->sure) {
            /* Une seconde au moins, puis jusqu'à l'ouverture refusée : elle tarde sur une machine lente. */
            if (t->step >= 20 && os && os->state && !strcmp(os->state, "error")) {
                t->garde = stat(t->vieux, &sb) == 0;
                setenv("ST_HORLOGE_ETAT", "synchro", 1);
                t->sure = true;
                t->step = 0;
            } else if (t->step > 600) {
                event_base_loopbreak(t->base);
            }
            return;
        }
        if (t->step > 200 || stat(t->vieux, &sb) != 0) event_base_loopbreak(t->base);
        return;
    }
    if (++t->step > 200 || (os && os->state && !strcmp(os->state, "error"))) event_base_loopbreak(t->base);
}

static void put_text(const char *path, const char *s, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (f) fwrite(s, 1, n, f);
    if (f) fclose(f);
}

static void c_imu(void)
{
    char dir[] = "/tmp/c-imu-XXXXXX", path[128];
    CHECK("refus hors tube", !st_imu_open("/dev/null", true) && !st_imu_open(nullptr, false));
    if (!mkdtemp(dir)) { CHECK("dossier IMU", false); return; }
    snprintf(path, sizeof path, "%s/mesures", dir);
    CHECK("tube IMU", !mkfifo(path, 0600));
    st_imu *s = st_imu_open(path, true);
    int w = open(path, O_WRONLY | O_NONBLOCK);
    CHECK("connexion IMU", s && w >= 0);
    if (s && w >= 0) {
        for (unsigned i = 1; i <= 5; i++) {
            CHECK("simulation IMU", write(w, "0 0 1000\n", 9) == 9);
            st_imu_poll(s, i * 1000);
        }
        CHECK("référence stable", s->baseline == 5 && !s->alarm);
        st_imu_feed(s, "0 0 ", 4, 6000);
        st_imu_feed(s, "2200\n0 0 2200\n", 14, 6000);
        CHECK("choc unique", s->shocks == 1 && !s->alarm);
        const char tilt[] = "174 0 985\n";
        for (unsigned i = 0; i < 80; i++) st_imu_feed(s, tilt, sizeof tilt - 1, 7000);
        CHECK("rafale sans alerte", !s->alarm);
        for (unsigned i = 8; i <= 17; i++) st_imu_feed(s, tilt, sizeof tilt - 1, i * 1000);
        CHECK("inclinaison durable", s->angle > 9 && s->angle < 11 && s->alarm);
        CHECK("capteur absent", !st_imu_fresh(s, 21000));
        st_imu_feed(s, "0 0 1000\n", 9, 22000);
        CHECK("retour au repos", !s->alarm && st_imu_fresh(s, 22000));
        char bad[100] = {0};
        bad[99] = '\n';
        st_imu_feed(s, bad, sizeof bad, 23000);
        st_imu_feed(s, "32001 0 0\n", 10, 23000);
        CHECK("entrées invalides", s->rejected == 2);
    }
    if (w >= 0) close(w);
    st_imu_free(s);
    unlink(path);
    rmdir(dir);
}

static void c_rover(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\ninput=[]\n"
                               "[[pipeline.output]]\nkind=\"ntrip\"\nhost=\"127.0.0.1\"\nmountpoint=\"A\"\n"
                               "[[pipeline.output]]\nkind=\"ntrip\"\nhost=\"127.0.0.1\"\nmountpoint=\"B\"\n"
                               "rover_check=true\n";
    st_config cfg;
    bool ok = st_config_parse(toml, sizeof toml - 1, &cfg);
    CHECK("rover actif sur la seule sortie choisie", ok && !cfg.pipelines[0].outputs[0].rover_check &&
          cfg.pipelines[0].outputs[1].rover_check);
    if (ok) st_config_free(&cfg);
    st_sample a = {0}, b = {0};
    st_rover rover = {.active = &a};
    st_rover_start(&rover, &b, nullptr, nullptr, nullptr, false, 1);
    CHECK("rover unique", rover.active == &a && !b.state);
    for (int i = 0; i < 2; i++) {
        int64_t now = 1790000000000LL + i * 1000;
        uint32_t t = (uint32_t)gc_gps_tow_ms(now);
        uint8_t pl[30] = {0x43, 0x20, 7, (uint8_t)(t >> 22), (uint8_t)(t >> 14),
                          (uint8_t)(t >> 6), (uint8_t)(t << 2), [9] = 64, [17] = 64, [21] = 64};
        gc_frame f;
        CHECK("rover, trame", gc_encode_frame(pl, sizeof pl, f.raw, sizeof f.raw, &f.len) == GC_OK);
        CHECK("rover, trame étrangère", !st_rover_observe(&rover, f.raw, f.len, now));
        st_sample_sent(&a, f.raw, f.len);
        CHECK("rover, trop ancienne", !st_rover_observe(&rover, f.raw, f.len, now + 8000));
        CHECK("rover, fragment", !st_rover_observe(&rover, f.raw, 4, now));
        CHECK("rover, progrès confirmé", st_rover_observe(&rover, f.raw + 4, f.len - 4, now) == (i == 1));
        if (!i) CHECK("rover, répétition", !st_rover_observe(&rover, f.raw, f.len, now + 1));
    }
    st_rover_stop(&rover);
}

void c_enreg(void);
static void c_purge_avant_ouverture(bool sure)
{
    setenv("ST_HORLOGE_ETAT", sure ? "synchro" : "non", 1);
    char dir[] = "/tmp/c-chaines-purge-XXXXXX";
    if (!mkdtemp(dir)) return;
    static const uint8_t MSM[] = {0x43, 0x20, 0x07, 0x00, 0x00, 0x0f, 0xa0, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t m[64];
    size_t mn = 0;
    CHECK("purge RTCM : trame", gc_encode_frame(MSM, sizeof MSM, m, sizeof m, &mn) == GC_OK);
    char flux[256], vieux[256], fichier[256], jour[2][256], arch[256], toml[1024];
    snprintf(flux, sizeof flux, "%s/flux.rtcm3", dir);
    put_text(flux, (const char *)m, mn);
    snprintf(arch, sizeof arch, "%s/archives", dir);
    snprintf(vieux, sizeof vieux, "%s/archives/20200101", dir);
    snprintf(fichier, sizeof fichier, "%s/archives/20200101/00.rtcm3", dir);
    (void)mkdir(arch, 0755);
    (void)mkdir(vieux, 0755);
    put_text(fichier, "x", 1);
    for (int k = 0; k < 2; k++) { /* aujourd'hui, et demain si minuit passe pendant l'essai */
        time_t s = time(nullptr) + k * 86400;
        struct tm g;
        char d[16];
        gmtime_r(&s, &g);
        strftime(d, sizeof d, "%Y%m%d", &g);
        snprintf(jour[k], sizeof jour[k], "%s/archives/%s", dir, d);
        put_text(jour[k], "x", 1);
    }
    snprintf(toml, sizeof toml,
             "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"file\"\npath = \"%s\"\n"
             "realtime = true\nrepeat = true\n[[pipeline.output]]\nkind = \"file\"\ndir = \"archives\"\n"
             "keep_days = 1\n", flux);
    st_config cfg;
    bool ok = st_config_parse(toml, strlen(toml), &cfg);
    CHECK("purge RTCM : configuration", ok);
    if (!ok) return;
    fp_t t = {.base = event_base_new(), .vieux = sure ? nullptr : vieux};
    t.sh = t.base ? st_shared_new(&cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts co = {0};
    st_chaines *ch = t.sh ? st_chaines_start(t.base, &cfg, dir, t.sh, &co) : nullptr;
    CHECK("purge RTCM : chaîne lancée", ch != nullptr);
    struct event *tick = ch ? event_new(t.base, -1, EV_PERSIST, fp_tick, &t) : nullptr;
    struct timeval tv = {0, 50000};
    if (tick && event_add(tick, &tv) == 0) event_base_dispatch(t.base);
    const st_output_status *os = t.sh ? st_shared_output_mut(t.sh, 0, 0) : nullptr;
    CHECK("purge RTCM : fichier du jour impossible à ouvrir", os && os->state && !strcmp(os->state, "error"));
    struct stat sb;
    CHECK("purge RTCM : vieux jour purgé avant l'ouverture", stat(vieux, &sb) != 0);
    CHECK("purge RTCM : heure pas sûre, rien d'effacé ; dès qu'elle l'est, la purge due se fait", sure || t.garde);
    unsetenv("ST_HORLOGE_ETAT");
    if (tick) event_free(tick);
    if (ch) {
        st_chaines_stop(ch);
        for (int k = 0; k < 100 && !st_chaines_finished(ch); k++) event_base_loop(t.base, EVLOOP_NONBLOCK);
        st_chaines_free(ch);
    }
    st_shared_free(t.sh);
    if (t.base) event_base_free(t.base);
    st_config_free(&cfg);
    unlink(fichier);
    rmdir(vieux);
    unlink(jour[0]);
    unlink(jour[1]);
    rmdir(arch);
    unlink(flux);
    rmdir(dir);
}

/* Heure pas encore sûre (écarts voulus avec le Rust) : le RTCM brut de l'heure ne s'ajoute pas à un
 * fichier déjà là, il va dans « HH-2.rtcm3 » ; la sortie RINEX garde ses trames en attente. Heure sûre :
 * suite du même fichier, rien en attente. */
typedef struct {
    struct event_base *b;
    st_shared *sh;
    int step;
} hs_t;

/* Deux secondes au moins, puis jusqu'à ce que les deux sorties aient commencé : elles tardent sur une machine lente. */
static void hs_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    hs_t *t = arg;
    bool parti = true;
    for (size_t k = 0; k < 2; k++) {
        const st_output_status *os = st_shared_output_mut(t->sh, 0, k);
        parti &= os && os->state && strcmp(os->state, "waiting_data") != 0;
    }
    if (++t->step > 600 || (t->step >= 40 && parti)) event_base_loopbreak(t->b);
}

static void hs_run(const char *toml, const char *dir, const char *etat)
{
    setenv("ST_HORLOGE_ETAT", etat, 1);
    st_config cfg;
    bool ok = st_config_parse(toml, strlen(toml), &cfg);
    CHECK("heure sûre : configuration", ok);
    if (!ok) return;
    struct event_base *b = event_base_new();
    st_shared *sh = b ? st_shared_new(&cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts co = {0};
    st_chaines *ch = sh ? st_chaines_start(b, &cfg, dir, sh, &co) : nullptr;
    CHECK("heure sûre : chaînes lancées", ch != nullptr);
    hs_t t = {.b = b, .sh = sh};
    struct event *tick = ch ? event_new(b, -1, EV_PERSIST, hs_tick, &t) : nullptr;
    struct timeval tv = {0, 50000};
    if (tick && event_add(tick, &tv) == 0) event_base_dispatch(b);
    if (tick) event_free(tick);
    if (ch) {
        st_chaines_stop(ch);
        for (int k = 0; k < 2000 && !st_chaines_finished(ch); k++) {
            event_base_loop(b, EVLOOP_NONBLOCK);
            nanosleep(&(struct timespec){0, 1000000}, nullptr);
        }
        st_chaines_free(ch);
    }
    st_shared_free(sh);
    if (b) event_base_free(b);
    st_config_free(&cfg);
    unsetenv("ST_HORLOGE_ETAT");
}

static long hs_size(const char *dir, const char *rel)
{
    char p[400];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    return stat(p, &st) == 0 ? (long)st.st_size : -1;
}

static int hs_sh(const char *dir, const char *cmd)
{
    char s[600];
    snprintf(s, sizeof s, "cd '%s' && %s", dir, cmd);
    return system(s);
}

static void c_description(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\ninput=[]\n[[pipeline.output]]\n"
                               "kind=\"ntrip_caster\"\nlisten=\"127.0.0.1:9\"\nmountpoint=\"B\"\n"
                               "auto_description=true\n";
    st_config cfg;
    bool ok = st_config_parse(toml, sizeof toml - 1, &cfg);
    CHECK("description locale, choix", ok && cfg.pipelines[0].outputs[0].auto_description);
    if (ok) st_config_free(&cfg);
    static const char choix[] = "[[pipeline]]\nid=\"base\"\ninput=[]\n"
                                "[[pipeline.output]]\nkind=\"ntrip_caster\"\nlisten=\"127.0.0.1:9\"\nmountpoint=\"B\"\n"
                                "[[pipeline.output]]\nkind=\"ntrip_caster\"\nlisten=\"127.0.0.1:10\"\nmountpoint=\"C\"\n"
                                "auto_description=false\n";
    ok = st_config_parse(choix, sizeof choix - 1, &cfg);
    CHECK("description automatique éteinte d'origine et refus explicite",
          ok && !cfg.pipelines[0].outputs[0].auto_description && !cfg.pipelines[0].outputs[1].auto_description);
    if (ok) st_config_free(&cfg);
    st_lc_settings settings = {.mountpoint = "B", .name = "base"};
    st_table table = {0};
    uint8_t pl[22] = {0x43, 0x20, 7};
    gc_frame f;
    ge_ds d = {0};
    CHECK("description locale, MSM4", gc_encode_frame(pl, sizeof pl, f.raw, sizeof f.raw, &f.len) == GC_OK);
    st_table_note(&table, f.raw, f.len, 1000, nullptr);
    st_table_note(&table, f.raw, f.len, 2000, nullptr);
    st_table_response(&d, &settings, true, &table, 3000);
    CHECK("description locale, fréquence et débit", d.s && strstr(d.s, "STR;B;base;RTCM 3;1074(1);0;GPS;") &&
          strstr(d.s, ";none;N;N;224;\r\nENDSOURCETABLE\r\n"));
    ge_ds_free(&d);
    pl[0] = 0x44; pl[1] = 0x60; pl[2] = 8;
    CHECK("description locale, autre station", gc_encode_frame(pl, sizeof pl, f.raw, sizeof f.raw, &f.len) == GC_OK);
    st_table_note(&table, f.raw, f.len, 3100, nullptr);
    st_table_response(&d, &settings, false, &table, 3200);
    CHECK("description locale, bascule", d.s && !strstr(d.s, "1074") && strstr(d.s, ";1094;0;GAL;"));
    ge_ds_free(&d);
    st_table_response(&d, &settings, true, &table, 123100);
    CHECK("description locale, expiration", d.s && !strstr(d.s, "1094") && !strstr(d.s, "GAL"));
    ge_ds_free(&d);
    st_lc_sourcetable_response(&d, &settings, false);
    CHECK("description par défaut inchangée", d.s && strstr(d.s, ";RTCM 3.3;;2;GNSS;"));
    ge_ds_free(&d);
}

static void c_heure_sure(void)
{
    char dir[] = "/tmp/c-chaines-heure-XXXXXX";
    /* Pas à cheval sur deux heures : l'essai dure quelques secondes. */
    while (time(nullptr) % 3600 > 3570) sleep(1);
    if (!mkdtemp(dir)) return;
    static const uint8_t MSM[] = {0x43, 0x20, 0x07, 0x00, 0x00, 0x0f, 0xa0, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t m[64];
    size_t mn = 0;
    char path[256], rel[64], rel2[64], cmd[200], toml[1024];
    snprintf(path, sizeof path, "%s/flux.rtcm3", dir);
    FILE *f = fopen(path, "wb");
    if (f && gc_encode_frame(MSM, sizeof MSM, m, sizeof m, &mn) == GC_OK)
        for (int k = 0; k < 50; k++) fwrite(m, 1, mn, f);
    if (f) fclose(f);
    time_t now = time(nullptr);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(rel, sizeof rel, "brut/%Y%m%d/%H.rtcm3", &tm);
    strftime(rel2, sizeof rel2, "brut/%Y%m%d/%H-2.rtcm3", &tm);
    snprintf(cmd, sizeof cmd, "mkdir -p brut/%.8s && printf ancien > %s", rel + 5, rel);
    CHECK("heure sûre : fichier de l'heure déjà là", hs_sh(dir, cmd) == 0 && hs_size(dir, rel) == 6);
    snprintf(toml, sizeof toml,
             "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"file\"\npath = \"%s\"\n"
             "realtime = true\nrepeat = true\n[[pipeline.output]]\nkind = \"file\"\ndir = \"%s/brut\"\n"
             "[[pipeline.output]]\nkind = \"rinex\"\ndir = \"%s/rinex\"\n",
             path, dir, dir);
    hs_run(toml, dir, "non");
    long second = hs_size(dir, rel2);
    CHECK("heure pas sûre : RTCM brut dans HH-2, fichier déjà là intact", hs_size(dir, rel) == 6 && second > 0);
    CHECK("heure pas sûre : trames RINEX en attente", hs_sh(dir, "ls rinex/.attente-*.rtcm > /dev/null 2>&1") == 0);
    hs_run(toml, dir, "synchro");
    CHECK("heure sûre : suite du fichier de l'heure", hs_size(dir, rel) > 6 && hs_size(dir, rel2) == second);
    CHECK("heure sûre : plus rien en attente", hs_sh(dir, "ls rinex/.attente-*.rtcm > /dev/null 2>&1") != 0);
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    CHECK("heure sûre : dossier effacé", hs_sh("/tmp", cmd) == 0);
}

/* Arrêt pendant un passage de la place des enregistrements : le passage finit, rien ne reste dans la boucle. */
static void c_arret_place(void)
{
    char dir[] = "/tmp/c-chaines-place-XXXXXX";
    if (!mkdtemp(dir)) return;
    char toml[512];
    snprintf(toml, sizeof toml,
             "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"file\"\npath = \"%s/absent.rtcm3\"\n"
             "[[pipeline.output]]\nkind = \"file\"\ndir = \"%s/brut\"\n", dir, dir);
    st_config cfg;
    bool ok = st_config_parse(toml, strlen(toml), &cfg);
    CHECK("arrêt et place : configuration", ok);
    if (!ok) return;
    struct event_base *b = event_base_new();
    st_shared *sh = b ? st_shared_new(&cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts co = {0};
    st_chaines *ch = sh ? st_chaines_start(b, &cfg, dir, sh, &co) : nullptr;
    CHECK("arrêt et place : chaînes lancées", ch != nullptr);
    if (ch) event_base_loop(b, EVLOOP_NONBLOCK); /* un tour : le passage part dans son fil */
    CHECK("arrêt et place : passage en cours", ch && !st_chaines_finished(ch));
    st_chaines_free(ch);
    CHECK("arrêt et place : passage fini", b && event_base_get_num_events(b, EVENT_BASE_COUNT_ADDED) == 0);
    st_shared_free(sh);
    if (b) event_base_free(b);
    st_config_free(&cfg);
    CHECK("arrêt et place : dossier effacé", hs_sh(dir, "rm -rf \"$PWD\"") == 0);
}

static void count_sent(void *arg, const uint8_t *f, size_t n, const void *source)
{
    (void)source;
    CHECK("cadence, CRC", !gc_crc24q(f, n));
    (*(int *)arg)++;
}

static void c_profil(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"base\"\ninput=[]\n[[pipeline.output]]\nkind=\"ntrip\"\n"
                               "host=\"127.0.0.1\"\nmountpoint=\"B\"\nmsm=\"msm4_1hz\"\n";
    st_config cfg;
    bool ok = st_config_parse(toml, sizeof toml - 1, &cfg);
    CHECK("profil par destination", ok && cfg.pipelines[0].outputs[0].msm_profile == 3);
    if (ok) st_config_free(&cfg);
    st_rate rate = {0};
    int sent = 0;
    for (int j = 0; j < 5; j++) {
        uint8_t pl[64];
        gc_bitwriter w;
        gc_bw_init(&w, pl, sizeof pl);
        gc_bw_u(&w, 1077, 12); gc_bw_u(&w, 17, 12); gc_bw_u(&w, 500 * j, 30);
        gc_bw_u(&w, j == 3, 1); gc_bw_u(&w, 0, 18);
        gc_bw_u(&w, 1, 64); gc_bw_u(&w, 1, 32); gc_bw_u(&w, 1, 1);
        gc_bw_u(&w, 74, 8); gc_bw_u(&w, 0, 4); gc_bw_u(&w, 215, 10); gc_bw_i(&w, 44, 14);
        gc_bw_i(&w, -64, 20); gc_bw_i(&w, 48, 24); gc_bw_u(&w, 64, 10);
        gc_bw_u(&w, 1, 1); gc_bw_u(&w, 736, 10); gc_bw_i(&w, -42, 15);
        gc_frame input, out;
        CHECK("MSM7", gc_encode_frame(pl, gc_bw_len_bytes(&w), input.raw, sizeof input.raw, &input.len) == GC_OK);
        bool converted = st_to_msm4(input.raw, input.len, &out);
        CHECK("MSM4", converted && out.len < input.len && gc_frame_msg_type(out.raw, out.len) == 1074 &&
              gc_crc24q(out.raw, out.len) == 0 && st_fin_same(st_fin_read(input.raw, input.len), st_fin_read(out.raw, out.len)));
        if (converted) {
            gc_bitreader r;
            gc_br_init(&r, out.raw + 3, out.len - 6);
            int64_t x;
            uint64_t u;
            CHECK("distance, phase, verrouillage, demi-cycle, C/N0",
                  gc_br_skip(&r, 188) && gc_br_i(&r, 15, &x) && x == -2 &&
                  gc_br_i(&r, 22, &x) && x == 12 && gc_br_u(&r, 4, &u) && u == 2 &&
                  gc_br_u(&r, 1, &u) && u == 1 && gc_br_u(&r, 6, &u) && u == 46);
        }
        st_rate_feed(&rate, input.raw, input.len, j * 500, nullptr, count_sent, &sent);
        CHECK("troncature, ne rien convertir", !st_to_msm4(input.raw, input.len - 1, &out));
    }
    CHECK("une époque par seconde et reprise intacte de la trame isolée", sent == 4);
    /* Un profil à l'arrêt ne doit laisser aucun paramètre implicite. */
    const char original[] = "[[pipeline]]\nid=\"base\"\ninput=[]\n[[pipeline.output]]\nkind=\"ntrip\"\n"
                            "host=\"127.0.0.1\"\nmountpoint=\"B\"\n";
    ok = st_config_parse(original, sizeof original - 1, &cfg);
    CHECK("sans choix, aucune transformation", ok && cfg.pipelines[0].outputs[0].msm_profile == 0);
    if (ok) st_config_free(&cfg);
}

/* Octets nuls dans l'en-tête (trouvé par la cible fuzz sc_lc_requete, équivalent C de
 * localcaster_request) : un &str de Rust les garde ; le chemin et l'autorisation ne sont plus
 * coupés au premier octet nul, donc « GET /MP\0x » ne vaut pas « /MP » et une autorisation suivie
 * d'un octet nul est refusée, comme en Rust. */
static void c_octets_nuls(void)
{
    static const char H[] = "GET /MP\0x HTTP/1.1\r\nAuthorization: Basic dTpw\0z\r\n\r\n";
    st_lc_request rq;
    CHECK("en-tête à octets nuls lu", st_lc_parse_request(H, sizeof H - 1, &rq));
    CHECK("chemin entier, octet nul compris", rq.path_len == 5 && memcmp(rq.path, "/MP\0x", 5) == 0);
    CHECK("autorisation entière, octet nul compris",
          rq.authorization_len == 12 && memcmp(rq.authorization, "Basic dTpw\0z", 12) == 0);
    st_lc_settings s = {.mountpoint = "MP", .user = "u", .password = "p", .name = "x"};
    CHECK("autorisation suivie d'un octet nul refusée",
          !st_lc_authorized_n(&s, rq.authorization, rq.authorization_len));
    CHECK("octet nul final : refusé (ce n'est pas un blanc pour trim)", !st_lc_authorized_n(&s, "Basic dTpw\0", 11));
    CHECK("la même sans l'octet nul acceptée", st_lc_authorized_n(&s, "Basic dTpw", 10) && st_lc_authorized(&s, "Basic dTpw"));
    st_lc_request_free(&rq);
}

typedef struct {
    bool called, connected;
    st_ntrip_error error;
} verdict;

static void result(void *arg, st_ntrip_conn *c, st_ntrip_err *err)
{
    verdict *v = arg;
    *v = (verdict){true, c != nullptr, c ? ST_NTRIP_OTHER : err->kind};
    if (c) st_ntrip_conn_free(c);
}

/* Réponse du faux caster, en deux fragments. Ne jamais confirmer une liste de flux. */
static bool response_as(st_ntrip_mode mode, const char *reply, bool ok, st_ntrip_error expected)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0), peer = -1;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof addr;
    struct event_base *base = event_base_new();
    verdict v = {0};
    st_ntrip_open *op = nullptr;
    if (!base || fd < 0 || bind(fd, (struct sockaddr *)&addr, len) || listen(fd, 1) ||
        getsockname(fd, (struct sockaddr *)&addr, &len) || evutil_make_socket_nonblocking(fd)) goto done;
    st_ntrip_ep ep = {.host = "127.0.0.1", .port = ntohs(addr.sin_port), .password = "test"};
    op = st_ntrip_connect(base, &ep, "BASE", mode, result, &v);
    if (!op) goto done;
    for (int i = 0; i < 500 && !v.called; i++) {
        event_base_loop(base, EVLOOP_NONBLOCK);
        if (peer < 0) peer = accept(fd, nullptr, nullptr);
        if (peer >= 0 && reply) {
            char req[1024];
            if (recv(peer, req, sizeof req, MSG_DONTWAIT) > 0) {
                if (send(peer, reply, 5, MSG_NOSIGNAL) != 5) break;
                event_base_loop(base, EVLOOP_NONBLOCK);
                size_t n = strlen(reply) - 5;
                if (send(peer, reply + 5, n, MSG_NOSIGNAL) != (ssize_t)n) break;
                reply = nullptr;
            }
        }
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, nullptr);
    }
done:
    if (op && !v.called) st_ntrip_open_cancel(op);
    if (peer >= 0) close(peer);
    if (fd >= 0) close(fd);
    if (base) event_base_free(base);
    return v.called && v.connected == ok && v.error == expected;
}

static bool response(st_ntrip_mode mode, const char *reply, bool ok)
{
    return response_as(mode, reply, ok, ok ? ST_NTRIP_OTHER : ST_NTRIP_MOUNTPOINT_NOT_FOUND);
}

static void c_table(void)
{
    CHECK("POST, refus 401 prioritaire", response_as(ST_NTRIP_SOURCE_V2,
          "HTTP/1.1 401 Unauthorized\r\nContent-Type: gnss/sourcetable\r\n\r\n", false, ST_NTRIP_UNAUTHORIZED));
    CHECK("POST, conflit 409 prioritaire", response_as(ST_NTRIP_SOURCE_V2,
          "HTTP/1.1 409 Conflict\r\nContent-Type: gnss/sourcetable\r\n\r\n", false, ST_NTRIP_CONFLICT));
    CHECK("client, réponse de table inchangée", response(ST_NTRIP_CLIENT_V2,
          "HTTP/1.1 401 Unauthorized\r\nContent-Type: gnss/sourcetable\r\n\r\n", false));
    CHECK("SOURCE, liste seule", response(ST_NTRIP_SOURCE_V1, "SOURCETABLE 200 OK\r\n", false));
    CHECK("POST, liste HTTP", response(ST_NTRIP_SOURCE_V2,
          "HTTP/1.1 200 OK\r\nContent-Type: GNSS/SourceTable; charset=utf-8\r\n\r\n", false));
    CHECK("SOURCE, succès", response(ST_NTRIP_SOURCE_V1, "ICY 200 OK\r\n", true));
    CHECK("POST, succès", response(ST_NTRIP_SOURCE_V2, "HTTP/1.1 200 OK\r\n\r\n", true));
}

static void c_rupture_ntrip(void)
{
    const st_input_status in = {.state = "connected", .has_last_frame_ms = true, .last_frame_ms = 900};
    st_output_status o = {.label = "TEST", .kind = "ntrip", .state = "retry"};
    const st_pipeline_status p = {.id = "A", .has_active_input = true, .inputs = &in, .n_inputs = 1,
                                  .outputs = &o, .n_outputs = 1};
    const struct {
        const char *state, *kind, *level, *why;
        uint64_t sessions;
    } cas[] = {
        {"retry", "ntrip", "warn", "A : TEST pas encore relié", 0},
        {"retry", "ntrip", "warn", "A : liaison interrompue avec TEST. Vérifiez le réseau et le serveur.", 1},
        {"connecting", "ntrip", "warn", "A : liaison interrompue avec TEST. Vérifiez le réseau et le serveur.", 2},
        {"auth_refused", "ntrip", "error", "A : mot de passe refusé par TEST", 1},
        {"connected", "ntrip", "ok", "tout fonctionne", 2},
        {"disabled", "ntrip", "ok", "tout fonctionne", 1},
        {"retry", "serial", "warn", "A : TEST pas encore relié", 1},
    };
    for (size_t i = 0; i < sizeof cas / sizeof cas[0]; i++) {
        o.state = cas[i].state;
        o.kind = cas[i].kind;
        o.sessions = cas[i].sessions;
        st_health h = {0};
        CHECK(cas[i].why, st_overall_health(&p, 1, 1000, &h) && strcmp(h.level, cas[i].level) == 0 &&
                              strcmp(h.why, cas[i].why) == 0);
        free(h.why);
    }
}

/* Le secours sert toujours. Le principal a retrouvé la priorité, mais la fin
 * de l'époque du secours tarde. À l'échéance, le principal peut être muet. */
static void c_bascule_attente(bool principal_vivant)
{
    st_selector s;
    if (!st_selector_init(&s, 2, 2000)) {
        c_fail("bascule différée", "initialisation du sélecteur");
        return;
    }
    bool bascule;
    (void)st_selector_on_frame(&s, 1, 1077, true, 1000, &bascule);
    (void)st_selector_on_frame(&s, 0, 1077, false, 1100, &bascule);
    (void)st_selector_on_frame(&s, 0, 1077, false, 2200, &bascule);
    (void)st_selector_on_frame(&s, 1, 1077, false, 2500, &bascule);
    (void)st_selector_on_frame(&s, 0, 1077, false, 3100, &bascule);
    (void)st_selector_on_frame(&s, 0, 1077, false, principal_vivant ? 4200 : 4000, &bascule);
    (void)st_selector_on_frame(&s, 1, 1077, false, 4700, &bascule);
    CHECK("retour au principal en attente", s.has_active && s.active == 1 && s.has_pending && s.pending == 0 &&
                                             s.pending_since == 3100);
    bascule = st_selector_on_tick(&s, 6101);
    if (principal_vivant)
        CHECK("retour au principal toujours vivant", bascule && s.has_active && s.active == 0);
    else
        CHECK("secours gardé si le principal s'est tu", !bascule && s.has_active && s.active == 1);
    CHECK("attente terminée à son échéance", !s.has_pending);
    st_selector_free(&s);
}

static void wait_clip(st_capture *c)
{
    st_capture_tick(c, UINT64_MAX);
    for (unsigned i = 0; i < 2000 && !st_capture_done(c); i++)
        nanosleep(&(struct timespec){0, 1000000}, nullptr);
    CHECK("capture terminée", st_capture_done(c));
}

static void c_capture(void)
{
    const char *target = st_capture_target("B=/mnt/archives/extraits", "B");
    CHECK("une chaîne précise", target && !strcmp(target, "/mnt/archives/extraits"));
    CHECK("capture inactive et chemins refusés",
          !st_capture_target(nullptr, "B") && !st_capture_target("", "B") &&
          !st_capture_target("BX=/volume/B", "B") && !st_capture_target("B=/volume/B", "BX") &&
          !st_capture_target("=//", "") && !st_capture_target("B=relatif", "B") &&
          !st_capture_target("B=", "B") && !st_capture_target("B=/", "B"));
    CHECK("refus du stockage système", !st_capture_open("/") && !st_capture_open(nullptr));
    char dir[] = "/dev/shm/rtcm-XXXXXX", path[128], moved[128];
    CHECK("dossier en mémoire", mkdtemp(dir));
    st_capture *c = st_capture_open(dir);
    CHECK("volume de simulation", c);
    if (!c) return;
    for (unsigned i = 0; i < 140; i++) {
        unsigned char b = (unsigned char)i;
        st_capture_frame(c, i * 60000, 0, &b, 1);
    }
    CHECK("base lente régulière", st_capture_done(c));
    st_capture_frame(c, 9000000, 0, "A", 1);
    st_capture_frame(c, 9001000, 0, "B", 1);
    wait_clip(c);
    snprintf(path, sizeof path, "%s/incident-01.rtcm3", dir);
    FILE *f = fopen(path, "rb");
    CHECK("extrait reçu", f);
    if (f) {
        for (int i = 12; i < 140; i++) CHECK("ordre circulaire", fgetc(f) == i);
        CHECK("après reprise", fgetc(f) == 'A' && fgetc(f) == 'B' && fgetc(f) == EOF);
        fclose(f);
    }
    snprintf(moved, sizeof moved, "%s-alt", dir);
    CHECK("retrait du dossier", !rename(dir, moved) && !mkdir(dir, 0700));
    st_capture_frame(c, 9002000, 1, "C", 1);
    wait_clip(c);
    CHECK("aucun repli", access(path, F_OK) && !rmdir(dir) && !rename(moved, dir));
    st_capture_frame(c, 9003000, 2, "D", 1);
    wait_clip(c);
    CHECK("premier extrait conservé", !unlink(path));
    snprintf(path, sizeof path, "%s/incident-02.rtcm3", dir);
    CHECK("reprise sur le volume initial", !unlink(path));
    st_capture_free(c);
    CHECK("aucun résidu", !rmdir(dir));
}

void run_c_specific(void)
{
    c_rupture_ntrip();
    c_bascule_attente(false);
    c_bascule_attente(true);
    c_rtcm_sortie();
    c_secours();
    c_profil();
    c_octets_nuls();
    c_position_initiale();
    c_vigie_reprise();
    c_continuite_ntrip();
    c_imu();
    c_reconnect();
    c_enreg();
    c_purge_avant_ouverture(true);
    c_purge_avant_ouverture(false);
    c_description();
    c_rover();
    c_capture();
    c_heure_sure();
    c_arret_place();
    c_tail();
    c_tail_slow();
    c_interleaved();
    c_fin_ntrip();
    c_announced();
    c_identifiants();
    st_lc_attempts a = {0};
    uint8_t ip[16] = {0};
    int ok = 0;
    for (int i = 0; i < 12; i++) ok += st_lc_attempts_allow(&a, ip, 1000) == 1;
    CHECK("dix essais par adresse", ok == 10);
    CHECK("minute écoulée", st_lc_attempts_allow(&a, ip, 61000) == 1);
    for (int i = 1; i < 1100; i++) {
        ip[0] = (uint8_t)(i & 0xff);
        ip[1] = (uint8_t)(i >> 8);
        (void)st_lc_attempts_allow(&a, ip, 62000);
    }
    CHECK("1 024 adresses au plus", a.n == 1024);
    ip[0] = 0xfe;
    ip[1] = 0xfe;
    CHECK("adresse de trop refusée", st_lc_attempts_allow(&a, ip, 62000) == 0);
    st_lc_attempts_free(&a);

    c_table();
    CHECK("champ propre", st_ntrip_field_ok("MP_1"));
    CHECK("fin de ligne refusée", !st_ntrip_field_ok("MP\r\nX: y"));
    CHECK("DEL refusé", !st_ntrip_field_ok("a\x7f"));

    st_selector s;
    CHECK("selector vide", st_selector_init(&s, 0, 1000));
    bool sw = false;
    CHECK("tic sans entrée", !st_selector_on_tick(&s, 5));
    (void)sw;
    st_selector_free(&s);
    check_integrity();
}
