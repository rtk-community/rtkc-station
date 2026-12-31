/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Exécutable de la Station (port de crates/station : src/lib.rs, bin/station.rs et
 * bin/master.rs ; lot A, tranche 2). Un seul programme pour les deux anciennes éditions (une
 * seule Station, AGENTS.md § 1) : l'édition d'origine se lit au démarrage (st_provenance.h) ;
 * `rtkc-station-master` n'est plus qu'une copie de ce programme, gardée pour la
 * compatibilité.
 *
 * Le service (chargement par `mode::load`, API locale sur libevent) ; les arguments, les
 * commandes hors service et l'assistant de mise en route sont dans station-cli (st_cli_main). */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_version.h"
#include "station/st_api.h"
#include "station/st_appairage.h"
#include "station/st_calcul.h"
#include "station/st_chaines.h"
#include "station/st_cli.h"
#include "station/st_correction.h"
#include "station/st_horloge.h"
#include "station/st_hotplug.h"
#include "station/st_loops.h"
#include "station/st_config.h"
#include "station/st_etats.h"
#include "station/st_mode.h"
#include "station/st_shared.h"
#include "station/st_snmp_run.h"
#include "station/st_hub.h"
#include "station/st_hub_run.h"
#include "station/st_restauration.h"
#include "station/st_rinex_run.h"
#include "station/st_secours.h"
#include "station/st_netc.h"
#include "station/st_notify.h"
#include "station/st_manualupd.h"
#include "station/st_sd.h"
#include "station/st_update.h"
#include "station/st_rxjob.h"
#include "station/st_system.h"
#include "station/st_unique.h"
#include "station/st_valid.h"
#include "station/st_vigie.h"
#include "../../station/src/st_util.h"

#include "station/st_pride.h"
#include "station/st_service.h"
#include "station/st_provenance.h"

/* Édition d'origine de cette Station (lue par provenance(), au démarrage). */
static bool g_master;
static st_prov_source g_source = ST_PROV_DEFAUT;

#define VERSION ST_VERSION /* station/VERSION (st_version.h) */

static const char *edition_name(void) { return st_prov_nom(g_master); }

static void on_signal(evutil_socket_t s, short w, void *arg)
{
    (void)s;
    (void)w;
    st_sd_stop(arg);
}

/* Écart voulu avec le Rust, qui meurt au milieu de l'écriture : SIGTERM et SIGINT sont retenus pendant
 * la mise à jour du récepteur faite au démarrage. Rend vrai si un arrêt a été demandé entre-temps. */
static bool pending_receiver_job(const char *upd, const char *dir, const st_config *cfg)
{
    sigset_t stop, old;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    bool held = pthread_sigmask(SIG_BLOCK, &stop, &old) == 0;
    st_rxj_result rr;
    if (st_rxj_run_pending(upd, dir, cfg, &rr)) {
        st_log("warn", "station_core", "récepteur (ordre n° %lld) : %s — %s", (long long)rr.receiver_update_id,
               rr.state.p ? rr.state.p : "", rr.reason.p ? rr.reason.p : "");
        st_rxj_result_free(&rr);
    }
    if (!held) return false;
    const struct timespec none = {0};
    bool asked = false;
    while (sigtimedwait(&stop, nullptr, &none) > 0) asked = true;
    (void)pthread_sigmask(SIG_SETMASK, &old, nullptr);
    return asked;
}

/* `lifecycle::exit(EXIT_RESTART, cause)` demandé par la détection à chaud : fin de la boucle, code 76. */
typedef struct {
    struct event_base *base;
    const char *state_dir;
} restart_t;
static void on_restart(void *arg)
{
    restart_t *r = arg;
    st_sd_exit(r->base, r->state_dir, ST_EXIT_RESTART, "récepteur branché ajouté à la configuration");
}

