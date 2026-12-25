/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/correction_intent.rs (voir st_intent.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_intent.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/rand.h>
#include <openssl/sha.h>

#include "station/st_correction.h"
#include "station/st_url.h"
#include "st_util.h"

#define I_LIMIT (16u * 1024u)
#define RETENTION_MS ((int64_t)(24 * 60 - 5) * 60 * 1000)

void st_digest_hex(const void *p, size_t n, char out[65])
{
    unsigned char md[SHA256_DIGEST_LENGTH];
    SHA256(p, n, md);
    for (int i = 0; i < SHA256_DIGEST_LENGTH; i++) snprintf(out + 2 * i, 3, "%02x", md[i]);
}

static bool hexc(char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f'); }

static bool uuid_hyph(const char *s)
{
    for (int i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return false;
        } else if (!hexc(s[i])) {
            return false;
        }
    }
    return true;
}

bool st_uuid_parse_ok(const char *s, size_t n)
{
    if (n == 32) {
        for (size_t i = 0; i < 32; i++)
            if (!hexc(s[i])) return false;
        return true;
    }
    if (n == 36) return uuid_hyph(s);
    if (n == 38 && s[0] == '{' && s[37] == '}') return uuid_hyph(s + 1);
    if (n == 45) {
        static const char p[] = "urn:uuid:";
        for (int i = 0; i < 9; i++) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            if (c != p[i]) return false;
        }
        return uuid_hyph(s + 9);
    }
    return false;
}

void st_intent_free(st_intent *a)
{
    free(a->key);
    free(a->pipeline);
    free(a->hub);
    free(a->instance);
    free(a->mountpoint);
    free(a->config_sha256);
    sj_free(a->body);
    *a = (st_intent){0};
}

bool st_intent_clone(st_intent *d, const st_intent *s)
{
    *d = *s;
    d->key = st_strdup(s->key);
    d->pipeline = st_strdup(s->pipeline);
    d->hub = st_strdup(s->hub);
    d->instance = st_strdup(s->instance);
    d->mountpoint = st_strdup(s->mountpoint);
    d->config_sha256 = st_strdup(s->config_sha256);
    d->body = s->body ? sj_clone(s->body) : sj_null();
    if (!d->key || !d->pipeline || !d->hub || !d->instance || !d->mountpoint || !d->config_sha256 || !d->body) {
        st_intent_free(d);
        return false;
    }
    return true;
}

static void irec_free(st_irecord *r)
{
    st_intent_free(&r->intent);
    sj_free(r->ack);
    *r = (st_irecord){0};
}

static bool irec_clone(st_irecord *d, const st_irecord *s)
{
    *d = (st_irecord){0};
    if (!st_intent_clone(&d->intent, &s->intent)) return false;
    d->phase = s->phase;
    if (s->ack && !(d->ack = sj_clone(s->ack))) {
        irec_free(d);
        return false;
    }
    return true;
}

static int ierr(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return err->oom ? -2 : -1;
}

static int ioerr(ge_ds *err, int e)
{
    st_ds_printf(err, "%s (os error %d)", strerror(e), e);
    return ST_I_IO;
}

static bool str_is(const sj *v, const char *s)
{
    const char *p;
    size_t n;
    return sj_as_str(v, &p, &n) && n == strlen(s) && !memcmp(p, s, n);
}

bool st_intent_validate(const st_intent *a, ge_ds *err)
{
    if (!st_uuid_parse_ok(a->key, strlen(a->key))) {
        ge_ds_cat(err, "clé d'opération invalide");
        return false;
    }
    bool tls;
    ge_ds norm = {0};
    int r = st_hub_check_url(a->hub, strlen(a->hub), &tls, &norm, err);
    ge_ds_free(&norm);
    if (r) return false;
    size_t pl = strlen(a->pipeline), il = strlen(a->instance), ml = strlen(a->mountpoint);
    bool bad = !pl || pl > 1024 || !il || il > 128 || !ml || ml > 128 || a->source_generation < 0 ||
               a->reference_generation < 0 || a->created_ms < 0 || strlen(a->config_sha256) != 64;
    for (const char *p = a->config_sha256; !bad && *p; p++) bad = !hexc(*p);
    double sum = 0;
    for (int k = 0; k < 3; k++) {
        if (!isfinite(a->delta[k])) bad = true;
        sum += a->delta[k] * a->delta[k];
    }
    if (!bad && sqrt(sum) > ST_MAX_DELTA_M) bad = true;
    int64_t erg;
    if (!bad && (!str_is(sj_get(a->body, "mountpoint"), a->mountpoint) ||
                 !sj_as_i64(sj_get(a->body, "expected_reference_generation"), &erg) || erg != a->reference_generation))
        bad = true;
    if (bad) {
        ge_ds_cat(err, "intention de correction invalide");
        return false;
    }
    return true;
}

