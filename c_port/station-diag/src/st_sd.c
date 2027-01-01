/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Point 6 de la tranche 2 : tâches et état tenus avec l'API. Voir st_sd.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_sd.h"

#include <stdlib.h>
#include <string.h>

#include "station/st_agents.h"
#include "station/st_update.h"
#include "station/st_backup.h"
#include "station/st_diag_run.h"
#include "station/st_horloge.h"
#include "station/st_monitor_run.h"
#include "station/st_shared.h"
#include "station/st_pilier.h"
#include "station/st_secours.h"
#include "station/st_settings.h"
#include "station/st_reports.h"
#include "station/st_system.h"
#include "sd_diag_int.h"
#include "sd_util.h"
#include "../../station/src/st_util.h"

typedef struct {
    st_pilier_task *t;
    char *chain, *reference;
} ptask;

struct st_sd {
    struct event_base *base;
    const st_config *cfg;
    char *dir, *config_path;
    int64_t started_ms;
    st_pilier *pilier;
    ptask *pt;
    size_t n_pt;
    char *state_dir;
    struct event *restart_ev;
    st_sd_maint maint;
    st_bk_loop *backup;
    st_ag_task *agents;
    st_dg_task *diag;
    const st_shared *shared;
    const st_mon_state *mon;
};

/* ---- lifecycle ------------------------------------------------------------------------- */
static struct {
    bool has;
    st_last_restart l;
    sj *json;
    int exit_code;
} LIFE;

void st_sd_keep_last_restart(st_last_restart *l)
{
    if (LIFE.has) st_last_restart_free(&LIFE.l);
    sj_free(LIFE.json);
    LIFE.l = *l;
    LIFE.has = true;
    ge_ds d = {0};
    st_last_restart_json(&d, l);
    LIFE.json = d.s ? sj_parse(d.s, d.len) : nullptr;
    ge_ds_free(&d);
    *l = (st_last_restart){0};
}

const sj *st_sd_last_restart(void) { return LIFE.json; }

const st_last_restart *st_sd_recent_unexpected(int64_t started_ms, int64_t now)
{
    return LIFE.has && st_lifecycle_recent_unexpected(&LIFE.l, started_ms, now) ? &LIFE.l : nullptr;
}

int st_sd_exit_code(void) { return LIFE.exit_code; }

/* Propre au C : sortie demandée pendant l'écriture du firmware d'un récepteur (st_firmware_writing).
 * Elle attend la fin de l'écriture, regardée chaque seconde ; la page et les flux continuent. Une
 * relance, d'où qu'elle vienne, attend aussi la fin d'un réglage de récepteur ; un arrêt demandé par
 * un signal, non. */
static st_sd_maint MAINT; /* celle de l'API en service (st_sd_set_maint) */

static bool occupe(bool stop)
{
    return st_firmware_writing() || (!stop && MAINT.busy && MAINT.busy(MAINT.ctx));
}

static struct {
    struct event_base *base;
    char *state_dir, *cause; /* cause nulle : rien n'est noté */
    int code;
    bool armed, stop; /* stop : arrêt demandé par un signal, il l'emporte sur une relance */
} WAIT;

static void wait_clear(void)
{
    free(WAIT.state_dir);
    free(WAIT.cause);
    WAIT.state_dir = WAIT.cause = nullptr;
    WAIT.base = nullptr;
    WAIT.armed = WAIT.stop = false;
    st_firmware_close(false);
}

static void wait_cb(evutil_socket_t fd, short what, void *arg);

static bool wait_arm(struct event_base *base)
{
    /* Arrêt par systemd : délai prolongé tant que l'écriture dure (il tuerait le programme à 90 s). */
    if (WAIT.stop) st_sd_notify("EXTEND_TIMEOUT_USEC=60000000");
    const struct timeval tv = {1, 0};
    return event_base_once(base, -1, EV_TIMEOUT, wait_cb, nullptr, &tv) == 0;
}

