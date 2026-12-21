/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/backup.rs. Voir st_backup.h. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE /* utimensat, realpath */
#include "station/st_version.h"
#include "station/st_backup.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <zlib.h>

#include "station/st_age.h"
#include "station/st_rinex_run.h"
#include "station/st_system.h"
#include "sd_util.h"
#include "../../station/src/st_util.h"

static void io_err(ge_ds *e, int no) { st_ds_printf(e, "%s (os error %d)", strerror(no), no); }

/* ---- slug, ours, recipients -------------------------------------------------------------- */
void st_backup_slug(ge_ds *d, const char *name)
{
    /* chaque caractère : alphanumérique ASCII en minuscules, sinon « - » ; puis les segments non
     * vides joints par « - », 40 caractères au plus. */
    ge_ds m = {0};
    size_t i = 0, n = strlen(name);
    while (i < n) {
        uint32_t cp;
        size_t w = 0;
        if (!ge_sv_first_char(ge_sv_of(name + i, n - i), &cp, &w) || w == 0) w = 1;
        unsigned char c = (unsigned char)name[i];
        if (w == 1 && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            ge_ds_ch(&m, (char)((c >= 'A' && c <= 'Z') ? c + 32 : c));
        else
            ge_ds_ch(&m, '-');
        i += w;
    }
    ge_ds s = {0};
    size_t a = 0;
    for (size_t k = 0; k <= m.len; k++) {
        if (k < m.len && m.s[k] != '-') continue;
        if (k > a) {
            if (s.len) ge_ds_ch(&s, '-');
            ge_ds_catn(&s, m.s + a, k - a);
        }
        a = k + 1;
    }
    if (!s.len)
        ge_ds_cat(d, "station");
    else
        ge_ds_catn(d, s.s, s.len > 40 ? 40 : s.len);
    ge_ds_free(&m);
    ge_ds_free(&s);
}

static const char *const *SORT_NAMES;
static int cmp_idx(const void *a, const void *b)
{
    return strcmp(SORT_NAMES[*(const size_t *)a], SORT_NAMES[*(const size_t *)b]);
}

static bool ends_with(const char *s, const char *suf)
{
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && !memcmp(s + n - m, suf, m);
}

bool st_backup_ours(const char *const *names, size_t n, const char *slug, size_t **idx, size_t *ni)
{
    ge_ds p = {0};
    st_ds_printf(&p, "%s%s-", ST_BACKUP_PREFIX, slug);
    size_t *v = malloc((n + 1) * sizeof *v), k = 0;
    if (!v || !p.s) {
        free(v);
        ge_ds_free(&p);
        return false;
    }
    for (size_t i = 0; i < n; i++)
        if (!strncmp(names[i], p.s, p.len) && ends_with(names[i], ST_BACKUP_EXT)) v[k++] = i;
    SORT_NAMES = names;
    qsort(v, k, sizeof *v, cmp_idx);
    ge_ds_free(&p);
    *idx = v;
    *ni = k;
    return true;
}

bool st_backup_recipients(char *const *list, size_t n, uint8_t (**pks)[32], ge_ds *err)
{
    *pks = nullptr;
    if (!n) {
        ge_ds_cat(err, "[backup] recipients : au moins une clé publique age (age1…) ; jamais de sauvegarde en clair");
        return false;
    }
    uint8_t(*v)[32] = calloc(n, 32);
    if (!v) return false;
    for (size_t k = 0; k < n; k++) {
        ge_sv t = ge_sv_trim(ge_sv_cstr(list[k]));
        const char *e = st_age_recipient(t.p, t.n, v[k]);
        if (e) {
            st_ds_printf(err, "[backup] recipients : « %s » : %s", list[k], e);
            free(v);
            return false;
        }
    }
    *pks = v;
    return true;
}

/* ---- collect ----------------------------------------------------------------------------- */
static bool keep_file(const char *name)
{
    return ends_with(name, ".toml") || strstr(name, ".toml.") || ends_with(name, ".jsonl") || ends_with(name, ".json") ||
           ends_with(name, ".pem");
}

/* `Path::starts_with` (composants). */
static bool path_under(const char *p, const char *base)
{
    size_t i = 0, j = 0, pn = strlen(p), bn = strlen(base);
    for (;;) {
        while (j < bn && base[j] == '/') j++;
        while (i < pn && p[i] == '/') i++;
        if (j >= bn) return true;
        if (i >= pn) return false;
        size_t a = i, b = j;
        while (i < pn && p[i] != '/') i++;
        while (j < bn && base[j] != '/') j++;
        if (i - a != j - b || memcmp(p + a, base + b, i - a)) return false;
    }
}

void st_bk_collected_free(st_bk_collected *c)
{
    for (size_t k = 0; k < c->nf; k++) {
        free(c->files[k].path);
        free(c->files[k].rel);
    }
    for (size_t k = 0; k < c->ns; k++) free(c->skipped[k].rel);
    free(c->files);
    free(c->skipped);
    *c = (st_bk_collected){0};
}

static bool add_skip(st_bk_collected *c, const char *rel, const char *why)
{
    st_bk_skip *nv = realloc(c->skipped, (c->ns + 1) * sizeof *nv);
    if (!nv) return false;
    c->skipped = nv;
    nv[c->ns].rel = st_strdup(rel);
    nv[c->ns].why = why;
    if (!nv[c->ns].rel) return false;
    c->ns++;
    return true;
}

static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static bool walk(const char *dir, const char *rel, int depth, char *const *ex, size_t nex, st_bk_collected *c,
                 ge_ds *err)
{
    DIR *d = opendir(dir);
    if (!d) {
        int e = errno;
        st_ds_printf(err, "lecture de %s: ", dir);
        io_err(err, e);
        return false;
    }
    char **names = nullptr;
    size_t nn = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char **nv = realloc(names, (nn + 1) * sizeof *nv);
        if (!nv) break;
        names = nv;
        names[nn] = st_strdup(e->d_name);
        if (names[nn]) nn++;
    }
    closedir(d);
    if (nn > 1) qsort(names, nn, sizeof *names, cmp_name);
    bool ok = true;
    for (size_t k = 0; ok && k < nn; k++) {
        ge_ds nm = {0}, path = {0}, r = {0};
        sd_lossy(&nm, names[k], strlen(names[k]));
        sd_join(&path, dir, names[k]);
        ge_ds_cat(&r, rel);
        ge_ds_catn(&r, nm.s, nm.len);
        struct stat st;
        if (lstat(path.s, &st) != 0) {
        } else if (S_ISLNK(st.st_mode)) {
            ok = add_skip(c, r.s, "lien symbolique");
        } else if (S_ISDIR(st.st_mode)) {
            bool skip = nm.s[0] == '.' || (depth == 0 && strcmp(nm.s, "secrets") && strcmp(nm.s, "receiver")) ||
                        depth >= 3;
            if (!skip) {
                char rp[PATH_MAX];
                if (!realpath(path.s, rp)) {
                    skip = true;
                } else {
                    for (size_t x = 0; x < nex && !skip; x++) skip = path_under(rp, ex[x]);
                }
            }
            if (!skip) {
                ge_ds_ch(&r, '/');
                ok = walk(path.s, r.s, depth + 1, ex, nex, c, err);
            }
        } else if (!S_ISREG(st.st_mode) || ends_with(nm.s, ST_BACKUP_EXT) || ends_with(nm.s, ".part") ||
                   (depth == 0 && !keep_file(nm.s))) {
        } else if ((uint64_t)st.st_size > ST_BACKUP_MAX_FILE) {
            ok = add_skip(c, r.s, "plus de 4 Mio");
        } else {
            c->total += (uint64_t)st.st_size;
            if (c->total > ST_BACKUP_MAX_TOTAL) {
                ge_ds_cat(err, "plus de 64 Mio à sauvegarder : dossier de sortie de fichiers dans le dossier de la "
                               "configuration ?");
                ok = false;
            } else {
                st_bk_file *nv = realloc(c->files, (c->nf + 1) * sizeof *nv);
                if (nv) {
                    c->files = nv;
                    nv[c->nf].path = st_ds_take(&path);
                    nv[c->nf].rel = st_ds_take(&r);
                    if (nv[c->nf].path && nv[c->nf].rel)
                        c->nf++;
                    else
                        ok = false;
                } else {
                    ok = false;
                }
            }
        }
        ge_ds_free(&nm);
        ge_ds_free(&path);
        ge_ds_free(&r);
    }
    for (size_t k = 0; k < nn; k++) free(names[k]);
    free(names);
    return ok;
}

