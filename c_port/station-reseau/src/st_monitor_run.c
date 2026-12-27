/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Surveillance en marche (lot A, tranche 2) : port de `sample_host`, `sample_pipes`, `tick`,
 * `current` et `history` de station-core/src/monitor.rs. La boucle de 10 s est un minuteur
 * libevent (st_api). Lecture de /proc et /sys comme le Rust ; `adjtimex` (Linux) pour l'état de
 * l'horloge, comme `libc::adjtimex`. */
#define _DEFAULT_SOURCE /* adjtimex (Linux), comme le Rust ; le reste est POSIX.1-2008 */
#define _POSIX_C_SOURCE 200809L
#include "station/st_monitor_run.h"
#include "station/st_horloge.h"
#include "station/st_delays.h"
#include "station/st_hub_run.h"
#include "station/st_notify.h"
#include "station/st_system.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/timex.h>

#include "../../station/src/st_util.h"

typedef struct {
    uint64_t in_bytes, in_frames, crc;
    uint64_t (*out)[2];
    size_t n_out;
} pipe_counters;

typedef struct {
    uint64_t cpu_busy, cpu_total;
    st_mon_netdev *net;
    size_t n_net;
} counters;

/* Pas d'historique : valeurs compactes, possédées. */
typedef struct {
    st_mon_sample s;
    st_mon_pipe_sample *pipes;
} sample_owned;

struct st_mon_state {
    /* hôte du dernier relevé (chaînes possédées) */
    bool has_host;
    st_mon_host host;
    char *hostname, *model, *kernel, *disk_path;
    st_mon_netif *net;
    const char *power[9];
    /* chaînes du dernier relevé */
    st_mon_pipe *pipes;
    size_t n_pipes;
    st_mon_out **outs;
    st_mon_alerts alerts;
    sj *events; /* 200 au plus */
    st_horloge_veille horloge; /* sauts de l'heure murale (C seulement) */
    sample_owned *hist; /* file circulaire */
    size_t hist_head, hist_n;
    /* layout : (id, libellés des sorties) */
    char **lay_id;
    char ***lay_outs;
    size_t *lay_n;
    size_t n_lay;
    /* compteurs */
    bool has_prev;
    counters prev;
    uint64_t prev_at, start_ns;
    pipe_counters *prev_pipes;
    size_t n_prev_pipes;
};

st_mon_state *st_mon_state_new(void)
{
    st_mon_state *s = calloc(1, sizeof *s);
    if (!s) return nullptr;
    s->events = sj_arr();
    s->hist = calloc(ST_MON_HISTORY, sizeof *s->hist);
    if (!s->events || !s->hist) {
        st_mon_state_free(s);
        return nullptr;
    }
    return s;
}

static void free_host(st_mon_state *s)
{
    free(s->hostname);
    free(s->model);
    free(s->kernel);
    free(s->disk_path);
    free(s->net);
    s->hostname = s->model = s->kernel = s->disk_path = nullptr;
    s->net = nullptr;
    s->has_host = false;
}

static void free_pipes(st_mon_state *s)
{
    for (size_t i = 0; i < s->n_pipes; i++) {
        free((char *)s->pipes[i].id);
        free((char *)s->pipes[i].input_label);
        if (s->outs) {
            for (size_t j = 0; j < s->pipes[i].n_outputs; j++) {
                free((char *)s->outs[i][j].label);
                free((char *)s->outs[i][j].name);
                free((char *)s->outs[i][j].last_error);
            }
            free(s->outs[i]);
        }
    }
    free(s->pipes);
    free(s->outs);
    s->pipes = nullptr;
    s->outs = nullptr;
    s->n_pipes = 0;
}

static void free_layout(st_mon_state *s)
{
    for (size_t i = 0; i < s->n_lay; i++) {
        free(s->lay_id[i]);
        for (size_t j = 0; j < s->lay_n[i]; j++) free(s->lay_outs[i][j]);
        free(s->lay_outs[i]);
    }
    free(s->lay_id);
    free(s->lay_outs);
    free(s->lay_n);
    s->lay_id = nullptr;
    s->lay_outs = nullptr;
    s->lay_n = nullptr;
    s->n_lay = 0;
}

static void free_sample(sample_owned *x)
{
    for (size_t k = 0; k < x->s.n_pipes; k++) {
        free((void *)x->pipes[k].out_bps);
        free((void *)x->pipes[k].out_ok);
    }
    free(x->pipes);
    *x = (sample_owned){0};
}

