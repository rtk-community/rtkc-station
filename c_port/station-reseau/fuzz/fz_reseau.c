/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer de la tranche 2 (station-core : réseau, API, interface). FZ_CIBLE choisit
 * l'entrée lue :
 *   0 sr_proc  : /proc/stat, /proc/meminfo, /proc/net/dev (monitor.rs)
 *   1 sr_snmp  : datagramme SNMP reçu (decode_request, answer), réponse (decode_response), OID
 *   2 sr_auth  : base64, Authorization: Basic, Cookie, ligne de secrets/ui-password, sessions.json
 *   3 sr_http  : requête reçue par l'API (méthode, chemin, en-têtes, corps JSON), sans réseau
 *   4 sr_notify : champs de [notify] (SMTP, URL, validate), admission, textes, ligne du journal
 *   5 sr_rtcm  : flux RTCM d'un récepteur (tramage, Processor, injection, Shaper)
 *   6 sr_mail  : adresses et message du courriel des alertes (lettre)
 *   7 sr_smtp  : réponse d'un serveur SMTP, défi AUTH LOGIN
 *   8 sr_httpc : réponse d'un serveur HTTP aux envois d'alertes
 *   9 sr_hub   : réponses du hub (événements, curseur, échanges expurgés, Content-Range, chemins)
 *  10 sr_vigie : données Vigie propres au C (st_vigie.h) : vigie.json et vigie-ajouts.json, lignes des historiques
 *                (lecture, purge ; dont dernieres-24h.jsonl), état du contrôle de position remis au
 *                collecteur, journal des envois RINEX (push.jsonl) et des sauvegardes (backups.jsonl)
 *  11 sr_reglages : page Vigie « Réglages » (groupe reglages) : changements groupés de
 *                POST /api/vigie/settings/apply (changements propres input_set, station_id_set et
 *                ceux de /api/settings/apply), station.toml restauré seul (st_restauration.h),
 *                réglages d'usine tirés d'un station.toml
 *  12 sr_systeme : pages Vigie Système (groupe « systeme ») : marqueurs de l'historique des mises à
 *                jour (bin/history), raison et fichier de réglages de « Créer une sauvegarde »
 *  13 sr_restauration : réglages gardés dans un fichier : reconnaissance (JSON, station.toml, settings.conf
 *                de RTKBase, archive age), aperçu puis application, restauration-en-cours.json au démarrage
 */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include <event2/event.h>

#include "station/st_api.h"
#include "station/st_alertes.h"
#include "station/st_monitor.h"
#include "station/st_shared.h"
#include "station/st_snmp.h"
#include "station/st_uiauth.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *s = (const char *)data;
    uint64_t b, t;
    size_t c;
    (void)st_mon_parse_stat(s, size, &b, &t, &c);
    st_of32 m[3];
    st_mon_parse_meminfo(s, size, m);
    st_mon_netdev *v;
    size_t n;
    if (st_mon_parse_net_dev(s, size, &v, &n)) st_mon_netdev_free(v, n);
    const char *p[8];
    if (size >= 4) {
        uint32_t w;
        memcpy(&w, data, 4);
        (void)st_mon_decode_throttled(w, p);
    }
    return 0;
}
#endif

#if FZ_CIBLE == 1
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const uint32_t root[] = {1, 3, 6, 1, 4, 1, 8072, 9999, 9999, 1};
    static const char *const power[] = {"under_voltage", "throttled"};
    st_mon_host h = {.hostname = "station-é «x»", .cpus = 4, .cpu_pct = {true, 12.5f},
                     .temp_c = {true, 81.0f}, .power = power, .n_power = 2, .has_uptime_s = true,
                     .uptime_s = 123456, .has_clock_synced = true};
    st_mon_out outs[2] = {{.kind = "ntrip", .label = "ntrip v2 c:2101/M", .state = "connected"},
                          {.kind = "file", .label = "fichier", .state = "error", .last_error = "plein"}};
    st_mon_pipe p[2] = {{.id = "base", .input_state = "receiving", .in_bps = 900.0f,
                         .last_frame_age_s = {true, 0.4f}, .satellites = 31, .outputs = outs, .n_outputs = 2,
                         .has_rx_health = true, .rx_health = {.antenna = GE_ANT_OK}},
                        {.id = "secours", .unplugged = true}};
    st_mon_alert al[1] = {{.key = (char *)"temp", .level = (char *)"warning", .message = (char *)"processeur à 81 °C",
                           .since_ms = 1700000000000}};
    st_mon_alerts a = {al, 1, 1};
    st_snmp_vb *objs;
    size_t n;
    if (!st_snmp_objects(root, 10, &h, p, 2, &a, "0.9.1", "station", 42, &objs, &n)) return 0;
    st_snmp_request r;
    if (st_snmp_decode_request(data, size, &r)) {
        ge_ds out = {0};
        if (st_snmp_answer(&r, objs, n, &out)) ge_ds_free(&out);
        st_snmp_request_free(&r);
    }
    st_snmp_vbs_free(objs, n);
    int64_t s, ix;
    st_snmp_vb *v;
    size_t nv;
    if (st_snmp_decode_response(data, size, &s, &ix, &v, &nv)) st_snmp_vbs_free(v, nv);
    st_oid o;
    ge_ds e = {0};
    if (st_snmp_parse_oid((const char *)data, size, &o, &e)) st_oid_free(&o);
    ge_ds_free(&e);
    return 0;
}
#endif

