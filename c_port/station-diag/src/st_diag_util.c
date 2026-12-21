/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de diag.rs (parties pures) : lignes (`Check`), événements, durées, heures, niveaux des
 * lignes du service, texte des journaux et du rapport. */
#define _POSIX_C_SOURCE 200809L
#include "sd_diag_int.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sd_util.h"
#include "../../station/src/st_util.h"

/* ---- format ------------------------------------------------------------------------------ */
static void vfmt(ge_ds *d, const char *f, va_list ap)
{
    for (const char *p = f; *p; p++) {
        if (p[0] != '%') {
            ge_ds_ch(d, *p);
            continue;
        }
        if (p[1] == '%') {
            ge_ds_ch(d, '%');
            p++;
        } else if (p[1] == 's') {
            const char *s = va_arg(ap, const char *);
            ge_ds_cat(d, s ? s : "");
            p++;
        } else if (p[1] == 'S') {
            const char *s = va_arg(ap, const char *);
            size_t n = va_arg(ap, size_t);
            if (n) ge_ds_catn(d, s, n);
            p++;
        } else if (p[1] == 'I') {
            st_ds_i(d, va_arg(ap, long long));
            p++;
        } else if (p[1] == 'U') {
            st_ds_u(d, va_arg(ap, unsigned long long));
            p++;
        } else if (p[1] == '.' && p[2] >= '0' && p[2] <= '9' && p[3] == 'f') {
            ge_ds_fixed(d, va_arg(ap, double), 0, p[2] - '0');
            p += 3;
        } else if (p[1] == '+' && p[2] == '.' && p[3] >= '0' && p[3] <= '9' && p[4] == 'f') {
            double v = va_arg(ap, double);
            if (!signbit(v) || isnan(v)) ge_ds_ch(d, '+');
            ge_ds_fixed(d, v, 0, p[3] - '0');
            p += 4;
        } else {
            ge_ds_ch(d, *p);
        }
    }
}

void sd_dsfmt(ge_ds *d, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    vfmt(d, f, ap);
    va_end(ap);
}

char *sd_fmt(const char *f, ...)
{
    ge_ds d = {0};
    va_list ap;
    va_start(ap, f);
    vfmt(&d, f, ap);
    va_end(ap);
    if (d.oom) {
        ge_ds_free(&d);
        return nullptr;
    }
    return d.s ? st_ds_take(&d) : st_strdup("");
}

char *sd_strn(const char *p, size_t n)
{
    char *s = malloc(n + 1);
    if (s) {
        if (n) memcpy(s, p, n);
        s[n] = 0;
    }
    return s;
}

bool sd_sv_push(char ***v, size_t *n, const char *s)
{
    char *c = st_strdup(s ? s : "");
    char **nv = c ? realloc(*v, (*n + 1) * sizeof *nv) : nullptr;
    if (!nv) {
        free(c);
        return false;
    }
    nv[(*n)++] = c;
    *v = nv;
    return true;
}

void sd_sv_free(char **v, size_t n)
{
    for (size_t k = 0; k < n; k++) free(v[k]);
    free(v);
}

char *sd_rd_trim(const char *path)
{
    size_t n;
    char *s = sd_read_utf8(path, (size_t)64 << 20, &n);
    if (!s) return nullptr;
    ge_sv t = ge_sv_trim(ge_sv_of(s, n));
    char *r = sd_strn(t.p, t.n);
    free(s);
    return r;
}

