/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/update.rs : parties pures et bascule A/B sur disque (voir
 * include/station/st_update.h). POSIX.1-2008 (openat, mkdirat, symlinkat, renameat, linkat) et
 * flock de Linux pour `File::try_lock` ; OpenSSL pour SHA-256 et Ed25519. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "station/st_update.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include "station/st_files.h"
#include "../../station-miseenroute/src/sm_util.h"
#include "station/st_system.h"
#include "station/st_uiauth.h"
#include "../../station/src/st_util.h"

#include "c_port/rtkc_noms.h"

const char *st_upd_identity(bool master, char arch[32])
{
#if defined(__x86_64__)
    const char *a = "x86_64";
#elif defined(__aarch64__)
    const char *a = "aarch64";
#elif defined(__arm__)
    const char *a = "armv7";
#elif defined(__i386__)
    const char *a = "x86";
#else
    const char *a = "unknown";
#endif
#if defined(__GLIBC__)
    const char *env = "gnu";
#else
    const char *env = "musl";
#endif
    snprintf(arch, 32, "%s-%s", a, env);
    return master ? "master" : "station";
}

void st_upd_sha256_hex(const void *p, size_t n, char out[65])
{
    uint8_t h[32];
    SHA256(p, n, h);
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

static bool decode(const char *s, size_t n, uint8_t **out, size_t *on)
{
    static const char P[] = "ed25519:";
    if (n < 8 || memcmp(s, P, 8) != 0) return false;
    ge_ds e = {0};
    int r = st_b64_decode(s + 8, n - 8, out, on, &e);
    ge_ds_free(&e);
    return r == 0;
}

bool st_upd_public_key_valid(const char *key, size_t n)
{
    if (n != 52) return false;
    uint8_t *b = nullptr;
    size_t bn = 0;
    bool ok = decode(key, n, &b, &bn) && bn == 32;
    free(b);
    return ok;
}

/* ---- SemVer 1.0.28 ----------------------------------------------------------------------- */

static bool numeric(const char **p, const char *end, uint64_t *v)
{
    size_t len = 0;
    uint64_t x = 0;
    while (*p + len < end && (*p)[len] >= '0' && (*p)[len] <= '9') {
        if (x == 0 && len > 0) return false; /* LeadingZero */
        if (ckd_mul(&x, x, 10u) || ckd_add(&x, x, (uint64_t)((*p)[len] - '0'))) return false;
        len++;
    }
    if (!len) return false;
    *p += len;
    *v = x;
    return true;
}

static bool is_ident(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || (c >= '0' && c <= '9'); }

/* `identifier(input, pos)` : longueur acceptée dans *len ; faux si erreur. */
static bool identifier(const char *s, const char *end, bool pre, size_t *len)
{
    size_t acc = 0, seg = 0;
    bool nondigit = false;
    for (;;) {
        const char *q = s + acc + seg;
        char c = q < end ? *q : 0;
        bool have = q < end;
        if (have && is_ident(c)) {
            if (!(c >= '0' && c <= '9')) nondigit = true;
            seg++;
            continue;
        }
        if (seg == 0) {
            if (acc == 0 && !(have && c == '.')) {
                *len = 0;
                return true;
            }
            return false;
        }
        if (pre && seg > 1 && !nondigit && s[acc] == '0') return false;
        acc += seg;
        if (have && c == '.') {
            acc++;
            seg = 0;
            nondigit = false;
        } else {
            *len = acc;
            return true;
        }
    }
}

bool st_semver_parse(const char *s, size_t n, st_semver *out)
{
    const char *p = s, *end = s + n;
    if (n == 0) return false;
    *out = (st_semver){0};
    if (!numeric(&p, end, &out->major) || p >= end || *p++ != '.') return false;
    if (!numeric(&p, end, &out->minor) || p >= end || *p++ != '.') return false;
    if (!numeric(&p, end, &out->patch)) return false;
    if (p == end) return true;
    if (*p == '-') {
        p++;
        size_t l;
        if (!identifier(p, end, true, &l) || l == 0) return false;
        out->pre = p;
        out->pre_n = l;
        p += l;
    }
    if (p < end && *p == '+') {
        p++;
        size_t l;
        if (!identifier(p, end, false, &l) || l == 0) return false;
        p += l;
    }
    return p == end;
}

static int cmpu(uint64_t a, uint64_t b) { return a < b ? -1 : a > b; }

static int cmp_bytes(const char *a, size_t an, const char *b, size_t bn)
{
    int c = memcmp(a, b, an < bn ? an : bn);
    if (c) return c < 0 ? -1 : 1;
    return cmpu(an, bn);
}

static bool all_digits(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

int st_semver_cmp_precedence(const st_semver *a, const st_semver *b)
{
    int c = cmpu(a->major, b->major);
    if (!c) c = cmpu(a->minor, b->minor);
    if (!c) c = cmpu(a->patch, b->patch);
    if (c) return c;
    if (!a->pre_n && !b->pre_n) return 0;
    if (!a->pre_n) return 1;
    if (!b->pre_n) return -1;
    const char *pa = a->pre, *ea = a->pre + a->pre_n, *pb = b->pre, *eb = b->pre + b->pre_n;
    for (;;) {
        if (pa > ea) return pb > eb ? 0 : -1; /* lhs épuisé */
        const char *xa = memchr(pa, '.', (size_t)(ea - pa));
        if (!xa) xa = ea;
        if (pb > eb) return 1;
        const char *xb = memchr(pb, '.', (size_t)(eb - pb));
        if (!xb) xb = eb;
        size_t la = (size_t)(xa - pa), lb = (size_t)(xb - pb);
        bool da = all_digits(pa, la), db = all_digits(pb, lb);
        int o;
        if (da && db) {
            o = cmpu(la, lb);
            if (!o) o = cmp_bytes(pa, la, pb, lb);
        } else if (da) {
            return -1;
        } else if (db) {
            return 1;
        } else {
            o = cmp_bytes(pa, la, pb, lb);
        }
        if (o) return o;
        pa = xa + 1;
        pb = xb + 1;
    }
}

/* ---- check_announce, check_binary ------------------------------------------------------- */

static const sj NUL = {.kind = SJ_NULL};
static const sj *at(const sj *o, const char *k)
{
    const sj *v = o ? sj_get(o, k) : nullptr;
    return v ? v : &NUL;
}

static bool str_of(const sj *v, const char **p, size_t *n) { return v && sj_as_str(v, p, n); }

bool st_upd_check_announce(const sj *body, const char *key, const char *edition, const char *arch,
                           const char *current, ge_ds *err)
{
    int64_t id;
    uint64_t cw;
    const sj *cws = at(body, "confirm_within_s");
    if (!(sj_as_i64(at(body, "update_id"), &id) && id > 0) ||
        (!sj_is_null(cws) && !(sj_as_u64(cws, &cw) && cw >= 1 && cw <= 999999999))) {
        ge_ds_cat(err, "identifiant ou délai de confirmation hors limites");
        return false;
    }
    const sj *r = at(body, "release"), *m = at(r, "manifest");
    if (m->kind != SJ_OBJ) {
        ge_ds_cat(err, "manifeste absent");
        return false;
    }
    static const char *const K[] = {"version", "edition", "arch", "size", "sha256"};
    for (size_t i = 0; i < 5; i++)
        if (!sj_eq(at(r, K[i]), at(m, K[i]))) {
            st_ds_printf(err, "annonce et manifeste diffèrent sur %s", K[i]);
            return false;
        }
    const char *sig = "";
    size_t sn = 0;
    if (!str_of(at(r, "signature"), &sig, &sn)) sig = "", sn = 0;
    if (!st_update_verify(key, strlen(key), m, sig, sn)) {
        ge_ds_cat(err, "signature du manifeste invalide");
        return false;
    }
    const char *e, *a;
    size_t en, an;
    bool he = str_of(at(m, "edition"), &e, &en), ha = str_of(at(m, "arch"), &a, &an);
    if (!(he && en == strlen(edition) && memcmp(e, edition, en) == 0) ||
        !(ha && an == strlen(arch) && memcmp(a, arch, an) == 0)) {
        ge_ds_cat(err, "édition ou architecture étrangère (");
        if (he) ge_ds_catn(err, e, en);
        else ge_ds_ch(err, '?');
        ge_ds_ch(err, '/');
        if (ha) ge_ds_catn(err, a, an);
        else ge_ds_ch(err, '?');
        st_ds_printf(err, " ≠ %s/%s)", edition, arch);
        return false;
    }
    const char *v = "";
    size_t vn = 0;
    if (!str_of(at(m, "version"), &v, &vn)) v = "", vn = 0;
    st_semver cand, inst;
    if (!st_semver_parse(v, vn, &cand)) {
        ge_ds_cat(err, "version annoncée non conforme à SemVer");
        return false;
    }
    if (!st_semver_parse(current, strlen(current), &inst)) {
        ge_ds_cat(err, "version installée non conforme à SemVer");
        return false;
    }
    if (st_semver_cmp_precedence(&cand, &inst) <= 0) {
        ge_ds_cat(err, "version déjà installée ou antérieure");
        return false;
    }
    uint64_t size = 0;
    if (!sj_as_u64(at(m, "size"), &size)) size = 0;
    const char *h;
    size_t hn;
    if (size == 0 || size > ST_UPD_MAX_BINARY_BYTES || !str_of(at(m, "sha256"), &h, &hn) || hn != 64) {
        ge_ds_cat(err, "taille ou empreinte invalide");
        return false;
    }
    return true;
}

bool st_upd_check_binary(const uint8_t *p, size_t n, const sj *manifest, ge_ds *err)
{
    uint64_t size = 0;
    if (!sj_as_u64(at(manifest, "size"), &size)) size = 0;
    if ((uint64_t)n != size) {
        st_ds_printf(err, "taille %zu ≠ ", n);
        sj_write(err, at(manifest, "size"));
        return false;
    }
    char h[65];
    st_upd_sha256_hex(p, n, h);
    const char *w = "";
    size_t wn = 0;
    if (!str_of(at(manifest, "sha256"), &w, &wn)) w = "", wn = 0;
    if (wn != 64 || memcmp(h, w, 64) != 0) {
        ge_ds_cat(err, "SHA-256 différent du manifeste");
        return false;
    }
    if (n < 4 || memcmp(p, "\x7f" "ELF", 4) != 0) {
        ge_ds_cat(err, "pas un exécutable ELF");
        return false;
    }
    return true;
}

static bool alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

bool st_upd_version_name_ok(const char *v, size_t n)
{
    if (n == 0 || n > 128 || !alnum(v[0])) return false;
    for (size_t i = 0; i < n; i++)
        if (!alnum(v[i]) && v[i] != '.' && v[i] != '-' && v[i] != '+') return false;
    static const char *const R[] = {"current", "previous", "system", "history"};
    for (size_t i = 0; i < 4; i++)
        if (n == strlen(R[i]) && memcmp(v, R[i], n) == 0) return false;
    return true;
}

/* ---- read_json ---------------------------------------------------------------------------- */

static sj *read_json_fd(int fd)
{
    if (fd < 0) return nullptr;
    struct stat st;
    sj *v = nullptr;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= 65536) {
        char *buf = malloc(65537);
        size_t got = 0;
        bool ok = buf != nullptr;
        while (ok && got < 65537) {
            ssize_t r = read(fd, buf + got, 65537 - got);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) ok = false;
            if (r <= 0) break;
            got += (size_t)r;
        }
        if (ok && got <= 65536) {
            v = sj_parse(buf, got);
            if (v && v->kind != SJ_OBJ) {
                sj_free(v);
                v = nullptr;
            }
        }
        free(buf);
    }
    close(fd);
    return v;
}

