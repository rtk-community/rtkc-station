/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer de l'exécutable (lot A, tranche 2, point 7). FZ_CIBLE choisit l'entrée lue :
 *   0 scl_args       : arguments de la ligne de commande (séparés par des octets nuls)
 *   1 scl_save       : requêtes de la Station en service (réglages, essai caster, position),
 *                      Content-Type choisi par le premier octet, aucune réponse différée exécutée
 *   2 scl_invitation : invitation d'appairage initial (lecture, contrôles, empreinte)
 *   3 scl_journal    : journal de reprise de l'appairage initial (lecture, clé PKCS#8)
 *   4 scl_toml       : station.toml lu puis réécrit (`to_string_pretty`) ; la réécriture doit se
 *                      relire et se réécrire à l'identique
 *   5 scl_reponses   : réponses d'un récepteur à l'envoi d'un profil (`apply`, `find_reply`) :
 *                      premier octet = modèle, port, connexion Septentrio ; second = morceaux
 *   6 scl_sauvegarde : sauvegarde ubx-config-avant-….json (--restore-profile) puis trames VALSET
 *   7 scl_doublure   : octets reçus par la doublure u-blox (--simulate-ublox)
 *   8 scl_rxreq      : corps des routes de maintenance du récepteur (detect, survey, receiver/…)
 *   9 scl_flux       : octets reçus d'un récepteur (sniff, moyenne de position par morceaux)
 *  10 scl_doublure_fw: octets reçus par les doublures Septentrio et Unicore (--simulate-septentrio,
 *                      --simulate-unicore), fichier attendu compris ; délais ramenés à 1 ms
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_cli.h"
#include "station/st_ubxcfg.h"
#include "../src/cli_int.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *buf = malloc(size + 1);
    if (!buf) return 0;
    memcpy(buf, data, size);
    buf[size] = 0;
    char *argv[66] = {"rtkc-station"};
    int argc = 1;
    for (size_t i = 0; i <= size && argc < 65;) {
        argv[argc++] = buf + i;
        i += strlen(buf + i) + 1;
    }
    argv[argc] = nullptr;
    st_cli_args a;
    st_err e = {0};
    (void)st_cli_parse(argc, argv, nullptr, size & 1, &a, &e);
    ge_ds d = {0};
    st_err_debug(&d, &e);
    st_cli_usage(&d, "x");
    ge_ds_free(&d);
    st_err_free(&e);
    st_cli_args_free(&a);
    free(buf);
    return 0;
}
#endif

#if FZ_CIBLE == 1 || FZ_CIBLE == 8
#include <stdio.h>
#include <unistd.h>
#include "station/st_api.h"
#include "station/st_shared.h"

/* Comme la cible HTTP de station-reseau, l'API est appelée directement.
 * La boucle n'est jamais lancée et st_resp_free abandonne les opérations
 * différées. La maintenance reste fermée et les réglages sont présentés
 * depuis une adresse distante sans session, après lecture du corps JSON. */
static char dossier[] = "/tmp/station-requetes-XXXXXX";
static struct event_base *boucle;
static st_shared *partage;
static st_config config;
static st_api *api;

static void terminer(void)
{
    st_api_free(api);
    st_shared_free(partage);
    st_config_free(&config);
    if (boucle) event_base_free(boucle);
    const char *fichiers[] = {"diag-demarrages.json", "journal-etats.jsonl", "secrets/sessions.json",
                              "acces-local.json", "demarrage.json"};
    char p[256];
    for (size_t i = 0; i < sizeof fichiers / sizeof *fichiers; ++i) {
        snprintf(p, sizeof p, "%s/%s", dossier, fichiers[i]);
        (void)unlink(p);
    }
    snprintf(p, sizeof p, "%s/secrets", dossier);
    (void)rmdir(p);
    (void)rmdir(dossier);
}

static bool ouvrir(void)
{
    static bool essaye;
    if (essaye) return api != nullptr;
    essaye = true;
    if (!mkdtemp(dossier) || atexit(terminer)) return false;
    char vide[128], chemin[128];
    snprintf(vide, sizeof vide, "%s/vide", dossier);
    if (setenv("STATION_SYS_DIR", vide, 1) || setenv("STATION_DEV_DIR", vide, 1) ||
        setenv("STATION_SERIAL_BY_ID", vide, 1) || setenv("STATION_SERIAL_BY_PATH", vide, 1) ||
        setenv("STATION_BASE_DIR", dossier, 1)) return false;
    static const char texte[] = "version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = \"127.0.0.1:1\"\n";
    if (!st_config_parse(texte, sizeof texte - 1, &config)) return false;
    snprintf(chemin, sizeof chemin, "%s/station.toml", dossier);
    partage = st_shared_new(&config, dossier, ST_EDITION_STATION, 1700000000000);
    boucle = event_base_new();
    if (partage && boucle) api = st_api_new(boucle, &config, chemin, ST_EDITION_STATION, partage);
    return api != nullptr;
}

static const char *entete(const void *ctx, const char *name)
{
    return !strcmp(name, "content-type") ? ctx : nullptr;
}