#if FZ_CIBLE == 2
#include "station/st_cnx.h"
/* Tours annoncés par une ligne `pbkdf2-sha256$N$…` (pour borner le temps de calcul). */
static unsigned long tours(const uint8_t *d, size_t n)
{
    const char *p = memchr(d, '$', n);
    unsigned long v = 0;
    if (!p) return 0;
    for (p++; p < (const char *)d + n && *p >= '0' && *p <= '9' && v < 100000000ul; p++) v = v * 10 + (unsigned long)(*p - '0');
    return v;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *s = (const char *)data;
    uint8_t *o;
    size_t n;
    ge_ds e = {0};
    if (st_b64_decode(s, size, &o, &n, &e) == 0) free(o);
    ge_ds_free(&e);
    char *u, *p;
    size_t un, pn;
    if (st_parse_basic(s, size, &u, &un, &p, &pn)) {
        free(u);
        free(p);
    }
    char *t;
    if (st_sess_cookie_token(s, size, &t)) free(t);
    /* STATION_LOCAL_NETWORKS */
    char *reseaux = strndup(s, size);
    if (reseaux) {
        uint8_t a[16] = {0};
        memcpy(a, data, size < sizeof a ? size : sizeof a);
        if (st_cnx_reseaux(reseaux) > ST_CNX_RESEAUX_MAX) abort();
        (void)st_cnx_declare(a);
        free(reseaux);
    }
    if (tours(data, size) <= 1000) {
        (void)st_verify_hash(s, size, "motdepasse", 10, &e);
        ge_ds_free(&e);
    }
    /* sessions.json lu depuis un vrai dossier privé */
    static char base[128];
    if (!base[0]) {
        snprintf(base, sizeof base, "/tmp/essai-0/fz-sr-auth-%d", (int)getpid());
        mkdir("/tmp/essai-0", 0700);
        mkdir(base, 0700);
        char sec[160];
        snprintf(sec, sizeof sec, "%s/secrets", base);
        mkdir(sec, 0700);
    }
    char f[200];
    snprintf(f, sizeof f, "%s/secrets/sessions.json", base);
    int fd = open(f, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        if (size) (void)!write(fd, data, size);
        close(fd);
        st_sessions ss;
        if (st_sessions_load(&ss, base, "empreinte")) {
            sj *l = st_sessions_list(&ss, nullptr);
            sj_free(l);
            st_sessions_free(&ss);
        }
    }
    return 0;
}
#endif

#if FZ_CIBLE == 3
/* Requête HTTP déjà découpée : « MÉTHODE\nchemin\nnom: valeur\n…\n\ncorps ». */
typedef struct {
    char *k[32], *v[32];
    size_t n;
} fz_hdrs;

static const char *fz_header(const void *ctx, const char *name)
{
    const fz_hdrs *h = ctx;
    for (size_t i = 0; i < h->n; i++)
        if (strcasecmp(h->k[i], name) == 0) return h->v[i];
    return nullptr;
}

static st_api *api_fz(void)
{
    static st_api *a;
    static st_config cfg;
    if (a) return a;
    static char base[128], path[200];
    snprintf(base, sizeof base, "/tmp/essai-0/fz-sr-http-%d", (int)getpid());
    mkdir("/tmp/essai-0", 0700);
    mkdir(base, 0700);
    char sec[160];
    snprintf(sec, sizeof sec, "%s/secrets", base);
    mkdir(sec, 0700);
    char pw[200];
    snprintf(pw, sizeof pw, "%s/ui-password", sec);
    int fd = open(pw, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        /* peu de tours : chaque essai de connexion reste rapide */
        static const char L[] = "pbkdf2-sha256$1000$c2VsLWRlLXNlaXplIQ==$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\n";
        (void)!write(fd, L, sizeof L - 1);
        close(fd);
    }
    /* L'entrée HTTP générale ne déclenche jamais une action d'administration. */
    snprintf(path, sizeof path, "%s/acces-local.json", base);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) return nullptr;
    static const char politique[] = "{\"required\":true}\n";
    ssize_t ecrit = write(fd, politique, sizeof politique - 1);
    close(fd);
    if (ecrit != (ssize_t)(sizeof politique - 1)) return nullptr;
    static const char T[] = "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\n"
                            "kind = \"tcp\"\naddress = \"127.0.0.1:9\"\n";
    if (!st_config_parse(T, sizeof T - 1, &cfg)) return nullptr;
    snprintf(path, sizeof path, "%s/station.toml", base);
    static st_shared *sh;
    sh = st_shared_new(&cfg, base, ST_EDITION_STATION, 1700000000000);
    if (!sh) return nullptr;
    /* Boucle jamais lancée : depuis les points 4 et 5 (maintenance) et le point 6 (agents),
     * st_api_new arme des minuteurs et demande une boucle. */
    static struct event_base *eb;
    if (!eb) eb = event_base_new();
    a = eb ? st_api_new(eb, &cfg, path, ST_EDITION_STATION, sh) : nullptr;
    if (!a) {
        st_shared_free(sh);
        sh = nullptr;
        st_config_free(&cfg);
    }
    return a;
}

