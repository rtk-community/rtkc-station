/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/etats.rs et lifecycle.rs (voir st_etats.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_etats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../engine/src/ge_json.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_unicode.h"
#include "st_util.h"

/* ---- horloge ----------------------------------------------------------------------------- */
int64_t st_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void civil(int64_t days, int64_t *y, unsigned *m, unsigned *d)
{
    /* jours depuis 1970-01-01 → date grégorienne proleptique (H. Hinnant) */
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (unsigned)(doy - (153 * mp + 2) / 5 + 1);
    *m = (unsigned)(mp < 10 ? mp + 3 : mp - 9);
    *y = yoe + era * 400 + (*m <= 2);
}

static void year4(ge_ds *d, int64_t y, bool rfc)
{
    if (y >= 0 && y <= 9999)
        st_ds_printf(d, "%04lld", (long long)y);
    else if (rfc)
        st_ds_printf(d, "%+05lld", (long long)y);
    else
        st_ds_printf(d, "%c%04lld", y < 0 ? '-' : '+', (long long)(y < 0 ? -y : y));
}

void st_rfc3339(ge_ds *d, int64_t secs, uint32_t nanos)
{
    int64_t days = secs / 86400, rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    int64_t y;
    unsigned m, dd;
    civil(days, &y, &m, &dd);
    year4(d, y, true);
    st_ds_printf(d, "-%02u-%02uT%02u:%02u:%02u", m, dd, (unsigned)(rem / 3600), (unsigned)(rem / 60 % 60),
                 (unsigned)(rem % 60));
    if (nanos == 0) {
    } else if (nanos % 1000000 == 0) {
        st_ds_printf(d, ".%03u", nanos / 1000000);
    } else if (nanos % 1000 == 0) {
        st_ds_printf(d, ".%06u", nanos / 1000);
    } else {
        st_ds_printf(d, ".%09u", nanos);
    }
    ge_ds_cat(d, "+00:00");
}

/* ---- fichiers ---------------------------------------------------------------------------- */
static char *join(const char *base, const char *name)
{
    ge_ds d = {0};
    ge_ds_cat(&d, base);
    if (d.len && d.s[d.len - 1] != '/') ge_ds_ch(&d, '/');
    ge_ds_cat(&d, name);
    return st_ds_take(&d);
}

/* Limite de lecture « sans limite » : 2^40 octets, ou SIZE_MAX sur une cible 32 bits (armv7), où
 * aucun fichier plus grand ne tiendrait de toute façon en mémoire. */
#define LIRE_TOUT ((size_t)(SIZE_MAX > (UINT64_C(1) << 40) ? (UINT64_C(1) << 40) : SIZE_MAX))

/* `read_to_string(...).unwrap_or_default()` : "" si absent, illisible ou hors UTF-8. */
static char *read_text(const char *path, size_t *n)
{
    size_t l = 0;
    char *t = st_read_small(path, LIRE_TOUT, &l);
    if (!t || !ge_utf8_valid(t, l)) {
        free(t);
        t = st_strdup("");
        l = 0;
    }
    *n = l;
    return t;
}

static bool write_file(const char *path, const char *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(p, 1, n, f) == n;
    ok &= fclose(f) == 0;
    return ok;
}

/* ---- etats.rs ---------------------------------------------------------------------------- */
sj *st_etats_read(const char *base, size_t n)
{
    char *path = join(base, ST_ETATS_FILE);
    if (!path) return nullptr;
    size_t l;
    char *t = read_text(path, &l);
    free(path);
    sj *all = sj_arr();
    if (!t || !all) {
        free(t);
        sj_free(all);
        return nullptr;
    }
    ge_lines it;
    ge_lines_init(&it, t, l);
    ge_sv line;
    while (ge_lines_next(&it, &line)) {
        sj *v = sj_parse(line.p, line.n);
        if (v && !sj_push(all, v)) {
            sj_free(all);
            free(t);
            return nullptr;
        }
    }
    free(t);
    if (all->a.n > n) {
        size_t drop = all->a.n - n;
        for (size_t k = 0; k < drop; k++) sj_free(all->a.v[k]);
        memmove(all->a.v, all->a.v + drop, n * sizeof *all->a.v);
        all->a.n = n;
    }
    return all;
}

static bool last_level(const char *base, const char *subject, char **out)
{
    *out = nullptr;
    sj *all = st_etats_read(base, ST_ETATS_MAX);
    if (!all) return false;
    for (size_t k = all->a.n; k-- > 0;) {
        const char *s;
        size_t sn;
        if (sj_as_str(sj_get(all->a.v[k], "subject"), &s, &sn) && sn == strlen(subject) &&
            memcmp(s, subject, sn) == 0) {
            const char *l;
            size_t ln;
            if (sj_as_str(sj_get(all->a.v[k], "level"), &l, &ln)) *out = st_strndup(l, ln);
            break;
        }
    }
    sj_free(all);
    return true;
}

static sj *str_or_null(const char *s) { return s ? sj_str(s) : sj_null(); }

/* `Horodate::from_timestamp_millis(ms).map(|t| t.to_rfc3339())` : faux hors des bornes. */
static bool utc_ms(ge_ds *d, int64_t ms)
{
    int64_t secs = ms / 1000, rem = ms % 1000;
    if (rem < 0) {
        rem += 1000;
        secs--;
    }
    /* années -262143 à 262142 (bornes de chrono reprises par horodate) */
    if (secs < -8334601228800LL || secs > 8210266876799LL) return false;
    st_rfc3339(d, secs, (uint32_t)rem * 1000000u);
    return !d->oom;
}

/* Champs en plus d'une ligne : début connu de l'état et, pour une coupure courte, sa durée. */
typedef struct {
    const char *since_utc; /* nullable : clé absente */
    bool has_duration;
    int64_t duration_s;
} line_extra;

static bool append_line_x(const char *base, const char *subject, const char *level, const char *title,
                          const char *reason, const char *cause, const char *todo, const char *link,
                          const char *from, int64_t id_ms, const char *at_utc, const line_extra *x);

static bool append_line(const char *base, const char *subject, const char *level, const char *title,
                        const char *reason, const char *cause, const char *todo, const char *link,
                        const char *from, int64_t id_ms, const char *at_utc)
{
    return append_line_x(base, subject, level, title, reason, cause, todo, link, from, id_ms, at_utc, nullptr);
}

static bool append_line_x(const char *base, const char *subject, const char *level, const char *title,
                          const char *reason, const char *cause, const char *todo, const char *link,
                          const char *from, int64_t id_ms, const char *at_utc, const line_extra *x)
{
    char *path = join(base, ST_ETATS_FILE);
    if (!path) return false;
    size_t l;
    char *t = read_text(path, &l);
    ge_ds id = {0};
    st_ds_printf(&id, "%s-%lld", subject, (long long)id_ms);
    ge_sv r = ge_sv_take_chars(ge_sv_cstr(reason), 400);
    sj *o = sj_obj();
    bool ok = t && o && !id.oom && sj_set(o, "id", sj_strn(id.s, id.len)) && sj_set(o, "at_utc", sj_str(at_utc)) &&
              sj_set(o, "subject", sj_str(subject)) && sj_set(o, "from", str_or_null(from)) &&
              sj_set(o, "level", sj_str(level)) && sj_set(o, "title", sj_str(title)) &&
              sj_set(o, "reason", sj_strn(r.p, r.n)) && sj_set(o, "cause", sj_str(cause)) &&
              sj_set(o, "todo", sj_str(todo)) && sj_set(o, "link", str_or_null(link));
    if (ok && x && x->since_utc) ok = sj_set(o, "since_utc", sj_str(x->since_utc));
    if (ok && x && x->has_duration) ok = sj_set(o, "duration_s", sj_i64(x->duration_s));
    ge_ds_free(&id);
    if (!ok) {
        free(t);
        free(path);
        sj_free(o);
        return false;
    }
    /* lignes existantes (str::lines) puis la nouvelle ; les 500 dernières, jointes par \n */
    size_t cap = 16, nl = 0;
    ge_sv *lines = malloc(cap * sizeof *lines);
    ge_lines it;
    ge_lines_init(&it, t, l);
    ge_sv line;
    while (lines && ge_lines_next(&it, &line)) {
        if (nl == cap) {
            cap *= 2;
            ge_sv *n2 = realloc(lines, cap * sizeof *n2);
            if (!n2) {
                free(lines);
                lines = nullptr;
                break;
            }
            lines = n2;
        }
        lines[nl++] = line;
    }
    ge_ds js = {0};
    sj_write(&js, o);
    sj_free(o);
    ge_ds out = {0};
    size_t total = nl + 1, start = total > ST_ETATS_MAX ? total - ST_ETATS_MAX : 0;
    for (size_t k = start; lines && k < total; k++) {
        if (k > start) ge_ds_ch(&out, '\n');
        if (k < nl)
            ge_ds_sv(&out, lines[k]);
        else
            ge_ds_catn(&out, js.s, js.len);
    }
    ge_ds_ch(&out, '\n');
    ok = lines && !out.oom && !js.oom && write_file(path, out.s, out.len);
    free(lines);
    ge_ds_free(&js);
    ge_ds_free(&out);
    free(t);
    free(path);
    return ok;
}

bool st_etats_record_at(const char *base, const char *subject, const char *level, const char *title,
                        const char *reason, const char *cause, const char *todo, const char *link, int64_t id_ms,
                        const char *at_utc)
{
    return st_etats_record_since_at(base, subject, level, title, reason, cause, todo, link, false, 0, id_ms,
                                    at_utc);
}

bool st_etats_record_since_at(const char *base, const char *subject, const char *level, const char *title,
                              const char *reason, const char *cause, const char *todo, const char *link,
                              bool has_since, int64_t since_ms, int64_t id_ms, const char *at_utc)
{
    char *before;
    if (!last_level(base, subject, &before)) return false;
    if (before && strcmp(before, level) == 0) {
        free(before);
        return false;
    }
    if (!before && strcmp(level, "good") == 0) return false;
    ge_ds since = {0};
    line_extra x = {0};
    if (has_since && utc_ms(&since, since_ms)) x.since_utc = since.s;
    bool ok = !since.oom &&
              append_line_x(base, subject, level, title, reason, cause, todo, link, before, id_ms, at_utc, &x);
    ge_ds_free(&since);
    free(before);
    return ok;
}

char *st_etats_last_level(const char *base, const char *subject)
{
    char *before = nullptr;
    if (!last_level(base, subject, &before)) return nullptr;
    return before;
}

bool st_etats_record_brief(const char *base, const char *subject, const char *title, const char *reason,
                           const char *cause, int64_t since_ms, int64_t now_ms)
{
    char *before;
    if (!last_level(base, subject, &before)) return false;
    ge_ds at = {0}, since = {0};
    /* `utc_ms` rend None hors bornes : la clé est alors `null` (json!), jamais absente */
    bool has_at = utc_ms(&at, now_ms), has_since = utc_ms(&since, since_ms);
    /* `now_ms.saturating_sub(since_ms).max(0).saturating_add(500) / 1000` */
    int64_t d;
    if (__builtin_sub_overflow(now_ms, since_ms, &d)) d = now_ms < since_ms ? INT64_MIN : INT64_MAX;
    if (d < 0) d = 0;
    d = d > INT64_MAX - 500 ? INT64_MAX : d + 500;
    char *path = join(base, ST_ETATS_FILE);
    size_t l = 0;
    char *t = path ? read_text(path, &l) : nullptr;
    ge_ds id = {0};
    st_ds_printf(&id, "%s-%lld", subject, (long long)now_ms);
    ge_sv r = ge_sv_take_chars(ge_sv_cstr(reason), 400);
    sj *o = sj_obj();
    bool ok = t && o && !id.oom && !at.oom && !since.oom && sj_set(o, "id", sj_strn(id.s, id.len)) &&
              sj_set(o, "at_utc", has_at ? sj_str(at.s) : sj_null()) && sj_set(o, "subject", sj_str(subject)) &&
              sj_set(o, "from", str_or_null(before)) && sj_set(o, "level", sj_str("good")) &&
              sj_set(o, "title", sj_str(title)) && sj_set(o, "reason", sj_strn(r.p, r.n)) &&
              sj_set(o, "cause", sj_str(cause)) && sj_set(o, "todo", sj_str("")) &&
              sj_set(o, "link", sj_null()) &&
              sj_set(o, "since_utc", has_since ? sj_str(since.s) : sj_null()) &&
              sj_set(o, "duration_s", sj_i64(d / 1000));
    ge_ds js = {0}, out = {0};
    if (ok) {
        sj_write(&js, o);
        /* lignes existantes (str::lines) puis la nouvelle ; les 500 dernières, jointes par \n */
        size_t nl = 0;
        ge_lines it;
        ge_sv line;
        ge_lines_init(&it, t, l);
        while (ge_lines_next(&it, &line)) nl++;
        size_t total = nl + 1, start = total > ST_ETATS_MAX ? total - ST_ETATS_MAX : 0, k = 0;
        ge_lines_init(&it, t, l);
        while (ge_lines_next(&it, &line)) {
            if (k >= start) {
                ge_ds_sv(&out, line);
                ge_ds_ch(&out, '\n');
            }
            k++;
        }
        ge_ds_catn(&out, js.s, js.len);
        ge_ds_ch(&out, '\n');
        ok = !out.oom && !js.oom && write_file(path, out.s, out.len);
    }
    sj_free(o);
    ge_ds_free(&js);
    ge_ds_free(&out);
    ge_ds_free(&id);
    ge_ds_free(&at);
    ge_ds_free(&since);
    free(t);
    free(path);
    free(before);
    return ok;
}

bool st_etats_record(const char *base, const char *subject, const char *level, const char *title, const char *reason,
                     const char *cause, const char *todo, const char *link)
{
    return st_etats_record_since(base, subject, level, title, reason, cause, todo, link, false, 0);
}

bool st_etats_record_since(const char *base, const char *subject, const char *level, const char *title,
                           const char *reason, const char *cause, const char *todo, const char *link,
                           bool has_since, int64_t since_ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ge_ds at = {0};
    st_rfc3339(&at, ts.tv_sec, (uint32_t)ts.tv_nsec);
    bool ok = !at.oom &&
              st_etats_record_since_at(base, subject, level, title, reason, cause, todo, link, has_since, since_ms,
                                       (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, at.s);
    ge_ds_free(&at);
    return ok;
}

bool st_etats_record_event_at(const char *base, const char *subject, const char *level, const char *title,
                              const char *reason, const char *cause, const char *todo, int64_t id_ms,
                              const char *at_utc)
{
    return append_line(base, subject, level, title, reason, cause, todo, nullptr, nullptr, id_ms, at_utc);
}

static bool contains(const char *h, const char *n) { return strstr(h, n) != nullptr; }

int st_etats_network_evidence(const sj *snapshot)
{
    const sj *pipes = sj_get(snapshot, "pipelines");
    bool connected = false, retry = false;
    for (size_t k = 0; pipes && sj_at(pipes, k); k++) {
        const sj *outs = sj_get(sj_at(pipes, k), "outputs");
        for (size_t j = 0; outs && sj_at(outs, j); j++) {
            const sj *o = sj_at(outs, j);
            const char *p;
            size_t l;
            if (!sj_as_str(sj_get(o, "kind"), &p, &l) || l != 5 || memcmp(p, "ntrip", 5)) continue;
            if (!sj_as_str(sj_get(o, "state"), &p, &l)) continue;
            connected |= l == 9 && memcmp(p, "connected", 9) == 0;
            retry |= l == 5 && memcmp(p, "retry", 5) == 0;
        }
    }
    return connected ? 1 : retry ? 0 : -1;
}

bool st_etats_hub_meaning(const char *const *states, size_t n, const char *error, int network, st_hub_meaning *out)
{
    static const char LINK[] = "#reglages/station";
    if (n == 0) return false;
    ge_ds low = {0};
    ge_ds_catn(&low, "", 0);
    if (error) {
        /* str::to_lowercase : sans la règle du sigma final, qui ne change pas les recherches */
        st_str_lower_simple(&low, error, strlen(error));
    }
    const char *err = low.s ? low.s : "";
    bool all_ok = true, refused = false, error_st = false;
    for (size_t k = 0; k < n; k++) {
        all_ok &= strcmp(states[k], "ok") == 0;
        refused |= strcmp(states[k], "refused") == 0;
        error_st |= strcmp(states[k], "error") == 0;
    }
    if (all_ok) {
        *out = (st_hub_meaning){"good", "Relié au hub", "", "", LINK};
    } else if (refused) {
        *out = (st_hub_meaning){
            "crit", "Liaison au hub interrompue",
            "le hub a révoqué le jeton de la station (station retirée ou validation annulée par "
            "l'administrateur)",
            "refaire l'appairage dans Réglages › Station › Hub, ou demander à l'administrateur du hub", LINK};
    } else if (error_st) {
        *out = (st_hub_meaning){"crit", "Liaison au hub interrompue",
                                contains(err, "certificat")
                                    ? "le certificat du hub a changé ou ne correspond plus à son adresse"
                                    : "le hub répond par une erreur qui ne se règle pas en réessayant",
                                "vérifier l'adresse du hub et, si son certificat a été refait, refaire "
                                "l'appairage (Réglages › Station › Hub)",
                                LINK};
    } else {
        /* Aucune réponse du hub : cela ne dit pas, à soi seul, que le réseau de la station est en
         * cause ; `network` (flux sortants de la station) départage. */
        static const char WAIT[] = "rien à faire si cela se rétablit seul : la station réessaie ; si cela dure, "
                                   "vérifier que le hub est allumé";
        bool transport = contains(err, "injoignable") || contains(err, "network") || contains(err, "réseau") ||
                         contains(err, "timed out");
        const char *cause, *todo;
        if (!transport) {
            cause = "le hub ne répond pas encore ou répond lentement";
            todo = WAIT;
        } else if (network == 1) {
            cause = "le hub n'a pas répondu à temps, alors que les flux de la station partent normalement : "
                    "son réseau marche, c'est le hub qui est occupé ou qui redémarre";
            todo = WAIT;
        } else if (network == 0) {
            cause = "le réseau de la station semble coupé : ses flux ne partent plus non plus (câble, box, "
                    "Wi-Fi)";
            todo = "vérifier le réseau de la station (Diagnostics › Réseau) ; la station réessaie seule";
        } else {
            cause = "le hub n'a pas répondu à temps : hub occupé, en redémarrage ou éteint, ou réseau coupé "
                    "entre la station et le hub";
            todo = "vérifier que le hub est allumé, puis le réseau de la station (Diagnostics › Réseau) ; la "
                   "station réessaie seule";
        }
        *out = (st_hub_meaning){"warn", "Liaison au hub en cours de rétablissement", cause, todo, LINK};
    }
    ge_ds_free(&low);
    return true;
}

/* ---- lifecycle.rs ------------------------------------------------------------------------ */
void st_run_free(st_run *r)
{
    free(r->version);
    free(r->exit_cause);
    memset(r, 0, sizeof *r);
}

void st_last_restart_free(st_last_restart *l)
{
    free(l->cause);
    free(l->previous_version);
    memset(l, 0, sizeof *l);
}

/* Champs de Run : un nombre entier i64 (pas un flottant). */
static bool field_i64(const sj *v, int64_t *out) { return v && (v->kind == SJ_U64 || v->kind == SJ_I64) && sj_as_i64(v, out); }

bool st_run_parse(const char *p, size_t n, st_run *out)
{
    memset(out, 0, sizeof *out);
    sj *v = sj_parse_multi(p, n);
    if (!v) return false;
    bool ok = true;
    const sj *ver = nullptr, *st = nullptr, *ex = nullptr, *ec = nullptr;
    if (v->kind == SJ_OBJ) {
        static const char *const K[4] = {"version", "started_ms", "exit_ms", "exit_cause"};
        for (int k = 0; k < 4; k++) ok &= sj_count_key(v, K[k]) <= 1; /* champ en double : refusé */
        ver = sj_get(v, "version");
        st = sj_get(v, "started_ms");
        ex = sj_get(v, "exit_ms");
        ec = sj_get(v, "exit_cause");
        ok &= ver != nullptr && st != nullptr;
    } else if (v->kind == SJ_ARR) {
        /* forme séquence de serde : [version, started_ms, exit_ms?, exit_cause?] */
        ok &= v->a.n >= 2 && v->a.n <= 4;
        ver = sj_at(v, 0);
        st = sj_at(v, 1);
        ex = sj_at(v, 2);
        ec = sj_at(v, 3);
    } else {
        ok = false;
    }
    const char *s;
    size_t sn;
    ok = ok && sj_as_str(ver, &s, &sn) && field_i64(st, &out->started_ms);
    if (ok) out->version = st_strndup(s, sn);
    if (ok && ex && ex->kind != SJ_NULL) {
        ok = field_i64(ex, &out->exit_ms);
        out->has_exit_ms = ok;
    }
    if (ok && ec && ec->kind != SJ_NULL) {
        ok = sj_as_str(ec, &s, &sn);
        if (ok) out->exit_cause = st_strndup(s, sn);
    }
    sj_free(v);
    if (!ok || !out->version) {
        st_run_free(out);
        return false;
    }
    return true;
}

void st_run_json_pretty(ge_ds *d, const st_run *r)
{
    ge_ds_cat(d, "{\n  \"version\": ");
    ge_json_str(d, r->version, strlen(r->version));
    ge_ds_cat(d, ",\n  \"started_ms\": ");
    ge_ds_int(d, r->started_ms, 0, false);
    ge_ds_cat(d, ",\n  \"exit_ms\": ");
    if (r->has_exit_ms)
        ge_ds_int(d, r->exit_ms, 0, false);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\n  \"exit_cause\": ");
    if (r->exit_cause)
        ge_json_str(d, r->exit_cause, strlen(r->exit_cause));
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, "\n}");
}

