/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Données de la maquette Vigie, propres à la Station C. Voir st_vigie.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_rinex.h"
#include "station/st_vigie.h"
#include "station/st_signal_watch.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdckdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "station/st_etats.h"
#include "station/st_records.h"
#include "../../engine/src/ge_text.h"
#include "station/st_system.h"
#include "station/st_files.h"
#include "station/st_settings.h"
#include "station/st_advice.h"
#include "station/st_correction.h"
#include "station/st_firmware.h"
#include "station/st_rx_exp.h"
#include "../../station/src/st_util.h"

/* ==== Fichiers d'historique ==================================================================== */

/* Nom de fichier simple : pas de '/', pas de point en tête, ni vide. */
static bool name_ok(const char *name) { return name && name[0] && name[0] != '.' && !strchr(name, '/'); }

/* Dossier `historiques` (descripteur), créé au besoin ; -1 si absent ou refusé (lien). */
static int histo_dir(const char *dir, bool create)
{
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0) return -1;
    if (create && mkdirat(d, ST_HISTO_DIR, 0755) != 0 && errno != EEXIST) {
        close(d);
        return -1;
    }
    int h = openat(d, ST_HISTO_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(d);
    return h;
}

static bool write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += k;
        n -= (size_t)k;
    }
    return true;
}

/* Fichier ordinaire entier (au plus `limit` octets) ; nullptr si absent, lien ou trop gros. */
static char *read_at(int h, const char *name, size_t limit, size_t *n, bool *absent)
{
    *n = 0;
    *absent = false;
    int fd = openat(h, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        *absent = errno == ENOENT;
        return nullptr;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > limit) {
        close(fd);
        return nullptr;
    }
    size_t sz = (size_t)st.st_size;
    char *b = malloc(sz + 1);
    size_t got = 0;
    while (b && got < sz) {
        ssize_t k = read(fd, b + got, sz - got);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        got += (size_t)k;
    }
    close(fd);
    if (!b) return nullptr;
    b[got] = 0;
    *n = got;
    return b;
}

/* `t` d'une ligne écrite par ce module (`{"t":<entier>,…`) ; faux si la ligne n'a pas cette forme. */
static bool line_t(const char *p, size_t n, int64_t *t)
{
    if (n < 6 || memcmp(p, "{\"t\":", 5) != 0) return false;
    size_t i = 5;
    bool neg = i < n && p[i] == '-';
    if (neg) i++;
    if (i >= n || p[i] < '0' || p[i] > '9') return false;
    int64_t v = 0;
    for (; i < n && p[i] >= '0' && p[i] <= '9'; i++) {
        if (v > (INT64_MAX - 9) / 10) return false;
        v = v * 10 + (p[i] - '0');
    }
    if (i >= n || (p[i] != ',' && p[i] != '}')) return false;
    *t = neg ? -v : v;
    return true;
}

/* Réécrit `name` sans les lignes de t < since (ni illisibles), réduit aux 3/4 de max_bytes au-delà
 * de max_bytes. Rien n'est réécrit si rien n'est ôté. */
static bool rewrite(int h, const char *name, int64_t since, size_t max_bytes, size_t *removed)
{
    if (removed) *removed = 0;
    size_t n;
    bool absent;
    /* Un fichier plus de quatre fois trop gros (écrit par autre chose) est remis à zéro. */
    char *b = read_at(h, name, max_bytes * 4, &n, &absent);
    if (!b) {
        if (absent) return true;
        struct stat st;
        if (fstatat(h, name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode)) {
            int fd = openat(h, name, O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0) return false;
            close(fd);
            return true;
        }
        return false;
    }
    /* Débuts des lignes gardées. */
    size_t cap = 64, nk = 0, dropped = 0;
    size_t *off = malloc(cap * sizeof *off), *len = malloc(cap * sizeof *len);
    bool ok = off && len;
    size_t kept = 0;
    for (size_t a = 0; ok && a < n;) {
        const char *e = memchr(b + a, '\n', n - a);
        size_t l = e ? (size_t)(e - (b + a)) : n - a;
        int64_t t;
        if (e && line_t(b + a, l, &t) && t >= since) {
            if (nk == cap) {
                cap *= 2;
                size_t *o2 = realloc(off, cap * sizeof *o2);
                if (o2) off = o2;
                size_t *l2 = o2 ? realloc(len, cap * sizeof *l2) : nullptr;
                if (l2) len = l2;
                if (!o2 || !l2) {
                    ok = false;
                    break;
                }
            }
            off[nk] = a;
            len[nk] = l + 1;
            kept += l + 1;
            nk++;
        } else {
            dropped++;
        }
        a += l + (e ? 1 : 0);
    }
    size_t first = 0;
    if (ok && kept > max_bytes)
        while (first < nk && kept > max_bytes / 4 * 3) {
            kept -= len[first++];
            dropped++;
        }
    if (ok && dropped) {
        char tmp[300];
        int w = snprintf(tmp, sizeof tmp, ".%s.tmp", name);
        ok = w > 0 && (size_t)w < sizeof tmp;
        if (ok) {
            (void)unlinkat(h, tmp, 0);
            int fd = openat(h, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
            ok = fd >= 0;
            for (size_t k = first; ok && k < nk; k++) ok = write_all(fd, b + off[k], len[k]);
            if (fd >= 0) {
                ok = ok && fsync(fd) == 0;
                ok = close(fd) == 0 && ok;
            }
            ok = ok && renameat(h, tmp, h, name) == 0;
            if (!ok) (void)unlinkat(h, tmp, 0);
        }
    }
    if (ok && removed) *removed = dropped;
    free(off);
    free(len);
    free(b);
    return ok;
}

bool st_histo_append(const char *dir, const char *name, const char *lines, size_t n, size_t max_bytes)
{
    if (!name_ok(name)) return false;
    if (n == 0) return true;
    int h = histo_dir(dir, true);
    if (h < 0) return false;
    int fd = openat(h, name, O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    struct stat st;
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && write_all(fd, lines, n);
    bool big = ok && fstat(fd, &st) == 0 && (uint64_t)st.st_size > max_bytes;
    if (fd >= 0) ok = close(fd) == 0 && ok;
    if (ok && big) ok = rewrite(h, name, INT64_MIN, max_bytes, nullptr);
    close(h);
    return ok;
}

bool st_histo_purge(const char *dir, const char *name, int64_t now_ms, int64_t keep_ms, size_t max_bytes,
                    size_t *removed)
{
    if (removed) *removed = 0;
    if (!name_ok(name)) return false;
    int h = histo_dir(dir, false);
    if (h < 0) return errno == ENOENT;
    int64_t since;
    if (ckd_sub(&since, now_ms, keep_ms)) since = INT64_MIN;
    bool ok = rewrite(h, name, since, max_bytes, removed);
    close(h);
    return ok;
}

static bool ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && memcmp(s + a - b, suf, b) == 0;
}

void st_histo_purge_all(const char *dir, int64_t now_ms)
{
    st_histo_purge_all_keep(dir, now_ms, ST_HISTO_KEEP_MS, ST_VIGIE_ACCESS_KEEP_MS);
}

void st_histo_purge_all_keep(const char *dir, int64_t now_ms, int64_t keep_ms, int64_t access_keep_ms)
{
    int h = histo_dir(dir, false);
    if (h < 0) return;
    int h2 = dup(h);
    DIR *d = h2 >= 0 ? fdopendir(h2) : nullptr;
    if (!d && h2 >= 0) close(h2);
    char **names = nullptr;
    size_t nn = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!name_ok(e->d_name) || !ends_with(e->d_name, ".jsonl")) continue;
        char **v = realloc(names, (nn + 1) * sizeof *v);
        if (!v) break;
        names = v;
        names[nn] = st_strdup(e->d_name);
        if (names[nn]) nn++;
    }
    if (d) closedir(d);
    close(h);
    for (size_t k = 0; k < nn; k++) {
        size_t rm = 0;
        int64_t keep = strcmp(names[k], ST_VIGIE_ACCESS_FILE) ? keep_ms : access_keep_ms;
        if (!st_histo_purge(dir, names[k], now_ms, keep, ST_HISTO_MAX_BYTES, &rm))
            st_log("warn", "station_core", "historiques : purge de %s impossible", names[k]);
        free(names[k]);
    }
    free(names);
}

bool st_histo_erase_except(const char *dir, const char *keep)
{
    int h = histo_dir(dir, false);
    if (h < 0) return errno == ENOENT;
    int h2 = dup(h);
    DIR *d = h2 >= 0 ? fdopendir(h2) : nullptr;
    if (!d && h2 >= 0) close(h2);
    bool ok = d != nullptr, kept = false;
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (keep && !strcmp(e->d_name, keep)) {
            kept = true;
            continue;
        }
        if (unlinkat(h, e->d_name, 0) != 0) ok = false;
    }
    if (d) closedir(d);
    close(h);
    if (kept) return ok; /* le dossier garde ce fichier */
    int p = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (p < 0) return false;
    if (unlinkat(p, ST_HISTO_DIR, AT_REMOVEDIR) != 0 && errno != ENOENT) ok = false;
    close(p);
    return ok;
}

bool st_histo_erase(const char *dir) { return st_histo_erase_except(dir, nullptr); }

sj *st_histo_read(const char *dir, const char *name, int64_t since_ms, st_histo_keep_fn keep, void *arg)
{
    sj *out = sj_arr();
    if (!out || !name_ok(name)) return out;
    int h = histo_dir(dir, false);
    if (h < 0) return out;
    size_t n;
    bool absent;
    char *b = read_at(h, name, ST_HISTO_MAX_BYTES * 4, &n, &absent);
    close(h);
    for (size_t a = 0; b && a < n;) {
        const char *e = memchr(b + a, '\n', n - a);
        size_t l = e ? (size_t)(e - (b + a)) : n - a;
        int64_t t;
        if (e && line_t(b + a, l, &t) && t >= since_ms) {
            sj *v = sj_parse(b + a, l);
            if (v && (!keep || keep(v, arg))) {
                if (!sj_push(out, v)) {
                    sj_free(out);
                    free(b);
                    return nullptr;
                }
            } else {
                sj_free(v);
            }
        }
        a += l + (e ? 1 : 0);
    }
    free(b);
    return out;
}

/* Une ligne : `{"t":<t>,` puis les membres de `o` (objet sans `t`), fin de ligne. */
static void line_of(ge_ds *d, int64_t t, const sj *o)
{
    ge_ds body = {0};
    sj_write(&body, o);
    st_ds_printf(d, "{\"t\":%lld", (long long)t);
    if (body.s && body.len > 2) {
        ge_ds_ch(d, ',');
        ge_ds_catn(d, body.s + 1, body.len - 1);
    } else {
        ge_ds_ch(d, '}');
    }
    ge_ds_ch(d, '\n');
    ge_ds_free(&body);
}

/* ==== Réglages ================================================================================= */

void st_vigie_settings_default(st_vigie_settings *s)
{
    *s = (st_vigie_settings){.historiques = true,
                             .duree_jours = ST_HISTO_KEEP_DAYS,
                             .update_check_daily = true,
                             .maj_creneau = -1,
                             .maj_accord_minute = -1,
                             .age_max_s = ST_VIGIE_AGE_MAX_DEFAUT,
                             .enregistrements_plein = ST_PLACE_CHOIX_ORIGINE,
                             .enregistrements_max_pct = ST_PLACE_SEUIL_DEFAUT};
    memcpy(s->maj_auto, "jamais", sizeof "jamais");
}

void st_vigie_place_dater(st_vigie_settings *s, int64_t now_ms)
{
    uint64_t t = now_ms > 0 ? (uint64_t)now_ms : 0;
    s->enregistrements_choisi_ms = t > s->enregistrements_choisi_ms ? t : s->enregistrements_choisi_ms + 1;
}

void st_vigie_place_origine(st_vigie_settings *s)
{
    s->enregistrements_plein = ST_PLACE_CHOIX_ORIGINE;
    s->enregistrements_plein_choisi = false;
    s->enregistrements_max_pct = ST_PLACE_SEUIL_DEFAUT;
}

static bool patch_maj(st_vigie_settings *n, const sj_member *m, ge_ds *err); /* groupe « systeme » */
static void sys_why(ge_ds *d, const sj *patch, const st_vigie_settings *n);

/* Groupe reglages : durées de conservation tirées du réglage `duree_jours`. */
static uint64_t keep_days_of(const st_vigie_settings *s)
{
    return s->duree_jours >= 1 && s->duree_jours <= ST_HISTO_KEEP_DAYS ? s->duree_jours : ST_HISTO_KEEP_DAYS;
}
static uint64_t access_days_of(const st_vigie_settings *s)
{
    uint64_t d = keep_days_of(s);
    return d < ST_VIGIE_ACCESS_KEEP_DAYS ? d : ST_VIGIE_ACCESS_KEEP_DAYS;
}

/* Groupe reglages : `commune`, `pays` (texte court, null ou "" : effacé) et `duree_jours`. */
static bool patch_place(char *dst, const char *key, const sj *v, ge_ds *err);
static bool patch_duree(st_vigie_settings *n, const sj *v, ge_ds *err);

typedef struct {
    const char *key;
    size_t off;
} bool_key;

static const bool_key BOOL_KEYS[] = {
    {"historiques", offsetof(st_vigie_settings, historiques)},
    {"journal_acces", offsetof(st_vigie_settings, journal_acces)},
    {"recepteurs_experimentaux", offsetof(st_vigie_settings, recepteurs_experimentaux)},
};

/* `code` : null ou "" (effacé), sinon 3 à 9 caractères parmi A-Z, 0-9 et « - » (minuscules mises en
 * capitales). */
static bool patch_code(st_vigie_settings *n, const sj *v, ge_ds *err)
{
    const char *p;
    size_t len;
    if (!v || sj_is_null(v)) {
        n->code[0] = 0;
        return true;
    }
    if (!sj_as_str(v, &p, &len)) {
        ge_ds_cat(err, "réglage code : texte attendu");
        return false;
    }
    if (len == 0) {
        n->code[0] = 0;
        return true;
    }
    if (len < 3 || len > ST_VIGIE_CODE_MAX) {
        ge_ds_cat(err, "réglage code : 3 à 9 caractères");
        return false;
    }
    char c[ST_VIGIE_CODE_MAX + 1];
    for (size_t i = 0; i < len; i++) {
        char x = p[i];
        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (!((x >= 'A' && x <= 'Z') || (x >= '0' && x <= '9') || x == '-')) {
            ge_ds_cat(err, "réglage code : lettres, chiffres et « - » seulement");
            return false;
        }
        c[i] = x;
    }
    c[len] = 0;
    memcpy(n->code, c, len + 1);
    return true;
}

/* Texte court sans caractère de contrôle (UTF-8 valide). */
static bool short_text_ok(const char *p, size_t n, size_t max)
{
    if (n > max || !ge_utf8_valid(p, n)) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)p[i] < 0x20 || p[i] == 0x7f) return false;
    return true;
}

static bool patch_place(char *dst, const char *key, const sj *v, ge_ds *err)
{
    const char *p;
    size_t len;
    if (!v || sj_is_null(v)) {
        dst[0] = 0;
        return true;
    }
    if (!sj_as_str(v, &p, &len) || !short_text_ok(p, len, ST_VIGIE_PLACE_MAX)) {
        st_ds_printf(err, "réglage %s : texte de %d octets au plus, sans caractère de contrôle", key, ST_VIGIE_PLACE_MAX);
        return false;
    }
    memcpy(dst, p, len);
    dst[len] = 0;
    return true;
}

/* `age_max_s` : âge maximal des données d'une sortie réseau, en secondes entières. */
static bool patch_age_max(st_vigie_settings *n, const sj *v, ge_ds *err)
{
    uint64_t d;
    if (!sj_as_u64(v, &d) || d < ST_VIGIE_AGE_MAX_MIN || d > ST_VIGIE_AGE_MAX_MAX) {
        st_ds_printf(err, "réglage age_max_s : entre %d et %d secondes", ST_VIGIE_AGE_MAX_MIN, ST_VIGIE_AGE_MAX_MAX);
        return false;
    }
    n->age_max_s = (uint32_t)d;
    return true;
}

static bool patch_seuil(st_vigie_settings *n, const sj *v, ge_ds *err)
{
    uint64_t d;
    if (!sj_as_u64(v, &d) || d < ST_PLACE_SEUIL_MIN || d > ST_PLACE_SEUIL_MAX) {
        st_ds_printf(err, "réglage enregistrements_max_pct : entre %u et %u %%", ST_PLACE_SEUIL_MIN, ST_PLACE_SEUIL_MAX);
        return false;
    }
    n->enregistrements_max_pct = (uint32_t)d;
    return true;
}

/* Écrite par la Station seule, relue de vigie-ajouts.json ; st_vigie_apply et la reprise d'un fichier la refont. */
static bool patch_choisi(st_vigie_settings *n, const sj *v, ge_ds *err)
{
    uint64_t d;
    if (!sj_as_u64(v, &d) || d > INT64_MAX) {
        ge_ds_cat(err, "réglage enregistrements_choisi_ms : date attendue");
        return false;
    }
    n->enregistrements_choisi_ms = d;
    return true;
}

static bool patch_plein(st_vigie_settings *n, const sj *v, ge_ds *err)
{
    const char *c;
    size_t cn;
    if (!sj_as_str(v, &c, &cn) || strlen(c) != cn || !st_place_choix_de(c, &n->enregistrements_plein)) {
        ge_ds_cat(err, "réglage enregistrements_plein : « pause » ou « effacer »");
        return false;
    }
    n->enregistrements_plein_choisi = true;
    return true;
}

static bool patch_duree(st_vigie_settings *n, const sj *v, ge_ds *err)
{
    uint64_t d;
    if (!sj_as_u64(v, &d) || d < 1 || d > ST_HISTO_KEEP_DAYS) {
        st_ds_printf(err, "réglage duree_jours : entre 1 et %d jours", ST_HISTO_KEEP_DAYS);
        return false;
    }
    n->duree_jours = (uint32_t)d;
    return true;
}

/* `labels` : objet {identifiant de chaîne : libellé} qui remplace tous les libellés ; un libellé
 * vide est retiré. */
static bool patch_labels(st_vigie_settings *n, const sj *v, ge_ds *err)
{
    if (!v || v->kind != SJ_OBJ) {
        ge_ds_cat(err, "réglage labels : objet {chaîne : libellé} attendu");
        return false;
    }
    st_vigie_settings t = *n;
    t.n_labels = 0;
    for (size_t i = 0; i < v->o.n; i++) {
        const sj_member *m = &v->o.m[i];
        const char *p;
        size_t len;
        if (!sj_as_str(m->v, &p, &len)) {
            ge_ds_cat(err, "réglage labels : libellé texte attendu");
            return false;
        }
        if (len == 0) continue;
        if (m->kn == 0 || !short_text_ok(m->k, m->kn, ST_VIGIE_ID_MAX) || !short_text_ok(p, len, ST_VIGIE_LABEL_MAX)) {
            st_ds_printf(err, "réglage labels : chaîne de 1 à %d octets, libellé de %d octets au plus, sans caractère "
                              "de contrôle",
                         ST_VIGIE_ID_MAX, ST_VIGIE_LABEL_MAX);
            return false;
        }
        if (t.n_labels == ST_VIGIE_LABELS_MAX) {
            st_ds_printf(err, "réglage labels : %d libellés au plus", ST_VIGIE_LABELS_MAX);
            return false;
        }
        memcpy(t.labels[t.n_labels].id, m->k, m->kn);
        t.labels[t.n_labels].id[m->kn] = 0;
        memcpy(t.labels[t.n_labels].label, p, len);
        t.labels[t.n_labels].label[len] = 0;
        t.n_labels++;
    }
    *n = t;
    return true;
}

const char *st_vigie_label(const st_vigie_settings *s, const char *chain)
{
    for (size_t k = 0; k < s->n_labels; k++)
        if (!strcmp(s->labels[k].id, chain)) return s->labels[k].label;
    return nullptr;
}

bool st_vigie_settings_patch(st_vigie_settings *s, const sj *patch, ge_ds *err)
{
    if (!patch || patch->kind != SJ_OBJ) {
        ge_ds_cat(err, "réglages : un objet JSON est attendu");
        return false;
    }
    st_vigie_settings n = *s;
    for (size_t i = 0; i < patch->o.n; i++) {
        const sj_member *m = &patch->o.m[i];
        if (!strcmp(m->k, "code")) {
            if (!patch_code(&n, m->v, err)) return false;
            continue;
        }
        if(!strcmp(m->k,"update_check_daily")){
            if(!sj_as_bool(m->v,&n.update_check_daily))return false;
            continue;
        }
        if(!strcmp(m->k,"hub_read")){
            if(m->v->kind!=SJ_OBJ||m->v->o.n>16)return false;
            for(size_t j=0;j<m->v->o.n;j++){
                const sj_member *item=&m->v->o.m[j];int64_t seq;
                if(!item->kn||item->kn>=sizeof n.read_hub[0].instance||strlen(item->k)!=item->kn||!sj_as_i64(item->v,&seq)||seq<0)return false;
                size_t k=0;
                while(k<n.n_read_hub&&strcmp(n.read_hub[k].instance,item->k))k++;
                if(k>=16)return false;
                if(k==n.n_read_hub)n.n_read_hub++;
                memcpy(n.read_hub[k].instance,item->k,item->kn+1);
                if(seq>n.read_hub[k].seq)n.read_hub[k].seq=seq;
            }
            continue;
        }
        if (!strcmp(m->k, "labels")) {
            if (!patch_labels(&n, m->v, err)) return false;
            continue;
        }
        if (!strncmp(m->k, "maj_", 4) || !strcmp(m->k, "journaux_jours")) {
            if (!patch_maj(&n, m, err)) return false;
            continue;
        }
        if (!strcmp(m->k, "commune") || !strcmp(m->k, "pays")) {
            if (!patch_place(!strcmp(m->k, "commune") ? n.commune : n.pays, m->k, m->v, err)) return false;
            continue;
        }
        if (!strcmp(m->k, "duree_jours")) {
            if (!patch_duree(&n, m->v, err)) return false;
            continue;
        }
        if (!strcmp(m->k, "enregistrements_max_pct")) {
            if (!patch_seuil(&n, m->v, err)) return false;
            continue;
        }
        if (!strcmp(m->k, "enregistrements_choisi_ms")) {
            if (!patch_choisi(&n, m->v, err)) return false;
            continue;
        }
        if (!strcmp(m->k, "enregistrements_plein")) {
            if (!patch_plein(&n, m->v, err)) return false;
            continue;
        }
        if (!strcmp(m->k, "age_max_s")) {
            if (!patch_age_max(&n, m->v, err)) return false;
            continue;
        }
        size_t k = 0;
        while (k < sizeof BOOL_KEYS / sizeof BOOL_KEYS[0] && strcmp(BOOL_KEYS[k].key, m->k) != 0) k++;
        if (k == sizeof BOOL_KEYS / sizeof BOOL_KEYS[0]) {
            ge_ds_cat(err, "réglage inconnu : ");
            ge_ds_catn(err, m->k, m->kn > 64 ? 64 : m->kn);
            return false;
        }
        bool b;
        if (!sj_as_bool(m->v, &b)) {
            st_ds_printf(err, "réglage %s : vrai ou faux attendu", BOOL_KEYS[k].key);
            return false;
        }
        *(bool *)((char *)&n + BOOL_KEYS[k].off) = b;
    }
    *s = n;
    return true;
}