static void wait_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    (void)arg;
    if (!WAIT.armed) return; /* un arrêt est passé avant */
    if (occupe(WAIT.stop) && wait_arm(WAIT.base)) return;
    if (WAIT.cause) st_lifecycle_note_exit(WAIT.state_dir ? WAIT.state_dir : "", st_now_ms(), WAIT.cause);
    LIFE.exit_code = WAIT.code;
    event_base_loopbreak(WAIT.base);
    wait_clear();
}

/* Vrai si la sortie est remise à la fin de l'écriture ou du réglage. */
static bool wait_receiver(struct event_base *base, const char *state_dir, int code, const char *cause, bool stop)
{
    if (!occupe(stop)) {
        if (WAIT.armed) wait_clear();
        return false;
    }
    if (WAIT.armed && (WAIT.stop || !stop)) return true; /* déjà demandée */
    st_log("warn", "station_core::lifecycle",
           "%s demandé pendant %s : attente de sa fin", stop ? "arrêt" : "redémarrage",
           st_firmware_writing() ? "l'écriture du firmware d'un récepteur" : "le réglage d'un récepteur");
    bool armed = WAIT.armed;
    wait_clear();
    WAIT.base = base;
    WAIT.code = code;
    WAIT.stop = stop;
    WAIT.state_dir = state_dir ? st_strdup(state_dir) : nullptr;
    WAIT.cause = cause ? st_strdup(cause) : nullptr;
    WAIT.armed = armed || wait_arm(base);
    if (!WAIT.armed) wait_clear();
    /* Aucune autre écriture, aucun autre réglage ne commence avant la sortie : elle la repousserait encore. */
    st_firmware_close(WAIT.armed);
    return WAIT.armed;
}

void st_sd_exit(struct event_base *base, const char *state_dir, int code, const char *cause)
{
    if (wait_receiver(base, state_dir, code, cause, false)) return;
    st_lifecycle_note_exit(state_dir, st_now_ms(), cause);
    LIFE.exit_code = code;
    event_base_loopbreak(base);
}

void st_sd_stop(struct event_base *base)
{
    if (wait_receiver(base, nullptr, 0, nullptr, true)) return;
    event_base_loopbreak(base);
}

void st_sd_exit_now(struct event_base *base, int code)
{
    if (wait_receiver(base, nullptr, code, nullptr, false)) return;
    LIFE.exit_code = code;
    event_base_loopbreak(base);
}

static void free_life(void)
{
    if (LIFE.has) st_last_restart_free(&LIFE.l);
    sj_free(LIFE.json);
    LIFE.has = false;
    LIFE.json = nullptr;
}

static void restart_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_sd *s = arg;
    st_sd_exit(s->base, s->state_dir, 76, "redémarrage demandé depuis la page");
}

bool st_sd_restart_in(st_sd *s, int64_t ms)
{
    if (!s->restart_ev) s->restart_ev = evtimer_new(s->base, restart_cb, s);
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000 * 1000)};
    return s->restart_ev && evtimer_add(s->restart_ev, &tv) == 0;
}

void st_sd_monitor_beat(size_t n_pipes, const st_mon_alerts *alerts)
{
    st_sd_notify("WATCHDOG=1");
    ge_ds d = {0};
    size_t na = alerts ? alerts->n : 0;
    st_ds_printf(&d, "STATUS=%zu chaîne(s), %zu alerte(s)", n_pipes, na);
    const st_mon_alert *pick = nullptr;
    for (size_t k = 0; k < na; k++)
        if (!strcmp(alerts->v[k].level, "critical")) {
            pick = &alerts->v[k];
            break;
        }
    if (!pick && na) pick = &alerts->v[0];
    if (pick) {
        ge_ds_cat(&d, " — ");
        ge_ds_sv(&d, ge_sv_take_chars(ge_sv_cstr(pick->message), 80));
    }
    st_sd_notify(d.s ? d.s : "");
    ge_ds_free(&d);
}

const char *st_sd_state_dir(const st_sd *s) { return s->state_dir; }

int st_sd_backup_now(st_sd *s, ge_ds *err)
{
    if (!s || !s->backup) return -1;
    int k = st_backup_loop_now(s->backup, err);
    return k < 0 ? -2 : k;
}