sj *sd_opt_rfc(bool has, int64_t ms)
{
    ge_ds d = {0};
    if (has && sd_date(&d, ms, SD_RFC3339_SECS)) {
        sj *v = sj_strn(d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        return v;
    }
    ge_ds_free(&d);
    return sj_null();
}

/* ---- Check ------------------------------------------------------------------------------- */
bool st_dg_check_init(st_dg_check *c, const char *key, const char *title)
{
    *c = (st_dg_check){.level = "unknown"};
    c->key = st_strdup(key);
    c->title = st_strdup(title);
    c->detail = st_strdup("");
    if (c->key && c->title && c->detail) return true;
    st_dg_check_free(c);
    return false;
}

void st_dg_check_free(st_dg_check *c)
{
    free(c->key);
    free(c->title);
    free(c->detail);
    free(c->cause);
    sd_sv_free(c->check, c->n_check);
    *c = (st_dg_check){0};
}

void st_dg_checks_free(st_dg_check *v, size_t n)
{
    for (size_t k = 0; k < n; k++) st_dg_check_free(&v[k]);
    free(v);
}

bool st_dg_check_add(st_dg_check *c, const char *s) { return sd_sv_push(&c->check, &c->n_check, s); }

void st_dg_set(char **dst, char *s)
{
    free(*dst);
    *dst = s;
}

sj *st_dg_check_json(const st_dg_check *c)
{
    sj *o = sj_obj(), *ck = sj_arr();
    bool ok = o && ck;
    for (size_t k = 0; ok && k < c->n_check; k++) ok = sj_push(ck, sj_str(c->check[k]));
    ok = ok && sj_set(o, "check", ck);
    if (!ok) sj_free(ck);
    ok = ok && sj_set(o, "key", sj_str(c->key)) && sj_set(o, "title", sj_str(c->title)) &&
         sj_set(o, "level", sj_str(c->level)) && sj_set(o, "detail", sj_str(c->detail ? c->detail : "")) &&
         sj_set(o, "since_ms", c->has_since ? sj_i64(c->since_ms) : sj_null()) &&
         sj_set(o, "cause", c->cause ? sj_str(c->cause) : sj_null()) &&
         sj_set(o, "source", c->source ? sj_str(c->source) : sj_null());
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

sj *st_dg_checks_json(const st_dg_check *v, size_t n)
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < n; k++)
        if (!sj_push(a, st_dg_check_json(&v[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

sj *st_dg_event_json(const st_dg_event *e)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "at_ms", sj_i64(e->at_ms)) && sj_set(o, "kind", sj_str(e->kind)) &&
        sj_set(o, "text", sj_str(e->text)))
        return o;
    sj_free(o);
    return nullptr;
}

/* ---- petites fonctions ------------------------------------------------------------------- */
void st_dg_dur(ge_ds *d, int64_t s)
{
    int64_t dd = s / 86400, h = s % 86400 / 3600, m = s % 3600 / 60;
    if (dd > 0)
        sd_dsfmt(d, "%I j %I h", (long long)dd, (long long)h);
    else if (h > 0)
        sd_dsfmt(d, "%I h %I min", (long long)h, (long long)m);
    else if (m > 0)
        sd_dsfmt(d, "%I min", (long long)m);
    else
        sd_dsfmt(d, "%I s", (long long)s);
}

void st_dg_utc(ge_ds *d, int64_t ms)
{
    size_t at = d->len;
    if (!sd_date(d, ms, SD_UTC_MINUTE) && d->s) {
        d->len = at;
        d->s[at] = 0;
    }
}

void st_dg_strip_ansi(ge_ds *d, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == 0x1b) {
            if (i + 1 < n && s[i + 1] == '[') {
                i += 2;
                /* jusqu'à une lettre ASCII (comprise) ; les caractères sont parcourus entiers */
                while (i < n) {
                    unsigned char c = (unsigned char)s[i];
                    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) break;
                    i++;
                }
            }
            continue;
        }
        ge_ds_ch(d, s[i]);
    }
}

const char *st_dg_line_level(const char *text, size_t n, bool has_prio, uint8_t prio)
{
    ge_sv head = ge_sv_take_chars(ge_sv_of(text, n), 48);
    ge_ds h = {0};
    ge_ds_ch(&h, ' ');
    ge_ds_catn(&h, head.p, head.n);
    ge_ds_ch(&h, ' ');
    static const char *const K[5][2] = {
        {" ERROR ", "error"}, {" WARN ", "warn"}, {" INFO ", "info"}, {" DEBUG ", "debug"}, {" TRACE ", "debug"}};
    const char *r = nullptr;
    for (int k = 0; k < 5 && !r && h.s; k++) {
        size_t m = strlen(K[k][0]);
        for (size_t i = 0; i + m <= h.len; i++)
            if (!memcmp(h.s + i, K[k][0], m)) {
                r = K[k][1];
                break;
            }
    }
    ge_ds_free(&h);
    if (r) return r;
    if (has_prio && prio <= 3) return "error";
    if (has_prio && prio == 4) return "warn";
    if (has_prio && prio == 7) return "debug";
    return "info";
}

bool st_dg_journal_denied(const char *s, size_t n)
{
    static const char *const K[] = {"not seeing messages", "insufficient permissions", "permission denied"};
    char *l = sd_strn(s, n);
    if (!l) return false;
    for (size_t i = 0; i < n; i++)
        if (l[i] >= 'A' && l[i] <= 'Z') l[i] = (char)(l[i] + 32);
    bool r = false;
    for (int k = 0; k < 3 && !r; k++) {
        size_t m = strlen(K[k]);
        for (size_t i = 0; i + m <= n; i++)
            if (!memcmp(l + i, K[k], m)) {
                r = true;
                break;
            }
    }
    free(l);
    return r;
}