sj *st_upd_read_json(const char *path)
{
    return read_json_fd(open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
}

static sj *read_json_at(int dir, const char *name)
{
    return read_json_fd(openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
}

/* ---- bascule A/B -------------------------------------------------------------------------- */

void st_upd_uuid4(char out[37])
{
    uint8_t r[16];
    if (RAND_bytes(r, 16) != 1) memset(r, 0, 16);
    r[6] = (uint8_t)((r[6] & 0x0f) | 0x40);
    r[8] = (uint8_t)((r[8] & 0x3f) | 0x80);
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3],
             r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
}

/* Erreur d'entrée-sortie (errno positif) : faux, texte de std::io::Error. */
static bool io(ge_ds *err, int e)
{
    sm_io_text(err, e < 0 ? -e : e);
    return false;
}

static bool fail(ge_ds *err, const char *msg)
{
    ge_ds_cat(err, msg);
    return false;
}

static int open_dir_at(int dir, const char *name)
{
    int fd = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}

/* `VersionDirectory::versions(base)` : descripteur de `<base>/bin`, ou -errno. */
int st_upd_versions(const char *base)
{
    int b = st_ad_create(base);
    if (b < 0) return b;
    int r = 0;
    if (mkdirat(b, "bin", 0777) == 0) {
        if (fsync(b) != 0) r = -errno;
    } else if (errno != EEXIST) {
        r = -errno;
    }
    int fd = r ? r : open_dir_at(b, "bin");
    close(b);
    return fd;
}

/* `private_update_lock` : descripteur verrouillé, ou -1 (err rempli). */
static int update_lock(int bin, ge_ds *err, int *ouverture)
{
    int fd = openat(bin, ".update.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (ouverture) *ouverture = errno;
        io(err, errno);
        return -1;
    }
    struct stat st;
    const char *why = nullptr;
    if (fstat(fd, &st) != 0) {
        io(err, errno);
        close(fd);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) why = "verrou de mise à jour invalide";
    else if (st.st_nlink != 1 || (st.st_mode & 077) || st.st_uid != geteuid()) why = "verrou de mise à jour non privé";
    if (why) {
        fail(err, why);
        close(fd);
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK) fail(err, "try_lock failed because the operation would block");
        else io(err, errno);
        close(fd);
        return -1;
    }
    return fd;
}