bool st_intent_check_resume(const st_intent *a, const st_intent *p, int64_t now, ge_ds *err)
{
    bool bad = strcmp(a->hub, p->hub) || strcmp(a->instance, p->instance) || strcmp(a->pipeline, p->pipeline) ||
               strcmp(a->mountpoint, p->mountpoint) || strcmp(a->config_sha256, p->config_sha256) ||
               a->source_generation != p->source_generation || a->reference_generation != p->reference_generation;
    for (int k = 0; k < 3; k++)
        if (a->delta[k] != p->delta[k]) bad = true;
    int64_t age;
    if (ckd_sub(&age, now, a->created_ms) || age < 0 || age >= RETENTION_MS) bad = true;
    if (bad) {
        ge_ds_cat(err, "déclaration en attente : contexte changé ou délai dépassé, réconciliation manuelle nécessaire");
        return false;
    }
    return true;
}

static void body_digest(const sj *body, char out[65])
{
    ge_ds t = {0};
    sj_write(&t, body);
    st_digest_hex(t.s ? t.s : "", t.len, out);
    ge_ds_free(&t);
}

void st_intent_lookup_path(ge_ds *d, const st_intent *a, const char *lookup)
{
    char h[65];
    body_digest(a->body, h);
    st_ds_printf(d, "/api/v1/station/operations/%s?kind=reference_change&body_sha256=%s&lookup_id=%s", a->key, h,
                 lookup);
}

sj *st_intent_check_lookup(const st_intent *a, const sj *reply, const char *lookup, int64_t now, ge_ds *err)
{
    if (!st_check_observation_age(reply, now, err)) return nullptr;
    const char *s;
    size_t n;
    if (!sj_as_str(sj_get(reply, "observed_at_utc"), &s, &n)) {
        ge_ds_cat(err, "réponse du hub : observed_at_utc absent ou non textuel");
        return nullptr;
    }
    int64_t ms;
    int32_t off;
    if (!st_parse_rfc3339(s, n, &ms, &off)) {
        ge_ds_cat(err, "date d'observation invalide");
        return nullptr;
    }
    int64_t age;
    if (ckd_sub(&age, now, ms) || age < 0 || age > 30000) {
        ge_ds_cat(err, "consultation d'opération périmée");
        return nullptr;
    }
    char h[65];
    body_digest(a->body, h);
    int64_t sg, rg;
    uint64_t sc;
    bool ok = str_is(sj_get(reply, "key"), a->key) && str_is(sj_get(reply, "kind"), "reference_change") &&
              str_is(sj_get(reply, "state"), "committed") && str_is(sj_get(reply, "lookup_id"), lookup) &&
              str_is(sj_get(reply, "hub_instance_id"), a->instance) &&
              sj_as_i64(sj_get(reply, "source_generation"), &sg) && sg == a->source_generation &&
              sj_as_i64(sj_get(reply, "reference_generation"), &rg) && rg == a->reference_generation &&
              str_is(sj_get(reply, "body_sha256"), h) && sj_as_u64(sj_get(reply, "status_code"), &sc) && sc == 202;
    if (!ok) {
        ge_ds_cat(err, "consultation d'opération non liée à l'intention : position conservée");
        return nullptr;
    }
    const sj *res = sj_get(reply, "result");
    sj *ack = res ? sj_clone(res) : sj_null();
    if (!ack) return nullptr;
    if (!st_check_declaration(ack, a->mountpoint, a->reference_generation, err)) {
        sj_free(ack);
        return nullptr;
    }
    return ack;
}

/* ---- JSON (serde, ordre des champs) ------------------------------------------------------- */
static void jstr(ge_ds *d, const char *s)
{
    sj *v = sj_str(s);
    sj_write(d, v);
    if (!v) d->oom = true;
    sj_free(v);
}