#include "station/st_cnx.h"
static size_t fz_limite(void *arg, const st_req *r)
{
    (void)arg;
    const char *c = r->header(r->hctx, "cookie");
    return strlen(r->method) + strlen(r->path) + (r->query ? strlen(r->query) : 0) + (c ? strlen(c) : 0);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_api *a = api_fz();
    if (!a) return 0;
    char *buf = malloc(size + 1);
    if (!buf) return 0;
    if (size) memcpy(buf, data, size);
    buf[size] = 0;
    char *p = buf, *end = buf + size;
    char *lines[40];
    size_t nl = 0;
    char *body = end;
    while (p < end && nl < 40) {
        char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) {
            lines[nl++] = p;
            p = end;
            break;
        }
        *e = 0;
        if (e == p && nl >= 2) {
            body = e + 1;
            break;
        }
        lines[nl++] = p;
        p = e + 1;
    }
    fz_hdrs h = {0};
    for (size_t i = 2; i < nl && h.n < 32; i++) {
        char *c = strchr(lines[i], ':');
        if (!c) continue;
        *c = 0;
        h.k[h.n] = lines[i];
        h.v[h.n] = c + 1 + (c[1] == ' ');
        h.n++;
    }
    st_req r = {
        .method = nl > 0 ? lines[0] : "GET",
        .path = nl > 1 ? lines[1] : "/",
        .body = body,
        .body_n = (size_t)(end - body),
        .peer_ip = "127.0.0.1",
        .header = fz_header,
        .hctx = &h,
    };
    st_resp out;
    st_api_handle(a, &r, &out);
    st_resp_free(&out);
    /* mêmes octets, en en-têtes bruts : choix de la limite de corps (st_cnx.h) */
    if (size) {
        memcpy(buf, data, size);
        bool refus;
        (void)st_cnx_corps_de(buf, size, "127.0.0.1", fz_limite, nullptr, &refus);
    }
    free(buf);
    return 0;
}
#endif

#if FZ_CIBLE == 4
#include "station/st_notify.h"
#include "station/st_valid.h"

/* Champs de [notify] séparés par des sauts de ligne. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *buf = malloc(size + 1);
    if (!buf) return 0;
    if (size) memcpy(buf, data, size);
    buf[size] = 0;
    char *f[8] = {0};
    size_t n = 0;
    for (char *p = buf; n < 8; n++) {
        f[n] = p;
        char *e = strchr(p, '\n');
        if (!e) {
            n++;
            break;
        }
        *e = 0;
        p = e + 1;
    }
    st_smtp_tls t;
    char *h;
    uint16_t port;
    ge_ds e = {0};
    if (st_parse_smtp(buf, &t, &h, &port, &e)) free(h);
    ge_ds_free(&e);
    (void)st_notify_check_url("ntfy", buf, &e);
    ge_ds_free(&e);
    st_notify_config c = {.ntfy = f[0], .webhook = f[1], .telegram_chat_id = f[2], .email_to = f[3],
                          .email_smtp = f[4], .email_user = f[5], .email_from = f[6],
                          .min_level = f[7] ? f[7] : (char *)"warning", .quiet_s = size, .resolved = true};
    (void)st_notify_validate(&c, &e);
    ge_ds_free(&e);
    st_notify_quiet q = {0};
    st_note note = {f[0] ? f[0] : "", f[1] ? f[1] : "", f[2] ? f[2] : "", buf, "2026-11-21T08:00:00Z"};
    (void)st_notify_admit(&c, &q, &note, size);
    (void)st_notify_admit(&c, &q, &note, size * 2);
    st_notify_quiet_free(&q);
    /* file des alertes : état gardé quelconque pour des destinataires fixes (ceux de la graine) */
    st_notify_config fixe = {.webhook = (char *)"http://127.0.0.1:9/a", .min_level = (char *)"warning",
                             .quiet_s = 1, .resolved = size & 2};
    st_alertes *al = st_al_new(&fixe);
    st_al_envoi env;
    uint64_t reveil;
    if (al) {
        (void)st_al_lire(al, (const char *)data, size, 1, size & 4 ? 1798099200 : 0);
        (void)st_al_note(al, &note, size & 1, 2, nullptr);
        for (uint64_t k = 0; k < 4; k++)
            if (st_al_choisir(al, 1000000u << k, &env, &reveil))
                st_al_resultat(al, &env, k & 1 ? 2 : 0, size & 8 ? 2 : 0, 1000000u << k);
        ge_ds etat = {0};
        (void)st_al_ecrire(al, 1798099200, &etat);
        ge_ds_free(&etat);
        st_al_free(al);
    }
    ge_ds a = {0}, b = {0};
    st_notify_texts(buf, &note, &a, &b);
    ge_ds_free(&a);
    ge_ds_free(&b);
    const char *errs[1] = {buf};
    (void)st_notify_journal_line(&note, errs, 1, &a, &e);
    ge_ds_free(&a); /* allouée même si l'entrée est refusée */
    ge_ds_free(&e);
    free(buf);
    return 0;
}
#endif

#if FZ_CIBLE == 5
#include "gnss_codec/gc_frame.h"
#include "station/st_pipeline.h"

