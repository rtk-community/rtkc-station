/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag.rs : tâche du diagnostic (relevé des chaînes toutes les 5 s,
 * bilan toutes les 30 s, essais réseau toutes les 60 s, journal du noyau relu au plus toutes les
 * 60 s), `report()`, journaux (`logs`), rapport texte, démarrages de la machine.
 *
 * Les lectures du système d'un bilan (commandes, essais TCP, /sys, /proc, inventaire des
 * disques) tournent dans un fil à part ; le reste du bilan (chaînes, agents, surveillance) est
 * fait sur la boucle libevent quand ce fil a fini. */
#define _GNU_SOURCE
#include "station/st_provenance.h"
#include "station/st_diag_run.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/sha.h>

#include "station/st_agents.h"
#include "station/st_capacity.h"
#include "station/st_monitor.h"
#include "station/st_redact.h"
#include "station/st_sd.h"
#include "station/st_storage.h"
#include "station/st_system.h"
#include "sd_diag_int.h"
#include "sd_util.h"
#include "../../station/src/st_util.h"

#define STEP_S 5
#define EVAL_EVERY_MS 30000
#define PROBE_EVERY_MS 60000
#define KERNEL_EVERY_MS 60000
#define JOURNAL_HINT                                                                                                    \
    "journal système non lisible par le compte du service : l'ajouter au groupe systemd-journal (relancer "            \
    "install.sh, ou « usermod -aG systemd-journal rtkc » puis redémarrer la station)"

static int64_t wsub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }

static int64_t wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- commandes (liste fixe) -------------------------------------------------------------- */
typedef struct {
    bool ok;
    char *out, *err;
    size_t nout, nerr;
} cmd_out;

static void cmd_free(cmd_out *o)
{
    free(o->out);
    free(o->err);
    *o = (cmd_out){0};
}

/* `command(prog, args)` : faux et *error (possédée) en cas d'échec. */
static bool command(const char *const *argv, cmd_out *o, char **error)
{
    *o = (cmd_out){0};
    *error = nullptr;
    sd_cmd r;
    int rc = sd_cmd_run(argv, 10000, (size_t)8 << 20, true, &r);
    const char *prog = argv[0];
    if (rc == 1) {
        *error = sd_fmt("%s absent de ce système", prog);
    } else if (rc == 2) {
        *error = sd_fmt("%s : pas de réponse en 10 s", prog);
    } else if (rc != 0) {
        *error = sd_fmt("%s : %s (os error %I)", prog, strerror(r.errno_out), (long long)r.errno_out);
    }
    if (rc != 0) {
        sd_cmd_free(&r);
        return false;
    }
    ge_ds a = {0}, b = {0};
    sd_lossy(&a, r.out.s ? r.out.s : "", r.out.len);
    sd_lossy(&b, r.err.s ? r.err.s : "", r.err.len);
    o->ok = !r.signaled && r.code == 0;
    o->nout = a.len;
    o->nerr = b.len;
    o->out = a.s ? st_ds_take(&a) : st_strdup("");
    o->err = b.s ? st_ds_take(&b) : st_strdup("");
    sd_cmd_free(&r);
    ge_ds_free(&a);
    ge_ds_free(&b);
    return true;
}

/* ---- journal du noyau (cache) ------------------------------------------------------------ */
static pthread_mutex_t KMU = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int64_t at_ms;
    st_kline *lines;
    size_t n;
    const char *source;
    char *error;
} KERNEL = {.source = ""};

/* `kernel_lines(max_age_ms)` : copies (lignes, source statique, erreur possédée). */
static bool kernel_lines(int64_t max_age, st_kline **lines, size_t *n, const char **source, char **error)
{
    pthread_mutex_lock(&KMU);
    int64_t now = wall_ms();
    bool ok = true;
    if (!(KERNEL.at_ms > 0 && wsub(now, KERNEL.at_ms) < max_age)) {
        char *err = nullptr;
        st_kline *l = nullptr;
        size_t nl = 0;
        const char *src = "";
        static const char *const JK[] = {"journalctl", "-k", "-b", "-o", "json", "--output-fields=MESSAGE,PRIORITY",
                                         "-n", "3000", "--no-pager", "-q", nullptr};
        cmd_out o;
        if (command(JK, &o, &err)) {
            ok = st_kparse_journal_json(o.out, o.nout, &l, &nl);
            if (nl)
                src = "journalctl -k";
            else if (st_dg_journal_denied(o.err, o.nerr) || !o.ok)
                err = st_strdup(JOURNAL_HINT);
            cmd_free(&o);
        }
        if (ok && !nl) {
            static const char *const DM[] = {"dmesg", "-x", "--time-format", "iso", nullptr};
            char *e2 = nullptr;
            if (command(DM, &o, &e2)) {
                ge_sv t = ge_sv_trim(ge_sv_of(o.out, o.nout));
                if (o.ok && t.n) {
                    st_kline *d = nullptr;
                    size_t nd = 0;
                    ok = st_kparse_dmesg(o.out, o.nout, &d, &nd);
                    if (ok) {
                        size_t skip = nd > 3000 ? nd - 3000 : 0;
                        for (size_t k = 0; k < skip; k++) free(d[k].text);
                        if (skip) memmove(d, d + skip, (nd - skip) * sizeof *d);
                        st_klines_free(l, nl);
                        l = d;
                        nl = nd - skip;
                        src = "dmesg";
                        free(err);
                        err = nullptr;
                    }
                } else {
                    const char *nlp = memchr(o.err, '\n', o.nerr);
                    size_t wl = nlp ? (size_t)(nlp - o.err) : o.nerr;
                    /* `lines().next()` : un « \r » final retiré */
                    if (wl && o.err[wl - 1] == '\r' && nlp) wl--;
                    char *why = wl ? sd_fmt(" (%S)", o.err, wl) : st_strdup("");
                    char *x = sd_fmt("%s ; dmesg refusé%s", err ? err : "journal du noyau vide", why ? why : "");
                    free(why);
                    free(err);
                    err = x;
                }
                cmd_free(&o);
            } else {
                char *x = sd_fmt("%s ; %s", err ? err : "", e2 ? e2 : "");
                free(err);
                err = x;
                free(e2);
            }
        }
        if (ok) {
            st_klines_free(KERNEL.lines, KERNEL.n);
            free(KERNEL.error);
            KERNEL.at_ms = now;
            KERNEL.lines = l;
            KERNEL.n = nl;
            KERNEL.source = src;
            KERNEL.error = err;
        } else {
            st_klines_free(l, nl);
            free(err);
        }
    }
    if (ok) {
        ok = st_klines_clone(KERNEL.lines, KERNEL.n, lines);
        *n = ok ? KERNEL.n : 0;
        *source = KERNEL.source;
        *error = KERNEL.error ? st_strdup(KERNEL.error) : nullptr;
    }
    pthread_mutex_unlock(&KMU);
    return ok;
}

/* ---- journal du service (cache, boucle principale) --------------------------------------- */
static struct {
    int64_t at_ms;
    size_t n;
    st_kline *lines;
    size_t nl;
    char *error;
} SERVICE;

static bool service_lines(size_t n, st_kline **lines, size_t *nl, char **error)
{
    int64_t now = wall_ms();
    if (SERVICE.at_ms > 0 && wsub(now, SERVICE.at_ms) < 4000 && SERVICE.n >= n) {
        size_t skip = SERVICE.nl > n ? SERVICE.nl - n : 0;
        /* Journal vide : SERVICE.lines est nul, on ne le décale pas. */
        if (!st_klines_clone(skip ? SERVICE.lines + skip : SERVICE.lines, SERVICE.nl - skip, lines)) return false;
        *nl = SERVICE.nl - skip;
        *error = SERVICE.error ? st_strdup(SERVICE.error) : nullptr;
        return true;
    }
    char ns[24];
    snprintf(ns, sizeof ns, "%zu", n);
    const char *const argv[] = {"journalctl", "-u", ST_DG_UNIT, "-o", "json", "--output-fields=MESSAGE,PRIORITY",
                                "-n", ns, "--no-pager", "-q", nullptr};
    cmd_out o;
    char *err = nullptr;
    st_kline *l = nullptr;
    size_t c = 0;
    if (command(argv, &o, &err)) {
        bool ok = st_kparse_journal_json(o.out, o.nout, &l, &c);
        if (ok && !c && (st_dg_journal_denied(o.err, o.nerr) || !o.ok)) err = st_strdup(JOURNAL_HINT);
        cmd_free(&o);
        if (!ok) return false;
    }
    st_klines_free(SERVICE.lines, SERVICE.nl);
    free(SERVICE.error);
    SERVICE.at_ms = now;
    SERVICE.n = n;
    SERVICE.lines = l;
    SERVICE.nl = c;
    SERVICE.error = err;
    if (!st_klines_clone(l, c, lines)) return false;
    *nl = c;
    *error = err ? st_strdup(err) : nullptr;
    return true;
}