static void free_prev_pipes(st_mon_state *s)
{
    for (size_t i = 0; i < s->n_prev_pipes; i++) free(s->prev_pipes[i].out);
    free(s->prev_pipes);
    s->prev_pipes = nullptr;
    s->n_prev_pipes = 0;
}

void st_mon_state_free(st_mon_state *s)
{
    if (!s) return;
    free_host(s);
    free_pipes(s);
    free_layout(s);
    st_mon_alerts_free(&s->alerts);
    sj_free(s->events);
    for (size_t i = 0; s->hist && i < ST_MON_HISTORY; i++) free_sample(&s->hist[i]);
    free(s->hist);
    st_mon_netdev_free(s->prev.net, s->prev.n_net);
    free_prev_pipes(s);
    free(s);
}

/* ---- Lecture de fichiers ----------------------------------------------------------------- */
/* `read_to_string(p).ok()` : texte UTF-8 (nullptr sinon). */
static char *rd(const char *p, size_t *n)
{
    size_t l = 0;
    char *t = st_read_small(p, (size_t)16 << 20, &l);
    if (t && !ge_utf8_valid(t, l)) {
        free(t);
        return nullptr;
    }
    if (n) *n = l;
    return t;
}

static char *rd_trim(const char *p)
{
    size_t n;
    char *t = rd(p, &n);
    if (!t) return nullptr;
    ge_sv s = ge_sv_trim(ge_sv_of(t, n));
    char *r = st_strndup(s.p, s.n);
    free(t);
    return r;
}

/* `str::parse::<f32>` : grammaire de Rust (vérifiée par ge_parse_f64), arrondi direct en f32. */
static bool parse_f32(ge_sv s, float *out)
{
    double d;
    if (!ge_parse_f64(s, &d)) return false;
    char b[128];
    if (s.n >= sizeof b) {
        *out = (float)d; /* nombres très longs : arrondi en deux temps (sans écart connu) */
        return true;
    }
    memcpy(b, s.p, s.n);
    b[s.n] = 0;
    if (isnan(d) || isinf(d)) {
        *out = (float)d;
        return true;
    }
    *out = strtof(b, nullptr);
    return true;
}

static void model(st_mon_state *s)
{
    static const char *const P[] = {"/proc/device-tree/model", "/sys/firmware/devicetree/base/model",
                                    "/sys/class/dmi/id/product_name"};
    for (size_t i = 0; i < 3; i++) {
        size_t n;
        char *t = st_read_small(P[i], (size_t)16 << 20, &n);
        if (!t) continue;
        if (!ge_utf8_valid(t, n)) {
            free(t);
            continue;
        }
        size_t a = 0, b = n;
        while (a < b && (t[a] == 0 || t[a] == '\n' || t[a] == ' ')) a++;
        while (b > a && (t[b - 1] == 0 || t[b - 1] == '\n' || t[b - 1] == ' ')) b--;
        s->model = st_strndup(t + a, b - a);
        free(t);
        return;
    }
    s->model = st_strdup("");
}

static st_of32 temperature(void)
{
    DIR *d = opendir("/sys/class/thermal");
    bool has = false, best_pref = false;
    float best = 0;
    if (!d) return (st_of32){false, 0};
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "thermal_zone", 12) != 0) continue;
        char p[512];
        snprintf(p, sizeof p, "/sys/class/thermal/%s/temp", e->d_name);
        char *t = rd(p, nullptr);
        if (!t) continue;
        float v;
        bool ok = parse_f32(ge_sv_trim(ge_sv_cstr(t)), &v);
        free(t);
        if (!ok) continue;
        v = v / 1000.0f;
        snprintf(p, sizeof p, "/sys/class/thermal/%s/type", e->d_name);
        char *k = rd(p, nullptr);
        ge_sv ks = ge_sv_trim(ge_sv_cstr(k ? k : ""));
        bool pref = ge_sv_eq(ks, "cpu-thermal") || ge_sv_eq(ks, "x86_pkg_temp") || ge_sv_eq(ks, "soc_thermal");
        free(k);
        if (has && best_pref && !pref) continue;
        if (has && best_pref == pref && best >= v) continue;
        has = true;
        best_pref = pref;
        best = v;
    }
    closedir(d);
    return (st_of32){has, best};
}