bool st_sd_backup_busy(const st_sd *s) { return s && st_backup_loop_busy(s->backup); }

/* ---- Maintenance ------------------------------------------------------------------------ */
void st_sd_set_maint(st_sd *s, st_sd_maint m)
{
    s->maint = m;
    MAINT = m;
}

sj *st_sd_maint_status(st_sd *s)
{
    if (s->maint.status) return s->maint.status(s->maint.ctx);
    sj *o = sj_obj();
    if (o && sj_set(o, "open", sj_bool(false))) return o;
    sj_free(o);
    return nullptr;
}

bool st_sd_maint_busy(st_sd *s) { return s->maint.busy && s->maint.busy(s->maint.ctx); }

size_t st_sd_pilier_tasks(const st_sd *s) { return s->n_pt; }

const char *st_sd_pilier_stream(const st_sd *s, size_t k, bool reference)
{
    if (k >= s->n_pt) return nullptr;
    return reference ? s->pt[k].reference : s->pt[k].chain;
}

bool st_sd_pilier_task_frame(st_sd *s, size_t k, bool reference, const uint8_t *raw, size_t n, int64_t now)
{
    return k < s->n_pt && st_pilier_task_frame(s->pt[k].t, reference, raw, n, now);
}

/* ---- diag::storage_paths ---------------------------------------------------------------- */
void st_sd_paths_free(st_sd_path *p, size_t n)
{
    for (size_t k = 0; k < n; k++) free(p[k].path);
    free(p);
}

static bool add_path(st_sd_path **v, size_t *n, const char *label, const char *path)
{
    st_sd_path *nv = realloc(*v, (*n + 1) * sizeof *nv);
    if (!nv) return false;
    *v = nv;
    nv[*n].label = label;
    nv[*n].path = st_strdup(path);
    if (!nv[*n].path) return false;
    (*n)++;
    return true;
}

bool st_sd_storage_paths(const st_config *cfg, const char *base, st_sd_path **out, size_t *n)
{
    st_sd_path *v = nullptr;
    size_t k = 0;
    const char *sd = getenv("STATION_BASE_DIR");
    bool ok = add_path(&v, &k, "configuration", base) && add_path(&v, &k, "state", sd ? sd : base);
    for (size_t i = 0; ok && i < cfg->n_pipelines; i++)
        for (size_t j = 0; ok && j < cfg->pipelines[i].n_outputs; j++) {
            const st_output *o = &cfg->pipelines[i].outputs[j];
            const char *label = o->kind == ST_OUT_FILE ? "recordings" : o->kind == ST_OUT_RINEX ? "archives" : nullptr;
            if (!label || !o->dir) continue;
            ge_ds p = {0};
            sd_join(&p, base, o->dir);
            ok = add_path(&v, &k, label, p.s ? p.s : "");
            ge_ds_free(&p);
        }
    if (!ok) {
        st_sd_paths_free(v, k);
        return false;
    }
    *out = v;
    *n = k;
    return true;
}

sj *st_sd_system_info(st_sd *s, const char *edition_code, const char *edition_name, int64_t now)
{
    st_system_ctx c = {.state_dir = s->state_dir,
                       .config_path = s->config_path,
                       .edition_code = edition_code,
                       .edition_name = edition_name,
                       .version = ST_STATION_VERSION,
                       .started_ms = s->started_ms,
                       .now_ms = now,
                       .last_restart = LIFE.json};
    return st_system_info(&c);
}