void st_irecord_json(ge_ds *d, const st_irecord *r)
{
    const st_intent *a = &r->intent;
    ge_ds_cat(d, "{\"intent\":{\"key\":");
    jstr(d, a->key);
    ge_ds_cat(d, ",\"pipeline\":");
    jstr(d, a->pipeline);
    ge_ds_cat(d, ",\"hub\":");
    jstr(d, a->hub);
    ge_ds_cat(d, ",\"instance\":");
    jstr(d, a->instance);
    ge_ds_cat(d, ",\"mountpoint\":");
    jstr(d, a->mountpoint);
    st_ds_printf(d, ",\"source_generation\":%lld,\"reference_generation\":%lld,\"created_ms\":%lld,\"config_sha256\":",
                 (long long)a->source_generation, (long long)a->reference_generation, (long long)a->created_ms);
    jstr(d, a->config_sha256);
    ge_ds_cat(d, ",\"delta_enu_m\":[");
    for (int k = 0; k < 3; k++) {
        if (k) ge_ds_ch(d, ',');
        sj *f = sj_f64(a->delta[k]);
        sj_write(d, f);
        sj_free(f);
    }
    ge_ds_cat(d, "],\"body\":");
    sj_write(d, a->body);
    static const char *const PH[] = {"Pending", "Acknowledged", "Applied", "Refused"};
    st_ds_printf(d, "},\"phase\":\"%s\",\"acknowledgement\":", PH[r->phase]);
    if (r->ack)
        sj_write(d, r->ack);
    else
        ge_ds_cat(d, "null");
    ge_ds_ch(d, '}');
}

/* Champs d'une structure serde (objet sans clé inconnue ni double, ou tableau de n éléments). */
static bool fields(const sj *v, const char *const *names, size_t n, const sj **out)
{
    for (size_t i = 0; i < n; i++) out[i] = nullptr;
    if (!v) return false;
    if (v->kind == SJ_ARR) {
        if (v->a.n != n) return false;
        for (size_t i = 0; i < n; i++) out[i] = v->a.v[i];
        return true;
    }
    if (v->kind != SJ_OBJ) return false;
    for (size_t m = 0; m < v->o.n; m++) {
        size_t j = n;
        for (size_t i = 0; i < n; i++)
            if (strlen(names[i]) == v->o.m[m].kn && !memcmp(names[i], v->o.m[m].k, v->o.m[m].kn)) j = i;
        if (j == n || out[j]) return false;
        out[j] = v->o.m[m].v;
    }
    return true;
}

/* serde_json::Value : clés en double, la dernière l'emporte. */
static sj *value_of(const sj *v)
{
    ge_ds t = {0};
    sj_write(&t, v);
    sj *r = t.oom ? nullptr : sj_parse(t.s, t.len);
    ge_ds_free(&t);
    return r;
}

static bool s_of(const sj *v, char **out)
{
    const char *p;
    size_t n;
    if (!sj_as_str(v, &p, &n)) return false;
    *out = st_strndup(p, n);
    return *out != nullptr;
}

static bool i64_of(const sj *v, int64_t *out)
{
    if (!v) return false;
    if (v->kind == SJ_U64 && v->u <= INT64_MAX) {
        *out = (int64_t)v->u;
        return true;
    }
    if (v->kind == SJ_I64) {
        *out = v->i;
        return true;
    }
    return false;
}

static bool f64_of(const sj *v, double *out)
{
    if (!v) return false;
    if (v->kind == SJ_U64)
        *out = (double)v->u;
    else if (v->kind == SJ_I64)
        *out = (double)v->i;
    else if (v->kind == SJ_F64)
        *out = v->f;
    else
        return false;
    return true;
}

static bool intent_of(const sj *v, st_intent *a)
{
    static const char *const N[] = {"key", "pipeline", "hub", "instance", "mountpoint", "source_generation",
                                    "reference_generation", "created_ms", "config_sha256", "delta_enu_m", "body"};
    const sj *f[11];
    *a = (st_intent){0};
    if (!fields(v, N, 11, f)) return false;
    for (int i = 0; i < 11; i++)
        if (!f[i]) return false;
    bool ok = s_of(f[0], &a->key) && s_of(f[1], &a->pipeline) && s_of(f[2], &a->hub) && s_of(f[3], &a->instance) &&
              s_of(f[4], &a->mountpoint) && i64_of(f[5], &a->source_generation) &&
              i64_of(f[6], &a->reference_generation) && i64_of(f[7], &a->created_ms) &&
              s_of(f[8], &a->config_sha256) && f[9]->kind == SJ_ARR && f[9]->a.n == 3;
    for (int k = 0; ok && k < 3; k++) ok = f64_of(f[9]->a.v[k], &a->delta[k]);
    if (ok) ok = (a->body = value_of(f[10])) != nullptr;
    if (!ok) st_intent_free(a);
    return ok;
}

