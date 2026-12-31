/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/records.rs (voir st_records.h). La décompression gzip suit
 * flate2 1.1.11 (`MultiGzDecoder`) : en-tête lu ici comme `GzHeaderParser` (drapeaux réservés
 * refusés, champs nom et commentaire bornés à 65535 octets, CRC d'en-tête), corps en deflate brut
 * par zlib, contrôle du CRC-32 et de la taille de chaque membre, membres suivants tant qu'il reste
 * des octets. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_records.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <zlib.h>

#include "gnss_engine/ge_crinex.h"
#include "station/st_etats.h"
#include "station/st_files.h"
#include "st_rinex_compte.h"
#include "st_util.h"

void st_record_close(st_record *r)
{
    if (r->parent >= 0) close(r->parent);
    r->parent = -1;
    free(r->name);
    r->name = nullptr;
}

static st_rec_status io(ge_ds *err, int e)
{
    ge_ds_cat(err, strerror(e > 0 ? e : -e));
    return ST_REC_IO;
}

static st_rec_status msg(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return ST_REC_MSG;
}

/* ---- gzip (flate2 MultiGzDecoder) -------------------------------------------------------- */
typedef struct {
    const uint8_t *p;
    size_t n, i;
} cursor;

/* read_into : erreur si la fin arrive avant d'avoir rempli. */
static bool take(cursor *c, uint8_t *b, size_t k)
{
    if (c->n - c->i < k) return false;
    if (b) memcpy(b, c->p + c->i, k);
    c->i += k;
    return true;
}

static bool to_nul(cursor *c, uLong *crc, bool hcrc)
{
    size_t len = 0;
    for (;;) {
        if (c->i >= c->n) return false;
        uint8_t b = c->p[c->i++];
        if (hcrc) *crc = crc32(*crc, &b, 1);
        if (b == 0) return true;
        if (len == 65535) return false; /* « gzip header field too long » */
        len++;
    }
}

static bool header(cursor *c)
{
    uint8_t h[10];
    if (!take(c, h, 10)) return false;
    if (h[0] != 0x1f || h[1] != 0x8b || h[2] != 8 || (h[3] & 0xe0)) return false;
    bool hcrc = h[3] & 0x02;
    uLong crc = crc32(0, Z_NULL, 0);
    if (hcrc) crc = crc32(crc, h, 10);
    if (h[3] & 0x04) {
        uint8_t x[2];
        if (!take(c, x, 2)) return false;
        if (hcrc) crc = crc32(crc, x, 2);
        size_t xlen = (size_t)x[0] | (size_t)x[1] << 8;
        if (c->n - c->i < xlen) return false;
        if (hcrc) crc = crc32(crc, c->p + c->i, (uInt)xlen);
        c->i += xlen;
    }
    if ((h[3] & 0x08) && !to_nul(c, &crc, hcrc)) return false;
    if ((h[3] & 0x10) && !to_nul(c, &crc, hcrc)) return false;
    if (hcrc) {
        uint8_t s[2];
        if (!take(c, s, 2)) return false;
        if (((unsigned)s[0] | (unsigned)s[1] << 8) != (crc & 0xffff)) return false;
    }
    return true;
}

/* Décompresse au plus cap octets dans out. Rend false sur une erreur constatée avant que cap
 * octets soient produits (après, `Take` ne lit plus rien, comme en Rust). */
static bool gunzip(const uint8_t *p, size_t n, size_t cap, ge_ds *out)
{
    cursor c = {p, n, 0};
    ge_ds_catn(out, "", 0);
    for (;;) {
        if (!header(&c)) return false;
        z_stream z = {0};
        if (inflateInit2(&z, -15) != Z_OK) return false;
        uLong crc = crc32(0, Z_NULL, 0);
        uint32_t amount = 0;
        bool ok = false, full = false;
        uint8_t buf[16384];
        for (;;) {
            size_t room = cap - out->len;
            if (room == 0) {
                full = true;
                break;
            }
            z.next_in = (Bytef *)(c.p + c.i);
            size_t avail = c.n - c.i;
            z.avail_in = avail > 65536 ? 65536 : (uInt)avail;
            z.next_out = buf;
            z.avail_out = (uInt)(room < sizeof buf ? room : sizeof buf);
            uInt before_in = z.avail_in, before_out = z.avail_out;
            int r = inflate(&z, Z_NO_FLUSH);
            size_t got = before_out - z.avail_out;
            c.i += before_in - z.avail_in;
            if (got) {
                crc = crc32(crc, buf, (uInt)got);
                amount += (uint32_t)got;
                ge_ds_catn(out, (const char *)buf, got);
            }
            if (r == Z_STREAM_END) {
                ok = true;
                break;
            }
            if (r != Z_OK && r != Z_BUF_ERROR) break; /* flux corrompu */
            if (!got && c.i >= c.n) break;           /* flux incomplet */
        }
        inflateEnd(&z);
        if (full) return true;
        if (!ok || out->oom) return false;
        uint8_t f[8];
        if (!take(&c, f, 8)) return false;
        uint32_t fc = (uint32_t)f[0] | (uint32_t)f[1] << 8 | (uint32_t)f[2] << 16 | (uint32_t)f[3] << 24;
        uint32_t fa = (uint32_t)f[4] | (uint32_t)f[5] << 8 | (uint32_t)f[6] << 16 | (uint32_t)f[7] << 24;
        if (fc != (uint32_t)crc || fa != amount) return false;
        if (c.i >= c.n) return true;
    }
}

static bool has_gz_extension(const char *name)
{
    const char *f = strrchr(name, '/');
    f = f ? f + 1 : name;
    if (!strcmp(f, "..") || !strcmp(f, ".")) return false;
    const char *dot = strrchr(f, '.');
    return dot && dot != f && !strcmp(dot + 1, "gz");
}

st_rec_status st_records_read_check_text(int dirfd, const char *name, uint64_t raw_limit, uint64_t text_limit,
                                         ge_ds *out, ge_ds *err)
{
    int fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return io(err, errno);
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        return io(err, e);
    }
    if (!S_ISREG(st.st_mode) || (uint64_t)st.st_size > raw_limit) {
        close(fd);
        st_ds_printf(err, "contrôle RINEX : fichier ordinaire de %llu octets au plus attendu",
                     (unsigned long long)raw_limit);
        return ST_REC_MSG;
    }
    bool gz = has_gz_extension(name);
    uint64_t want = gz ? raw_limit : (raw_limit < text_limit ? raw_limit : text_limit);
    want = want == UINT64_MAX ? want : want + 1;
    ge_ds raw = {0};
    ge_ds_catn(&raw, "", 0);
    char b[65536];
    while (raw.len < want) {
        uint64_t left = want - raw.len;
        ssize_t r = read(fd, b, left < sizeof b ? (size_t)left : sizeof b);
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            ge_ds_free(&raw);
            return io(err, e);
        }
        if (r == 0) break;
        ge_ds_catn(&raw, b, (size_t)r);
    }
    close(fd);
    if (raw.oom) {
        ge_ds_free(&raw);
        return io(err, ENOMEM);
    }
    if (gz) {
        uint64_t cap = text_limit == UINT64_MAX ? text_limit : text_limit + 1;
        ge_ds t = {0};
        bool ok = gunzip((const uint8_t *)raw.s, raw.len, cap > SIZE_MAX ? SIZE_MAX : (size_t)cap, &t);
        bool compressed_full = raw.len == want; /* compressed.limit() == 0 */
        ge_ds_free(&raw);
        if (!ok || t.oom) {
            ge_ds_free(&t);
            ge_ds_cat(err, "flux gzip invalide");
            return ST_REC_IO;
        }
        if (!ge_utf8_valid(t.s, t.len)) {
            ge_ds_free(&t);
            ge_ds_cat(err, "stream did not contain valid UTF-8");
            return ST_REC_IO;
        }
        if (compressed_full) {
            ge_ds_free(&t);
            return msg(err, "contrôle RINEX : fichier compressé trop long");
        }
        raw = t;
    } else {
        if (!ge_utf8_valid(raw.s, raw.len)) {
            ge_ds_free(&raw);
            ge_ds_cat(err, "stream did not contain valid UTF-8");
            return ST_REC_IO;
        }
        if ((uint64_t)raw.len > raw_limit) {
            ge_ds_free(&raw);
            return msg(err, "contrôle RINEX : fichier trop long");
        }
    }
    if ((uint64_t)raw.len > text_limit) {
        ge_ds_free(&raw);
        return msg(err, "contrôle RINEX : limite de décompression dépassée ; téléchargez le fichier pour analyse "
                        "externe");
    }
    *out = raw;
    return ST_REC_OK;
}