static void requete(uint8_t f, const char *m, const char *p, const char *type, const char *body, size_t n)
{
    if (!ouvrir()) abort();
    bool distant = (f & 0x80) || !strcmp(p, "/api/settings/apply");
    st_req r = {.method = m, .path = p, .body = body, .body_n = n,
                .peer_ip = distant ? "203.0.113.7" : "127.0.0.1", .header = entete, .hctx = type};
    st_resp out;
    st_api_handle(api, &r, &out);
    st_resp_free(&out);
}
#endif

#if FZ_CIBLE == 1
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const P[] = {"/api/settings/apply", "/api/setup/test-caster", "/api/login", "/api/settings",
                                    "/api/position/parse", "/ui/common.js", "/", "/api/vigie/mots-de-passe"};
    static const char *const T[] = {"application/json", "text/plain", "application/vnd.x+json; charset=utf-8", nullptr};
    uint8_t f = size ? data[0] : 0;
    const char *b = size ? (const char *)data + 1 : "";
    size_t n = size ? size - 1 : 0;
    const char *path = f & 0x20 ? (f & 1 ? "/api/login/local" : "/api/vigie/demarrage/masquer") : P[f & 7];
    requete(f, (f & 0x40) ? "GET" : "POST", path, T[(f >> 3) & 3], b, n);
    return 0;
}
#endif

#if FZ_CIBLE == 2
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    (void)st_cli_invitation_check((const char *)data, size);
    return 0;
}
#endif

#if FZ_CIBLE == 3
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    (void)st_cli_journal_check((const char *)data, size);
    return 0;
}
#endif

#if FZ_CIBLE == 4
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_config c;
    if (!st_config_parse((const char *)data, size, &c)) return 0;
    ge_ds a = {0}, b = {0};
    if (st_config_toml_pretty(&c, &a)) {
        st_config c2;
        if (!st_config_parse(a.s ? a.s : "", a.len, &c2)) {
            /* NaN, infinis : relus pareils ; toute autre réécriture doit se relire */
            abort();
        }
        if (st_config_toml_pretty(&c2, &b) && (a.len != b.len || memcmp(a.s, b.s, a.len))) abort();
        st_config_free(&c2);
    }
    ge_ds_free(&a);
    ge_ds_free(&b);
    st_config_free(&c);
    return 0;
}
#endif

#if FZ_CIBLE == 5
typedef struct {
    const uint8_t *p;
    size_t n, pos, piece;
} fz_io;

static ssize_t fz_read(void *ctx, uint8_t *b, size_t n, int64_t ms)
{
    (void)ms;
    fz_io *f = ctx;
    if (f->pos >= f->n) return 0;
    size_t k = f->n - f->pos;
    if (k > f->piece) k = f->piece;
    if (k > n) k = n;
    memcpy(b, f->p + f->pos, k);
    f->pos += k;
    return (ssize_t)k;
}

static int fz_write(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    (void)p;
    (void)n;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const M[4] = {"x20p", "ublox_brut", "um980", "mosaic"};
    static const st_rx_port P[4] = {ST_RXP_UART1, ST_RXP_UART2, ST_RXP_USB, ST_RXP_USB2};
    if (size < 2) return 0;
    uint8_t f = data[0];
    st_rx_model m;
    ge_ds e = {0};
    if (st_rx_model_parse(M[f & 3], &m, &e)) {
        ge_ds_free(&e);
        return 0;
    }
    uint32_t sys[] = {'G', 'R', 'E', 'C'};
    st_base_setup s = {.port = P[(f >> 2) & 3],
                       .rate_hz = 1,
                       .msm = 7,
                       .systems = sys,
                       .n_systems = 4,
                       .has_ecef = f & 0x10,
                       .ecef = {4597000.0, 403000.0, 4381000.0},
                       .survey_s = 300,
                       .position_every_s = 10,
                       .ephemeris_every_s = 10,
                       .persist = f & 0x20};
    st_rxlogin l = {0};
    bool login = (f & 0x40) && st_rxlogin_new(&l, "base", 4, "motdepasse-1", 12, &e);
    st_rxcmds c;
    if (!st_rx_commands(m, &s, login ? &l : nullptr, &c, &e)) {
        for (size_t k = 0; k < c.n; k++) {
            ge_ds why = {0};
            (void)st_rx_find_reply(m, &c.v[k], data + 2, size - 2, &why);
            ge_ds_free(&why);
        }
        fz_io io = {data + 2, size - 2, 0, (size_t)data[1] * 37 + 1};
        st_rxlink_ms x;
        st_rxlink_ms_init(&x, &io, fz_read, fz_write);
        uint16_t exp[64];
        size_t ne = st_rx_expected_for(m, &s, exp);
        st_rxreport r;
        int err = 0;
        (void)st_rx_apply(&x.link, m, c.v, c.n, exp, ne, 1, 1, &r, &err);
        st_rxreport_free(&r);
        st_rxcmds_free(&c);
    }
    if (login) st_rxlogin_free(&l);
    ge_ds_free(&e);
    return 0;
}
#endif

