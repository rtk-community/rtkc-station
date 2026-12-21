/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de system.rs et de storage_inventory.rs / storage_control.rs (voir
 * oracle-station-diag/src/m_system.rs). */
#include "sd_th.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "station/st_reports.h"
#include "station/st_storage.h"
#include "station/st_system.h"

static bool h_logs(tr_t *in, sb_t *out)
{
    st_log_clear();
    uint64_t n = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; k < n; k++) {
        const char *at = th_str(in);
        size_t ln;
        const char *lv0 = nullptr;
        if (!tr_tok(in, &lv0, &ln)) return false;
        char lv[16] = {0};
        memcpy(lv, lv0, ln < 15 ? ln : 15);
        const char *tg = th_str(in), *m = th_str(in);
        if (ok) ok = st_log_push(at, lv, tg, m);
    }
    uint64_t nq = tr_u(in);
    for (uint64_t k = 0; ok && k < nq; k++) {
        uint64_t nn = tr_u(in);
        const char *lv = th_str(in);
        size_t qn;
        const char *q = th_bytes(in, &qn);
        sj *v = st_logs((size_t)nn, lv, q, qn);
        if (!v) return false;
        sd_json(out, v);
        sj_free(v);
    }
    ge_ds t = {0};
    st_logs_text(&t);
    sb_x(out, t.s ? t.s : "", t.len);
    ge_ds_free(&t);
    st_log_clear();
    return ok;
}

static bool h_lower(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    ge_ds d = {0};
    st_str_lower_full(&d, s, n);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    return true;
}

static void base_dir(char *out, size_t cap, const char *nom)
{
    snprintf(out, cap, "/tmp/essai-0/sd-c-%d/%s", (int)getpid(), nom);
}

static void rm_rf(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char q[4096];
                snprintf(q, sizeof q, "%s/%s", p, e->d_name);
                rm_rf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}

static void mkdir_p(const char *p)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(b, 0755);
            *s = '/';
        }
    mkdir(b, 0755);
}