/* ---- data_paths, targets ----------------------------------------------------------------- */
bool st_dg_data_paths(const st_config *cfg, const char *base, st_dg_datapath **out, size_t *n)
{
    const char *sd = getenv("STATION_BASE_DIR");
    const char *state = sd ? sd : base;
    size_t cap = 2;
    for (size_t i = 0; i < cfg->n_pipelines; i++) cap += cfg->pipelines[i].n_outputs;
    st_dg_datapath *v = calloc(cap, sizeof *v);
    if (!v) return false;
    size_t k = 0;
    v[k++] = (st_dg_datapath){"configuration", st_strdup(base), false, st_strdup(base)};
    v[k++] = (st_dg_datapath){"state", st_strdup(state), false, st_strdup(state)};
    bool ok = v[0].path && v[0].abs && v[1].path && v[1].abs;
    for (size_t i = 0; ok && i < cfg->n_pipelines; i++)
        for (size_t j = 0; ok && j < cfg->pipelines[i].n_outputs; j++) {
            const st_output *o = &cfg->pipelines[i].outputs[j];
            const char *label = o->kind == ST_OUT_FILE ? "recordings" : o->kind == ST_OUT_RINEX ? "archives" : nullptr;
            if (!label || !o->dir) continue;
            ge_ds a = {0};
            sd_join(&a, base, o->dir);
            v[k] = (st_dg_datapath){label, st_strdup(o->dir), o->dir[0] != '/', a.s ? st_ds_take(&a) : nullptr};
            ok = v[k].path && v[k].abs;
            k++;
        }
    if (!ok) {
        st_dg_datapaths_free(v, k);
        return false;
    }
    *out = v;
    *n = k;
    return true;
}

void st_dg_targets_free(st_dg_target *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].name);
        free(v[k].host);
    }
    free(v);
}

bool st_dg_targets(const st_config *cfg, st_dg_target **out, size_t *n)
{
    st_dg_target *v = nullptr;
    size_t k = 0;
    bool ok = true;
#define ADD(nm, h, p)                                                                                                  \
    do {                                                                                                               \
        bool dup = false;                                                                                              \
        for (size_t q = 0; q < k; q++) dup |= !strcmp(v[q].host, (h)) && v[q].port == (p);                             \
        if (dup) break;                                                                                                \
        st_dg_target *nv = realloc(v, (k + 1) * sizeof *nv);                                                           \
        if (!nv) {                                                                                                     \
            ok = false;                                                                                                \
            break;                                                                                                     \
        }                                                                                                              \
        v = nv;                                                                                                        \
        v[k] = (st_dg_target){st_strdup(nm), st_strdup(h), (p)};                                                       \
        ok = v[k].name && v[k].host;                                                                                   \
        k++;                                                                                                           \
    } while (0)
    for (size_t i = 0; ok && i < cfg->n_pipelines; i++)
        for (size_t j = 0; ok && j < cfg->pipelines[i].n_outputs; j++) {
            const st_output *o = &cfg->pipelines[i].outputs[j];
            if (o->kind != ST_OUT_NTRIP || !o->enabled || !o->host) continue;
            ADD(o->name ? o->name : o->host, o->host, o->port);
        }
    for (size_t i = 0; ok && i < cfg->n_hub; i++) {
        char *h = nullptr;
        uint16_t p;
        if (!cfg->hub[i].url || !st_dg_host_port(cfg->hub[i].url, &h, &p)) continue;
        ADD("hub", h, p);
        free(h);
    }
#undef ADD
    if (!ok) {
        st_dg_targets_free(v, k);
        return false;
    }
    if (k > 16) {
        for (size_t q = 16; q < k; q++) {
            free(v[q].name);
            free(v[q].host);
        }
        k = 16;
    }
    *out = v;
    *n = k;
    return true;
}

/* ---- démarrages -------------------------------------------------------------------------- */
static char *boot_id(void)
{
    size_t n = 0;
    char *b = sd_read_utf8("/proc/sys/kernel/random/boot_id", 1 << 20, &n);
    ge_sv t = ge_sv_trim(ge_sv_of(b ? b : "", b ? n : 0));
    unsigned char h[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)t.p, t.n, h);
    free(b);
    char *s = malloc(17);
    if (!s) return nullptr;
    for (int i = 0; i < 8; i++) snprintf(s + 2 * i, 3, "%02x", h[i]);
    return s;
}

static void save_boots(const char *path, const st_dg_boot *v, size_t n)
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < n; k++)
        if (!sj_push(a, st_dg_boot_json(&v[k]))) {
            sj_free(a);
            a = nullptr;
        }
    if (!a) return;
    /* `to_vec_pretty` : champs dans l'ordre de la structure */
    ge_ds d = {0};
    if (!n) {
        ge_ds_cat(&d, "[]");
    } else {
        ge_ds_cat(&d, "[\n");
        for (size_t k = 0; k < n; k++) {
            ge_ds_cat(&d, "  {\n    \"id\": ");
            sj *x = sj_str(v[k].id);
            if (x) sj_write(&d, x);
            sj_free(x);
            sd_dsfmt(&d, ",\n    \"started_ms\": %I,\n    \"last_seen_ms\": %I,\n    \"end\": ",
                     (long long)v[k].started_ms, (long long)v[k].last_seen_ms);
            x = v[k].end ? sj_str(v[k].end) : sj_null();
            if (x) sj_write(&d, x);
            sj_free(x);
            ge_ds_cat(&d, k + 1 < n ? "\n  },\n" : "\n  }\n");
        }
        ge_ds_ch(&d, ']');
    }
    sj_free(a);
    if (d.oom) {
        ge_ds_free(&d);
        return;
    }
    /* `with_extension("tmp")` */
    ge_ds tmp = {0};
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    if (dot && dot != base)
        ge_ds_catn(&tmp, path, (size_t)(dot - path));
    else
        ge_ds_cat(&tmp, path);
    ge_ds_cat(&tmp, ".tmp");
    int fd = tmp.s ? open(tmp.s, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666) : -1;
    bool ok = fd >= 0;
    size_t off = 0;
    while (ok && off < d.len) {
        ssize_t w = write(fd, d.s + off, d.len - off);
        if (w < 0 && errno == EINTR) continue;
        ok = w > 0;
        if (ok) off += (size_t)w;
    }
    if (fd >= 0) close(fd);
    if (ok) (void)rename(tmp.s, path);
    ge_ds_free(&tmp);
    ge_ds_free(&d);
}

static bool uptime_s(uint64_t *u)
{
    size_t n;
    char *s = sd_read_utf8("/proc/uptime", 1 << 20, &n);
    if (!s) return false;
    ge_ws_iter w = ge_ws(ge_sv_of(s, n));
    ge_sv t;
    double v;
    bool ok = ge_ws_next(&w, &t) && ge_parse_f64(t, &v);
    free(s);
    if (ok) *u = v != v ? 0 : v <= 0 ? 0 : v >= 18446744073709551615.0 ? UINT64_MAX : (uint64_t)v;
    return ok;
}

static int under_voltage_alarm(void)
{
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return -1;
    struct dirent *e;
    int r = -1;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *p = sd_fmt("/sys/class/hwmon/%s/name", e->d_name);
        char *t = p ? sd_rd_trim(p) : nullptr;
        free(p);
        bool rpi = t && !strcmp(t, "rpi_volt");
        free(t);
        if (!rpi) continue;
        p = sd_fmt("/sys/class/hwmon/%s/in0_lcrit_alarm", e->d_name);
        char *a = p ? sd_rd_trim(p) : nullptr;
        free(p);
        r = a ? !strcmp(a, "1") : -1;
        free(a);
        break;
    }
    closedir(d);
    return r;
}

/* ---- état -------------------------------------------------------------------------------- */
typedef struct {
    char *id;
    st_dg_track *t;
} track_ent;

static struct {
    int64_t at_ms;
    sj *receivers, *network, *host, *access;
    track_ent *tracks;
    size_t ntracks;
    st_dg_track *machine;
    st_dg_probe *probes;
    size_t nprobes;
    bool has_internet, internet;
    int64_t probes_at;
    st_dg_event jumps[50];
    size_t njumps;
    st_dg_boot *boots;
    size_t nboots;
} S;

static st_dg_track *track_of(const char *id)
{
    size_t lo = 0, hi = S.ntracks;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        int c = strcmp(S.tracks[m].id, id);
        if (!c) return S.tracks[m].t;
        if (c < 0)
            lo = m + 1;
        else
            hi = m;
    }
    st_dg_track *t = st_dg_track_new();
    char *c = st_strdup(id);
    track_ent *nv = t && c ? realloc(S.tracks, (S.ntracks + 1) * sizeof *nv) : nullptr;
    if (!nv) {
        st_dg_track_free(t);
        free(c);
        return nullptr;
    }
    S.tracks = nv;
    memmove(nv + lo + 1, nv + lo, (S.ntracks - lo) * sizeof *nv);
    nv[lo] = (track_ent){c, t};
    S.ntracks++;
    return t;
}

sj *st_diag_report(void)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    bool ok = sj_set(o, "at_utc", sd_opt_rfc(S.at_ms > 0, S.at_ms)) &&
              sj_set(o, "receivers", S.receivers ? sj_clone(S.receivers) : sj_arr()) &&
              sj_set(o, "network", S.network ? sj_clone(S.network) : sj_null()) &&
              sj_set(o, "host", S.host ? sj_clone(S.host) : sj_null()) &&
              sj_set(o, "access", S.access ? sj_clone(S.access) : sj_null()) && sj_set(o, "step_s", sj_i64(30));
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* ---- Vigie (pages Diagnostics) : bilan demandé depuis la page ------------------------------- */
/* Propre au C (le Rust n'a pas cette route) : `POST /api/diagnostics/run` demande un bilan complet au
 * prochain pas de la tâche (5 s au plus), essais de connexion compris. Même fil que la tâche (boucle
 * d'événements de l'API). */
