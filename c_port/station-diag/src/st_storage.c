/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de crates/storage_inventory.rs, storage_control.rs et local_control.rs (voir
 * st_storage.h). */
#define _GNU_SOURCE /* struct ucred (SO_PEERCRED, Linux) */
#include "station/st_storage.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <openssl/evp.h>

#include "gnss_codec/gc_rs.h"
#include "sd_util.h"
#include "../../station/src/st_util.h"

/* `read(path)` : contenu UTF-8 taillé (`trim`), "" sinon. Possédé. */
static char *rd(const char *dir, const char *rel)
{
    ge_ds p = {0};
    sd_join(&p, dir, rel);
    char *s = sd_read_utf8(p.s, 64u << 20, nullptr);
    ge_ds_free(&p);
    if (!s) return st_strdup("");
    ge_sv t = ge_sv_trim(ge_sv_cstr(s));
    char *r = st_strndup(t.p, t.n);
    free(s);
    return r;
}

static bool is_file(const char *dir, const char *rel)
{
    ge_ds p = {0};
    sd_join(&p, dir, rel);
    struct stat st;
    bool r = stat(p.s, &st) == 0 && S_ISREG(st.st_mode);
    ge_ds_free(&p);
    return r;
}

const char *st_storage_kind(const char *dir)
{
    char *t = rd(dir, "device/type");
    const char *k = nullptr;
    if (t && !strcmp(t, "SD"))
        k = "SD";
    else if (t && !strcmp(t, "MMC"))
        k = "eMMC";
    free(t);
    if (k) return k;
    char *r = rd(dir, "queue/rotational");
    if (r && !strcmp(r, "1")) {
        free(r);
        return "HDD";
    }
    bool zero = r && !strcmp(r, "0");
    free(r);
    if (zero) {
        char *m = rd(dir, "device/model");
        bool ssd = m && strstr(m, "SSD");
        free(m);
        /* `sys.file_name()` commence par « nvme » */
        size_t n = strlen(dir);
        while (n > 1 && dir[n - 1] == '/') n--;
        size_t b = n;
        while (b && dir[b - 1] != '/') b--;
        ge_ds nm = {0};
        sd_lossy(&nm, dir + b, n - b);
        if (!ssd && nm.len >= 4 && !memcmp(nm.s, "nvme", 4)) ssd = true;
        ge_ds_free(&nm);
        if (ssd) return "SSD";
    }
    return "unknown";
}

void st_storage_unescape(ge_ds *d, const char *s, size_t n)
{
    /* Quatre `replace` successifs, dans l'ordre du Rust. */
    static const char *const FROM[4] = {"\\040", "\\011", "\\012", "\\134"};
    static const char TO[4] = {' ', '\t', '\n', '\\'};
    ge_ds cur = {0};
    ge_ds_catn(&cur, s, n);
    for (int k = 0; k < 4; k++) {
        ge_ds nx = {0};
        ge_ds_catn(&nx, "", 0);
        size_t i = 0;
        while (i < cur.len) {
            if (i + 4 <= cur.len && !memcmp(cur.s + i, FROM[k], 4)) {
                ge_ds_ch(&nx, TO[k]);
                i += 4;
            } else {
                ge_ds_ch(&nx, cur.s[i]);
                i++;
            }
        }
        ge_ds_free(&cur);
        cur = nx;
    }
    ge_ds_catn(d, cur.s ? cur.s : "", cur.len);
    ge_ds_free(&cur);
}

const char *st_smart_health(const char *bytes, size_t n, int code)
{
    sj *v = sj_parse(bytes, n);
    if (!v) return "unknown";
    const char *r;
    bool passed;
    if (code < 0 || (code & 7) != 0)
        r = "unknown";
    else if (!sj_as_bool(sj_get(sj_get(v, "smart_status"), "passed"), &passed))
        r = "unknown";
    else if (!passed)
        r = "failed";
    else
        r = (code & 248) != 0 ? "warning" : "passed";
    sj_free(v);
    return r;
}

/* ---- Chemins (composants de `std::path`) ------------------------------------------------- */
typedef struct {
    const char *p;
    size_t n;
} comp;

/* Composants d'un chemin absolu ou relatif : « / » d'abord s'il est absolu, sans « . » ni vides. */
static size_t comps(const char *s, comp *out, size_t cap)
{
    size_t k = 0, i = 0, n = strlen(s);
    if (n && s[0] == '/') {
        if (k < cap) out[k] = (comp){"/", 1};
        k++;
    }
    while (i < n) {
        while (i < n && s[i] == '/') i++;
        size_t a = i;
        while (i < n && s[i] != '/') i++;
        if (i == a) break;
        if (i - a == 1 && s[a] == '.' && !(a == 0)) continue;
        if (k < cap) out[k] = (comp){s + a, i - a};
        k++;
    }
    return k;
}

