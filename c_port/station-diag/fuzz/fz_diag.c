/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer du point 6 de la tranche 2 (pilier, system, backup, agents, diag).
 * FZ_CIBLE choisit l'entrée lue :
 *   0 sd_pilier : trames quelconques reçues des deux flux par le contrôle de position (1005,
 *                 tramage, époques, ligne de base), fenêtre lue de l'environnement
 *   1 sd_logs   : événements du journal et recherches (minuscules, sigma final, masquage des
 *                 codes), texte du journal
 *   2 sd_storage: /proc/self/mountinfo quelconque sur une petite arborescence /sys, réponse de
 *                 smartctl, réponse du contrôleur de stockage, commande et réponse expurgée
 *   3 sd_serde  : corps des routes /api/system/storage (structure imbriquée) et ActionOnly
 *   4 sd_age    : fichier age quelconque déchiffré avec une clé fixe, fichier d'identités,
 *                 destinataire Bech32, base64
 *   5 sd_tar    : archive tar en clair quelconque (entrées, noms longs GNU, en-têtes)
 *   6 sd_agents : premier octet pair : mémoire `agents.json` quelconque (lue, réécrite) ;
 *                 impair : suite d'observations tirées des octets (instants, états, satellites,
 *                 C/N0, sorties, machine, hub) passée au moteur, puis rapport et télémétrie
 *   7 sd_diag   : sorties de journalctl (JSON) et de dmesg, mountinfo, diag-demarrages.json,
 *                 routes, /proc/net/wireless, resolv.conf, adresses, horodatages de dmesg, JSON
 *                 des journaux et des lignes (texte)
 *   8 sd_flotte : contexte du réseau rendu par le hub, JSON quelconque lu comme `FleetContext`
 *                 puis donné au coordinateur
 */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <unistd.h>

#include "station/st_age.h"
#include "station/st_agents.h"
#include "station/st_diag.h"
#include "../src/sd_diag_int.h"
#include "../src/sd_util.h"
#include "station/st_backup.h"
#include "station/st_pilier.h"
#include "station/st_storage.h"
#include "station/st_system.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if FZ_CIBLE == 0
/* Entrée : morceaux [drapeau, longueur, octets…] ; le drapeau choisit le flux. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char env[24];
    size_t ne = size < sizeof env - 1 ? size : sizeof env - 1;
    memcpy(env, data, ne);
    env[ne] = 0;
    int64_t w = st_pilier_window_of(env);
    st_pilier *p = st_pilier_new();
    if (!p) return 0;
    double e[3] = {4201000.5, 177000.25, 4779000.75};
    st_pilier_task *t = nullptr;
    if (st_pilier_task_new(p, "a", "b", e, (size & 1) ? e : nullptr, w, &t) && t) {
        size_t i = 0;
        int64_t now = INT64_C(1793440800000);
        while (i + 2 <= size) {
            bool r = data[i] & 1;
            size_t n = data[i + 1];
            i += 2;
            if (n > size - i) n = size - i;
            (void)st_pilier_task_frame(t, r, data + i, n, now);
            now += (data[i - 2] >> 1) * 37;
            i += n;
        }
        st_pilier_task_free(t);
    }
    sj *s = st_pilier_status(p, INT64_C(1793440900000), w);
    sj_free(s);
    st_pilier_cond *c;
    size_t nc;
    if (st_pilier_conditions(p, INT64_C(1793440900000), w, &c, &nc)) st_pilier_conds_free(c, nc);
    st_pilier_free(p);
    return 0;
}
#endif

#if FZ_CIBLE == 1
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* Morceaux séparés par 0xff : niveau (premier octet), cible, message ; la dernière part
     * est la recherche. */
    static const char *const LV[] = {"error", "warn", "info", "debug", "trace"};
    size_t a = 0, k = 0;
    char *buf = malloc(size + 1);
    if (!buf) return 0;
    for (size_t i = 0; i <= size; i++) {
        if (i < size && data[i] != 0xff) continue;
        size_t n = i - a;
        memcpy(buf, data + a, n);
        buf[n] = 0;
        if (ge_utf8_valid(buf, n) && strlen(buf) == n) {
            if (i == size) {
                sj *v = st_logs(k % 7, LV[k % 5], buf, n);
                sj_free(v);
                ge_ds l = {0};
                st_str_lower_full(&l, buf, n);
                ge_ds_free(&l);
            } else {
                (void)st_log_push("2026-11-21T10:00:00.000Z", LV[n % 5], k & 1 ? "station_core::api" : buf, buf);
            }
        }
        k++;
        a = i + 1;
    }
    free(buf);
    ge_ds t = {0};
    st_logs_text(&t);
    ge_ds_free(&t);
    st_log_clear();
    return 0;
}
#endif