static struct {
    bool running, asked;
} DG_DEMANDE;

bool st_diag_request(void)
{
    if (!DG_DEMANDE.running) return false;
    DG_DEMANDE.asked = true;
    return true;
}

/* ---- tâche ------------------------------------------------------------------------------- */
typedef struct {
    /* entrées */
    bool init, probe;
    st_dg_target *targets;
    size_t ntargets;
    st_dg_datapath *paths;
    size_t npaths;
    char *boots_path;
    /* sorties */
    st_dg_boot *boots;
    size_t nboots;
    bool boots_set;
    st_kline *kl;
    size_t nkl;
    const char *ksource;
    char *kerror;
    st_dg_probe *probes;
    size_t nprobes;
    bool has_internet, internet;
    st_dg_usb *usb;
    size_t nusb;
    st_dg_mount *mounts;
    size_t nmounts;
    sj *inv;
    st_dg_iface *ifaces;
    size_t nifaces;
    char *r4i, *r4g, *r6;
    char **dns;
    size_t ndns;
    bool has_synced, synced;
    int64_t maxerror;
    const char *daemon;
    bool has_up;
    uint64_t up;
    int alarm;
    bool usb_dir;
    bool ok;
} job;

struct st_dg_task {
    struct event_base *base;
    struct event *timer, *done_ev;
    const st_config *cfg;
    char *dir, *state_dir, *boots_path;
    st_shared *shared;
    const st_mon_state *mon;
    st_sd *sd;
    int64_t started_ms;
    int pipefd[2];
    int arret; /* eventfd lisible dès l'arrêt : le fil n'attend plus le réseau */
    pthread_t th;
    bool busy, joined, inited;
    job *j;
    int64_t last_wall, last_mono, last_eval_mono, last_save, eval_now;
};

static void job_free(job *j)
{
    if (!j) return;
    st_dg_targets_free(j->targets, j->ntargets);
    st_dg_datapaths_free(j->paths, j->npaths);
    free(j->boots_path);
    st_dg_boots_free(j->boots, j->nboots);
    st_klines_free(j->kl, j->nkl);
    free(j->kerror);
    st_dg_probes_free(j->probes, j->nprobes);
    st_dg_usbs_free(j->usb, j->nusb);
    st_dg_mounts_free(j->mounts, j->nmounts);
    sj_free(j->inv);
    st_dg_ifaces_free(j->ifaces, j->nifaces);
    free(j->r4i);
    free(j->r4g);
    free(j->r6);
    sd_sv_free(j->dns, j->ndns);
    free(j);
}

/* Lecture d'un fichier entier (vide si illisible : `unwrap_or_default`). */
static char *slurp(const char *p, size_t *n)
{
    char *s = sd_read_utf8(p, (size_t)64 << 20, n);
    if (!s) {
        *n = 0;
        return st_strdup("");
    }
    return s;
}

static bool arret_demande(const st_dg_task *t)
{
    struct pollfd p = {.fd = t->arret, .events = POLLIN};
    return poll(&p, 1, 0) > 0;
}

static void *worker(void *arg)
{
    st_dg_task *t = arg;
    job *j = t->j;
    j->ok = true;
    if (j->init) {
        /* démarrages : relus, notés, fin du précédent d'après son journal */
        size_t n;
        char *b = sd_read_utf8(j->boots_path, (size_t)64 << 20, &n);
        /* illisible ou pas en UTF-8 : `from_slice` le refuse aussi (liste vide) */
        if (!b || !st_dg_boots_parse(b, n, &j->boots, &j->nboots)) j->boots = nullptr, j->nboots = 0;
        free(b);
        int64_t now = wall_ms();
        uint64_t up = 0;
        if (!uptime_s(&up)) up = 0;
        char *id = boot_id();
        bool fresh = false;
        j->ok = id && st_dg_note_boot(&j->boots, &j->nboots, id, wsub(now, (int64_t)(up * 1000)), now, &fresh);
        free(id);
        if (j->ok && fresh && j->nboots > 1) {
            static const char *const A[] = {"journalctl", "-b", "-1", "-n", "60", "-o", "cat", "--no-pager", "-q", nullptr};
            cmd_out o;
            char *e = nullptr;
            const char *end = "inconnue";
            if (command(A, &o, &e) && o.ok) end = st_dg_boot_end(o.out, o.nout);
            if (o.out) cmd_free(&o);
            free(e);
            free(j->boots[j->nboots - 2].end);
            j->boots[j->nboots - 2].end = st_strdup(end);
        }
        save_boots(j->boots_path, j->boots, j->nboots);
        j->boots_set = true;
    }
    if (j->ok) j->ok = kernel_lines(KERNEL_EVERY_MS, &j->kl, &j->nkl, &j->ksource, &j->kerror);
    if (j->ok && j->probe) {
        j->probes = j->ntargets ? calloc(j->ntargets, sizeof *j->probes) : nullptr;
        for (size_t k = 0; j->ok && k < j->ntargets && !arret_demande(t); k++) {
            const st_dg_target *c = &j->targets[k];
            j->ok = st_dg_probe_run(c->name, c->host, c->port, t->arret, &j->probes[k]);
            j->nprobes = k + 1;
        }
        bool any = false;
        for (size_t k = 0; k < j->nprobes; k++) any |= j->probes[k].has_tcp;
        j->has_internet = true;
        j->internet = any;
        if (j->ok && !any && !arret_demande(t)) {
            /* aucun caster joignable : Internet ou les casters ? deux serveurs publics (TCP seul) */
            st_dg_probe a, b;
            bool oa = st_dg_probe_run("Cloudflare", "1.1.1.1", 443, t->arret, &a);
            bool ob = st_dg_probe_run("Quad9", "9.9.9.9", 443, t->arret, &b);
            j->internet = (oa && a.has_tcp) || (ob && b.has_tcp);
            free(a.name), free(a.host), free(a.dns_error), free(a.tcp_error);
            free(b.name), free(b.host), free(b.dns_error), free(b.tcp_error);
        }
    }
    if (j->ok) j->ok = st_dg_usb_devices("/sys", &j->usb, &j->nusb);
    struct stat st;
    j->usb_dir = stat("/sys/bus/usb/devices", &st) == 0;
    size_t n;
    char *mi = slurp("/proc/self/mountinfo", &n);
    if (j->ok) j->ok = mi && st_dg_parse_mountinfo(mi, n, &j->mounts, &j->nmounts);
    free(mi);
    if (j->ok) {
        st_storage_path *sp = calloc(j->npaths + 1, sizeof *sp);
        for (size_t k = 0; sp && k < j->npaths; k++) sp[k] = (st_storage_path){j->paths[k].label, j->paths[k].abs};
        j->inv = sp ? st_storage_collect("/sys", "/proc/self/mountinfo", "/", sp, j->npaths) : nullptr;
        free(sp);
        if (!j->inv) j->inv = sj_obj();
        j->ok = j->inv != nullptr;
    }
    if (j->ok) j->ok = st_dg_interfaces("/sys", &j->ifaces, &j->nifaces);
    char *r = slurp("/proc/net/route", &n);
    if (r && n && !st_dg_route_v4(r, n, &j->r4i, &j->r4g)) j->r4i = j->r4g = nullptr;
    free(r);
    r = sd_read_utf8("/proc/net/ipv6_route", (size_t)64 << 20, &n);
    if (r && !st_dg_route_v6(r, n, &j->r6)) j->r6 = nullptr;
    free(r);
    r = slurp("/etc/resolv.conf", &n);
    if (j->ok) j->ok = r && st_dg_nameservers(r, n, &j->dns, &j->ndns);
    free(r);
    j->has_synced = st_dg_clock(&j->synced, &j->maxerror);
    j->daemon = st_dg_time_daemon();
    j->has_up = uptime_s(&j->up);
    j->alarm = under_voltage_alarm();
    char c = 1;
    ssize_t w;
    do {
        w = write(t->pipefd[1], &c, 1);
    } while (w < 0 && errno == EINTR);
    return nullptr;
}

static bool start_job(st_dg_task *t, bool probe)
{
    job *j = calloc(1, sizeof *j);
    if (!j) return false;
    j->init = !t->inited;
    j->probe = probe;
    j->boots_path = st_strdup(t->boots_path);
    j->ksource = "";
    if (!j->boots_path || !st_dg_targets(t->cfg, &j->targets, &j->ntargets) ||
        !st_dg_data_paths(t->cfg, t->dir, &j->paths, &j->npaths)) {
        job_free(j);
        return false;
    }
    t->j = j;
    if (pthread_create(&t->th, nullptr, worker, t) != 0) {
        t->j = nullptr;
        job_free(j);
        return false;
    }
    t->busy = true;
    t->joined = false;
    return true;
}