/* `lib.rs` : un contrôle de position par chaîne active qui a `[pipeline.monitor]`. */
static bool start_pilier(st_sd *s)
{
    s->pilier = st_pilier_new();
    if (!s->pilier) return false;
    const st_config *c = s->cfg;
    s->pt = calloc(c->n_pipelines + 1, sizeof *s->pt);
    if (!s->pt) return false;
    for (size_t k = 0; k < c->n_pipelines; k++) {
        const st_pipeline *p = &c->pipelines[k];
        if (!p->enabled || !p->has_monitor) continue;
        double rpos[3], exp[3];
        bool has_rpos = false;
        for (size_t j = 0; j < c->n_pipelines; j++)
            if (strcmp(c->pipelines[j].id, p->monitor_reference) == 0) {
                has_rpos = c->pipelines[j].has_station && st_station_position_ecef(&c->pipelines[j].station, rpos);
                break;
            }
        bool has_exp = p->has_station && st_station_position_ecef(&p->station, exp);
        st_pilier_task *t = nullptr;
        if (!st_pilier_task_new(s->pilier, p->id, p->monitor_reference, has_exp ? exp : nullptr,
                                has_rpos ? rpos : nullptr, st_pilier_window_ms(), &t))
            return false;
        if (!t) continue;
        ptask *q = &s->pt[s->n_pt++];
        q->t = t;
        q->chain = st_strdup(p->id);
        q->reference = st_strdup(p->monitor_reference);
        if (!q->chain || !q->reference) return false;
    }
    return true;
}

st_sd *st_sd_new(struct event_base *base, const st_config *cfg, const char *dir, const char *config_path,
                 int64_t started_ms)
{
    st_sd *s = calloc(1, sizeof *s);
    if (!s) return nullptr;
    s->base = base;
    s->cfg = cfg;
    s->started_ms = started_ms;
    s->dir = st_strdup(dir);
    s->config_path = st_strdup(config_path);
    s->state_dir = st_strdup(getenv("STATION_BASE_DIR") ? getenv("STATION_BASE_DIR") : dir);
    st_log_init();
    if (!s->dir || !s->config_path || !s->state_dir || !start_pilier(s)) {
        st_sd_free(s);
        return nullptr;
    }
    /* Sauvegarde automatique chiffrée (jalon 10) : dossiers des sorties fichiers exclus. */
    if (cfg->has_backup) {
        const st_backup_config *b = &cfg->backup;
        char **ex = calloc(cfg->n_pipelines * 8 + 1, sizeof *ex);
        size_t nex = 0;
        for (size_t i = 0; ex && i < cfg->n_pipelines; i++)
            for (size_t j = 0; j < cfg->pipelines[i].n_outputs; j++) {
                const st_output *o = &cfg->pipelines[i].outputs[j];
                if ((o->kind != ST_OUT_FILE && o->kind != ST_OUT_RINEX) || !o->dir) continue;
                char **nv = realloc(ex, (nex + 2) * sizeof *nv);
                if (!nv) break;
                ex = nv;
                ge_ds p = {0};
                sd_join(&p, dir, o->dir);
                ex[nex++] = st_ds_take(&p);
            }
        ge_ds m = {0};
        st_ds_printf(&m, "sauvegarde chiffrée toutes les %u h", b->every_h);
        if (b->dir) st_ds_printf(&m, ", copie dans %s", b->dir);
        if (b->remote) st_ds_printf(&m, ", dépôt %s", b->remote);
        st_log("info", "station_core", "%s", m.s ? m.s : "");
        ge_ds_free(&m);
        s->backup = st_backup_loop_start(base, b, cfg->name ? cfg->name : "", dir, s->state_dir,
                                         (const char *const *)ex, nex);
        for (size_t k = 0; k < nex; k++) free(ex[k]);
        free(ex);
        const char **nf = nullptr;
        size_t n_nf = 0;
        if (s->backup && (!st_backup_config_files(cfg, config_path, &nf, &n_nf) ||
                          !st_backup_loop_files(s->backup, nf, n_nf)))
            st_log("warn", "station_core", "sauvegarde : fichiers nommés par la configuration non suivis (mémoire)");
        free(nf);
    }
    return s;
}

void st_sd_free(st_sd *s)
{
    if (!s) return;
    for (size_t k = 0; k < s->n_pt; k++) {
        st_pilier_task_free(s->pt[k].t);
        free(s->pt[k].chain);
        free(s->pt[k].reference);
    }
    free(s->pt);
    st_pilier_free(s->pilier);
    if (s->restart_ev) event_free(s->restart_ev);
    MAINT = (st_sd_maint){0};
    st_backup_loop_stop(s->backup);
    st_agents_stop(s->agents);
    st_diag_stop(s->diag);
    free(s->state_dir);
    free_life();
    st_log_clear();
    free(s->dir);
    free(s->config_path);
    free(s);
}

