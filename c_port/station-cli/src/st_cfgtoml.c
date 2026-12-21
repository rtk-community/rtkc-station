/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* `toml::to_string_pretty(&Config)` (toml 1.2.1, toml_writer 1.2.0) : arbre construit dans
 * l'ordre des champs de serde (le même que `st_config_json`), puis écrit comme le tampon du
 * sérialiseur de documents de toml : chaque table écrit ses valeurs (même celles qui suivent une
 * sous-table) sous son en-tête, puis ses sous-tables dans l'ordre ; une table sans valeur mais avec
 * des sous-tables reste implicite (sans en-tête) ; une table vide est écrite (`[x]`) ; un élément
 * de tableau de tables a toujours son en-tête ; un champ None est omis ; un tableau vide est une
 * valeur `[]` ; un tableau de deux éléments ou plus s'écrit sur plusieurs lignes. Lot A,
 * tranche 2 (exécutable, station-cli). */
#include "station/st_cli.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_tedit.h"
#include "../../station/src/st_util.h"

typedef enum { TN_VAL, TN_TAB, TN_AOT } tn_kind;
typedef struct tn tn;
struct tn {
    tn_kind k;
    const char *key;
    ge_ds val; /* TN_VAL : représentation écrite */
    tn **e;    /* TN_TAB : entrées ; TN_AOT : éléments (tables) */
    size_t n, cap;
};

typedef struct {
    bool oom;
} bctx;

static void tn_free(tn *t)
{
    if (!t) return;
    ge_ds_free(&t->val);
    for (size_t i = 0; i < t->n; i++) tn_free(t->e[i]);
    free(t->e);
    free(t);
}

static tn *tn_new(bctx *b, tn_kind k, const char *key)
{
    tn *t = calloc(1, sizeof *t);
    if (!t) b->oom = true;
    if (t) {
        t->k = k;
        t->key = key;
    }
    return t;
}

static tn *add(bctx *b, tn *parent, tn *c)
{
    if (!c || !parent) {
        tn_free(c);
        return nullptr;
    }
    if (parent->n == parent->cap) {
        size_t nc = parent->cap ? parent->cap * 2 : 8;
        tn **ne = realloc(parent->e, nc * sizeof *ne);
        if (!ne) {
            b->oom = true;
            tn_free(c);
            return nullptr;
        }
        parent->e = ne;
        parent->cap = nc;
    }
    parent->e[parent->n++] = c;
    return c;
}

static ge_ds *val(bctx *b, tn *t, const char *key)
{
    tn *v = add(b, t, tn_new(b, TN_VAL, key));
    return v ? &v->val : nullptr;
}

static void v_str(bctx *b, tn *t, const char *k, const char *s)
{
    if (!s) return; /* None : omis */
    ge_ds *d = val(b, t, k);
    if (d) st_te_fmt_str(d, s, strlen(s));
}
static void v_u(bctx *b, tn *t, const char *k, uint64_t v)
{
    ge_ds *d = val(b, t, k);
    if (d) st_ds_printf(d, "%llu", (unsigned long long)v);
}
static void v_bool(bctx *b, tn *t, const char *k, bool v)
{
    ge_ds *d = val(b, t, k);
    if (d) ge_ds_cat(d, v ? "true" : "false");
}
static void fmt_f(ge_ds *d, double f)
{
    /* Signe d'un NaN effacé (`serialize_f64`). */
    st_te_fmt_float(d, isnan(f) ? fabs(f) : f);
}
static void v_f(bctx *b, tn *t, const char *k, double f)
{
    ge_ds *d = val(b, t, k);
    if (d) fmt_f(d, f);
}

/* Tableau de valeurs : `[a]`, `[]`, ou une valeur par ligne (4 espaces, virgule finale) à partir
 * de deux (`multiline_array` du style « pretty »). */
typedef void (*elem_fn)(ge_ds *d, const void *arr, size_t i);
static void v_arr(bctx *b, tn *t, const char *k, const void *arr, size_t n, elem_fn f)
{
    ge_ds *d = val(b, t, k);
    if (!d) return;
    ge_ds_ch(d, '[');
    bool ml = n >= 2;
    for (size_t i = 0; i < n; i++) {
        if (ml)
            ge_ds_cat(d, "\n    ");
        else if (i)
            ge_ds_cat(d, ", ");
        f(d, arr, i);
        if (ml) ge_ds_ch(d, ',');
    }
    if (ml) ge_ds_ch(d, '\n');
    ge_ds_ch(d, ']');
}
static void e_u16(ge_ds *d, const void *a, size_t i) { st_ds_printf(d, "%u", (unsigned)((const uint16_t *)a)[i]); }
static void e_f(ge_ds *d, const void *a, size_t i) { fmt_f(d, ((const double *)a)[i]); }
static void e_str(ge_ds *d, const void *a, size_t i)
{
    const char *s = ((char *const *)a)[i];
    st_te_fmt_str(d, s, strlen(s));
}