#define MAXC 512
static bool path_starts_with(const char *p, const char *base)
{
    comp a[MAXC], b[MAXC];
    size_t na = comps(p, a, MAXC), nb = comps(base, b, MAXC);
    if (na > MAXC || nb > MAXC || nb > na) return false;
    for (size_t k = 0; k < nb; k++)
        if (a[k].n != b[k].n || memcmp(a[k].p, b[k].p, a[k].n)) return false;
    return true;
}

static size_t n_comps(const char *p)
{
    comp a[1];
    return comps(p, a, 0);
}

/* `root.join(path.strip_prefix("/").unwrap_or(path))`. */
static void root_join(ge_ds *d, const char *root, const char *path)
{
    if (path[0] == '/') {
        while (*path == '/') path++;
        sd_join(d, root, path);
    } else {
        sd_join(d, root, path);
    }
}

/* Un disque qui ne répond plus retient statvfs et realpath sans rendre d'erreur : l'un et l'autre se font dans un fil,
 * attendu CAPACITE_MS au plus pour toute une collecte. Tant que ce fil reste retenu, rien n'est redemandé à ce disque : sa place est inconnue,
 * et un dossier y est situé d'après son chemin tel qu'il est écrit. */
#define CAPACITE_MS 1000
typedef struct mesure {
    struct mesure *suivante;
    bool finie, abandonnee, ok, nom; /* nom : realpath, sinon statvfs */
    struct statvfs s;
    char reel[PATH_MAX];
    char chemin[];
} mesure;
static pthread_mutex_t mesures_v = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mesures_c = PTHREAD_COND_INITIALIZER;
static mesure *mesures;

/* Sous le verrou : une mesure de ce chemin est-elle retenue ? */
static bool mesure_retenue(const char *path, size_t n)
{
    const mesure *q = mesures;
    while (q && !(q->abandonnee && !q->nom && strlen(q->chemin) == n && !memcmp(q->chemin, path, n))) q = q->suivante;
    return q != nullptr;
}

/* Sous le verrou : ce chemin est-il sous un endroit qui retient déjà un fil ? */
static bool sous_retenue(const char *path)
{
    const mesure *q = mesures;
    while (q && !(q->abandonnee && path_starts_with(path, q->chemin))) q = q->suivante;
    return q != nullptr;
}

/* Sous le verrou. */
static void mesure_free(mesure *m)
{
    for (mesure **p = &mesures; *p; p = &(*p)->suivante)
        if (*p == m) {
            *p = m->suivante;
            break;
        }
    free(m);
}

static void *mesure_fil(void *arg)
{
    mesure *m = arg;
    const bool ok = m->nom ? realpath(m->chemin, m->reel) != nullptr : statvfs(m->chemin, &m->s) == 0;
    pthread_mutex_lock(&mesures_v);
    m->ok = ok;
    m->finie = true;
    if (m->abandonnee) mesure_free(m);
    pthread_cond_broadcast(&mesures_c);
    pthread_mutex_unlock(&mesures_v);
    return nullptr;
}