/* ---- agents.rs : `collect(shared)` ----------------------------------------------------- */
/* Allocations d'un relevé, rendues après le pas. */
typedef struct {
    void **v;
    size_t n, cap;
    bool ok;
    sj *notices,*unknown;
    st_ag_fleet fleet; /* contexte du réseau lu (FleetContext) */
} ag_scratch;

static void *keep(ag_scratch *k, void *p)
{
    if (!p) {
        k->ok = false;
        return nullptr;
    }
    if (k->n == k->cap) {
        size_t nc = k->cap ? k->cap * 2 : 32;
        void **nv = realloc(k->v, nc * sizeof *nv);
        if (!nv) {
            free(p);
            k->ok = false;
            return nullptr;
        }
        k->v = nv;
        k->cap = nc;
    }
    k->v[k->n++] = p;
    return p;
}

static void ag_release(void *ctx, void *scratch)
{
    (void)ctx;
    ag_scratch *k = scratch;
    if (!k) return;
    for (size_t i = 0; i < k->n; i++) free(k->v[i]);
    free(k->v);
    sj_free(k->notices);sj_free(k->unknown);
    st_ag_fleet_clear(&k->fleet);
    free(k);
}

#include "station/st_hub_avis.h"
#include "station/st_notify.h"
static bool ag_collect(void *ctx, int64_t now, st_ag_obs *o, void **scratch)
{
    st_sd *s = ctx;
    ag_scratch *k = calloc(1, sizeof *k);
    if (!k) return false;
    k->ok = true;
    *scratch = k;
    *o = (st_ag_obs){.t_ms = now};
    const st_mon_host *h = nullptr;
    const st_mon_pipe *mp = nullptr;
    size_t nmp = 0;
    const st_mon_alerts *al = nullptr;
    if (s->mon) st_mon_view(s->mon, &h, &mp, &nmp, &al);
    if (h) {
        o->host = (st_ag_host){.has_temp = h->temp_c.has,
                               .temp_c = h->temp_c.v,
                               .has_disk = h->disk_used_pct.has,
                               .disk_used_pct = h->disk_used_pct.v,
                               .has_cpu = h->cpu_pct.has,
                               .cpu_pct = h->cpu_pct.v,
                               .has_rss = h->station_rss_mb.has,
                               .rss_mb = h->station_rss_mb.v,
                               .has_clock = h->has_clock_synced,
                               .clock_synced = h->clock_synced,
                               .power = h->power,
                               .n_power = h->n_power};
    }
    size_t np = 0;
    const st_pipeline_status *pp = s->shared ? st_shared_pipelines(s->shared, &np) : nullptr;
    int64_t mono = st_mono_ms();
    st_ag_chain *cs = np ? keep(k, calloc(np, sizeof *cs)) : nullptr;
    for (size_t i = 0; k->ok && i < np; i++) {
        const st_pipeline_status *p = &pp[i];
        st_ag_chain *c = &cs[i];
        const st_input_status *inp =
            p->has_active_input && p->active_input < p->n_inputs ? &p->inputs[p->active_input] : nullptr;
        bool all_disabled = p->n_inputs > 0;
        uint64_t conn = 0;
        for (size_t j = 0; j < p->n_inputs; j++) {
            if (strcmp(p->inputs[j].state, "disabled")) all_disabled = false;
            conn += p->inputs[j].connections;
        }
        const st_mon_pipe *m = nullptr;
        for (size_t j = 0; j < nmp && !m; j++)
            if (!strcmp(mp[j].id, p->id)) m = &mp[j];
        *c = (st_ag_chain){.id = p->id,
                           .group = p->antenna_group,
                           .suspended = all_disabled,
                           .input_state = inp ? inp->state : nullptr,
                           .input_connections = conn,
                           .has_latency = p->obs.has_latency_ms,
                           .latency_ms = p->obs.latency_ms,
                           .has_offset = p->obs.has_receiver_offset_m,
                           .receiver_offset_m = p->obs.receiver_offset_m,
                           .has_auto = p->has_autonomous,
                           .autonomous = p->autonomous_position,
                           .muette = m && st_mon_pipe_muette(m)};
        if (s->pilier) c->ecart = st_pilier_ecart(s->pilier, p->id, now, c->ecart_enu, &c->ecart_ref);
        if (inp && inp->has_last_frame_ms) {
            c->has_age = true;
            c->last_frame_age_s = (double)sd_age_trame_ms(inp, now, mono) / 1000.0;
        } else if (m && m->last_frame_age_s.has) {
            c->has_age = true;
            c->last_frame_age_s = (double)m->last_frame_age_s.v;
        }
        st_ag_kv *sats = p->obs.n_satellites ? keep(k, calloc(p->obs.n_satellites, sizeof *sats)) : nullptr;
        for (size_t j = 0; sats && j < p->obs.n_satellites; j++)
            sats[j] = (st_ag_kv){p->obs.satellites[j].key, (double)p->obs.satellites[j].n};
        c->sats = sats;
        c->n_sats = sats ? p->obs.n_satellites : 0;
        st_ag_kv *cn0 = nullptr;
        size_t ncn0 = 0;
        if (!st_ag_cn0_by_band(p->sky, p->n_sky, &cn0, &ncn0)) {
            k->ok = false;
            break;
        }
        if (cn0) (void)keep(k, cn0);
        for (size_t j = 0; j < ncn0; j++) (void)keep(k, (void *)cn0[j].key);
        c->cn0 = cn0;
        c->n_cn0 = ncn0;
        st_ag_out *outs = p->n_outputs ? keep(k, calloc(p->n_outputs, sizeof *outs)) : nullptr;
        for (size_t j = 0; outs && j < p->n_outputs; j++) {
            char *host = nullptr;
            const char *kind = st_ag_out_kind_host(p->outputs[j].label, &host);
            if (host) (void)keep(k, host);
            outs[j] = (st_ag_out){.kind = kind,
                                  .label = p->outputs[j].label,
                                  .host = host,
                                  .state = p->outputs[j].state,
                                  .last_error = p->outputs[j].last_error};
        }
        c->outputs = outs;
        c->n_outputs = outs ? p->n_outputs : 0;
    }
    o->chains = cs;
    o->n_chains = cs ? np : 0;
    st_place_etat *place = s->shared && st_shared_place(s->shared) ? keep(k, calloc(1, sizeof *place)) : nullptr;
    if (place) st_place_lire(st_shared_place(s->shared), place);
    if (place && place->connu && place->niveau != ST_PLACE_BIEN) o->place = place;
    o->maj = st_upd_suspension();
    st_secours_cond sc[2];
    for (size_t j = 0, n = st_secours_conditions(sc); j < n; j++) {
        if (strcmp(sc[j].key, "config") != 0) continue;
        o->config = keep(k, st_strdup(sc[j].message));
        o->config_niveau = sc[j].level;
    }
    /* Première liaison au hub (`shared.hub.first()`) : reliée si son état est `ok`, contexte du
     * réseau lu comme `FleetContext` (refusé : aucun), verdict du contrôle de position. Liaison
     * pas encore en marche : configurée, pas reliée. */
    if (s->cfg->n_hub > 0) {
        o->hub = (st_ag_hub){.configured = true, .has_linked = true, .linked = false};
        bool linked = false;
        const sj *fleet = nullptr;
        const char *verdict = nullptr;
        size_t vn = 0;
        if (s->shared && st_shared_hub_agents(s->shared, &linked, &fleet, &verdict, &vn)) {
            o->hub.linked = linked;
            if (fleet && st_ag_fleet_parse(fleet, &k->fleet)) o->hub.fleet = &k->fleet;
        }
        if(s->shared){
            sj *snap=st_shared_snapshot((st_shared *)s->shared,now);
            sj *hubs=sj_get_mut(snap,"hubs");
            o->hub.notices=k->notices=st_shared_notices(s->shared,hubs,nullptr,nullptr,now,false);
            o->hub.unknown=k->unknown=sj_obj();
            for(size_t j=0;j<sj_len(hubs);j++){
                const sj *h=sj_at(hubs,j),*res=sj_get(h,"resources");
                const char *chain=st_avis_str(h,"pipeline"),*url=st_avis_str(h,"url");
                static const char *classes[]={"hub.quarantine","position.hub_offset","position.hub_corrected"};
                for(size_t z=0;z<3;z++){
                    const sj *r=sj_get(res,z?"position_check":"status"),*b=sj_get(r,"body");
                    int64_t fetched=st_avis_num(r,"fetched_ms"),ttl=st_avis_num(r,"stale_after_s");
                    bool unknown=fetched<=0||fetched>now||(now-fetched)/1000>=ttl||!*st_avis_str(b,z?"verdict":"state");
                    for(size_t k2=0;k2<sj_len(k->notices);k2++){
                        const sj *no=sj_at(k->notices,k2);
                        if(strcmp(chain,st_avis_str(no,"chain"))||strcmp(url,st_avis_str(no,"hub")))continue;
                        const char *kind=st_avis_str(no,"kind");
                        if(!strcmp(st_avis_str(no,"level"),"unknown")&&
                            !strcmp(kind,z==0?"quarantine":z==1?"unknown":"corrected"))unknown=true;
                    }
                    if(unknown){
                        ge_ds key={0};st_ds_printf(&key,"agents:%s@%s:%s",classes[z],chain,url);
                        if(key.s){sj_set(k->unknown,key.s+7,sj_bool(true));st_notify_inconnue(key.s+7);}
                        ge_ds_free(&key);
                    }
                }
            }
            sj_free(snap);
        }
    }
    o->hub.important=st_shared_update_alert(s->shared);
    return k->ok;
}

