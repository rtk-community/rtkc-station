/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/osupdate.rs : voir include/station/st_osupdate.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_osupdate.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "station/st_system.h"
#include "station/st_redact.h"
#include "sm_proc.h"
#include "sm_util.h"
#include "station/st_rinex_run.h"
#include "../../station/src/st_util.h"

#define STALE_S (3 * 3600)
#define PENDING_TTL_MS (600 * 1000)

void st_os_progress_free(st_os_progress *p)
{
    free(p->phase);
    free(p->action);
    free(p->step);
    free(p->failed_step);
    for (size_t i = 0; i < p->n_log_tail; i++) free(p->log_tail[i]);
    free(p->log_tail);
    *p = (st_os_progress){0};
}

static char *sv_dup(ge_sv s) { return st_strndup(s.p, s.n); }

static bool parse_i64(ge_sv s, int64_t *v) { return ge_parse_int(s, INT64_MIN, INT64_MAX, v); }

/* `s.chars().take(n)` */
static char *take_chars(ge_sv s, size_t n) { return sv_dup(ge_sv_take_chars(s, n)); }

bool st_os_parse(const char *state, size_t sn, const char *prog, size_t pn, int64_t now, st_os_progress *p)
{
    *p = (st_os_progress){.phase = st_strdup("idle")};
    if (!p->phase) return false;
    ge_sv f[4];
    size_t nf = 0;
    bool reboot1 = false;
    ge_ws_iter it = ge_ws(ge_sv_of(state, sn));
    ge_sv tok;
    while (ge_ws_next(&it, &tok)) {
        if (nf < 4) f[nf] = tok;
        nf++;
        if (ge_sv_eq(tok, "reboot=1")) reboot1 = true;
    }
    if (nf == 0) return true;
    int64_t v;
    const char *ph;
    if (ge_sv_eq(f[0], "running"))
        ph = "running";
    else if (ge_sv_eq(f[0], "done"))
        ph = "done";
    else if (ge_sv_eq(f[0], "failed"))
        ph = "failed";
    else
        return true;
    free(p->phase);
    p->phase = st_strdup(ph);
    if (nf > 1) p->action = sv_dup(f[1]);
    if (!strcmp(ph, "running")) {
        if (nf > 2 && parse_i64(f[2], &v)) {
            p->has_started = true;
            p->started_unix = v;
            /* `now - t` : arithmétique enveloppante du Rust en version optimisée */
            int64_t d = (int64_t)((uint64_t)now - (uint64_t)v);
            if (d > STALE_S) {
                free(p->phase);
                p->phase = st_strdup("failed");
                p->failed_step = st_strdup("interrupted");
            }
        }
    } else {
        if (nf > 2 && parse_i64(f[2], &v)) {
            p->has_finished = true;
            p->finished_unix = v;
        }
        if (!strcmp(ph, "done"))
            p->reboot_required = reboot1;
        else if (nf > 3)
            p->failed_step = sv_dup(f[3]);
    }
    bool upgrade = p->action && !strcmp(p->action, "upgrade");
    bool in_upgrade = false;
    double pct = 0.0;
    ge_lines li;
    ge_lines_init(&li, prog, pn);
    ge_sv line;
    while (ge_lines_next(&li, &line)) {
        ge_sv l = ge_sv_trim(line);
        if (ge_sv_starts_with(l, "phase:")) {
            in_upgrade = ge_sv_eq(ge_sv_of(l.p + 6, l.n - 6), "upgrade");
            if (in_upgrade) pct = fmax(pct, upgrade ? 10.0 : 100.0);
            continue;
        }
        /* kind:élément:pourcentage:message */
        ge_sv part[4];
        size_t np = 0, a = 0;
        for (size_t i = 0; i <= l.n && np < 3; i++)
            if (i == l.n || l.p[i] == ':') {
                part[np++] = ge_sv_of(l.p + a, i - a);
                a = i + 1;
            }
        bool has_msg = np == 3 && a <= l.n;
        if (np < 3) continue;
        if (has_msg) part[3] = ge_sv_of(l.p + a, l.n - a);
        double x;
        if (!ge_parse_f64(ge_sv_trim(part[2]), &x)) continue;
        x = x < 0.0 ? 0.0 : x > 100.0 ? 100.0 : x;
        double g;
        if (ge_sv_eq(part[0], "dlstatus") && !in_upgrade)
            g = upgrade ? x * 0.10 : x;
        else if (ge_sv_eq(part[0], "dlstatus"))
            g = 10.0 + x * 0.40;
        else if (ge_sv_eq(part[0], "pmstatus"))
            g = 50.0 + x * 0.50;
        else if (ge_sv_eq(part[0], "pmerror")) {
            free(p->step);
            p->step = has_msg ? sv_dup(ge_sv_trim(part[3])) : nullptr;
            continue;
        } else
            continue;
        pct = fmax(pct, g);
        if (has_msg) {
            ge_sv m = ge_sv_trim(part[3]);
            if (m.n) {
                free(p->step);
                p->step = take_chars(m, 200);
            }
        }
    }
    p->pct = !strcmp(p->phase, "done") ? 100.0 : round(pct * 10.0) / 10.0;
    return p->phase != nullptr;
}