static tn *tab(bctx *b, tn *t, const char *k) { return add(b, t, tn_new(b, TN_TAB, k)); }
static tn *elem(bctx *b, tn *a) { return add(b, a, tn_new(b, TN_TAB, nullptr)); }

/* Tableau de structures : tableau de tables, ou valeur `[]` s'il est vide. */
static tn *aot(bctx *b, tn *t, const char *k, size_t n)
{
    if (!n) {
        ge_ds *d = val(b, t, k);
        if (d) ge_ds_cat(d, "[]");
        return nullptr;
    }
    return add(b, t, tn_new(b, TN_AOT, k));
}

static const char *const IN_KINDS[] = {"serial", "tcp", "file", "ntrip", "chain"};
static const char *const ROLES[] = {"receiver", "ephemeris"};
static const char *const OUT_KINDS[] = {"ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex"};
static const char *const ANTS[] = {"declared", "null"};
static const char *const PERIODS[] = {"hourly", "daily"};

static void input_tn(bctx *b, tn *t, const st_input *i)
{
    if (!t) return;
    v_str(b, t, "kind", IN_KINDS[i->kind]);
    switch (i->kind) {
    case ST_IN_SERIAL:
        v_str(b, t, "device", i->device);
        v_u(b, t, "baud", i->baud);
        break;
    case ST_IN_TCP:
        v_str(b, t, "address", i->address);
        break;
    case ST_IN_FILE:
        v_str(b, t, "path", i->path);
        v_bool(b, t, "realtime", i->realtime);
        v_bool(b, t, "repeat", i->repeat);
        break;
    case ST_IN_NTRIP:
        v_str(b, t, "host", i->host);
        v_u(b, t, "port", i->port);
        v_str(b, t, "mountpoint", i->mountpoint);
        v_str(b, t, "user", i->user);
        v_str(b, t, "password_file", i->secret.password_file);
        v_str(b, t, "password_env", i->secret.password_env);
        v_bool(b, t, "tls", i->tls);
        v_str(b, t, "ca_file", i->ca_file);
        break;
    case ST_IN_CHAIN:
        v_str(b, t, "id", i->id);
        return;
    }
    v_str(b, t, "role", ROLES[i->role]);
}

static void output_tn(bctx *b, tn *t, const st_output *o)
{
    if (!t) return;
    v_str(b, t, "kind", OUT_KINDS[o->kind]);
    if (!o->enabled) v_bool(b, t, "enabled", false);
    switch (o->kind) {
    case ST_OUT_NTRIP:
        v_str(b, t, "host", o->host);
        v_u(b, t, "port", o->port);
        v_str(b, t, "mountpoint", o->mountpoint);
        v_u(b, t, "version", o->version);
        v_str(b, t, "user", o->user);
        v_str(b, t, "password_file", o->secret.password_file);
        v_str(b, t, "password_env", o->secret.password_env);
        v_str(b, t, "name", o->name);
        v_arr(b, t, "drop_types", o->drop_types, o->n_drop, e_u16);
        v_arr(b, t, "keep_types", o->keep_types, o->n_keep, e_u16);
        v_str(b, t, "antenna", ANTS[o->antenna]);
        v_bool(b, t, "tls", o->tls);
        v_str(b, t, "ca_file", o->ca_file);
        break;
    case ST_OUT_NTRIP_CASTER:
        v_str(b, t, "listen", o->listen);
        v_str(b, t, "mountpoint", o->mountpoint);
        v_str(b, t, "user", o->user);
        v_str(b, t, "password_file", o->secret.password_file);
        v_str(b, t, "password_env", o->secret.password_env);
        v_u(b, t, "max_clients", o->max_clients);
        break;
    case ST_OUT_SERIAL:
        v_str(b, t, "device", o->device);
        v_u(b, t, "baud", o->baud);
        break;
    case ST_OUT_TCP_SERVER:
        v_str(b, t, "listen", o->listen);
        v_u(b, t, "max_clients", o->max_clients);
        break;
    case ST_OUT_FILE:
        v_str(b, t, "dir", o->dir);
        v_u(b, t, "keep_days", o->keep_days);
        break;
    case ST_OUT_RINEX:
        v_str(b, t, "dir", o->dir);
        v_str(b, t, "version", o->rinex_version);
        v_str(b, t, "period", PERIODS[o->period]);
        v_f(b, t, "interval_s", o->interval_s);
        v_u(b, t, "keep_days", o->keep_days);
        v_bool(b, t, "gzip", o->gzip);
        if (o->hatanaka) v_bool(b, t, "hatanaka", true);
        v_str(b, t, "marker", o->marker);
        if (o->push) v_str(b, t, "push", o->push);
        break;
    }
}

