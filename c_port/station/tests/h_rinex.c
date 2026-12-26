/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : rinex.rs, parties synchrones (voir oracle-station/src/m_rinex.rs). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <fcntl.h>
#include "st_rinex_repere.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "gc_test/harness.h"
#include "station/st_rinex.h"
#include "st_th.h"
#include "st_th_dir.h"

typedef struct {
    st_rinex_settings c;
    st_station_rewrite st;
} rd_settings;

static bool read_settings(tr_t *in, rd_settings *s, const char *dir)
{
    *s = (rd_settings){0};
    s->c.dir = dir;
    s->c.version = tr_f(in);
    s->c.period = tr_u(in) ? ST_RINEX_DAILY : ST_RINEX_HOURLY;
    s->c.interval_s = tr_f(in);
    s->c.gzip = tr_b(in);
    s->c.hatanaka = tr_b(in);
    s->c.keep_days = 30;
    if (!tr_none(in)) s->c.push = th_str(in);
    s->c.marker = th_str(in);
    if (tr_none(in)) return true;
    if (!tr_is(in, "st")) return false;
    char **f[3] = {&s->st.receiver, &s->st.antenna, &s->st.antenna_serial};
    for (int k = 0; k < 3; k++)
        if (!tr_none(in)) *f[k] = th_str(in);
    if (!tr_none(in)) {
        s->st.has_antenna_height = true;
        s->st.antenna_height_m = tr_f(in);
    }
    if (!tr_none(in)) {
        s->st.has_ecef = true;
        for (int k = 0; k < 3; k++) s->st.ecef[k] = tr_f(in);
    }
    s->c.station = &s->st;
    return true;
}

static void err_out(sb_t *out, const char *tag, int r, const ge_ds *e)
{
    sb_tok(out, tag);
    if (r == -3)
        sb_xs(out, "E-io");
    else
        sb_x(out, e->s ? e->s : "", e->len);
}

static void out_ds(sb_t *out, const ge_ds *d) { sb_x(out, d->s ? d->s : "", d->len); }

static bool h_names(tr_t *in, sb_t *out)
{
    rd_settings s;
    if (!read_settings(in, &s, "D")) return false;
    int64_t start = tr_i(in);
    bool nav = tr_b(in);
    ge_ds a = {0}, b = {0}, o = {0}, day = {0}, sp = {0}, d = {0}, f[2] = {{0}, {0}};
    st_rinex_file_names(s.c.marker, start, s.c.period, s.c.interval_s, &a, &b);
    st_rinex_obs_file_name(&s.c, start, &o);
    st_rinex_day_of(start, &day);
    st_rinex_spool_path(&s.c, start, &sp);
    out_ds(out, &a);
    out_ds(out, &b);
    out_ds(out, &o);
    out_ds(out, &day);
    out_ds(out, &sp);
    size_t n;
    st_rinex_published_files(&s.c, start, nav, &d, f, &n);
    out_ds(out, &d);
    sb_u(out, n);
    for (size_t k = 0; k < n; k++) out_ds(out, &f[k]);
    char *name = th_str(in), *dd = th_str(in);
    int64_t now = tr_i(in);
    int64_t rs;
    bool has = st_rinex_recovery_start(name, dd, now, s.c.period, &rs);
    sb_ou(out, has, (uint64_t)rs);
    double u = tr_f(in);
    sb_i(out, st_rinex_period_start(ge_epoch_from_unix_utc(u, nullptr), s.c.period));
    ge_ds *all[] = {&a, &b, &o, &day, &sp, &d, &f[0], &f[1]};
    bool oom = false;
    for (size_t k = 0; k < sizeof all / sizeof *all; k++) {
        oom |= all[k]->oom;
        ge_ds_free(all[k]);
    }
    return !oom;
}

