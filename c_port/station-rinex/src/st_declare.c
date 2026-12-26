/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de `correction_intent::Journal::declare` et de la partie de `hub::Client` qu'il utilise
 * (voir st_declare.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_declare.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openssl/rand.h>

#include "station/st_hub_run.h"
#include "../../station/src/st_util.h"

/* ==== Client ================================================================================= */
/* Le client est celui de la liaison au hub (`st_hub_call`, st_hub_run.c) : TLS par l'AC du hub,
 * journal des échanges, réponses bornées à 4 Mio. Ici, le résultat devient une `st_hub_reply`. */
void st_hub_reply_free(st_hub_reply *r)
{
    free(r->code);
    sj_free(r->value);
    *r = (st_hub_reply){0};
}

static void reply_err(st_hub_reply *r, bool has_http, uint16_t http, const char *code)
{
    *r = (st_hub_reply){.ok = false, .has_http = has_http, .http = http, .code = st_strdup(code), .value = sj_null()};
}

void st_hub_reply_parse(st_hub_reply *r, uint16_t status, const void *body, size_t n, const char *token)
{
    (void)token; /* l'expurgation du corps d'erreur ne change pas le code */
    sj *v = status == 204 && n == 0 ? sj_null() : sj_parse(body, n);
    bool two = status >= 200 && status < 300;
    if (!v && two) {
        reply_err(r, true, status, "invalid_json");
        return;
    }
    if (!v) v = sj_null();
    if (two) {
        *r = (st_hub_reply){.ok = true, .has_http = true, .http = status, .value = v};
        return;
    }
    const char *p;
    size_t pn;
    char *code = sj_as_str(sj_get(v, "code"), &p, &pn) ? st_strndup(p, pn) : st_strdup("http_error");
    *r = (st_hub_reply){.ok = false, .has_http = true, .http = status, .code = code, .value = v};
}

typedef struct {
    st_hub_cb cb;
    void *arg;
} wrap_t;

static void wrap_done(void *p, int status, sj *v, st_call_error *e)
{
    wrap_t *w = p;
    st_hub_reply r;
    if (!e && status == -2) {
        reply_err(&r, false, 0, "network");
    } else if (!e) {
        r = (st_hub_reply){.ok = true, .has_http = true, .http = (uint16_t)status, .value = v ? v : sj_null()};
    } else {
        r = (st_hub_reply){.ok = false, .has_http = e->has_http, .http = e->http, .code = st_strdup(e->code),
                           .value = e->body ? e->body : sj_null()};
        e->body = nullptr;
        st_call_error_free(e);
        free(e);
    }
    st_hub_cb cb = w->cb;
    void *arg = w->arg;
    free(w);
    cb(arg, &r);
    st_hub_reply_free(&r);
}

static int call(st_hub_client *c, const char *method, const char *path, const sj *body, const st_kv *h, size_t nh,
                unsigned timeout_s, st_hub_cb cb, void *arg)
{
    wrap_t *w = malloc(sizeof *w);
    if (!w) return -2;
    *w = (wrap_t){cb, arg};
    int r = st_hub_call(c, method, path, body, h, nh, timeout_s, wrap_done, w);
    if (r) free(w);
    return r;
}

int st_hub_get(st_hub_client *c, const char *path, st_hub_cb cb, void *arg)
{
    return call(c, "GET", path, nullptr, nullptr, 0, 15, cb, arg);
}

int st_hub_post_idempotent(st_hub_client *c, const char *path, const sj *body, int64_t source_generation,
                           const char *key, st_hub_cb cb, void *arg)
{
    char im[40];
    snprintf(im, sizeof im, "\"%lld\"", (long long)source_generation);
    st_kv h[2] = {{"idempotency-key", key}, {"if-match", im}};
    return call(c, "POST", path, body, h, 2, 20, cb, arg);
}

/* ==== declare ================================================================================ */
static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool st_uuid_canonical(const char *s, char out[37])
{
    size_t n = strlen(s);
    if (!st_uuid_parse_ok(s, n)) return false;
    const char *p = s;
    if (n == 45) p += 9; /* urn:uuid: */
    if (n == 38) p += 1; /* {…} */
    char hex[32];
    size_t k = 0;
    for (; *p && k < 32; p++) {
        if (*p == '-') continue;
        if (hexv(*p) < 0) break;
        hex[k++] = *p;
    }
    if (k != 32) return false;
    static const char digits[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < 32; i++) {
        if (i == 8 || i == 12 || i == 16 || i == 20) out[o++] = '-';
        out[o++] = digits[hexv(hex[i])];
    }
    out[o] = 0;
    return true;
}

static void uuid_v4(char out[37])
{
    unsigned char b[16];
    if (RAND_bytes(b, sizeof b) != 1) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        for (size_t i = 0; i < 16; i++) b[i] = (unsigned char)((uint64_t)ts.tv_nsec >> (i % 8) * 8) ^ (unsigned char)i;
    }
    b[6] = (unsigned char)((b[6] & 0x0f) | 0x40);
    b[8] = (unsigned char)((b[8] & 0x3f) | 0x80);
    static const char digits[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[o++] = '-';
        out[o++] = digits[b[i] >> 4];
        out[o++] = digits[b[i] & 15];
    }
    out[o] = 0;
}