/* Flux RTCM reçu d'un récepteur : tramage, Processor (réécriture, injection), Shaper. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static st_config cfg;
    static bool loaded;
    if (!loaded) {
        static const char T[] = "[[pipeline]]\nid = \"base\"\n[pipeline.station]\nstation_id = 17\n"
                                "ecef = [4201000.5, 177000.25, 4779000.75]\nantenna_height_m = 0.0815\n"
                                "antenna = \"TRM59800.00     NONE\"\nreceiver = \"SEPT\"\nglonass_biases = \"aligned\"\n"
                                "antenna_pco_l1_neu_mm = [1.2, 0.5, 66.3]\n[[pipeline.input]]\nkind = \"tcp\"\n"
                                "address = \"127.0.0.1:9\"\n";
        if (!st_config_parse(T, sizeof T - 1, &cfg)) return 0;
        loaded = true;
    }
    const st_pipeline *pl = &cfg.pipelines[0];
    st_processor *p = st_processor_new(&pl->station, nullptr, 0, nullptr, 0);
    st_shaper s;
    if (!p || !st_shaper_init(&s, nullptr, 0, nullptr, 0, true, &pl->station)) {
        st_processor_free(p);
        return 0;
    }
    st_proc_status st;
    st_proc_status_init(&st);
    gc_framer fr;
    gc_framer_init(&fr);
    gc_frame f;
    int64_t now = 1763700000000;
    if (gc_framer_push(&fr, data, size) == GC_OK) {
        while (gc_framer_next_frame(&fr, &f) == GC_OK) {
            now += 1000;
            st_out_frame o;
            if (st_processor_process(p, f.raw, f.len, now, &st, &o) == 1) {
                uint8_t *b;
                size_t bn;
                if (st_shaper_apply(&s, o.frame, o.len, &b, &bn) == 1) free(b);
                free(o.frame);
            }
            st_out_frame t[3];
            size_t m = st_processor_tick(p, now + 20000, &st, t);
            for (size_t k = 0; k < m; k++) free(t[k].frame);
        }
    }
    uint8_t *b;
    size_t bn;
    if (st_shaper_apply(&s, data, size, &b, &bn) == 1) free(b);
    gc_framer_free(&fr);
    st_shaper_free(&s);
    st_processor_free(p);
    return 0;
}
#endif

#if FZ_CIBLE == 6
#include "station/st_mail.h"

/* Champs du courriel séparés par NUL : expéditeur, destinataires, titre, corps (UTF-8). */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!ge_utf8_valid((const char *)data, size)) return 0;
    char *buf = malloc(size + 1);
    if (!buf) return 0;
    if (size) memcpy(buf, data, size);
    buf[size] = 0;
    const char *f[4] = {"", "", "", ""};
    size_t n = 0, a = 0;
    for (size_t i = 0; i <= size && n < 4; i++)
        if (i == size || buf[i] == 0) {
            f[n++] = buf + a;
            a = i + 1;
        }
    st_mailbox m;
    if (st_mailbox_parse((const char *)data, size, &m) == ST_ADDR_OK) {
        ge_ds d = {0};
        st_mailbox_display(&d, &m);
        ge_ds_free(&d);
        st_mailbox_free(&m);
    }
    st_mailbox *v;
    size_t nv;
    if (st_mailboxes_parse((const char *)data, size, &v, &nv) == ST_ADDR_OK) st_mailboxes_free(v, nv);
    st_mail_msg msg;
    ge_ds e = {0};
    if (st_mail_build(f[0], f[1], f[2], f[3], "raised", "critical", "temp", "2026-11-21T08:00:00Z",
                      (int64_t)size * 1000003, &msg, &e)) {
        ge_ds d = {0};
        st_smtp_data(&d, msg.data.s, msg.data.len);
        ge_ds_free(&d);
        st_mail_msg_free(&msg);
    }
    ge_ds_free(&e);
    free(buf);
    return 0;
}
#endif

#if FZ_CIBLE == 7
#include "station/st_mail.h"

/* Réponse d'un serveur SMTP (lecture en flux, message joint, extensions), défi AUTH LOGIN ;
 * lecture d'un flux d'octets quelconques (`read_response` de lettre 0.11.24), coupé en deux. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    (void)st_smtp_login_answer((const char *)data, size);
    st_smtp_reader *rd = st_smtp_reader_new();
    if (rd) {
        size_t pos = 0, end = size ? data[0] % (size + 1) : 0;
        bool eof = false;
        for (int tour = 0; tour < 64; tour++) {
            size_t used;
            st_smtp_resp r;
            ge_ds e = {0};
            st_smtp_parse p = st_smtp_read(rd, (const char *)data + pos, end - pos, eof, &used, &r, &e);
            pos += used;
            ge_ds_free(&e);
            if (p == ST_SMTP_PARSE_OK) {
                st_smtp_resp_free(&r);
                continue;
            }
            if (eof) break;
            /* attente ou erreur avant la coupure : la suite du flux, puis sa fin */
            eof = true;
            end = size;
        }
        st_smtp_reader_free(rd);
    }
    if (!ge_utf8_valid((const char *)data, size)) return 0;
    st_smtp_resp r;
    ge_ds e = {0};
    if (st_smtp_parse_response((const char *)data, size, &r, &e) == ST_SMTP_PARSE_OK) {
        ge_ds d = {0};
        st_smtp_message_joined(&d, &r);
        st_smtp_code_error(&d, &r);
        ge_ds_free(&d);
        st_smtp_info si;
        (void)st_smtp_server_info(&r, &si);
        st_smtp_resp_free(&r);
    }
    ge_ds_free(&e);
    return 0;
}
#endif

#if FZ_CIBLE == 8
#include "station/st_netc.h"