static bool phase_of(const sj *v, st_phase *p)
{
    static const char *const PH[] = {"Pending", "Acknowledged", "Applied", "Refused"};
    const char *s = nullptr;
    size_t n = 0;
    if (v && v->kind == SJ_OBJ && v->o.n == 1 && v->o.m[0].v->kind == SJ_NULL) {
        s = v->o.m[0].k;
        n = v->o.m[0].kn;
    } else if (!sj_as_str(v, &s, &n)) {
        return false;
    }
    for (int i = 0; i < (int)(sizeof PH / sizeof *PH); i++)
        if (strlen(PH[i]) == n && !memcmp(PH[i], s, n)) {
            *p = (st_phase)i;
            return true;
        }
    return false;
}

static bool record_of(const sj *v, st_irecord *r)
{
    static const char *const N[] = {"intent", "phase", "acknowledgement"};
    const sj *f[3];
    *r = (st_irecord){0};
    if (!fields(v, N, 3, f) || !f[0] || !f[1]) return false;
    if (!intent_of(f[0], &r->intent)) return false;
    if (!phase_of(f[1], &r->phase) || (f[2] && f[2]->kind != SJ_NULL && !(r->ack = value_of(f[2])))) {
        irec_free(r);
        return false;
    }
    return true;
}

/* ---- Journal ------------------------------------------------------------------------------ */
/* private_file : descripteur, ou -errno, ou -1000 - message (1 : pas un fichier, 2 : droits). */
static int private_file(int dir, const char *name, bool create)
{
    int fd = openat(dir, name, (create ? O_RDWR | O_CREAT : O_RDONLY) | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return -1001;
    }
    if ((st.st_mode & 077) || st.st_nlink != 1 || st.st_uid != geteuid()) {
        close(fd);
        return -1002;
    }
    return fd;
}

static int pf_err(int r, ge_ds *err)
{
    if (r == -1001) return ierr(err, "journal de correction : fichier ordinaire attendu");
    if (r == -1002) return ierr(err, "journal de correction : propriétaire ou permissions incorrects");
    return ioerr(err, -r);
}

void st_ijournal_close(st_ijournal *j)
{
    if (j->lock >= 0) close(j->lock);
    if (j->dir >= 0) close(j->dir);
    if (j->has_record) irec_free(&j->record);
    *j = (st_ijournal){.lock = -1, .dir = -1};
}

