/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag/host.rs : appareils USB, montages, disques (SSD non utilisé,
 * disque non monté, lecture seule, erreurs du noyau), alimentation, démarrages. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "sd_diag_int.h"

#include <dirent.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sd_util.h"
#include "../../station/src/st_util.h"

static int64_t wsub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }

/* `rd(p)` : contenu sans espaces de bord, "" si illisible. */
static char *rd(const char *dir, const char *f)
{
    ge_ds p = {0};
    sd_join(&p, dir, f);
    char *s = p.s ? sd_rd_trim(p.s) : nullptr;
    ge_ds_free(&p);
    return s ? s : st_strdup("");
}

/* ---- Path::starts_with (composants) ------------------------------------------------------ */
typedef struct {
    const char *p;
    size_t n;
} comp;

static size_t comps(const char *s, comp *out, size_t cap)
{
    size_t k = 0;
    size_t i = 0, n = strlen(s);
    if (n && s[0] == '/') {
        if (k < cap) out[k] = (comp){"/", 1};
        k++;
    }
    bool first = true;
    while (i < n) {
        while (i < n && s[i] == '/') i++;
        size_t j = i;
        while (j < n && s[j] != '/') j++;
        if (j > i) {
            bool dot = j - i == 1 && s[i] == '.';
            /* « . » n'est gardé qu'en tête d'un chemin relatif */
            if (!dot || (first && s[0] != '/')) {
                if (k < cap) out[k] = (comp){s + i, j - i};
                k++;
            }
            first = false;
        }
        i = j;
    }
    return k;
}

static bool path_starts_with(const char *path, const char *base)
{
    size_t np = comps(path, nullptr, 0), nb = comps(base, nullptr, 0);
    if (nb > np) return false;
    comp *a = malloc((np + 1) * sizeof *a), *b = malloc((nb + 1) * sizeof *b);
    bool r = a && b;
    if (r) {
        comps(path, a, np);
        comps(base, b, nb);
        for (size_t k = 0; r && k < nb; k++) r = a[k].n == b[k].n && !memcmp(a[k].p, b[k].p, a[k].n);
    }
    free(a);
    free(b);
    return r;
}

/* ---- USB --------------------------------------------------------------------------------- */
void st_dg_usbs_free(st_dg_usb *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].port);
        free(v[k].id);
        free(v[k].name);
        sd_sv_free(v[k].drivers, v[k].n_drivers);
        sd_sv_free(v[k].disks, v[k].n_disks);
    }
    free(v);
}

static int by_port(const void *a, const void *b)
{
    const st_dg_usb *x = a, *y = b;
    int c = strcmp(x->port, y->port);
    return c;
}

static char *lossy_name(const char *s)
{
    ge_ds d = {0};
    sd_lossy(&d, s, strlen(s));
    return d.s ? st_ds_take(&d) : st_strdup("");
}

static bool f64_to_u32(const char *s, uint32_t *out)
{
    double v;
    if (!ge_parse_f64(ge_sv_cstr(s), &v)) return false;
    *out = v != v ? 0 : v <= 0 ? 0 : v >= 4294967295.0 ? UINT32_MAX : (uint32_t)v;
    return true;
}