/* `output_views(shared, cfg)`. */
bool sd_output_views(const st_config *cfg, const st_pipeline_status *pp, size_t np, const sj *mon,
                     st_dg_outview **out, size_t *n)
{
    st_dg_outview *v = nullptr;
    size_t k = 0;
    const sj *mp = mon && mon->kind == SJ_OBJ ? sj_get(mon, "pipelines") : nullptr;
    for (size_t i = 0; i < np; i++) {
        const st_pipeline *pc = nullptr;
        for (size_t q = 0; q < cfg->n_pipelines && !pc; q++)
            if (!strcmp(cfg->pipelines[q].id, pp[i].id)) pc = &cfg->pipelines[q];
        if (!pc) continue;
        /* st_shared_new et le moniteur gardent le rang des sorties désactivées. */
        for (size_t j = 0; j < pp[i].n_outputs && j < pc->n_outputs; j++) {
            const st_output *oc = &pc->outputs[j];
            if (oc->kind != ST_OUT_NTRIP || !st_output_enabled(oc) || !oc->host || !oc->host[0]) continue;
            const st_output_status *o = &pp[i].outputs[j];
            st_dg_outview x = {.chain = st_strdup(pp[i].id),
                               .name = st_strdup(o->name ? o->name : o->label),
                               .host = st_strdup(oc->host),
                               .port = oc->port,
                               .state = o->state,
                               .sessions = o->sessions};
            const sj *pj = mp && mp->kind == SJ_ARR && i < mp->a.n ? mp->a.v[i] : nullptr;
            const sj *oj = pj && pj->kind == SJ_OBJ ? sj_get(pj, "outputs") : nullptr;
            const sj *oo = oj && oj->kind == SJ_ARR && j < oj->a.n ? oj->a.v[j] : nullptr;
            const sj *b = oo && oo->kind == SJ_OBJ ? sj_get(oo, "bps") : nullptr;
            x.has_bps = b && sj_as_f64(b, &x.bps);
            if (o->last_error) {
                size_t rn;
                x.last_error = st_redact_text(o->last_error, strlen(o->last_error), &rn);
            }
            st_dg_outview *nv = realloc(v, (k + 1) * sizeof *nv);
            if (!nv || !x.chain || !x.name || !x.host || (o->last_error && !x.last_error)) {
                free(x.chain), free(x.name), free(x.host), free(x.last_error);
                if (nv) v = nv;
                st_dg_outviews_free(v, k);
                return false;
            }
            v = nv;
            v[k++] = x;
        }
    }
    *out = v;
    *n = k;
    return true;
}

static sj *with_since(st_dg_check *v, size_t n, int64_t now)
{
    for (size_t k = 0; k < n; k++) {
        bool some;
        int64_t s = 0;
        if (!st_dg_track_since(S.machine, v[k].key, v[k].level, now, &s, &some)) return nullptr;
        v[k].has_since = some;
        v[k].since_ms = s;
    }
    return st_dg_checks_json(v, n);
}

static const sj *jget(const sj *o, const char *k) { return o && o->kind == SJ_OBJ ? sj_get(o, k) : nullptr; }

static bool jf64(const sj *o, const char *k, double *x)
{
    const sj *v = jget(o, k);
    return v && (v->kind == SJ_F64 || v->kind == SJ_U64 || v->kind == SJ_I64) && sj_as_f64(v, x);
}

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

/* `from_alert(key, title, value, alert_key, cause, todo)`. */
static bool from_alert(st_dg_check *c, const sj *alerts, const char *key, const char *title, char *value,
                       const char *akey, const char *cause, const char *const *todo, size_t ntodo)
{
    if (!st_dg_check_init(c, key, title)) {
        free(value);
        return false;
    }
    st_dg_set(&c->detail, value ? value : st_strdup(""));
    const sj *a = nullptr;
    for (size_t k = 0; alerts && alerts->kind == SJ_ARR && k < alerts->a.n && !a; k++) {
        const sj *x = jget(alerts->a.v[k], "key");
        if (x && x->kind == SJ_STR && x->s.n == strlen(akey) && !memcmp(x->s.p, akey, x->s.n)) a = alerts->a.v[k];
    }
    bool ok = c->detail != nullptr;
    if (a) {
        const sj *l = jget(a, "level"), *m = jget(a, "message");
        c->level = l && l->kind == SJ_STR && !strcmp(l->s.p, "critical") && l->s.n == 8 ? "critical" : "warning";
        st_dg_set(&c->detail, sd_fmt("%s : %S", c->detail ? c->detail : "", m && m->kind == SJ_STR ? m->s.p : "",
                                     m && m->kind == SJ_STR ? m->s.n : (size_t)0));
        st_dg_set(&c->cause, st_strdup(cause));
        for (size_t k = 0; ok && k < ntodo; k++) ok = st_dg_check_add(c, todo[k]);
    } else {
        c->level = "ok";
    }
    return ok && c->detail;
}

#define T(x) do { if (!(x)) ok = false; } while (0)