static bool input_pause(void *arg, const char *p, size_t i) { return st_chaines_input_pause(arg, p, i); }
static bool input_resume(void *arg, const char *p, size_t i) { return st_chaines_input_resume(arg, p, i); }
static size_t outputs_reconnect(void *arg) { return st_chaines_reconnect_now(arg); }
/* Âge maximal des données des sorties réseau : réglage `age_max_s` de vigie.json (constat N1). */
static uint64_t max_age_of(void *arg) { return st_api_max_age_ms(arg); }
static st_place_reglage place_of(void *arg) { return st_api_place(arg); }
static_assert(ST_VIGIE_AGE_MAX_DEFAUT * 1000u == ST_CHAINES_MAX_AGE_MS && ST_VIGIE_AGE_MAX_MIN * 1000u == ST_CHAINES_MAX_AGE_MIN_MS &&
                  ST_VIGIE_AGE_MAX_MAX * 1000u == ST_CHAINES_MAX_AGE_MAX_MS,
              "bornes de l'âge maximal : vigie.json et moteur des chaînes");
static size_t records_push_retry(void *arg) { return st_chaines_push_retry_now(arg); }
/* Vigie, groupe « état » : rovers des casters locaux (page État › Liaisons). */
static size_t rovers_of(void *arg, st_chaines_rover_fn fn, void *fnarg) { return st_chaines_rovers(arg, fn, fnarg); }

/* Enregistrement arrêté ou repris depuis la page : configuration en service et moteur des chaînes, puis
 * empreinte attendue par la rotation de clé de chaque liaison. */
typedef struct {
    st_config *cfg;
    st_chaines *chaines;
    st_hub_link ***links;
} recording_t;
static bool recording_apply(void *arg, const char *pipeline, size_t idx, bool enabled)
{
    recording_t *r = arg;
    st_output *o = nullptr;
    for (size_t i = 0; i < r->cfg->n_pipelines && !o; i++)
        if (!strcmp(r->cfg->pipelines[i].id, pipeline) && idx < r->cfg->pipelines[i].n_outputs)
            o = &r->cfg->pipelines[i].outputs[idx];
    if (!o) return false;
    o->enabled = enabled;
    if (!st_chaines_recording_apply(r->chaines, pipeline, idx)) return false;
    char fp[65];
    bool ok = st_config_fingerprint(r->cfg, fp);
    for (size_t i = 0; ok && *r->links && i < r->cfg->n_hub; i++) st_hub_link_set_fingerprint((*r->links)[i], fp);
    return true;
}

/* `lifecycle::exit(code, cause)` demandé par la liaison au hub, l'API ou la confirmation d'une
 * mise à jour manuelle : cause notée, fin de la boucle, code rendu par st_sd_exit_code. */
static void on_exit_req(void *arg, int code, const char *cause)
{
    restart_t *r = arg;
    st_sd_exit(r->base, r->state_dir, code, cause);
}

/* Contrôle de position (`pilier::run`) : un abonnement par flux écouté. */
typedef struct {
    st_sd *sd;
    size_t k;
    bool reference;
} pilier_feed;

static void pilier_raw(void *arg, const uint8_t *raw, size_t n)
{
    const pilier_feed *f = arg;
    if (!st_sd_pilier_task_frame(f->sd, f->k, f->reference, raw, n, st_now_ms()))
        fprintf(stderr, "WARN contrôle de position : mémoire épuisée\n");
}

static sj *snapshot_of(void *arg) { return st_shared_snapshot(arg, st_now_ms()); }
static const st_pipeline_status *pipelines_of(void *arg, size_t *n) { return st_shared_pipelines(arg, n); }
static sj *signal_of(void *arg, const char *id, int64_t from)
{
    (void)arg;
    return st_sigqual_of_id(id, from);
}
static sj *flux_history(void *arg, uint64_t minutes, size_t points)
{
    return st_fluxhist_history(arg, st_now_ms(), minutes, points);
}
static sj *flux_report(void *arg, uint64_t hours)
{
    return st_fluxhist_report(arg, st_now_ms(), hours, signal_of, nullptr);
}

/* Une mise à jour attend sa confirmation (st_update.h). */
static bool version_a_l_essai(const char *upd)
{
    sj *pend = nullptr, *rb = nullptr;
    st_upd_start_state(upd, nullptr, &pend, &rb);
    bool oui = pend != nullptr;
    sj_free(pend);
    sj_free(rb);
    return oui;
}

