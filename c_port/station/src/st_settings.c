/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/settings.rs et settings/apply.rs (voir st_settings.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_settings.h"
#include "station/st_preuve.h"
#include "station/st_u128.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "station/st_advice.h"
#include "station/st_correction.h"
#include "station/st_etats.h"
#include "station/st_keyrot.h"
#include "station/st_mode.h"
#include "station/st_provenance.h"
#include "station/st_toml.h"
#include "station/st_url.h"
#include "station/st_valid.h"
#include "st_liaison_sortie.h"
#include "st_util.h"

/* ---- serde : Change ----------------------------------------------------------------------- */
typedef enum {
    FT_STR,
    FT_OSTR,
    FT_U8,
    FT_U16,
    FT_U32,
    FT_U64,
    FT_USIZE,
    FT_OUSIZE,
    FT_OU16,
    FT_OU32,
    FT_F64,
    FT_OF64,
    FT_BOOL,
    FT_VU16,
    FT_VSTR,
    FT_OARR3,
    FT_INPUT,
} ftype;

enum { D_REQ, D_DEF, D_PORT, D_TWO, D_RINEX, D_V402, D_HOURLY, D_ONE, D_THIRTY, D_YES, D_WARNING, D_QUIET };

typedef struct {
    const char *name;
    ftype t;
    int def;
} fdesc;

typedef struct {
    const char *tag;
    fdesc f[ST_CH_MAXF];
    int n;
} vdesc;

static const vdesc VARIANTS[ST_CH__N] = {
    [ST_CH_CASTER_SET] = {"caster_set",
                          {{"pipeline", FT_STR, D_REQ},
                           {"index", FT_OUSIZE, D_DEF},
                           {"host", FT_STR, D_REQ},
                           {"port", FT_U16, D_PORT},
                           {"mountpoint", FT_STR, D_REQ},
                           {"version", FT_U8, D_TWO},
                           {"user", FT_OSTR, D_DEF},
                           {"password", FT_OSTR, D_DEF},
                           {"name", FT_OSTR, D_DEF},
                           {"tls", FT_BOOL, D_DEF},
                           {"drop_types", FT_VU16, D_DEF},
                           {"keep_types", FT_VU16, D_DEF},
                           {"antenna", FT_OSTR, D_DEF}},
                          13},
    [ST_CH_CASTER_REMOVE] = {"caster_remove", {{"pipeline", FT_STR, D_REQ}, {"index", FT_USIZE, D_REQ}}, 2},
    [ST_CH_RECEIVER_ADD] = {"receiver_add",
                            {{"id", FT_OSTR, D_DEF},
                             {"input", FT_INPUT, D_REQ},
                             {"station_id", FT_OU16, D_DEF},
                             {"antenna", FT_OSTR, D_DEF},
                             {"rinex", FT_BOOL, D_DEF}},
                            5},
    [ST_CH_RECEIVER_REMOVE] = {"receiver_remove", {{"id", FT_STR, D_REQ}}, 1},
    [ST_CH_STATION_NAME] = {"station_name", {{"name", FT_STR, D_REQ}, {"tagline", FT_OSTR, D_DEF}}, 2},
    [ST_CH_POSITION_SET] = {"position_set",
                            {{"pipeline", FT_STR, D_REQ},
                             {"lat", FT_OF64, D_DEF},
                             {"lon", FT_OF64, D_DEF},
                             {"h", FT_OF64, D_DEF},
                             {"ecef", FT_OARR3, D_DEF},
                             {"antenna_height_m", FT_OF64, D_DEF},
                             {"frame", FT_OSTR, D_DEF},
                             {"origin", FT_OSTR, D_DEF},
                             {"station_id", FT_OU16, D_DEF}},
                            9},
    [ST_CH_LOCAL_SET] = {"local_set",
                         {{"pipeline", FT_STR, D_REQ},
                          {"index", FT_OUSIZE, D_DEF},
                          {"kind", FT_STR, D_REQ},
                          {"listen", FT_OSTR, D_DEF},
                          {"mountpoint", FT_OSTR, D_DEF},
                          {"user", FT_OSTR, D_DEF},
                          {"password", FT_OSTR, D_DEF},
                          {"max_clients", FT_OUSIZE, D_DEF},
                          {"device", FT_OSTR, D_DEF},
                          {"baud", FT_OU32, D_DEF}},
                         10},
    [ST_CH_OUTPUT_ENABLE] = {"output_enable",
                             {{"pipeline", FT_STR, D_REQ}, {"index", FT_USIZE, D_REQ}, {"enabled", FT_BOOL, D_REQ}},
                             3},
    [ST_CH_PIPELINE_ENABLE] = {"pipeline_enable", {{"id", FT_STR, D_REQ}, {"enabled", FT_BOOL, D_REQ}}, 2},
    [ST_CH_INPUT_BAUD] = {"input_baud",
                          {{"pipeline", FT_STR, D_REQ}, {"index", FT_USIZE, D_DEF}, {"baud", FT_U32, D_REQ}},
                          3},
    [ST_CH_RECORDING_SET] = {"recording_set",
                             {{"pipeline", FT_STR, D_REQ},
                              {"index", FT_OUSIZE, D_DEF},
                              {"kind", FT_STR, D_RINEX},
                              {"version", FT_STR, D_V402},
                              {"period", FT_STR, D_HOURLY},
                              {"interval_s", FT_F64, D_ONE},
                              {"keep_days", FT_U32, D_THIRTY},
                              {"gzip", FT_BOOL, D_YES},
                              {"hatanaka", FT_BOOL, D_DEF},
                              {"marker", FT_OSTR, D_DEF},
                              {"dir", FT_OSTR, D_DEF},
                              {"push", FT_OSTR, D_DEF},
                              {"keep_push", FT_BOOL, D_DEF}},
                             13},
    [ST_CH_NOTIFY_SET] = {"notify_set",
                          {{"ntfy", FT_OSTR, D_DEF},
                           {"ntfy_token", FT_OSTR, D_DEF},
                           {"webhook", FT_OSTR, D_DEF},
                           {"webhook_token", FT_OSTR, D_DEF},
                           {"telegram_chat_id", FT_OSTR, D_DEF},
                           {"telegram_token", FT_OSTR, D_DEF},
                           {"email_to", FT_OSTR, D_DEF},
                           {"email_smtp", FT_OSTR, D_DEF},
                           {"email_user", FT_OSTR, D_DEF},
                           {"email_password", FT_OSTR, D_DEF},
                           {"email_from", FT_OSTR, D_DEF},
                           {"min_level", FT_STR, D_WARNING},
                           {"quiet_s", FT_U64, D_QUIET},
                          {"resolved", FT_BOOL, D_YES},
                          {"keep_telegram_chat_id", FT_BOOL, D_DEF},
                          {"keep_email_user", FT_BOOL, D_DEF},
                          {"keep_ntfy", FT_BOOL, D_DEF},
                          {"keep_webhook", FT_BOOL, D_DEF},
                          {"keep_email_to", FT_BOOL, D_DEF},
                          {"keep_email_from", FT_BOOL, D_DEF}},
                         20},
    [ST_CH_NOTIFY_REMOVE] = {"notify_remove", {{0}}, 0},
    [ST_CH_UI_PASSWORD_SET] = {"ui_password_set", {{"password", FT_STR, D_REQ}, {"current", FT_STR, D_DEF}}, 2},
    [ST_CH_UI_READ_PROTECT] = {"ui_read_protect", {{"enabled", FT_BOOL, D_REQ}}, 1},
    [ST_CH_ANTENNA_SET] = {"antenna_set",
                           {{"pipeline", FT_STR, D_REQ},
                            {"antenna", FT_OSTR, D_DEF},
                            {"antenna_serial", FT_OSTR, D_DEF},
                            {"antenna_height_m", FT_OF64, D_DEF},
                            {"antenna_group", FT_OSTR, D_DEF},
                            {"pco_l1_neu_mm", FT_OARR3, D_DEF}},
                           6},
    [ST_CH_OUTPUT_MOVE] = {"output_move",
                           {{"pipeline", FT_STR, D_REQ}, {"index", FT_USIZE, D_REQ}, {"to", FT_STR, D_REQ}},
                           3},
    [ST_CH_SECOURS_SET] = {"secours_set", {{"pipeline", FT_STR, D_REQ}, {"from", FT_VSTR, D_REQ}}, 2},
    [ST_CH_COMPLETE_SET] = {"complete_set", {{"pipeline", FT_STR, D_REQ}, {"from", FT_VSTR, D_REQ}}, 2},
    [ST_CH_EXPERIMENTAL_ADD] = {"experimental_add", {{"id", FT_STR, D_REQ}, {"source", FT_STR, D_REQ}}, 2},
    [ST_CH_MONITOR_SET] = {"monitor_set", {{"pipeline", FT_STR, D_REQ}, {"reference", FT_OSTR, D_DEF}}, 2},
    [ST_CH_NEIGHBOR_ADD] = {"neighbor_add",
                            {{"id", FT_STR, D_REQ},
                             {"host", FT_STR, D_REQ},
                             {"port", FT_U16, D_PORT},
                             {"mountpoint", FT_STR, D_REQ},
                             {"user", FT_OSTR, D_DEF},
                             {"password", FT_OSTR, D_DEF},
                             {"tls", FT_BOOL, D_DEF}},
                            7},
    [ST_CH_ANTENNA_GROUP_SET] = {"antenna_group_set", {{"pipelines", FT_VSTR, D_REQ}, {"group", FT_OSTR, D_DEF}}, 2},
    [ST_CH_MODEL] = {"model",
                     {{"model", FT_STR, D_REQ},
                      {"a", FT_STR, D_REQ},
                      {"b", FT_STR, D_REQ},
                      {"group", FT_OSTR, D_DEF},
                      {"id", FT_OSTR, D_DEF},
                      {"priority", FT_OSTR, D_DEF}},
                     6},
    [ST_CH_HUB_SET] = {"hub_set",
                       {{"pipeline", FT_STR, D_REQ},
                        {"url", FT_STR, D_REQ},
                        {"token", FT_OSTR, D_DEF},
                        {"ca_pem", FT_OSTR, D_DEF},
                        {"telemetry", FT_BOOL, D_DEF},
                        {"receiver_updates", FT_BOOL, D_DEF}},
                       6},
    [ST_CH_HUB_REMOVE] = {"hub_remove", {{"pipeline", FT_STR, D_REQ}}, 1},
    [ST_CH_HUB_STATION_UPDATES] = {"hub_station_updates", {{"enabled", FT_BOOL, D_REQ}}, 1},
    [ST_CH_CONFIG_RESTORE] = {"config_restore", {{"name", FT_STR, D_REQ}}, 1},
    [ST_CH_MODE_SET] = {"mode_set", {{"mode", FT_STR, D_REQ}}, 1},
    [ST_CH_UPDATE_SIGNING_KEY] = {"update_signing_key", {{"key", FT_STR, D_REQ}}, 1},
};

static void fval_free(st_fval *v)
{
    free(v->s);
    free(v->v16);
    for (size_t i = 0; v->vs && i < v->n; i++) free(v->vs[i]);
    free(v->vs);
    free(v->device);
    free(v->address);
    *v = (st_fval){0};
}

void st_change_free(st_change *c)
{
    for (int i = 0; i < ST_CH_MAXF; i++) fval_free(&c->f[i]);
}

const st_fval *st_change_field(const st_change *c, const char *name)
{
    const vdesc *d = &VARIANTS[c->op];
    for (int i = 0; i < d->n; i++)
        if (!strcmp(d->f[i].name, name)) return &c->f[i];
    return nullptr;
}

static bool sdup(char **out, const sj *v)
{
    const char *s;
    size_t n;
    if (!sj_as_str(v, &s, &n)) return false;
    *out = st_strndup(s, n);
    return *out != nullptr;
}

static bool num_u(const sj *v, uint64_t max, uint64_t *out)
{
    if (!v || v->kind != SJ_U64 || v->u > max) return false;
    *out = v->u;
    return true;
}

static bool num_f(const sj *v, double *out)
{
    if (!v) return false;
    switch (v->kind) {
    case SJ_U64: *out = (double)v->u; return true;
    case SJ_I64: *out = (double)v->i; return true;
    case SJ_F64: *out = v->f; return true;
    default: return false;
    }
}

static bool parse_input(const sj *v, st_fval *o);

/* Une valeur JSON dans le champ (type t). */
static bool field_of(const sj *v, ftype t, st_fval *o)
{
    bool opt = t == FT_OSTR || t == FT_OUSIZE || t == FT_OU16 || t == FT_OU32 || t == FT_OF64 || t == FT_OARR3;
    if (opt && v->kind == SJ_NULL) {
        o->has = false;
        return true;
    }
    o->has = true;
    switch (t) {
    case FT_STR:
    case FT_OSTR: return sdup(&o->s, v);
    case FT_U8: return num_u(v, 255, &o->u);
    case FT_U16:
    case FT_OU16: return num_u(v, 65535, &o->u);
    case FT_U32:
    case FT_OU32: return num_u(v, UINT32_MAX, &o->u);
    case FT_U64:
    case FT_USIZE:
    case FT_OUSIZE: return num_u(v, UINT64_MAX, &o->u);
    case FT_F64:
    case FT_OF64: return num_f(v, &o->f);
    case FT_BOOL: return sj_as_bool(v, &o->b);
    case FT_VU16:
        if (v->kind != SJ_ARR) return false;
        o->v16 = malloc((v->a.n ? v->a.n : 1) * sizeof *o->v16);
        if (!o->v16) return false;
        for (size_t i = 0; i < v->a.n; i++) {
            uint64_t u;
            if (!num_u(v->a.v[i], 65535, &u)) return false;
            o->v16[i] = (uint16_t)u;
            o->n = i + 1;
        }
        return true;
    case FT_VSTR:
        if (v->kind != SJ_ARR) return false;
        o->vs = calloc(v->a.n ? v->a.n : 1, sizeof *o->vs);
        if (!o->vs) return false;
        for (size_t i = 0; i < v->a.n; i++) {
            o->n = i + 1;
            if (!sdup(&o->vs[i], v->a.v[i])) return false;
        }
        return true;
    case FT_OARR3:
        if (v->kind != SJ_ARR || v->a.n != 3) return false;
        for (int k = 0; k < 3; k++)
            if (!num_f(v->a.v[k], &o->a3[k])) return false;
        return true;
    case FT_INPUT: return parse_input(v, o);
    }
    return false;
}

static void field_default(const fdesc *d, st_fval *o)
{
    o->has = false;
    switch (d->def) {
    case D_PORT: o->u = 2101; break;
    case D_TWO: o->u = 2; break;
    case D_RINEX: o->s = st_strdup("rinex"); break;
    case D_V402: o->s = st_strdup("4.02"); break;
    case D_HOURLY: o->s = st_strdup("hourly"); break;
    case D_ONE: o->f = 1.0; break;
    case D_THIRTY: o->u = 30; break;
    case D_YES: o->b = true; break;
    case D_WARNING: o->s = st_strdup("warning"); break;
    case D_QUIET: o->u = 300; break;
    default:
        if (d->t == FT_STR) o->s = st_strdup("");
        break;
    }
}

static bool default_ok(const fdesc *d, const st_fval *o)
{
    bool needs_str = d->t == FT_STR || d->def == D_RINEX || d->def == D_V402 || d->def == D_HOURLY || d->def == D_WARNING;
    return !needs_str || o->s != nullptr;
}

/* SetupInput : étiquette interne `kind`, champs inconnus ignorés (pas de deny_unknown_fields). */
static bool parse_input(const sj *v, st_fval *o)
{
    const sj *tag = nullptr;
    if (v->kind == SJ_OBJ)
        tag = sj_get(v, "kind");
    else if (v->kind == SJ_ARR && v->a.n)
        tag = v->a.v[0];
    const char *s;
    size_t n;
    if (!tag || !sj_as_str(tag, &s, &n)) return false;
    if (n == 6 && !memcmp(s, "serial", 6))
        o->serial = true;
    else if (!(n == 3 && !memcmp(s, "tcp", 3)))
        return false;
    if (v->kind == SJ_OBJ) {
        if (o->serial) {
            const sj *d = sj_get(v, "device"), *b = sj_get(v, "baud");
            if (!d || !sdup(&o->device, d)) return false;
            if (b && b->kind != SJ_NULL) {
                uint64_t u;
                if (!num_u(b, UINT32_MAX, &u)) return false;
                o->has_baud = true;
                o->baud = (uint32_t)u;
            }
            return true;
        }
        const sj *a = sj_get(v, "address");
        return a && sdup(&o->address, a);
    }
    if (o->serial) {
        if (v->a.n < 2 || v->a.n > 3 || !sdup(&o->device, v->a.v[1])) return false;
        if (v->a.n == 3 && v->a.v[2]->kind != SJ_NULL) {
            uint64_t u;
            if (!num_u(v->a.v[2], UINT32_MAX, &u)) return false;
            o->has_baud = true;
            o->baud = (uint32_t)u;
        }
        return true;
    }
    return v->a.n == 2 && sdup(&o->address, v->a.v[1]);
}

bool st_change_from_json(const sj *v, st_change *out)
{
    *out = (st_change){0};
    const sj *tag = nullptr;
    if (v && v->kind == SJ_OBJ)
        tag = sj_get(v, "op");
    else if (v && v->kind == SJ_ARR && v->a.n)
        tag = v->a.v[0];
    const char *s;
    size_t n;
    if (!tag || !sj_as_str(tag, &s, &n)) return false;
    int op = -1;
    for (int k = 0; k < ST_CH__N; k++)
        if (strlen(VARIANTS[k].tag) == n && !memcmp(VARIANTS[k].tag, s, n)) op = k;
    if (op < 0) return false;
    /* Interrupteur du mode : programme unique seulement (parité avec le Rust sinon). */
    if (op == ST_CH_MODE_SET && !st_prov_unique()) return false;
    if (op == ST_CH_UPDATE_SIGNING_KEY && st_mode_herite()) return false;
    out->op = (st_change_op)op;
    const vdesc *d = &VARIANTS[op];
    /* Les extensions sont en fin de liste pour conserver le format des
     * changements positionnels, y compris les refus du mode hérité. */
    int fields = d->n;
    if (st_mode_herite() && (op == ST_CH_RECEIVER_ADD || op == ST_CH_POSITION_SET)) fields--;
    if (st_mode_herite() && op == ST_CH_NOTIFY_SET) fields -= 6;
    bool ok = true;
    if (v->kind == SJ_OBJ) {
        for (size_t i = 0; ok && i < v->o.n; i++) {
            const char *k = v->o.m[i].k;
            size_t kn = v->o.m[i].kn;
            if (kn == 2 && !memcmp(k, "op", 2)) continue;
            int j = -1;
            for (int q = 0; q < fields; q++)
                if (strlen(d->f[q].name) == kn && !memcmp(d->f[q].name, k, kn)) j = q;
            /* deny_unknown_fields (sans champ pour un variant unité : ignorés). */
            if (j < 0) {
                if (fields) ok = false;
                continue;
            }
            ok = field_of(v->o.m[i].v, d->f[j].t, &out->f[j]);
        }
        for (int j = 0; ok && j < fields; j++) {
            if (sj_get(v, d->f[j].name)) continue;
            if (d->f[j].def == D_REQ) {
                ok = false;
                break;
            }
            field_default(&d->f[j], &out->f[j]);
            ok = default_ok(&d->f[j], &out->f[j]);
        }
    } else {
        size_t m = v->a.n - 1;
        if (m > (size_t)fields) ok = false;
        for (int j = 0; ok && j < fields; j++) {
            if ((size_t)j < m) {
                ok = field_of(v->a.v[j + 1], d->f[j].t, &out->f[j]);
            } else if (d->f[j].def == D_REQ) {
                ok = false;
            } else {
                field_default(&d->f[j], &out->f[j]);
                ok = default_ok(&d->f[j], &out->f[j]);
            }
        }
    }
    if (!ok) st_change_free(out);
    return ok;
}

/* ---- Aides -------------------------------------------------------------------------------- */
void st_applied_free(st_applied *a)
{
    ge_ds_free(&a->what);
    for (size_t i = 0; i < a->n; i++) {
        free(a->rel[i]);
        if (a->val[i]) {
            OPENSSL_cleanse(a->val[i], strlen(a->val[i]));
            free(a->val[i]);
        }
    }
    free(a->rel);
    free(a->val);
    *a = (st_applied){0};
}

static bool add_secret(st_applied *a, const char *rel, const char *val)
{
    char **r = realloc(a->rel, (a->n + 1) * sizeof *r);
    if (!r) return false;
    a->rel = r;
    char **v = realloc(a->val, (a->n + 1) * sizeof *v);
    if (!v) return false;
    a->val = v;
    a->rel[a->n] = st_strdup(rel);
    a->val[a->n] = st_strdup(val);
    a->n++;
    return a->rel[a->n - 1] && a->val[a->n - 1];
}

/* `clean` : trim (blancs Unicode), copie possédée. */
static char *clean(const char *s)
{
    ge_sv t = ge_sv_trim((ge_sv){s, strlen(s)});
    return st_strndup(t.p, t.n);
}

/* `as_deref().map(clean).filter(|x| !x.is_empty())` : nullptr si absent ou vide. */
static char *oclean(const st_fval *v)
{
    if (!v || !v->has || !v->s) return nullptr;
    char *c = clean(v->s);
    if (c && !*c) {
        free(c);
        return nullptr;
    }
    return c;
}

void st_settings_slug(ge_ds *d, const char *s)
{
    size_t n = strlen(s), i = 0, k = 0;
    while (i < n && k < 40) {
        unsigned char c = (unsigned char)s[i];
        size_t l = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        if (l == 1 && (((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            ge_ds_ch(d, (char)(c >= 'A' && c <= 'Z' ? c + 32 : c));
        else
            ge_ds_ch(d, '_');
        i += l;
        k++;
    }
}

static bool id_chars_ok(const char *id)
{
    for (const char *p = id; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return true;
}

static const char *const ID_ERR = "identifiant de chaîne : lettres, chiffres, - et _ (32 au plus)";
static const char *const GROUP_ERR = "groupe d'antenne : lettres, chiffres, - et _ (32 au plus)";
static const char *const HOST_ERR = "adresse du caster invalide (nom d'hôte ou adresse IP, sans port)";

static int ret_err(ge_ds *err) { return err->oom ? -2 : -1; }

[[gnu::format(printf, 2, 3)]] static int ferr(ge_ds *err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *b = nullptr;
    int n = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n >= 0 && (b = malloc((size_t)n + 1))) {
        va_start(ap, fmt);
        vsnprintf(b, (size_t)n + 1, fmt, ap);
        va_end(ap);
        ge_ds_cat(err, b);
        free(b);
    } else {
        err->oom = true;
    }
    return ret_err(err);
}

static st_te *pipelines_mut(st_te_doc *doc, ge_ds *err)
{
    st_te *p = st_te_get(doc->root, "pipeline");
    if (!p || p->kind != ST_TE_AOT) {
        ge_ds_cat(err, "station.toml : pas de table [[pipeline]]");
        return nullptr;
    }
    return p;
}

static st_te *pipeline_mut(st_te_doc *doc, const char *id, ge_ds *err)
{
    st_te *p = pipelines_mut(doc, err);
    if (!p) return nullptr;
    st_te *t = st_te_pipeline(p, id);
    if (!t) st_ds_printf(err, "chaîne %s introuvable", id);
    return t;
}

static bool ins_str(st_te *t, const char *k, const char *v) { return st_te_insert(t, k, st_te_str(v, strlen(v))); }
static bool ins_int(st_te *t, const char *k, int64_t v) { return st_te_insert(t, k, st_te_int(v)); }

static bool set_or_remove(st_te *t, const char *k, const char *v)
{
    if (v) return ins_str(t, k, v);
    st_te_remove(t, k);
    return true;
}

static bool set_types(st_te *t, const char *k, const uint16_t *ty, size_t n)
{
    if (!n) {
        st_te_remove(t, k);
        return true;
    }
    st_te *a = st_te_arr();
    if (!a) return false;
    for (size_t i = 0; i < n; i++)
        if (!st_te_push(a, st_te_int(ty[i]))) {
            st_te_free(a);
            return false;
        }
    return st_te_insert(t, k, a);
}

/* `fresh` : copie sans position (sous-tables comprises, clés au format par défaut). */
static st_te *fresh(const st_te *t)
{
    st_te *n = st_te_table();
    if (!n) return nullptr;
    for (size_t i = 0; i < t->ne; i++) {
        const st_te *v = t->e[i].v;
        st_te *c = v->kind == ST_TE_TAB ? fresh(v) : st_te_clone(v);
        char *k = st_strndup(t->e[i].key.k, t->e[i].key.kn);
        bool ok = c && k && st_te_insert(n, k, c);
        if (!c || !k) st_te_free(c);
        free(k);
        if (!ok) {
            st_te_free(n);
            return nullptr;
        }
    }
    return n;
}

/* Sortie [[pipeline.output]] de la chaîne (créée vide si absente). */
static st_te *outputs_create(st_te *t, const char *pipeline, ge_ds *err, bool *oom)
{
    if (!st_te_get(t, "output") && !st_te_insert(t, "output", st_te_aot())) {
        *oom = true;
        return nullptr;
    }
    st_te *o = st_te_get(t, "output");
    if (!o || o->kind != ST_TE_AOT) {
        st_ds_printf(err, "chaîne %s : [[pipeline.output]] illisible", pipeline);
        return nullptr;
    }
    return o;
}

static st_te *aot_of(st_te *t, const char *k)
{
    st_te *o = st_te_get(t, k);
    return o && o->kind == ST_TE_AOT ? o : nullptr;
}

/* Première des clés présente, puis `as_str` (sinon `dflt`). */
static const char *first_str(st_te *t, const char *const *keys, const char *dflt, size_t *n)
{
    for (const char *const *k = keys; *k; k++) {
        st_te *v = st_te_get(t, *k);
        if (v) {
            const char *s;
            if (st_te_as_str(v, &s, n)) return s;
            break;
        }
    }
    *n = strlen(dflt);
    return dflt;
}

static void put_first(ge_ds *d, st_te *t, const char *const *keys, const char *dflt)
{
    size_t n;
    const char *s = first_str(t, keys, dflt, &n);
    ge_ds_catn(d, s, n);
}

static const st_pipeline *cfg_pipeline(const st_config *c, const char *id)
{
    for (size_t i = 0; i < c->n_pipelines; i++)
        if (!strcmp(c->pipelines[i].id, id)) return &c->pipelines[i];
    return nullptr;
}

static void join(ge_ds *d, char *const *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (i) ge_ds_cat(d, ", ");
        ge_ds_cat(d, v[i]);
    }
}

static int apply_change(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err);

#define F(name) st_change_field(c, name)
#define S(name) (F(name)->s)
#define OOM()                                                                                       \
    do {                                                                                            \
        ret = -2;                                                                                   \
        goto out;                                                                                   \
    } while (0)
#define FAIL()                                                                                      \
    do {                                                                                            \
        ret = ret_err(err);                                                                         \
        goto out;                                                                                   \
    } while (0)

static bool contains_any(const char *s, const char *set)
{
    for (; *set; set++)
        if (strchr(s, *set)) return true;
    return false;
}

/* Texte d'une seule ligne, sans caractère de contrôle (C0, DEL, C1). Écart voulu avec le Rust : sans effet
 * pendant les essais de comparaison. */
static bool une_ligne(const char *s)
{
    if (!s || st_mode_herite()) return true;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7f || (*p == 0xc2 && p[1] >= 0x80 && p[1] < 0xa0)) return false;
    return true;
}

static bool montage_ok(const char *mp)
{
    return *mp && !contains_any(mp, "/ ") && (st_mode_herite() || (!contains_any(mp, "?#") && une_ligne(mp)));
}
#define USER_ERR "utilisateur invalide : un caractère n'est pas permis"

static bool same_types(const st_te *list, const st_fval *types)
{
    if (!list) return !types->n;
    if (list->kind != ST_TE_ARR || list->n != types->n) return false;
    for (size_t i = 0; i < list->n; i++)
        if (list->el[i]->kind != ST_TE_INT || list->el[i]->i != types->v16[i]) return false;
    return true;
}

/* La lecture des anciens fichiers donne priorité aux exclusions. Un réglage sans
 * rapport avec le filtre peut laisser ce dernier tel quel, même en cas de recoupement.
 * Lire le document courant : un changement groupé a pu déplacer une sortie. */
static bool unchanged_filter(const st_te_doc *doc, const char *pipeline, const st_fval *idx,
                             const st_fval *drop, const st_fval *keep)
{
    if (!idx->has || !st_prov_unique()) return false;
    st_te *pipes = aot_of(doc->root, "pipeline");
    st_te *p = pipes ? st_te_pipeline(pipes, pipeline) : nullptr;
    st_te *outs = p ? aot_of(p, "output") : nullptr;
    if (!outs || idx->u >= outs->n) return false;
    const st_te *out = outs->el[idx->u];
    return st_te_str_eq(st_te_get(out, "kind"), "ntrip") &&
           same_types(st_te_get(out, "drop_types"), drop) && same_types(st_te_get(out, "keep_types"), keep);
}

static void uuid_simple(char out[34]);

/* Le mot de passe enregistré partirait-il ailleurs, ou en clair ? Lu dans le document courant : un changement
 * groupé a pu déplacer la sortie. */
static bool autre_caster(const st_te *o, const char *host, uint64_t port, bool tls)
{
    if (!st_te_get(o, "password_file") && !st_te_get(o, "password_env")) return false;
    const st_te *p = st_te_get(o, "port"), *t = st_te_get(o, "tls");
    uint64_t avant = p ? (p->kind == ST_TE_INT && p->i > 0 ? (uint64_t)p->i : 0) : 2101;
    return !st_te_str_eq(st_te_get(o, "host"), host) || avant != port || (t && t->kind == ST_TE_BOOL && t->b && !tls);
}

static int caster_set(bool local_identity, st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    int ret = -1;
    char *host = nullptr, *mp = nullptr, *user = nullptr, *name = nullptr, *ant = nullptr;
    ge_ds rel = {0};
    const char *pipeline = S("pipeline");
    const st_fval *idx = F("index");
    uint64_t port = F("port")->u, version = F("version")->u;
    const st_fval *dt = F("drop_types"), *kt = F("keep_types");
    const char *antenna = nullptr;
    if (F("antenna")->has) {
        ant = clean(F("antenna")->s);
        if (!ant) OOM();
        if (!*ant)
            antenna = nullptr;
        else if (!strcmp(ant, "declared"))
            antenna = "declared";
        else if (!strcmp(ant, "null"))
            antenna = "null";
        else {
            ret = ferr(err, "antenne présentée « %s » inconnue (declared ou null)", ant);
            goto out;
        }
    }
    host = clean(S("host"));
    mp = clean(S("mountpoint"));
    if (!host || !mp) OOM();
    if (!*host || contains_any(host, "/ :")) {
        ge_ds_cat(err, HOST_ERR);
        FAIL();
    }
    if (!montage_ok(mp)) {
        ge_ds_cat(err, "point de montage invalide");
        FAIL();
    }
    if (version != 1 && version != 2) {
        ret = ferr(err, "version NTRIP %u inconnue (1 ou 2)", (unsigned)version);
        goto out;
    }
    if (port == 0) {
        ge_ds_cat(err, "port invalide");
        FAIL();
    }
    user = oclean(F("user"));
    if (!une_ligne(user)) {
        ge_ds_cat(err, USER_ERR);
        FAIL();
    }
    name = oclean(F("name"));
    const char *password = F("password")->has && *F("password")->s ? F("password")->s : nullptr;
    for (size_t i = 0; i < dt->n + kt->n; i++) {
        uint16_t t = i < dt->n ? dt->v16[i] : kt->v16[i - dt->n];
        if (t < 1 || t > 4095) {
            ret = ferr(err, "type RTCM %u hors de 1 à 4095", (unsigned)t);
            goto out;
        }
    }
    bool unchanged = unchanged_filter(doc, pipeline, idx, dt, kt);
    for (size_t i = 0; !unchanged && i < dt->n; i++)
        for (size_t j = 0; j < kt->n; j++)
            if (dt->v16[i] == kt->v16[j]) {
                ge_ds_cat(err, "un type ne peut pas être à la fois retiré et gardé");
                FAIL();
            }
    for (size_t p = 0; p < cur->n_pipelines; p++) {
        const st_pipeline *pp = &cur->pipelines[p];
        for (size_t k = 0; k < pp->n_outputs; k++) {
            const st_output *o = &pp->outputs[k];
            if (o->kind == ST_OUT_NTRIP && !strcmp(o->host, host) && o->port == port && !strcmp(o->mountpoint, mp) &&
                !(!strcmp(pp->id, pipeline) && idx->has && idx->u == k)) {
                ret = ferr(err, "%s:%u/%s est déjà alimenté par une autre sortie de cette station", host, (unsigned)port,
                           mp);
                goto out;
            }
        }
    }
    ge_ds_cat(&rel, local_identity ? "secrets/liaison-source-" : "secrets/caster-");
    st_settings_slug(&rel, pipeline);
    ge_ds_ch(&rel, '-');
    st_settings_slug(&rel, host);
    ge_ds_ch(&rel, '-');
    st_settings_slug(&rel, mp);
    if (local_identity) {
        /* La configuration précédente reste utilisable jusqu’au remplacement atomique. */
        char suffix[34];
        uuid_simple(suffix);
        ge_ds_cat(&rel, suffix);
    }
    if (rel.oom) OOM();
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) FAIL();
    bool oom = false;
    st_te *outs = outputs_create(t, pipeline, err, &oom);
    if (oom) OOM();
    if (!outs) FAIL();
    if (idx->has) {
        if (idx->u >= outs->n) {
            ret = ferr(err, "chaîne %s : sortie %llu introuvable", pipeline, (unsigned long long)idx->u);
            goto out;
        }
        st_te *o = outs->el[idx->u];
        if (!st_te_str_eq(st_te_get(o, "kind"), "ntrip")) {
            ret = ferr(err, "chaîne %s : la sortie %llu n'est pas un caster NTRIP", pipeline,
                       (unsigned long long)idx->u);
            goto out;
        }
        if (c->sans_session && !password && autre_caster(o, host, port, F("tls")->b)) {
            ge_ds_cat(err, "l'adresse de ce caster change : entrez le mot de passe de la station");
            ret = ST_SETTINGS_SESSION;
            goto out;
        }
        if (!ins_str(o, "host", host) || !ins_int(o, "port", (int64_t)port) || !ins_str(o, "mountpoint", mp) ||
            !ins_int(o, "version", (int64_t)version) ||
            ((F("user")->has || st_mode_herite()) && !set_or_remove(o, "user", user)) ||
            !set_or_remove(o, "name", name))
            OOM();
        if (F("tls")->b) {
            if (!st_te_insert(o, "tls", st_te_bool(true))) OOM();
        } else {
            st_te_remove(o, "tls");
        }
        if (!unchanged &&
            (!set_types(o, "drop_types", dt->v16, dt->n) || !set_types(o, "keep_types", kt->v16, kt->n)))
            OOM();
        if (antenna && !strcmp(antenna, "null")) {
            if (!ins_str(o, "antenna", "null")) OOM();
        } else if (antenna) {
            st_te_remove(o, "antenna");
        }
        if (password) {
            if (!ins_str(o, "password_file", rel.s)) OOM();
            st_te_remove(o, "password_env");
            if (!add_secret(a, rel.s, password)) OOM();
        }
        st_ds_printf(&a->what, "caster %s:%u/%s modifié dans la chaîne %s%s", host, (unsigned)port, mp, pipeline,
                     password ? " (mot de passe changé)" : "");
    } else {
        if (!password) {
            ge_ds_cat(err, "mot de passe du caster requis pour un nouveau caster");
            FAIL();
        }
        st_te *o = st_te_table();
        if (!o) OOM();
        bool ok = ins_str(o, "kind", "ntrip") && ins_str(o, "host", host) && ins_int(o, "port", (int64_t)port) &&
                  ins_str(o, "mountpoint", mp) && ins_int(o, "version", (int64_t)version) &&
                  set_or_remove(o, "user", user) && ins_str(o, "password_file", rel.s) &&
                  set_or_remove(o, "name", name) && (!F("tls")->b || st_te_insert(o, "tls", st_te_bool(true))) &&
                  set_types(o, "drop_types", dt->v16, dt->n) && set_types(o, "keep_types", kt->v16, kt->n) &&
                  (!(antenna && !strcmp(antenna, "null")) || ins_str(o, "antenna", "null"));
        if (!ok) {
            st_te_free(o);
            OOM();
        }
        if (!st_te_push(outs, o)) OOM();
        st_ds_printf(&a->what, "caster %s:%u/%s ajouté à la chaîne %s", host, (unsigned)port, mp, pipeline);
        if (!add_secret(a, rel.s, password)) OOM();
    }
    ret = a->what.oom ? -2 : 0;
out:
    free(host);
    free(mp);
    free(user);
    free(name);
    free(ant);
    ge_ds_free(&rel);
    return ret;
}

static int caster_remove(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    uint64_t index = F("index")->u;
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    st_te *outs = aot_of(t, "output");
    if (!outs) return ferr(err, "chaîne %s : aucune sortie", pipeline);
    if (index >= outs->n) return ferr(err, "chaîne %s : sortie %llu introuvable", pipeline, (unsigned long long)index);
    st_te *o = outs->el[index];
    ge_ds label = {0};
    static const char *const K1[] = {"kind", nullptr}, *const K2[] = {"host", "listen", "dir", nullptr},
                             *const K3[] = {"mountpoint", nullptr};
    put_first(&label, o, K1, "?");
    ge_ds_ch(&label, ' ');
    put_first(&label, o, K2, "?");
    ge_ds_ch(&label, '/');
    put_first(&label, o, K3, "");
    st_te_free(st_te_take_at(outs, index));
    st_ds_printf(&a->what, "sortie %s retirée de la chaîne %s", label.s ? label.s : "", pipeline);
    bool oom = label.oom;
    ge_ds_free(&label);
    return oom || a->what.oom ? -2 : 0;
}

/* `u16::from_str` (signe + accepté). */
static bool parse_u16(const char *s, size_t n)
{
    uint64_t v;
    return ge_parse_uint((ge_sv){s, n}, 65535, &v);
}

static int initial_recording(st_te_doc *doc, const char *id, ge_ds *err);

static int receiver_add(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    int ret = -1;
    char *id = oclean(F("id"));
    char *dev = nullptr, *addr = nullptr, *ant = nullptr;
    ge_ds label = {0};
    st_te *inp = nullptr, *t = nullptr;
    st_te *present = st_te_get(doc->root, "pipeline");
    bool first = !st_mode_herite() && !cur->n_pipelines && cur->has_auto_receivers && cur->auto_receivers &&
                 !cur->n_hub && (!present || !present->n);
    bool rinex = F("rinex")->b;
    if (rinex && !first) {
        ge_ds_cat(err, "la Station doit encore attendre son premier récepteur");
        FAIL();
    }
    if (!st_mode_herite() && st_config_receivers(cur) >= 4) {
        ge_ds_cat(err, "quatre récepteurs au plus");
        FAIL();
    }
    if (first && !id) {
        id = st_strdup("base");
        if (!id) OOM();
    }
    if (!id) {
        for (unsigned n = 2;; n++) {
            char b[32];
            snprintf(b, sizeof b, "base%u", n);
            if (!cfg_pipeline(cur, b)) {
                id = st_strdup(b);
                break;
            }
        }
        if (!id) OOM();
    }
    if (!*id || strlen(id) > 32 || !id_chars_ok(id)) {
        ge_ds_cat(err, "identifiant de chaîne invalide : lettres, chiffres, « - » et « _ » (32 au plus)");
        FAIL();
    }
    if (cfg_pipeline(cur, id)) {
        ret = ferr(err, "la chaîne %s existe déjà", id);
        goto out;
    }
    const st_fval *in = F("input");
    inp = st_te_table();
    if (!inp) OOM();
    if (in->serial) {
        dev = clean(in->device);
        if (!dev) OOM();
        if (!*dev) {
            ge_ds_cat(err, "port série requis");
            FAIL();
        }
        for (size_t p = 0; p < cur->n_pipelines; p++)
            for (size_t i = 0; i < cur->pipelines[p].n_inputs; i++) {
                const st_input *x = &cur->pipelines[p].inputs[i];
                if (x->kind == ST_IN_SERIAL && !strcmp(x->device, dev)) {
                    ret = ferr(err, "%s est déjà le port du récepteur de la chaîne %s", dev, cur->pipelines[p].id);
                    goto out;
                }
            }
        uint32_t baud = in->has_baud ? in->baud : 115200;
        if (!ins_str(inp, "kind", "serial") || !ins_str(inp, "device", dev) || !ins_int(inp, "baud", baud)) OOM();
        st_ds_printf(&label, "série %s à %u bauds", dev, (unsigned)baud);
    } else {
        addr = clean(in->address);
        if (!addr) OOM();
        const char *colon = strrchr(addr, ':');
        if (!colon || !parse_u16(colon + 1, strlen(colon + 1))) {
            ge_ds_cat(err, "adresse TCP invalide (hôte:port)");
            FAIL();
        }
        if (!ins_str(inp, "kind", "tcp") || !ins_str(inp, "address", addr)) OOM();
        st_ds_printf(&label, "tcp %s", addr);
    }
    t = st_te_table();
    if (!t || !ins_str(t, "id", id)) OOM();
    st_te *ins = st_te_aot();
    if (!ins) OOM();
    if (!st_te_push(ins, inp)) {
        inp = nullptr;
        st_te_free(ins);
        OOM();
    }
    inp = nullptr;
    if (!st_te_insert(t, "input", ins)) OOM();
    ant = oclean(F("antenna"));
    const st_fval *sid = F("station_id");
    if (sid->has || ant) {
        st_te *st = st_te_table();
        if (!st) OOM();
        if (sid->has) {
            if (sid->u > 4095) {
                st_te_free(st);
                ge_ds_cat(err, "station_id au-delà de 4095");
                FAIL();
            }
            if (!ins_int(st, "station_id", (int64_t)sid->u)) {
                st_te_free(st);
                OOM();
            }
        }
        if (ant && !ins_str(st, "antenna", ant)) {
            st_te_free(st);
            OOM();
        }
        if (!st_te_insert(t, "station", st)) OOM();
    }
    /* Seul receiver_add peut créer la première table, y compris si un
     * tableau vide avait été écrit explicitement dans le fichier. */
    if (first && (!present || present->kind == ST_TE_ARR) &&
        !st_te_insert(doc->root, "pipeline", st_te_aot())) OOM();
    st_te *pipes = pipelines_mut(doc, err);
    if (!pipes) FAIL();
    if (!st_te_push(pipes, t)) {
        t = nullptr;
        OOM();
    }
    t = nullptr;
    if (rinex) {
        ret = initial_recording(doc, id, err);
        if (ret) goto out;
    }
    st_ds_printf(&a->what, "chaîne %s ajoutée (%s) ; casters à ajouter ensuite", id, label.s ? label.s : "");
    if (rinex) ge_ds_cat(&a->what, " ; enregistrement RINEX quotidien");
    ret = a->what.oom || label.oom ? -2 : 0;
out:
    st_te_free(inp);
    st_te_free(t);
    free(id);
    free(dev);
    free(addr);
    free(ant);
    ge_ds_free(&label);
    return ret;
}

static int receiver_remove(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *id = S("id");
    st_te *pipes = pipelines_mut(doc, err);
    if (!pipes) return ret_err(err);
    size_t n = pipes->n, pos = SIZE_MAX;
    for (size_t i = 0; i < n && pos == SIZE_MAX; i++)
        if (st_te_str_eq(st_te_get(pipes->el[i], "id"), id)) pos = i;
    if (pos == SIZE_MAX) return ferr(err, "chaîne %s introuvable", id);
    if (n == 1) {
        ge_ds_cat(err, "la dernière chaîne ne se retire pas : la station n'aurait plus de récepteur");
        return ret_err(err);
    }
    st_te_free(st_te_take_at(pipes, pos));
    bool hub_removed = false;
    st_te *hub = st_te_get(doc->root, "hub");
    if (hub && hub->kind == ST_TE_AOT) {
        size_t before = hub->n;
        for (size_t i = hub->n; i-- > 0;)
            if (st_te_str_eq(st_te_get(hub->el[i], "pipeline"), id)) st_te_free(st_te_take_at(hub, i));
        hub_removed = hub->n != before;
        if (!hub->n) st_te_remove(doc->root, "hub");
    } else if (hub && hub->kind == ST_TE_TAB && st_te_str_eq(st_te_get(hub, "pipeline"), id)) {
        st_te_remove(doc->root, "hub");
        hub_removed = true;
    }
    st_ds_printf(&a->what, "chaîne %s retirée%s", id, hub_removed ? " (et sa liaison hub)" : "");
    return a->what.oom ? -2 : 0;
}

/* Table [pipeline.station] (créée si absente) ; `like` : Table ou InlineTable. */
static st_te *station_table(st_te *t, const char *who, bool like, ge_ds *err, bool *oom)
{
    if (!st_te_get(t, "station") && !st_te_insert(t, "station", st_te_table())) {
        *oom = true;
        return nullptr;
    }
    st_te *st = st_te_get(t, "station");
    if (!st || !(like ? st_te_is_table_like(st) : st->kind == ST_TE_TAB)) {
        st_ds_printf(err, "chaîne %s : [pipeline.station] illisible", who);
        return nullptr;
    }
    return st;
}

static bool ascii_graphic_or_space(const char *s)
{
    for (const char *p = s; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        if (!((ch >= 0x21 && ch <= 0x7e) || ch == ' ')) return false;
    }
    return true;
}

static bool group_ok(const char *g) { return strlen(g) <= 32 && id_chars_ok(g); }

static int antenna_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    int ret = -1;
    const char *pipeline = S("pipeline");
    char *ant = oclean(F("antenna")), *ser = oclean(F("antenna_serial")), *grp = oclean(F("antenna_group"));
    if (ant && (strlen(ant) > 31 || !ascii_graphic_or_space(ant))) {
        ge_ds_cat(err, "type d'antenne : 31 caractères ASCII au plus");
        FAIL();
    }
    if (ant)
        for (char *p = ant; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    if (ser && (strlen(ser) > 31 || !ascii_graphic_or_space(ser))) {
        ge_ds_cat(err, "numéro de série de l'antenne : 31 caractères ASCII au plus");
        FAIL();
    }
    if (grp && !group_ok(grp)) {
        ge_ds_cat(err, GROUP_ERR);
        FAIL();
    }
    const st_fval *h = F("antenna_height_m"), *pco = F("pco_l1_neu_mm");
    if (h->has && !(h->f >= 0.0 && h->f <= 100.0)) {
        ge_ds_cat(err, "hauteur d'antenne hors de 0 à 100 m");
        FAIL();
    }
    if (pco->has)
        for (int k = 0; k < 3; k++)
            if (!isfinite(pco->a3[k]) || fabs(pco->a3[k]) > 300.0) {
                ge_ds_cat(err, "décalage du centre de phase hors de ±300 mm");
                FAIL();
            }
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) FAIL();
    bool oom = false;
    st_te *st = station_table(t, pipeline, false, err, &oom);
    if (oom) OOM();
    if (!st) FAIL();
    if (!set_or_remove(st, "antenna", ant) || !set_or_remove(st, "antenna_serial", ser) ||
        !set_or_remove(st, "antenna_group", grp))
        OOM();
    if (h->has) {
        if (!st_te_insert(st, "antenna_height_m", st_te_float(round(h->f * 1e4) / 1e4))) OOM();
    } else {
        st_te_remove(st, "antenna_height_m");
    }
    if (pco->has) {
        st_te *arr = st_te_arr();
        if (!arr) OOM();
        for (int k = 0; k < 3; k++)
            if (!st_te_push(arr, st_te_float(round(pco->a3[k] * 100.0) / 100.0))) {
                st_te_free(arr);
                OOM();
            }
        if (!st_te_insert(st, "antenna_pco_l1_neu_mm", arr)) OOM();
    } else {
        st_te_remove(st, "antenna_pco_l1_neu_mm");
    }
    st_ds_printf(&a->what, "antenne de la chaîne %s : %s", pipeline, ant ? ant : "non déclarée");
    if (grp) st_ds_printf(&a->what, ", groupe %s", grp);
    ret = a->what.oom ? -2 : 0;
out:
    free(ant);
    free(ser);
    free(grp);
    return ret;
}

static int output_move(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline"), *to = S("to");
    uint64_t index = F("index")->u;
    if (!strcmp(pipeline, to)) return ferr(err, "la sortie est déjà sur la chaîne %s", to);
    if (!pipeline_mut(doc, to, err)) return ret_err(err);
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    st_te *outs = aot_of(t, "output");
    if (!outs) return ferr(err, "chaîne %s : aucune sortie", pipeline);
    if (index >= outs->n) return ferr(err, "chaîne %s : sortie %llu introuvable", pipeline, (unsigned long long)index);
    st_te *old = st_te_take_at(outs, index);
    st_te *o = fresh(old);
    st_te_free(old);
    if (!o) return -2;
    ge_ds label = {0};
    static const char *const K1[] = {"kind", nullptr}, *const K2[] = {"mountpoint", "listen", "dir", "device", nullptr};
    put_first(&label, o, K1, "?");
    ge_ds_ch(&label, ' ');
    put_first(&label, o, K2, "");
    st_te *tt = pipeline_mut(doc, to, err);
    bool oom = false;
    st_te *dst = tt ? outputs_create(tt, to, err, &oom) : nullptr;
    if (!dst) {
        st_te_free(o);
        ge_ds_free(&label);
        return oom ? -2 : ret_err(err);
    }
    if (!st_te_push(dst, o)) {
        ge_ds_free(&label);
        return -2;
    }
    ge_sv l = ge_sv_trim((ge_sv){label.s ? label.s : "", label.len});
    ge_ds_cat(&a->what, "sortie ");
    ge_ds_catn(&a->what, l.p, l.n);
    st_ds_printf(&a->what, " déplacée de la chaîne %s vers la chaîne %s", pipeline, to);
    oom = label.oom;
    ge_ds_free(&label);
    return oom || a->what.oom ? -2 : 0;
}

static int secours_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    const st_fval *from = F("from");
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    st_te *ins = aot_of(t, "input");
    if (!ins) return ferr(err, "chaîne %s : [[pipeline.input]] illisible", pipeline);
    for (size_t i = ins->n; i-- > 0;)
        if (st_te_str_eq(st_te_get(ins->el[i], "kind"), "chain")) st_te_free(st_te_take_at(ins, i));
    for (size_t k = 0; k < from->n; k++) {
        char *id = clean(from->vs[k]);
        st_te *i = st_te_table();
        bool ok = id && i && ins_str(i, "kind", "chain") && ins_str(i, "id", id);
        free(id);
        if (!ok) {
            st_te_free(i);
            return -2;
        }
        if (!st_te_push(ins, i)) return -2;
    }
    if (!from->n) {
        st_ds_printf(&a->what, "chaîne %s : plus de secours par une autre chaîne", pipeline);
    } else {
        st_ds_printf(&a->what, "chaîne %s : secours par ", pipeline);
        join(&a->what, from->vs, from->n);
    }
    return a->what.oom ? -2 : 0;
}

