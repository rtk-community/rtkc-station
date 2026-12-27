/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/maintenance.rs et de `setup::Maintenance` : voir st_maint.h. */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700 /* realpath (POSIX.1-2008 ; glibc le range sous X/Open) */
#include "station/st_maint.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openssl/crypto.h>

#include "station/st_setup.h"
#include "station/st_system.h"
#include "station/st_firmware_unicore.h"
#include "station/st_rxjob.h"
#include "station/st_settings.h"
#include "station/st_update.h"
#include "sm_util.h"
#include "../../station/src/st_util.h"

typedef struct {
    bool serial;
    char *dev; /* device (série) ou address (TCP) */
    bool has_baud;
    uint32_t baud;
} target_t;

struct st_maint {
    struct event *watch;
    st_maint_input_fn pause, resume;
    void *input_arg;
    /* Session ouverte */
    bool open;
    char *pipeline, *label, *opened_at;
    size_t input_idx;
    target_t target;
    char token[12];
    int64_t deadline_ms; /* horloge monotone */
    /* setup::Maintenance : code, port imposé, essais faux, opération en cours */
    char code[12];
    bool has_only;
    target_t only;
    uint32_t fails;
    bool locked;
    int64_t locked_at_ms;
    bool rx_busy;
    /* Mise à jour du firmware : état (`running`, `installed`, `failed`, `refused`) et compte rendu */
    sj *flash;
    struct event_base *base;
    void (*on_close)(void *arg);
    void *on_close_arg;
};

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void target_free(target_t *t)
{
    free(t->dev);
    *t = (target_t){0};
}

static bool target_copy(target_t *d, const target_t *s)
{
    *d = *s;
    d->dev = st_strdup(s->dev);
    return d->dev != nullptr;
}

static void on_watch(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_maint *m = arg;
    if (m->open && mono_ms() > m->deadline_ms && !st_maint_busy(m)) {
        ge_ds e = {0};
        (void)st_maint_close(m, "délai écoulé", &e);
        ge_ds_free(&e);
    }
}

st_maint *st_maint_new(struct event_base *base)
{
    st_maint *m = calloc(1, sizeof *m);
    if (!m) return nullptr;
    m->base = base;
    if (base) {
        m->watch = event_new(base, -1, EV_PERSIST, on_watch, m);
        struct timeval tv = {5, 0};
        if (!m->watch || event_add(m->watch, &tv)) {
            if (m->watch) event_free(m->watch);
            free(m);
            return nullptr;
        }
    }
    return m;
}

static void session_clear(st_maint *m)
{
    free(m->pipeline);
    free(m->label);
    free(m->opened_at);
    target_free(&m->target);
    OPENSSL_cleanse(m->token, sizeof m->token);
    sj_free(m->flash);
    m->flash = nullptr;
    m->pipeline = m->label = m->opened_at = nullptr;
    m->open = false;
}

static void setup_set_none(st_maint *m)
{
    OPENSSL_cleanse(m->code, sizeof m->code);
    target_free(&m->only);
    m->has_only = false;
}

void st_maint_free(st_maint *m)
{
    if (!m) return;
    if (m->watch) event_free(m->watch);
    session_clear(m);
    setup_set_none(m);
    free(m);
}

void st_maint_set_inputs(st_maint *m, st_maint_input_fn pause, st_maint_input_fn resume, void *arg)
{
    m->pause = pause;
    m->resume = resume;
    m->input_arg = arg;
}

