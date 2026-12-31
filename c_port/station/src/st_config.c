/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/config.rs (voir st_config.h) : lecture serde depuis l'arbre TOML. */
#include "station/st_config.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../../engine/src/ge_json.h"
#include "gnss_codec/gc_geo.h"
#include "st_util.h"

/* ---- Valeurs élémentaires ---------------------------------------------------------------- */
/* `content` : désérialisation à travers `Content` de serde (enums à étiquette interne, untagged) :
 * entiers i64 ou u64 seulement. Sinon (toml direct) : i64, u64, i128 ou u128. */
static bool rd_str(const st_tv *v, char **out)
{
    if (!v || v->kind != ST_TV_STR) return false;
    free(*out);
    *out = st_strndup(v->s, v->sn);
    return *out != nullptr;
}
static bool rd_bool(const st_tv *v, bool *out)
{
    if (!v || v->kind != ST_TV_BOOL) return false;
    *out = v->b;
    return true;
}
static bool int_ok(const st_tv *v, bool content)
{
    if (!v || v->kind != ST_TV_INT || v->big) return false;
    if (!content) {
        return v->neg ? st_u128_cmp(v->mag, st_u128_pow2(127)) <= 0 : true;
    }
    int64_t i;
    uint64_t u;
    return st_tv_as_i64(v, &i) || st_tv_as_u64(v, &u);
}
static bool rd_uint(const st_tv *v, bool content, uint64_t max, uint64_t *out)
{
    if (!int_ok(v, content)) return false;
    if (v->neg) {
        if (v->mag.hi || v->mag.lo) return false;
        *out = 0;
        return true;
    }
    if (st_u128_cmp(v->mag, st_u128_of(max)) > 0) return false;
    *out = v->mag.lo;
    return true;
}
/* f64 de serde : flottant, ou entier i64/u64 (`as f64`) ; pas d'i128/u128 (visite refusée). */
static bool rd_f64(const st_tv *v, bool content, double *out)
{
    (void)content;
    if (!v) return false;
    if (v->kind == ST_TV_INT && !int_ok(v, true)) return false;
    return st_tv_as_f64(v, out);
}
static bool rd_u16v(const st_tv *v, bool content, uint16_t **out, size_t *n)
{
    if (!v || v->kind != ST_TV_ARR) return false;
    uint16_t *a = malloc((v->n + 1) * sizeof *a);
    if (!a) return false;
    for (size_t k = 0; k < v->n; k++) {
        uint64_t u;
        if (!rd_uint(v->items[k], content, UINT16_MAX, &u)) {
            free(a);
            return false;
        }
        a[k] = (uint16_t)u;
    }
    free(*out);
    *out = a;
    *n = v->n;
    return true;
}
static bool rd_f3(const st_tv *v, bool content, double out[3])
{
    if (!v || v->kind != ST_TV_ARR || v->n != 3) return false;
    for (int k = 0; k < 3; k++)
        if (!rd_f64(v->items[k], content, &out[k])) return false;
    return true;
}
static bool rd_strv(const st_tv *v, char ***out, size_t *n)
{
    if (!v || v->kind != ST_TV_ARR) return false;
    char **a = calloc(v->n + 1, sizeof *a);
    if (!a) return false;
    for (size_t k = 0; k < v->n; k++)
        if (!rd_str(v->items[k], &a[k])) {
            for (size_t j = 0; j <= k; j++) free(a[j]);
            free(a);
            return false;
        }
    *out = a;
    *n = v->n;
    return true;
}
static bool rd_enum(const st_tv *v, const char *const *names, int nn, int *out)
{
    if (!v || v->kind != ST_TV_STR) return false;
    for (int k = 0; k < nn; k++)
        if (strlen(names[k]) == v->sn && memcmp(names[k], v->s, v->sn) == 0) {
            *out = k;
            return true;
        }
    return false;
}

/* ---- Structures (serde derive) ----------------------------------------------------------- */
typedef bool (*field_fn)(void *obj, const st_tv *v, bool content);
typedef struct {
    const char *name;
    field_fn fn;
    bool required;
} fdef;

/* Table (clés connues, deny_unknown_fields ; `flat` : clés d'un champ aplati) ou séquence
 * (champs dans l'ordre, défauts en fin, refusée si `flat`). */
static bool rd_struct(const st_tv *v, const fdef *f, size_t nf, void *obj, bool content, const fdef *flat,
                      size_t nflat, const char *skip_key)
{
    if (!v) return false;
    if (v->kind == ST_TV_TAB) {
        bool seen[40] = {false};
        for (size_t k = 0; k < v->nk; k++) {
            const char *key = v->kv[k].k;
            size_t kn = v->kv[k].kn;
            if (skip_key && strlen(skip_key) == kn && memcmp(key, skip_key, kn) == 0) continue;
            bool done = false;
            for (size_t j = 0; j < nf && !done; j++)
                if (strlen(f[j].name) == kn && memcmp(f[j].name, key, kn) == 0) {
                    if (!f[j].fn(obj, v->kv[k].v, content)) return false;
                    seen[j] = true;
                    done = true;
                }
            for (size_t j = 0; j < nflat && !done; j++)
                if (strlen(flat[j].name) == kn && memcmp(flat[j].name, key, kn) == 0) {
                    /* champ aplati : lu à travers Content */
                    if (!flat[j].fn(obj, v->kv[k].v, true)) return false;
                    done = true;
                }
            if (!done) return false; /* unknown field */
        }
        for (size_t j = 0; j < nf; j++)
            if (f[j].required && !seen[j]) return false;
        return true;
    }
    if (v->kind == ST_TV_ARR && !nflat) {
        if (v->n > nf) return false;
        for (size_t j = 0; j < nf; j++) {
            if (j < v->n) {
                if (!f[j].fn(obj, v->items[j], content)) return false;
            } else if (f[j].required) {
                return false;
            }
        }
        return true;
    }
    return false;
}

#define OBJ(T) T *o = obj
/* Champs génériques par décalage : écrits à la main pour chaque structure. */

/* Secret */
static bool f_pw_file(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_secret); return rd_str(v, &o->password_file); }
static bool f_pw_env(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_secret); return rd_str(v, &o->password_env); }

/* Les champs aplatis portent sur le Secret contenu : enveloppes. */
static bool fi_pw_file(void *obj, const st_tv *v, bool c) { return f_pw_file(&((st_input *)obj)->secret, v, c); }
static bool fi_pw_env(void *obj, const st_tv *v, bool c) { return f_pw_env(&((st_input *)obj)->secret, v, c); }
static const fdef IN_SECRET_F[] = {{"password_file", fi_pw_file, false}, {"password_env", fi_pw_env, false}};
static bool fo_pw_file(void *obj, const st_tv *v, bool c) { return f_pw_file(&((st_output *)obj)->secret, v, c); }
static bool fo_pw_env(void *obj, const st_tv *v, bool c) { return f_pw_env(&((st_output *)obj)->secret, v, c); }
static const fdef OUT_SECRET_F[] = {{"password_file", fo_pw_file, false}, {"password_env", fo_pw_env, false}};