static int complete_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    const st_fval *from = F("from");
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    if (!from->n) {
        st_te_remove(t, "complete");
        st_ds_printf(&a->what, "chaîne %s : complément de constellations retiré", pipeline);
        return a->what.oom ? -2 : 0;
    }
    st_te *ct = st_te_table(), *arr = st_te_arr();
    bool ok = ct && arr;
    for (size_t k = 0; ok && k < from->n; k++) {
        char *id = clean(from->vs[k]);
        ok = id && st_te_push(arr, st_te_str(id, strlen(id)));
        free(id);
    }
    if (!ok) {
        st_te_free(ct);
        st_te_free(arr);
        return -2;
    }
    if (!st_te_insert(ct, "from", arr)) {
        st_te_free(ct);
        return -2;
    }
    if (!st_te_insert(t, "complete", ct)) return -2;
    st_ds_printf(&a->what, "chaîne %s : constellations manquantes complétées par ", pipeline);
    join(&a->what, from->vs, from->n);
    return a->what.oom ? -2 : 0;
}

static int experimental_add(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    int ret = -1;
    char *id = clean(S("id"));
    const char *source = S("source");
    st_te *t = nullptr;
    if (!id) return -2;
    if (!*id || strlen(id) > 32 || !id_chars_ok(id)) {
        ge_ds_cat(err, ID_ERR);
        FAIL();
    }
    if (cfg_pipeline(cur, id)) {
        ret = ferr(err, "la chaîne %s existe déjà", id);
        goto out;
    }
    const st_pipeline *src = cfg_pipeline(cur, source);
    if (!src) {
        ret = ferr(err, "chaîne %s introuvable", source);
        goto out;
    }
    bool own = false;
    for (size_t i = 0; i < src->n_inputs; i++)
        if (src->inputs[i].kind != ST_IN_CHAIN) own = true;
    if (!own) {
        ret = ferr(err, "la chaîne %s n'a pas de récepteur à elle : prenez celui qu'elle lit", source);
        goto out;
    }
    st_te *pipes = pipelines_mut(doc, err);
    if (!pipes) FAIL();
    st_te *srct = st_te_pipeline(pipes, source);
    st_te *station = srct ? st_te_get(srct, "station") : nullptr;
    t = st_te_table();
    if (!t || !ins_str(t, "id", id)) OOM();
    if (station && station->kind == ST_TE_TAB && !st_te_insert(t, "station", fresh(station))) OOM();
    st_te *ins = st_te_aot(), *i = st_te_table();
    if (!ins || !i || !ins_str(i, "kind", "chain") || !ins_str(i, "id", source)) {
        st_te_free(ins);
        st_te_free(i);
        OOM();
    }
    if (!st_te_push(ins, i)) {
        st_te_free(ins);
        OOM();
    }
    if (!st_te_insert(t, "input", ins)) OOM();
    if (!st_te_push(pipes, t)) {
        t = nullptr;
        OOM();
    }
    t = nullptr;
    st_ds_printf(&a->what, "chaîne expérimentale %s ajoutée (récepteur de la chaîne %s)", id, source);
    ret = a->what.oom ? -2 : 0;
out:
    st_te_free(t);
    free(id);
    return ret;
}