static bool h_frames(tr_t *in, sb_t *out)
{
    size_t mb = tr_u(in), mf = tr_u(in);
    st_epoch_frames ef;
    st_epoch_frames_new(&ef, mb, mf);
    uint64_t n = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; k < n && ok; k++) {
        if (tr_is(in, "r")) {
            st_epoch_frames v;
            if (st_epoch_frames_rotate(&ef, &v)) {
                sb_u(out, v.n);
                for (size_t q = 0; q < v.n; q++) sb_x(out, v.frames[q].p, v.frames[q].n);
                st_epoch_frames_free(&v);
            } else {
                sb_none(out);
            }
        } else if (tr_is(in, "p")) {
            size_t fn;
            const char *f = th_bytes(in, &fn);
            bool oom;
            sb_b(out, st_epoch_frames_push(&ef, f, fn, &oom));
            if (oom) ok = false;
        } else {
            ok = false;
        }
    }
    sb_u(out, ef.bytes);
    sb_b(out, ef.valid);
    sb_u(out, ef.n);
    st_epoch_frames_free(&ef);
    return ok;
}

/* ---- Arborescence comparée ---------------------------------------------------------------- */
static bool ends(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !memcmp(s + a - b, suf, b);
}

/* Date des lignes de programme masquée (colonnes 41 à 60). */
static void masque(ge_ds *d, const char *p, size_t n, const st_station_rewrite *station)
{
    size_t i = 0;
    while (i <= n) {
        size_t j = i;
        while (j < n && p[j] != '\n') j++;
        size_t start = d->len;
        ge_ds_catn(d, p + i, j - i);
        size_t ln = j - i;
        if (!d->oom && ln>=79 && !memcmp(p+i+60,"APPROX POSITION XYZ",19) &&
            !ground_line(station,d->s+start)) {
            ge_ds_cat(d,"!coordonnées du repère incorrectes");
        }
        static const char *labels[2] = {"PGM / RUN BY / DATE", "CRINEX PROG / DATE"};
        for (int k = 0; k < 2 && !d->oom; k++) {
            size_t ll = strlen(labels[k]);
            if (ln >= 60 && ln >= ll && !memcmp(d->s + start + ln - ll, labels[k], ll)) {
                memset(d->s + start + 40, '#', 20);
                break;
            }
        }
        if (j < n) ge_ds_ch(d, '\n');
        if (j >= n) break;
        i = j + 1;
    }
}

static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        *n = 0;
        return nullptr;
    }
    ge_ds t = {0};
    char buf[65536];
    size_t m;
    while ((m = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&t, buf, m);
    fclose(f);
    *n = t.len;
    return t.s;
}

/* Décompression gzip multi-membres (MultiGzDecoder) ; faux si invalide. */
static bool gunzip(const char *p, size_t n, ge_ds *out)
{
    z_stream z = {0};
    if (inflateInit2(&z, 47) != Z_OK) return false;
    z.next_in = (Bytef *)(uintptr_t)p;
    z.avail_in = (uInt)n;
    unsigned char buf[65536];
    bool ok = true;
    for (;;) {
        z.next_out = buf;
        z.avail_out = sizeof buf;
        int r = inflate(&z, Z_NO_FLUSH);
        ge_ds_catn(out, (const char *)buf, sizeof buf - z.avail_out);
        if (r == Z_STREAM_END) {
            if (z.avail_in == 0) break;
            if (inflateReset(&z) != Z_OK) {
                ok = false;
                break;
            }
            continue;
        }
        if (r != Z_OK) {
            ok = false;
            break;
        }
        if (z.avail_in == 0 && z.avail_out != 0) {
            ok = false;
            break;
        }
    }
    inflateEnd(&z);
    return ok;
}

typedef struct {
    char *rel, *path;
    bool dir;
} entry;