static void station_tn(bctx *b, tn *t, const st_station_rewrite *s)
{
    if (!t) return;
    v_u(b, t, "station_id", s->station_id);
    if (s->has_ecef) v_arr(b, t, "ecef", s->ecef, 3, e_f);
    if (s->has_llh) v_arr(b, t, "llh", s->llh, 3, e_f);
    v_str(b, t, "frame", s->frame);
    v_str(b, t, "origin", s->origin);
    if (s->has_antenna_height) v_f(b, t, "antenna_height_m", s->antenna_height_m);
    v_str(b, t, "antenna", s->antenna);
    v_str(b, t, "antenna_serial", s->antenna_serial);
    v_str(b, t, "receiver", s->receiver);
    v_str(b, t, "firmware", s->firmware);
    v_str(b, t, "receiver_serial", s->receiver_serial);
    v_u(b, t, "inject_every_s", s->inject_every_s);
    if (s->glonass_aligned) v_str(b, t, "glonass_biases", "aligned");
    if (s->has_pco) v_arr(b, t, "antenna_pco_l1_neu_mm", s->antenna_pco_l1_neu_mm, 3, e_f);
    v_str(b, t, "antenna_group", s->antenna_group);
}

static void pipeline_tn(bctx *b, tn *t, const st_pipeline *p)
{
    if (!t) return;
    v_str(b, t, "id", p->id);
    if (!p->enabled) v_bool(b, t, "enabled", false);
    tn *in = aot(b, t, "input", p->n_inputs);
    for (size_t k = 0; in && k < p->n_inputs; k++) input_tn(b, elem(b, in), &p->inputs[k]);
    v_u(b, t, "failover_after_s", p->failover_after_s);
    if (p->has_station) station_tn(b, tab(b, t, "station"), &p->station);
    tn *f = tab(b, t, "filter");
    if (f) {
        v_arr(b, f, "drop_types", p->drop_types, p->n_drop, e_u16);
        v_arr(b, f, "keep_types", p->keep_types, p->n_keep, e_u16);
    }
    tn *out = aot(b, t, "output", p->n_outputs);
    for (size_t k = 0; out && k < p->n_outputs; k++) output_tn(b, elem(b, out), &p->outputs[k]);
    if (p->has_complete) {
        tn *c = tab(b, t, "complete");
        if (c) v_arr(b, c, "from", p->complete_from, p->n_complete_from, e_str);
    }
    if (p->has_monitor) {
        tn *m = tab(b, t, "monitor");
        if (m) v_str(b, m, "reference", p->monitor_reference);
    }
}

static void hub_tn(bctx *b, tn *t, const st_hub_config *h)
{
    if (!t) return;
    v_str(b, t, "url", h->url);
    v_str(b, t, "ca_file", h->ca_file);
    v_str(b, t, "token_file", h->token_file);
    v_str(b, t, "pipeline", h->pipeline);
    v_bool(b, t, "telemetry", h->telemetry);
    v_bool(b, t, "events", h->events);
    v_bool(b, t, "reports", h->reports);
    v_bool(b, t, "metadata", h->metadata);
    v_bool(b, t, "update", h->update);
    v_u(b, t, "update_min_uptime_s", h->update_min_uptime_s);
    v_str(b, t, "update_signing_key", h->update_signing_key);
    v_str(b, t, "update_key_history", h->update_key_history);
    v_bool(b, t, "receiver_updates", h->receiver_updates);
    v_str(b, t, "receiver_target", h->receiver_target);
    if (h->has_receiver_baud) v_u(b, t, "receiver_baud", h->receiver_baud);
}