static bool throttled(uint32_t *out)
{
    char **paths = nullptr;
    size_t np = 0;
    paths = malloc(sizeof *paths);
    if (!paths) return false;
    paths[np++] = st_strdup("/sys/devices/platform/soc/soc:firmware/get_throttled");
    DIR *d = opendir("/sys/devices/platform");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            char p[512];
            snprintf(p, sizeof p, "/sys/devices/platform/%s", e->d_name);
            DIR *d2 = opendir(p);
            if (!d2) continue;
            struct dirent *f;
            while ((f = readdir(d2))) {
                size_t l = strlen(f->d_name);
                if (l < 8 || strcmp(f->d_name + l - 8, "firmware") != 0) continue;
                char **n = realloc(paths, (np + 1) * sizeof *n);
                if (!n) break;
                paths = n;
                ge_ds q = {0};
                st_ds_printf(&q, "%s/%s/get_throttled", p, f->d_name);
                paths[np++] = st_ds_take(&q);
            }
            closedir(d2);
        }
        closedir(d);
    }
    bool found = false;
    for (size_t i = 0; i < np; i++) {
        if (!found && paths[i]) {
            char *t = rd(paths[i], nullptr);
            if (t) {
                ge_sv s = ge_sv_trim(ge_sv_cstr(t));
                if (s.n >= 2 && memcmp(s.p, "0x", 2) == 0) {
                    while (s.n >= 2 && memcmp(s.p, "0x", 2) == 0) s = ge_sv_of(s.p + 2, s.n - 2);
                }
                /* u32::from_str_radix(…, 16) : « + » permis, au moins un chiffre */
                size_t k = 0;
                if (s.n && s.p[0] == '+') k = 1;
                uint32_t v = 0;
                bool ok = s.n > k;
                for (; ok && k < s.n; k++) {
                    char c = s.p[k];
                    int h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                    if (h < 0 || ckd_mul(&v, v, 16u) || ckd_add(&v, v, (uint32_t)h)) ok = false;
                }
                if (ok) {
                    *out = v;
                    found = true;
                }
                free(t);
            }
        }
        free(paths[i]);
    }
    free(paths);
    return found;
}

/* `under_voltage_alarm()` : -1 None, 0 faux, 1 vrai. */
static int under_voltage_alarm(void)
{
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return -1;
    struct dirent *e;
    int r = -1;
    while ((e = readdir(d))) {
        char p[512];
        snprintf(p, sizeof p, "/sys/class/hwmon/%s/name", e->d_name);
        char *t = rd(p, nullptr);
        bool rpi = t && ge_sv_eq(ge_sv_trim(ge_sv_cstr(t)), "rpi_volt");
        free(t);
        if (!rpi) continue;
        snprintf(p, sizeof p, "/sys/class/hwmon/%s/in0_lcrit_alarm", e->d_name);
        char *a = rd(p, nullptr);
        r = a ? ge_sv_eq(ge_sv_trim(ge_sv_cstr(a)), "1") : -1;
        free(a);
        break;
    }
    closedir(d);
    return r;
}

static st_of32 rss_mb(void)
{
    char *t = rd("/proc/self/status", nullptr);
    if (!t) return (st_of32){false, 0};
    ge_lines l;
    ge_sv line;
    ge_lines_init(&l, t, strlen(t));
    st_of32 r = {false, 0};
    while (ge_lines_next(&l, &line)) {
        if (!ge_sv_starts_with(line, "VmRSS:")) continue;
        ge_ws_iter it = ge_ws(line);
        ge_sv tok;
        float kb;
        if (ge_ws_next(&it, &tok) && ge_ws_next(&it, &tok) && parse_f32(tok, &kb)) r = (st_of32){true, kb / 1024.0f};
        break;
    }
    free(t);
    return r;
}