sj *st_vigie_settings_json(const st_vigie_settings *s)
{
    sj *o = sj_obj(), *l = sj_obj();
    bool ok = o && l && sj_set(o, "code", s->code[0] ? sj_str(s->code) : sj_null());
    for (size_t k = 0; ok && k < s->n_labels; k++) ok = sj_set(l, s->labels[k].id, sj_str(s->labels[k].label));
    if (!ok || !sj_set(o, "labels", l)) {
        if (!ok) sj_free(l);
        sj_free(o);
        return nullptr;
    }
    if (!sj_set(o, "commune", sj_str(s->commune)) || !sj_set(o, "pays", sj_str(s->pays)) ||
        !sj_set(o, "duree_jours", sj_u64(keep_days_of(s)))) {
        sj_free(o);
        return nullptr;
    }
    for (size_t k = 0; o && k < sizeof BOOL_KEYS / sizeof BOOL_KEYS[0]; k++)
        if (!sj_set(o, BOOL_KEYS[k].key, sj_bool(*(const bool *)((const char *)s + BOOL_KEYS[k].off)))) {
            sj_free(o);
            return nullptr;
        }
    /* groupe « systeme » : préférences des mises à jour, accord, conservation des journaux */
    char cr[16] = "";
    if (s->maj_creneau >= 0) snprintf(cr, sizeof cr, "%02d:%02d", s->maj_creneau / 60 % 24, s->maj_creneau % 60);
    sj *acc = nullptr;
    if (s->maj_accord_id > 0) {
        char am[16] = "";
        if (s->maj_accord_minute >= 0)
            snprintf(am, sizeof am, "%02d:%02d", s->maj_accord_minute / 60 % 24, s->maj_accord_minute % 60);
        acc = sj_obj();
        if (!acc || !sj_set(acc, "update_id", sj_i64(s->maj_accord_id)) ||
            !sj_set(acc, "version", sj_str(s->maj_accord_version)) ||
            !sj_set(acc, "creneau", s->maj_accord_minute >= 0 ? sj_str(am) : sj_null())) {
            sj_free(acc);
            sj_free(o);
            return nullptr;
        }
    }
    /* sj_set prend la valeur même en cas d'échec : l'accord passe en premier. */
    sj *read_hub=sj_obj();
    for(size_t j=0;j<s->n_read_hub;j++)sj_set(read_hub,s->read_hub[j].instance,sj_i64(s->read_hub[j].seq));
    if (!sj_set(o,"update_check_daily",sj_bool(s->update_check_daily))||!sj_set(o,"hub_read",read_hub)||!sj_set(o, "maj_accord", acc ? acc : sj_null()) ||
        !sj_set(o, "maj_canal", s->maj_canal[0] ? sj_str(s->maj_canal) : sj_null()) ||
        !sj_set(o, "maj_auto", sj_str(s->maj_auto)) ||
        !sj_set(o, "maj_creneau", s->maj_creneau >= 0 ? sj_str(cr) : sj_null()) ||
        !sj_set(o, "journaux_jours", sj_u64(s->journaux_jours)) || !sj_set(o, "age_max_s", sj_u64(s->age_max_s)) ||
        !sj_set(o, "enregistrements_plein", sj_str(st_place_choix_nom(s->enregistrements_plein))) ||
        !sj_set(o, "enregistrements_max_pct", sj_u64(s->enregistrements_max_pct))) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_vigie_settings_export(const st_vigie_settings *s)
{
    sj *o = st_vigie_settings_json(s);
    if (o && !s->enregistrements_plein_choisi) (void)sj_remove(o, "enregistrements_plein");
    if (o && s->enregistrements_max_pct == ST_PLACE_SEUIL_DEFAUT) (void)sj_remove(o, "enregistrements_max_pct");
    return o;
}

/* Clés que la 1.0.0-rc.2 sait lire. Liste figée : pour une seule clé de plus dans vigie.json, cette
 * version refuse le fichier entier et repart des valeurs d'origine. Un réglage ajouté depuis va
 * donc dans vigie-ajouts.json, qu'elle ne lit pas : ne rien ajouter ici. */
static const char *const CLES_RC2[] = {"code",           "labels",        "commune",
                                       "pays",           "duree_jours",   "historiques",
                                       "journal_acces",  "maj_canal",     "maj_auto",
                                       "maj_creneau",    "maj_accord",    "journaux_jours",
                                       "age_max_s",      "recepteurs_experimentaux"};
/* Clés ajoutées depuis la 1.0.0-rc.2. */
static const char *const CLES_AJOUTS[] = {"update_check_daily", "hub_read", "enregistrements_plein", "enregistrements_max_pct",
                                          "enregistrements_choisi_ms"};

static bool cle_dans(const char *const *l, size_t n, const sj_member *m)
{
    for (size_t k = 0; k < n; k++)
        if (strlen(l[k]) == m->kn && !memcmp(l[k], m->k, m->kn)) return true;
    return false;
}
static bool cle_rc2(const sj_member *m) { return cle_dans(CLES_RC2, sizeof CLES_RC2 / sizeof *CLES_RC2, m); }
static bool cle_connue(const sj_member *m)
{
    return cle_rc2(m) || cle_dans(CLES_AJOUTS, sizeof CLES_AJOUTS / sizeof *CLES_AJOUTS, m);
}

/* Ce qu'on a pu tirer d'un fichier de réglages. Partiel ou illisible : il est mis de côté avant d'être
 * remplacé. */
typedef enum { LU_ABSENT, LU_ENTIER, LU_PARTIEL, LU_ILLISIBLE } lecture;
#define REGLAGES_MAX ((size_t)65536)

static void note_debut(ge_ds *notes, const char *nom) { st_ds_printf(notes, "%s%s : ", notes->len ? " ; " : "", nom); }

/* Nom d'une clé inconnue pour le journal : 64 octets au plus, sans couper un caractère, et « ? » pour un
 * caractère de contrôle. */
static void note_cle(ge_ds *notes, const sj_member *m)
{
    size_t n = m->kn;
    if (n > 64)
        for (n = 64; n && ((unsigned char)m->k[n] & 0xC0) == 0x80;) n--;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)m->k[i];
        ge_ds_ch(notes, c < 0x20 || c == 0x7F ? '?' : m->k[i]);
    }
}

/* Applique à `s` chaque réglage compris de `nom`. Une clé inconnue est notée et ajoutée à `inconnues`
 * (facultatif) ; une valeur refusée est notée et le réglage garde la valeur qu'il avait. *hors_rc2
 * (facultatif) : une clé que la 1.0.0-rc.2 refuserait s'y trouve. */
static lecture lire_reglages(int d, const char *nom, st_vigie_settings *s, sj *inconnues, bool *hors_rc2, ge_ds *notes)
{
    size_t n;
    bool absent;
    char *b = read_at(d, nom, REGLAGES_MAX, &n, &absent);
    if (!b) {
        if (absent) return LU_ABSENT;
        note_debut(notes, nom);
        ge_ds_cat(notes, "illisible (lien, trop gros ou droits)");
        return LU_ILLISIBLE;
    }
    sj *v = sj_parse(b, n);
    free(b);
    if (!v || v->kind != SJ_OBJ) {
        note_debut(notes, nom);
        ge_ds_cat(notes, v ? "objet JSON attendu" : "JSON illisible");
        sj_free(v);
        return LU_ILLISIBLE;
    }
    lecture r = LU_ENTIER;
    for (size_t i = 0; i < v->o.n; i++) {
        sj_member *m = &v->o.m[i];
        if (hors_rc2 && !cle_rc2(m)) *hors_rc2 = true;
        if (!cle_connue(m)) {
            note_debut(notes, nom);
            ge_ds_cat(notes, "réglage inconnu « ");
            note_cle(notes, m);
            ge_ds_cat(notes, " », ignoré et gardé dans " ST_VIGIE_AJOUTS);
            if (inconnues && !sj_setn(inconnues, m->k, m->kn, sj_clone(m->v))) r = LU_PARTIEL;
            continue;
        }
        /* Un réglage à la fois, par le même contrôle que l'API. */
        const sj un = {.kind = SJ_OBJ, .o = {.m = m, .n = 1, .cap = 1}};
        ge_ds e = {0};
        if (!st_vigie_settings_patch(s, &un, &e)) {
            note_debut(notes, nom);
            if (e.len) ge_ds_catn(notes, e.s, e.len);
            else st_ds_printf(notes, "réglage %s : valeur refusée", m->k);
            ge_ds_cat(notes, " ; réglage ignoré");
            r = LU_PARTIEL;
        }
        ge_ds_free(&e);
    }
    sj_free(v);
    return r;
}

typedef struct {
    lecture ajouts, principal;
    bool a_ranger; /* vigie.json porte une clé que la 1.0.0-rc.2 refuserait */
} lectures;

/* Les deux fichiers. vigie.json passe en dernier : une version de développement y écrivait aussi les
 * réglages ajoutés, et cette version les en retire toujours ; s'ils y sont, ils sont plus récents. */
static lectures lire_tout(int d, st_vigie_settings *s, sj *inconnues, ge_ds *notes)
{
    lectures l = {0};
    st_vigie_settings_default(s);
    l.ajouts = lire_reglages(d, ST_VIGIE_AJOUTS, s, inconnues, nullptr, notes);
    l.principal = lire_reglages(d, ST_VIGIE_FILE, s, inconnues, &l.a_ranger, notes);
    return l;
}

static lectures charger(const char *dir, st_vigie_settings *s, ge_ds *notes)
{
    lectures l = {0};
    st_vigie_settings_default(s);
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0) return l;
    l = lire_tout(d, s, nullptr, notes);
    close(d);
    return l;
}

bool st_vigie_settings_load(const char *dir, st_vigie_settings *s, ge_ds *err)
{
    return charger(dir, s, err).principal != LU_ILLISIBLE;
}

/* Avant de remplacer un fichier qui n'a pas été compris en entier : il reste sous un autre nom, jamais
 * pris. Un lien physique d'abord, pour que `nom` ne manque à aucun moment ; à défaut un renommage. */
static bool mettre_de_cote(int d, const char *nom, lecture l)
{
    if (l == LU_ABSENT || l == LU_ENTIER) return true;
    char quand[32] = "", autre[128];
    time_t t = time(nullptr);
    struct tm tm;
    if (gmtime_r(&t, &tm)) strftime(quand, sizeof quand, "%Y%m%dT%H%M%SZ", &tm);
    int base = (int)(strlen(nom) - strlen(".json"));
    for (int k = 1; k < 1000; k++) {
        char suite[16] = "";
        if (k > 1) snprintf(suite, sizeof suite, "-%d", k);
        int w = snprintf(autre, sizeof autre, "%.*s-mis-de-cote-%s%s.json", base, nom, quand, suite);
        if (w < 0 || (size_t)w >= sizeof autre) return false;
        struct stat st;
        if (fstatat(d, autre, &st, AT_SYMLINK_NOFOLLOW) == 0) continue;
        if (linkat(d, nom, d, autre, 0) != 0) {
            if (errno == EEXIST) continue;
            if (renameat(d, nom, d, autre) != 0) return false;
        }
        st_log("warn", "station_core", "réglages de la page : %s n'était pas lisible en entier, gardé sous %s", nom, autre);
        return true;
    }
    return false;
}

/* `o` indenté dans `t`. Faux : mémoire épuisée, ou trop long pour être relu. */
static bool texte_reglages(ge_ds *t, const sj *o)
{
    ge_ds_free(t);
    sj_write_pretty(t, o);
    ge_ds_ch(t, '\n');
    return t->s && !t->oom && t->len <= REGLAGES_MAX;
}

static bool ecrire_a_cote(int d, const char *tmp, const ge_ds *t, bool *plein)
{
    (void)unlinkat(d, tmp, 0);
    int fd = openat(d, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    bool ok = fd >= 0 && write_all(fd, t->s, t->len) && fsync(fd) == 0;
    int cause = ok ? 0 : errno;
    if (fd >= 0 && close(fd) != 0 && ok) {
        cause = errno;
        ok = false;
    }
    if (!ok && plein) *plein = cause == ENOSPC || cause == EDQUOT;
    return ok;
}

static bool sauver_reglages(const char *dir, const st_vigie_settings *s, bool *plein)
{
    static const char TA[] = "." ST_VIGIE_AJOUTS ".tmp", TP[] = "." ST_VIGIE_FILE ".tmp";
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0) return false;
    sj *tout = st_vigie_settings_export(s), *principal = sj_obj(), *connus = sj_obj(), *inconnues = sj_obj();
    ge_ds ta = {0}, tp = {0}, notes = {0};
    bool ok = tout && principal && connus && inconnues;
    if (ok && s->enregistrements_choisi_ms) ok = sj_set(tout, "enregistrements_choisi_ms", sj_u64(s->enregistrements_choisi_ms));
    /* Les fichiers en place sont relus : leurs clés inconnues sont reprises, et un fichier qui n'est
     * pas compris en entier est mis de côté. */
    st_vigie_settings ici;
    lectures l = {0};
    if (ok) l = lire_tout(d, &ici, inconnues, &notes);
    for (size_t i = 0; ok && i < tout->o.n; i++) {
        const sj_member *m = &tout->o.m[i];
        ok = sj_setn(cle_rc2(m) ? principal : connus, m->k, m->kn, sj_clone(m->v));
        if (ok && !cle_rc2(m)) ok = sj_setn(inconnues, m->k, m->kn, sj_clone(m->v));
    }
    ok = ok && texte_reglages(&tp, principal);
    if (ok && !texte_reglages(&ta, inconnues)) {
        /* Trop de clés inconnues pour un seul fichier : les fichiers qui les portent restent à côté. */
        if (l.ajouts == LU_ENTIER) l.ajouts = LU_PARTIEL;
        if (l.principal == LU_ENTIER) l.principal = LU_PARTIEL;
        ok = texte_reglages(&ta, connus);
    }
    ok = ok && ecrire_a_cote(d, TA, &ta, plein) && ecrire_a_cote(d, TP, &tp, plein) && mettre_de_cote(d, ST_VIGIE_AJOUTS, l.ajouts) &&
         mettre_de_cote(d, ST_VIGIE_FILE, l.principal);
    /* Les ajouts d'abord : une coupure entre les deux ne perd aucun réglage retiré de vigie.json. */
    ok = ok && renameat(d, TA, d, ST_VIGIE_AJOUTS) == 0 && renameat(d, TP, d, ST_VIGIE_FILE) == 0;
    if (!ok) {
        (void)unlinkat(d, TA, 0);
        (void)unlinkat(d, TP, 0);
    }
    close(d);
    ge_ds_free(&ta);
    ge_ds_free(&tp);
    ge_ds_free(&notes);
    sj_free(tout);
    sj_free(principal);
    sj_free(connus);
    sj_free(inconnues);
    return ok;
}

bool st_vigie_settings_save(const char *dir, const st_vigie_settings *s)
{
    return sauver_reglages(dir, s, nullptr);
}

/* ==== Collecteur =============================================================================== */

/* Écart de position d'une chaîne, dernier état du seau en cours. */
typedef struct {
    char *chain;
    int64_t bucket;
    size_t n;
    sj *last; /* membres de la ligne (sans `t` ni `chain`) */
} ec_acc;

/* Temps de réponse du hub, seau en cours. */
typedef struct {
    int64_t bucket;
    size_t ticks;
    uint64_t sum, n, max, fail;
} hub_acc;

/* Disponibilité d'une chaîne, jour UTC en cours (critère de fluxhist : octets reçus pendant le pas). */
#define DISPO_GAPS 100
#define DISPO_GAP_MS 40000 /* plus de 30 s + un pas sans réception : coupure (fluxhist) */
typedef struct {
    char *chain;
    int64_t day;
    bool has_prev;
    uint64_t prev_bytes;
    int64_t first, last, last_ok;
    size_t ticks, alive;
    size_t cuts; /* nombre total, y compris les coupures dont le détail n'est pas gardé */
    uint64_t prev_sent, observed, received, sent;
    size_t prev_sinks;
    int64_t gf[DISPO_GAPS], gs[DISPO_GAPS]; /* coupures : début (ms), durée (s) */
    size_t ng;
    int64_t down_s;
} dispo_acc;

/* C/N0 moyen par constellation d'une chaîne, seau en cours. */
#define SYS_MAX 8
typedef struct {
    char *chain;
    int64_t bucket;
    size_t ticks;
    char sys[SYS_MAX];
    double sum[SYS_MAX], sats[SYS_MAX];
    size_t n[SYS_MAX];
    size_t nsys;
} cs_acc;

/* Signal par direction d'une chaîne : grille 36 × 9 (10° d'azimut × 10° de hauteur), 24 seaux
 * horaires en mémoire, cumul du jour UTC (écrit à minuit et à l'arrêt). */
#define SKY_AZ 36
#define SKY_EL 9
#define SKY_CELLS (SKY_AZ * SKY_EL)
typedef struct {
    int64_t hour; /* heure depuis 1970 ; INT64_MIN : vide */
    float sum[SKY_CELLS];
    uint32_t n[SKY_CELLS];
} sky_hour;
typedef struct {
    char *chain;
    sky_hour h[24];
    int64_t day;
    double dsum[SKY_CELLS];
    uint32_t dn[SKY_CELLS];
} sky_acc;

/* Identité et compteur du relevé précédent, en mémoire seulement. */
typedef struct {
    char *kind, *label, *name;
    uint64_t bytes_sent;
} j24_output;

/* « Dernières 24 heures » d'une chaîne (accueil de la page), seau de 5 min en cours : relevés,
 * relevés où l'entrée a reçu des octets (critère de la disponibilité), débit envoyé (octets des
 * sorties entre deux relevés), satellites vus et signal moyen (meilleur C/N0 de chaque satellite). */
typedef struct {
    char *chain;
    int64_t bucket;
    size_t ticks, alive, n_rate, n_sky;
    bool has_prev;
    uint64_t prev_in;
    j24_output *prev_outputs;
    size_t prev_n_outputs;
    int64_t prev_t;
    double rate_sum, sats_sum, cn0_sum;
    st_signal_watch signal;
} j24_acc;

struct st_vigie {
    char *dir;
    st_vigie_settings s;
    bool place_temporaire;
    st_place_choix choix_temporaire;
    uint64_t date_temporaire;
    uint32_t place_tour; /* choix « effacer » faits depuis le démarrage (st_place_reglage) */
    int64_t purge_day; /* jour (UTC, depuis 1970) de la dernière purge ; INT64_MIN : jamais */
    ec_acc *ec;
    size_t n_ec;
    hub_acc hub;
    dispo_acc *dp;
    size_t n_dp;
    cs_acc *cs;
    size_t n_cs;
    sky_acc **sk;
    size_t n_sk;
    j24_acc *j24;
    size_t n_j24;
    /* journal des accès à la page (réglage journal_acces, désactivé par défaut) : une entrée par
     * adresse et par heure, écrite quand l'heure est finie */
    struct acc_entry {
        char ip[64];
        int64_t hour, first, last;
        uint64_t n;
        bool session, relayed;
        /* Vigie, pages Diagnostics : connexions ouvertes et mots de passe refusés. */
        uint64_t logins, refused;
    } acc[ST_VIGIE_ACCESS_MEM];
    size_t n_acc;
    uint64_t acc_dropped;
    int64_t acc_purge_day;
    /* Groupe « flux » (pages Flux) : compteurs des dernières 24 heures par chaîne, en mémoire. */
    struct fc_acc *fc;
    size_t n_fc;
};

/* Groupe « flux » : voir le bloc en fin de fichier. */
static void fc_sample(st_vigie *v, int64_t now, const st_pipeline_status *ps, size_t n);
static void fc_clear(st_vigie *v);

#define F_ECART "ecart-position.jsonl"
#define F_HUB "hub.jsonl"
#define F_DISPO "disponibilite.jsonl"
#define F_SYS "signal-constellations.jsonl"
#define F_SKY "ciel.jsonl"
#define F_J24 ST_VIGIE_24H

st_vigie *st_vigie_new(const char *dir)
{
    st_vigie *v = calloc(1, sizeof *v);
    if (!v) return nullptr;
    v->acc_purge_day = INT64_MIN;
    v->dir = st_strdup(dir);
    v->purge_day = INT64_MIN;
    if (!v->dir) {
        free(v);
        return nullptr;
    }
    ge_ds e = {0};
    lectures l = charger(dir, &v->s, &e);
    if (e.len) st_log("warn", "station_core", "réglages de la page : %s", e.s);
    ge_ds_free(&e);
    /* vigie.json d'une version de développement : ses réglages ajoutés passent tout de suite dans leur
     * fichier, sinon un retour à la 1.0.0-rc.2 perdrait tous les réglages de la page. */
    if (l.a_ranger && !st_vigie_settings_save(dir, &v->s))
        st_log("warn", "station_core", "réglages de la page : %s ne peut pas être récrit, la 1.0.0-rc.2 ne le lirait pas",
               ST_VIGIE_FILE);
    return v;
}

static int64_t floor_div(int64_t a, int64_t b) { return a / b - ((a % b) != 0 && ((a < 0) != (b < 0))); }

/* Seaux terminés (bucket ≠ `bucket`) : lignes ajoutées à `d` s'ils sont complets, puis remis à zéro. */
static void ec_close(st_vigie *v, int64_t bucket, ge_ds *d, bool all)
{
    for (size_t k = 0; k < v->n_ec; k++) {
        ec_acc *a = &v->ec[k];
        if (!all && a->bucket == bucket) continue;
        if (a->last && a->n >= ST_VIGIE_MIN_SAMPLES) {
            sj *o = sj_clone(a->last);
            if (o && sj_set(o, "chain", sj_str(a->chain))) line_of(d, (a->bucket + 1) * ST_VIGIE_BUCKET_MS, o);
            sj_free(o);
        }
        sj_free(a->last);
        a->last = nullptr;
        a->n = 0;
        a->bucket = bucket;
    }
}

static void flush(st_vigie *v, ge_ds *d, const char *file)
{
    if (!d->len) return;
    if (!st_histo_append(v->dir, file, d->s, d->len, ST_HISTO_MAX_BYTES))
        st_log("warn", "station_core", "historiques : écriture de %s impossible", file);
    ge_ds_free(d);
}

static void ec_clear(st_vigie *v)
{
    for (size_t k = 0; k < v->n_ec; k++) {
        free(v->ec[k].chain);
        sj_free(v->ec[k].last);
    }
    free(v->ec);
    v->ec = nullptr;
    v->n_ec = 0;
}

/* Seau du hub terminé : une ligne s'il est complet et qu'au moins un échange a eu lieu. */
static void hub_close(st_vigie *v, int64_t bucket, ge_ds *d)
{
    hub_acc *h = &v->hub;
    if (h->bucket == bucket) return;
    if (h->ticks >= ST_VIGIE_MIN_SAMPLES && (h->n || h->fail)) {
        sj *o = sj_obj();
        if (o && sj_set(o, "mean_ms", h->n ? sj_f64(round((double)h->sum / (double)h->n * 10.0) / 10.0) : sj_null()) &&
            sj_set(o, "max_ms", h->n ? sj_u64(h->max) : sj_null()) && sj_set(o, "n", sj_u64(h->n)) &&
            sj_set(o, "fail", sj_u64(h->fail)))
            line_of(d, (h->bucket + 1) * ST_VIGIE_BUCKET_MS, o);
        sj_free(o);
    }
    *h = (hub_acc){.bucket = bucket};
}

static void ymd(int64_t day, char out[11])
{
    /* jours depuis 1970 → date civile (Howard Hinnant, days_from_civil inverse) */
    int64_t z = day + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    snprintf(out, 11, "%04d-%02d-%02d", (int)(y + (m <= 2)), (int)m, (int)d);
}

static void dispo_gap(dispo_acc *a, int64_t from, int64_t to)
{
    int64_t s = (to - from) / 1000;
    a->down_s += s;
    a->cuts++;
    if (a->ng < DISPO_GAPS) {
        a->gf[a->ng] = from;
        a->gs[a->ng] = s;
        a->ng++;
    }
}

/* Ligne du jour de `a` (au moins une heure de relevés), `end` : fin connue (minuit ou dernier relevé). */
static void dispo_line(const dispo_acc *a, int64_t end, ge_ds *d)
{
    if (a->ticks < 360) return;
    int64_t expected = (end - a->first) / ST_VIGIE_STEP_MS + 1;
    if (expected < 1) expected = 1;
    double pct = round((double)a->alive / (double)expected * 10000.0) / 100.0;
    if (pct > 100.0) pct = 100.0;
    char day[11];
    ymd(a->day, day);
    sj *o = sj_obj(), *g = sj_arr();
    bool ok = o && g;
    for (size_t k = 0; ok && k < a->ng; k++) {
        sj *x = sj_obj();
        ok = x && sj_set(x, "from_ms", sj_i64(a->gf[k])) && sj_set(x, "s", sj_i64(a->gs[k])) && sj_push(g, x);
        if (!ok && x) sj_free(x);
    }
    if (ok && sj_set(o, "chain", sj_str(a->chain)) && sj_set(o, "day", sj_str(day)) &&
        sj_set(o, "from_ms", sj_i64(a->first)) && sj_set(o, "to_ms", sj_i64(end)) &&
        sj_set(o, "observed_steps", sj_u64(a->observed)) && sj_set(o, "input_steps", sj_u64(a->received)) &&
        sj_set(o, "sent_steps", sj_u64(a->sent)) &&
        sj_set(o, "expected", sj_i64(expected)) && sj_set(o, "alive", sj_u64(a->alive)) &&
        sj_set(o, "availability_pct", sj_f64(pct)) && sj_set(o, "down_s", sj_i64(a->down_s)) &&
        sj_set(o, "cuts", sj_u64(a->cuts)) && sj_set(o, "gaps", g))
        line_of(d, a->day * 86400000LL, o);
    else if (!ok)
        sj_free(g);
    sj_free(o);
}