static int monitor_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    char *r = oclean(F("reference"));
    if (!r) {
        st_te_remove(t, "monitor");
        st_ds_printf(&a->what, "chaîne %s : contrôle de position retiré", pipeline);
        return a->what.oom ? -2 : 0;
    }
    st_te *m = st_te_table();
    bool ok = m && ins_str(m, "reference", r);
    if (!ok) st_te_free(m);
    ok = ok && st_te_insert(t, "monitor", m);
    st_ds_printf(&a->what, "chaîne %s : position de l'antenne contrôlée depuis la chaîne %s", pipeline, r);
    free(r);
    return !ok || a->what.oom ? -2 : 0;
}

static int neighbor_add(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    int ret = -1;
    char *id = clean(S("id")), *host = clean(S("host")), *mp = clean(S("mountpoint")), *user = nullptr;
    uint64_t port = F("port")->u;
    st_te *i = nullptr, *t = nullptr;
    ge_ds rel = {0};
    if (!id || !host || !mp) OOM();
    if (!*id || strlen(id) > 32 || !id_chars_ok(id)) {
        ge_ds_cat(err, ID_ERR);
        FAIL();
    }
    if (cfg_pipeline(cur, id)) {
        ret = ferr(err, "la chaîne %s existe déjà", id);
        goto out;
    }
    if (!*host || contains_any(host, "/ :")) {
        ge_ds_cat(err, HOST_ERR);
        FAIL();
    }
    if (!montage_ok(mp)) {
        ge_ds_cat(err, "point de montage invalide");
        FAIL();
    }
    i = st_te_table();
    if (!i || !ins_str(i, "kind", "ntrip") || !ins_str(i, "host", host) || !ins_int(i, "port", (int64_t)port) ||
        !ins_str(i, "mountpoint", mp))
        OOM();
    user = oclean(F("user"));
    if (!une_ligne(user)) {
        ge_ds_cat(err, USER_ERR);
        FAIL();
    }
    if (!set_or_remove(i, "user", user)) OOM();
    if (F("tls")->b && !st_te_insert(i, "tls", st_te_bool(true))) OOM();
    const st_fval *pw = F("password");
    bool secret = pw->has && *pw->s;
    if (secret) {
        ge_ds_cat(&rel, "secrets/voisine-");
        st_settings_slug(&rel, id);
        if (rel.oom || !ins_str(i, "password_file", rel.s)) OOM();
    }
    t = st_te_table();
    if (!t || !ins_str(t, "id", id)) OOM();
    st_te *ins = st_te_aot();
    if (!ins) OOM();
    if (!st_te_push(ins, i)) {
        i = nullptr;
        st_te_free(ins);
        OOM();
    }
    i = nullptr;
    if (!st_te_insert(t, "input", ins)) OOM();
    st_te *pipes = pipelines_mut(doc, err);
    if (!pipes) FAIL();
    if (!st_te_push(pipes, t)) {
        t = nullptr;
        OOM();
    }
    t = nullptr;
    st_ds_printf(&a->what, "base voisine %s ajoutée (%s:%u/%s, sans sortie)", id, host, (unsigned)port, mp);
    if (secret && !add_secret(a, rel.s, pw->s)) OOM();
    ret = a->what.oom ? -2 : 0;
out:
    st_te_free(i);
    st_te_free(t);
    free(id);
    free(host);
    free(mp);
    free(user);
    ge_ds_free(&rel);
    return ret;
}

static int antenna_group_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const st_fval *ps = F("pipelines");
    char *g = oclean(F("group"));
    if (g && !group_ok(g)) {
        free(g);
        ge_ds_cat(err, GROUP_ERR);
        return ret_err(err);
    }
    for (size_t k = 0; k < ps->n; k++) {
        st_te *t = pipeline_mut(doc, ps->vs[k], err);
        bool oom = false;
        st_te *st = t ? station_table(t, ps->vs[k], false, err, &oom) : nullptr;
        if (!st || !set_or_remove(st, "antenna_group", g)) {
            free(g);
            return oom || st ? -2 : ret_err(err);
        }
    }
    if (g) {
        ge_ds_cat(&a->what, "chaînes ");
        join(&a->what, ps->vs, ps->n);
        st_ds_printf(&a->what, " sur la même antenne (groupe %s)", g);
    } else {
        ge_ds_cat(&a->what, "groupe d'antenne retiré des chaînes ");
        join(&a->what, ps->vs, ps->n);
    }
    free(g);
    return a->what.oom ? -2 : 0;
}

/* Liaison de la chaîne : `pipeline` (chaîne) ou, à défaut, la première chaîne. */
static bool hub_mine(st_te *t, const char *pipeline, const char *first)
{
    const char *s;
    size_t n;
    if (st_te_as_str(st_te_get(t, "pipeline"), &s, &n)) return n == strlen(pipeline) && !memcmp(s, pipeline, n);
    return !strcmp(first, pipeline);
}

static int hub_remove(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    const char *first = cur->n_pipelines ? cur->pipelines[0].id : "";
    bool removed = false;
    st_te *hub = st_te_get(doc->root, "hub");
    if (hub && hub->kind == ST_TE_AOT) {
        size_t before = hub->n;
        for (size_t i = hub->n; i-- > 0;)
            if (hub_mine(hub->el[i], pipeline, first)) st_te_free(st_te_take_at(hub, i));
        removed = hub->n != before;
        if (!hub->n) st_te_remove(doc->root, "hub");
    } else if (hub && hub->kind == ST_TE_TAB && hub_mine(hub, pipeline, first)) {
        st_te_remove(doc->root, "hub");
        removed = true;
    }
    if (!removed) return ferr(err, "la chaîne %s n'a pas de liaison hub", pipeline);
    st_ds_printf(&a->what, "liaison hub de la chaîne %s retirée", pipeline);
    return a->what.oom ? -2 : 0;
}

static int hub_station_updates(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    bool en = F("enabled")->b;
    st_te *links = aot_of(doc->root, "hub");
    if (!links || !links->n) {
        ge_ds_cat(err, "station non reliée au hub");
        return ret_err(err);
    }
    for (size_t i = 0; i < links->n; i++)
        if (!st_te_insert(links->el[i], "update", st_te_bool(en))) return -2;
    ge_ds_cat(&a->what, en ? "mises à jour de la Station par le hub autorisées"
                           : "mises à jour de la Station par le hub refusées");
    return a->what.oom ? -2 : 0;
}

static int recording_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    int ret = -1;
    const char *pipeline = S("pipeline"), *kind = S("kind"), *version = S("version"), *period = S("period");
    const st_fval *idx = F("index");
    char *push = oclean(F("push")), *dir = oclean(F("dir")), *marker = nullptr;
    st_te *o = nullptr;
    /* Dépôt masqué à un visiteur sans session : le formulaire demande de garder celui en place. */
    if (!push && F("keep_push")->b && idx->has) {
        st_te *pipes = aot_of(doc->root, "pipeline"), *p = pipes ? st_te_pipeline(pipes, pipeline) : nullptr;
        st_te *outs = p ? aot_of(p, "output") : nullptr;
        const char *s;
        size_t n;
        if (outs && idx->u < outs->n && st_te_as_str(st_te_get(outs->el[idx->u], "push"), &s, &n) &&
            !(push = st_strndup(s, n)))
            OOM();
    }
    if (push) {
        if (strcmp(kind, "rinex")) {
            ge_ds_cat(err, "envoi (push) : enregistrement RINEX seulement");
            FAIL();
        }
        if (!st_check_remote(push)) {
            ge_ds_cat(err, "envoi (push)");
            FAIL();
        }
    }
    bool rinex = !strcmp(kind, "rinex");
    if (!rinex && strcmp(kind, "rtcm")) {
        ge_ds_cat(err, "enregistrement : rinex ou rtcm");
        FAIL();
    }
    if (rinex && strcmp(version, "3.04") && strcmp(version, "3.05") && strcmp(version, "4.02")) {
        ge_ds_cat(err, "version RINEX : 3.04, 3.05 ou 4.02");
        FAIL();
    }
    if (strcmp(period, "hourly") && strcmp(period, "daily")) {
        ge_ds_cat(err, "découpage : hourly (horaire) ou daily (quotidien)");
        FAIL();
    }
    if (!dir) {
        ge_ds d = {0};
        ge_ds_cat(&d, "enregistrements/");
        st_settings_slug(&d, pipeline);
        dir = st_ds_take(&d);
        if (!dir) OOM();
    }
    if (strstr(dir, "..") || !une_ligne(dir)) {
        ge_ds_cat(err, "dossier d'enregistrement invalide");
        FAIL();
    }
    marker = oclean(F("marker"));
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) FAIL();
    bool oom = false;
    st_te *outs = outputs_create(t, pipeline, err, &oom);
    if (oom) OOM();
    if (!outs) FAIL();
    o = st_te_table();
    if (!o || !ins_str(o, "kind", rinex ? "rinex" : "file") || !ins_str(o, "dir", dir)) OOM();
    if (rinex) {
        if (!ins_str(o, "version", version) || !ins_str(o, "period", period) ||
            !st_te_insert(o, "interval_s", st_te_float(F("interval_s")->f)))
            OOM();
        if (!F("gzip")->b && !st_te_insert(o, "gzip", st_te_bool(false))) OOM();
        if (F("hatanaka")->b && !st_te_insert(o, "hatanaka", st_te_bool(true))) OOM();
        if (marker && !ins_str(o, "marker", marker)) OOM();
        if (push && !ins_str(o, "push", push)) OOM();
    }
    if (!ins_int(o, "keep_days", (int64_t)F("keep_days")->u)) OOM();
    if (idx->has) {
        if (idx->u >= outs->n) {
            ret = ferr(err, "chaîne %s : sortie %llu introuvable", pipeline, (unsigned long long)idx->u);
            goto out;
        }
        size_t n;
        static const char *const KK[] = {"kind", nullptr};
        const char *k = first_str(outs->el[idx->u], KK, "", &n);
        if (!((n == 5 && !memcmp(k, "rinex", 5)) || (n == 4 && !memcmp(k, "file", 4)))) {
            ret = ferr(err, "chaîne %s : la sortie %llu n'est pas un enregistrement", pipeline,
                       (unsigned long long)idx->u);
            goto out;
        }
        /* Un enregistrement suspendu le reste (écart voulu avec le Rust, qui le remettait en marche). */
        st_te *en = st_te_get(outs->el[idx->u], "enabled");
        if (en && en->kind == ST_TE_BOOL && !en->b && !st_te_insert(o, "enabled", st_te_bool(false))) OOM();
        st_te_free(outs->el[idx->u]);
        outs->el[idx->u] = o;
        o = nullptr;
        st_ds_printf(&a->what, "enregistrement %s modifié dans la chaîne %s (%s)", kind, pipeline, dir);
    } else {
        if (!st_te_push(outs, o)) {
            o = nullptr;
            OOM();
        }
        o = nullptr;
        st_ds_printf(&a->what, "enregistrement %s ajouté à la chaîne %s (%s)", kind, pipeline, dir);
    }
    ret = a->what.oom ? -2 : 0;
out:
    st_te_free(o);
    free(push);
    free(dir);
    free(marker);
    return ret;
}

static size_t utf8_chars(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xc0) != 0x80) n++;
    return n;
}

static st_te *float_arr(const double *v, const double *scale)
{
    st_te *arr = st_te_arr();
    if (!arr) return nullptr;
    for (int k = 0; k < 3; k++)
        if (!st_te_push(arr, st_te_float(round(v[k] * scale[k]) / scale[k]))) {
            st_te_free(arr);
            return nullptr;
        }
    return arr;
}

