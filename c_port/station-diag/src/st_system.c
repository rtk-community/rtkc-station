/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/system.rs. Voir st_system.h. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE /* sockaddr_un abstrait, readlink */
#include "station/st_system.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_advice.h"
#include "station/st_redact.h"
#include "station/st_unicode.h"
#include "sd_util.h"
#include "st_casse_tables.h"
#include "../../station/src/st_util.h"

/* ---- to_lowercase (sigma final) ---------------------------------------------------------- */
static uint8_t casse(uint32_t cp)
{
    size_t lo = 0, hi = sizeof ST_CASSE / sizeof ST_CASSE[0];
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (cp < ST_CASSE[m].lo)
            hi = m;
        else if (cp > ST_CASSE[m].hi)
            lo = m + 1;
        else
            return ST_CASSE[m].k;
    }
    return 0;
}

/* `case_ignorable_then_cased` vers l'arrière (depuis l'octet `i`, exclu) ou vers l'avant. */
static bool before_cased(const char *s, size_t i)
{
    while (i > 0) {
        size_t j = i - 1;
        while (j > 0 && ((unsigned char)s[j] & 0xC0) == 0x80) j--;
        uint32_t cp;
        if (!gc_utf8_decode((const uint8_t *)s + j, i - j, &cp)) return false;
        uint8_t k = casse(cp);
        if (k != 1) return k == 2;
        i = j;
    }
    return false;
}

static bool after_cased(const char *s, size_t n, size_t i)
{
    while (i < n) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (!w) return false;
        uint8_t k = casse(cp);
        if (k != 1) return k == 2;
        i += w;
    }
    return false;
}

void st_str_lower_full(ge_ds *d, const char *s, size_t n)
{
    ge_ds_catn(d, "", 0);
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (!w) {
            ge_ds_ch(d, s[i]);
            i++;
            continue;
        }
        if (cp == 0x3A3) {
            bool fin = before_cased(s, i) && !after_cased(s, n, i + w);
            ge_ds_cat(d, fin ? "ς" : "σ");
        } else {
            uint32_t out[3];
            size_t k = st_char_lower(cp, out);
            for (size_t j = 0; j < k; j++) ge_ds_cp(d, out[j]);
        }
        i += w;
    }
}

/* ---- Journal ----------------------------------------------------------------------------- */
typedef struct {
    char *at_utc, *level, *target, *message;
} ev_t;

static struct {
    ev_t v[ST_LOG_MAX];
    size_t head, n;
} LOGS;

static void ev_free(ev_t *e)
{
    free(e->at_utc);
    free(e->level);
    free(e->target);
    free(e->message);
    *e = (ev_t){0};
}

static void dirs_free(void);
static bool DIRS_SET;

void st_log_clear(void)
{
    for (size_t k = 0; k < LOGS.n; k++) ev_free(&LOGS.v[(LOGS.head + k) % ST_LOG_MAX]);
    LOGS.head = LOGS.n = 0;
    dirs_free();
    DIRS_SET = false;
}

static void now_millis(ge_ds *d)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    (void)sd_date(d, (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, SD_RFC3339_MILLIS);
}

bool st_log_push(const char *at_utc, const char *level, const char *target, const char *message)
{
    ev_t e = {0};
    ge_ds at = {0};
    if (at_utc)
        ge_ds_cat(&at, at_utc);
    else
        now_millis(&at);
    e.at_utc = st_ds_take(&at);
    e.level = st_strdup(level);
    e.target = st_strdup(target);
    e.message = st_system_redact(message, strlen(message), nullptr);
    if (!e.at_utc || !e.level || !e.target || !e.message) {
        ev_free(&e);
        return false;
    }
    if (LOGS.n >= ST_LOG_MAX) {
        ev_free(&LOGS.v[LOGS.head]);
        LOGS.head = (LOGS.head + 1) % ST_LOG_MAX;
        LOGS.n--;
    }
    LOGS.v[(LOGS.head + LOGS.n) % ST_LOG_MAX] = e;
    LOGS.n++;
    return true;
}

/* Filtre (sous-ensemble d'`EnvFilter`) : directives `niveau` et `cible=niveau`. */
typedef struct {
    char *target; /* nullptr : directive par défaut */
    int level;    /* 0 off, 1 error, 2 warn, 3 info, 4 debug, 5 trace */
} directive;
static directive *DIRS;
static size_t NDIRS;