/* Seaux terminés du C/N0 par constellation : une ligne par chaîne complète. */
static void cs_close(st_vigie *v, int64_t bucket, ge_ds *d, bool all)
{
    for (size_t k = 0; k < v->n_cs; k++) {
        cs_acc *a = &v->cs[k];
        if (!all && a->bucket == bucket) continue;
        if (a->ticks >= ST_VIGIE_MIN_SAMPLES && a->nsys) {
            sj *o = sj_obj(), *c = sj_obj(), *ns = sj_obj();
            bool ok = o && c && ns;
            for (size_t j = 0; ok && j < a->nsys; j++) {
                char key[2] = {a->sys[j], 0};
                ok = sj_set(c, key, sj_f64(round(a->sum[j] / (double)a->n[j] * 10.0) / 10.0)) &&
                     sj_set(ns, key, sj_f64(round(a->sats[j] / (double)a->n[j] * 10.0) / 10.0));
            }
            if (ok && sj_set(o, "chain", sj_str(a->chain)) && sj_set(o, "cn0", c)) {
                c = nullptr;
                if (sj_set(o, "sats", ns)) line_of(d, (a->bucket + 1) * ST_VIGIE_BUCKET_MS, o);
                ns = nullptr;
            }
            sj_free(c);
            sj_free(ns);
            sj_free(o);
        }
        char *ch = a->chain;
        *a = (cs_acc){.chain = ch, .bucket = bucket};
    }
}

static void cs_clear(st_vigie *v)
{
    for (size_t k = 0; k < v->n_cs; k++) free(v->cs[k].chain);
    free(v->cs);
    v->cs = nullptr;
    v->n_cs = 0;
}

/* Un relevé : par satellite au-dessus de 15° (hauteur inconnue : gardé, comme cn0_by_band), le
 * meilleur signal ; moyenne par constellation sur ce relevé, ajoutée au seau. */
static void cs_sample(st_vigie *v, int64_t bucket, const st_pipeline_status *ps, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        const st_pipeline_status *p = &ps[k];
        if (!p->id || !p->n_sky) continue;
        cs_acc *a = nullptr;
        for (size_t j = 0; j < v->n_cs && !a; j++)
            if (!strcmp(v->cs[j].chain, p->id)) a = &v->cs[j];
        if (!a) {
            if (v->n_cs >= 64) continue;
            cs_acc *nv = realloc(v->cs, (v->n_cs + 1) * sizeof *nv);
            if (!nv) continue;
            v->cs = nv;
            a = &v->cs[v->n_cs];
            *a = (cs_acc){.chain = st_strdup(p->id), .bucket = bucket};
            if (!a->chain) continue;
            v->n_cs++;
        }
        char sys[SYS_MAX];
        double sum[SYS_MAX] = {0};
        size_t cnt[SYS_MAX] = {0}, ns = 0;
        for (size_t i = 0; i < p->n_sky; i++) {
            const st_sat_view *s = &p->sky[i];
            if ((s->has_el && s->el < 15.0) || !s->sys || !s->sys[0] || !s->n_cnr) continue;
            double best = s->cnr[0].cnr;
            for (size_t q = 1; q < s->n_cnr; q++)
                if (s->cnr[q].cnr > best) best = s->cnr[q].cnr;
            if (!isfinite(best)) continue;
            size_t j = 0;
            while (j < ns && sys[j] != s->sys[0]) j++;
            if (j == ns) {
                if (ns == SYS_MAX) continue;
                sys[ns++] = s->sys[0];
            }
            sum[j] += best;
            cnt[j]++;
        }
        a->ticks++;
        for (size_t j = 0; j < ns; j++) {
            size_t q = 0;
            while (q < a->nsys && a->sys[q] != sys[j]) q++;
            if (q == a->nsys) {
                if (a->nsys == SYS_MAX) continue;
                a->sys[a->nsys++] = sys[j];
            }
            a->sum[q] += sum[j] / (double)cnt[j];
            a->sats[q] += (double)cnt[j];
            a->n[q]++;
        }
    }
}

/* Ligne du jour : cases non vides [azimut, hauteur, moyenne, nombre]. */
static void sky_line(const sky_acc *a, ge_ds *d)
{
    sj *cells = sj_arr();
    bool ok = cells != nullptr, any = false;
    for (size_t c = 0; ok && c < SKY_CELLS; c++) {
        if (!a->dn[c]) continue;
        any = true;
        sj *x = sj_arr();
        ok = x && sj_push(x, sj_u64((c % SKY_AZ) * 10)) && sj_push(x, sj_u64((c / SKY_AZ) * 10)) &&
             sj_push(x, sj_f64(round(a->dsum[c] / a->dn[c] * 10.0) / 10.0)) && sj_push(x, sj_u64(a->dn[c])) &&
             sj_push(cells, x);
    }
    if (!ok || !any) {
        sj_free(cells);
        return;
    }
    char day[11];
    ymd(a->day, day);
    sj *o = sj_obj();
    if (o && sj_set(o, "chain", sj_str(a->chain)) && sj_set(o, "day", sj_str(day)) && sj_set(o, "cells", cells))
        line_of(d, a->day * 86400000LL, o);
    else if (o && !sj_get(o, "cells"))
        sj_free(cells);
    sj_free(o);
}

static void sky_clear(st_vigie *v)
{
    for (size_t k = 0; k < v->n_sk; k++) {
        free(v->sk[k]->chain);
        free(v->sk[k]);
    }
    free(v->sk);
    v->sk = nullptr;
    v->n_sk = 0;
}

static void sky_sample(st_vigie *v, int64_t now, const st_pipeline_status *ps, size_t n, ge_ds *d)
{
    int64_t hour = floor_div(now, 3600000), day = floor_div(now, 86400000);
    for (size_t k = 0; k < n; k++) {
        const st_pipeline_status *p = &ps[k];
        if (!p->id || !p->n_sky) continue;
        sky_acc *a = nullptr;
        for (size_t j = 0; j < v->n_sk && !a; j++)
            if (!strcmp(v->sk[j]->chain, p->id)) a = v->sk[j];
        if (!a) {
            if (v->n_sk >= 16) continue;
            sky_acc **nv = realloc(v->sk, (v->n_sk + 1) * sizeof *nv);
            if (!nv) continue;
            v->sk = nv;
            a = calloc(1, sizeof *a);
            if (!a) continue;
            a->chain = st_strdup(p->id);
            if (!a->chain) {
                free(a);
                continue;
            }
            for (int q = 0; q < 24; q++) a->h[q].hour = INT64_MIN;
            a->day = day;
            v->sk[v->n_sk++] = a;
        }
        if (a->day != day) {
            sky_line(a, d);
            memset(a->dsum, 0, sizeof a->dsum);
            memset(a->dn, 0, sizeof a->dn);
            a->day = day;
        }
        sky_hour *hh = &a->h[((hour % 24) + 24) % 24];
        if (hh->hour != hour) {
            memset(hh, 0, sizeof *hh);
            hh->hour = hour;
        }
        for (size_t i = 0; i < p->n_sky; i++) {
            const st_sat_view *s = &p->sky[i];
            if (!s->has_az || !s->has_el || !s->n_cnr || !isfinite(s->az) || !isfinite(s->el) || s->el < 0 ||
                s->el > 90)
                continue;
            double best = s->cnr[0].cnr;
            for (size_t q = 1; q < s->n_cnr; q++)
                if (s->cnr[q].cnr > best) best = s->cnr[q].cnr;
            if (!isfinite(best)) continue;
            double az = fmod(s->az, 360.0);
            if (az < 0) az += 360.0;
            int ai = (int)(az / 10.0), ei = (int)(s->el / 10.0);
            if (ai >= SKY_AZ) ai = SKY_AZ - 1;
            if (ei >= SKY_EL) ei = SKY_EL - 1;
            size_t c = (size_t)ei * SKY_AZ + (size_t)ai;
            hh->sum[c] += (float)best;
            hh->n[c]++;
            a->dsum[c] += best;
            a->dn[c]++;
        }
    }
}

/* Seaux terminés des dernières 24 heures : une ligne par chaîne complète. */
static void j24_close(st_vigie *v, int64_t bucket, ge_ds *d, bool all)
{
    for (size_t k = 0; k < v->n_j24; k++) {
        j24_acc *a = &v->j24[k];
        if (!all && a->bucket == bucket) continue;
        if (a->ticks >= ST_VIGIE_MIN_SAMPLES) {
            sj *o = sj_obj();
            if (o && sj_set(o, "chain", sj_str(a->chain)) &&
                sj_set(o, "up_pct", sj_f64(round((double)a->alive * 1000.0 / (double)a->ticks) / 10.0)) &&
                sj_set(o, "out_bps", a->n_rate ? sj_f64(round(a->rate_sum / (double)a->n_rate)) : sj_null()) &&
                sj_set(o, "sats", a->n_sky ? sj_f64(round(a->sats_sum / (double)a->n_sky * 10.0) / 10.0) : sj_null()) &&
                sj_set(o, "cn0", a->n_sky ? sj_f64(round(a->cn0_sum / (double)a->n_sky * 10.0) / 10.0) : sj_null()))
                line_of(d, (a->bucket + 1) * ST_VIGIE_BUCKET_MS, o);
            sj_free(o);
        }
        a->bucket = bucket;
        a->ticks = a->alive = a->n_rate = a->n_sky = 0;
        a->rate_sum = a->sats_sum = a->cn0_sum = 0.0;
    }
}

static void j24_outputs_clear(j24_acc *a)
{
    for (size_t i = 0; i < a->prev_n_outputs; i++) {
        free(a->prev_outputs[i].kind);
        free(a->prev_outputs[i].label);
        free(a->prev_outputs[i].name);
    }
    free(a->prev_outputs);
    a->prev_outputs = nullptr;
    a->prev_n_outputs = 0;
}

static void j24_clear(st_vigie *v)
{
    for (size_t k = 0; k < v->n_j24; k++) {
        j24_outputs_clear(&v->j24[k]);
        free(v->j24[k].chain);
    }
    free(v->j24);
    v->j24 = nullptr;
    v->n_j24 = 0;
}

static bool j24_same_text(const char *a, const char *b) { return a && b ? !strcmp(a, b) : a == b; }

/* Le libellé décrit la destination. Le nom distingue les sorties NTRIP. Une reconnexion
 * seule ne change pas l'identité. Le recul d'un compteur peut être caché par le total. */
static bool j24_delta(j24_acc *a, const st_pipeline_status *p, uint64_t *delta)
{
    bool same = p->n_outputs == a->prev_n_outputs;
    bool ok = p->n_outputs != 0;
    *delta = 0;
    for (size_t i = 0; same && i < p->n_outputs; i++) {
        const st_output_status *o = &p->outputs[i];
        j24_output *prev = &a->prev_outputs[i];
        same = j24_same_text(prev->kind, o->kind) && j24_same_text(prev->label, o->label) &&
               j24_same_text(prev->name, o->name);
        if (!same) break;
        if (o->bytes_sent < prev->bytes_sent || ckd_add(delta, *delta, o->bytes_sent - prev->bytes_sent)) ok = false;
        prev->bytes_sent = o->bytes_sent;
    }
    if (same) return ok;

    /* Sorties ajoutées, retirées, remplacées ou réordonnées : nouveau point de départ.
     * Copier les textes empruntés uniquement lors de ces changements. */
    j24_outputs_clear(a);
    if (!p->n_outputs) return false;
    a->prev_outputs = calloc(p->n_outputs, sizeof *a->prev_outputs);
    if (!a->prev_outputs) return false;
    a->prev_n_outputs = p->n_outputs;
    for (size_t i = 0; i < p->n_outputs; i++) {
        const st_output_status *o = &p->outputs[i];
        j24_output *prev = &a->prev_outputs[i];
        if (o->kind) prev->kind = st_strdup(o->kind);
        if (o->label) prev->label = st_strdup(o->label);
        if (o->name) prev->name = st_strdup(o->name);
        if ((o->kind && !prev->kind) || (o->label && !prev->label) || (o->name && !prev->name)) {
            j24_outputs_clear(a);
            return false;
        }
        prev->bytes_sent = o->bytes_sent;
    }
    return false;
}

/* Un relevé de chaque chaîne active (chaîne éteinte : rien, comme la disponibilité). */
static bool chain_disabled(const st_pipeline_status *p);
static void j24_sample(st_vigie *v, int64_t now, int64_t bucket, const st_pipeline_status *ps, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        const st_pipeline_status *p = &ps[k];
        if (!p->id || chain_disabled(p)) continue;
        j24_acc *a = nullptr;
        for (size_t j = 0; j < v->n_j24 && !a; j++)
            if (!strcmp(v->j24[j].chain, p->id)) a = &v->j24[j];
        if (!a) {
            if (v->n_j24 >= 64) continue;
            j24_acc *nv = realloc(v->j24, (v->n_j24 + 1) * sizeof *nv);
            if (!nv) continue;
            v->j24 = nv;
            a = &v->j24[v->n_j24];
            *a = (j24_acc){.chain = st_strdup(p->id), .bucket = bucket};
            if (!a->chain) continue;
            v->n_j24++;
        }
        st_signal_tick(&a->signal, p, now);
        uint64_t in = 0, delta = 0;
        for (size_t i = 0; i < p->n_inputs; i++) in += p->inputs[i].bytes;
        a->ticks++;
        if (a->has_prev && in > a->prev_in) a->alive++;
        /* Mémoriser chaque relevé, même après une interruption. Un compteur stable vaut zéro. */
        if (j24_delta(a, p, &delta) && a->has_prev && now > a->prev_t && now - a->prev_t <= 3 * ST_VIGIE_STEP_MS) {
            a->rate_sum += (double)delta * 1000.0 / (double)(now - a->prev_t);
            a->n_rate++;
        }
        a->has_prev = true;
        a->prev_in = in;
        a->prev_t = now;
        size_t ns = 0;
        double sum = 0.0;
        for (size_t i = 0; i < p->n_sky; i++) {
            const st_sat_view *s = &p->sky[i];
            if (!s->n_cnr) continue;
            double best = s->cnr[0].cnr;
            for (size_t q = 1; q < s->n_cnr; q++)
                if (s->cnr[q].cnr > best) best = s->cnr[q].cnr;
            if (!isfinite(best)) continue;
            sum += best;
            ns++;
        }
        if (ns) {
            a->sats_sum += (double)ns;
            a->cn0_sum += sum / (double)ns;
            a->n_sky++;
        }
    }
}

static void dispo_clear(st_vigie *v)
{
    for (size_t k = 0; k < v->n_dp; k++) free(v->dp[k].chain);
    free(v->dp);
    v->dp = nullptr;
    v->n_dp = 0;
}

/* ---- Journal des accès à la page (donnée personnelle : adresse IP) ------------------------------ */
void st_vigie_access_note(st_vigie *v, const char *ip, bool session, bool relayed, int64_t now_ms)
{
    if (!v || !v->s.journal_acces || !ip) return;
    int64_t hour = floor_div(now_ms, 3600000) * 3600000;
    size_t n = strnlen(ip, sizeof v->acc[0].ip);
    if (n >= sizeof v->acc[0].ip) return;
    for (size_t k = 0; k < v->n_acc; k++) {
        struct acc_entry *e = &v->acc[k];
        if (e->hour == hour && !strcmp(e->ip, ip)) {
            e->last = now_ms;
            e->n++;
            e->session |= session;
            e->relayed |= relayed;
            return;
        }
    }
    if (v->n_acc == ST_VIGIE_ACCESS_MEM) {
        v->acc_dropped++;
        return;
    }
    struct acc_entry *e = &v->acc[v->n_acc++];
    *e = (struct acc_entry){.hour = hour, .first = now_ms, .last = now_ms, .n = 1, .session = session, .relayed = relayed};
    memcpy(e->ip, ip, n + 1);
}

/* ---- Vigie, pages Diagnostics : journal des accès, connexions et refus --------------------- */
/* Entrée de l'heure en cours pour `ip` (créée, sans requête comptée), ou nul (réglage coupé, adresse
 * trop longue, mémoire pleine). */
static struct acc_entry *acc_hour(st_vigie *v, const char *ip, int64_t now_ms)
{
    if (!v || !v->s.journal_acces || !ip) return nullptr;
    int64_t hour = floor_div(now_ms, 3600000) * 3600000;
    size_t n = strnlen(ip, sizeof v->acc[0].ip);
    if (n >= sizeof v->acc[0].ip) return nullptr;
    for (size_t k = 0; k < v->n_acc; k++)
        if (v->acc[k].hour == hour && !strcmp(v->acc[k].ip, ip)) return &v->acc[k];
    if (v->n_acc == ST_VIGIE_ACCESS_MEM) {
        v->acc_dropped++;
        return nullptr;
    }
    struct acc_entry *e = &v->acc[v->n_acc++];
    *e = (struct acc_entry){.hour = hour, .first = now_ms, .last = now_ms};
    memcpy(e->ip, ip, n + 1);
    return e;
}

void st_vigie_access_login(st_vigie *v, const char *ip, bool accepted, int64_t now_ms)
{
    struct acc_entry *e = acc_hour(v, ip, now_ms);
    if (!e) return;
    e->last = now_ms;
    if (accepted)
        e->logins++;
    else
        e->refused++;
}

static sj *acc_obj(const struct acc_entry *e)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "ip", sj_str(e->ip)) && sj_set(o, "first_ms", sj_i64(e->first)) && sj_set(o, "last_ms", sj_i64(e->last)) &&
        sj_set(o, "requests", sj_u64(e->n)) && sj_set(o, "session", sj_bool(e->session)) &&
        sj_set(o, "relayed", sj_bool(e->relayed)) && sj_set(o, "logins", sj_u64(e->logins)) &&
        sj_set(o, "refused", sj_u64(e->refused)))
        return o;
    sj_free(o);
    return nullptr;
}

/* Entrées des heures finies (toutes si `all`) écrites dans acces.jsonl, puis ôtées. */
static void access_flush(st_vigie *v, int64_t now_ms, bool all)
{
    int64_t hour = floor_div(now_ms, 3600000) * 3600000;
    ge_ds d = {0};
    size_t w = 0;
    for (size_t k = 0; k < v->n_acc; k++) {
        if (all || v->acc[k].hour < hour) {
            sj *o = acc_obj(&v->acc[k]);
            if (o) line_of(&d, v->acc[k].hour, o);
            sj_free(o);
        } else {
            v->acc[w++] = v->acc[k];
        }
    }
    v->n_acc = w;
    flush(v, &d, ST_VIGIE_ACCESS_FILE);
}