/* 1 : fait ; 0 : refusé ; -1 : pas de réponse. `s` pour statvfs, sinon `reel` (PATH_MAX) pour realpath. */
static int mesurer(const char *path, struct statvfs *s, char *reel, const struct timespec *fin)
{
    struct timespec t;
    pthread_t th;
    /* Échéance commune, avec de quoi répondre pour un disque sain demandé après elle. */
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += 100'000'000;
    if (t.tv_nsec >= 1'000'000'000) t.tv_sec++, t.tv_nsec -= 1'000'000'000;
    if (fin->tv_sec > t.tv_sec || (fin->tv_sec == t.tv_sec && fin->tv_nsec > t.tv_nsec)) t = *fin;
    const size_t n = strlen(path) + 1;
    int r = 0;
    pthread_mutex_lock(&mesures_v);
    const bool retenu = reel ? sous_retenue(path) : mesure_retenue(path, n - 1);
    mesure *m = retenu ? nullptr : calloc(1, sizeof *m + n);
    if (retenu) r = -1;
    if (m) {
        memcpy(m->chemin, path, n);
        m->nom = reel != nullptr;
        m->suivante = mesures;
        mesures = m;
        if (pthread_create(&th, nullptr, mesure_fil, m) == 0) {
            pthread_detach(th);
            while (!m->finie && pthread_cond_timedwait(&mesures_c, &mesures_v, &t) == 0) {}
        } else {
            m->finie = true;
        }
        if (!m->finie) {
            m->abandonnee = true;
            r = -1;
        } else {
            if (m->ok) {
                r = 1;
                if (reel) memcpy(reel, m->reel, sizeof m->reel);
                else *s = m->s;
            }
            mesure_free(m);
        }
    }
    pthread_mutex_unlock(&mesures_v);
    return r;
}

void st_storage_echeance(struct timespec *fin)
{
    clock_gettime(CLOCK_REALTIME, fin);
    fin->tv_sec += CAPACITE_MS / 1000;
}

int st_storage_realpath(const char *path, char *reel, const struct timespec *fin)
{
    return mesurer(path, nullptr, reel, fin);
}

static bool capacity(const char *path, uint64_t *total, uint64_t *free_b, const struct timespec *fin)
{
    struct statvfs s;
    if (mesurer(path, &s, nullptr, fin) != 1) return false;
    uint64_t a, b;
    if (ckd_mul(&a, (uint64_t)s.f_blocks, (uint64_t)s.f_frsize) ||
        ckd_mul(&b, (uint64_t)s.f_bavail, (uint64_t)s.f_frsize))
        return false;
    *total = a;
    *free_b = b;
    return true;
}

/* `canonicalize(p).strip_prefix(root)` puis `Path::new("/").join(r)` : nullptr si impossible. */
static char *resolve_under(const char *p, const char *root, const struct timespec *fin)
{
    char rp[PATH_MAX];
    const int r = mesurer(p, nullptr, rp, fin);
    if (!r) return nullptr;
    /* Disque muet : le dossier est situé sans être résolu. */
    if (r < 0 && (size_t)snprintf(rp, sizeof rp, "%s", p) >= sizeof rp) return nullptr;
    /* `strip_prefix(root)` : composants de root (tel quel) en tête de rp. */
    comp a[MAXC], b[MAXC];
    size_t na = comps(rp, a, MAXC), nb = comps(root, b, MAXC);
    if (na > MAXC || nb > MAXC || nb > na) return nullptr;
    for (size_t k = 0; k < nb; k++)
        if (a[k].n != b[k].n || memcmp(a[k].p, b[k].p, a[k].n)) return nullptr;
    ge_ds o = {0};
    ge_ds_ch(&o, '/');
    for (size_t k = nb; k < na; k++) {
        if (k > nb) ge_ds_ch(&o, '/');
        ge_ds_catn(&o, a[k].p, a[k].n);
    }
    return st_ds_take(&o);
}

typedef struct {
    char *dev;
    size_t idx;
} part_t;

typedef struct {
    char *mount;
    size_t idx;
} mounted_t;

static sj *unavailable(void)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "available", sj_bool(false)) && sj_set(o, "disks", sj_arr()) &&
        sj_set(o, "placements", sj_arr()) && sj_set(o, "reason", sj_str("inventory_unavailable")))
        return o;
    sj_free(o);
    return nullptr;
}

static void sha256_hex(ge_ds *d, const char *s, size_t n)
{
    unsigned char h[32];
    unsigned int hl = 0;
    if (!EVP_Digest(s, n, h, &hl, EVP_sha256(), nullptr)) return;
    for (unsigned k = 0; k < hl; k++) st_ds_printf(d, "%02x", h[k]);
}