st_rec_status st_records_check_text(int dirfd, const char *name, ge_ds *out, ge_ds *err)
{
    ge_ds t = {0};
    st_rec_status r = st_records_read_check_text(dirfd, name, ST_QC_RAW_BYTES, ST_QC_TEXT_BYTES, &t, err);
    if (r) return r;
    for (size_t i = 0; i < t.len; i++)
        if ((unsigned char)t.s[i] >= 0x80) {
            ge_ds_free(&t);
            return msg(err, "contrôle RINEX : texte ASCII attendu");
        }
    /* text.lines().count() > QC_LINES */
    size_t lines = 0;
    for (size_t i = 0; i < t.len; i++)
        if (t.s[i] == '\n') lines++;
    if (t.len && t.s[t.len - 1] != '\n') lines++;
    if (lines > ST_QC_LINES) {
        ge_ds_free(&t);
        return msg(err, "contrôle RINEX limité à 500000 lignes : téléchargez le fichier pour analyse externe");
    }
    if (t.len >= 3 && !memcmp(t.s, "3.0", 3)) {
        const char *nl = memchr(t.s, '\n', t.len);
        size_t l1 = nl ? (size_t)(nl - t.s) : t.len;
        if (l1 && t.s[l1 - 1] == '\r') l1--;
        if (st_sv_contains((ge_sv){t.s, l1}, "CRINEX VERS")) {
            ge_string o = {0};
            ge_crx_error e = {0};
            int r2 = ge_crx_decompress_limited(t.s, t.len, (size_t)ST_QC_TEXT_BYTES, &o, &e);
            ge_ds_free(&t);
            if (r2) {
                char m[1024];
                size_t k = ge_crx_error_format(&e, m, sizeof m);
                if (k < sizeof m) {
                    ge_ds_cat(err, m);
                } else {
                    char *big = malloc(k + 1);
                    if (big) {
                        (void)ge_crx_error_format(&e, big, k + 1);
                        ge_ds_cat(err, big);
                        free(big);
                    }
                }
                ge_crx_error_free(&e);
                ge_string_free(&o);
                return ST_REC_MSG;
            }
            ge_ds_catn(&t, o.s ? o.s : "", o.len);
            ge_string_free(&o);
            if (t.oom) {
                ge_ds_free(&t);
                return io(err, ENOMEM);
            }
        }
    }
    *out = t;
    return ST_REC_OK;
}