static void access_erase(st_vigie *v)
{
    v->n_acc = 0;
    v->acc_dropped = 0;
    int h = open(v->dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (h < 0) return;
    int hd = openat(h, ST_HISTO_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(h);
    if (hd < 0) return;
    if (unlinkat(hd, ST_VIGIE_ACCESS_FILE, 0) != 0 && errno != ENOENT)
        st_log("warn", "station_core", "journal des accès : effacement impossible");
    close(hd);
}

static void access_tick(st_vigie *v, int64_t now_ms)
{
    if (!v->s.journal_acces) return;
    access_flush(v, now_ms, false);
    int64_t day = floor_div(now_ms, 86400000);
    if (day != v->acc_purge_day) {
        v->acc_purge_day = day;
        size_t rm = 0;
        if (!st_histo_purge(v->dir, ST_VIGIE_ACCESS_FILE, now_ms, (int64_t)access_days_of(&v->s) * 86400000LL,
                            ST_HISTO_MAX_BYTES, &rm))
            st_log("warn", "station_core", "journal des accès : purge impossible");
    }
}

/* Garder une ligne du fichier : objet avec `t` dans la fenêtre. */
static bool keep_any(const sj *o, void *arg)
{
    (void)o;
    (void)arg;
    return true;
}

sj *st_vigie_access(const st_vigie *v, uint64_t days, int64_t now_ms)
{
    if (days < 1) days = 1;
    if (days > access_days_of(&v->s)) days = access_days_of(&v->s);
    int64_t since = now_ms - (int64_t)days * 86400000LL;
    sj *lines = v->s.journal_acces ? st_histo_read(v->dir, ST_VIGIE_ACCESS_FILE, since, keep_any, nullptr) : sj_arr();
    bool ok = lines != nullptr;
    for (size_t k = 0; ok && v->s.journal_acces && k < v->n_acc; k++) {
        if (v->acc[k].hour < since - 3600000) continue;
        sj *o = acc_obj(&v->acc[k]);
        ok = o && sj_set(o, "t", sj_i64(v->acc[k].hour));
        if (ok)
            ok = sj_push(lines, o);
        else
            sj_free(o);
    }
    sj *out = ok ? sj_obj() : nullptr;
    if (out && sj_set(out, "enabled", sj_bool(v->s.journal_acces)) && sj_set(out, "days", sj_u64(days)) &&
        sj_set(out, "keep_days", sj_u64(access_days_of(&v->s))) && sj_set(out, "dropped", sj_u64(v->acc_dropped)) &&
        sj_set(out, "entries", lines))
        return out;
    if (!out) sj_free(lines);
    sj_free(out);
    return nullptr;
}

void st_vigie_free(st_vigie *v)
{
    if (!v) return;
    if (v->s.journal_acces) access_flush(v, 0, true);
    if (v->s.historiques) {
        ge_ds d = {0};
        ec_close(v, INT64_MIN, &d, true);
        flush(v, &d, F_ECART);
        hub_close(v, INT64_MIN, &d);
        flush(v, &d, F_HUB);
        /* À l'arrêt : le jour en cours jusqu'au dernier relevé (repris au redémarrage, même jour). */
        for (size_t k = 0; k < v->n_dp; k++) dispo_line(&v->dp[k], v->dp[k].last, &d);
        flush(v, &d, F_DISPO);
        cs_close(v, INT64_MIN, &d, true);
        flush(v, &d, F_SYS);
        j24_close(v, INT64_MIN, &d, true);
        flush(v, &d, F_J24);
        for (size_t k = 0; k < v->n_sk; k++) sky_line(v->sk[k], &d);
        flush(v, &d, F_SKY);
    }
    sky_clear(v);
    dispo_clear(v);
    cs_clear(v);
    j24_clear(v);
    ec_clear(v);
    fc_clear(v); /* groupe « flux » */
    free(v->dir);
    free(v);
}

const st_vigie_settings *st_vigie_get_settings(const st_vigie *v) { return &v->s; }

st_place_reglage st_vigie_place(const st_vigie *v)
{
    return (st_place_reglage){.choix = v->place_temporaire ? v->choix_temporaire : v->s.enregistrements_plein,
                              .seuil = v->s.enregistrements_max_pct, .tour = v->place_tour,
                              .choisi = v->place_temporaire ? v->date_temporaire : v->s.enregistrements_choisi_ms};
}

bool st_vigie_place_temporaire(const st_vigie *v) { return v->place_temporaire; }

bool st_vigie_apply(st_vigie *v, const sj *patch, int64_t now_ms, ge_ds *err)
{
    st_vigie_settings n = v->s;
    if (!st_vigie_settings_patch(&n, patch, err)) return false;
    n.enregistrements_choisi_ms = v->s.enregistrements_choisi_ms;
    if (n.enregistrements_plein != v->s.enregistrements_plein || n.enregistrements_max_pct != v->s.enregistrements_max_pct)
        st_vigie_place_dater(&n, now_ms);
    const st_place_choix avant = st_vigie_place(v).choix;
    bool choix = sj_get(patch, "enregistrements_plein") != nullptr;
    bool bascule = choix && n.enregistrements_plein == ST_PLACE_EFFACER && avant != ST_PLACE_EFFACER;
    bool plein = false;
    if (!sauver_reglages(v->dir, &n, &plein)) {
        /* Seulement la demande isolée et validée. Aucun autre réglage ne
         * doit pouvoir enregistrer ce choix sans nouvelle confirmation. */
        if (plein && choix && patch->kind == SJ_OBJ && patch->o.n == 1) {
            v->place_temporaire = true;
            v->choix_temporaire = n.enregistrements_plein;
            v->date_temporaire = n.enregistrements_choisi_ms;
            v->place_tour += bascule;
            st_log("warn", "station_core", "disque plein, choix des enregistrements valable jusqu'au redémarrage");
            return true;
        }
        ge_ds_cat(err, "écriture de " ST_VIGIE_FILE " impossible");
        return false;
    }
    bool was = v->s.historiques, acc_was = v->s.journal_acces;
    if (choix) v->place_temporaire = false;
    v->place_tour += bascule;
    v->s = n;
    ge_ds why = {0};
    if (sj_count_key(patch, "code")) st_ds_printf(&why, "%scode = %s", why.len ? ", " : "", n.code[0] ? n.code : "(aucun)");
    if (sj_get(patch, "labels")) st_ds_printf(&why, "%slibellés (%zu)", why.len ? ", " : "", n.n_labels);
    if (sj_get(patch, "commune")) st_ds_printf(&why, "%scommune = %s", why.len ? ", " : "", n.commune[0] ? n.commune : "(aucune)");
    if (sj_get(patch, "pays")) st_ds_printf(&why, "%spays = %s", why.len ? ", " : "", n.pays[0] ? n.pays : "(aucun)");
    if (sj_get(patch, "duree_jours")) {
        st_ds_printf(&why, "%sconservation = %u jours", why.len ? ", " : "", (unsigned)keep_days_of(&n));
        st_histo_purge_all_keep(v->dir, now_ms, (int64_t)keep_days_of(&n) * 86400000LL,
                                (int64_t)access_days_of(&n) * 86400000LL);
    }
    if (sj_get(patch, "age_max_s"))
        st_ds_printf(&why, "%sâge maximal des données = %u s", why.len ? ", " : "", (unsigned)n.age_max_s);
    if (sj_get(patch, "enregistrements_plein"))
        st_ds_printf(&why, "%sdisque presque plein : %s", why.len ? ", " : "",
                     n.enregistrements_plein == ST_PLACE_EFFACER ? "jours les plus anciens effacés" : "enregistrements en pause, rien d'effacé");
    if (sj_get(patch, "enregistrements_max_pct"))
        st_ds_printf(&why, "%sseuil d'effacement des enregistrements = %u %%", why.len ? ", " : "",
                     (unsigned)n.enregistrements_max_pct);
    for (size_t k = 0; k < sizeof BOOL_KEYS / sizeof BOOL_KEYS[0]; k++) {
        if (!sj_get(patch, BOOL_KEYS[k].key)) continue;
        st_ds_printf(&why, "%s%s = %s", why.len ? ", " : "", BOOL_KEYS[k].key,
                     *(const bool *)((const char *)&n + BOOL_KEYS[k].off) ? "oui" : "non");
    }
    if (was && !n.historiques) {
        ec_clear(v);
        dispo_clear(v);
        cs_clear(v);
        sky_clear(v);
        j24_clear(v);
        v->hub = (hub_acc){0};
        /* Chaque réglage n'efface que ses données : le journal des accès a son propre réglage. */
        if (!st_histo_erase_except(v->dir, ST_VIGIE_ACCESS_FILE))
            st_log("warn", "station_core", "historiques : effacement incomplet");
        ge_ds_cat(&why, " ; historiques effacés");
    }
    if (acc_was && !n.journal_acces) {
        access_erase(v);
        ge_ds_cat(&why, " ; journal des accès effacé");
    }
    /* groupe « systeme » (suites) : préférences des mises à jour, accord, journaux ; notés aussi au
     * journal des réglages, et la purge des journaux faite tout de suite. */
    ge_ds sys = {0};
    sys_why(&sys, patch, &n);
    if (sys.len) {
        st_ds_printf(&why, "%s%s", why.len ? ", " : "", sys.s);
        st_settings_journal_at(v->dir, sys.s, "", floor_div(now_ms, 1000));
        if (sj_get(patch, "journaux_jours") && n.journaux_jours) {
            size_t rm = 0;
            if (!st_vigie_journaux_purge(v->dir, n.journaux_jours, now_ms, &rm))
                st_log("warn", "station_core", "journaux : purge incomplète");
            if (rm) st_ds_printf(&why, " ; %zu ligne(s) de journal plus vieilles ôtées", rm);
        }
    }
    ge_ds_free(&sys);
    ge_ds at = {0};
    st_rfc3339(&at, floor_div(now_ms, 1000), (uint32_t)((now_ms % 1000 + 1000) % 1000) * 1000000u);
    st_etats_record_event_at(v->dir, "Station", "good", "Réglages propres à la Station C changés", why.s ? why.s : "",
                             "changement fait depuis la page", "", now_ms, at.s ? at.s : "");
    ge_ds_free(&at);
    ge_ds_free(&why);
    return true;
}

static ec_acc *ec_get(st_vigie *v, const char *chain, int64_t bucket)
{
    for (size_t k = 0; k < v->n_ec; k++)
        if (!strcmp(v->ec[k].chain, chain)) return &v->ec[k];
    if (v->n_ec >= 64) return nullptr; /* borne : chaînes suivies */
    ec_acc *n = realloc(v->ec, (v->n_ec + 1) * sizeof *n);
    if (!n) return nullptr;
    v->ec = n;
    ec_acc *a = &v->ec[v->n_ec];
    *a = (ec_acc){.chain = st_strdup(chain), .bucket = bucket};
    if (!a->chain) return nullptr;
    v->n_ec++;
    return a;
}

/* Arrondi au dixième de millimètre (valeurs en m). */
static sj *v3_round(const double *x)
{
    sj *a = sj_arr();
    for (int i = 0; a && i < 3; i++) {
        double r = isfinite(x[i]) ? round(x[i] * 10000.0) / 10000.0 : 0.0;
        if (!sj_push(a, sj_f64(r == 0.0 ? 0.0 : r))) {
            sj_free(a);
            return nullptr;
        }
    }
    return a;
}

static bool as_v3(const sj *a, double out[3])
{
    if (!a || a->kind != SJ_ARR || a->a.n != 3) return false;
    for (int i = 0; i < 3; i++)
        if (!sj_as_f64(a->a.v[i], &out[i])) return false;
    return true;
}

static void ec_note(st_vigie *v, int64_t bucket, const char *chain, sj *line)
{
    ec_acc *a = ec_get(v, chain, bucket);
    if (!a) {
        sj_free(line);
        return;
    }
    if (a->bucket != bucket) { /* chaîne apparue dans ce seau */
        sj_free(a->last);
        a->last = nullptr;
        a->n = 0;
        a->bucket = bucket;
    }
    sj_free(a->last);
    a->last = line;
    a->n++;
}

static bool chain_disabled(const st_pipeline_status *p)
{
    if (!p->n_inputs) return false;
    for (size_t i = 0; i < p->n_inputs; i++)
        if (!p->inputs[i].state || strcmp(p->inputs[i].state, "disabled") != 0) return false;
    return true;
}

static void dispo_sample(st_vigie *v, int64_t now, const st_pipeline_status *ps, size_t n)
{
    int64_t day = floor_div(now, 86400000);
    ge_ds d = {0};
    for (size_t k = 0; k < n; k++) {
        const st_pipeline_status *p = &ps[k];
        if (!p->id || chain_disabled(p)) continue;
        dispo_acc *a = nullptr;
        for (size_t j = 0; j < v->n_dp && !a; j++)
            if (!strcmp(v->dp[j].chain, p->id)) a = &v->dp[j];
        if (!a) {
            if (v->n_dp >= 64) continue;
            dispo_acc *nv = realloc(v->dp, (v->n_dp + 1) * sizeof *nv);
            if (!nv) continue;
            v->dp = nv;
            a = &v->dp[v->n_dp];
            *a = (dispo_acc){.chain = st_strdup(p->id), .day = day, .first = now, .last = now, .last_ok = now};
            if (!a->chain) continue;
            v->n_dp++;
        }
        int64_t previous = a->last;
        if (a->day != day) { /* minuit passé : le jour fermé est écrit, coupure en cours coupée à minuit */
            int64_t mid = day * 86400000LL;
            if (a->day < day && mid - a->last_ok > DISPO_GAP_MS) dispo_gap(a, a->last_ok, mid);
            dispo_line(a, mid - ST_VIGIE_STEP_MS, &d);
            int64_t lok = a->last_ok > mid ? a->last_ok : mid;
            *a = (dispo_acc){.chain = a->chain, .day = day, .has_prev = a->has_prev, .prev_bytes = a->prev_bytes,
                             .prev_sinks = a->prev_sinks, .prev_sent = a->prev_sent,
                             .first = mid, .last = now, .last_ok = lok};
        }
        uint64_t bytes = 0;
        for (size_t i = 0; i < p->n_inputs; i++) bytes += p->inputs[i].bytes;
        /* Paire de relevés successifs, aucune extrapolation en cas de trou.
         * Les fichiers, sorties série et clients locaux ne valident jamais un envoi NTRIP. */
        size_t sinks = 0;
        uint64_t sent = 0;
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_output_status *o = &p->outputs[j];
            if (!o->kind || strcmp(o->kind, "ntrip")) continue;
            sinks++;
            sent += o->bytes_sent;
        }
        int64_t elapsed;
        if (sinks && sinks == a->prev_sinks && a->has_prev && bytes >= a->prev_bytes &&
            sent >= a->prev_sent && !ckd_sub(&elapsed, now, previous) &&
            elapsed >= ST_VIGIE_STEP_MS / 2 && elapsed < 3 * ST_VIGIE_STEP_MS / 2) {
            a->observed++;
            a->received += bytes > a->prev_bytes;
            a->sent += sent > a->prev_sent;
        }
        a->prev_sinks = sinks;
        a->prev_sent = sent;
        bool alive = a->has_prev && bytes > a->prev_bytes;
        a->has_prev = true;
        a->prev_bytes = bytes;
        a->ticks++;
        a->last = now;
        if (alive) {
            if (now - a->last_ok > DISPO_GAP_MS) dispo_gap(a, a->last_ok, now);
            a->last_ok = now;
            a->alive++;
        }
    }
    flush(v, &d, F_DISPO);
}

static int64_t decale(int64_t t, int64_t saut) { return (int64_t)((uint64_t)t + (uint64_t)saut); }

void st_vigie_clock_step(st_vigie *v, int64_t saut_ms)
{
    if (!v) return;
    for (size_t j = 0; j < v->n_j24; ++j) v->j24[j].signal = (st_signal_watch){0};
    for (size_t j = 0; j < v->n_dp; j++) {
        /* Les instants relevés avant le saut étaient à l'heure fausse : ramenés à l'heure corrigée,
         * dans le jour en cours (la disponibilité se compte sur la durée vraie des relevés). */
        dispo_acc *a = &v->dp[j];
        int64_t d0 = a->day * 86400000LL, d1 = d0 + 86400000LL - 1;
        a->last_ok = decale(a->last_ok, saut_ms);
        a->last = decale(a->last, saut_ms);
        int64_t f = decale(a->first, saut_ms);
        a->first = f < d0 ? d0 : f > d1 ? d1 : f;
        for (size_t k = 0; k < a->ng; k++) a->gf[k] = decale(a->gf[k], saut_ms);
    }
}

void st_vigie_sample(st_vigie *v, int64_t now_ms, const sj *pilier, const st_pipeline_status *ps, size_t n,
                     const st_hub_rtt *hub)
{
    access_tick(v, now_ms);
    fc_sample(v, now_ms, ps, n); /* groupe « flux » : compteurs en mémoire, indépendants des historiques */
    if (!v->s.historiques) return;
    int64_t day = floor_div(now_ms, 86400000);
    if (day != v->purge_day) {
        v->purge_day = day;
        st_histo_purge_all_keep(v->dir, now_ms, (int64_t)keep_days_of(&v->s) * 86400000LL,
                                (int64_t)access_days_of(&v->s) * 86400000LL);
        if (v->s.journaux_jours && !st_vigie_journaux_purge(v->dir, v->s.journaux_jours, now_ms, nullptr))
            st_log("warn", "station_core", "journaux : purge incomplète");
    }
    int64_t bucket = floor_div(now_ms, ST_VIGIE_BUCKET_MS);
    ge_ds d = {0};
    ec_close(v, bucket, &d, false);
    flush(v, &d, F_ECART);
    hub_close(v, bucket, &d);
    flush(v, &d, F_HUB);
    dispo_sample(v, now_ms, ps, n);
    cs_close(v, bucket, &d, false);
    flush(v, &d, F_SYS);
    cs_sample(v, bucket, ps, n);
    j24_close(v, bucket, &d, false);
    flush(v, &d, F_J24);
    j24_sample(v, now_ms, bucket, ps, n);
    sky_sample(v, now_ms, ps, n, &d);
    flush(v, &d, F_SKY);
    if (hub) {
        v->hub.ticks++;
        v->hub.sum += hub->sum_ms;
        v->hub.n += hub->n;
        v->hub.fail += hub->fail;
        if (hub->max_ms > v->hub.max) v->hub.max = hub->max_ms;
    }
    /* Écart mesuré par le contrôle de position (pilier : ligne de base RTK, mm). */
    const sj *chains = pilier ? sj_get(pilier, "chains") : nullptr;
    size_t nc = chains && chains->kind == SJ_ARR ? chains->a.n : 0;
    for (size_t k = 0; k < nc; k++) {
        const sj *c = chains->a.v[k];
        const char *id;
        size_t idn;
        double m[3];
        if (!sj_as_str(sj_get(c, "id"), &id, &idn) || !as_v3(sj_get(c, "median_enu_m"), m)) continue;
        sj *o = sj_obj();
        double sg[3], fp;
        const sj *last = sj_get(c, "last");
        const char *stt;
        size_t sn;
        bool ok = o && sj_set(o, "src", sj_str("pilier")) && sj_set(o, "enu_m", v3_round(m)) &&
                  sj_set(o, "sigma_enu_m",
                         last && as_v3(sj_get(last, "sigma_enu_m"), sg) ? v3_round(sg) : sj_null()) &&
                  sj_set(o, "fixed_pct",
                         sj_as_f64(sj_get(c, "fixed_pct"), &fp) ? sj_f64(round(fp * 10.0) / 10.0) : sj_null()) &&
                  sj_set(o, "state",
                         sj_as_str(sj_get(c, "state"), &stt, &sn) ? sj_strn(stt, sn) : sj_null());
        if (!ok) {
            sj_free(o);
            continue;
        }
        char *idc = st_strndup(id, idn);
        if (idc) ec_note(v, bucket, idc, o);
        else sj_free(o);
        free(idc);
    }
    /* Sans contrôle de position : écart du calcul autonome (SPP, précision métrique). */
    for (size_t k = 0; k < n; k++) {
        const st_pipeline_status *p = &ps[k];
        if (!p->id || !p->has_autonomous || p->autonomous_position.n_solutions == 0) continue;
        bool by_pilier = false;
        for (size_t j = 0; j < nc && !by_pilier; j++) {
            const char *id;
            size_t idn;
            double m[3];
            by_pilier = sj_as_str(sj_get(chains->a.v[j], "id"), &id, &idn) && idn == strlen(p->id) &&
                        !memcmp(id, p->id, idn) && as_v3(sj_get(chains->a.v[j], "median_enu_m"), m);
        }
        if (by_pilier) continue;
        sj *o = sj_obj();
        if (o && sj_set(o, "src", sj_str("spp")) && sj_set(o, "enu_m", v3_round(p->autonomous_position.median_enu_m)) &&
            sj_set(o, "sigma_enu_m", sj_null()) && sj_set(o, "fixed_pct", sj_null()) && sj_set(o, "state", sj_null()))
            ec_note(v, bucket, p->id, o);
        else
            sj_free(o);
    }
}

typedef struct {
    const char *chain;
} chain_filter;

static bool keep_chain(const sj *line, void *arg)
{
    const chain_filter *f = arg;
    const char *c;
    size_t n;
    return !f->chain || (sj_as_str(sj_get(line, "chain"), &c, &n) && n == strlen(f->chain) && !memcmp(c, f->chain, n));
}

static uint64_t clamp_hours(uint64_t h) { return h < 1 ? 1 : h > (uint64_t)ST_HISTO_KEEP_DAYS * 24 ? (uint64_t)ST_HISTO_KEEP_DAYS * 24 : h; }

sj *st_vigie_pilier_history(const st_vigie *v, const char *chain, uint64_t hours, int64_t now_ms)
{
    uint64_t h = clamp_hours(hours);
    chain_filter f = {chain};
    sj *pts = v->s.historiques ? st_histo_read(v->dir, F_ECART, now_ms - (int64_t)h * 3600000, keep_chain, &f) : sj_arr();
    sj *o = pts ? sj_obj() : nullptr;
    if (!o) {
        sj_free(pts);
        return nullptr;
    }
    if (sj_set(o, "points", pts) && sj_set(o, "hours", sj_u64(h)) &&
        sj_set(o, "step_s", sj_u64(ST_VIGIE_BUCKET_MS / 1000)) && sj_set(o, "keep_days", sj_u64(keep_days_of(&v->s))) &&
        sj_set(o, "enabled", sj_bool(v->s.historiques)) && sj_set(o, "chain", chain ? sj_str(chain) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

static int cmp_f64(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

sj *st_vigie_hub_history(const st_vigie *v, uint64_t hours, int64_t now_ms, double recent_ms)
{
    uint64_t h = clamp_hours(hours);
    int64_t since = now_ms - (int64_t)(h > 168 ? h : 168) * 3600000;
    sj *all = v->s.historiques ? st_histo_read(v->dir, F_HUB, since, nullptr, nullptr) : sj_arr();
    sj *pts = sj_arr();
    size_t na = all ? sj_len(all) : 0;
    double *m = malloc((na + 1) * sizeof *m);
    size_t nm = 0;
    bool ok = all && pts && m;
    int64_t from = now_ms - (int64_t)h * 3600000, week = now_ms - 7 * 86400000LL;
    for (size_t k = 0; ok && k < na; k++) {
        const sj *l = sj_at(all, k);
        int64_t t;
        double x;
        if (!sj_as_i64(sj_get(l, "t"), &t)) continue;
        if (t >= week && sj_as_f64(sj_get(l, "mean_ms"), &x)) m[nm++] = x;
        if (t >= from) ok = sj_push(pts, sj_clone(l));
    }
    sj *usual = sj_null();
    if (ok && nm) {
        qsort(m, nm, sizeof *m, cmp_f64);
        double med = nm % 2 ? m[nm / 2] : (m[nm / 2 - 1] + m[nm / 2]) / 2.0;
        sj_free(usual);
        usual = sj_f64(round(med * 10.0) / 10.0);
    }
    free(m);
    sj_free(all);
    sj *o = ok ? sj_obj() : nullptr;
    if (!o) {
        sj_free(pts);
        sj_free(usual);
        return nullptr;
    }
    if (sj_set(o, "points", pts) && sj_set(o, "usual_ms", usual) &&
        sj_set(o, "rtt_ms", recent_ms >= 0 ? sj_f64(round(recent_ms * 10.0) / 10.0) : sj_null()) &&
        sj_set(o, "hours", sj_u64(h)) && sj_set(o, "step_s", sj_u64(ST_VIGIE_BUCKET_MS / 1000)) &&
        sj_set(o, "keep_days", sj_u64(keep_days_of(&v->s))) && sj_set(o, "enabled", sj_bool(v->s.historiques)))
        return o;
    sj_free(o);
    return nullptr;
}

/* ---- Disponibilité sur plusieurs jours ---------------------------------------------------------- */
typedef struct {
    char *chain;
    char day[11];
    int64_t from, to, alive, down_s;
    uint64_t observed, received, sent;
    bool overlap;
    size_t cuts;
    bool has_longest;
    int64_t lf, ls;
} dday;

static int cmp_dday(const void *x, const void *y)
{
    const dday *a = x, *b = y;
    int c = strcmp(a->chain, b->chain);
    return c ? c : strcmp(a->day, b->day);
}

/* Ajoute (ou fusionne) une ligne de jour : plusieurs lignes du même jour (redémarrage) se fusionnent,
 * l'arrêt entre deux comptant comme une coupure. */
static bool dday_add(dday **v, size_t *n, const char *chain, const char *day, int64_t from, int64_t to, int64_t alive,
                     int64_t down_s, size_t cuts, const sj *gaps, uint64_t observed, uint64_t received, uint64_t sent)
{
    dday *e = nullptr;
    for (size_t k = 0; k < *n && !e; k++)
        if (!strcmp((*v)[k].chain, chain) && !strcmp((*v)[k].day, day)) e = &(*v)[k];
    if (!e) {
        dday *nv = realloc(*v, (*n + 1) * sizeof *nv);
        if (!nv) return false;
        *v = nv;
        e = &nv[*n];
        *e = (dday){.chain = st_strdup(chain), .from = from, .to = to};
        if (!e->chain) return false;
        snprintf(e->day, sizeof e->day, "%s", day);
        (*n)++;
    } else {
        if (from <= e->to && to >= e->from) e->overlap = true;
        int64_t a = e->to < from ? e->to : to, b = e->to < from ? from : e->from;
        if (b - a > DISPO_GAP_MS) {
            e->down_s += (b - a) / 1000;
            e->cuts++;
            if (!e->has_longest || (b - a) / 1000 > e->ls) {
                e->has_longest = true;
                e->lf = a;
                e->ls = (b - a) / 1000;
            }
        }
        if (from < e->from) e->from = from;
        if (to > e->to) e->to = to;
    }
    if (observed <= (uint64_t)(to - from) / ST_VIGIE_STEP_MS + 1 && received <= observed && sent <= observed) {
        e->observed += observed;
        e->received += received;
        e->sent += sent;
    }
    e->alive += alive;
    e->down_s += down_s;
    e->cuts += cuts;
    for (size_t k = 0; gaps && k < sj_len(gaps); k++) {
        int64_t gf, gs;
        if (sj_as_i64(sj_get(sj_at(gaps, k), "from_ms"), &gf) && sj_as_i64(sj_get(sj_at(gaps, k), "s"), &gs) &&
            (!e->has_longest || gs > e->ls)) {
            e->has_longest = true;
            e->lf = gf;
            e->ls = gs;
        }
    }
    return true;
}

static double pct_of(int64_t alive, int64_t from, int64_t to)
{
    int64_t expected = (to - from) / ST_VIGIE_STEP_MS + 1;
    double p = round((double)alive / (double)(expected < 1 ? 1 : expected) * 10000.0) / 100.0;
    return p > 100.0 ? 100.0 : p;
}

static sj *longest_json(bool has, int64_t f, int64_t s)
{
    if (!has) return sj_null();
    sj *o = sj_obj();
    if (o && sj_set(o, "from_ms", sj_i64(f)) && sj_set(o, "to_ms", sj_i64(f + s * 1000)) && sj_set(o, "s", sj_i64(s)))
        return o;
    sj_free(o);
    return nullptr;
}

/* Bornes d'une ligne de disponibilité relue : un jour au plus, valeurs d'un jour (un relevé par pas
 * de 10 s), dates entre 1970 et l'an 100 000. Une ligne hors bornes (fichier abîmé ou modifié) est
 * ignorée : les sommes qui suivent ne peuvent pas déborder (au plus 16 Mio de lignes). */
#define DISPO_MAX_MS 3000000000000000LL
static bool dispo_line_sane(int64_t f, int64_t t, int64_t alive, int64_t down_s, uint64_t cuts, const sj *gaps)
{
    if (f < 0 || t < f || t > DISPO_MAX_MS || t - f > 86400000LL) return false;
    if (alive < 0 || alive > 86400000LL / ST_VIGIE_STEP_MS + 1 || down_s < 0 || down_s > 86400 || cuts > 100000)
        return false;
    for (size_t k = 0; gaps && k < sj_len(gaps); k++) {
        int64_t gf, gs;
        const sj *g = sj_at(gaps, k);
        if (sj_as_i64(sj_get(g, "from_ms"), &gf) && (gf < 0 || gf > DISPO_MAX_MS)) return false;
        if (sj_as_i64(sj_get(g, "s"), &gs) && (gs < 0 || gs > 86400)) return false;
    }
    return true;
}

/* Un pas sans octets peut être normal à basse cadence. Le taux historique
 * reste inchangé. Les nouveaux compteurs portent sur la fenêtre UTC entière. */
static sj *continuity(uint64_t window, uint64_t observed, uint64_t received, uint64_t sent)
{
    if (observed > window) observed = received = sent = 0;
    sj *o = sj_obj();
    if (o && sj_set(o, "step_s", sj_u64(ST_VIGIE_STEP_MS / 1000)) &&
        sj_set(o, "observed_steps", sj_u64(observed)) && sj_set(o, "unknown_steps", sj_u64(window - observed)) &&
        sj_set(o, "input_steps", sj_u64(received)) && sj_set(o, "sent_steps", sj_u64(sent))) return o;
    sj_free(o);
    return nullptr;
}

sj *st_vigie_dispo(const st_vigie *v, uint64_t days, int64_t now_ms)
{
    uint64_t kd = keep_days_of(&v->s), nd = days < 1 ? 1 : days > kd ? kd : days;
    int64_t today = floor_div(now_ms, 86400000), since = (today - (int64_t)nd + 1) * 86400000LL;
    sj *lines = v->s.historiques ? st_histo_read(v->dir, F_DISPO, since, nullptr, nullptr) : sj_arr();
    dday *dv = nullptr;
    size_t n = 0;
    bool ok = lines != nullptr;
    for (size_t k = 0; ok && k < sj_len(lines); k++) {
        const sj *l = sj_at(lines, k);
        const char *c, *dy;
        size_t cn, dn;
        int64_t f, t, al, ds;
        uint64_t cu;
        if (!sj_as_str(sj_get(l, "chain"), &c, &cn) || !sj_as_str(sj_get(l, "day"), &dy, &dn) || dn != 10 ||
            !sj_as_i64(sj_get(l, "from_ms"), &f) || !sj_as_i64(sj_get(l, "to_ms"), &t) ||
            !sj_as_i64(sj_get(l, "alive"), &al) || !sj_as_i64(sj_get(l, "down_s"), &ds) ||
            !sj_as_u64(sj_get(l, "cuts"), &cu) || memchr(c, 0, cn) || !dispo_line_sane(f, t, al, ds, cu, sj_get(l, "gaps")))
            continue;
        char *cc = st_strndup(c, cn);
        char dd[11];
        memcpy(dd, dy, 10);
        dd[10] = 0;
        uint64_t observed = 0, received = 0, sent = 0;
        if (!sj_as_u64(sj_get(l, "observed_steps"), &observed) ||
            !sj_as_u64(sj_get(l, "input_steps"), &received) || !sj_as_u64(sj_get(l, "sent_steps"), &sent))
            observed = received = sent = 0; /* ancien historique */
        ok = cc && dday_add(&dv, &n, cc, dd, f, t, al, ds, (size_t)cu, sj_get(l, "gaps"), observed, received, sent);
        free(cc);
    }
    /* Jour en cours, en mémoire. */
    for (size_t k = 0; ok && v->s.historiques && k < v->n_dp; k++) {
        const dispo_acc *a = &v->dp[k];
        if (a->day != today || a->ticks == 0) continue;
        char dd[11];
        ymd(a->day, dd);
        sj *g = sj_arr();
        for (size_t j = 0; g && j < a->ng; j++) {
            sj *x = sj_obj();
            if (!x || !sj_set(x, "from_ms", sj_i64(a->gf[j])) || !sj_set(x, "s", sj_i64(a->gs[j])) || !sj_push(g, x)) {
                if (x && !sj_get(x, "s")) sj_free(x);
                break;
            }
        }
        ok = g && dday_add(&dv, &n, a->chain, dd, a->first, a->last, (int64_t)a->alive, a->down_s, a->cuts, g,
                           a->observed, a->received, a->sent);
        sj_free(g);
    }
    sj_free(lines);
    if (n) qsort(dv, n, sizeof *dv, cmp_dday);
    sj *o = ok ? sj_obj() : nullptr, *chains = ok ? sj_arr() : nullptr;
    ok = o && chains;
    for (size_t k = 0; ok && k < n;) {
        size_t e = k;
        uint64_t observed = 0, received = 0, sent = 0;
        int64_t alive = 0, expected = 0, down = 0;
        size_t cuts = 0;
        bool hl = false;
        int64_t lf = 0, ls = 0;
        sj *days_a = sj_arr();
        ok = days_a != nullptr;
        for (; e < n && !strcmp(dv[e].chain, dv[k].chain); e++) {
            const dday *x = &dv[e];
            int64_t ex = (x->to - x->from) / ST_VIGIE_STEP_MS + 1;
            if (!x->overlap && x->from >= since && x->to <= now_ms) {
                observed += x->observed;
                received += x->received;
                sent += x->sent;
            }
            alive += x->alive;
            expected += ex < 1 ? 1 : ex;
            down += x->down_s;
            cuts += x->cuts;
            if (x->has_longest && (!hl || x->ls > ls)) {
                hl = true;
                lf = x->lf;
                ls = x->ls;
            }
            sj *dj = ok ? sj_obj() : nullptr;
            ok = dj && sj_set(dj, "day", sj_str(x->day)) &&
                 sj_set(dj, "availability_pct", sj_f64(pct_of(x->alive, x->from, x->to))) &&
                 sj_set(dj, "down_s", sj_i64(x->down_s)) && sj_set(dj, "cuts", sj_u64(x->cuts)) &&
                 sj_set(dj, "longest", longest_json(x->has_longest, x->lf, x->ls)) && sj_push(days_a, dj);
            if (!ok && dj && !sj_get(dj, "longest")) sj_free(dj);
        }
        double pct = round((double)alive / (double)(expected < 1 ? 1 : expected) * 10000.0) / 100.0;
        sj *c = ok ? sj_obj() : nullptr;
        ok = c && sj_set(c, "id", sj_str(dv[k].chain)) && sj_set(c, "availability_pct", sj_f64(pct > 100 ? 100 : pct)) &&
             sj_set(c, "continuity", continuity((uint64_t)(now_ms - since) / ST_VIGIE_STEP_MS, observed, received, sent)) &&
             sj_set(c, "down_s", sj_i64(down)) && sj_set(c, "cuts", sj_u64(cuts)) &&
             sj_set(c, "longest", longest_json(hl, lf, ls)) && sj_set(c, "days", days_a);
        if (ok) {
            days_a = nullptr;
            ok = sj_push(chains, c);
            c = nullptr;
        }
        sj_free(c);
        sj_free(days_a);
        k = e;
    }
    for (size_t k = 0; k < n; k++) free(dv[k].chain);
    free(dv);
    if (ok && sj_set(o, "chains", chains)) {
        chains = nullptr;
        if (sj_set(o, "days", sj_u64(nd)) && sj_set(o, "keep_days", sj_u64(kd)) &&
            sj_set(o, "enabled", sj_bool(v->s.historiques)))
            return o;
    }
    sj_free(chains);
    sj_free(o);
    return nullptr;
}

sj *st_vigie_constellations(const st_vigie *v, const char *chain, uint64_t hours, int64_t now_ms)
{
    uint64_t h = clamp_hours(hours);
    chain_filter f = {chain};
    sj *pts = v->s.historiques ? st_histo_read(v->dir, F_SYS, now_ms - (int64_t)h * 3600000, keep_chain, &f) : sj_arr();
    sj *o = pts ? sj_obj() : nullptr;
    if (!o) {
        sj_free(pts);
        return nullptr;
    }
    if (sj_set(o, "points", pts) && sj_set(o, "hours", sj_u64(h)) &&
        sj_set(o, "step_s", sj_u64(ST_VIGIE_BUCKET_MS / 1000)) && sj_set(o, "keep_days", sj_u64(keep_days_of(&v->s))) &&
        sj_set(o, "elevation_min_deg", sj_u64(15)) && sj_set(o, "enabled", sj_bool(v->s.historiques)) &&
        sj_set(o, "chain", chain ? sj_str(chain) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

sj *st_vigie_24h(const st_vigie *v, const char *chain, int64_t now_ms)
{
    chain_filter f = {chain};
    sj *pts = v->s.historiques ? st_histo_read(v->dir, F_J24, now_ms - 24LL * 3600000, keep_chain, &f) : sj_arr();
    sj *o = pts ? sj_obj() : nullptr;
    if (!o) {
        sj_free(pts);
        return nullptr;
    }
    if (sj_set(o, "points", pts) && sj_set(o, "hours", sj_u64(24)) &&
        sj_set(o, "step_s", sj_u64(ST_VIGIE_BUCKET_MS / 1000)) && sj_set(o, "keep_days", sj_u64(keep_days_of(&v->s))) &&
        sj_set(o, "enabled", sj_bool(v->s.historiques)) && sj_set(o, "chain", chain ? sj_str(chain) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

/* ---- Signal par direction --------------------------------------------------------------------- */
typedef struct {
    char *chain;
    double sum[SKY_CELLS];
    uint64_t n[SKY_CELLS];
} sky_tot;

static sky_tot *tot_get(sky_tot **v, size_t *n, const char *chain)
{
    for (size_t k = 0; k < *n; k++)
        if (!strcmp((*v)[k].chain, chain)) return &(*v)[k];
    if (*n >= 64) return nullptr;
    sky_tot *nv = realloc(*v, (*n + 1) * sizeof *nv);
    if (!nv) return nullptr;
    *v = nv;
    sky_tot *t = &nv[*n];
    memset(t, 0, sizeof *t);
    t->chain = st_strdup(chain);
    if (!t->chain) return nullptr;
    (*n)++;
    return t;
}

static int cmp_tot(const void *a, const void *b) { return strcmp(((const sky_tot *)a)->chain, ((const sky_tot *)b)->chain); }

sj *st_vigie_skymap(const st_vigie *v, const char *chain, uint64_t hours, uint64_t days, int64_t now_ms)
{
    sky_tot *tv = nullptr;
    size_t nt = 0;
    bool ok = true;
    uint64_t hc = 0, dc = 0;
    if (days) {
        dc = days > keep_days_of(&v->s) ? keep_days_of(&v->s) : days;
        int64_t today = floor_div(now_ms, 86400000), since = (today - (int64_t)dc + 1) * 86400000LL;
        chain_filter f = {chain};
        sj *lines = v->s.historiques ? st_histo_read(v->dir, F_SKY, since, keep_chain, &f) : sj_arr();
        ok = lines != nullptr;
        for (size_t k = 0; ok && k < sj_len(lines); k++) {
            const sj *l = sj_at(lines, k), *cells = sj_get(l, "cells");
            const char *c;
            size_t cn;
            if (!sj_as_str(sj_get(l, "chain"), &c, &cn) || memchr(c, 0, cn) || !cells) continue;
            char *cc = st_strndup(c, cn);
            sky_tot *t = cc ? tot_get(&tv, &nt, cc) : nullptr;
            free(cc);
            if (!t) continue;
            for (size_t j = 0; j < sj_len(cells); j++) {
                const sj *x = sj_at(cells, j);
                uint64_t az, el, cnt;
                double m;
                if (!sj_as_u64(sj_at(x, 0), &az) || !sj_as_u64(sj_at(x, 1), &el) || !sj_as_f64(sj_at(x, 2), &m) ||
                    !sj_as_u64(sj_at(x, 3), &cnt) || az >= 360 || el >= 90 || cnt > UINT32_MAX)
                    continue;
                size_t ci = (size_t)(el / 10) * SKY_AZ + (size_t)(az / 10);
                t->sum[ci] += m * (double)cnt;
                t->n[ci] += cnt;
            }
        }
        sj_free(lines);
        for (size_t k = 0; ok && v->s.historiques && k < v->n_sk; k++) {
            const sky_acc *a = v->sk[k];
            if (a->day != today || (chain && strcmp(chain, a->chain))) continue;
            sky_tot *t = tot_get(&tv, &nt, a->chain);
            if (!t) continue;
            for (size_t c = 0; c < SKY_CELLS; c++) {
                t->sum[c] += a->dsum[c];
                t->n[c] += a->dn[c];
            }
        }
    } else {
        hc = hours < 1 ? 1 : hours > 24 ? 24 : hours;
        int64_t hour = floor_div(now_ms, 3600000);
        for (size_t k = 0; v->s.historiques && k < v->n_sk; k++) {
            const sky_acc *a = v->sk[k];
            if (chain && strcmp(chain, a->chain)) continue;
            sky_tot *t = tot_get(&tv, &nt, a->chain);
            if (!t) continue;
            for (int q = 0; q < 24; q++) {
                const sky_hour *h = &a->h[q];
                if (h->hour == INT64_MIN || h->hour > hour || h->hour <= hour - (int64_t)hc) continue;
                for (size_t c = 0; c < SKY_CELLS; c++) {
                    t->sum[c] += h->sum[c];
                    t->n[c] += h->n[c];
                }
            }
        }
    }
    if (nt) qsort(tv, nt, sizeof *tv, cmp_tot);
    sj *o = ok ? sj_obj() : nullptr, *chains = ok ? sj_arr() : nullptr;
    ok = o && chains;
    for (size_t k = 0; ok && k < nt; k++) {
        sj *cells = sj_arr(), *c = sj_obj();
        ok = cells && c;
        for (size_t ci = 0; ok && ci < SKY_CELLS; ci++) {
            if (!tv[k].n[ci]) continue;
            sj *x = sj_obj();
            ok = x && sj_set(x, "az", sj_u64((ci % SKY_AZ) * 10)) && sj_set(x, "el", sj_u64((ci / SKY_AZ) * 10)) &&
                 sj_set(x, "cn0", sj_f64(round(tv[k].sum[ci] / (double)tv[k].n[ci] * 10.0) / 10.0)) &&
                 sj_set(x, "n", sj_u64(tv[k].n[ci])) && sj_push(cells, x);
            if (!ok && x && !sj_get(x, "n")) sj_free(x);
        }
        if (ok && sj_set(c, "id", sj_str(tv[k].chain)) && sj_set(c, "cells", cells)) {
            cells = nullptr;
            ok = sj_push(chains, c);
            c = nullptr;
        } else {
            ok = false;
        }
        sj_free(cells);
        sj_free(c);
    }
    for (size_t k = 0; k < nt; k++) free(tv[k].chain);
    free(tv);
    if (ok && sj_set(o, "chains", chains)) {
        chains = nullptr;
        if (sj_set(o, "az_step_deg", sj_u64(10)) && sj_set(o, "el_step_deg", sj_u64(10)) &&
            sj_set(o, "hours", days ? sj_null() : sj_u64(hc)) && sj_set(o, "days", days ? sj_u64(dc) : sj_null()) &&
            sj_set(o, "keep_days", sj_u64(keep_days_of(&v->s))) && sj_set(o, "enabled", sj_bool(v->s.historiques)))
            return o;
    }
    sj_free(chains);
    sj_free(o);
    return nullptr;
}

/* ---- Identité ------------------------------------------------------------------------------------ */
char *st_vigie_read_serial(const char *path)
{
    size_t n = 0;
    char *b = st_read_small(path, 256, &n);
    if (!b) return nullptr;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)b[i];
        if (c == 0) break;
        if (c > 0x20 && c < 0x7f) b[k++] = (char)c;
    }
    b[k] = 0;
    if (!k) {
        free(b);
        return nullptr;
    }
    return b;
}

/* Matériel annoncé par le récepteur (1033), null si rien reçu ; champ vide : null. */
static sj *announced_json(const st_rcv_announced *a)
{
    if (!a || !a->has) return sj_null();
    sj *o = sj_obj();
    struct {
        const char *k, *v;
    } f[] = {{"model", a->receiver},
             {"firmware", a->firmware},
             {"serial", a->receiver_serial},
             {"antenna", a->antenna},
             {"antenna_serial", a->antenna_serial}};
    bool ok = o != nullptr;
    for (size_t k = 0; ok && k < sizeof f / sizeof f[0]; k++) ok = sj_set(o, f[k].k, f[k].v[0] ? sj_str(f[k].v) : sj_null());
    if (ok && sj_set(o, "seen_ms", sj_i64(a->at_ms))) return o;
    sj_free(o);
    return nullptr;
}

/* Récepteur expérimental reconnu sur la chaîne (port série de ses entrées, puis message 1033),
 * null sinon. Rien n'est envoyé au récepteur. */
static sj *experimental_json(const st_pipeline *p, const st_rcv_announced *an)
{
    const char *annonce = an && an->has ? an->receiver : nullptr;
    st_rx_exp_src src = ST_RXE_SRC_AUCUNE;
    st_rx_exp r = st_rx_exp_reconnaitre(nullptr, annonce, &src);
    for (size_t j = 0; !r && j < p->n_inputs; j++)
        if (p->inputs[j].kind == ST_IN_SERIAL && p->inputs[j].device) r = st_rx_exp_reconnaitre(p->inputs[j].device, nullptr, &src);
    if (!r) return sj_null();
    sj *o = sj_obj();
    if (o && sj_set(o, "id", sj_str(st_rx_exp_cle(r))) && sj_set(o, "model", sj_str(st_rx_exp_nom(r))) &&
        sj_set(o, "source", sj_str(st_rx_exp_src_nom(src))) && sj_set(o, "commands_sent", sj_bool(false)))
        return o;
    sj_free(o);
    return nullptr;
}

sj *st_vigie_identity(const st_vigie *v, const st_config *cfg, const st_pipeline_status *ps, size_t np,
                      const char *serial)
{
    const char *code = v->s.code[0] ? v->s.code : nullptr, *src = code ? "reglage" : nullptr;
    sj *pipes = sj_arr();
    bool ok = pipes != nullptr;
    for (size_t k = 0; ok && k < cfg->n_pipelines; k++) {
        const st_pipeline *p = &cfg->pipelines[k];
        const char *mp = nullptr;
        for (size_t j = 0; j < p->n_outputs && !mp; j++)
            if (p->outputs[j].mountpoint && p->outputs[j].mountpoint[0]) mp = p->outputs[j].mountpoint;
        if (!code && mp) {
            code = mp;
            src = "point_de_montage";
        }
        const char *lb = p->id ? st_vigie_label(&v->s, p->id) : nullptr;
        sj *o = sj_obj();
        const st_rcv_announced *an = nullptr;
        for (size_t j = 0; j < np && !an; j++)
            if (ps[j].id && p->id && !strcmp(ps[j].id, p->id)) an = &ps[j].announced;
        ok = o && sj_set(o, "id", sj_str(p->id ? p->id : "")) && sj_set(o, "label", lb ? sj_str(lb) : sj_null()) &&
             sj_set(o, "mountpoint", mp ? sj_str(mp) : sj_null()) && sj_set(o, "receiver", announced_json(an));
        /* Comme dans les réglages, seule l'entrée principale détermine si la chaîne est dérivée. */
        if (ok && p->n_inputs && p->inputs[0].kind == ST_IN_CHAIN) ok = sj_set(o, "derived", sj_bool(true));
        /* Plus étroit que VR.voisines (reglages-commun.js), qui garde aussi les bases
         * voisines enregistrées ici. Une base voisine sans sortie
         * locale fournit des données, pas de télémétrie du câblage de la Station. */
        bool neighbour = false;
        for (size_t j = 0; !p->n_outputs && j < p->n_inputs; ++j)
            if (p->inputs[j].kind == ST_IN_NTRIP) neighbour = true;
        if (ok && neighbour) ok = sj_set(o, "neighbour", sj_bool(true));
        if (ok && !neighbour && p->id && p->n_inputs && p->inputs[0].kind != ST_IN_CHAIN) {
            const st_signal_watch *w = nullptr;
            for (size_t j = 0; j < v->n_j24; ++j)
                if (!strcmp(v->j24[j].chain, p->id)) w = &v->j24[j].signal;
            if (w && w->started && w->input < p->n_inputs && p->inputs[w->input].kind == ST_IN_CHAIN) w = nullptr;
            ok = sj_set(o, "signal_watch", st_signal_report(w, v->s.historiques));
        }
        /* Récepteurs expérimentaux (propre au C) : clé absente tant que le réglage est coupé. */
        if (ok && v->s.recepteurs_experimentaux) ok = sj_set(o, "experimental", experimental_json(p, an));
        if (ok)
            ok = sj_push(pipes, o);
        else
            sj_free(o);
    }
    sj *o = ok ? sj_obj() : nullptr, *host = ok ? sj_obj() : nullptr;
    ok = o && host && sj_set(host, "serial", serial ? sj_str(serial) : sj_null());
    if (ok && sj_set(o, "host", host)) {
        host = nullptr;
        if (sj_set(o, "pipelines", pipes)) {
            pipes = nullptr;
            if (sj_set(o, "code", code ? sj_str(code) : sj_null()) &&
                sj_set(o, "code_source", src ? sj_str(src) : sj_null()) &&
                sj_set(o, "receivers", sj_u64(cfg->n_pipelines)) && sj_set(o, "max_receivers", sj_u64(ST_VIGIE_MAX_RECEIVERS)))
                return o;
        }
    }
    sj_free(host);
    sj_free(pipes);
    sj_free(o);
    return nullptr;
}

/* ---- Envois RINEX (lecture de push.jsonl) -------------------------------------------------------- */
/* Texte d'un membre : chaîne, sinon nullptr (null, absent ou autre type). */
static const char *str_of(const sj *o, const char *k, size_t *n)
{
    const char *p;
    return sj_as_str(sj_get(o, k), &p, n) ? p : nullptr;
}

static sj *strn_or_null(const char *p, size_t n) { return p ? sj_strn(p, n) : sj_null(); }

sj *st_vigie_push_parse(const char *buf, size_t n, bool cut, size_t limit)
{
    if (limit > ST_VIGIE_PUSH_LIMIT) limit = ST_VIGIE_PUSH_LIMIT;
    sj *recent = sj_arr(), *last_fail = sj_null(), *o = sj_obj();
    uint64_t sent = 0, failed = 0, bad = 0;
    ge_ds ok_at = {0};
    bool has_ok_at = false;
    /* Les `limit` dernières lignes lues (possédées), en anneau. */
    sj **ring = limit ? calloc(limit, sizeof *ring) : nullptr;
    size_t nr = 0, at = 0;
    bool good = recent && last_fail && o && (limit == 0 || ring);
    size_t i = 0;
    if (cut) { /* lecture de la fin du fichier : la première ligne est peut-être coupée */
        while (i < n && buf[i] != '\n') i++;
        if (i < n) i++;
    }
    while (good && i < n) {
        size_t e = i;
        while (e < n && buf[e] != '\n') e++;
        if (e > i) {
            sj *l = sj_parse(buf + i, e - i);
            bool b;
            if (!l || l->kind != SJ_OBJ || !sj_as_bool(sj_get(l, "ok"), &b)) {
                bad++;
                sj_free(l);
            } else {
                size_t an, fn, en;
                const char *a = str_of(l, "at_utc", &an), *f = str_of(l, "file", &fn), *er = str_of(l, "error", &en);
                if (b) {
                    sent++;
                    ok_at.len = 0;
                    has_ok_at = a != nullptr;
                    if (a) ge_ds_catn(&ok_at, a, an);
                } else {
                    failed++;
                    sj *lf = sj_obj();
                    good = lf && sj_set(lf, "at_utc", strn_or_null(a, an)) && sj_set(lf, "file", strn_or_null(f, fn)) &&
                           sj_set(lf, "error", strn_or_null(er, en));
                    if (good) {
                        sj_free(last_fail);
                        last_fail = lf;
                    } else {
                        sj_free(lf);
                    }
                }
                if (limit) {
                    sj_free(ring[at]);
                    ring[at] = l;
                    at = (at + 1) % limit;
                    if (nr < limit) nr++;
                } else {
                    sj_free(l);
                }
            }
        }
        i = e + 1;
    }
    /* Les plus récentes d'abord. */
    for (size_t k = 0; good && k < nr; k++) {
        const sj *l = ring[(at + limit - 1 - k) % limit];
        size_t an, fn, tn, en;
        const char *a = str_of(l, "at_utc", &an), *f = str_of(l, "file", &fn), *t = str_of(l, "to", &tn),
                   *er = str_of(l, "error", &en);
        bool b = false;
        (void)sj_as_bool(sj_get(l, "ok"), &b);
        sj *x = sj_obj();
        good = x && sj_set(x, "at_utc", strn_or_null(a, an)) && sj_set(x, "file", strn_or_null(f, fn)) &&
               sj_set(x, "to", strn_or_null(t, tn)) && sj_set(x, "state", sj_str(b ? "sent" : "failed")) &&
               sj_set(x, "error", b ? sj_null() : strn_or_null(er, en));
        if (good)
            good = sj_push(recent, x);
        else
            sj_free(x);
    }
    good = good && !ok_at.oom;
    if (good)
        good = sj_set(o, "complete", sj_bool(!cut)) && sj_set(o, "sent", sj_u64(sent)) &&
               sj_set(o, "failed", sj_u64(failed)) && sj_set(o, "unreadable_lines", sj_u64(bad)) &&
               sj_set(o, "last_ok_utc", has_ok_at ? sj_strn(ok_at.s ? ok_at.s : "", ok_at.len) : sj_null());
    if (good) {
        good = sj_set(o, "last_failure", last_fail);
        last_fail = nullptr;
    }
    if (good) {
        good = sj_set(o, "recent", recent);
        recent = nullptr;
    }
    for (size_t k = 0; k < limit && ring; k++) sj_free(ring[k]);
    free(ring);
    ge_ds_free(&ok_at);
    sj_free(last_fail);
    sj_free(recent);
    if (good) return o;
    sj_free(o);
    return nullptr;
}

/* Dossier d'une sortie (comme st_records : relatif au dossier de la configuration). */
static void out_dir(ge_ds *d, const char *base, const char *dir)
{
    if (dir[0] != '/') {
        ge_ds_cat(d, base);
        if (d->len && d->s[d->len - 1] != '/') ge_ds_ch(d, '/');
    }
    ge_ds_cat(d, dir);
}

/* Fin d'un journal (au plus ST_VIGIE_PUSH_TAIL octets) ; *cut vrai si le début manque. */
static char *read_tail(const char *dir, const char *name, size_t *n, bool *cut, bool *absent)
{
    *n = 0;
    *cut = *absent = false;
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0) {
        *absent = errno == ENOENT;
        return nullptr;
    }
    int fd = openat(d, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    close(d);
    if (fd < 0) {
        *absent = errno == ENOENT;
        return nullptr;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return nullptr;
    }
    off_t from = st.st_size > ST_VIGIE_PUSH_TAIL ? st.st_size - ST_VIGIE_PUSH_TAIL : 0;
    *cut = from > 0;
    size_t sz = (size_t)(st.st_size - from);
    char *b = malloc(sz + 1);
    size_t got = 0;
    while (b && got < sz) {
        ssize_t k = pread(fd, b + got, sz - got, from + (off_t)got);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        got += (size_t)k;
    }
    close(fd);
    if (!b) return nullptr;
    b[got] = 0;
    *n = got;
    return b;
}

/* Fin du journal des envois ; un journal court (il vient de tourner) est précédé de la fin du
 * précédent, pour que la page ne perde pas les derniers envois à ce moment-là. */
static char *push_tail(const char *dir, size_t *n, bool *cut, bool *absent)
{
    char *b = read_tail(dir, "push.jsonl", n, cut, absent);
    if ((!b && !*absent) || *cut) return b;
    size_t on;
    bool ocut, oabs;
    char *old = read_tail(dir, ST_RINEX_PUSH_JOURNAL_OLD, &on, &ocut, &oabs);
    if (!old) return b;
    char *all = realloc(old, on + *n + 1);
    if (!all) {
        free(old);
        return b;
    }
    if (b) memcpy(all + on, b, *n);
    *n += on;
    all[*n] = 0;
    *cut = ocut;
    *absent = false;
    free(b);
    return all;
}

sj *st_vigie_push_report(const st_config *cfg, const char *base, size_t limit)
{
    sj *outs = sj_arr();
    bool ok = outs != nullptr;
    for (size_t i = 0; ok && i < cfg->n_pipelines; i++) {
        const st_pipeline *p = &cfg->pipelines[i];
        for (size_t j = 0; ok && j < p->n_outputs; j++) {
            const st_output *o = &p->outputs[j];
            if (o->kind != ST_OUT_RINEX || !o->dir) continue;
            ge_ds d = {0};
            out_dir(&d, base, o->dir);
            size_t n = 0;
            bool cut = false, absent = false;
            char *b = d.s && !d.oom ? push_tail(d.s, &n, &cut, &absent) : nullptr;
            ge_ds_free(&d);
            sj *r = b ? st_vigie_push_parse(b, n, cut, limit) : nullptr;
            free(b);
            sj *x = sj_obj();
            ok = x && sj_set(x, "pipeline", sj_str(p->id ? p->id : "")) && sj_set(x, "index", sj_u64(j)) &&
                 sj_set(x, "push", o->push ? sj_str(o->push) : sj_null()) &&
                 sj_set(x, "journal", sj_str(r ? "ok" : absent ? "absent" : "unreadable"));
            if (ok) {
                ok = sj_set(x, "report", r ? r : sj_null());
                r = nullptr;
            }
            sj_free(r);
            if (ok)
                ok = sj_push(outs, x);
            else
                sj_free(x);
        }
    }
    sj *top = ok ? sj_obj() : nullptr;
    if (top && sj_set(top, "outputs", outs) && sj_set(top, "tail_bytes", sj_u64(ST_VIGIE_PUSH_TAIL))) return top;
    if (!top) sj_free(outs);
    sj_free(top);
    return nullptr;
}

/* ---- Sauvegardes (lecture de backups.jsonl) ------------------------------------------------------ */
sj *st_vigie_backup_parse(const char *buf, size_t n, bool cut, size_t limit)
{
    if (limit > ST_VIGIE_PUSH_LIMIT) limit = ST_VIGIE_PUSH_LIMIT;
    sj **ring = limit ? calloc(limit, sizeof *ring) : nullptr;
    size_t nr = 0, at = 0;
    uint64_t ok = 0, failed = 0, bad = 0;
    sj *o = sj_obj(), *list = sj_arr();
    bool good = o && list && (limit == 0 || ring);
    size_t i = 0;
    if (cut) {
        while (i < n && buf[i] != '\n') i++;
        if (i < n) i++;
    }
    while (good && i < n) {
        size_t e = i;
        while (e < n && buf[e] != '\n') e++;
        if (e > i) {
            sj *l = sj_parse(buf + i, e - i);
            bool b;
            const char *at_utc;
            size_t an;
            if (!l || l->kind != SJ_OBJ || !sj_as_bool(sj_get(l, "ok"), &b) || !sj_as_str(sj_get(l, "at_utc"), &at_utc, &an)) {
                bad++;
                sj_free(l);
            } else {
                if (b)
                    ok++;
                else
                    failed++;
                /* Champs connus seulement (`Status` de la sauvegarde). */
                static const char *const K[] = {"at_utc", "ok", "file", "size", "files", "skipped", "local", "remote", "error"};
                sj *x = sj_obj();
                good = x != nullptr;
                for (size_t k = 0; good && k < sizeof K / sizeof K[0]; k++) {
                    const sj *v = sj_get(l, K[k]);
                    if (!v) continue;
                    sj *c = sj_clone(v);
                    good = c && sj_set(x, K[k], c);
                }
                sj_free(l);
                if (!good) {
                    sj_free(x);
                } else if (limit) {
                    sj_free(ring[at]);
                    ring[at] = x;
                    at = (at + 1) % limit;
                    if (nr < limit) nr++;
                } else {
                    sj_free(x);
                }
            }
        }
        i = e + 1;
    }
    for (size_t k = 0; good && k < nr; k++) {
        size_t j = (at + limit - 1 - k) % limit;
        good = sj_push(list, ring[j]);
        ring[j] = nullptr;
    }
    for (size_t k = 0; ring && k < limit; k++) sj_free(ring[k]);
    free(ring);
    if (good)
        good = sj_set(o, "complete", sj_bool(!cut)) && sj_set(o, "ok", sj_u64(ok)) && sj_set(o, "failed", sj_u64(failed)) &&
               sj_set(o, "unreadable_lines", sj_u64(bad));
    if (good) {
        good = sj_set(o, "backups", list);
        list = nullptr;
    }
    sj_free(list);
    if (good) return o;
    sj_free(o);
    return nullptr;
}

sj *st_vigie_backup_report(const st_config *cfg, const char *state_dir, bool busy, size_t limit)
{
    size_t n = 0;
    bool cut = false, absent = false;
    char *b = state_dir ? read_tail(state_dir, "backups.jsonl", &n, &cut, &absent) : nullptr;
    sj *r = b ? st_vigie_backup_parse(b, n, cut, limit) : nullptr;
    free(b);
    sj *o = sj_obj();
    const st_backup_config *k = cfg->has_backup ? &cfg->backup : nullptr;
    bool ok = o && sj_set(o, "configured", sj_bool(k != nullptr)) && sj_set(o, "running", sj_bool(busy)) &&
              sj_set(o, "every_h", k ? sj_u64(k->every_h) : sj_null()) && sj_set(o, "keep", k ? sj_u64(k->keep) : sj_null()) &&
              sj_set(o, "local", sj_bool(k && k->dir)) && sj_set(o, "remote", sj_bool(k && k->remote)) &&
              sj_set(o, "journal", sj_str(r ? "ok" : absent || !state_dir ? "absent" : "unreadable"));
    if (ok) {
        ok = sj_set(o, "report", r ? r : sj_null());
        r = nullptr;
    }
    sj_free(r);
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* ---- Faire de la place (purge des enregistrements) ------------------------------------------------ */
/* Noms des fichiers envoyés avec succès (lignes `ok: true` de push.jsonl), triés. */
typedef struct {
    char **v;
    size_t n;
} sent_set;

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Un journal entier (8 Mio au plus, sa taille maximale), ajouté à `s` ; faux s'il est illisible (lien,
 * trop gros, droits). Absent : aucun envoi réussi. */
static bool sent_add(int outfd, const char *name, sent_set *s)
{
    size_t n;
    bool absent;
    char *b = read_at(outfd, name, 8u << 20, &n, &absent);
    if (!b) return absent;
    bool ok = true;
    for (size_t i = 0; ok && i < n;) {
        size_t e = i;
        while (e < n && b[e] != '\n') e++;
        sj *l = e > i ? sj_parse(b + i, e - i) : nullptr;
        bool good;
        const char *f;
        size_t fn;
        if (l && sj_as_bool(sj_get(l, "ok"), &good) && good && sj_as_str(sj_get(l, "file"), &f, &fn) && !memchr(f, 0, fn)) {
            char **nv = realloc(s->v, (s->n + 1) * sizeof *nv);
            char *c = nv ? st_strndup(f, fn) : nullptr;
            if (nv) s->v = nv;
            if (c)
                s->v[s->n++] = c;
            else
                ok = false;
        }
        sj_free(l);
        i = e + 1;
    }
    free(b);
    return ok;
}

/* Journal en cours et journal précédent. */
static bool sent_load(int outfd, sent_set *s)
{
    *s = (sent_set){0};
    bool ok = sent_add(outfd, "push.jsonl", s) && sent_add(outfd, ST_RINEX_PUSH_JOURNAL_OLD, s);
    if (s->n) qsort(s->v, s->n, sizeof *s->v, cmp_str);
    return ok;
}

static void sent_free(sent_set *s)
{
    for (size_t k = 0; k < s->n; k++) free(s->v[k]);
    free(s->v);
    *s = (sent_set){0};
}

static bool sent_has(const sent_set *s, const char *name)
{
    return s->n && bsearch(&name, s->v, s->n, sizeof *s->v, cmp_str) != nullptr;
}

/* Mesures rangées sans heure sûre (st_attente.h) : jamais publiées ni envoyées, elles n'attendent aucun envoi. */
static bool undated(const char *name) { return !strncmp(name, "heure-inconnue-", 15); }

static bool pend_has(const sj *pend, const char *p, size_t n)
{
    const char *f;
    size_t fn;
    for (size_t k = 0; k < sj_len(pend); k++)
        if (sj_as_str(sj_at(pend, k), &f, &fn) && fn == n && !memcmp(f, p, n)) return true;
    return false;
}

/* Tampons du jour, jamais publiés ou retenus pour l'envoi : même règle que la purge automatique. */
static bool spool_unsent(int outfd, const char *day, const st_pipeline *p, const st_output *o, sj *pend)
{
    ge_ds m = {0}, names = {0};
    if (o->marker)
        ge_ds_cat(&m, o->marker);
    else
        st_marker_from(&m, p->id ? p->id : "", p->id ? strlen(p->id) : 0);
    st_rinex_settings c = {.dir = "", .period = o->period, .interval_s = o->interval_s, .gzip = o->gzip,
                           .hatanaka = o->hatanaka, .marker = m.s ? m.s : ""};
    size_t n = m.oom ? 0 : st_rinex_day_unsent(&c, outfd, day, &names);
    bool ok = !m.oom && !names.oom;
    for (const char *s = names.s; ok && n && s && *s;) {
        const char *e = strstr(s, ", ");
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (sj_len(pend) < 50 && !pend_has(pend, s, l)) ok = sj_push(pend, sj_strn(s, l));
        s += l + (e ? 2 : 0);
    }
    ge_ds_free(&m);
    ge_ds_free(&names);
    return ok;
}

/* Fichiers d'un jour pas encore envoyés (attente ou échec) : noms dans `pend` (tableau JSON) ;
 * faux si le dossier ne se lit pas. Fichiers cachés (sauf les tampons, voir spool_unsent) et `.tmp`
 * (restes d'écriture) ignorés. */
static bool day_unsent(int outfd, const char *day, const sent_set *s, sj *pend)
{
    int dfd = openat(outfd, day, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = dfd >= 0 ? fdopendir(dfd) : nullptr;
    if (!d) {
        if (dfd >= 0) close(dfd);
        return false;
    }
    bool ok = true;
    for (struct dirent *e; ok && (e = readdir(d));) {
        struct stat st;
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || (l > 4 && !strcmp(e->d_name + l - 4, ".tmp")) ||
            undated(e->d_name) || fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(st.st_mode) || sent_has(s, e->d_name))
            continue;
        if (sj_len(pend) < 50) ok = sj_push(pend, sj_str(e->d_name));
    }
    closedir(d);
    return ok;
}

/* Groupe « systeme » : `preview` (aperçu de « Faire de la place ») mesure ce qui serait supprimé
 * (`bytes`, `files`) sans rien toucher ; défini plus bas. */
static bool purge_day_size(int dir, const char *name, uint64_t *bytes, uint64_t *files);
static sj *records_purge(const st_config *cfg, const char *base, uint64_t older_than_days, int64_t now_ms, bool preview,
                         uint64_t *freed_total, ge_ds *err)
{
    *freed_total = 0;
    if (older_than_days < 1 || older_than_days > 36500) {
        ge_ds_cat(err, "older_than_days : de 1 à 36500 jours");
        return nullptr;
    }
    /* Dossiers de jour AAAAMMJJ strictement avant (aujourd'hui UTC - older_than_days) : le jour en
     * cours n'est jamais touché. */
    char lim[11];
    ymd(floor_div(now_ms, 86400000) - (int64_t)older_than_days + 1, lim);
    char cut[9] = {lim[0], lim[1], lim[2], lim[3], lim[5], lim[6], lim[8], lim[9], 0};
    sj *del = sj_arr(), *kept = sj_arr();
    bool ok = del && kept;
    for (size_t i = 0; ok && i < cfg->n_pipelines; i++) {
        const st_pipeline *p = &cfg->pipelines[i];
        for (size_t j = 0; ok && j < p->n_outputs; j++) {
            const st_output *o = &p->outputs[j];
            if ((o->kind != ST_OUT_RINEX && o->kind != ST_OUT_FILE) || !o->dir) continue;
            ge_ds d = {0};
            out_dir(&d, base, o->dir);
            int fd = d.s && !d.oom ? open(d.s, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
            ge_ds_free(&d);
            if (fd < 0) continue;
            /* Sortie RINEX envoyée vers un dépôt : un jour dont un fichier n'est pas encore envoyé
             * (attente ou échec) est gardé. */
            bool pushes = o->kind == ST_OUT_RINEX && o->push && o->push[0];
            sent_set sent = {0};
            bool journal_ok = !pushes || sent_load(fd, &sent);
            /* noms d'abord (la suppression change le dossier) */
            char (*days)[9] = nullptr;
            size_t nd = 0;
            int fd2 = dup(fd);
            DIR *dd = fd2 >= 0 ? fdopendir(fd2) : nullptr;
            if (!dd && fd2 >= 0) close(fd2);
            struct dirent *e;
            while (dd && (e = readdir(dd))) {
                bool day = strlen(e->d_name) == 8;
                for (int k = 0; day && k < 8; k++) day = e->d_name[k] >= '0' && e->d_name[k] <= '9';
                struct stat st;
                if (!day || strcmp(e->d_name, cut) >= 0 || fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
                    !S_ISDIR(st.st_mode) || nd >= 100000)
                    continue;
                char(*nv)[9] = realloc(days, (nd + 1) * sizeof *days);
                if (!nv) {
                    ok = false;
                    break;
                }
                days = nv;
                memcpy(days[nd++], e->d_name, 9);
            }
            if (dd) closedir(dd);
            for (size_t k = 0; ok && k < nd; k++) {
                const char *why = nullptr;
                sj *pend = nullptr;
                if (pushes && !journal_ok) {
                    why = "push_journal_unreadable";
                } else if (pushes) {
                    pend = sj_arr();
                    ok = pend != nullptr;
                    if (ok && (!day_unsent(fd, days[k], &sent, pend) || !spool_unsent(fd, days[k], p, o, pend)))
                        why = "day_unreadable";
                    else if (ok && sj_len(pend))
                        why = "push_pending";
                }
                if (!ok) break;
                sj *x = sj_obj();
                if (why) {
                    if (!x) {
                        sj_free(pend);
                        ok = false;
                        break;
                    }
                    ok = sj_set(x, "pipeline", sj_str(p->id ? p->id : "")) && sj_set(x, "index", sj_u64(j)) &&
                         sj_set(x, "day", sj_str(days[k])) && sj_set(x, "reason", sj_str(why));
                    ok = sj_set(x, "unsent", pend ? pend : sj_arr()) && ok; /* pend pris dans tous les cas */
                    if (ok)
                        ok = sj_push(kept, x);
                    else
                        sj_free(x);
                    continue;
                }
                sj_free(pend);
                uint64_t fr = 0, nf = 0;
                ge_ds er = {0};
                bool gone = preview ? purge_day_size(fd, days[k], &fr, &nf)
                                    : st_records_delete(fd, days[k], &fr, &er) == ST_REC_OK;
                if (preview && !gone) ge_ds_cat(&er, "dossier illisible");
                ok = x && sj_set(x, "pipeline", sj_str(p->id ? p->id : "")) && sj_set(x, "index", sj_u64(j)) &&
                     sj_set(x, "day", sj_str(days[k])) && sj_set(x, "bytes", sj_u64(gone ? fr : 0)) &&
                     sj_set(x, "error", gone ? sj_null() : sj_str(er.s ? er.s : "?")) &&
                     (!preview || sj_set(x, "files", sj_u64(gone ? nf : 0)));
                ge_ds_free(&er);
                if (ok)
                    ok = sj_push(del, x);
                else
                    sj_free(x);
                if (gone) *freed_total += fr;
            }
            sent_free(&sent);
            free(days);
            close(fd);
        }
    }
    sj *o = ok ? sj_obj() : nullptr;
    if (o) {
        bool g = sj_set(o, "before_day", sj_str(cut)) && sj_set(o, "bytes", sj_u64(*freed_total)) &&
                 (!preview || sj_set(o, "preview", sj_bool(true)));
        g = sj_set(o, "deleted", del) && g; /* del et kept pris dans tous les cas */
        g = sj_set(o, "kept", kept) && g;
        del = kept = nullptr;
        if (g) return o;
    }
    sj_free(del);
    sj_free(kept);
    sj_free(o);
    ge_ds_cat(err, "mémoire épuisée");
    return nullptr;
}

/* ==== Groupe « flux » : pages Flux (Comparaison, Qualité, Disponibilité, Détail) =================== */

/* Compteurs des dernières 24 heures, par chaîne, en mémoire (perdus au redémarrage : `since_ms` le
 * dit) : trames perdues (trames abîmées reçues du récepteur, `crc_errors` des entrées, et trames
 * non envoyées à un client trop lent, `lagged_frames` des sorties) et octets envoyés par les
 * sorties de diffusion (toutes sauf `file` et `rinex`), par seau de 5 min. */
#define FC_SLOTS 288
#define FC_MAX_CHAINS 64
struct fc_acc {
    char *chain;
    bool has_prev;
    uint64_t prev_lost, prev_bytes;
    int64_t since;
    int64_t slot[FC_SLOTS]; /* seau (5 min depuis 1970) ; INT64_MIN : vide */
    uint64_t lost[FC_SLOTS], bytes[FC_SLOTS];
};

static bool fc_diffusion(const char *kind) { return kind && strcmp(kind, "file") != 0 && strcmp(kind, "rinex") != 0; }

static void fc_sample(st_vigie *v, int64_t now, const st_pipeline_status *ps, size_t n)
{
    int64_t bucket = floor_div(now, ST_VIGIE_BUCKET_MS);
    size_t idx = (size_t)(bucket - floor_div(bucket, FC_SLOTS) * FC_SLOTS);
    for (size_t k = 0; ps && k < n; k++) {
        const st_pipeline_status *p = &ps[k];
        if (!p->id) continue;
        struct fc_acc *a = nullptr;
        for (size_t j = 0; j < v->n_fc && !a; j++)
            if (!strcmp(v->fc[j].chain, p->id)) a = &v->fc[j];
        if (!a) {
            if (v->n_fc >= FC_MAX_CHAINS) continue;
            struct fc_acc *nv = realloc(v->fc, (v->n_fc + 1) * sizeof *nv);
            if (!nv) continue;
            v->fc = nv;
            a = &v->fc[v->n_fc];
            *a = (struct fc_acc){.chain = st_strdup(p->id), .since = now};
            if (!a->chain) continue;
            for (size_t i = 0; i < FC_SLOTS; i++) a->slot[i] = INT64_MIN;
            v->n_fc++;
        }
        uint64_t lost = 0, bytes = 0;
        for (size_t i = 0; i < p->n_inputs; i++)
            if (ckd_add(&lost, lost, p->inputs[i].crc_errors)) lost = UINT64_MAX;
        for (size_t i = 0; i < p->n_outputs; i++) {
            if (ckd_add(&lost, lost, p->outputs[i].lagged_frames)) lost = UINT64_MAX;
            if (fc_diffusion(p->outputs[i].kind) && ckd_add(&bytes, bytes, p->outputs[i].bytes_sent)) bytes = UINT64_MAX;
        }
        if (a->slot[idx] != bucket) {
            a->slot[idx] = bucket;
            a->lost[idx] = a->bytes[idx] = 0;
        }
        /* Un compteur qui recule (chaîne ou sortie recréée) repart de sa nouvelle valeur. */
        if (a->has_prev && lost >= a->prev_lost && ckd_add(&a->lost[idx], a->lost[idx], lost - a->prev_lost))
            a->lost[idx] = UINT64_MAX;
        if (a->has_prev && bytes >= a->prev_bytes && ckd_add(&a->bytes[idx], a->bytes[idx], bytes - a->prev_bytes))
            a->bytes[idx] = UINT64_MAX;
        a->has_prev = true;
        a->prev_lost = lost;
        a->prev_bytes = bytes;
    }
}

static void fc_clear(st_vigie *v)
{
    for (size_t k = 0; k < v->n_fc; k++) free(v->fc[k].chain);
    free(v->fc);
    v->fc = nullptr;
    v->n_fc = 0;
}

sj *st_vigie_flux_counters(const st_vigie *v, int64_t now_ms, int64_t day_start_ms)
{
    int64_t bucket = floor_div(now_ms, ST_VIGIE_BUCKET_MS), first_day = floor_div(day_start_ms, ST_VIGIE_BUCKET_MS);
    sj *o = sj_obj(), *chains = sj_arr();
    bool ok = o && chains;
    for (size_t k = 0; ok && k < v->n_fc; k++) {
        const struct fc_acc *a = &v->fc[k];
        uint64_t lost = 0, bytes = 0;
        for (size_t i = 0; i < FC_SLOTS; i++) {
            if (a->slot[i] == INT64_MIN || a->slot[i] > bucket || a->slot[i] <= bucket - FC_SLOTS) continue;
            if (ckd_add(&lost, lost, a->lost[i])) lost = UINT64_MAX;
            if (a->slot[i] >= first_day && ckd_add(&bytes, bytes, a->bytes[i])) bytes = UINT64_MAX;
        }
        sj *c = sj_obj();
        ok = c && sj_set(c, "id", sj_str(a->chain)) && sj_set(c, "since_ms", sj_i64(a->since)) &&
             sj_set(c, "lost_24h", sj_u64(lost)) && sj_set(c, "bytes_today", sj_u64(bytes));
        if (!ok) {
            sj_free(c);
            break;
        }
        ok = sj_push(chains, c);
    }
    if (ok && sj_set(o, "chains", chains)) {
        chains = nullptr;
        if (sj_set(o, "day_start_ms", sj_i64(day_start_ms)) && sj_set(o, "hours", sj_u64(24)) &&
            sj_set(o, "step_s", sj_u64(ST_VIGIE_BUCKET_MS / 1000)))
            return o;
    }
    sj_free(chains);
    sj_free(o);
    return nullptr;
}

/* Coupures sur plusieurs jours, d'après les lignes de disponibilité (une plage de relevés par ligne)
 * et le jour en cours en mémoire. */
typedef struct {
    char *chain;
    int64_t from, to;
} fc_span;
typedef struct {
    char *chain; /* empruntée à un fc_span */
    int64_t from, s;
    bool station, ongoing;
} fc_cut;

static int cmp_span(const void *x, const void *y)
{
    const fc_span *a = x, *b = y;
    int c = strcmp(a->chain, b->chain);
    return c ? c : a->from < b->from ? -1 : a->from > b->from;
}

static int cmp_cut(const void *x, const void *y)
{
    const fc_cut *a = x, *b = y;
    if (a->from != b->from) return a->from > b->from ? -1 : 1; /* les plus récentes d'abord */
    return strcmp(a->chain, b->chain);
}

static bool fc_push_span(fc_span **v, size_t *n, size_t *cap, const char *chain, int64_t from, int64_t to)
{
    if (*n == *cap) {
        size_t nc = *cap ? *cap * 2 : 16;
        fc_span *nv = realloc(*v, nc * sizeof *nv);
        if (!nv) return false;
        *v = nv;
        *cap = nc;
    }
    char *c = st_strdup(chain);
    if (!c) return false;
    (*v)[(*n)++] = (fc_span){.chain = c, .from = from, .to = to};
    return true;
}

static bool fc_push_cut(fc_cut **v, size_t *n, size_t *cap, fc_cut c)
{
    /* Une coupure de réception coupée à minuit (deux lignes) se recolle. */
    for (size_t k = 0; !c.station && k < *n; k++) {
        fc_cut *e = &(*v)[k];
        if (e->station || strcmp(e->chain, c.chain) != 0) continue;
        int64_t ee = e->from + e->s * 1000, ce = c.from + c.s * 1000;
        if ((ee >= c.from - ST_VIGIE_STEP_MS && ee <= c.from + ST_VIGIE_STEP_MS) ||
            (ce >= e->from - ST_VIGIE_STEP_MS && ce <= e->from + ST_VIGIE_STEP_MS)) {
            int64_t f = e->from < c.from ? e->from : c.from, t = ee > ce ? ee : ce;
            e->from = f;
            e->s = (t - f) / 1000;
            e->ongoing = e->ongoing || c.ongoing;
            return true;
        }
    }
    if (*n == *cap) {
        size_t nc = *cap ? *cap * 2 : 16;
        fc_cut *nv = realloc(*v, nc * sizeof *nv);
        if (!nv) return false;
        *v = nv;
        *cap = nc;
    }
    (*v)[(*n)++] = c;
    return true;
}

#define FC_OUTAGES_MAX 500

sj *st_vigie_outages(const st_vigie *v, uint64_t days, int64_t now_ms)
{
    uint64_t nd = days < 1 ? 1 : days > ST_HISTO_KEEP_DAYS ? ST_HISTO_KEEP_DAYS : days;
    int64_t today = floor_div(now_ms, 86400000), since = (today - (int64_t)nd + 1) * 86400000LL;
    sj *lines = v->s.historiques ? st_histo_read(v->dir, F_DISPO, since - 86400000LL, nullptr, nullptr) : sj_arr();
    fc_span *sp = nullptr;
    fc_cut *cu = nullptr;
    size_t nsp = 0, csp = 0, ncu = 0, ccu = 0;
    bool ok = lines != nullptr;
    /* Plages et coupures de réception des lignes écrites (lignes saines seulement). */
    for (size_t k = 0; ok && k < sj_len(lines); k++) {
        const sj *l = sj_at(lines, k), *g = sj_get(l, "gaps");
        const char *c;
        size_t cn;
        int64_t f, t, al, ds;
        uint64_t nc;
        if (!sj_as_str(sj_get(l, "chain"), &c, &cn) || memchr(c, 0, cn) || !sj_as_i64(sj_get(l, "from_ms"), &f) ||
            !sj_as_i64(sj_get(l, "to_ms"), &t) || !sj_as_i64(sj_get(l, "alive"), &al) ||
            !sj_as_i64(sj_get(l, "down_s"), &ds) || !sj_as_u64(sj_get(l, "cuts"), &nc) ||
            !dispo_line_sane(f, t, al, ds, nc, g))
            continue;
        char *cc = st_strndup(c, cn);
        ok = cc && fc_push_span(&sp, &nsp, &csp, cc, f, t);
        for (size_t j = 0; ok && g && j < sj_len(g); j++) {
            int64_t gf, gs;
            if (sj_as_i64(sj_get(sj_at(g, j), "from_ms"), &gf) && sj_as_i64(sj_get(sj_at(g, j), "s"), &gs))
                ok = fc_push_cut(&cu, &ncu, &ccu, (fc_cut){.chain = sp[nsp - 1].chain, .from = gf, .s = gs});
        }
        free(cc);
    }
    /* Jour en cours, en mémoire : ses coupures, et la coupure en cours (rien reçu depuis plus de 40 s). */
    for (size_t k = 0; ok && v->s.historiques && k < v->n_dp; k++) {
        const dispo_acc *a = &v->dp[k];
        if (a->day != today || a->ticks == 0) continue;
        ok = fc_push_span(&sp, &nsp, &csp, a->chain, a->first, a->last);
        for (size_t j = 0; ok && j < a->ng; j++)
            ok = fc_push_cut(&cu, &ncu, &ccu, (fc_cut){.chain = sp[nsp - 1].chain, .from = a->gf[j], .s = a->gs[j]});
        if (ok && now_ms - a->last_ok > DISPO_GAP_MS && a->last_ok <= now_ms)
            ok = fc_push_cut(&cu, &ncu, &ccu, (fc_cut){.chain = sp[nsp - 1].chain, .from = a->last_ok,
                                                       .s = (now_ms - a->last_ok) / 1000, .ongoing = true});
    }
    sj_free(lines);
    /* Entre deux plages d'une même chaîne : la Station ne relevait rien (arrêtée, ou plage de moins
     * d'une heure non gardée). */
    if (ok && nsp > 1) qsort(sp, nsp, sizeof *sp, cmp_span);
    for (size_t k = 1; ok && k < nsp; k++) {
        if (strcmp(sp[k].chain, sp[k - 1].chain) != 0) continue;
        int64_t a = sp[k - 1].to, b = sp[k].from;
        if (b - a > DISPO_GAP_MS)
            ok = fc_push_cut(&cu, &ncu, &ccu, (fc_cut){.chain = sp[k].chain, .from = a, .s = (b - a) / 1000, .station = true});
    }
    if (ok && ncu > 1) qsort(cu, ncu, sizeof *cu, cmp_cut);
    sj *o = ok ? sj_obj() : nullptr, *arr = ok ? sj_arr() : nullptr;
    ok = o && arr;
    size_t kept = 0, total = 0;
    for (size_t k = 0; ok && k < ncu; k++) {
        if (cu[k].from + cu[k].s * 1000 < since) continue;
        total++;
        if (kept >= FC_OUTAGES_MAX) continue;
        sj *x = sj_obj();
        ok = x && sj_set(x, "chain", sj_str(cu[k].chain)) && sj_set(x, "from_ms", sj_i64(cu[k].from)) &&
             sj_set(x, "s", sj_i64(cu[k].s)) && sj_set(x, "cause", sj_str(cu[k].station ? "station" : "reception")) &&
             sj_set(x, "ongoing", sj_bool(cu[k].ongoing));
        if (!ok) {
            sj_free(x);
            break;
        }
        ok = sj_push(arr, x);
        kept++;
    }
    for (size_t k = 0; k < nsp; k++) free(sp[k].chain);
    free(sp);
    free(cu);
    if (ok && sj_set(o, "outages", arr)) {
        arr = nullptr;
        if (sj_set(o, "total", sj_u64(total)) && sj_set(o, "days", sj_u64(nd)) &&
            sj_set(o, "keep_days", sj_u64(ST_HISTO_KEEP_DAYS)) && sj_set(o, "enabled", sj_bool(v->s.historiques)))
            return o;
    }
    sj_free(arr);
    sj_free(o);
    return nullptr;
}

sj *st_vigie_records_purge(const st_config *cfg, const char *base, uint64_t older_than_days, int64_t now_ms,
                           uint64_t *freed_total, ge_ds *err)
{
    return records_purge(cfg, base, older_than_days, now_ms, false, freed_total, err);
}

/* ==== Groupe « systeme » (pages Vigie Système : Mises à jour, Sauvegardes, Disques et données) ==== */

/* Taille et nombre des fichiers ordinaires d'un dossier de jour, comptés comme st_records_delete
 * compte ce qu'il libère (fichiers du dossier lui-même, liens et sous-dossiers non comptés) ; faux
 * si le dossier ne s'ouvre pas. */
static bool purge_walk(int dir, uint64_t *bytes, uint64_t *files)
{
    DIR *d = fdopendir(dir);
    if (!d) {
        close(dir);
        return false;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            if (st.st_size > 0 && ckd_add(bytes, *bytes, (uint64_t)st.st_size)) *bytes = UINT64_MAX;
            (*files)++;
        }
    }
    closedir(d);
    return true;
}

static bool purge_day_size(int dir, const char *name, uint64_t *bytes, uint64_t *files)
{
    *bytes = *files = 0;
    int fd = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    return fd >= 0 && purge_walk(fd, bytes, files);
}

sj *st_vigie_records_purge_preview(const st_config *cfg, const char *base, uint64_t older_than_days, int64_t now_ms,
                                   uint64_t *bytes_total, ge_ds *err)
{
    return records_purge(cfg, base, older_than_days, now_ms, true, bytes_total, err);
}

/* Raison d'une sauvegarde : texte UTF-8 d'au plus ST_VIGIE_SAUVEGARDE_WHY octets, sans caractère de
 * contrôle. */
static bool why_ok(const char *why, size_t n)
{
    if (n > ST_VIGIE_SAUVEGARDE_WHY || !ge_utf8_valid(why, n)) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)why[i] < 0x20 || why[i] == 0x7f) return false;
    return true;
}

sj *st_vigie_sauvegarde(const char *config_path, const char *why, size_t why_n, int64_t now_ms, uint64_t min_free,
                        int *status, ge_ds *err)
{
    *status = 500;
    if (!why_ok(why, why_n)) {
        *status = 422;
        st_ds_printf(err, "raison : texte d'au plus %d octets, sans caractère de contrôle", ST_VIGIE_SAUVEGARDE_WHY);
        return nullptr;
    }
    st_snapshot s;
    int r = st_snapshot_open(&s, config_path);
    if (r) {
        st_snapshot_err(err, r);
        st_snapshot_close(&s);
        return nullptr;
    }
    /* Place libre sur le disque des réglages : rien n'est écrit en dessous de `min_free`. */
    struct statvfs fs;
    if (fstatvfs(s.dir, &fs) != 0) {
        st_ds_printf(err, "place libre illisible (%s)", strerror(errno));
        st_snapshot_close(&s);
        return nullptr;
    }
    uint64_t libre = (uint64_t)fs.f_bavail * (uint64_t)fs.f_frsize;
    if (libre < min_free || libre - min_free < s.text.len) {
        *status = 507;
        st_ds_printf(err, "disque des réglages plein : il reste %llu Mo, il en faut au moins %llu ; rien n'a été modifié",
                     (unsigned long long)(libre / 1000000), (unsigned long long)(min_free / 1000000));
        st_snapshot_close(&s);
        return nullptr;
    }
    unsigned char rnd[8];
    if (getrandom(rnd, sizeof rnd, 0) != (ssize_t)sizeof rnd) {
        st_ds_printf(err, "tirage aléatoire impossible (%s)", strerror(errno));
        st_snapshot_close(&s);
        return nullptr;
    }
    char stamp[32];
    time_t secs = (time_t)(now_ms / 1000);
    struct tm tm;
    if (!gmtime_r(&secs, &tm) || !strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%SZ", &tm)) {
        ge_ds_cat(err, "horloge illisible");
        st_snapshot_close(&s);
        return nullptr;
    }
    ge_ds name = {0};
    st_ds_printf(&name, "%s.sauvegarde-%s-", s.name, stamp);
    for (size_t i = 0; i < sizeof rnd; i++) st_ds_printf(&name, "%02x", rnd[i]);
    if (name.oom || !st_copy_name_ok(s.name, name.s)) {
        ge_ds_cat(err, "nom de copie invalide");
        ge_ds_free(&name);
        st_snapshot_close(&s);
        return nullptr;
    }
    int fd = openat(s.dir, name.s, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool w = fd >= 0 && write_all(fd, s.text.s ? s.text.s : "", s.text.len) && fsync(fd) == 0;
    int e = errno;
    if (fd >= 0) close(fd);
    if (w && fsync(s.dir) != 0) {
        w = false;
        e = errno;
    }
    if (!w) {
        if (fd >= 0) (void)unlinkat(s.dir, name.s, 0);
        st_ds_printf(err, "copie impossible (%s)", strerror(e));
        ge_ds_free(&name);
        st_snapshot_close(&s);
        return nullptr;
    }
    /* Journal des réglages (même fichier que les changements : la page Sauvegardes le relit). */
    ge_ds what = {0}, path = {0};
    ge_ds_cat(&what, "sauvegarde demandée depuis la page");
    if (why_n) {
        ge_ds_cat(&what, " : ");
        ge_ds_catn(&what, why, why_n);
    }
    ge_ds_cat(&path, s.parent);
    if (path.len && path.s[path.len - 1] != '/') ge_ds_ch(&path, '/');
    ge_ds_cat(&path, name.s);
    if (!what.oom && !path.oom) st_settings_journal_at(s.parent, what.s, path.s, now_ms / 1000);
    ge_ds at = {0};
    st_rfc3339(&at, now_ms / 1000, 0); /* « …+00:00 » écrit « …Z », comme les copies de /api/settings */
    if (at.len >= 6 && !strcmp(at.s + at.len - 6, "+00:00")) {
        at.len -= 6;
        ge_ds_ch(&at, 'Z');
    }
    sj *o = sj_obj();
    bool ok = o && !at.oom && !what.oom && sj_set(o, "name", sj_str(name.s)) && sj_set(o, "size", sj_u64(s.text.len)) &&
              sj_set(o, "at_utc", sj_strn(at.s ? at.s : "", at.len)) && sj_set(o, "what", sj_str(what.s ? what.s : "")) &&
              sj_set(o, "free_bytes", sj_u64(libre - s.text.len));
    ge_ds_free(&at);
    ge_ds_free(&what);
    ge_ds_free(&path);
    ge_ds_free(&name);
    st_snapshot_close(&s);
    if (!ok) {
        sj_free(o);
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    *status = 201;
    return o;
}

/* Une entrée de l'historique des mises à jour (`<id>-pending.json` : installée et confirmée ;
 * `<id>-rollback.json` : annulée, retour à la version d'avant). */
static sj *maj_entry(int hist, const char *name, int64_t mtime_s)
{
    size_t nl = strlen(name), n;
    const char *kind = nl > 13 && !strcmp(name + nl - 13, "-pending.json")    ? "installed"
                       : nl > 14 && !strcmp(name + nl - 14, "-rollback.json") ? "rolled_back"
                                                                               : nullptr;
    if (!kind) return nullptr;
    bool absent;
    char *b = read_at(hist, name, ST_VIGIE_MAJ_MARKER_MAX, &n, &absent);
    sj *v = b ? sj_parse(b, n) : nullptr;
    free(b);
    sj *o = sj_obj();
    ge_ds at = {0};
    st_rfc3339(&at, mtime_s, 0);
    if (at.len >= 6 && !strcmp(at.s + at.len - 6, "+00:00")) {
        at.len -= 6;
        ge_ds_ch(&at, 'Z');
    }
    const char *s;
    size_t sn;
    int64_t id;
    bool ok = o && !at.oom && sj_set(o, "file", sj_str(name)) && sj_set(o, "kind", sj_str(kind)) &&
              sj_set(o, "archived_utc", sj_strn(at.s ? at.s : "", at.len)) && sj_set(o, "readable", sj_bool(v != nullptr));
    ge_ds_free(&at);
    const char *keys[] = {"version", "applied_at_utc", "reason", "origin"};
    for (size_t i = 0; ok && i < sizeof keys / sizeof *keys; i++) {
        const sj *x = v ? sj_get(v, keys[i]) : nullptr;
        ok = sj_set(o, keys[i], x && sj_as_str(x, &s, &sn) && ge_utf8_valid(s, sn) ? sj_strn(s, sn) : sj_null());
    }
    const sj *u = v ? sj_get(v, "update_id") : nullptr;
    ok = ok && sj_set(o, "update_id", u && sj_as_i64(u, &id) ? sj_i64(id) : sj_null());
    sj_free(v);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

typedef struct {
    int64_t s, ns;
    char *name;
} maj_ent;

static int maj_cmp(const void *a, const void *b)
{
    const maj_ent *x = a, *y = b;
    if (x->s != y->s) return x->s < y->s ? 1 : -1;
    if (x->ns != y->ns) return x->ns < y->ns ? 1 : -1;
    return strcmp(x->name, y->name);
}

sj *st_vigie_maj_history(const char *base_dir, size_t limit)
{
    sj *o = sj_obj(), *list = sj_arr();
    if (!o || !list) {
        sj_free(o);
        sj_free(list);
        return nullptr;
    }
    const char *error = nullptr;
    maj_ent *v = nullptr;
    size_t n = 0, cap = 0, seen = 0;
    bool partial = false, ok = true;
    ge_ds p = {0};
    ge_ds_cat(&p, base_dir);
    ge_ds_cat(&p, "/bin/history");
    int fd = p.oom ? -1 : open(p.s, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    ge_ds_free(&p);
    if (fd < 0 && errno != ENOENT) error = "historique illisible";
    DIR *d = fd >= 0 ? fdopendir(fd) : nullptr;
    if (fd >= 0 && !d) {
        close(fd);
        error = "historique illisible";
    }
    struct dirent *e;
    while (d && ok && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (++seen > ST_VIGIE_MAJ_SCAN) {
            partial = true;
            break;
        }
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            maj_ent *q = realloc(v, cap * sizeof *q);
            if (!q) {
                ok = false;
                break;
            }
            v = q;
        }
        v[n].s = (int64_t)st.st_mtim.tv_sec;
        v[n].ns = st.st_mtim.tv_nsec;
        v[n].name = st_strdup(e->d_name);
        if (!v[n].name) {
            ok = false;
            break;
        }
        n++;
    }
    if (n) qsort(v, n, sizeof *v, maj_cmp);
    for (size_t i = 0; ok && i < n && sj_len(list) < limit; i++) {
        sj *x = maj_entry(dirfd(d), v[i].name, v[i].s);
        if (x) ok = sj_push(list, x);
    }
    if (n > limit) partial = true;
    for (size_t i = 0; i < n; i++) free(v[i].name);
    free(v);
    if (d) closedir(d);
    if (ok) ok = sj_set(o, "entries", list) && sj_set(o, "partial", sj_bool(partial)) &&
                 sj_set(o, "error", error ? sj_str(error) : sj_null());
    else
        sj_free(list);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ==== Groupe « systeme » (suites) : accord aux mises à jour, conservation des journaux ========= */

int st_vigie_creneau_minute(const char *p, size_t n)
{
    static const char *const C[] = {"01:00", "03:00", "05:00"};
    static const int M[] = {60, 180, 300};
    for (size_t k = 0; k < 3; k++)
        if (n == 5 && !memcmp(p, C[k], 5)) return M[k];
    return -1;
}

/* Texte court imprimable (ASCII visible), 1 à max octets. */
static bool visible_ok(const char *p, size_t n, size_t max)
{
    if (!n || n > max) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)p[i] <= 0x20 || (unsigned char)p[i] >= 0x7f) return false;
    return true;
}

static bool one_of(const char *p, size_t n, const char *const *list, size_t nl, char *out, size_t cap)
{
    for (size_t k = 0; k < nl; k++)
        if (strlen(list[k]) == n && !memcmp(p, list[k], n) && n < cap) {
            memcpy(out, p, n);
            out[n] = 0;
            return true;
        }
    return false;
}

static bool patch_maj(st_vigie_settings *n, const sj_member *m, ge_ds *err)
{
    const char *p;
    size_t len;
    const sj *v = m->v;
    if (!strcmp(m->k, "maj_canal")) {
        static const char *const L[] = {"stable", "essai"};
        if (!v || sj_is_null(v) || (sj_as_str(v, &p, &len) && len == 0)) {
            n->maj_canal[0] = 0;
            return true;
        }
        if (sj_as_str(v, &p, &len) && one_of(p, len, L, 2, n->maj_canal, sizeof n->maj_canal)) return true;
        ge_ds_cat(err, "réglage maj_canal : null, \"stable\" ou \"essai\"");
        return false;
    }
    if (!strcmp(m->k, "maj_auto")) {
        static const char *const L[] = {"toutes", "correctifs", "jamais"};
        if (sj_as_str(v, &p, &len) && one_of(p, len, L, 3, n->maj_auto, sizeof n->maj_auto)) return true;
        ge_ds_cat(err, "réglage maj_auto : \"toutes\", \"correctifs\" ou \"jamais\"");
        return false;
    }
    if (!strcmp(m->k, "maj_creneau")) {
        if (!v || sj_is_null(v) || (sj_as_str(v, &p, &len) && len == 0)) {
            n->maj_creneau = -1;
            return true;
        }
        int c = sj_as_str(v, &p, &len) ? st_vigie_creneau_minute(p, len) : -1;
        if (c < 0) {
            ge_ds_cat(err, "réglage maj_creneau : null, \"01:00\", \"03:00\" ou \"05:00\"");
            return false;
        }
        n->maj_creneau = c;
        return true;
    }
    if (!strcmp(m->k, "maj_accord")) {
        if (!v || sj_is_null(v)) {
            n->maj_accord_id = 0;
            n->maj_accord_version[0] = 0;
            n->maj_accord_minute = -1;
            return true;
        }
        int64_t id = 0;
        const sj *c = v->kind == SJ_OBJ ? sj_get(v, "creneau") : nullptr;
        int minute = -1;
        bool good = v->kind == SJ_OBJ && sj_as_i64(sj_get(v, "update_id"), &id) && id > 0 &&
                    sj_as_str(sj_get(v, "version"), &p, &len) && visible_ok(p, len, ST_VIGIE_MAJ_VERSION_MAX);
        if (good && c && !sj_is_null(c)) {
            const char *cp;
            size_t cn;
            minute = sj_as_str(c, &cp, &cn) ? st_vigie_creneau_minute(cp, cn) : -1;
            good = minute >= 0;
        }
        for (size_t i = 0; good && i < v->o.n; i++)
            good = !strcmp(v->o.m[i].k, "update_id") || !strcmp(v->o.m[i].k, "version") || !strcmp(v->o.m[i].k, "creneau");
        if (!good) {
            ge_ds_cat(err, "réglage maj_accord : null ou {\"update_id\": N > 0, \"version\": \"…\", \"creneau\": null ou "
                           "\"01:00\", \"03:00\", \"05:00\"}");
            return false;
        }
        n->maj_accord_id = id;
        memcpy(n->maj_accord_version, p, len);
        n->maj_accord_version[len] = 0;
        n->maj_accord_minute = minute;
        return true;
    }
    if (!strcmp(m->k, "journaux_jours")) {
        uint64_t d;
        if (!sj_as_u64(v, &d) || (d != 0 && (d < ST_VIGIE_JOURNAUX_MIN || d > ST_VIGIE_JOURNAUX_MAX))) {
            st_ds_printf(err, "réglage journaux_jours : 0 (sans limite) ou de %d à %d jours", ST_VIGIE_JOURNAUX_MIN,
                         ST_VIGIE_JOURNAUX_MAX);
            return false;
        }
        n->journaux_jours = (uint32_t)d;
        return true;
    }
    ge_ds_cat(err, "réglage inconnu : ");
    ge_ds_catn(err, m->k, m->kn > 64 ? 64 : m->kn);
    return false;
}

static void sys_why(ge_ds *d, const sj *patch, const st_vigie_settings *n)
{
    if (sj_get(patch, "maj_canal"))
        st_ds_printf(d, "%smises à jour : canal = %s", d->len ? ", " : "", n->maj_canal[0] ? n->maj_canal : "(aucun choix)");
    if (sj_get(patch, "maj_auto")) st_ds_printf(d, "%smises à jour : installation automatique = %s", d->len ? ", " : "", n->maj_auto);
    if (sj_get(patch, "maj_creneau")) {
        if (n->maj_creneau >= 0)
            st_ds_printf(d, "%smises à jour : créneau = %02d:%02d", d->len ? ", " : "", n->maj_creneau / 60, n->maj_creneau % 60);
        else
            st_ds_printf(d, "%smises à jour : créneau = fenêtre du hub", d->len ? ", " : "");
    }
    if (sj_count_key(patch, "maj_accord")) {
        if (!n->maj_accord_id)
            st_ds_printf(d, "%smises à jour : accord retiré", d->len ? ", " : "");
        else if (n->maj_accord_minute >= 0)
            st_ds_printf(d, "%smises à jour : installation de la %s (offre %lld) programmée à %02d:%02d", d->len ? ", " : "",
                         n->maj_accord_version, (long long)n->maj_accord_id, n->maj_accord_minute / 60,
                         n->maj_accord_minute % 60);
        else
            st_ds_printf(d, "%smises à jour : installation de la %s (offre %lld) demandée", d->len ? ", " : "",
                         n->maj_accord_version, (long long)n->maj_accord_id);
    }
    if (sj_get(patch, "journaux_jours")) {
        if (n->journaux_jours)
            st_ds_printf(d, "%sjournaux gardés %u jours", d->len ? ", " : "", (unsigned)n->journaux_jours);
        else
            st_ds_printf(d, "%sjournaux gardés sans limite de durée", d->len ? ", " : "");
    }
}

/* Version « M.m.p[-pré][+build] » : trois nombres, et vrai si une pré-publication suit. */
static bool version3(const char *v, uint64_t x[3], bool *pre)
{
    const char *p = v;
    for (int k = 0; k < 3; k++) {
        if (*p < '0' || *p > '9') return false;
        uint64_t a = 0;
        for (; *p >= '0' && *p <= '9'; p++) {
            if (a > (UINT64_MAX - 9) / 10) return false;
            a = a * 10 + (uint64_t)(*p - '0');
        }
        x[k] = a;
        if (k < 2 && *p++ != '.') return false;
    }
    if (*p && *p != '-' && *p != '+') return false;
    *pre = *p == '-';
    return true;
}

bool st_vigie_maj_decide(const st_vigie_settings *s, int64_t update_id, const char *version, const char *running, int minute,
                         ge_ds *why)
{
    const char *ver = version ? version : "?";
    bool accord = update_id > 0 && s->maj_accord_id == update_id;
    if (accord && s->maj_accord_minute < 0) return true;
    if (!accord) {
        uint64_t a[3], b[3];
        bool pa = false, pb = false, va = version3(ver, a, &pa);
        if (!strcmp(s->maj_canal, "stable") && (!va || pa)) {
            st_ds_printf(why, "la %s est une version d'essai : le canal Stable ne l'installe qu'avec votre accord (« Installer »)", ver);
            return false;
        }
        if (!strcmp(s->maj_auto, "jamais")) {
            st_ds_printf(why, "la %s attend votre accord (installation automatique : jamais)", ver);
            return false;
        }
        if (!strcmp(s->maj_auto, "correctifs")) {
            bool vb = running && version3(running, b, &pb);
            bool fix = va && vb && a[0] == b[0] && a[1] == b[1] && a[2] > b[2];
            if (!fix) {
                st_ds_printf(why, "la %s n'est pas un correctif de la %s : elle attend votre accord (installation automatique : "
                                  "correctifs seulement)",
                             ver, running ? running : "?");
                return false;
            }
        }
    }
    int c = accord ? s->maj_accord_minute : s->maj_creneau;
    if (c >= 0 && !(minute >= c && minute < c + 60)) {
        st_ds_printf(why, "la %s s'installera au créneau de %02d:%02d (heure de la Station), si la fenêtre du hub est ouverte", ver,
                     c / 60, c % 60);
        return false;
    }
    return true;
}

bool st_vigie_maj_consent(void *arg, int64_t update_id, const char *version, const char *running, ge_ds *why)
{
    const st_vigie *v = arg;
    if (!v) return true;
    time_t t = time(nullptr);
    struct tm tm;
    int minute = localtime_r(&t, &tm) ? tm.tm_hour * 60 + tm.tm_min : 0;
    return st_vigie_maj_decide(&v->s, update_id, version, running, minute, why);
}

const char *const ST_VIGIE_JOURNAUX[ST_VIGIE_JOURNAUX_N] = {ST_ETATS_FILE, ST_SETTINGS_JOURNAL, ST_ADVICE_JOURNAL,
                                                            ST_CORRECTION_JOURNAL, ST_FW_JOURNAL_FILE};

/* Instant `at_utc` d'une ligne de journal (premier `"at_utc":"…"`) ; faux s'il est absent ou illisible. */
static bool line_at(const char *p, size_t n, int64_t *ms)
{
    static const char K[] = "\"at_utc\":\"";
    const size_t kn = sizeof K - 1;
    for (size_t i = 0; i + kn <= n; i++) {
        if (memcmp(p + i, K, kn) != 0) continue;
        const char *a = p + i + kn;
        const char *e = memchr(a, '"', n - i - kn);
        int32_t off;
        return e && st_parse_rfc3339(a, (size_t)(e - a), ms, &off);
    }
    return false;
}

size_t st_vigie_journal_filter(const char *in, size_t n, int64_t cutoff_ms, char *out, size_t *removed)
{
    size_t w = 0, rm = 0;
    for (size_t a = 0; a < n;) {
        const char *e = memchr(in + a, '\n', n - a);
        size_t l = e ? (size_t)(e - (in + a)) + 1 : n - a;
        int64_t ms;
        /* ligne entière, datée et plus vieille que la limite : ôtée ; tout le reste est gardé */
        if (e && line_at(in + a, l - 1, &ms) && ms < cutoff_ms) {
            rm++;
        } else {
            memmove(out + w, in + a, l);
            w += l;
        }
        a += l;
    }
    if (removed) *removed = rm;
    return w;
}

#define JOURNAL_READ_MAX ((size_t)64 << 20)

/* Somme des octets datés des sept derniers jours UTC terminés. La première date
 * observée borne la période, pour ne pas diluer un historique encore court. */
static sj *campagne_journaux(const char *dir, int64_t now)
{
    const int64_t jour = 86400000, fin = floor_div(now, jour) * jour;
    int h = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (h < 0) return sj_null();
    int64_t debut = fin;
    uint64_t octets = 0;
    size_t presents = 0;
    bool ok = true;
    for (size_t i = 0; ok && i < ST_VIGIE_JOURNAUX_N; i++) {
        size_t n;
        bool absent;
        char *b = read_at(h, ST_VIGIE_JOURNAUX[i], JOURNAL_READ_MAX, &n, &absent);
        if (!b) {
            /* Chaque journal est créé au premier événement de sa catégorie. */
            ok = absent;
            continue;
        }
        presents++;
        for (size_t a = 0; a < n;) {
            const char *e = memchr(b + a, '\n', n - a);
            int64_t date;
            if (!e || !line_at(b + a, (size_t)(e - (b + a)), &date)) {
                ok = false;
                break;
            }
            size_t apres = (size_t)(e - b) + 1;
            if (date < debut) debut = date;
            if (date >= fin - 7 * jour && date < fin) octets += apres - a;
            a = apres;
        }
        free(b);
    }
    close(h);
    if (!ok || debut >= fin) return sj_null();
    int64_t jours = debut < fin - 7 * jour ? 7 : (fin - debut + jour - 1) / jour;
    sj *o = sj_obj();
    if (o && sj_set(o, "days", sj_i64(jours)) && sj_set(o, "bytes", sj_u64(octets)) &&
        sj_set(o, "available", sj_u64(presents)) && sj_set(o, "total", sj_u64(ST_VIGIE_JOURNAUX_N))) return o;
    sj_free(o);
    return nullptr;
}

static sj *campagne_volume(st_place *p, const char *pipeline, size_t index)
{
    st_place_volume v;
    if (!st_place_prevision(p, pipeline, index, &v)) return sj_null();
    sj *o = sj_obj();
    if (o && sj_set(o, "volume", sj_u64(v.disque)) && sj_set(o, "system", sj_bool(v.systeme)) &&
        sj_set(o, "free", sj_u64(v.libre)) && sj_set(o, "reserve", sj_u64(v.reserve)) &&
        sj_set(o, "committed", sj_u64(v.engage)) && sj_set(o, "active", sj_bool(v.actif)) &&
        sj_set(o, "push", sj_bool(v.depot))) return o;
    sj_free(o);
    return nullptr;
}

bool st_vigie_campagne(sj *liste, st_place *place, const char *dir, int64_t now_ms)
{
    sj *v = sj_get_mut(liste, "recordings");
    if (!v || v->kind != SJ_ARR) return false;
    for (size_t i = 0; i < v->a.n; i++) {
        sj *s = v->a.v[i];
        const char *pipeline;
        size_t n;
        uint64_t index;
        if (!sj_as_str(sj_get(s, "pipeline"), &pipeline, &n) || !sj_as_u64(sj_get(s, "index"), &index) ||
            !sj_set(s, "storage", campagne_volume(place, pipeline, (size_t)index))) return false;
    }
    sj *o = sj_obj();
    if (!o || !sj_set(o, "now_ms", sj_i64(now_ms)) || !sj_set(o, "storage", campagne_volume(place, nullptr, 0)) ||
        !sj_set(o, "logs", campagne_journaux(dir, now_ms))) {
        sj_free(o);
        return false;
    }
    return sj_set(liste, "campaign", o);
}

bool st_vigie_journaux_purge(const char *dir, uint32_t days, int64_t now_ms, size_t *removed)
{
    if (removed) *removed = 0;
    if (!days) return true;
    int h = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (h < 0) return errno == ENOENT;
    bool all = true;
    int64_t cutoff = now_ms - (int64_t)days * 86400000;
    for (size_t k = 0; k < ST_VIGIE_JOURNAUX_N; k++) {
        const char *name = ST_VIGIE_JOURNAUX[k];
        size_t n;
        bool absent;
        char *b = read_at(h, name, JOURNAL_READ_MAX, &n, &absent);
        if (!b) {
            if (!absent) all = false;
            continue;
        }
        size_t rm = 0, w = st_vigie_journal_filter(b, n, cutoff, b, &rm);
        if (rm) {
            struct stat st;
            mode_t mode = fstatat(h, name, &st, AT_SYMLINK_NOFOLLOW) == 0 ? (st.st_mode & 0777) : 0644;
            char tmp[300];
            int tw = snprintf(tmp, sizeof tmp, ".%s.purge.tmp", name);
            bool ok = tw > 0 && (size_t)tw < sizeof tmp;
            if (ok) {
                (void)unlinkat(h, tmp, 0);
                int fd = openat(h, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
                ok = fd >= 0;
                if (ok) ok = fchmod(fd, mode) == 0 && write_all(fd, b, w) && fsync(fd) == 0;
                if (fd >= 0) ok = close(fd) == 0 && ok;
                ok = ok && renameat(h, tmp, h, name) == 0;
                if (!ok) (void)unlinkat(h, tmp, 0);
            }
            if (ok && removed) *removed += rm;
            all = all && ok;
        }
        free(b);
    }
    close(h);
    return all;
}

/* ==== Vigie, groupe « état » : rovers du caster local, historique de la référence ============== */

/* Identifiant masqué d'un rover : 4 chiffres hexadécimaux d'un hachage FNV-1a de son adresse avec
 * un sel tiré au démarrage (jamais écrit) : stable pendant la session, sans révéler l'adresse. */
static void rover_id(uint64_t salt, const char *peer, char out[5])
{
    uint32_t h = 2166136261u;
    for (int k = 0; k < 8; k++) {
        h ^= (uint8_t)(salt >> (8 * k));
        h *= 16777619u;
    }
    for (const char *p = peer ? peer : ""; *p; p++) {
        h ^= (uint8_t)*p;
        h *= 16777619u;
    }
    snprintf(out, 5, "%04X", (unsigned)((h ^ (h >> 16)) & 0xffffu));
}

static const char *gga_solution(int q)
{
    switch (q) {
    case 0: return "none";
    case 1: return "single";
    case 2: return "dgnss";
    case 4: return "fixed";
    case 5: return "float";
    default: return "other";
    }
}

/* Distance à vol d'oiseau (sphère de 6371 km), en km. */
static double haversine_km(double la1, double lo1, double la2, double lo2)
{
    const double r = 3.14159265358979323846 / 180.0;
    double dla = (la2 - la1) * r, dlo = (lo2 - lo1) * r;
    double a = sin(dla / 2) * sin(dla / 2) + cos(la1 * r) * cos(la2 * r) * sin(dlo / 2) * sin(dlo / 2);
    if (a > 1.0) a = 1.0;
    return 2.0 * 6371.0 * asin(sqrt(a));
}

sj *st_vigie_rover(const st_vigie_rover_in *r, uint64_t salt, int64_t now_ms)
{
    char id[5];
    rover_id(salt, r->peer, id);
    st_gga g;
    bool lu = r->gga && st_rover_gga_parse(r->gga, r->gga_n, &g);
    /* Le champ 13 est facultatif. Il décrit la correction vue par le rover
     * à la date de la GGA, indépendamment de notre dernière écriture. */
    const char *champ = nullptr;
    size_t taille = 0;
    double age = 0;
    bool age_lu = lu && st_gga_field(r->gga, r->gga_n, 13, &champ, &taille) && st_gga_num(champ, taille, &age);
    bool dist = lu && g.has_pos && r->has_base && g.quality > 0;
    double km = dist ? round(haversine_km(r->base_lat, r->base_lon, g.lat, g.lon) * 10.0) / 10.0 : 0.0;
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "chain", sj_str(r->pipeline ? r->pipeline : "")) &&
              sj_set(o, "mountpoint", sj_str(r->mountpoint ? r->mountpoint : "")) && sj_set(o, "id", sj_str(id)) &&
              sj_set(o, "since_ms", r->since_ms > 0 ? sj_i64(r->since_ms) : sj_null()) &&
              sj_set(o, "solution", lu ? sj_str(gga_solution(g.quality)) : sj_null()) &&
              sj_set(o, "quality", lu ? sj_i64(g.quality) : sj_null()) &&
              sj_set(o, "dist_km", dist ? sj_f64(km) : sj_null()) &&
              sj_set(o, "observation_age_ms", r->wrote_obs ? sj_u64(r->obs_age_ms) : sj_null()) &&
              sj_set(o, "differential_age_s", age_lu ? sj_f64(age) : sj_null()) &&
              sj_set(o, "gga_age_s", lu && r->gga_ms > 0 && now_ms >= r->gga_ms ? sj_i64((now_ms - r->gga_ms) / 1000) : sj_null());
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* Valeur d'une entrée de l'historique de la référence (la même position, le même repère…). */
static bool ref_same(const sj *a, const sj *b)
{
    static const char *const k[] = {"llh", "frame", "origin", "antenna_height_m"};
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) {
        const sj *x = sj_get(a, k[i]), *y = sj_get(b, k[i]);
        if (!x && !y) continue;
        if (!x || !y || !sj_eq(x, y)) return false;
    }
    return true;
}

static bool ref_chain_is(const sj *o, const char *chain)
{
    const char *c;
    size_t cn;
    return chain && sj_as_str(sj_get(o, "chain"), &c, &cn) && cn == strlen(chain) && memcmp(c, chain, cn) == 0;
}

/* Lignes lisibles du fichier (objets avec `t` entier et `chain` texte), dans l'ordre (sj_write
 * range les clés : `t` n'est pas forcément en tête). */
static sj *refs_lines(const char *buf, size_t n)
{
    sj *a = sj_arr();
    size_t i = 0;
    while (a && i < n) {
        const char *e = memchr(buf + i, '\n', n - i);
        size_t ln = e ? (size_t)(e - (buf + i)) : n - i;
        int64_t t;
        if (ln) {
            sj *o = sj_parse(buf + i, ln);
            const char *c;
            size_t cn;
            if (o && o->kind == SJ_OBJ && sj_as_i64(sj_get(o, "t"), &t) && sj_as_str(sj_get(o, "chain"), &c, &cn) &&
                cn) {
                if (!sj_push(a, o)) {
                    sj_free(a);
                    return nullptr;
                }
            } else {
                sj_free(o);
            }
        }
        i += ln + 1;
    }
    return a;
}

/* Ligne de l'historique tirée de la position déclarée d'une chaîne (`GET /api/position` en
 * précis), `t` donné (null : pas encore relevée) ; nullptr si la chaîne n'a rien de déclaré. */
static sj *ref_line_of(const sj *p, sj *t)
{
    bool declared = false;
    const char *id;
    size_t idn;
    if (!sj_as_bool(sj_get(p, "declared"), &declared) || !declared || !sj_as_str(sj_get(p, "id"), &id, &idn) ||
        !sj_get(p, "llh")) {
        sj_free(t);
        return nullptr;
    }
    sj *line = sj_obj();
    bool ok = line && sj_set(line, "t", t) && sj_set(line, "chain", sj_strn(id, idn));
    if (!line) sj_free(t);
    static const char *const keys[] = {"llh", "frame", "origin", "antenna_height_m"};
    for (size_t k = 0; ok && k < sizeof keys / sizeof *keys; k++) {
        const sj *v = sj_get(p, keys[k]);
        ok = sj_set(line, keys[k], v ? sj_clone(v) : sj_null());
    }
    if (!ok) {
        sj_free(line);
        return nullptr;
    }
    return line;
}

/* Dernière ligne de la chaîne de `line` dans `all` (empruntée), nullptr si aucune. */
static const sj *ref_last(const sj *all, const sj *line)
{
    const sj *last = nullptr, *c = sj_get(line, "chain");
    for (size_t k = 0; k < sj_len(all); k++)
        if (sj_eq(sj_get(sj_at(all, k), "chain"), c)) last = sj_at(all, k);
    return last;
}

sj *st_vigie_refs_parse(const char *buf, size_t n, const char *chain, bool precise, const sj *view)
{
    sj *all = refs_lines(buf, n), *out = sj_arr();
    bool ok = all && out;
    /* référence déclarée en service mais pas encore relevée (moins de 5 min de marche) : en tête,
     * sans date */
    const sj *pipes = sj_get(view, "pipelines");
    for (size_t i = 0; ok && i < sj_len(pipes); i++) {
        sj *line = ref_line_of(sj_at(pipes, i), sj_null());
        if (!line) continue;
        const sj *last = ref_last(all, line);
        if (last && ref_same(last, line)) {
            sj_free(line);
            continue;
        }
        ok = sj_push(all, line);
    }
    for (size_t k = sj_len(all); ok && k-- > 0;) {
        const sj *o = sj_at(all, k);
        if (chain && !ref_chain_is(o, chain)) continue;
        /* en service : la dernière ligne de sa chaîne (aucune ligne plus récente de la même chaîne) */
        const sj *oc = sj_get(o, "chain");
        bool current = true;
        for (size_t j = k + 1; j < sj_len(all) && current; j++)
            if (sj_eq(sj_get(sj_at(all, j), "chain"), oc)) current = false;
        sj *x = sj_obj();
        static const char *const keys[] = {"t", "chain", "frame", "origin", "antenna_height_m"};
        for (size_t i = 0; x && i < sizeof keys / sizeof *keys; i++) {
            const sj *v = sj_get(o, keys[i]);
            if (!sj_set(x, keys[i], v ? sj_clone(v) : sj_null())) {
                sj_free(x);
                x = nullptr;
            }
        }
        const sj *llh = sj_get(o, "llh");
        ok = x && sj_set(x, "llh", precise && llh ? sj_clone(llh) : sj_null()) && sj_set(x, "current", sj_bool(current));
        if (ok)
            ok = sj_push(out, x);
        else
            sj_free(x);
    }
    sj_free(all);
    if (!ok) {
        sj_free(out);
        return nullptr;
    }
    sj *r = sj_obj();
    if (!r || !sj_set(r, "entries", out)) {
        sj_free(r);
        return nullptr;
    }
    return r;
}

static char *refs_read(const char *dir, size_t *n)
{
    char p[4096];
    snprintf(p, sizeof p, "%s/%s", dir, ST_VIGIE_REFS_FILE);
    int fd = open(p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    *n = 0;
    if (fd < 0) return nullptr;
    char *b = malloc(ST_VIGIE_REFS_MAX_BYTES + 1);
    size_t got = 0;
    while (b && got < ST_VIGIE_REFS_MAX_BYTES) {
        ssize_t r = read(fd, b + got, ST_VIGIE_REFS_MAX_BYTES - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (b) b[got] = 0;
    *n = got;
    return b;
}

sj *st_vigie_refs(const char *dir, const char *chain, bool precise, const sj *view)
{
    size_t n;
    char *b = refs_read(dir, &n);
    sj *r = st_vigie_refs_parse(b ? b : "", n, chain, precise, view);
    free(b);
    return r;
}

bool st_vigie_refs_note(const char *dir, const sj *view, int64_t now_ms)
{
    size_t n;
    char *b = refs_read(dir, &n);
    sj *all = refs_lines(b ? b : "", n);
    free(b);
    if (!all) return false;
    bool changed = false, ok = true;
    const sj *pipes = sj_get(view, "pipelines");
    for (size_t i = 0; ok && i < sj_len(pipes); i++) {
        sj *line = ref_line_of(sj_at(pipes, i), sj_i64(now_ms));
        if (!line) continue;
        const sj *last = ref_last(all, line);
        if (!last || !ref_same(last, line)) {
            ok = sj_push(all, line);
            changed = true;
        } else {
            sj_free(line);
        }
    }
    if (ok && changed) {
        /* au plus ST_VIGIE_REFS_KEEP lignes : les plus anciennes partent */
        size_t from = sj_len(all) > ST_VIGIE_REFS_KEEP ? sj_len(all) - ST_VIGIE_REFS_KEEP : 0;
        ge_ds d = {0};
        for (size_t k = from; k < sj_len(all); k++) {
            sj_write(&d, sj_at(all, k));
            ge_ds_ch(&d, '\n');
        }
        char p[4096], tmp[4200];
        snprintf(p, sizeof p, "%s/%s", dir, ST_VIGIE_REFS_FILE);
        snprintf(tmp, sizeof tmp, "%s.tmp", p);
        int fd = d.oom ? -1 : open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
        ok = fd >= 0 && write_all(fd, d.s ? d.s : "", d.len);
        if (fd >= 0 && close(fd) != 0) ok = false;
        ok = ok && rename(tmp, p) == 0;
        if (!ok && fd >= 0) unlink(tmp);
        ge_ds_free(&d);
    }
    sj_free(all);
    return ok;
}