static int cmp_file(const void *a, const void *b)
{
    return strcmp(((const st_bk_file *)a)->rel, ((const st_bk_file *)b)->rel);
}

bool st_backup_collect(const char *config_dir, const char *state_dir, const char *const *exclude, size_t nex,
                       st_bk_collected *c, ge_ds *err)
{
    *c = (st_bk_collected){0};
    const char *cdir = config_dir[0] ? config_dir : ".", *sdir = state_dir[0] ? state_dir : ".";
    char **ex = calloc(nex + 1, sizeof *ex);
    size_t ne = 0;
    if (!ex) return false;
    for (size_t k = 0; k < nex; k++) {
        char rp[PATH_MAX];
        if (realpath(exclude[k], rp)) ex[ne++] = st_strdup(rp);
    }
    char cd[PATH_MAX], sd[PATH_MAX];
    bool ok = true;
    if (!realpath(cdir, cd)) {
        int e = errno;
        st_ds_printf(err, "dossier %s: ", cdir);
        io_err(err, e);
        ok = false;
    }
    if (ok) ok = walk(cd, "", 0, ex, ne, c, err);
    if (ok && realpath(sdir, sd) && strcmp(sd, cd) != 0 && !path_under(sd, cd)) ok = walk(sd, "etat/", 0, ex, ne, c, err);
    for (size_t k = 0; k < ne; k++) free(ex[k]);
    free(ex);
    if (!ok) {
        st_bk_collected_free(c);
        return false;
    }
    /* tri stable par chemin dans l'archive */
    for (size_t k = 1; k < c->nf; k++)
        for (size_t j = k; j > 0 && cmp_file(&c->files[j - 1], &c->files[j]) > 0; j--) {
            st_bk_file t = c->files[j];
            c->files[j] = c->files[j - 1];
            c->files[j - 1] = t;
        }
    return true;
}

/* ---- tar (crate tar 0.4, en-têtes GNU) ---------------------------------------------------- */
static void octal_into(uint8_t *dst, size_t n, uint64_t v)
{
    char o[32];
    int l = snprintf(o, sizeof o, "%llo", (unsigned long long)v);
    /* de droite à gauche : NUL, chiffres (du dernier au premier), puis des « 0 » */
    size_t k = n;
    if (k) dst[--k] = 0;
    for (int i = l - 1; i >= 0 && k; i--) dst[--k] = (uint8_t)o[i];
    while (k) dst[--k] = '0';
}

static void num_into(uint8_t *dst, size_t n, uint64_t v)
{
    if (v >= UINT64_C(8589934592) || (v >= 2097152 && n == 8)) {
        memset(dst, 0, n);
        for (size_t k = 0; k < 8 && k < n; k++) dst[n - 1 - k] = (uint8_t)(v >> (8 * k));
        dst[0] |= 0x80;
    } else {
        octal_into(dst, n, v);
    }
}

static void set_cksum(uint8_t h[512])
{
    uint32_t s = 0;
    for (size_t k = 0; k < 512; k++) s += (k >= 148 && k < 156) ? ' ' : h[k];
    octal_into(h + 148, 8, s);
}

static void gnu_header(uint8_t h[512])
{
    memset(h, 0, 512);
    memcpy(h + 257, "ustar ", 6);
    memcpy(h + 263, " \0", 2);
    num_into(h + 136, 12, 0); /* set_mtime(0) */
}

/* Chemin normalisé comme `copy_path_into` (composants : vides et « . » sautés, barre finale
 * gardée) ; `trunc` : chemin tronqué d'un nom long (un « .. » final admis). Faux si refusé. */
static bool norm_path(const char *p, size_t n, bool trunc, ge_ds *out)
{
    size_t i = 0, ncomp = 0;
    if (n && p[0] == '/') return false;
    /* nombre de composants (pour « ./ » seul) */
    size_t count = 0;
    for (size_t k = 0; k < n;) {
        while (k < n && p[k] == '/') k++;
        size_t a = k;
        while (k < n && p[k] != '/') k++;
        if (k > a && !(k - a == 1 && p[a] == '.' && a > 0)) count++;
    }
    while (i < n) {
        while (i < n && p[i] == '/') i++;
        size_t a = i;
        while (i < n && p[i] != '/') i++;
        size_t l = i - a;
        if (!l) continue;
        bool dot = l == 1 && p[a] == '.', dotdot = l == 2 && p[a] == '.' && p[a + 1] == '.';
        if (dot && !(a == 0 && count == 1)) continue;
        if (dotdot) {
            bool more = false;
            for (size_t k = i; k < n; k++)
                if (p[k] != '/') more = true;
            if (!trunc || more) return false;
        }
        if (ncomp) ge_ds_ch(out, '/');
        ge_ds_catn(out, p + a, l);
        ncomp++;
    }
    if (!ncomp) return false;
    if (n && p[n - 1] == '/') ge_ds_ch(out, '/');
    return true;
}

static void pad512(ge_ds *t)
{
    size_t r = t->len % 512;
    if (r) ge_ds_rep(t, 0, 512 - r);
}

/* `append_data(header, path, data)` avec le nom long GNU si le chemin dépasse 100 octets. */
static bool append_data(ge_ds *t, uint8_t h[512], const char *path, const uint8_t *data, size_t n, ge_ds *err)
{
    ge_ds np = {0};
    if (!norm_path(path, strlen(path), false, &np)) {
        ge_ds_free(&np);
        st_ds_printf(err, "paths in archives must not have `..` when setting path for %s", path);
        return false;
    }
    if (np.len <= 100) {
        memcpy(h, np.s, np.len);
    } else {
        size_t pl = strlen(path);
        /* `str::from_utf8(&data[..100])`, sinon la partie valide */
        size_t cut = 100;
        while (cut > 0 && !ge_utf8_valid(path, cut)) cut--;
        ge_ds tp = {0};
        if (!norm_path(path, cut, true, &tp) || tp.len > 100) {
            ge_ds_free(&tp);
            ge_ds_free(&np);
            st_ds_printf(err, "provided value is too long when setting path for %s", path);
            return false;
        }
        memcpy(h, tp.s, tp.len);
        ge_ds_free(&tp);
        uint8_t l[512];
        gnu_header(l);
        memcpy(l, "././@LongLink", 13);
        octal_into(l + 100, 8, 0644);
        octal_into(l + 108, 8, 0);
        octal_into(l + 116, 8, 0);
        num_into(l + 136, 12, 0);
        num_into(l + 124, 12, (uint64_t)pl + 1);
        l[156] = 'L';
        set_cksum(l);
        ge_ds_catn(t, (const char *)l, 512);
        ge_ds_catn(t, path, pl);
        ge_ds_ch(t, 0);
        pad512(t);
    }
    ge_ds_free(&np);
    set_cksum(h);
    ge_ds_catn(t, (const char *)h, 512);
    if (n) ge_ds_catn(t, (const char *)data, n);
    pad512(t);
    return true;
}