static int position_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    const st_fval *sid = F("station_id");
    if (sid->has && sid->u > 4095) return ferr(err, "station_id au-delà de 4095");
    bool create = !st_te_get(t, "station");
    bool oom = false;
    st_te *st = station_table(t, pipeline, true, err, &oom);
    if (oom) return -2;
    if (!st) return ret_err(err);
    const st_fval *lat = F("lat"), *lon = F("lon"), *h = F("h"), *e = F("ecef");
    if (e->has) {
        const double *v = e->a3;
        double r = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!isfinite(v[0]) || !isfinite(v[1]) || !isfinite(v[2]) || !(r >= 6300000.0 && r < 6400000.0)) {
            ge_ds_cat(err, "position ECEF hors limites (à la surface de la Terre, en mètres)");
            return ret_err(err);
        }
        static const double sc[3] = {1e4, 1e4, 1e4};
        st_te *arr = float_arr(v, sc);
        if (!arr) return -2;
        st_te_remove(st, "llh");
        if (!st_te_insert(st, "ecef", arr)) return -2;
    } else if (lat->has && lon->has && h->has) {
        if (!(lat->f >= -90.0 && lat->f <= 90.0) || !(lon->f >= -180.0 && lon->f <= 180.0) ||
            !(h->f >= -500.0 && h->f <= 9000.0)) {
            ge_ds_cat(err, "position hors limites");
            return ret_err(err);
        }
        double v[3] = {lat->f, lon->f, h->f};
        static const double sc[3] = {1e9, 1e9, 1e4};
        st_te *arr = float_arr(v, sc);
        if (!arr) return -2;
        st_te_remove(st, "ecef");
        if (!st_te_insert(st, "llh", arr)) return -2;
    } else {
        ge_ds_cat(err, "position incomplète : latitude, longitude et hauteur, ou X, Y, Z");
        return ret_err(err);
    }
    /* Une position modifiée ne change jamais le numéro d'une table
     * existante. Lors de sa création, 0 est un numéro explicite valide. */
    if (create && sid->has && !ins_int(st, "station_id", (int64_t)sid->u)) return -2;
    const st_fval *ah = F("antenna_height_m");
    if (ah->has && !st_te_insert(st, "antenna_height_m", st_te_float(round(ah->f * 1e4) / 1e4))) return -2;
    static const char *const keys[2] = {"frame", "origin"};
    static const size_t maxs[2] = {32, 160};
    for (int k = 0; k < 2; k++) {
        const st_fval *v = F(keys[k]);
        char *x = oclean(v);
        if (x && utf8_chars(x) > maxs[k]) {
            free(x);
            return ferr(err, "%s : %zu caractères au plus", keys[k], maxs[k]);
        }
        if (x) {
            bool ok = ins_str(st, keys[k], x);
            free(x);
            if (!ok) return -2;
        } else if (v->has) {
            st_te_remove(st, keys[k]);
        }
    }
    st_ds_printf(&a->what, "position déclarée de la chaîne %s remplacée", pipeline);
    return a->what.oom ? -2 : 0;
}

static int local_set(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    int ret = -1;
    const char *pipeline = S("pipeline"), *kind = S("kind");
    const st_fval *idx = F("index"), *mc = F("max_clients"), *pw = F("password");
    char *listen = oclean(F("listen")), *mp = oclean(F("mountpoint")), *user = oclean(F("user")), *dev = nullptr;
    const char *password = pw->has && *pw->s ? pw->s : nullptr;
    ge_ds what = {0}, rel = {0};
    st_te *o = st_te_table();
    if (!o) OOM();
    if (!strcmp(kind, "ntrip_caster")) {
        /* Sur la page sans session, un identifiant masqué reste inchangé si le champ est vide. */
        const st_pipeline *ancien = idx->has ? cfg_pipeline(cur, pipeline) : nullptr;
        if (!F("user")->has && !st_mode_herite() && ancien && idx->u < ancien->n_outputs &&
            ancien->outputs[idx->u].kind == ST_OUT_NTRIP_CASTER && ancien->outputs[idx->u].user) {
            user = st_strdup(ancien->outputs[idx->u].user);
            if (!user) OOM();
        }
        if (!listen) {
            ge_ds_cat(err, "adresse d'écoute requise (0.0.0.0:2101)");
            FAIL();
        }
        if (!mp) {
            ge_ds_cat(err, "point de montage requis");
            FAIL();
        }
        if (!st_mode_herite() && !montage_ok(mp)) {
            ge_ds_cat(err, "point de montage invalide");
            FAIL();
        }
        if (!une_ligne(F("user")->has ? user : nullptr)) {
            ge_ds_cat(err, USER_ERR);
            FAIL();
        }
        if (!ins_str(o, "kind", "ntrip_caster") || !ins_str(o, "listen", listen) || !ins_str(o, "mountpoint", mp))
            OOM();
        if (user) {
            if (!ins_str(o, "user", user)) OOM();
            ge_ds_cat(&rel, "secrets/local-");
            st_settings_slug(&rel, pipeline);
            ge_ds_ch(&rel, '-');
            st_settings_slug(&rel, mp);
            if (rel.oom || !ins_str(o, "password_file", rel.s)) OOM();
            if (password) {
                if (!add_secret(a, rel.s, password)) OOM();
            } else {
                const char *had = nullptr;
                const st_pipeline *p = idx->has ? cfg_pipeline(cur, pipeline) : nullptr;
                if (p && idx->u < p->n_outputs && p->outputs[idx->u].kind == ST_OUT_NTRIP_CASTER)
                    had = p->outputs[idx->u].secret.password_file;
                if (!had) {
                    ge_ds_cat(err, "mot de passe requis avec un utilisateur");
                    FAIL();
                }
                if (!ins_str(o, "password_file", had)) OOM();
            }
        }
        if (mc->has && !ins_int(o, "max_clients", (int64_t)mc->u)) OOM();
        st_ds_printf(&what, "caster local %s/%s", listen, mp);
    } else if (!strcmp(kind, "tcp_server")) {
        if (!listen) {
            ge_ds_cat(err, "adresse d'écoute requise (0.0.0.0:5016)");
            FAIL();
        }
        if (!ins_str(o, "kind", "tcp_server") || !ins_str(o, "listen", listen)) OOM();
        if (mc->has && !ins_int(o, "max_clients", (int64_t)mc->u)) OOM();
        st_ds_printf(&what, "serveur tcp %s", listen);
    } else if (!strcmp(kind, "serial")) {
        dev = oclean(F("device"));
        if (!dev) {
            ge_ds_cat(err, "port série requis");
            FAIL();
        }
        uint32_t b = F("baud")->has ? (uint32_t)F("baud")->u : 38400;
        if (!ins_str(o, "kind", "serial") || !ins_str(o, "device", dev) || !ins_int(o, "baud", b)) OOM();
        st_ds_printf(&what, "série %s à %u bauds", dev, (unsigned)b);
    } else {
        ret = ferr(err, "sortie locale inconnue : %s", kind);
        goto out;
    }
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) FAIL();
    bool oom = false;
    st_te *outs = outputs_create(t, pipeline, err, &oom);
    if (oom) OOM();
    if (!outs) FAIL();
    if (idx->has) {
        if (idx->u >= outs->n) {
            ret = ferr(err, "chaîne %s : sortie %llu introuvable", pipeline, (unsigned long long)idx->u);
            goto out;
        }
        st_te *old = outs->el[idx->u];
        size_t n;
        static const char *const KK[] = {"kind", nullptr};
        const char *k = first_str(old, KK, "", &n);
        bool local = (n == 12 && !memcmp(k, "ntrip_caster", 12)) || (n == 10 && !memcmp(k, "tcp_server", 10)) ||
                     (n == 6 && !memcmp(k, "serial", 6));
        if (!local) {
            ret = ferr(err, "chaîne %s : la sortie %llu n'est pas une sortie locale", pipeline,
                       (unsigned long long)idx->u);
            goto out;
        }
        st_te *en = st_te_get(old, "enabled");
        if (en && en->kind == ST_TE_BOOL && !en->b && !st_te_insert(o, "enabled", st_te_bool(false))) OOM();
        st_te_free(outs->el[idx->u]);
        outs->el[idx->u] = o;
        o = nullptr;
        st_ds_printf(&a->what, "%s modifié dans la chaîne %s", what.s, pipeline);
    } else {
        if (!st_te_push(outs, o)) {
            o = nullptr;
            OOM();
        }
        o = nullptr;
        st_ds_printf(&a->what, "%s ajouté à la chaîne %s", what.s, pipeline);
    }
    ret = a->what.oom || what.oom ? -2 : 0;
out:
    st_te_free(o);
    free(listen);
    free(mp);
    free(user);
    free(dev);
    ge_ds_free(&what);
    ge_ds_free(&rel);
    return ret;
}

static int output_enable(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    uint64_t index = F("index")->u;
    bool en = F("enabled")->b;
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    st_te *outs = aot_of(t, "output");
    if (!outs) return ferr(err, "chaîne %s : aucune sortie", pipeline);
    if (index >= outs->n) return ferr(err, "chaîne %s : sortie %llu introuvable", pipeline, (unsigned long long)index);
    st_te *o = outs->el[index];
    ge_ds label = {0};
    static const char *const K1[] = {"kind", nullptr}, *const K2[] = {"host", "listen", "dir", nullptr};
    put_first(&label, o, K1, "?");
    ge_ds_ch(&label, ' ');
    put_first(&label, o, K2, "?");
    const char *m;
    size_t mn;
    if (st_te_as_str(st_te_get(o, "mountpoint"), &m, &mn)) {
        ge_ds_ch(&label, '/');
        ge_ds_catn(&label, m, mn);
    }
    if (en)
        st_te_remove(o, "enabled");
    else if (!st_te_insert(o, "enabled", st_te_bool(false))) {
        ge_ds_free(&label);
        return -2;
    }
    st_ds_printf(&a->what, "sortie %s de la chaîne %s %s", label.s ? label.s : "", pipeline,
                 en ? "reprise" : "suspendue");
    bool oom = label.oom;
    ge_ds_free(&label);
    return oom || a->what.oom ? -2 : 0;
}

static int pipeline_enable(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    const char *id = S("id");
    bool en = F("enabled")->b;
    if (!en) {
        size_t others = 0;
        for (size_t i = 0; i < cur->n_pipelines; i++)
            if (cur->pipelines[i].enabled && strcmp(cur->pipelines[i].id, id)) others++;
        if (!others) {
            ge_ds_cat(err, "la dernière chaîne en service ne se suspend pas : la station n'aurait plus rien à faire");
            return ret_err(err);
        }
    }
    st_te *t = pipeline_mut(doc, id, err);
    if (!t) return ret_err(err);
    if (en)
        st_te_remove(t, "enabled");
    else if (!st_te_insert(t, "enabled", st_te_bool(false)))
        return -2;
    st_ds_printf(&a->what, "chaîne %s %s", id, en ? "reprise" : "suspendue");
    return a->what.oom ? -2 : 0;
}

static int input_baud(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    const char *pipeline = S("pipeline");
    uint64_t index = F("index")->u, baud = F("baud")->u;
    static const uint64_t OK[] = {9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600};
    bool known = false;
    for (size_t i = 0; i < sizeof OK / sizeof *OK; i++) known |= OK[i] == baud;
    if (!known) return ferr(err, "vitesse %llu inconnue", (unsigned long long)baud);
    st_te *t = pipeline_mut(doc, pipeline, err);
    if (!t) return ret_err(err);
    st_te *ins = aot_of(t, "input");
    if (!ins) return ferr(err, "chaîne %s : aucune entrée", pipeline);
    if (index >= ins->n) return ferr(err, "chaîne %s : entrée %llu introuvable", pipeline, (unsigned long long)index);
    st_te *i = ins->el[index];
    if (!st_te_str_eq(st_te_get(i, "kind"), "serial"))
        return ferr(err, "chaîne %s : l'entrée %llu n'est pas un port série", pipeline, (unsigned long long)index);
    if (!ins_int(i, "baud", (int64_t)baud)) return -2;
    st_ds_printf(&a->what, "chaîne %s : port du récepteur à %llu bauds", pipeline, (unsigned long long)baud);
    return a->what.oom ? -2 : 0;
}

static int ui_read_protect(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    bool en = F("enabled")->b;
    if (!st_te_get(doc->root, "api") && !st_te_insert(doc->root, "api", st_te_table())) return -2;
    st_te *api = st_te_get(doc->root, "api");
    if (!st_te_is_table_like(api)) {
        ge_ds_cat(err, "[api] illisible");
        return ret_err(err);
    }
    st_te_remove(api, "admin_without_code");
    st_te_remove(api, "local_without_code");
    if (en) {
        if (!st_te_get(api, "user") && !ins_str(api, "user", "admin")) return -2;
    } else {
        st_te *u = st_te_take(api, "user");
        if (!u) {
            ge_ds_cat(err, "la lecture est déjà libre");
            return ret_err(err);
        }
        st_te_free(u);
    }
    ge_ds_cat(&a->what, en ? "lecture des pages réservée aux utilisateurs connectés"
                           : "lecture des pages libre");
    return a->what.oom ? -2 : 0;
}

/* `clean(s).chars().take(n)`. */
static char *clean_take(const char *s, size_t n)
{
    char *c = clean(s);
    if (!c) return nullptr;
    size_t k = 0, i = 0;
    for (; c[i]; i++)
        if (((unsigned char)c[i] & 0xc0) != 0x80) {
            if (k == n) break;
            k++;
        }
    c[i] = 0;
    return c;
}

/* Ancien interrupteur « mode » (auto / simple / pro). Depuis le 16/12/2026 il n'y a plus de mode :
 * le réglage est refusé, sauf pour les essais de parité (mode hérité). Quand il est accepté, la
 * configuration obtenue est contrôlée ensuite comme tout réglage. */
static int mode_set(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    if (!st_mode_herite()) {
        ge_ds_cat(err, "il n'y a plus de mode simple ou pro : toutes les fonctions sont disponibles");
        return ret_err(err);
    }
    const char *m = S("mode");
    if (!m || (strcmp(m, "auto") && strcmp(m, "simple") && strcmp(m, "pro"))) {
        ge_ds_cat(err, "mode : auto, simple ou pro");
        return ret_err(err);
    }
    if (!strcmp(m, "auto"))
        st_te_remove(doc->root, "mode");
    else if (!ins_str(doc->root, "mode", m))
        return -2;
    st_ds_printf(&a->what, "mode de la station : %s",
                 !strcmp(m, "auto") ? "automatique (pro dès le deuxième récepteur)" : m);
    return a->what.oom ? -2 : 0;
}

/* Clé publique des mises à jour manuelles de la Station. Les clés des hubs
 * sont gérées séparément et restent intactes. */
static int update_signing_key(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    char *key = clean(S("key"));
    if (!key) return -2;
    if (!st_public_key_valid(key)) {
        free(key);
        return ferr(err, "station.update_signing_key : clé Ed25519 invalide");
    }
    st_te *st = st_te_get(doc->root, "station");
    if (!st) {
        if (!st_te_insert(doc->root, "station", st_te_table())) {
            free(key);
            return -2;
        }
        st = st_te_get(doc->root, "station");
    }
    if (!st_te_is_table_like(st)) {
        free(key);
        return ferr(err, "[station] illisible");
    }
    bool ok = ins_str(st, "update_signing_key", key);
    free(key);
    if (!ok) return -2;
    ge_ds_cat(&a->what, "clé publique des mises à jour manuelles modifiée");
    return a->what.oom ? -2 : 0;
}

static int station_name(st_te_doc *doc, const st_change *c, st_applied *a, ge_ds *err)
{
    char *name = clean_take(S("name"), 64);
    if (!name) return -2;
    int ret = -2;
    if (!st_te_get(doc->root, "station") && !st_te_insert(doc->root, "station", st_te_table())) goto out;
    st_te *st = st_te_get(doc->root, "station");
    if (!st_te_is_table_like(st)) {
        ge_ds_cat(err, "[station] illisible");
        ret = ret_err(err);
        goto out;
    }
    if (!ins_str(st, "name", name)) goto out;
    const st_fval *tg = F("tagline");
    if (tg->has) {
        char *t = clean_take(tg->s, 80);
        if (!t) goto out;
        bool ok = true;
        if (!*t)
            st_te_remove(st, "tagline");
        else
            ok = ins_str(st, "tagline", t);
        free(t);
        if (!ok) goto out;
    }
    st_ds_printf(&a->what, "nom de la station : %s", name);
    ret = a->what.oom ? -2 : 0;
out:
    free(name);
    return ret;
}

/* ---- Modèles ------------------------------------------------------------------------------ */
static void set_str(st_fval *v, const char *s)
{
    free(v->s);
    v->has = true;
    v->s = st_strdup(s);
}

static void set_vs(st_fval *v, const char *const *s, size_t n)
{
    v->vs = calloc(n ? n : 1, sizeof *v->vs);
    if (!v->vs) return;
    for (size_t i = 0; i < n; i++) v->vs[i] = st_strdup(s[i]);
    v->n = n;
}

static bool change_ok(const st_change *c)
{
    const vdesc *d = &VARIANTS[c->op];
    for (int i = 0; i < d->n; i++) {
        const st_fval *v = &c->f[i];
        if ((d->f[i].t == FT_STR || (d->f[i].t == FT_OSTR && v->has)) && !v->s) return false;
        if (d->f[i].t == FT_VSTR) {
            if (!v->vs) return false;
            for (size_t k = 0; k < v->n; k++)
                if (!v->vs[k]) return false;
        }
    }
    return true;
}

static void mk_group_set(st_change *s, const char *a, const char *b, const char *g)
{
    *s = (st_change){.op = ST_CH_ANTENNA_GROUP_SET};
    const char *v[2] = {a, b};
    set_vs(&s->f[0], v, 2);
    set_str(&s->f[1], g);
}

static void mk_vs(st_change *s, st_change_op op, const char *p, const char *const *from, size_t n)
{
    *s = (st_change){.op = op};
    set_str(&s->f[0], p);
    set_vs(&s->f[1], from, n);
}

static void mk_recording_daily(st_change *s, const char *b)
{
    *s = (st_change){.op = ST_CH_RECORDING_SET};
    const vdesc *d = &VARIANTS[ST_CH_RECORDING_SET];
    for (int i = 0; i < d->n; i++) field_default(&d->f[i], &s->f[i]);
    set_str(&s->f[0], b);
    free(s->f[4].s);
    s->f[4].s = st_strdup("daily");
}

/* Réutiliser la construction des enregistrements (dont le dossier par
 * défaut) sur le même document. L'ajout et sa seule sortie sont publiés
 * en une seule écriture par rewrite_with. Aucune destination réseau. */
static int initial_recording(st_te_doc *doc, const char *id, ge_ds *err)
{
    st_change rec;
    mk_recording_daily(&rec, id);
    set_str(&rec.f[3], "3.04"); /* version */
    rec.f[5].f = 30.0;          /* interval_s */
    st_applied tmp = {0};
    int ret = change_ok(&rec) ? recording_set(doc, &rec, &tmp, err) : -2;
    st_applied_free(&tmp);
    st_change_free(&rec);
    return ret;
}

/* Groupe : `group` non blanc (tel quel), sinon celui de a, sinon « antenne-<a> ». */
static char *model_group(const st_fval *group, const st_config *cur, const char *a)
{
    if (group->has) {
        ge_sv t = ge_sv_trim((ge_sv){group->s, strlen(group->s)});
        if (t.n) return st_strdup(group->s);
    }
    const st_pipeline *p = cfg_pipeline(cur, a);
    if (p && p->has_station && p->station.antenna_group) return st_strdup(p->station.antenna_group);
    ge_ds d = {0};
    st_ds_printf(&d, "antenne-%s", a);
    return st_ds_take(&d);
}