/* Fin d'un bilan (boucle principale) : `evaluate` après les lectures du fil. */
static bool finish(st_dg_task *t, job *j, int64_t now)
{
    bool ok = j->ok;
    if (j->boots_set) {
        st_dg_boots_free(S.boots, S.nboots);
        S.boots = j->boots;
        S.nboots = j->nboots;
        j->boots = nullptr;
        j->nboots = 0;
        t->inited = true;
    }
    if (!ok) return false;
    sj *ag = st_ag_report_json(st_agents_report());
    const sj *agents = jget(ag, "diagnoses");
    if (j->probe) {
        st_dg_probes_free(S.probes, S.nprobes);
        S.probes = j->probes;
        S.nprobes = j->nprobes;
        j->probes = nullptr;
        j->nprobes = 0;
        S.has_internet = j->has_internet;
        S.internet = j->internet;
        S.probes_at = now;
    }
    st_kcat_summary *ks = nullptr;
    size_t nks = 0;
    T(st_ksummarize(j->kl, j->nkl, &ks, &nks));
    sj *mon = st_mon_current(t->mon);
    const sj *mh = jget(mon, "host");
    const sj *alerts = jget(mon, "alerts");
    st_dg_outview *ov = nullptr;
    size_t nov = 0;
    size_t np = 0;
    const st_pipeline_status *pp = st_shared_pipelines(t->shared, &np);
    T(sd_output_views(t->cfg, pp, np, mon, &ov, &nov));
    bool kernel_ok = j->ksource[0] != 0;
    /* Récepteurs */
    sj *recv = sj_arr();
    T(recv);
    for (size_t i = 0; ok && i < np; i++) {
        const st_pipeline_status *p = &pp[i];
        const st_input_status *inp = p->has_active_input && p->active_input < p->n_inputs ? &p->inputs[p->active_input]
                                     : p->n_inputs                                        ? &p->inputs[0]
                                                                                          : nullptr;
        st_dg_usblink link = {0};
        bool has_link = false;
        const char *dv;
        size_t dvn;
        if (inp && st_dg_serial_device(inp->label, &dv, &dvn)) {
            char *d = sd_strn(dv, dvn);
            has_link = d && st_dg_usb_link(d, &link);
            free(d);
        }
        st_dg_track *tr = track_of(p->id);
        st_dg_check *cs = nullptr;
        size_t ncs = 0;
        T(tr && st_dg_rx_evaluate(p, tr, now, agents, has_link ? &link : nullptr, j->kl, j->nkl, S.jumps, S.njumps,
                                  &cs, &ncs));
        if (ok) {
            sj *o = sj_obj(), *ev = sj_arr();
            size_t ne;
            const st_dg_event *e = st_dg_track_events(tr, &ne);
            for (size_t q = 0; ev && q < ne && q < 30; q++)
                if (!sj_push(ev, st_dg_event_json(&e[ne - 1 - q]))) ok = false;
            sj *lab = sj_null();
            if (inp) {
                size_t rn;
                char *r = st_redact_text(inp->label, strlen(inp->label), &rn);
                sj_free(lab);
                lab = r ? sj_strn(r, rn) : nullptr;
                free(r);
            }
            sj *uj = sj_null();
            if (has_link) {
                sj_free(uj);
                uj = sj_obj();
                if (uj && !(sj_set(uj, "port", sj_str(link.port)) && sj_set(uj, "product", sj_str(link.product)) &&
                            sj_set(uj, "speed_mbps", link.has_speed ? sj_u64(link.speed_mbps) : sj_null()))) {
                    sj_free(uj);
                    uj = nullptr;
                }
            }
            T(o && ev && sj_set(o, "id", sj_str(p->id)) && sj_set(o, "label", lab) && sj_set(o, "usb", uj) &&
              sj_set(o, "checks", st_dg_checks_json(cs, ncs)) && sj_set(o, "events", ev) && sj_push(recv, o));
            if (!ok) sj_free(o);
        }
        st_dg_checks_free(cs, ncs);
        st_dg_usblink_free(&link);
    }
    if (ok) {
        sj_free(S.receivers);
        S.receivers = recv;
        recv = nullptr;
    }
    sj_free(recv);
    /* Réseau */
    st_dg_facts f = {.ifaces = j->ifaces,
                     .n_ifaces = j->nifaces,
                     .route4_iface = j->r4i,
                     .route4_gw = j->r4g,
                     .route6 = j->r6,
                     .dns = j->dns,
                     .n_dns = j->ndns,
                     .probes = S.probes,
                     .n_probes = S.nprobes,
                     .has_internet = S.has_internet,
                     .internet = S.internet,
                     .outputs = ov,
                     .n_outputs = nov,
                     .has_synced = j->has_synced,
                     .synced = j->synced,
                     .has_maxerror = j->has_synced,
                     .maxerror = j->maxerror,
                     .daemon = j->daemon};
    st_dg_check *nc = nullptr;
    size_t nnc = 0;
    T(st_dg_net_checks(&f, &nc, &nnc));
    if (ok) {
        sj *net = sj_obj(), *ifs = sj_arr(), *dns = sj_arr(), *pr = sj_arr(), *outs = sj_arr(), *jm = sj_arr();
        T(net && ifs && dns && pr && outs && jm);
        for (size_t k = 0; ok && k < j->nifaces; k++) {
            const st_dg_iface *i = &j->ifaces[k];
            sj *o = sj_obj(), *ad = sj_arr();
            for (size_t q = 0; ad && q < i->n_addresses; q++)
                if (!sj_push(ad, sj_str(i->addresses[q]))) ok = false;
            T(o && ad && sj_set(o, "name", sj_str(i->name)) && sj_set(o, "state", sj_str(i->state)) &&
              sj_set(o, "carrier", i->has_carrier ? sj_bool(i->carrier) : sj_null()) &&
              sj_set(o, "wireless", sj_bool(i->wireless)) && sj_set(o, "addresses", ad) &&
              sj_set(o, "speed_mbps", i->has_speed ? sj_i64(i->speed_mbps) : sj_null()) &&
              sj_set(o, "wifi_quality", i->has_wifi ? sj_f64(i->wifi_quality) : sj_null()) && sj_push(ifs, o));
        }
        for (size_t k = 0; ok && k < j->ndns; k++) T(sj_push(dns, sj_str(j->dns[k])));
        for (size_t k = 0; ok && k < S.nprobes; k++) T(sj_push(pr, st_dg_probe_json(&S.probes[k])));
        for (size_t k = 0; ok && k < nov; k++) T(sj_push(outs, st_dg_outview_json(&ov[k])));
        for (size_t k = 0; ok && k < S.njumps && k < 20; k++) T(sj_push(jm, st_dg_event_json(&S.jumps[S.njumps - 1 - k])));
        sj *r4 = sj_null();
        if (j->r4i) {
            sj_free(r4);
            r4 = sj_obj();
            T(r4 && sj_set(r4, "iface", sj_str(j->r4i)) && sj_set(r4, "gateway", sj_str(j->r4g)));
        }
        T(sj_set(net, "checks", with_since(nc, nnc, now)) && sj_set(net, "interfaces", ifs) &&
          sj_set(net, "route_v4", r4) && sj_set(net, "route_v6", j->r6 ? sj_str(j->r6) : sj_null()) &&
          sj_set(net, "nameservers", dns) && sj_set(net, "probes", pr) && sj_set(net, "outputs", outs) &&
          sj_set(net, "clock_jumps", jm));
        if (ok) {
            sj_free(S.network);
            S.network = net;
        } else {
            sj_free(net);
        }
    }
    st_dg_checks_free(nc, nnc);
    /* Micro-ordinateur */
    cvec hc = {.ok = true};
    const sj *mo = jget(mh, "model");
    const char *model = mo && mo->kind == SJ_STR ? mo->s.p : "";
    bool is_pi = strstr(model, "Raspberry Pi") != nullptr;
    const sj *th = jget(mh, "throttled");
    st_dg_power pw = {0};
    uint64_t thv;
    if (th && th->kind == SJ_U64 && sj_as_u64(th, &thv)) {
        pw.has_throttled = true;
        pw.throttled = (uint32_t)thv;
        pw.n_flags = st_mon_decode_throttled(pw.throttled, pw.flags);
    }
    pw.has_alarm = j->alarm >= 0;
    pw.alarm = j->alarm == 1;
    size_t nuv = 0;
    for (size_t k = 0; k < j->nkl; k++)
        if (st_kclassify(j->kl[k].text, j->kl[k].text_n, j->kl[k].has_prio, j->kl[k].prio) == ST_KC_UNDERVOLTAGE) {
            nuv++;
            pw.has_klast = j->kl[k].has_at;
            pw.kernel_last_ms = j->kl[k].at_ms;
        }
    pw.has_kuv = kernel_ok;
    pw.kernel_undervoltage = nuv;
    st_dg_check c;
    T(st_dg_power_check(&pw, is_pi, now, &c));
    if (ok) cpush(&hc, &c);
    /* température */
    double temp;
    bool has_temp = jf64(mh, "temp_c", &temp);
    static const char *const TODO_T[] = {"Aérer ou ombrer le boîtier, ajouter un dissipateur ou un ventilateur"};
    T(from_alert(&c, alerts, "temperature", "Température du processeur", has_temp ? sd_fmt("%.0f °C", temp) : nullptr,
                 "temp", "boîtier fermé au soleil, sans dissipateur ni ventilateur", TODO_T, 1));
    if (ok) {
        if (!has_temp) {
            c.level = "unknown";
            st_dg_set(&c.detail, st_strdup("non mesurable sous ce système"));
        }
        for (size_t k = 0; k < nks; k++)
            if (ks[k].cat == ST_KC_THERMAL) {
                c.level = !strcmp(c.level, "critical") ? "critical" : "warning";
                st_dg_set(&c.detail, sd_fmt("%s ; noyau : %s (%U fois)", c.detail ? c.detail : "",
                                            st_kcat_label(ks[k].cat), (unsigned long long)ks[k].count));
                break;
            }
        cpush(&hc, &c);
    }
    double mem;
    static const char *const TODO_M[] = {"Onglet Machine : mémoire de la station",
                                         "Arrêter les programmes inutiles (ancien RTKBase)"};
    T(from_alert(&c, alerts, "memory", "Mémoire", jf64(mh, "mem_used_pct", &mem) ? sd_fmt("%.0f %% utilisée", mem) : nullptr,
                 "mem", "trop de programmes sur la machine, ou fuite de mémoire", TODO_M, 2));
    if (ok) {
        for (size_t k = 0; k < nks; k++)
            if (ks[k].cat == ST_KC_OOM) {
                c.level = "critical";
                size_t rn;
                char *r = st_redact_text(ks[k].last, ks[k].last_n, &rn);
                st_dg_set(&c.detail, r ? sd_fmt("%s ; %U processus tué(s) faute de mémoire : %S", c.detail ? c.detail : "",
                                                (unsigned long long)ks[k].count, r, rn)
                                       : nullptr);
                free(r);
                break;
            }
        cpush(&hc, &c);
    }
    double dk;
    const sj *dp = jget(mh, "disk_path");
    static const char *const TODO_D[] = {"Réglages : durée de conservation des enregistrements",
                                         "Utiliser un SSD pour les enregistrements"};
    T(from_alert(&c, alerts, "disk_space", "Place sur le disque",
                 jf64(mh, "disk_used_pct", &dk)
                     ? sd_fmt("%.0f %% occupé (%s)", dk, dp && dp->kind == SJ_STR ? dp->s.p : "")
                     : nullptr,
                 "disk", "enregistrements gardés trop longtemps, journaux trop gros", TODO_D, 2));
    if (ok) cpush(&hc, &c);
    st_dg_datapath *paths = nullptr;
    size_t npaths = 0;
    st_dg_check *sc = nullptr;
    size_t nsc = 0;
    sj *disks = nullptr;
    T(st_dg_data_paths(t->cfg, t->dir, &paths, &npaths));
    T(ok && st_dg_storage_checks(j->inv, j->mounts, j->nmounts, j->usb, j->nusb, paths, npaths, "/sys", ks, nks, &sc,
                                 &nsc, &disks));
    st_dg_datapaths_free(paths, npaths);
    for (size_t k = 0; k < nsc; k++) {
        if (ok)
            cpush(&hc, &sc[k]);
        else
            st_dg_check_free(&sc[k]);
    }
    free(sc);
    /* USB */
    T(st_dg_check_init(&c, "usb", "Appareils USB"));
    if (ok) {
        size_t disc = 0;
        bool over = false;
        ge_ds kd = {0}, d = {0};
        size_t nku = 0;
        for (size_t k = 0; k < nks; k++) {
            st_kcat cat = ks[k].cat;
            if (cat == ST_KC_USB_DISCONNECT) disc = ks[k].count;
            if (cat == ST_KC_USB_OVERCURRENT || cat == ST_KC_USB_ENUM_ERROR || cat == ST_KC_UAS || cat == ST_KC_USB_RESET) {
                if (nku) ge_ds_cat(&kd, ", ");
                nku++;
                over |= cat == ST_KC_USB_OVERCURRENT;
                sd_dsfmt(&kd, "%s (%U fois)", st_kcat_label(cat), (unsigned long long)ks[k].count);
            }
        }
        sd_dsfmt(&d, "%U appareil(s) : ", (unsigned long long)j->nusb);
        bool first = true;
        for (size_t k = 0; k < j->nusb; k++) {
            if (!strcmp(j->usb[k].kind, "hub")) continue;
            if (!first) ge_ds_cat(&d, ", ");
            first = false;
            sd_dsfmt(&d, "%s (%s)", j->usb[k].name[0] ? j->usb[k].name : j->usb[k].id, j->usb[k].kind);
        }
        if (kernel_ok) sd_dsfmt(&d, " ; %U débranchement(s) depuis le démarrage", (unsigned long long)disc);
        st_dg_set(&c.detail, d.s ? st_ds_take(&d) : nullptr);
        ge_ds_free(&d);
        if (!j->nusb && !j->usb_dir) {
            c.level = "unknown";
            st_dg_set(&c.detail, st_strdup("liste des appareils USB non lisible (/sys/bus/usb absent)"));
        } else if (nku) {
            c.level = over ? "critical" : "warning";
            st_dg_set(&c.detail, sd_fmt("%s ; noyau : %s", c.detail ? c.detail : "", kd.s ? kd.s : ""));
            st_dg_set(&c.cause, st_strdup("appareil qui tire trop de courant (disque, récepteur), câble défectueux, "
                                          "adaptateur USB-SATA mal pris en charge (UAS)"));
            T(st_dg_check_add(&c, "Journaux › Noyau : lignes USB"));
            T(st_dg_check_add(&c, "Hub USB alimenté pour les disques et récepteurs"));
        } else {
            c.level = "ok";
        }
        ge_ds_free(&kd);
        cpush(&hc, &c);
    }
    /* Noyau */
    T(st_dg_check_init(&c, "kernel", "Journal du noyau"));
    if (ok) {
        if (!kernel_ok) {
            c.level = "unknown";
            st_dg_set(&c.detail, st_strdup(j->kerror ? j->kerror : "non lisible"));
        } else {
            ge_ds d = {0};
            size_t nbad = 0;
            bool crit = false;
            for (size_t k = 0; k < nks; k++) {
                const char *lv = st_kcat_level(ks[k].cat);
                if (!strcmp(lv, "info")) continue;
                if (nbad) ge_ds_cat(&d, " ; ");
                nbad++;
                crit |= !strcmp(lv, "critical");
                sd_dsfmt(&d, "%s : %U", st_kcat_label(ks[k].cat), (unsigned long long)ks[k].count);
            }
            c.level = !nbad ? "ok" : crit ? "critical" : "warning";
            if (!nbad)
                st_dg_set(&c.detail, sd_fmt("%U lignes depuis le démarrage, aucune erreur notable (%s)",
                                            (unsigned long long)j->nkl, j->ksource));
            else
                st_dg_set(&c.detail, d.s ? st_ds_take(&d) : nullptr);
            ge_ds_free(&d);
            if (nbad) T(st_dg_check_add(&c, "Journaux › Noyau : lignes utiles"));
        }
        cpush(&hc, &c);
    }
    T(st_dg_boots_check(S.boots, S.nboots, j->has_up, j->up, now, &c));
    if (ok) cpush(&hc, &c);
    /* Puissance de la machine */
    T(st_dg_check_init(&c, "capacity", "Puissance de la machine"));
    if (ok) {
        sj *snap = st_shared_snapshot(t->shared, now);
        st_cap_inputs m;
        st_cap_verdict v;
        bool got = snap && st_cap_machine(&m);
        if (got) {
            got = st_cap_current_with(&m, snap, false, &v);
            st_cap_inputs_free(&m);
        }
        sj_free(snap);
        sj *vj = nullptr;
        if (got) {
            ge_ds d = {0};
            st_cap_verdict_json(&d, &v);
            st_cap_verdict_free(&v);
            vj = d.oom ? nullptr : sj_parse(d.s ? d.s : "", d.len);
            ge_ds_free(&d);
        }
        T(vj);
        if (ok) {
            const sj *lv = jget(vj, "level");
            const char *l = lv && lv->kind == SJ_STR ? lv->s.p : "";
            c.level = !strcmp(l, "critical") ? "critical" : !strcmp(l, "warning") ? "warning" : "ok";
            const sj *mm = jget(vj, "machine");
            const sj *md = jget(mm, "model"), *ar = jget(mm, "arch"), *co = jget(mm, "cores"), *mt = jget(mm, "mem_total_mb");
            ge_ds d = {0};
            if (md && md->kind == SJ_STR) sd_dsfmt(&d, "%s · ", md->s.p);
            uint64_t cores = 0, mtv = 0;
            if (co) (void)sj_as_u64(co, &cores);
            sd_dsfmt(&d, "%U cœur(s), %s, ", (unsigned long long)cores, ar && ar->kind == SJ_STR ? ar->s.p : "");
            if (mt && mt->kind == SJ_U64 && sj_as_u64(mt, &mtv))
                sd_dsfmt(&d, "%U", (unsigned long long)mtv);
            else
                ge_ds_ch(&d, '?');
            ge_ds_cat(&d, " Mo de mémoire");
            const sj *rs = jget(vj, "reasons");
            if (rs && rs->kind == SJ_ARR && rs->a.n) {
                ge_ds_cat(&d, " : ");
                for (size_t k = 0; k < rs->a.n; k++) {
                    if (k) ge_ds_cat(&d, " ; ");
                    if (rs->a.v[k]->kind == SJ_STR) ge_ds_catn(&d, rs->a.v[k]->s.p, rs->a.v[k]->s.n);
                }
            }
            st_dg_set(&c.detail, d.s ? st_ds_take(&d) : nullptr);
            ge_ds_free(&d);
            const sj *rc = jget(vj, "recommendation");
            if (rc && rc->kind == SJ_STR) T(st_dg_check_add(&c, rc->s.p));
            cpush(&hc, &c);
        } else {
            st_dg_check_free(&c);
        }
        sj_free(vj);
    }
    /* Redémarrage inattendu */
    const st_last_restart *lr = st_sd_recent_unexpected(t->started_ms, now);
    if (ok && lr) {
        T(st_dg_check_init(&c, "program_restart", "Redémarrage inattendu du programme"));
        if (ok) {
            c.level = "warning";
            ge_ds f2 = {0};
            st_lifecycle_fmt_ms(&f2, t->started_ms);
            st_dg_set(&c.detail, sd_fmt("%s ; reparti le %s", lr->cause ? lr->cause : "", f2.s ? f2.s : ""));
            ge_ds_free(&f2);
            c.has_since = true;
            c.since_ms = t->started_ms;
            T(st_dg_check_add(&c, "Journaux › Station : les dernières lignes avant le redémarrage"));
            T(st_dg_check_add(&c, "Machine : mémoire et alimentation"));
            cpush(&hc, &c);
        }
    }
    T(hc.ok);
    if (ok) {
        sj *h = sj_obj(), *u = sj_arr(), *b = sj_arr();
        T(h && u && b);
        for (size_t k = 0; ok && k < j->nusb; k++) T(sj_push(u, st_dg_usb_json(&j->usb[k])));
        for (size_t k = 0; ok && k < S.nboots && k < 10; k++) T(sj_push(b, st_dg_boot_json(&S.boots[S.nboots - 1 - k])));
        T(sj_set(h, "checks", with_since(hc.v, hc.n, now)) && sj_set(h, "model", sj_str(model)) &&
          sj_set(h, "power", st_dg_power_json(&pw)) && sj_set(h, "usb", u) && sj_set(h, "disks", disks) &&
          sj_set(h, "kernel", st_ksum_json(ks, nks)) && sj_set(h, "kernel_source", sj_str(j->ksource)) &&
          sj_set(h, "boots", b) && sj_set(h, "uptime_s", j->has_up ? sj_u64(j->up) : sj_null()));
        disks = nullptr;
        sj *a = sj_obj();
        T(a && sj_set(a, "kernel", sj_bool(kernel_ok)) && sj_set(a, "kernel_source", sj_str(j->ksource)) &&
          sj_set(a, "kernel_error", j->kerror ? sj_str(j->kerror) : sj_null()));
        if (ok) {
            sj_free(S.host);
            sj_free(S.access);
            S.host = h;
            S.access = a;
            S.at_ms = now;
        } else {
            sj_free(h);
            sj_free(a);
        }
    }
    sj_free(disks);
    st_dg_checks_free(hc.v, hc.n);
    st_dg_outviews_free(ov, nov);
    st_ksum_free(ks, nks);
    sj_free(mon);
    sj_free(ag);
    return ok;
}