static char *read_or_empty(const char *dir, const char *name, size_t *n)
{
    ge_ds p = {0}, t = {0};
    st_ds_printf(&p, "%s/%s", dir, name);
    if (!p.s || sm_read_to_string(p.s, &t)) ge_ds_free(&t);
    ge_ds_free(&p);
    ge_ds_cat(&t, "");
    *n = t.len;
    return t.s;
}

static int cmp_vk(const uint64_t *a, size_t na, const uint64_t *b, size_t nb)
{
    for (size_t i = 0; i < na && i < nb; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return na < nb ? -1 : na > nb ? 1 : 0;
}

/* `version_key` : nombres décimaux ASCII (ceux qui débordent un u64 sont sautés). */
static size_t version_key(const char *v, uint64_t *out, size_t cap)
{
    size_t n = 0, i = 0, len = strlen(v);
    while (i < len) {
        if (v[i] < '0' || v[i] > '9') {
            i++;
            continue;
        }
        size_t a = i;
        while (i < len && v[i] >= '0' && v[i] <= '9') i++;
        uint64_t x;
        if (ge_parse_uint(ge_sv_of(v + a, i - a), UINT64_MAX, &x) && n < cap) out[n++] = x;
    }
    return n;
}

static const char *flavor(const char *s)
{
    const char *d = strrchr(s, '-');
    return d ? d + 1 : "";
}

bool st_os_newer_kernel(const char *running, const char *const *installed, size_t n)
{
    if (!*running) return false;
    uint64_t cur[64], k[64];
    size_t nc = version_key(running, cur, 64);
    const char *fl = flavor(running);
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(installed[i], running) || strcmp(flavor(installed[i]), fl)) continue;
        size_t nk = version_key(installed[i], k, 64);
        if (cmp_vk(k, nk, cur, nc) > 0) return true;
    }
    return false;
}

static bool reboot_required(void)
{
    struct stat st;
    if (stat("/run/reboot-required", &st) == 0) return true;
    size_t n;
    char *r = read_or_empty("/proc/sys/kernel", "osrelease", &n);
    if (!r) return false;
    ge_sv t = ge_sv_trim(ge_sv_of(r, n));
    char *run = sv_dup(t);
    free(r);
    char **v = nullptr;
    size_t nv = 0;
    DIR *d = opendir("/lib/modules");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char **x = realloc(v, (nv + 1) * sizeof *v);
            if (!x) break;
            v = x;
            v[nv] = st_strdup(e->d_name);
            if (v[nv]) nv++;
        }
        closedir(d);
    }
    bool b = run && st_os_newer_kernel(run, (const char *const *)v, nv);
    for (size_t i = 0; i < nv; i++) free(v[i]);
    free(v);
    free(run);
    return b;
}

bool st_os_progress_read(const char *dir, int64_t now, st_os_progress *p)
{
    size_t sn, pn;
    char *s = read_or_empty(dir, "state", &sn), *l = read_or_empty(dir, "progress", &pn);
    bool ok = s && l && st_os_parse(s, sn, l, pn, now, p);
    free(s);
    free(l);
    if (!ok) return false;
    if (!strcmp(p->phase, "failed") || !strcmp(p->phase, "running")) {
        size_t n;
        char *log = read_or_empty(dir, "log", &n);
        if (!log) return false;
        ge_lines it;
        ge_lines_init(&it, log, n);
        ge_sv line;
        while (ge_lines_next(&it, &line)) {
            if (ge_sv_trim(line).n == 0) continue;
            size_t rn;
            char *r = st_system_redact(line.p, line.n, &rn);
            char *c = r ? take_chars(ge_sv_of(r, rn), 300) : nullptr;
            free(r);
            char **x = c ? realloc(p->log_tail, (p->n_log_tail + 1) * sizeof *x) : nullptr;
            if (!x) {
                free(c);
                free(log);
                return false;
            }
            p->log_tail = x;
            p->log_tail[p->n_log_tail++] = c;
        }
        free(log);
        if (p->n_log_tail > 20) {
            size_t drop = p->n_log_tail - 20;
            for (size_t i = 0; i < drop; i++) free(p->log_tail[i]);
            memmove(p->log_tail, p->log_tail + drop, 20 * sizeof *p->log_tail);
            p->n_log_tail = 20;
        }
    }
    if (strcmp(p->phase, "running")) p->reboot_required |= reboot_required();
    return true;
}