static void walk(const char *d, const char *rel, entry **v, size_t *n, size_t *cap)
{
    DIR *dd = opendir(d);
    if (!dd) return;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ge_ds r = {0}, p = {0};
        if (rel[0]) {
            ge_ds_cat(&r, rel);
            ge_ds_ch(&r, '/');
        }
        ge_ds_cat(&r, e->d_name);
        ge_ds_cat(&p, d);
        ge_ds_ch(&p, '/');
        ge_ds_cat(&p, e->d_name);
        struct stat st;
        bool isdir = lstat(p.s, &st) == 0 && S_ISDIR(st.st_mode);
        if (*n == *cap) {
            *cap = *cap ? 2 * *cap : 16;
            *v = realloc(*v, *cap * sizeof **v);
        }
        ge_ds rr = {0};
        ge_ds_cat(&rr, r.s);
        if (isdir) ge_ds_ch(&rr, '/');
        (*v)[(*n)++] = (entry){rr.s, strdup(p.s), isdir};
        if (isdir) walk(p.s, r.s, v, n, cap);
        ge_ds_free(&r);
        ge_ds_free(&p);
    }
    closedir(dd);
}

static int ecmp(const void *a, const void *b) { return strcmp(((const entry *)a)->rel, ((const entry *)b)->rel); }

static void arbre(sb_t *out, const char *dir,const st_station_rewrite *station)
{
    entry *v = nullptr;
    size_t n = 0, cap = 0;
    walk(dir, "", &v, &n, &cap);
    if (n) qsort(v, n, sizeof *v, ecmp);
    sb_u(out, n);
    for (size_t i = 0; i < n; i++) {
        sb_xs(out, v[i].rel);
        if (!v[i].dir) {
            size_t len;
            char *b = slurp(v[i].path, &len);
            if (ends(v[i].rel, ".gz")) {
                ge_ds raw = {0}, m = {0};
                if (gunzip(b ? b : "", len, &raw)) {
                    sb_tok(out, "gz");
                    masque(&m, raw.s ? raw.s : "", raw.len, station);
                    sb_x(out, m.s ? m.s : "", m.len);
                } else {
                    sb_tok(out, "gzbad");
                }
                ge_ds_free(&raw);
                ge_ds_free(&m);
            } else if (ends(v[i].rel, ".rtcm")) {
                sb_u(out, len);
            } else {
                ge_ds m = {0};
                masque(&m, b ? b : "", len, station);
                sb_x(out, m.s ? m.s : "", m.len);
                ge_ds_free(&m);
            }
            free(b);
        }
        free(v[i].rel);
        free(v[i].path);
    }
    free(v);
}

/* ---- Tampons ------------------------------------------------------------------------------ */
static ge_sv *read_frames(tr_t *in, size_t *n)
{
    *n = tr_u(in);
    ge_sv *f = case_alloc((*n ? *n : 1) * sizeof *f);
    for (size_t k = 0; k < *n; k++) {
        size_t m;
        const char *p = th_bytes(in, &m);
        f[k] = (ge_sv){p, m};
    }
    return f;
}

static void out_bytes(sb_t *out, const st_rinex_settings *c, uint64_t b)
{
    if (c->gzip)
        sb_b(out, b > 0);
    else
        sb_u(out, b);
}