/* ---- dossiers ---------------------------------------------------------------------------- */
static bool record_dir(const st_output *o, const char *base, ge_ds *dir, const char **kind)
{
    if (o->kind == ST_OUT_FILE)
        *kind = "rtcm";
    else if (o->kind == ST_OUT_RINEX)
        *kind = "rinex";
    else
        return false;
    if (o->dir[0] == '/') {
        ge_ds_cat(dir, o->dir);
    } else {
        ge_ds_cat(dir, base);
        if (dir->len && dir->s[dir->len - 1] != '/') ge_ds_ch(dir, '/');
        ge_ds_cat(dir, o->dir);
    }
    ge_ds_catn(dir, "", 0);
    return true;
}

static bool is_day(const char *s)
{
    if (strlen(s) != 8) return false;
    for (int k = 0; k < 8; k++)
        if (s[k] < '0' || s[k] > '9') return false;
    return true;
}

static bool is_name(const char *s, size_t n)
{
    if (!n || n > 120 || s[0] == '.') return false;
    for (size_t k = 0; k < n; k++) {
        unsigned char c = (unsigned char)s[k];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' ||
                  c == '-';
        if (!ok) return false;
    }
    return true;
}

typedef struct {
    char *name;
    bool dir;
} entry;

typedef struct {
    entry *v;
    size_t n, cap;
} entries;