bool st_dg_usb_devices(const char *sys, st_dg_usb **out, size_t *n)
{
    *out = nullptr;
    *n = 0;
    ge_ds bus = {0}, blk = {0};
    sd_join(&bus, sys, "bus/usb/devices");
    sd_join(&blk, sys, "block");
    DIR *d = bus.s ? opendir(bus.s) : nullptr;
    if (!d) {
        ge_ds_free(&bus);
        ge_ds_free(&blk);
        return true;
    }
    /* disques : (nom, chemin canonique) */
    char **bn = nullptr, **bp = nullptr;
    size_t nb = 0;
    bool ok = true;
    DIR *bd = blk.s ? opendir(blk.s) : nullptr;
    struct dirent *e;
    while (ok && bd && (e = readdir(bd))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ge_ds p = {0};
        sd_join(&p, blk.s, e->d_name);
        char *c = p.s ? realpath(p.s, nullptr) : nullptr;
        ge_ds_free(&p);
        if (!c) continue;
        char *nm = lossy_name(e->d_name);
        char **x = realloc(bn, (nb + 1) * sizeof *x), **y = x ? realloc(bp, (nb + 1) * sizeof *y) : nullptr;
        if (x) bn = x;
        if (y) bp = y;
        if (!x || !y || !nm) {
            free(c);
            free(nm);
            ok = false;
            break;
        }
        bn[nb] = nm;
        bp[nb] = c;
        nb++;
    }
    if (bd) closedir(bd);
    st_dg_usb *v = nullptr;
    size_t nv = 0, seen = 0;
    while (ok && seen < 128 && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        seen++;
        char *port = lossy_name(e->d_name);
        if (!port) {
            ok = false;
            break;
        }
        if (strchr(port, ':') || !strncmp(port, "usb", 3)) {
            free(port);
            continue;
        }
        ge_ds ep = {0};
        sd_join(&ep, bus.s, e->d_name);
        char *dir = ep.s ? realpath(ep.s, nullptr) : nullptr;
        if (!dir) dir = ep.s ? st_strdup(ep.s) : nullptr;
        ge_ds_free(&ep);
        st_dg_usb u = {.port = port};
        char **classes = nullptr;
        size_t ncl = 0;
        DIR *dd = dir ? opendir(dir) : nullptr;
        char *pre = sd_fmt("%s:", port);
        struct dirent *f;
        while (ok && dd && pre && (f = readdir(dd))) {
            if (!strcmp(f->d_name, ".") || !strcmp(f->d_name, "..")) continue;
            char *fn = lossy_name(f->d_name);
            if (!fn || strncmp(fn, pre, strlen(pre))) {
                free(fn);
                continue;
            }
            free(fn);
            ge_ds ip = {0};
            sd_join(&ip, dir, f->d_name);
            char *cl = rd(ip.s, "bInterfaceClass");
            ok = cl && sd_sv_push(&classes, &ncl, cl);
            free(cl);
            ge_ds lk = {0};
            sd_join(&lk, ip.s, "driver");
            char buf[PATH_MAX];
            ssize_t ln = lk.s ? readlink(lk.s, buf, sizeof buf - 1) : -1;
            ge_ds_free(&lk);
            ge_ds_free(&ip);
            if (ln > 0) {
                buf[ln] = 0;
                /* `file_name()` : dernier composant (aucun pour « .. » ou une fin en « / . ») */
                size_t m = (size_t)ln;
                while (m > 1 && buf[m - 1] == '/') buf[--m] = 0;
                const char *base = strrchr(buf, '/');
                base = base ? base + 1 : buf;
                if (strcmp(base, "..") && strcmp(base, ".") && base[0]) {
                    char *dn = lossy_name(base);
                    bool dup = false;
                    for (size_t k = 0; dn && k < u.n_drivers; k++) dup |= !strcmp(u.drivers[k], dn);
                    if (dn && !dup) ok = ok && sd_sv_push(&u.drivers, &u.n_drivers, dn);
                    free(dn);
                }
            }
        }
        free(pre);
        if (dd) closedir(dd);
        char *dev_class = dir ? rd(dir, "bDeviceClass") : st_strdup("");
        for (size_t k = 0; ok && dir && k < nb; k++)
            if (path_starts_with(bp[k], dir)) ok = sd_sv_push(&u.disks, &u.n_disks, bn[k]);
        bool storage = false;
        for (size_t k = 0; k < ncl; k++) storage |= !strcmp(classes[k], "08");
        static const char *const SER[] = {"cdc_acm", "ftdi_sio", "cp210x", "ch341", "pl2303", "usbserial_generic", "option"};
        bool uas = false, usbst = false, serial = false;
        for (size_t k = 0; k < u.n_drivers; k++) {
            uas |= !strcmp(u.drivers[k], "uas");
            usbst |= !strcmp(u.drivers[k], "usb-storage");
            for (int j = 0; j < 7; j++) serial |= !strcmp(u.drivers[k], SER[j]);
        }
        u.kind = dev_class && !strcmp(dev_class, "09") ? "hub"
                 : storage || uas || usbst            ? "disque"
                 : serial                             ? "série"
                                                      : "autre";
        free(dev_class);
        sd_sv_free(classes, ncl);
        char *man = dir ? rd(dir, "manufacturer") : st_strdup(""), *prod = dir ? rd(dir, "product") : st_strdup("");
        char *nm = man && prod ? sd_fmt("%s %s", man, prod) : nullptr;
        if (nm) {
            ge_sv t = ge_sv_trim(ge_sv_cstr(nm));
            u.name = sd_strn(t.p, t.n);
        }
        free(nm);
        free(man);
        free(prod);
        char *vid = dir ? rd(dir, "idVendor") : st_strdup(""), *pid = dir ? rd(dir, "idProduct") : st_strdup("");
        u.id = vid && pid ? sd_fmt("%s:%s", vid, pid) : nullptr;
        free(vid);
        free(pid);
        char *sp = dir ? rd(dir, "speed") : st_strdup("");
        if (sp) u.has_speed = f64_to_u32(sp, &u.speed_mbps);
        free(sp);
        char *mp = dir ? rd(dir, "bMaxPower") : st_strdup("");
        if (mp) {
            size_t m = strlen(mp);
            while (m >= 2 && !memcmp(mp + m - 2, "mA", 2)) m -= 2;
            uint64_t w;
            if (ge_parse_uint(ge_sv_of(mp, m), UINT32_MAX, &w)) {
                u.has_power = true;
                u.max_power_ma = (uint32_t)w;
            }
        }
        free(mp);
        free(dir);
        st_dg_usb *nvv = ok && u.name && u.id ? realloc(v, (nv + 1) * sizeof *nvv) : nullptr;
        if (!nvv) {
            free(u.port);
            free(u.id);
            free(u.name);
            sd_sv_free(u.drivers, u.n_drivers);
            sd_sv_free(u.disks, u.n_disks);
            ok = false;
            break;
        }
        v = nvv;
        v[nv++] = u;
    }
    closedir(d);
    for (size_t k = 0; k < nb; k++) {
        free(bn[k]);
        free(bp[k]);
    }
    free(bn);
    free(bp);
    ge_ds_free(&bus);
    ge_ds_free(&blk);
    if (!ok) {
        st_dg_usbs_free(v, nv);
        return false;
    }
    /* tri stable par port */
    for (size_t i = 1; i < nv; i++)
        for (size_t j = i; j > 0 && by_port(&v[j], &v[j - 1]) < 0; j--) {
            st_dg_usb t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    *out = v;
    *n = nv;
    return true;
}

static sj *strs(char *const *v, size_t n)
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < n; k++)
        if (!sj_push(a, sj_str(v[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

sj *st_dg_usb_json(const st_dg_usb *u)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "port", sj_str(u->port)) && sj_set(o, "id", sj_str(u->id)) && sj_set(o, "name", sj_str(u->name)) &&
        sj_set(o, "kind", sj_str(u->kind)) && sj_set(o, "speed_mbps", u->has_speed ? sj_u64(u->speed_mbps) : sj_null()) &&
        sj_set(o, "drivers", strs(u->drivers, u->n_drivers)) && sj_set(o, "disks", strs(u->disks, u->n_disks)) &&
        sj_set(o, "max_power_ma", u->has_power ? sj_u64(u->max_power_ma) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

/* ---- montages ---------------------------------------------------------------------------- */
void st_dg_mounts_free(st_dg_mount *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].dev);
        free(v[k].mount);
        free(v[k].fstype);
        free(v[k].source);
    }
    free(v);
}

static char *replace_all(const char *s, const char *from, const char *to)
{
    ge_ds d = {0};
    size_t fl = strlen(from);
    for (const char *p = s; *p;) {
        if (!strncmp(p, from, fl)) {
            ge_ds_cat(&d, to);
            p += fl;
        } else {
            ge_ds_ch(&d, *p++);
        }
    }
    return d.s ? st_ds_take(&d) : st_strdup("");
}

static bool has_ro(ge_sv o)
{
    size_t i = 0;
    while (i <= o.n) {
        size_t j = i;
        while (j < o.n && o.p[j] != ',') j++;
        if (j - i == 2 && !memcmp(o.p + i, "ro", 2)) return true;
        i = j + 1;
    }
    return false;
}

bool st_dg_parse_mountinfo(const char *s, size_t n, st_dg_mount **out, size_t *nout)
{
    *out = nullptr;
    *nout = 0;
    ge_lines it;
    ge_lines_init(&it, s, n);
    ge_sv l;
    st_dg_mount *v = nullptr;
    size_t nv = 0;
    while (ge_lines_next(&it, &l)) {
        size_t at = SIZE_MAX;
        for (size_t i = 0; i + 3 <= l.n; i++)
            if (!memcmp(l.p + i, " - ", 3)) {
                at = i;
                break;
            }
        if (at == SIZE_MAX) continue;
        ge_sv f[6], g[3];
        size_t nf = 0, ng = 0;
        ge_ws_iter w = ge_ws(ge_sv_of(l.p, at));
        ge_sv t;
        while (ge_ws_next(&w, &t)) {
            if (nf < 6) f[nf] = t;
            nf++;
        }
        w = ge_ws(ge_sv_of(l.p + at + 3, l.n - at - 3));
        while (ge_ws_next(&w, &t)) {
            if (ng < 3) g[ng] = t;
            ng++;
        }
        if (nf < 6 || ng < 3) continue;
        char *mp = sd_strn(f[4].p, f[4].n);
        char *m1 = mp ? replace_all(mp, "\\040", " ") : nullptr;
        char *m2 = m1 ? replace_all(m1, "\\011", "\t") : nullptr;
        char *m3 = m2 ? replace_all(m2, "\\134", "\\") : nullptr;
        free(mp);
        free(m1);
        free(m2);
        st_dg_mount m = {.dev = sd_strn(f[2].p, f[2].n),
                         .mount = m3,
                         .fstype = sd_strn(g[0].p, g[0].n),
                         .source = sd_strn(g[1].p, g[1].n),
                         .rw_here = !has_ro(f[5]),
                         .rw_super = !has_ro(g[2])};
        st_dg_mount *nvv = m.dev && m.mount && m.fstype && m.source ? realloc(v, (nv + 1) * sizeof *nvv) : nullptr;
        if (!nvv) {
            free(m.dev);
            free(m.mount);
            free(m.fstype);
            free(m.source);
            st_dg_mounts_free(v, nv);
            return false;
        }
        v = nvv;
        v[nv++] = m;
    }
    *out = v;
    *nout = nv;
    return true;
}

bool st_dg_readonly_disks(const st_dg_mount *m, size_t nm, char *const *data, size_t nd, size_t **out, size_t *nout)
{
    *out = nullptr;
    *nout = 0;
    const char **wanted = calloc(nd + 1, sizeof *wanted);
    size_t nw = 0;
    if (!wanted) return false;
    for (size_t k = 0; k < nd; k++) {
        const char *best = nullptr;
        size_t bl = 0;
        for (size_t j = 0; j < nm; j++)
            if (path_starts_with(data[k], m[j].mount) && (!best || strlen(m[j].mount) >= bl)) {
                best = m[j].mount;
                bl = strlen(best);
            }
        if (best) wanted[nw++] = best;
    }
    size_t *r = calloc(nm + 1, sizeof *r);
    if (!r) {
        free(wanted);
        return false;
    }
    size_t nr = 0;
    static const char *const FS[] = {"ext4", "ext3", "ext2", "btrfs", "xfs", "f2fs"};
    for (size_t j = 0; j < nm; j++) {
        bool fs = false;
        for (int k = 0; k < 6; k++) fs |= !strcmp(m[j].fstype, FS[k]);
        bool w = !strcmp(m[j].mount, "/");
        for (size_t k = 0; k < nw && !w; k++) w = !strcmp(wanted[k], m[j].mount);
        if (!strncmp(m[j].source, "/dev/", 5) && !m[j].rw_super && fs && w) r[nr++] = j;
    }
    free(wanted);
    *out = r;
    *nout = nr;
    return true;
}

/* ---- dossiers de données ----------------------------------------------------------------- */
const char *st_dg_fr_label(const char *l)
{
    if (!strcmp(l, "configuration")) return "configuration";
    if (!strcmp(l, "state")) return "état";
    if (!strcmp(l, "recordings")) return "enregistrements";
    if (!strcmp(l, "archives")) return "archives RINEX";
    return l;
}

void st_dg_datapaths_free(st_dg_datapath *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].path);
        free(v[k].abs);
    }
    free(v);
}