bool st_lifecycle_classify(const st_run *p, const char *version, bool has_boot, int64_t boot_ms, st_last_restart *out)
{
    memset(out, 0, sizeof *out);
    if (!p) {
        out->kind = "first_start";
        out->cause = st_strdup("premier démarrage enregistré");
        return out->cause != nullptr;
    }
    bool machine = has_boot && boot_ms > p->started_ms;
    ge_ds c = {0};
    if (strcmp(p->version, version) != 0) {
        out->kind = "update";
        st_ds_printf(&c, "mise à jour (%s → %s)", p->version, version);
    } else if (p->exit_cause) {
        out->kind = "requested";
        ge_ds_cat(&c, p->exit_cause);
    } else if (machine) {
        out->kind = "machine_reboot";
        ge_ds_cat(&c, "la machine a redémarré (coupure de courant, redémarrage demandé ou chien de garde)");
    } else {
        out->kind = "unexpected";
        ge_ds_cat(&c, "arrêt sans message du programme : arrêt du service, plantage ou chien de garde");
    }
    out->cause = st_ds_take(&c);
    out->has_previous_exit_ms = p->has_exit_ms;
    out->previous_exit_ms = p->exit_ms;
    out->previous_version = st_strdup(p->version);
    if (!out->cause || !out->previous_version) {
        st_last_restart_free(out);
        return false;
    }
    return true;
}