/* ---- Input ------------------------------------------------------------------------------- */
static const char *const ROLES[] = {"receiver", "ephemeris"};
static bool fi_device(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->device); }
static bool fi_baud(void *obj, const st_tv *v, bool c)
{
    OBJ(st_input);
    uint64_t u;
    if (!rd_uint(v, c, UINT32_MAX, &u)) return false;
    o->baud = (uint32_t)u;
    return true;
}
static bool fi_role(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_input);
    int k;
    if (!rd_enum(v, ROLES, 2, &k)) return false;
    o->role = (st_input_role)k;
    return true;
}
static bool fi_address(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->address); }
static bool fi_path(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->path); }
static bool fi_realtime(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_bool(v, &o->realtime); }
static bool fi_repeat(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_bool(v, &o->repeat); }
static bool fi_host(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->host); }
static bool fi_port(void *obj, const st_tv *v, bool c)
{
    OBJ(st_input);
    uint64_t u;
    if (!rd_uint(v, c, UINT16_MAX, &u)) return false;
    o->port = (uint16_t)u;
    return true;
}
static bool fi_mount(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->mountpoint); }
static bool fi_user(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->user); }
static bool fi_tls(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_bool(v, &o->tls); }
static bool fi_ca(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->ca_file); }
static bool fi_id(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_input); return rd_str(v, &o->id); }

static const fdef IN_SERIAL[] = {{"device", fi_device, true}, {"baud", fi_baud, false}, {"role", fi_role, false}};
static const fdef IN_TCP[] = {{"address", fi_address, true}, {"role", fi_role, false}};
static const fdef IN_FILE[] = {{"path", fi_path, true}, {"realtime", fi_realtime, false}, {"repeat", fi_repeat, false}, {"role", fi_role, false}};
static const fdef IN_NTRIP[] = {{"host", fi_host, true},  {"port", fi_port, false}, {"mountpoint", fi_mount, true},
                                {"user", fi_user, false}, {"tls", fi_tls, false},   {"ca_file", fi_ca, false},
                                {"role", fi_role, false}};
static const fdef IN_CHAIN[] = {{"id", fi_id, true}};

#define NB(a) (sizeof(a) / sizeof((a)[0]))

static void input_free(st_input *i)
{
    free(i->device);
    free(i->address);
    free(i->path);
    free(i->host);
    free(i->mountpoint);
    free(i->user);
    free(i->secret.password_file);
    free(i->secret.password_env);
    free(i->ca_file);
    free(i->id);
    memset(i, 0, sizeof *i);
}

static const char *const IN_KINDS[] = {"serial", "tcp", "file", "ntrip", "chain"};

/* Enum à étiquette interne `kind` (lu à travers Content). */
static bool rd_input(const st_tv *v, st_input *in)
{
    memset(in, 0, sizeof *in);
    in->baud = 115200;
    in->realtime = in->repeat = true;
    in->port = 2101;
    const st_tv *tag;
    const st_tv *body = v;
    st_tv seq = {0};
    if (v && v->kind == ST_TV_TAB) {
        tag = st_tv_get(v, "kind");
        if (!tag) return false;
    } else if (v && v->kind == ST_TV_ARR && v->n >= 1) {
        tag = v->items[0];
        seq.kind = ST_TV_ARR;
        seq.items = v->items + 1;
        seq.n = v->n - 1;
        body = &seq;
    } else {
        return false;
    }
    int k;
    if (!rd_enum(tag, IN_KINDS, 5, &k)) return false;
    in->kind = (st_input_kind)k;
    bool ok;
    switch (in->kind) {
    case ST_IN_SERIAL: ok = rd_struct(body, IN_SERIAL, NB(IN_SERIAL), in, true, nullptr, 0, "kind"); break;
    case ST_IN_TCP: ok = rd_struct(body, IN_TCP, NB(IN_TCP), in, true, nullptr, 0, "kind"); break;
    case ST_IN_FILE: ok = rd_struct(body, IN_FILE, NB(IN_FILE), in, true, nullptr, 0, "kind"); break;
    case ST_IN_NTRIP: ok = rd_struct(body, IN_NTRIP, NB(IN_NTRIP), in, true, IN_SECRET_F, 2, "kind"); break;
    default: ok = rd_struct(body, IN_CHAIN, NB(IN_CHAIN), in, true, nullptr, 0, "kind"); break;
    }
    if (!ok) input_free(in);
    return ok;
}

/* ---- Output ------------------------------------------------------------------------------ */
static const char *const ANTS[] = {"declared", "null"};
static const char *const PERIODS[] = {"hourly", "daily"};
static bool fo_enabled(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_bool(v, &o->enabled); }
static bool fo_host(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->host); }
static bool fo_port(void *obj, const st_tv *v, bool c)
{
    OBJ(st_output);
    uint64_t u;
    if (!rd_uint(v, c, UINT16_MAX, &u)) return false;
    o->port = (uint16_t)u;
    return true;
}
static bool fo_mount(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->mountpoint); }
static bool fo_version(void *obj, const st_tv *v, bool c)
{
    OBJ(st_output);
    uint64_t u;
    if (!rd_uint(v, c, UINT8_MAX, &u)) return false;
    o->version = (uint8_t)u;
    return true;
}
static bool fo_user(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->user); }
static bool fo_name(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->name); }
static bool fo_drop(void *obj, const st_tv *v, bool c) { OBJ(st_output); return rd_u16v(v, c, &o->drop_types, &o->n_drop); }
static bool fo_keep(void *obj, const st_tv *v, bool c) { OBJ(st_output); return rd_u16v(v, c, &o->keep_types, &o->n_keep); }
const char *const st_msm_profiles[ST_MSM_PROFILES] = {"original", "msm4", "1hz", "msm4_1hz"};
static bool fo_msm(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_output);
    int index;
    if (!rd_enum(v, st_msm_profiles, ST_MSM_PROFILES, &index)) return false;
    o->msm_profile = (unsigned)index;
    return true;
}
static bool fo_antenna(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_output);
    int k;
    if (!rd_enum(v, ANTS, 2, &k)) return false;
    o->antenna = (st_antenna_profile)k;
    return true;
}
static bool fo_rover(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_output);
    return rd_bool(v, &o->rover_check);
}
static bool fo_tls(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_bool(v, &o->tls); }
static bool fo_ca(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->ca_file); }
static bool fo_auto_description(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_output);
    return rd_bool(v, &o->auto_description);
}
static bool fo_listen(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->listen); }
static bool fo_maxc(void *obj, const st_tv *v, bool c) { OBJ(st_output); return rd_uint(v, c, UINT64_MAX, &o->max_clients); }
static bool fo_device(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->device); }
static bool fo_baud(void *obj, const st_tv *v, bool c)
{
    OBJ(st_output);
    uint64_t u;
    if (!rd_uint(v, c, UINT32_MAX, &u)) return false;
    o->baud = (uint32_t)u;
    return true;
}
static bool fo_dir(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->dir); }
static bool fo_keepd(void *obj, const st_tv *v, bool c)
{
    OBJ(st_output);
    uint64_t u;
    if (!rd_uint(v, c, UINT32_MAX, &u)) return false;
    o->keep_days = (uint32_t)u;
    return true;
}
static bool fo_rver(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->rinex_version); }
static bool fo_period(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_output);
    int k;
    if (!rd_enum(v, PERIODS, 2, &k)) return false;
    o->period = (st_rinex_period)k;
    return true;
}
static bool fo_interval(void *obj, const st_tv *v, bool c) { OBJ(st_output); return rd_f64(v, c, &o->interval_s); }
static bool fo_gzip(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_bool(v, &o->gzip); }
static bool fo_hatanaka(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_bool(v, &o->hatanaka); }
static bool fo_marker(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->marker); }
static bool fo_push(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_output); return rd_str(v, &o->push); }

static const fdef OUT_NTRIP[] = {{"enabled", fo_enabled, false}, {"host", fo_host, true},      {"port", fo_port, false},
                                 {"rover_check", fo_rover, false},
                                 {"mountpoint", fo_mount, true},   {"version", fo_version, false}, {"user", fo_user, false},
                                 {"name", fo_name, false},         {"drop_types", fo_drop, false}, {"keep_types", fo_keep, false},
                                 {"msm", fo_msm, false},
                                 {"antenna", fo_antenna, false},   {"tls", fo_tls, false},         {"ca_file", fo_ca, false}};