static int level_num(const char *s, size_t n)
{
    static const char *const N[] = {"off", "error", "warn", "info", "debug", "trace"};
    for (int k = 0; k < 6; k++)
        if (strlen(N[k]) == n && ge_sv_eq_ignore_ascii_case(ge_sv_of(s, n), ge_sv_cstr(N[k]))) return k;
    if (n == 1 && s[0] >= '0' && s[0] <= '5') return s[0] - '0';
    return -1;
}

static void dirs_free(void)
{
    for (size_t k = 0; k < NDIRS; k++) free(DIRS[k].target);
    free(DIRS);
    DIRS = nullptr;
    NDIRS = 0;
}

static bool parse_filter(const char *s)
{
    dirs_free();
    size_t n = strlen(s), a = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && s[i] != ',') continue;
        ge_sv d = ge_sv_trim(ge_sv_of(s + a, i - a));
        a = i + 1;
        if (!d.n) continue;
        const char *eq = memchr(d.p, '=', d.n);
        directive x = {0};
        if (eq) {
            ge_sv t = ge_sv_of(d.p, (size_t)(eq - d.p)), l = ge_sv_of(eq + 1, d.n - t.n - 1);
            x.level = level_num(l.p, l.n);
            if (x.level < 0 || !t.n) return false;
            x.target = st_strndup(t.p, t.n);
        } else {
            x.level = level_num(d.p, d.n);
            if (x.level < 0) {
                /* une cible seule : tout niveau pour elle */
                x.level = 5;
                x.target = st_strndup(d.p, d.n);
            }
        }
        directive *nv = realloc(DIRS, (NDIRS + 1) * sizeof *nv);
        if (!nv) {
            free(x.target);
            return false;
        }
        DIRS = nv;
        DIRS[NDIRS++] = x;
    }
    return true;
}

void st_log_init(void)
{
    const char *e = getenv("RUST_LOG");
    if (!e || !parse_filter(e)) (void)parse_filter("info");
    DIRS_SET = true;
}

bool st_log_enabled(const char *level, const char *target)
{
    if (!DIRS_SET) st_log_init();
    int l = level_num(level, strlen(level));
    const directive *best = nullptr;
    size_t best_len = 0;
    for (size_t k = 0; k < NDIRS; k++) {
        const directive *d = &DIRS[k];
        if (!d->target) {
            if (!best) best = d;
            continue;
        }
        size_t tl = strlen(d->target);
        if (strncmp(target, d->target, tl) == 0 && (!best || !best->target || tl >= best_len)) {
            best = d;
            best_len = tl;
        }
    }
    return best && l >= 1 && l <= best->level;
}

void st_log(const char *level, const char *target, const char *fmt, ...)
{
    if (!st_log_enabled(level, target)) return;
    va_list ap;
    va_start(ap, fmt);
    char *msg = nullptr;
    if (vasprintf(&msg, fmt, ap) < 0) msg = nullptr;
    va_end(ap);
    if (!msg) return;
    char lv[8] = {0};
    for (size_t k = 0; k < 7 && level[k]; k++) lv[k] = (char)toupper((unsigned char)level[k]);
    fprintf(stderr, "%5s %s: %s\n", lv, target, msg);
    (void)st_log_push(nullptr, level, target, msg);
    free(msg);
}

static int rank(const char *l)
{
    return !strcmp(l, "error") ? 4 : !strcmp(l, "warn") ? 3 : !strcmp(l, "info") ? 2 : !strcmp(l, "debug") ? 1 : 0;
}

static bool has_lower(const char *s, const char *needle, size_t nn)
{
    ge_ds l = {0};
    st_str_lower_full(&l, s, strlen(s));
    bool r = ge_sv_of(l.s, l.len).n >= nn && memmem(l.s, l.len, needle, nn) != nullptr;
    ge_ds_free(&l);
    return r;
}