static void done_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    st_dg_task *t = arg;
    char b[16];
    while (read(fd, b, sizeof b) > 0) {
    }
    if (!t->busy) return;
    pthread_join(t->th, nullptr);
    t->joined = true;
    t->busy = false;
    job *j = t->j;
    t->j = nullptr;
    int64_t now = t->eval_now;
    if (!finish(t, j, now)) st_log("warn", "station_core::diag", "diagnostic : bilan incomplet (mémoire)");
    job_free(j);
    if (wsub(now, t->last_save) > 300000) {
        t->last_save = now;
        char *id = boot_id();
        if (id && S.nboots && !strcmp(S.boots[S.nboots - 1].id, id)) S.boots[S.nboots - 1].last_seen_ms = now;
        free(id);
        save_boots(t->boots_path, S.boots, S.nboots);
    }
}

/* Un recul de l'heure ne doit pas geler le bilan jusqu'au retour de l'ancienne date. */
bool sd_bilan_du(int64_t mono, bool force, int64_t *dernier_mono)
{
    if (!force && wsub(mono, *dernier_mono) < EVAL_EVERY_MS) return false;
    *dernier_mono = mono;
    return true;
}

static void tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_dg_task *t = arg;
    if (t->busy || !t->inited) {
        /* bilan en cours (ou premier relevé des démarrages) : ce pas attend, comme `interval`
         * en mode Delay pendant `evaluate` */
        if (t->busy) return;
    }
    int64_t now = wall_ms(), mono = mono_ms();
    int64_t jump = wsub(wsub(now, t->last_wall), wsub(mono, t->last_mono));
    t->last_wall = now;
    t->last_mono = mono;
    if (jump > 2000 || jump < -2000) {
        if (S.njumps == 50) {
            free(S.jumps[0].text);
            memmove(S.jumps, S.jumps + 1, 49 * sizeof *S.jumps);
            S.njumps--;
        }
        char *x = sd_fmt("l'heure de la station a sauté de %+.0f s", (double)jump / 1000.0);
        if (x) S.jumps[S.njumps++] = (st_dg_event){now, "clock_jump", x};
    }
    size_t np = 0;
    const st_pipeline_status *pp = st_shared_pipelines(t->shared, &np);
    for (size_t i = 0; i < np; i++) {
        st_dg_track *tr = track_of(pp[i].id);
        if (tr) (void)st_dg_track_observe_mono(tr, &pp[i], now, mono);
    }
    /* Bilan demandé depuis la page (« Relancer le bilan », st_diag_request) : tout de suite, essais
     * de connexion compris. */
    bool force = DG_DEMANDE.asked;
    if (!sd_bilan_du(mono, force, &t->last_eval_mono)) return;
    DG_DEMANDE.asked = false;
    t->eval_now = now;
    if (!start_job(t, force || wsub(now, S.probes_at) >= PROBE_EVERY_MS))
        st_log("warn", "station_core::diag", "diagnostic : bilan non lancé");
}