/* `sample_host(base, prev, dt_s)`. */
static void sample_host(st_mon_state *s, const char *base, double dt_s, counters *c)
{
    free_host(s);
    st_mon_host *h = &s->host;
    *h = (st_mon_host){0};
    s->hostname = rd_trim("/proc/sys/kernel/hostname");
    if (!s->hostname) s->hostname = st_strdup("");
    model(s);
    s->kernel = rd_trim("/proc/sys/kernel/osrelease");
    if (!s->kernel) s->kernel = st_strdup("");
    s->disk_path = st_strdup(base);
    h->hostname = s->hostname ? s->hostname : "";
    h->model = s->model ? s->model : "";
    h->kernel = s->kernel ? s->kernel : "";
    h->disk_path = s->disk_path ? s->disk_path : "";
    *c = (counters){0};
    size_t n;
    char *t = rd("/proc/stat", &n);
    uint64_t busy, total;
    size_t cpus;
    if (t && st_mon_parse_stat(t, n, &busy, &total, &cpus)) {
        h->cpus = cpus;
        c->cpu_busy = busy;
        c->cpu_total = total;
        if (s->has_prev) {
            uint64_t dt = total > s->prev.cpu_total ? total - s->prev.cpu_total : 0;
            if (dt > 0) {
                uint64_t db = busy > s->prev.cpu_busy ? busy - s->prev.cpu_busy : 0;
                h->cpu_pct = (st_of32){true, (float)db / (float)dt * 100.0f};
            }
        }
    }
    free(t);
    t = rd("/proc/loadavg", nullptr);
    if (t) {
        float v[3];
        size_t k = 0;
        ge_ws_iter it = ge_ws(ge_sv_cstr(t));
        ge_sv tok;
        for (size_t taken = 0; taken < 3 && ge_ws_next(&it, &tok); taken++)
            if (parse_f32(tok, &v[k])) k++;
        if (k == 3) memcpy(h->load, v, sizeof v);
        free(t);
    }
    t = rd("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", nullptr);
    float f;
    if (t && parse_f32(ge_sv_trim(ge_sv_cstr(t)), &f)) h->cpu_freq_mhz = (st_of32){true, f / 1000.0f};
    free(t);
    h->temp_c = temperature();
    t = rd("/proc/meminfo", &n);
    if (t) {
        st_of32 m[3];
        st_mon_parse_meminfo(t, n, m);
        h->mem_total_mb = m[0];
        h->mem_used_pct = m[1];
        h->swap_used_pct = m[2];
        free(t);
    }
    struct statvfs sv;
    if (statvfs(base, &sv) == 0) {
        double bs = (double)sv.f_frsize, tot = (double)sv.f_blocks * bs, avail = (double)sv.f_bavail * bs,
               fr = (double)sv.f_bfree * bs;
        if (tot > 0.0) {
            double used = tot - fr;
            h->disk_total_gb = (st_of32){true, (float)(tot / 1e9)};
            h->disk_used_pct = (st_of32){true, (float)(used / (used + avail) * 100.0)};
        }
    }
    t = rd("/proc/uptime", nullptr);
    if (t) {
        ge_ws_iter it = ge_ws(ge_sv_cstr(t));
        ge_sv tok;
        double u;
        if (ge_ws_next(&it, &tok) && ge_parse_f64(tok, &u)) {
            h->has_uptime_s = true;
            h->uptime_s = isnan(u) || u <= 0 ? 0 : u >= 18446744073709551615.0 ? UINT64_MAX : (uint64_t)u;
        }
        free(t);
    }
    t = rd("/proc/net/dev", &n);
    if (t) {
        if (!st_mon_parse_net_dev(t, n, &c->net, &c->n_net)) c->n_net = 0;
        free(t);
    }
    s->net = calloc(c->n_net + 1, sizeof *s->net);
    for (size_t i = 0; s->net && i < c->n_net; i++) {
        float rx = 0, tx = 0;
        if (s->has_prev && dt_s > 0.0)
            for (size_t j = 0; j < s->prev.n_net; j++)
                if (strcmp(s->prev.net[j].name, c->net[i].name) == 0) {
                    uint64_t a = c->net[i].rx > s->prev.net[j].rx ? c->net[i].rx - s->prev.net[j].rx : 0;
                    uint64_t b = c->net[i].tx > s->prev.net[j].tx ? c->net[i].tx - s->prev.net[j].tx : 0;
                    rx = (float)((double)a / dt_s);
                    tx = (float)((double)b / dt_s);
                    break;
                }
        s->net[i] = (st_mon_netif){c->net[i].name, rx, tx, c->net[i].rx, c->net[i].tx};
    }
    h->net = s->net;
    h->n_net = s->net ? c->n_net : 0;
    uint32_t w = 0;
    h->has_throttled = throttled(&w);
    h->throttled = w;
    size_t np = h->has_throttled ? st_mon_decode_throttled(w, s->power) : 0;
    int alarm = under_voltage_alarm();
    bool uv = false;
    for (size_t i = 0; i < np; i++) uv = uv || strcmp(s->power[i], "under_voltage") == 0;
    if (alarm == 1 && !uv) s->power[np++] = "under_voltage";
    h->power = s->power;
    h->n_power = np;
    h->power_measured = h->has_throttled || alarm >= 0;
    struct timex tx = {0};
    int r = adjtimex(&tx);
    if (r >= 0) {
        h->has_clock_synced = true;
        h->clock_synced = r != TIME_ERROR && (tx.status & STA_UNSYNC) == 0;
    }
    h->station_rss_mb = rss_mb();
    s->has_host = true;
}