static bool h_spool(tr_t *in, sb_t *out)
{
    char dir[256];
    th_fresh_dir(dir, sizeof dir, "rinex");
    rd_settings s;
    bool ok = read_settings(in, &s, dir);
    int64_t start = tr_i(in);
    size_t nf;
    ge_sv *frames = read_frames(in, &nf);
    uint64_t mode = tr_u(in);
    ge_ds err = {0};
    int fd = -1;
    size_t first = nf < 3 ? nf : 3;
    int r = st_rinex_open_spool(&s.c, start, frames, first, &fd, &err);
    if (r == -2) ok = false;
    if (r) {
        sb_tok(out, "Eo");
        sb_xs(out, "E-io");
    } else {
        for (size_t k = first; k < nf; k++) {
            const char *p = frames[k].p;
            size_t m = frames[k].n;
            while (m) {
                ssize_t w = write(fd, p, m);
                if (w <= 0) break;
                p += w;
                m -= (size_t)w;
            }
        }
        ge_ds_free(&err);
        r = st_rinex_finish_spool(fd, mode != 3, &err);
        close(fd);
        if (r) {
            sb_tok(out, "Es");
            out_ds(out, &err);
        } else {
            sb_tok(out, "spool");
        }
    }
    ge_ds_free(&err);
    ge_ds sp = {0};
    st_rinex_spool_path(&s.c, start, &sp);
    if (mode == 0) {
        ge_nav_store live;
        ge_nav_store_new(&live);
        uint64_t b = 0;
        r = st_rinex_write_period_spool(&s.c, sp.s, start, &live, &b, &err);
        ge_nav_store_free(&live);
        if (r == -2) ok = false;
        if (r) {
            err_out(out, "E", r, &err);
        } else {
            sb_tok(out, "ok");
            out_bytes(out, &s.c, b);
        }
    } else {
        int64_t now = tr_i(in);
        st_rinex_candidate *v;
        size_t n;
        bool partial;
        r = st_rinex_inventory(&s.c, now, 16384, 32, -1, &v, &n, &partial, &err);
        if (r == -2) ok = false;
        if (r) {
            err_out(out, "Einv", r, &err);
        } else {
            sb_tok(out, "inv");
            sb_u(out, n);
            sb_b(out, partial);
            for (size_t k = 0; k < n; k++) {
                sb_i(out, v[k].start);
                sb_xs(out, v[k].name);
                st_rinex_published p;
                ge_ds_free(&err);
                int q = st_rinex_recover_one(&s.c, &v[k], &p, &err);
                if (q == -2) ok = false;
                if (q) {
                    err_out(out, "E", q, &err);
                } else {
                    sb_tok(out, "ok");
                    sb_b(out, p.navigation);
                    sb_b(out, p.retained);
                    out_bytes(out, &s.c, p.bytes);
                }
            }
            st_rinex_candidates_free(v, n);
        }
    }
    ge_ds_free(&sp);
    ge_ds_free(&err);
    arbre(out, dir, s.c.station);
    th_rm_rf(dir);
    return ok;
}

static bool h_period(tr_t *in, sb_t *out)
{
    char dir[256];
    th_fresh_dir(dir, sizeof dir, "rinex");
    rd_settings s;
    bool ok = read_settings(in, &s, dir);
    int64_t start = tr_i(in);
    size_t nf;
    ge_sv *frames = read_frames(in, &nf);
    ge_feeder feeder;
    ge_feeder_replay(&feeder);
    ge_epoch now = ge_epoch_from_unix_utc(1793964000.0, nullptr);
    ge_epoch_obs *all = nullptr;
    size_t na = 0, ca = 0;
    for (size_t k = 0; k < nf && ok; k++) {
        ge_epoch_obs *e;
        size_t ne;
        if (ge_feeder_push(&feeder, (const uint8_t *)frames[k].p, frames[k].n, now, &e, &ne) != GC_OK) ok = false;
        for (size_t q = 0; q < ne; q++) {
            if (na == ca) {
                ca = ca ? 2 * ca : 64;
                all = realloc(all, ca * sizeof *all);
            }
            all[na++] = e[q];
        }
        free(e);
    }
    ge_epoch_obs e;
    while (ge_feeder_flush(&feeder, &e)) {
        if (na == ca) {
            ca = ca ? 2 * ca : 64;
            all = realloc(all, ca * sizeof *all);
        }
        all[na++] = e;
    }
    sb_u(out, na);
    ge_ds err = {0};
    uint64_t b = 0;
    int r = st_rinex_write_period(&s.c, &feeder.nav, start, all, na, &b, &err);
    if (r == -2) ok = false;
    if (r) {
        err_out(out, "E", r, &err);
    } else {
        sb_tok(out, "ok");
        out_bytes(out, &s.c, b);
    }
    ge_ds_free(&err);
    for (size_t q = 0; q < na; q++) ge_epoch_obs_free(&all[q]);
    free(all);
    ge_feeder_free(&feeder);
    arbre(out, dir, s.c.station);
    th_rm_rf(dir);
    return ok;
}