/* Réponse d'un serveur HTTP (ntfy, webhook, Telegram) : tête, longueur, morceaux, extrait. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_http_result r;
    if (st_http_parse_response(data, size, &r) >= 0) {
        ge_ds d = {0};
        st_http_body_excerpt(&d, &r);
        st_http_error_text(&d, &r, true);
        ge_ds_free(&d);
        st_http_result_free(&r);
    }
    return 0;
}
#endif

#if FZ_CIBLE == 9
#include "station/st_hub.h"

/* Réponses du hub : page d'événements, corps de diagnostic expurgé, curseur, Content-Range,
 * chemin de ressource, génération de source. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    sj *v = sj_parse((const char *)data, size);
    if (v) {
        int64_t next;
        const char *why;
        (void)st_hub_validate_event_page(v, (int64_t)(size % 7), &next, &why);
        st_hub_cursor c = {0};
        if (st_hub_resync_cursor(v, &c)) {
            ge_ds d = {0};
            st_hub_cursor_json(&d, &c);
            ge_ds_free(&d);
        }
        st_hub_cursor_free(&c);
        int64_t g;
        (void)st_hub_source_generation(v, v, &g);
        sj *gd = st_hub_gate_metadata(v, v);
        sj_free(gd);
        sj_free(v);
    }
    if (ge_utf8_valid((const char *)data, size)) {
        sj *b = st_hub_exchange_body((const char *)data, size, "st1.abc.def");
        sj_free(b);
        char *s = malloc(size + 2);
        if (s) {
            s[0] = '/';
            memcpy(s + 1, data, size);
            s[size + 1] = 0;
            if (!memchr(data, 0, size)) {
                ge_ds u = {0}, e = {0};
                (void)st_hub_resource_url("https://10.0.0.1:8443", s, &u, &e);
                ge_ds_free(&u);
                ge_ds_free(&e);
                uint64_t len;
                (void)st_hub_binary_range_length(s + 1, 5, 100, &len);
            }
            free(s);
        }
    }
    return 0;
}
#endif

#if FZ_CIBLE == 10
#include "station/st_vigie.h"
#include "station/st_rx_exp.h"

/* Premier octet : 0 vigie.json et vigie-ajouts.json (lecture, patch, écriture),
 * 1 fichier d'historique (lecture, purge, ajout),
 * 2 état du contrôle de position (`GET /api/pilier`) remis au collecteur sur 31 relevés,
 * 3 journaux des envois RINEX (push.jsonl) et des sauvegardes (backups.jsonl), historique de la
 * référence (references.jsonl) et phrases GGA des rovers. */
static const char *vigie_base(void)
{
    static char base[128];
    if (!base[0]) {
        snprintf(base, sizeof base, "/tmp/essai-0/fz-sr-vigie-%d", (int)getpid());
        mkdir("/tmp/essai-0", 0700);
        mkdir(base, 0700);
    }
    return base;
}

static void put(const char *dir, const char *rel, const uint8_t *d, size_t n)
{
    char p[300];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    (void)!write(fd, d, n);
    close(fd);
}