st_dg_task *st_diag_start(struct event_base *base, const st_config *cfg, const char *dir, const char *state_dir,
                          st_shared *shared, const st_mon_state *mon, int64_t started_ms)
{
    st_dg_task *t = calloc(1, sizeof *t);
    if (!t) return nullptr;
    t->base = base;
    t->cfg = cfg;
    t->shared = shared;
    t->mon = mon;
    t->started_ms = started_ms;
    t->pipefd[0] = t->pipefd[1] = -1;
    t->arret = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    t->dir = st_strdup(dir);
    t->state_dir = st_strdup(state_dir);
    ge_ds bp = {0};
    sd_join(&bp, state_dir, ST_DG_BOOTS_FILE);
    t->boots_path = bp.s ? st_ds_take(&bp) : nullptr;
    S.machine = S.machine ? S.machine : st_dg_track_new();
    if (!t->dir || !t->state_dir || !t->boots_path || !S.machine || t->arret < 0 ||
        pipe2(t->pipefd, O_CLOEXEC | O_NONBLOCK) != 0) {
        st_diag_stop(t);
        return nullptr;
    }
    t->last_wall = wall_ms();
    t->last_mono = mono_ms();
    t->last_save = t->last_wall;
    t->done_ev = event_new(base, t->pipefd[0], EV_READ | EV_PERSIST, done_cb, t);
    t->timer = event_new(base, -1, EV_PERSIST, tick, t);
    struct timeval tv = {STEP_S, 0};
    if (!t->done_ev || !t->timer || event_add(t->done_ev, nullptr) || event_add(t->timer, &tv)) {
        st_diag_stop(t);
        return nullptr;
    }
    /* démarrages, puis premier pas tout de suite (premier tic d'`interval`) : le bilan suit */
    t->eval_now = t->last_wall;
    t->last_eval_mono = t->last_mono;
    size_t np = 0;
    const st_pipeline_status *pp = st_shared_pipelines(shared, &np);
    for (size_t i = 0; i < np; i++) {
        st_dg_track *tr = track_of(pp[i].id);
        if (tr) (void)st_dg_track_observe_mono(tr, &pp[i], t->eval_now, t->last_mono);
    }
    if (!start_job(t, true)) {
        st_diag_stop(t);
        return nullptr;
    }
    DG_DEMANDE.running = true;
    DG_DEMANDE.asked = false;
    return t;
}

void st_diag_stop(st_dg_task *t)
{
    if (!t) return;
    DG_DEMANDE.running = false;
    DG_DEMANDE.asked = false;
    if (t->busy) {
        (void)eventfd_write(t->arret, 1);
        pthread_join(t->th, nullptr);
        job_free(t->j);
        t->j = nullptr;
        t->busy = false;
    }
    if (t->timer) event_free(t->timer);
    if (t->done_ev) event_free(t->done_ev);
    if (t->pipefd[0] >= 0) close(t->pipefd[0]);
    if (t->pipefd[1] >= 0) close(t->pipefd[1]);
    if (t->arret >= 0) close(t->arret);
    free(t->dir);
    free(t->state_dir);
    free(t->boots_path);
    free(t);
    /* état global rendu */
    sj_free(S.receivers);
    sj_free(S.network);
    sj_free(S.host);
    sj_free(S.access);
    for (size_t k = 0; k < S.ntracks; k++) {
        free(S.tracks[k].id);
        st_dg_track_free(S.tracks[k].t);
    }
    free(S.tracks);
    st_dg_track_free(S.machine);
    st_dg_probes_free(S.probes, S.nprobes);
    for (size_t k = 0; k < S.njumps; k++) free(S.jumps[k].text);
    st_dg_boots_free(S.boots, S.nboots);
    memset(&S, 0, sizeof S);
    pthread_mutex_lock(&KMU);
    st_klines_free(KERNEL.lines, KERNEL.n);
    free(KERNEL.error);
    KERNEL.lines = nullptr;
    KERNEL.n = 0;
    KERNEL.error = nullptr;
    KERNEL.at_ms = 0;
    KERNEL.source = "";
    pthread_mutex_unlock(&KMU);
    st_klines_free(SERVICE.lines, SERVICE.nl);
    free(SERVICE.error);
    memset(&SERVICE, 0, sizeof SERVICE);
}

/* ---- journaux ---------------------------------------------------------------------------- */
typedef struct {
    int min;
    char *needle;
    size_t nn;
} keep_t;

static bool contains_lower(const char *s, size_t n, const keep_t *k)
{
    ge_ds d = {0};
    st_str_lower_full(&d, s, n);
    bool r = false;
    for (size_t i = 0; !r && d.s && i + k->nn <= d.len; i++) r = !memcmp(d.s + i, k->needle, k->nn);
    ge_ds_free(&d);
    return r;
}

static bool keep(const sj *l, const keep_t *k)
{
    const sj *lv = jget(l, "level");
    char buf[16] = "";
    if (lv && lv->kind == SJ_STR && lv->s.n < sizeof buf) memcpy(buf, lv->s.p, lv->s.n);
    if (lv && lv->kind == SJ_STR && lv->s.n >= sizeof buf) buf[0] = 0;
    if (st_dg_rank(buf) < k->min) return false;
    if (!k->nn) return true;
    const sj *m = jget(l, "message"), *t = jget(l, "target");
    return (m && m->kind == SJ_STR && contains_lower(m->s.p, m->s.n, k)) ||
           (t && t->kind == SJ_STR && contains_lower(t->s.p, t->s.n, k));
}

static void tail(sj *a, size_t n)
{
    if (a->a.n <= n) return;
    size_t skip = a->a.n - n;
    for (size_t k = 0; k < skip; k++) sj_free(a->a.v[k]);
    memmove(a->a.v, a->a.v + skip, n * sizeof *a->a.v);
    a->a.n = n;
}

static sj *line_json(const st_kline *l, const char *level, const char *target, const char *text, size_t tn)
{
    size_t rn;
    char *r = st_redact_text(text, tn, &rn);
    sj *o = sj_obj();
    if (r && o && sj_set(o, "at_utc", sd_opt_rfc(l->has_at, l->at_ms)) && sj_set(o, "level", sj_str(level)) &&
        sj_set(o, "target", sj_str(target)) && sj_set(o, "message", sj_strn(r, rn))) {
        free(r);
        return o;
    }
    free(r);
    sj_free(o);
    return nullptr;
}