static int model(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    const char *m = S("model"), *pa = S("a"), *pb = S("b");
    if (!strcmp(pa, pb)) {
        ge_ds_cat(err, "choisissez deux récepteurs différents");
        return ret_err(err);
    }
    const char *ab[2] = {pa, pb};
    for (int k = 0; k < 2; k++)
        if (!cfg_pipeline(cur, ab[k])) return ferr(err, "chaîne %s introuvable", ab[k]);
    st_change steps[64];
    size_t ns = 0;
    int ret = -1;
    char *g = nullptr, *exp = nullptr;
    bool is_ssr = false;
    if (!strcmp(m, "secours")) {
        mk_vs(&steps[ns++], ST_CH_SECOURS_SET, pa, &pb, 1);
    } else if (!strcmp(m, "complement") || !strcmp(m, "temps_reel")) {
        g = model_group(F("group"), cur, pa);
        if (!g) return -2;
        mk_group_set(&steps[ns++], pa, pb, g);
        if (!strcmp(m, "complement")) {
            const st_fval *id = F("id");
            if (id->has && ge_sv_trim((ge_sv){id->s, strlen(id->s)}).n) {
                exp = st_strdup(id->s);
            } else {
                ge_ds d = {0};
                st_ds_printf(&d, "%s-exp", pa);
                exp = st_ds_take(&d);
            }
            if (!exp) {
                ret = -2;
                goto out;
            }
            steps[ns] = (st_change){.op = ST_CH_EXPERIMENTAL_ADD};
            set_str(&steps[ns].f[0], exp);
            set_str(&steps[ns].f[1], pa);
            ns++;
            mk_vs(&steps[ns++], ST_CH_COMPLETE_SET, exp, &pb, 1);
        } else {
            mk_vs(&steps[ns++], ST_CH_SECOURS_SET, pa, &pb, 1);
            mk_vs(&steps[ns++], ST_CH_COMPLETE_SET, pa, &pb, 1);
        }
    } else if (!strcmp(m, "ssr")) {
        is_ssr = true;
        const st_fval *pr = F("priority");
        const char *to = pa, *from = pb;
        if (pr->has) {
            char *p = clean(pr->s);
            if (!p) return -2;
            if (!strcmp(p, "ssr")) {
                to = pb;
                from = pa;
            } else if (*p && strcmp(p, "centipede")) {
                ret = ferr(err, "priorité « %s » inconnue (centipede ou ssr)", p);
                free(p);
                return ret;
            }
            free(p);
        }
        g = model_group(F("group"), cur, pa);
        if (!g) return -2;
        const char *first = cur->n_pipelines ? cur->pipelines[0].id : "";
        /* Hôtes des liaisons hub de b (`Url::parse(..).host_str()`). */
        char *hosts[16];
        size_t nh = 0;
        for (size_t i = 0; i < cur->n_hub && nh < 16; i++) {
            const char *hp = cur->hub[i].pipeline ? cur->hub[i].pipeline : first;
            if (strcmp(hp, pb) || !cur->hub[i].url) continue;
            st_url u;
            st_url_err ue = st_url_parse(cur->hub[i].url, strlen(cur->hub[i].url), &u);
            if (ue == ST_URL_OOM) {
                ret = -2;
                goto out;
            }
            if (ue) continue;
            ge_sv h;
            if (st_url_host_str(&u, &h)) hosts[nh++] = st_strndup(h.p, h.n);
            st_url_free(&u);
        }
        const st_pipeline *p = cfg_pipeline(cur, pb);
        for (size_t i = p->n_outputs; i-- > 0 && ns < 60;) {
            const st_output *o = &p->outputs[i];
            if (o->kind != ST_OUT_NTRIP) continue;
            bool to_hub = false;
            if (o->name)
                /* nom écrit par l'appairage : « RTKC Hub » dans le programme unique, « Hub de RTK Community »
                 * avant lui (une Station existante le garde : les deux sont relus). */
                to_hub = !strcmp(o->name, "Hub de RTK Community") || (st_prov_unique() && !strcmp(o->name, "RTKC Hub"));
            else
                for (size_t q = 0; q < nh; q++) to_hub |= hosts[q] && !strcmp(hosts[q], o->host);
            if (to_hub) continue;
            steps[ns] = (st_change){.op = ST_CH_OUTPUT_MOVE};
            set_str(&steps[ns].f[0], pb);
            steps[ns].f[1].u = i;
            set_str(&steps[ns].f[2], pa);
            ns++;
        }
        for (size_t q = 0; q < nh; q++) free(hosts[q]);
        mk_group_set(&steps[ns++], pa, pb, g);
        mk_vs(&steps[ns++], ST_CH_SECOURS_SET, from, nullptr, 0);
        mk_vs(&steps[ns++], ST_CH_SECOURS_SET, to, &from, 1);
        mk_recording_daily(&steps[ns++], pb);
    } else if (!strcmp(m, "rinex")) {
        mk_recording_daily(&steps[ns++], pb);
    } else {
        return ferr(err, "modèle « %s » inconnu (ssr, temps_reel, secours, complement, rinex)", m);
    }
    for (size_t i = 0; i < ns; i++)
        if (!change_ok(&steps[i])) {
            ret = -2;
            goto out;
        }
    st_ds_printf(&a->what, "modèle %s : ", m);
    for (size_t i = 0; i < ns; i++) {
        ge_ds t = {0};
        if (!st_te_display(doc, &t)) {
            ge_ds_free(&t);
            ret = -2;
            goto out;
        }
        st_config cc;
        bool ok = st_config_parse(t.s, t.len, &cc);
        ge_ds_free(&t);
        if (!ok) {
            ge_ds_cat(err, "configuration intermédiaire illisible");
            ret = ret_err(err);
            goto out;
        }
        st_applied r = {0};
        int x = apply_change(doc, &steps[i], &cc, &r, err);
        st_config_free(&cc);
        if (x) {
            st_applied_free(&r);
            ret = x;
            goto out;
        }
        if (i) ge_ds_cat(&a->what, " ; ");
        ge_ds_catn(&a->what, r.what.s ? r.what.s : "", r.what.len);
        for (size_t k = 0; k < r.n; k++)
            if (!add_secret(a, r.rel[k], r.val[k])) {
                st_applied_free(&r);
                ret = -2;
                goto out;
            }
        st_applied_free(&r);
    }
    if (is_ssr) {
        ge_ds t = {0};
        if (!st_te_display(doc, &t)) {
            ge_ds_free(&t);
            ret = -2;
            goto out;
        }
        st_config done;
        bool ok = st_config_parse(t.s, t.len, &done);
        ge_ds_free(&t);
        if (!ok) {
            ge_ds_cat(err, "configuration finale illisible");
            ret = ret_err(err);
            goto out;
        }
        sj *w = st_settings_ssr_hub_checks(&done, pb);
        st_config_free(&done);
        if (!w) {
            ret = -2;
            goto out;
        }
        ge_ds_cat(&a->what, " ; ");
        if (!w->a.n) {
            st_ds_printf(&a->what, "sortie hub de %s vérifiée : flux complet, antenne réelle en 1033", pb);
        } else {
            ge_ds_cat(&a->what, "pour Ginan, reste à faire : ");
            for (size_t k = 0; k < w->a.n; k++) {
                if (k) ge_ds_cat(&a->what, " ; ");
                ge_ds_catn(&a->what, w->a.v[k]->s.p, w->a.v[k]->s.n);
            }
            ge_ds_cat(&a->what, " (bouton « Vérifier pour Ginan » ensuite)");
        }
        sj_free(w);
    }
    ret = a->what.oom ? -2 : 0;
out:
    for (size_t i = 0; i < ns; i++) st_change_free(&steps[i]);
    free(g);
    free(exp);
    return ret;
}


/* ---- notify_set, hub_set ------------------------------------------------------------------ */
static bool set_or_remove_c(st_te *t, const char *k, const char *v) { return set_or_remove(t, k, v); }

/* Jeton : nouveau (écrit), sinon celui en place pour le même canal, sinon aucun. */
static char *keep_tok(st_applied *a, char *given, const char *file, const char *old, bool on, bool *oom)
{
    if (!on) {
        free(given);
        return nullptr;
    }
    if (given) {
        if (!add_secret(a, file, given)) *oom = true;
        free(given);
        return st_strdup(file);
    }
    return old ? st_strdup(old) : nullptr;
}

static bool garder(char **v, const st_fval *demande, const char *ancien)
{
    if (*v || !demande->b || !ancien) return true;
    *v = st_strdup(ancien);
    return *v != nullptr;
}

/* Même règle qu'oclean : un champ vide n'est pas une saisie. */
static bool saisi(const st_fval *v) { return v->has && v->s && ge_sv_trim(ge_sv_cstr(v->s)).n; }
static bool autre_adresse(const char *v, const char *avant) { return v && (!avant || strcmp(v, avant) != 0); }

static int notify_set(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    int ret = -1;
    st_notify_config n = {0};
    static const st_notify_config NONE = {0};
    const st_notify_config *had = cur->has_notify ? &cur->notify : &NONE;
    bool oom = false;
    n.ntfy = oclean(F("ntfy"));
    n.webhook = oclean(F("webhook"));
    n.telegram_chat_id = oclean(F("telegram_chat_id"));
    n.email_to = oclean(F("email_to"));
    /* Les adresses et identifiants masqués ne sont pas renvoyés au navigateur. Les reprendre du fichier
     * actuel si le formulaire les a laissés en place. */
    if (!garder(&n.ntfy, F("keep_ntfy"), had->ntfy) || !garder(&n.webhook, F("keep_webhook"), had->webhook) ||
        !garder(&n.telegram_chat_id, F("keep_telegram_chat_id"), had->telegram_chat_id) ||
        !garder(&n.email_to, F("keep_email_to"), had->email_to)) OOM();
    char *smtp = oclean(F("email_smtp")), *user = oclean(F("email_user")), *from = oclean(F("email_from"));
    if (n.email_to) {
        n.email_smtp = smtp;
        n.email_user = user;
        n.email_from = from;
        smtp = user = from = nullptr;
    }
    free(smtp);
    free(user);
    free(from);
    if (n.email_to && (!garder(&n.email_user, F("keep_email_user"), had->email_user) ||
                       !garder(&n.email_from, F("keep_email_from"), had->email_from))) OOM();
    if (c->sans_session &&
        (autre_adresse(n.email_to, had->email_to) || autre_adresse(n.email_smtp, had->email_smtp) ||
         (had->ntfy_token_file && !saisi(F("ntfy_token")) && autre_adresse(n.ntfy, had->ntfy)) ||
         (had->webhook_token_file && !saisi(F("webhook_token")) && autre_adresse(n.webhook, had->webhook)))) {
        ge_ds_cat(err, "l'adresse des alertes change : entrez le mot de passe de la station");
        ret = ST_SETTINGS_SESSION;
        goto out;
    }
    n.min_level = clean(S("min_level"));
    n.quiet_s = F("quiet_s")->u;
    n.resolved = F("resolved")->b;
    if (!n.min_level) OOM();
    n.ntfy_token_file = keep_tok(a, oclean(F("ntfy_token")), "secrets/notify-ntfy", had->ntfy_token_file, n.ntfy, &oom);
    n.webhook_token_file =
        keep_tok(a, oclean(F("webhook_token")), "secrets/notify-webhook", had->webhook_token_file, n.webhook, &oom);
    n.telegram_token_file = keep_tok(a, oclean(F("telegram_token")), "secrets/notify-telegram",
                                     had->telegram_token_file, n.telegram_chat_id, &oom);
    n.email_password_file = keep_tok(a, oclean(F("email_password")), "secrets/notify-smtp", had->email_password_file,
                                     n.email_user, &oom);
    if (oom) OOM();
    if (!st_notify_validate(&n, err)) FAIL();
    st_te *t = st_te_table();
    if (!t) OOM();
    bool ok = set_or_remove_c(t, "ntfy", n.ntfy) && set_or_remove_c(t, "ntfy_token_file", n.ntfy_token_file) &&
              set_or_remove_c(t, "webhook", n.webhook) &&
              set_or_remove_c(t, "webhook_token_file", n.webhook_token_file) &&
              set_or_remove_c(t, "telegram_chat_id", n.telegram_chat_id) &&
              set_or_remove_c(t, "telegram_token_file", n.telegram_token_file) &&
              set_or_remove_c(t, "email_to", n.email_to) && set_or_remove_c(t, "email_smtp", n.email_smtp) &&
              set_or_remove_c(t, "email_user", n.email_user) &&
              set_or_remove_c(t, "email_password_file", n.email_password_file) &&
              set_or_remove_c(t, "email_from", n.email_from) && ins_str(t, "min_level", n.min_level) &&
              ins_int(t, "quiet_s", (int64_t)n.quiet_s) && (n.resolved || st_te_insert(t, "resolved", st_te_bool(false)));
    if (!ok) {
        st_te_free(t);
        OOM();
    }
    if (!st_te_insert(doc->root, "notify", t)) OOM();
    ge_ds_cat(&a->what, "alertes envoyées : ");
    const char *names[4];
    size_t nn = 0;
    if (n.ntfy) names[nn++] = "ntfy";
    if (n.webhook) names[nn++] = "webhook";
    if (n.telegram_chat_id) names[nn++] = "Telegram";
    if (n.email_to) names[nn++] = "courriel";
    for (size_t i = 0; i < nn; i++) st_ds_printf(&a->what, "%s%s", i ? ", " : "", names[i]);
    st_ds_printf(&a->what, " (niveau %s et plus%s)", n.min_level, a->n ? ", jeton changé" : "");
    ret = a->what.oom ? -2 : 0;
out:
    free(n.ntfy);
    free(n.webhook);
    free(n.telegram_chat_id);
    free(n.email_to);
    free(n.email_smtp);
    free(n.email_user);
    free(n.email_from);
    free(n.min_level);
    free(n.ntfy_token_file);
    free(n.webhook_token_file);
    free(n.telegram_token_file);
    free(n.email_password_file);
    return ret;
}

static bool has_uni_ws(const char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n;) {
        uint32_t c;
        size_t l;
        if (!ge_sv_first_char((ge_sv){s + i, n - i}, &c, &l)) return false;
        if ((c >= 9 && c <= 13) || c == ' ' || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
            c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000)
            return true;
        i += l;
    }
    return false;
}

/* Suffixe de renouvellement : « - » et un UUID v4 en 32 chiffres hexadécimaux. */
static void uuid_simple(char out[34])
{
    uint8_t b[16];
    if (RAND_bytes(b, sizeof b) != 1)
        for (size_t i = 0; i < sizeof b; i++) b[i] = (uint8_t)(rand() & 0xFF);
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);
    out[0] = '-';
    for (int i = 0; i < 16; i++) snprintf(out + 1 + 2 * i, 3, "%02x", b[i]);
}

static int hub_set(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    int ret = -1;
    const char *pipeline = S("pipeline");
    char *url = clean(S("url")), *token = oclean(F("token")), *ca = oclean(F("ca_pem"));
    ge_ds norm = {0}, rel = {0};
    st_te *links = nullptr;
    if (!url) OOM();
    size_t un = strlen(url);
    while (un && url[un - 1] == '/') url[--un] = 0;
    bool tls;
    if (st_hub_check_url(url, un, &tls, &norm, err)) FAIL();
    if (!cfg_pipeline(cur, pipeline)) {
        ret = ferr(err, "chaîne %s introuvable", pipeline);
        goto out;
    }
    const char *first = cur->n_pipelines ? cur->pipelines[0].id : "";
    if (token && (strncmp(token, "st1.", 4) || strlen(token) > 4096 || has_uni_ws(token))) {
        ge_ds_cat(err, "jeton de station invalide (« st1.… », donné par l'opérateur du hub)");
        FAIL();
    }
    if (ca && (!strstr(ca, "-----BEGIN CERTIFICATE-----") || strlen(ca) > 65536)) {
        ge_ds_cat(err, "AC du hub : certificat PEM attendu (-----BEGIN CERTIFICATE-----)");
        FAIL();
    }
    links = st_te_aot();
    if (!links) OOM();
    st_te *old = st_te_take(doc->root, "hub");
    if (old && old->kind == ST_TE_AOT) {
        for (size_t i = 0; i < old->n; i++) {
            if (!st_te_push(links, old->el[i])) {
                old->el[i] = nullptr;
                for (size_t k = i + 1; k < old->n; k++) st_te_free(old->el[k]);
                old->n = 0;
                st_te_free(old);
                OOM();
            }
            old->el[i] = nullptr;
        }
        old->n = 0;
        st_te_free(old);
    } else if (old && old->kind == ST_TE_TAB) {
        if (!st_te_push(links, old)) OOM();
    } else {
        st_te_free(old);
    }
    for (size_t i = 0; i < links->n; i++)
        if (!st_te_get(links->el[i], "pipeline") && !ins_str(links->el[i], "pipeline", first)) OOM();
    size_t k = SIZE_MAX;
    for (size_t i = 0; i < links->n && k == SIZE_MAX; i++)
        if (st_te_str_eq(st_te_get(links->el[i], "pipeline"), pipeline)) k = i;
    char suffix[34];
    uuid_simple(suffix);
    if (k == SIZE_MAX) {
        if (!st_te_push(links, st_te_table())) OOM();
        k = links->n - 1;
    }
    st_te *link = links->el[k];
    if (!ins_str(link, "url", url) || !ins_str(link, "pipeline", pipeline)) OOM();
    ge_ds_cat(&rel, "secrets/hub-");
    st_settings_slug(&rel, pipeline);
    ge_ds_cat(&rel, suffix);
    if (rel.oom) OOM();
    if (token) {
        if (!ins_str(link, "token_file", rel.s) || !add_secret(a, rel.s, token)) OOM();
    } else if (!st_te_get(link, "token_file")) {
        ge_ds_cat(err, "jeton de station requis pour une nouvelle liaison");
        FAIL();
    }
    if (ca) {
        ge_ds r2 = {0};
        ge_ds_cat(&r2, "secrets/hub-ca-");
        st_settings_slug(&r2, pipeline);
        ge_ds_cat(&r2, suffix);
        ge_ds_cat(&r2, ".pem");
        bool ok = !r2.oom && ins_str(link, "ca_file", r2.s) && add_secret(a, r2.s, ca);
        ge_ds_free(&r2);
        if (!ok) OOM();
    }
    if (F("telemetry")->b) {
        if (!st_te_insert(link, "telemetry", st_te_bool(true))) OOM();
    } else {
        st_te_remove(link, "telemetry");
    }
    if (F("receiver_updates")->b) {
        if (!st_te_insert(link, "receiver_updates", st_te_bool(true))) OOM();
    } else {
        st_te_remove(link, "receiver_updates");
    }
    /* Les nouvelles tables de liaison n'ont pas de position : elles suivent le document. */
    if (!st_te_insert(doc->root, "hub", links)) {
        links = nullptr;
        OOM();
    }
    links = nullptr;
    st_ds_printf(&a->what, "liaison hub de la chaîne %s : %s%s", pipeline, url, token ? " (jeton changé)" : "");
    ret = a->what.oom ? -2 : 0;
out:
    st_te_free(links);
    free(url);
    if (token) OPENSSL_cleanse(token, strlen(token));
    free(token);
    free(ca);
    ge_ds_free(&norm);
    ge_ds_free(&rel);
    return ret;
}

static int apply_change(st_te_doc *doc, const st_change *c, const st_config *cur, st_applied *a, ge_ds *err)
{
    switch (c->op) {
    case ST_CH_CASTER_SET: return caster_set(false, doc, c, cur, a, err);
    case ST_CH_CASTER_REMOVE: return caster_remove(doc, c, a, err);
    case ST_CH_RECEIVER_ADD: return receiver_add(doc, c, cur, a, err);
    case ST_CH_RECEIVER_REMOVE: return receiver_remove(doc, c, a, err);
    case ST_CH_ANTENNA_SET: return antenna_set(doc, c, a, err);
    case ST_CH_OUTPUT_MOVE: return output_move(doc, c, a, err);
    case ST_CH_SECOURS_SET: return secours_set(doc, c, a, err);
    case ST_CH_COMPLETE_SET: return complete_set(doc, c, a, err);
    case ST_CH_EXPERIMENTAL_ADD: return experimental_add(doc, c, cur, a, err);
    case ST_CH_MONITOR_SET: return monitor_set(doc, c, a, err);
    case ST_CH_NEIGHBOR_ADD: return neighbor_add(doc, c, cur, a, err);
    case ST_CH_ANTENNA_GROUP_SET: return antenna_group_set(doc, c, a, err);
    case ST_CH_MODEL: return model(doc, c, cur, a, err);
    case ST_CH_HUB_REMOVE: return hub_remove(doc, c, cur, a, err);
    case ST_CH_HUB_STATION_UPDATES: return hub_station_updates(doc, c, a, err);
    case ST_CH_RECORDING_SET: return recording_set(doc, c, a, err);
    case ST_CH_POSITION_SET: return position_set(doc, c, a, err);
    case ST_CH_LOCAL_SET: return local_set(doc, c, cur, a, err);
    case ST_CH_OUTPUT_ENABLE: return output_enable(doc, c, a, err);
    case ST_CH_PIPELINE_ENABLE: return pipeline_enable(doc, c, cur, a, err);
    case ST_CH_INPUT_BAUD: return input_baud(doc, c, a, err);
    case ST_CH_NOTIFY_REMOVE: {
        st_te *n = st_te_take(doc->root, "notify");
        if (!n) {
            ge_ds_cat(err, "aucune alerte envoyée n'est réglée");
            return ret_err(err);
        }
        st_te_free(n);
        ge_ds_cat(&a->what, "alertes envoyées retirées");
        return a->what.oom ? -2 : 0;
    }
    case ST_CH_UI_PASSWORD_SET:
        ge_ds_cat(err, "le mot de passe se change par l'API de connexion, pas dans station.toml");
        return ret_err(err);
    case ST_CH_UI_READ_PROTECT: return ui_read_protect(doc, c, a, err);
    case ST_CH_CONFIG_RESTORE:
        ge_ds_cat(err, "retour à une copie : par rewrite");
        return ret_err(err);
    case ST_CH_STATION_NAME: return station_name(doc, c, a, err);
    case ST_CH_UPDATE_SIGNING_KEY: return update_signing_key(doc, c, a, err);
    case ST_CH_MODE_SET: return mode_set(doc, c, a, err);
    case ST_CH_NOTIFY_SET: return notify_set(doc, c, cur, a, err);
    case ST_CH_HUB_SET: return hub_set(doc, c, cur, a, err);
    case ST_CH__N: return -3;
    }
    return -3;
}

int st_settings_apply(st_te_doc *doc, const st_change *c, const st_config *current, st_applied *a, ge_ds *err)
{
    *a = (st_applied){0};
    return apply_change(doc, c, current, a, err);
}

/* ---- rewrite, journal --------------------------------------------------------------------- */
static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* Chemin sans « // » ni « /./ », sans « / » final, rendu absolu depuis `base`. */
static char *chemin_net(const char *base, const char *p)
{
    ge_ds d = {0}, r = {0};
    char cwd[PATH_MAX];
    if (*p != '/') {
        if (*base != '/') {
            if (!getcwd(cwd, sizeof cwd)) return nullptr;
            st_ds_printf(&d, "%s/", cwd);
        }
        st_ds_printf(&d, "%s/", base);
    }
    ge_ds_cat(&d, p);
    for (const char *s = d.oom ? nullptr : d.s; s && *s;) {
        size_t n = strcspn(s, "/");
        if (n && !(n == 1 && *s == '.')) {
            ge_ds_ch(&r, '/');
            ge_ds_catn(&r, s, n);
        }
        s += n + strspn(s + n, "/");
    }
    if (d.oom) r.oom = true;
    ge_ds_free(&d);
    return st_ds_take(&r);
}

/* Dossier où la Station range ses réglages, ses secrets, ses programmes et ses historiques : aucun enregistrement
 * n'y est fait, rangé par jour, compté ni effacé. */
static bool dossier_interne(const char *racine, const char *base, const char *dir)
{
    static const char *const D[] = {"secrets", "receiver", "bin", "historiques", "etat", "history"};
    char *r = chemin_net("/", racine), *p = chemin_net(base, dir);
    bool interne = !r || !p; /* mémoire : refusé */
    if (r && p) {
        size_t n = strlen(r);
        if (!strncmp(p, r, n) && (p[n] == '/' || !p[n])) {
            const char *q = p[n] ? p + n + 1 : "";
            size_t l = strcspn(q, "/");
            interne = !l || *q == '.';
            for (size_t i = 0; !interne && i < sizeof D / sizeof *D; i++) interne = strlen(D[i]) == l && !memcmp(q, D[i], l);
        }
    }
    free(r);
    free(p);
    return interne;
}

static bool dossier_connu(const st_config *cur, const char *dir)
{
    for (size_t i = 0; i < cur->n_pipelines; i++)
        for (size_t j = 0; j < cur->pipelines[i].n_outputs; j++) {
            const char *d = cur->pipelines[i].outputs[j].dir;
            if (d && !strcmp(d, dir)) return true;
        }
    return false;
}