static void now_rfc3339(char out[32])
{
    time_t t = time(nullptr);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 32, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static sj *target_json(const target_t *t)
{
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "kind", sj_str(t->serial ? "serial" : "tcp"));
    if (t->serial)
        ok = ok && sj_set(o, "device", sj_str(t->dev)) &&
             sj_set(o, "baud", t->has_baud ? sj_u64(t->baud) : sj_null());
    else
        ok = ok && sj_set(o, "address", sj_str(t->dev));
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_maint_open(st_maint *m, const st_config *cfg, bool has_active, size_t active, const char *pipeline,
                  bool has_input, size_t input, ge_ds *err)
{
    if (m->open) {
        st_ds_printf(err, "la chaîne %s est déjà en maintenance : terminez-la d'abord", m->pipeline);
        return nullptr;
    }
    const st_pipeline *p = nullptr;
    for (size_t i = 0; i < cfg->n_pipelines && !p; i++)
        if (!strcmp(cfg->pipelines[i].id, pipeline)) p = &cfg->pipelines[i];
    if (!p) {
        st_ds_printf(err, "chaîne %s inconnue", pipeline);
        return nullptr;
    }
    bool found = false;
    size_t idx = 0;
    if (has_input) {
        idx = input;
        found = true;
    } else if (has_active && active < p->n_inputs && st_input_role_of(&p->inputs[active]) == ST_ROLE_RECEIVER) {
        idx = active;
        found = true;
    } else {
        for (size_t i = 0; i < p->n_inputs && !found; i++)
            if (st_input_role_of(&p->inputs[i]) == ST_ROLE_RECEIVER) {
                idx = i;
                found = true;
            }
    }
    if (!found) {
        ge_ds_cat(err, "aucune entrée de récepteur");
        return nullptr;
    }
    if (idx >= p->n_inputs) {
        st_ds_printf(err, "entrée %zu inconnue", idx);
        return nullptr;
    }
    const st_input *inp = &p->inputs[idx];
    target_t t = {0};
    if (inp->kind == ST_IN_SERIAL)
        t = (target_t){.serial = true, .dev = st_strdup(inp->device), .has_baud = true, .baud = inp->baud};
    else if (inp->kind == ST_IN_TCP)
        t = (target_t){.serial = false, .dev = st_strdup(inp->address)};
    else {
        ge_ds_cat(err, "cette entrée n'est pas un récepteur raccordé (port série ou TCP) : rien à régler ici");
        return nullptr;
    }
    if (!t.dev) {
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    /* Chaîne suspendue : son port est déjà libre, rien à mettre en pause. */
    bool paused = m->pause && m->pause(m->input_arg, pipeline, idx);
    if (!paused && p->enabled) {
        target_free(&t);
        ge_ds_cat(err, "entrée introuvable dans la station");
        return nullptr;
    }
    char token[12];
    ge_ds label = {0};
    st_input_label(&label, inp);
    target_t only = {0};
    if (!st_setup_new_code(token) || !label.s || !target_copy(&only, &t)) {
        target_free(&t);
        ge_ds_free(&label);
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    setup_set_none(m);
    memcpy(m->code, token, sizeof token);
    m->only = only;
    m->has_only = true;
    st_log("warn", "station_core::maintenance",
           "maintenance du récepteur ouverte : chaîne %s, %s (lecture suspendue)", pipeline, label.s);
    char at[32];
    now_rfc3339(at);
    m->open = true;
    m->pipeline = st_strdup(pipeline);
    m->input_idx = idx;
    m->target = t;
    m->label = st_ds_take(&label);
    memcpy(m->token, token, sizeof token);
    m->deadline_ms = mono_ms() + (int64_t)ST_MAINT_TIMEOUT_S * 1000;
    m->opened_at = st_strdup(at);
    sj *o = sj_obj();
    bool ok = o && m->pipeline && m->label && m->opened_at && sj_set(o, "token", sj_str(token)) &&
              sj_set(o, "pipeline", sj_str(pipeline)) && sj_set(o, "input_index", sj_u64(idx)) &&
              sj_set(o, "input", target_json(&m->target)) && sj_set(o, "label", sj_str(m->label)) &&
              sj_set(o, "expires_in_s", sj_u64(ST_MAINT_TIMEOUT_S));
    OPENSSL_cleanse(token, sizeof token);
    if (!ok) {
        sj_free(o);
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    return o;
}

bool st_maint_token_ok(st_maint *m, const char *given)
{
    if (!m->open) return false;
    ge_ds a = {0}, b = {0};
    st_setup_normalize_code(&a, given, strlen(given));
    st_setup_normalize_code(&b, m->token, strlen(m->token));
    bool ok = a.s && b.s && sm_ct_eq(a.s, a.len, b.s, b.len);
    if (a.s) OPENSSL_cleanse(a.s, a.len);
    if (b.s) OPENSSL_cleanse(b.s, b.len);
    ge_ds_free(&a);
    ge_ds_free(&b);
    return ok;
}

/* `busy()` : assistant ou firmware en cours. */
static bool flash_running(const st_maint *m)
{
    const sj *s = m->open && m->flash ? sj_get(m->flash, "state") : nullptr;
    const char *p;
    size_t n;
    return s && sj_as_str(s, &p, &n) && n == 7 && !memcmp(p, "running", 7);
}

bool st_maint_busy(st_maint *m) { return m->rx_busy || flash_running(m); }

bool st_maint_extend(st_maint *m, uint64_t *secs)
{
    if (!m->open) return false;
    m->deadline_ms = mono_ms() + (int64_t)ST_MAINT_TIMEOUT_S * 1000;
    *secs = ST_MAINT_TIMEOUT_S;
    return true;
}

bool st_maint_close(st_maint *m, const char *why, ge_ds *err)
{
    if (st_maint_busy(m)) {
        ge_ds_cat(err, "une opération sur le récepteur est en cours : attendez sa fin");
        return false;
    }
    if (!m->open) {
        ge_ds_cat(err, "aucune maintenance ouverte");
        return false;
    }
    setup_set_none(m);
    if (m->on_close) m->on_close(m->on_close_arg);
    if (m->resume) (void)m->resume(m->input_arg, m->pipeline, m->input_idx);
    st_log("warn", "station_core::maintenance", "maintenance du récepteur terminée (%s) : chaîne %s, lecture reprise",
           why, m->pipeline);
    session_clear(m);
    return true;
}

sj *st_maint_status(st_maint *m)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    bool ok;
    if (!m->open)
        ok = sj_set(o, "open", sj_bool(false));
    else {
        int64_t left = m->deadline_ms - mono_ms();
        ok = sj_set(o, "open", sj_bool(true)) && sj_set(o, "pipeline", sj_str(m->pipeline)) &&
             sj_set(o, "input_index", sj_u64(m->input_idx)) && sj_set(o, "label", sj_str(m->label)) &&
             sj_set(o, "opened_at_utc", sj_str(m->opened_at)) &&
             sj_set(o, "remaining_s", sj_u64(left > 0 ? (uint64_t)(left / 1000) : 0)) &&
             sj_set(o, "flash", m->flash ? sj_clone(m->flash) : sj_null());
    }
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

/* ---- setup::Maintenance ---------------------------------------------------------------------- */
int st_maint_setup_check(st_maint *m, const char *header, const char **code, const char **msg)
{
    ge_ds given = {0}, want = {0};
    st_setup_normalize_code(&given, header ? header : "", header ? strlen(header) : 0);
    st_setup_normalize_code(&want, m->code, strlen(m->code));
    int st = 0;
    if (want.len == 0) {
        st = 403;
        *code = "maintenance_closed";
        *msg = "maintenance du récepteur fermée : rouvrez-la avec votre code";
    } else if (!(given.s && want.s && sm_ct_eq(given.s, given.len, want.s, want.len))) {
        /* Comparaison en temps constant ; le bon code passe même pendant une attente imposée. */
        if (m->locked && mono_ms() - m->locked_at_ms < 30000) {
            st = 429;
            *code = "setup_locked";
            *msg = "trop de codes faux : réessayez dans 30 s";
        } else {
            if (m->locked) {
                m->fails = 0;
                m->locked = false;
            }
            m->fails++;
            if (m->fails >= 5) {
                m->locked = true;
                m->locked_at_ms = mono_ms();
            }
            st = 403;
            *code = "setup_code";
            *msg = "code de mise en route incorrect (il est affiché dans le journal de la station)";
        }
    }
    if (given.s) OPENSSL_cleanse(given.s, given.len);
    if (want.s) OPENSSL_cleanse(want.s, want.len);
    ge_ds_free(&given);
    ge_ds_free(&want);
    return st;
}

static bool same_path(const char *x, const char *y)
{
    if (!strcmp(x, y)) return true;
    char *a = realpath(x, nullptr), *b = realpath(y, nullptr);
    bool r = !strcmp(a ? a : x, b ? b : y);
    free(a);
    free(b);
    return r;
}

bool st_maint_quick_deadline(st_maint *m, sj *opening)
{
    if (!m->open) return false;
    m->deadline_ms = mono_ms() + 30000;
    return sj_set(opening, "expires_in_s", sj_u64(30));
}

bool st_maint_configure_target(const st_maint *m, const char *device, uint32_t baud)
{
    return m->open && m->has_only && m->only.serial && m->only.has_baud && m->only.baud == baud &&
           device && !strcmp(m->only.dev, device);
}

bool st_maint_setup_allowed(st_maint *m, bool serial, const char *dev)
{
    if (!m->has_only) return true;
    if (m->only.serial != serial) return false;
    if (serial) return same_path(m->only.dev, dev);
    ge_sv a = ge_sv_trim(ge_sv_cstr(m->only.dev)), b = ge_sv_trim(ge_sv_cstr(dev));
    return a.n == b.n && memcmp(a.p, b.p, a.n) == 0;
}

bool st_maint_rx_try_lock(st_maint *m)
{
    /* Une relance attend la fin du réglage précédent : aucun autre ne la repousse. */
    if (m->rx_busy || st_firmware_closed()) return false;
    m->rx_busy = true;
    return true;
}

void st_maint_rx_unlock(st_maint *m) { m->rx_busy = false; }

/* ---- Maint::flash (maintenance.rs) ----------------------------------------------------------- */

static sj *now_secs(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    st_utc t = {(int64_t)ts.tv_sec, 0};
    ge_ds d = {0};
    st_rxj_utc_serde(&d, t);
    sj *v = sj_strn(d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    return v;
}

static void flash_done(void *ctx, bool ok, const sj *v, const char *err)
{
    st_maint *m = ctx;
    if (!m->open) return;
    sj *f = m->flash ? m->flash : sj_obj();
    m->flash = nullptr;
    if (!f) return;
    if (ok) {
        const sj *st = sj_get(v, "state");
        (void)sj_set(f, "state", st ? sj_clone(st) : sj_null());
        (void)sj_set(f, "result", sj_clone(v));
    } else {
        sj *r = sj_obj();
        if (r) (void)sj_set(r, "reason", sj_str(err ? err : ""));
        (void)sj_set(f, "state", sj_str("refused"));
        (void)sj_set(f, "result", r);
    }
    (void)sj_set(f, "finished_at_utc", now_secs());
    m->flash = f;
}

sj *st_maint_flash(st_maint *m, const char *config_dir, const char *file_name, const uint8_t *bytes, size_t n,
                   const char *expect_version, ge_ds *err)
{
    size_t fl = strlen(file_name);
    const char *brand = nullptr;
    if (fl >= 4) {
        char low[5];
        for (int k = 0; k < 4; k++) {
            char c = file_name[fl - 4 + k];
            low[k] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        }
        low[4] = 0;
        brand = !strcmp(low, ".suf") ? "septentrio" : !strcmp(low, ".pkg") ? "unicore" : nullptr;
    }
    if (!brand) {
        ge_ds_cat(err, "fichier .suf (Septentrio) ou .pkg (Unicore) attendu ; u-blox : u-center pour l'instant");
        return nullptr;
    }
    if (strchr(file_name, '/') || strstr(file_name, "..") || n == 0) {
        ge_ds_cat(err, "fichier invalide");
        return nullptr;
    }
    if (!m->open) {
        ge_ds_cat(err, "aucune maintenance ouverte");
        return nullptr;
    }
    if (flash_running(m)) {
        ge_ds_cat(err, "une mise à jour est déjà en cours");
        return nullptr;
    }
    /* Propre au C : aucune écriture ne commence quand la Station s'arrête, ou quand un changement
     * attend son redémarrage (à la main après un appairage dont la confirmation est perdue). */
    if (st_firmware_closed()) {
        ge_ds_cat(err, "la Station s'arrête ou redémarre : réessayez ensuite, rien n'a été envoyé au récepteur");
        return nullptr;
    }
    if (st_write_permit_taken()) {
        ge_ds_cat(err, "un changement enregistré attend le redémarrage de la Station : réessayez après ce "
                       "redémarrage, à demander dans la page Système s'il ne vient pas de lui-même ; rien n'a "
                       "été envoyé au récepteur");
        return nullptr;
    }
    ge_ds t = {0};
    uint32_t baud = 0;
    if (m->target.serial) {
        ge_ds_cat(&t, m->target.dev);
        baud = m->target.has_baud ? m->target.baud : 115200;
    } else {
        st_ds_printf(&t, "tcp:%s", m->target.dev);
    }
    /* Un flash est long (plusieurs minutes) : la maintenance est prolongée d'autant. */
    m->deadline_ms = mono_ms() + (int64_t)ST_MAINT_TIMEOUT_S * 1000;
    char sha[65];
    st_upd_sha256_hex(bytes, n, sha);
    sj *f = sj_obj();
    bool ok = f && sj_set(f, "state", sj_str("running")) && sj_set(f, "file", sj_str(file_name)) &&
              sj_set(f, "size", sj_u64(n)) && sj_set(f, "sha256", sj_str(sha)) && sj_set(f, "brand", sj_str(brand)) &&
              sj_set(f, "started_at_utc", now_secs());
    char *product = !strcmp(brand, "unicore") ? st_fwu_pkg_product(bytes, n) : nullptr;
    uint8_t *copy = malloc(n);
    sj *resp = sj_obj();
    ok = ok && copy && resp && sj_set(resp, "started", sj_bool(true)) && sj_set(resp, "brand", sj_str(brand)) &&
         sj_set(resp, "product", product ? sj_str(product) : sj_null());
    free(product);
    if (ok) {
        memcpy(copy, bytes, n);
        sj_free(m->flash);
        m->flash = f;
        f = nullptr;
        ok = st_rxj_flash_start(m->base, brand, file_name, copy, n, t.s, baud, expect_version, config_dir, flash_done,
                                m);
        copy = nullptr;
        if (!ok) {
            sj_free(m->flash);
            m->flash = nullptr;
        }
    }
    free(copy);
    sj_free(f);
    ge_ds_free(&t);
    if (!ok) {
        sj_free(resp);
        ge_ds_cat(err, "mémoire épuisée");
        return nullptr;
    }
    return resp;
}

void st_maint_set_on_close(st_maint *m, void (*fn)(void *arg), void *arg)
{
    m->on_close = fn;
    m->on_close_arg = arg;
}