int st_dg_rank(const char *l)
{
    if (!strcmp(l, "error")) return 4;
    if (!strcmp(l, "warn")) return 3;
    if (!strcmp(l, "info")) return 2;
    if (!strcmp(l, "debug")) return 1;
    return 0;
}

/* ---- texte ------------------------------------------------------------------------------- */
static void s_or(ge_ds *d, const sj *v, const char *dflt)
{
    if (v && v->kind == SJ_STR)
        ge_ds_catn(d, v->s.p, v->s.n);
    else
        ge_ds_cat(d, dflt);
}

void st_dg_lines_text(ge_ds *d, const sj *v)
{
    const sj *lines = v && v->kind == SJ_OBJ ? sj_get(v, "lines") : nullptr;
    for (size_t k = 0; lines && lines->kind == SJ_ARR && k < lines->a.n; k++) {
        const sj *e = lines->a.v[k];
        const sj *g = e->kind == SJ_OBJ ? sj_get(e, "at_utc") : nullptr;
        s_or(d, g, "-");
        ge_ds_ch(d, ' ');
        /* `{:5}` du niveau en majuscules */
        const sj *lv = e->kind == SJ_OBJ ? sj_get(e, "level") : nullptr;
        ge_ds up = {0};
        /* niveaux de la station (ASCII) : `to_uppercase` */
        for (size_t i = 0; lv && lv->kind == SJ_STR && i < lv->s.n; i++)
            ge_ds_ch(&up, lv->s.p[i] >= 'a' && lv->s.p[i] <= 'z' ? (char)(lv->s.p[i] - 32) : lv->s.p[i]);
        ge_ds_pad(d, ge_sv_of(up.s ? up.s : "", up.len), 5, false, SIZE_MAX);
        ge_ds_free(&up);
        ge_ds_ch(d, ' ');
        s_or(d, e->kind == SJ_OBJ ? sj_get(e, "target") : nullptr, "");
        ge_ds_ch(d, ' ');
        s_or(d, e->kind == SJ_OBJ ? sj_get(e, "message") : nullptr, "");
        ge_ds_ch(d, '\n');
    }
    const sj *r = v && v->kind == SJ_OBJ ? sj_get(v, "reason") : nullptr;
    if (r && r->kind == SJ_STR) {
        ge_ds_cat(d, "(non disponible : ");
        ge_ds_catn(d, r->s.p, r->s.n);
        ge_ds_cat(d, ")\n");
    }
}

void st_dg_checks_text(ge_ds *d, const char *title, const sj *checks)
{
    sd_dsfmt(d, "\n## %s\n", title);
    for (size_t k = 0; checks && checks->kind == SJ_ARR && k < checks->a.n; k++) {
        const sj *c = checks->a.v[k];
        const sj *lv = c->kind == SJ_OBJ ? sj_get(c, "level") : nullptr;
        const char *l = "INCONNU  ";
        if (lv && lv->kind == SJ_STR) {
            ge_sv s = ge_sv_of(lv->s.p, lv->s.n);
            if (ge_sv_eq(s, "critical")) l = "CRITIQUE ";
            else if (ge_sv_eq(s, "warning")) l = "ATTENTION";
            else if (ge_sv_eq(s, "info")) l = "INFO     ";
            else if (ge_sv_eq(s, "ok")) l = "BON      ";
        }
        sd_dsfmt(d, "[%s] ", l);
        s_or(d, c->kind == SJ_OBJ ? sj_get(c, "title") : nullptr, "");
        ge_ds_cat(d, " — ");
        s_or(d, c->kind == SJ_OBJ ? sj_get(c, "detail") : nullptr, "");
        const sj *since = c->kind == SJ_OBJ ? sj_get(c, "since_ms") : nullptr;
        int64_t t;
        if (since && (since->kind == SJ_U64 || since->kind == SJ_I64) && sj_as_i64(since, &t)) {
            ge_ds_cat(d, " (depuis ");
            st_dg_utc(d, t);
            ge_ds_ch(d, ')');
        }
        ge_ds_ch(d, '\n');
        const sj *x = c->kind == SJ_OBJ ? sj_get(c, "cause") : nullptr;
        if (x && x->kind == SJ_STR) {
            ge_ds_cat(d, "            cause probable : ");
            ge_ds_catn(d, x->s.p, x->s.n);
            ge_ds_ch(d, '\n');
        }
        const sj *ck = c->kind == SJ_OBJ ? sj_get(c, "check") : nullptr;
        for (size_t j = 0; ck && ck->kind == SJ_ARR && j < ck->a.n; j++) {
            ge_ds_cat(d, "            à vérifier : ");
            s_or(d, ck->a.v[j], "");
            ge_ds_ch(d, '\n');
        }
    }
}