sj *st_diag_logs(const char *source, size_t n, const char *level, const char *q, size_t qn, bool all)
{
    n = n < 10 ? 10 : n > 5000 ? 5000 : n;
    keep_t k = {.min = st_dg_rank(level)};
    ge_ds nd = {0};
    st_str_lower_full(&nd, q, qn);
    k.needle = nd.s ? nd.s : (char *)"";
    k.nn = nd.len;
    sj *v = sj_arr(), *o = sj_obj();
    bool ok = v && o;
    if (ok && !strcmp(source, "service")) {
        st_kline *l = nullptr;
        size_t nl = 0;
        char *err = nullptr;
        ok = service_lines(n > 500 ? n : 500, &l, &nl, &err);
        for (size_t i = 0; ok && i < nl; i++) {
            ge_ds t = {0};
            st_dg_strip_ansi(&t, l[i].text, l[i].text_n);
            const char *lv = st_dg_line_level(t.s ? t.s : "", t.len, l[i].has_prio, l[i].prio);
            sj *x = line_json(&l[i], lv, "service", t.s ? t.s : "", t.len);
            ge_ds_free(&t);
            ok = x != nullptr;
            if (ok && keep(x, &k))
                ok = sj_push(v, x);
            else
                sj_free(x);
        }
        if (ok) {
            tail(v, n);
            ok = sj_set(o, "source", sj_str("service")) && sj_set(o, "available", sj_bool(!err)) &&
                 sj_set(o, "reason", err ? sj_str(err) : sj_null()) && sj_set(o, "lines", v) &&
                 sj_set(o, "command", sj_str("journalctl -u " ST_DG_UNIT));
            v = nullptr;
        }
        st_klines_free(l, nl);
        free(err);
    } else if (ok && !strcmp(source, "kernel")) {
        st_kline *l = nullptr;
        size_t nl = 0;
        const char *src = "";
        char *err = nullptr;
        ok = kernel_lines(15000, &l, &nl, &src, &err);
        if (ok && all) {
            for (size_t i = 0; ok && i < nl; i++) {
                sj *x = line_json(&l[i], st_dg_line_level("", 0, l[i].has_prio, l[i].prio), "noyau", l[i].text,
                                  l[i].text_n);
                ok = x && sj_push(v, x);
            }
        } else if (ok) {
            sj_free(v);
            v = st_krelevant(l, nl, SIZE_MAX);
            ok = v != nullptr;
        }
        if (ok) {
            /* filtre puis les n dernières */
            size_t w = 0;
            for (size_t i = 0; i < v->a.n; i++) {
                if (keep(v->a.v[i], &k))
                    v->a.v[w++] = v->a.v[i];
                else
                    sj_free(v->a.v[i]);
            }
            v->a.n = w;
            tail(v, n);
            ok = sj_set(o, "source", sj_str("kernel")) && sj_set(o, "available", sj_bool(src[0] != 0)) &&
                 sj_set(o, "reason", err ? sj_str(err) : sj_null()) && sj_set(o, "lines", v) &&
                 sj_set(o, "command", sj_str(src));
            v = nullptr;
        }
        st_klines_free(l, nl);
        free(err);
    } else if (ok) {
        sj_free(v);
        v = st_logs(ST_LOG_MAX, level, q, qn);
        ok = v && v->kind == SJ_ARR;
        for (size_t i = 0; ok && i < v->a.n; i++) {
            sj *m = sj_get_mut(v->a.v[i], "message");
            if (m && m->kind == SJ_STR) {
                size_t rn;
                char *r = st_redact_text(m->s.p, m->s.n, &rn);
                ok = r && sj_set(v->a.v[i], "message", sj_strn(r, rn));
                free(r);
            }
        }
        if (ok) {
            tail(v, n);
            ok = sj_set(o, "source", sj_str("station")) && sj_set(o, "available", sj_bool(true)) &&
                 sj_set(o, "reason", sj_null()) && sj_set(o, "lines", v);
            v = nullptr;
        }
    }
    ge_ds_free(&nd);
    sj_free(v);
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* ---- rapport ----------------------------------------------------------------------------- */
static void jdisp(ge_ds *d, const sj *v)
{
    if (!v) {
        ge_ds_cat(d, "null");
        return;
    }
    sj_write(d, v);
}

char *st_diag_report_text(const st_mon_state *mon, const sj *system_info, const sj *config, size_t *len)
{
    sj *rep = st_diag_report();
    ge_ds o = {0};
    st_ds_printf(&o, "%s — rapport de diagnostic\n", st_prov_texte("Station de RTK Community", "RTKC Station"));
    ge_ds_cat(&o, "Établi le ");
    st_dg_utc(&o, wall_ms());
    ge_ds_cat(&o, "\nAucun mot de passe, jeton ni code n'y figure (masqués « ••• ») ; aucune coordonnée.\n");
    ge_ds_cat(&o, "\n## Versions et machine\n");
    static const char *const K[5][2] = {{"edition_name", "Logiciel"},
                                        {"version", "Version"},
                                        {"os", "Système"},
                                        {"supervisor", "Lancée par"},
                                        {"started_at_utc", "Démarrée le"}};
    for (int k = 0; k < 5; k++) {
        sd_dsfmt(&o, "%s : ", K[k][1]);
        const sj *v = jget(system_info, K[k][0]);
        if (v && v->kind == SJ_STR)
            ge_ds_catn(&o, v->s.p, v->s.n);
        else
            jdisp(&o, v);
        ge_ds_ch(&o, '\n');
    }
    sj *m = st_mon_current(mon);
    const sj *mh = jget(m, "host");
    const sj *x = jget(mh, "model"), *kn = jget(mh, "kernel"), *cp = jget(mh, "cpus");
    ge_ds_cat(&o, "Machine : ");
    ge_ds_cat(&o, x && x->kind == SJ_STR ? x->s.p : "?");
    ge_ds_cat(&o, " · noyau ");
    ge_ds_cat(&o, kn && kn->kind == SJ_STR ? kn->s.p : "?");
    ge_ds_cat(&o, " · ");
    jdisp(&o, cp);
    ge_ds_cat(&o, " processeur(s) · ");
    double mt;
    if (jf64(mh, "mem_total_mb", &mt)) sd_dsfmt(&o, "%.0f", mt);
    ge_ds_cat(&o, " Mo de mémoire\n");
    const sj *rs = jget(rep, "receivers");
    for (size_t i = 0; rs && rs->kind == SJ_ARR && i < rs->a.n; i++) {
        const sj *r = rs->a.v[i];
        const sj *id = jget(r, "id"), *lb = jget(r, "label");
        char *title = sd_fmt("Récepteur %s (%s)", id && id->kind == SJ_STR ? id->s.p : "",
                             lb && lb->kind == SJ_STR ? lb->s.p : "");
        st_dg_checks_text(&o, title ? title : "", jget(r, "checks"));
        free(title);
        const sj *ev = jget(r, "events");
        for (size_t k = 0; ev && ev->kind == SJ_ARR && k < ev->a.n && k < 15; k++) {
            const sj *e = ev->a.v[k];
            const sj *at = jget(e, "at_ms"), *tx = jget(e, "text");
            ge_ds_cat(&o, "            ");
            int64_t a;
            if (at && (at->kind == SJ_I64 || at->kind == SJ_U64) && sj_as_i64(at, &a)) st_dg_utc(&o, a);
            ge_ds_cat(&o, " : ");
            ge_ds_cat(&o, tx && tx->kind == SJ_STR ? tx->s.p : "");
            ge_ds_ch(&o, '\n');
        }
    }
    st_dg_checks_text(&o, "Réseau", jget(jget(rep, "network"), "checks"));
    st_dg_checks_text(&o, "Micro-ordinateur", jget(jget(rep, "host"), "checks"));
    ge_ds_cat(&o, "\n## Appareils USB\n");
    const sj *us = jget(jget(rep, "host"), "usb");
    for (size_t i = 0; us && us->kind == SJ_ARR && i < us->a.n; i++) {
        const sj *u = us->a.v[i];
        static const char *const F[] = {"port", "id", "name"};
        for (int k = 0; k < 3; k++) {
            const sj *v = jget(u, F[k]);
            ge_ds_cat(&o, v && v->kind == SJ_STR ? v->s.p : "");
            ge_ds_ch(&o, ' ');
        }
        const sj *kd = jget(u, "kind");
        sd_dsfmt(&o, "(%s) pilotes ", kd && kd->kind == SJ_STR ? kd->s.p : "");
        jdisp(&o, jget(u, "drivers"));
        ge_ds_cat(&o, " disques ");
        jdisp(&o, jget(u, "disks"));
        ge_ds_ch(&o, '\n');
    }
    ge_ds_cat(&o, "\n## Disques\n");
    const sj *ds = jget(jget(rep, "host"), "disks");
    for (size_t i = 0; ds && ds->kind == SJ_ARR && i < ds->a.n; i++) {
        jdisp(&o, ds->a.v[i]);
        ge_ds_ch(&o, '\n');
    }
    ge_ds_cat(&o, "\n## Diagnostics des agents\n");
    sj *ag = st_ag_report_json(st_agents_report());
    const sj *dg = jget(ag, "diagnoses");
    for (size_t i = 0; dg && dg->kind == SJ_ARR && i < dg->a.n; i++) {
        const sj *a = dg->a.v[i];
        const sj *l = jget(a, "level"), *t = jget(a, "title"), *c = jget(a, "cause");
        sd_dsfmt(&o, "[%s] %s — %s\n", l && l->kind == SJ_STR ? l->s.p : "", t && t->kind == SJ_STR ? t->s.p : "",
                 c && c->kind == SJ_STR ? c->s.p : "");
    }
    sj_free(ag);
    ge_ds_cat(&o, "\n## Alertes de la surveillance\n");
    const sj *al = jget(m, "alerts");
    for (size_t i = 0; al && al->kind == SJ_ARR && i < al->a.n; i++) {
        const sj *l = jget(al->a.v[i], "level"), *ms = jget(al->a.v[i], "message");
        size_t rn = 0;
        char *r = st_redact_text(ms && ms->kind == SJ_STR ? ms->s.p : "", ms && ms->kind == SJ_STR ? ms->s.n : 0, &rn);
        sd_dsfmt(&o, "[%s] %S\n", l && l->kind == SJ_STR ? l->s.p : "", r ? r : "", r ? rn : (size_t)0);
        free(r);
    }
    sj_free(m);
    ge_ds_cat(&o, "\n## Configuration (sans secret ni coordonnée)\n");
    sj *c = config ? sj_clone(config) : nullptr;
    if (c && st_redact_json(c)) sj_write_pretty(&o, c);
    sj_free(c);
    ge_ds_ch(&o, '\n');
    static const char *const L[3][3] = {{"station", "300", "\n## Journal de la station (300 dernières lignes)\n"},
                                        {"service", "200", "\n## Journal du service (200 dernières lignes)\n"},
                                        {"kernel", "200", "\n## Noyau : lignes utiles (200 dernières)\n"}};
    for (int k = 0; k < 3; k++) {
        ge_ds_cat(&o, L[k][2]);
        sj *v = st_diag_logs(L[k][0], (size_t)atoi(L[k][1]), "debug", "", 0, false);
        st_dg_lines_text(&o, v);
        sj_free(v);
    }
    sj_free(rep);
    if (o.oom) {
        ge_ds_free(&o);
        return nullptr;
    }
    *len = o.len;
    return o.s ? st_ds_take(&o) : st_strdup("");
}