static sj *opt_str(const char *s) { return s ? sj_str(s) : sj_null(); }

sj *st_os_progress_json(const st_os_progress *p)
{
    sj *o = sj_obj(), *t = sj_arr();
    bool ok = o && t;
    for (size_t i = 0; ok && i < p->n_log_tail; i++) ok = sj_push(t, sj_str(p->log_tail[i]));
    ok = ok && sj_set(o, "phase", sj_str(p->phase)) && sj_set(o, "action", opt_str(p->action)) &&
         sj_set(o, "started_unix", p->has_started ? sj_i64(p->started_unix) : sj_null()) &&
         sj_set(o, "finished_unix", p->has_finished ? sj_i64(p->finished_unix) : sj_null()) &&
         sj_set(o, "pct", sj_f64(p->pct)) && sj_set(o, "step", opt_str(p->step)) &&
         sj_set(o, "reboot_required", sj_bool(p->reboot_required)) &&
         sj_set(o, "failed_step", opt_str(p->failed_step)) && sj_set(o, "log_tail", t);
    if (!ok) {
        if (!o || !sj_get(o, "log_tail")) sj_free(t);
        sj_free(o);
        return nullptr;
    }
    return o;
}

bool st_os_parse_simulation(const char *out, size_t n, char ***v, size_t *np)
{
    *v = nullptr;
    *np = 0;
    ge_lines it;
    ge_lines_init(&it, out, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (!ge_sv_starts_with(l, "Inst ")) continue;
        ge_sv rest = ge_sv_of(l.p + 5, l.n - 5), name, ver = ge_sv_of("", 0);
        ge_ws_iter w = ge_ws(rest);
        if (!ge_ws_next(&w, &name)) continue;
        const char *par = memchr(rest.p, '(', rest.n);
        if (par) {
            ge_ws_iter w2 = ge_ws(ge_sv_of(par + 1, rest.n - (size_t)(par + 1 - rest.p)));
            if (!ge_ws_next(&w2, &ver)) ver = ge_sv_of("", 0);
        }
        char **x = realloc(*v, (*np + 1) * 2 * sizeof *x);
        if (!x) return false;
        *v = x;
        x[*np * 2] = sv_dup(name);
        x[*np * 2 + 1] = sv_dup(ver);
        (*np)++;
        if (!x[*np * 2 - 2] || !x[*np * 2 - 1]) return false;
    }
    return true;
}

void st_os_status_dir(ge_ds *d, const char *state_dir)
{
    const char *e = getenv("STATION_OS_STATUS_DIR");
    if (e) {
        ge_ds_cat(d, e);
        return;
    }
    struct stat st;
    if (stat("/var/lib/rtkc-station-os", &st) == 0 && S_ISDIR(st.st_mode)) {
        ge_ds_cat(d, "/var/lib/rtkc-station-os");
        return;
    }
    st_ds_printf(d, "%s/os", state_dir);
}

bool st_os_helper_installed(void)
{
    /* rtkc-station-os.path depuis le renommage rtkc (install.sh, Alias= de l'ancien nom) ; l'ancien
     * fichier rtkc-station-os.path (Station installée avant) est toujours reconnu. */
    const char *u = getenv("STATION_OS_HELPER_UNIT");
    if (u) return st_unite_installee(u, nullptr);
    return st_unite_installee("/etc/systemd/system/rtkc-station-os.path",
                              "/etc/systemd/system/rtkc-station-os.path");
}