#if FZ_CIBLE == 2
static char base[256];

static void put(const char *rel, const char *txt)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", base, rel);
    FILE *f = fopen(p, "w");
    if (f) {
        fputs(txt, f);
        fclose(f);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!base[0]) {
        snprintf(base, sizeof base, "/tmp/essai-0/sd-fuzz-%d", (int)getpid());
        char p[512];
        const char *dirs[] = {"", "/sys", "/sys/block", "/sys/block/sda", "/sys/block/sda/sda1", "/sys/block/mmcblk0",
                              "/sys/block/mmcblk0/device", "/root", "/root/ssd", "/root/state"};
        for (size_t k = 0; k < sizeof dirs / sizeof dirs[0]; k++) {
            snprintf(p, sizeof p, "%s%s", base, dirs[k]);
            mkdir(p, 0755);
        }
        put("sys/block/sda/dev", "8:0\n");
        put("sys/block/sda/size", "1000\n");
        put("sys/block/sda/sda1/partition", "1");
        put("sys/block/sda/sda1/dev", "8:1");
        put("sys/block/mmcblk0/dev", "179:0");
        put("sys/block/mmcblk0/device/type", "SD");
    }
    char mounts[512], sys[512], root[512];
    snprintf(mounts, sizeof mounts, "%s/mounts", base);
    snprintf(sys, sizeof sys, "%s/sys", base);
    snprintf(root, sizeof root, "%s/root", base);
    FILE *f = fopen(mounts, "wb");
    if (!f) return 0;
    fwrite(data, 1, size, f);
    fclose(f);
    static const st_storage_path IMP[] = {{"state", "/state"}, {"archives", "/ssd/x"}, {"c", "/"}};
    sj *v = st_storage_collect(sys, mounts, root, IMP, 3);
    sj_free(v);
    (void)st_smart_health((const char *)data, size, size ? data[0] : 0);
    ge_ds e = {0};
    sj *r = st_local_control_reply((const char *)data, size, &e);
    ge_ds_free(&e);
    if (r) {
        static const char *const C[] = {"status", "preview", "apply"};
        sj *x = st_storage_safe_reply(C[size % 3], sj_get(r, "status") ? sj_get(r, "status") : r);
        sj_free(x);
        sj_free(r);
    }
    sj *j = sj_parse((const char *)data, size);
    if (j) {
        st_storage_cmd c = {0};
        const char *s;
        size_t n;
        if (sj_as_str(sj_get(j, "command"), &s, &n) && strlen(s) == n) {
            c.command = strdup(s);
            if (sj_as_str(sj_get(j, "dataset"), &s, &n) && strlen(s) == n) {
                c.has_dataset = true;
                c.dataset = strdup(s);
            }
            if (sj_as_str(sj_get(j, "target"), &s, &n) && strlen(s) == n) {
                c.has_target = true;
                c.target = strdup(s);
            }
            if (sj_as_str(sj_get(j, "plan_token"), &s, &n) && strlen(s) == n) {
                c.has_plan_token = true;
                c.plan_token = strdup(s);
            }
            c.has_confirmed = sj_as_bool(sj_get(j, "confirmed"), &c.confirmed);
            sj *b = c.command ? st_storage_cmd_body(&c) : nullptr;
            sj_free(b);
            st_storage_cmd_free(&c);
        }
        sj_free(j);
    }
    return 0;
}
#endif

#if FZ_CIBLE == 3
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    sf_value v[2];
    ge_ds m = {0};
    int st = st_serde_struct_nested((const char *)data, size, "StorageAction", ST_STORAGE_ACTION, 2, true,
                                    ST_STORAGE_NEST, 1, v, &m);
    if (st == 0) st_serde_values_free(v, 2);
    ge_ds_free(&m);
    sf_value a[1];
    st = st_serde_struct((const char *)data, size, "ActionOnly", ST_ACTION_ONLY, 1, a, &m);
    if (st == 0) st_serde_values_free(a, 1);
    ge_ds_free(&m);
    return 0;
}
#endif