/* ---- Chaînes ----------------------------------------------------------------------------- */
static const char *kind_of(const char *label)
{
    if (strncmp(label, "ntrip", 5) == 0) return "ntrip";
    if (strncmp(label, "serveur tcp", 11) == 0) return "tcp_server";
    if (strncmp(label, "caster local", 12) == 0) return "ntrip_caster";
    if (strncmp(label, "série", 6) == 0) return "serial";
    if (strncmp(label, "rinex", 5) == 0) return "rinex";
    return "file";
}

static float rate(uint64_t now, bool has, uint64_t before, double dt_s)
{
    if (!has || !(dt_s > 0.0)) return 0.0f;
    return (float)((double)(now > before ? now - before : 0) / dt_s);
}

static bool sample_pipes(st_mon_state *s, const st_pipeline_status *ps, size_t np, double dt_s, int64_t now,
                         int64_t mono_ms, pipe_counters **out_c)
{
    free_pipes(s);
    s->pipes = calloc(np + 1, sizeof *s->pipes);
    s->outs = calloc(np + 1, sizeof *s->outs);
    pipe_counters *pc = calloc(np + 1, sizeof *pc);
    if (!s->pipes || !s->outs || !pc) {
        free(pc);
        return false;
    }
    s->n_pipes = np;
    for (size_t k = 0; k < np; k++) {
        const st_pipeline_status *p = &ps[k];
        const pipe_counters *prev = k < s->n_prev_pipes ? &s->prev_pipes[k] : nullptr;
        const st_input_status *inp =
            p->has_active_input && p->active_input < p->n_inputs ? &p->inputs[p->active_input] : nullptr;
        uint64_t ib = 0, ifr = 0, crc = 0;
        bool has_last = false, has_last_mono = false;
        int64_t last = 0, last_mono = 0;
        bool all_disabled = p->n_inputs > 0;
        for (size_t i = 0; i < p->n_inputs; i++) {
            ib += p->inputs[i].bytes;
            ifr += p->inputs[i].frames;
            crc += p->inputs[i].crc_errors;
            if (p->inputs[i].has_last_frame_ms && (!has_last || p->inputs[i].last_frame_ms > last)) {
                has_last = true;
                last = p->inputs[i].last_frame_ms;
                has_last_mono = p->inputs[i].has_last_frame_mono;
                last_mono = p->inputs[i].last_frame_mono_ms;
            }
            if (strcmp(p->inputs[i].state, "disabled") != 0) all_disabled = false;
        }
        size_t sats = 0;
        for (size_t i = 0; i < p->obs.n_satellites; i++) sats += p->obs.satellites[i].n;
        st_mon_pipe *pn = &s->pipes[k];
        pn->id = st_strdup(p->id);
        pn->suspended = all_disabled;
        pn->unplugged = st_unplugged(p);
        pn->has_active_input = p->has_active_input;
        pn->active_input = p->active_input;
        pn->input_label = inp ? st_strdup(inp->label) : nullptr;
        pn->input_state = inp ? inp->state : nullptr;
        pn->in_bps = rate(ib, prev != nullptr, prev ? prev->in_bytes : 0, dt_s);
        pn->in_fps = rate(ifr, prev != nullptr, prev ? prev->in_frames : 0, dt_s);
        /* Âge de la dernière trame sur l'horloge monotone (C seulement) : un saut de l'heure murale
         * (heure remise à l'heure après une coupure de courant) ne fait pas croire à un silence. */
        int64_t age_ms = st_horloge_duree_ms(last, now, has_last_mono && mono_ms > 0, last_mono, mono_ms);
        pn->last_frame_age_s = (st_of32){has_last, has_last ? (float)age_ms / 1000.0f : 0};
        pn->crc_errors_step = prev ? (crc > prev->crc ? crc - prev->crc : 0) : 0;
        pn->satellites = sats;
        pn->has_latency_ms = p->obs.has_latency_ms;
        pn->latency_ms = p->obs.latency_ms;
        pn->has_receiver_offset_m = p->obs.has_receiver_offset_m;
        pn->receiver_offset_m = p->obs.receiver_offset_m;
        pn->has_rx_health = inp && inp->has_rx_health_ms && now - inp->rx_health_ms < ST_MON_RX_HEALTH_FRESH_MS &&
                            inp->has_rx_health;
        if (pn->has_rx_health) pn->rx_health = inp->rx_health;
        pn->antenna_seen_ok = inp && inp->antenna_seen_ok;
        s->outs[k] = calloc(p->n_outputs + 1, sizeof **s->outs);
        pc[k] = (pipe_counters){ib, ifr, crc, calloc(p->n_outputs + 1, sizeof *pc[k].out), p->n_outputs};
        if (!s->outs[k] || !pc[k].out || !pn->id) {
            for (size_t j = 0; j <= k; j++) free(pc[j].out);
            free(pc);
            return false;
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_output_status *o = &p->outputs[j];
            const uint64_t *before = prev && j < prev->n_out ? prev->out[j] : nullptr;
            st_mon_out *on = &s->outs[k][j];
            on->kind = kind_of(o->label);
            on->bytes = o->bytes_sent;
            on->label = st_strdup(o->label);
            on->name = o->name ? st_strdup(o->name) : nullptr;
            on->state = o->state;
            on->bps = rate(o->bytes_sent, before != nullptr, before ? before[0] : 0, dt_s);
            on->reconnects_step = before ? (o->sessions > before[1] ? o->sessions - before[1] : 0) : 0;
            on->connected_for_s = (st_of32){o->has_connected_since_ms,
                                            o->has_connected_since_ms ? (float)(now - o->connected_since_ms) / 1000.0f : 0};
            on->last_error = o->last_error ? st_strdup(o->last_error) : nullptr;
            pc[k].out[j][0] = o->bytes_sent;
            pc[k].out[j][1] = o->sessions;
        }
        pn->outputs = s->outs[k];
        pn->n_outputs = p->n_outputs;
    }
    *out_c = pc;
    return true;
}