static int copy_fd(int out, int in)
{
    char buf[65536];
    for (;;) {
        ssize_t r = read(in, buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return errno;
        if (r == 0) return 0;
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(out, buf + off, (size_t)r - off);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) return w < 0 ? errno : EIO;
            off += (size_t)w;
        }
    }
}

static int write_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t w = write(fd, c, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return w < 0 ? errno : EIO;
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

/* `write_executable_new(dir/name, reader)` : 0 ou errno. src < 0 : octets (p, n). */
static int write_exec_new(int dir, const char *name, int src, const void *p, size_t n)
{
    int fd = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0755);
    if (fd < 0) return errno;
    int e = src >= 0 ? copy_fd(fd, src) : write_all(fd, p, n);
    if (!e && fsync(fd) != 0) e = errno;
    close(fd);
    return e;
}

static int self_snapshot(void *ctx)
{
    (void)ctx;
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}

/* Sous le verrou de mise à jour, reprendre uniquement une copie inachevée.
 * Ne jamais suivre un lien de dossier ni vider un répertoire étranger. */
static bool retry_dir(int bin, const char *name, const char *current, ge_ds *err)
{
    char previous[160];
    ssize_t n = readlinkat(bin, "previous", previous, sizeof previous - 1);
    if (n < 0 && errno != ENOENT) return fail(err, "lien précédent illisible");
    previous[n < 0 ? 0 : n] = 0;
    if (n >= 0 && strcmp(previous, "system") && !st_upd_version_name_ok(previous, (size_t)n))
        return fail(err, "lien précédent hors versions");
    if (!strcmp(name, current) || !strcmp(name, previous)) return fail(err, "version encore utilisée");
    int dir = open_dir_at(bin, name);
    if (dir < 0) return fail(err, "dossier de version inaccessible");
    DIR *contents = fdopendir(dir);
    if (!contents) {
        close(dir);
        return fail(err, "dossier de version illisible");
    }
    errno = 0;
    struct dirent *entry;
    while ((entry = readdir(contents))) {
        const char *item = entry->d_name;
        if (strcmp(item, ".") && strcmp(item, "..") && strcmp(item, "rtkc-station")) {
            closedir(contents);
            return fail(err, "autre fichier dans le dossier de version");
        }
    }
    if (errno) {
        closedir(contents);
        return fail(err, "lecture du dossier de version interrompue");
    }
    struct stat st;
    bool ok = fstatat(dir, "rtkc-station", &st, AT_SYMLINK_NOFOLLOW) == 0
                  ? S_ISREG(st.st_mode) && unlinkat(dir, "rtkc-station", 0) == 0
                  : errno == ENOENT;
    closedir(contents);
    if (!ok || unlinkat(bin, name, AT_REMOVEDIR) || mkdirat(bin, name, 0777))
        return fail(err, "impossible de reprendre la copie du programme");
    return true;
}