static void sha256_hex(ge_ds *d, const uint8_t *p, size_t n)
{
    unsigned char h[32];
    unsigned int hl = 0;
    if (!EVP_Digest(p, n, h, &hl, EVP_sha256(), nullptr)) return;
    for (unsigned k = 0; k < hl; k++) st_ds_printf(d, "%02x", h[k]);
}

/* Lecture entière d'un fichier ; errno dans *e (0 si lu). */
static uint8_t *slurp(const char *path, size_t *n, int *e)
{
    *n = 0;
    *e = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *e = errno;
        return nullptr;
    }
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    char buf[65536];
    for (;;) {
        ssize_t m = read(fd, buf, sizeof buf);
        if (m < 0) {
            if (errno == EINTR) continue;
            *e = errno;
            close(fd);
            ge_ds_free(&d);
            return nullptr;
        }
        if (!m) break;
        ge_ds_catn(&d, buf, (size_t)m);
    }
    close(fd);
    *n = d.len;
    return (uint8_t *)d.s;
}

bool st_backup_tar(const st_bk_collected *c, const char *station, int64_t created_s, int64_t now_s, size_t *n,
                   ge_ds *tar, ge_ds *err)
{
    typedef struct {
        const char *rel;
        uint8_t *b;
        size_t n;
        uint32_t mode;
        uint64_t mtime;
    } item;
    item *it = calloc(c->nf + 1, sizeof *it);
    size_t ni = 0;
    if (!it) return false;
    sj *list = sj_arr();
    bool ok = list != nullptr;
    uint64_t now = now_s > 0 ? (uint64_t)now_s : 0;
    for (size_t k = 0; ok && k < c->nf; k++) {
        size_t len;
        int e;
        uint8_t *b = slurp(c->files[k].path, &len, &e);
        if (!b) {
            if (e == ENOENT) continue;
            st_ds_printf(err, "lecture de %s: ", c->files[k].path);
            io_err(err, e);
            ok = false;
            break;
        }
        struct stat st;
        if (stat(c->files[k].path, &st) != 0) {
            io_err(err, errno);
            free(b);
            ok = false;
            break;
        }
        ge_ds h = {0};
        sha256_hex(&h, b, len);
        sj *o = sj_obj();
        ok = o && sj_set(o, "path", sj_str(c->files[k].rel)) && sj_set(o, "size", sj_u64(len)) &&
             sj_set(o, "sha256", sj_strn(h.s ? h.s : "", h.len)) && sj_push(list, o);
        if (!ok) sj_free(o);
        ge_ds_free(&h);
        it[ni++] = (item){c->files[k].rel, b, len, (uint32_t)(st.st_mode & 0777),
                          st.st_mtim.tv_sec >= 0 ? (uint64_t)st.st_mtim.tv_sec : now};
    }
    sj *skipped = sj_arr();
    for (size_t k = 0; ok && k < c->ns; k++) {
        sj *o = sj_obj();
        ok = skipped && o && sj_set(o, "path", sj_str(c->skipped[k].rel)) && sj_set(o, "reason", sj_str(c->skipped[k].why)) &&
             sj_push(skipped, o);
        if (!ok) sj_free(o);
    }
    ge_ds created = {0};
    (void)sd_date(&created, created_s * 1000, SD_RFC3339_SECS);
    sj *m = sj_obj();
    ok = ok && skipped && m && sj_set(m, "kind", sj_str("rtkc-station-backup")) && sj_set(m, "version", sj_u64(1)) &&
         sj_set(m, "station", sj_str(station)) && sj_set(m, "software", sj_str(ST_VERSION)) &&
         sj_set(m, "created_utc", sj_strn(created.s ? created.s : "", created.len)) && sj_set(m, "files", list) &&
         (list = nullptr, sj_set(m, "skipped", skipped)) && (skipped = nullptr, true);
    ge_ds_free(&created);
    ge_ds man = {0};
    if (ok) {
        sj_write_pretty(&man, m);
        uint8_t h[512];
        gnu_header(h);
        num_into(h + 124, 12, man.len);
        octal_into(h + 100, 8, 0600);
        num_into(h + 136, 12, now);
        ok = append_data(tar, h, ST_BACKUP_MANIFEST, (const uint8_t *)man.s, man.len, err);
    }
    for (size_t k = 0; ok && k < ni; k++) {
        uint8_t h[512];
        gnu_header(h);
        num_into(h + 124, 12, it[k].n);
        octal_into(h + 100, 8, it[k].mode);
        num_into(h + 136, 12, it[k].mtime);
        ok = append_data(tar, h, it[k].rel, it[k].b, it[k].n, err);
    }
    if (ok) ge_ds_rep(tar, 0, 1024);
    for (size_t k = 0; k < ni; k++) {
        OPENSSL_cleanse(it[k].b, it[k].n);
        free(it[k].b);
    }
    free(it);
    if (man.s) OPENSSL_cleanse(man.s, man.len);
    ge_ds_free(&man);
    sj_free(m);
    sj_free(list);
    sj_free(skipped);
    *n = ni;
    return ok;
}

static bool gzip_buf(const uint8_t *in, size_t n, ge_ds *out)
{
    z_stream z = {0};
    if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    uint8_t buf[65536];
    z.next_in = (Bytef *)in;
    z.avail_in = (uInt)n;
    int r;
    do {
        z.next_out = buf;
        z.avail_out = sizeof buf;
        r = deflate(&z, Z_FINISH);
        ge_ds_catn(out, (const char *)buf, sizeof buf - z.avail_out);
    } while (r == Z_OK);
    deflateEnd(&z);
    return r == Z_STREAM_END;
}

bool st_backup_write_archive(const st_bk_collected *c, const uint8_t (*pks)[32], size_t npk, const char *station,
                             int64_t now_s, size_t *n, ge_ds *out, ge_ds *err)
{
    ge_ds tar = {0}, gz = {0};
    bool ok = st_backup_tar(c, station, now_s, now_s, n, &tar, err);
    if (ok && !gzip_buf((const uint8_t *)tar.s, tar.len, &gz)) {
        ge_ds_cat(err, "compression gzip impossible");
        ok = false;
    }
    if (tar.s) OPENSSL_cleanse(tar.s, tar.len);
    ge_ds_free(&tar);
    if (ok && !st_age_encrypt(pks, npk, (const uint8_t *)gz.s, gz.len, out)) {
        ge_ds_cat(err, "chiffrement : échec des primitives (OpenSSL)");
        ok = false;
    }
    if (gz.s) OPENSSL_cleanse(gz.s, gz.len);
    ge_ds_free(&gz);
    return ok;
}

/* ---- Lecture d'une archive ----------------------------------------------------------------- */
static bool gunzip(const uint8_t *in, size_t n, ge_ds *out, ge_ds *err)
{
    z_stream z = {0};
    if (inflateInit2(&z, 31) != Z_OK) {
        ge_ds_cat(err, "invalid gzip header");
        return false;
    }
    uint8_t buf[65536];
    z.next_in = (Bytef *)in;
    z.avail_in = (uInt)n;
    int r;
    bool ok = true;
    do {
        z.next_out = buf;
        z.avail_out = sizeof buf;
        r = inflate(&z, Z_NO_FLUSH);
        if (r != Z_OK && r != Z_STREAM_END && !(r == Z_BUF_ERROR && z.avail_in)) {
            ge_ds_cat(err, r == Z_DATA_ERROR ? "corrupt deflate stream" : "unexpected end of file");
            ok = false;
            break;
        }
        ge_ds_catn(out, (const char *)buf, sizeof buf - z.avail_out);
        if (out->len > ST_BACKUP_MAX_READ) {
            ge_ds_cat(err, "archive de plus de 256 Mio une fois décompressée : refusée");
            ok = false;
            break;
        }
        if (r != Z_STREAM_END && z.avail_in == 0 && z.avail_out != 0) {
            ge_ds_cat(err, "unexpected end of file");
            ok = false;
            break;
        }
    } while (r != Z_STREAM_END);
    inflateEnd(&z);
    return ok;
}