static bool h_power(tr_t *in, sb_t *out)
{
    size_t n;
    const char *w = th_bytes(in, &n);
    char d[512];
    base_dir(d, sizeof d, "power");
    ge_ds e = {0};
    if (st_request_power(d, w, n, nullptr, &e))
        sb_tok(out, "ok");
    else {
        sb_tok(out, "err");
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    rm_rf(d);
    return true;
}

static bool h_watchdog(tr_t *in, sb_t *out)
{
    const char *s = sd_opt_str(in), *u = sd_opt_str(in);
    if (s)
        setenv("NOTIFY_SOCKET", s, 1);
    else
        unsetenv("NOTIFY_SOCKET");
    if (u)
        setenv("WATCHDOG_USEC", u, 1);
    else
        unsetenv("WATCHDOG_USEC");
    sj *v = st_watchdog_info();
    unsetenv("NOTIFY_SOCKET");
    unsetenv("WATCHDOG_USEC");
    if (!v) return false;
    sd_json(out, v);
    sj_free(v);
    return true;
}

static bool h_notify(tr_t *in, sb_t *out)
{
    bool abs = tr_b(in);
    const char *state = th_str(in);
    static int k;
    char name[128], path[256];
    snprintf(name, sizeof name, "sd-c-notify-%d-%d", (int)getpid(), k++);
    snprintf(path, sizeof path, "/tmp/%s", name);
    unlink(path);
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    socklen_t len;
    if (abs) {
        memcpy(a.sun_path + 1, name, strlen(name));
        len = (socklen_t)(sizeof(sa_family_t) + 1 + strlen(name));
    } else {
        memcpy(a.sun_path, path, strlen(path));
        len = sizeof a;
    }
    if (s < 0 || bind(s, (struct sockaddr *)&a, len) != 0) return false;
    struct timeval tv = {2, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char env[300];
    snprintf(env, sizeof env, "%s%s", abs ? "@" : "", abs ? name : path);
    setenv("NOTIFY_SOCKET", env, 1);
    st_sd_notify(state);
    unsetenv("NOTIFY_SOCKET");
    char buf[256];
    ssize_t r = recv(s, buf, sizeof buf, 0);
    if (r >= 0)
        sb_x(out, buf, (size_t)r);
    else
        sb_none(out);
    close(s);
    unlink(path);
    return true;
}

static bool h_info(tr_t *in, sb_t *out)
{
    char base[512], state[600], bin[700];
    base_dir(base, sizeof base, "info");
    rm_rf(base);
    snprintf(state, sizeof state, "%s/etat", base);
    snprintf(bin, sizeof bin, "%s/bin", state);
    mkdir_p(state);
    bool with_bin = tr_b(in);
    if (with_bin) {
        mkdir_p(bin);
        uint64_t n = tr_u(in);
        for (uint64_t k = 0; k < n; k++) {
            char p[1024];
            snprintf(p, sizeof p, "%s/%s", bin, th_str(in));
            mkdir_p(p);
        }
        if (tr_b(in)) {
            char p[1024];
            snprintf(p, sizeof p, "%s/fichier", bin);
            FILE *f = fopen(p, "w");
            if (f) {
                fputs("x", f);
                fclose(f);
            }
        }
        uint64_t nl = tr_u(in);
        for (uint64_t k = 0; k < nl; k++) {
            const char *nm = th_str(in), *t = th_str(in);
            char p[1024];
            snprintf(p, sizeof p, "%s/%s", bin, nm);
            if (symlink(t, p) != 0) return false;
        }
    }
    int64_t started = tr_i(in);
    bool inv = tr_b(in), master = tr_b(in);
    const char *cfgp = th_str(in);
    if (inv)
        setenv("INVOCATION_ID", "abc", 1);
    else
        unsetenv("INVOCATION_ID");
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    st_system_ctx c = {.state_dir = state,
                       .config_path = cfgp,
                       .edition_code = master ? "master" : "station",
                       .edition_name = master ? "Station de RTK Community Master" : "Station de RTK Community",
                       .version = ST_STATION_VERSION,
                       .started_ms = started,
                       .now_ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000,
                       .last_restart = nullptr};
    sj *v = st_system_info(&c);
    unsetenv("INVOCATION_ID");
    rm_rf(base);
    if (!v) return false;
    static const char *const MASK[] = {"pid", "executable", "uptime_s"};
    for (int k = 0; k < 3; k++)
        if (sj_get(v, MASK[k])) (void)sj_set(v, MASK[k], sj_str("<masqué>"));
    (void)sj_set(v, "state_dir", sj_str("<etat>"));
    sd_json(out, v);
    sj_free(v);
    return true;
}

static void masque_capacites(sj *v)
{
    sj *ds = sj_get_mut(v, "disks");
    for (size_t k = 0; k < sj_len(ds); k++) {
        sj *vs = sj_get_mut((sj *)sj_at(ds, k), "volumes");
        for (size_t j = 0; j < sj_len(vs); j++) {
            sj *x = (sj *)sj_at(vs, j);
            static const char *const K[] = {"total_bytes", "free_bytes", "used_pct"};
            for (int m = 0; m < 3; m++)
                if (!sj_is_null(sj_get(x, K[m]))) (void)sj_set(x, K[m], sj_str("<mesure>"));
        }
    }
}

/* Dossier du cas sd_storage : SD_STOCKAGE_DOSSIER, petit tmpfs neuf monté par
 * station-diag/tests/mesure-fixe.sh. La place libre mesurée (statvfs) et donc l'alerte ne dépendent
 * alors que de l'arbre de l'essai, pas du disque de la machine. Sans lui, le cas échoue. */
static bool h_storage(tr_t *in, sb_t *out)
{
    const char *dossier = getenv("SD_STOCKAGE_DOSSIER");
    if (!dossier || !*dossier) {
        fprintf(stderr, "sd_storage : SD_STOCKAGE_DOSSIER absent (lancer par station-diag/tests/mesure-fixe.sh)\n");
        return false;
    }
    char base[512];
    int nb = snprintf(base, sizeof base, "%s/sd-c-%d", dossier, (int)getpid());
    if (nb < 0 || (size_t)nb >= sizeof base) return false;
    rm_rf(base);
    mkdir_p(base);
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        const char *p = th_str(in);
        size_t bn;
        const char *b = th_bytes(in, &bn);
        char f[2048];
        snprintf(f, sizeof f, "%s/%s", base, p);
        size_t fl = strlen(f);
        if (fl && f[fl - 1] == '/') {
            mkdir_p(f);
            continue;
        }
        char *sl = strrchr(f, '/');
        *sl = 0;
        mkdir_p(f);
        *sl = '/';
        FILE *fp = fopen(f, "wb");
        if (!fp) return false;
        if (bn) fwrite(b, 1, bn, fp);
        fclose(fp);
    }
    uint64_t nl = tr_u(in);
    for (uint64_t k = 0; k < nl; k++) {
        const char *l = th_str(in), *t = th_str(in);
        char f[2048];
        snprintf(f, sizeof f, "%s/%s", base, l);
        char *sl = strrchr(f, '/');
        *sl = 0;
        mkdir_p(f);
        *sl = '/';
        if (symlink(t, f) != 0) return false;
    }
    bool absent = tr_b(in);
    char sys[600], mounts[600], root[600];
    snprintf(sys, sizeof sys, "%s/%s", base, absent ? "absent" : "sys");
    snprintf(mounts, sizeof mounts, "%s/mounts", base);
    snprintf(root, sizeof root, "%s/root", base);
    static const st_storage_path IMP[] = {{"state", "/state"},        {"archives", "/archives"},
                                          {"missing", "/missing"},    {"recordings", "data/rec"},
                                          {"configuration", "/"},     {"boucle", "/boucle"},
                                          {"double", "//ssd//archive/."}};
    sj *v = st_storage_collect(sys, mounts, root, IMP, sizeof IMP / sizeof IMP[0]);
    rm_rf(base);
    if (!v) return false;
    masque_capacites(v);
    sd_json(out, v);
    sj_free(v);
    return true;
}

static bool h_smart(tr_t *in, sb_t *out)
{
    size_t n;
    const char *b = th_bytes(in, &n);
    int64_t code = tr_i(in);
    sb_tok(out, st_smart_health(b, n, (int)code));
    return true;
}

/* `Command` lue comme serde (champs facultatifs : absents ou null → None). */
static bool cmd_of(const sj *v, st_storage_cmd *c)
{
    *c = (st_storage_cmd){0};
    const char *s;
    size_t n;
    if (!sj_as_str(sj_get(v, "command"), &s, &n)) return false;
    c->command = st_strndup(s, n);
    const sj *x;
    if ((x = sj_get(v, "dataset")) && !sj_is_null(x) && sj_as_str(x, &s, &n)) {
        c->has_dataset = true;
        c->dataset = st_strndup(s, n);
    }
    if ((x = sj_get(v, "target")) && !sj_is_null(x) && sj_as_str(x, &s, &n)) {
        c->has_target = true;
        c->target = st_strndup(s, n);
    }
    if ((x = sj_get(v, "plan_token")) && !sj_is_null(x) && sj_as_str(x, &s, &n)) {
        c->has_plan_token = true;
        c->plan_token = st_strndup(s, n);
    }
    if ((x = sj_get(v, "confirmed")) && !sj_is_null(x) && sj_as_bool(x, &c->confirmed)) c->has_confirmed = true;
    return true;
}

static bool h_storage_cmd(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    sj *v = sj_parse(s, n);
    st_storage_cmd c;
    bool ok = v && cmd_of(v, &c);
    sj_free(v);
    if (!ok) return false;
    sj *b = st_storage_cmd_body(&c);
    if (b)
        sd_json(out, b);
    else
        sb_none(out);
    sj_free(b);
    st_storage_cmd_free(&c);
    return true;
}

static bool h_storage_reply(tr_t *in, sb_t *out)
{
    const char *cmd = th_str(in);
    size_t n;
    const char *s = th_bytes(in, &n);
    sj *v = sj_parse(s, n);
    if (!v) return false;
    sj *r = st_storage_safe_reply(cmd, v);
    if (r)
        sd_json(out, r);
    else
        sb_none(out);
    sj_free(r);
    sj_free(v);
    return true;
}

static void serde_out(sb_t *out, int st, const ge_ds *m)
{
    sb_u(out, (uint64_t)st);
    sb_x(out, m->s ? m->s : "", m->len);
}

static bool h_serde_action(tr_t *in, sb_t *out)
{
    size_t n;
    const char *b = th_bytes(in, &n);
    sf_value v[1];
    ge_ds m = {0};
    int st = st_serde_struct(b, n, "ActionOnly", ST_ACTION_ONLY, 1, v, &m);
    if (st < 0) return false;
    if (st == 0) {
        sb_u(out, 0);
        sb_x(out, v[0].present && v[0].s ? v[0].s : "", v[0].present ? v[0].sn : 0);
        st_serde_values_free(v, 1);
    } else {
        serde_out(out, st, &m);
    }
    ge_ds_free(&m);
    return true;
}

static void opt_out(sb_t *out, const sf_value *v)
{
    if (v->present && !v->is_null)
        sb_x(out, v->s, v->sn);
    else
        sb_none(out);
}

static bool h_serde_storage(tr_t *in, sb_t *out)
{
    size_t n;
    const char *b = th_bytes(in, &n);
    sf_value v[2];
    ge_ds m = {0};
    int st = st_serde_struct_nested(b, n, "StorageAction", ST_STORAGE_ACTION, 2, true, ST_STORAGE_NEST, 1, v, &m);
    if (st < 0) return false;
    if (st == 0) {
        const sf_value *r = v[1].sub;
        sb_u(out, 0);
        sb_x(out, r[0].s, r[0].sn);
        opt_out(out, &r[1]);
        opt_out(out, &r[2]);
        opt_out(out, &r[3]);
        sb_ob(out, r[4].present && !r[4].is_null, r[4].b);
        st_serde_values_free(v, 2);
    } else {
        serde_out(out, st, &m);
    }
    ge_ds_free(&m);
    return true;
}

const handler_t SYSTEM_HANDLERS[] = {
    {"sd_serde_action", h_serde_action},
    {"sd_serde_storage", h_serde_storage},
    {"sd_logs", h_logs},
    {"sd_lower", h_lower},
    {"sd_power", h_power},
    {"sd_watchdog", h_watchdog},
    {"sd_notify", h_notify},
    {"sd_info", h_info},
    {"sd_storage", h_storage},
    {"sd_smart", h_smart},
    {"sd_storage_cmd", h_storage_cmd},
    {"sd_storage_reply", h_storage_reply},
    {nullptr, nullptr},
};