void st_last_restart_json(ge_ds *d, const st_last_restart *l)
{
    /* json!(LastRestart) : Value, clés triées */
    ge_ds_cat(d, "{\"cause\":");
    ge_json_str(d, l->cause, strlen(l->cause));
    ge_ds_cat(d, ",\"kind\":");
    ge_json_str(d, l->kind, strlen(l->kind));
    ge_ds_cat(d, ",\"previous_exit_ms\":");
    if (l->has_previous_exit_ms)
        ge_ds_int(d, l->previous_exit_ms, 0, false);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"previous_version\":");
    if (l->previous_version)
        ge_json_str(d, l->previous_version, strlen(l->previous_version));
    else
        ge_ds_cat(d, "null");
    ge_ds_ch(d, '}');
}

bool st_lifecycle_boot_ms(const char *t, size_t n, int64_t *out)
{
    ge_lines it;
    ge_lines_init(&it, t, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (l.n < 6 || memcmp(l.p, "btime ", 6) != 0) continue;
        int64_t s;
        if (!ge_parse_int(ge_sv_trim(ge_sv_of(l.p + 6, l.n - 6)), INT64_MIN, INT64_MAX, &s)) return false;
        *out = gc_wrap_mul(s, 1000);
        return true;
    }
    return false;
}