sj *st_logs(size_t n, const char *min_level, const char *contains, size_t contains_len)
{
    int min = rank(min_level);
    ge_ds needle = {0};
    st_str_lower_full(&needle, contains, contains_len);
    size_t *keep = malloc((LOGS.n + 1) * sizeof *keep), nk = 0;
    sj *a = sj_arr();
    if (!keep || !a) {
        free(keep);
        sj_free(a);
        ge_ds_free(&needle);
        return nullptr;
    }
    for (size_t k = 0; k < LOGS.n; k++) {
        const ev_t *e = &LOGS.v[(LOGS.head + k) % ST_LOG_MAX];
        if (rank(e->level) < min) continue;
        if (needle.len && !has_lower(e->message, needle.s, needle.len) && !has_lower(e->target, needle.s, needle.len))
            continue;
        keep[nk++] = k;
    }
    size_t skip = nk > n ? nk - n : 0;
    bool ok = true;
    for (size_t j = skip; ok && j < nk; j++) {
        const ev_t *e = &LOGS.v[(LOGS.head + keep[j]) % ST_LOG_MAX];
        sj *o = sj_obj();
        ok = o && sj_set(o, "at_utc", sj_str(e->at_utc)) && sj_set(o, "level", sj_str(e->level)) &&
             sj_set(o, "target", sj_str(e->target)) && sj_set(o, "message", sj_str(e->message)) && sj_push(a, o);
        if (!ok) sj_free(o);
    }
    free(keep);
    ge_ds_free(&needle);
    if (!ok) {
        sj_free(a);
        return nullptr;
    }
    return a;
}

void st_logs_text(ge_ds *d)
{
    ge_ds_catn(d, "", 0);
    for (size_t k = 0; k < LOGS.n; k++) {
        const ev_t *e = &LOGS.v[(LOGS.head + k) % ST_LOG_MAX];
        ge_ds up = {0};
        st_str_upper(&up, e->level, strlen(e->level));
        ge_ds_cat(d, e->at_utc);
        ge_ds_ch(d, ' ');
        ge_ds_pad(d, ge_sv_of(up.s ? up.s : "", up.len), 5, false, SIZE_MAX);
        ge_ds_ch(d, ' ');
        ge_ds_cat(d, e->target);
        ge_ds_ch(d, ' ');
        ge_ds_cat(d, e->message);
        ge_ds_ch(d, '\n');
        ge_ds_free(&up);
    }
}

/* ---- Machine ----------------------------------------------------------------------------- */
bool st_unite_installee(const char *nouveau, const char *ancien)
{
    struct stat st;
    return stat(nouveau, &st) == 0 || (ancien && stat(ancien, &st) == 0);
}

bool st_power_helper_installed(const char *path)
{
    if (path) return st_unite_installee(path, nullptr);
    return st_unite_installee(ST_POWER_HELPER_PATH, ST_POWER_HELPER_PATH_ANCIEN);
}

/* `std::io::Error` affiché : « texte (os error N) ». */
static void io_err(ge_ds *e, int no) { st_ds_printf(e, "%s (os error %d)", strerror(no), no); }

static int mkdir_all(const char *p) { return sd_create_dir_all(p); }

bool st_request_power(const char *state_dir, const char *what, size_t what_len, const char *helper, ge_ds *err)
{
    bool reboot = what_len == 6 && !memcmp(what, "reboot", 6), off = what_len == 8 && !memcmp(what, "poweroff", 8);
    if (!reboot && !off) {
        ge_ds_cat(err, "demande inconnue : ");
        ge_ds_catn(err, what, what_len);
        return false;
    }
    if (!st_power_helper_installed(helper)) {
        ge_ds_cat(err, "service système rtkc-station-power absent (relancez install.sh pour l'installer)");
        return false;
    }
    ge_ds d = {0}, tmp = {0}, fin = {0};
    sd_join(&d, state_dir, "power");
    int r = mkdir_all(d.s);
    bool ok = r == 0;
    if (!ok) io_err(err, r);
    if (ok) {
        sd_join(&tmp, d.s, "request.tmp");
        sd_join(&fin, d.s, "request");
        FILE *f = fopen(tmp.s, "wb");
        if (!f || fwrite(what, 1, what_len, f) != what_len) {
            io_err(err, errno);
            ok = false;
        }
        if (f && fclose(f) != 0 && ok) {
            io_err(err, errno);
            ok = false;
        }
        if (ok && rename(tmp.s, fin.s) != 0) {
            io_err(err, errno);
            ok = false;
        }
    }
    ge_ds_free(&d);
    ge_ds_free(&tmp);
    ge_ds_free(&fin);
    return ok;
}