bool st_os_request(const char *state_dir, const char *action, size_t an, ge_ds *err)
{
    bool known = (an == 7 && !memcmp(action, "refresh", 7)) || (an == 7 && !memcmp(action, "upgrade", 7));
    if (!known) {
        ge_ds_cat(err, "demande inconnue : ");
        ge_ds_catn(err, action, an);
        return false;
    }
    if (!st_os_helper_installed()) {
        ge_ds_cat(err, "service système rtkc-station-os absent (relancez install.sh pour l'installer)");
        return false;
    }
    ge_ds sd = {0}, d = {0}, req = {0}, tmp = {0};
    st_os_status_dir(&sd, state_dir);
    st_ds_printf(&d, "%s/os", state_dir);
    st_ds_printf(&req, "%s/request", d.s);
    st_ds_printf(&tmp, "%s/request.tmp", d.s);
    st_os_progress p;
    bool ok = false;
    struct stat st;
    if (!st_os_progress_read(sd.s, (int64_t)time(nullptr), &p)) {
        ge_ds_cat(err, "mémoire épuisée");
    } else if (!strcmp(p.phase, "running")) {
        ge_ds_cat(err, "une mise à jour du système est déjà en cours");
    } else if (stat(req.s, &st) == 0) {
        ge_ds_cat(err, "demande déjà déposée : le service système ne l'a pas encore prise");
    } else {
        int e = sm_create_dir_all(d.s);
        if (!e) e = sm_write_file(tmp.s, action, an);
        if (!e && rename(tmp.s, req.s) != 0) e = errno;
        if (e)
            sm_io_text(err, e);
        else
            ok = true;
    }
    if (p.phase) st_os_progress_free(&p);
    ge_ds_free(&sd);
    ge_ds_free(&d);
    ge_ds_free(&req);
    ge_ds_free(&tmp);
    return ok;
}

/* ---- pending ----------------------------------------------------------------------------- */
static struct {
    bool has;
    struct timespec at;
    int64_t checked_unix;
    sj *json;
} CACHE;

/* Résultat gardé libéré à la sortie du programme. */
static void cache_free(void)
{
    sj_free(CACHE.json);
    CACHE.json = nullptr;
    CACHE.has = false;
}

static int64_t elapsed_ms(const struct timespec *a)
{
    struct timespec b;
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (int64_t)(b.tv_sec - a->tv_sec) * 1000 + (b.tv_nsec - a->tv_nsec) / 1000000;
}

static bool stamp(const char *p, int64_t *t)
{
    struct stat st;
    if (stat(p, &st) != 0 || st.st_mtim.tv_sec < 0) return false;
    *t = (int64_t)st.st_mtim.tv_sec;
    return true;
}

/* Lecture en attente d'une simulation. */
typedef struct attente attente;
struct attente {
    st_os_pending_cb cb;
    void *arg;
    bool has_fresh_after;
    int64_t fresh_after;
    bool jointe; /* arrivée pendant une simulation déjà lancée */
    attente *next;
};

typedef struct {
    struct event_base *base;
    attente *l;
    int64_t checked_unix;
    bool has_lists;
    int64_t lists_unix;
} pend_t;

/* Simulation en cours, une au plus (propre au C ; le Rust en lance une par lecture) : les lectures
 * qui arrivent pendant ce temps attendent son résultat. */
static pend_t *EN_COURS;

static bool perime(int64_t checked_unix, bool has_fresh_after, int64_t fresh_after)
{
    return has_fresh_after && fresh_after >= checked_unix;
}

/* Rend o (pris, ou nullptr : échec) à chaque lecture en attente. Une lecture jointe qui veut un résultat
 * d'après une mise à jour finie depuis le lancement en demande un autre. */
static void rend(pend_t *q, sj *o)
{
    EN_COURS = nullptr;
    while (q->l) {
        attente *w = q->l;
        q->l = w->next;
        if (o && w->jointe && perime(q->checked_unix, w->has_fresh_after, w->fresh_after))
            st_os_pending(q->base, w->has_fresh_after, w->fresh_after, w->cb, w->arg);
        else
            w->cb(w->arg, o ? sj_clone(o) : nullptr);
        free(w);
    }
    sj_free(o);
    free(q);
}