/* station.toml corrigé à la main, ou refus qui tenait à l'heure : relance avec lui. */
typedef struct {
    const char *path, *upd;
    restart_t *r;
    struct event *ev;
} reparation_t;

static void relire_configuration(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    const reparation_t *p = arg;
    if (st_secours_repare(p->path, p->upd, g_master ? ST_MODE_PRO : ST_MODE_SIMPLE))
        st_sd_exit(p->r->base, p->r->state_dir, ST_EXIT_RESTART, "station.toml de nouveau accepté");
    else if (st_secours_position_change(p->path))
        st_sd_exit(p->r->base, p->r->state_dir, ST_EXIT_RESTART, "station.toml refusé donne maintenant une autre position d'antenne");
}

static void garder_configuration(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_secours_retenir(((const reparation_t *)arg)->path);
}

static void garde_lisible(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    (void)arg;
    st_unique_repondre((int)fd);
}

static int servir(const char *path, int garde)
{
    char *dir = nullptr;
    const char *slash = strrchr(path, '/');
    dir = slash ? st_strndup(path, (size_t)(slash - path)) : st_strdup(".");
    if (!dir) return 1;
    st_resto_reprise(path); /* avant toute lecture des réglages */
    const char *upd = getenv("STATION_BASE_DIR") ? getenv("STATION_BASE_DIR") : dir;
    st_config cfg;
    ge_ds e = {0};
    /* Ancienne Master reconnue sans fichier de provenance : dit d'où vient la décision (le fichier
     * est écrit par st_mode_load juste après, les démarrages suivants le lisent). */
    if (g_master && (g_source == ST_PROV_NOM || g_source == ST_PROV_SERVICE))
        st_log("info", "station_core", "ancienne installation Master reconnue (%s) : réglages et fonctions gardés",
               st_prov_source_text(g_source));
    st_secours_mode secours;
    bool pret = st_secours_charger(path, upd, g_master ? ST_MODE_PRO : ST_MODE_SIMPLE /* provenance seulement */, &cfg, &secours, &e);
    if (secours != ST_SECOURS_NON) fprintf(stderr, "Error: %s\n", e.s ? e.s : "");
    /* Une nouvelle version à l'essai qui refuse les réglages rend la main : le lanceur remet la précédente. */
    if (!pret || (secours != ST_SECOURS_NON && version_a_l_essai(upd))) {
        if (pret) st_config_free(&cfg);
        st_secours_clear();
        ge_ds_free(&e);
        free(dir);
        return 1;
    }
    if (secours == ST_SECOURS_BONNE)
        fprintf(stderr, "WARN démarrage avec la dernière configuration bonne ; ouvrez la page pour réparer\n");
    else if (secours == ST_SECOURS_REPARATION)
        fprintf(stderr, "WARN aucune configuration utilisable : la page seule s'ouvre, pour réparer\n");
    if (st_secours_locale())
        fprintf(stderr, "WARN l'adresse ou le mot de passe de la page n'ont pas pu être lus : elle ne s'ouvre que sur cette "
                        "machine. Depuis un autre ordinateur : ssh -L 8080:127.0.0.1:8080 compte@station, puis "
                        "http://127.0.0.1:8080. Ou corrigez %s, relu toutes les 30 secondes\n", path);
    e.len = 0;
    ge_ds conflict = {0};
    if (st_serial_conflict(nullptr, &cfg, &conflict) && conflict.s)
        fprintf(stderr, "WARN %s\n", conflict.s);
    ge_ds_free(&conflict);
    /* Contrat 18 : une mise à jour du récepteur attend (ordre du hub) → avant d'ouvrir le port
     * (`receiver_job::run_pending`, station-majour/src/st_rxjob.c). */
    if (secours == ST_SECOURS_NON && pending_receiver_job(upd, dir, &cfg)) {
        st_log("warn", "station_core", "arrêt demandé avant l'ouverture des entrées : la Station s'arrête");
        st_config_free(&cfg);
        ge_ds_free(&e);
        free(dir);
        return 0;
    }
    int rc = 1;
    restart_t restart = {.state_dir = upd};
    st_hotplug *hot = nullptr;
    st_edition ed = g_master ? ST_EDITION_MASTER : ST_EDITION_STATION;
    int64_t started = st_now_ms();
    st_shared *shared = st_shared_new(&cfg, dir, ed, started);
    st_last_restart last;
    /* `lifecycle::view()` : gardé pour la page Système (point 6, st_sd.h). */
    if (st_lifecycle_start(upd, started, VERSION, &last)) st_sd_keep_last_restart(&last);
    struct event_base *base = shared ? event_base_new() : nullptr;
    restart.base = base;
    st_hub_link **links = nullptr;
    st_hub_config *hubs = nullptr; /* copies des liaisons (port du récepteur complété) */
    st_api *api = base ? st_api_new(base, &cfg, path, ed, shared) : nullptr;
    if (api) st_api_set_exit(api, on_exit_req, &restart);
    struct event *si = base ? evsignal_new(base, SIGINT, on_signal, base) : nullptr;
    struct event *st = base ? evsignal_new(base, SIGTERM, on_signal, base) : nullptr;
    st_chaines *chaines = nullptr;
    recording_t recording = {0};
    pilier_feed *feeds = nullptr;
    st_fluxhist *flux = nullptr;
    st_fluxhist_task *flux_task = nullptr;
    st_etats_task *etats_task = nullptr;
    st_mu_confirm *confirm = nullptr;
    struct event *seule = base && garde >= 0 ? event_new(base, garde, EV_READ | EV_PERSIST, garde_lisible, nullptr) : nullptr;
    if (seule) (void)event_add(seule, nullptr);
    if (api && si && st && !event_add(si, nullptr) && !event_add(st, nullptr)) {
        /* Moteur des chaînes (`start`), puis, comme `run` de lib.rs : journal des changements
         * d'état (`etats::run`), qualité du signal par chaîne (`sigqual::run`, lancé par le
         * moteur), historique des flux (`fluxhist::run`). */
        st_chaines_opts co = {.sigqual = true, .max_age_ms = max_age_of, .max_age_arg = api,
                             .place = place_of, .place_arg = api};
        chaines = st_chaines_start(base, &cfg, dir, shared, &co);
        if (!chaines) fprintf(stderr, "chaînes : mémoire épuisée ; aucune chaîne ne tourne\n");
        /* Contrôle de position de l'antenne par la station (`pilier::run`) : trames brutes de la
         * référence et de la chaîne surveillée (`raw_tx(…).subscribe()`). */
        st_sd *sd = st_api_sd(api);
        size_t npt = chaines && sd ? st_sd_pilier_tasks(sd) : 0;
        feeds = npt ? calloc(2 * npt, sizeof *feeds) : nullptr;
        for (size_t k = 0; feeds && k < 2 * npt; k++) {
            feeds[k] = (pilier_feed){.sd = sd, .k = k / 2, .reference = k % 2 == 0};
            if (!st_chaines_raw_watch(chaines, st_sd_pilier_stream(sd, k / 2, feeds[k].reference), pilier_raw,
                                      &feeds[k]))
                fprintf(stderr, "contrôle de position : mémoire épuisée\n");
        }
        if (npt && !feeds) fprintf(stderr, "contrôle de position : mémoire épuisée\n");
        etats_task = st_etats_task_start(base, dir, snapshot_of, shared, 0);
        flux = st_fluxhist_new();
        flux_task = flux ? st_fluxhist_task_start(base, flux, pipelines_of, shared, nullptr, nullptr, 0) : nullptr;
        /* Mise à jour envoyée depuis la page (sans hub) : confirmée après une minute de marche
         * saine, sinon le lanceur revient à la version précédente (`manualupd::confirm`). */
        {
            sj *pend = nullptr, *rb = nullptr;
            st_upd_start_state(upd, nullptr, &pend, &rb);
            sj_free(rb);
            const sj *og = pend ? sj_get(pend, "origin") : nullptr;
            const char *os = nullptr;
            size_t on = 0;
            if (og && sj_as_str(og, &os, &on) && on == 6 && !memcmp(os, "manual", 6))
                confirm = st_mu_confirm_start(base, shared, upd, dir, pend, on_exit_req, &restart);
            else
                sj_free(pend);
        }
        /* Récepteurs branchés à chaud ou à froid (`hotplug::run`). */
        if (secours == ST_SECOURS_NON) hot = st_hotplug_start(base, path, st_edition_mode(g_master), on_restart, &restart);
        if (chaines) st_api_set_recording_days(api, st_chaines_recording_days, chaines);
        if (hot) st_api_set_detected(api, st_hotplug_detected, hot);
        if (flux) st_api_set_flux(api, flux_history, flux_report, flux);
        /* Maintenance du récepteur : pause et reprise des entrées (`InputCtl`). */
        if (chaines) st_api_set_inputs(api, input_pause, input_resume, chaines);
        if (chaines) st_api_set_reconnect(api, outputs_reconnect, chaines);
        /* Enregistrements : renvoi des périodes RINEX en échec (« Réessayer »). */
        if (chaines) st_api_set_push_retry(api, records_push_retry, chaines);
        recording = (recording_t){&cfg, chaines, &links};
        if (chaines) st_api_set_recording(api, recording_apply, &recording);
        if (chaines) st_api_set_rovers(api, rovers_of, chaines);
        /* Alertes envoyées (ntfy, webhook, Telegram, courriel) : la file est active avant le
         * premier relevé de la surveillance. */
        if (cfg.has_notify) {
            fprintf(stderr, "alertes envoyées : %zu canal(aux), niveau %s et plus\n", st_notify_channels(&cfg.notify),
                    cfg.notify.min_level ? cfg.notify.min_level : "warning");
            if (!st_notify_run_start(base, &cfg.notify, dir, cfg.name ? cfg.name : ""))
                fprintf(stderr, "alertes envoyées : mémoire épuisée ; aucune alerte ne partira\n");
        } else {
            st_notify_oublier(dir);
        }
        /* Une liaison par [[hub]] ; les rapports d'erreur partent par la première qui les accepte. */
        links = cfg.n_hub ? calloc(cfg.n_hub, sizeof *links) : nullptr;
        char fp[65];
        bool fp_ok = st_config_fingerprint(&cfg, fp);
        hubs = cfg.n_hub ? calloc(cfg.n_hub, sizeof *hubs) : nullptr;
        bool reports_taken = false;
        for (size_t i = 0; links && hubs && i < cfg.n_hub; i++) {
            /* Port du récepteur pour les ordres de mise à jour : celui donné, sinon l'entrée série
             * de la chaîne décrite par cette liaison (copie de la liaison, comme le `clone` du Rust). */
            hubs[i] = cfg.hub[i];
            const st_hub_config *h = &hubs[i];
            if (h->receiver_updates && !h->receiver_target) {
                const st_input *serial = nullptr;
                for (size_t k = 0; k < cfg.n_pipelines && !serial; k++) {
                    const st_pipeline *p = &cfg.pipelines[k];
                    if (h->pipeline && strcmp(p->id, h->pipeline) != 0) continue;
                    for (size_t q = 0; q < p->n_inputs && !serial; q++)
                        if (p->inputs[q].kind == ST_IN_SERIAL) serial = &p->inputs[q];
                    break;
                }
                if (serial) {
                    hubs[i].receiver_target = serial->device;
                    if (!hubs[i].has_receiver_baud) {
                        hubs[i].has_receiver_baud = true;
                        hubs[i].receiver_baud = serial->baud;
                    }
                }
            }
            links[i] = st_hub_link_new(h);
            if (!links[i]) continue;
            bool reports = h->reports && !reports_taken;
            reports_taken |= reports;
            const st_pipeline *described = nullptr;
            for (size_t k = 0; k < cfg.n_pipelines && !described; k++)
                if (!h->pipeline || strcmp(cfg.pipelines[k].id, h->pipeline) == 0) described = &cfg.pipelines[k];
            sj *meta = described ? st_hub_metadata_doc(described) : nullptr;
            if (meta && st_hub_ssr_mode(&cfg, described)) (void)sj_set(meta, "ssr_mode", sj_bool(true));
            if (fp_ok)
                st_hub_link_set_rotation(links[i], path, st_edition_mode(g_master), fp, on_exit_req,
                                         &restart);
            if (!st_hub_link_start(links[i], base, dir, &cfg, shared, g_master, reports, meta, i == 0))
                fprintf(stderr, "hub : mémoire épuisée\n");
        }
        if (links) st_shared_set_hub_links(shared, links, cfg.n_hub);
        const char *listen = cfg.listen ? cfg.listen : "0.0.0.0:8080";
        bool ouverte = st_api_listen(api, listen, &e) == 0;
        int cause = errno;
        if (ouverte) {
            st_log("info", "station_core", "%s %s : interface sur http://%s", edition_name(), VERSION, cfg.listen);
        } else {
            fprintf(stderr, "Error: %s\n", e.s ? e.s : "");
        }
        if (!ouverte && !version_a_l_essai(upd)) {
            fprintf(stderr, "WARN page fermée sur %s : %s\n", listen, strerror(cause));
            st_api_listen_secours(api, listen,
                                  cause == EADDRINUSE      ? "port_pris"
                                  : cause == EADDRNOTAVAIL ? "adresse_absente"
                                                           : "autre",
                                  cause == EADDRINUSE);
            ouverte = true;
        }
        reparation_t rep = {path, upd, &restart, nullptr};
        /* Configuration refusée : relue toutes les 30 s. Acceptée : gardée après une minute de marche. */
        struct timeval tv = {secours != ST_SECOURS_NON ? 30 : 60, 0};
        rep.ev = secours != ST_SECOURS_NON ? event_new(base, -1, EV_PERSIST, relire_configuration, &rep)
                 : ouverte                 ? evtimer_new(base, garder_configuration, &rep)
                                           : nullptr;
        if (rep.ev) (void)event_add(rep.ev, &tv);
        if (ouverte) {
            /* Agent SNMP en lecture seule (facultatif) : une erreur est journalisée, le service continue. */
            st_snmp_agent *snmp = nullptr;
            if (cfg.has_snmp) {
                ge_ds se = {0};
                snmp = st_snmp_agent_start(base, &cfg.snmp, dir, g_master ? "master" : "station", st_api_monitor(api),
                                           &se);
                if (!snmp) fprintf(stderr, "agent SNMP : %s\n", se.s ? se.s : "");
                ge_ds_free(&se);
            }
            /* Chien de garde systemd : prêt (system::sd_notify). */
            st_sd_notify("READY=1");
            event_base_dispatch(base);
            st_snmp_agent_free(snmp);
            /* `lifecycle::exit(code, …)` demandé (détection à chaud ou relance depuis la page) : son code. */
            rc = st_sd_exit_code();
        }
        if (rep.ev) event_free(rep.ev);
    }
    if (seule) event_free(seule);
    if (si) event_free(si);
    if (st) event_free(st);
    /* La page se ferme d'abord : l'arrêt des chaînes fait encore tourner la boucle, et une demande
     * lirait la détection, l'historique ou les chaînes déjà libérés. */
    st_api_close(api);
    for (size_t i = 0; links && i < cfg.n_hub; i++)
        if (links[i]) st_hub_link_halt(links[i]);
    st_notify_run_stop();
    st_netc_abort_all();
    if (shared) st_shared_set_hub_links(shared, nullptr, 0);
    for (size_t i = 0; links && i < cfg.n_hub; i++) st_hub_link_free(links[i]);
    free(links);
    free(hubs);
    st_hub_globals_free();
    st_hotplug_free(hot);
    st_mu_confirm_free(confirm);
    st_fluxhist_task_free(flux_task);
    st_etats_task_free(etats_task);
    /* Un disque d'enregistrement ne répond plus : son fil est encore là, et se sert de tout ce qui suit. Tout ce qui devait
     * s'écrire ailleurs l'est déjà, et les connexions sont fermées. */
    /* Laisser d’abord finir les lectures de disque demandées par les pages : elles lisent l’état des chaînes. */
    (void)st_api_bloquee(api);
    const bool chaines_finies = st_chaines_free(chaines);
    /* Une sauvegarde qui avance se finit. */
    for (int k = 0; k < 300 && st_bg_actifs(); k++) {
        if (event_base_loop(base, EVLOOP_NONBLOCK) < 0) break;
        nanosleep(&(struct timespec){0, 10000000}, nullptr);
    }
    if (!chaines_finies || st_bg_actifs() || st_api_bloquee(api)) {
        st_log("warn", "station_core", "arrêt sans attendre une tâche de fond bloquée (disque qui ne répond plus ?)");
        fflush(nullptr);
        _exit(rc);
    }
    free(feeds);
    st_api_free(api);
    st_fluxhist_free(flux);
    st_shared_free(shared);
    if (base) event_base_free(base);
    st_netc_cleanup();
    st_config_free(&cfg);
    st_secours_clear();
    ge_ds_free(&e);
    free(dir);
    return rc;
}