bool st_upd_apply(const char *base_dir, const char *version, size_t vn, const uint8_t *bytes, size_t n,
                  const sj *pending, st_upd_snapshot_fn snap, void *ctx, ge_ds *err)
{
    const char *motif = st_upd_suspension();
    if (motif) return fail(err, motif);
    if (!st_upd_version_name_ok(version, vn)) return fail(err, "nom de version invalide");
    ge_ds pb = {0};
    sj_write_pretty(&pb, pending);
    if (!pending || pending->kind != SJ_OBJ || pb.len > 64 * 1024) {
        ge_ds_free(&pb);
        return fail(err, "marqueur invalide");
    }
    bool ok = false;
    int bin = st_upd_versions(base_dir), lock = -1, old = -1, sys = -1, vd = -1, src = -1, tmpfd = -1;
    char id[37], prev[160], prev_tmp[64], new_link[64], pend_tmp[64], sysname[48];
    if (bin < 0) {
        io(err, bin);
        goto out;
    }
    lock = update_lock(bin, err, nullptr);
    if (lock < 0) goto out;
    struct stat st;
    if (fstatat(bin, "pending.json", &st, AT_SYMLINK_NOFOLLOW) == 0) {
        fail(err, "une mise à jour attend déjà confirmation ou revue");
        goto out;
    } else if (errno != ENOENT) {
        io(err, errno);
        goto out;
    }
    ssize_t ln = readlinkat(bin, "current", prev, sizeof prev - 1);
    if (ln >= 0) {
        if ((size_t)ln >= sizeof prev - 1) ln = 0; /* au-delà de 128 octets : jamais un nom accepté */
        prev[ln] = 0;
        if (!st_upd_version_name_ok(prev, (size_t)ln) && strcmp(prev, "system") != 0) {
            fail(err, "lien courant hors versions");
            goto out;
        }
        old = open_dir_at(bin, prev);
        if (old < 0) {
            io(err, old);
            goto out;
        }
        if (fstatat(old, "rtkc-station", &st, AT_SYMLINK_NOFOLLOW) != 0) {
            io(err, errno);
            goto out;
        }
        if (!S_ISREG(st.st_mode)) {
            fail(err, "ancien binaire non ordinaire");
            goto out;
        }
    } else if (errno == ENOENT) {
        if (fstatat(bin, "system", &st, AT_SYMLINK_NOFOLLOW) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                fail(err, "ancien dossier de secours non ordinaire");
                goto out;
            }
        } else if (errno != ENOENT) {
            io(err, errno);
            goto out;
        }
        st_upd_uuid4(id);
        snprintf(sysname, sizeof sysname, "system-%s", id);
        if (mkdirat(bin, sysname, 0777) != 0 || fsync(bin) != 0) {
            io(err, errno);
            goto out;
        }
        sys = open_dir_at(bin, sysname);
        if (sys < 0) {
            io(err, sys);
            goto out;
        }
        src = snap ? snap(ctx) : self_snapshot(nullptr);
        if (src < 0) {
            io(err, src);
            goto out;
        }
        int e = write_exec_new(sys, "rtkc-station", src, nullptr, 0);
        if (!e && fsync(sys) != 0) e = errno;
        if (e) {
            io(err, e);
            goto out;
        }
        snprintf(prev, sizeof prev, "%s", sysname);
    } else {
        io(err, errno);
        goto out;
    }
    {
        char vname[129];
        memcpy(vname, version, vn);
        vname[vn] = 0;
        if (mkdirat(bin, vname, 0777) != 0) {
            int cause = errno;
            /* Le Hub emploie la version nue. L’installation manuelle y ajoute
             * huit chiffres de l’empreinte. Dans les deux cas, vérifier aussi
             * le nom de version et l’empreinte complète dans le marqueur. */
            char digest[65];
            st_upd_sha256_hex(bytes, n, digest);
            const char *label, *hash;
            size_t len, hn;
            if (cause != EEXIST ||
                !str_of(at(pending, "sha256"), &hash, &hn) || hn != 64 || memcmp(hash, digest, hn) ||
                !str_of(at(pending, "version"), &label, &len) || !len || len > vn || memcmp(label, vname, len) ||
                !(len == vn || (vn - len == 9 && vname[len] == '-' && !memcmp(vname + len + 1, digest, 8)))) {
                io(err, cause);
                goto out;
            }
            if (!retry_dir(bin, vname, prev, err)) goto out;
        }
        vd = open_dir_at(bin, vname);
        if (vd < 0) {
            io(err, vd);
            goto out;
        }
        int e = write_exec_new(vd, "rtkc-station", -1, bytes, n);
        if (!e && fsync(vd) != 0) e = errno;
        if (!e && fsync(bin) != 0) e = errno;
        if (e) {
            io(err, e);
            goto out;
        }
        st_upd_uuid4(id);
        snprintf(prev_tmp, sizeof prev_tmp, ".previous-%s", id);
        if (symlinkat(prev, bin, prev_tmp) != 0 || renameat(bin, prev_tmp, bin, "previous") != 0) {
            io(err, errno);
            goto out;
        }
        snprintf(new_link, sizeof new_link, ".current-%s", id);
        if (symlinkat(vname, bin, new_link) != 0) {
            io(err, errno);
            goto out;
        }
        snprintf(pend_tmp, sizeof pend_tmp, ".pending-%s.tmp", id);
        tmpfd = openat(bin, pend_tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (tmpfd < 0) {
            io(err, errno);
            goto out;
        }
        e = write_all(tmpfd, pb.s ? pb.s : "", pb.len);
        if (!e && fsync(tmpfd) != 0) e = errno;
        if (!e && renameat(bin, pend_tmp, bin, "pending.json") != 0) e = errno;
        if (e) {
            (void)unlinkat(bin, pend_tmp, 0);
            (void)unlinkat(bin, new_link, 0);
            io(err, e);
            goto out;
        }
        if (fsync(bin) != 0 || renameat(bin, new_link, bin, "current") != 0 || fsync(bin) != 0) {
            io(err, errno);
            goto out;
        }
        ok = true;
    }
out:
    if (tmpfd >= 0) close(tmpfd);
    if (src >= 0) close(src);
    if (vd >= 0) close(vd);
    if (sys >= 0) close(sys);
    if (old >= 0) close(old);
    if (lock >= 0) close(lock);
    if (bin >= 0) close(bin);
    ge_ds_free(&pb);
    return ok;
}