/* Les deux fichiers de réglages et ce qui a été mis de côté : retirés, pour repartir d'un dossier net. */
static void reglages_oter(const char *base)
{
    DIR *x = opendir(base);
    if (!x) return;
    for (struct dirent *e; (e = readdir(x));) {
        if (strncmp(e->d_name, "vigie", 5)) continue;
        char p[400];
        snprintf(p, sizeof p, "%s/%s", base, e->d_name);
        unlink(p);
    }
    closedir(x);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    const char *b = vigie_base();
    const uint8_t *d = data + 1;
    size_t n = size - 1;
    switch (data[0] % 4) {
    case 3: {
        sj *r = st_vigie_push_parse((const char *)d, n, data[0] & 4, data[0] >> 3);
        sj_free(r);
        r = st_vigie_backup_parse((const char *)d, n, data[0] & 4, data[0] >> 3);
        sj_free(r);
        /* groupe « état » : historique de la référence, GGA d'un rover (entrées extérieures) */
        static const char vue[] = "{\"pipelines\":[{\"id\":\"a\",\"declared\":true,\"llh\":[47,-1,80],"
                                  "\"frame\":\"RGF93\"}]}";
        sj *v = sj_parse(vue, sizeof vue - 1);
        r = st_vigie_refs_parse((const char *)d, n, (data[0] & 4) ? "a" : nullptr, data[0] & 8, (data[0] & 16) ? v : nullptr);
        sj_free(r);
        sj_free(v);
        /* récepteurs expérimentaux : nom du port série et type annoncé par le 1033 (texte extérieur) */
        {
            char t[600];
            size_t k = n < sizeof t - 1 ? n : sizeof t - 1;
            memcpy(t, d, k);
            t[k] = 0;
            st_rx_exp_src src;
            (void)st_rx_exp_nom(st_rx_exp_reconnaitre(t, (data[0] & 4) ? t : nullptr, &src));
            (void)st_rx_exp_src_nom(src);
        }
        st_gga g;
        (void)st_rover_gga_parse((const char *)d, n, &g);
        st_rover_gga acc = {0};
        if (st_rover_gga_feed(&acc, d, n)) {
            st_vigie_rover_in in = {.pipeline = "a", .mountpoint = "A", .peer = "192.0.2.1:1", .gga = acc.last,
                                    .gga_n = strlen(acc.last), .gga_ms = 1, .has_base = data[0] & 32,
                                    .base_lat = 47, .base_lon = -1};
            r = st_vigie_rover(&in, size, 2);
            sj_free(r);
        }
        break;
    }
    case 0: {
        /* Octet suivant, si demandé : où l'entrée se partage entre les deux fichiers. */
        size_t ici = (data[0] & 4) && n ? 1 + d[0] % n : n;
        put(b, ST_VIGIE_FILE, d + (ici < n), ici - (ici < n));
        if (ici < n) put(b, ST_VIGIE_AJOUTS, d + ici, n - ici);
        st_vigie_settings s, lu;
        ge_ds e = {0};
        (void)st_vigie_settings_load(b, &s, &e);
        ge_ds_free(&e);
        /* Ce qui est écrit se relit, à l'identique : jamais un fichier que le programme refuserait. */
        if (!st_vigie_settings_save(b, &s) || !st_vigie_settings_load(b, &lu, &e)) abort();
        ge_ds_free(&e);
        sj *avant = st_vigie_settings_json(&s), *apres = st_vigie_settings_json(&lu);
        ge_ds ta = {0}, tb = {0};
        if (avant && apres) {
            sj_write(&ta, avant);
            sj_write(&tb, apres);
            if (ta.len != tb.len || memcmp(ta.s, tb.s, ta.len)) abort();
        }
        ge_ds_free(&ta);
        ge_ds_free(&tb);
        sj_free(avant);
        sj_free(apres);
        reglages_oter(b);
        sj *v = sj_parse((const char *)d, n);
        if (v) {
            (void)st_vigie_settings_patch(&s, v, &e);
            ge_ds_free(&e);
            sj *o = st_vigie_settings_json(&s);
            sj_free(o);
            sj_free(v);
        }
        break;
    }
    case 1: {
        char p[300];
        snprintf(p, sizeof p, "%s/" ST_HISTO_DIR, b);
        mkdir(p, 0755);
        put(b, ST_HISTO_DIR "/f.jsonl", d, n);
        sj *r = st_histo_read(b, "f.jsonl", (int64_t)(size % 5) - 2, nullptr, nullptr);
        sj_free(r);
        put(b, ST_HISTO_DIR "/disponibilite.jsonl", d, n);
        put(b, ST_HISTO_DIR "/hub.jsonl", d, n);
        st_vigie *v = st_vigie_new(b);
        if (v) {
            r = st_vigie_dispo(v, size % 200, 86400000LL * 3);
            sj_free(r);
            r = st_vigie_outages(v, size % 200, 86400000LL * 3); /* groupe « flux » */
            sj_free(r);
            r = st_vigie_hub_history(v, size, 86400000LL * 3, -1);
            sj_free(r);
            put(b, ST_HISTO_DIR "/signal-constellations.jsonl", d, n);
            r = st_vigie_constellations(v, (size & 1) ? "a" : nullptr, size, 86400000LL * 3);
            sj_free(r);
            put(b, ST_HISTO_DIR "/ciel.jsonl", d, n);
            r = st_vigie_skymap(v, (size & 1) ? "a" : nullptr, size, 1 + size % 200, 86400000LL * 3);
            sj_free(r);
            put(b, ST_HISTO_DIR "/dernieres-24h.jsonl", d, n);
            r = st_vigie_24h(v, (size & 1) ? "a" : nullptr, 86400000LL * 3);
            sj_free(r);
            put(b, ST_HISTO_DIR "/" ST_VIGIE_ACCESS_FILE, d, n);
            sj *on = sj_parse("{\"journal_acces\":true}", 22);
            ge_ds e = {0};
            if (on && st_vigie_apply(v, on, 86400000LL * 3, &e)) {
                st_vigie_access_note(v, "192.0.2.1", size & 1, size & 2, 86400000LL * 3);
                st_vigie_access_login(v, "192.0.2.1", size & 4, 86400000LL * 3); /* pages Diagnostics */
                r = st_vigie_access(v, size % 40, 86400000LL * 3);
                sj_free(r);
            }
            ge_ds_free(&e);
            sj_free(on);
            st_vigie_free(v);
        }
        size_t rm;
        (void)st_histo_purge(b, "f.jsonl", 1000, 500, 256, &rm);
        (void)st_histo_append(b, "f.jsonl", "{\"t\":1}\n", 8, 64);
        (void)st_histo_erase(b);
        break;
    }
    default: {
        sj *pil = sj_parse((const char *)d, n);
        st_vigie *v = st_vigie_new(b);
        for (int k = 0; v && k < 31; k++) {
            st_hub_rtt r = {.sum_ms = size, .n = (uint64_t)k % 3, .max_ms = size, .fail = (uint64_t)k % 2};
            st_vigie_sample(v, 1796000100000LL + k * 10000LL, pil, nullptr, 0, &r);
        }
        sj *h = v ? st_vigie_pilier_history(v, nullptr, 24, 1796000500000LL) : nullptr;
        sj_free(h);
        h = v ? st_vigie_hub_history(v, 24, 1796000500000LL, (double)size) : nullptr;
        sj_free(h);
        h = v ? st_vigie_flux_counters(v, 1796000500000LL, (int64_t)size) : nullptr; /* groupe « flux » */
        sj_free(h);
        st_vigie_free(v);
        sj_free(pil);
        (void)st_histo_erase(b);
        break;
    }
    }
    return 0;
}
#endif

#if FZ_CIBLE == 11 || FZ_CIBLE == 13
#include <openssl/sha.h>

#include "station/st_restauration.h"
#include "station/st_settings.h"

/* Aperçu, puis application avec la réponse qu'il demande ; ce qui est écrit se relit. */
static void restaurer_essai(const char *p, bool neuf, const char *d, size_t n)
{
    static const char PORTS[] = "[{\"path\":\"/dev/serial/by-id/usb-u-blox_GNSS-if00\",\"device\":\"/dev/ttyACM0\",\"label\":\"a\"}]";
    sj *ports = sj_parse(PORTS, sizeof PORTS - 1);
    st_resto_lieu l = {.config_path = p, .neuf = neuf, .listen = neuf ? "127.0.0.1:2" : nullptr, .ports = ports};
    st_resto_refus e = {0};
    sj *a = st_resto_apercu(&l, d, n, &e);
    st_resto_refus_free(&e);
    const char *h, *envoi;
    size_t hn, en;
    if (a && sj_as_str(sj_get(a, "apercu"), &h, &hn) && sj_as_str(sj_get(a, "envoi"), &envoi, &en)) {
        sj *c = sj_obj();
        if (c && strcmp(envoi, "aucun")) (void)sj_set(c, "envoyer", sj_bool(!strcmp(envoi, "choix") && n % 2));
        st_resto_bilan b;
        if (st_resto_appliquer(&l, d, n, h, c, &b, &e)) {
            st_config cfg;
            ge_ds x = {0};
            if (st_config_load(p, &cfg, &x)) abort();
            st_config_free(&cfg);
            ge_ds_free(&x);
            st_resto_reprise(p);
        }
        ge_ds_free(&b.copie);
        st_resto_refus_free(&e);
        sj_free(c);
    }
    sj_free(a);
    sj_free(ports);
}
#endif