/* Une seule Station par configuration : une deuxième enverrait les mêmes données aux mêmes casters. */
static int serve(const char *path)
{
    bool deja;
    int garde = st_unique_prendre(path, &deja);
    if (deja) {
        fprintf(stderr, "Error: une Station est déjà en marche avec %s ; arrêtez-la d'abord (sudo systemctl stop rtkc-station)\n", path);
        return 1;
    }
    int rc = servir(path, garde);
    if (garde >= 0) close(garde);
    return rc;
}

/* Avertissement « fichier de secret lisible par d'autres comptes » : au journal (tracing::warn!) et,
 * si une liaison accepte les rapports, au hub (ReportLayer de reports.rs : toute alerte d'une
 * cible station_core hors du client du hub). */
static void secret_warn(const char *target, const char *message)
{
    st_log("warn", target, "%s", message);
    st_hub_report("warning", target, message);
}

static bool provenance(const char *argv0, const char *config)
{
    bool master = false;
    g_source = st_provenance_env(config, argv0, &master);
    g_master = master;
    return master;
}

int main(int argc, char **argv)
{
    /* Comme la bibliothèque standard de Rust : une écriture sur une connexion fermée rend EPIPE
     * au lieu de tuer le processus. */
    signal(SIGPIPE, SIG_IGN);
    /* `--attendre-heure SECONDES` (ExecStartPre de rtkc-station.service, C seulement) : attente
     * bornée de la synchronisation de l'heure avant le démarrage du service, puis sortie. Vue avant
     * les arguments de station-cli : le reste de la ligne de commande est celui du Rust. */
    if (argc == 3 && strcmp(argv[1], "--attendre-heure") == 0) return st_horloge_commande(argv[2]);
    /* `--second-calcul ...` (C seulement, station-pride/README.md) : processus à part, sans réglages ni réseau,
     * lancé par le service facultatif rtkc-pride ou à la main. */
    if (argc >= 3 && strcmp(argv[1], "--second-calcul") == 0) return st_pride_commande(argc - 2, argv + 2);
    /* `--calculer-position DOSSIER` (C seulement, station-position/README.md) : processus à part, sans
     * réglages ni réseau ; ses limites sont posées avant toute lecture. */
    if (argc == 3 && strcmp(argv[1], "--calculer-position") == 0) return st_calc_commande(argv[2]);
    /* `--preparer-second DOSSIER <7 noms>` : processus à part qui prépare les fichiers de PRIDE. */
    if (argc >= 3 && strcmp(argv[1], "--preparer-second") == 0) return st_second_commande(argc - 2, argv + 2);
    /* `--extraire-journee SOURCE VERS [MIO]` : processus à part, extrait à 30 s d'une journée enregistrée. */
    if ((argc == 4 || argc == 5) && strcmp(argv[1], "--extraire-journee") == 0)
        return st_extrait_commande(argv[2], argv[3], argc == 5 ? strtoull(argv[4], nullptr, 10) << 20 : 0);
    st_secret_set_warn(secret_warn);
    /* Une seule Station, tout est pro d'origine : plus de mode simple/pro (st_edition_mode). */
    /* Mises à jour signées : une ancienne Master accepte aussi le programme publié en « station ». */
    st_prov_unique_set(true);
    /* Arguments, commandes hors service et assistant de mise en route : station-cli. */
    return st_cli_main_unique(argc, argv, provenance, serve);
}