/* `disk_extra(sys, device)` : (USB, modèle). */
static bool disk_extra(const char *sys, const char *device, char **model)
{
    const char *name = device;
    while (!strncmp(name, "/dev/", 5)) name += 5;
    ge_ds b = {0}, p = {0};
    sd_join(&b, sys, "block");
    sd_join(&p, b.s ? b.s : "", name);
    ge_ds_free(&b);
    char *c = p.s ? realpath(p.s, nullptr) : nullptr;
    bool usb = false;
    if (c) {
        ge_ds l = {0};
        sd_lossy(&l, c, strlen(c));
        usb = l.s && strstr(l.s, "/usb") != nullptr;
        ge_ds_free(&l);
        free(c);
    }
    char *v = rd(p.s ? p.s : "", "device/vendor"), *m = rd(p.s ? p.s : "", "device/model");
    char *x = v && m ? sd_fmt("%s %s", v, m) : nullptr;
    free(v);
    free(m);
    *model = nullptr;
    if (x) {
        ge_sv t = ge_sv_trim(ge_sv_cstr(x));
        *model = sd_strn(t.p, t.n);
        free(x);
    }
    ge_ds_free(&p);
    return usb;
}

/* `owner_and_access(p)`. */
static bool owner_and_access(const char *p, char **owner, char **mode, bool *w)
{
    struct stat st;
    if (stat(p, &st) != 0) return false;
    char uid[24];
    snprintf(uid, sizeof uid, "%lu", (unsigned long)st.st_uid);
    char *name = nullptr;
    size_t n;
    char *pw = sd_read_utf8("/etc/passwd", (size_t)64 << 20, &n);
    if (pw) {
        ge_lines it;
        ge_lines_init(&it, pw, n);
        ge_sv l;
        while (!name && ge_lines_next(&it, &l)) {
            /* split(':') : au moins trois champs, le troisième égal à l'uid */
            const char *a = memchr(l.p, ':', l.n);
            if (!a) continue;
            const char *b2 = memchr(a + 1, ':', l.n - (size_t)(a + 1 - l.p));
            if (!b2) continue;
            const char *c3 = memchr(b2 + 1, ':', l.n - (size_t)(b2 + 1 - l.p));
            size_t fl = c3 ? (size_t)(c3 - b2 - 1) : l.n - (size_t)(b2 + 1 - l.p);
            if (fl == strlen(uid) && !memcmp(b2 + 1, uid, fl)) name = sd_strn(l.p, (size_t)(a - l.p));
        }
        free(pw);
    }
    if (!name) name = sd_fmt("uid %s", uid);
    char md[16];
    snprintf(md, sizeof md, "%04o", (unsigned)(st.st_mode & 07777));
    *owner = name;
    *mode = st_strdup(md);
    *w = access(p, W_OK) == 0;
    return *owner && *mode;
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

static const char *jstr(const sj *o, const char *k, const char *dflt)
{
    const sj *v = o && o->kind == SJ_OBJ ? sj_get(o, k) : nullptr;
    return v && v->kind == SJ_STR ? v->s.p : dflt;
}

static sj *jclone(const sj *o, const char *k)
{
    const sj *v = o && o->kind == SJ_OBJ ? sj_get(o, k) : nullptr;
    return v ? sj_clone(v) : sj_null();
}

#define T(x) do { if (!(x)) ok = false; } while (0)

bool st_dg_storage_checks(const sj *inv, const st_dg_mount *m, size_t nm, const st_dg_usb *u, size_t nu,
                          const st_dg_datapath *data, size_t nd, const char *sys, const st_kcat_summary *k, size_t nk,
                          st_dg_check **out, size_t *nout, sj **disks_out)
{
    bool ok = true;
    cvec cv = {.ok = true};
    sj *dout = sj_arr();
    const sj *disks = inv && inv->kind == SJ_OBJ ? sj_get(inv, "disks") : nullptr;
    const sj *pl = inv && inv->kind == SJ_OBJ ? sj_get(inv, "placements") : nullptr;
    if (disks && disks->kind != SJ_ARR) disks = nullptr;
    if (pl && pl->kind != SJ_ARR) pl = nullptr;
    /* données sur la carte SD (dédoublonnées comme `Vec::dedup`) */
    const char *on_sd[64];
    size_t nsd = 0;
    const char **used = calloc((pl ? pl->a.n : 0) + 1, sizeof *used);
    size_t nused = 0;
    T(dout && used);
    for (size_t i = 0; ok && pl && i < pl->a.n; i++) {
        const sj *p = pl->a.v[i];
        const char *kd = jstr(p, "kind", nullptr), *dt = jstr(p, "data", nullptr), *dv = jstr(p, "device", nullptr);
        if (kd && (!strcmp(kd, "SD") || !strcmp(kd, "eMMC")) && dt) {
            const char *fr = st_dg_fr_label(dt);
            if ((!nsd || strcmp(on_sd[nsd - 1], fr)) && nsd < 64) on_sd[nsd++] = fr;
        }
        if (dv) used[nused++] = dv;
    }
    ge_ds sdj = {0};
    for (size_t i = 0; i < nsd; i++) {
        if (i) ge_ds_cat(&sdj, ", ");
        ge_ds_cat(&sdj, on_sd[i]);
    }
    char **unmounted = nullptr;
    size_t nun = 0;
    st_dg_check c;
    for (size_t i = 0; ok && disks && i < disks->a.n; i++) {
        const sj *d = disks->a.v[i];
        const char *dev = jstr(d, "device", ""), *kind = jstr(d, "kind", "unknown");
        char *model = nullptr;
        bool is_usb = disk_extra(sys, dev, &model);
        if (!model) {
            ok = false;
            break;
        }
        const sj *vols = d->kind == SJ_OBJ ? sj_get(d, "volumes") : nullptr;
        if (vols && vols->kind != SJ_ARR) vols = nullptr;
        sj *o = sj_obj();
        T(o && sj_set(o, "device", sj_str(dev)) && sj_set(o, "kind", sj_str(kind)) && sj_set(o, "usb", sj_bool(is_usb)) &&
          sj_set(o, "model", sj_str(model)) && sj_set(o, "size_bytes", jclone(d, "size_bytes")) &&
          sj_set(o, "smart", jclone(d, "smart")) && sj_set(o, "volumes", vols ? sj_clone(vols) : sj_arr()) &&
          sj_push(dout, o));
        if (!ok) {
            sj_free(o);
            free(model);
            break;
        }
        const sj *sz = d->kind == SJ_OBJ ? sj_get(d, "size_bytes") : nullptr;
        uint64_t size = sz && sz->kind == SJ_U64 ? sz->u : 0;
        if (size == 0 || !strcmp(kind, "SD") || !strcmp(kind, "eMMC")) {
            free(model);
            continue;
        }
        char *label = model[0] ? sd_fmt("%s (%s)", dev, model) : st_strdup(dev);
        free(model);
        if (!label) {
            ok = false;
            break;
        }
        if (!vols || vols->a.n == 0) {
            T(sd_sv_push(&unmounted, &nun, label));
            free(label);
            continue;
        }
        bool isused = false;
        for (size_t j = 0; j < nused; j++) isused |= !strcmp(used[j], dev);
        if (isused || !nsd) {
            free(label);
            continue;
        }
        for (size_t j = 0; ok && j < vols->a.n; j++) {
            const char *mp = jstr(vols->a.v[j], "mount", "");
            if (!strcmp(mp, "/") || !strncmp(mp, "/boot", 5)) continue;
            char **why = nullptr;
            size_t nwhy = 0;
            for (size_t q = 0; q < nm; q++)
                if (!strcmp(m[q].mount, mp)) {
                    if (m[q].rw_super && !m[q].rw_here) {
                        char *x = sd_fmt("%s est en lecture seule pour la Station : le service n'a le droit d'écrire que "
                                         "dans /etc/rtkc-station et /var/lib/rtkc-station (ReadWritePaths du "
                                         "service systemd)",
                                         mp);
                        T(x && sd_sv_push(&why, &nwhy, x));
                        free(x);
                    }
                    break;
                }
            char *owner = nullptr, *mode = nullptr;
            bool w;
            if (owner_and_access(mp, &owner, &mode, &w) && !w) {
                char *x = sd_fmt("%s appartient au compte « %s » (droits %s) : le compte rtkc ne peut pas y écrire",
                                 mp, owner, mode);
                T(x && sd_sv_push(&why, &nwhy, x));
                free(x);
            }
            free(owner);
            free(mode);
            for (size_t q = 0; q < nd; q++)
                if (data[q].relative) {
                    char *x = sd_fmt("le dossier « %s » (%s) est un chemin relatif : il est placé sous "
                                     "/etc/rtkc-station, donc sur la carte SD",
                                     data[q].path, st_dg_fr_label(data[q].label));
                    T(x && sd_sv_push(&why, &nwhy, x));
                    free(x);
                }
            char *key = sd_fmt("ssd_unused:%s", dev);
            T(key && st_dg_check_init(&c, key, "Disque supplémentaire non utilisé par la Station"));
            free(key);
            if (ok) {
                c.level = "warning";
                st_dg_set(&c.detail, sd_fmt("%s détecté et monté sur %s, non utilisé par la Station : %s sur la carte SD",
                                            label, mp, sdj.s ? sdj.s : ""));
                if (!nwhy) {
                    st_dg_set(&c.cause, st_strdup("les dossiers de la Station ne pointent pas vers ce disque"));
                } else {
                    ge_ds x = {0};
                    for (size_t q = 0; q < nwhy; q++) {
                        if (q) ge_ds_cat(&x, " ; ");
                        ge_ds_cat(&x, why[q]);
                    }
                    st_dg_set(&c.cause, x.s ? st_ds_take(&x) : nullptr);
                    ge_ds_free(&x);
                }
                T(st_dg_check_add(&c, "Système › Disques et données › Déplacement SSD : copie vérifiée puis bascule "
                                      "(demande le contrôleur de stockage)"));
                char *x = sd_fmt("Sinon, à la main : un dossier sur %s appartenant à rtkc, ajouté à ReadWritePaths "
                                 "du service, puis un chemin absolu dans Réglages › Enregistrements",
                                 mp);
                T(x && st_dg_check_add(&c, x));
                free(x);
                cpush(&cv, &c);
            }
            sd_sv_free(why, nwhy);
        }
        free(label);
    }
    for (size_t i = 0; ok && i < nu; i++) {
        if (strcmp(u[i].kind, "disque") || u[i].n_disks) continue;
        char *key = sd_fmt("usb_disk_missing:%s", u[i].port);
        T(key && st_dg_check_init(&c, key, "Disque USB vu mais non reconnu"));
        free(key);
        if (!ok) break;
        c.level = "critical";
        ge_ds dr = {0};
        if (!u[i].n_drivers) ge_ds_cat(&dr, "aucun");
        for (size_t j = 0; j < u[i].n_drivers; j++) {
            if (j) ge_ds_cat(&dr, ", ");
            ge_ds_cat(&dr, u[i].drivers[j]);
        }
        st_dg_set(&c.detail, sd_fmt("%s (%s, port %s, pilote %s) branché, mais aucun disque n'a été créé",
                                    u[i].name[0] ? u[i].name : "appareil de stockage", u[i].id, u[i].port, dr.s ? dr.s : ""));
        ge_ds_free(&dr);
        st_dg_set(&c.cause, st_strdup("adaptateur USB-SATA mal pris en charge par le pilote UAS (JMicron, ASMedia, "
                                      "Realtek), alimentation insuffisante du disque (Pi 5 : 600 mA par défaut sur l'USB), "
                                      "câble ou hub"));
        T(st_dg_check_add(&c, "Journaux › Noyau : chercher les lignes « uas », « reset », « error -71 »"));
        char *x = sd_fmt("Essayer sans UAS : ajouter usb-storage.quirks=%s:u à /boot/firmware/cmdline.txt, puis redémarrer",
                         u[i].id);
        T(x && st_dg_check_add(&c, x));
        free(x);
        T(st_dg_check_add(&c, "Brancher le disque sur un hub USB alimenté ou une alimentation officielle 5 V 5 A (Pi 5)"));
        cpush(&cv, &c);
    }
    if (ok && nun) {
        T(st_dg_check_init(&c, "disk_unmounted", "Disque détecté mais non monté"));
        if (ok) {
            c.level = "warning";
            ge_ds x = {0};
            for (size_t i = 0; i < nun; i++) {
                if (i) ge_ds_cat(&x, ", ");
                ge_ds_cat(&x, unmounted[i]);
            }
            st_dg_set(&c.detail, sd_fmt("%s : vu par le système, sans point de montage", x.s ? x.s : ""));
            ge_ds_free(&x);
            st_dg_set(&c.cause, st_strdup("aucune ligne dans /etc/fstab, système de fichiers non reconnu ou disque non "
                                          "formaté"));
            T(st_dg_check_add(&c, "Sur la machine : lsblk -f pour voir le système de fichiers"));
            T(st_dg_check_add(&c, "Ajouter le montage dans /etc/fstab (avec nofail) ou utiliser Déplacement SSD"));
            cpush(&cv, &c);
        }
    }
    sd_sv_free(unmounted, nun);
    ge_ds_free(&sdj);
    free(used);
    /* lecture seule, erreurs du noyau */
    char **abs = calloc(nd + 1, sizeof *abs);
    for (size_t i = 0; abs && i < nd; i++) abs[i] = data[i].abs;
    size_t *ro = nullptr, nro = 0;
    T(abs && st_dg_readonly_disks(m, nm, abs, nd, &ro, &nro));
    free(abs);
    T(st_dg_check_init(&c, "disk_health", "Santé des disques (carte SD, eMMC, SSD)"));
    if (ok) {
        size_t nkerr = 0;
        bool crit = false;
        ge_ds kd = {0};
        for (size_t i = 0; i < nk; i++) {
            st_kcat cat = k[i].cat;
            if (cat != ST_KC_EXT4 && cat != ST_KC_DISK_IO && cat != ST_KC_MMC && cat != ST_KC_READ_ONLY && cat != ST_KC_UAS)
                continue;
            if (nkerr) ge_ds_cat(&kd, " ; ");
            nkerr++;
            crit |= !strcmp(st_kcat_level(cat), "critical");
            sd_dsfmt(&kd, "%s : %U ligne(s)", st_kcat_label(cat), (unsigned long long)k[i].count);
        }
        if (nro) {
            c.level = "critical";
            ge_ds x = {0};
            for (size_t i = 0; i < nro; i++) {
                if (i) ge_ds_cat(&x, ", ");
                sd_dsfmt(&x, "%s (%s)", m[ro[i]].mount, m[ro[i]].source);
            }
            st_dg_set(&c.detail, sd_fmt("passé en lecture seule par le noyau : %s", x.s ? x.s : ""));
            ge_ds_free(&x);
        } else if (nkerr) {
            c.level = crit ? "critical" : "warning";
            st_dg_set(&c.detail, kd.s ? st_ds_take(&kd) : st_strdup(""));
        } else {
            c.level = "ok";
            st_dg_set(&c.detail, st_strdup("aucune erreur de disque dans le journal du noyau depuis le démarrage"));
        }
        ge_ds_free(&kd);
        if (strcmp(c.level, "ok")) {
            st_dg_set(&c.cause, st_strdup("carte SD usée ou contrefaite, coupure de courant pendant une écriture, "
                                          "adaptateur USB-SATA ou câble défaillant"));
            T(st_dg_check_add(&c, "Journaux › Noyau : lignes d'erreur de disque"));
            T(st_dg_check_add(&c, "Sauvegarder la configuration (Réglages › Sauvegarde) et prévoir une carte SD neuve "
                                  "de marque"));
            T(st_dg_check_add(&c, "Préférer un SSD pour les enregistrements"));
        }
        /* en tête */
        cpush(&cv, &c);
        if (cv.ok && cv.n > 1) {
            st_dg_check h = cv.v[cv.n - 1];
            memmove(cv.v + 1, cv.v, (cv.n - 1) * sizeof *cv.v);
            cv.v[0] = h;
        }
    }
    free(ro);
    if (!ok || !cv.ok) {
        st_dg_checks_free(cv.v, cv.n);
        sj_free(dout);
        return false;
    }
    *out = cv.v;
    *nout = cv.n;
    *disks_out = dout;
    return true;
}

/* ---- alimentation ------------------------------------------------------------------------ */
bool st_dg_power_check(const st_dg_power *p, bool is_pi, int64_t now, st_dg_check *c)
{
    if (!st_dg_check_init(c, "power", "Alimentation")) return false;
    bool ok = true;
    bool krecent = p->has_klast && wsub(now, p->kernel_last_ms) < 3600000;
    bool uv = false, uvo = false, thr = false;
    for (size_t k = 0; k < p->n_flags; k++) {
        uv |= !strcmp(p->flags[k], "under_voltage");
        uvo |= !strcmp(p->flags[k], "under_voltage_occurred");
        thr |= !strncmp(p->flags[k], "throttled", 9) || !strncmp(p->flags[k], "freq_capped", 11) ||
               !strncmp(p->flags[k], "soft_temp", 9);
    }
    if (uv || (p->has_alarm && p->alarm)) {
        c->level = "critical";
        st_dg_set(&c->detail, st_strdup("sous-tension en ce moment"));
    } else if ((p->has_kuv && p->kernel_undervoltage > 0) || uvo) {
        c->level = krecent ? "critical" : "warning";
        st_dg_set(&c->detail, p->has_kuv && p->kernel_undervoltage > 0
                                  ? sd_fmt("%U sous-tension(s) depuis le démarrage (journal du noyau)",
                                           (unsigned long long)p->kernel_undervoltage)
                                  : st_strdup("une sous-tension a eu lieu depuis le démarrage"));
    } else if (p->has_throttled || p->has_alarm) {
        c->level = "ok";
        st_dg_set(&c->detail, st_strdup(p->has_throttled
                                            ? "alimentation correcte (firmware : aucun bridage ni sous-tension)"
                                            : "alimentation correcte (alarme de sous-tension du noyau, capteur rpi_volt)"));
        if (thr) {
            c->level = "warning";
            st_dg_set(&c->detail, st_strdup("processeur bridé ou fréquence plafonnée (température ou alimentation)"));
        }
    } else if (p->has_kuv && p->kernel_undervoltage == 0) {
        c->level = "ok";
        st_dg_set(&c->detail, st_strdup("aucune sous-tension dans le journal du noyau depuis le démarrage (pas de "
                                        "capteur lisible)"));
    } else {
        c->level = "unknown";
        st_dg_set(&c->detail, st_strdup(is_pi ? "non mesurable sous ce système : ni get_throttled du firmware ni "
                                                "capteur rpi_volt lisibles, et journal du noyau inaccessible"
                                              : "non mesurable sous ce système"));
        T(st_dg_check_add(c, "Ajouter le compte rtkc au groupe systemd-journal (relancer install.sh) pour lire le "
                             "journal du noyau"));
        if (!ok || !c->detail) st_dg_check_free(c);
        return ok && c->key;
    }
    if (strcmp(c->level, "ok")) {
        st_dg_set(&c->cause, st_strdup("bloc d'alimentation trop faible ou câble trop fin/long, trop d'appareils "
                                       "alimentés par l'USB du micro-ordinateur (récepteurs, SSD)"));
        T(st_dg_check_add(c, "Alimentation officielle : 5,1 V 3 A (Pi 4), 5 V 5 A (Pi 5), câble court"));
        T(st_dg_check_add(c, "Récepteurs et disques sur un hub USB alimenté"));
    }
    if (!ok || !c->detail) {
        st_dg_check_free(c);
        return false;
    }
    return true;
}

sj *st_dg_power_json(const st_dg_power *p)
{
    sj *o = sj_obj(), *f = sj_arr();
    bool ok = o && f;
    for (size_t k = 0; ok && k < p->n_flags; k++) ok = sj_push(f, sj_str(p->flags[k]));
    ok = ok && sj_set(o, "flags", f);
    if (!ok) sj_free(f);
    ok = ok && sj_set(o, "throttled", p->has_throttled ? sj_u64(p->throttled) : sj_null()) &&
         sj_set(o, "rpi_volt_alarm", p->has_alarm ? sj_bool(p->alarm) : sj_null()) &&
         sj_set(o, "kernel_undervoltage", p->has_kuv ? sj_u64(p->kernel_undervoltage) : sj_null()) &&
         sj_set(o, "kernel_last_ms", p->has_klast ? sj_i64(p->kernel_last_ms) : sj_null());
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* ---- démarrages -------------------------------------------------------------------------- */
void st_dg_boots_free(st_dg_boot *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(v[k].id);
        free(v[k].end);
    }
    free(v);
}

const char *st_dg_boot_end(const char *tail, size_t n)
{
    if (ge_sv_trim(ge_sv_of(tail, n)).n == 0) return "inconnue";
    static const char *const CLEAN[] = {"systemd-shutdown",
                                        "reached target system reboot",
                                        "reached target system power off",
                                        "reached target power-off",
                                        "reached target reboot",
                                        "reached target system halt",
                                        "reboot: restarting system",
                                        "reboot: power down",
                                        "journal stopped",
                                        "shutting down."};
    char *l = sd_strn(tail, n);
    if (!l) return "brutale";
    for (size_t i = 0; i < n; i++)
        if (l[i] >= 'A' && l[i] <= 'Z') l[i] = (char)(l[i] + 32);
    bool clean = false;
    for (int k = 0; k < 10 && !clean; k++) {
        size_t m = strlen(CLEAN[k]);
        for (size_t i = 0; i + m <= n && !clean; i++) clean = !memcmp(l + i, CLEAN[k], m);
    }
    free(l);
    return clean ? "propre" : "brutale";
}

bool st_dg_note_boot(st_dg_boot **v, size_t *n, const char *id, int64_t started, int64_t now, bool *fresh)
{
    if (*n && !strcmp((*v)[*n - 1].id, id)) {
        (*v)[*n - 1].last_seen_ms = now;
        *fresh = false;
        return true;
    }
    st_dg_boot *nv = realloc(*v, (*n + 1) * sizeof *nv);
    char *c = st_strdup(id);
    if (!nv || !c) {
        if (nv) *v = nv;
        free(c);
        return false;
    }
    *v = nv;
    nv[(*n)++] = (st_dg_boot){.id = c, .started_ms = started, .last_seen_ms = now};
    if (*n > 20) {
        free(nv[0].id);
        free(nv[0].end);
        memmove(nv, nv + 1, (*n - 1) * sizeof *nv);
        (*n)--;
    }
    *fresh = true;
    return true;
}

bool st_dg_boots_check(const st_dg_boot *v, size_t n, bool has_up, uint64_t up, int64_t now, st_dg_check *c)
{
    if (!st_dg_check_init(c, "boots", "Démarrages de la machine")) return false;
    ge_ds u = {0};
    if (has_up) {
        ge_ds_cat(&u, "en marche depuis ");
        st_dg_dur(&u, (int64_t)up);
    } else {
        ge_ds_cat(&u, "durée de marche inconnue");
    }
    size_t nrec = 0, nbr = 0;
    const st_dg_boot *last = nullptr;
    for (size_t i = n; i-- > 0;) {
        if (i == n - 1) continue; /* skip(1) */
        if (!(wsub(now, v[i].last_seen_ms) < 7LL * 86400000)) continue;
        nrec++;
        if (v[i].end && !strcmp(v[i].end, "brutale")) {
            if (!nbr) last = &v[i];
            nbr++;
        }
    }
    bool ok = !u.oom;
    if (nbr) {
        c->level = "warning";
        ge_ds t = {0};
        st_dg_utc(&t, last->last_seen_ms);
        st_dg_set(&c->detail, sd_fmt("%s ; %U arrêt(s) brutal(aux) sur 7 jours, le dernier vers %s", u.s ? u.s : "",
                                     (unsigned long long)nbr, t.s ? t.s : ""));
        ge_ds_free(&t);
        st_dg_set(&c->cause, st_strdup("coupure de courant, sous-tension, blocage de la machine (chien de garde) ou "
                                       "débranchement"));
        T(st_dg_check_add(c, "Alimentation ci-dessus et onduleur éventuel"));
        T(st_dg_check_add(c, "Journaux › Service : dernières lignes avant l'arrêt"));
    } else {
        c->level = "ok";
        st_dg_set(&c->detail, nrec ? sd_fmt("%s ; %U redémarrage(s) propre(s) sur 7 jours", u.s ? u.s : "",
                                            (unsigned long long)nrec)
                                   : st_strdup(u.s ? u.s : ""));
    }
    ge_ds_free(&u);
    if (!ok || !c->detail) {
        st_dg_check_free(c);
        return false;
    }
    return true;
}

sj *st_dg_boot_json(const st_dg_boot *b)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "id", sj_str(b->id)) && sj_set(o, "started_ms", sj_i64(b->started_ms)) &&
        sj_set(o, "last_seen_ms", sj_i64(b->last_seen_ms)) && sj_set(o, "end", b->end ? sj_str(b->end) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

/* `Boot` (serde) : objet (champ en double refusé, inconnus ignorés) ou tableau. */
static bool as_i64x(const sj *v, int64_t *out)
{
    if (!v) return false;
    if (v->kind == SJ_I64) {
        *out = v->i;
        return true;
    }
    if (v->kind == SJ_U64 && v->u <= INT64_MAX) {
        *out = (int64_t)v->u;
        return true;
    }
    return false;
}

static bool field(const sj *o, const char *name, size_t k, const sj **v)
{
    if (o->kind == SJ_ARR) {
        *v = k < o->a.n ? o->a.v[k] : nullptr;
        return true;
    }
    if (sj_count_key(o, name) > 1) return false;
    *v = sj_get(o, name);
    return true;
}

bool st_dg_boots_parse(const char *s, size_t n, st_dg_boot **out, size_t *nout)
{
    *out = nullptr;
    *nout = 0;
    if (!ge_utf8_valid(s, n)) return false;
    sj *v = sj_parse_multi(s, n);
    if (!v || v->kind != SJ_ARR) {
        sj_free(v);
        return false;
    }
    st_dg_boot *b = v->a.n ? calloc(v->a.n, sizeof *b) : nullptr;
    bool ok = !v->a.n || b;
    size_t nb = 0;
    for (size_t i = 0; ok && i < v->a.n; i++) {
        const sj *e = v->a.v[i];
        const sj *id, *st, *ls, *end;
        ok = (e->kind == SJ_OBJ || (e->kind == SJ_ARR && e->a.n >= 3 && e->a.n <= 4)) && field(e, "id", 0, &id) &&
             field(e, "started_ms", 1, &st) && field(e, "last_seen_ms", 2, &ls) && field(e, "end", 3, &end) && id &&
             id->kind == SJ_STR && as_i64x(st, &b[nb].started_ms) && as_i64x(ls, &b[nb].last_seen_ms) &&
             (!end || end->kind == SJ_NULL || end->kind == SJ_STR);
        if (!ok) break;
        b[nb].id = sd_strn(id->s.p, id->s.n);
        b[nb].end = end && end->kind == SJ_STR ? sd_strn(end->s.p, end->s.n) : nullptr;
        nb++;
        ok = b[nb - 1].id && (!(end && end->kind == SJ_STR) || b[nb - 1].end);
    }
    sj_free(v);
    if (!ok) {
        st_dg_boots_free(b, nb);
        return false;
    }
    *out = b;
    *nout = nb;
    return true;
}