int st_ijournal_open(st_ijournal *j, const char *base, const char *pipeline, ge_ds *err)
{
    *j = (st_ijournal){.lock = -1, .dir = -1};
    ge_ds dp = {0};
    ge_ds_cat(&dp, base);
    if (dp.len && dp.s[dp.len - 1] != '/') ge_ds_ch(&dp, '/');
    ge_ds_cat(&dp, "correction-intents");
    if (dp.oom) return -2;
    int ret = -1;
    if (mkdir(dp.s, 0700) == 0) {
        int b = open(base, O_RDONLY | O_CLOEXEC);
        if (b < 0) {
            ret = ioerr(err, errno);
            goto out;
        }
        if (fsync(b) != 0) {
            int e = errno;
            close(b);
            ret = ioerr(err, e);
            goto out;
        }
        close(b);
    } else if (errno != EEXIST) {
        ret = ioerr(err, errno);
        goto out;
    }
    j->dir = open(dp.s, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (j->dir < 0) {
        ret = ioerr(err, errno);
        goto out;
    }
    struct stat st;
    if (fstat(j->dir, &st) != 0) {
        ret = ioerr(err, errno);
        goto out;
    }
    if (!S_ISDIR(st.st_mode)) {
        ret = ierr(err, "journal de correction : dossier attendu");
        goto out;
    }
    if ((st.st_mode & 077) || st.st_uid != geteuid()) {
        ret = ierr(err, "journal de correction : dossier non privé");
        goto out;
    }
    st_digest_hex(pipeline, strlen(pipeline), j->name);
    char ln[80], jn[80];
    snprintf(ln, sizeof ln, "%s.lock", j->name);
    snprintf(jn, sizeof jn, "%s.json", j->name);
    int r = private_file(j->dir, ln, true);
    if (r < 0) {
        ret = pf_err(r, err);
        goto out;
    }
    j->lock = r;
    if (flock(j->lock, LOCK_EX | LOCK_NB) != 0) {
        ret = ierr(err, "une correction est déjà en cours");
        goto out;
    }
    r = private_file(j->dir, jn, false);
    if (r == -ENOENT) {
        if (fstat(j->lock, &st) != 0) {
            ret = ioerr(err, errno);
            goto out;
        }
        if (st.st_size != 0) {
            ret = ierr(err, "journal de correction supprimé : réconciliation manuelle nécessaire");
            goto out;
        }
        ret = 0;
        goto out;
    }
    if (r < 0) {
        ret = pf_err(r, err);
        goto out;
    }
    int fd = r;
    if (fstat(fd, &st) != 0) {
        ret = ioerr(err, errno);
        close(fd);
        goto out;
    }
    if ((uint64_t)st.st_size > I_LIMIT) {
        close(fd);
        ret = ierr(err, "journal de correction trop long");
        goto out;
    }
    char *buf = malloc(I_LIMIT + 2);
    if (!buf) {
        close(fd);
        ret = -2;
        goto out;
    }
    size_t got = 0;
    for (;;) {
        ssize_t k = read(fd, buf + got, I_LIMIT + 1 - got);
        if (k < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            free(buf);
            close(fd);
            ret = ioerr(err, e);
            goto out;
        }
        if (k == 0) break;
        got += (size_t)k;
        if (got > I_LIMIT) break;
    }
    close(fd);
    if (got > I_LIMIT) {
        free(buf);
        ret = ierr(err, "journal de correction trop long");
        goto out;
    }
    sj *env = sj_parse_multi(buf, got);
    free(buf);
    static const char *const N[] = {"version", "record", "sha256"};
    const sj *f[3];
    uint64_t ver;
    char *sha = nullptr;
    st_irecord rec;
    bool parsed = env && fields(env, N, 3, f) && f[0] && f[1] && f[2] && f[0]->kind == SJ_U64 &&
                  (ver = f[0]->u) <= UINT32_MAX && s_of(f[2], &sha) && record_of(f[1], &rec);
    sj_free(env);
    if (!parsed) {
        free(sha);
        ret = ierr(err, "journal de correction incomplet ou corrompu");
        goto out;
    }
    ge_ds rj = {0};
    st_irecord_json(&rj, &rec);
    char h[65];
    st_digest_hex(rj.s ? rj.s : "", rj.len, h);
    ge_ds_free(&rj);
    bool same = ver == 1 && !strcmp(sha, h) && !strcmp(rec.intent.pipeline, pipeline);
    free(sha);
    if (!same) {
        irec_free(&rec);
        ret = ierr(err, "journal de correction : identité ou empreinte incorrecte");
        goto out;
    }
    if (!st_intent_validate(&rec.intent, err)) {
        irec_free(&rec);
        ret = err->oom ? -2 : -1;
        goto out;
    }
    j->record = rec;
    j->has_record = true;
    ret = 0;
out:
    ge_ds_free(&dp);
    if (ret) st_ijournal_close(j);
    return ret;
}

static int save(st_ijournal *j, st_irecord *rec, ge_ds *err)
{
    ge_ds rj = {0}, data = {0};
    st_irecord_json(&rj, rec);
    char h[65];
    st_digest_hex(rj.s ? rj.s : "", rj.len, h);
    ge_ds_cat(&data, "{\"version\":1,\"record\":");
    ge_ds_catn(&data, rj.s ? rj.s : "", rj.len);
    st_ds_printf(&data, ",\"sha256\":\"%s\"}", h);
    ge_ds_free(&rj);
    if (data.oom) {
        ge_ds_free(&data);
        return -2;
    }
    if (data.len > I_LIMIT) {
        ge_ds_free(&data);
        return ierr(err, "intention de correction trop longue");
    }
    uint8_t u[16];
    if (RAND_bytes(u, sizeof u) != 1) {
        ge_ds_free(&data);
        return ioerr(err, EIO);
    }
    u[6] = (uint8_t)((u[6] & 0x0F) | 0x40);
    u[8] = (uint8_t)((u[8] & 0x3F) | 0x80);
    char tmp[160], jn[80];
    int k = snprintf(tmp, sizeof tmp, "%s.", j->name);
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) tmp[k++] = '-';
        k += snprintf(tmp + k, sizeof tmp - (size_t)k, "%02x", u[i]);
    }
    snprintf(tmp + k, sizeof tmp - (size_t)k, ".tmp");
    snprintf(jn, sizeof jn, "%s.json", j->name);
    int ret = 0;
    int fd = openat(j->dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        ret = ioerr(err, errno);
    } else {
        size_t off = 0;
        while (off < data.len && !ret) {
            ssize_t w = write(fd, data.s + off, data.len - off);
            if (w < 0) {
                if (errno != EINTR) ret = ioerr(err, errno);
            } else {
                off += (size_t)w;
            }
        }
        if (!ret && fsync(fd) != 0) ret = ioerr(err, errno);
        close(fd);
        if (!ret && renameat(j->dir, tmp, j->dir, jn) != 0) ret = ioerr(err, errno);
        if (!ret && fsync(j->dir) != 0) ret = ioerr(err, errno);
        if (ret) unlinkat(j->dir, tmp, 0);
    }
    ge_ds_free(&data);
    if (ret) return ret;
    if (j->has_record) irec_free(&j->record);
    j->record = *rec;
    j->has_record = true;
    *rec = (st_irecord){0};
    return 0;
}