static bool ok_state(const char *s)
{
    return strcmp(s, "connected") == 0 || strcmp(s, "listening") == 0 || strcmp(s, "writing") == 0;
}

/* Journal des événements : 200 au plus, le plus ancien sort. */
static bool push_event(st_mon_state *s, sj *e)
{
    if (!e) return false;
    if (sj_len(s->events) >= 200) {
        /* file : retire le plus ancien */
        sj *old = s->events->a.v[0];
        memmove(s->events->a.v, s->events->a.v + 1, (s->events->a.n - 1) * sizeof *s->events->a.v);
        s->events->a.n--;
        sj_free(old);
    }
    return sj_push(s->events, e);
}

bool st_mon_clock_event(st_mon_state *s, int64_t now, const char *event, const char *message)
{
    ge_ds at = {0};
    st_mon_rfc3339_secs_z(&at, now);
    sj *o = sj_obj();
    bool ok = !at.oom && o && sj_set(o, "at_utc", sj_str(at.s ? at.s : "")) && sj_set(o, "event", sj_str(event)) &&
              sj_set(o, "key", sj_str("horloge")) && sj_set(o, "level", sj_str("warning")) &&
              sj_set(o, "message", sj_str(message));
    ge_ds_free(&at);
    if (!ok) {
        sj_free(o);
        return false;
    }
    st_log("warn", "station_core::monitor", "[surveillance] warning : %s", message);
    ge_ds w = {0};
    st_ds_printf(&w, "[surveillance] warning : %s", message);
    st_hub_report("warning", "station_core::monitor", w.s ? w.s : "");
    ge_ds_free(&w);
    return push_event(s, o);
}

/* Heure murale comparée à l'horloge monotone d'un relevé à l'autre : un saut de plus de
 * ST_HORLOGE_SEUIL_MS (heure remise à l'heure par chrony après un démarrage sans pile d'horloge)
 * est consigné « heure corrigée de N s ». */
static void clock_watch(st_mon_state *s, int64_t now, int64_t mono_ms)
{
    int64_t saut = st_horloge_saut(&s->horloge, now, mono_ms, ST_HORLOGE_SEUIL_MS);
    if (!saut) return;
    char *m = st_horloge_message_saut(saut);
    if (m) (void)st_mon_clock_event(s, now, "clock_step", m);
    free(m);
}