static const fdef OUT_CASTER[] = {{"enabled", fo_enabled, false}, {"listen", fo_listen, true}, {"mountpoint", fo_mount, true},
                                  {"auto_description", fo_auto_description, false},
                                  {"msm", fo_msm, false},
                                  {"user", fo_user, false},       {"max_clients", fo_maxc, false}};
static const fdef OUT_SERIAL[] = {{"enabled", fo_enabled, false}, {"device", fo_device, true}, {"baud", fo_baud, false}};
static const fdef OUT_TCP[] = {{"enabled", fo_enabled, false}, {"listen", fo_listen, true}, {"max_clients", fo_maxc, false}};
static const fdef OUT_FILE[] = {{"enabled", fo_enabled, false}, {"dir", fo_dir, true}, {"keep_days", fo_keepd, false}};
static const fdef OUT_RINEX[] = {{"enabled", fo_enabled, false},   {"dir", fo_dir, true},          {"version", fo_rver, false},
                                 {"period", fo_period, false},     {"interval_s", fo_interval, false}, {"keep_days", fo_keepd, false},
                                 {"gzip", fo_gzip, false},         {"hatanaka", fo_hatanaka, false}, {"marker", fo_marker, false},
                                 {"push", fo_push, false}};

static void output_free(st_output *o)
{
    free(o->host);
    free(o->mountpoint);
    free(o->user);
    free(o->secret.password_file);
    free(o->secret.password_env);
    free(o->name);
    free(o->drop_types);
    free(o->keep_types);
    free(o->ca_file);
    free(o->listen);
    free(o->device);
    free(o->dir);
    free(o->rinex_version);
    free(o->marker);
    free(o->push);
    memset(o, 0, sizeof *o);
}

static const char *const OUT_KINDS[] = {"ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex"};

static bool rd_output(const st_tv *v, st_output *o)
{
    memset(o, 0, sizeof *o);
    o->enabled = true;
    o->port = 2101;
    o->version = 2;
    o->max_clients = 8;
    o->baud = 115200;
    o->keep_days = 30;
    o->interval_s = 1.0;
    o->gzip = true;
    const st_tv *tag;
    const st_tv *body = v;
    st_tv seq = {0};
    if (v && v->kind == ST_TV_TAB) {
        tag = st_tv_get(v, "kind");
        if (!tag) return false;
    } else if (v && v->kind == ST_TV_ARR && v->n >= 1) {
        tag = v->items[0];
        seq.kind = ST_TV_ARR;
        seq.items = v->items + 1;
        seq.n = v->n - 1;
        body = &seq;
    } else {
        return false;
    }
    int k;
    if (!rd_enum(tag, OUT_KINDS, 6, &k)) return false;
    o->kind = (st_output_kind)k;
    if (o->kind == ST_OUT_RINEX) o->rinex_version = st_strdup("4.02");
    bool ok;
    switch (o->kind) {
    case ST_OUT_NTRIP: ok = rd_struct(body, OUT_NTRIP, NB(OUT_NTRIP), o, true, OUT_SECRET_F, 2, "kind"); break;
    case ST_OUT_NTRIP_CASTER: ok = rd_struct(body, OUT_CASTER, NB(OUT_CASTER), o, true, OUT_SECRET_F, 2, "kind"); break;
    case ST_OUT_SERIAL: ok = rd_struct(body, OUT_SERIAL, NB(OUT_SERIAL), o, true, nullptr, 0, "kind"); break;
    case ST_OUT_TCP_SERVER: ok = rd_struct(body, OUT_TCP, NB(OUT_TCP), o, true, nullptr, 0, "kind"); break;
    case ST_OUT_FILE: ok = rd_struct(body, OUT_FILE, NB(OUT_FILE), o, true, nullptr, 0, "kind"); break;
    default: ok = rd_struct(body, OUT_RINEX, NB(OUT_RINEX), o, true, nullptr, 0, "kind"); break;
    }
    if (!ok) output_free(o);
    return ok;
}

/* ---- StationRewrite ---------------------------------------------------------------------- */
static bool fs_sid(void *obj, const st_tv *v, bool c)
{
    OBJ(st_station_rewrite);
    uint64_t u;
    if (!rd_uint(v, c, UINT16_MAX, &u)) return false;
    o->station_id = (uint16_t)u;
    return true;
}
static bool fs_ecef(void *obj, const st_tv *v, bool c) { OBJ(st_station_rewrite); return (o->has_ecef = rd_f3(v, c, o->ecef)); }
static bool fs_llh(void *obj, const st_tv *v, bool c) { OBJ(st_station_rewrite); return (o->has_llh = rd_f3(v, c, o->llh)); }
static bool fs_frame(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->frame); }
static bool fs_origin(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->origin); }
static bool fs_height(void *obj, const st_tv *v, bool c)
{
    OBJ(st_station_rewrite);
    return (o->has_antenna_height = rd_f64(v, c, &o->antenna_height_m));
}
static bool fs_ant(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->antenna); }
static bool fs_ants(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->antenna_serial); }
static bool fs_rcv(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->receiver); }
static bool fs_fw(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->firmware); }
static bool fs_rcvs(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->receiver_serial); }
static bool fs_inject(void *obj, const st_tv *v, bool c) { OBJ(st_station_rewrite); return rd_uint(v, c, UINT64_MAX, &o->inject_every_s); }
static bool fs_glo(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_station_rewrite);
    static const char *const G[] = {"aligned"};
    int k;
    return (o->glonass_aligned = rd_enum(v, G, 1, &k));
}
static bool fs_pco(void *obj, const st_tv *v, bool c) { OBJ(st_station_rewrite); return (o->has_pco = rd_f3(v, c, o->antenna_pco_l1_neu_mm)); }
static bool fs_group(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_station_rewrite); return rd_str(v, &o->antenna_group); }
static const fdef STATION_F[] = {{"station_id", fs_sid, false},     {"ecef", fs_ecef, false},        {"llh", fs_llh, false},
                                 {"frame", fs_frame, false},        {"origin", fs_origin, false},    {"antenna_height_m", fs_height, false},
                                 {"antenna", fs_ant, false},        {"antenna_serial", fs_ants, false}, {"receiver", fs_rcv, false},
                                 {"firmware", fs_fw, false},        {"receiver_serial", fs_rcvs, false}, {"inject_every_s", fs_inject, false},
                                 {"glonass_biases", fs_glo, false}, {"antenna_pco_l1_neu_mm", fs_pco, false}, {"antenna_group", fs_group, false}};

static void station_free(st_station_rewrite *s)
{
    free(s->frame);
    free(s->origin);
    free(s->antenna);
    free(s->antenna_serial);
    free(s->receiver);
    free(s->firmware);
    free(s->receiver_serial);
    free(s->antenna_group);
    memset(s, 0, sizeof *s);
}

/* ---- Pipeline ---------------------------------------------------------------------------- */
typedef struct {
    uint16_t **d, **k;
    size_t *nd, *nk;
} filter_ref;
static bool ff_drop(void *obj, const st_tv *v, bool c) { filter_ref *f = obj; return rd_u16v(v, c, f->d, f->nd); }
static bool ff_keep(void *obj, const st_tv *v, bool c) { filter_ref *f = obj; return rd_u16v(v, c, f->k, f->nk); }
static const fdef FILTER_F[] = {{"drop_types", ff_drop, false}, {"keep_types", ff_keep, false}};

