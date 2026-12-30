/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/advice.rs (voir st_advice.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_advice.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "station/st_etats.h"
#include "station/st_valid.h"
#include "st_util.h"

void st_patch_free(st_patch *p)
{
    free(p->types);
    free(p->value);
    *p = (st_patch){0};
}

/* ---- serde : Patch (étiquette interne `op`, deny_unknown_fields) -------------------------- */
/* Identifiant de variante (chaîne seulement : `deserialize_identifier` de serde_json::Value) :
 * 0 DropTypes, 1 GlonassBiases, -1 refusé. */
static int variant(const sj *v)
{
    const char *s;
    size_t n;
    if (sj_as_str(v, &s, &n)) {
        if (n == 10 && !memcmp(s, "drop_types", 10)) return 0;
        if (n == 14 && !memcmp(s, "glonass_biases", 14)) return 1;
        return -1;
    }
    return -1;
}

static bool types_of(const sj *v, st_patch *out)
{
    if (!v || v->kind != SJ_ARR) return false;
    out->types = malloc((v->a.n ? v->a.n : 1) * sizeof *out->types);
    if (!out->types) return false;
    for (size_t i = 0; i < v->a.n; i++) {
        const sj *x = v->a.v[i];
        if (x->kind != SJ_U64 || x->u > 65535) return false;
        out->types[i] = (uint16_t)x->u;
    }
    out->n = v->a.n;
    return true;
}

static bool value_of(const sj *v, st_patch *out)
{
    const char *s;
    size_t n;
    if (!v || !sj_as_str(v, &s, &n)) return false;
    out->value = st_strndup(s, n);
    return out->value != nullptr;
}

bool st_patch_from_json(const sj *v, st_patch *out)
{
    *out = (st_patch){0};
    bool ok = false;
    if (v && v->kind == SJ_OBJ) {
        const sj *tag = sj_get(v, "op");
        int k = tag ? variant(tag) : -1;
        if (k >= 0) {
            const char *field = k == 0 ? "types" : "value";
            ok = true;
            for (size_t i = 0; i < v->o.n; i++) {
                const char *key = v->o.m[i].k;
                size_t kn = v->o.m[i].kn;
                if (!(kn == 2 && !memcmp(key, "op", 2)) && !(kn == strlen(field) && !memcmp(key, field, kn))) ok = false;
            }
            const sj *f = sj_get(v, field);
            if (ok) {
                out->glonass = k == 1;
                ok = k == 0 ? types_of(f, out) : value_of(f, out);
            }
        }
    } else if (v && v->kind == SJ_ARR) {
        /* Forme en séquence : [étiquette, champ]. */
        int k = v->a.n ? variant(v->a.v[0]) : -1;
        if (k >= 0 && v->a.n == 2) {
            out->glonass = k == 1;
            ok = k == 0 ? types_of(v->a.v[1], out) : value_of(v->a.v[1], out);
        }
    }
    if (!ok) st_patch_free(out);
    return ok;
}

sj *st_patch_to_json(const st_patch *p)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    bool ok = sj_set(o, "op", sj_str(p->glonass ? "glonass_biases" : "drop_types"));
    if (p->glonass) {
        ok = ok && sj_set(o, "value", sj_str(p->value ? p->value : ""));
    } else {
        sj *a = sj_arr();
        for (size_t i = 0; a && i < p->n; i++)
            if (!sj_push(a, sj_u64(p->types[i]))) {
                sj_free(a);
                a = nullptr;
            }
        ok = ok && a && sj_set(o, "types", a);
    }
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

bool st_advice_find_patch(const sj *advice, const char *code, st_patch *out)
{
    *out = (st_patch){0};
    const sj *f = sj_get(advice, "findings");
    if (!f || f->kind != SJ_ARR) return false;
    size_t cn = strlen(code);
    for (size_t i = 0; i < f->a.n; i++) {
        const char *s;
        size_t n;
        if (sj_as_str(sj_get(f->a.v[i], "code"), &s, &n) && n == cn && !memcmp(s, code, n))
            return st_patch_from_json(sj_get(f->a.v[i], "station_patch"), out);
    }
    return false;
}

bool st_patch_check(const st_patch *p, ge_ds *err)
{
    if (!p->glonass) {
        if (p->n == 0 || p->n > 32) {
            ge_ds_cat(err, "drop_types : 1 à 32 types");
            return false;
        }
        for (size_t i = 0; i < p->n; i++) {
            uint16_t t = p->types[i];
            if (t < 1001 || t > 1299 || t == 1005 || t == 1006 || t == 1033) {
                st_ds_printf(err, "drop_types : type %u refusé", (unsigned)t);
                return false;
            }
        }
        return true;
    }
    if (!p->value || strcmp(p->value, "aligned")) {
        ge_ds_cat(err, "glonass_biases : seule la valeur « aligned » est reconnue");
        return false;
    }
    return true;
}

void st_patch_describe(ge_ds *d, const st_patch *p, const char *mountpoint)
{
    if (p->glonass) {
        ge_ds_cat(d, "émettre la 1230 « alignés, biais nuls » (glonass_biases = \"aligned\")");
        return;
    }
    ge_ds_cat(d, "retirer ");
    for (size_t i = 0; i < p->n; i++) st_ds_printf(d, "%s%u", i ? ", " : "", (unsigned)p->types[i]);
    st_ds_printf(d, " de la sortie vers %s", mountpoint);
}

/* ---- apply -------------------------------------------------------------------------------- */
st_te *st_te_pipeline(st_te *pipes, const char *id)
{
    for (size_t i = 0; i < pipes->n; i++)
        if (st_te_str_eq(st_te_get(pipes->el[i], "id"), id)) return pipes->el[i];
    return nullptr;
}

static int fail(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return err->oom ? -2 : -1;
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

int st_advice_apply(st_te_doc *doc, const char *pipeline, const char *mountpoint, const st_patch *p, ge_ds *what,
                    ge_ds *err)
{
    if (!st_patch_check(p, err)) return err->oom ? -2 : -1;
    st_te *pipes = st_te_get(doc->root, "pipeline");
    if (!pipes || pipes->kind != ST_TE_AOT) return fail(err, "station.toml : pas de table [[pipeline]]");
    st_te *t = st_te_pipeline(pipes, pipeline);
    if (!t) {
        st_ds_printf(err, "station.toml : chaîne %s introuvable", pipeline);
        return err->oom ? -2 : -1;
    }
    if (!p->glonass) {
        st_te *outs = st_te_get(t, "output");
        if (!outs || outs->kind != ST_TE_AOT) {
            st_ds_printf(err, "chaîne %s : aucune sortie", pipeline);
            return err->oom ? -2 : -1;
        }
        size_t n = 0;
        for (size_t i = 0; i < outs->n; i++) {
            st_te *o = outs->el[i];
            if (!st_te_str_eq(st_te_get(o, "kind"), "ntrip") || !st_te_str_eq(st_te_get(o, "mountpoint"), mountpoint))
                continue;
            st_te *old = st_te_get(o, "drop_types");
            size_t cap = p->n + (old && old->kind == ST_TE_ARR ? old->n : 0);
            int64_t *all = malloc((cap ? cap : 1) * sizeof *all);
            if (!all) return -2;
            size_t na = 0;
            if (old && old->kind == ST_TE_ARR)
                for (size_t k = 0; k < old->n; k++)
                    if (old->el[k]->kind == ST_TE_INT) all[na++] = old->el[k]->i;
            for (size_t k = 0; k < p->n; k++) all[na++] = p->types[k];
            qsort(all, na, sizeof *all, cmp_i64);
            size_t m = 0;
            for (size_t k = 0; k < na; k++)
                if (!m || all[m - 1] != all[k]) all[m++] = all[k];
            st_te *arr = st_te_arr();
            bool ok = arr != nullptr;
            for (size_t k = 0; ok && k < m; k++) ok = st_te_push(arr, st_te_int(all[k]));
            free(all);
            if (!ok) {
                st_te_free(arr);
                return -2;
            }
            if (!st_te_insert(o, "drop_types", arr)) return -2;
            n++;
        }
        if (!n) {
            st_ds_printf(err, "chaîne %s : aucune sortie NTRIP vers le point de montage %s", pipeline, mountpoint);
            return err->oom ? -2 : -1;
        }
    } else {
        if (!st_te_get(t, "station") && !st_te_insert(t, "station", st_te_table())) return -2;
        st_te *st = st_te_get(t, "station");
        if (!st_te_is_table_like(st)) {
            st_ds_printf(err, "chaîne %s : [pipeline.station] illisible", pipeline);
            return err->oom ? -2 : -1;
        }
        if (!st_te_insert(st, "glonass_biases", st_te_str(p->value, strlen(p->value)))) return -2;
    }
    st_patch_describe(what, p, mountpoint);
    return what->oom ? -2 : 0;
}

/* `{}` d'un chemin (UTF-8 supposé). */
int st_advice_rewrite_config(const char *path, st_mode edition_mode, const char *pipeline, const char *mountpoint,
                             const st_patch *p, ge_ds *backup, ge_ds *err)
{
    st_snapshot s;
    int r = st_snapshot_open(&s, path);
    if (r) {
        st_snapshot_err(err, r);
        return err->oom ? -2 : -1;
    }
    st_te_doc doc = {0};
    ge_ds nw = {0}, what = {0};
    st_config cfg;
    bool have_cfg = false;
    int ret;
    r = st_te_parse(s.text.s ? s.text.s : "", s.text.len, &doc);
    if (r) {
        if (r < 0) {
            ret = -2;
            goto out;
        }
        st_ds_printf(err, "%s : TOML illisible", path);
        ret = err->oom ? -2 : -1;
        goto out;
    }
    ret = st_advice_apply(&doc, pipeline, mountpoint, p, &what, err);
    if (ret) goto out;
    if (!st_te_display(&doc, &nw)) {
        ret = -2;
        goto out;
    }
    if (!st_config_parse(nw.s, nw.len, &cfg)) {
        ret = fail(err, "configuration modifiée illisible");
        goto out;
    }
    have_cfg = true;
    ge_ds ve = {0};
    st_valid v = st_config_validate(&cfg, edition_mode, &ve);
    ge_ds_free(&ve);
    if (v == ST_VALID_TRANCHE2) {
        ret = -3;
        goto out;
    }
    if (v != ST_VALID_OK) {
        ret = fail(err, "configuration modifiée refusée");
        goto out;
    }
    const st_pipeline *pp = nullptr;
    for (size_t i = 0; i < cfg.n_pipelines && !pp; i++)
        if (!strcmp(cfg.pipelines[i].id, pipeline)) pp = &cfg.pipelines[i];
    if (!pp) {
        ret = fail(err, "chaîne disparue");
        goto out;
    }
    bool applied = false;
    if (!p->glonass) {
        for (size_t i = 0; i < pp->n_outputs && !applied; i++) {
            const st_output *o = &pp->outputs[i];
            if (o->kind != ST_OUT_NTRIP || !o->mountpoint || strcmp(o->mountpoint, mountpoint)) continue;
            bool all = true;
            for (size_t k = 0; k < p->n && all; k++) {
                bool has = false;
                for (size_t j = 0; j < o->n_drop && !has; j++) has = o->drop_types[j] == p->types[k];
                all = has;
            }
            applied = all;
        }
    } else {
        applied = pp->has_station && pp->station.glonass_aligned;
    }
    if (!applied) {
        ret = fail(err, "configuration modifiée : réglage absent à la relecture");
        goto out;
    }
    r = st_snapshot_commit(&s, nw.s, nw.len, "conseil", backup);
    if (r) {
        st_snapshot_err(err, r);
        ret = err->oom ? -2 : -1;
        goto out;
    }
    ret = 0;
out:
    if (have_cfg) st_config_free(&cfg);
    ge_ds_free(&nw);
    ge_ds_free(&what);
    st_te_doc_free(&doc);
    st_snapshot_close(&s);
    return ret;
}

/* ---- journal ------------------------------------------------------------------------------ */
sj *st_json_file_name(const char *path)
{
    size_t n = strlen(path);
    for (;;) {
        while (n && path[n - 1] == '/') n--;
        if (n >= 2 && path[n - 1] == '.' && path[n - 2] == '/') {
            n -= 2;
            continue;
        }
        break;
    }
    size_t b = n;
    while (b && path[b - 1] != '/') b--;
    size_t len = n - b;
    if (!len || (len == 1 && path[b] == '.') || (len == 2 && path[b] == '.' && path[b + 1] == '.')) return sj_null();
    return sj_strn(path + b, len);
}

void st_at_utc(ge_ds *d, int64_t at_utc_s)
{
    if (at_utc_s < 0) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        at_utc_s = (int64_t)ts.tv_sec;
    }
    size_t from = d->len;
    st_rfc3339(d, at_utc_s, 0);
    if (d->len >= from + 6) d->len -= 6;
    ge_ds_ch(d, 'Z');
}

void st_journal_append(const char *base, const char *file, const sj *line)
{
    ge_ds t = {0}, p = {0};
    /* Réserver un séparateur en cas de coupure pendant l'écriture précédente.
     * La ligne et son éventuel séparateur partent ensemble en O_APPEND. */
    ge_ds_ch(&t, '\n');
    sj_write(&t, line);
    ge_ds_ch(&t, '\n');
    ge_ds_cat(&p, base);
    if (p.len && p.s[p.len - 1] != '/') ge_ds_ch(&p, '/');
    ge_ds_cat(&p, file);
    int fd = -1;
    if (!p.oom && !t.oom) {
        int flags = O_CREAT | O_APPEND | O_CLOEXEC;
        fd = open(p.s, O_RDWR | flags, 0666);
        /* Journal en écriture seule : séparer par précaution si la fin est illisible. */
        if (fd < 0 && errno == EACCES) fd = open(p.s, O_WRONLY | flags, 0666);
    }
    if (fd >= 0) {
        off_t end = lseek(fd, 0, SEEK_END);
        size_t pos = end == 0 ? 1 : 0;
        if (end > 0) {
            char last;
            ssize_t r;
            do r = pread(fd, &last, 1, end - 1);
            while (r < 0 && errno == EINTR);
            if (r == 1 && last == '\n') pos = 1;
        }
        while (pos < t.len) {
            ssize_t w = write(fd, t.s + pos, t.len - pos);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) break;
            pos += (size_t)w;
        }
        close(fd);
    }
    ge_ds_free(&t);
    ge_ds_free(&p);
}

void st_advice_journal_at(const char *base, const char *pipeline, const char *code, const st_patch *p,
                          const char *what, const char *backup, int64_t at_utc_s)
{
    sj *line = sj_obj();
    if (!line) return;
    ge_ds at = {0};
    st_at_utc(&at, at_utc_s);
    (void)sj_set(line, "at_utc", sj_strn(at.s ? at.s : "", at.len));
    ge_ds_free(&at);
    (void)sj_set(line, "pipeline", sj_str(pipeline));
    (void)sj_set(line, "code", sj_str(code));
    sj *pj = st_patch_to_json(p);
    (void)sj_set(line, "patch", pj ? pj : sj_null());
    (void)sj_set(line, "what", sj_str(what));
    (void)sj_set(line, "backup", st_json_file_name(backup));
    st_journal_append(base, ST_ADVICE_JOURNAL, line);
    sj_free(line);
}

void st_advice_journal(const char *base, const char *pipeline, const char *code, const st_patch *p, const char *what,
                       const char *backup)
{
    st_advice_journal_at(base, pipeline, code, p, what, backup, -1);
}