#if FZ_CIBLE == 11

/* Premier octet : 0 changements groupés {"changes":[…]} appliqués à un station.toml d'essai,
 * 1 fichier de réglages restauré, 2 réglages d'usine tirés du texte lu comme station.toml. */
static const char T0[] = "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\n"
                         "kind = \"tcp\"\naddress = \"127.0.0.1:9\"\n[[pipeline.output]]\nkind = \"file\"\ndir = \"a\"\n";

static const char *toml_essai(void)
{
    static char base[128], path[200];
    if (!base[0]) {
        snprintf(base, sizeof base, "/tmp/essai-0/fz-sr-reglages-%d", (int)getpid());
        mkdir("/tmp/essai-0", 0700);
        mkdir(base, 0700);
        snprintf(path, sizeof path, "%s/station.toml", base);
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        (void)!write(fd, T0, sizeof T0 - 1);
        close(fd);
    }
    return path;
}

/* Copies gardées à chaque écriture : effacées pour ne pas remplir le disque. */
static void sans_copies(const char *path)
{
    char cmd[300];
    const char *sl = strrchr(path, '/');
    snprintf(cmd, sizeof cmd, "%.*s", (int)(sl - path), path);
    char motif[400];
    snprintf(motif, sizeof motif, "find '%s' -name 'station.toml.*' -delete 2>/dev/null", cmd);
    (void)!system(motif);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    const char *d = (const char *)data + 1;
    size_t n = size - 1;
    ge_ds bk = {0}, what = {0}, err = {0};
    switch (data[0] % 3) {
    case 0: {
        sj *v = sj_parse(d, n);
        const sj *l = v ? sj_get(v, "changes") : nullptr;
        st_change cs[ST_SETTINGS_MANY_MAX];
        st_settings_extra xs[ST_SETTINGS_MANY_MAX];
        size_t nc = 0, nx = 0;
        bool bon = l && l->kind == SJ_ARR && l->a.n >= 1 && l->a.n <= ST_SETTINGS_MANY_MAX;
        for (size_t i = 0; bon && i < l->a.n; i++) {
            ge_ds e = {0};
            st_settings_extra x = {0};
            int r = st_settings_extra_from_json(l->a.v[i], &x, &e);
            ge_ds_free(&e);
            if (r == 1)
                xs[nx++] = x;
            else if (r == 0 && st_change_from_json(l->a.v[i], &cs[nc]))
                nc++;
            else
                bon = false;
        }
        if (bon) {
            const char *p = toml_essai();
            (void)st_settings_rewrite_many(p, data[0] & 4 ? ST_MODE_PRO : ST_MODE_SIMPLE, cs, nc, xs, nx, &bk, &what, &err);
            sans_copies(p);
        }
        for (size_t i = 0; i < nc; i++) st_change_free(&cs[i]);
        for (size_t i = 0; i < nx; i++) st_settings_extra_free(&xs[i]);
        sj_free(v);
        break;
    }
    case 1: {
        const char *p = toml_essai();
        restaurer_essai(p, false, d, n);
        sans_copies(p);
        break;
    }
    default: {
        st_config cfg;
        if (st_config_parse(d, n, &cfg)) {
            ge_ds out = {0};
            (void)st_settings_factory_text(&cfg, &out, &err);
            ge_ds_free(&out);
            st_config_free(&cfg);
        }
        break;
    }
    }
    ge_ds_free(&bk);
    ge_ds_free(&what);
    ge_ds_free(&err);
    return 0;
}
#endif

#if FZ_CIBLE == 12
#include "station/st_vigie.h"

/* Premier octet : pair → marqueur de l'historique des mises à jour (nom en -pending ou -rollback),
 * lu par st_vigie_maj_history ; impair → raison (et contenu du fichier de réglages) de « Créer une
 * sauvegarde » ; la copie faite est retirée aussitôt. Impair avec le bit 0x40 (suites du groupe) :
 * contenu d'un journal de la Station filtré puis purgé (`journaux_jours`), même octets lus comme
 * réglages JSON (préférences des mises à jour, accord) puis décision d'accord sur une offre. */
static const char *sys_base(void)
{
    static char base[128];
    if (!base[0]) {
        snprintf(base, sizeof base, "/tmp/essai-0/fz-sr-systeme-%d", (int)getpid());
        mkdir("/tmp/essai-0", 0700);
        mkdir(base, 0700);
        char p[200];
        snprintf(p, sizeof p, "%s/bin", base);
        mkdir(p, 0700);
        snprintf(p, sizeof p, "%s/bin/history", base);
        mkdir(p, 0700);
    }
    return base;
}