/* ---- Page Système ------------------------------------------------------------------------ */
/* `std::env::var(k)` : nullptr si absente ou non UTF-8. */
static const char *env_utf8(const char *k)
{
    const char *v = getenv(k);
    return v && ge_utf8_valid(v, strlen(v)) ? v : nullptr;
}

sj *st_watchdog_info(void)
{
    sj *o = sj_obj();
    const char *u = env_utf8("WATCHDOG_USEC");
    uint64_t usec;
    bool has = u && ge_parse_uint(ge_sv_cstr(u), UINT64_MAX, &usec);
    if (o && sj_set(o, "notify_socket", sj_bool(getenv("NOTIFY_SOCKET") != nullptr)) &&
        sj_set(o, "timeout_s", has ? sj_u64(usec / 1000000) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

/* `read_link_name(p)`. */
static sj *link_name(const char *p)
{
    char buf[4096];
    ssize_t n = readlink(p, buf, sizeof buf - 1);
    if (n < 0) return sj_null();
    buf[n] = 0;
    sj *f = st_json_file_name(buf);
    if (!f || sj_is_null(f)) return f;
    const char *s;
    size_t sn;
    (void)sj_as_str(f, &s, &sn);
    ge_ds l = {0};
    sd_lossy(&l, s, sn);
    sj_free(f);
    sj *r = sj_strn(l.s, l.len);
    ge_ds_free(&l);
    return r;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static sj *installed(const char *bin)
{
    sj *a = sj_arr();
    DIR *d = opendir(bin);
    if (!d) return a;
    char **v = nullptr;
    size_t n = 0;
    struct dirent *e;
    bool ok = a != nullptr;
    while (ok && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ge_ds p = {0};
        sd_join(&p, bin, e->d_name);
        struct stat st, lst;
        bool dir = stat(p.s, &st) == 0 && S_ISDIR(st.st_mode);
        bool link = lstat(p.s, &lst) == 0 && S_ISLNK(lst.st_mode);
        ge_ds_free(&p);
        if (!dir || link) continue;
        ge_ds nm = {0};
        sd_lossy(&nm, e->d_name, strlen(e->d_name));
        if (!strcmp(nm.s, "history")) {
            ge_ds_free(&nm);
            continue;
        }
        char **nv = realloc(v, (n + 1) * sizeof *nv);
        if (!nv) {
            ge_ds_free(&nm);
            ok = false;
            break;
        }
        v = nv;
        v[n++] = st_ds_take(&nm);
    }
    closedir(d);
    if (n > 1) qsort(v, n, sizeof *v, cmp_str);
    for (size_t k = 0; k < n; k++) {
        if (ok && !sj_push(a, sj_str(v[k] ? v[k] : ""))) ok = false;
        free(v[k]);
    }
    free(v);
    if (!ok) {
        sj_free(a);
        return nullptr;
    }
    return a;
}

static sj *os_name(void)
{
    char *s = sd_read_utf8("/etc/os-release", 1 << 20, nullptr);
    sj *r = nullptr;
    if (s) {
        ge_lines it;
        ge_lines_init(&it, s, strlen(s));
        ge_sv l;
        while (ge_lines_next(&it, &l)) {
            if (l.n >= 12 && !memcmp(l.p, "PRETTY_NAME=", 12)) {
                ge_sv v = ge_sv_of(l.p + 12, l.n - 12);
                while (v.n && v.p[0] == '"') v.p++, v.n--;
                while (v.n && v.p[v.n - 1] == '"') v.n--;
                r = sj_strn(v.p, v.n);
                break;
            }
        }
        free(s);
    }
    return r ? r : sj_str("");
}

sj *st_system_info(const st_system_ctx *c)
{
    ge_ds bin = {0}, cur = {0}, prev = {0}, exe = {0}, start = {0};
    sd_join(&bin, c->state_dir, "bin");
    sd_join(&cur, bin.s, "current");
    sd_join(&prev, bin.s, "previous");
    char buf[4096];
    ssize_t xn = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (xn >= 0) sd_lossy(&exe, buf, (size_t)xn);
    const char *sup = getenv("INVOCATION_ID") ? "systemd" : "lancée à la main";
    struct stat st;
    if (!getenv("INVOCATION_ID") && (stat("/.dockerenv", &st) == 0 || stat("/run/.containerenv", &st) == 0))
        sup = "conteneur";
    bool has_start = sd_date(&start, c->started_ms, SD_RFC3339_SECS);
    int64_t up = c->now_ms - c->started_ms;
    if (up < 0) up = 0;
    sj *o = sj_obj(), *ab = sj_obj();
    bool ok = o && ab && sj_set(ab, "current", link_name(cur.s)) && sj_set(ab, "previous", link_name(prev.s)) &&
              sj_set(ab, "installed", installed(bin.s));
    ok = ok && sj_set(o, "version", sj_str(c->version)) && sj_set(o, "edition", sj_str(c->edition_code)) &&
         sj_set(o, "edition_name", sj_str(c->edition_name)) &&
         sj_set(o, "executable", xn >= 0 ? sj_strn(exe.s, exe.len) : sj_null()) &&
         sj_set(o, "config", sj_str(c->config_path)) && sj_set(o, "state_dir", sj_str(c->state_dir)) &&
         sj_set(o, "os", os_name()) && sj_set(o, "supervisor", sj_str(sup)) &&
         sj_set(o, "pid", sj_u64((uint64_t)getpid())) &&
         sj_set(o, "started_at_utc", has_start ? sj_strn(start.s, start.len) : sj_null()) && sj_set(o, "ab", ab);
    if (!ok) sj_free(ab);
    ok = ok && sj_set(o, "power_helper", sj_bool(st_power_helper_installed(nullptr))) &&
         sj_set(o, "watchdog", st_watchdog_info()) && sj_set(o, "uptime_s", sj_i64(up / 1000)) &&
         sj_set(o, "last_restart", c->last_restart ? sj_clone(c->last_restart) : sj_null());
    ge_ds_free(&bin);
    ge_ds_free(&cur);
    ge_ds_free(&prev);
    ge_ds_free(&exe);
    ge_ds_free(&start);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ---- systemd ----------------------------------------------------------------------------- */
void st_notify_socket(const char *path, const char *state)
{
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    ge_ds p = {0};
    sd_lossy(&p, path, strlen(path));
    size_t n;
    socklen_t len;
    if (p.s[0] == '@') {
        /* socket abstrait : premier octet nul, longueur exacte */
        n = p.len < sizeof a.sun_path ? p.len : sizeof a.sun_path;
        a.sun_path[0] = 0;
        memcpy(a.sun_path + 1, p.s + 1, n - 1);
        len = (socklen_t)(sizeof(sa_family_t) + n);
    } else {
        if (p.len >= sizeof a.sun_path) {
            ge_ds_free(&p);
            close(fd);
            return;
        }
        memcpy(a.sun_path, p.s, p.len);
        len = (socklen_t)(sizeof(sa_family_t) + p.len + 1);
    }
    ssize_t w = sendto(fd, state, strlen(state), 0, (struct sockaddr *)&a, len);
    (void)w;
    ge_ds_free(&p);
    close(fd);
}

void st_sd_notify(const char *state)
{
    const char *p = getenv("NOTIFY_SOCKET");
    if (p) st_notify_socket(p, state);
}

struct st_keepalive {
    struct event *ev;
    char *path;
};

static void beat(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_keepalive *k = arg;
    st_notify_socket(k->path, "WATCHDOG=1");
}

st_keepalive *st_keepalive_start(struct event_base *base, const char *socket_path, int64_t every_ms)
{
    if (!socket_path) return nullptr;
    st_keepalive *k = calloc(1, sizeof *k);
    if (!k) return nullptr;
    k->path = st_strdup(socket_path);
    k->ev = event_new(base, -1, EV_PERSIST, beat, k);
    struct timeval tv = {(time_t)(every_ms / 1000), (suseconds_t)(every_ms % 1000 * 1000)};
    if (!k->path || !k->ev || event_add(k->ev, &tv)) {
        st_keepalive_stop(k);
        return nullptr;
    }
    /* `interval` : premier battement tout de suite. */
    beat(-1, 0, k);
    return k;
}

void st_keepalive_stop(st_keepalive *k)
{
    if (!k) return;
    if (k->ev) event_free(k->ev);
    free(k->path);
    free(k);
}
