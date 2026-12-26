/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/receiver_job.rs (contrat 18), sauf la boucle `run` de la liaison au
 * hub (st_rxjob_run.c) : ordre signé, tâche et résultat (serde), fichiers de la tâche, dossier des
 * résultats, exécution au démarrage (`run_pending`, bloquante, avant la boucle libevent) et mise
 * à jour depuis la page (`flash_local`, dans un fil). Les chemins `/proc/self/fd/N` du Rust
 * (`archive_dir::anchor`) deviennent des appels *at(2) sur le descripteur retenu. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "station/st_rxjob.h"
#include "station/st_settings.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <openssl/sha.h>

#include "station/st_files.h"
#include "station/st_firmware_unicore.h"
#include "station/st_resolve.h"
#include "station/st_rinex_run.h"
#include "station/st_system.h"
#include "station/st_update.h"
#include "station/st_valid.h"
#include "mj_rxlink.h"
#include "../../station/src/st_util.h"

#define LOGT "station_core::receiver_job"
#define JOB "job.json"
#define RUNNING "job.running.json"
#define MAX64K (64u * 1024u)

/* ==== Chaînes, dates ======================================================================= */

static void s_free(st_rxj_s *s)
{
    free(s->p);
    *s = (st_rxj_s){0};
}

static bool s_set(st_rxj_s *s, const char *p, size_t n)
{
    s->p = malloc(n + 1);
    if (!s->p) return false;
    if (n) memcpy(s->p, p, n);
    s->p[n] = 0;
    s->n = n;
    return true;
}

static bool s_eq(const st_rxj_s *s, const char *p, size_t n) { return s->p && s->n == n && !memcmp(s->p, p, n); }


static const char *S(const st_rxj_s *s) { return s->p ? s->p : ""; }

void st_rxj_job_free(st_rxj_job *j)
{
    if (!j) return;
    st_rxj_s *v[] = {&j->pipeline, &j->brand, &j->product, &j->version, &j->file, &j->file_name, &j->sha256,
                     &j->target, &j->proof.hub_url, &j->proof.signature};
    for (size_t k = 0; k < sizeof v / sizeof *v; k++) s_free(v[k]);
    sj_free(j->proof.manifest);
    *j = (st_rxj_job){0};
}

void st_rxj_result_free(st_rxj_result *r)
{
    if (!r) return;
    s_free(&r->pipeline);
    s_free(&r->state);
    s_free(&r->before);
    s_free(&r->after);
    s_free(&r->reason);
    *r = (st_rxj_result){0};
}

st_utc st_rxj_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (st_utc){(int64_t)ts.tv_sec, (uint32_t)ts.tv_nsec};
}

static int utc_cmp(st_utc a, st_utc b)
{
    if (a.secs != b.secs) return a.secs < b.secs ? -1 : 1;
    return a.nanos < b.nanos ? -1 : a.nanos > b.nanos;
}