bool st_backup_open(const char *file, const char *identity, ge_ds *tar, ge_ds *err)
{
    size_t idn, an;
    int e;
    uint8_t *idt = slurp(identity, &idn, &e);
    if (!idt) {
        st_ds_printf(err, "clé %s: ", identity);
        io_err(err, e);
        return false;
    }
    uint8_t(*sks)[32] = nullptr;
    size_t nsk = 0;
    bool ok = st_age_identity_file((const char *)idt, idn, &sks, &nsk, err);
    OPENSSL_cleanse(idt, idn);
    free(idt);
    if (!ok) return false;
    uint8_t *a = slurp(file, &an, &e);
    if (!a) {
        st_ds_printf(err, "archive %s: ", file);
        io_err(err, e);
        st_age_keys_free(sks, nsk);
        return false;
    }
    ge_ds gz = {0}, m = {0};
    int rc = st_age_decrypt(a, an, (const uint8_t(*)[32])sks, nsk, &gz, &m);
    st_age_keys_free(sks, nsk);
    free(a);
    if (rc == ST_AGE_E_HEADER)
        st_ds_printf(err, "archive illisible : %s", m.s ? m.s : "");
    else if (rc == ST_AGE_E_KEY)
        st_ds_printf(err, "déchiffrement : %s (autre clé ?)", m.s ? m.s : "");
    else if (rc != ST_AGE_OK)
        ge_ds_cat(err, m.s ? m.s : "mémoire épuisée");
    ok = rc == ST_AGE_OK && gunzip((const uint8_t *)gz.s, gz.len, tar, err);
    if (gz.s) OPENSSL_cleanse(gz.s, gz.len);
    ge_ds_free(&gz);
    ge_ds_free(&m);
    return ok;
}

/* Une entrée lue du tar : chemin (nom long GNU compris), type, mode, mtime, données. */
typedef struct {
    ge_ds path;
    char type;
    uint32_t mode;
    uint64_t mtime;
    const uint8_t *data;
    uint64_t size;
} tar_entry;

static bool octal_from(const uint8_t *p, size_t n, uint64_t *out)
{
    if (p[0] & 0x80) {
        uint64_t v = 0;
        for (size_t k = 1; k < n; k++) v = v << 8 | p[k];
        *out = v;
        return true;
    }
    /* espaces et NUL de part et d'autre retirés */
    size_t a = 0, b = n;
    while (b > a && (p[b - 1] == 0 || p[b - 1] == ' ')) b--;
    while (a < b && p[a] == ' ') a++;
    uint64_t v = 0;
    if (a == b) {
        *out = 0;
        return true;
    }
    for (size_t k = a; k < b; k++) {
        if (p[k] < '0' || p[k] > '7') return false;
        if (ckd_mul(&v, v, (uint64_t)8) || ckd_add(&v, v, (uint64_t)(p[k] - '0'))) return false;
    }
    *out = v;
    return true;
}

/* Entrée suivante à partir de `*off` ; 0 : entrée rendue, 1 : fin, -1 : erreur (err). */
static int tar_next(const uint8_t *t, size_t n, size_t *off, tar_entry *e, ge_ds *err)
{
    ge_ds_free(&e->path);
    bool long_name = false;
    for (;;) {
        if (*off + 512 > n) {
            if (*off == n) return 1;
            ge_ds_cat(err, "failed to read entire block");
            return -1;
        }
        const uint8_t *h = t + *off;
        bool zero = true;
        for (size_t k = 0; k < 512 && zero; k++) zero = h[k] == 0;
        if (zero) return 1;
        uint64_t sum;
        uint32_t calc = 0;
        for (size_t k = 0; k < 512; k++) calc += (k >= 148 && k < 156) ? ' ' : h[k];
        if (!octal_from(h + 148, 8, &sum) || sum != calc) {
            ge_ds_cat(err, "archive header checksum mismatch");
            return -1;
        }
        uint64_t size, mode, mtime;
        if (!octal_from(h + 124, 12, &size) || !octal_from(h + 100, 8, &mode) || !octal_from(h + 136, 12, &mtime)) {
            ge_ds_cat(err, "numeric field was not a number");
            return -1;
        }
        size_t data = *off + 512;
        uint64_t padded = size + (512 - size % 512) % 512;
        if (size > n || data + padded > n || data + padded < data) {
            ge_ds_cat(err, "unexpected EOF during skip");
            return -1;
        }
        *off = data + (size_t)padded;
        char type = (char)h[156];
        if (type == 'L') {
            if (long_name) {
                ge_ds_cat(err, "two long name entries describing the same member");
                return -1;
            }
            ge_ds_free(&e->path);
            size_t l = (size_t)size;
            if (l && t[data + l - 1] == 0) l--;
            ge_ds_catn(&e->path, (const char *)t + data, l);
            long_name = true;
            continue;
        }
        if (type == 'x' || type == 'g' || type == 'K') {
            ge_ds_cat(err, "entrée tar d'extension non lue (pax, lien long)");
            return -1;
        }
        if (!long_name) {
            /* nom (100), préfixe ustar (« ustar\0 » + « 00 ») */
            size_t l = 0;
            while (l < 100 && h[l]) l++;
            if (!memcmp(h + 257, "ustar\0", 6)) {
                size_t pl = 0;
                while (pl < 155 && h[345 + pl]) pl++;
                if (pl) {
                    ge_ds_catn(&e->path, (const char *)h + 345, pl);
                    ge_ds_ch(&e->path, '/');
                }
            }
            ge_ds_catn(&e->path, (const char *)h, l);
        }
        e->type = type;
        e->mode = (uint32_t)mode;
        e->mtime = mtime;
        e->data = t + data;
        e->size = size;
        return 0;
    }
}

bool st_backup_tar_list(const uint8_t *t, size_t n, sj **out, ge_ds *err)
{
    *out = nullptr;
    sj *a = sj_arr();
    size_t off = 0;
    tar_entry e = {0};
    int r = 1;
    bool ok = a != nullptr;
    while (ok && (r = tar_next(t, n, &off, &e, err)) == 0) {
        ge_ds p = {0};
        sd_lossy(&p, e.path.s ? e.path.s : "", e.path.len);
        sj *x = sj_arr();
        ok = x && sj_push(x, sj_strn(p.s, p.len)) && sj_push(x, sj_u64(e.size)) && sj_push(a, x);
        if (!ok) sj_free(x);
        ge_ds_free(&p);
    }
    if (ok && r < 0) ok = false;
    ge_ds_free(&e.path);
    if (!ok) {
        sj_free(a);
        return false;
    }
    *out = a;
    return true;
}

bool st_backup_list(const char *file, const char *identity, sj **out, ge_ds *err)
{
    ge_ds tar = {0};
    *out = nullptr;
    if (!st_backup_open(file, identity, &tar, err)) {
        ge_ds_free(&tar);
        return false;
    }
    sj *a = sj_arr();
    size_t off = 0;
    tar_entry e = {0};
    int r = 1;
    bool ok = a != nullptr;
    while (ok && (r = tar_next((const uint8_t *)tar.s, tar.len, &off, &e, err)) == 0) {
        ge_ds p = {0};
        sd_lossy(&p, e.path.s ? e.path.s : "", e.path.len);
        sj *x = sj_arr();
        ok = x && sj_push(x, sj_strn(p.s, p.len)) && sj_push(x, sj_u64(e.size)) && sj_push(a, x);
        if (!ok) sj_free(x);
        ge_ds_free(&p);
    }
    if (ok && r < 0) ok = false;
    ge_ds_free(&e.path);
    if (tar.s) OPENSSL_cleanse(tar.s, tar.len);
    ge_ds_free(&tar);
    if (!ok) {
        sj_free(a);
        return false;
    }
    *out = a;
    return true;
}