#if FZ_CIBLE == 4
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const uint8_t SK[1][32] = {{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                                       17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32}};
    ge_ds pt = {0}, err = {0};
    (void)st_age_decrypt(data, size, SK, 1, &pt, &err);
    ge_ds_free(&pt);
    ge_ds_free(&err);
    uint8_t(*sks)[32] = nullptr;
    size_t n = 0;
    if (st_age_identity_file((const char *)data, size, &sks, &n, &err)) st_age_keys_free(sks, n);
    ge_ds_free(&err);
    uint8_t k[32];
    (void)st_age_recipient((const char *)data, size, k);
    ge_ds o = {0};
    (void)st_b64_nopad_decode((const char *)data, size, &o);
    ge_ds_free(&o);
    return 0;
}
#endif

#if FZ_CIBLE == 5
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    sj *l = nullptr;
    ge_ds err = {0};
    if (st_backup_tar_list(data, size, &l, &err)) sj_free(l);
    ge_ds_free(&err);
    return 0;
}
#endif

#if FZ_CIBLE == 6
typedef struct {
    const uint8_t *p;
    size_t n, i;
} rd;

static unsigned u8(rd *r) { return r->i < r->n ? r->p[r->i++] : 0; }
static int64_t i16(rd *r)
{
    unsigned a = u8(r), b = u8(r);
    return (int16_t)(uint16_t)(a | b << 8);
}
static double f8(rd *r)
{
    unsigned b = u8(r);
    if (b == 255) return HUGE_VAL;
    if (b == 254) return -0.0;
    return (double)b / 4.0 - 10.0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0) return 0;
    if (!(data[0] & 1)) {
        st_ag_learned l;
        if (st_ag_learned_parse((const char *)data + 1, size - 1, &l)) {
            ge_ds d = {0};
            st_ag_learned_json(&d, &l);
            st_ag_learned r;
            if (st_ag_learned_parse(d.s ? d.s : "", d.len, &r)) st_ag_learned_free(&r);
            ge_ds_free(&d);
            st_ag_learned_free(&l);
        }
        return 0;
    }
    static const char *const IDS[] = {"a", "b", "c", "d"}, *const GR[] = {nullptr, "A", "B", "A"};
    static const char *const ST[] = {"receiving", "receiving", "connecting", "error", "silent",
                                     "absent", "maintenance", "disabled", "", nullptr};
    static const char *const SYS[] = {"C", "E", "G", "R"}, *const BD[] = {"1", "2", "5", "6", "7"};
    static const char *const OST[] = {"connected", "retry", "auth_refused", "not_found", "conflict",
                                      "connecting", "waiting_data", "disabled", "error"};
    static const char *const LAB[] = {"ntrip v2 c1.ex:2101/MP", "ntrip c2.ex:2101", "rinex jour",
                                      "serveur tcp 0.0.0.0:5000", ""};
    static const char *const ERR[] = {nullptr, "dns error: failed to lookup address", "timed out", "",
                                      "401 Unauthorized"};
    static const char *const PW[] = {"under_voltage", "under_voltage_occurred", "throttled", "freq_capped"};
    static const char *const VD[] = {nullptr, "ok", "moved", "ambiguous", "unknown"};
    rd r = {data, size, 1};
    st_ag_learned l = {0};
    st_ag_engine *e = st_ag_engine_new(&l);
    if (!e) return 0;
    st_ag_fleet_event fe[2] = {
        {.family = "signal.cn0", .label = "x", .cause = "cause", .count = 2, .total = 5, .includes_you = true},
        {.family = "flux.caster_refused", .label = "", .cause = "", .since_utc = "2026-01-01T00:00:00Z", .count = 1,
         .total = 3}};
    st_ag_fleet fl = {.reporting = 3, .events = fe, .n_events = 2};
    int64_t t = 1'790'000'000'000;
    st_ag_step last = {0};
    bool hubc = false, has_fleet = false;
    for (int step = 0; step < 150 && r.i < r.n; step++) {
        unsigned j = u8(&r);
        t += j == 255 ? i16(&r) * 1'000'000 : 30'000 * (int64_t)(1 + j % 8);
        st_ag_chain ch[4];
        st_ag_kv sats[4][4], cn0[4][5];
        st_ag_out outs[4][3];
        size_t nc = u8(&r) % 5;
        for (size_t c = 0; c < nc; c++) {
            unsigned f = u8(&r);
            ch[c] = (st_ag_chain){.id = IDS[c],
                                  .group = GR[f % 4],
                                  .suspended = (f & 0x80) != 0,
                                  .input_state = ST[u8(&r) % 10],
                                  .input_connections = f % 3};
            if (f & 4) {
                ch[c].has_age = true;
                ch[c].last_frame_age_s = f8(&r);
            }
            unsigned m = u8(&r) | u8(&r) << 8;
            for (size_t k = 0; k < 4; k++)
                if (m & (1u << k)) sats[c][ch[c].n_sats++] = (st_ag_kv){SYS[k], (double)(u8(&r) % 20)};
            for (size_t k = 0; k < 5; k++)
                if (m & (1u << (k + 4))) cn0[c][ch[c].n_cn0++] = (st_ag_kv){BD[k], f8(&r) + 40.0};
            ch[c].sats = sats[c];
            ch[c].cn0 = cn0[c];
            if (f & 8) {
                ch[c].has_latency = true;
                ch[c].latency_ms = i16(&r);
            }
            if (f & 16) {
                ch[c].has_offset = true;
                ch[c].receiver_offset_m = f8(&r) / 10.0;
            }
            if (f & 32) {
                ch[c].has_auto = true;
                double x = f8(&r), y = f8(&r), z = f8(&r);
                size_t ns = u8(&r);
                ch[c].autonomous = (st_auto_view){{x, y, z}, ns, t - i16(&r) * 10};
            }
            size_t no = u8(&r) % 4;
            for (size_t k = 0; k < no; k++) {
                unsigned o = u8(&r);
                outs[c][k] = (st_ag_out){.kind = o & 8 ? "rinex" : "ntrip",
                                         .label = LAB[o % 5],
                                         .host = (o & 16) ? "c1.ex" : nullptr,
                                         .state = OST[(o >> 2) % 9],
                                         .last_error = ERR[u8(&r) % 5]};
            }
            ch[c].outputs = outs[c];
            ch[c].n_outputs = no;
        }
        unsigned h = u8(&r);
        const char *pw[2] = {PW[h % 4], PW[(h >> 2) % 4]};
        st_ag_obs o = {.t_ms = t, .chains = ch, .n_chains = nc};
        o.host = (st_ag_host){.has_temp = h & 1,
                              .temp_c = (float)f8(&r) * 4.0f,
                              .has_disk = h & 2,
                              .disk_used_pct = (float)f8(&r) * 2.0f,
                              .has_cpu = h & 4,
                              .cpu_pct = (float)f8(&r) * 2.0f,
                              .has_rss = h & 8,
                              .rss_mb = (float)f8(&r) * 3.0f,
                              .has_clock = h & 16,
                              .clock_synced = h & 32,
                              .power = pw,
                              .n_power = (h >> 6) % 3};
        unsigned hb = u8(&r);
        hubc = hb & 1;
        has_fleet = hb & 2;
        o.hub = (st_ag_hub){.configured = hubc,
                            .has_linked = hb & 4,
                            .linked = hb & 8,
                            .fleet = has_fleet ? &fl : nullptr,
                            .position_verdict = VD[(hb >> 4) % 5]};
        st_ag_step_free(&last);
        if (!st_ag_engine_step(e, &o, &last)) break;
    }
    sj *lr = st_ag_engine_learning(e);
    st_ag_report rep = {.at_ms = t,
                        .active = last.active,
                        .n_active = last.n_active,
                        .findings = last.findings,
                        .n_findings = last.n_findings,
                        .events = sj_clone(st_ag_engine_events(e)),
                        .learning = lr,
                        .fleet = has_fleet ? st_ag_fleet_json(&fl) : nullptr,
                        .hub_configured = hubc,
                        .steps = st_ag_engine_steps(e),
                        .running = true};
    sj *v = st_ag_report_json(&rep);
    sj_free(v);
    v = st_ag_telemetry_summary(&rep);
    sj_free(v);
    sj_free(rep.events);
    sj_free(rep.fleet);
    sj_free(lr);
    ge_ds d = {0};
    st_ag_learned_json(&d, st_ag_engine_learned(e));
    ge_ds_free(&d);
    st_ag_step_free(&last);
    st_ag_engine_free(e);
    return 0;
}
#endif