static bool fm_ref(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_pipeline); return rd_str(v, &o->monitor_reference); }
static const fdef MONITOR_F[] = {{"reference", fm_ref, true}};
static bool fc_from(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_pipeline);
    for (size_t k = 0; k < o->n_complete_from; k++) free(o->complete_from[k]);
    free(o->complete_from);
    o->complete_from = nullptr;
    o->n_complete_from = 0;
    return rd_strv(v, &o->complete_from, &o->n_complete_from);
}
static const fdef COMPLETE_F[] = {{"from", fc_from, true}};

static bool fp_id(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_pipeline); return rd_str(v, &o->id); }
static bool fp_enabled(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_pipeline); return rd_bool(v, &o->enabled); }
static bool fp_input(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_pipeline);
    if (!v || v->kind != ST_TV_ARR) return false;
    for (size_t k = 0; k < o->n_inputs; k++) input_free(&o->inputs[k]);
    free(o->inputs);
    o->inputs = calloc(v->n + 1, sizeof *o->inputs);
    o->n_inputs = 0;
    if (!o->inputs) return false;
    for (size_t k = 0; k < v->n; k++) {
        if (!rd_input(v->items[k], &o->inputs[k])) return false;
        o->n_inputs++;
    }
    return true;
}
static bool fp_failover(void *obj, const st_tv *v, bool c) { OBJ(st_pipeline); return rd_uint(v, c, UINT64_MAX, &o->failover_after_s); }
static bool fp_station(void *obj, const st_tv *v, bool c)
{
    OBJ(st_pipeline);
    station_free(&o->station);
    o->station.inject_every_s = 10;
    o->has_station = true;
    return rd_struct(v, STATION_F, NB(STATION_F), &o->station, c, nullptr, 0, nullptr);
}
static bool fp_filter(void *obj, const st_tv *v, bool c)
{
    OBJ(st_pipeline);
    filter_ref f = {&o->drop_types, &o->keep_types, &o->n_drop, &o->n_keep};
    return rd_struct(v, FILTER_F, NB(FILTER_F), &f, c, nullptr, 0, nullptr);
}
static bool fp_output(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_pipeline);
    if (!v || v->kind != ST_TV_ARR) return false;
    for (size_t k = 0; k < o->n_outputs; k++) output_free(&o->outputs[k]);
    free(o->outputs);
    o->outputs = calloc(v->n + 1, sizeof *o->outputs);
    o->n_outputs = 0;
    if (!o->outputs) return false;
    for (size_t k = 0; k < v->n; k++) {
        if (!rd_output(v->items[k], &o->outputs[k])) return false;
        o->n_outputs++;
    }
    return true;
}
static bool fp_complete(void *obj, const st_tv *v, bool c)
{
    OBJ(st_pipeline);
    o->has_complete = true;
    return rd_struct(v, COMPLETE_F, NB(COMPLETE_F), o, c, nullptr, 0, nullptr);
}
static bool fp_monitor(void *obj, const st_tv *v, bool c)
{
    OBJ(st_pipeline);
    o->has_monitor = true;
    return rd_struct(v, MONITOR_F, NB(MONITOR_F), o, c, nullptr, 0, nullptr);
}
static const fdef PIPE_F[] = {{"id", fp_id, true},           {"enabled", fp_enabled, false}, {"input", fp_input, true},
                              {"failover_after_s", fp_failover, false}, {"station", fp_station, false}, {"filter", fp_filter, false},
                              {"output", fp_output, false},   {"complete", fp_complete, false}, {"monitor", fp_monitor, false}};

static void pipe_free(st_pipeline *p)
{
    free(p->id);
    for (size_t k = 0; k < p->n_inputs; k++) input_free(&p->inputs[k]);
    free(p->inputs);
    station_free(&p->station);
    free(p->drop_types);
    free(p->keep_types);
    for (size_t k = 0; k < p->n_outputs; k++) output_free(&p->outputs[k]);
    free(p->outputs);
    for (size_t k = 0; k < p->n_complete_from; k++) free(p->complete_from[k]);
    free(p->complete_from);
    free(p->monitor_reference);
    memset(p, 0, sizeof *p);
}

static bool rd_pipeline(const st_tv *v, st_pipeline *p)
{
    memset(p, 0, sizeof *p);
    p->enabled = true;
    p->failover_after_s = 10;
    bool ok = rd_struct(v, PIPE_F, NB(PIPE_F), p, false, nullptr, 0, nullptr);
    if (!ok) pipe_free(p);
    return ok;
}

/* ---- HubConfig (à travers Content : `[hub]` ou `[[hub]]`, untagged) --------------------- */
#define HSTR(fname, field)                                                                                   \
    static bool fname(void *obj, const st_tv *v, bool c)                                                     \
    {                                                                                                        \
        (void)c;                                                                                             \
        OBJ(st_hub_config);                                                                                  \
        return rd_str(v, &o->field);                                                                         \
    }
#define HBOOL(fname, field)                                                                                  \
    static bool fname(void *obj, const st_tv *v, bool c)                                                     \
    {                                                                                                        \
        (void)c;                                                                                             \
        OBJ(st_hub_config);                                                                                  \
        return rd_bool(v, &o->field);                                                                        \
    }
HSTR(fh_url, url)
HSTR(fh_ca, ca_file)
HSTR(fh_token, token_file)
HSTR(fh_pipe, pipeline)
HBOOL(fh_tele, telemetry)
HBOOL(fh_events, events)
HBOOL(fh_reports, reports)
HBOOL(fh_meta, metadata)
HBOOL(fh_update, update)
static bool fh_uptime(void *obj, const st_tv *v, bool c) { OBJ(st_hub_config); return rd_uint(v, c, UINT64_MAX, &o->update_min_uptime_s); }
HSTR(fh_key, update_signing_key)
HSTR(fh_hist, update_key_history)
HBOOL(fh_rupd, receiver_updates)
HSTR(fh_rtarget, receiver_target)
static bool fh_rbaud(void *obj, const st_tv *v, bool c)
{
    OBJ(st_hub_config);
    uint64_t u;
    if (!rd_uint(v, c, UINT32_MAX, &u)) return false;
    o->has_receiver_baud = true;
    o->receiver_baud = (uint32_t)u;
    return true;
}
static const fdef HUB_F[] = {{"url", fh_url, true},           {"ca_file", fh_ca, false},       {"token_file", fh_token, true},
                             {"pipeline", fh_pipe, false},    {"telemetry", fh_tele, false},   {"events", fh_events, false},
                             {"reports", fh_reports, false},  {"metadata", fh_meta, false},    {"update", fh_update, false},
                             {"update_min_uptime_s", fh_uptime, false}, {"update_signing_key", fh_key, false},
                             {"update_key_history", fh_hist, false}, {"receiver_updates", fh_rupd, false},
                             {"receiver_target", fh_rtarget, false}, {"receiver_baud", fh_rbaud, false}};

static void hub_free(st_hub_config *h)
{
    free(h->url);
    free(h->ca_file);
    free(h->token_file);
    free(h->pipeline);
    free(h->update_signing_key);
    free(h->update_key_history);
    free(h->receiver_target);
    memset(h, 0, sizeof *h);
}

static bool rd_hub1(const st_tv *v, st_hub_config *h)
{
    memset(h, 0, sizeof *h);
    h->events = h->reports = h->metadata = h->update = true;
    h->update_min_uptime_s = 300;
    bool ok = rd_struct(v, HUB_F, NB(HUB_F), h, true, nullptr, 0, nullptr);
    if (!ok) hub_free(h);
    return ok;
}