/* Un dossier d'enregistrement nouveau désigne-t-il un dossier interne ? Ceux déjà en place restent. */
static bool enregistre_dedans(const char *path, const st_config *cur, const st_config *cfg)
{
    const char *fin = strrchr(path, '/'), *env = getenv("STATION_BASE_DIR");
    char *base = fin ? st_strndup(path, fin == path ? 1 : (size_t)(fin - path)) : st_strdup(".");
    char *net = base ? chemin_net(base, ".") : nullptr;
    bool dedans = false;
    for (size_t i = 0; i < cfg->n_pipelines; i++)
        for (size_t j = 0; !dedans && j < cfg->pipelines[i].n_outputs; j++) {
            const st_output *o = &cfg->pipelines[i].outputs[j];
            if ((o->kind != ST_OUT_FILE && o->kind != ST_OUT_RINEX) || !o->dir || dossier_connu(cur, o->dir)) continue;
            dedans = !net || dossier_interne(net, net, o->dir) || (env && *env == '/' && dossier_interne(env, net, o->dir));
        }
    free(net);
    free(base);
    return dedans;
}

/* Une sortie RINEX suspendue peut encore terminer les fichiers du jour.
 * Chaque enregistrement doit donc avoir son propre dossier, même à l'arrêt.
 * On compare le résultat du lot entier avant d'écrire le moindre fichier. */
typedef struct {
    char *chemin;
    struct stat st;
    size_t suffixe; /* partie à créer sous le premier parent existant */
    bool existe, active;
} dossier_rinex;

static size_t nombre_rinex(const st_config *cfg)
{
    size_t n = 0;
    for (size_t i = 0; i < cfg->n_pipelines; i++)
        for (size_t j = 0; j < cfg->pipelines[i].n_outputs; j++)
            if (cfg->pipelines[i].outputs[j].kind == ST_OUT_RINEX) n++;
    return n;
}

static bool collecter_rinex(const st_config *cfg, const char *base, dossier_rinex *liste)
{
    for (size_t i = 0; i < cfg->n_pipelines; i++)
        for (size_t j = 0; j < cfg->pipelines[i].n_outputs; j++) {
            const st_output *o = &cfg->pipelines[i].outputs[j];
            if (o->kind != ST_OUT_RINEX) continue;
            liste->chemin = chemin_net(base, o->dir);
            if (!liste->chemin) return false;
            liste->active = st_output_enabled(o);
            liste++;
        }
    return true;
}

static bool meme_rinex(const dossier_rinex *a, const dossier_rinex *b)
{
    return !strcmp(a->chemin, b->chemin) ||
           (a->existe && b->existe && a->st.st_dev == b->st.st_dev && a->st.st_ino == b->st.st_ino &&
            !strcmp(a->chemin + a->suffixe, b->chemin + b->suffixe));
}

struct st_preparation {
    /* Seuls les chemins et leurs identités sont accessibles au fil disque. */
    dossier_rinex *v;
    size_t n, anciens;
    st_snapshot s;
    st_applied ap;
    ge_ds nw;
};

void st_settings_annuler(st_preparation *p)
{
    if (!p) return;
    st_snapshot_close(&p->s);
    st_applied_free(&p->ap);
    ge_ds_free(&p->nw);
}

void st_preparation_free(st_preparation *p)
{
    if (!p) return;
    st_settings_annuler(p);
    for (size_t i = 0; i < p->n + p->anciens; i++) free(p->v[i].chemin);
    free(p->v);
    free(p);
}

/* Deux chemins encore absents peuvent désigner le même futur dossier si leurs
 * parents sont des alias. Comparer le premier ancêtre existant et le reste. */
static void identifier_rinex(dossier_rinex *v)
{
    char *chemin = v->chemin;
    size_t n = strlen(chemin);
    while (n > 1) {
        char fin = chemin[n];
        chemin[n] = '\0';
        v->existe = stat(chemin, &v->st) == 0;
        chemin[n] = fin;
        if (v->existe) {
            v->suffixe = n;
            return;
        }
        if (errno != ENOENT) return;
        while (n && chemin[--n] != '/') {}
    }
    v->existe = stat("/", &v->st) == 0;
    v->suffixe = 0;
}

void st_settings_examiner(st_preparation *p)
{
    for (size_t i = 0; i < p->n + p->anciens; i++) identifier_rinex(&p->v[i]);
}

static int doublon_rinex(const st_preparation *p, ge_ds *err)
{
    const dossier_rinex *v = p->v;
    const size_t n = p->n, anciens = p->anciens;
    for (size_t i = 1; i < n; i++) {
        size_t total = 1, actifs = v[i].active;
        for (size_t j = 0; j < i; j++)
            if (meme_rinex(&v[i], &v[j])) {
                total++;
                actifs += v[j].active;
            }
        if (total == 1) continue;
        /* Ne pas bloquer les autres réglages d'une ancienne installation.
         * Elle peut suspendre ou déplacer les sorties qui se chevauchent. */
        size_t deja = 0, en_service = 0;
        for (size_t j = n; j < n + anciens; j++)
            if (meme_rinex(&v[i], &v[j])) {
                deja++;
                en_service += v[j].active;
            }
        if (total > deja || actifs > en_service) {
            ge_ds_cat(err, "Ce dossier est déjà utilisé par un enregistrement RINEX. Choisissez un autre dossier.");
            return ret_err(err);
        }
    }
    return 0;
}

static int verifier_dossiers_rinex(const char *path, const st_config *avant, const st_config *apres, ge_ds *err,
                                   st_preparation **suite)
{
    size_t n = nombre_rinex(apres);
    if (n < 2) return 0;
    size_t anciens = nombre_rinex(avant);
    if (anciens > SIZE_MAX - n) return -2;
    st_preparation *p = calloc(1, sizeof *p);
    if (!p) return -2;
    p->s.lock = p->s.source = p->s.dir = -1;
    const char *fin = strrchr(path, '/');
    char *base = fin ? st_strndup(path, fin == path ? 1 : (size_t)(fin - path)) : st_strdup(".");
    p->v = calloc(n + anciens, sizeof *p->v);
    int rc = -2;
    if (!p->v || !base) goto out;
    p->n = n;
    p->anciens = anciens;
    if (!collecter_rinex(apres, base, p->v) || !collecter_rinex(avant, base, p->v + n)) goto out;
    /* Un changement sans nouveau chemin ni réactivation ne consulte jamais le disque. */
    bool nouveau = n != anciens;
    for (size_t i = 0; !nouveau && i < n; i++)
        nouveau = strcmp(p->v[i].chemin, p->v[n + i].chemin) || (p->v[i].active && !p->v[n + i].active);
    rc = 0;
    if (!nouveau) goto out;
    if (suite) {
        *suite = p;
        free(base);
        return ST_SETTINGS_DISQUE;
    }
    st_settings_examiner(p);
    rc = doublon_rinex(p, err);
out:
    st_preparation_free(p);
    free(base);
    return rc;
}

static int ecrire_reglage(st_snapshot *s, st_applied *ap, const ge_ds *nw, const char *path,
                           ge_ds *backup, ge_ds *what, ge_ds *err)
{
    int r;
    /* Secrets d'abord (0600 dans secrets/ en 0700), puis la configuration. */
    const char *slash = strrchr(path, '/');
    for (size_t i = 0; i < ap->n; i++) {
        ge_ds p = {0}, val = {0};
        if (slash) {
            ge_ds_catn(&p, path, (size_t)(slash - path) + 1);
        }
        ge_ds_cat(&p, ap->rel[i]);
        ge_ds_cat(&val, ap->val[i]);
        ge_ds_ch(&val, '\n');
        r = p.oom || val.oom ? -ENOMEM : st_cf_replace_secret(p.s, val.s, val.len);
        if (val.s) OPENSSL_cleanse(val.s, val.len);
        ge_ds_free(&val);
        ge_ds_free(&p);
        if (r) {
            st_snapshot_err(err, r);
            return ret_err(err);
        }
    }
    r = st_snapshot_commit(s, nw->s, nw->len, "reglage", backup);
    if (r) {
        st_snapshot_err(err, r);
        return ret_err(err);
    }
    ge_ds_catn(what, ap->what.s ? ap->what.s : "", ap->what.len);
    return what->oom ? -2 : 0;
}

int st_settings_terminer(st_preparation *p, const char *path, ge_ds *backup, ge_ds *what, ge_ds *err)
{
    int r = doublon_rinex(p, err);
    if (r) return r;
    return ecrire_reglage(&p->s, &p->ap, &p->nw, path, backup, what, err);
}

typedef int (*applier_fn)(st_te_doc *doc, const st_config *cur, st_applied *a, ge_ds *err, void *ctx);

static int many_apply(st_te_doc *doc, const st_config *cur, st_applied *a, ge_ds *err, void *ctx);
static bool many_adds_receiver(const void *ctx);
static bool many_sans_session(const void *ctx);

static int rewrite_with(const char *path, st_mode edition_mode, const st_change *c, applier_fn fn, void *ctx,
                        ge_ds *backup, ge_ds *what, ge_ds *err, st_preparation **suite)
{
    st_snapshot s;
    int r = st_snapshot_open(&s, path);
    if (r) {
        st_snapshot_err(err, r);
        return ret_err(err);
    }
    st_config cur, cfg;
    bool have_cur = false, have_cfg = false;
    st_te_doc doc = {0};
    st_applied ap = {0};
    ge_ds nw = {0}, ctext = {0};
    int ret;
    if (!st_config_parse(s.text.s ? s.text.s : "", s.text.len, &cur)) {
        ge_ds_cat(err, "station.toml invalide");
        ret = ret_err(err);
        goto out;
    }
    have_cur = true;
    r = st_te_parse(s.text.s ? s.text.s : "", s.text.len, &doc);
    if (r) {
        if (r < 0) {
            ret = -2;
            goto out;
        }
        st_ds_printf(err, "%s : TOML illisible", path);
        ret = ret_err(err);
        goto out;
    }
    if (c && c->op == ST_CH_CONFIG_RESTORE) {
        const char *name = st_change_field(c, "name")->s;
        if (!st_copy_name_ok(base_name(path), name)) {
            ge_ds_cat(err, "nom de copie invalide");
            ret = ret_err(err);
            goto out;
        }
        r = st_snapshot_read_copy(&s, name, &ctext);
        if (r) {
            st_ds_printf(err, "lecture de la copie %s", name);
            ret = ret_err(err);
            goto out;
        }
        st_te_doc_free(&doc);
        r = st_te_parse(ctext.s ? ctext.s : "", ctext.len, &doc);
        if (r) {
            if (r < 0) {
                ret = -2;
                goto out;
            }
            st_ds_printf(err, "copie %s : TOML illisible", name);
            ret = ret_err(err);
            goto out;
        }
        st_ds_printf(&ap.what, "configuration remise depuis la copie %s", name);
    } else {
        ret = fn ? fn(&doc, &cur, &ap, err, ctx) : st_settings_apply(&doc, c, &cur, &ap, err);
        if (ret) goto out;
    }
    if (!st_te_display(&doc, &nw)) {
        ret = -2;
        goto out;
    }
    if (!st_config_parse(nw.s, nw.len, &cfg)) {
        ge_ds_cat(err, "configuration modifiée illisible");
        ret = ret_err(err);
        goto out;
    }
    have_cfg = true;
    if (!st_mode_herite() && cur.n_pipelines && !cfg.n_pipelines) {
        ge_ds_cat(err, "Ce fichier ne contient aucun récepteur ; rien n'a été changé.");
        ret = ret_err(err);
        goto out;
    }
    if (!st_mode_herite() && ((c && c->op != ST_CH_CONFIG_RESTORE) || fn == many_apply) && enregistre_dedans(path, &cur, &cfg)) {
        ge_ds_cat(err, "ce dossier est réservé à la Station : choisissez-en un autre pour les enregistrements");
        ret = ret_err(err);
        goto out;
    }
    /* Station sans mot de passe mais avec des secrets : un visiteur sans session n'en ajoute, n'en remplace et
     * n'en déplace aucun. Le premier mot de passe demande d'en connaître un (st_preuve.h). */
    if (!st_mode_herite() && (c ? c->sans_session : fn == many_apply && many_sans_session(ctx)) &&
        (ap.n || !st_preuves_memes_acces(&cur, &cfg))) {
        const char *fin = strrchr(path, '/');
        char *base = fin ? st_strndup(path, fin == path ? 1 : (size_t)(fin - path)) : st_strdup(".");
        st_preuves deja = {0};
        if (base) st_preuves_lire(&deja, &cur, base);
        bool requis = !base || st_preuves_requises(&deja);
        st_preuves_free(&deja);
        free(base);
        if (requis) {
            ge_ds_cat(err, "cette Station a déjà des mots de passe enregistrés : choisissez ou entrez le mot de passe de "
                           "la station pour faire ce changement");
            ret = ST_SETTINGS_SESSION;
            goto out;
        }
    }
    /* Un lot peut contenir plusieurs ajouts validés sur le même état initial.
     * La limite ne s'applique ni à une copie restaurée ni aux autres opérations. */
    if (!st_mode_herite() && fn == many_apply && many_adds_receiver(ctx) && st_config_receivers(&cfg) > 4) {
        ge_ds_cat(err, "quatre récepteurs au plus");
        ret = ret_err(err);
        goto out;
    }
    /* Un lot peut retirer un récepteur et en réactiver un autre dans la même écriture. */
    bool before = false, after = false;
    for (size_t j = 0; j < cur.n_pipelines; j++) before |= cur.pipelines[j].enabled;
    for (size_t j = 0; j < cfg.n_pipelines; j++) after |= cfg.pipelines[j].enabled;
    if (before && !after && ((c && c->op == ST_CH_RECEIVER_REMOVE) || fn == many_apply)) {
        ge_ds_cat(err, "la dernière chaîne en service ne se retire pas et ne se suspend pas");
        ret = ret_err(err);
        goto out;
    }
    ge_ds ve = {0};
    st_valid v = st_config_validate(&cfg, edition_mode, &ve);
    if (v == ST_VALID_TRANCHE2) {
        ge_ds_free(&ve);
        ret = -3;
        goto out;
    }
    if (v != ST_VALID_OK) {
        ge_ds_cat(err, "configuration modifiée refusée");
        /* Interrupteur du mode (programme unique) : la raison, pour la page. */
        if (c && c->op == ST_CH_MODE_SET && ve.s) {
            ge_ds_cat(err, " : ");
            ge_ds_cat(err, ve.s);
        }
        ge_ds_free(&ve);
        ret = ret_err(err);
        goto out;
    }
    if (((c && c->op != ST_CH_CONFIG_RESTORE) || fn == many_apply) &&
        st_serial_conflict(&cur, &cfg, err)) {
        ret = ret_err(err);
        goto out;
    }
    ret = verifier_dossiers_rinex(path, &cur, &cfg, err, suite);
    if (ret == ST_SETTINGS_DISQUE) {
        (*suite)->s = s;
        (*suite)->ap = ap;
        (*suite)->nw = nw;
        s = (st_snapshot){.dir = -1, .source = -1, .lock = -1};
        ap = (st_applied){0};
        nw = (ge_ds){0};
    }
    if (ret) goto out;
    ret = ecrire_reglage(&s, &ap, &nw, path, backup, what, err);
out:
    if (have_cur) st_config_free(&cur);
    if (have_cfg) st_config_free(&cfg);
    st_applied_free(&ap);
    st_te_doc_free(&doc);
    ge_ds_free(&nw);
    ge_ds_free(&ctext);
    st_snapshot_close(&s);
    return ret;
}

int st_settings_rewrite(const char *path, st_mode edition_mode, const st_change *c, ge_ds *backup, ge_ds *what,
                        ge_ds *err)
{
    return rewrite_with(path, edition_mode, c, nullptr, nullptr, backup, what, err, nullptr);
}

/* ---- Changements internes : HubPaired, HubRotate ------------------------------------------- */
/* `pairing::config_fingerprint` : SHA-256 de `serde_json::to_vec(config)`. */
static bool fingerprint_of(const st_config *cfg, char out[65])
{
    ge_ds d = {0};
    st_config_json(&d, cfg);
    unsigned char h[32];
    unsigned int hn = 0;
    bool ok = !d.oom && EVP_Digest(d.s ? d.s : "", d.len, h, &hn, EVP_sha256(), nullptr) == 1;
    ge_ds_free(&d);
    static const char X[] = "0123456789abcdef";
    for (size_t i = 0; ok && i < 32; i++) {
        out[2 * i] = X[h[i] >> 4];
        out[2 * i + 1] = X[h[i] & 15];
    }
    out[64] = 0;
    return ok;
}

/* `rtkc_pairing::parse_pub(s).is_some()` : « ed25519: » puis 32 octets en base64 STANDARD
 * canonique (44 caractères, un seul « = », bits de fin nuls). */
static bool pub_key_ok(const char *s)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (strncmp(s, "ed25519:", 8) != 0) return false;
    const char *b = s + 8;
    if (strlen(b) != 44 || b[43] != '=') return false;
    for (size_t i = 0; i < 43; i++)
        if (!b[i] || !strchr(A, b[i])) return false;
    return ((strchr(A, b[42]) - A) & 3) == 0;
}

static const char *pipeline_or(const st_hub_config *h, const char *first) { return h->pipeline ? h->pipeline : first; }

static st_te *hub_link_of(st_te_doc *doc, const char *pipeline)
{
    st_te *a = st_te_get(doc->root, "hub");
    if (!a || a->kind != ST_TE_AOT) return nullptr;
    for (size_t i = 0; i < a->n; i++)
        if (st_te_str_eq(st_te_get(a->el[i], "pipeline"), pipeline)) return a->el[i];
    return nullptr;
}

static int paired_apply(st_te_doc *doc, const st_config *cur, st_applied *a, ge_ds *err, void *ctx)
{
    const st_hub_paired *p = ctx;
    char fp[65];
    if (!fingerprint_of(cur, fp)) return -2;
    if (strcmp(fp, p->expected_config) != 0) {
        ge_ds_cat(err, "configuration modifiée depuis la demande : recommencer");
        return ret_err(err);
    }
    if (!pub_key_ok(p->signing_key)) {
        ge_ds_cat(err, "clé de publication invalide");
        return ret_err(err);
    }
    const char *first = cur->n_pipelines ? cur->pipelines[0].id : "";
    ge_ds done = {0}, outs = {0};
    int ret = 0;
    size_t ndone = 0;
    for (size_t k = 0; k <= p->n_more && !ret; k++) {
        const char *pipeline = k == 0 ? p->pipeline : p->more_id[k - 1];
        const char *token = k == 0 ? p->token : p->more_token[k - 1];
        if (!p->replace)
            for (size_t i = 0; i < cur->n_hub; i++)
                if (strcmp(pipeline_or(&cur->hub[i], first), pipeline) == 0) {
                    ge_ds_cat(err, "confirmation de remplacement de liaison requise");
                    ret = ret_err(err);
                    break;
                }
        if (ret) break;
        st_change hs = {.op = ST_CH_HUB_SET};
        hs.f[0].s = (char *)pipeline;
        hs.f[1].s = (char *)p->url;
        hs.f[2] = (st_fval){.has = true, .s = (char *)token};
        hs.f[3] = (st_fval){.has = true, .s = (char *)p->ca_pem};
        st_applied ap = {0};
        ret = hub_set(doc, &hs, cur, &ap, err);
        if (ret) {
            st_applied_free(&ap);
            break;
        }
        st_te *link = hub_link_of(doc, pipeline);
        if (!link) {
            st_applied_free(&ap);
            ge_ds_cat(err, "liaison appairée introuvable");
            ret = ret_err(err);
            break;
        }
        st_te_remove(link, "update_key_history");
        bool ok = ins_str(link, "update_signing_key", p->signing_key) &&
                  st_te_insert(link, "receiver_updates", st_te_bool(false)) &&
                  (st_te_get(link, "update") || st_te_insert(link, "update", st_te_bool(false)));
        char unique[34];
        uuid_simple(unique);
        for (size_t i = 0; ok && i < ap.n; i++) {
            size_t rn = strlen(ap.rel[i]);
            bool is_ca = rn > 4 && strcmp(ap.rel[i] + rn - 4, ".pem") == 0;
            ge_ds rel = {0};
            st_ds_printf(&rel, "secrets/%s-%s-%s", p->local_identity ? "liaison" : "pairing",
                         unique + 1, is_ca ? "ca.pem" : "token");
            ok = !rel.oom && ins_str(link, is_ca ? "ca_file" : "token_file", rel.s) && add_secret(a, rel.s, ap.val[i]);
            ge_ds_free(&rel);
        }
        st_applied_free(&ap);
        if (!ok) {
            ret = -2;
            break;
        }
        if (ndone++) ge_ds_cat(&done, ", ");
        ge_ds_cat(&done, pipeline);
    }
    for (size_t k = 0; k < p->n_casters && !ret; k++) {
        const st_hub_caster *c = &p->casters[k];
        const st_pipeline *pl = cfg_pipeline(cur, c->pipeline);
        if (!pl) continue;
        st_change cs = {.op = ST_CH_CASTER_SET};
        if (p->local_identity && p->replace) {
            size_t idx;
            int found = st_previous_caster(cur, pl, c->host, c->port, c->mountpoint, &idx);
            if (found < 0) {
                ret = found == -2 ? -2 : ferr(err, "sortie de l’ancienne liaison de %s incertaine", pl->id);
                break;
            }
            if (found) cs.f[1] = (st_fval){.has = true, .u = idx};
            /* Si la nouvelle destination est déjà occupée par un tiers, caster_set
             * refuse tout le changement au lieu de prendre sa sortie. */
        } else {
            for (size_t j = 0; j < pl->n_outputs; j++) {
                const st_output *o = &pl->outputs[j];
                if (o->kind == ST_OUT_NTRIP && o->host && strcmp(o->host, c->host) == 0 && o->port == c->port &&
                    o->mountpoint && strcmp(o->mountpoint, c->mountpoint) == 0) {
                    cs.f[1] = (st_fval){.has = true, .u = j};
                    break;
                }
            }
        }
        cs.f[0].s = c->pipeline;
        cs.f[2].s = c->host;
        cs.f[3].u = c->port;
        cs.f[4].s = c->mountpoint;
        cs.f[5].u = 2;
        cs.f[6] = (st_fval){.has = true, .s = c->user};
        cs.f[7] = (st_fval){.has = true, .s = c->password};
        cs.f[8] = (st_fval){.has = true, .s = (char *)st_prov_texte("Hub de RTK Community", "RTKC Hub")};
        if (p->local_identity && cs.f[1].has) {
            /* Refaire la liaison ne change que l'adresse et l'accès. Le nom, les filtres
             * et, sur le même port, le chiffrement restent ceux de l'utilisateur. */
            const st_output *o = &pl->outputs[cs.f[1].u];
            if (o->name) cs.f[8].s = o->name;
            cs.f[9].b = o->tls && o->port == c->port;
            cs.f[10].v16 = o->drop_types;
            cs.f[10].n = o->n_drop;
            cs.f[11].v16 = o->keep_types;
            cs.f[11].n = o->n_keep;
        }
        st_applied ap = {0};
        ret = caster_set(p->local_identity, doc, &cs, cur, &ap, err);
        for (size_t i = 0; !ret && i < ap.n; i++)
            if (!add_secret(a, ap.rel[i], ap.val[i])) ret = -2;
        st_applied_free(&ap);
        if (ret) break;
        if (outs.len) ge_ds_cat(&outs, ", ");
        st_ds_printf(&outs, "%s → %s", c->pipeline, c->mountpoint);
    }
    if (!ret) {
        st_ds_printf(&a->what, "liaison appairée %s %s", ndone > 1 ? "des chaînes" : "de la chaîne", done.s ? done.s : "");
        if (outs.len) st_ds_printf(&a->what, " ; caster du hub : %s", outs.s);
        ret = a->what.oom || done.oom || outs.oom ? -2 : 0;
    }
    /* Les liaisons sont passées : seule une sortie NTRIP a pu refuser le changement. */
    if (ret == -1 && ndone > p->n_more && p->refused) *p->refused = true;
    ge_ds_free(&done);
    ge_ds_free(&outs);
    return ret;
}