sj *st_storage_collect(const char *sys, const char *mounts, const char *root, const st_storage_path *important,
                       size_t n_imp)
{
    struct timespec fin;
    st_storage_echeance(&fin);
    ge_ds bd = {0};
    sd_join(&bd, sys, "block");
    DIR *dir = opendir(bd.s);
    /* Même une Station sans disque externe voit le montage de sa racine. Sans table,
     * le diagnostic ne peut pas qualifier les disques de « non montés ». */
    char *text = dir ? sd_read_utf8(mounts, 64u << 20, nullptr) : nullptr;
    if (!text || !ge_sv_trim(ge_sv_cstr(text)).n) {
        if (dir) closedir(dir);
        free(text);
        ge_ds_free(&bd);
        return unavailable();
    }
    sj *disks = sj_arr();
    part_t *parts = nullptr;
    size_t np = 0, cap = 0;
    bool ok = disks != nullptr;
    struct dirent *e;
    size_t seen = 0;
    while (ok && seen < 256 && (e = readdir(dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        seen++;
        ge_ds nm = {0};
        sd_lossy(&nm, e->d_name, strlen(e->d_name));
        if (!strncmp(nm.s, "loop", 4) || !strncmp(nm.s, "ram", 3) || !strncmp(nm.s, "zram", 4)) {
            ge_ds_free(&nm);
            continue;
        }
        ge_ds p = {0};
        sd_join(&p, bd.s, e->d_name);
        char *size_s = rd(p.s, "size"), *dev = rd(p.s, "dev"), *seq = rd(p.s, "diskseq");
        uint64_t size = 0;
        bool has_size = size_s && ge_parse_uint(ge_sv_cstr(size_s), UINT64_MAX, &size) && !ckd_mul(&size, size, 512u);
        const char *typ = st_storage_kind(p.s);
        size_t di = sj_len(disks);
        /* partitions : le disque lui-même, puis ses enfants qui ont `partition` */
        size_t add = 1;
        char **cdev = nullptr;
        DIR *cd = opendir(p.s);
        if (cd) {
            struct dirent *c;
            size_t cs = 0;
            while ((c = readdir(cd)) && cs < 256) {
                if (!strcmp(c->d_name, ".") || !strcmp(c->d_name, "..")) continue;
                cs++;
                ge_ds q = {0};
                sd_join(&q, p.s, c->d_name);
                if (is_file(q.s, "partition")) {
                    char **nv = realloc(cdev, (add) * sizeof *nv);
                    if (nv) {
                        cdev = nv;
                        cdev[add - 1] = rd(q.s, "dev");
                        add++;
                    }
                }
                ge_ds_free(&q);
            }
            closedir(cd);
        }
        if (np + add > cap) {
            size_t nc = (np + add) * 2;
            part_t *nv = realloc(parts, nc * sizeof *nv);
            if (nv) {
                parts = nv;
                cap = nc;
            } else {
                ok = false;
            }
        }
        if (ok) {
            parts[np++] = (part_t){st_strdup(dev ? dev : ""), di};
            for (size_t k = 0; k + 1 < add; k++) parts[np++] = (part_t){cdev[k], di};
        } else {
            for (size_t k = 0; k + 1 < add; k++) free(cdev[k]);
        }
        free(cdev);
        ge_ds devname = {0};
        ge_ds_cat(&devname, "/dev/");
        ge_ds_catn(&devname, nm.s, nm.len);
        sj *o = sj_obj();
        ok = ok && o && sj_set(o, "device", sj_strn(devname.s, devname.len)) && sj_set(o, "kind", sj_str(typ)) &&
             sj_set(o, "size_bytes", has_size ? sj_u64(size) : sj_null()) &&
             sj_set(o, "dev_major_minor", sj_str(dev ? dev : "")) && sj_set(o, "diskseq", sj_str(seq ? seq : "")) &&
             sj_set(o, "smart", sj_str("unknown")) && sj_set(o, "smart_reason", sj_str("not_collected")) &&
             sj_set(o, "volumes", sj_arr()) && sj_push(disks, o);
        if (!ok) sj_free(o);
        ge_ds_free(&devname);
        free(size_s);
        free(dev);
        free(seq);
        ge_ds_free(&p);
        ge_ds_free(&nm);
    }
    closedir(dir);
    ge_ds_free(&bd);
    /* Montages */
    mounted_t *mnt = nullptr;
    size_t nm = 0;
    if (ok) {
        ge_lines it;
        ge_lines_init(&it, text, strlen(text));
        ge_sv line;
        size_t nl = 0;
        while (ok && nl < 8192 && ge_lines_next(&it, &line)) {
            nl++;
            ge_sv f[8];
            size_t nf = 0;
            ge_ws_iter w = ge_ws(line);
            ge_sv t;
            while (nf < 8 && ge_ws_next(&w, &t)) f[nf++] = t;
            if (nf < 7) continue;
            size_t idx = SIZE_MAX;
            for (size_t k = 0; k < np; k++)
                if (strlen(parts[k].dev) == f[2].n && !memcmp(parts[k].dev, f[2].p, f[2].n)) {
                    idx = parts[k].idx;
                    break;
                }
            if (idx == SIZE_MAX) continue;
            ge_ds m = {0}, local = {0};
            st_storage_unescape(&m, f[4].p, f[4].n);
            const char *ms = m.s ? m.s : "";
            while (*ms == '/') ms++;
            sd_join(&local, root, ms);
            uint64_t total = 0, fr = 0;
            bool has_cap = capacity(local.s, &total, &fr, &fin);
            bool has_used = has_cap && total > 0;
            double used = has_used ? 100.0 * (double)(total > fr ? total - fr : 0) / (double)total : 0.0;
            const char *alert = !has_used ? "unknown" : used >= 95.0 ? "critical" : used >= 90.0 ? "warning" : "ok";
            bool writable = false;
            {
                size_t a = 0;
                for (size_t i = 0; i <= f[5].n; i++)
                    if (i == f[5].n || f[5].p[i] == ',') {
                        if (i - a == 2 && !memcmp(f[5].p + a, "rw", 2)) writable = true;
                        a = i + 1;
                    }
            }
            sj *v = sj_obj();
            sj *d = (sj *)sj_at(disks, idx);
            sj *vols = sj_get_mut(d, "volumes");
            ok = v && sj_set(v, "mount", sj_strn(m.s ? m.s : "", m.len)) &&
                 sj_set(v, "total_bytes", has_cap ? sj_u64(total) : sj_null()) &&
                 sj_set(v, "free_bytes", has_cap ? sj_u64(fr) : sj_null()) &&
                 sj_set(v, "used_pct", has_used ? sj_f64(used) : sj_null()) && sj_set(v, "alert", sj_str(alert)) &&
                 sj_set(v, "writable", sj_bool(writable)) && sj_push(vols, v);
            if (!ok) sj_free(v);
            mounted_t *nv = realloc(mnt, (nm + 1) * sizeof *nv);
            if (nv && ok) {
                mnt = nv;
                mnt[nm++] = (mounted_t){st_ds_take(&m), idx};
            } else {
                ok = false;
                ge_ds_free(&m);
            }
            ge_ds_free(&local);
        }
    }
    free(text);
    /* Un SSD inscriptible avec de la place. */
    bool ssd = false;
    for (size_t k = 0; ok && k < sj_len(disks); k++) {
        const sj *d = sj_at(disks, k);
        const char *kd;
        size_t kn;
        if (!sj_as_str(sj_get(d, "kind"), &kd, &kn) || strcmp(kd, "SSD")) continue;
        const sj *vols = sj_get(d, "volumes");
        for (size_t j = 0; j < sj_len(vols); j++) {
            bool w;
            uint64_t fb;
            const sj *v = sj_at(vols, j);
            if (sj_as_bool(sj_get(v, "writable"), &w) && w && sj_as_u64(sj_get(v, "free_bytes"), &fb) && fb > 0)
                ssd = true;
        }
    }
    sj *placements = sj_arr();
    ok = ok && placements;
    for (size_t k = 0; ok && k < n_imp; k++) {
        ge_ds local = {0};
        root_join(&local, root, important[k].path);
        char *res = resolve_under(local.s, root, &fin);
        ge_ds_free(&local);
        const mounted_t *hit = nullptr;
        size_t best = 0;
        for (size_t j = 0; res && j < nm; j++)
            if (path_starts_with(res, mnt[j].mount)) {
                size_t c = n_comps(mnt[j].mount);
                if (!hit || c >= best) {
                    hit = &mnt[j];
                    best = c;
                }
            }
        free(res);
        const sj *disk = hit ? sj_at(disks, hit->idx) : nullptr;
        const char *kd = "";
        size_t kn = 0;
        bool sd = disk && sj_as_str(sj_get(disk, "kind"), &kd, &kn) && !strcmp(kd, "SD");
        sj *o = sj_obj();
        ok = o && sj_set(o, "data", sj_str(important[k].label)) &&
             sj_set(o, "device", disk ? sj_clone(sj_get(disk, "device")) : sj_null()) &&
             sj_set(o, "kind", disk ? sj_clone(sj_get(disk, "kind")) : sj_null()) &&
             sj_set(o, "sd_with_ssd_available", sj_bool(ssd && sd)) && sj_push(placements, o);
        if (!ok) sj_free(o);
    }
    char *boot = rd(root, "proc/sys/kernel/random/boot_id");
    ge_ds bg = {0};
    ge_ds_catn(&bg, "", 0);
    if (boot && boot[0]) sha256_hex(&bg, boot, strlen(boot));
    free(boot);
    for (size_t k = 0; k < np; k++) free(parts[k].dev);
    free(parts);
    for (size_t k = 0; k < nm; k++) free(mnt[k].mount);
    free(mnt);
    sj *o = sj_obj();
    ok = ok && o && sj_set(o, "available", sj_bool(true)) && sj_set(o, "boot_generation", sj_strn(bg.s, bg.len)) &&
         sj_set(o, "disks", disks) && (disks = nullptr, sj_set(o, "placements", placements)) &&
         (placements = nullptr, sj_set(o, "placement_scope", sj_str("registered_paths_only"))) &&
         sj_set(o, "migration_available", sj_bool(false));
    ge_ds_free(&bg);
    sj_free(disks);
    sj_free(placements);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ---- SMART ------------------------------------------------------------------------------- */
static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void st_storage_enrich_smart(sj *report, bool native, const char *smartctl)
{
    if (!native) return;
    sj *disks = sj_get_mut(report, "disks");
    if (!disks || disks->kind != SJ_ARR) return;
    int64_t deadline = mono_ms() + 8000;
    for (size_t k = 0; k < sj_len(disks) && k < 32; k++) {
        sj *disk = (sj *)sj_at(disks, k);
        const char *kd = "";
        size_t kn;
        (void)sj_as_str(sj_get(disk, "kind"), &kd, &kn);
        /* Un disque qui ne répond plus retiendrait aussi smartctl. */
        bool muet = false;
        const sj *vols = sj_get(disk, "volumes");
        for (size_t v = 0; !muet && vols && v < sj_len(vols); v++) {
            const char *m;
            size_t mn;
            pthread_mutex_lock(&mesures_v);
            muet = sj_as_str(sj_get(sj_at(vols, v), "mount"), &m, &mn) && mesure_retenue(m, mn);
            pthread_mutex_unlock(&mesures_v);
        }
        if (muet || !strcmp(kd, "SD") || !strcmp(kd, "eMMC")) {
            (void)sj_set(disk, "smart_reason", sj_str(muet ? "unavailable" : "unsupported"));
            continue;
        }
        const char *dev = "";
        size_t dn = 0;
        (void)sj_as_str(sj_get(disk, "device"), &dev, &dn);
        bool okname = dn > 5 && !memcmp(dev, "/dev/", 5);
        for (size_t i = 5; okname && i < dn; i++) {
            unsigned char b = (unsigned char)dev[i];
            okname = (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || b == '-' || b == '_';
        }
        if (!okname) continue;
        int64_t now = mono_ms();
        if (now >= deadline) break;
        int64_t to = deadline - now < 2000 ? deadline - now : 2000;
        const char *argv[] = {smartctl ? smartctl : "/usr/sbin/smartctl", "-j", "-H", "-n", "standby", dev, nullptr};
        sd_cmd r;
        int rc = sd_cmd_run(argv, to, 65537, false, &r);
        if (rc == 1 || rc == -1) {
            sd_cmd_free(&r);
            (void)sj_set(disk, "smart_reason", sj_str("unavailable"));
            continue;
        }
        const char *health = "unknown";
        if (rc == 0 && r.out.len <= 65536 && !r.out_over && !r.signaled)
            health = st_smart_health(r.out.s ? r.out.s : "", r.out.len, r.code);
        sd_cmd_free(&r);
        (void)sj_set(disk, "smart", sj_str(health));
        (void)sj_set(disk, "smart_reason",
                     sj_str(!strcmp(health, "unknown") ? "unavailable_or_standby" : "read_only_health"));
    }
}

/* ---- storage_control.rs ------------------------------------------------------------------ */
/* `Option<…>` sans `#[serde(default)]` : facultatif dans un objet, exigé dans une séquence. */
const sf_field ST_STORAGE_CMD[5] = {{"command", SF_STRING, false},
                                    {"dataset", SF_OPT_STRING, false},
                                    {"target", SF_OPT_STRING, false},
                                    {"plan_token", SF_OPT_STRING, false},
                                    {"confirmed", SF_OPT_BOOL, false}};
const sf_field ST_STORAGE_ACTION[2] = {{"code", SF_IGNORE, true}, {"request", SF_STRUCT, false}};
const sf_nested ST_STORAGE_NEST[1] = {{&ST_STORAGE_ACTION[1], ST_STORAGE_CMD, 5, "Command", true}};

void st_storage_cmd_free(st_storage_cmd *c)
{
    free(c->command);
    free(c->dataset);
    free(c->target);
    free(c->plan_token);
    *c = (st_storage_cmd){0};
}

static bool is_id(const char *s)
{
    size_t n = strlen(s);
    if (!n || n > 64) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = (unsigned char)s[i];
        if (!((b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || b == '-' || b == '_'))
            return false;
    }
    return true;
}

static bool is_token(const char *s)
{
    if (strlen(s) != 64) return false;
    for (size_t i = 0; i < 64; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return true;
}

sj *st_storage_cmd_body(const st_storage_cmd *c)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    bool ok = false;
    if (!strcmp(c->command, "status") && !c->has_dataset && !c->has_target && !c->has_plan_token &&
        !c->has_confirmed) {
        ok = sj_set(o, "command", sj_str("storage_status"));
    } else if (!strcmp(c->command, "preview") && c->has_dataset && is_id(c->dataset) && c->has_target &&
               is_id(c->target) && !c->has_plan_token && !c->has_confirmed) {
        ok = sj_set(o, "command", sj_str("storage_preview")) && sj_set(o, "dataset", sj_str(c->dataset)) &&
             sj_set(o, "target", sj_str(c->target));
    } else if (!strcmp(c->command, "apply") && !c->has_dataset && !c->has_target && c->has_plan_token &&
               is_token(c->plan_token) && c->has_confirmed && c->confirmed) {
        ok = sj_set(o, "command", sj_str("storage_apply")) && sj_set(o, "plan_token", sj_str(c->plan_token));
    }
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

static bool phase_ok(const sj *v, const char **out)
{
    const char *s;
    size_t n;
    if (!sj_as_str(v, &s, &n)) return false;
    static const char *const P[] = {"idle", "intent", "verified", "switching", "resuming", "applied", "uncertain"};
    for (size_t k = 0; k < 7; k++)
        if (!strcmp(s, P[k]) && strlen(P[k]) == n) {
            *out = P[k];
            return true;
        }
    return false;
}

static bool is_true(const sj *v)
{
    bool b;
    return v && sj_as_bool(v, &b) && b;
}

sj *st_storage_safe_reply(const char *command, const sj *v)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    bool ok = false;
    if (!strcmp(command, "status")) {
        sj *lists[2] = {nullptr, nullptr};
        static const char *const KEYS[2] = {"datasets", "targets"};
        ok = true;
        for (int li = 0; ok && li < 2; li++) {
            const sj *entries = sj_get(v, KEYS[li]);
            ok = entries && entries->kind == SJ_ARR && sj_len(entries) <= 128;
            sj *out = ok ? sj_arr() : nullptr;
            ok = ok && out;
            for (size_t k = 0; ok && k < sj_len(entries); k++) {
                const sj *e = sj_at(entries, k);
                const char *id;
                size_t idn;
                ok = sj_as_str(sj_get(e, "id"), &id, &idn) && strlen(id) == idn && is_id(id);
                for (size_t j = 0; ok && j < k; j++) {
                    const char *o2;
                    size_t n2;
                    if (sj_as_str(sj_get(sj_at(entries, j), "id"), &o2, &n2) && n2 == idn && !memcmp(o2, id, idn))
                        ok = false;
                }
                if (!ok) break;
                sj *item = sj_obj();
                ok = item && sj_set(item, "id", sj_str(id));
                if (ok && li == 1) {
                    const char *kd;
                    size_t kn;
                    uint64_t fb;
                    ok = sj_as_str(sj_get(e, "kind"), &kd, &kn) && kn == 3 && !memcmp(kd, "ssd", 3) &&
                         sj_set(item, "kind", sj_str("ssd")) && sj_as_u64(sj_get(e, "free_bytes"), &fb) &&
                         sj_set(item, "free_bytes", sj_u64(fb));
                }
                if (ok)
                    ok = sj_push(out, item);
                else
                    sj_free(item);
            }
            if (ok)
                lists[li] = out;
            else
                sj_free(out);
        }
        const char *ph = nullptr;
        ok = ok && phase_ok(sj_get(v, "phase"), &ph) &&
             sj_set(o, "available", sj_bool(is_true(sj_get(v, "available")))) && sj_set(o, "phase", sj_str(ph)) &&
             sj_set(o, "datasets", lists[0]) && (lists[0] = nullptr, sj_set(o, "targets", lists[1])) &&
             (lists[1] = nullptr, true);
        sj_free(lists[0]);
        sj_free(lists[1]);
    } else if (!strcmp(command, "preview")) {
        const char *t;
        size_t tn;
        uint64_t files, bytes;
        ok = sj_as_str(sj_get(v, "plan_token"), &t, &tn) && strlen(t) == tn && is_token(t) &&
             sj_as_u64(sj_get(v, "files"), &files) && sj_as_u64(sj_get(v, "bytes"), &bytes) &&
             sj_set(o, "plan_token", sj_str(t)) && sj_set(o, "files", sj_u64(files)) &&
             sj_set(o, "bytes", sj_u64(bytes));
    } else if (!strcmp(command, "apply")) {
        const char *ph = nullptr;
        ok = phase_ok(sj_get(v, "phase"), &ph) && sj_set(o, "phase", sj_str(ph)) &&
             sj_set(o, "original_retained", sj_bool(is_true(sj_get(v, "original_retained")))) &&
             sj_set(o, "retry_allowed", sj_bool(false));
    }
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* ---- local_control.rs -------------------------------------------------------------------- */
sj *st_local_control_reply(const char *b, size_t n, ge_ds *err)
{
    size_t nl = 0;
    for (size_t k = 0; k < n; k++) nl += b[k] == '\n';
    if (!n || b[n - 1] != '\n' || nl != 1) {
        ge_ds_cat(err, "invalid control reply");
        return nullptr;
    }
    sj *v = sj_parse(b, n);
    if (!v) {
        ge_ds_cat(err, "invalid JSON");
        return nullptr;
    }
    const sj *ok = sj_get(v, "ok");
    if (!ok || ok->kind != SJ_BOOL || !is_true(ok)) {
        sj_free(v);
        ge_ds_cat(err, "operation refused; inspect current status");
        return nullptr;
    }
    return v;
}

sj *st_local_control(const char *environment, const sj *body, ge_ds *err)
{
    const char *path = getenv(environment);
    if (!path) {
        ge_ds_cat(err, "local control not configured");
        return nullptr;
    }
    if (path[0] != '/') {
        ge_ds_cat(err, "absolute control socket required");
        return nullptr;
    }
    comp c[MAXC];
    size_t nc = comps(path, c, MAXC);
    if (nc <= 1 || nc > MAXC) {
        ge_ds_cat(err, "invalid control socket");
        return nullptr;
    }
    int dfd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) {
        st_ds_printf(err, "%s (os error %d)", strerror(errno), errno);
        return nullptr;
    }
    for (size_t k = 1; k + 1 < nc; k++) {
        if ((c[k].n == 2 && !memcmp(c[k].p, "..", 2))) {
            close(dfd);
            ge_ds_cat(err, "invalid control directory");
            return nullptr;
        }
        char *nm = st_strndup(c[k].p, c[k].n);
        int fd = nm ? openat(dfd, nm, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
        free(nm);
        close(dfd);
        if (fd < 0) {
            ge_ds_cat(err, "control directory unavailable");
            return nullptr;
        }
        dfd = fd;
    }
    const comp *leaf = &c[nc - 1];
    if (leaf->n == 2 && !memcmp(leaf->p, "..", 2)) {
        close(dfd);
        ge_ds_cat(err, "invalid control socket");
        return nullptr;
    }
    struct stat ds;
    uid_t uid = geteuid();
    if (fstat(dfd, &ds) != 0 || ds.st_uid != uid || (ds.st_mode & 0777) != 0700) {
        close(dfd);
        ge_ds_cat(err, "private control directory required");
        return nullptr;
    }
    ge_ds pinned = {0};
    st_ds_printf(&pinned, "/proc/self/fd/%d/", dfd);
    ge_ds_catn(&pinned, leaf->p, leaf->n);
    struct stat before;
    sj *reply = nullptr;
    int s = -1;
    if (lstat(pinned.s, &before) != 0) {
        st_ds_printf(err, "%s (os error %d)", strerror(errno), errno);
        goto out;
    }
    if (!S_ISSOCK(before.st_mode) || before.st_uid != uid || (before.st_mode & 0777) != 0600) {
        ge_ds_cat(err, "private control socket required");
        goto out;
    }
    s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (s < 0 || pinned.len >= sizeof a.sun_path) {
        ge_ds_cat(err, "control socket unavailable");
        goto out;
    }
    memcpy(a.sun_path, pinned.s, pinned.len);
    int64_t end = mono_ms() + 30000;
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) {
        st_ds_printf(err, "%s (os error %d)", strerror(errno), errno);
        goto out;
    }
    struct ucred cr;
    socklen_t cl = sizeof cr;
    if (getsockopt(s, SOL_SOCKET, SO_PEERCRED, &cr, &cl) != 0 || cr.uid != uid) {
        ge_ds_cat(err, "control peer refused");
        goto out;
    }
    struct stat after;
    if (lstat(pinned.s, &after) != 0 || after.st_dev != before.st_dev || after.st_ino != before.st_ino) {
        ge_ds_cat(err, "control socket changed");
        goto out;
    }
    ge_ds raw = {0};
    sj_write(&raw, body);
    if (raw.len > 4095) {
        ge_ds_free(&raw);
        ge_ds_cat(err, "control request too large");
        goto out;
    }
    ge_ds_ch(&raw, '\n');
    size_t off = 0;
    while (off < raw.len) {
        ssize_t w = send(s, raw.s + off, raw.len - off, MSG_NOSIGNAL);
        if (w <= 0) {
            ge_ds_free(&raw);
            st_ds_printf(err, "%s (os error %d)", strerror(errno), errno);
            goto out;
        }
        off += (size_t)w;
    }
    ge_ds_free(&raw);
    ge_ds resp = {0};
    for (;;) {
        int64_t left = end - mono_ms();
        if (left <= 0) {
            ge_ds_free(&resp);
            ge_ds_cat(err, "control timeout; inspect status before retry");
            goto out;
        }
        struct pollfd pf = {s, POLLIN, 0};
        if (poll(&pf, 1, (int)left) <= 0) continue;
        char buf[512];
        ssize_t m = recv(s, buf, sizeof buf, 0);
        if (m <= 0) {
            ge_ds_free(&resp);
            ge_ds_cat(err, "control reply missing; inspect status before retry");
            goto out;
        }
        ge_ds_catn(&resp, buf, (size_t)m);
        if (resp.len > 4096) {
            ge_ds_free(&resp);
            ge_ds_cat(err, "control reply too large");
            goto out;
        }
        if (memchr(resp.s, '\n', resp.len)) break;
    }
    reply = st_local_control_reply(resp.s, resp.len, err);
    ge_ds_free(&resp);
out:
    if (s >= 0) close(s);
    close(dfd);
    ge_ds_free(&pinned);
    return reply;
}

sj *st_storage_request(const st_storage_cmd *c)
{
    sj *body = st_storage_cmd_body(c);
    if (!body) return nullptr;
    ge_ds e = {0};
    sj *reply = st_local_control("HOST_MAINTENANCE_SOCKET", body, &e);
    sj_free(body);
    ge_ds_free(&e);
    if (!reply) return nullptr;
    const sj *st = sj_get(reply, "status");
    sj *nullv = sj_null();
    sj *r = st_storage_safe_reply(c->command, st ? st : nullv);
    sj_free(nullv);
    sj_free(reply);
    return r;
}