static int mkdir_all(const char *p) { return sd_create_dir_all(p); }

/* `unpack_in(to)` d'une entrée : 1 (déballée), 0 (chemin refusé), -1 (erreur). */
static int unpack_in(const char *to, const char *canon_to, const tar_entry *e, ge_ds *err)
{
    /* composants : « / » de tête, « . » et vides ignorés ; « .. » refusé */
    ge_ds dst = {0};
    ge_ds_cat(&dst, to);
    const char *p = e->path.s ? e->path.s : "";
    size_t n = e->path.len, i = 0, nc = 0;
    if (memchr(p, 0, n)) {
        ge_ds_free(&dst);
        ge_ds_cat(err, "chemin d'entrée avec un octet nul");
        return -1;
    }
    while (i < n) {
        while (i < n && p[i] == '/') i++;
        size_t a = i;
        while (i < n && p[i] != '/') i++;
        size_t l = i - a;
        if (!l || (l == 1 && p[a] == '.')) continue;
        if (l == 2 && p[a] == '.' && p[a + 1] == '.') {
            ge_ds_free(&dst);
            return 0;
        }
        ge_ds_ch(&dst, '/');
        ge_ds_catn(&dst, p + a, l);
        nc++;
    }
    if (!nc) {
        ge_ds_free(&dst);
        return 1;
    }
    char *slash = strrchr(dst.s, '/');
    *slash = 0;
    int r = mkdir_all(dst.s);
    char canon[PATH_MAX];
    if (r) {
        st_ds_printf(err, "failed to create `%s`: ", dst.s);
        io_err(err, r);
        ge_ds_free(&dst);
        return -1;
    }
    if (!realpath(dst.s, canon) || !path_under(canon, canon_to)) {
        st_ds_printf(err, "trying to unpack outside of destination path: %s", canon_to);
        ge_ds_free(&dst);
        return -1;
    }
    *slash = '/';
    int rc = 1;
    if (e->type == '5') {
        if (mkdir(dst.s, 0777) != 0 && errno != EEXIST) {
            int x = errno;
            st_ds_printf(err, "failed to unpack `%s`: ", dst.s);
            io_err(err, x);
            rc = -1;
        } else if (chmod(dst.s, e->mode & 07777) != 0) {
            rc = -1;
            io_err(err, errno);
        }
    } else if (e->type == '0' || e->type == 0 || e->type == '7') {
        unlink(dst.s);
        int fd = open(dst.s, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        bool ok = fd >= 0;
        size_t off = 0;
        while (ok && off < e->size) {
            ssize_t w = write(fd, e->data + off, (size_t)e->size - off);
            if (w <= 0) {
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        int x = errno;
        if (fd >= 0) {
            if (ok && fchmod(fd, e->mode & 07777) != 0) {
                ok = false;
                x = errno;
            }
            struct timespec tv[2] = {{(time_t)e->mtime, 0}, {(time_t)e->mtime, 0}};
            if (ok) (void)futimens(fd, tv);
            close(fd);
        }
        if (!ok) {
            st_ds_printf(err, "failed to unpack `%s`: ", dst.s);
            io_err(err, x);
            rc = -1;
        }
    } else {
        st_ds_printf(err, "entrée « %s » de type « %c » non restaurée (seuls les fichiers et dossiers le sont)", p,
                     e->type ? e->type : '0');
        rc = -1;
    }
    ge_ds_free(&dst);
    return rc;
}

bool st_backup_restore(const char *file, const char *identity, const char *to, size_t *nout, ge_ds *err)
{
    *nout = 0;
    struct stat st;
    if (stat(to, &st) == 0 || lstat(to, &st) == 0) {
        DIR *d = opendir(to);
        if (!d) {
            io_err(err, errno);
            return false;
        }
        struct dirent *e;
        bool empty = true;
        while ((e = readdir(d)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) empty = false;
        closedir(d);
        if (!empty) {
            st_ds_printf(err, "%s n'est pas vide : la restauration ne remplace rien", to);
            return false;
        }
    }
    int r = mkdir_all(to);
    if (r) {
        io_err(err, r);
        return false;
    }
    if (chmod(to, 0700) != 0) {
        io_err(err, errno);
        return false;
    }
    ge_ds tar = {0};
    if (!st_backup_open(file, identity, &tar, err)) {
        ge_ds_free(&tar);
        return false;
    }
    char canon_to[PATH_MAX];
    bool ok = realpath(to, canon_to) != nullptr;
    if (!ok) io_err(err, errno);
    size_t off = 0;
    tar_entry e = {0};
    while (ok) {
        int t = tar_next((const uint8_t *)tar.s, tar.len, &off, &e, err);
        if (t == 1) break;
        if (t < 0) {
            ok = false;
            break;
        }
        int u = unpack_in(to, canon_to, &e, err);
        if (u == 0) {
            ge_ds p = {0};
            sd_lossy(&p, e.path.s ? e.path.s : "", e.path.len);
            st_ds_printf(err, "chemin refusé dans l'archive : %s", p.s);
            ge_ds_free(&p);
        }
        if (u != 1) ok = false;
    }
    ge_ds_free(&e.path);
    if (tar.s) OPENSSL_cleanse(tar.s, tar.len);
    ge_ds_free(&tar);
    if (!ok) return false;
    /* manifeste puis chaque fichier */
    ge_ds mp = {0};
    sd_join(&mp, to, ST_BACKUP_MANIFEST);
    size_t mn;
    int x;
    uint8_t *mb = slurp(mp.s, &mn, &x);
    ge_ds_free(&mp);
    if (!mb) {
        ge_ds_cat(err, "manifeste absent: ");
        io_err(err, x);
        return false;
    }
    sj *m = sj_parse((const char *)mb, mn);
    free(mb);
    if (!m) {
        ge_ds_cat(err, "manifeste illisible (JSON)");
        return false;
    }
    const sj *files = sj_get(m, "files");
    size_t nf = files && files->kind == SJ_ARR ? sj_len(files) : 0;
    for (size_t k = 0; ok && k < nf; k++) {
        const sj *f = sj_at(files, k);
        const char *rel = "", *want = nullptr;
        size_t rn = 0, wn = 0;
        (void)sj_as_str(sj_get(f, "path"), &rel, &rn);
        bool has_sha = sj_as_str(sj_get(f, "sha256"), &want, &wn);
        ge_ds fp = {0};
        sd_join(&fp, to, rel);
        size_t bn;
        uint8_t *b = slurp(fp.s, &bn, &x);
        ge_ds_free(&fp);
        if (!b) {
            st_ds_printf(err, "%s absent: ", rel);
            io_err(err, x);
            ok = false;
            break;
        }
        ge_ds h = {0};
        sha256_hex(&h, b, bn);
        free(b);
        if (!has_sha || wn != h.len || memcmp(want, h.s, h.len)) {
            st_ds_printf(err, "%s : SHA-256 différent du manifeste", rel);
            ok = false;
        }
        ge_ds_free(&h);
    }
    sj_free(m);
    if (ok) *nout = nf;
    return ok;
}

bool st_backup_keygen(const char *path, ge_ds *pub, ge_ds *err)
{
    uint8_t sk[32], pk[32];
    if (!st_age_generate(sk) || !st_age_public(sk, pk)) {
        OPENSSL_cleanse(sk, sizeof sk);
        ge_ds_cat(err, "tirage de la clé impossible (OpenSSL)");
        return false;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        int e = errno;
        OPENSSL_cleanse(sk, sizeof sk);
        st_ds_printf(err, "%s (existe déjà ?): ", path);
        io_err(err, e);
        return false;
    }
    ge_ds p = {0}, s = {0}, t = {0}, line = {0};
    st_bech32_encode(&p, "age", pk, 32, false);
    st_bech32_encode(&s, "age-secret-key-", sk, 32, true);
    OPENSSL_cleanse(sk, sizeof sk);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    (void)sd_date(&t, (int64_t)ts.tv_sec * 1000, SD_RFC3339_SECS);
    st_ds_printf(&line, "# created: %s\n# public key: %s\n%s\n", t.s ? t.s : "", p.s, s.s);
    OPENSSL_cleanse(s.s, s.len);
    ge_ds_free(&s);
    size_t off = 0;
    bool ok = true;
    while (off < line.len) {
        ssize_t w = write(fd, line.s + off, line.len - off);
        if (w <= 0) {
            io_err(err, errno);
            ok = false;
            break;
        }
        off += (size_t)w;
    }
    if (ok && fsync(fd) != 0) {
        io_err(err, errno);
        ok = false;
    }
    close(fd);
    OPENSSL_cleanse(line.s, line.len);
    ge_ds_free(&line);
    ge_ds_free(&t);
    if (ok)
        ge_ds_catn(pub, p.s, p.len);
    ge_ds_free(&p);
    return ok;
}

/* ---- Status ------------------------------------------------------------------------------ */
void st_bk_status_free(st_bk_status *s)
{
    free(s->at_utc);
    free(s->file);
    free(s->error);
    free(s->next_utc);
    *s = (st_bk_status){0};
}

static void json_str(ge_ds *d, const char *s)
{
    sj *v = sj_str(s);
    if (v) sj_write(d, v);
    sj_free(v);
}

void st_bk_status_line(ge_ds *d, const st_bk_status *s)
{
    ge_ds_cat(d, "{\"at_utc\":");
    json_str(d, s->at_utc ? s->at_utc : "");
    st_ds_printf(d, ",\"ok\":%s", s->ok ? "true" : "false");
    if (s->file) {
        ge_ds_cat(d, ",\"file\":");
        json_str(d, s->file);
    }
    st_ds_printf(d, ",\"size\":%llu,\"files\":%llu,\"skipped\":%llu,\"local\":%s,\"remote\":%s",
                 (unsigned long long)s->size, (unsigned long long)s->files, (unsigned long long)s->skipped,
                 s->local ? "true" : "false", s->remote ? "true" : "false");
    if (s->error) {
        ge_ds_cat(d, ",\"error\":");
        json_str(d, s->error);
    }
    if (s->next_utc) {
        ge_ds_cat(d, ",\"next_utc\":");
        json_str(d, s->next_utc);
    }
    ge_ds_ch(d, '}');
}

static struct {
    bool has;
    st_bk_status s;
} STATUS;

sj *st_backup_status_json(void)
{
    if (!STATUS.has) return sj_null();
    ge_ds d = {0};
    st_bk_status_line(&d, &STATUS.s);
    sj *v = d.s ? sj_parse(d.s, d.len) : nullptr;
    ge_ds_free(&d);
    return v ? v : sj_null();
}

static void status_set(const st_bk_status *s)
{
    st_bk_status c = {.at_utc = st_strdup(s->at_utc ? s->at_utc : ""),
                      .ok = s->ok,
                      .file = s->file ? st_strdup(s->file) : nullptr,
                      .size = s->size,
                      .files = s->files,
                      .skipped = s->skipped,
                      .local = s->local,
                      .remote = s->remote,
                      .error = s->error ? st_strdup(s->error) : nullptr,
                      .next_utc = s->next_utc ? st_strdup(s->next_utc) : nullptr};
    if (STATUS.has) st_bk_status_free(&STATUS.s);
    STATUS.s = c;
    STATUS.has = true;
}

static void status_clear(void)
{
    if (STATUS.has) st_bk_status_free(&STATUS.s);
    STATUS.has = false;
}

/* ---- run_once ---------------------------------------------------------------------------- */
typedef enum { RS_COPY, RS_LSF, RS_DELETE } rstep;

struct st_bk_run {
    struct event_base *base;
    const st_backup_config *cfg;
    char *station, *config_dir, *state_dir;
    char **exclude;
    size_t nex;
    st_bk_done done;
    void *arg;
    st_bk_status st;
    char *slug, *name, *file, *rbase;
    st_rclone *rc;
    rstep step;
    char **olds;
    size_t nolds, iold;
    struct event *later;
    ge_ds remote_err;
    bool has_remote_err;
};

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const char *rclone_bin(void)
{
    const char *b = getenv("STATION_RCLONE");
    return b && ge_utf8_valid(b, strlen(b)) ? b : "rclone";
}

static void run_free(st_bk_run *r)
{
    if (r->rc) st_rclone_cancel(r->rc);
    if (r->later) event_free(r->later);
    free(r->station);
    free(r->config_dir);
    free(r->state_dir);
    for (size_t k = 0; k < r->nex; k++) free(r->exclude[k]);
    free(r->exclude);
    free(r->slug);
    free(r->name);
    free(r->file);
    free(r->rbase);
    for (size_t k = 0; k < r->nolds; k++) free(r->olds[k]);
    free(r->olds);
    ge_ds_free(&r->remote_err);
    st_bk_status_free(&r->st);
    free(r);
}

/* Fin : erreur éventuelle, journal, rappel. */
static void finish(st_bk_run *r, const char *error)
{
    if (error) {
        r->st.ok = false;
        free(r->st.error);
        r->st.error = st_strdup(error);
    }
    ge_ds line = {0}, p = {0};
    st_bk_status_line(&line, &r->st);
    ge_ds_ch(&line, '\n');
    sd_join(&p, r->state_dir, ST_BACKUP_JOURNAL);
    int fd = open(p.s, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
    if (fd >= 0) {
        ssize_t w = write(fd, line.s, line.len);
        (void)w;
        close(fd);
    }
    ge_ds_free(&line);
    ge_ds_free(&p);
    st_bk_done done = r->done;
    void *arg = r->arg;
    st_bk_status st = r->st;
    r->st = (st_bk_status){0};
    r->rc = nullptr;
    run_free(r);
    if (done) done(arg, &st);
    st_bk_status_free(&st);
}

static void remote_done(st_bk_run *r)
{
    if (!r->cfg->dir) unlink(r->file);
    if (r->has_remote_err) {
        char *e = st_ds_take(&r->remote_err);
        finish(r, e ? e : "");
        free(e);
        return;
    }
    r->st.ok = true;
    finish(r, nullptr);
}

static void rclone_cb(void *arg, int rc, const char *text, size_t n);

static bool rclone_go(st_bk_run *r, const char *const *args, size_t na)
{
    ge_ds e = {0};
    r->rc = st_rclone_start(r->base, rclone_bin(), args, na, 0, rclone_cb, r, &e);
    if (!r->rc) {
        /* lancement impossible : erreur de `rclone` rendue comme un échec */
        rclone_cb(r, -1, e.s ? e.s : "", e.len);
        ge_ds_free(&e);
        return false;
    }
    ge_ds_free(&e);
    return true;
}

static void next_delete(st_bk_run *r)
{
    while (r->iold < r->nolds) {
        ge_ds t = {0};
        st_ds_printf(&t, "%s/%s", r->rbase, r->olds[r->iold++]);
        const char *a[] = {"deletefile", t.s};
        r->step = RS_DELETE;
        bool started = rclone_go(r, a, 2);
        ge_ds_free(&t);
        if (started) return;
        /* l'échec a déjà relancé la suite (rappel synchrone) */
        return;
    }
    remote_done(r);
}

static void rclone_cb(void *arg, int rc, const char *text, size_t n)
{
    st_bk_run *r = arg;
    r->rc = nullptr;
    switch (r->step) {
    case RS_COPY:
        if (rc == 0) {
            r->st.remote = true;
            const char *a[] = {"lsf", "--files-only", r->rbase};
            r->step = RS_LSF;
            (void)rclone_go(r, a, 3);
        } else {
            r->has_remote_err = true;
            ge_ds_catn(&r->remote_err, text ? text : "", n);
            remote_done(r);
        }
        return;
    case RS_LSF:
        if (rc == 0) {
            /* lignes taillées, archives de cette station triées */
            char **names = nullptr;
            size_t nn = 0;
            ge_lines it;
            ge_lines_init(&it, text ? text : "", n);
            ge_sv l;
            while (ge_lines_next(&it, &l)) {
                ge_sv t = ge_sv_trim(l);
                char **nv = realloc(names, (nn + 1) * sizeof *nv);
                if (!nv) break;
                names = nv;
                names[nn] = st_strndup(t.p, t.n);
                if (names[nn]) nn++;
            }
            size_t *idx = nullptr, ni = 0;
            if (st_backup_ours((const char *const *)names, nn, r->slug, &idx, &ni) && ni > r->cfg->keep) {
                size_t drop = ni - (size_t)r->cfg->keep;
                r->olds = calloc(drop + 1, sizeof *r->olds);
                for (size_t k = 0; r->olds && k < drop; k++) r->olds[r->nolds++] = st_strdup(names[idx[k]]);
            }
            free(idx);
            for (size_t k = 0; k < nn; k++) free(names[k]);
            free(names);
            next_delete(r);
        } else {
            remote_done(r);
        }
        return;
    case RS_DELETE:
        next_delete(r);
        return;
    }
}

static void later_cb(evutil_socket_t fd, short what, void *arg);

st_bk_run *st_backup_run_once(struct event_base *base, const st_backup_config *cfg, const char *station,
                              const char *config_dir, const char *state_dir, const char *const *exclude, size_t nex,
                              st_bk_done done, void *arg)
{
    st_bk_run *r = calloc(1, sizeof *r);
    if (!r) return nullptr;
    r->base = base;
    r->cfg = cfg;
    r->done = done;
    r->arg = arg;
    r->station = st_strdup(station);
    r->config_dir = st_strdup(config_dir);
    r->state_dir = st_strdup(state_dir);
    r->exclude = calloc(nex + 3, sizeof *r->exclude);
    if (!r->station || !r->config_dir || !r->state_dir || !r->exclude) {
        run_free(r);
        return nullptr;
    }
    for (size_t k = 0; k < nex; k++) r->exclude[r->nex++] = st_strdup(exclude[k]);
    ge_ds at = {0};
    int64_t t0 = now_ms();
    (void)sd_date(&at, t0, SD_RFC3339_SECS);
    r->st.at_utc = st_ds_take(&at);
    /* La suite tourne au premier tour de boucle (le Rust : dans la tâche). */
    r->later = evtimer_new(base, later_cb, r);
    struct timeval tv = {0, 0};
    if (!r->later || evtimer_add(r->later, &tv)) {
        run_free(r);
        return nullptr;
    }
    return r;
}

void st_backup_run_cancel(st_bk_run *r)
{
    if (r) run_free(r);
}

static void later_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_bk_run *r = arg;
    event_free(r->later);
    r->later = nullptr;
    ge_ds e = {0};
    uint8_t(*pks)[32] = nullptr;
    const st_backup_config *cfg = r->cfg;
    if (!st_backup_recipients(cfg->recipients, cfg->n_recipients, &pks, &e)) {
        char *m = st_ds_take(&e);
        finish(r, m ? m : "");
        free(m);
        return;
    }
    ge_ds slug = {0}, name = {0}, tmp = {0}, dir = {0}, file = {0}, part = {0};
    st_backup_slug(&slug, r->station);
    r->slug = st_ds_take(&slug);
    st_ds_printf(&name, "%s%s-", ST_BACKUP_PREFIX, r->slug ? r->slug : "");
    (void)sd_date(&name, now_ms(), SD_COMPACT);
    ge_ds_cat(&name, ST_BACKUP_EXT);
    r->name = st_ds_take(&name);
    sd_join(&tmp, r->state_dir, "sauvegardes-envoi");
    ge_ds_cat(&dir, cfg->dir ? cfg->dir : tmp.s);
    int mk = mkdir_all(dir.s);
    char *error = nullptr;
    if (mk) {
        ge_ds m = {0};
        st_ds_printf(&m, "dossier des sauvegardes %s (clé USB montée ?): ", dir.s);
        io_err(&m, mk);
        error = st_ds_take(&m);
    }
    if (!error) {
        r->exclude[r->nex++] = st_strdup(dir.s);
        r->exclude[r->nex++] = st_strdup(tmp.s);
        sd_join(&file, dir.s, r->name);
        st_ds_printf(&part, "%s.part", file.s);
        st_bk_collected c = {0};
        ge_ds m = {0}, out = {0};
        size_t nfiles = 0;
        bool ok = st_backup_collect(r->config_dir, r->state_dir, (const char *const *)r->exclude, r->nex, &c, &m);
        bool have_c = ok;
        int fd = -1;
        /* Audit ST-14 : le nom du « .part » est prévisible (daté à la seconde). Un « .part » déjà là
         * (par exemple un lien posé dans le dossier vers un fichier d'un autre compte) est retiré,
         * puis le fichier est créé à neuf, en exclusif et sans suivre de lien (backup.rs). */
        if (ok && unlink(part.s) != 0 && errno != ENOENT) {
            io_err(&m, errno);
            ok = false;
        }
        if (ok) {
            fd = open(part.s, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd < 0) {
                io_err(&m, errno);
                ok = false;
            }
        }
        if (ok) ok = st_backup_write_archive(&c, (const uint8_t(*)[32])pks, cfg->n_recipients, r->station,
                                             now_ms() / 1000, &nfiles, &out, &m);
        size_t off = 0;
        while (ok && off < out.len) {
            ssize_t w = write(fd, out.s + off, out.len - off);
            if (w <= 0) {
                io_err(&m, errno);
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        if (ok && fsync(fd) != 0) {
            io_err(&m, errno);
            ok = false;
        }
        struct stat st = {0};
        if (ok && fstat(fd, &st) != 0) {
            io_err(&m, errno);
            ok = false;
        }
        if (fd >= 0) close(fd);
        /* `rename` ne suit aucun lien : ni le « .part », créé ci-dessus, ni un lien posé sous le nom
         * final, qui est remplacé et non suivi. */
        if (ok && rename(part.s, file.s) != 0) {
            io_err(&m, errno);
            ok = false;
        }
        if (ok) {
            r->st.file = st_strdup(r->name);
            r->st.files = nfiles;
            r->st.skipped = c.ns;
            r->st.size = (uint64_t)st.st_size;
        }
        if (have_c) st_bk_collected_free(&c);
        if (out.s) OPENSSL_cleanse(out.s, out.len);
        ge_ds_free(&out);
        if (!ok) error = st_ds_take(&m);
        ge_ds_free(&m);
    }
    free(pks);
    if (!error) r->st.local = cfg->dir != nullptr;
    if (!error && cfg->dir) {
        /* rotation locale */
        DIR *d = opendir(dir.s);
        if (!d) {
            ge_ds m = {0};
            io_err(&m, errno);
            error = st_ds_take(&m);
        } else {
            char **names = nullptr;
            size_t nn = 0;
            struct dirent *de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                char **nv = realloc(names, (nn + 1) * sizeof *nv);
                if (!nv) break;
                names = nv;
                ge_ds l = {0};
                sd_lossy(&l, de->d_name, strlen(de->d_name));
                names[nn] = st_ds_take(&l);
                if (names[nn]) nn++;
            }
            closedir(d);
            size_t *idx = nullptr, ni = 0;
            if (st_backup_ours((const char *const *)names, nn, r->slug, &idx, &ni) && ni > cfg->keep)
                for (size_t k = 0; k < ni - (size_t)cfg->keep; k++) {
                    ge_ds op = {0};
                    sd_join(&op, dir.s, names[idx[k]]);
                    unlink(op.s);
                    ge_ds_free(&op);
                }
            free(idx);
            for (size_t k = 0; k < nn; k++) free(names[k]);
            free(names);
        }
    }
    r->file = st_ds_take(&file);
    ge_ds_free(&slug);
    ge_ds_free(&name);
    ge_ds_free(&tmp);
    ge_ds_free(&dir);
    ge_ds_free(&part);
    if (error) {
        finish(r, error);
        free(error);
        return;
    }
    if (cfg->remote) {
        size_t bl = strlen(cfg->remote);
        while (bl && cfg->remote[bl - 1] == '/') bl--;
        r->rbase = st_strndup(cfg->remote, bl);
        ge_ds t = {0};
        st_ds_printf(&t, "%s/%s", r->rbase, r->name);
        const char *a[] = {"copyto", r->file, t.s};
        r->step = RS_COPY;
        (void)rclone_go(r, a, 3);
        ge_ds_free(&t);
        return;
    }
    r->st.ok = true;
    finish(r, nullptr);
}

/* ---- Boucle ------------------------------------------------------------------------------ */
struct st_bk_loop {
    struct event_base *base;
    const st_backup_config *cfg;
    char *station, *config_dir, *state_dir;
    char **exclude;
    size_t nex;
    struct event *timer;
    st_bk_run *run;
};

static void loop_tick(evutil_socket_t fd, short what, void *arg);

/* `Utc::now() + chrono::Duration::from_std(wait).unwrap_or_default()` : durée hors de
 * `TimeDelta` → 0 ; date hors de chrono (le Rust panique) → inchangée. */
static void set_next(st_bk_status *s, uint64_t wait_s)
{
    ge_ds d = {0};
    int64_t ms;
    uint64_t w = wait_s > (uint64_t)(INT64_MAX / 1000) ? 0 : wait_s;
    if (ckd_add(&ms, now_ms(), (int64_t)w * 1000) || !sd_date(&d, ms, SD_RFC3339_SECS)) {
        ge_ds_free(&d);
        return;
    }
    free(s->next_utc);
    s->next_utc = st_ds_take(&d);
}

static void arm(st_bk_loop *l, uint64_t wait_s)
{
    /* STATUS : état courant (ou par défaut) avec la prochaine sauvegarde */
    st_bk_status cur = {0};
    if (STATUS.has) {
        cur = STATUS.s;
        STATUS.s = (st_bk_status){0};
        STATUS.has = false;
    }
    if (!cur.at_utc) cur.at_utc = st_strdup("");
    set_next(&cur, wait_s);
    status_set(&cur);
    st_bk_status_free(&cur);
    struct timeval tv = {(time_t)(wait_s > 86400u * 365u * 100u ? 86400u * 365u * 100u : wait_s), 0};
    if (evtimer_add(l->timer, &tv)) st_log("warn", "station_core::backup", "minuteur de la sauvegarde indisponible");
}

static void run_done(void *arg, const st_bk_status *st)
{
    st_bk_loop *l = arg;
    l->run = nullptr;
    uint64_t every = (uint64_t)l->cfg->every_h * 3600;
    uint64_t wait;
    if (st->ok) {
        st_log("info", "station_core::backup", "sauvegarde %s : %llu fichiers, %llu octets%s%s", st->file ? st->file : "",
               (unsigned long long)st->files, (unsigned long long)st->size, st->local ? ", copie locale" : "",
               st->remote ? ", dépôt distant" : "");
        wait = every;
    } else {
        st_log("warn", "station_core::backup", "sauvegarde en échec : %s", st->error ? st->error : "?");
        wait = every < 3600 ? every : 3600;
    }
    st_bk_status c = *st;
    c.at_utc = st_strdup(st->at_utc ? st->at_utc : "");
    c.file = st->file ? st_strdup(st->file) : nullptr;
    c.error = st->error ? st_strdup(st->error) : nullptr;
    c.next_utc = nullptr;
    set_next(&c, wait);
    status_set(&c);
    st_bk_status_free(&c);
    arm(l, wait);
}

static void loop_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_bk_loop *l = arg;
    l->run = st_backup_run_once(l->base, l->cfg, l->station, l->config_dir, l->state_dir,
                                (const char *const *)l->exclude, l->nex, run_done, l);
    if (!l->run) arm(l, 3600);
}

st_bk_loop *st_backup_loop_start(struct event_base *base, const st_backup_config *cfg, const char *station,
                                 const char *config_dir, const char *state_dir, const char *const *exclude, size_t nex)
{
    st_bk_loop *l = calloc(1, sizeof *l);
    if (!l) return nullptr;
    l->base = base;
    l->cfg = cfg;
    l->station = st_strdup(station);
    l->config_dir = st_strdup(config_dir);
    l->state_dir = st_strdup(state_dir);
    l->exclude = calloc(nex + 1, sizeof *l->exclude);
    l->timer = evtimer_new(base, loop_tick, l);
    if (!l->station || !l->config_dir || !l->state_dir || !l->exclude || !l->timer) {
        st_backup_loop_stop(l);
        return nullptr;
    }
    for (size_t k = 0; k < nex; k++) l->exclude[l->nex++] = st_strdup(exclude[k]);
    /* STATION_BACKUP_DELAY_S (u64), défaut 300 */
    uint64_t first = 300, v;
    const char *e = getenv("STATION_BACKUP_DELAY_S");
    if (e && ge_utf8_valid(e, strlen(e)) && ge_parse_uint(ge_sv_cstr(e), UINT64_MAX, &v)) first = v;
    arm(l, first);
    return l;
}

/* Propre au C (bouton « Créer une sauvegarde ») : sauvegarde tout de suite, la suivante repart
 * de la fin de celle-ci. Faux si une sauvegarde est déjà en cours. */
int st_backup_loop_now(st_bk_loop *l, ge_ds *err)
{
    if (!l) {
        ge_ds_cat(err, "sauvegarde non réglée");
        return -1;
    }
    if (l->run) return 0;
    /* Les clés publiques se vérifient tout de suite : une sauvegarde qui ne pourrait pas chiffrer
     * n'est pas annoncée comme lancée. */
    uint8_t(*pks)[32] = nullptr;
    ge_ds e = {0};
    bool keys = st_backup_recipients(l->cfg->recipients, l->cfg->n_recipients, &pks, &e);
    free(pks);
    if (!keys) {
        st_ds_printf(err, "clés de chiffrement : %s", e.s ? e.s : "illisibles");
        ge_ds_free(&e);
        return -1;
    }
    ge_ds_free(&e);
    event_del(l->timer);
    loop_tick(-1, 0, l);
    if (!l->run) {
        /* loop_tick a réarmé la boucle pour dans une heure */
        ge_ds_cat(err, "la sauvegarde n'a pas pu démarrer (mémoire ou minuteur) ; nouvel essai dans une heure");
        return -1;
    }
    return 1;
}

bool st_backup_loop_busy(const st_bk_loop *l) { return l && l->run; }

void st_backup_loop_stop(st_bk_loop *l)
{
    if (!l) return;
    if (l->run) st_backup_run_cancel(l->run);
    if (l->timer) event_free(l->timer);
    free(l->station);
    free(l->config_dir);
    free(l->state_dir);
    for (size_t k = 0; k < l->nex; k++) free(l->exclude[k]);
    free(l->exclude);
    free(l);
    status_clear();
}