static bool rd_hub(const st_tv *v, st_config *c)
{
    /* untagged : One(Box<HubConfig>) puis Many(Vec<HubConfig>) */
    st_hub_config one;
    if (rd_hub1(v, &one)) {
        c->hub = malloc(sizeof *c->hub);
        if (!c->hub) {
            hub_free(&one);
            return false;
        }
        c->hub[0] = one;
        c->n_hub = 1;
        return true;
    }
    if (!v || v->kind != ST_TV_ARR) return false;
    c->hub = calloc(v->n + 1, sizeof *c->hub);
    if (!c->hub) return false;
    for (size_t k = 0; k < v->n; k++) {
        if (!rd_hub1(v->items[k], &c->hub[k])) {
            for (size_t j = 0; j < k; j++) hub_free(&c->hub[j]);
            free(c->hub);
            c->hub = nullptr;
            return false;
        }
    }
    c->n_hub = v->n;
    return true;
}

/* ---- Backup / Notify / Snmp -------------------------------------------------------------- */
static bool fb_dir(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_backup_config); return rd_str(v, &o->dir); }
static bool fb_remote(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_backup_config); return rd_str(v, &o->remote); }
static bool fb_recip(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_backup_config);
    for (size_t k = 0; k < o->n_recipients; k++) free(o->recipients[k]);
    free(o->recipients);
    o->recipients = nullptr;
    o->n_recipients = 0;
    return rd_strv(v, &o->recipients, &o->n_recipients);
}
static bool fb_every(void *obj, const st_tv *v, bool c)
{
    OBJ(st_backup_config);
    uint64_t u;
    if (!rd_uint(v, c, UINT32_MAX, &u)) return false;
    o->every_h = (uint32_t)u;
    return true;
}
static bool fb_keep(void *obj, const st_tv *v, bool c) { OBJ(st_backup_config); return rd_uint(v, c, UINT64_MAX, &o->keep); }
static const fdef BACKUP_F[] = {{"dir", fb_dir, false}, {"remote", fb_remote, false}, {"recipients", fb_recip, true},
                                {"every_h", fb_every, false}, {"keep", fb_keep, false}};

#define NSTR(fname, field)                                                                                   \
    static bool fname(void *obj, const st_tv *v, bool c)                                                     \
    {                                                                                                        \
        (void)c;                                                                                             \
        OBJ(st_notify_config);                                                                               \
        return rd_str(v, &o->field);                                                                         \
    }
NSTR(fn_ntfy, ntfy)
NSTR(fn_ntfyt, ntfy_token_file)
NSTR(fn_wh, webhook)
NSTR(fn_wht, webhook_token_file)
NSTR(fn_tgid, telegram_chat_id)
NSTR(fn_tgt, telegram_token_file)
NSTR(fn_eto, email_to)
NSTR(fn_esmtp, email_smtp)
NSTR(fn_euser, email_user)
NSTR(fn_epw, email_password_file)
NSTR(fn_efrom, email_from)
NSTR(fn_min, min_level)
static bool fn_quiet(void *obj, const st_tv *v, bool c) { OBJ(st_notify_config); return rd_uint(v, c, UINT64_MAX, &o->quiet_s); }
static bool fn_resolved(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_notify_config); return rd_bool(v, &o->resolved); }
static const fdef NOTIFY_F[] = {{"ntfy", fn_ntfy, false},         {"ntfy_token_file", fn_ntfyt, false}, {"webhook", fn_wh, false},
                                {"webhook_token_file", fn_wht, false}, {"telegram_chat_id", fn_tgid, false},
                                {"telegram_token_file", fn_tgt, false}, {"email_to", fn_eto, false}, {"email_smtp", fn_esmtp, false},
                                {"email_user", fn_euser, false}, {"email_password_file", fn_epw, false},
                                {"email_from", fn_efrom, false}, {"min_level", fn_min, false}, {"quiet_s", fn_quiet, false},
                                {"resolved", fn_resolved, false}};

#define SSTR(fname, field)                                                                                   \
    static bool fname(void *obj, const st_tv *v, bool c)                                                     \
    {                                                                                                        \
        (void)c;                                                                                             \
        OBJ(st_snmp_config);                                                                                 \
        return rd_str(v, &o->field);                                                                         \
    }
SSTR(fs_listen, listen)
SSTR(fs_cfile, community_file)
SSTR(fs_cenv, community_env)
SSTR(fs_root, root_oid)
static bool fs_rate(void *obj, const st_tv *v, bool c)
{
    OBJ(st_snmp_config);
    uint64_t u;
    if (!rd_uint(v, c, UINT32_MAX, &u)) return false;
    o->max_rate = (uint32_t)u;
    return true;
}
static const fdef SNMP_F[] = {{"listen", fs_listen, false}, {"community_file", fs_cfile, false}, {"community_env", fs_cenv, false},
                              {"root_oid", fs_root, false}, {"max_rate", fs_rate, false}};

/* ---- Config ------------------------------------------------------------------------------ */
static bool fx_name(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_str(v, &o->name); }
static bool fx_tag(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_str(v, &o->tagline); }
static bool fx_auto(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_config);
    return (o->has_auto_receivers = rd_bool(v, &o->auto_receivers));
}
static bool fx_key(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_str(v, &o->update_signing_key); }
static const fdef STATIONINFO_F[] = {{"name", fx_name, false}, {"tagline", fx_tag, false}, {"auto_receivers", fx_auto, false},
                                     {"update_signing_key", fx_key, false}};
static bool fa_listen(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_str(v, &o->listen); }
static bool fa_user(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_str(v, &o->api_user); }
static bool fa_pw(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_str(v, &o->api_password_file); }
static bool fa_admin(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_bool(v, &o->admin_without_code); }
static bool fa_local(void *obj, const st_tv *v, bool c) { (void)c; OBJ(st_config); return rd_bool(v, &o->local_without_code); }
static const fdef API_F[] = {{"listen", fa_listen, false}, {"user", fa_user, false}, {"password_file", fa_pw, false},
                             {"admin_without_code", fa_admin, false}, {"local_without_code", fa_local, false}};

static bool fc_mode(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_config);
    static const char *const M[] = {"simple", "pro"};
    int k;
    if (!rd_enum(v, M, 2, &k)) return false;
    o->mode = k == 0 ? ST_MODE_SIMPLE : ST_MODE_PRO;
    return true;
}
static bool fc_version(void *obj, const st_tv *v, bool c)
{
    OBJ(st_config);
    uint64_t u;
    if (!rd_uint(v, c, UINT32_MAX, &u)) return false;
    o->version = (uint32_t)u;
    return true;
}
static bool fc_station(void *obj, const st_tv *v, bool c)
{
    OBJ(st_config);
    /* StationInfo::default puis lecture */
    free(o->name);
    o->name = st_strdup("");
    return o->name && rd_struct(v, STATIONINFO_F, NB(STATIONINFO_F), o, c, nullptr, 0, nullptr);
}
static bool fc_api(void *obj, const st_tv *v, bool c)
{
    OBJ(st_config);
    return rd_struct(v, API_F, NB(API_F), o, c, nullptr, 0, nullptr);
}
static bool fc_pipeline(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_config);
    if (!v || v->kind != ST_TV_ARR) return false;
    o->pipelines = calloc(v->n + 1, sizeof *o->pipelines);
    if (!o->pipelines) return false;
    for (size_t k = 0; k < v->n; k++) {
        if (!rd_pipeline(v->items[k], &o->pipelines[k])) return false;
        o->n_pipelines++;
    }
    return true;
}
static bool fc_hub(void *obj, const st_tv *v, bool c)
{
    (void)c;
    OBJ(st_config);
    return rd_hub(v, o);
}
static bool fc_backup(void *obj, const st_tv *v, bool c)
{
    OBJ(st_config);
    o->has_backup = true;
    o->backup.every_h = 24;
    o->backup.keep = 14;
    return rd_struct(v, BACKUP_F, NB(BACKUP_F), &o->backup, c, nullptr, 0, nullptr);
}
static bool fc_notify(void *obj, const st_tv *v, bool c)
{
    OBJ(st_config);
    o->has_notify = true;
    o->notify.min_level = st_strdup("warning");
    o->notify.quiet_s = 300;
    o->notify.resolved = true;
    return o->notify.min_level && rd_struct(v, NOTIFY_F, NB(NOTIFY_F), &o->notify, c, nullptr, 0, nullptr);
}
static bool fc_snmp(void *obj, const st_tv *v, bool c)
{
    OBJ(st_config);
    o->has_snmp = true;
    o->snmp.listen = st_strdup("127.0.0.1:1161");
    o->snmp.root_oid = st_strdup("1.3.6.1.4.1.8072.9999.9999.1");
    o->snmp.max_rate = 50;
    return o->snmp.listen && o->snmp.root_oid && rd_struct(v, SNMP_F, NB(SNMP_F), &o->snmp, c, nullptr, 0, nullptr);
}
static const fdef CONFIG_F[] = {{"mode", fc_mode, false},       {"version", fc_version, false}, {"station", fc_station, false},
                                {"api", fc_api, false},         {"pipeline", fc_pipeline, false}, {"hub", fc_hub, false},
                                {"backup", fc_backup, false},   {"notify", fc_notify, false},   {"snmp", fc_snmp, false}};