/* `marker_unchanged(file, dir/name, expected)`. */
static bool marker_unchanged(int fd, int dir, const char *name, const sj *expected, ge_ds *err)
{
    struct stat cur, held;
    if (fstatat(dir, name, &cur, AT_SYMLINK_NOFOLLOW) != 0 || fstat(fd, &held) != 0) return io(err, errno);
    if (!S_ISREG(cur.st_mode) || !S_ISREG(held.st_mode)) return fail(err, "marqueur non ordinaire");
    if (cur.st_dev != held.st_dev || cur.st_ino != held.st_ino) return fail(err, "marqueur remplacé");
    sj *v = read_json_at(dir, name);
    bool same = v && sj_eq(v, expected);
    sj_free(v);
    return same ? true : fail(err, "marqueur modifié");
}

bool st_upd_archive(const char *base_dir, const char *name, const sj *v, ge_ds *err)
{
    const char *motif = st_upd_suspension();
    if (motif) return fail(err, motif);
    if (strcmp(name, "pending") != 0 && strcmp(name, "rollback") != 0) return fail(err, "marqueur inconnu");
    bool ok = false;
    int bin = st_upd_versions(base_dir), lock = -1, marker = -1, hist = -1;
    char src[32], dst[64], id[37];
    snprintf(src, sizeof src, "%s.json", name);
    if (bin < 0) {
        io(err, bin);
        goto out;
    }
    lock = update_lock(bin, err, nullptr);
    if (lock < 0) goto out;
    marker = openat(bin, src, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (marker < 0) {
        io(err, errno);
        goto out;
    }
    if (!marker_unchanged(marker, bin, src, v, err)) goto out;
    if (mkdirat(bin, "history", 0777) == 0) {
        if (fsync(bin) != 0) {
            io(err, errno);
            goto out;
        }
    } else if (errno != EEXIST) {
        io(err, errno);
        goto out;
    }
    hist = open_dir_at(bin, "history");
    if (hist < 0) {
        io(err, hist);
        goto out;
    }
    st_upd_uuid4(id);
    snprintf(dst, sizeof dst, "%s-%s.json", id, name);
    if (linkat(bin, src, hist, dst, 0) != 0) {
        io(err, errno);
        goto out;
    }
    if (!marker_unchanged(marker, hist, dst, v, err)) goto out;
    if (fsync(hist) != 0) {
        io(err, errno);
        goto out;
    }
    if (!marker_unchanged(marker, bin, src, v, err)) goto out;
    if (unlinkat(bin, src, 0) != 0 || fsync(bin) != 0) {
        io(err, errno);
        goto out;
    }
    ok = true;
out:
    if (hist >= 0) close(hist);
    if (marker >= 0) close(marker);
    if (lock >= 0) close(lock);
    if (bin >= 0) close(bin);
    return ok;
}

bool st_upd_self_sha256(char out[65])
{
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    bool ok = c && EVP_DigestInit_ex(c, EVP_sha256(), nullptr) == 1;
    char *buf = malloc(65536);
    ok = ok && buf;
    while (ok) {
        ssize_t r = read(fd, buf, 65536);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) ok = false;
        if (r <= 0) break;
        ok = EVP_DigestUpdate(c, buf, (size_t)r) == 1;
    }
    uint8_t h[32];
    unsigned hn = 0;
    ok = ok && EVP_DigestFinal_ex(c, h, &hn) == 1 && hn == 32;
    if (ok)
        for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
    free(buf);
    EVP_MD_CTX_free(c);
    close(fd);
    return ok;
}