static void write_run(const char *path, const st_run *r)
{
    ge_ds d = {0};
    st_run_json_pretty(&d, r);
    ge_ds tmp = {0};
    /* path.with_extension("json.tmp") : « etat-programme.json » → « etat-programme.json.tmp » */
    ge_ds_cat(&tmp, path);
    const char *slash = strrchr(path, '/');
    const char *dot = strrchr(slash ? slash + 1 : path, '.');
    if (dot && dot != (slash ? slash + 1 : path)) tmp.len = (size_t)(dot - path), tmp.s[tmp.len] = 0;
    ge_ds_cat(&tmp, ".json.tmp");
    if (!d.oom && !tmp.oom && write_file(tmp.s, d.s, d.len)) (void)rename(tmp.s, path);
    ge_ds_free(&d);
    ge_ds_free(&tmp);
}

bool st_lifecycle_start(const char *state_dir, int64_t started_ms, const char *version, st_last_restart *last)
{
    char *path = join(state_dir, ST_LIFECYCLE_FILE);
    if (!path) return false;
    size_t n = 0;
    char *b = st_read_small(path, LIRE_TOUT, &n);
    st_run prev;
    bool has_prev = b && st_run_parse(b, n, &prev);
    free(b);
    size_t sn = 0;
    char *stat = st_read_small("/proc/stat", 1 << 22, &sn);
    int64_t boot = 0;
    bool has_boot = stat && ge_utf8_valid(stat, sn) && st_lifecycle_boot_ms(stat, sn, &boot);
    free(stat);
    bool ok = st_lifecycle_classify(has_prev ? &prev : nullptr, version, has_boot, boot, last);
    if (has_prev) st_run_free(&prev);
    st_run r = {(char *)version, started_ms, false, 0, nullptr};
    write_run(path, &r);
    free(path);
    return ok;
}