void st_mon_tick(st_mon_state *s, const st_pipeline_status *ps, size_t np, int64_t started_ms, const char *base,
                 int64_t now, uint64_t mono_ns, const st_mon_cond *extra, size_t nextra)
{
    (void)started_ms;
    if (!s->has_prev) s->start_ns = mono_ns;
    double dt = s->has_prev ? (double)(mono_ns - s->prev_at) / 1e9 : 0.0;
    counters c;
    sample_host(s, base, dt, &c);
    st_mon_netdev_free(s->prev.net, s->prev.n_net);
    s->prev = c;
    s->has_prev = true;
    s->prev_at = mono_ns;
    pipe_counters *pc = nullptr;
    bool first = s->n_prev_pipes == 0 && dt == 0.0;
    clock_watch(s, now, (int64_t)(mono_ns / 1000000u));
    if (!sample_pipes(s, ps, np, dt, now, (int64_t)(mono_ns / 1000000u), &pc)) return;
    free_prev_pipes(s);
    s->prev_pipes = pc;
    s->n_prev_pipes = np;
    for (size_t i = 0; i < s->n_pipes; i++)
        if (s->pipes[i].unplugged) st_notify_inconnue(s->pipes[i].id);
    st_mon_cond *cv;
    size_t nc;
    bool early = first || st_monitor_starting(s->start_ns, mono_ns);
    if (!st_mon_conditions(&s->host, early ? nullptr : s->pipes, early ? 0 : s->n_pipes, &s->alerts, extra, nextra, &cv,
                           &nc))
        return;
    if (early) {
        size_t w = 0;
        for (size_t i = 0; i < nc; i++) {
            if (strncmp(cv[i].key, "input:", 6) == 0 || strncmp(cv[i].key, "output:", 7) == 0) {
                free(cv[i].key);
                free(cv[i].message);
            } else {
                cv[w++] = cv[i];
            }
        }
        nc = w;
    }
    sj *ev = sj_arr();
    if (!ev || !st_mon_update_alerts(&s->alerts, cv, nc, now, ev)) {
        sj_free(ev);
        return;
    }
    for (size_t i = 0; i < sj_len(ev); i++) {
        const sj *e = sj_at(ev, i);
        const char *k = "", *l = "", *m = "";
        size_t kn, ln, mn;
        (void)sj_as_str(sj_get(e, "event"), &k, &kn);
        (void)sj_as_str(sj_get(e, "level"), &l, &ln);
        (void)sj_as_str(sj_get(e, "message"), &m, &mn);
        /* `tracing::info!` / `warn!` : journal de la page (system.rs), sortie d'erreur et rapport au hub */
        if (strcmp(k, "resolved") == 0) {
            st_log("info", "station_core::monitor", "[surveillance] résolu : %s", m);
        } else {
            st_log("warn", "station_core::monitor", "[surveillance] %s : %s", l, m);
            ge_ds w = {0};
            st_ds_printf(&w, "[surveillance] %s : %s", l, m);
            st_hub_report("warning", "station_core::monitor", w.s ? w.s : "");
            ge_ds_free(&w);
        }
        st_notify_alert_event(e);
        push_event(s, sj_clone(e));
    }
    sj_free(ev);
    if (!first) {
        float rx = 0, tx = 0;
        for (size_t i = 0; i < s->host.n_net; i++) {
            rx = rx + s->host.net[i].rx_bps;
            tx = tx + s->host.net[i].tx_bps;
        }
        size_t slot = (s->hist_head + s->hist_n) % ST_MON_HISTORY;
        if (s->hist_n == ST_MON_HISTORY) {
            slot = s->hist_head;
            s->hist_head = (s->hist_head + 1) % ST_MON_HISTORY;
            s->hist_n--;
        }
        sample_owned *x = &s->hist[slot];
        free_sample(x);
        x->pipes = calloc(s->n_pipes + 1, sizeof *x->pipes);
        if (x->pipes) {
            x->s = (st_mon_sample){now, s->host.cpu_pct, s->host.temp_c, s->host.mem_used_pct, s->host.disk_used_pct,
                                   s->host.load[0], rx, tx, x->pipes, s->n_pipes};
            for (size_t k = 0; k < s->n_pipes; k++) {
                const st_mon_pipe *p = &s->pipes[k];
                float *b = calloc(p->n_outputs + 1, sizeof *b);
                bool *ok = calloc(p->n_outputs + 1, sizeof *ok);
                for (size_t j = 0; b && ok && j < p->n_outputs; j++) {
                    b[j] = p->outputs[j].bps;
                    ok[j] = ok_state(p->outputs[j].state);
                }
                int64_t l = p->latency_ms < -1000000 ? -1000000 : p->latency_ms > 1000000 ? 1000000 : p->latency_ms;
                x->pipes[k] = (st_mon_pipe_sample){p->in_bps, p->satellites > UINT16_MAX ? UINT16_MAX : (uint16_t)p->satellites,
                                                   p->has_latency_ms, (int32_t)l, b, b && ok ? p->n_outputs : 0, ok,
                                                   b && ok ? p->n_outputs : 0};
            }
            s->hist_n++;
        }
    }
    free_layout(s);
    s->lay_id = calloc(s->n_pipes + 1, sizeof *s->lay_id);
    s->lay_outs = calloc(s->n_pipes + 1, sizeof *s->lay_outs);
    s->lay_n = calloc(s->n_pipes + 1, sizeof *s->lay_n);
    if (s->lay_id && s->lay_outs && s->lay_n) {
        s->n_lay = s->n_pipes;
        for (size_t k = 0; k < s->n_pipes; k++) {
            const st_mon_pipe *p = &s->pipes[k];
            s->lay_id[k] = st_strdup(p->id);
            s->lay_outs[k] = calloc(p->n_outputs + 1, sizeof **s->lay_outs);
            for (size_t j = 0; s->lay_outs[k] && j < p->n_outputs; j++) {
                s->lay_outs[k][j] = st_strdup(p->outputs[j].name ? p->outputs[j].name : p->outputs[j].label);
                s->lay_n[k] = j + 1;
            }
        }
    }
}