void st_rxj_utc_serde(ge_ds *d, st_utc t)
{
    uint32_t n = t.nanos;
    int leap = 0;
    if (n >= 1000000000u) {
        n -= 1000000000u;
        leap = 1;
    }
    time_t tt = (time_t)t.secs;
    struct tm tm;
    gmtime_r(&tt, &tm);
    long y = (long)tm.tm_year + 1900;
    if (y >= 0 && y <= 9999) st_ds_printf(d, "%04ld", y);
    else st_ds_printf(d, "%+05ld", y);
    st_ds_printf(d, "-%02d-%02dT%02d:%02d:%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec + leap);
    if (n == 0) {
    } else if (n % 1000000u == 0) {
        st_ds_printf(d, ".%03u", n / 1000000u);
    } else if (n % 1000u == 0) {
        st_ds_printf(d, ".%06u", n / 1000u);
    } else {
        st_ds_printf(d, ".%09u", n);
    }
    ge_ds_ch(d, 'Z');
}

static sj *utc_json(st_utc t)
{
    ge_ds d = {0};
    st_rxj_utc_serde(&d, t);
    sj *v = sj_strn(d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    return v;
}

/* `Utc::now().to_rfc3339_opts(Secs, true)`. */
static sj *now_secs_json(void)
{
    st_utc t = st_rxj_now();
    t.nanos = 0;
    return utc_json(t);
}

static void io_text(ge_ds *d, int e) { st_ds_printf(d, "%s (os error %d)", strerror(e), e); }

/* ==== serde (from_value) =================================================================== */

/* `JsonUnexpected` de serde_json (Unexpected de serde ; null et flottants à sa façon). */
static void unexpected(ge_ds *d, const sj *v)
{
    switch (v->kind) {
    case SJ_NULL: ge_ds_cat(d, "null"); return;
    case SJ_BOOL: st_ds_printf(d, "boolean `%s`", v->b ? "true" : "false"); return;
    case SJ_U64: st_ds_printf(d, "integer `%llu`", (unsigned long long)v->u); return;
    case SJ_I64: st_ds_printf(d, "integer `%lld`", (long long)v->i); return;
    case SJ_F64: {
        /* `JsonUnexpected` de serde_json : flottant écrit par zmij, comme à la sérialisation */
        ge_ds_cat(d, "floating point `");
        sj_write(d, v);
        ge_ds_ch(d, '`');
        return;
    }
    case SJ_STR:
        ge_ds_cat(d, "string ");
        st_debug_str(d, v->s.p, v->s.n);
        return;
    case SJ_ARR: ge_ds_cat(d, "sequence"); return;
    case SJ_OBJ: ge_ds_cat(d, "map"); return;
    }
}

static bool bad_type(ge_ds *err, const sj *v, const char *exp)
{
    ge_ds_cat(err, "invalid type: ");
    unexpected(err, v);
    st_ds_printf(err, ", expected %s", exp);
    return false;
}

static bool de_str(const sj *v, st_rxj_s *out, const char *exp, ge_ds *err)
{
    if (v->kind != SJ_STR) return bad_type(err, v, exp);
    s_free(out);
    if (!s_set(out, v->s.p, v->s.n)) {
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    return true;
}

static bool de_i64(const sj *v, int64_t *out, ge_ds *err)
{
    if (v->kind == SJ_U64) {
        if (v->u > (uint64_t)INT64_MAX) {
            st_ds_printf(err, "invalid value: integer `%llu`, expected i64", (unsigned long long)v->u);
            return false;
        }
        *out = (int64_t)v->u;
        return true;
    }
    if (v->kind == SJ_I64) {
        *out = v->i;
        return true;
    }
    return bad_type(err, v, "i64");
}

static bool de_unsigned(const sj *v, uint64_t max, const char *exp, uint64_t *out, ge_ds *err)
{
    if (v->kind == SJ_U64) {
        if (v->u > max) {
            st_ds_printf(err, "invalid value: integer `%llu`, expected %s", (unsigned long long)v->u, exp);
            return false;
        }
        *out = v->u;
        return true;
    }
    if (v->kind == SJ_I64) {
        st_ds_printf(err, "invalid value: integer `%lld`, expected %s", (long long)v->i, exp);
        return false;
    }
    return bad_type(err, v, exp);
}

static bool de_utc(const sj *v, st_utc *out, ge_ds *err)
{
    if (v->kind != SJ_STR) return bad_type(err, v, "an RFC 3339 formatted date and time string");
    const char *e = st_chrono_parse_utc(v->s.p, v->s.n, out);
    if (e) {
        ge_ds_cat(err, e);
        return false;
    }
    return true;
}

static bool missing(ge_ds *err, const char *f)
{
    st_ds_printf(err, "missing field `%s`", f);
    return false;
}

static bool proof_field(st_rxj_proof *p, int k, const sj *v, ge_ds *err)
{
    switch (k) {
    case 0: return de_str(v, &p->hub_url, "a string", err);
    case 1: return de_utc(v, &p->not_before, err);
    case 2:
        sj_free(p->manifest);
        p->manifest = sj_clone(v);
        if (!p->manifest) {
            ge_ds_cat(err, "mémoire épuisée");
            return false;
        }
        return true;
    default: return de_str(v, &p->signature, "a string", err);
    }
}

static bool de_proof(const sj *v, st_rxj_proof *p, ge_ds *err)
{
    static const char *const F[] = {"hub_url", "not_before_utc", "manifest", "signature"};
    bool seen[4] = {0};
    if (v->kind == SJ_ARR) {
        for (size_t k = 0; k < 4; k++) {
            if (k >= v->a.n) {
                st_ds_printf(err, "invalid length %zu, expected struct FirmwareProof with 4 elements", k);
                return false;
            }
            if (!proof_field(p, (int)k, v->a.v[k], err)) return false;
        }
        if (v->a.n > 4) {
            st_ds_printf(err, "invalid length %zu, expected fewer elements in array", v->a.n);
            return false;
        }
        return true;
    }
    if (v->kind != SJ_OBJ) return bad_type(err, v, "struct FirmwareProof");
    for (size_t i = 0; i < v->o.n; i++) {
        const sj_member *m = &v->o.m[i];
        for (int k = 0; k < 4; k++)
            if (m->kn == strlen(F[k]) && !memcmp(m->k, F[k], m->kn)) {
                if (!proof_field(p, k, m->v, err)) return false;
                seen[k] = true;
            }
    }
    for (int k = 0; k < 4; k++)
        if (!seen[k]) return missing(err, F[k]);
    return true;
}

enum { J_ID, J_PIPE, J_BRAND, J_PRODUCT, J_VERSION, J_FILE, J_NAME, J_SHA, J_SIZE, J_TARGET, J_BAUD, J_NA, J_CA, J_PROOF, J_N };
static const char *const JF[J_N] = {"receiver_update_id", "pipeline", "brand", "product", "version",
                                    "file", "file_name", "sha256", "size", "target",
                                    "baud", "not_after_utc", "created_at_utc", "proof"};

static bool job_field(st_rxj_job *j, int k, const sj *v, ge_ds *err)
{
    uint64_t u;
    switch (k) {
    case J_ID: return de_i64(v, &j->receiver_update_id, err);
    case J_PIPE: return de_str(v, &j->pipeline, "a string", err);
    case J_BRAND: return de_str(v, &j->brand, "a string", err);
    case J_PRODUCT: return de_str(v, &j->product, "a string", err);
    case J_VERSION: return de_str(v, &j->version, "a string", err);
    case J_FILE: return de_str(v, &j->file, "path string", err);
    case J_NAME: return de_str(v, &j->file_name, "a string", err);
    case J_SHA: return de_str(v, &j->sha256, "a string", err);
    case J_SIZE: return de_unsigned(v, UINT64_MAX, "u64", &j->size, err);
    case J_TARGET: return de_str(v, &j->target, "a string", err);
    case J_BAUD:
        if (!de_unsigned(v, UINT32_MAX, "u32", &u, err)) return false;
        j->baud = (uint32_t)u;
        return true;
    case J_NA: return de_utc(v, &j->not_after, err);
    case J_CA: return de_utc(v, &j->created_at, err);
    default:
        if (v->kind == SJ_NULL) {
            j->has_proof = false;
            return true;
        }
        j->has_proof = true;
        return de_proof(v, &j->proof, err);
    }
}

bool st_rxj_job_from_value(const sj *v, st_rxj_job *out, ge_ds *err)
{
    *out = (st_rxj_job){0};
    bool seen[J_N] = {0};
    if (v->kind != SJ_OBJ) {
        bad_type(err, v, "struct Job");
        return false;
    }
    for (size_t i = 0; i < v->o.n; i++) {
        const sj_member *m = &v->o.m[i];
        for (int k = 0; k < J_N; k++)
            if (m->kn == strlen(JF[k]) && !memcmp(m->k, JF[k], m->kn)) {
                if (!job_field(out, k, m->v, err)) {
                    st_rxj_job_free(out);
                    return false;
                }
                seen[k] = true;
            }
    }
    for (int k = 0; k < J_PROOF; k++)
        if (!seen[k]) {
            st_rxj_job_free(out);
            return missing(err, JF[k]);
        }
    return true;
}

/* ---- from_slice::<JobResult> : champs connus lus strictement, inconnus sautés comme
 * `IgnoredAny` (sans contrôle UTF-8 ni des échappements \u, sans limite de profondeur). ---- */

typedef struct {
    const unsigned char *p, *e;
} rd;

static void ws(rd *r)
{
    while (r->p < r->e && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')) r->p++;
}

static bool hex4(rd *r)
{
    for (int k = 0; k < 4; k++, r->p++)
        if (r->p >= r->e || !((*r->p >= '0' && *r->p <= '9') || ((*r->p | 32) >= 'a' && (*r->p | 32) <= 'f'))) return false;
    return true;
}

/* Chaîne sautée (r->p sur le guillemet ouvrant). */
static bool skip_str(rd *r)
{
    r->p++;
    while (r->p < r->e) {
        unsigned char c = *r->p++;
        if (c == '"') return true;
        if (c < 0x20) return false;
        if (c == '\\') {
            if (r->p >= r->e) return false;
            c = *r->p++;
            if (c == 'u') {
                if (!hex4(r)) return false;
            } else if (!strchr("\"\\/bfnrt", c) || !c) {
                return false;
            }
        }
    }
    return false;
}

static bool skip_num(rd *r)
{
    if (r->p < r->e && *r->p == '-') r->p++;
    if (r->p >= r->e) return false;
    if (*r->p == '0') {
        r->p++;
        if (r->p < r->e && *r->p >= '0' && *r->p <= '9') return false;
    } else if (*r->p >= '1' && *r->p <= '9') {
        while (r->p < r->e && *r->p >= '0' && *r->p <= '9') r->p++;
    } else {
        return false;
    }
    if (r->p < r->e && *r->p == '.') {
        r->p++;
        if (r->p >= r->e || *r->p < '0' || *r->p > '9') return false;
        while (r->p < r->e && *r->p >= '0' && *r->p <= '9') r->p++;
    }
    if (r->p < r->e && (*r->p == 'e' || *r->p == 'E')) {
        r->p++;
        if (r->p < r->e && (*r->p == '+' || *r->p == '-')) r->p++;
        if (r->p >= r->e || *r->p < '0' || *r->p > '9') return false;
        while (r->p < r->e && *r->p >= '0' && *r->p <= '9') r->p++;
    }
    return true;
}

static bool lit(rd *r, const char *w)
{
    size_t n = strlen(w);
    if ((size_t)(r->e - r->p) < n || memcmp(r->p, w, n)) return false;
    r->p += n;
    return true;
}

/* Valeur sautée (pile explicite, comme `ignore_value`). */
static bool skip_value(rd *r)
{
    ge_ds st = {0};
    bool ok = false;
    for (;;) {
        ws(r);
        if (r->p >= r->e) goto out;
        unsigned char c = *r->p;
        if (c == '[' || c == '{') {
            r->p++;
            ge_ds_ch(&st, (char)c);
            ws(r);
            if (r->p < r->e && *r->p == (c == '[' ? ']' : '}')) {
                r->p++;
                st.len--;
            } else {
                if (c == '{') {
                    if (r->p >= r->e || *r->p != '"' || !skip_str(r)) goto out;
                    ws(r);
                    if (r->p >= r->e || *r->p++ != ':') goto out;
                }
                continue;
            }
        } else if (c == '"') {
            if (!skip_str(r)) goto out;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            if (!skip_num(r)) goto out;
        } else if (!lit(r, "true") && !lit(r, "false") && !lit(r, "null")) {
            goto out;
        }
        /* après une valeur : fermer les conteneurs ou passer au suivant */
        for (;;) {
            if (!st.len) {
                ok = true;
                goto out;
            }
            ws(r);
            if (r->p >= r->e) goto out;
            char top = st.s[st.len - 1];
            if (*r->p == ',') {
                r->p++;
                if (top == '{') {
                    ws(r);
                    if (r->p >= r->e || *r->p != '"' || !skip_str(r)) goto out;
                    ws(r);
                    if (r->p >= r->e || *r->p++ != ':') goto out;
                }
                break;
            }
            if (*r->p == (top == '[' ? ']' : '}')) {
                r->p++;
                st.len--;
                continue;
            }
            goto out;
        }
    }
out:
    ge_ds_free(&st);
    return ok;
}

enum { R_ID, R_PIPE, R_STATE, R_BEFORE, R_AFTER, R_REASON, R_AT, R_N };
static const char *const RF[R_N] = {"receiver_update_id", "pipeline", "state", "before_version", "after_version",
                                    "reason", "at_utc"};

static bool result_field(st_rxj_result *o, int k, const sj *v)
{
    ge_ds e = {0};
    bool ok;
    switch (k) {
    case R_ID: ok = de_i64(v, &o->receiver_update_id, &e); break;
    case R_PIPE: ok = de_str(v, &o->pipeline, "a string", &e); break;
    case R_STATE: ok = de_str(v, &o->state, "a string", &e); break;
    case R_BEFORE:
    case R_AFTER: {
        st_rxj_s *s = k == R_BEFORE ? &o->before : &o->after;
        s_free(s);
        ok = v->kind == SJ_NULL || de_str(v, s, "a string", &e);
        break;
    }
    case R_REASON: ok = de_str(v, &o->reason, "a string", &e); break;
    default: ok = de_utc(v, &o->at, &e); break;
    }
    ge_ds_free(&e);
    return ok;
}

/* Valeur d'un champ connu : texte de la valeur lu par serde_json (strict). */
static sj *field_value(rd *r)
{
    const unsigned char *a = r->p;
    if (!skip_value(r)) return nullptr;
    return sj_parse((const char *)a, (size_t)(r->p - a));
}

bool st_rxj_result_from_slice(const char *p, size_t n, st_rxj_result *out)
{
    *out = (st_rxj_result){0};
    rd r = {(const unsigned char *)p, (const unsigned char *)p + n};
    bool seen[R_N] = {0}, ok = false;
    ws(&r);
    if (r.p >= r.e) goto fin;
    if (*r.p == '[') {
        r.p++;
        for (int k = 0; k < R_N; k++) {
            ws(&r);
            if (k) {
                if (r.p >= r.e || *r.p++ != ',') goto fin;
            }
            sj *v = field_value(&r);
            bool f = v && result_field(out, k, v);
            sj_free(v);
            if (!f) goto fin;
        }
        ws(&r);
        if (r.p >= r.e || *r.p++ != ']') goto fin;
    } else if (*r.p == '{') {
        r.p++;
        ws(&r);
        bool first = true;
        for (;;) {
            ws(&r);
            if (r.p < r.e && *r.p == '}') {
                r.p++;
                break;
            }
            if (!first) {
                if (r.p >= r.e || *r.p++ != ',') goto fin;
                ws(&r);
            }
            first = false;
            /* clé : chaîne stricte (identifiant de champ) */
            const unsigned char *ka = r.p;
            if (r.p >= r.e || *r.p != '"' || !skip_str(&r)) goto fin;
            sj *key = sj_parse((const char *)ka, (size_t)(r.p - ka));
            if (!key) goto fin;
            int k = -1;
            for (int i = 0; i < R_N; i++)
                if (key->s.n == strlen(RF[i]) && !memcmp(key->s.p, RF[i], key->s.n)) k = i;
            sj_free(key);
            ws(&r);
            if (r.p >= r.e || *r.p++ != ':') goto fin;
            ws(&r);
            if (k < 0) {
                if (!skip_value(&r)) goto fin;
                continue;
            }
            if (seen[k]) goto fin; /* duplicate field */
            seen[k] = true;
            sj *v = field_value(&r);
            bool f = v && result_field(out, k, v);
            sj_free(v);
            if (!f) goto fin;
        }
        for (int k = 0; k < R_N; k++)
            if (!seen[k] && k != R_BEFORE && k != R_AFTER) goto fin;
    } else {
        goto fin;
    }
    ws(&r);
    ok = r.p == r.e;
fin:
    if (!ok) st_rxj_result_free(out);
    return ok;
}

/* ---- Écriture (to_vec_pretty, champs dans l'ordre de la structure) ---------------------- */

static void pk(ge_ds *d, const char *ind, const char *k, bool first)
{
    if (!first) ge_ds_ch(d, ',');
    st_ds_printf(d, "\n%s\"%s\": ", ind, k);
}

static void pstr(ge_ds *d, const st_rxj_s *s)
{
    if (!s->p) ge_ds_cat(d, "null");
    else mj_json_str(d, s->p, s->n);
}

static void putc_(ge_ds *d, st_utc t)
{
    ge_ds_ch(d, '"');
    st_rxj_utc_serde(d, t);
    ge_ds_ch(d, '"');
}

/* Valeur indentée de serde_json, à la profondeur donnée. */
static void pvalue(ge_ds *d, const sj *v, const char *ind)
{
    ge_ds t = {0};
    sj_write_pretty(&t, v);
    for (size_t i = 0; i < t.len; i++) {
        ge_ds_ch(d, t.s[i]);
        if (t.s[i] == '\n') ge_ds_cat(d, ind);
    }
    ge_ds_free(&t);
}

void st_rxj_job_pretty(ge_ds *d, const st_rxj_job *j)
{
    const char *I = "  ";
    ge_ds_ch(d, '{');
    pk(d, I, "receiver_update_id", true);
    st_ds_i(d, j->receiver_update_id);
    const st_rxj_s *s1[] = {&j->pipeline, &j->brand, &j->product, &j->version, &j->file, &j->file_name, &j->sha256};
    for (int k = 0; k < 7; k++) {
        pk(d, I, JF[k + 1], false);
        pstr(d, s1[k]);
    }
    pk(d, I, "size", false);
    st_ds_u(d, j->size);
    pk(d, I, "target", false);
    pstr(d, &j->target);
    pk(d, I, "baud", false);
    st_ds_u(d, j->baud);
    pk(d, I, "not_after_utc", false);
    putc_(d, j->not_after);
    pk(d, I, "created_at_utc", false);
    putc_(d, j->created_at);
    if (j->has_proof) {
        pk(d, I, "proof", false);
        ge_ds_ch(d, '{');
        pk(d, "    ", "hub_url", true);
        pstr(d, &j->proof.hub_url);
        pk(d, "    ", "not_before_utc", false);
        putc_(d, j->proof.not_before);
        pk(d, "    ", "manifest", false);
        if (j->proof.manifest) pvalue(d, j->proof.manifest, "    ");
        else ge_ds_cat(d, "null");
        pk(d, "    ", "signature", false);
        pstr(d, &j->proof.signature);
        ge_ds_cat(d, "\n  }");
    }
    ge_ds_cat(d, "\n}");
}

void st_rxj_result_pretty(ge_ds *d, const st_rxj_result *r)
{
    const char *I = "  ";
    ge_ds_ch(d, '{');
    pk(d, I, "receiver_update_id", true);
    st_ds_i(d, r->receiver_update_id);
    const st_rxj_s *s[] = {&r->pipeline, &r->state, &r->before, &r->after, &r->reason};
    for (int k = 0; k < 5; k++) {
        pk(d, I, RF[k + 1], false);
        pstr(d, s[k]);
    }
    pk(d, I, "at_utc", false);
    putc_(d, r->at);
    ge_ds_cat(d, "\n}");
}

static sj *sstr(const st_rxj_s *s) { return s->p ? sj_strn(s->p, s->n) : sj_null(); }

sj *st_rxj_job_value(const st_rxj_job *j)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    bool ok = sj_set(o, "receiver_update_id", sj_i64(j->receiver_update_id));
    const st_rxj_s *s1[] = {&j->pipeline, &j->brand, &j->product, &j->version, &j->file, &j->file_name, &j->sha256};
    for (int k = 0; k < 7; k++) ok = ok && sj_set(o, JF[k + 1], sstr(s1[k]));
    ok = ok && sj_set(o, "size", sj_u64(j->size)) && sj_set(o, "target", sstr(&j->target)) &&
         sj_set(o, "baud", sj_u64(j->baud)) && sj_set(o, "not_after_utc", utc_json(j->not_after)) &&
         sj_set(o, "created_at_utc", utc_json(j->created_at));
    if (ok && j->has_proof) {
        sj *p = sj_obj();
        ok = p && sj_set(p, "hub_url", sstr(&j->proof.hub_url)) &&
             sj_set(p, "not_before_utc", utc_json(j->proof.not_before)) &&
             sj_set(p, "manifest", j->proof.manifest ? sj_clone(j->proof.manifest) : sj_null()) &&
             sj_set(p, "signature", sstr(&j->proof.signature));
        ok = ok && sj_set(o, "proof", p);
    }
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_rxj_result_value(const st_rxj_result *r)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    bool ok = sj_set(o, "receiver_update_id", sj_i64(r->receiver_update_id));
    const st_rxj_s *s[] = {&r->pipeline, &r->state, &r->before, &r->after, &r->reason};
    for (int k = 0; k < 5; k++) ok = ok && sj_set(o, RF[k + 1], sstr(s[k]));
    ok = ok && sj_set(o, "at_utc", utc_json(r->at));
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ==== Ordre ================================================================================ */

static bool alnum(unsigned char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); }

bool st_rxj_file_name_ok(const char *p, size_t n)
{
    if (!n || n > 128 || !alnum((unsigned char)p[0])) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (!alnum(c) && c != '.' && c != '_' && c != '-' && c != '+') return false;
        if (c == '.' && i + 1 < n && p[i + 1] == '.') return false;
    }
    return true;
}

void st_rxj_order_free(st_rxj_order *o)
{
    s_free(&o->brand);
    s_free(&o->product);
    s_free(&o->version);
    s_free(&o->name);
    s_free(&o->sha);
}

static const sj NUL_SJ = {.kind = SJ_NULL};

/* `v[k]` de serde_json (Null si absent ou si v n'est pas un objet). */
static const sj *idx(const sj *v, const char *k)
{
    const sj *r = v && v->kind == SJ_OBJ ? sj_get(v, k) : nullptr;
    return r ? r : &NUL_SJ;
}

static bool str_eq(const sj *v, const char *s)
{
    return v->kind == SJ_STR && v->s.n == strlen(s) && !memcmp(v->s.p, s, v->s.n);
}

/* `as_str().unwrap_or("")`. */
static void as_str_or(const sj *v, const char **p, size_t *n)
{
    if (v->kind == SJ_STR) {
        *p = v->s.p;
        *n = v->s.n;
    } else {
        *p = "";
        *n = 0;
    }
}

bool st_rxj_check_order(const sj *body, const char *key, st_rxj_order *out, ge_ds *err)
{
    *out = (st_rxj_order){0};
    const sj *f = idx(body, "firmware"), *m = idx(f, "manifest");
    if (!key || !key[0]) {
        ge_ds_cat(err, "clé de signature du hub inconnue");
        return false;
    }
    const char *sp;
    size_t sn;
    as_str_or(idx(f, "signature"), &sp, &sn);
    if (!st_update_verify(key, strlen(key), m, sp, sn)) {
        ge_ds_cat(err, "signature du manifeste invalide");
        return false;
    }
    if (!str_eq(idx(m, "kind"), "receiver_firmware")) {
        ge_ds_cat(err, "manifeste d'une autre nature");
        return false;
    }
    static const char *const K[] = {"brand", "product", "version", "file_name", "size", "sha256"};
    for (int k = 0; k < 6; k++)
        if (!sj_eq(idx(m, K[k]), idx(f, K[k]))) {
            st_ds_printf(err, "champ %s différent du manifeste signé", K[k]);
            return false;
        }
    const char *bp;
    size_t bn;
    as_str_or(idx(m, "brand"), &bp, &bn);
    if (!((bn == 10 && !memcmp(bp, "septentrio", 10)) || (bn == 7 && !memcmp(bp, "unicore", 7)))) {
        ge_ds_cat(err, "marque non prise en charge : ");
        ge_ds_catn(err, bp, bn);
        return false;
    }
    const char *hp;
    size_t hn;
    as_str_or(idx(m, "sha256"), &hp, &hn);
    const sj *sz = idx(m, "size");
    uint64_t size = sz->kind == SJ_U64 ? sz->u : 0;
    bool hex = hn == 64;
    for (size_t i = 0; hex && i < hn; i++) {
        unsigned char c = (unsigned char)hp[i];
        hex = (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f');
    }
    if (!hex || size == 0 || size > ST_FW_MAX_SUF_BYTES) {
        ge_ds_cat(err, "taille ou empreinte absente");
        return false;
    }
    const char *np;
    size_t nn;
    as_str_or(idx(m, "file_name"), &np, &nn);
    if (!st_rxj_file_name_ok(np, nn)) {
        ge_ds_cat(err, "nom de fichier invalide");
        return false;
    }
    const char *pp, *vp;
    size_t pn, vn;
    as_str_or(idx(m, "product"), &pp, &pn);
    as_str_or(idx(m, "version"), &vp, &vn);
    out->size = size;
    if (!s_set(&out->brand, bp, bn) || !s_set(&out->product, pp, pn) || !s_set(&out->version, vp, vn) ||
        !s_set(&out->name, np, nn) || !s_set(&out->sha, hp, hn)) {
        st_rxj_order_free(out);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    return true;
}

bool st_rxj_authorize_restart(const st_rxj_job *j, const st_config *cfg, st_utc now, ge_ds *err)
{
    if (!j->has_proof) {
        ge_ds_cat(err, "preuve signée absente : nouvel ordre requis");
        return false;
    }
    const st_rxj_proof *p = &j->proof;
    if (!(j->receiver_update_id > 0 && utc_cmp(j->created_at, now) <= 0 && utc_cmp(p->not_before, j->created_at) <= 0 &&
          utc_cmp(j->created_at, j->not_after) <= 0 && utc_cmp(now, p->not_before) >= 0)) {
        ge_ds_cat(err, "fenêtre de tâche incohérente");
        return false;
    }
    const st_pipeline *pl = nullptr;
    for (size_t i = 0; i < cfg->n_pipelines && !pl; i++)
        if (s_eq(&j->pipeline, cfg->pipelines[i].id, strlen(cfg->pipelines[i].id))) pl = &cfg->pipelines[i];
    if (!pl) {
        ge_ds_cat(err, "chaîne de la tâche supprimée");
        return false;
    }
    const st_hub_config *h = nullptr;
    for (size_t i = 0; i < cfg->n_hub && !h; i++) {
        const st_hub_config *c = &cfg->hub[i];
        if (!s_eq(&p->hub_url, c->url, strlen(c->url))) continue;
        bool same = c->pipeline ? s_eq(&j->pipeline, c->pipeline, strlen(c->pipeline))
                                : cfg->n_pipelines && s_eq(&j->pipeline, cfg->pipelines[0].id, strlen(cfg->pipelines[0].id));
        if (same) h = c;
    }
    if (!h) {
        ge_ds_cat(err, "liaison Hub de la tâche changée");
        return false;
    }
    if (!h->receiver_updates) {
        ge_ds_cat(err, "permission de firmware révoquée");
        return false;
    }
    const st_input *serial = nullptr;
    for (size_t i = 0; i < pl->n_inputs && !serial; i++)
        if (pl->inputs[i].kind == ST_IN_SERIAL) serial = &pl->inputs[i];
    const char *target = h->receiver_target ? h->receiver_target : serial ? serial->device : nullptr;
    uint32_t baud = h->has_receiver_baud ? h->receiver_baud : !h->receiver_target && serial ? serial->baud : 115200;
    if (!target || !s_eq(&j->target, target, strlen(target)) || baud != j->baud) {
        ge_ds_cat(err, "port ou débit de la tâche changé");
        return false;
    }
    if (!h->update_signing_key || !h->update_signing_key[0]) {
        ge_ds_cat(err, "clé publique non épinglée dans la configuration actuelle");
        return false;
    }
    sj *fw = sj_obj(), *body = sj_obj();
    bool ok = fw && body && sj_set(fw, "brand", sstr(&j->brand)) && sj_set(fw, "product", sstr(&j->product)) &&
              sj_set(fw, "version", sstr(&j->version)) && sj_set(fw, "file_name", sstr(&j->file_name)) &&
              sj_set(fw, "size", sj_u64(j->size)) && sj_set(fw, "sha256", sstr(&j->sha256)) &&
              sj_set(fw, "manifest", p->manifest ? sj_clone(p->manifest) : sj_null()) &&
              sj_set(fw, "signature", sstr(&p->signature));
    if (ok) {
        ok = sj_set(body, "firmware", fw);
        fw = nullptr;
    }
    if (!ok) {
        sj_free(fw);
        sj_free(body);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    st_rxj_order o;
    ok = st_rxj_check_order(body, h->update_signing_key, &o, err);
    if (ok) st_rxj_order_free(&o);
    sj_free(body);
    return ok;
}

/* ==== Chemins ============================================================================== */

/* `Path::join(a, b)` (b relatif). */
static char *path_join(const char *a, const char *b)
{
    ge_ds d = {0};
    ge_ds_cat(&d, a);
    if (d.len && d.s[d.len - 1] != '/') ge_ds_ch(&d, '/');
    ge_ds_cat(&d, b);
    return st_ds_take(&d);
}

/* Composants de `Path` : (début, longueur) ; « . » retiré sauf en tête, séparateurs répétés
 * ignorés, racine notée « / ». */
static size_t comps(const char *p, size_t n, size_t (*c)[2], size_t cap)
{
    size_t k = 0, i = 0;
    if (n && p[0] == '/') {
        if (k < cap) c[k][0] = 0, c[k][1] = 1;
        k++;
        i = 1;
    }
    bool first = true;
    while (i < n) {
        while (i < n && p[i] == '/') i++;
        size_t a = i;
        while (i < n && p[i] != '/') i++;
        if (i == a) break;
        bool dot = i - a == 1 && p[a] == '.';
        if (!dot || (first && k == 0)) {
            if (k < cap) c[k][0] = a, c[k][1] = i - a;
            k++;
        }
        first = false;
    }
    return k;
}

/* `PathBuf == PathBuf` (composants). */
static bool path_eq(const char *a, size_t an, const char *b, size_t bn)
{
    enum { CAP = 512 };
    size_t (*ca)[2] = malloc(sizeof(size_t[2]) * CAP), (*cb)[2] = malloc(sizeof(size_t[2]) * CAP);
    bool eq = false;
    if (ca && cb) {
        size_t na = comps(a, an, ca, CAP), nb = comps(b, bn, cb, CAP);
        eq = na == nb && na <= CAP;
        for (size_t k = 0; eq && k < na; k++)
            eq = ca[k][1] == cb[k][1] && !memcmp(a + ca[k][0], b + cb[k][0], ca[k][1]);
    }
    free(ca);
    free(cb);
    return eq;
}

/* « <id>-<nom> » (alloué). */
static char *fw_leaf(const st_rxj_job *j)
{
    ge_ds d = {0};
    st_ds_printf(&d, "%lld-", (long long)j->receiver_update_id);
    ge_ds_catn(&d, j->file_name.p ? j->file_name.p : "", j->file_name.n);
    return st_ds_take(&d);
}

char *st_rxj_managed_firmware(const st_rxj_job *j, const char *directory, ge_ds *err)
{
    if (!(j->receiver_update_id > 0 && j->file_name.p && st_rxj_file_name_ok(j->file_name.p, j->file_name.n))) {
        ge_ds_cat(err, "identité de fichier invalide");
        return nullptr;
    }
    char *leaf = fw_leaf(j), *exp = leaf ? path_join(directory, leaf) : nullptr;
    free(leaf);
    if (!exp) {
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    if (!j->file.p || !path_eq(j->file.p, j->file.n, exp, strlen(exp))) {
        free(exp);
        ge_ds_cat(err, "fichier hors de la tâche : refus");
        return nullptr;
    }
    return exp;
}

/* `JobGuard::firmware(job, logical)` : nom dans le dossier retenu (alloué). */
static char *guard_firmware(const st_rxj_job *j, const char *logical, ge_ds *err)
{
    char *p = st_rxj_managed_firmware(j, logical, err);
    if (!p) return nullptr;
    free(p);
    return fw_leaf(j);
}

/* `read_to_end` d'au plus `limit` octets : 0 ou errno. */
static int read_bounded(int fd, uint64_t limit, uint8_t **out, size_t *n)
{
    size_t cap = 0, len = 0;
    uint8_t *b = nullptr;
    for (;;) {
        if ((uint64_t)len >= limit) break;
        if (len == cap) {
            size_t nc = cap ? cap * 2 : 8192;
            if ((uint64_t)nc > limit) nc = (size_t)limit;
            uint8_t *x = realloc(b, nc);
            if (!x) {
                free(b);
                return ENOMEM;
            }
            b = x;
            cap = nc;
        }
        ssize_t r = read(fd, b + len, cap - len);
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            free(b);
            return e;
        }
        if (r == 0) break;
        len += (size_t)r;
    }
    *out = b;
    *n = len;
    return 0;
}

bool st_rxj_read_firmware(int dirfd, const char *path, uint64_t expected, uint8_t **out, size_t *n, ge_ds *err)
{
    *out = nullptr;
    *n = 0;
    if (!(expected > 0 && expected <= ST_FW_MAX_SUF_BYTES)) {
        ge_ds_cat(err, "taille firmware invalide");
        return false;
    }
    int fd = openat(dirfd, path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        io_text(err, errno);
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        io_text(err, errno);
        close(fd);
        return false;
    }
    if (!S_ISREG(st.st_mode) || (uint64_t)st.st_size != expected) {
        close(fd);
        ge_ds_cat(err, "fichier altéré ou non ordinaire");
        return false;
    }
    int e = read_bounded(fd, expected + 1, out, n);
    close(fd);
    if (e) {
        io_text(err, e);
        return false;
    }
    if ((uint64_t)*n != expected) {
        free(*out);
        *out = nullptr;
        ge_ds_cat(err, "taille du fichier altérée");
        return false;
    }
    return true;
}

/* `write_all` : 0 ou errno. */
static int write_all(int fd, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return errno;
        }
        b += w;
        n -= (size_t)w;
    }
    return 0;
}

/* `File::open(dir)?.sync_all()` : 0 ou errno. */
static int sync_dir(int dirfd)
{
    int fd = openat(dirfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return errno;
    int e = fsync(fd) ? errno : 0;
    close(fd);
    return e;
}

/* `write_json` sur un texte déjà indenté. */
static bool write_text(int dirfd, const char *name, const char *text, size_t n, ge_ds *err)
{
    if (n > MAX64K) {
        ge_ds_cat(err, "tâche trop longue");
        return false;
    }
    char u[37], tmp[64];
    st_upd_uuid4(u);
    snprintf(tmp, sizeof tmp, ".job-%s.tmp", u);
    int fd = openat(dirfd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        io_text(err, errno);
        return false;
    }
    int e = write_all(fd, text, n);
    if (!e && fsync(fd)) e = errno;
    if (!e && renameat(dirfd, tmp, dirfd, name)) e = errno;
    if (!e) e = sync_dir(dirfd);
    close(fd);
    if (e) {
        (void)unlinkat(dirfd, tmp, 0);
        io_text(err, e);
        return false;
    }
    return true;
}

bool st_rxj_write_json(int dirfd, const char *name, const sj *v, ge_ds *err)
{
    ge_ds t = {0};
    sj_write_pretty(&t, v);
    bool ok = write_text(dirfd, name, t.s ? t.s : "", t.len, err);
    ge_ds_free(&t);
    return ok;
}

static bool write_job(int dirfd, const char *name, const st_rxj_job *j, ge_ds *err)
{
    ge_ds t = {0};
    st_rxj_job_pretty(&t, j);
    bool ok = write_text(dirfd, name, t.s, t.len, err);
    ge_ds_free(&t);
    return ok;
}

static bool write_result(int dirfd, const st_rxj_result *r, ge_ds *err)
{
    ge_ds t = {0};
    char name[64];
    snprintf(name, sizeof name, "result-%lld.json", (long long)r->receiver_update_id);
    st_rxj_result_pretty(&t, r);
    bool ok = write_text(dirfd, name, t.s, t.len, err);
    ge_ds_free(&t);
    return ok;
}

/* ---- job_lock ------------------------------------------------------------------------------ */

/* Texte d'une erreur d'archive_dir::open/create (-errno, -EINVAL : raison du Rust). */
static void ad_text(ge_ds *d, int r)
{
    const char *why = st_ad_why();
    if (r == -EINVAL && why) ge_ds_cat(d, why);
    else io_text(d, -r);
}

void st_rxj_guard_release(st_rxj_guard *g)
{
    if (g->lock >= 0) close(g->lock);
    if (g->dir >= 0) close(g->dir);
    g->lock = g->dir = -1;
}

bool st_rxj_job_lock(const char *directory, st_rxj_guard *g, ge_ds *err, ge_ds *top)
{
    *g = (st_rxj_guard){-1, -1};
    ge_ds e = {0};
    int dir = st_ad_open(directory);
    if (dir < 0) {
        ad_text(&e, dir);
        goto fail;
    }
    struct stat st;
    if (lstat(directory, &st) != 0) {
        io_text(&e, errno);
        close(dir);
        goto fail;
    }
    if (!S_ISDIR(st.st_mode)) {
        ge_ds_cat(&e, "dossier des tâches invalide");
        close(dir);
        goto fail;
    }
    int fd = openat(dir, ".job.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0 || fstat(fd, &st) != 0) {
        io_text(&e, errno);
        if (fd >= 0) close(fd);
        close(dir);
        goto fail;
    }
    if (!S_ISREG(st.st_mode)) ge_ds_cat(&e, "verrou de tâche invalide");
    else if (!(st.st_nlink == 1 && (st.st_mode & 077) == 0 && st.st_uid == geteuid()))
        ge_ds_cat(&e, "verrou de tâche non privé");
    else if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int x = errno;
        ge_ds_cat(top, "une tâche récepteur est déjà en cours");
        ge_ds_cat(err, "une tâche récepteur est déjà en cours: ");
        if (x == EWOULDBLOCK) ge_ds_cat(err, "lock acquisition failed because the operation would block");
        else io_text(err, x);
        close(fd);
        close(dir);
        return false;
    }
    if (e.len) {
        close(fd);
        close(dir);
        goto fail;
    }
    g->dir = dir;
    g->lock = fd;
    return true;
fail:
    ge_ds_catn(err, e.s ? e.s : "", e.len);
    ge_ds_catn(top, e.s ? e.s : "", e.len);
    ge_ds_free(&e);
    return false;
}

/* `symlink_metadata(p)` rend NotFound. */
static bool absent(int dirfd, const char *name)
{
    struct stat st;
    return fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT;
}

bool st_rxj_queue_job(const char *directory, const st_rxj_job *j, const uint8_t *b, size_t n, ge_ds *err, ge_ds *top)
{
    st_rxj_guard g;
    if (!st_rxj_job_lock(directory, &g, err, top)) return false;
    ge_ds e = {0};
    char *leaf = nullptr;
    if (!absent(g.dir, JOB) || !absent(g.dir, RUNNING)) {
        ge_ds_cat(&e, "une tâche récepteur attend déjà ou ne peut être inspectée");
        goto fail;
    }
    leaf = guard_firmware(j, directory, &e);
    if (!leaf) goto fail;
    char sha[65];
    st_upd_sha256_hex(b, n, sha);
    if (!((uint64_t)n == j->size && j->size <= ST_FW_MAX_SUF_BYTES && s_eq(&j->sha256, sha, 64))) {
        ge_ds_cat(&e, "firmware différent de la tâche");
        goto fail;
    }
    int fd = openat(g.dir, leaf, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    int x = fd < 0 ? errno : write_all(fd, b, n);
    if (!x && fsync(fd)) x = errno;
    if (fd >= 0) close(fd);
    if (!x) x = sync_dir(g.dir);
    if (x) {
        io_text(&e, x);
        goto fail;
    }
    if (!write_job(g.dir, JOB, j, &e)) goto fail;
    free(leaf);
    st_rxj_guard_release(&g);
    return true;
fail:
    free(leaf);
    ge_ds_catn(err, e.s ? e.s : "", e.len);
    ge_ds_catn(top, e.s ? e.s : "", e.len);
    ge_ds_free(&e);
    st_rxj_guard_release(&g);
    return false;
}

/* ==== ResultDirectory ====================================================================== */

bool st_rxj_results_create(const char *logical, st_rxj_results *out, ge_ds *err)
{
    int fd = st_ad_create(logical);
    if (fd < 0) {
        ad_text(err, fd);
        out->fd = -1;
        return false;
    }
    out->fd = fd;
    return true;
}

void st_rxj_results_close(st_rxj_results *d)
{
    if (d->fd >= 0) close(d->fd);
    d->fd = -1;
}

bool st_rxj_admit_order(const st_rxj_results *d, int64_t id, const sj *body, ge_ds *err)
{
    if (!(id > 0 && !str_eq(idx(body, "state"), "running"))) {
        ge_ds_cat(err, "ordre déjà lancé ou identifiant invalide");
        return false;
    }
    char a[64], b[80];
    snprintf(a, sizeof a, "result-%lld.json", (long long)id);
    snprintf(b, sizeof b, "history/%s", a);
    if (!absent(d->fd, a) || !absent(d->fd, b)) {
        ge_ds_cat(err, "résultat présent ou stockage incertain : rejeu interdit");
        return false;
    }
    struct stat st;
    if (fstatat(d->fd, "history", &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            ge_ds_cat(err, "historique non ordinaire");
            return false;
        }
    } else if (errno != ENOENT) {
        io_text(err, errno);
        return false;
    }
    return true;
}

/* `result_bytes(file)` : 0, ou -1 et le texte dans err. */
static bool result_bytes(int fd, uint8_t **out, size_t *n, ge_ds *err)
{
    struct stat st;
    if (fstat(fd, &st) != 0) {
        io_text(err, errno);
        return false;
    }
    if ((uint64_t)st.st_size > MAX64K) {
        ge_ds_cat(err, "résultat trop long");
        return false;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        io_text(err, errno);
        return false;
    }
    int e = read_bounded(fd, MAX64K + 1, out, n);
    if (e) {
        io_text(err, e);
        return false;
    }
    if (*n > MAX64K) {
        free(*out);
        *out = nullptr;
        ge_ds_cat(err, "résultat trop long");
        return false;
    }
    return true;
}

static void snap_free(st_rxj_snapshot *s)
{
    free(s->name);
    if (s->fd >= 0) close(s->fd);
    s->name = nullptr;
    s->fd = -1;
}

/* `snapshot(name)` : vrai, ou faux et `{e:#}`. */
static bool snapshot(const st_rxj_results *d, const char *name, st_rxj_snapshot *s, uint8_t **bytes, size_t *n,
                     ge_ds *err)
{
    *s = (st_rxj_snapshot){.fd = -1};
    if (!st_rxj_file_name_ok(name, strlen(name))) {
        ge_ds_cat(err, "nom de résultat invalide");
        return false;
    }
    int fd = openat(d->fd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        io_text(err, errno);
        if (fd >= 0) close(fd);
        return false;
    }
    s->fd = fd;
    if (!S_ISREG(st.st_mode)) {
        ge_ds_cat(err, "résultat non ordinaire");
        goto fail;
    }
    if (st.st_nlink != 1) {
        if (st.st_nlink != 2) {
            ge_ds_cat(err, "nombre de liens du résultat inattendu");
            goto fail;
        }
        int h = st_ad_child(d->fd, "history");
        if (h < 0) {
            io_text(err, -h);
            goto fail;
        }
        struct stat r;
        int x = fstatat(h, name, &r, AT_SYMLINK_NOFOLLOW) ? errno : 0;
        close(h);
        if (x) {
            io_text(err, x);
            goto fail;
        }
        if (!(S_ISREG(r.st_mode) && r.st_dev == st.st_dev && r.st_ino == st.st_ino)) {
            ge_ds_cat(err, "liens étrangers au résultat");
            goto fail;
        }
    }
    if (!result_bytes(fd, bytes, n, err)) goto fail;
    SHA256(*bytes, *n, s->digest);
    s->name = st_strdup(name);
    if (!s->name) {
        free(*bytes);
        ge_ds_cat(err, "mémoire épuisée");
        goto fail;
    }
    return true;
fail:
    snap_free(s);
    return false;
}

void st_rxj_pending_free(st_rxj_pitem *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        snap_free(&v[i].snap);
        st_rxj_result_free(&v[i].r);
    }
    free(v);
}

/* `s.parse::<i64>()` puis `name == format!("result-{id}.json")`. */
static bool result_id(const char *name, int64_t *id)
{
    size_t n = strlen(name);
    if (n < 13 || strncmp(name, "result-", 7) || strcmp(name + n - 5, ".json")) return false;
    const char *p = name + 7, *e = name + n - 5;
    if (p == e || *p == '0' || *p < '0' || *p > '9') return false; /* forme canonique positive */
    int64_t v = 0;
    for (; p < e; p++) {
        if (*p < '0' || *p > '9' || ckd_mul(&v, v, 10) || ckd_add(&v, v, *p - '0')) return false;
    }
    *id = v;
    return v > 0;
}

bool st_rxj_pending(const st_rxj_results *d, const char *pipeline, size_t entry_limit, size_t result_limit,
                    st_rxj_pitem **v, size_t *n, ge_ds *err)
{
    *v = nullptr;
    *n = 0;
    int fd = openat(d->fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!dir) {
        io_text(err, errno);
        if (fd >= 0) close(fd);
        return false;
    }
    size_t seen = 0, cap = 0;
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *de = readdir(dir);
        if (!de) {
            if (errno) {
                io_text(err, errno);
                ok = false;
            }
            break;
        }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (seen++ >= entry_limit) {
            ge_ds_cat(err, "inventaire des résultats incomplet : trop d'entrées");
            ok = false;
            break;
        }
        bool reg = de->d_type == DT_REG;
        if (de->d_type == DT_UNKNOWN) {
            struct stat st;
            if (fstatat(d->fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
                io_text(err, errno);
                ok = false;
                break;
            }
            reg = S_ISREG(st.st_mode);
        }
        if (!reg || !ge_utf8_valid(de->d_name, strlen(de->d_name))) continue;
        int64_t id;
        if (!result_id(de->d_name, &id)) continue;
        st_rxj_snapshot s;
        uint8_t *b;
        size_t bn;
        if (!snapshot(d, de->d_name, &s, &b, &bn, err)) {
            ok = false;
            break;
        }
        st_rxj_result r;
        bool parsed = st_rxj_result_from_slice((const char *)b, bn, &r);
        free(b);
        if (!parsed) {
            snap_free(&s);
            continue;
        }
        if (!s_eq(&r.pipeline, pipeline, strlen(pipeline)) || r.receiver_update_id != id) {
            snap_free(&s);
            st_rxj_result_free(&r);
            continue;
        }
        if (*n >= result_limit) {
            snap_free(&s);
            st_rxj_result_free(&r);
            ge_ds_cat(err, "inventaire des résultats incomplet : trop de résultats");
            ok = false;
            break;
        }
        if (*n == cap) {
            size_t nc = cap ? cap * 2 : 8;
            st_rxj_pitem *x = realloc(*v, nc * sizeof *x);
            if (!x) {
                snap_free(&s);
                st_rxj_result_free(&r);
                ge_ds_cat(err, "mémoire épuisée");
                ok = false;
                break;
            }
            *v = x;
            cap = nc;
        }
        (*v)[(*n)++] = (st_rxj_pitem){s, r};
    }
    closedir(dir);
    if (!ok) {
        st_rxj_pending_free(*v, *n);
        *v = nullptr;
        *n = 0;
    }
    return ok;
}

/* `unchanged(path)` : dirfd/name comparé au fichier tenu. */
static bool unchanged(const st_rxj_snapshot *s, int dirfd, const char *name, ge_ds *err)
{
    struct stat cur, held;
    if (fstatat(dirfd, name, &cur, AT_SYMLINK_NOFOLLOW) != 0 || fstat(s->fd, &held) != 0) {
        io_text(err, errno);
        return false;
    }
    if (!S_ISREG(cur.st_mode)) {
        ge_ds_cat(err, "résultat remplacé par un fichier non ordinaire");
        return false;
    }
    if (cur.st_dev != held.st_dev || cur.st_ino != held.st_ino) {
        ge_ds_cat(err, "identité du résultat changée");
        return false;
    }
    uint8_t *b;
    size_t n;
    if (!result_bytes(s->fd, &b, &n, err)) return false;
    uint8_t dg[32];
    SHA256(b, n, dg);
    free(b);
    if (memcmp(dg, s->digest, 32)) {
        ge_ds_cat(err, "contenu du résultat changé");
        return false;
    }
    return true;
}

bool st_rxj_archive(const st_rxj_results *d, const st_rxj_snapshot *s, ge_ds *err)
{
    if (!unchanged(s, d->fd, s->name, err)) return false;
    if (mkdirat(d->fd, "history", 0777) == 0) {
        if (fsync(d->fd)) {
            io_text(err, errno);
            return false;
        }
    } else if (errno != EEXIST) {
        io_text(err, errno);
        return false;
    }
    int h = st_ad_child(d->fd, "history");
    if (h < 0) {
        io_text(err, -h);
        return false;
    }
    bool ok = false;
    if (linkat(d->fd, s->name, h, s->name, 0) != 0) {
        if (errno != EEXIST) {
            io_text(err, errno);
            goto out;
        }
        if (!unchanged(s, h, s->name, err)) goto out;
    }
    if (fsync(h)) {
        io_text(err, errno);
        goto out;
    }
    if (!unchanged(s, h, s->name, err) || !unchanged(s, d->fd, s->name, err)) goto out;
    if (unlinkat(d->fd, s->name, 0) || fsync(d->fd)) {
        io_text(err, errno);
        goto out;
    }
    ok = true;
out:
    close(h);
    return ok;
}

/* ==== Liaison au récepteur (`open_and`) ===================================================== */

/* `tokio::net::TcpStream::connect(addr)` (bloquant) : fd ou -1 et le texte de l'erreur. */
static int tcp_connect(const char *addr, ge_ds *err)
{
    struct sockaddr_storage a[16];
    socklen_t al[16];
    size_t na = 0;
    const char *colon = strrchr(addr, ':');
    if (!colon) {
        ge_ds_cat(err, "invalid socket address");
        return -1;
    }
    char *host = st_strndup(addr, (size_t)(colon - addr));
    if (!host) return -1;
    /* `u16::from_str` : « + » en tête permis, chiffres seulement */
    const char *ps = colon + 1;
    if (*ps == '+') ps++;
    unsigned long port = 0;
    bool pok = *ps != 0;
    for (const char *q = ps; pok && *q; q++)
        pok = *q >= '0' && *q <= '9' && !ckd_mul(&port, port, 10ul) && !ckd_add(&port, port, (unsigned long)(*q - '0')) &&
              port <= 65535;
    size_t hl = strlen(host);
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port)};
    bool literal = pok && colon[1] != '+';
    if (literal && inet_pton(AF_INET, host, &v4.sin_addr) == 1) {
        memcpy(&a[0], &v4, sizeof v4);
        al[na++] = sizeof v4;
    } else if (literal && hl > 2 && host[0] == '[' && host[hl - 1] == ']') {
        host[hl - 1] = 0;
        if (inet_pton(AF_INET6, host + 1, &v6.sin6_addr) == 1) {
            memcpy(&a[0], &v6, sizeof v6);
            al[na++] = sizeof v6;
        }
        host[hl - 1] = ']';
    }
    if (!na) {
        if (!pok) {
            ge_ds_cat(err, "invalid port value");
            free(host);
            return -1;
        }
        /* Avant la boucle : le serveur de noms a 10 s, le démarrage de la Station n'attend pas plus. */
        st_addrs ad;
        char *why = nullptr;
        if (hl > 2 && host[0] == '[' && host[hl - 1] == ']') {
            memmove(host, host + 1, hl - 2);
            host[hl - 2] = 0;
        }
        int r = st_resolve_wait(host, (uint16_t)port, 10000, -1, &ad, &why);
        if (r != 0) {
            if (r == -2)
                ge_ds_cat(err, "failed to lookup address information: pas de réponse du serveur de noms en 10 s");
            else
                ge_ds_cat(err, why ? why : "mémoire épuisée");
            free(why);
            free(host);
            return -1;
        }
        for (; na < ad.n; na++) {
            a[na] = ad.a[na];
            al[na] = ad.l[na];
        }
    }
    free(host);
    int last = 0;
    for (size_t i = 0; i < na; i++) {
        int fd = socket(a[i].ss_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            last = errno;
            continue;
        }
        int r;
        do r = connect(fd, (struct sockaddr *)&a[i], al[i]);
        while (r != 0 && errno == EINTR);
        if (r == 0) return fd;
        last = errno;
        close(fd);
    }
    if (!na) ge_ds_cat(err, "could not resolve to any address");
    else io_text(err, last);
    return -1;
}

/* `struct termios2` du noyau (ioctl TCGETS2/TCSETS2), comme serialport 4.10 sous Linux. */
struct mj_termios2 {
    tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
    cc_t c_line;
    cc_t c_cc[19];
    speed_t c_ispeed, c_ospeed;
};
#define MJ_TCGETS2 _IOR('T', 0x2A, struct mj_termios2)
#define MJ_TCSETS2 _IOW('T', 0x2B, struct mj_termios2)
#define MJ_BOTHER 0010000
#define MJ_CBAUD 0010017
#define MJ_CIBAUD 002003600000

/* `nix::errno::Errno::desc` (nix 0.26.4, table de Linux), texte des erreurs de serialport. */
static const char *nix_desc(int e)
{
    switch (e) {
    case EPERM: return "Operation not permitted";
    case ENOENT: return "No such file or directory";
    case ESRCH: return "No such process";
    case EINTR: return "Interrupted system call";
    case EIO: return "I/O error";
    case ENXIO: return "No such device or address";
    case E2BIG: return "Argument list too long";
    case ENOEXEC: return "Exec format error";
    case EBADF: return "Bad file number";
    case ECHILD: return "No child processes";
    case EAGAIN: return "Try again";
    case ENOMEM: return "Out of memory";
    case EACCES: return "Permission denied";
    case EFAULT: return "Bad address";
    case ENOTBLK: return "Block device required";
    case EBUSY: return "Device or resource busy";
    case EEXIST: return "File exists";
    case EXDEV: return "Cross-device link";
    case ENODEV: return "No such device";
    case ENOTDIR: return "Not a directory";
    case EISDIR: return "Is a directory";
    case EINVAL: return "Invalid argument";
    case ENFILE: return "File table overflow";
    case EMFILE: return "Too many open files";
    case ENOTTY: return "Not a typewriter";
    case ETXTBSY: return "Text file busy";
    case EFBIG: return "File too large";
    case ENOSPC: return "No space left on device";
    case ESPIPE: return "Illegal seek";
    case EROFS: return "Read-only file system";
    case EMLINK: return "Too many links";
    case EPIPE: return "Broken pipe";
    case EDOM: return "Math argument out of domain of func";
    case ERANGE: return "Math result not representable";
    case EDEADLK: return "Resource deadlock would occur";
    case ENAMETOOLONG: return "File name too long";
    case ENOLCK: return "No record locks available";
    case ENOSYS: return "Function not implemented";
    case ENOTEMPTY: return "Directory not empty";
    case ELOOP: return "Too many symbolic links encountered";
    case ENOMSG: return "No message of desired type";
    case EIDRM: return "Identifier removed";
    case EINPROGRESS: return "Operation now in progress";
    case EALREADY: return "Operation already in progress";
    case ENOTSOCK: return "Socket operation on non-socket";
    case EDESTADDRREQ: return "Destination address required";
    case EMSGSIZE: return "Message too long";
    case EPROTOTYPE: return "Protocol wrong type for socket";
    case ENOPROTOOPT: return "Protocol not available";
    case EPROTONOSUPPORT: return "Protocol not supported";
    case ESOCKTNOSUPPORT: return "Socket type not supported";
    case EPFNOSUPPORT: return "Protocol family not supported";
    case EAFNOSUPPORT: return "Address family not supported by protocol";
    case EADDRINUSE: return "Address already in use";
    case EADDRNOTAVAIL: return "Cannot assign requested address";
    case ENETDOWN: return "Network is down";
    case ENETUNREACH: return "Network is unreachable";
    case ENETRESET: return "Network dropped connection because of reset";
    case ECONNABORTED: return "Software caused connection abort";
    case ECONNRESET: return "Connection reset by peer";
    case ENOBUFS: return "No buffer space available";
    case EISCONN: return "Transport endpoint is already connected";
    case ENOTCONN: return "Transport endpoint is not connected";
    case ESHUTDOWN: return "Cannot send after transport endpoint shutdown";
    case ETOOMANYREFS: return "Too many references: cannot splice";
    case ETIMEDOUT: return "Connection timed out";
    case ECONNREFUSED: return "Connection refused";
    case EHOSTDOWN: return "Host is down";
    case EHOSTUNREACH: return "No route to host";
    case ECHRNG: return "Channel number out of range";
    case EL2NSYNC: return "Level 2 not synchronized";
    case EL3HLT: return "Level 3 halted";
    case EL3RST: return "Level 3 reset";
    case ELNRNG: return "Link number out of range";
    case EUNATCH: return "Protocol driver not attached";
    case ENOCSI: return "No CSI structure available";
    case EL2HLT: return "Level 2 halted";
    case EBADE: return "Invalid exchange";
    case EBADR: return "Invalid request descriptor";
    case EXFULL: return "Exchange full";
    case ENOANO: return "No anode";
    case EBADRQC: return "Invalid request code";
    case EBADSLT: return "Invalid slot";
    case EBFONT: return "Bad font file format";
    case ENOSTR: return "Device not a stream";
    case ENODATA: return "No data available";
    case ETIME: return "Timer expired";
    case ENOSR: return "Out of streams resources";
    case ENONET: return "Machine is not on the network";
    case ENOPKG: return "Package not installed";
    case EREMOTE: return "Object is remote";
    case ENOLINK: return "Link has been severed";
    case EADV: return "Advertise error";
    case ESRMNT: return "Srmount error";
    case ECOMM: return "Communication error on send";
    case EPROTO: return "Protocol error";
    case EMULTIHOP: return "Multihop attempted";
    case EDOTDOT: return "RFS specific error";
    case EBADMSG: return "Not a data message";
    case EOVERFLOW: return "Value too large for defined data type";
    case ENOTUNIQ: return "Name not unique on network";
    case EBADFD: return "File descriptor in bad state";
    case EREMCHG: return "Remote address changed";
    case ELIBACC: return "Can not access a needed shared library";
    case ELIBBAD: return "Accessing a corrupted shared library";
    case ELIBSCN: return ".lib section in a.out corrupted";
    case ELIBMAX: return "Attempting to link in too many shared libraries";
    case ELIBEXEC: return "Cannot exec a shared library directly";
    case EILSEQ: return "Illegal byte sequence";
    case ERESTART: return "Interrupted system call should be restarted";
    case ESTRPIPE: return "Streams pipe error";
    case EUSERS: return "Too many users";
    case EOPNOTSUPP: return "Operation not supported on transport endpoint";
    case ESTALE: return "Stale file handle";
    case EUCLEAN: return "Structure needs cleaning";
    case ENOTNAM: return "Not a XENIX named type file";
    case ENAVAIL: return "No XENIX semaphores available";
    case EISNAM: return "Is a named type file";
    case EREMOTEIO: return "Remote I/O error";
    case EDQUOT: return "Quota exceeded";
    case ENOMEDIUM: return "No medium found";
    case EMEDIUMTYPE: return "Wrong medium type";
    case ECANCELED: return "Operation canceled";
    case ENOKEY: return "Required key not available";
    case EKEYEXPIRED: return "Key has expired";
    case EKEYREVOKED: return "Key has been revoked";
    case EKEYREJECTED: return "Key was rejected by service";
    case EOWNERDEAD: return "Owner died";
    case ENOTRECOVERABLE: return "State not recoverable";
    case ERFKILL: return "Operation not possible due to RF-kill";
    default: return "Unknown errno";
    }
}

/* `apply::open_serial(device, baud)` : serialport 4.10 (`TTYPort::open`), texte de nix. */
static int serial_open(const char *dev, uint32_t baud, ge_ds *err)
{
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        ge_ds_cat(err, nix_desc(errno));
        return -1;
    }
    struct termios t, back;
    struct mj_termios2 t2;
    const char *why = nullptr;
    int e = 0;
    if (ioctl(fd, TIOCEXCL) != 0) {
        e = errno;
    } else if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        e = errno;
        if (e == EWOULDBLOCK) why = "Unable to acquire exclusive lock on serial port";
    } else if (tcgetattr(fd, &t) != 0) {
        e = errno;
    }
    if (!e) {
        t.c_cflag |= CREAD | CLOCAL;
        cfmakeraw(&t);
        if (tcsetattr(fd, TCSANOW, &t) != 0 || tcgetattr(fd, &back) != 0) {
            e = errno;
        } else if (back.c_iflag != t.c_iflag || back.c_oflag != t.c_oflag || back.c_lflag != t.c_lflag ||
                   back.c_cflag != t.c_cflag) {
            e = -1;
            why = "Settings did not apply correctly";
        }
    }
    if (!e && fcntl(fd, F_SETFL, 0) != 0) e = errno;
    if (!e && ioctl(fd, MJ_TCGETS2, &t2) != 0) e = errno;
    if (!e) {
        t2.c_cflag &= ~(tcflag_t)(PARENB | PARODD | CMSPAR | CRTSCTS | CSIZE | CSTOPB);
        t2.c_iflag &= ~(tcflag_t)(INPCK | IGNPAR | IXON | IXOFF | IXANY);
        t2.c_cflag |= CS8;
        t2.c_cflag &= ~(tcflag_t)(MJ_CBAUD | MJ_CIBAUD);
        t2.c_cflag |= MJ_BOTHER;
        t2.c_ispeed = t2.c_ospeed = baud;
        if (ioctl(fd, MJ_TCSETS2, &t2) != 0) e = errno;
    }
    if (e) {
        ge_ds_cat(err, why ? why : nix_desc(e));
        close(fd);
        return -1;
    }
    return fd;
}