#if FZ_CIBLE == 8
/* Contexte du réseau rendu par le hub (`fleet_context`) : JSON quelconque lu comme
 * `FleetContext`, réécrit, puis donné au coordinateur avec un diagnostic de chaque famille. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    sj *v = sj_parse((const char *)data, size);
    st_ag_fleet f;
    if (v && st_ag_fleet_parse(v, &f)) {
        sj_free(st_ag_fleet_json(&f));
        static const char *const cl[] = {"signal.cn0_low", "flux.caster_auth", "position.hub_moved", "diag.disk"};
        st_ag_finding fi[4];
        for (size_t k = 0; k < 4; k++)
            fi[k] = (st_ag_finding){.agent = "flux", .class_ = (char *)cl[k], .level = "warning", .text = (char *)"x"};
        st_ag_obs o = {.t_ms = 1790000000000, .hub = {.configured = true, .has_linked = true, .linked = true, .fleet = &f}};
        st_ag_diag *d = nullptr;
        size_t nd = 0;
        if (st_ag_coordinate(&o, fi, 4, &d, &nd)) st_ag_diags_free(d, nd);
        st_ag_fleet_clear(&f);
    }
    sj_free(v);
    return 0;
}
#endif

#if FZ_CIBLE == 7
/* Premier octet : choix du lecteur ; le reste : texte lu (sortie de commande ou fichier). */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0) return 0;
    const char *s = (const char *)data + 1;
    size_t n = size - 1;
    ge_ds lossy = {0};
    sd_lossy(&lossy, s, n); /* les sorties de commandes sont relues en UTF-8 sans perte */
    const char *t = lossy.s ? lossy.s : "";
    size_t tn = lossy.len;
    switch (data[0] % 8) {
    case 0:
    case 1: {
        st_kline *l = nullptr;
        size_t nl = 0;
        bool ok = data[0] % 8 ? st_kparse_dmesg(t, tn, &l, &nl) : st_kparse_journal_json(t, tn, &l, &nl);
        if (ok) {
            st_kcat_summary *ks;
            size_t nk;
            if (st_ksummarize(l, nl, &ks, &nk)) {
                sj_free(st_ksum_json(ks, nk));
                st_ksum_free(ks, nk);
            }
            sj_free(st_krelevant(l, nl, (size_t)data[0]));
            for (size_t k = 0; k < nl; k++) {
                ge_ds d = {0};
                st_dg_strip_ansi(&d, l[k].text, l[k].text_n);
                (void)st_dg_line_level(d.s ? d.s : "", d.len, l[k].has_prio, l[k].prio);
                ge_ds_free(&d);
                const char *p;
                size_t pn;
                (void)st_kusb_port(l[k].text, l[k].text_n, &p, &pn);
            }
            st_klines_free(l, nl);
        }
        break;
    }
    case 2: {
        st_dg_mount *m;
        size_t nm;
        if (st_dg_parse_mountinfo(t, tn, &m, &nm)) {
            char *d[3] = {(char *)"/", (char *)"/data/x", (char *)"rel/./y"};
            size_t *ro, nro;
            if (st_dg_readonly_disks(m, nm, d, 3, &ro, &nro)) free(ro);
            st_dg_mounts_free(m, nm);
        }
        break;
    }
    case 3: {
        st_dg_boot *b;
        size_t nb;
        if (st_dg_boots_parse(s, n, &b, &nb)) {
            bool fresh;
            if (st_dg_note_boot(&b, &nb, "x", 1, 2, &fresh)) {
                st_dg_check c;
                if (st_dg_boots_check(b, nb, true, 5, 1762855200000, &c)) st_dg_check_free(&c);
            }
            st_dg_boots_free(b, nb);
        }
        (void)st_dg_boot_end(t, tn);
        break;
    }
    case 4: {
        char *a, *g;
        if (st_dg_route_v4(t, tn, &a, &g)) free(a), free(g);
        if (st_dg_route_v6(t, tn, &a)) free(a);
        double q;
        (void)st_dg_parse_wireless(t, tn, "wlan0", &q);
        char **ns;
        size_t nn;
        if (st_dg_nameservers(t, tn, &ns, &nn)) sd_sv_free(ns, nn);
        break;
    }
    case 5: {
        char *h = sd_strn(t, tn);
        uint16_t p;
        char *host;
        if (h && !memchr(t, 0, tn) && st_dg_host_port(h, &host, &p)) free(host);
        free(h);
        int64_t ms;
        (void)sd_parse_dmesg_ts(t, tn, &ms);
        break;
    }
    default: {
        sj *v = sj_parse(t, tn);
        ge_ds d = {0};
        st_dg_lines_text(&d, v);
        st_dg_checks_text(&d, "t", v);
        ge_ds_free(&d);
        sj_free(v);
        (void)st_dg_journal_denied(t, tn);
        break;
    }
    }
    ge_ds_free(&lossy);
    return 0;
}
#endif