void st_upd_start_state(const char *base_dir, const char *ours, sj **pending, sj **rollback)
{
    *pending = *rollback = nullptr;
    if (st_upd_suspension()) return;
    ge_ds p = {0};
    ge_ds_cat(&p, base_dir);
    size_t b = p.len;
    ge_ds_cat(&p, "/bin/pending.json");
    sj *pv = st_upd_read_json(p.s);
    if (pv) {
        char mine[65];
        const char *have = ours;
        if (!have && st_upd_self_sha256(mine)) have = mine;
        const char *s;
        size_t sn;
        if (have && str_of(sj_get(pv, "sha256"), &s, &sn) && sn == strlen(have) && memcmp(s, have, sn) == 0) {
            *pending = pv;
        } else {
            st_log("warn", "station_core::update",
                   "mise à jour : marqueur pending.json d'une autre version, laissé au lanceur");
            sj_free(pv);
        }
    }
    p.len = b;
    ge_ds_cat(&p, "/bin/rollback.json");
    *rollback = st_upd_read_json(p.s);
    ge_ds_free(&p);
}

/* ---- launcher_guard (lot A, tranche 2, point 7 : --launcher-guard) -------------------------- */

/* `inherit` : copie ≥ 64 sans FD_CLOEXEC (F_DUPFD), ou -errno. */
static int inherit(int fd)
{
    int d = fcntl(fd, F_DUPFD, 64);
    return d < 0 ? -errno : d;
}