void st_config_free(st_config *c)
{
    free(c->name);
    free(c->tagline);
    free(c->update_signing_key);
    free(c->listen);
    free(c->api_user);
    free(c->api_password_file);
    for (size_t k = 0; k < c->n_pipelines; k++) pipe_free(&c->pipelines[k]);
    free(c->pipelines);
    for (size_t k = 0; k < c->n_hub; k++) hub_free(&c->hub[k]);
    free(c->hub);
    free(c->backup.dir);
    free(c->backup.remote);
    for (size_t k = 0; k < c->backup.n_recipients; k++) free(c->backup.recipients[k]);
    free(c->backup.recipients);
    st_notify_config *n = &c->notify;
    char **ns[] = {&n->ntfy, &n->ntfy_token_file, &n->webhook, &n->webhook_token_file, &n->telegram_chat_id,
                   &n->telegram_token_file, &n->email_to, &n->email_smtp, &n->email_user, &n->email_password_file,
                   &n->email_from, &n->min_level};
    for (size_t k = 0; k < NB(ns); k++) free(*ns[k]);
    free(c->snmp.listen);
    free(c->snmp.community_file);
    free(c->snmp.community_env);
    free(c->snmp.root_oid);
    memset(c, 0, sizeof *c);
}

bool st_config_parse(const char *text, size_t n, st_config *out)
{
    memset(out, 0, sizeof *out);
    out->version = ST_CONFIG_VERSION;
    out->name = st_strdup("");
    out->listen = st_strdup("0.0.0.0:8080");
    st_tv *t = st_toml_parse(text, n);
    bool ok = t && out->name && out->listen && rd_struct(t, CONFIG_F, NB(CONFIG_F), out, false, nullptr, 0, nullptr);
    st_tv_free(t);
    if (!ok) st_config_free(out);
    return ok;
}

/* ---- JSON (serde) ------------------------------------------------------------------------ */
#define K(name, first) ge_json_key(d, name, first)
static void js(ge_ds *d, const char *s)
{
    if (s)
        ge_json_str(d, s, strlen(s));
    else
        ge_ds_cat(d, "null");
}
static void jb(ge_ds *d, bool b) { ge_ds_cat(d, b ? "true" : "false"); }
static void ju(ge_ds *d, uint64_t v) { ge_ds_uint(d, v, 0, false); }
static void jf3(ge_ds *d, bool has, const double v[3])
{
    if (!has) {
        ge_ds_cat(d, "null");
        return;
    }
    ge_ds_ch(d, '[');
    for (int k = 0; k < 3; k++) {
        if (k) ge_ds_ch(d, ',');
        ge_json_f64(d, v[k]);
    }
    ge_ds_ch(d, ']');
}
static void ju16v(ge_ds *d, const uint16_t *v, size_t n)
{
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < n; k++) {
        if (k) ge_ds_ch(d, ',');
        ju(d, v[k]);
    }
    ge_ds_ch(d, ']');
}
static void jstrv(ge_ds *d, char *const *v, size_t n)
{
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < n; k++) {
        if (k) ge_ds_ch(d, ',');
        js(d, v[k]);
    }
    ge_ds_ch(d, ']');
}

static void input_json(ge_ds *d, const st_input *i)
{
    ge_ds_ch(d, '{');
    K("kind", true);
    js(d, IN_KINDS[i->kind]);
    switch (i->kind) {
    case ST_IN_SERIAL:
        K("device", false);
        js(d, i->device);
        K("baud", false);
        ju(d, i->baud);
        break;
    case ST_IN_TCP:
        K("address", false);
        js(d, i->address);
        break;
    case ST_IN_FILE:
        K("path", false);
        js(d, i->path);
        K("realtime", false);
        jb(d, i->realtime);
        K("repeat", false);
        jb(d, i->repeat);
        break;
    case ST_IN_NTRIP:
        K("host", false);
        js(d, i->host);
        K("port", false);
        ju(d, i->port);
        K("mountpoint", false);
        js(d, i->mountpoint);
        K("user", false);
        js(d, i->user);
        K("password_file", false);
        js(d, i->secret.password_file);
        K("password_env", false);
        js(d, i->secret.password_env);
        K("tls", false);
        jb(d, i->tls);
        K("ca_file", false);
        js(d, i->ca_file);
        break;
    case ST_IN_CHAIN:
        K("id", false);
        js(d, i->id);
        ge_ds_ch(d, '}');
        return;
    }
    K("role", false);
    js(d, ROLES[i->role]);
    ge_ds_ch(d, '}');
}

static void output_json(ge_ds *d, const st_output *o)
{
    ge_ds_ch(d, '{');
    K("kind", true);
    js(d, OUT_KINDS[o->kind]);
    if (!o->enabled) {
        K("enabled", false);
        jb(d, false);
    }
    if (o->msm_profile) {
        K("msm", false);
        js(d, st_msm_profiles[o->msm_profile]);
    }
    switch (o->kind) {
    case ST_OUT_NTRIP:
        K("host", false);
        js(d, o->host);
        if (o->rover_check) {
            K("rover_check", false);
            jb(d, true);
        }
        K("port", false);
        ju(d, o->port);
        K("mountpoint", false);
        js(d, o->mountpoint);
        K("version", false);
        ju(d, o->version);
        K("user", false);
        js(d, o->user);
        K("password_file", false);
        js(d, o->secret.password_file);
        K("password_env", false);
        js(d, o->secret.password_env);
        K("name", false);
        js(d, o->name);
        K("drop_types", false);
        ju16v(d, o->drop_types, o->n_drop);
        K("keep_types", false);
        ju16v(d, o->keep_types, o->n_keep);
        K("antenna", false);
        js(d, ANTS[o->antenna]);
        K("tls", false);
        jb(d, o->tls);
        K("ca_file", false);
        js(d, o->ca_file);
        break;
    case ST_OUT_NTRIP_CASTER:
        K("listen", false);
        js(d, o->listen);
        if (o->auto_description) {
            K("auto_description", false);
            jb(d, true);
        }
        K("mountpoint", false);
        js(d, o->mountpoint);
        K("user", false);
        js(d, o->user);
        K("password_file", false);
        js(d, o->secret.password_file);
        K("password_env", false);
        js(d, o->secret.password_env);
        K("max_clients", false);
        ju(d, o->max_clients);
        break;
    case ST_OUT_SERIAL:
        K("device", false);
        js(d, o->device);
        K("baud", false);
        ju(d, o->baud);
        break;
    case ST_OUT_TCP_SERVER:
        K("listen", false);
        js(d, o->listen);
        K("max_clients", false);
        ju(d, o->max_clients);
        break;
    case ST_OUT_FILE:
        K("dir", false);
        js(d, o->dir);
        K("keep_days", false);
        ju(d, o->keep_days);
        break;
    case ST_OUT_RINEX:
        K("dir", false);
        js(d, o->dir);
        K("version", false);
        js(d, o->rinex_version);
        K("period", false);
        js(d, PERIODS[o->period]);
        K("interval_s", false);
        ge_json_f64(d, o->interval_s);
        K("keep_days", false);
        ju(d, o->keep_days);
        K("gzip", false);
        jb(d, o->gzip);
        if (o->hatanaka) {
            K("hatanaka", false);
            jb(d, true);
        }
        K("marker", false);
        js(d, o->marker);
        if (o->push) {
            K("push", false);
            js(d, o->push);
        }
        break;
    }
    ge_ds_ch(d, '}');
}