static void sys_put(const char *path, const uint8_t *d, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    (void)!write(fd, d, n);
    close(fd);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    const char *b = sys_base();
    const uint8_t *d = data + 1;
    size_t n = size - 1;
    char p[300];
    if (!(data[0] & 1)) {
        snprintf(p, sizeof p, "%s/bin/history/m%u-%s.json", b, (unsigned)(data[0] >> 2) % 4,
                 (data[0] & 2) ? "rollback" : "pending");
        sys_put(p, d, n);
        sj *r = st_vigie_maj_history(b, 1 + (data[0] >> 4));
        sj_free(r);
        return 0;
    }
    if (data[0] & 0x40) {
        /* journal : filtre en mémoire (même tampon), puis purge du fichier */
        char *t = malloc(n + 1);
        if (t) {
            memcpy(t, d, n);
            size_t rm = 0, w = st_vigie_journal_filter(t, n, 1797163200000LL - (int64_t)(data[0] >> 3) * 86400000LL, t, &rm);
            if (w > n || rm > n + 1) abort();
            free(t);
        }
        snprintf(p, sizeof p, "%s/journal-etats.jsonl", b);
        sys_put(p, d, n);
        /* Le relevé de campagne ne peut compter ni plus de sept jours, ni
         * plus d'octets que le journal fourni, même avec une ligne coupée. */
        sj *liste = sj_obj();
        if (liste && sj_set(liste, "recordings", sj_arr()) &&
            st_vigie_campagne(liste, nullptr, b, 1797163200000LL)) {
            const sj *logs = sj_get(sj_get(liste, "campaign"), "logs");
            uint64_t jours, octets;
            if (!sj_is_null(logs) && (!sj_as_u64(sj_get(logs, "days"), &jours) || !jours || jours > 7 ||
                                      !sj_as_u64(sj_get(logs, "bytes"), &octets) || octets > n)) abort();
        }
        sj_free(liste);
        size_t rm = 0;
        (void)st_vigie_journaux_purge(b, 7u + (data[0] >> 3), 1797163200000LL, &rm);
        unlink(p);
        /* réglages et décision */
        st_vigie_settings s;
        st_vigie_settings_default(&s);
        sj *v = sj_parse((const char *)d, n);
        ge_ds e = {0};
        if (v) {
            (void)st_vigie_settings_patch(&s, v, &e);
            sj *o = st_vigie_settings_json(&s);
            st_vigie_settings r;
            st_vigie_settings_default(&r);
            ge_ds e2 = {0};
            if (o && !st_vigie_settings_patch(&r, o, &e2)) abort(); /* ce qui est écrit se relit */
            ge_ds_free(&e2);
            sj_free(o);
            const char *ver = "9.9.9";
            size_t vn;
            const sj *x = sj_get(v, "version");
            char vb[80];
            if (x && sj_as_str(x, &ver, &vn) && vn < sizeof vb) {
                memcpy(vb, ver, vn);
                vb[vn] = 0;
                ver = vb;
            } else {
                ver = "9.9.9";
            }
            ge_ds why = {0};
            (void)st_vigie_maj_decide(&s, (int64_t)(data[0] >> 3), ver, "2.8.1", (int)(size % 1440), &why);
            ge_ds_free(&why);
            sj_free(v);
        }
        ge_ds_free(&e);
        return 0;
    }
    snprintf(p, sizeof p, "%s/station.toml", b);
    sys_put(p, d, n);
    int status = 0;
    ge_ds e = {0};
    sj *r = st_vigie_sauvegarde(p, (const char *)d, n, 1797163200000LL, (data[0] & 2) ? UINT64_MAX : 0, &status, &e);
    ge_ds_free(&e);
    const char *c;
    size_t cn;
    if (r && sj_as_str(sj_get(r, "name"), &c, &cn) && cn < 200) {
        char q[600];
        snprintf(q, sizeof q, "%s/%.*s", b, (int)cn, c);
        unlink(q);
    }
    sj_free(r);
    snprintf(p, sizeof p, "%s/reglages.jsonl", b);
    unlink(p);
    return 0;
}
#endif

#if FZ_CIBLE == 13
/* Premier octet : bit 0 → restauration-en-cours.json (son empreinte est celle de station.toml si elle n'y
 * est pas) ; sinon fichier de réglages, sur une Station neuve (bit 1) ou en service. */
static const char T0[] = "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\n"
                         "kind = \"tcp\"\naddress = \"127.0.0.1:9\"\n[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"h\"\n"
                         "mountpoint = \"M\"\npassword_file = \"secrets/a\"\n";

static void poser(const char *b, const char *nom, const char *t, size_t n)
{
    char p[300];
    snprintf(p, sizeof p, "%s/%s", b, nom);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    (void)!write(fd, t, n);
    close(fd);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    const char *d = (const char *)data + 1;
    size_t n = size - 1;
    char b[128], p[200], cmd[300];
    mkdir("/tmp/essai-0", 0700);
    snprintf(b, sizeof b, "/tmp/essai-0/fz-sr-resto-%d", (int)getpid());
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", b);
    mkdir(b, 0700);
    snprintf(p, sizeof p, "%s/secrets", b);
    mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/station.toml", b);
    bool neuf = !(data[0] & 1) && (data[0] & 2);
    if (!neuf) {
        poser(b, "station.toml", T0, sizeof T0 - 1);
        poser(b, "secrets/a", "motdupasse", 10);
    }
    if (data[0] & 1) {
        poser(b, "restauration-en-cours.json", d, n);
        sj *v = sj_parse(d, n);
        if (v && v->kind == SJ_OBJ && !sj_get(v, "station_sha256")) {
            unsigned char h[SHA256_DIGEST_LENGTH];
            char x[65];
            SHA256((const unsigned char *)T0, sizeof T0 - 1, h);
            for (int k = 0; k < 32; k++) snprintf(x + 2 * k, 3, "%02x", h[k]);
            ge_ds t = {0};
            if (sj_set(v, "station_sha256", sj_str(x))) sj_write(&t, v);
            if (t.s) poser(b, "restauration-en-cours.json", t.s, t.len);
            ge_ds_free(&t);
        }
        sj_free(v);
        st_resto_reprise(p);
    } else {
        restaurer_essai(p, neuf, d, n);
    }
    (void)!system(cmd);
    return 0;
}
#endif