static int64_t sys_ms(void *arg)
{
    (void)arg;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

typedef struct {
    st_ijournal *j;
    st_intent proposed;
    char lookup[37];
    st_declare_clock clock;
    void *clock_arg;
    st_declare_cb cb;
    void *arg;
} declare_t;

static void declare_end(declare_t *d, int rc, sj *v, const char *err)
{
    st_declare_cb cb = d->cb;
    void *arg = d->arg;
    st_intent_free(&d->proposed);
    free(d);
    cb(arg, rc, v, err);
}

static void lookup_done(void *p, st_hub_reply *r)
{
    declare_t *d = p;
    ge_ds err = {0};
    if (!r->ok) {
        st_ds_printf(&err, "déclaration incertaine : consultation seule, aucune nouvelle écriture (%s)",
                     r->code ? r->code : "");
        declare_end(d, err.oom ? -2 : -1, nullptr, err.s ? err.s : "");
        ge_ds_free(&err);
        return;
    }
    const st_intent *a = &d->j->record.intent;
    if (!st_intent_check_resume(a, &d->proposed, d->clock(d->clock_arg), &err)) {
        declare_end(d, err.oom ? -2 : -1, nullptr, err.s ? err.s : "");
        ge_ds_free(&err);
        return;
    }
    sj *ack = st_intent_check_lookup(a, r->value, d->lookup, d->clock(d->clock_arg), &err);
    if (!ack)
        declare_end(d, err.oom ? -2 : -1, nullptr, err.s ? err.s : "");
    else
        declare_end(d, 0, ack, nullptr);
    ge_ds_free(&err);
}

static void post_done(void *p, st_hub_reply *r)
{
    declare_t *d = p;
    if (!r->ok) {
        ge_ds err = {0};
        /* Uniquement la réponse du POST. Une recherche infructueuse ne prouve rien. */
        if (r->has_http && (r->http == 403 || r->http == 412)) {
            if (!st_ijournal_refused(d->j, &err)) {
                st_ds_printf(&err, "déclaration refusée par le hub (HTTP %u", (unsigned)r->http);
                if (r->code && *r->code) st_ds_printf(&err, ", %.128s", r->code);
                ge_ds_ch(&err, ')');
                declare_end(d, ST_DECLARE_REFUSED, nullptr, err.s ? err.s : "déclaration refusée par le hub");
                ge_ds_free(&err);
                return;
            }
            ge_ds_free(&err);
        }
        st_ds_printf(&err, "déclaration incertaine : intention conservée, aucune relance automatique (%s)",
                     r->code ? r->code : "");
        declare_end(d, err.oom ? -2 : -1, nullptr, err.s ? err.s : "");
        ge_ds_free(&err);
        return;
    }
    sj *v = r->value;
    r->value = nullptr;
    declare_end(d, 0, v, nullptr);
}

void st_ijournal_declare(st_ijournal *j, st_hub_client *c, const st_intent *proposed, int64_t now,
                         st_declare_clock clock, void *clock_arg, st_declare_cb cb, void *arg)
{
    declare_t *d = calloc(1, sizeof *d);
    if (!d || !st_intent_clone(&d->proposed, proposed)) {
        free(d);
        cb(arg, -2, nullptr, "mémoire épuisée");
        return;
    }
    d->j = j;
    d->clock = clock ? clock : sys_ms;
    d->clock_arg = clock_arg;
    d->cb = cb;
    d->arg = arg;
    ge_ds err = {0};
    if (j->has_record && j->record.phase != ST_PH_APPLIED && j->record.phase != ST_PH_REFUSED) {
        const st_intent *a = &j->record.intent;
        if (!st_intent_check_resume(a, proposed, now, &err)) {
            declare_end(d, err.oom ? -2 : -1, nullptr, err.s ? err.s : "");
            ge_ds_free(&err);
            return;
        }
        uuid_v4(d->lookup);
        ge_ds path = {0};
        st_intent_lookup_path(&path, a, d->lookup);
        int r = path.oom ? -2 : st_hub_get(c, path.s, lookup_done, d);
        ge_ds_free(&path);
        if (r) declare_end(d, -2, nullptr, "mémoire épuisée");
        return;
    }
    char key[37];
    if (!st_uuid_canonical(proposed->key, key)) {
        /* Texte de uuid::Error non reproduit : voir README (écarts). */
        declare_end(d, -1, nullptr, "E-uuid");
        return;
    }
    int r = st_ijournal_begin(j, proposed, &err);
    if (r) {
        declare_end(d, r, nullptr, err.s ? err.s : "");
        ge_ds_free(&err);
        return;
    }
    ge_ds_free(&err);
    r = st_hub_post_idempotent(c, "/api/v1/station/reference-change", proposed->body, proposed->source_generation, key,
                               post_done, d);
    if (r) declare_end(d, -2, nullptr, "mémoire épuisée");
}