void st_mon_view(const st_mon_state *s, const st_mon_host **host, const st_mon_pipe **pipes, size_t *np,
                 const st_mon_alerts **alerts)
{
    *host = s->has_host ? &s->host : nullptr;
    *pipes = s->pipes;
    *np = s->n_pipes;
    *alerts = &s->alerts;
}

sj *st_mon_current(const st_mon_state *s)
{
    sj *o = sj_obj(), *pipes = sj_arr(), *ev = sj_arr();
    bool ok = o && pipes && ev;
    for (size_t i = 0; ok && i < s->n_pipes; i++) ok = sj_push(pipes, st_mon_pipe_json(&s->pipes[i]));
    size_t ne = sj_len(s->events);
    for (size_t i = ne > 50 ? ne - 50 : 0; ok && i < ne; i++) ok = sj_push(ev, sj_clone(sj_at(s->events, i)));
    if (ok) {
        ok = sj_set(o, "step_s", sj_u64(ST_MON_STEP_S)) &&
             sj_set(o, "host", s->has_host ? st_mon_host_json(&s->host) : sj_null()) && sj_set(o, "pipelines", pipes);
        pipes = nullptr;
        ok = ok && sj_set(o, "alerts", st_mon_alerts_json(&s->alerts)) && sj_set(o, "events", ev);
        ev = nullptr;
        ok = ok && sj_set(o, "history_points", sj_u64(s->hist_n));
    }
    sj_free(pipes);
    sj_free(ev);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_mon_history(const st_mon_state *s, int64_t now, uint64_t minutes, size_t max_points)
{
    int64_t since = now - (int64_t)minutes * 60000;
    const st_mon_sample **pts = malloc((s->hist_n + 1) * sizeof *pts);
    st_mon_layout *lay = calloc(s->n_lay + 1, sizeof *lay);
    if (!pts || !lay) {
        free(pts);
        free(lay);
        return nullptr;
    }
    size_t n = 0;
    for (size_t i = 0; i < s->hist_n; i++) {
        const st_mon_sample *x = &s->hist[(s->hist_head + i) % ST_MON_HISTORY].s;
        if (x->t >= since) pts[n++] = x;
    }
    for (size_t k = 0; k < s->n_lay; k++)
        lay[k] = (st_mon_layout){s->lay_id[k] ? s->lay_id[k] : "", (const char *const *)s->lay_outs[k], s->lay_n[k]};
    sj *v = st_mon_history_of(pts, n, lay, s->n_lay, max_points);
    free(pts);
    free(lay);
    return v;
}