int st_rxj_open_link(const char *target, uint32_t baud, ge_ds *err)
{
    if (!strncmp(target, "tcp:", 4)) {
        ge_ds e = {0};
        int fd = tcp_connect(target + 4, &e);
        if (fd < 0) st_ds_printf(err, "connexion à %s: %s", target + 4, e.s ? e.s : "");
        ge_ds_free(&e);
        return fd;
    }
    return serial_open(target, baud, err);
}

/* ==== Procédures (`run_septentrio`, `run_unicore`) ========================================= */

/* `Outcome` : (ok, envoyé, avant, après, message, journal). */
typedef struct {
    bool ok, interrupted;
    uint64_t sent;
    st_rxj_s before, after, msg;
    sj *journal;
} outcome;

static void outcome_free(outcome *o)
{
    s_free(&o->before);
    s_free(&o->after);
    s_free(&o->msg);
    sj_free(o->journal);
    *o = (outcome){0};
}

static sj *fs_json(const st_fw_s *s) { return s->p ? sj_strn(s->p, s->n) : sj_null(); }

static void fs_copy(st_rxj_s *d, const st_fw_s *s)
{
    if (s->p) (void)s_set(d, s->p, s->n);
}

static bool add(sj *o, const char *k, sj *v)
{
    if (!o) {
        sj_free(v);
        return false;
    }
    return sj_set(o, k, v);
}