static void entries_free(entries *e)
{
    for (size_t k = 0; k < e->n; k++) free(e->v[k].name);
    free(e->v);
    *e = (entries){0};
}

/* bounded_entries : lecture du dossier ouvert fd (« . », « .. » omis comme read_dir). */
static void bounded_entries(int fd, size_t *remaining, bool *partial, entries *out)
{
    int d = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = d < 0 ? nullptr : fdopendir(d);
    if (!dir) {
        if (d >= 0) close(d);
        *partial = true;
        return;
    }
    struct dirent *de;
    for (;;) {
        errno = 0;
        de = readdir(dir);
        if (!de) {
            if (errno) {
                if (*remaining == 0) {
                    *partial = true;
                } else {
                    (*remaining)--;
                    *partial = true;
                }
            }
            break;
        }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (*remaining == 0) {
            *partial = true;
            break;
        }
        (*remaining)--;
        if (out->n == out->cap) {
            size_t nc = out->cap ? out->cap * 2 : 16;
            entry *nv = realloc(out->v, nc * sizeof *nv);
            if (!nv) {
                *partial = true;
                break;
            }
            out->v = nv;
            out->cap = nc;
        }
        char *nm = st_strdup(de->d_name);
        if (!nm) {
            *partial = true;
            break;
        }
        /* DirEntry::file_type : type de l'entrée elle-même (d_type n'est pas POSIX) */
        struct stat st;
        bool isdir = fstatat(fd, nm, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode);
        out->v[out->n++] = (entry){nm, isdir};
    }
    closedir(dir);
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

typedef struct {
    char *name;
    sj *obj;
} file_item;

static int cmp_file(const void *a, const void *b)
{
    return strcmp(((const file_item *)a)->name, ((const file_item *)b)->name);
}

static void utc_secs(ge_ds *d, const struct timespec *t)
{
    ge_ds s = {0};
    st_rfc3339(&s, (int64_t)t->tv_sec, 0);
    /* to_rfc3339_opts(Secs, true) : « Z » au lieu de « +00:00 » */
    if (s.len >= 6) s.len -= 6;
    ge_ds_catn(d, s.s ? s.s : "", s.len);
    ge_ds_ch(d, 'Z');
    ge_ds_free(&s);
}

/* Pas de lecture du corps ni de décompression dans la boucle réseau. Une
 * copie sans attribut ou un fichier modifié reste proposé dans les archives,
 * mais n'est jamais présenté comme journée complète sur l'Accueil. */
static void list_epochs(sj *file, int dir, const char *day, const char *name, const struct stat *seen)
{
    if (!day || !strstr(name, "_01D") || !strstr(name, "_MO.") || st_mode_herite()) return;
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    struct stat st;
    st_rinex_compte c;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_dev == seen->st_dev &&
              st.st_ino == seen->st_ino && st.st_size == seen->st_size &&
              fgetxattr(fd, ST_RINEX_COMPTE, &c, sizeof c) == (ssize_t)sizeof c;
    close(fd);
    if (!ok || !c.taille || c.taille != (uint64_t)st.st_size || c.secondes != (uint64_t)st.st_mtim.tv_sec ||
        c.nanos != (uint64_t)st.st_mtim.tv_nsec || !c.attendues || c.attendues > 86400 ||
        c.epoques > 86401 || c.debut_utc > INT64_MAX || c.debut_utc % 86400) return;
    time_t start = (time_t)c.debut_utc, now = time(nullptr);
    struct tm utc;
    char date[32];
    if ((uint64_t)start != c.debut_utc || !gmtime_r(&start, &utc) ||
        !strftime(date, sizeof date, "%Y%m%d", &utc) || strcmp(date, day)) return;
    bool closed = now >= 86400 && c.debut_utc <= (uint64_t)now - 86400;
    (void)sj_set(file, "epochs", sj_u64(c.epoques));
    (void)sj_set(file, "expected_epochs", sj_u64(c.attendues));
    (void)sj_set(file, "complete", sj_bool(closed && 100 * c.epoques >= 95 * c.attendues));
}

static sj *list_day(int day_fd, const char *rinex_day, size_t *entries_left, size_t *files_left, bool *partial,
                    uint64_t *size_out)
{
    entries es = {0};
    bounded_entries(day_fd, entries_left, partial, &es);
    file_item *files = calloc(es.n ? es.n : 1, sizeof *files);
    size_t nf = 0;
    for (size_t k = 0; files && k < es.n; k++) {
        const char *name = es.v[k].name;
        size_t ln = strlen(name);
        if (!is_name(name, ln) || (ln >= 4 && !strcmp(name + ln - 4, ".tmp"))) continue;
        struct stat st;
        if (fstatat(day_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            *partial = true;
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        if (*files_left == 0) {
            *partial = true;
            break;
        }
        (*files_left)--;
        sj *f = sj_obj();
        ge_ds m = {0};
        utc_secs(&m, &st.st_mtim);
        if (f) {
            (void)sj_set(f, "name", sj_str(name));
            (void)sj_set(f, "size", sj_u64((uint64_t)st.st_size));
            (void)sj_set(f, "modified_utc", sj_strn(m.s ? m.s : "", m.len));
            list_epochs(f, day_fd, rinex_day, name, &st);
        }
        ge_ds_free(&m);
        files[nf++] = (file_item){(char *)name, f};
    }
    if (files) qsort(files, nf, sizeof *files, cmp_file);
    sj *arr = sj_arr();
    uint64_t size = 0;
    for (size_t k = 0; k < nf; k++) {
        uint64_t s = 0;
        if (sj_as_u64(sj_get(files[k].obj, "size"), &s)) size = ckd_add(&size, size, s) ? UINT64_MAX : size;
        if (arr)
            (void)sj_push(arr, files[k].obj);
        else
            sj_free(files[k].obj);
    }
    free(files);
    entries_free(&es);
    *size_out = size;
    return arr;
}

#define CAMP_DAYS 8u /* Sept journées UTC terminées et aujourd'hui. */
static sj *list_period(const st_config *cfg, const char *base, size_t entries_left, size_t files_left,
                       size_t days_left, size_t outputs_max, const char (*period)[9])
{
    sj *outs = sj_arr();
    bool partial = false;
    size_t nouts = 0;
    for (size_t pi = 0; outs && pi < cfg->n_pipelines; pi++) {
        const st_pipeline *p = &cfg->pipelines[pi];
        bool stop = false;
        for (size_t k = 0; k < p->n_outputs; k++) {
            const st_output *o = &p->outputs[k];
            ge_ds dir = {0};
            const char *kind;
            if (!record_dir(o, base, &dir, &kind)) continue;
            if (nouts == outputs_max) {
                partial = true;
                ge_ds_free(&dir);
                stop = true;
                break;
            }
            sj *days = sj_arr();
            uint64_t total = 0;
            int root = st_ad_open(dir.s);
            bool unavailable = root < 0;
            if (root >= 0) {
                entries es = {0};
                /* En prévision, ouvrir directement les huit dates : même les noms des
                 * anciens dossiers n'entament pas le budget de lecture. */
                char **names = nullptr;
                size_t nn = period ? CAMP_DAYS : 0;
                if (!period) {
                    bounded_entries(root, &entries_left, &partial, &es);
                    names = calloc(es.n ? es.n : 1, sizeof *names);
                    for (size_t e = 0; names && e < es.n; e++)
                        if (es.v[e].dir && is_day(es.v[e].name)) names[nn++] = es.v[e].name;
                    if (names) qsort(names, nn, sizeof *names, cmp_str);
                }
                for (size_t e = nn; e-- > 0;) {
                    const char *day = period ? period[e] : names[e];
                    if (days_left == 0) {
                        partial = true;
                        break;
                    }
                    int dfd = st_ad_child(root, day);
                    if (period && dfd == -ENOENT) continue;
                    days_left--;
                    if (dfd < 0) {
                        partial = true;
                        continue;
                    }
                    uint64_t size = 0;
                    sj *files = list_day(dfd, o->kind == ST_OUT_RINEX ? day : nullptr,
                                         &entries_left, &files_left, &partial, &size);
                    close(dfd);
                    total = ckd_add(&total, total, size) ? UINT64_MAX : total;
                    sj *d = sj_obj();
                    if (d) {
                        (void)sj_set(d, "day", sj_str(day));
                        (void)sj_set(d, "files", files ? files : sj_null());
                        (void)sj_set(d, "size", sj_u64(size));
                    } else {
                        sj_free(files);
                    }
                    if (days && d) (void)sj_push(days, d);
                }
                free(names);
                entries_free(&es);
                close(root);
            } else {
                partial = true;
            }
            sj *out = sj_obj();
            if (out) {
                ge_ds label = {0};
                st_output_label(&label, o);
                (void)sj_set(out, "pipeline", sj_str(p->id));
                (void)sj_set(out, "index", sj_u64(k));
                (void)sj_set(out, "kind", sj_str(kind));
                (void)sj_set(out, "label", sj_strn(label.s ? label.s : "", label.len));
                (void)sj_set(out, "dir", sj_strn(dir.s, dir.len));
                (void)sj_set(out, "size", sj_u64(total));
                (void)sj_set(out, "days", days ? days : sj_null());
                (void)sj_set(out, "unavailable", sj_bool(unavailable));
                (void)sj_set(out, "keep_days", sj_u64(o->keep_days));
                ge_ds_free(&label);
                (void)sj_push(outs, out);
            } else {
                sj_free(days);
            }
            nouts++;
            ge_ds_free(&dir);
        }
        if (stop) break;
    }
    sj *r = sj_obj();
    if (!r || !outs) {
        sj_free(r);
        sj_free(outs);
        return nullptr;
    }
    (void)sj_set(r, "recordings", outs);
    (void)sj_set(r, "partial", sj_bool(partial));
    return r;
}

sj *st_records_list_bounded(const st_config *cfg, const char *base, size_t entries_left, size_t files_left,
                            size_t days_left, size_t outputs_max)
{
    return list_period(cfg, base, entries_left, files_left, days_left, outputs_max, nullptr);
}

sj *st_records_campagne(const st_config *cfg, const char *base, int64_t now_ms)
{
    char period[CAMP_DAYS][9];
    for (size_t i = 0; i < CAMP_DAYS; i++) {
        int64_t s = now_ms / 1000 - (int64_t)i * 86400;
        time_t t = (time_t)s;
        struct tm utc;
        char *date = period[CAMP_DAYS - 1 - i];
        if (s < 0 || (int64_t)t != s || !gmtime_r(&t, &utc) || !strftime(date, sizeof period[0], "%Y%m%d", &utc))
            return nullptr;
    }
    return list_period(cfg, base, ST_LIST_ENTRIES, ST_LIST_FILES, ST_LIST_DAYS, ST_LIST_OUTPUTS, period);
}

sj *st_records_list(const st_config *cfg, const char *base)
{
    return st_records_list_bounded(cfg, base, ST_LIST_ENTRIES, ST_LIST_FILES, ST_LIST_DAYS, ST_LIST_OUTPUTS);
}

st_rec_status st_records_resolve(const st_config *cfg, const char *base, const char *pipeline, size_t index,
                                 const char *rel, st_record *out, ge_ds *err)
{
    *out = (st_record){-1, nullptr};
    const st_pipeline *p = nullptr;
    for (size_t k = 0; k < cfg->n_pipelines && !p; k++)
        if (!strcmp(cfg->pipelines[k].id, pipeline)) p = &cfg->pipelines[k];
    if (!p) {
        st_ds_printf(err, "chaîne %s inconnue", pipeline);
        return ST_REC_MSG;
    }
    if (index >= p->n_outputs) {
        st_ds_printf(err, "sortie %zu inconnue", index);
        return ST_REC_MSG;
    }
    ge_ds dir = {0};
    const char *kind;
    if (!record_dir(&p->outputs[index], base, &dir, &kind)) return msg(err, "cette sortie n'est pas un enregistrement");
    const char *s1 = strchr(rel, '/');
    size_t dl = s1 ? (size_t)(s1 - rel) : strlen(rel);
    const char *name = s1 ? s1 + 1 : nullptr;
    size_t nl = name ? strcspn(name, "/") : 0;
    char day[16] = "";
    bool bad = (name && name[nl] == '/') || dl != 8;
    if (!bad) {
        memcpy(day, rel, 8);
        bad = !is_day(day) || (name && !is_name(name, nl));
    }
    if (bad) {
        ge_ds_free(&dir);
        return msg(err, "chemin invalide (AAAAMMJJ ou AAAAMMJJ/fichier)");
    }
    int root = st_ad_open(dir.s);
    ge_ds_free(&dir);
    if (root < 0) return msg(err, "dossier d'enregistrement non ordinaire");
    int parent = root;
    if (name) {
        parent = st_ad_child(root, day);
        close(root);
        if (parent < 0) return io(err, parent);
    }
    const char *leaf = name ? name : day;
    struct stat st;
    if (fstatat(parent, leaf, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        int e = errno;
        close(parent);
        return io(err, e);
    }
    if (!(name ? S_ISREG(st.st_mode) : S_ISDIR(st.st_mode))) {
        close(parent);
        return msg(err, "enregistrement non ordinaire");
    }
    out->parent = parent;
    out->name = st_strdup(leaf);
    if (!out->name) {
        st_record_close(out);
        return io(err, ENOMEM);
    }
    return ST_REC_OK;
}

/* remove_dir_all : contenu retiré sans suivre les liens, puis le dossier. */
static int remove_tree(int parent, const char *name)
{
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -errno;
    DIR *d = fdopendir(fd);
    if (!d) {
        int e = -errno;
        close(fd);
        return e;
    }
    int r = 0;
    struct dirent *de;
    while (!r && (errno = 0, de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        struct stat st;
        bool isdir = fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode);
        if (isdir)
            r = remove_tree(fd, de->d_name);
        else if (unlinkat(fd, de->d_name, 0) != 0 && errno != ENOENT)
            r = -errno;
    }
    if (!r && errno) r = -errno;
    closedir(d);
    if (!r && unlinkat(parent, name, AT_REMOVEDIR) != 0 && errno != ENOENT) r = -errno;
    return r;
}

bool st_records_in_progress(const char *rel, int64_t now_s)
{
    time_t t = (time_t)now_s;
    struct tm g;
    char day[32], file[32];
    if (!gmtime_r(&t, &g) || !strftime(day, sizeof day, "%Y%m%d", &g) ||
        !strftime(file, sizeof file, "%Y%m%d/%H.rtcm3", &g))
        return false;
    if (!strcmp(rel, day) || !strcmp(rel, file)) return true;
    /* Suite de l'heure à côté d'un fichier déjà là : « HH-2.rtcm3 », « HH-3.rtcm3 »… */
    size_t h = strlen(file) - strlen(".rtcm3");
    if (strncmp(rel, file, h) || rel[h] != '-') return false;
    size_t k = strspn(rel + h + 1, "0123456789");
    return k && !strcmp(rel + h + 1 + k, ".rtcm3");
}

st_rec_status st_records_delete(int dirfd, const char *name, uint64_t *freed, ge_ds *err)
{
    struct stat m;
    if (fstatat(dirfd, name, &m, AT_SYMLINK_NOFOLLOW) != 0) return io(err, errno);
    if (S_ISREG(m.st_mode)) {
        if (unlinkat(dirfd, name, 0) != 0) return io(err, errno);
        *freed = (uint64_t)m.st_size;
        return ST_REC_OK;
    }
    if (S_ISDIR(m.st_mode)) {
        int fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) return io(err, errno);
        DIR *d = fdopendir(fd);
        if (!d) {
            int e = errno;
            close(fd);
            return io(err, e);
        }
        uint64_t size = 0;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            struct stat st;
            if (fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode))
                size += (uint64_t)st.st_size; /* somme du Rust (sans contrôle en release) */
        }
        closedir(d);
        int r = remove_tree(dirfd, name);
        if (r) return io(err, r);
        *freed = size;
        return ST_REC_OK;
    }
    return msg(err, "ni fichier ni dossier");
}