static int dir_err(ge_ds *err, int r)
{
    const char *why = r == -EINVAL ? st_ad_why() : nullptr;
    if (why)
        ge_ds_cat(err, why);
    else
        io(err, r);
    return -1;
}

/* `retained_version(directory, link)` : 0 et *name (« - » si absent), *fd (copie héritée, -1 pour
 * None) ; -1 et err. */
static int retained(int bin, const char *link, char **name, int *fd, ge_ds *err)
{
    *name = nullptr;
    *fd = -1;
    char t[PATH_MAX + 1];
    ssize_t k = readlinkat(bin, link, t, PATH_MAX);
    if (k < 0) {
        if (errno == ENOENT) {
            *name = st_strdup("-");
            return *name ? 0 : (fail(err, "mémoire épuisée"), -1);
        }
        return io(err, errno), -1;
    }
    t[k] = 0;
    if ((size_t)k != strlen(t) || !ge_utf8_valid(t, (size_t)k)) return fail(err, "version non textuelle"), -1;
    if (!(st_upd_version_name_ok(t, (size_t)k) || !strcmp(t, "system")) || strstr(t, ".."))
        return fail(err, "version hors dossier"), -1;
    *name = st_strdup(t);
    if (!*name) return fail(err, "mémoire épuisée"), -1;
    int child = st_ad_child(bin, t);
    if (child < 0) {
        if (child == -ENOENT) return 0;
        return io(err, child), -1;
    }
    int f = openat(child, "rtkc-station", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int e = errno;
    close(child);
    if (f < 0) {
        if (e == ENOENT) return 0;
        return io(err, e), -1;
    }
    struct stat st;
    int rc = 0;
    if (fstat(f, &st) != 0)
        rc = (io(err, errno), -1);
    else if (!S_ISREG(st.st_mode) || st.st_nlink != 1)
        rc = (fail(err, "binaire de version non ordinaire"), -1);
    else if (st.st_mode & 0111) {
        int d = inherit(f);
        if (d < 0)
            rc = (io(err, d), -1);
        else
            *fd = d;
    }
    close(f);
    return rc;
}

/* Le lanceur ne transmet qu'un motif, jamais un message lu sur le disque. */
const char *st_upd_suspension(void)
{
    const char *motif = getenv("STATION_SERVICE_DEGRADE");
    if (!motif) return nullptr;
    if (!strcmp(motif, "lecture_seule"))
        return "Stockage en lecture seule. Mises à jour suspendues. Vérifiez le disque puis redémarrez la Station.";
    if (!strcmp(motif, "ecriture"))
        return "Erreur d’écriture du disque. Mises à jour suspendues. Vérifiez le disque puis redémarrez la Station.";
    if (!strcmp(motif, "empreinte"))
        return "L’empreinte du programme est illisible. Mises à jour suspendues. Réinstallez la version officielle.";
    if (!strcmp(motif, "en_attente"))
        return "Mise à jour incomplète. Mises à jour suspendues. Vérifiez la dernière installation.";
    return nullptr;
}

/* La version en service, si elle peut être relancée sans rien écrire : posée et confirmée (aucune mise à
 * jour en attente), et le programme installé est toujours celui relevé quand elle a été posée. Rend le
 * descripteur hérité de son binaire, ou -1. */
static int version_confirmee(int bin)
{
    struct stat st;
    if (fstatat(bin, "pending.json", &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) return -1;
    char relevee[65] = {0}, installee[65];
    int f = openat(bin, "installed.sha256", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) return -1;
    ssize_t n = read(f, relevee, 64);
    close(f);
    if (n != 64 || !st_upd_self_sha256(installee) || strcmp(relevee, installee) != 0) return -1;
    char *nom = nullptr;
    int fd = -1;
    ge_ds ignore = {0};
    if (retained(bin, "current", &nom, &fd, &ignore)) fd = -1;
    ge_ds_free(&ignore);
    free(nom);
    return fd;
}

/* Disque qui refuse l'écriture : lecture seule, erreur, plein (ou quota atteint). */
static bool disque_refuse(int code)
{
    return code == EROFS || code == EIO || code == ENOSPC || code == EDQUOT;
}

/* Sans verrou inscriptible, ne rien modifier dans bin/. La version confirmée reste en service, car elle
 * seule est sûre de relire ses réglages ; sinon, ou si elle ne démarre pas, le programme installé, qui
 * assure déjà cette garde, reprend les arguments de service. */
static int secours_disque(int code, int bin, char **argv, ge_ds *err)
{
    const char *motif = code == EROFS ? "lecture_seule" : "ecriture";
    if (setenv("STATION_SERVICE_DEGRADE", motif, 1) != 0) return io(err, errno), -1;
    fprintf(stderr, "station-launcher: %s\n", st_upd_suspension());
    signal(SIGPIPE, SIG_DFL);
    int version = bin >= 0 ? version_confirmee(bin) : -1;
    if (version >= 0) {
        char chemin[32], *installe = argv[1];
        snprintf(chemin, sizeof chemin, "/proc/self/fd/%d", version);
        argv[1] = chemin;
        execv(chemin, argv + 1);
        argv[1] = installe;
    }
    execv(argv[1], argv + 1);
    return io(err, errno), -1;
}

int st_upd_launcher_guard(int argc, char **argv, ge_ds *err)
{
    if (argc < 2) return fail(err, "script et binaire du lanceur requis"), -1;
    const char *base = getenv("STATION_BASE_DIR");
    /* Renommage rtkc (docs/renommage-rtkc.md) : /var/lib/rtkc-station s'il existe, sinon l'ancien. */
    static bool averti;
    if (!base) base = rtkc_chemin_repli("/var/lib/rtkc-station", "/var/lib/rtkc-station", &averti);
    int bin = st_upd_versions(base);
    if (bin < 0 && disque_refuse(-bin)) return secours_disque(-bin, -1, argv, err);
    if (bin < 0) return dir_err(err, bin);
    int ouverture = 0;
    int lock = update_lock(bin, err, &ouverture), rc = -1, cur_fd = -1, prev_fd = -1, hist = -1, hist_fd = -1, dir_fd = -1,
        lock_fd = -1;
    char *cur = nullptr, *prev = nullptr;
    if (disque_refuse(ouverture)) {
        return secours_disque(ouverture, bin, argv, err);
    }
    if (lock < 0) goto out;
    if (retained(bin, "current", &cur, &cur_fd, err) || retained(bin, "previous", &prev, &prev_fd, err)) goto out;
    if (mkdirat(bin, "history", 0777) == 0) {
        if (fsync(bin) != 0) {
            io(err, errno);
            goto out;
        }
    } else if (errno != EEXIST) {
        const int code = errno;
        if (disque_refuse(code)) {
            close(lock);
            return secours_disque(code, bin, argv, err);
        }
        io(err, code);
        goto out;
    }
    hist = st_ad_child(bin, "history");
    if (hist < 0) {
        io(err, hist);
        goto out;
    }
    hist_fd = inherit(hist);
    if (hist_fd < 0) {
        io(err, hist_fd);
        goto out;
    }
    dir_fd = inherit(bin);
    if (dir_fd < 0) {
        io(err, dir_fd);
        goto out;
    }
    lock_fd = inherit(lock);
    if (lock_fd < 0) {
        io(err, lock_fd);
        goto out;
    }
    char n_dir[16], n_lock[16], n_hist[16], n_cur[16] = "-", n_prev[16] = "-";
    snprintf(n_dir, sizeof n_dir, "%d", dir_fd);
    snprintf(n_lock, sizeof n_lock, "%d", lock_fd);
    snprintf(n_hist, sizeof n_hist, "%d", hist_fd);
    if (cur_fd >= 0) snprintf(n_cur, sizeof n_cur, "%d", cur_fd);
    if (prev_fd >= 0) snprintf(n_prev, sizeof n_prev, "%d", prev_fd);
    size_t na;
    if (ckd_add(&na, (size_t)argc, (size_t)10)) goto out;
    char **av = calloc(na, sizeof *av);
    if (!av) {
        fail(err, "mémoire épuisée");
        goto out;
    }
    size_t i = 0;
    av[i++] = "/bin/bash";
    av[i++] = argv[0];
    av[i++] = "--native-guarded";
    av[i++] = n_dir;
    av[i++] = n_lock;
    av[i++] = n_hist;
    av[i++] = cur;
    av[i++] = n_cur;
    av[i++] = prev;
    av[i++] = n_prev;
    for (int k = 1; k < argc; k++) av[i++] = argv[k];
    av[i] = nullptr;
    /* `Command::exec` : SIGPIPE rendu à son action par défaut. */
    signal(SIGPIPE, SIG_DFL);
    execv("/bin/bash", av);
    io(err, errno);
    free(av);
out:
    free(cur);
    free(prev);
    if (cur_fd >= 0) close(cur_fd);
    if (prev_fd >= 0) close(prev_fd);
    if (hist >= 0) close(hist);
    if (hist_fd >= 0) close(hist_fd);
    if (dir_fd >= 0) close(dir_fd);
    if (lock_fd >= 0) close(lock_fd);
    if (lock >= 0) close(lock);
    close(bin);
    return rc;
}