static bool h_inventory(tr_t *in, sb_t *out)
{
    char dir[256];
    th_fresh_dir(dir, sizeof dir, "rinex");
    st_rinex_settings c = {.dir = dir, .version = 3.04, .interval_s = 1.0, .marker = "BASE00FRA"};
    c.period = tr_u(in) ? ST_RINEX_DAILY : ST_RINEX_HOURLY;
    uint64_t nd = tr_u(in);
    for (uint64_t k = 0; k < nd; k++) {
        char *day = th_str(in);
        uint64_t nf = tr_u(in);
        char d[512];
        snprintf(d, sizeof d, "%s/%s", dir, day);
        mkdir(d, 0777);
        for (uint64_t q = 0; q < nf; q++) {
            char *name = th_str(in);
            bool dirent = tr_b(in);
            char p[600];
            snprintf(p, sizeof p, "%s/%s", d, name);
            if (dirent) {
                mkdir(p, 0777);
            } else {
                int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
                if (fd >= 0) {
                    if (write(fd, "x", 1) != 1) {
                    }
                    close(fd);
                }
            }
        }
    }
    int64_t now = tr_i(in);
    size_t entries = tr_u(in), cands = tr_u(in);
    int64_t after = tr_i(in);
    st_rinex_candidate *v;
    size_t n;
    bool partial;
    ge_ds err = {0};
    int r = st_rinex_inventory(&c, now, entries, cands, after, &v, &n, &partial, &err);
    bool ok = r != -2;
    if (r) {
        err_out(out, "E", r, &err);
    } else {
        sb_u(out, n);
        sb_b(out, partial);
        for (size_t k = 0; k < n; k++) {
            sb_i(out, v[k].start);
            sb_xs(out, v[k].name);
        }
        st_rinex_candidates_free(v, n);
    }
    ge_ds_free(&err);
    th_rm_rf(dir);
    return ok;
}

static bool h_journal(tr_t *in, sb_t *out)
{
    char dir[256];
    th_fresh_dir(dir, sizeof dir, "rinex");
    char p[320];
    snprintf(p, sizeof p, "%s/push.jsonl", dir);
    uint64_t pre = tr_u(in);
    bool lien = tr_b(in);
    if (lien) {
        if (symlink("/dev/null", p) != 0) return false;
    } else if (pre > 0) {
        int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        if (fd < 0 || ftruncate(fd, (off_t)pre) != 0) return false;
        close(fd);
    }
    uint64_t n = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; k < n; k++) {
        size_t ln;
        const char *l = th_bytes(in, &ln);
        sj *line = sj_parse(l, ln);
        if (!line) {
            ok = false;
            continue;
        }
        ge_ds err = {0};
        int r = st_rinex_push_journal(dir, line, &err);
        if (r == -2) ok = false;
        if (r) {
            sb_tok(out, "E");
            out_ds(out, &err);
        } else {
            sb_tok(out, "ok");
        }
        ge_ds_free(&err);
        sj_free(line);
    }
    struct stat st;
    uint64_t m = lstat(p, &st) == 0 ? (uint64_t)st.st_size : 0;
    sb_u(out, m);
    if (!lien && m < 1000000) {
        size_t len;
        char *b = slurp(p, &len);
        sb_x(out, b ? b : "", len);
        free(b);
    }
    th_rm_rf(dir);
    return ok;
}

const handler_t RINEX_HANDLERS[] = {
    {"st_rinex_names", h_names},
    {"st_rinex_frames", h_frames},
    {"st_rinex_spool", h_spool},
    {"st_rinex_period", h_period},
    {"st_rinex_inventory", h_inventory},
    {"st_rinex_journal", h_journal},
    {nullptr, nullptr},
};