static tn *config_tn(bctx *b, const st_config *c)
{
    tn *r = tn_new(b, TN_TAB, nullptr);
    if (!r) return nullptr;
    if (c->mode != ST_MODE_NONE) v_str(b, r, "mode", c->mode == ST_MODE_SIMPLE ? "simple" : "pro");
    v_u(b, r, "version", c->version);
    tn *s = tab(b, r, "station");
    if (s) {
        v_str(b, s, "name", c->name);
        v_str(b, s, "tagline", c->tagline);
        if (c->has_auto_receivers) v_bool(b, s, "auto_receivers", c->auto_receivers);
        v_str(b, s, "update_signing_key", c->update_signing_key);
    }
    tn *a = tab(b, r, "api");
    if (a) {
        v_str(b, a, "listen", c->listen);
        v_str(b, a, "user", c->api_user);
        v_str(b, a, "password_file", c->api_password_file);
    }
    tn *p = aot(b, r, "pipeline", c->n_pipelines);
    for (size_t k = 0; p && k < c->n_pipelines; k++) pipeline_tn(b, elem(b, p), &c->pipelines[k]);
    if (c->n_hub) {
        tn *h = aot(b, r, "hub", c->n_hub);
        for (size_t k = 0; h && k < c->n_hub; k++) hub_tn(b, elem(b, h), &c->hub[k]);
    }
    if (c->has_backup) {
        const st_backup_config *bk = &c->backup;
        tn *t = tab(b, r, "backup");
        if (t) {
            v_str(b, t, "dir", bk->dir);
            v_str(b, t, "remote", bk->remote);
            v_arr(b, t, "recipients", bk->recipients, bk->n_recipients, e_str);
            v_u(b, t, "every_h", bk->every_h);
            v_u(b, t, "keep", bk->keep);
        }
    }
    if (c->has_notify) {
        const st_notify_config *n = &c->notify;
        tn *t = tab(b, r, "notify");
        if (t) {
            v_str(b, t, "ntfy", n->ntfy);
            v_str(b, t, "ntfy_token_file", n->ntfy_token_file);
            v_str(b, t, "webhook", n->webhook);
            v_str(b, t, "webhook_token_file", n->webhook_token_file);
            v_str(b, t, "telegram_chat_id", n->telegram_chat_id);
            v_str(b, t, "telegram_token_file", n->telegram_token_file);
            v_str(b, t, "email_to", n->email_to);
            v_str(b, t, "email_smtp", n->email_smtp);
            v_str(b, t, "email_user", n->email_user);
            v_str(b, t, "email_password_file", n->email_password_file);
            v_str(b, t, "email_from", n->email_from);
            v_str(b, t, "min_level", n->min_level);
            v_u(b, t, "quiet_s", n->quiet_s);
            v_bool(b, t, "resolved", n->resolved);
        }
    }
    if (c->has_snmp) {
        const st_snmp_config *s2 = &c->snmp;
        tn *t = tab(b, r, "snmp");
        if (t) {
            v_str(b, t, "listen", s2->listen);
            v_str(b, t, "community_file", s2->community_file);
            v_str(b, t, "community_env", s2->community_env);
            v_str(b, t, "root_oid", s2->root_oid);
            v_u(b, t, "max_rate", s2->max_rate);
        }
    }
    return r;
}

/* ---- Écriture ---------------------------------------------------------------------------- */
static void section(ge_ds *out, const tn *t, const ge_ds *path, bool root, bool el)
{
    size_t nv = 0, nc = 0;
    for (size_t i = 0; i < t->n; i++) {
        if (t->e[i]->k == TN_VAL)
            nv++;
        else
            nc++;
    }
    bool header = !root && (nv || el || !nc);
    if (header || (root && nv)) {
        if (out->len) ge_ds_ch(out, '\n');
        if (header) {
            ge_ds_cat(out, el ? "[[" : "[");
            ge_ds_catn(out, path->s ? path->s : "", path->len);
            ge_ds_cat(out, el ? "]]\n" : "]\n");
        }
        for (size_t i = 0; i < t->n; i++) {
            const tn *v = t->e[i];
            if (v->k != TN_VAL) continue;
            st_te_fmt_key(out, v->key, strlen(v->key));
            ge_ds_cat(out, " = ");
            ge_ds_catn(out, v->val.s ? v->val.s : "", v->val.len);
            ge_ds_ch(out, '\n');
        }
    }
    for (size_t i = 0; i < t->n; i++) {
        const tn *c = t->e[i];
        if (c->k == TN_VAL) continue;
        ge_ds p = {0};
        if (!root) {
            ge_ds_catn(&p, path->s ? path->s : "", path->len);
            ge_ds_ch(&p, '.');
        }
        st_te_fmt_key(&p, c->key, strlen(c->key));
        if (p.oom) out->oom = true;
        if (c->k == TN_TAB)
            section(out, c, &p, false, false);
        else
            for (size_t j = 0; j < c->n; j++) section(out, c->e[j], &p, false, true);
        ge_ds_free(&p);
    }
}

bool st_config_toml_pretty(const st_config *c, ge_ds *out)
{
    bctx b = {0};
    tn *r = config_tn(&b, c);
    if (r && !b.oom) {
        ge_ds empty = {0};
        section(out, r, &empty, true, false);
    }
    tn_free(r);
    return r && !b.oom && !out->oom;
}