int st_ijournal_begin(st_ijournal *j, const st_intent *in, ge_ds *err)
{
    if (!st_intent_validate(in, err)) return err->oom ? -2 : -1;
    if (j->has_record && j->record.phase != ST_PH_APPLIED && j->record.phase != ST_PH_REFUSED)
        return ierr(err, "une déclaration reste incertaine : aucune nouvelle clé autorisée");
    if (j->has_record) {
        const st_intent *old = &j->record.intent;
        if (strcmp(old->hub, in->hub) || strcmp(old->instance, in->instance) || strcmp(old->mountpoint, in->mountpoint) ||
            in->reference_generation < old->reference_generation ||
            (j->record.phase == ST_PH_APPLIED && in->reference_generation == old->reference_generation))
            return ierr(err, "correction déjà appliquée : attendez une nouvelle référence du Hub, ou faites "
                             "réconcilier le contexte");
    }
    st_irecord rec = {0};
    if (!st_intent_clone(&rec.intent, in)) return -2;
    rec.phase = ST_PH_PENDING;
    int r = save(j, &rec, err);
    irec_free(&rec);
    if (r) return r;
    if (write(j->lock, "1", 1) != 1) return ioerr(err, errno);
    if (fsync(j->lock) != 0) return ioerr(err, errno);
    if (fsync(j->dir) != 0) return ioerr(err, errno);
    return 0;
}

int st_ijournal_acknowledge(st_ijournal *j, const sj *ack, ge_ds *err)
{
    if (!j->has_record) return ierr(err, "intention absente");
    st_irecord rec;
    if (!irec_clone(&rec, &j->record)) return -2;
    if (!st_check_declaration(ack, rec.intent.mountpoint, rec.intent.reference_generation, err)) {
        irec_free(&rec);
        return err->oom ? -2 : -1;
    }
    rec.phase = ST_PH_ACKNOWLEDGED;
    sj_free(rec.ack);
    rec.ack = sj_clone(ack);
    int r = rec.ack ? save(j, &rec, err) : -2;
    irec_free(&rec);
    return r;
}

int st_ijournal_refused(st_ijournal *j, ge_ds *err)
{
    if (!j->has_record || j->record.phase != ST_PH_PENDING || j->record.ack)
        return ierr(err, "aucune déclaration en attente");
    st_irecord rec;
    if (!irec_clone(&rec, &j->record)) return -2;
    rec.phase = ST_PH_REFUSED;
    int r = save(j, &rec, err);
    irec_free(&rec);
    return r;
}

int st_ijournal_applied(st_ijournal *j, ge_ds *err)
{
    if (!j->has_record) return ierr(err, "intention absente");
    if (j->record.phase != ST_PH_ACKNOWLEDGED) return ierr(err, "acquittement durable absent");
    st_irecord rec;
    if (!irec_clone(&rec, &j->record)) return -2;
    rec.phase = ST_PH_APPLIED;
    int r = save(j, &rec, err);
    irec_free(&rec);
    return r;
}