void st_lifecycle_note_exit(const char *state_dir, int64_t now_ms, const char *cause)
{
    char *path = join(state_dir, ST_LIFECYCLE_FILE);
    if (!path) return;
    size_t n = 0;
    char *b = st_read_small(path, LIRE_TOUT, &n);
    st_run r;
    if (b && st_run_parse(b, n, &r)) {
        r.has_exit_ms = true;
        r.exit_ms = now_ms;
        free(r.exit_cause);
        ge_sv c = ge_sv_take_chars(ge_sv_cstr(cause), 200);
        r.exit_cause = st_strndup(c.p, c.n);
        if (r.exit_cause) write_run(path, &r);
        st_run_free(&r);
    }
    free(b);
    free(path);
}

void st_lifecycle_fmt_ms(ge_ds *d, int64_t ms)
{
    /* DateTime::from_timestamp_millis : ±262 143 ans environ */
    const int64_t lim = 8210266876799999LL;
    if (ms > lim || ms < -8334601228800000LL) {
        ge_ds_cat(d, "?");
        return;
    }
    int64_t secs = ms / 1000 - (ms % 1000 < 0);
    time_t t = (time_t)secs;
    struct tm tm;
    if (!localtime_r(&t, &tm)) {
        ge_ds_cat(d, "?");
        return;
    }
    st_ds_printf(d, "%02d/%02d/", tm.tm_mday, tm.tm_mon + 1);
    year4(d, (int64_t)tm.tm_year + 1900, false);
    st_ds_printf(d, " à %02d:%02d", tm.tm_hour, tm.tm_min);
}

bool st_lifecycle_recent_unexpected(const st_last_restart *l, int64_t started_ms, int64_t now_ms)
{
    return l && (strcmp(l->kind, "unexpected") == 0 || strcmp(l->kind, "machine_reboot") == 0) &&
           gc_wrap_sub(now_ms, started_ms) < 86400000;
}
