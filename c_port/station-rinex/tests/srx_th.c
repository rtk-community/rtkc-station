/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc de la tranche 2 (voir srx_th.h). */
#include "srx_th.h"
#include "../../station/tests/st_rinex_repere.h"

#include <errno.h>
#include <fcntl.h>

void srx_rm_rf(const char *p)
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
                srx_rm_rf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}

void srx_mkdir_p(const char *p)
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

char *srx_slurp(const char *path, size_t *n)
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

bool srx_write(const char *path, const void *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(p, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

void srx_base(char *out, size_t cap, const char *nom)
{
    snprintf(out, cap, "/tmp/essai-0/srx-c-%ld/%s", (long)getpid(), nom);
}

static bool ends(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !memcmp(s + a - b, suf, b);
}

static void masque(ge_ds *d, const char *p, size_t n, const st_station_rewrite *station)
{
    size_t i = 0;
    for (;;) {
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
        if (j >= n) break;
        ge_ds_ch(d, '\n');
        i = j + 1;
    }
}

static void masque_journal(ge_ds *d, const char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && p[j] != '\n') j++;
        if (j < n) j++;
        const char *k = "\"at_utc\":\"";
        size_t kl = strlen(k);
        const char *a = nullptr;
        for (size_t q = i; q + kl <= j; q++)
            if (!memcmp(p + q, k, kl)) {
                a = p + q;
                break;
            }
        const char *e = nullptr;
        if (a)
            for (const char *q = a + kl; q < p + j; q++)
                if (*q == '"') {
                    e = q;
                    break;
                }
        if (a && e) {
            ge_ds_catn(d, p + i, (size_t)(a + kl - (p + i)));
            ge_ds_ch(d, '#');
            ge_ds_catn(d, e, (size_t)(p + j - e));
        } else {
            ge_ds_catn(d, p + i, j - i);
        }
        i = j;
    }
}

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
        if (r != Z_OK || (z.avail_in == 0 && z.avail_out != 0)) {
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

/* Écart voulu (st_rinex.h, « Parties d'une période ») : antenne d'un tampon, « .spool-….meta », que le
 * C seul écrit à côté de « .spool-….rtcm ». Un .meta sans son tampon reste un écart. */
static bool spool_antenna(const char *dir, const char *name)
{
    size_t n = strlen(name);
    struct stat st;
    char p[4096];
    if (n < 12 || strncmp(name, ".spool-", 7) || strcmp(name + n - 5, ".meta")) return false;
    snprintf(p, sizeof p, "%s/%.*s.rtcm", dir, (int)(n - 5), name);
    return lstat(p, &st) == 0;
}

static void walk(const char *d, const char *rel, entry **v, size_t *n, size_t *cap)
{
    DIR *dd = opendir(d);
    if (!dd) return;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (spool_antenna(d, e->d_name)) continue;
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
            entry *nv = realloc(*v, *cap * sizeof **v);
            if (!nv) abort();
            *v = nv;
        }
        ge_ds rr = {0};
        ge_ds_cat(&rr, r.s);
        if (isdir) ge_ds_ch(&rr, '/');
        (*v)[(*n)++] = (entry){rr.s, st_strdup(p.s), isdir};
        if (isdir) walk(p.s, r.s, v, n, cap);
        ge_ds_free(&r);
        ge_ds_free(&p);
    }
    closedir(dd);
}

static int ecmp(const void *a, const void *b) { return strcmp(((const entry *)a)->rel, ((const entry *)b)->rel); }

void srx_arbre(sb_t *out, const char *dir, const st_station_rewrite *station)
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
            char *b = srx_slurp(v[i].path, &len);
            ge_ds m = {0};
            if (ends(v[i].rel, ".gz")) {
                ge_ds raw = {0};
                if (gunzip(b ? b : "", len, &raw)) {
                    sb_tok(out, "gz");
                    masque(&m, raw.s ? raw.s : "", raw.len, station);
                    sb_x(out, m.s ? m.s : "", m.len);
                } else {
                    sb_tok(out, "gzbad");
                }
                ge_ds_free(&raw);
            } else if (ends(v[i].rel, ".rtcm")) {
                sb_u(out, len);
            } else if (ends(v[i].rel, "push.jsonl")) {
                masque_journal(&m, b ? b : "", len);
                sb_x(out, m.s ? m.s : "", m.len);
            } else {
                masque(&m, b ? b : "", len, station);
                sb_x(out, m.s ? m.s : "", m.len);
            }
            ge_ds_free(&m);
            free(b);
        }
        free(v[i].rel);
        free(v[i].path);
    }
    free(v);
}