/* Septentrio : `RxLogin::load`, liaison, `firmware::upgrade`, journal. Faux et `{e:#}`. */
static bool do_septentrio(const char *name, const uint8_t *bytes, size_t n, const char *sha, const char *target,
                          uint32_t baud, const char *expect_version, const char *expect_product, const char *config_dir,
                          const char *order, outcome *out, ge_ds *err)
{
    st_rxlogin login = {0};
    int lr = st_rxlogin_load(&login, config_dir, err);
    if (lr < 0) return false;
    int fd = st_rxj_open_link(target, baud, err);
    if (fd < 0) {
        if (lr == 1) st_rxlogin_free(&login);
        return false;
    }
    st_suf suf = {.name = (char *)name, .size = n, .bytes = (uint8_t *)bytes};
    memcpy(suf.sha256, sha, 65);
    st_fw_options o = st_fw_options_default();
    o.expect_version = expect_version;
    o.expect_product = expect_product;
    o.login = lr == 1 ? &login : nullptr;
    st_rxlink l;
    st_rxlink_fd(&l, fd, -1);
    st_fw_report r = {0};
    int rc = st_fw_upgrade(&l, &suf, &o, &r, err);
    close(fd);
    if (lr == 1) st_rxlogin_free(&login);
    if (rc != 0) {
        out->interrupted = r.command_started;
        out->sent = r.bytes_sent;
        return false;
    }
    sj *j = sj_obj();
    bool ok = add(j, "at_utc", now_secs_json()) && add(j, "device", sj_str(target)) && add(j, "file", sj_str(r.file)) &&
              add(j, "size", sj_u64(r.size)) && add(j, "sha256", sj_str(r.sha256)) &&
              add(j, "product", fs_json(&r.before.product)) && add(j, "before", fs_json(&r.before.firmware)) &&
              add(j, "after", r.has_after ? fs_json(&r.after.firmware) : sj_null()) &&
              add(j, "bytes_sent", sj_u64(r.bytes_sent)) && add(j, "ok", sj_bool(r.ok)) &&
              add(j, "message", sj_strn(r.message.p ? r.message.p : "", r.message.n)) && add(j, "order", sj_str(order));
    *out = (outcome){.ok = r.ok, .sent = r.bytes_sent, .journal = j};
    fs_copy(&out->before, &r.before.firmware);
    if (r.has_after) fs_copy(&out->after, &r.after.firmware);
    (void)s_set(&out->msg, r.message.p ? r.message.p : "", r.message.n);
    st_fw_report_free(&r);
    if (!ok) {
        outcome_free(out);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    return true;
}

/* `expect_build` : chiffres en tête de ce qui suit « Build » (sinon de toute la version),
 * `parse::<u64>().ok()`. */
static bool build_of(const char *v, uint64_t *b)
{
    const char *p = strstr(v, "Build");
    p = p ? p + 5 : v;
    uint64_t x = 0;
    size_t k = 0;
    for (; p[k] >= '0' && p[k] <= '9'; k++)
        if (ckd_mul(&x, x, 10u) || ckd_add(&x, x, (uint64_t)(p[k] - '0'))) return false;
    *b = x;
    return k > 0;
}

/* `eq_ignore_ascii_case`. */
static bool eq_ci(const char *a, const char *b)
{
    size_t n = strlen(a);
    if (n != strlen(b)) return false;
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return true;
}

/* Unicore : produit du paquet, liaison, `firmware_unicore::upgrade`, journal. */
static bool do_unicore(const char *name, const uint8_t *bytes, size_t n, const char *sha, const char *target,
                       uint32_t baud, const char *product, const char *version, outcome *out, ge_ds *err)
{
    char *pp = st_fwu_pkg_product(bytes, n);
    const char *got = pp ? pp : "";
    if (!eq_ci(got, product)) {
        sj *j = sj_obj();
        bool ok = add(j, "file", sj_str(name)) && add(j, "ok", sj_bool(false)) && add(j, "order", sj_str("hub")) &&
                  add(j, "message", sj_str("produit du paquet différent"));
        *out = (outcome){.journal = j};
        ge_ds m = {0};
        st_ds_printf(&m, "paquet fait pour %s, ordre pour %s : rien n'a été envoyé", got, product);
        (void)s_set(&out->msg, m.s, m.len);
        ge_ds_free(&m);
        free(pp);
        if (!ok) {
            outcome_free(out);
            ge_ds_cat(err, "mémoire épuisée");
        }
        return ok;
    }
    st_pkg pkg = {.name = (char *)name, .size = n, .product = pp, .bytes = (uint8_t *)bytes};
    memcpy(pkg.sha256, sha, 65);
    st_fwu_options o = st_fwu_options_default();
    o.has_build = build_of(version, &o.expect_build);
    int fd = st_rxj_open_link(target, baud, err);
    if (fd < 0) {
        free(pp);
        return false;
    }
    st_rxlink l;
    st_rxlink_fd(&l, fd, -1);
    st_fwu_report r = {0};
    int rc = st_fwu_upgrade(&l, &pkg, &o, &r, err);
    close(fd);
    free(pp);
    if (rc != 0) {
        out->interrupted = r.command_started;
        out->sent = r.bytes_sent;
        return false;
    }
    sj *j = sj_obj();
    bool ok = add(j, "at_utc", now_secs_json()) && add(j, "device", sj_str(target)) && add(j, "file", sj_str(r.file)) &&
              add(j, "size", sj_u64(r.size)) && add(j, "sha256", sj_str(r.sha256)) &&
              add(j, "product", sj_str(r.product ? r.product : "")) &&
              add(j, "before", r.has_before ? fs_json(&r.before.firmware) : sj_null()) &&
              add(j, "after", r.has_after ? fs_json(&r.after.firmware) : sj_null()) &&
              add(j, "packets", sj_u64(r.packets)) && add(j, "resent", sj_u64(r.resent)) &&
              add(j, "bytes_sent", sj_u64(r.bytes_sent)) && add(j, "verified", sj_bool(r.verified)) &&
              add(j, "ok", sj_bool(r.ok)) && add(j, "message", sj_strn(r.message.p ? r.message.p : "", r.message.n)) &&
              add(j, "order", sj_str("hub"));
    *out = (outcome){.ok = r.ok, .sent = r.bytes_sent, .journal = j};
    if (r.has_before) fs_copy(&out->before, &r.before.firmware);
    if (r.has_after) fs_copy(&out->after, &r.after.firmware);
    (void)s_set(&out->msg, r.message.p ? r.message.p : "", r.message.n);
    st_fwu_report_free(&r);
    if (!ok) {
        outcome_free(out);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    return true;
}

static const char *state_of(const outcome *o) { return o->ok ? "installed" : o->sent == 0 ? "refused" : "failed"; }

/* ==== run_pending ========================================================================== */

/* `WatchdogKeepalive` : WATCHDOG=1 toutes les 20 s (premier battement tout de suite) le temps de
 * l'opération ; rien sans NOTIFY_SOCKET. Propre au C : si un arrêt attend la fin de l'opération
 * (signal retenu par st_rxj_run_pending), le délai d'arrêt de systemd est prolongé. */
typedef struct {
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    clockid_t clock;
    bool stop, on;
} keepalive;

static void *ka_main(void *arg)
{
    keepalive *k = arg;
    pthread_mutex_lock(&k->mu);
    while (!k->stop) {
        st_sd_notify("WATCHDOG=1");
        sigset_t s;
        if (sigpending(&s) == 0 && (sigismember(&s, SIGTERM) == 1 || sigismember(&s, SIGINT) == 1))
            st_sd_notify("EXTEND_TIMEOUT_USEC=60000000");
        struct timespec ts;
        clock_gettime(k->clock, &ts);
        ts.tv_sec += 20;
        while (!k->stop && pthread_cond_timedwait(&k->cv, &k->mu, &ts) == 0) {
        }
    }
    pthread_mutex_unlock(&k->mu);
    return nullptr;
}

static void ka_start(keepalive *k)
{
    *k = (keepalive){0};
    pthread_mutex_init(&k->mu, nullptr);
    k->clock = CLOCK_REALTIME;
    pthread_condattr_t a;
    if (pthread_condattr_init(&a) == 0) {
        if (pthread_condattr_setclock(&a, CLOCK_MONOTONIC) == 0) k->clock = CLOCK_MONOTONIC;
        pthread_cond_init(&k->cv, &a);
        pthread_condattr_destroy(&a);
    } else {
        pthread_cond_init(&k->cv, nullptr);
    }
    if (getenv("NOTIFY_SOCKET")) k->on = pthread_create(&k->th, nullptr, ka_main, k) == 0;
}

static void ka_stop(keepalive *k)
{
    if (k->on) {
        pthread_mutex_lock(&k->mu);
        k->stop = true;
        pthread_cond_signal(&k->cv);
        pthread_mutex_unlock(&k->mu);
        pthread_join(k->th, nullptr);
    }
    pthread_mutex_destroy(&k->mu);
    pthread_cond_destroy(&k->cv);
}

static void result_init(st_rxj_result *r, const st_rxj_job *j, const char *state)
{
    *r = (st_rxj_result){.receiver_update_id = j->receiver_update_id, .at = st_rxj_now()};
    (void)s_set(&r->pipeline, S(&j->pipeline), j->pipeline.n);
    (void)s_set(&r->state, state, strlen(state));
}

static void set_reason(st_rxj_result *r, const char *p, size_t n)
{
    s_free(&r->reason);
    (void)s_set(&r->reason, p, n);
}

/* Le compteur porte sur les blocs entièrement remis à la liaison. */
static void interrupted_result(st_rxj_result *r, const outcome *o, const char *cause)
{
    ge_ds text = {0};
    if (!o->interrupted) {
        st_ds_printf(&text, "liaison avec le récepteur : %s ; rien n'a été envoyé", cause ? cause : "");
        if (!text.oom) set_reason(r, text.s, text.len);
        ge_ds_free(&text);
        return;
    }
    s_free(&r->state);
    (void)s_set(&r->state, "failed", 6);
    ge_ds_cat(&text, "mise à jour interrompue");
    if (o->sent) st_ds_printf(&text, " après au moins %llu octets", (unsigned long long)o->sent);
    else ge_ds_cat(&text, ", quantité envoyée inconnue");
    if(cause && *cause) st_ds_printf(&text, " (%s)", cause);
    ge_ds_cat(&text, ", vérifier le récepteur");
    if (!text.oom) set_reason(r, text.s, text.len);
    ge_ds_free(&text);
}

/* Dernière seconde représentable par chrono (+262142-12-31T23:59:59Z). */
#define CHRONO_MAX_SECS INT64_C(8210266876799)

/* `execute(job, config_dir, directory, guard, cfg)`. */
static void execute(const st_rxj_job *j, const char *config_dir, const char *logical, const st_rxj_guard *g,
                    const st_config *cfg, st_rxj_result *r)
{
    result_init(r, j, "refused");
    (void)s_set(&r->reason, "", 0);
    st_utc until = j->not_after;
    bool over = ckd_add(&until.secs, until.secs, (int64_t)900) || until.secs > CHRONO_MAX_SECS;
    if (over || utc_cmp(st_rxj_now(), until) > 0) {
        const char *m = "fenêtre de l'ordre dépassée au redémarrage : rien n'a été envoyé";
        set_reason(r, m, strlen(m));
        return;
    }
    ge_ds e = {0}, t = {0};
    if (!st_rxj_authorize_restart(j, cfg, st_rxj_now(), &e)) {
        st_ds_printf(&t, "autorisation au redémarrage refusée (%s) : rien n'a été envoyé", e.s ? e.s : "");
        set_reason(r, t.s, t.len);
        goto out;
    }
    uint8_t *bytes = nullptr;
    size_t n = 0;
    char *leaf = guard_firmware(j, logical, &e);
    bool rd_ok = leaf && st_rxj_read_firmware(g->dir, leaf, j->size, &bytes, &n, &e);
    free(leaf);
    if (!rd_ok) {
        st_ds_printf(&t, "fichier téléchargé illisible (%s) : rien n'a été envoyé", e.s ? e.s : "");
        set_reason(r, t.s, t.len);
        goto out;
    }
    char sha[65];
    st_upd_sha256_hex(bytes, n, sha);
    if ((uint64_t)n != j->size || !s_eq(&j->sha256, sha, 64)) {
        const char *m = "fichier altéré depuis le téléchargement (taille ou SHA-256) : rien n'a été envoyé";
        set_reason(r, m, strlen(m));
        free(bytes);
        goto out;
    }
    st_log("warn", LOGT, "récepteur : mise à jour %s %s %s sur %s (ordre du hub n° %lld)", S(&j->brand), S(&j->product),
           S(&j->version), S(&j->target), (long long)j->receiver_update_id);
    outcome o = {0};
    bool ok;
    if (s_eq(&j->brand, "septentrio", 10)) {
        ok = do_septentrio(S(&j->file_name), bytes, n, S(&j->sha256), S(&j->target), j->baud, S(&j->version),
                           S(&j->product), config_dir, "hub", &o, &e);
    } else if (s_eq(&j->brand, "unicore", 7)) {
        ok = do_unicore(S(&j->file_name), bytes, n, S(&j->sha256), S(&j->target), j->baud, S(&j->product),
                        S(&j->version), &o, &e);
    } else {
        ok = false;
        st_ds_printf(&e, "marque non prise en charge : %s", S(&j->brand));
    }
    free(bytes);
    if (ok) {
        st_fw_journal_value(config_dir, o.journal);
        r->before = o.before;
        r->after = o.after;
        o.before = o.after = (st_rxj_s){0};
        s_free(&r->state);
        (void)s_set(&r->state, state_of(&o), strlen(state_of(&o)));
        set_reason(r, S(&o.msg), o.msg.n);
        outcome_free(&o);
    } else {
        interrupted_result(r, &o, e.s);
    }
    r->at = st_rxj_now();
    st_log("warn", LOGT, "récepteur : %s — %s", S(&r->state), S(&r->reason));
out:
    ge_ds_free(&e);
    ge_ds_free(&t);
}

/* Fin d'une tâche : résultat écrit, puis marqueur et firmware retirés. */
static void finish(const st_rxj_guard *g, const st_rxj_job *j, const char *logical, const st_rxj_result *r)
{
    ge_ds e = {0};
    if (write_result(g->dir, r, &e)) {
        (void)unlinkat(g->dir, RUNNING, 0);
        char *leaf = guard_firmware(j, logical, &e);
        if (leaf) (void)unlinkat(g->dir, leaf, 0);
        free(leaf);
    }
    ge_ds_free(&e);
}

bool st_rxj_run_pending(const char *state_dir, const char *config_dir, const st_config *cfg, st_rxj_result *out)
{
    char *d = path_join(state_dir, "receiver");
    if (!d) return false;
    bool some = false;
    struct stat st;
    st_rxj_guard g = {-1, -1};
    st_rxj_job job;
    if (lstat(d, &st) != 0) goto out;
    if (!S_ISDIR(st.st_mode)) {
        st_log("error", LOGT, "récepteur : dossier de tâches non ordinaire ; reprise refusée");
        goto out;
    }
    {
        ge_ds e = {0}, top = {0};
        bool locked = st_rxj_job_lock(d, &g, &e, &top);
        if (!locked) st_log("error", LOGT, "récepteur : tâche non acquise (%s)", top.s ? top.s : "");
        ge_ds_free(&e);
        ge_ds_free(&top);
        if (!locked) goto out;
    }
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d/%s", g.dir, RUNNING);
    sj *b = st_upd_read_json(path);
    if (b) {
        ge_ds je = {0};
        bool ok = st_rxj_job_from_value(b, &job, &je);
        ge_ds_free(&je);
        sj_free(b);
        if (ok) {
            result_init(out, &job, "failed");
            const char *m = "mise à jour interrompue (redémarrage pendant l'opération) : vérifier le récepteur";
            (void)s_set(&out->reason, m, strlen(m));
            finish(&g, &job, d, out);
            st_log("error", LOGT, "récepteur : %s", m);
            st_rxj_job_free(&job);
            some = true;
            goto out;
        }
    }
    if (fstatat(g.dir, RUNNING, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        st_log("error", LOGT, "récepteur : marqueur de tâche commencée illisible ; reprise refusée");
        goto out;
    }
    snprintf(path, sizeof path, "/proc/self/fd/%d/%s", g.dir, JOB);
    b = st_upd_read_json(path);
    if (!b) goto out;
    {
        ge_ds je = {0};
        bool ok = st_rxj_job_from_value(b, &job, &je);
        sj_free(b);
        if (!ok) st_log("error", LOGT, "récepteur : tâche illisible (%s) : écartée", je.s ? je.s : "");
        ge_ds_free(&je);
        if (!ok) {
            (void)renameat(g.dir, JOB, g.dir, "job.illisible.json");
            goto out;
        }
    }
    if (renameat(g.dir, JOB, g.dir, RUNNING) != 0) {
        st_rxj_job_free(&job);
        goto out;
    }
    if (sync_dir(g.dir) != 0) {
        st_log("error", LOGT, "récepteur : marqueur non synchronisé ; rien n'est envoyé");
        st_rxj_job_free(&job);
        goto out;
    }
    keepalive k;
    ka_start(&k);
    execute(&job, config_dir, d, &g, cfg, out);
    ka_stop(&k);
    finish(&g, &job, d, out);
    st_rxj_job_free(&job);
    some = true;
out:
    st_rxj_guard_release(&g);
    free(d);
    return some;
}

/* ==== flash_local ========================================================================== */

bool st_rxj_flash_local(const char *brand, const char *file_name, const uint8_t *bytes, size_t n, const char *target,
                        uint32_t baud, const char *expect_version, const char *config_dir, sj **out, ge_ds *err)
{
    *out = nullptr;
    char sha[65];
    st_upd_sha256_hex(bytes, n, sha);
    outcome o = {0};
    bool ok;
    if (!strcmp(brand, "septentrio")) {
        const char *ev = expect_version && expect_version[0] ? expect_version : nullptr;
        ok = do_septentrio(file_name, bytes, n, sha, target, baud, ev, nullptr, config_dir, "page", &o, err);
    } else if (!strcmp(brand, "unicore")) {
        char *product = st_fwu_pkg_product(bytes, n);
        if (!product) {
            ge_ds_cat(err, "paquet Unicore sans produit lisible dans l'en-tête");
            return false;
        }
        ok = do_unicore(file_name, bytes, n, sha, target, baud, product, expect_version ? expect_version : "", &o, err);
        free(product);
    } else {
        st_ds_printf(err, "marque non prise en charge : %s", brand);
        return false;
    }
    if (!ok) return false;
    (void)sj_set(o.journal, "order", sj_str("page"));
    st_fw_journal_value(config_dir, o.journal);
    const char *state = state_of(&o);
    st_log("warn", LOGT, "récepteur (maintenance) : %s — %s", state, S(&o.msg));
    sj *v = sj_obj();
    bool vok = add(v, "state", sj_str(state)) && add(v, "bytes_sent", sj_u64(o.sent)) &&
               add(v, "before_version", sstr(&o.before)) && add(v, "after_version", sstr(&o.after)) &&
               add(v, "reason", sstr(&o.msg)) && add(v, "sha256", sj_str(sha)) && add(v, "size", sj_u64(n));
    outcome_free(&o);
    if (!vok) {
        sj_free(v);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    *out = v;
    return true;
}

typedef struct {
    char *brand, *name, *target, *version, *dir;
    uint8_t *bytes;
    size_t n;
    uint32_t baud;
    bool ok;
    sj *v;
    ge_ds err;
    st_rxj_flash_done done;
    void *ctx;
} flash_t;

static void flash_free(flash_t *f)
{
    sj_free(f->v);
    ge_ds_free(&f->err);
    free(f->brand);
    free(f->name);
    free(f->target);
    free(f->version);
    free(f->dir);
    free(f->bytes);
    free(f);
}

static void flash_work(void *arg)
{
    flash_t *f = arg;
    f->ok = st_rxj_flash_local(f->brand, f->name, f->bytes, f->n, f->target, f->baud, f->version, f->dir, &f->v, &f->err);
}

static void flash_done(void *arg)
{
    flash_t *f = arg;
    st_firmware_end();
    f->done(f->ctx, f->ok, f->v, f->ok ? nullptr : (f->err.s ? f->err.s : ""));
    flash_free(f);
}

bool st_rxj_flash_start(struct event_base *base, const char *brand, const char *file_name, uint8_t *bytes, size_t n,
                        const char *target, uint32_t baud, const char *expect_version, const char *config_dir,
                        st_rxj_flash_done done, void *ctx)
{
    if (!st_firmware_begin()) {
        free(bytes);
        return false;
    }
    flash_t *f = calloc(1, sizeof *f);
    if (!f) {
        st_firmware_end();
        free(bytes);
        return false;
    }
    *f = (flash_t){.brand = st_strdup(brand), .name = st_strdup(file_name), .target = st_strdup(target),
                   .version = expect_version ? st_strdup(expect_version) : nullptr, .dir = st_strdup(config_dir),
                   .bytes = bytes, .n = n, .baud = baud, .done = done, .ctx = ctx};
    if (!f->brand || !f->name || !f->target || !f->dir || (expect_version && !f->version) ||
        st_bg_run(base, flash_work, flash_done, f) != 0) {
        st_firmware_end();
        flash_free(f);
        return false;
    }
    return true;
}