static void station_json(ge_ds *d, const st_station_rewrite *s)
{
    ge_ds_ch(d, '{');
    K("station_id", true);
    ju(d, s->station_id);
    K("ecef", false);
    jf3(d, s->has_ecef, s->ecef);
    K("llh", false);
    jf3(d, s->has_llh, s->llh);
    if (s->frame) {
        K("frame", false);
        js(d, s->frame);
    }
    if (s->origin) {
        K("origin", false);
        js(d, s->origin);
    }
    K("antenna_height_m", false);
    if (s->has_antenna_height)
        ge_json_f64(d, s->antenna_height_m);
    else
        ge_ds_cat(d, "null");
    K("antenna", false);
    js(d, s->antenna);
    K("antenna_serial", false);
    js(d, s->antenna_serial);
    K("receiver", false);
    js(d, s->receiver);
    K("firmware", false);
    js(d, s->firmware);
    K("receiver_serial", false);
    js(d, s->receiver_serial);
    K("inject_every_s", false);
    ju(d, s->inject_every_s);
    K("glonass_biases", false);
    js(d, s->glonass_aligned ? "aligned" : nullptr);
    K("antenna_pco_l1_neu_mm", false);
    jf3(d, s->has_pco, s->antenna_pco_l1_neu_mm);
    K("antenna_group", false);
    js(d, s->antenna_group);
    ge_ds_ch(d, '}');
}

static void pipeline_json(ge_ds *d, const st_pipeline *p)
{
    ge_ds_ch(d, '{');
    K("id", true);
    js(d, p->id);
    if (!p->enabled) {
        K("enabled", false);
        jb(d, false);
    }
    K("input", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < p->n_inputs; k++) {
        if (k) ge_ds_ch(d, ',');
        input_json(d, &p->inputs[k]);
    }
    ge_ds_ch(d, ']');
    K("failover_after_s", false);
    ju(d, p->failover_after_s);
    K("station", false);
    if (p->has_station)
        station_json(d, &p->station);
    else
        ge_ds_cat(d, "null");
    K("filter", false);
    ge_ds_cat(d, "{\"drop_types\":");
    ju16v(d, p->drop_types, p->n_drop);
    ge_ds_cat(d, ",\"keep_types\":");
    ju16v(d, p->keep_types, p->n_keep);
    ge_ds_ch(d, '}');
    K("output", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < p->n_outputs; k++) {
        if (k) ge_ds_ch(d, ',');
        output_json(d, &p->outputs[k]);
    }
    ge_ds_ch(d, ']');
    if (p->has_complete) {
        K("complete", false);
        ge_ds_cat(d, "{\"from\":");
        jstrv(d, p->complete_from, p->n_complete_from);
        ge_ds_ch(d, '}');
    }
    if (p->has_monitor) {
        K("monitor", false);
        ge_ds_cat(d, "{\"reference\":");
        js(d, p->monitor_reference);
        ge_ds_ch(d, '}');
    }
    ge_ds_ch(d, '}');
}

static void hub_json(ge_ds *d, const st_hub_config *h)
{
    ge_ds_ch(d, '{');
    K("url", true);
    js(d, h->url);
    K("ca_file", false);
    js(d, h->ca_file);
    K("token_file", false);
    js(d, h->token_file);
    K("pipeline", false);
    js(d, h->pipeline);
    K("telemetry", false);
    jb(d, h->telemetry);
    K("events", false);
    jb(d, h->events);
    K("reports", false);
    jb(d, h->reports);
    K("metadata", false);
    jb(d, h->metadata);
    K("update", false);
    jb(d, h->update);
    K("update_min_uptime_s", false);
    ju(d, h->update_min_uptime_s);
    K("update_signing_key", false);
    js(d, h->update_signing_key);
    if (h->update_key_history) {
        K("update_key_history", false);
        js(d, h->update_key_history);
    }
    K("receiver_updates", false);
    jb(d, h->receiver_updates);
    K("receiver_target", false);
    js(d, h->receiver_target);
    K("receiver_baud", false);
    if (h->has_receiver_baud)
        ju(d, h->receiver_baud);
    else
        ge_ds_cat(d, "null");
    ge_ds_ch(d, '}');
}

static void opt_field(ge_ds *d, const char *name, const char *v, bool *first)
{
    if (!v) return;
    K(name, *first);
    *first = false;
    js(d, v);
}

void st_config_json(ge_ds *d, const st_config *c)
{
    ge_ds_ch(d, '{');
    bool first = true;
    if (c->mode != ST_MODE_NONE) {
        K("mode", true);
        js(d, c->mode == ST_MODE_SIMPLE ? "simple" : "pro");
        first = false;
    }
    K("version", first);
    ju(d, c->version);
    K("station", false);
    ge_ds_ch(d, '{');
    K("name", true);
    js(d, c->name);
    if (c->tagline) {
        K("tagline", false);
        js(d, c->tagline);
    }
    if (c->has_auto_receivers) {
        K("auto_receivers", false);
        jb(d, c->auto_receivers);
    }
    if (c->update_signing_key) {
        K("update_signing_key", false);
        js(d, c->update_signing_key);
    }
    ge_ds_ch(d, '}');
    K("api", false);
    ge_ds_ch(d, '{');
    K("listen", true);
    js(d, c->listen);
    if (c->api_user) {
        K("user", false);
        js(d, c->api_user);
    }
    if (c->api_password_file) {
        K("password_file", false);
        js(d, c->api_password_file);
    }
    ge_ds_ch(d, '}');
    K("pipeline", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < c->n_pipelines; k++) {
        if (k) ge_ds_ch(d, ',');
        pipeline_json(d, &c->pipelines[k]);
    }
    ge_ds_ch(d, ']');
    if (c->n_hub) {
        K("hub", false);
        ge_ds_ch(d, '[');
        for (size_t k = 0; k < c->n_hub; k++) {
            if (k) ge_ds_ch(d, ',');
            hub_json(d, &c->hub[k]);
        }
        ge_ds_ch(d, ']');
    }
    if (c->has_backup) {
        const st_backup_config *b = &c->backup;
        K("backup", false);
        ge_ds_ch(d, '{');
        bool f = true;
        opt_field(d, "dir", b->dir, &f);
        opt_field(d, "remote", b->remote, &f);
        K("recipients", f);
        jstrv(d, b->recipients, b->n_recipients);
        K("every_h", false);
        ju(d, b->every_h);
        K("keep", false);
        ju(d, b->keep);
        ge_ds_ch(d, '}');
    }
    if (c->has_notify) {
        const st_notify_config *n = &c->notify;
        K("notify", false);
        ge_ds_ch(d, '{');
        bool f = true;
        opt_field(d, "ntfy", n->ntfy, &f);
        opt_field(d, "ntfy_token_file", n->ntfy_token_file, &f);
        opt_field(d, "webhook", n->webhook, &f);
        opt_field(d, "webhook_token_file", n->webhook_token_file, &f);
        opt_field(d, "telegram_chat_id", n->telegram_chat_id, &f);
        opt_field(d, "telegram_token_file", n->telegram_token_file, &f);
        opt_field(d, "email_to", n->email_to, &f);
        opt_field(d, "email_smtp", n->email_smtp, &f);
        opt_field(d, "email_user", n->email_user, &f);
        opt_field(d, "email_password_file", n->email_password_file, &f);
        opt_field(d, "email_from", n->email_from, &f);
        K("min_level", f);
        js(d, n->min_level);
        K("quiet_s", false);
        ju(d, n->quiet_s);
        K("resolved", false);
        jb(d, n->resolved);
        ge_ds_ch(d, '}');
    }
    if (c->has_snmp) {
        const st_snmp_config *s = &c->snmp;
        K("snmp", false);
        ge_ds_ch(d, '{');
        K("listen", true);
        js(d, s->listen);
        K("community_file", false);
        js(d, s->community_file);
        K("community_env", false);
        js(d, s->community_env);
        K("root_oid", false);
        js(d, s->root_oid);
        K("max_rate", false);
        ju(d, s->max_rate);
        ge_ds_ch(d, '}');
    }
    ge_ds_ch(d, '}');
}