static void pending_done(void *arg, sm_proc_result *r)
{
    pend_t *q = arg;
    sj *o = sj_obj(), *pk = sj_arr();
    bool ok = o && pk;
    sj *count = sj_null(), *error = sj_null();
    if (r->spawn_errno == ENOENT) {
        sj_free(error);
        error = sj_str("apt-get absent : système sans apt (conteneur ?)");
    } else if (r->spawn_errno) {
        ge_ds m = {0};
        ge_ds_cat(&m, "apt-get : ");
        sm_io_text(&m, r->spawn_errno);
        sj_free(error);
        error = sj_str(m.s ? m.s : "");
        ge_ds_free(&m);
    } else if (r->timed_out) {
        sj_free(error);
        error = sj_str("apt-get -s : pas de réponse en 2 min");
    } else if (r->success) {
        ge_ds lossy = {0};
        st_utf8_lossy(&lossy, r->out.s ? r->out.s : "", r->out.len);
        char **v;
        size_t n;
        if (st_os_parse_simulation(lossy.s ? lossy.s : "", lossy.len, &v, &n)) {
            sj_free(count);
            count = sj_u64(n);
            for (size_t i = 0; ok && i < n && i < 100; i++) {
                sj *pair = sj_arr();
                ok = pair && sj_push(pair, sj_str(v[2 * i])) && sj_push(pair, sj_str(v[2 * i + 1])) &&
                     sj_push(pk, pair);
            }
        } else
            ok = false;
        for (size_t i = 0; v && i < 2 * n; i++) free(v[i]);
        free(v);
        ge_ds_free(&lossy);
    } else {
        /* String::from_utf8_lossy(stderr).lines().last() */
        ge_ds lossy = {0}, m = {0};
        st_utf8_lossy(&lossy, r->err.s ? r->err.s : "", r->err.len);
        ge_lines it;
        ge_lines_init(&it, lossy.s ? lossy.s : "", lossy.len);
        ge_sv line, last = ge_sv_of("échec", strlen("échec"));
        while (ge_lines_next(&it, &line)) last = line;
        ge_ds_cat(&m, "apt-get -s : ");
        ge_ds_sv(&m, last);
        sj_free(error);
        error = sj_str(m.s ? m.s : "");
        ge_ds_free(&m);
        ge_ds_free(&lossy);
    }
    ok = ok && sj_set(o, "count", count) && sj_set(o, "packages", pk) &&
         sj_set(o, "checked_unix", sj_i64(q->checked_unix)) && sj_set(o, "error", error) &&
         sj_set(o, "lists_unix", q->has_lists ? sj_i64(q->lists_unix) : sj_null());
    if (!ok) {
        sj_free(o);
        o = nullptr;
    } else {
        static bool registered;
        if (!registered) registered = atexit(cache_free) == 0;
        sj_free(CACHE.json);
        CACHE.json = sj_clone(o);
        CACHE.has = CACHE.json != nullptr;
        clock_gettime(CLOCK_MONOTONIC, &CACHE.at);
        CACHE.checked_unix = q->checked_unix;
    }
    rend(q, o);
}

void st_os_pending(struct event_base *base, bool has_fresh_after, int64_t fresh_after, st_os_pending_cb cb, void *arg)
{
    if (CACHE.has) {
        if (elapsed_ms(&CACHE.at) < PENDING_TTL_MS && !perime(CACHE.checked_unix, has_fresh_after, fresh_after)) {
            cb(arg, sj_clone(CACHE.json));
            return;
        }
    }
    attente *w = calloc(1, sizeof *w);
    pend_t *q = EN_COURS || !w ? nullptr : calloc(1, sizeof *q);
    if (!w || (!q && !EN_COURS)) {
        free(w);
        cb(arg, nullptr);
        return;
    }
    *w = (attente){.cb = cb, .arg = arg, .has_fresh_after = has_fresh_after, .fresh_after = fresh_after};
    if (!q) {
        attente **p = &EN_COURS->l;
        while (*p) p = &(*p)->next;
        w->jointe = true;
        *p = w;
        return;
    }
    q->base = base;
    q->l = w;
    q->checked_unix = (int64_t)time(nullptr);
    const char *paths[] = {"/var/lib/apt/periodic/update-success-stamp", "/var/lib/apt/lists/partial",
                           "/var/lib/apt/lists"};
    for (size_t i = 0; i < 3; i++) {
        int64_t t;
        if (stamp(paths[i], &t) && (!q->has_lists || t > q->lists_unix)) {
            q->has_lists = true;
            q->lists_unix = t;
        }
    }
    static const char *const ARGV[] = {"apt-get", "-s", "-o", "Debug::NoLocking=1", "upgrade", "--with-new-pkgs",
                                       nullptr};
    EN_COURS = q; /* avant : apt-get absent rend sa réponse pendant l'appel */
    if (!sm_proc_run(base, ARGV, true, 120, pending_done, q)) rend(q, nullptr);
}