int st_settings_rewrite_paired(const char *path, st_mode edition_mode, const st_hub_paired *p, ge_ds *backup,
                               ge_ds *what, ge_ds *err)
{
    return rewrite_with(path, edition_mode, nullptr, paired_apply, (void *)p, backup, what, err, nullptr);
}

typedef struct {
    const char *pipeline, *expected;
    const sj *chain;
    st_utc now;
} rotate_ctx;

static int rotate_apply(st_te_doc *doc, const st_config *cur, st_applied *a, ge_ds *err, void *ctx)
{
    const rotate_ctx *r = ctx;
    char fp[65];
    if (!fingerprint_of(cur, fp)) return -2;
    if (strcmp(fp, r->expected) != 0) {
        ge_ds_cat(err, "configuration modifiée depuis le démarrage");
        return ret_err(err);
    }
    size_t index = SIZE_MAX;
    for (size_t i = 0; i < cur->n_hub && index == SIZE_MAX; i++) {
        const char *hp = cur->hub[i].pipeline;
        if ((!hp && !r->pipeline) || (hp && r->pipeline && strcmp(hp, r->pipeline) == 0)) index = i;
    }
    if (index == SIZE_MAX) {
        ge_ds_cat(err, "liaison de rotation absente");
        return ret_err(err);
    }
    bool has = false;
    ge_ds key = {0}, hist = {0};
    int rc = st_keyrot_advance(&cur->hub[index], r->chain, r->now, &has, &key, &hist, err);
    int ret = 0;
    if (rc) {
        ret = rc < 0 ? rc : -1;
    } else if (!has) {
        ge_ds_cat(err, "aucune rotation nouvelle");
        ret = ret_err(err);
    } else {
        st_te *item = st_te_get(doc->root, "hub");
        st_te *table = nullptr;
        if (!item) {
            ge_ds_cat(err, "liaison absente");
            ret = ret_err(err);
        } else if (item->kind == ST_TE_TAB && index == 0) {
            table = item;
        } else if (item->kind == ST_TE_AOT) {
            if (index < item->n) table = item->el[index];
            else {
                ge_ds_cat(err, "liaison absente");
                ret = ret_err(err);
            }
        } else {
            ge_ds_cat(err, "forme de liaison invalide");
            ret = ret_err(err);
        }
        if (table) {
            bool ok = ins_str(table, "update_signing_key", key.s ? key.s : "") &&
                      ins_str(table, "update_key_history", hist.s ? hist.s : "");
            ge_ds_cat(&a->what, "rotation vérifiée de la clé de publication");
            ret = ok && !a->what.oom ? 0 : -2;
        }
    }
    ge_ds_free(&key);
    ge_ds_free(&hist);
    return ret;
}

int st_settings_rewrite_rotate(const char *path, st_mode edition_mode, const char *pipeline, const char *expected,
                               const sj *chain, st_utc now, ge_ds *backup, ge_ds *what, ge_ds *err)
{
    rotate_ctx r = {pipeline, expected, chain, now};
    return rewrite_with(path, edition_mode, nullptr, rotate_apply, &r, backup, what, err, nullptr);
}

void st_settings_journal_at(const char *base, const char *what, const char *backup, int64_t at_utc_s)
{
    sj *line = sj_obj();
    if (!line) return;
    ge_ds at = {0};
    st_at_utc(&at, at_utc_s);
    (void)sj_set(line, "at_utc", sj_strn(at.s ? at.s : "", at.len));
    ge_ds_free(&at);
    (void)sj_set(line, "what", sj_str(what));
    (void)sj_set(line, "backup", st_json_file_name(backup));
    st_journal_append(base, ST_SETTINGS_JOURNAL, line);
    sj_free(line);
}

/* ---- ssr_hub_checks ----------------------------------------------------------------------- */
/* `url_host` : hôte d'une adresse `https://hôte:port/…` (crochets IPv6 retirés). */
static ge_sv url_host(const char *url)
{
    const char *rest = strstr(url, "://");
    rest = rest ? rest + 3 : url;
    size_t n = strcspn(rest, "/");
    const char *at = nullptr;
    for (size_t i = 0; i < n; i++)
        if (rest[i] == '@') at = rest + i;
    if (at) {
        n -= (size_t)(at + 1 - rest);
        rest = at + 1;
    }
    if (n && rest[0] == '[') {
        size_t k = 1;
        while (k < n && rest[k] != ']') k++;
        return (ge_sv){rest + 1, k - 1};
    }
    size_t k = 0;
    while (k < n && rest[k] != ':') k++;
    return (ge_sv){rest, k};
}

static bool ascii_ieq(const char *a, size_t an, const char *b, size_t bn)
{
    if (an != bn) return false;
    for (size_t i = 0; i < an; i++) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
    }
    return true;
}

static void types_join(ge_ds *d, const uint16_t *t, size_t n)
{
    for (size_t i = 0; i < n; i++) st_ds_printf(d, "%s%u", i ? ", " : "", (unsigned)t[i]);
}

static bool push_ds(sj *arr, ge_ds *d)
{
    bool ok = !d->oom && sj_push(arr, sj_strn(d->s ? d->s : "", d->len));
    ge_ds_free(d);
    return ok;
}

sj *st_settings_ssr_hub_checks(const st_config *cfg, const char *b)
{
    sj *w = sj_arr();
    if (!w) return nullptr;
    ge_ds d = {0};
    bool ok = true;
    const st_pipeline *p = cfg_pipeline(cfg, b);
    if (!p) {
        st_ds_printf(&d, "chaîne %s introuvable", b);
        ok = push_ds(w, &d);
        goto out;
    }
    if (p->n_keep) {
        st_ds_printf(&d, "la chaîne %s ne garde que les types ", b);
        types_join(&d, p->keep_types, p->n_keep);
        ge_ds_cat(&d, " : retirez ce filtre");
        ok = ok && push_ds(w, &d);
    }
    if (p->n_drop) {
        st_ds_printf(&d, "la chaîne %s retire les types ", b);
        types_join(&d, p->drop_types, p->n_drop);
        ge_ds_cat(&d, " : retirez ce filtre");
        ok = ok && push_ds(w, &d);
    }
    size_t nto = 0;
    for (int pass = 0; pass < 2 && ok; pass++) {
        for (size_t i = 0; i < p->n_outputs && ok; i++) {
            const st_output *o = &p->outputs[i];
            if (o->kind != ST_OUT_NTRIP) continue;
            bool to_hub = false;
            if (o->name) {
                ge_sv t = ge_sv_trim((ge_sv){o->name, strlen(o->name)});
                to_hub = ascii_ieq(t.p, t.n, "hub", 3);
            }
            for (size_t h = 0; !to_hub && h < cfg->n_hub; h++) {
                ge_sv hh = url_host(cfg->hub[h].url ? cfg->hub[h].url : "");
                if (hh.n && ascii_ieq(hh.p, hh.n, o->host, strlen(o->host))) to_hub = true;
            }
            if (!to_hub) continue;
            if (pass == 0) {
                nto++;
                continue;
            }
            ge_ds l = {0};
            st_output_label(&l, o);
            const char *ls = l.s ? l.s : "";
            if (!o->enabled) {
                st_ds_printf(&d, "sortie %s suspendue", ls);
                ok = ok && push_ds(w, &d);
            }
            if (o->n_keep) {
                st_ds_printf(&d, "sortie %s : ne garde que ", ls);
                types_join(&d, o->keep_types, o->n_keep);
                ge_ds_cat(&d, " ; le hub doit recevoir tout le flux");
                ok = ok && push_ds(w, &d);
            }
            if (o->n_drop) {
                st_ds_printf(&d, "sortie %s : retire ", ls);
                types_join(&d, o->drop_types, o->n_drop);
                ge_ds_cat(&d, " ; le hub doit recevoir tout le flux");
                ok = ok && push_ds(w, &d);
            }
            if (o->antenna == ST_ANT_NULL) {
                st_ds_printf(&d, "sortie %s en ADVNULLANTENNA : vers le hub, la 1033 doit porter l'antenne réelle", ls);
                ok = ok && push_ds(w, &d);
            }
            ge_ds_free(&l);
        }
        if (pass == 0 && !nto) {
            st_ds_printf(&d,
                         "aucune sortie NTRIP de la chaîne %s vers le hub (nommez-la « hub », ou liaison hub sur la même "
                         "adresse)",
                         b);
            ok = ok && push_ds(w, &d);
        }
    }
    const char *ant = p->has_station ? p->station.antenna : nullptr;
    if (ok && !ant) {
        st_ds_printf(&d,
                     "antenne de la chaîne %s non déclarée : la 1033 serait celle réglée dans le récepteur ; déclarez "
                     "le modèle IGS de l'antenne réelle",
                     b);
        ok = push_ds(w, &d);
    } else if (ok) {
        ge_sv t = ge_sv_trim((ge_sv){ant, strlen(ant)});
        bool nullant = false;
        size_t an = strlen(ant);
        for (size_t i = 0; i + 11 <= an && !nullant; i++) nullant = ascii_ieq(ant + i, 11, "NULLANTENNA", 11);
        if (!t.n || nullant) {
            st_ds_printf(&d, "antenne de la chaîne %s déclarée « %s » : déclarez le modèle IGS de l'antenne réelle", b,
                         ant);
            ok = push_ds(w, &d);
        }
    }
out:
    ge_ds_free(&d);
    if (!ok) {
        sj_free(w);
        return nullptr;
    }
    return w;
}

/* ---- copies ------------------------------------------------------------------------------- */
static bool read_text(const char *path, ge_ds *out)
{
    size_t n;
    char *t = st_read_small(path, 1u << 30, &n);
    if (!t) return false;
    bool ok = ge_utf8_valid(t, n);
    if (ok) ge_ds_catn(out, t, n);
    free(t);
    return ok && !out->oom;
}

/* `str::lines` (fin \n, \r\n retiré), au plus 3000. */
static size_t lines_of(const char *s, size_t n, ge_sv *out)
{
    size_t k = 0, i = 0;
    while (i < n && k < 3000) {
        size_t j = i;
        while (j < n && s[j] != '\n') j++;
        size_t e = j;
        if (e < n && e > i && s[e - 1] == '\r') e--;
        out[k++] = (ge_sv){s + i, e - i};
        i = j + 1;
    }
    return k;
}

static bool pair(sj *arr, char sign, ge_sv l)
{
    sj *p = sj_arr();
    char c[2] = {sign, 0};
    if (!p || !sj_push(p, sj_str(c)) || !sj_push(p, sj_strn(l.p, l.n))) {
        sj_free(p);
        return false;
    }
    return sj_push(arr, p);
}

int st_settings_copy_diff(const char *path, const char *name, sj **out, ge_ds *err)
{
    *out = nullptr;
    const char *file = base_name(path);
    if (!st_copy_name_ok(*file ? file : "station.toml", name)) {
        ge_ds_cat(err, "nom de copie invalide");
        return ret_err(err);
    }
    ge_ds now = {0}, old = {0}, op = {0};
    ge_ds_catn(&op, path, (size_t)(file - path));
    ge_ds_cat(&op, name);
    int ret = -1;
    ge_sv *a = nullptr, *b = nullptr;
    uint16_t *l = nullptr;
    if (!read_text(path, &now) || !read_text(op.s, &old)) {
        ge_ds_cat(err, "E-io");
        ret = ret_err(err);
        goto out;
    }
    a = malloc(3000 * sizeof *a);
    b = malloc(3000 * sizeof *b);
    if (!a || !b) {
        ret = -2;
        goto out;
    }
    size_t n = lines_of(now.s ? now.s : "", now.len, a), m = lines_of(old.s ? old.s : "", old.len, b);
    l = calloc((n + 1) * (m + 1), sizeof *l);
    if (!l) {
        ret = -2;
        goto out;
    }
#define L(i, j) l[(i) * (m + 1) + (j)]
    for (size_t i = n; i-- > 0;)
        for (size_t j = m; j-- > 0;) {
            if (a[i].n == b[j].n && !memcmp(a[i].p, b[j].p, a[i].n))
                L(i, j) = (uint16_t)(L(i + 1, j + 1) + 1);
            else
                L(i, j) = L(i + 1, j) > L(i, j + 1) ? L(i + 1, j) : L(i, j + 1);
        }
    sj *v = sj_arr();
    if (!v) {
        ret = -2;
        goto out;
    }
    size_t i = 0, j = 0;
    bool ok = true;
    while (ok && (i < n || j < m)) {
        if (i < n && j < m && a[i].n == b[j].n && !memcmp(a[i].p, b[j].p, a[i].n)) {
            i++;
            j++;
        } else if (j < m && (i == n || L(i, j + 1) >= L(i + 1, j))) {
            ok = pair(v, '+', b[j]);
            j++;
        } else {
            ok = pair(v, '-', a[i]);
            i++;
        }
    }
#undef L
    if (!ok) {
        sj_free(v);
        ret = -2;
        goto out;
    }
    *out = v;
    ret = 0;
out:
    free(a);
    free(b);
    free(l);
    ge_ds_free(&now);
    ge_ds_free(&old);
    ge_ds_free(&op);
    return ret;
}

typedef struct {
    st_u128 at;
    char *name;
    sj *v;
} copy_ent;

static int copy_cmp(const void *x, const void *y)
{
    const copy_ent *a = x, *b = y;
    int c = st_u128_cmp(a->at, b->at);
    if (c) return -c;
    return -strcmp(a->name, b->name);
}

sj *st_settings_copies(const char *path)
{
    sj *out = sj_arr();
    if (!out) return nullptr;
    const char *file = base_name(path);
    ge_ds dir = {0};
    ge_ds_catn(&dir, path, (size_t)(file - path));
    /* `read_dir("")` échoue : pas de copie pour un nom sans dossier. */
    DIR *d = dir.oom || !dir.len ? nullptr : opendir(dir.s);
    copy_ent *v = nullptr;
    size_t n = 0, cap = 0;
    bool ok = true;
    if (d) {
        struct dirent *e;
        while (ok && (e = readdir(d))) {
            if (!st_copy_name_ok(*file ? file : "station.toml", e->d_name)) continue;
            struct stat st;
            if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) continue;
            /* instant en nanosecondes (128 bits : sans débordement) */
            st_u128 at = {0};
            if (st.st_mtim.tv_sec >= 0)
                (void)st_u128_ckd_add(&at, st_u128_mul64((uint64_t)st.st_mtim.tv_sec, 1000000000u),
                                      (uint64_t)st.st_mtim.tv_nsec);
            sj *o = sj_obj();
            ge_ds t = {0};
            st_rfc3339(&t, (int64_t)st_u128_div_u32(at, 1000000000u).lo, 0);
            if (t.len >= 6) t.len -= 6;
            ge_ds_ch(&t, 'Z');
            ok = o && sj_set(o, "name", sj_str(e->d_name)) && sj_set(o, "size", sj_u64((uint64_t)st.st_size)) &&
                 !t.oom && sj_set(o, "modified_utc", sj_strn(t.s, t.len));
            ge_ds_free(&t);
            if (ok && n == cap) {
                cap = cap ? cap * 2 : 16;
                copy_ent *q = realloc(v, cap * sizeof *q);
                ok = q != nullptr;
                if (q) v = q;
            }
            if (ok) {
                v[n] = (copy_ent){at, st_strdup(e->d_name), o};
                ok = v[n].name != nullptr;
                n++;
            } else {
                sj_free(o);
            }
        }
        closedir(d);
    }
    if (ok && n) qsort(v, n, sizeof *v, copy_cmp);
    for (size_t i = 0; i < n; i++) {
        if (ok && i < 30)
            ok = sj_push(out, v[i].v);
        else
            sj_free(v[i].v);
        free(v[i].name);
    }
    free(v);
    ge_ds_free(&dir);
    if (!ok) {
        sj_free(out);
        return nullptr;
    }
    return out;
}

/* ---- view --------------------------------------------------------------------------------- */
static sj *ostr(const char *s) { return s ? sj_str(s) : sj_null(); }