/* ---- Méthodes pures ---------------------------------------------------------------------- */
void st_config_tagline(ge_ds *d, const st_config *c)
{
    if (c->tagline) {
        ge_sv t = ge_sv_trim(ge_sv_cstr(c->tagline));
        if (t.n) {
            ge_ds_sv(d, t);
            return;
        }
    }
    ge_ds_cat(d, ST_DEFAULT_TAGLINE);
}

/* Récepteurs physiques : deux entrées série d'une même chaîne comptent pour deux.
 * Les entrées NTRIP, les copies d'une autre chaîne et les sources d'éphémérides ne
 * prennent aucune place. */
size_t st_config_receivers(const st_config *c)
{
    size_t n = 0;
    for (size_t i = 0; c && i < c->n_pipelines; i++) {
        const st_pipeline *p = &c->pipelines[i];
        for (size_t j = 0; j < p->n_inputs; j++) {
            const st_input *x = &p->inputs[j];
            if (x->kind != ST_IN_CHAIN && x->kind != ST_IN_NTRIP && st_input_role_of(x) == ST_ROLE_RECEIVER) n++;
        }
    }
    return n;
}

/* Décision du propriétaire du 16/12/2026 : plus de mode simple/pro, tout est pro d'origine (jusqu'à
 * 4 récepteurs, enregistrement horaire, secours, contrôle croisé, tous les casters). Hors essais,
 * le mode effectif est donc toujours ST_MODE_PRO ; la clé `mode` d'un ancien station.toml est lue
 * (donc acceptée) mais sans effet. `st_mode_herite_set(true)` rend le comportement de l'oracle
 * Rust (qui applique encore les limites simple/pro) : réservé aux essais de parité. */
static bool g_herite;
void st_mode_herite_set(bool on) { g_herite = on; }
bool st_mode_herite(void) { return g_herite; }

st_mode st_config_mode(const st_config *c, st_mode edition_mode)
{
    if (!g_herite) return ST_MODE_PRO;
    if (c->mode != ST_MODE_NONE) return c->mode;
    if (edition_mode == ST_MODE_AUTO) return st_config_receivers(c) >= 2 ? ST_MODE_PRO : ST_MODE_SIMPLE;
    return edition_mode;
}

static bool g_mode_auto;
void st_mode_auto_set(bool on) { g_mode_auto = on; }
st_mode st_edition_mode(bool master)
{
    if (!g_herite) return ST_MODE_PRO;
    return master ? ST_MODE_PRO : g_mode_auto ? ST_MODE_AUTO : ST_MODE_SIMPLE;
}

bool st_station_position_ecef(const st_station_rewrite *s, double out[3])
{
    if (s->has_ecef) {
        memcpy(out, s->ecef, 3 * sizeof *out);
        return true;
    }
    if (!s->has_llh) return false;
    gc_ecef e = gc_llh_to_ecef((gc_llh){s->llh[0], s->llh[1], s->llh[2]});
    out[0] = e.x;
    out[1] = e.y;
    out[2] = e.z;
    return true;
}

bool st_station_declares_hardware(const st_station_rewrite *s) { return s->antenna || s->receiver; }

bool st_filter_passes(const uint16_t *drop, size_t nd, const uint16_t *keep, size_t nk, uint16_t t)
{
    for (size_t k = 0; k < nd; k++)
        if (drop[k] == t) return false;
    if (!nk) return true;
    for (size_t k = 0; k < nk; k++)
        if (keep[k] == t) return true;
    return false;
}

bool st_secret_is_set(const st_secret *s) { return s->password_file || s->password_env; }

st_input_role st_input_role_of(const st_input *i) { return i->kind == ST_IN_CHAIN ? ST_ROLE_RECEIVER : i->role; }

void st_input_label(ge_ds *d, const st_input *i)
{
    switch (i->kind) {
    case ST_IN_SERIAL: st_ds_printf(d, "série %s à %u bauds", i->device, i->baud); break;
    case ST_IN_TCP: st_ds_printf(d, "tcp %s", i->address); break;
    case ST_IN_FILE: st_ds_printf(d, "fichier %s", i->path); break;
    case ST_IN_NTRIP:
        st_ds_printf(d, "ntrip%s %s:%u/%s", i->tls ? " tls" : "", i->host, (unsigned)i->port, i->mountpoint);
        break;
    case ST_IN_CHAIN: st_ds_printf(d, "récepteur de la chaîne %s", i->id); break;
    }
    if (st_input_role_of(i) == ST_ROLE_EPHEMERIS) ge_ds_cat(d, " (éphémérides)");
}

bool st_output_enabled(const st_output *o) { return o->enabled; }
const char *st_output_kind_name(const st_output *o) { return OUT_KINDS[o->kind]; }

void st_output_label(ge_ds *d, const st_output *o)
{
    switch (o->kind) {
    case ST_OUT_NTRIP:
        st_ds_printf(d, "ntrip v%u%s %s:%u/%s", (unsigned)o->version, o->tls ? " tls" : "", o->host, (unsigned)o->port,
                     o->mountpoint);
        break;
    case ST_OUT_TCP_SERVER: st_ds_printf(d, "serveur tcp %s", o->listen); break;
    case ST_OUT_NTRIP_CASTER: st_ds_printf(d, "caster local %s/%s", o->listen, o->mountpoint); break;
    case ST_OUT_SERIAL: st_ds_printf(d, "série %s à %u bauds", o->device, o->baud); break;
    case ST_OUT_FILE: st_ds_printf(d, "fichiers %s", o->dir); break;
    case ST_OUT_RINEX:
        st_ds_printf(d, "rinex %s %s %s", o->rinex_version, o->period == ST_RINEX_HOURLY ? "horaire" : "quotidien", o->dir);
        break;
    }
}

size_t st_config_file_output_dirs(const st_config *c, const char **out, size_t cap)
{
    size_t n = 0;
    for (size_t p = 0; p < c->n_pipelines; p++)
        for (size_t k = 0; k < c->pipelines[p].n_outputs; k++) {
            const st_output *o = &c->pipelines[p].outputs[k];
            if (o->kind == ST_OUT_FILE || o->kind == ST_OUT_RINEX) {
                if (n < cap) out[n] = o->dir;
                n++;
            }
        }
    return n;
}