bool st_sd_start_agents(st_sd *s, const st_shared *shared, const st_mon_state *mon)
{
    s->shared = shared;
    s->mon = mon;
    s->agents = st_agents_start(s->base, s->state_dir, s->cfg->n_hub > 0, ag_collect, ag_release, s);
    /* diagnostic (`diag::run`) : l'instantané de l'état partagé (`snapshot`) le met à jour */
    s->diag = s->agents ? st_diag_start(s->base, s->cfg, s->dir, s->state_dir, (st_shared *)shared, mon, s->started_ms)
                        : nullptr;
    return s->agents != nullptr && s->diag != nullptr;
}

sj *st_sd_pilier_status(st_sd *s, int64_t now) { return st_pilier_status(s->pilier, now, st_pilier_window_ms()); }

bool st_sd_pilier_conditions(st_sd *s, int64_t now, st_mon_cond **out, size_t *n)
{
    st_pilier_cond *c;
    size_t m;
    *out = nullptr;
    *n = 0;
    if (!st_pilier_conditions(s->pilier, now, st_pilier_window_ms(), &c, &m)) return false;
    st_mon_cond *v = calloc(m + 1, sizeof *v);
    if (!v) {
        st_pilier_conds_free(c, m);
        return false;
    }
    for (size_t k = 0; k < m; k++) v[k] = (st_mon_cond){c[k].key, c[k].level, c[k].message};
    free(c);
    *out = v;
    *n = m;
    return true;
}

bool st_sd_pilier_frame(st_sd *s, const char *chain, const uint8_t *raw, size_t n, int64_t now)
{
    bool ok = true;
    for (size_t k = 0; k < s->n_pt; k++) {
        if (strcmp(s->pt[k].reference, chain) == 0 && !st_pilier_task_frame(s->pt[k].t, true, raw, n, now)) ok = false;
        if (strcmp(s->pt[k].chain, chain) == 0 && !st_pilier_task_frame(s->pt[k].t, false, raw, n, now)) ok = false;
    }
    return ok;
}