static sj *types_json(const uint16_t *t, size_t n)
{
    sj *a = sj_arr();
    for (size_t i = 0; a && i < n; i++)
        if (!sj_push(a, sj_u64(t[i]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

static bool set_ds(sj *o, const char *k, ge_ds *d)
{
    bool ok = !d->oom && sj_set(o, k, sj_strn(d->s ? d->s : "", d->len));
    ge_ds_free(d);
    return ok;
}

static sj *input_json(const st_input *i)
{
    sj *v = sj_obj();
    if (!v) return nullptr;
    bool ok = true;
    switch (i->kind) {
    case ST_IN_SERIAL:
        ok = sj_set(v, "kind", sj_str("serial")) && sj_set(v, "device", sj_str(i->device)) &&
             sj_set(v, "baud", sj_u64(i->baud));
        break;
    case ST_IN_TCP: ok = sj_set(v, "kind", sj_str("tcp")) && sj_set(v, "address", sj_str(i->address)); break;
    case ST_IN_FILE: ok = sj_set(v, "kind", sj_str("file")) && sj_set(v, "path", sj_str(i->path)); break;
    case ST_IN_NTRIP:
        ok = sj_set(v, "kind", sj_str("ntrip")) && sj_set(v, "host", sj_str(i->host)) &&
             sj_set(v, "port", sj_u64(i->port)) && sj_set(v, "mountpoint", sj_str(i->mountpoint)) &&
             sj_set(v, "tls", sj_bool(i->tls));
        break;
    case ST_IN_CHAIN: ok = sj_set(v, "kind", sj_str("chain")) && sj_set(v, "chain", sj_str(i->id)); break;
    }
    ge_ds l = {0};
    st_input_label(&l, i);
    ok = ok && set_ds(v, "label", &l) &&
         sj_set(v, "role", sj_str(st_input_role_of(i) == ST_ROLE_RECEIVER ? "receiver" : "ephemeris"));
    ge_ds_free(&l);
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

static sj *output_json(const st_output *o, size_t k)
{
    sj *v = sj_obj();
    if (!v) return nullptr;
    bool ok = true;
    switch (o->kind) {
    case ST_OUT_NTRIP:
        ok = sj_set(v, "kind", sj_str("ntrip")) && sj_set(v, "host", sj_str(o->host)) &&
             sj_set(v, "port", sj_u64(o->port)) && sj_set(v, "mountpoint", sj_str(o->mountpoint)) &&
             sj_set(v, "version", sj_u64(o->version)) && sj_set(v, "user", ostr(o->user)) &&
             sj_set(v, "name", ostr(o->name)) && sj_set(v, "tls", sj_bool(o->tls)) &&
             sj_set(v, "has_password", sj_bool(st_secret_is_set(&o->secret))) &&
             sj_set(v, "antenna", sj_str(o->antenna == ST_ANT_NULL ? "null" : "declared")) &&
             sj_set(v, "drop_types", types_json(o->drop_types, o->n_drop)) &&
             sj_set(v, "keep_types", types_json(o->keep_types, o->n_keep));
        break;
    case ST_OUT_TCP_SERVER:
        ok = sj_set(v, "kind", sj_str("tcp_server")) && sj_set(v, "listen", sj_str(o->listen)) &&
             sj_set(v, "max_clients", sj_u64(o->max_clients));
        break;
    case ST_OUT_NTRIP_CASTER:
        ok = sj_set(v, "kind", sj_str("ntrip_caster")) && sj_set(v, "listen", sj_str(o->listen)) &&
             sj_set(v, "mountpoint", sj_str(o->mountpoint)) && sj_set(v, "user", ostr(o->user)) &&
             sj_set(v, "has_password", sj_bool(st_secret_is_set(&o->secret))) &&
             sj_set(v, "max_clients", sj_u64(o->max_clients));
        break;
    case ST_OUT_SERIAL:
        ok = sj_set(v, "kind", sj_str("serial")) && sj_set(v, "device", sj_str(o->device)) &&
             sj_set(v, "baud", sj_u64(o->baud));
        break;
    case ST_OUT_FILE:
        ok = sj_set(v, "kind", sj_str("file")) && sj_set(v, "dir", sj_str(o->dir)) &&
             sj_set(v, "keep_days", sj_u64(o->keep_days));
        break;
    case ST_OUT_RINEX:
        ok = sj_set(v, "kind", sj_str("rinex")) && sj_set(v, "dir", sj_str(o->dir)) &&
             sj_set(v, "version", sj_str(o->rinex_version)) &&
             sj_set(v, "period", sj_str(o->period == ST_RINEX_DAILY ? "daily" : "hourly")) &&
             sj_set(v, "interval_s", sj_f64(o->interval_s)) && sj_set(v, "keep_days", sj_u64(o->keep_days)) &&
             sj_set(v, "gzip", sj_bool(o->gzip)) && sj_set(v, "hatanaka", sj_bool(o->hatanaka)) &&
             sj_set(v, "marker", ostr(o->marker)) && sj_set(v, "push", ostr(o->push));
        break;
    }
    ge_ds l = {0};
    st_output_label(&l, o);
    ok = ok && sj_set(v, "index", sj_u64(k)) && set_ds(v, "label", &l) &&
         sj_set(v, "enabled", sj_bool(st_output_enabled(o)));
    ge_ds_free(&l);
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

static sj *of64(bool has, double v) { return has ? sj_f64(v) : sj_null(); }

static sj *pipeline_json(const st_config *cfg, const st_pipeline *p)
{
    sj *v = sj_obj(), *ins = sj_arr(), *outs = sj_arr(), *st = sj_obj(), *sec = sj_arr(), *comp = sj_arr();
    bool ok = v && ins && outs && st && sec && comp;
    for (size_t i = 0; ok && i < p->n_inputs; i++) {
        ok = sj_push(ins, input_json(&p->inputs[i]));
        if (ok && p->inputs[i].kind == ST_IN_CHAIN) ok = sj_push(sec, sj_str(p->inputs[i].id));
    }
    for (size_t k = 0; ok && k < p->n_outputs; k++) ok = sj_push(outs, output_json(&p->outputs[k], k));
    const st_station_rewrite *s = p->has_station ? &p->station : nullptr;
    double e[3];
    ok = ok && sj_set(st, "station_id", s ? sj_u64(s->station_id) : sj_null()) &&
         sj_set(st, "has_position", sj_bool(s && st_station_position_ecef(s, e))) &&
         sj_set(st, "frame", ostr(s ? s->frame : nullptr)) && sj_set(st, "origin", ostr(s ? s->origin : nullptr)) &&
         sj_set(st, "antenna", ostr(s ? s->antenna : nullptr)) &&
         sj_set(st, "antenna_height_m", of64(s && s->has_antenna_height, s ? s->antenna_height_m : 0)) &&
         sj_set(st, "receiver", ostr(s ? s->receiver : nullptr)) &&
         sj_set(st, "antenna_group", ostr(s ? s->antenna_group : nullptr)) &&
         sj_set(st, "antenna_serial", ostr(s ? s->antenna_serial : nullptr));
    if (ok) {
        sj *pco = sj_null();
        if (s && s->has_pco) {
            sj_free(pco);
            pco = sj_arr();
            for (int k = 0; pco && k < 3; k++)
                if (!sj_push(pco, sj_f64(s->antenna_pco_l1_neu_mm[k]))) {
                    sj_free(pco);
                    pco = nullptr;
                }
        }
        ok = pco && sj_set(st, "pco_l1_neu_mm", pco);
    }
    const st_hub_config *link = nullptr;
    for (size_t h = 0; h < cfg->n_hub && !link; h++) {
        const st_hub_config *x = &cfg->hub[h];
        if ((x->pipeline && !strcmp(x->pipeline, p->id)) ||
            (!x->pipeline && cfg->n_pipelines && !strcmp(cfg->pipelines[0].id, p->id)))
            link = x;
    }
    sj *hl = sj_null();
    if (ok && link) {
        sj_free(hl);
        hl = sj_obj();
        ok = hl && sj_set(hl, "url", sj_str(link->url)) && sj_set(hl, "telemetry", sj_bool(link->telemetry)) &&
             sj_set(hl, "receiver_updates", sj_bool(link->receiver_updates)) &&
             sj_set(hl, "has_ca", sj_bool(link->ca_file != nullptr)) && sj_set(hl, "update", sj_bool(link->update)) &&
             sj_set(hl, "update_key_pinned", sj_bool(link->update_signing_key != nullptr));
    }
    for (size_t k = 0; ok && p->has_complete && k < p->n_complete_from; k++)
        ok = sj_push(comp, sj_str(p->complete_from[k]));
    ok = ok && sj_set(v, "id", sj_str(p->id)) && sj_set(v, "enabled", sj_bool(p->enabled)) &&
         sj_set(v, "inputs", ins) && (ins = nullptr, true) && sj_set(v, "outputs", outs) && (outs = nullptr, true) &&
         sj_set(v, "failover_after_s", sj_u64(p->failover_after_s)) && sj_set(v, "station", st) &&
         (st = nullptr, true) && sj_set(v, "hub", sj_bool(link != nullptr)) && sj_set(v, "hub_link", hl) &&
         (hl = nullptr, true) && sj_set(v, "secours", sec) && (sec = nullptr, true) &&
         sj_set(v, "derived", sj_bool(p->n_inputs && p->inputs[0].kind == ST_IN_CHAIN)) &&
         sj_set(v, "complete", comp) && (comp = nullptr, true) &&
         sj_set(v, "monitor", ostr(p->has_monitor ? p->monitor_reference : nullptr));
    sj_free(ins);
    sj_free(outs);
    sj_free(st);
    sj_free(hl);
    sj_free(sec);
    sj_free(comp);
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

sj *st_settings_view(const st_config *cfg, st_mode edition_mode, bool master, const char *base,
                     const sj *serial_candidates, const sj *detected, const sj *devices, const sj *notify_status)
{
    sj *v = sj_obj(), *pipes = sj_arr(), *ports = sj_arr(), *station = sj_obj(), *login = sj_obj();
    bool ok = v && pipes && ports && station && login;
    for (size_t i = 0; ok && i < cfg->n_pipelines; i++) ok = sj_push(pipes, pipeline_json(cfg, &cfg->pipelines[i]));
    for (size_t i = 0; ok && serial_candidates && serial_candidates->kind == SJ_ARR && i < serial_candidates->a.n; i++) {
        sj *p = sj_clone(serial_candidates->a.v[i]);
        bool taken = false;
        static const char *const K[] = {"path", "device"};
        for (int k = 0; k < 2 && !taken; k++) {
            const char *d;
            size_t dn;
            if (!sj_as_str(sj_get(p, K[k]), &d, &dn)) continue;
            for (size_t q = 0; q < cfg->n_pipelines && !taken; q++)
                for (size_t r = 0; r < cfg->pipelines[q].n_inputs && !taken; r++) {
                    const st_input *x = &cfg->pipelines[q].inputs[r];
                    taken = x->kind == ST_IN_SERIAL && strlen(x->device) == dn && !memcmp(x->device, d, dn);
                }
        }
        ok = p && sj_set(p, "used", sj_bool(taken)) && sj_push(ports, p);
    }
    st_mode m = st_config_mode(cfg, edition_mode);
    ge_ds tg = {0}, cp = {0};
    st_config_tagline(&tg, cfg);
    ge_ds_cat(&cp, base);
    if (cp.len && cp.s[cp.len - 1] != '/') ge_ds_ch(&cp, '/');
    ge_ds_cat(&cp, "station.toml");
    ok = ok && sj_set(station, "name", sj_str(cfg->name ? cfg->name : "")) && set_ds(station, "tagline", &tg) &&
         (st_mode_herite() || sj_set(station, "update_signing_key", ostr(cfg->update_signing_key))) &&
         sj_set(login, "read_protected", sj_bool(cfg->api_user != nullptr)) &&
         sj_set(v, "edition", sj_str(master ? "master" : "station")) && sj_set(v, "mode", sj_str(st_mode_code(m))) &&
         sj_set(v, "max_outputs", m == ST_MODE_SIMPLE ? sj_u64(ST_MAX_STATION_OUTPUTS) : sj_null()) &&
         /* Programme unique : réglage de l'interrupteur (clé `mode`, « auto » sans clé). */
         (!st_prov_unique() || !st_mode_herite() ||
          sj_set(v, "mode_setting",
                 sj_str(cfg->mode == ST_MODE_SIMPLE ? "simple" : cfg->mode == ST_MODE_PRO ? "pro" : "auto"))) &&
         sj_set(v, "station", station) && (station = nullptr, true) && sj_set(v, "pipelines", pipes) &&
         (pipes = nullptr, true) && sj_set(v, "ports", ports) && (ports = nullptr, true) &&
         sj_set(v, "journal", st_read_journal(base, ST_SETTINGS_JOURNAL, 20)) &&
         sj_set(v, "detected", detected ? sj_clone(detected) : sj_null()) &&
         sj_set(v, "devices", devices ? sj_clone(devices) : sj_null()) &&
         /* La possibilité d'ajout automatique disparaît dès la première chaîne. */
         sj_set(v, "auto_receivers", sj_bool(st_mode_herite()
              ? (!cfg->has_auto_receivers || cfg->auto_receivers)
              : (!cfg->n_pipelines && cfg->has_auto_receivers && cfg->auto_receivers && !cfg->n_hub))) &&
         sj_set(v, "notify", notify_status ? sj_clone(notify_status) : sj_null()) && sj_set(v, "login", login) &&
         (login = nullptr, true) && !cp.oom && sj_set(v, "copies", st_settings_copies(cp.s));
    ge_ds_free(&tg);
    ge_ds_free(&cp);
    sj_free(pipes);
    sj_free(ports);
    sj_free(station);
    sj_free(login);
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

/* ---- WritePermit ---------------------------------------------------------------------------- */
/* `settings::WritePermit` : une seule écriture de la configuration à la fois ; une écriture
 * réussie garde la porte fermée jusqu'à la fin du programme (redémarrage en attente). */
static bool restart_pending;
static bool firmware_writing, firmware_closed;

bool st_write_permit_acquire(void)
{
    if (restart_pending || firmware_writing) return false;
    restart_pending = true;
    return true;
}

void st_write_permit_release(void) { restart_pending = false; }
bool st_write_permit_taken(void) { return restart_pending; }

bool st_firmware_begin(void)
{
    if (restart_pending || firmware_writing || firmware_closed) return false;
    firmware_writing = true;
    return true;
}

void st_firmware_end(void) { firmware_writing = false; }
bool st_firmware_writing(void) { return firmware_writing; }
void st_firmware_close(bool closed) { firmware_closed = closed; }
bool st_firmware_closed(void) { return firmware_closed; }

/* ---- Propre au C : page Vigie « Réglages » (groupe reglages) ------------------------------------
 * Plusieurs changements en une seule écriture (barre « Enregistrer » de la page : un seul
 * redémarrage), réglages importés d'un fichier, remise aux réglages d'usine. Même chemin que
 * st_settings_rewrite (copie gardée, contrôle de la configuration obtenue, secrets à part). */

typedef struct {
    const st_change *cs;
    size_t n;
    const st_settings_extra *xs;
    size_t nx;
} many_ctx;

static bool many_adds_receiver(const void *ctx)
{
    const many_ctx *m = ctx;
    for (size_t i = 0; i < m->n; ++i)
        if (m->cs[i].op == ST_CH_RECEIVER_ADD) return true;
    return false;
}

static bool many_sans_session(const void *ctx)
{
    const many_ctx *m = ctx;
    for (size_t i = 0; i < m->n; i++)
        if (m->cs[i].sans_session) return true;
    return false;
}

/* Ajoute les chemins et secrets de `b` à `a` (b vidé). */
static bool applied_merge(st_applied *a, st_applied *b)
{
    if (b->n) {
        char **r = realloc(a->rel, (a->n + b->n) * sizeof *r);
        if (!r) return false;
        a->rel = r;
        char **v = realloc(a->val, (a->n + b->n) * sizeof *v);
        if (!v) return false;
        a->val = v;
        for (size_t i = 0; i < b->n; i++) {
            a->rel[a->n] = b->rel[i];
            a->val[a->n] = b->val[i];
            a->n++;
        }
        free(b->rel);
        free(b->val);
        b->rel = b->val = nullptr;
        b->n = 0;
    }
    if (a->what.len) ge_ds_cat(&a->what, " ; ");
    ge_ds_catn(&a->what, b->what.s ? b->what.s : "", b->what.len);
    return !a->what.oom;
}

/* Entrée `index` de la chaîne `pipeline` (table), ou nullptr et *err. */
static st_te *extra_input(st_te_doc *doc, const st_settings_extra *x, ge_ds *err)
{
    st_te *t = pipeline_mut(doc, x->pipeline, err);
    if (!t) return nullptr;
    st_te *ins = aot_of(t, "input");
    if (!ins || x->index >= ins->n) {
        st_ds_printf(err, "chaîne %s : entrée %zu introuvable", x->pipeline, x->index);
        return nullptr;
    }
    return ins->el[x->index];
}

static int extra_apply(st_te_doc *doc, const st_settings_extra *x, st_applied *a, ge_ds *err)
{
    if (x->kind == ST_VX_STATION_ID_SET) {
        if (x->station_id > 4095) return ferr(err, "station_id au-delà de 4095");
        st_te *t = pipeline_mut(doc, x->pipeline, err);
        if (!t) return ret_err(err);
        st_te *st = st_te_get(t, "station");
        if (!st) {
            if (!st_te_insert(t, "station", st_te_table())) return -2;
            st = st_te_get(t, "station");
        }
        if (!st_te_is_table_like(st)) return ferr(err, "chaîne %s : [pipeline.station] illisible", x->pipeline);
        if (!ins_int(st, "station_id", (int64_t)x->station_id)) return -2;
        st_ds_printf(&a->what, "chaîne %s : identifiant de station RTCM %u", x->pipeline, (unsigned)x->station_id);
        return a->what.oom ? -2 : 0;
    }
    st_te *i = extra_input(doc, x, err);
    if (!i) return ret_err(err);
    bool serial = st_te_str_eq(st_te_get(i, "kind"), "serial"), tcp = st_te_str_eq(st_te_get(i, "kind"), "tcp");
    if (!serial && !tcp)
        return ferr(err, "chaîne %s : l'entrée %zu n'est ni un port série ni une adresse TCP", x->pipeline, x->index);
    if (x->device) {
        if (!ins_str(i, "kind", "serial") || !ins_str(i, "device", x->device)) return -2;
        st_te_remove(i, "address");
        if (!st_te_get(i, "baud") && !ins_int(i, "baud", 115200)) return -2;
        st_ds_printf(&a->what, "chaîne %s : récepteur sur le port série %s", x->pipeline, x->device);
    } else {
        if (!ins_str(i, "kind", "tcp") || !ins_str(i, "address", x->address)) return -2;
        st_te_remove(i, "device");
        st_te_remove(i, "baud");
        st_ds_printf(&a->what, "chaîne %s : récepteur à l'adresse TCP %s", x->pipeline, x->address);
    }
    return a->what.oom ? -2 : 0;
}

static int many_apply(st_te_doc *doc, const st_config *cur, st_applied *a, ge_ds *err, void *ctx)
{
    const many_ctx *m = ctx;
    for (size_t i = 0; i < m->n + m->nx; i++) {
        st_applied one = {0};
        int r = i < m->n ? apply_change(doc, &m->cs[i], cur, &one, err) : extra_apply(doc, &m->xs[i - m->n], &one, err);
        if (r == 0 && !applied_merge(a, &one)) r = -2;
        st_applied_free(&one);
        if (r) return r;
    }
    return 0;
}

void st_settings_extra_free(st_settings_extra *x)
{
    free(x->pipeline);
    free(x->device);
    free(x->address);
    *x = (st_settings_extra){0};
}

/* Texte non vide, sans caractère de contrôle, 1 à `max` octets ; copie dans *out. */
static bool extra_str(const sj *v, const char *k, size_t max, char **out)
{
    const char *s;
    size_t n;
    if (!sj_as_str(sj_get(v, k), &s, &n) || !n || n > max || !ge_utf8_valid(s, n)) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || s[i] == 0x7f) return false;
    *out = st_strndup(s, n);
    return *out != nullptr;
}

int st_settings_extra_from_json(const sj *v, st_settings_extra *x, ge_ds *err)
{
    *x = (st_settings_extra){0};
    const char *op;
    size_t on;
    if (!v || v->kind != SJ_OBJ || !sj_as_str(sj_get(v, "op"), &op, &on)) return 0;
    bool in = on == 9 && !memcmp(op, "input_set", 9), sid = on == 14 && !memcmp(op, "station_id_set", 14);
    if (!in && !sid) return 0;
    x->kind = in ? ST_VX_INPUT_SET : ST_VX_STATION_ID_SET;
    size_t known = 2;
    bool ok = extra_str(v, "pipeline", 64, &x->pipeline);
    if (ok && sid) {
        const sj *n = sj_get(v, "station_id");
        ok = n && n->kind == SJ_U64 && n->u <= 4095;
        if (ok) x->station_id = (uint16_t)n->u;
        known++;
    } else if (ok) {
        const sj *n = sj_get(v, "index");
        if (n) {
            known++;
            ok = n->kind == SJ_U64 && n->u < 64;
            if (ok) x->index = (size_t)n->u;
        }
        bool d = sj_get(v, "device") != nullptr, ad = sj_get(v, "address") != nullptr;
        ok = ok && d != ad && (d ? extra_str(v, "device", 255, &x->device) : extra_str(v, "address", 255, &x->address));
        known++;
    }
    ok = ok && v->o.n == known;
    if (!ok) {
        ge_ds_cat(err, sid ? "station_id_set : {\"pipeline\", \"station_id\" de 0 à 4095} attendus"
                           : "input_set : {\"pipeline\", \"index\" facultatif, \"device\" ou \"address\"} attendus");
        st_settings_extra_free(x);
        return -1;
    }
    return 1;
}

int st_settings_rewrite_many(const char *path, st_mode edition_mode, const st_change *cs, size_t n,
                             const st_settings_extra *xs, size_t nx, ge_ds *backup, ge_ds *what, ge_ds *err)
{
    return st_settings_preparer(path, edition_mode, true, cs, n, xs, nx, backup, what, err, nullptr);
}

int st_settings_preparer(const char *path, st_mode edition_mode, bool lot, const st_change *cs, size_t n,
                         const st_settings_extra *xs, size_t nx, ge_ds *backup, ge_ds *what, ge_ds *err,
                         st_preparation **suite)
{
    if (suite) *suite = nullptr;
    if (!lot) {
        if (n != 1 || nx) return -1;
        return rewrite_with(path, edition_mode, cs, nullptr, nullptr, backup, what, err, suite);
    }
    if (n + nx == 0 || n + nx > ST_SETTINGS_MANY_MAX) {
        st_ds_printf(err, "de 1 à %u changements à la fois", (unsigned)ST_SETTINGS_MANY_MAX);
        return ret_err(err);
    }
    for (size_t i = 0; i < nx; i++)
        if ((xs[i].kind == ST_VX_INPUT_SET && !xs[i].device == !xs[i].address) || !xs[i].pipeline) {
            ge_ds_cat(err, "changement propre à la page incomplet");
            return ret_err(err);
        }
    for (size_t i = 0; i < n; i++)
        if (cs[i].op == ST_CH_UI_PASSWORD_SET || cs[i].op == ST_CH_MODEL || cs[i].op == ST_CH_CONFIG_RESTORE) {
            ge_ds_cat(err, "ce changement se fait seul (mot de passe, modèle, retour à une copie)");
            return ret_err(err);
        }
    many_ctx m = {cs, n, xs, nx};
    return rewrite_with(path, edition_mode, nullptr, many_apply, &m, backup, what, err, suite);
}

typedef struct {
    const char *text;
    size_t n;
    const char *what;
} text_ctx;

/* Remplace le document par `text`. */
static int text_apply(st_te_doc *doc, const st_config *cur, st_applied *a, ge_ds *err, void *ctx)
{
    (void)cur;
    const text_ctx *t = ctx;
    st_te_doc nw = {0};
    int r = st_te_parse(t->text, t->n, &nw);
    if (r) {
        if (r < 0) return -2;
        ge_ds_cat(err, "fichier de réglages : TOML illisible");
        return ret_err(err);
    }
    st_te_doc_free(doc);
    *doc = nw;
    ge_ds_cat(&a->what, t->what);
    return a->what.oom ? -2 : 0;
}

/* Chaîne TOML entre guillemets (échappements de base). */
static void toml_quote(ge_ds *d, const char *s)
{
    ge_ds_ch(d, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\')
            st_ds_printf(d, "\\%c", *p);
        else if (*p < 0x20 || *p == 0x7f)
            st_ds_printf(d, "\\u%04x", *p);
        else
            ge_ds_ch(d, (char)*p);
    }
    ge_ds_ch(d, '"');
}

bool st_settings_factory_text(const st_config *cur, ge_ds *out, ge_ds *err)
{
    if (!cur->n_pipelines && !st_mode_herite()) {
        ge_ds_cat(err, "aucun récepteur à garder");
        return false;
    }
    const st_pipeline *p = cur->n_pipelines ? &cur->pipelines[0] : nullptr;
    const st_input *in = p && p->n_inputs ? &p->inputs[0] : nullptr;
    if (!in || (in->kind != ST_IN_SERIAL && in->kind != ST_IN_TCP) || (in->kind == ST_IN_SERIAL && !in->device) ||
        (in->kind == ST_IN_TCP && !in->address)) {
        ge_ds_cat(err, "remise à zéro impossible : le premier récepteur n'est ni sur un port série ni en TCP");
        return false;
    }
    ge_ds_cat(out, "# Réglages d'usine (remise à zéro depuis la page). Le premier récepteur est gardé.\n"
                   "version = 1\n\n[station]\nname = \"Ma base\"\n");
    if (cur->listen) {
        ge_ds_cat(out, "\n[api]\nlisten = ");
        toml_quote(out, cur->listen);
        ge_ds_ch(out, '\n');
    }
    ge_ds_cat(out, "\n[[pipeline]]\nid = ");
    toml_quote(out, p->id ? p->id : "base");
    ge_ds_cat(out, "\n\n[[pipeline.input]]\n");
    if (in->kind == ST_IN_SERIAL) {
        ge_ds_cat(out, "kind = \"serial\"\ndevice = ");
        toml_quote(out, in->device);
        st_ds_printf(out, "\nbaud = %u\n", (unsigned)(in->baud ? in->baud : 115200));
    } else {
        ge_ds_cat(out, "kind = \"tcp\"\naddress = ");
        toml_quote(out, in->address);
        ge_ds_ch(out, '\n');
    }
    return !out->oom;
}

int st_settings_rewrite_factory(const char *path, st_mode edition_mode, const st_config *cur, ge_ds *backup,
                                ge_ds *what, ge_ds *err)
{
    ge_ds text = {0};
    if (!st_settings_factory_text(cur, &text, err)) {
        ge_ds_free(&text);
        return ret_err(err);
    }
    text_ctx t = {text.s, text.len, "remise aux réglages d'usine (premier récepteur gardé)"};
    int r = rewrite_with(path, edition_mode, nullptr, text_apply, &t, backup, what, err, nullptr);
    ge_ds_free(&text);
    return r;
}