#if FZ_CIBLE == 6
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_ubx_backup b;
    ge_ds e = {0};
    if (st_ubx_backup_load((const char *)data, size, "b.json", &b, &e) == 0) {
        uint8_t **fr = nullptr;
        size_t *ln = nullptr, nf = 0;
        if (st_ubx_valset_frames(b.values, b.n, size & 1, &fr, &ln, &nf)) {
            for (size_t k = 0; k < nf; k++) {
                st_ubx_kv *it = nullptr;
                size_t ni = 0;
                ge_ds e2 = {0};
                if (st_ubx_valset_items(fr[k], ln[k], &it, &ni, &e2) == 0) free(it);
                ge_ds_free(&e2);
                free(fr[k]);
            }
            free(fr);
            free(ln);
        }
        ge_ds j = {0};
        st_ubx_backup_json(&j, &b);
        ge_ds_free(&j);
        st_ubx_backup_free(&b);
    }
    ge_ds_free(&e);
    return 0;
}
#endif

#if FZ_CIBLE == 7
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_ubx_sim s = {0};
    uint8_t *rx = malloc(size + 1);
    if (!rx) return 0;
    size_t rn = 0;
    /* Octets reçus en deux morceaux, comme deux lectures. */
    size_t cut = size ? data[0] % (size + 1) : 0;
    for (int part = 0; part < 2; part++) {
        size_t a = part ? cut : 0, z = part ? size : cut;
        memcpy(rx + rn, data + a, z - a);
        rn += z - a;
        for (;;) {
            uint8_t *o = nullptr;
            size_t on = 0, pl = 0;
            bool vg = false;
            int f = st_cli_sim_next(&s, rx, &rn, &o, &on, &vg, &pl);
            free(o);
            if (f != 1) break;
        }
    }
    size_t tn = 0;
    free(st_ubx_sim_tick(&s, &tn));
    free(rx);
    st_ubx_sim_free(&s);
    return 0;
}
#endif

#if FZ_CIBLE == 8
/* Corps des requêtes du récepteur (detect, survey, receiver/preview, apply, restore) : premier
 * octet = chemin, méthode, Content-Type ; jeton de maintenance absent (rien n'est ouvert). */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const P[] = {"/api/setup/detect", "/api/setup/survey", "/api/setup/receiver/preview",
                                    "/api/setup/receiver/apply", "/api/setup/receiver/restore", "/api/setup/survey",
                                    "/api/setup/detect", "/api/setup/receiver/configure"};
    static const char *const M[] = {"POST", "GET", "DELETE", "POST"};
    static const char *const T[] = {"application/json", "text/plain", "application/vnd.x+json; charset=utf-8", nullptr};
    uint8_t f = size ? data[0] : 0;
    const char *b = size ? (const char *)data + 1 : "";
    size_t n = size ? size - 1 : 0;
    requete(f, M[(f >> 5) & 3], P[f & 7], T[(f >> 3) & 3], b, n);
    return 0;
}
#endif

#if FZ_CIBLE == 9
/* Octets reçus d'un récepteur : détection (`sniff`) et moyenne de position par morceaux (taille
 * des morceaux tirée du premier octet). */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_sniffx s;
    (void)st_sniffx_buf(data, size, &s);
    (void)st_sniff_protocol(&s.c);
    (void)st_sniff_advice(&s.c);
    st_sniffx_free(&s);
    st_survey_feed f;
    if (!st_survey_feed_init(&f)) return 0;
    size_t step = size ? (size_t)data[0] % 64 + 1 : 1;
    for (size_t at = 0; at < size; at += step) st_survey_feed_push(&f, data + at, size - at < step ? size - at : step);
    double llh[3], sd[3];
    (void)st_accum_result(&f.pts, llh, sd);
    st_survey_feed_free(&f);
    return 0;
}
#endif

#if FZ_CIBLE == 10
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

static void *vider(void *arg)
{
    int fd = *(int *)arg;
    char b[65536];
    while (read(fd, b, sizeof b) > 0) {
    }
    return nullptr;
}

/* Premier octet : doublure (bit 0 : Unicore), longueur du fichier attendu (octets suivants) ; le
 * reste est envoyé à la doublure, qui voit ensuite la fin de connexion. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2) return 0;
    bool uni = data[0] & 1;
    size_t en = data[1] < size - 2 ? data[1] : size - 2;
    const uint8_t *exp = data + 2, *in = data + 2 + en;
    size_t inn = size - 2 - en;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return 0;
    if (inn) (void)!write(sv[0], in, inn);
    shutdown(sv[0], SHUT_WR);
    pthread_t th;
    if (pthread_create(&th, nullptr, vider, &sv[0]) != 0) {
        close(sv[0]);
        close(sv[1]);
        return 0;
    }
    st_cli_sim_fast = true;
    (void)st_cli_sim_conversation(uni, sv[1], exp, en);
    close(sv[1]);
    pthread_join(th, nullptr);
    close(sv[0]);
    return 0;
}
#endif
