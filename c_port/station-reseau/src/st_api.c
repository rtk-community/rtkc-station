/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/api.rs (lot A, tranche 2) sur libevent `evhttp`. Voir st_api.h. */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700 /* realpath (POSIX.1-2008, option XSI) */
#include "station/st_api.h"
#include "station/st_files.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <unistd.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include <event2/buffer.h>
#include <event2/event.h>
#include <event2/bufferevent.h>
#include <event2/http.h>
#include <event2/keyvalq_struct.h>

#include <openssl/crypto.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_advice.h"
#include "station/st_appairage.h"
#include "station/st_url.h"
#include "station/st_capacity.h"
#include "station/st_correction.h"
#include "station/st_declare.h"
#include "station/st_etats.h"
#include "station/st_garde.h"
#include "station/st_json.h"
#include "station/st_monitor.h"
#include "station/st_mode.h"
#include "station/st_monitor_run.h"
#include "gnss_engine/ge_rinexqc.h"
#include "station/st_chaines.h"
#include "station/st_position.h"
#include "station/st_records.h"
#include "station/st_rinex_controle.h"
#include "station/st_position_report.h"
#include "station/st_serde.h"
#include "station/st_horloge.h"
#include "station/st_hotplug.h"
#include "station/st_hub_run.h"
#include "station/st_notify.h"
#include "station/st_pairing.h"
#include "station/st_agents.h"
#include "station/st_diag_run.h"
#include "../../station-diag/src/sd_diag_int.h"
#include "../../station-diag/src/sd_util.h"
#include "station/st_sd.h"
#include "station/st_maint.h"
#include "station/st_manualupd.h"
#include "station/st_update.h"
#include "station/st_osupdate.h"
#include "station/st_rinex_run.h"
#include "station/st_storage.h"
#include "station/st_system.h"
#include "station/st_settings.h"
#include "station/st_shared.h"
#include <stdckdint.h>
#include "station/st_ui.h"
#include "station/st_uiauth.h"
#include "station/st_restauration.h"
#include "station/st_vigie.h"
#include "station/st_enligne.h"
#include "station/st_hub_avis.h"
#include "station/st_keyrot.h"
#include "station/st_osnma.h"
#include "station/st_osnma_bloc.h"
#include "station/st_vigie_ui.h"
#include "station/st_preuve.h"
#include "station/st_provenance.h"
#include "station/st_antennes.h"
#include "station/st_cnx.h"
#include "../../station/src/st_util.h"
#include "../../station-cli/src/cli_int.h"

typedef struct st_pairing_flow st_pairing_flow;
typedef struct st_qc st_qc;

struct st_api {
    struct event_base *base;
    struct evhttp *http;
    char ecoute_ip[ST_CNX_IP_MAX]; /* adresse et port d'écoute, lus après l'ouverture */
    unsigned ecoute_port;
    st_cnxs *cnx; /* connexions de la page : limites et fermeture (st_cnx.h) */
    const st_config *cfg;
    st_shared *shared;
    st_mon_state *mon;
    unsigned downloads; /* téléchargements en cours (4 au plus) */
    st_qc *qc;          /* contrôles RINEX : le premier tourne, les autres attendent */
    struct event *mon_timer;
    char *config_path, *dir;
    st_edition edition;
    st_login *login;
    bool local_password;
    bool caster_busy;
    st_sessions sessions;
    st_per_address per_address;
    st_preuve_essais preuve_essais; /* limite pour toute la Station, gardée aux relances */
    st_oubli oubli; /* lien « mot de passe oublié » en cours */
    st_flux_history_fn flux_history; /* historique des flux (fluxhist), nullptr : non branché */
    st_flux_report_fn flux_report;
    void *flux_arg;
    st_detected_fn detected; /* hotplug::DETECTED, nullptr : aucune détection */
    void *detected_arg;
    st_recording_days_fn recording_days;
    void *recording_arg;
    char **declared;
    size_t n_declared;
    st_sd *sd; /* point 6 : pilier, system, backup, agents, diag */
    st_online *online;
    struct event *upd_exit; /* arrêt (code 75) après une mise à jour envoyée depuis la page */
    st_maint *maint; /* points 4 et 5 : maintenance du récepteur (maintenance.rs, setup::Maintenance) */
    bool maintenance_observed; /* mesures de la chaîne avant suspension */
    struct st_rxhost *rx; /* point 7 : routes /api/setup/… de la maintenance (st_rxsetup.c) */
    size_t deferred;           /* réponses différées en cours */
    st_api_exit_fn exit_fn;    /* `lifecycle::exit` (nullptr : aucune sortie) */
    void *exit_arg;
    struct event *restart_ev;  /* relance demandée, dans 2 s ; libérée avec l'API */
    const char *restart_cause; /* texte constant du programme */
    st_pairing_flow *flow;     /* démarche d'appairage en cours (`PairingFlow`) */
    sj *pair_book;
    char *pair_dir; /* dossier des réglages, toujours absolu */
    int64_t pair_collect_at;
    struct event *pair_timer;
    bool pairing_busy;         /* appel au hub de la démarche en cours (`try_lock` refusé) */
    st_vigie *vigie;           /* données Vigie propres au C (st_vigie.h) */
    st_horloge_veille vigie_horloge; /* sauts de l'heure entre deux relevés Vigie */
    struct event *vigie_timer; /* relevé des historiques, toutes les 10 s */
    st_api_reconnect_fn reconnect; /* relance des sources NTRIP (propre au C), nullptr : absente */
    void *reconnect_arg;
    st_antennes *antennes;     /* liste des antennes de l'IGS, propre au C (st_antennes.h) */
    st_osnma_settings osnma;   /* OSNMA en lecture seule, propre au C (st_osnma.h) : éteint par défaut */
    struct {
        char id[64];
        bool on;
    } osnma_prev[ST_OSNMA_PREV_MAX]; /* alerte déjà notée au journal, par chaîne */
    size_t n_osnma_prev;
    /* Enregistrements (page Vigie) : renvoi des périodes RINEX en échec, nullptr : absent. */
    st_api_reconnect_fn push_retry;
    void *push_retry_arg;
    st_api_recording_fn recording; /* arrêt et reprise sans relance, nullptr : absent */
    void *recording_set_arg;
    /* Vigie, groupe « état » (propre au C) : rovers des casters locaux, sel de leur identifiant
     * masqué, historique de la référence relevé une fois au démarrage */
    st_api_rovers_fn rovers;
    void *rovers_arg;
    uint64_t rover_salt;
    bool refs_vues;
};

/* ---- Réponses ---------------------------------------------------------------------------- */
const char *st_http_reason(int s)
{
    switch (s) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 304: return "Not Modified";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 406: return "Not Acceptable";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 422: return "Unprocessable Entity";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default: return "";
    }
}

void st_resp_free(st_resp *r)
{
    if (!r) return;
    for (size_t i = 0; i < r->nh; i++) {
        free(r->h[i].name);
        free(r->h[i].value);
    }
    free(r->h);
    ge_ds_free(&r->body);
    if (r->fd_plus1) close(r->fd_plus1 - 1);
    if (r->later && r->later_free) r->later_free(r->later_arg);
    *r = (st_resp){0};
}

static void hdr(st_resp *r, const char *name, const char *value)
{
    st_hdr *n = realloc(r->h, (r->nh + 1) * sizeof *n);
    if (!n) return;
    r->h = n;
    r->h[r->nh].name = st_strdup(name);
    r->h[r->nh].value = st_strdup(value);
    if (r->h[r->nh].name && r->h[r->nh].value)
        r->nh++;
    else {
        free(r->h[r->nh].name);
        free(r->h[r->nh].value);
    }
}

static void json_resp(st_resp *r, int status, sj *v)
{
    r->status = status;
    hdr(r, "content-type", "application/json");
    if (v) sj_write(&r->body, v);
    sj_free(v);
}

/* `err(status, code, msg, retryable)` : erreur JSON au format du hub. */
static void err(st_resp *r, int status, const char *code, const char *msg, bool retryable)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "error", sj_str(msg)) && sj_set(o, "code", sj_str(code)) &&
        sj_set(o, "retryable", sj_bool(retryable)) && sj_set(o, "retry_after_s", sj_null()) &&
        sj_set(o, "request_id", sj_null())) {
        json_resp(r, status, o);
        return;
    }
    sj_free(o);
    r->status = 500;
}

static void text_resp(st_resp *r, int status, const char *t)
{
    r->status = status;
    hdr(r, "content-type", "text/plain; charset=utf-8");
    ge_ds_cat(&r->body, t);
}

/* ---- Requête ----------------------------------------------------------------------------- */
typedef struct {
    st_api *a;
    const st_req *r;
    bool local;
    char *session; /* id de session, « basic », ou nullptr */
} ctx_t;

/* `HeaderValue::to_str` : nullptr si absent ou hors ASCII visible. */
static const char *hv(const st_req *r, const char *name)
{
    const char *v = r->header ? r->header(r->hctx, name) : nullptr;
    if (!v) return nullptr;
    for (const unsigned char *p = (const unsigned char *)v; *p; p++)
        if (!(*p == '\t' || (*p >= 32 && *p < 127))) return nullptr;
    return v;
}

static bool forwarded_https(const st_req *r)
{
    const char *v = hv(r, "x-forwarded-proto");
    if (!v) return false;
    ge_sv t = ge_sv_trim(ge_sv_cstr(v));
    return ge_sv_eq_ignore_ascii_case(t, ge_sv_cstr("https"));
}

static char *session_cookie(const st_req *r)
{
    const char *c = hv(r, "cookie");
    char *t;
    return c && st_sess_cookie_token(c, strlen(c), &t) ? t : nullptr;
}

static bool email_configured(const st_api *a)
{
    return a->cfg->has_notify && a->cfg->notify.email_to && a->cfg->notify.email_smtp;
}

static bool demande_locale(const st_req *r);

/* Aucun mot de passe choisi par le propriétaire. */
static bool sans_mot_de_passe(const st_api *a) { return !st_login_configured(a->login) || st_login_origine(a->login); }

/* Un accès direct autorise la gestion sans créer une session réutilisable à distance.
 * En cas de secret illisible la ligne vide signale un refus, pas une Station neuve. */
static bool libre(const st_api *a, const st_req *r)
{
    const char *ligne = st_login_line(a->login);
    return !st_mode_herite() && !a->local_password && !st_login_read_protected(a->login) &&
           (!ligne || *ligne) && demande_locale(r) &&
           (r->passage != ST_PASSAGE_PARTAGE || sans_mot_de_passe(a));
}

static bool autorise(const ctx_t *c) { return c->session || libre(c->a, c->r); }

/* Droit de gérer : une session, ou l'accès local d'une Station sans mot de passe. Mot de passe choisi : l'accès
 * local ne fait plus que regarder. */
static bool gere(const ctx_t *c)
{
    return c->session || (libre(c->a, c->r) && sans_mot_de_passe(c->a));
}

static bool need_login(ctx_t *c, st_resp *out)
{
    if (autorise(c)) return false;
    if (st_login_configured(c->a->login))
        err(out, 401, "login_required", "connectez-vous (mot de passe de la station) pour faire ce changement", false);
    else
        err(out, 401, "login_setup_required",
            "choisissez d'abord le mot de passe de la station (depuis le réseau local)", false);
    return true;
}

/* Gestes protégés : une session, même depuis le réseau local. La page lit ce code et demande le mot de
 * passe, ou de le choisir s'il n'y en a pas encore. */
static bool need_session(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return true;
    if (c->session) return false;
    err(out, 401, "session_required",
        sans_mot_de_passe(c->a) ? "choisissez le mot de passe de la station pour faire ce changement"
                                : "entrez le mot de passe de la station pour faire ce changement", false);
    return true;
}

/* Clé des mises à jour, liaison au hub et ses droits, retour à une copie des réglages. Dès qu'un mot de passe
 * existe, les alertes aussi. Les adresses changées sont jugées en écrivant
 * (sans_session, st_settings.h). */
static bool reglage_protege(const ctx_t *c, st_change *ch)
{
    ch->sans_session = !c->session;
    return ((ch->op == ST_CH_NOTIFY_SET || ch->op == ST_CH_NOTIFY_REMOVE) && !sans_mot_de_passe(c->a)) ||
           ch->op == ST_CH_UPDATE_SIGNING_KEY || ch->op == ST_CH_HUB_SET || ch->op == ST_CH_HUB_REMOVE ||
           ch->op == ST_CH_HUB_STATION_UPDATES || ch->op == ST_CH_CONFIG_RESTORE;
}

/* ---- Corps JSON (extracteur `Json<T>` d'axum) -------------------------------------------- */
/* Content-Type JSON : application/json ou application/<x>+json (paramètres permis). */
static bool json_content_type(const st_req *r)
{
    const char *v = hv(r, "content-type");
    if (!v) return false;
    ge_sv t = ge_sv_cstr(v);
    const char *semi = memchr(t.p, ';', t.n);
    if (semi) t.n = (size_t)(semi - t.p);
    t = ge_sv_trim(t);
    const char *slash = memchr(t.p, '/', t.n);
    if (!slash) return false;
    ge_sv ty = ge_sv_of(t.p, (size_t)(slash - t.p)), sub = ge_sv_of(slash + 1, t.n - ty.n - 1);
    if (!ge_sv_eq_ignore_ascii_case(ty, ge_sv_cstr("application"))) return false;
    if (ge_sv_eq_ignore_ascii_case(sub, ge_sv_cstr("json"))) return true;
    return sub.n > 5 && ge_sv_eq_ignore_ascii_case(ge_sv_of(sub.p + sub.n - 5, 5), ge_sv_cstr("+json"));
}

/* Extracteur `Json<T>` : Content-Type, puis lecture de la structure (st_serde). Vrai et les
 * valeurs (à libérer) ; sinon la réponse de refus d'axum est posée dans out. */
static bool json_extract(const st_req *r, const char *name, const sf_field *f, size_t nf, sf_value *v, st_resp *out)
{
    if (!json_content_type(r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return false;
    }
    ge_ds m = {0};
    int st = st_serde_struct(r->body, r->body_n, name, f, nf, v, &m);
    if (st == 0) return true;
    if (st < 0)
        err(out, 500, "internal", "mémoire épuisée", true);
    else
        text_resp(out, st, m.s ? m.s : "");
    ge_ds_free(&m);
    return false;
}

/* mark_local : pair local et aucun en-tête de relais. Leur valeur n'est jamais lue : ils peuvent faire
 * perdre le droit, jamais le donner. */
static bool peer_local(const char *ip);
static bool demande_relayee(const st_req *r)
{
    static const char *const noms[] = {
        "forwarded", "x-forwarded-for", "x-real-ip", "x-forwarded-proto", "x-forwarded-host",
        "x-forwarded-server", "via", "cf-connecting-ip", "true-client-ip", "x-client-ip"
    };
    for (size_t i = 0; r->header && i < sizeof noms / sizeof *noms; ++i)
        if (r->header(r->hctx, noms[i])) return true;
    return false;
}
static bool demande_locale(const st_req *r)
{
    return !r->tunnel && r->passage != ST_PASSAGE_INCERTAIN && !demande_relayee(r) && peer_local(r->peer_ip);
}

/* Mot de passe d'origine, connu de tous : aucune connexion ni session hors du réseau local. */
static bool origine_interdite(const st_api *a, const st_req *r)
{
    return st_login_origine(a->login) && !demande_locale(r);
}

static const sf_field LOGIN_REQUEST[] = {{"password", SF_STRING, true}};

/* ---- Connexion --------------------------------------------------------------------------- */
static sj *login_json(ctx_t *c)
{
    st_api *a = c->a;
    sj *o = sj_obj();
    bool conf = st_login_configured(a->login);
    bool premier = !conf || st_login_origine(a->login);
    sj *list = gere(c) ? st_sessions_list(&a->sessions, c->session) : sj_arr();
    if (o && c->local && premier && !st_mode_herite()) {
        /* Ce que la fenêtre du premier mot de passe demandera de retaper (jamais une valeur). */
        st_preuves p;
        st_preuves_lire(&p, a->cfg, a->dir);
        sj *l = st_preuves_requises(&p) ? st_preuves_json(&p) : nullptr;
        if (l) sj_set(o, "setup_proof", l);
        st_preuves_free(&p);
    }
    if (o && list && sj_set(o, "configured", sj_bool(conf)) &&
        sj_set(o, "setup_allowed", sj_bool(c->local && premier)) &&
        sj_set(o, "logged_in", sj_bool(autorise(c))) &&
        sj_set(o, "has_session", sj_bool(c->session != nullptr)) &&
        sj_set(o, "local_access", sj_bool(libre(a, c->r))) &&
        sj_set(o, "local_password", sj_bool(a->local_password || st_login_read_protected(a->login))) &&
        sj_set(o, "remote_blocked", sj_bool(!c->local && premier)) &&
        sj_set(o, "read_protected", sj_bool(st_login_read_protected(a->login))) &&
        sj_set(o, "forgot_email", sj_bool(email_configured(a))) && sj_set(o, "sessions", list) &&
        (!c->local || !st_login_origine(a->login) || sj_set(o, "origine", sj_bool(true))))
        return o;
    sj_free(o);
    return nullptr;
}

static void open_session(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    const char *ua = hv(c->r, "user-agent");
    char *token = nullptr, *id = nullptr;
    ge_ds e = {0};
    if (!st_sessions_create(&a->sessions, c->r->peer_ip, ua ? ua : "", &token, &id, &e)) {
        ge_ds m = {0};
        st_ds_printf(&m, "session non ouverte : %s", e.s ? e.s : "");
        err(out, 500, "session_failed", m.s ? m.s : "", true);
        ge_ds_free(&m);
        ge_ds_free(&e);
        return;
    }
    fprintf(stderr, "connexion : session ouverte pour %s (appareil %s)\n", c->r->peer_ip, id ? id : "?");
    sj *v = login_json(c);
    if (v) {
        sj_set(v, "logged_in", sj_bool(true));
        sj_set(v, "has_session", sj_bool(true));
        sj_set(v, "sessions", st_sessions_list(&a->sessions, id));
    }
    json_resp(out, 200, v);
    hdr(out, "cache-control", "no-store");
    ge_ds ck = {0};
    st_sess_set_cookie(&ck, token, forwarded_https(c->r));
    hdr(out, "set-cookie", ck.s ? ck.s : "");
    OPENSSL_cleanse(ck.s, ck.len);
    ge_ds_free(&ck);
    OPENSSL_cleanse(token, strlen(token));
    free(token);
    free(id);
}

static void login_state(ctx_t *c, st_resp *out)
{
    json_resp(out, 200, login_json(c));
    hdr(out, "cache-control", "no-store");
    if (c->session && strcmp(c->session, "basic") != 0) {
        char *t = session_cookie(c->r);
        if (t) {
            ge_ds ck = {0};
            st_sess_set_cookie(&ck, t, forwarded_https(c->r));
            hdr(out, "set-cookie", ck.s ? ck.s : "");
            ge_ds_free(&ck);
            free(t);
        }
    }
}

/* `key` : clé de l'alerte envoyée, une par sujet (le silence de l'une ne retient pas l'autre). */
static void garde_note(st_api *a, const char *key, const char *title, const char *reason, const char *cause,
                       const char *todo)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    ge_ds at = {0};
    st_rfc3339(&at, (int64_t)ts.tv_sec, (uint32_t)ts.tv_nsec);
    st_etats_record_event_at(a->dir, "securite", "warn", title, reason, cause, todo, ms, at.s ? at.s : "");
    ge_ds_free(&at);
    ge_ds m = {0};
    st_ds_printf(&m, "%s : %s. Cause probable : %s. Que faire : %s", title, reason, cause, todo);
    st_notify_publish("raised", key, "warning", m.s ? m.s : "");
    ge_ds_free(&m);
}

static void login_failed(st_api *a, const char *ip)
{
    ge_ds k = {0};
    st_ds_printf(&k, "ip:%s", ip);
    uint64_t secs;
    if (st_per_address_fail(&a->per_address, k.s, st_mono_ns(), &secs)) {
        ge_ds r = {0};
        st_ds_printf(&r, "adresse %s : connexion suspendue %llu s, puis attente doublée à chaque échec", ip,
                     (unsigned long long)secs);
        garde_note(a, "securite", "Rafale d'échecs de connexion", r.s,
                   "quelqu'un essaie des mots de passe sur la page de la station, ou un mot de passe oublié",
                   "si ce n'est pas vous, cherchez l'appareil à cette adresse sur votre réseau ; si c'est vous, "
                   "attendez, ou réinitialisez sur la machine : sudo rtkc-station --reset-password");
        ge_ds_free(&r);
    }
    ge_ds_free(&k);
}

static void login_open(ctx_t *c, st_resp *out)
{
    /* Avant tout contrôle : un inconnu ne doit pas bloquer la connexion locale par ses échecs. */
    if (origine_interdite(c->a, c->r)) {
        err(out, 403, "origine_locale",
            "mot de passe d'origine encore en service : connexion depuis le réseau local de la station seulement", false);
        return;
    }
    sf_value b[1];
    if (!json_extract(c->r, "LoginRequest", LOGIN_REQUEST, 1, b, out)) return;
    const char *pw = b[0].s ? b[0].s : "";
    size_t pn = b[0].s ? b[0].sn : 0;
    st_api *a = c->a;
    /* Le mot de passe d'origine n'ouvre pas de session : il ne sert qu'à en choisir un. */
    if (st_mode_herite() ? !st_login_configured(a->login) : sans_mot_de_passe(a)) {
        err(out, 409, "login_setup_required", "aucun mot de passe n'est encore choisi : créez-le d'abord", false);
        st_serde_values_free(b, 1);
        return;
    }
    ge_ds k = {0};
    st_ds_printf(&k, "ip:%s", c->r->peer_ip);
    uint64_t wait;
    if (st_per_address_locked(&a->per_address, k.s, st_mono_ns(), &wait)) {
        ge_ds m = {0};
        st_ds_printf(&m, "trop d'essais depuis cette adresse : réessayez dans %llu s", (unsigned long long)wait);
        err(out, 429, "login_locked", m.s, true);
        ge_ds_free(&m);
    } else {
        switch (st_login_check(a->login, pw, pn)) {
        case ST_VERDICT_OK:
            st_per_address_success(&a->per_address, k.s);
            open_session(c, out);
            /* Vigie, pages Diagnostics : journal des accès */
            st_vigie_access_login(a->vigie, c->r->peer_ip, true, st_now_ms());
            break;
        case ST_VERDICT_LOCKED:
            err(out, 429, "login_locked", "trop d'essais : réessayez dans une minute", true);
            break;
        default:
            login_failed(a, c->r->peer_ip);
            st_vigie_access_login(a->vigie, c->r->peer_ip, false, st_now_ms());
            err(out, 403, "login_refused", "mot de passe incorrect", false);
        }
    }
    ge_ds_free(&k);
    if (b[0].s) OPENSSL_cleanse(b[0].s, b[0].sn);
    st_serde_values_free(b, 1);
}

/* Premier mot de passe d'une Station qui a déjà des secrets : il faut en retaper un. Faux et la réponse de refus. */
static bool preuve_admise(ctx_t *c, const char *preuve, size_t pn, st_resp *out)
{
    st_api *a = c->a;
    st_preuves p;
    st_preuves_lire(&p, a->cfg, a->dir);
    if (!st_preuves_requises(&p)) {
        st_preuves_free(&p);
        return true;
    }
    ge_ds k = {0};
    st_ds_printf(&k, "preuve:%s", c->r->peer_ip);
    uint64_t now = st_mono_ns(), wait = 0, x;
    const char *cle = k.s ? k.s : "preuve:";
    bool ok = false;
    if (!pn) {
        err(out, 403, "setup_proof_required",
            "cette Station a déjà des mots de passe enregistrés : pour choisir le sien, retapez l'un d'eux, ou lancez "
            "sur la machine « sudo rtkc-station --reset-password »", false);
    } else if (st_per_address_locked(&a->per_address, cle, now, &wait) ||
               (wait = st_preuve_essais_attente(&a->preuve_essais, now)) > 0) {
        ge_ds m = {0};
        st_ds_printf(&m, "trop d'essais : réessayez dans %llu s, ou lancez sur la machine « sudo rtkc-station "
                         "--reset-password »", (unsigned long long)wait);
        err(out, 429, "login_locked", m.s ? m.s : "", true);
        ge_ds_free(&m);
    } else if (!st_preuve_essais_compter(&a->preuve_essais, a->dir, now)) {
        /* Compté avant d'être vérifié : sans pouvoir l'écrire, aucun essai. */
        err(out, 500, "write_failed",
            "la Station ne peut pas écrire dans son dossier : lancez sur la machine « sudo rtkc-station "
            "--reset-password »", true);
    } else if (st_preuves_verifier(&p, preuve, pn)) {
        st_per_address_success(&a->per_address, cle);
        st_preuve_essais_effacer(&a->preuve_essais, a->dir);
        ok = true;
    } else {
        bool rafale = st_per_address_fail(&a->per_address, cle, now, &x);
        if (st_preuve_essais_attente(&a->preuve_essais, now) || rafale) {
            ge_ds r = {0};
            st_ds_printf(&r, "dernière adresse : %s ; les essais suivants sont espacés", c->r->peer_ip);
            garde_note(a, "securite:premier-mot-de-passe", "Essais répétés pour choisir le mot de passe de la Station",
                       r.s ? r.s : "", "un secret déjà enregistré est mal retapé, ou quelqu'un l'essaie au hasard",
                       "choisissez le mot de passe sur la machine : sudo rtkc-station --reset-password");
            ge_ds_free(&r);
        }
        err(out, 403, "setup_proof_refused", "ce n'est aucun des mots de passe enregistrés sur cette Station", false);
    }
    ge_ds_free(&k);
    st_preuves_free(&p);
    return ok;
}

static void login_setup(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"password", SF_STRING, true}, {"proof", SF_OPT_STRING, true}};
    sf_value b[2] = {0};
    if (!json_extract(c->r, "LoginRequest", F, st_mode_herite() ? 1 : 2, b, out)) return;
    const char *pw = b[0].s ? b[0].s : "";
    size_t pn = b[0].s ? b[0].sn : 0;
    st_api *a = c->a;
    bool origine = st_login_origine(a->login) && c->local;
    if (st_login_configured(a->login) && !origine && !(st_login_origine(a->login) && !st_mode_herite())) {
        err(out, 409, "login_exists", "un mot de passe existe déjà : connectez-vous", false);
    } else if (!c->local) {
        err(out, 403, "login_setup_local_only",
            st_mode_herite()
                ? "le mot de passe se crée depuis le réseau local de la station, en accès direct"
                : "le mot de passe se crée depuis le réseau local de la station, en accès direct, ou sur la machine : "
                  "sudo rtkc-station --reset-password (avec Docker : docker exec, puis docker restart)",
            false);
    } else if (!st_mode_herite() && ge_sv_chars(ge_sv_of(pw, pn)) < 8) { /* trop court : avant de compter un essai */
        err(out, 422, "login_setup_refused", "mot de passe de l'interface : 8 caractères au moins", false);
    } else if (st_mode_herite() || preuve_admise(c, b[1].s ? b[1].s : "", b[1].s ? b[1].sn : 0, out)) {
        ge_ds line = {0}, e = {0};
        if (origine ? st_login_change(a->login, pw, pn, &line, &e)
                    : st_login_create(a->login, pw, pn, &line, &e)) {
            char fp[65];
            st_sess_fingerprint(line.s, fp);
            (void)st_sessions_rekey(&a->sessions, fp);
            fprintf(stderr, "connexion : mot de passe de la station créé\n");
            open_session(c, out);
        } else {
            err(out, 422, "login_setup_refused", e.s ? e.s : "", false);
        }
        ge_ds_free(&line);
        ge_ds_free(&e);
    }
    if (b[0].s) OPENSSL_cleanse(b[0].s, b[0].sn);
    if (b[1].s) OPENSSL_cleanse(b[1].s, b[1].sn);
    st_serde_values_free(b, 2);
}

static void not_ported(ctx_t *c, st_resp *out);

/* Réponse unique de la demande « mot de passe oublié ». */
#define FORGOT_MESSAGE "Si le courriel des alertes est réglé, un lien valable 30 minutes vient d'y être envoyé."

/* Liens du courriel « mot de passe oublié » : bâtis sur les adresses que la Station connaît d'elle-même
 * (celle où elle écoute, sinon celles de ses interfaces), jamais sur la demande reçue. Écoute sur toutes
 * les adresses : la fin de l'adresse est donnée aussi, pour la page ouverte par un autre nom. */
#define LIEN_REINITIALISER "/vigie/connexion.html#reinitialiser="
static void liens_reinitialisation(const st_api *a, const char *token, ge_ds *d)
{
    char ip[3][ST_CNX_IP_MAX];
    bool partout = !a->ecoute_ip[0] || !strcmp(a->ecoute_ip, "0.0.0.0") || !strcmp(a->ecoute_ip, "::");
    size_t n = partout ? st_cnx_adresses(ip, 3) : 1;
    if (!partout) memcpy(ip[0], a->ecoute_ip, sizeof ip[0]);
    if (n) ge_ds_cat(d, "ouvrez ce lien dans les 30 minutes (il ne sert qu'une fois) :");
    for (size_t i = 0; i < n; i++) {
        bool six = strchr(ip[i], ':') != nullptr;
        st_ds_printf(d, "\n%shttp://%s%s%s:%u" LIEN_REINITIALISER "%s", i ? "ou " : "", six ? "[" : "", ip[i], six ? "]" : "",
                     a->ecoute_port, token);
    }
    if (partout)
        st_ds_printf(d, "%s la page de la station à son adresse habituelle, en ajoutant à la fin de l'adresse :\n"
                     LIEN_REINITIALISER "%s", n ? "\n\nSi ce lien ne s'ouvre pas, ouvrez" :
                     "dans les 30 minutes (une seule fois), ouvrez", token);
}

/* `POST /api/login/forgot` : lien de réinitialisation, à usage unique, valable 30 min, envoyé à
 * l'adresse des alertes seulement (`notify::send_reset_mail`, en tâche de fond). Même réponse
 * dans tous les cas ; demandes limitées par adresse. */
static void login_forgot(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    uint64_t now = st_mono_ns(), wait;
    ge_ds k = {0};
    st_ds_printf(&k, "oubli:%s", c->r->peer_ip);
    if (st_per_address_locked(&a->per_address, k.s, now, &wait)) {
        ge_ds m = {0};
        st_ds_printf(&m, "trop de demandes : réessayez dans %llu s", (unsigned long long)wait);
        err(out, 429, "quota_exceeded", m.s, true);
        ge_ds_free(&m);
        ge_ds_free(&k);
        return;
    }
    uint64_t x;
    bool s1 = st_per_address_fail(&a->per_address, k.s, now, &x);
    bool s2 = st_per_address_fail(&a->per_address, "oubli:station", now, &x);
    ge_ds_free(&k);
    sj *o = sj_obj();
    if (o && sj_set(o, "ok", sj_bool(true)) && sj_set(o, "message", sj_str(FORGOT_MESSAGE)))
        json_resp(out, 200, o);
    else
        sj_free(o);
    hdr(out, "cache-control", "no-store");
    if (s1 || s2 || st_per_address_locked(&a->per_address, "oubli:station", now, &wait) || !email_configured(a) ||
        !st_login_configured(a->login))
        return;
    char token[49];
    if (st_oubli_issue(&a->oubli, now, token)) {
        ge_ds liens = {0};
        liens_reinitialisation(a, token, &liens);
        ge_ds body = {0};
        /* Écart voulu avec le Rust : le lien mène à la page Vigie de
         * connexion, qui prend le jeton, et non à l'ancienne interface (`/#reinitialiser=`).
         * Déclaré dans banc/alertes.py (lien_vigie). */
        st_ds_printf(&body,
                     "Une réinitialisation du mot de passe de la station a été demandée depuis %s.\n\nPour choisir un "
                     "nouveau mot de passe, %s\n\nTous les appareils connectés seront déconnectés. "
                     "Si vous n'avez rien demandé, ignorez ce message : le mot de passe actuel reste valable.",
                     c->r->peer_ip, liens.s ? liens.s : "");
        if (liens.s) OPENSSL_cleanse(liens.s, liens.len);
        ge_ds_free(&liens);
        st_notify_send_reset_mail(a->base, &a->cfg->notify, a->dir, body.s ? body.s : "");
        if (body.s) OPENSSL_cleanse(body.s, body.len);
        ge_ds_free(&body);
        OPENSSL_cleanse(token, sizeof token);
        fprintf(stderr, "connexion : lien de réinitialisation envoyé (demande de %s)\n", c->r->peer_ip);
    }
}

/* `POST /api/login/reset` `{token, password}`. */
static void login_reset(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"token", SF_STRING, false}, {"password", SF_STRING, false}};
    sf_value b[2];
    if (!json_extract(c->r, "ResetRequest", F, 2, b, out)) return;
    st_api *a = c->a;
    uint64_t now = st_mono_ns(), wait;
    ge_ds k = {0};
    st_ds_printf(&k, "ip:%s", c->r->peer_ip);
    if (st_per_address_locked(&a->per_address, k.s, now, &wait)) {
        ge_ds m = {0};
        st_ds_printf(&m, "trop d'essais : réessayez dans %llu s", (unsigned long long)wait);
        err(out, 429, "login_locked", m.s, true);
        ge_ds_free(&m);
    } else if (ge_sv_chars(ge_sv_of(b[1].s, b[1].sn)) < 8) {
        err(out, 422, "login_setup_refused", "mot de passe de l'interface : 8 caractères au moins", false);
    } else if (!st_oubli_consume(&a->oubli, b[0].s, b[0].sn, now)) {
        login_failed(a, c->r->peer_ip);
        err(out, 400, "reset_invalid", "lien invalide, expiré ou déjà utilisé", false);
    } else {
        ge_ds line = {0}, e = {0};
        if (st_login_change(a->login, b[1].s, b[1].sn, &line, &e)) {
            char fp[65];
            st_sess_fingerprint(line.s, fp);
            size_t n = st_sessions_rekey(&a->sessions, fp);
            ge_ds r = {0};
            st_ds_printf(&r, "depuis %s ; %zu appareil(s) déconnecté(s)", c->r->peer_ip, n);
            garde_note(a, "securite:mot-de-passe", "Mot de passe réinitialisé par courriel", r.s,
                       "mot de passe oublié",
                       "si personne ne l'a demandé, la boîte aux lettres des alertes est peut-être compromise : "
                       "réinitialisez sur la machine (sudo rtkc-station --reset-password)");
            ge_ds_free(&r);
            open_session(c, out);
        } else {
            err(out, 422, "login_setup_refused", e.s ? e.s : "", false);
        }
        ge_ds_free(&line);
        ge_ds_free(&e);
    }
    ge_ds_free(&k);
    if (b[1].s) OPENSSL_cleanse(b[1].s, b[1].sn);
    st_serde_values_free(b, 2);
}

/* `POST /api/notify/test` (code) : un envoi d'essai sur tous les canaux réglés ; le résultat se
 * lit ensuite dans `GET /api/settings` (`notify.last_sent`, `notify.last_error`). */
static void notify_test(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"action", SF_STRING, true}};
    sf_value b[1];
    if (!json_extract(c->r, "ActionOnly", F, 1, b, out)) return;
    st_serde_values_free(b, 1);
    if (need_login(c, out)) return;
    if (!c->a->cfg->has_notify) {
        err(out, 409, "notify_unset", "aucune alerte envoyée n'est réglée (Réglages, « Alertes envoyées »)", false);
        return;
    }
    st_notify_publish("test", "test", "info", "essai demandé depuis la page : les alertes arrivent bien ici");
    sj *o = sj_obj();
    if (o && sj_set(o, "queued", sj_bool(true)))
        json_resp(out, 202, o);
    else
        sj_free(o);
}

static void logout(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    const char *id = nullptr;
    bool all = false;
    static const sf_field F[] = {{"id", SF_OPT_STRING, true}, {"all", SF_BOOL, true}};
    sf_value b[2] = {0};
    if (c->r->body_n) {
        ge_ds m = {0};
        int st = st_serde_struct(c->r->body, c->r->body_n, "SessionLogout", F, 2, b, &m);
        ge_ds_free(&m);
        if (st) {
            err(out, 400, "invalid_request", "demande illisible", false);
            return;
        }
        if (b[0].present && !b[0].is_null) id = b[0].s;
        all = b[1].present && b[1].b;
    }
    const char *cur = c->session;
    bool remote = all || (id && !(cur && strcmp(cur, id) == 0));
    /* Fermer la session d'un autre appareil demande la sienne. */
    if (remote && !gere(c) && (st_mode_herite() ? need_login(c, out) : need_session(c, out))) {
        st_serde_values_free(b, 2);
        return;
    }
    size_t gone = 0;
    bool me = false;
    if (all) {
        gone = st_sessions_revoke_all(&a->sessions);
        me = true;
    } else if (id && remote) {
        gone = st_sessions_revoke_id(&a->sessions, id);
    } else {
        char *t = session_cookie(c->r);
        if (t) {
            gone = st_sessions_revoke_token(&a->sessions, t, strlen(t));
            me = true;
            free(t);
        }
    }
    if (gone) fprintf(stderr, "connexion : %zu appareil(s) déconnecté(s)\n", gone);
    sj *o = sj_obj();
    sj *list = me || !gere(c) ? sj_arr() : st_sessions_list(&a->sessions, cur);
    if (o && list && sj_set(o, "ok", sj_bool(true)) && sj_set(o, "revoked", sj_u64(gone)) && sj_set(o, "sessions", list))
        json_resp(out, 200, o);
    else
        sj_free(o);
    hdr(out, "cache-control", "no-store");
    if (me) {
        ge_ds ck = {0};
        st_sess_clear_cookie(&ck, forwarded_https(c->r));
        hdr(out, "set-cookie", ck.s ? ck.s : "");
        ge_ds_free(&ck);
    }
    st_serde_values_free(b, 2);
}

/* ---- Pages, configuration, journal ------------------------------------------------------- */
/* Les champs HTTP de type liste peuvent arriver en plusieurs lignes. */
static const char *asset_field(const st_req *r, const char *name, ge_ds *joined)
{
    if (r->header != st_cnx_entete) return hv(r, name);
    const struct evkeyvalq *h = r->hctx;
    const char *first = nullptr;
    for (const struct evkeyval *k = h->tqh_first; k; k = k->next.tqe_next) {
        if (!ge_sv_eq_ignore_ascii_case(ge_sv_cstr(k->key), ge_sv_cstr(name))) continue;
        if (!first) {
            first = k->value;
            continue;
        }
        if (!joined->s) ge_ds_cat(joined, first);
        ge_ds_cat(joined, ",");
        ge_ds_cat(joined, k->value);
    }
    return joined->s ? joined->s : first;
}

/* La variante décide de l'étiquette, y compris pour HEAD et 304.
 * Aucun travail de compression dans la boucle réseau. */
static void serve_asset(const st_req *r, st_resp *out, const st_web_file *file)
{
    hdr(out, "vary", "Accept-Encoding");
    ge_ds codes = {0}, tags = {0};
    int encoding = st_web_encoding(asset_field(r, "accept-encoding", &codes));
    if (codes.oom) encoding = -1;
    ge_ds_free(&codes);
    if (encoding < 0) {
        out->status = 406;
        return;
    }
    const char *tag = encoding ? file->gzip_etag : file->etag;
    hdr(out, "etag", tag);
    if (encoding) hdr(out, "content-encoding", "gzip");
    bool cached = st_web_matches(asset_field(r, "if-none-match", &tags), tag) && !tags.oom;
    ge_ds_free(&tags);
    if (cached) {
        out->status = 304;
        return;
    }
    if (!strcmp(r->method, "HEAD")) {
        out->web_head_size = encoding ? file->size : file->original;
        return;
    }
    if (encoding) {
        ge_ds_catn(&out->body, (const char *)file->gzip, file->size);
        if (!out->body.oom) return;
    } else {
        unsigned char *data = st_web_decode(file);
        if (data) {
            out->body = (ge_ds){.s = (char *)data, .len = file->original, .cap = file->original + 1};
            return;
        }
    }
    st_resp_free(out);
    text_resp(out, 500, "resource unavailable");
}

static void ui(ctx_t *c, st_resp *out)
{
    /* Programme unique : l'ancienne page (station.html du Rust) n'est plus servie ; la racine mène à
     * l'accueil Vigie, comme /vigie (302, sans corps). Une ancienne adresse « /#onglet » garde son
     * ancre côté navigateur (redirection sans ancre : le navigateur reprend la sienne) et ouvre
     * l'accueil. Hors programme unique : page du Rust, octet pour octet. */
    if (st_prov_unique()) {
        out->status = 302;
        hdr(out, "location", "/vigie/accueil.html");
        hdr(out, "cache-control", "no-store");
        return;
    }
    const st_web_file *f = st_web_find(c->a->edition == ST_EDITION_MASTER ? "station-master.html" : "station.html", false);
    out->status = 200;
    hdr(out, "content-type", "text/html; charset=utf-8");
    hdr(out, "cache-control", "no-store");
    hdr(out, "x-content-type-options", "nosniff");
    if (f) serve_asset(c->r, out, f);
}

/* Décodage pourcentage d'un segment de chemin (`Path<String>` d'axum) : faux si le résultat
 * n'est pas de l'UTF-8. */
static int hexval(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static char *pct_decode(const char *s, size_t n, bool *nul)
{
    ge_ds d = {0};
    for (size_t i = 0; i < n; i++) {
        int h1, h2;
        if (s[i] == '%' && i + 2 < n && (h1 = hexval((unsigned char)s[i + 1])) >= 0 &&
            (h2 = hexval((unsigned char)s[i + 2])) >= 0) {
            ge_ds_ch(&d, (char)(h1 * 16 + h2));
            i += 2;
        } else {
            ge_ds_ch(&d, s[i]);
        }
    }
    size_t len = d.len;
    char *r = st_ds_take(&d);
    *nul = r && strlen(r) != len;
    if (r && !ge_utf8_valid(r, len)) {
        free(r);
        return nullptr;
    }
    return r;
}

static void ui_script(ctx_t *c, st_resp *out, const char *name)
{
    static const char *const OK[] = {"common.js", "i18n-en.js", "settings.js", "hubx.js",  "monitor.js",
                                     "agents.js", "tabs.js",    "receiver.js", "system.js", "diag.js",
                                     "records.js", "flux.js",   "webui.js",    "position.js",
                                     "bibliotheques.json", "charte.css"};
    const st_web_file *f = nullptr;
    for (size_t i = 0; i < sizeof OK / sizeof OK[0] && !f; i++)
        if (strcmp(name, OK[i]) == 0) f = st_web_find(name, false);
    if (!f) {
        text_resp(out, 404, "");
        return;
    }
    size_t n = strlen(name);
    const char *kind = n >= 5 && strcmp(name + n - 5, ".json") == 0  ? "application/json"
                       : n >= 4 && strcmp(name + n - 4, ".css") == 0 ? "text/css; charset=utf-8"
                                                                     : "text/javascript; charset=utf-8";
    out->status = 200;
    hdr(out, "content-type", kind);
    hdr(out, "cache-control", "max-age=300");
    hdr(out, "x-content-type-options", "nosniff");
    serve_asset(c->r, out, f);
}

/* GET /polices/{nom} : police des titres de la charte commune (crates/charte/polices) et sa licence,
 * Station C SEULEMENT (la Station Rust répond 404 ; la page garde la police du système). Gardée un
 * an par le navigateur : le fichier ne change pas, une nouvelle version prendra un autre nom. */
static bool police(const st_req *r, st_resp *out)
{
    const char *p = r->path;
    static const struct {
        const char *path, *name, *kind;
    } P[] = {{"/polices/BricolageGrotesque-variable.ttf", "polices/BricolageGrotesque-variable.ttf", "font/ttf"},
             {"/polices/OFL-BricolageGrotesque.txt", "polices/OFL-BricolageGrotesque.txt", "text/plain; charset=utf-8"}};
    for (size_t i = 0; i < sizeof P / sizeof P[0]; i++) {
        if (strcmp(p, P[i].path) != 0) continue;
        const st_web_file *f = st_web_find(P[i].name, false);
        if (!f) return false;
        out->status = 200;
        hdr(out, "content-type", P[i].kind);
        hdr(out, "cache-control", "public, max-age=31536000");
        hdr(out, "x-content-type-options", "nosniff");
        serve_asset(r, out, f);
        return true;
    }
    return false;
}

/* GET /vigie/{nom} : interface Vigie (station-reseau/vigie/, intégrée au programme, st_vigie_ui.h),
 * PROPRE À LA STATION C (la Station Rust répond 404). Nom cherché tel quel dans la liste fermée :
 * « .. », chemin absolu, majuscules différentes, tout autre nom → 404. Pages : revalidées à chaque
 * chargement, avec la politique de sécurité des pages Vigie (aucun script ni style en ligne, aucun
 * gestionnaire en ligne, rien d'extérieur ; attributs style permis, comme au hub C) ; polices gardées
 * un an ; feuille et scripts revalidés au bout de 5 minutes. « /vigie » et « /vigie/ » mènent à
 * l'accueil. Aucune donnée de visiteur n'est lue ni gardée ici. */
#define ST_CSP_VIGIE                                                                                                   \
    "default-src 'none'; script-src 'self'; script-src-attr 'none'; style-src 'self'; style-src-elem 'self'; "        \
    "style-src-attr 'unsafe-inline'; img-src 'self'; connect-src 'self'; font-src 'self'; frame-ancestors 'none'; "   \
    "base-uri 'none'; form-action 'none'"
static void not_found(st_resp *out);
static bool vigie_ui(const st_req *r, st_resp *out)
{
    const char *p = r->path;
    if (strcmp(p, "/vigie") != 0 && strncmp(p, "/vigie/", 7) != 0) return false;
    if (strcmp(r->method, "GET") != 0 && strcmp(r->method, "HEAD") != 0) {
        out->status = 405;
        hdr(out, "allow", "GET,HEAD");
        return true;
    }
    if (strcmp(p, "/vigie") == 0 || strcmp(p, "/vigie/") == 0) {
        out->status = 302;
        hdr(out, "location", "/vigie/accueil.html");
        hdr(out, "cache-control", "no-store");
        return true;
    }
    const st_web_file *f = st_web_find(p + 7, true);
    if (!f) {
        not_found(out);
        return true;
    }
    bool page = strncmp(f->mime, "text/html", 9) == 0, police = strncmp(f->name, "polices/", 8) == 0;
    out->status = 200;
    hdr(out, "content-type", f->mime);
    hdr(out, "cache-control", page ? "no-cache" : police ? "public, max-age=31536000" : "public, max-age=300");
    hdr(out, "x-content-type-options", "nosniff");
    if (page) {
        hdr(out, "content-security-policy", ST_CSP_VIGIE);
        hdr(out, "referrer-policy", "no-referrer");
        hdr(out, "x-frame-options", "DENY");
    }
    serve_asset(r, out, f);
    return true;
}

/* `redacted(cfg)` : sans chemin ni nom de secret des sorties NTRIP, sans coordonnée, avec
 * `position_declared`. */
static sj *redacted(const st_config *cfg)
{
    st_config *c = (st_config *)cfg; /* champs échangés le temps de l'écriture, puis rendus */
    size_t np = c->n_pipelines;
    typedef struct {
        bool has_ecef, has_llh;
    } pos_t;
    pos_t *saved = calloc(np + 1, sizeof *saved);
    if (!saved) return nullptr;
    for (size_t i = 0; i < np; i++) {
        st_pipeline *p = &c->pipelines[i];
        saved[i] = (pos_t){p->station.has_ecef, p->station.has_llh};
        if (p->has_station && (p->station.has_ecef || p->station.has_llh)) p->station.has_ecef = p->station.has_llh = false;
    }
    /* secrets des sorties NTRIP */
    size_t total = 0;
    for (size_t i = 0; i < np; i++) total += c->pipelines[i].n_outputs;
    char **keep = calloc(2 * total + 1, sizeof *keep);
    if (!keep) {
        free(saved);
        return nullptr;
    }
    size_t k = 0;
    for (size_t i = 0; i < np; i++)
        for (size_t j = 0; j < c->pipelines[i].n_outputs; j++) {
            st_output *o = &c->pipelines[i].outputs[j];
            keep[k++] = o->secret.password_file;
            keep[k++] = o->secret.password_env;
            if (o->kind == ST_OUT_NTRIP) {
                if (o->secret.password_file) o->secret.password_file = (char *)"(fichier)";
                if (o->secret.password_env) o->secret.password_env = (char *)"(variable)";
            }
        }
    ge_ds d = {0};
    st_config_json(&d, c);
    k = 0;
    for (size_t i = 0; i < np; i++)
        for (size_t j = 0; j < c->pipelines[i].n_outputs; j++) {
            st_output *o = &c->pipelines[i].outputs[j];
            o->secret.password_file = keep[k++];
            o->secret.password_env = keep[k++];
        }
    for (size_t i = 0; i < np; i++) {
        c->pipelines[i].station.has_ecef = saved[i].has_ecef;
        c->pipelines[i].station.has_llh = saved[i].has_llh;
    }
    free(keep);
    sj *v = d.oom ? nullptr : sj_parse(d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    sj *ps = v ? sj_get_mut(v, "pipeline") : nullptr;
    for (size_t i = 0; ps && ps->kind == SJ_ARR && i < ps->a.n && i < np; i++) {
        sj *s = sj_get_mut(ps->a.v[i], "station");
        if (s && s->kind == SJ_OBJ) {
            double e[3];
            bool declared = c->pipelines[i].has_station && st_station_position_ecef(&c->pipelines[i].station, e);
            sj_set(s, "position_declared", sj_bool(declared));
        }
    }
    free(saved);
    return v;
}

/* Ni le nom de connexion de la source, ni celui du caster local ne sont
 * publics. Le formulaire peut distinguer un champ masqué d'un champ vide. */
static void masquer_identifiants(sj *pipes, const char *table)
{
    if (!pipes || pipes->kind != SJ_ARR) return;
    for (size_t j = 0; j < pipes->a.n; j++) {
        sj *elems = sj_get_mut(pipes->a.v[j], table);
        if (!elems || elems->kind != SJ_ARR) continue;
        for (size_t k = 0; k < elems->a.n; k++) {
            sj *o = elems->a.v[k];
            const sj *user = sj_get(o, "user");
            if (!user || sj_is_null(user)) continue;
            sj_remove(o, "user");
            sj_set(o, "user_masked", sj_bool(true));
        }
    }
}

static void masquer_champ(sj *o, const char *nom, const char *masque)
{
    const sj *v = o && o->kind == SJ_OBJ ? sj_get(o, nom) : nullptr;
    if (!v || sj_is_null(v)) return;
    sj_remove(o, nom);
    sj_set(o, masque, sj_bool(true));
}

/* Dépôt où partent les enregistrements : son nom et son chemin ne regardent que le propriétaire. */
static void masquer_depots(sj *pipes, const char *table)
{
    if (!pipes || pipes->kind != SJ_ARR) return;
    for (size_t j = 0; j < pipes->a.n; j++) {
        sj *elems = sj_get_mut(pipes->a.v[j], table);
        for (size_t k = 0; elems && elems->kind == SJ_ARR && k < elems->a.n; k++)
            masquer_champ(elems->a.v[k], "push", "push_masked");
    }
}

static void masquer_alertes(sj *v)
{
    if (!v || v->kind != SJ_OBJ) return;
    static const char *const noms[][2] = {
        {"email_user", "email_user_masked"}, {"telegram_chat_id", "telegram_chat_id_masked"},
        {"ntfy", "ntfy_masked"}, {"webhook", "webhook_masked"},
        {"email_to", "email_to_masked"}, {"email_from", "email_from_masked"}
    };
    for (size_t i = 0; i < sizeof noms / sizeof *noms; ++i) {
        const sj *champ = sj_get(v, noms[i][0]);
        if (!champ || sj_is_null(champ)) continue;
        sj_remove(v, noms[i][0]);
        sj_set(v, noms[i][1], sj_bool(true));
    }
}

static const char *cherche(const char *t, size_t n, const char *quoi, size_t k)
{
    for (const char *p = t; k && n >= k && (p = memchr(p, quoi[0], (size_t)(t + n - k + 1 - p))); p++)
        if (!memcmp(p, quoi, k)) return p;
    return nullptr;
}

/* Remplace `quoi` (au moins `min` octets) partout dans `t`. */
static void effacer_texte(ge_ds *t, const char *quoi, size_t n, size_t min)
{
    if (!t->s || n < min) return;
    ge_ds r = {0};
    size_t i = 0;
    for (const char *p; i < t->len && (p = cherche(t->s + i, t->len - i, quoi, n)); i = (size_t)(p - t->s) + n) {
        ge_ds_catn(&r, t->s + i, (size_t)(p - t->s) - i);
        ge_ds_cat(&r, "•••");
    }
    if (!i) return;
    ge_ds_catn(&r, t->s + i, t->len - i);
    ge_ds_free(t);
    if (r.oom) ge_ds_free(&r);
    *t = r;
}

/* Dépôt d'envoi (« nom:chemin » de rclone) cité dans un texte : en entier, puis son nom seul (« nom: »). */
static void effacer_depot(ge_ds *t, const char *d)
{
    const char *p = d ? strchr(d, ':') : nullptr;
    if (!p) return;
    if (p[1]) effacer_texte(t, d, strlen(d), 1);
    size_t n = (size_t)(p - d);
    if (strspn(d, "0123456789") < n) effacer_texte(t, d, n + 1, 3); /* « 12: » est aussi une heure */
}

static void effacer_depots(const st_config *cfg, ge_ds *t)
{
    for (size_t i = 0; i < cfg->n_pipelines; i++)
        for (size_t j = 0; j < cfg->pipelines[i].n_outputs; j++) effacer_depot(t, cfg->pipelines[i].outputs[j].push);
    if (cfg->has_backup) effacer_depot(t, cfg->backup.remote);
}

/* Adresses d'alerte et courriels réglés, où qu'ils soient cités (erreur d'envoi, journal, conseil) : une
 * adresse de webhook ou un sujet ntfy suffit à publier, et souvent à lire. */
static void effacer_alertes(const st_config *cfg, ge_ds *t)
{
    if (!cfg->has_notify) return;
    const st_notify_config *n = &cfg->notify;
    const char *const adresses[] = {n->webhook, n->ntfy};
    for (size_t i = 0; i < sizeof adresses / sizeof *adresses; i++)
        if (adresses[i]) effacer_texte(t, adresses[i], strlen(adresses[i]), 4);
    const char *const courriels[] = {n->email_to, n->email_from, n->email_user};
    for (size_t i = 0; i < sizeof courriels / sizeof *courriels; i++)
        for (const char *p = courriels[i]; p && *p;) {
            size_t k = strcspn(p, ", ");
            if (memchr(p, '@', k)) effacer_texte(t, p, k, 4);
            p += k;
            p += strspn(p, ", ");
        }
}

static void masquer_configuration(sj *v)
{
    if (!v) return;
    sj *pipes = sj_get_mut(v, "pipeline");
    masquer_identifiants(pipes, "input");
    masquer_identifiants(pipes, "output");
    masquer_depots(pipes, "output");
    masquer_champ(sj_get_mut(v, "backup"), "remote", "remote_masked");
    masquer_alertes(sj_get_mut(v, "notify"));
}

static void config(ctx_t *c, st_resp *out)
{
    sj *o = redacted(c->a->cfg);
    if (!c->session) masquer_configuration(o);
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

static void journal_etats(ctx_t *c, st_resp *out)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "entries", st_etats_read(c->a->dir, 200)))
        json_resp(out, 200, o);
    else
        sj_free(o);
    hdr(out, "cache-control", "no-store");
}

static void position_parse(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"text", SF_STRING, false}};
    sf_value b[1];
    if (!json_extract(c->r, "ReportText", F, 1, b, out)) return;
    const char *t = b[0].s ? b[0].s : "";
    size_t n = b[0].s ? b[0].sn : 0;
    st_pr_parsed p;
    const char *e = nullptr;
    st_pr_status s = st_pr_parse(t, n, &p, &e);
    if (s == ST_PR_OK) {
        out->status = 200;
        hdr(out, "content-type", "application/json");
        st_pr_json(&out->body, &p);
        hdr(out, "cache-control", "no-store");
        st_pr_free(&p);
    } else if (s == ST_PR_ERR) {
        err(out, 422, "report_unreadable", e ? e : "", false);
    } else {
        /* le Rust panique : la connexion est coupée sans réponse (voir « Défauts », tranche 1) */
        out->status = -1;
    }
    st_serde_values_free(b, 1);
}

/* ---- État : /health, /api/status, /api/position ----------------------------------------- */
static void health(ctx_t *c, st_resp *out)
{
    sj *s = st_shared_snapshot(c->a->shared, st_now_ms());
    if (!s) {
        err(out, 500, "internal", "état indisponible", true);
        return;
    }
    const char *h = "";
    size_t hn = 0;
    (void)sj_as_str(sj_get(s, "health"), &h, &hn);
    bool ok = !(hn == 5 && memcmp(h, "error", 5) == 0);
    sj *o = sj_obj();
    if (o && sj_set(o, "ok", sj_bool(ok)) && sj_set(o, "health", sj_clone(sj_get(s, "health"))) &&
        sj_set(o, "reason", sj_clone(sj_get(s, "health_reason"))))
        json_resp(out, ok ? 200 : 503, o);
    else
        sj_free(o);
    sj_free(s);
}

/* Un mot de passe existe et ce visiteur n'est ni connecté ni en accès local libre. */
static bool lecture_fermee(const ctx_t *c)
{
    return !st_mode_herite() && st_login_line(c->a->login) && !autorise(c);
}

/* État minimal pour un visiteur non connecté : la Station marche-t-elle, reçoit-elle ses récepteurs ? */
static void status_minimal(ctx_t *c, sj *s, st_resp *out)
{
    sj *o = sj_obj(), *l = sj_arr();
    const sj *ps = sj_get(s, "pipelines");
    bool ok = o && l;
    for (size_t i = 0; ok && ps && i < sj_len(ps); i++) {
        /* « receiving » si une entrée reçoit, sinon l'état de la première. */
        const sj *entrees = sj_get(sj_at(ps, i), "inputs"), *etat = nullptr;
        for (size_t k = 0; entrees && k < sj_len(entrees); k++) {
            const sj *e = sj_get(sj_at(entrees, k), "state");
            const char *t;
            size_t n;
            bool recoit = sj_as_str(e, &t, &n) && !strcmp(t, "receiving");
            if (!etat || recoit) etat = e;
            if (recoit) break;
        }
        sj *p = sj_obj();
        ok = p && sj_set(p, "state", etat ? sj_clone(etat) : sj_null());
        if (ok) ok = sj_push(l, p);
        else sj_free(p);
    }
    ok = ok && sj_set(o, "health", sj_clone(sj_get(s, "health"))) &&
         sj_set(o, "login_configured", sj_bool(st_login_configured(c->a->login))) &&
         sj_set(o, "has_session", sj_bool(false)) && sj_set(o, "local_access", sj_bool(false)) &&
         sj_set(o, "logged_in", sj_bool(false));
    if (ok) {
        ok = sj_set(o, "pipelines", l);
        l = nullptr;
    }
    sj_free(l);
    sj_free(s);
    if (ok) {
        json_resp(out, 200, o);
        hdr(out, "cache-control", "no-store");
        return;
    }
    sj_free(o);
    err(out, 500, "internal", "état indisponible", true);
}

static void status(ctx_t *c, st_resp *out)
{
    sj *s = st_shared_snapshot(c->a->shared, st_now_ms());
    if (!s) {
        err(out, 500, "internal", "état indisponible", true);
        return;
    }
    if (lecture_fermee(c)) {
        status_minimal(c, s, out);
        return;
    }
    const st_config *cfg = c->a->cfg;
    ge_sv t = ge_sv_trim(ge_sv_cstr(cfg->tagline ? cfg->tagline : ""));
    char *tag = t.n ? st_strndup(t.p, t.n) : st_strdup(ST_DEFAULT_TAGLINE);
    bool ok = tag && sj_set(s, "tagline", sj_str(tag)) &&
              sj_set(s, "login_configured", sj_bool(st_login_configured(c->a->login))) &&
              sj_set(s, "has_session", sj_bool(c->session != nullptr)) &&
              sj_set(s, "local_access", sj_bool(libre(c->a, c->r))) &&
              sj_set(s, "logged_in", sj_bool(autorise(c)));
    /* Rappel des pages tant que tout le réseau local peut changer les réglages. */
    if (ok && !st_mode_herite() && c->local && sans_mot_de_passe(c->a)) ok = sj_set(s, "password_missing", sj_bool(true));
    free(tag);
    if(ok&&sj_len(sj_get(s,"hubs"))){
        sj *view=st_position_view(cfg,s,true);
        sj *refs=st_vigie_refs(c->a->dir,nullptr,false,view);
        sj *prefs=st_vigie_settings_json(st_vigie_get_settings(c->a->vigie));
        ok=sj_set(s,"hub_notices",st_shared_notices(c->a->shared,sj_get_mut(s,"hubs"),refs,sj_get(prefs,"hub_read"),st_now_ms(),autorise(c)));
        sj_free(prefs);sj_free(refs);sj_free(view);
    }
    if(ok)st_online_notice(c->a->online,s);
    sj *cap = ok ? st_shared_capacity(c->a->shared, s, st_mono_ns()) : nullptr;
    if (ok && cap && sj_set(s, "capacity", cap)) {
        json_resp(out, 200, s);
        hdr(out, "cache-control", "no-store");
        return;
    }
    sj_free(s);
    err(out, 500, "internal", "état indisponible", true);
}

static void position_view(ctx_t *c, st_resp *out)
{
    sj *s = st_shared_snapshot(c->a->shared, st_now_ms());
    sj *v = s ? st_position_view(c->a->cfg, s, autorise(c)) : nullptr;
    sj_free(s);
    if (!v) {
        err(out, 500, "internal", "état indisponible", true);
        return;
    }
    json_resp(out, 200, v);
    hdr(out, "cache-control", "no-store");
}

/* ---- Requête (`Query<HashMap<String, String>>`) ------------------------------------------ */
static int hexv(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Décodage `application/x-www-form-urlencoded` (« + » → espace, %XX, UTF-8 avec remplacement). */
static char *form_decode(const char *s, size_t n)
{
    ge_ds d = {0};
    for (size_t i = 0; i < n; i++) {
        int a, b;
        if (s[i] == '+') {
            ge_ds_ch(&d, ' ');
        } else if (s[i] == '%' && i + 2 < n && (a = hexv((unsigned char)s[i + 1])) >= 0 &&
                   (b = hexv((unsigned char)s[i + 2])) >= 0) {
            ge_ds_ch(&d, (char)(a * 16 + b));
            i += 2;
        } else {
            ge_ds_ch(&d, s[i]);
        }
    }
    /* String::from_utf8_lossy */
    ge_ds o = {0};
    size_t i = 0;
    while (i < d.len) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)d.s + i, d.len - i, &cp);
        if (w == 0) {
            ge_ds_cat(&o, "\xef\xbf\xbd");
            i++;
        } else {
            ge_ds_catn(&o, d.s + i, w);
            i += w;
        }
    }
    ge_ds_free(&d);
    return st_ds_take(&o);
}

/* Valeur de `key` dans la requête (la dernière l'emporte, comme HashMap) ; possédée. */
static char *query_get(const char *q, const char *key)
{
    char *found = nullptr;
    if (!q) return nullptr;
    size_t n = strlen(q), a = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && q[i] != '&') continue;
        if (i > a) {
            const char *eq = memchr(q + a, '=', i - a);
            size_t kl = eq ? (size_t)(eq - (q + a)) : i - a;
            char *k = form_decode(q + a, kl);
            if (k && strcmp(k, key) == 0) {
                free(found);
                found = eq ? form_decode(eq + 1, (size_t)(q + i - eq - 1)) : st_strdup("");
            }
            free(k);
        }
        a = i + 1;
    }
    return found;
}

static char *query_get_n(const char *q, const char *key, size_t *len)
{
    char *found = nullptr;
    *len = 0;
    if (!q) return nullptr;
    size_t n = strlen(q), a = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && q[i] != '&') continue;
        if (i > a) {
            const char *eq = memchr(q + a, '=', i - a);
            size_t kl = eq ? (size_t)(eq - (q + a)) : i - a;
            char *k = form_decode(q + a, kl);
            if (k && strcmp(k, key) == 0) {
                free(found);
                found = eq ? form_decode(eq + 1, (size_t)(q + i - eq - 1)) : st_strdup("");
                /* longueur réelle : les %00 décodés restent dans la valeur */
                *len = 0;
                if (found && eq) {
                    ge_ds d = {0};
                    size_t vl = (size_t)(q + i - eq - 1);
                    const char *v = eq + 1;
                    for (size_t j = 0; j < vl; j++) {
                        int x, y;
                        if (v[j] == '+')
                            ge_ds_ch(&d, ' ');
                        else if (v[j] == '%' && j + 2 < vl &&
                                 (x = hexv((unsigned char)v[j + 1])) >= 0 && (y = hexv((unsigned char)v[j + 2])) >= 0) {
                            ge_ds_ch(&d, (char)(x * 16 + y));
                            j += 2;
                        } else
                            ge_ds_ch(&d, v[j]);
                    }
                    ge_ds o = {0};
                    size_t j = 0;
                    while (j < d.len) {
                        uint32_t cp;
                        size_t w = gc_utf8_decode((const uint8_t *)d.s + j, d.len - j, &cp);
                        if (w == 0) {
                            ge_ds_cat(&o, "\xef\xbf\xbd");
                            j++;
                        } else {
                            ge_ds_catn(&o, d.s + j, w);
                            j += w;
                        }
                    }
                    ge_ds_free(&d);
                    free(found);
                    *len = o.len;
                    found = st_ds_take(&o);
                }
            }
            free(k);
        }
        a = i + 1;
    }
    return found;
}

/* ---- Surveillance ------------------------------------------------------------------------ */
static void monitor_now(ctx_t *c, st_resp *out)
{
    json_resp(out, 200, st_mon_current(c->a->mon));
    hdr(out, "cache-control", "no-store");
}

static void monitor_history(ctx_t *c, st_resp *out)
{
    uint64_t minutes = 60, points = 360, v;
    char *m = query_get(c->r->query, "minutes"), *p = query_get(c->r->query, "points");
    if (m && ge_parse_uint(ge_sv_cstr(m), UINT64_MAX, &v)) minutes = v;
    if (p && ge_parse_uint(ge_sv_cstr(p), UINT64_MAX, &v)) points = v;
    free(m);
    free(p);
    minutes = minutes < 1 ? 1 : minutes > 24 * 60 ? 24 * 60 : minutes;
    points = points < 10 ? 10 : points > 2000 ? 2000 : points;
    json_resp(out, 200, st_mon_history(c->a->mon, st_now_ms(), minutes, (size_t)points));
    hdr(out, "cache-control", "no-store");
}

/* ---- Flux (fluxhist.rs : `history`, `report`) ------------------------------------------- */
void st_api_set_recording_days(st_api *a, st_recording_days_fn fn, void *arg)
{
    a->recording_days = fn;
    a->recording_arg = arg;
}

void st_api_set_detected(st_api *a, st_detected_fn fn, void *arg)
{
    a->detected = fn;
    a->detected_arg = arg;
}

void st_api_set_flux(st_api *a, st_flux_history_fn h, st_flux_report_fn r, void *arg)
{
    a->flux_history = h;
    a->flux_report = r;
    a->flux_arg = arg;
}

/* `u64::from_str` : texte d'erreur de ParseIntError, nullptr si lu. */
static const char *parse_u64_err(const char *s, uint64_t *out)
{
    size_t i = s[0] == '+' ? 1 : 0;
    if (!s[0]) return "cannot parse integer from empty string";
    if (!s[i]) return "invalid digit found in string";
    uint64_t v = 0;
    for (; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return "invalid digit found in string";
        if (ckd_mul(&v, v, 10u) || ckd_add(&v, v, (uint64_t)(s[i] - '0'))) return "number too large to fit in target type";
    }
    *out = v;
    return nullptr;
}

/* `Query<FluxQuery>` (serde_urlencoded) : `minutes` (60) et `points` (360), les autres clés sont
 * ignorées ; refus 400 au texte d'axum. */
static void flux_history(ctx_t *c, st_resp *out)
{
    uint64_t minutes = 60, points = 360;
    bool seen_m = false, seen_p = false;
    const char *q = c->r->query ? c->r->query : "";
    size_t n = strlen(q), a = 0;
    ge_ds e = {0};
    for (size_t i = 0; i <= n && !e.len; i++) {
        if (i < n && q[i] != '&') continue;
        if (i > a) {
            const char *eq = memchr(q + a, '=', i - a);
            size_t kl = eq ? (size_t)(eq - (q + a)) : i - a;
            char *k = form_decode(q + a, kl);
            char *v = eq ? form_decode(eq + 1, (size_t)(q + i - eq - 1)) : st_strdup("");
            bool is_m = k && strcmp(k, "minutes") == 0, is_p = k && strcmp(k, "points") == 0;
            if ((is_m && seen_m) || (is_p && seen_p)) {
                st_ds_printf(&e, "duplicate field `%s`", k);
            } else if ((is_m || is_p) && v) {
                uint64_t x = 0;
                const char *pe = parse_u64_err(v, &x);
                if (pe)
                    st_ds_printf(&e, "%s: %s", k, pe);
                else if (is_m)
                    minutes = x;
                else
                    points = x;
                if (is_m) seen_m = true;
                if (is_p) seen_p = true;
            }
            free(k);
            free(v);
        }
        a = i + 1;
    }
    if (e.len) {
        ge_ds m = {0};
        st_ds_printf(&m, "Failed to deserialize query string: %s", e.s);
        text_resp(out, 400, m.s ? m.s : "");
        ge_ds_free(&m);
        ge_ds_free(&e);
        return;
    }
    if (!c->a->flux_history) {
        not_ported(c, out);
        return;
    }
    json_resp(out, 200, c->a->flux_history(c->a->flux_arg, minutes, (size_t)(points < 2000 ? points : 2000)));
    hdr(out, "cache-control", "no-store");
}

static void flux_report(ctx_t *c, st_resp *out)
{
    if (!c->a->flux_report) {
        not_ported(c, out);
        return;
    }
    uint64_t hours = 24, v;
    char *h = query_get(c->r->query, "hours");
    if (h && ge_parse_uint(ge_sv_cstr(h), UINT64_MAX, &v)) hours = v;
    free(h);
    json_resp(out, 200, c->a->flux_report(c->a->flux_arg, hours));
    hdr(out, "cache-control", "no-store");
}

/* ---- Enregistrements -------------------------------------------------------------------- */
static void records_list(ctx_t *c, st_resp *out)
{
    sj *v = st_records_list(c->a->cfg, c->a->dir);
    if (!v) {
        err(out, 500, "list_failed", "liste des archives indisponible", true);
        return;
    }
    json_resp(out, 200, v);
    hdr(out, "cache-control", "no-store");
}

/* Paramètres communs : pipeline, index (usize, sinon usize::MAX), path. */
static void rec_query(const st_req *r, char **pipeline, size_t *index, char **rel)
{
    *pipeline = query_get(r->query, "pipeline");
    if (!*pipeline) *pipeline = st_strdup("");
    char *i = query_get(r->query, "index");
    uint64_t v;
    *index = i && ge_parse_uint(ge_sv_cstr(i), SIZE_MAX, &v) ? (size_t)v : SIZE_MAX;
    free(i);
    *rel = query_get(r->query, "path");
    if (!*rel) *rel = st_strdup("");
}

static void io_error(ge_ds *d, int e) { st_ds_printf(d, "%s (os error %d)", strerror(e), e); }

/* Les erreurs système de st_records portent le texte de strerror seul : on y ajoute « (os error
 * N) » comme l'affichage de std::io::Error (même texte, même numéro). */
static void rust_io_text(ge_ds *e)
{
    if (!e->s) return;
    for (int k = 1; k < 134; k++) {
        char t[256]; /* strerror_r (XSI) : aucun tampon alloué par la libc pour un code inconnu */
        if (strerror_r(k, t, sizeof t) != 0) continue;
        size_t n = strlen(t);
        if (e->len >= n && strcmp(e->s + e->len - n, t) == 0 && (e->len == n || e->s[e->len - n - 2] == ':')) {
            st_ds_printf(e, " (os error %d)", k);
            return;
        }
    }
}

static void records_file(ctx_t *c, st_resp *out)
{
    char *pipeline, *rel;
    size_t index;
    rec_query(c->r, &pipeline, &index, &rel);
    st_record rec = {-1, nullptr};
    ge_ds e = {0};
    if (!pipeline || !rel || !strchr(rel, '/')) {
        err(out, 400, "bad_path", "chemin AAAAMMJJ/fichier attendu", false);
    } else if (st_records_resolve(c->a->cfg, c->a->dir, pipeline, index, rel, &rec, &e) != ST_REC_OK) {
        rust_io_text(&e);
        err(out, 404, "not_found", e.s ? e.s : "", false);
    } else if (c->a->downloads >= 4) {
        err(out, 429, "download_busy", "quatre téléchargements déjà en cours : réessayez après leur fin", true);
    } else {
        int fd = openat(rec.parent, rec.name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat sb;
        if (fd < 0) {
            ge_ds m = {0};
            io_error(&m, errno);
            err(out, 404, "not_found", m.s, false);
            ge_ds_free(&m);
        } else if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
            close(fd);
            err(out, 404, "not_found", "fichier d'enregistrement non ordinaire", false);
        } else {
            const char *base = strrchr(rec.name, '/');
            base = base ? base + 1 : rec.name;
            char len[32];
            snprintf(len, sizeof len, "%llu", (unsigned long long)sb.st_size);
            ge_ds disp = {0};
            st_ds_printf(&disp, "attachment; filename=\"%s\"", base);
            out->status = 200;
            hdr(out, "content-type", "application/octet-stream");
            hdr(out, "content-length", len);
            hdr(out, "content-disposition", disp.s ? disp.s : "");
            hdr(out, "cache-control", "no-store");
            ge_ds_free(&disp);
            out->fd_plus1 = fd + 1;
            out->fd_len = (uint64_t)sb.st_size;
            out->slot = true;
        }
    }
    st_record_close(&rec);
    ge_ds_free(&e);
    free(pipeline);
    free(rel);
}

/* JSON de `ObsReport` (ordre des champs de la structure, comme `Json(rep)`). */
static void gs(ge_ds *d, const ge_string *s)
{
    sj *v = sj_strn(s->s ? s->s : "", s->len);
    sj_write(d, v);
    sj_free(v);
}

static void obs_report_json(ge_ds *d, const ge_obs_report *r)
{
    ge_ds_cat(d, "{\"version\":");
    gs(d, &r->version);
    ge_ds_cat(d, ",\"marker\":");
    gs(d, &r->marker);
    ge_ds_cat(d, ",\"receiver\":");
    gs(d, &r->receiver);
    ge_ds_cat(d, ",\"antenna\":");
    gs(d, &r->antenna);
    st_ds_printf(d, ",\"epochs\":%zu,\"first\":", r->epochs);
    if (r->has_first)
        gs(d, &r->first);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"last\":");
    if (r->has_last)
        gs(d, &r->last);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"interval_s\":");
    sj *f = r->has_interval ? sj_f64(r->interval_s) : sj_null();
    sj_write(d, f);
    sj_free(f);
    st_ds_printf(d, ",\"gaps\":%zu,\"missing_epochs\":%zu,\"systems\":[", r->gaps, r->missing_epochs);
    for (size_t i = 0; i < r->n_systems; i++) {
        if (i) ge_ds_ch(d, ',');
        ge_ds_ch(d, '"');
        ge_ds_cp(d, r->obs_types[i].sys);
        ge_ds_ch(d, '"');
    }
    ge_ds_cat(d, "],\"obs_types\":{");
    for (size_t i = 0; i < r->n_systems; i++) {
        if (i) ge_ds_ch(d, ',');
        ge_ds_ch(d, '"');
        ge_ds_cp(d, r->obs_types[i].sys);
        ge_ds_cat(d, "\":[");
        for (size_t j = 0; j < r->obs_types[i].n_types; j++) {
            if (j) ge_ds_ch(d, ',');
            gs(d, &r->obs_types[i].types[j]);
        }
        ge_ds_ch(d, ']');
    }
    st_ds_printf(d, "},\"errors\":%zu,\"warnings\":%zu,\"findings\":[", r->errors, r->warnings);
    for (size_t i = 0; i < r->n_findings; i++) {
        if (i) ge_ds_ch(d, ',');
        st_ds_printf(d, "{\"level\":\"%s\",\"line\":%zu,\"message\":",
                     r->findings[i].level == GE_LEVEL_ERROR ? "error" : "warning", r->findings[i].line);
        gs(d, &r->findings[i].message);
        ge_ds_ch(d, '}');
    }
    ge_ds_cat(d, "],\"sats\":[");
    for (size_t i = 0; i < r->n_sats; i++) {
        const ge_sat_report *s = &r->sats[i];
        if (i) ge_ds_ch(d, ',');
        ge_ds_cat(d, "{\"sat\":");
        gs(d, &s->sat);
        st_ds_printf(d, ",\"epochs\":%zu,\"presence\":", s->epochs);
        sj *p = sj_f64(s->presence);
        sj_write(d, p);
        sj_free(p);
        ge_ds_cat(d, ",\"obs\":{");
        for (size_t j = 0; j < s->n_obs; j++) {
            if (j) ge_ds_ch(d, ',');
            gs(d, &s->obs[j].type);
            st_ds_printf(d, ":%zu", s->obs[j].count);
        }
        st_ds_printf(d, "},\"slips\":%zu}", s->slips);
    }
    st_ds_printf(d, "],\"conform\":%s}", r->conform ? "true" : "false");
}

/* Contrôle d'un fichier RINEX : dans un fil à part, un seul à la fois, les autres en file. Il peut
 * prendre plus d'une seconde et tenir des dizaines de Mo ; dans la boucle, il arrêterait les corrections. */
#define QC_FILE_MAX 6u
#define QC_PILE ((size_t)1 << 20)

struct st_qc {
    st_api *a;
    st_later *l; /* nullptr : client parti */
    st_record rec;
    st_resp r;
    pthread_t th;
    bool lance;
    int tube[2];
    struct event *ev;
    st_qc *next;
};

static void qc_free(void *arg)
{
    st_qc *j = arg;
    if (j->ev) event_free(j->ev);
    for (int k = 0; k < 2; k++)
        if (j->tube[k] >= 0) close(j->tube[k]);
    st_record_close(&j->rec);
    st_resp_free(&j->r);
    free(j);
}

static void *qc_fil(void *arg)
{
    st_qc *j = arg;
    st_resp *out = &j->r;
    ge_ds text = {0}, e = {0};
    ge_obs_report rep = {0};
    if (st_records_check_text(j->rec.parent, j->rec.name, &text, &e) != ST_REC_OK) {
        rust_io_text(&e);
        err(out, 422, "unreadable", e.s ? e.s : "", false);
    } else if (st_rinex_controle(j->rec.name, text.s ? text.s : "", text.len, &rep) != GC_OK) {
        err(out, 500, "internal", "contrôle interrompu", false);
    } else {
        out->status = 200;
        hdr(out, "content-type", "application/json");
        obs_report_json(&out->body, &rep);
        hdr(out, "cache-control", "no-store");
        ge_obs_report_free(&rep);
    }
    ge_ds_free(&text);
    ge_ds_free(&e);
    ssize_t w;
    do w = write(j->tube[1], "x", 1);
    while (w < 0 && errno == EINTR);
    return nullptr;
}

static void qc_suivant(st_api *a);

static void qc_retire(st_qc *j)
{
    for (st_qc **p = &j->a->qc; *p; p = &(*p)->next)
        if (*p == j) {
            *p = j->next;
            return;
        }
}

static void qc_fin(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_qc *j = arg;
    st_api *a = j->a;
    pthread_join(j->th, nullptr);
    qc_retire(j);
    if (j->l) st_later_reply(j->l, &j->r);
    qc_free(j);
    qc_suivant(a);
}

static bool qc_lance(st_qc *j)
{
    if (pipe(j->tube) != 0) return false;
    for (int k = 0; k < 2; k++) (void)fcntl(j->tube[k], F_SETFD, FD_CLOEXEC);
    j->ev = event_new(j->a->base, j->tube[0], EV_READ, qc_fin, j);
    if (!j->ev || event_add(j->ev, nullptr) != 0) return false;
    pthread_attr_t at;
    if (pthread_attr_init(&at) != 0) return false;
    j->lance = pthread_attr_setstacksize(&at, QC_PILE) == 0 && pthread_create(&j->th, &at, qc_fil, j) == 0;
    pthread_attr_destroy(&at);
    return j->lance;
}

/* Lance le premier de la file s'il ne l'est pas. */
static void qc_suivant(st_api *a)
{
    while (a->qc && !a->qc->lance && !qc_lance(a->qc)) {
        st_qc *j = a->qc;
        a->qc = j->next;
        err(&j->r, 500, "internal", "contrôle interrompu", true);
        if (j->l) st_later_reply(j->l, &j->r);
        qc_free(j);
    }
}

static void qc_parti(void *arg)
{
    st_qc *j = arg;
    st_later *l = j->l;
    j->l = nullptr;
    st_resp r = {0};
    st_later_reply(l, &r);
    if (j->lance) return; /* le fil finit, son résultat est jeté */
    qc_retire(j);
    qc_free(j);
}

static void qc_later(st_later *l, void *arg)
{
    st_qc *j = arg;
    st_api *a = j->a;
    size_t n = 0;
    st_qc **p = &a->qc;
    for (; *p; p = &(*p)->next) n++;
    if (n >= QC_FILE_MAX) {
        err(&j->r, 429, "check_busy", "des contrôles de fichiers sont déjà en attente : réessayez après leur fin", true);
        st_later_reply(l, &j->r);
        qc_free(j);
        return;
    }
    j->l = l;
    *p = j;
    st_later_on_gone(l, qc_parti, j);
    qc_suivant(a);
}

static void records_check(ctx_t *c, st_resp *out)
{
    char *pipeline, *rel;
    size_t index;
    rec_query(c->r, &pipeline, &index, &rel);
    st_record rec = {-1, nullptr};
    ge_ds e = {0};
    st_qc *j = nullptr;
    if (!pipeline || !rel || !strchr(rel, '/')) {
        err(out, 400, "bad_path", "chemin AAAAMMJJ/fichier attendu", false);
    } else if (!strstr(rel, "_MO.")) {
        err(out, 400, "not_observation", "contrôle prévu pour les fichiers d'observations (…_MO.rnx)", false);
    } else if (st_records_resolve(c->a->cfg, c->a->dir, pipeline, index, rel, &rec, &e) != ST_REC_OK) {
        rust_io_text(&e);
        err(out, 404, "not_found", e.s ? e.s : "", false);
    } else if (!(j = calloc(1, sizeof *j))) {
        err(out, 500, "internal", "mémoire épuisée", true);
    } else {
        *j = (st_qc){.a = c->a, .rec = rec, .tube = {-1, -1}};
        rec = (st_record){-1, nullptr};
        out->later = qc_later;
        out->later_arg = j;
        out->later_free = qc_free;
    }
    st_record_close(&rec);
    ge_ds_free(&e);
    free(pipeline);
    free(rel);
}

static void records_delete(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"pipeline", SF_STRING, false}, {"index", SF_USIZE, false}, {"path", SF_STRING, false}};
    sf_value b[3];
    if (!json_extract(c->r, "RecordsDelete", F, 3, b, out)) return;
    const char *pipeline = b[0].s, *rel = b[2].s;
    size_t pn = b[0].sn, rn = b[2].sn;
    uint64_t index = b[1].u;
    if (need_login(c, out)) {
        st_serde_values_free(b, 3);
        return;
    }
    char *p = st_strndup(pipeline, pn), *r = st_strndup(rel, rn);
    st_record rec = {-1, nullptr};
    ge_ds e = {0};
    uint64_t freed = 0;
    if (!p || !r) {
        err(out, 500, "internal", "mémoire épuisée", false);
    } else if (st_records_resolve(c->a->cfg, c->a->dir, p, (size_t)index, r, &rec, &e) != ST_REC_OK) {
        rust_io_text(&e);
        err(out, 404, "not_found", e.s ? e.s : "", false);
    } else if (st_records_in_progress(r, st_now_ms() / 1000)) {
        err(out, 409, "recording_in_progress",
            "enregistrement en cours : le jour (UTC) et le fichier en cours d'écriture ne se suppriment pas", false);
    } else if (st_records_delete(rec.parent, rec.name, &freed, &e) != ST_REC_OK) {
        rust_io_text(&e);
        err(out, 409, "delete_failed", e.s ? e.s : "", false);
    } else {
        fprintf(stderr, "enregistrement supprimé depuis la page : chaîne %s, %s (%llu octets)\n", p, r,
                (unsigned long long)freed);
        sj *o = sj_obj();
        if (o && sj_set(o, "deleted", sj_str(r)) && sj_set(o, "bytes", sj_u64(freed)))
            json_resp(out, 200, o);
        else
            sj_free(o);
    }
    st_record_close(&rec);
    ge_ds_free(&e);
    free(p);
    free(r);
    st_serde_values_free(b, 3);
}

/* ---- Périphériques série (devices.rs, hotplug::present_in, model_hint) -------------------- */
static char *attr(const char *dir, const char *name)
{
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    size_t n;
    char *t = st_read_small(p, (size_t)1 << 20, &n);
    if (!t) return nullptr;
    if (!ge_utf8_valid(t, n)) {
        free(t);
        return nullptr;
    }
    ge_sv s = ge_sv_trim(ge_sv_of(t, n));
    char *r = s.n ? st_strndup(s.p, s.n) : nullptr;
    free(t);
    return r;
}

static sj *jopt(char *s)
{
    sj *v = s ? sj_str(s) : sj_null();
    free(s);
    return v;
}

/* `usb_info_in(sys, tty)` : objet ou Null. */
static sj *usb_info(const char *sys, const char *tty)
{
    char p[PATH_MAX], dev[PATH_MAX];
    snprintf(p, sizeof p, "%s/class/tty/%s/device", sys, tty);
    if (!realpath(p, dev)) return sj_null();
    for (;;) {
        char id[PATH_MAX + 16];
        snprintf(id, sizeof id, "%s/idVendor", dev);
        if (access(id, F_OK) == 0) {
            char *speed = attr(dev, "speed");
            double sp;
            bool hs = speed && ge_parse_f64(ge_sv_cstr(speed), &sp);
            free(speed);
            const char *base = strrchr(dev, '/');
            sj *o = sj_obj();
            if (o && sj_set(o, "vendor_id", jopt(attr(dev, "idVendor"))) &&
                sj_set(o, "product_id", jopt(attr(dev, "idProduct"))) &&
                sj_set(o, "manufacturer", jopt(attr(dev, "manufacturer"))) &&
                sj_set(o, "product", jopt(attr(dev, "product"))) && sj_set(o, "serial", jopt(attr(dev, "serial"))) &&
                sj_set(o, "port", base && base[1] ? sj_str(base + 1) : sj_null()) &&
                sj_set(o, "speed_mbps", hs ? sj_f64(sp) : sj_null()))
                return o;
            sj_free(o);
            return sj_null();
        }
        char *slash = strrchr(dev, '/');
        if (!slash) return sj_null();
        if (slash == dev) {
            if (!dev[1]) return sj_null();
            dev[1] = 0; /* « / » : dernier essai */
            continue;
        }
        *slash = 0;
    }
}

static const char *model_hint(const char *label)
{
    ge_ds l = {0};
    for (const char *p = label; *p; p++) ge_ds_ch(&l, (char)((*p >= 'A' && *p <= 'Z') ? *p + 32 : *p));
    const char *s = l.s ? l.s : "", *m = nullptr;
    if (strstr(s, "u-blox") || strstr(s, "ublox")) m = "u-blox";
    else if (strstr(s, "septentrio")) m = "Septentrio";
    else if (strstr(s, "unicore") || strstr(s, "um980") || strstr(s, "um982")) m = "Unicore";
    else if (strstr(s, "trimble")) m = "Trimble";
    else if (strstr(s, "ftdi")) m = "adaptateur série FTDI";
    else if (strstr(s, "cp210") || strstr(s, "silicon_labs")) m = "adaptateur série CP210x";
    else if (strstr(s, "1a86") || strstr(s, "ch340") || strstr(s, "ch34")) m = "adaptateur série CH340";
    else if (strstr(s, "prolific") || strstr(s, "pl2303")) m = "adaptateur série PL2303";
    ge_ds_free(&l);
    return m;
}

/* `pipe_now(id)` : état de la chaîne vu par la surveillance. */
static sj *pipe_now(const st_mon_state *m, const char *id)
{
    const st_mon_host *h;
    const st_mon_pipe *p;
    size_t np;
    const st_mon_alerts *al;
    st_mon_view(m, &h, &p, &np, &al);
    for (size_t i = 0; i < np; i++) {
        if (strcmp(p[i].id, id) != 0) continue;
        sj *o = sj_obj();
        if (o && sj_set(o, "input_state", p[i].input_state ? sj_str(p[i].input_state) : sj_null()) &&
            sj_set(o, "unplugged", sj_bool(p[i].unplugged)) && sj_set(o, "suspended", sj_bool(p[i].suspended)) &&
            sj_set(o, "in_bps", sj_f64((double)p[i].in_bps)) &&
            sj_set(o, "last_frame_age_s", p[i].last_frame_age_s.has ? sj_f64((double)p[i].last_frame_age_s.v) : sj_null()) &&
            sj_set(o, "satellites", sj_u64(p[i].satellites)))
            return o;
        sj_free(o);
        return sj_null();
    }
    return sj_null();
}

typedef struct {
    const char *dev, *pipeline, *role;
    bool enabled;
} use_t;

static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void devices(ctx_t *c, st_resp *out)
{
    const st_config *cfg = c->a->cfg;
    use_t *u = nullptr;
    size_t nu = 0;
    for (size_t i = 0; i < cfg->n_pipelines; i++) {
        const st_pipeline *p = &cfg->pipelines[i];
        for (size_t j = 0; j < p->n_inputs + p->n_outputs; j++) {
            bool in = j < p->n_inputs;
            const char *d = in ? (p->inputs[j].kind == ST_IN_SERIAL ? p->inputs[j].device : nullptr)
                               : (p->outputs[j - p->n_inputs].kind == ST_OUT_SERIAL ? p->outputs[j - p->n_inputs].device
                                                                                     : nullptr);
            if (!d) continue;
            use_t *nv = realloc(u, (nu + 1) * sizeof *nv);
            if (!nv) continue;
            u = nv;
            u[nu++] = (use_t){d, p->id, in ? "input" : "output", p->enabled};
        }
    }
    const char *by_id = getenv("STATION_SERIAL_BY_ID") ? getenv("STATION_SERIAL_BY_ID") : "/dev/serial/by-id";
    const char *sys = getenv("STATION_SYS_DIR") ? getenv("STATION_SYS_DIR") : "/sys";
    bool *seen = calloc(nu + 1, sizeof *seen);
    sj *devs = sj_arr();
    char **names = nullptr;
    size_t nn = 0;
    DIR *d = opendir(by_id);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            char **nv = realloc(names, (nn + 1) * sizeof *nv);
            if (!nv) break;
            names = nv;
            names[nn++] = st_strdup(e->d_name);
        }
        closedir(d);
    }
    if (nn) qsort(names, nn, sizeof *names, cmp_name);
    for (size_t k = 0; devs && seen && k < nn; k++) {
        if (!names[k]) continue;
        char path[PATH_MAX], target[PATH_MAX];
        snprintf(path, sizeof path, "%s%s%s", by_id, by_id[0] && by_id[strlen(by_id) - 1] == '/' ? "" : "/", names[k]);
        bool has_t = realpath(path, target) != nullptr;
        const char *tty = has_t ? strrchr(target, '/') : nullptr;
        tty = tty && tty[1] ? tty + 1 : nullptr;
        sj *users = sj_arr();
        for (size_t i = 0; users && i < nu; i++) {
            char r[PATH_MAX];
            bool same = strcmp(u[i].dev, path) == 0 || (has_t && strcmp(u[i].dev, target) == 0) ||
                        (has_t && realpath(u[i].dev, r) && strcmp(r, target) == 0);
            if (!same) continue;
            seen[i] = true;
            sj *o = sj_obj();
            if (o && sj_set(o, "pipeline", sj_str(u[i].pipeline)) && sj_set(o, "role", sj_str(u[i].role)) &&
                sj_set(o, "enabled", sj_bool(u[i].enabled)) && sj_set(o, "now", pipe_now(c->a->mon, u[i].pipeline)))
                sj_push(users, o);
            else
                sj_free(o);
        }
        const char *m = model_hint(names[k]);
        sj *o = sj_obj();
        if (o && sj_set(o, "label", sj_str(names[k])) && sj_set(o, "path", sj_str(path)) &&
            sj_set(o, "tty", tty ? sj_str(tty) : sj_null()) && sj_set(o, "model", m ? sj_str(m) : sj_null()) &&
            sj_set(o, "usb", tty ? usb_info(sys, tty) : sj_null()) && sj_set(o, "used_by", users) &&
            sj_set(o, "detection", c->a->detected ? c->a->detected(c->a->detected_arg, path) : sj_null()))
            sj_push(devs, o);
        else
            sj_free(o);
    }
    for (size_t k = 0; k < nn; k++) free(names[k]);
    free(names);
    sj *missing = sj_arr();
    for (size_t i = 0; missing && seen && i < nu; i++) {
        if (seen[i]) continue;
        sj *o = sj_obj();
        if (o && sj_set(o, "device", sj_str(u[i].dev)) && sj_set(o, "pipeline", sj_str(u[i].pipeline)) &&
            sj_set(o, "role", sj_str(u[i].role)) && sj_set(o, "enabled", sj_bool(u[i].enabled)) &&
            sj_set(o, "now", pipe_now(c->a->mon, u[i].pipeline)))
            sj_push(missing, o);
        else
            sj_free(o);
    }
    sj *v = sj_obj();
    if (v && devs && missing && sj_set(v, "by_id_dir", sj_str(by_id)) && sj_set(v, "devices", devs) &&
        sj_set(v, "missing", missing)) {
        json_resp(out, 200, v);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(v);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
    free(seen);
    free(u);
}

/* ---- Réglages ---------------------------------------------------------------------------- */
static sj *serial_candidates(void) { return st_serial_candidates(); }

static sj *read_json_file(const char *dir, const char *name)
{
    ge_ds p = {0};
    st_ds_printf(&p, "%s/%s", dir, name);
    size_t n;
    char *t = st_read_small(p.s ? p.s : "", (size_t)1 << 26, &n);
    ge_ds_free(&p);
    sj *v = t ? sj_parse(t, n) : nullptr;
    free(t);
    return v;
}

/* Une préférence endommagée ne doit pas rendre la page libre. Sans préférence, un mot de passe choisi
 * vient d'une version qui le demandait toujours : il reste demandé (st_uiauth.h). */
static bool protection_locale(const char *dir, const st_login *l)
{
    ge_ds chemin = {0}, texte = {0};
    int rc = st_acces_local_chemin(&chemin, dir);
    if (!rc) rc = st_cf_read_secret(chemin.s, 1024, &texte);
    bool active = rc != -ENOENT || (st_login_configured(l) && !st_login_origine(l));
    if (!rc) {
        sj *v = sj_parse(texte.s ? texte.s : "", texte.len);
        if (!v || !sj_as_bool(sj_get(v, "required"), &active)) active = true;
        sj_free(v);
    }
    ge_ds_free(&texte);
    ge_ds_free(&chemin);
    return active;
}

static void login_local(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    static const sf_field champs[] = {{"required", SF_BOOL, false}};
    sf_value b[1];
    if (!json_extract(c->r, "LocalAccess", champs, 1, b, out)) return;
    bool active = b[0].b;
    st_serde_values_free(b, 1);
    st_api *a = c->a;
    if (st_login_read_protected(a->login) ||
        (active && (!st_login_configured(a->login) || st_login_origine(a->login)))) {
        err(out, 422, "password_required", "vérifiez le mot de passe et la protection de la lecture", false);
        return;
    }
    ge_ds p = {0};
    int rc = st_acces_local_chemin(&p, a->dir);
    const char *corps = active ? "{\"required\":true}\n" : "{\"required\":false}\n";
    if (!rc) rc = st_cf_publish(p.s, corps, strlen(corps), true);
    ge_ds_free(&p);
    if (rc) {
        err(out, 500, "local_access", "impossible d'enregistrer la protection locale", true);
        return;
    }
    a->local_password = active;
    login_state(c, out);
}

static void devices(ctx_t *c, st_resp *out);

static void settings(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    st_resp dv = {0};
    devices(c, &dv);
    sj *devs = dv.status == 200 ? sj_parse(dv.body.s ? dv.body.s : "", dv.body.len) : sj_null();
    st_resp_free(&dv);
    sj *cand = serial_candidates(), *det = a->detected ? a->detected(a->detected_arg, nullptr) : sj_arr();
    sj *ns = st_notify_status(a->cfg->has_notify ? &a->cfg->notify : nullptr);
    if (!c->session && ns) masquer_alertes(sj_get_mut(ns, "channels"));
    sj *v = cand && det && ns && devs
                ? st_settings_view(a->cfg, st_edition_mode(a->edition == ST_EDITION_MASTER),
                                   a->edition == ST_EDITION_MASTER, a->dir, cand, det, devs, ns)
                : nullptr;
    sj_free(cand);
    sj_free(det);
    sj_free(ns);
    sj_free(devs);
    sj *pipes = v ? sj_get_mut(v, "pipelines") : nullptr;
    if (pipes && pipes->kind == SJ_ARR) {
        size_t np;
        const st_pipeline_status *ps = st_shared_pipelines(a->shared, &np);
        for (size_t j = 0; j < pipes->a.n; j++) {
            sj *pipe = pipes->a.v[j];
            const char *id;
            size_t len;
            if (!sj_as_str(sj_get(pipe, "id"), &id, &len)) continue;
            for (size_t k = 0; k < np; k++) {
                if (ps[k].id && !strcmp(ps[k].id, id)) {
                    sj_set(pipe, "msm_station_id", ps[k].has_msm_station_id ? sj_u64(ps[k].msm_station_id) : sj_null());
                    break;
                }
            }
        }
    }
    if (!c->session) {
        masquer_identifiants(pipes, "inputs");
        masquer_identifiants(pipes, "outputs");
        masquer_depots(pipes, "outputs");
    }
    sj *ssr = read_json_file(a->dir, "ssr-etat.json");
    if (v && sj_set(v, "pairing_hint", st_pair_hint(a->dir, a->cfg)) && sj_set(v, "ssr_state", ssr ? ssr : sj_null())) {
        json_resp(out, 200, v);
        hdr(out, "cache-control", "no-store");
        return;
    }
    sj_free(v);
    err(out, 500, "internal", "réglages indisponibles", true);
}

/* Ligne d'une copie montrée sans session : une adresse ou un identifiant ne garde que son nom. */
static sj *ligne_masquee(const sj *l)
{
    static const char *const CLES[] = {"://", "@", "user", "ntfy", "webhook", "email", "telegram", "password", "token", "secret",
                                       "push", "remote"};
    const char *s;
    size_t n;
    if (!sj_as_str(l, &s, &n)) return sj_null();
    bool cacher = false;
    for (size_t i = 0; i < sizeof CLES / sizeof *CLES; i++) cacher |= cherche(s, n, CLES[i], strlen(CLES[i])) != nullptr;
    if (!cacher || (n && *s == '[')) return sj_clone(l);
    const char *egal = memchr(s, '=', n);
    ge_ds d = {0};
    if (egal) ge_ds_catn(&d, s, (size_t)(egal - s) + 1);
    ge_ds_cat(&d, egal ? " •••" : "•••");
    sj *r = d.oom ? nullptr : sj_strn(d.s, d.len);
    ge_ds_free(&d);
    return r;
}

static void copy_diff(ctx_t *c, st_resp *out)
{
    char *name = query_get(c->r->query, "name");
    if (!name) name = st_strdup("");
    sj *lines = nullptr;
    ge_ds e = {0};
    if (name && st_settings_copy_diff(c->a->config_path, name, &lines, &e) == 0) {
        sj *arr = sj_arr();
        for (size_t i = 0; arr && i < sj_len(lines); i++) {
            const sj *pr = sj_at(lines, i);
            sj *o = sj_obj();
            if (o && sj_set(o, "k", sj_clone(sj_at(pr, 0))) && sj_set(o, "l", c->session ? sj_clone(sj_at(pr, 1)) : ligne_masquee(sj_at(pr, 1))))
                sj_push(arr, o);
            else
                sj_free(o);
        }
        sj *v = sj_obj();
        if (v && arr && sj_set(v, "name", sj_str(name)) && sj_set(v, "lines", arr)) {
            json_resp(out, 200, v);
            hdr(out, "cache-control", "no-store");
        } else {
            sj_free(v);
            err(out, 500, "internal", "mémoire épuisée", true);
        }
        sj_free(lines);
    } else {
        if (e.s && strcmp(e.s, "E-io") == 0) {
            /* `read_to_string` de la configuration puis de la copie : texte de std::io::Error */
            ge_ds_free(&e);
            const char *slash = strrchr(c->a->config_path, '/');
            ge_ds op = {0};
            if (slash) ge_ds_catn(&op, c->a->config_path, (size_t)(slash - c->a->config_path + 1));
            ge_ds_cat(&op, name ? name : "");
            const char *paths[2] = {c->a->config_path, op.s ? op.s : ""};
            bool done = false;
            for (int k = 0; k < 2 && !done; k++) {
                FILE *f = fopen(paths[k], "rb");
                if (!f) {
                    io_error(&e, errno);
                    done = true;
                    continue;
                }
                fclose(f);
                size_t n;
                char *t = st_read_small(paths[k], (size_t)1 << 30, &n);
                if (t && !ge_utf8_valid(t, n)) {
                    ge_ds_cat(&e, "stream did not contain valid UTF-8");
                    done = true;
                }
                free(t);
            }
            ge_ds_free(&op);
            if (!done) ge_ds_cat(&e, "lecture impossible");
        }
        err(out, 422, "copy_unreadable", e.s ? e.s : "", false);
    }
    ge_ds_free(&e);
    free(name);
}

static void ssr_check(ctx_t *c, st_resp *out)
{
    char *p = query_get(c->r->query, "pipeline");
    if (!p) p = st_strdup("");
    sj *f = p ? st_settings_ssr_hub_checks(c->a->cfg, p) : nullptr;
    sj *v = sj_obj();
    if (v && f && sj_set(v, "pipeline", sj_str(p)) && sj_set(v, "ok", sj_bool(sj_len(f) == 0)) &&
        sj_set(v, "findings", f)) {
        json_resp(out, 200, v);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(v);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
    free(p);
}

/* `POST /api/settings/ssr-state` (SsrState, deny_unknown_fields). */
static void ssr_state(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"in_service", SF_BOOL, false}, {"level", SF_OPT_STRING, true},
                                 {"title", SF_OPT_STRING, true},     {"reason", SF_OPT_STRING, true},
                                 {"cause", SF_OPT_STRING, true},     {"todo", SF_OPT_STRING, true}};
    sf_value b[6];
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    ge_ds m = {0};
    int st = st_serde_struct_deny(c->r->body, c->r->body_n, "SsrState", F, 6, b, &m);
    if (st) {
        if (st < 0)
            err(out, 500, "internal", "mémoire épuisée", true);
        else
            text_resp(out, st, m.s ? m.s : "");
        ge_ds_free(&m);
        return;
    }
    if (need_login(c, out)) {
        st_serde_values_free(b, 6);
        return;
    }
    const char *lv = b[1].present && !b[1].is_null ? b[1].s : nullptr;
    if (lv && (!strcmp(lv, "good") || !strcmp(lv, "info") || !strcmp(lv, "warn") || !strcmp(lv, "crit"))) {
        char *t[4];
        for (int k = 0; k < 4; k++) {
            const sf_value *x = &b[2 + k];
            const char *s = x->present && !x->is_null ? x->s : "";
            ge_sv v = ge_sv_take_chars(ge_sv_cstr(s), 300);
            t[k] = st_strndup(v.p, v.n);
        }
        (void)st_etats_record(c->a->dir, "ssr", lv, t[0] ? t[0] : "", t[1] ? t[1] : "", t[2] ? t[2] : "",
                              t[3] ? t[3] : "", "#reglages/avance");
        for (int k = 0; k < 4; k++) free(t[k]);
    }
    sj *old = read_json_file(c->a->dir, "ssr-etat.json");
    bool was = false;
    if (old) (void)sj_as_bool(sj_get(old, "in_service"), &was);
    sj_free(old);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ge_ds at = {0};
    st_rfc3339(&at, (int64_t)ts.tv_sec, (uint32_t)ts.tv_nsec);
    sj *v = sj_obj();
    if (v && sj_set(v, "in_service", sj_bool(b[0].b || was)) && sj_set(v, "at_utc", sj_str(at.s ? at.s : ""))) {
        ge_ds txt = {0}, p = {0};
        sj_write(&txt, v);
        st_ds_printf(&p, "%s/ssr-etat.json", c->a->dir);
        FILE *f = fopen(p.s ? p.s : "", "wb");
        bool w = f && fwrite(txt.s ? txt.s : "", 1, txt.len, f) == txt.len;
        if (f && fclose(f) != 0) w = false;
        if (w) {
            json_resp(out, 200, v);
            v = nullptr;
        } else {
            ge_ds e = {0};
            st_ds_printf(&e, "état non gardé : %s (os error %d)", strerror(errno), errno);
            err(out, 500, "write_failed", e.s ? e.s : "", true);
            ge_ds_free(&e);
        }
        ge_ds_free(&txt);
        ge_ds_free(&p);
    }
    sj_free(v);
    ge_ds_free(&at);
    st_serde_values_free(b, 6);
}

/* `GET /api/hub/exchanges?n=` : derniers échanges avec le hub (requêtes et réponses, corps compris,
 * jamais le jeton), le plus récent en dernier ; 400 au plus. */
static void hub_exchanges(ctx_t *c, st_resp *out)
{
    uint64_t n = 100, v;
    char *q = query_get(c->r->query, "n");
    if (q && ge_parse_uint(ge_sv_cstr(q), UINT64_MAX, &v)) n = v;
    free(q);
    if (n > 400) n = 400;
    sj *o = sj_obj();
    if (o && sj_set(o, "exchanges", st_hub_exchanges((size_t)n)))
        json_resp(out, 200, o);
    else
        sj_free(o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/pilier` : contrôle de position de l'antenne, chaîne par chaîne (st_sd.h). */
static void pilier_status(ctx_t *c, st_resp *out)
{
    sj *o = st_sd_pilier_status(c->a->sd, st_now_ms());
    if (o)
        json_resp(out, 200, o);
    else
        out->status = 500;
    hdr(out, "cache-control", "no-store");
}

/* ---- Page Système (system.rs, point 6) --------------------------------------------------- */
static const char *ed_code(const st_api *a) { return a->edition == ST_EDITION_MASTER ? "master" : "station"; }
static const char *ed_name(const st_api *a)
{
    return st_prov_nom(a->edition == ST_EDITION_MASTER);
}

/* `GET /api/system` : version, installation, superviseur, mises à jour par le hub, maintenance,
 * disques. */
/* `GET /api/agents` : rapport des agents de la station. */
static void agents_report(ctx_t *c, st_resp *out)
{
    (void)c;
    json_resp(out, 200, st_ag_report_json(st_agents_report()));
    hdr(out, "cache-control", "no-store");
}

#include "st_api_rapport.inc"

static void system_info(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    int64_t now = st_now_ms();
    sj *v = st_sd_system_info(a->sd, ed_code(a), ed_name(a), now);
    sj *snap = v ? st_shared_snapshot(a->shared, now) : nullptr;
    sj *hu = sj_arr();
    bool ok = v && snap && hu;
    const sj *hubs = snap ? sj_get(snap, "hubs") : nullptr;
    for (size_t i = 0; ok && i < a->cfg->n_hub; i++) {
        const sj *h = sj_at(hubs, i);
        sj *o = sj_obj();
        ok = o && h && sj_set(o, "pipeline", a->cfg->hub[i].pipeline ? sj_str(a->cfg->hub[i].pipeline) : sj_null()) &&
             sj_set(o, "state", sj_clone(sj_get(h, "state"))) && sj_set(o, "update", sj_clone(sj_get(h, "update"))) &&
             sj_set(o, "receiver_update", sj_clone(sj_get(h, "receiver_update"))) && sj_push(hu, o);
        if (!ok) sj_free(o);
    }
    sj_free(snap);
    if (ok) ok = sj_set(v, "hub_updates", hu);
    else sj_free(hu);
    ok = ok && sj_set(v, "maintenance", st_sd_maint_status(a->sd));
    st_sd_path *paths = nullptr;
    size_t np = 0;
    if (ok) ok = st_sd_storage_paths(a->cfg, a->dir, &paths, &np);
    st_storage_path *sp = ok ? calloc(np + 1, sizeof *sp) : nullptr;
    sj *inv = nullptr;
    if (sp) {
        for (size_t k = 0; k < np; k++) sp[k] = (st_storage_path){paths[k].label, paths[k].path};
        inv = st_storage_collect("/sys", "/proc/self/mountinfo", "/", sp, np);
        /* Déplacement des données proposé seulement là où son contrôleur est installé. */
        const char *ctl = getenv("HOST_MAINTENANCE_SOCKET");
        struct stat cs;
        if (inv && ctl && lstat(ctl, &cs) == 0 && S_ISSOCK(cs.st_mode)) (void)sj_set(inv, "migration_available", sj_bool(true));
        if (!inv) {
            /* `unwrap_or_else` d'une tâche en échec */
            inv = sj_obj();
            if (inv && !(sj_set(inv, "available", sj_bool(false)) && sj_set(inv, "disks", sj_arr()))) {
                sj_free(inv);
                inv = nullptr;
            }
        }
        if (inv) st_storage_enrich_smart(inv, true, nullptr);
    }
    free(sp);
    st_sd_paths_free(paths, np);
    ok = ok && inv && sj_set(v, "storage", inv);
    if (!ok) {
        if (!v || !sj_get(v, "storage")) sj_free(inv);
        sj_free(v);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    hdr(out, "cache-control", "no-store");
    json_resp(out, 200, v);
}

/* Valeur décodée d'un paramètre de requête, longueur comprise (les octets nuls restent). */
static char *query_get_n(const char *q, const char *key, size_t *len);

/* `GET /api/system/logs?n=500&level=info&q=texte`. */
static void system_logs(ctx_t *c, st_resp *out)
{
    char *ns = query_get(c->r->query, "n"), *lv = query_get(c->r->query, "level");
    size_t ql = 0;
    char *q = query_get_n(c->r->query, "q", &ql);
    uint64_t n = 300, x;
    if (ns && ge_parse_uint(ge_sv_cstr(ns), UINT64_MAX, &x)) n = x;
    if (n > ST_LOG_MAX) n = ST_LOG_MAX;
    sj *lines = st_logs((size_t)n, lv ? lv : "info", q ? q : "", q ? ql : 0);
    free(ns);
    free(lv);
    free(q);
    sj *o = sj_obj();
    if (!lines || !o || !sj_set(o, "lines", lines)) {
        if (!o || !sj_get(o, "lines")) sj_free(lines);
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    hdr(out, "cache-control", "no-store");
    json_resp(out, 200, o);
}

static void system_logs_txt(ctx_t *c, st_resp *out)
{
    (void)c;
    out->status = 200;
    hdr(out, "content-type", "text/plain; charset=utf-8");
    hdr(out, "cache-control", "no-store");
    /* Nom du fichier téléchargé : « rtkc-… » dans le programme unique (décision du 17/12/2026,
     * « tout renommer »), celui du Rust sinon. */
    hdr(out, "content-disposition", st_prov_texte("attachment; filename=\"rtkc-station.log\"", "attachment; filename=\"rtkc-station.log\""));
    st_logs_text(&out->body);
}

/* ---- diag.rs : /api/diagnostics -------------------------------------------------------- */
static void diag_now(ctx_t *c, st_resp *out)
{
    (void)c;
    json_resp(out, 200, st_diag_report());
    hdr(out, "cache-control", "no-store");
}

/* `log_params` : source, nombre, niveau, texte (100 caractères), `all`. */
typedef struct {
    const char *source, *level;
    size_t n;
    char *q;
    size_t qn;
    bool all;
} log_params_t;

static void log_params(ctx_t *c, log_params_t *p)
{
    char *src = query_get(c->r->query, "source"), *ns = query_get(c->r->query, "n"),
         *lv = query_get(c->r->query, "level"), *al = query_get(c->r->query, "all");
    p->source = src && !strcmp(src, "service") ? "service" : src && !strcmp(src, "kernel") ? "kernel" : "station";
    uint64_t x;
    p->n = ns && ge_parse_uint(ge_sv_cstr(ns), SIZE_MAX, &x) ? (size_t)x : 300;
    p->level = lv && !strcmp(lv, "error") ? "error" : lv && !strcmp(lv, "warn") ? "warn" : lv && !strcmp(lv, "debug") ? "debug" : "info";
    size_t ql = 0;
    char *q = query_get_n(c->r->query, "q", &ql);
    ge_sv t = ge_sv_take_chars(ge_sv_of(q ? q : "", q ? ql : 0), 100);
    p->qn = t.n;
    p->q = q;
    p->all = al && !strcmp(al, "1");
    free(src);
    free(ns);
    free(lv);
    free(al);
}

static void diag_logs(ctx_t *c, st_resp *out)
{
    log_params_t p;
    log_params(c, &p);
    sj *v = st_diag_logs(p.source, p.n, p.level, p.q ? p.q : "", p.qn, p.all);
    free(p.q);
    if (!v) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, v);
    hdr(out, "cache-control", "no-store");
}

static void diag_logs_txt(ctx_t *c, st_resp *out)
{
    log_params_t p;
    log_params(c, &p);
    sj *v = st_diag_logs(p.source, 5000, p.level, p.q ? p.q : "", p.qn, p.all);
    free(p.q);
    out->status = 200;
    hdr(out, "content-type", "text/plain; charset=utf-8");
    hdr(out, "cache-control", "no-store");
    char *disp = sd_fmt("attachment; filename=\"%s-%s.log\"", st_prov_texte("rtkc", "rtkc"), p.source);
    hdr(out, "content-disposition", disp ? disp : "");
    free(disp);
    st_dg_lines_text(&out->body, v);
    sj_free(v);
}

/* ---- Vigie, pages Diagnostics ---------------------------------------------------------------- */
/* `POST /api/diagnostics/run` (propre au C, boutons « Relancer le bilan » et « Lancer un test
 * complet ») : bilan complet au prochain pas de la tâche du diagnostic (5 s au plus), essais de
 * connexion compris ; mot de passe demandé. Le bilan se relit ensuite par `GET /api/diagnostics`
 * (`at_utc` change). */
static void diag_run(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!st_diag_request()) {
        err(out, 503, "diag_stopped", "le diagnostic de la station ne tourne pas", true);
        return;
    }
    sj *o = sj_obj();
    if (!o || !sj_set(o, "requested", sj_bool(true)) || !sj_set(o, "within_s", sj_i64(5))) {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    hdr(out, "cache-control", "no-store");
    json_resp(out, 202, o);
}

static void diag_report(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    int64_t now = st_now_ms();
    sj *info = st_sd_system_info(a->sd, ed_code(a), ed_name(a), now);
    sj *cfg = redacted(a->cfg);
    masquer_configuration(cfg); /* le rapport peut être transmis, même si son auteur est connecté */
    size_t n = 0;
    char *t = st_diag_report_text(a->mon, info, cfg, &n);
    sj_free(info);
    sj_free(cfg);
    if (!t) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    ge_ds d = {0};
    ge_ds_cat(&d, st_prov_texte("attachment; filename=\"diagnostic-rtkc-", "attachment; filename=\"diagnostic-rtkc-"));
    (void)sd_date(&d, now, SD_DAY_MINUTE);
    ge_ds_cat(&d, ".txt\"");
    out->status = 200;
    hdr(out, "content-type", "text/plain; charset=utf-8");
    hdr(out, "cache-control", "no-store");
    hdr(out, "content-disposition", d.s ? d.s : "");
    ge_ds_free(&d);
    ge_ds_catn(&out->body, t, n);
    free(t);
    effacer_alertes(a->cfg, &out->body); /* même pour son auteur connecté */
    effacer_depots(a->cfg, &out->body);
}

const sf_field ST_ACTION_ONLY[1] = {{"action", SF_STRING, true}};

/* `POST /api/system/storage` : commande du contrôleur de stockage (`StorageAction`). */
static char *opt_take(sf_value *v, bool *has)
{
    *has = v->present && !v->is_null;
    if (!*has) return nullptr;
    char *s = v->s;
    v->s = nullptr;
    return s;
}

static void storage_action(ctx_t *c, st_resp *out)
{
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    sf_value b[2];
    ge_ds m = {0};
    int st = st_serde_struct_nested(c->r->body, c->r->body_n, "StorageAction", ST_STORAGE_ACTION, 2, true,
                                    ST_STORAGE_NEST, 1, b, &m);
    if (st != 0) {
        if (st < 0)
            err(out, 500, "internal", "mémoire épuisée", true);
        else
            text_resp(out, st, m.s ? m.s : "");
        ge_ds_free(&m);
        return;
    }
    ge_ds_free(&m);
    sf_value *r = b[1].sub;
    st_storage_cmd cmd = {0};
    cmd.command = r[0].s;
    r[0].s = nullptr;
    cmd.dataset = opt_take(&r[1], &cmd.has_dataset);
    cmd.target = opt_take(&r[2], &cmd.has_target);
    cmd.plan_token = opt_take(&r[3], &cmd.has_plan_token);
    cmd.has_confirmed = r[4].present && !r[4].is_null;
    cmd.confirmed = cmd.has_confirmed && r[4].b;
    st_serde_values_free(b, 2);
    if (need_login(c, out)) {
        st_storage_cmd_free(&cmd);
        return;
    }
    if (st_sd_maint_busy(c->a->sd)) {
        err(out, 409, "maintenance_busy", "maintenance récepteur en cours", false);
        st_storage_cmd_free(&cmd);
        return;
    }
    sj *body = st_storage_cmd_body(&cmd);
    if (!body) {
        err(out, 400, "invalid_storage_request", "commande stockage invalide", false);
        st_storage_cmd_free(&cmd);
        return;
    }
    sj_free(body);
    sj *v = st_storage_request(&cmd);
    st_storage_cmd_free(&cmd);
    if (v)
        json_resp(out, 200, v);
    else
        err(out, 409, "storage_uncertain",
            "contrôleur indisponible ou résultat incertain ; consulter l’état sans répéter", false);
}

/* `POST /api/system/restart` : relance de la station (code 76) dans 2 s. */
static void system_restart(ctx_t *c, st_resp *out)
{
    sf_value b[1];
    if (!json_extract(c->r, "ActionOnly", ST_ACTION_ONLY, 1, b, out)) return;
    st_serde_values_free(b, 1);
    if (need_login(c, out)) return;
    if (st_sd_maint_busy(c->a->sd)) {
        err(out, 409, "maintenance_busy", "une opération sur le récepteur est en cours", true);
        return;
    }
    st_log("warn", "station_core::api", "redémarrage de la station demandé depuis la page ; relance dans 2 s");
    st_notify_publish("restart", "restart", "info", "redémarrage de la station demandé depuis la page");
    if (!st_sd_restart_in(c->a->sd, 2000)) {
        err(out, 500, "internal", "minuteur indisponible", true);
        return;
    }
    sj *o = sj_obj();
    if (o && sj_set(o, "restart_in_s", sj_u64(2)))
        json_resp(out, 202, o);
    else
        sj_free(o);
}

/* `POST /api/system/power` (`reboot` ou `poweroff`) : demande déposée pour le service système. */
static void system_power(ctx_t *c, st_resp *out)
{
    sf_value b[1];
    if (!json_extract(c->r, "ActionOnly", ST_ACTION_ONLY, 1, b, out)) return;
    const char *action = b[0].present && b[0].s ? b[0].s : "";
    size_t an = b[0].present ? b[0].sn : 0;
    if (need_login(c, out) || (st_sd_maint_busy(c->a->sd) &&
                               (err(out, 409, "maintenance_busy", "une opération sur le récepteur est en cours", true),
                                true))) {
        st_serde_values_free(b, 1);
        return;
    }
    ge_ds e = {0};
    if (st_request_power(st_sd_state_dir(c->a->sd), action, an, nullptr, &e)) {
        const char *what = an == 6 && !memcmp(action, "reboot", 6) ? "redémarrage" : "extinction";
        st_log("warn", "station_core::api", "%s de la machine demandé depuis la page", what);
        ge_ds m = {0};
        st_ds_printf(&m, "%s de la machine demandé depuis la page", what);
        st_notify_publish("power", "power", "warning", m.s ? m.s : "");
        ge_ds_free(&m);
        sj *o = sj_obj();
        if (o && sj_set(o, "requested", sj_strn(action, an)))
            json_resp(out, 202, o);
        else
            sj_free(o);
    } else {
        err(out, 409, "power_unavailable", e.s ? e.s : "", false);
    }
    ge_ds_free(&e);
    st_serde_values_free(b, 1);
}

/* ---- Maintenance du récepteur (maintenance.rs, points 4 et 5) ------------------------------ */
static sj *maint_status_of(void *ctx) { return st_maint_status(ctx); }
static bool maint_busy_of(void *ctx) { return st_maint_busy(ctx); }

void st_api_set_reconnect(st_api *a, st_api_reconnect_fn fn, void *arg)
{
    a->reconnect = fn;
    a->reconnect_arg = arg;
}

/* Enregistrements (page Vigie) : renvoi des périodes RINEX en échec. */
void st_api_set_push_retry(st_api *a, st_api_reconnect_fn fn, void *arg)
{
    a->push_retry = fn;
    a->push_retry_arg = arg;
}

void st_api_set_recording(st_api *a, st_api_recording_fn fn, void *arg)
{
    a->recording = fn;
    a->recording_set_arg = arg;
}

/* Vigie, groupe « état » : rovers des casters locaux (moteur des chaînes). */
void st_api_set_rovers(st_api *a, st_api_rovers_fn fn, void *arg)
{
    a->rovers = fn;
    a->rovers_arg = arg;
}

void st_api_set_inputs(st_api *a, st_api_input_fn pause, st_api_input_fn resume, void *arg)
{
    st_maint_set_inputs(a->maint, pause, resume, arg);
}

static void maint_status(ctx_t *c, st_resp *out)
{
    json_resp(out, 200, st_maint_status(c->a->maint));
    hdr(out, "cache-control", "no-store");
}

static const sf_field MAINT_OPEN[] = {{"pipeline", SF_STRING, false}, {"input", SF_OPT_USIZE, true},
                                      {"quick", SF_BOOL, true}};
static const sf_field MAINT_TOKEN[] = {{"token", SF_STRING, false}};

/* `POST /api/maintenance/open` : l'entrée de la chaîne est mise en pause (port refermé avant la
 * réponse : le Rust attend 500 ms que la tâche abandonnée le referme, le C l'arrête aussitôt). */
/* La pause peut vider le ciel courant. Conserver la preuve des mesures
 * reçues avant le clic, y compris si elles sont espacées de trente secondes. */
static bool pipeline_observed(const st_pipeline_status *p)
{
    if (p->obs.has_latency_ms || p->has_msm_station_id) return true;
    for (size_t i = 0; i < p->obs.n_satellites; i++)
        if (p->obs.satellites[i].n) return true;
    for (size_t i = 0; i < p->n_types; i++) {
        uint16_t t = p->types[i].type;
        if (p->types[i].count && ((t >= 1071 && t <= 1137) || (t >= 1001 && t <= 1004) ||
                                  (t >= 1009 && t <= 1012))) return true;
    }
    return false;
}

static void maint_open(ctx_t *c, st_resp *out)
{
    sf_value b[3];
    if (!json_extract(c->r, "MaintOpen", MAINT_OPEN, 3, b, out)) return;
    /* Le réglage conseillé de l'Accueil (quick) suit la même règle que l'entretien. */
    if (need_session(c, out)) {
        st_serde_values_free(b, 3);
        return;
    }
    bool has_active = false, observed = false;
    size_t active = 0, np;
    const st_pipeline_status *ps = st_shared_pipelines(c->a->shared, &np);
    for (size_t i = 0; i < np; i++)
        if (!strcmp(ps[i].id, b[0].s)) {
            has_active = ps[i].has_active_input;
            active = ps[i].active_input;
            if (b[1].present && !b[1].is_null && b[1].u < ps[i].n_inputs)
                observed = ps[i].inputs[b[1].u].serial_observations;
            else
                observed = pipeline_observed(&ps[i]);
            break;
        }
    ge_ds e = {0};
    bool has_input = b[1].present && !b[1].is_null;
    sj *v = st_maint_open(c->a->maint, c->a->cfg, has_active, active, b[0].s, has_input, (size_t)b[1].u, &e);
    if (v) {
        c->a->maintenance_observed = observed;
        if (b[2].present && b[2].b && !st_maint_quick_deadline(c->a->maint, v)) {
            sj_free(v);
            (void)st_maint_close(c->a->maint, "ouverture impossible", &e);
            err(out, 500, "internal", "mémoire épuisée", true);
        } else {
            json_resp(out, 200, v);
            hdr(out, "cache-control", "no-store");
        }
    } else {
        err(out, 409, "maintenance_refused", e.s ? e.s : "", false);
    }
    ge_ds_free(&e);
    st_serde_values_free(b, 3);
}

static bool maint_token(ctx_t *c, st_resp *out, sf_value *b)
{
    if (!json_extract(c->r, "MaintToken", MAINT_TOKEN, 1, b, out)) return false;
    bool ok = st_maint_token_ok(c->a->maint, b[0].s);
    st_serde_values_free(b, 1);
    if (!ok) err(out, 403, "maintenance_token", "maintenance fermée ou jeton périmé", false);
    return ok;
}

static void maint_extend(ctx_t *c, st_resp *out)
{
    sf_value b[1];
    if (!maint_token(c, out, b)) return;
    uint64_t s;
    sj *o = sj_obj();
    bool has = st_maint_extend(c->a->maint, &s);
    if (o && sj_set(o, "expires_in_s", has ? sj_u64(s) : sj_null()))
        json_resp(out, 200, o);
    else
        sj_free(o);
}

static void maint_close(ctx_t *c, st_resp *out)
{
    sf_value b[1];
    if (!maint_token(c, out, b)) return;
    ge_ds e = {0};
    if (st_maint_close(c->a->maint, "terminée depuis la page", &e)) {
        sj *o = sj_obj();
        if (o && sj_set(o, "closed", sj_bool(true)))
            json_resp(out, 200, o);
        else
            sj_free(o);
    } else {
        err(out, 409, "maintenance_busy", e.s ? e.s : "", true);
    }
    ge_ds_free(&e);
}

/* `v.trim().is_empty()` (blancs Unicode, `char::is_whitespace`). */
static bool blank(const char *k)
{
    for (const unsigned char *p = (const unsigned char *)k; *p;) {
        if (*p == ' ' || (*p >= 9 && *p <= 13)) {
            p++;
        } else if (p[0] == 0xc2 && (p[1] == 0x85 || p[1] == 0xa0)) {
            p += 2;
        } else if (p[0] == 0xe2 && p[1] == 0x80 &&
                   ((p[2] >= 0x80 && p[2] <= 0x8a) || p[2] == 0xa8 || p[2] == 0xa9 || p[2] == 0xaf)) {
            p += 3;
        } else if ((p[0] == 0xe2 && p[1] == 0x81 && p[2] == 0x9f) || (p[0] == 0xe3 && p[1] == 0x80 && p[2] == 0x80) ||
                   (p[0] == 0xe1 && p[1] == 0x9a && p[2] == 0x80)) {
            p += 3;
        } else {
            return false;
        }
    }
    return true;
}

/* Taille maximale d'un fichier de firmware envoyé depuis la page. */
#define FIRMWARE_MAX_BYTES (96u * 1024u * 1024u)

/* `POST /api/maintenance/firmware?name=<fichier>&version=<attendue>&confirm=true` (corps : le
 * fichier, `X-Setup-Code` : le jeton) : mise à jour du firmware du récepteur en maintenance, en
 * tâche de fond (`receiver_job::flash_local`, station-majour/src/st_rxjob.c) ; suivi par
 * `GET /api/maintenance`. Sans `confirm=true`, rien n'est envoyé. */
static void maint_firmware(ctx_t *c, st_resp *out)
{
    const char *token = hv(c->r, "x-setup-code");
    if (!st_maint_token_ok(c->a->maint, token ? token : "")) {
        err(out, 403, "maintenance_token", "maintenance fermée ou jeton périmé", false);
        return;
    }
    if (need_session(c, out)) return;
    char *confirm = query_get(c->r->query, "confirm");
    bool ok = confirm && !strcmp(confirm, "true");
    free(confirm);
    if (!ok) {
        err(out, 400, "not_confirmed", "confirmation du propriétaire attendue : rien n'a été envoyé", false);
        return;
    }
    if (c->r->body_n > FIRMWARE_MAX_BYTES) {
        err(out, 413, "body_refused", "envoi interrompu ou fichier trop volumineux", false);
        return;
    }
    char *name = query_get(c->r->query, "name"), *version = query_get(c->r->query, "version");
    if (version && blank(version)) {
        free(version);
        version = nullptr;
    }
    /* `Maint::config_dir` : dossier de la configuration */
    char *dir = st_strdup(c->a->dir);
    ge_ds e = {0};
    sj *v = dir ? st_maint_flash(c->a->maint, dir, name ? name : "", (const uint8_t *)c->r->body, c->r->body_n, version,
                                 &e)
                : nullptr;
    if (v) json_resp(out, 202, v);
    else err(out, 422, "firmware_refused", e.s ? e.s : "mémoire épuisée", false);
    ge_ds_free(&e);
    free(dir);
    free(name);
    free(version);
}

/* ---- Système d'exploitation (osupdate.rs, point 5) ---------------------------------------- */
typedef struct {
    st_later *l;
    sj *progress;
} os_wait;

static void os_reply(st_later *l, sj *progress, sj *pending)
{
    st_resp r = {0};
    sj *o = sj_obj();
    if (o && progress && sj_set(o, "available", sj_bool(st_os_helper_installed())) && sj_set(o, "progress", progress) &&
        sj_set(o, "pending", pending ? pending : sj_null()))
        json_resp(&r, 200, o);
    else {
        if (!o || !sj_get(o, "progress")) sj_free(progress);
        if (!o || !sj_get(o, "pending")) sj_free(pending);
        sj_free(o);
        err(&r, 500, "internal", "mémoire épuisée", true);
    }
    st_later_reply(l, &r);
}

static void os_pending_done(void *arg, sj *pending)
{
    os_wait *w = arg;
    if (!pending) pending = sj_null();
    os_reply(w->l, w->progress, pending);
    free(w);
}

typedef struct {
    sj *progress;
    bool has_fin;
    int64_t fin;
} os_ask;

static void os_ask_free(void *arg)
{
    os_ask *q = arg;
    sj_free(q->progress);
    free(q);
}

static void os_later(st_later *l, void *arg)
{
    os_ask *q = arg;
    os_wait *w = calloc(1, sizeof *w);
    if (!w) {
        os_reply(l, q->progress, nullptr);
        free(q);
        return;
    }
    w->l = l;
    w->progress = q->progress;
    st_os_pending(st_later_api(l)->base, q->has_fin, q->fin, os_pending_done, w);
    free(q);
}

/* `GET /api/system/os` : service système présent, avancement, mises à jour en attente
 * (simulation apt en tâche de fond : réponse différée). */
static void os_status(ctx_t *c, st_resp *out)
{
    ge_ds d = {0};
    st_os_status_dir(&d, st_sd_state_dir(c->a->sd));
    st_os_progress p;
    bool ok = d.s && st_os_progress_read(d.s, (int64_t)time(nullptr), &p);
    ge_ds_free(&d);
    sj *pj = ok ? st_os_progress_json(&p) : nullptr;
    if (!pj) {
        if (ok) st_os_progress_free(&p);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    bool running = !strcmp(p.phase, "running");
    os_ask *q = running ? nullptr : calloc(1, sizeof *q);
    if (running || !q) {
        sj *o = sj_obj();
        if (o && sj_set(o, "available", sj_bool(st_os_helper_installed())) && sj_set(o, "progress", pj) &&
            sj_set(o, "pending", sj_null()))
            json_resp(out, 200, o);
        else
            sj_free(o);
    } else {
        q->progress = pj;
        q->has_fin = p.has_finished;
        q->fin = p.finished_unix;
        out->later = os_later;
        out->later_arg = q;
        out->later_free = os_ask_free;
    }
    st_os_progress_free(&p);
}

/* `POST /api/system/os` `{action: "refresh" | "upgrade"}` : demande au service système. */
static void os_request(ctx_t *c, st_resp *out)
{
    sf_value b[1];
    if (!json_extract(c->r, "ActionOnly", ST_ACTION_ONLY, 1, b, out)) return;
    const char *action = b[0].present && b[0].s ? b[0].s : "";
    size_t an = b[0].present ? b[0].sn : 0;
    if (need_login(c, out) || (st_sd_maint_busy(c->a->sd) &&
                               (err(out, 409, "maintenance_busy", "une opération sur le récepteur est en cours", true),
                                true))) {
        st_serde_values_free(b, 1);
        return;
    }
    ge_ds e = {0};
    if (st_os_request(st_sd_state_dir(c->a->sd), action, an, &e)) {
        const char *what = an == 7 && !memcmp(action, "upgrade", 7) ? "mise à jour du système d'exploitation"
                                                                    : "actualisation de la liste des paquets";
        st_log("warn", "station_core::api", "%s demandée depuis la page", what);
        ge_ds m = {0};
        st_ds_printf(&m, "%s demandée depuis la page", what);
        st_notify_publish("os", "os", "info", m.s ? m.s : "");
        ge_ds_free(&m);
        sj *o = sj_obj();
        if (o && sj_set(o, "requested", sj_strn(action, an)))
            json_resp(out, 202, o);
        else
            sj_free(o);
    } else {
        err(out, 409, "os_unavailable", e.s ? e.s : "", false);
    }
    ge_ds_free(&e);
    st_serde_values_free(b, 1);
}

/* /pairing (lien donné par le hub) : programme unique, page Vigie de l'appairage ; sinon partie
 * « Station » des réglages de l'ancienne page, comme le Rust. */
static void pairing_redirect(ctx_t *c, st_resp *out)
{
    (void)c;
    out->status = 308;
    hdr(out, "location", st_prov_unique() ? "/vigie/reglages-appairage.html" : "/#reglages/station");
}

/* Porte des écritures de la configuration, qui finissent toutes par une relance. Vrai si elle est
 * prise ; sinon la réponse 409 : écriture du firmware d'un récepteur en cours (propre au C, le Rust
 * relance quand même), ou `code` et `msg` quand un autre changement tient la porte. */
static bool write_permit(st_resp *out, const char *code, const char *msg)
{
    if (st_write_permit_acquire()) return true;
    if (st_firmware_writing())
        err(out, 409, "maintenance_busy",
            "écriture du firmware d'un récepteur en cours : attendez sa fin, rien n'est changé", true);
    else
        err(out, 409, code, msg, true);
    return false;
}

static void not_found(st_resp *out)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "error", sj_str("route inconnue")) && sj_set(o, "code", sj_str("not_found")) &&
        sj_set(o, "retryable", sj_bool(false)) && sj_set(o, "retry_after_s", sj_null()) &&
        sj_set(o, "request_id", sj_null()))
        json_resp(out, 404, o);
    else
        sj_free(o);
}

static void not_ported(ctx_t *c, st_resp *out)
{
    (void)c;
    err(out, 501, "not_ported", "route pas encore portée en C (lot A, tranche 2)", false);
}

/* Une relance ne doit pas couper une commande en cours sur le port série. */
static bool reglage_en_cours(ctx_t *c, st_resp *out)
{
    if (!st_sd_maint_busy(c->a->sd)) return false;
    err(out, 409, "maintenance_busy", "réglage du récepteur en cours, réessayez dans un instant", true);
    return true;
}

#include "../../station-appairage/src/st_api_apply.inc"
#include "../../station-appairage/src/st_api_pairing.inc"

/* ---- Mise à jour manuelle de la Station (manualupd.rs, point 5) --------------------------- */
/* `manualupd::base_dir` : STATION_BASE_DIR, sinon le dossier de la configuration. */
static const char *mu_base(const st_api *a)
{
    const char *e = getenv("STATION_BASE_DIR");
    return e ? e : a->dir;
}

/* `GET /api/update` : version en service, versions gérées (A/B), bascule en attente. */
static void update_state(ctx_t *c, st_resp *out)
{
    sj *v = st_mu_state(mu_base(c->a), c->a->edition == ST_EDITION_MASTER);
    if (!v) {
        err(out, 500, "update_state_failed", "lecture impossible", false);
        return;
    }
    hdr(out, "cache-control", "no-store");
    json_resp(out, 200, v);
}

static void upd_exit_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_api *a = arg;
    st_sd_exit(a->base, st_sd_state_dir(a->sd), ST_UPD_EXIT_RESTART, "mise à jour installée depuis la page");
}

typedef struct {
    sj *release;
    char *sha;
    size_t shan;
    const uint8_t *body; /* corps de la requête, lu avant le retour de st_mu_install */
    size_t n;
    st_later *l;
    st_mu_job *job; /* essai --version en cours */
} upload_t;

static void upload_done(void *arg, sj *v, const char *e)
{
    upload_t *u = arg;
    u->job = nullptr;
    st_api *a = st_later_api(u->l);
    st_resp r = {0};
    if (v) {
        /* `write_permit.commit()` : la porte reste fermée jusqu'à l'arrêt */
        ge_ds t = {0};
        sj_write(&t, v);
        st_log("warn", "station_core::api", "mise à jour envoyée depuis la page : %s ; relance dans 2 s", t.s ? t.s : "");
        ge_ds_free(&t);
        const sj *ver = sj_get(v, "version");
        const char *vs = "?";
        size_t vn = 1;
        if (!ver || !sj_as_str(ver, &vs, &vn)) {
            vs = "?";
            vn = 1;
        }
        ge_ds m = {0};
        ge_ds_cat(&m, "mise à jour ");
        ge_ds_catn(&m, vs, vn);
        ge_ds_cat(&m, " envoyée depuis la page ; redémarrage");
        st_notify_publish("update", "update", "info", m.s ? m.s : "");
        ge_ds_free(&m);
        if (!a->upd_exit) a->upd_exit = evtimer_new(a->base, upd_exit_cb, a);
        struct timeval tv = {2, 0};
        if (a->upd_exit) (void)evtimer_add(a->upd_exit, &tv);
        sj *o = sj_obj();
        if (o && sj_set(o, "installed", v) && sj_set(o, "restart_in_s", sj_u64(2)))
            json_resp(&r, 202, o);
        else {
            if (!o || !sj_get(o, "installed")) sj_free(v);
            sj_free(o);
            err(&r, 500, "internal", "mémoire épuisée", true);
        }
    } else {
        st_write_permit_release();
        err(&r, 422, "update_refused", e ? e : "", false);
    }
    st_later_reply(u->l, &r);
    sj_free(u->release);
    free(u->sha);
    free(u);
}

/* Client parti pendant l'essai : axum lâche le futur (processus tué, dossier d'essai laissé, porte
 * des écritures rendue, aucune réponse). */
static void upload_gone(void *arg)
{
    upload_t *u = arg;
    st_mu_abandon(u->job);
    st_write_permit_release();
    st_resp r = {0};
    st_later_reply(u->l, &r);
    sj_free(u->release);
    free(u->sha);
    free(u);
}

static void upload_later(st_later *l, void *arg)
{
    upload_t *u = arg;
    u->l = l;
    st_api *a = st_later_api(l);
    const char *key = a->cfg->update_signing_key;
    const char *signature=st_avis_str(u->release,"signature");
    if(st_update_verify(st_online_key(),strlen(st_online_key()),sj_get(u->release,"manifest"),signature,strlen(signature)))
        key=st_online_key();
    /* le corps n'est lu que d'ici au retour : il reste celui de la requête */
    st_mu_job *j = st_mu_install(a->base, mu_base(a), a->edition == ST_EDITION_MASTER, u->body, u->n, u->sha,
                                 u->shan, key, u->release, upload_done, u);
    if (j) {
        u->job = j;
        u->body = nullptr;
        st_later_on_gone(l, upload_gone, u);
    }
}

/* Envoi abandonné avant `upload_later` (réponse libérée sans être servie) : le créneau
 * d'écriture est rendu comme dans upload_gone. */
static void upload_free(void *arg)
{
    upload_t *u = arg;
    st_write_permit_release();
    sj_free(u->release);
    free(u->sha);
    free(u);
}

/* `POST /api/update/upload?sha256=…` : binaire ou archive `.tar.gz` de la publication, manifeste
 * signé en base64 dans `x-update-manifest` ; vérifié, essayé, installé en A/B, puis arrêt (code
 * 75) deux secondes après la réponse. */
static void update_upload(ctx_t *c, st_resp *out)
{
    if (need_session(c, out)) return;
    if (st_sd_maint_busy(c->a->sd)) {
        err(out, 409, "maintenance_busy", "une opération sur le récepteur est en cours", true);
        return;
    }
    if (!write_permit(out, "restart_pending", "un changement est déjà en cours : rechargez la page")) return;
    sj *release = nullptr;
    const char *h = hv(c->r, "x-update-manifest");
    if (h && strlen(h) <= 8192) {
        uint8_t *b = nullptr;
        size_t bn = 0;
        ge_ds e = {0};
        if (st_b64_decode(h, strlen(h), &b, &bn, &e) == 0) release = sj_parse((const char *)b, bn);
        ge_ds_free(&e);
        free(b);
    }
    if (!release) {
        st_write_permit_release();
        err(out, 422, "update_refused", "manifeste signé absent ou invalide", false);
        return;
    }
    if (c->r->body_n > ST_MU_MAX_BYTES + 1024) {
        st_write_permit_release();
        sj_free(release);
        err(out, 413, "body_refused", "envoi interrompu ou fichier trop volumineux", false);
        return;
    }
    upload_t *u = calloc(1, sizeof *u);
    if (!u) {
        st_write_permit_release();
        sj_free(release);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    u->release = release;
    u->sha = query_get_n(c->r->query, "sha256", &u->shan);
    u->body = (const uint8_t *)c->r->body;
    u->n = c->r->body_n;
    out->later = upload_later;
    out->later_arg = u;
    out->later_free = upload_free;
}

#include "st_api_enligne.inc"

/* ---- Table des routes -------------------------------------------------------------------- */
typedef void (*route_fn)(ctx_t *c, st_resp *out);
typedef struct {
    const char *path;
    route_fn get, post, del; /* nullptr : méthode non prévue ; not_ported : prévue, pas portée */
    const char *allow;       /* en-tête `allow` d'axum pour un 405 */
} route_t;

/* Routes du récepteur en maintenance (station-cli/src/st_api_rx.inc, inclus à la fin). */
static void test_caster(ctx_t *c, st_resp *out);
static void rx_detect_route(ctx_t *c, st_resp *out);
static void rx_survey_route(ctx_t *c, st_resp *out);
static void rx_preview_route(ctx_t *c, st_resp *out);
static void rx_apply_route(ctx_t *c, st_resp *out);
static void rx_configure_route(ctx_t *c, st_resp *out);
static void rx_restore_route(ctx_t *c, st_resp *out);
static bool maint_rx_lock(void *m);
static void maint_rx_unlock(void *m);
static void maint_survey_stop(void *h);

/* Routes propres au C (données Vigie, st_api_vigie.inc, inclus à la fin). */
static void vigie_settings_get(ctx_t *c, st_resp *out);
static void vigie_settings_post(ctx_t *c, st_resp *out);
static void pilier_history(ctx_t *c, st_resp *out);
static void hub_history(ctx_t *c, st_resp *out);
static void flux_dispo(ctx_t *c, st_resp *out);
static void flux_constellations(ctx_t *c, st_resp *out);
static void flux_skymap(ctx_t *c, st_resp *out);
static void vigie_24h(ctx_t *c, st_resp *out);
static void vigie_identity(ctx_t *c, st_resp *out);
static void vigie_place_carte(ctx_t *c, st_resp *out);
static void masquer_demarrage(ctx_t *c, st_resp *out);
static void records_push(ctx_t *c, st_resp *out);
static void outputs_reconnect(ctx_t *c, st_resp *out);
static void backup_list(ctx_t *c, st_resp *out);
static void backup_now(ctx_t *c, st_resp *out);
static void records_purge(ctx_t *c, st_resp *out);
static void vigie_access(ctx_t *c, st_resp *out);
/* Routes propres au C (OSNMA en lecture seule, station-osnma/src/st_api_osnma.inc). */
static void osnma_get(ctx_t *c, st_resp *out);
static void osnma_settings_get(ctx_t *c, st_resp *out);
static void osnma_settings_post(ctx_t *c, st_resp *out);
static void osnma_tick(st_api *a, const st_pipeline_status *ps, size_t np, int64_t now);
/* Enregistrements (page Vigie), st_api_vigie.inc. */
static void records_push_retry(ctx_t *c, st_resp *out);
/* Groupe « flux » (pages Flux). */
static void flux_compteurs(ctx_t *c, st_resp *out);
static void flux_coupures(ctx_t *c, st_resp *out);
/* Groupe reglages (pages Vigie « Réglages »), st_api_vigie.inc. */
static void reglages_many(ctx_t *c, st_resp *out);
static void restauration_get(ctx_t *c, st_resp *out);
static void restauration_export(ctx_t *c, st_resp *out);
static void restauration_apercu(ctx_t *c, st_resp *out);
static void restauration_appliquer(ctx_t *c, st_resp *out);
static void reglages_reset(ctx_t *c, st_resp *out);
static void reglages_vue(ctx_t *c, st_resp *out);
static void mots_de_passe(ctx_t *c, st_resp *out);
/* Vigie, groupe « état » (propre au C, st_api_vigie.inc). */
static void etat_hub_relancer(ctx_t *c, st_resp *out);
static void etat_hub_relance(ctx_t *c, st_resp *out);
static void etat_hub_moyenne(ctx_t *c, st_resp *out);
static void etat_hub_moyenne_post(ctx_t *c, st_resp *out);
static void etat_rovers(ctx_t *c, st_resp *out);
static void etat_rtcm(ctx_t *c, st_resp *out);
static void etat_references(ctx_t *c, st_resp *out);
static void etat_references_releve(st_api *a, int64_t now);
/* Groupe « systeme » (st_api_vigie.inc). */
static void vigie_sauvegarde_get(ctx_t *c, st_resp *out);
static void vigie_sauvegarde_post(ctx_t *c, st_resp *out);
static void vigie_maj(ctx_t *c, st_resp *out);
static void vigie_maj_post(ctx_t *c, st_resp *out); /* groupe « systeme » (suites) */
/* Routes propres au C (liste des antennes de l'IGS, station-antennes/src/st_api_antennes.inc). */
static void antennes_vue(ctx_t *c, st_resp *out);
static void antennes_liste(ctx_t *c, st_resp *out);
static void antennes_reglages(ctx_t *c, st_resp *out);
static void antennes_maj(ctx_t *c, st_resp *out);

#define NP not_ported
static const route_t ROUTES[] = {
    {"/api/vigie/demarrage/masquer", nullptr, masquer_demarrage, nullptr, "POST"},
    {"/api/vigie", vigie_identity, nullptr, nullptr, "GET,HEAD"},
    {"/api/vigie/access", vigie_access, nullptr, nullptr, "GET,HEAD"},
    {"/api/vigie/settings", vigie_settings_get, vigie_settings_post, nullptr, "GET,HEAD,POST"},
    {"/api/osnma", osnma_get, nullptr, nullptr, "GET,HEAD"},
    {"/api/osnma/settings", osnma_settings_get, osnma_settings_post, nullptr, "GET,HEAD,POST"},
    {"/api/vigie/24h", vigie_24h, nullptr, nullptr, "GET,HEAD"},
    /* Groupe reglages. */
    {"/api/vigie/place/carte", nullptr, vigie_place_carte, nullptr, "POST"},
    {"/api/vigie/settings/apply", nullptr, reglages_many, nullptr, "POST"},
    {"/api/vigie/restauration", restauration_get, nullptr, nullptr, "GET,HEAD"},
    {"/api/vigie/restauration/export", nullptr, restauration_export, nullptr, "POST"},
    {"/api/vigie/restauration/apercu", nullptr, restauration_apercu, nullptr, "POST"},
    {"/api/vigie/restauration/appliquer", nullptr, restauration_appliquer, nullptr, "POST"},
    {"/api/vigie/reset", nullptr, reglages_reset, nullptr, "POST"},
    {"/api/vigie/mots-de-passe", mots_de_passe, nullptr, nullptr, "GET,HEAD"},
    {"/api/vigie/reglages", reglages_vue, nullptr, nullptr, "GET,HEAD"},
    /* Vigie, groupe « état » */
    {"/api/vigie/hub/relancer", nullptr, etat_hub_relancer, nullptr, "POST"},
    {"/api/vigie/hub/relance", etat_hub_relance, nullptr, nullptr, "GET,HEAD"},
    {"/api/vigie/hub/moyenne", etat_hub_moyenne, etat_hub_moyenne_post, nullptr, "GET,HEAD,POST"},
    {"/api/vigie/rovers", etat_rovers, nullptr, nullptr, "GET,HEAD"},
    {"/api/vigie/rtcm", etat_rtcm, nullptr, nullptr, "GET,HEAD"},
    {"/api/vigie/references", etat_references, nullptr, nullptr, "GET,HEAD"},
    /* groupe « systeme » */
    {"/api/vigie/sauvegarde", vigie_sauvegarde_get, vigie_sauvegarde_post, nullptr, "GET,HEAD,POST"},
    {"/api/vigie/maj", vigie_maj, vigie_maj_post, nullptr, "GET,HEAD,POST"},
    {"/api/antennes", antennes_vue, nullptr, nullptr, "GET,HEAD"},
    {"/api/antennes/liste", antennes_liste, nullptr, nullptr, "GET,HEAD"},
    {"/api/antennes/reglages", nullptr, antennes_reglages, nullptr, "POST"},
    {"/api/antennes/mettre-a-jour", nullptr, antennes_maj, nullptr, "POST"},
    {"/api/pilier/history", pilier_history, nullptr, nullptr, "GET,HEAD"},
    {"/api/hub/history", hub_history, nullptr, nullptr, "GET,HEAD"},
    {"/api/flux/disponibilite", flux_dispo, nullptr, nullptr, "GET,HEAD"},
    {"/api/flux/constellations", flux_constellations, nullptr, nullptr, "GET,HEAD"},
    {"/api/flux/skymap", flux_skymap, nullptr, nullptr, "GET,HEAD"},
    {"/api/flux/compteurs", flux_compteurs, nullptr, nullptr, "GET,HEAD"}, /* groupe « flux » */
    {"/api/flux/coupures", flux_coupures, nullptr, nullptr, "GET,HEAD"},   /* groupe « flux » */
    {"/api/update/online", online_status, nullptr, nullptr, "GET,HEAD"},
    {"/api/update/online/check", nullptr, online_check, nullptr, "POST"},
    {"/api/update/online/install", nullptr, online_install, nullptr, "POST"},
    {"/api/update/upload", nullptr, update_upload, nullptr, "POST"},
    {"/api/receiver/webui", webui_status, nullptr, nullptr, "GET,HEAD"},
    {"/api/receiver/webui/open", nullptr, webui_open, nullptr, "POST"},
    {"/api/receiver/webui/close", nullptr, webui_close, nullptr, "POST"},
    {"/api/maintenance/firmware", nullptr, maint_firmware, nullptr, "POST"},
    {"/", ui, nullptr, nullptr, "GET,HEAD"},
    {"/health", health, nullptr, nullptr, "GET,HEAD"},
    {"/api/status", status, nullptr, nullptr, "GET,HEAD"},
    {"/api/config", config, nullptr, nullptr, "GET,HEAD"},
    {"/api/correction/apply", nullptr, correction_apply, nullptr, "POST"},
    {"/api/advice/apply", nullptr, advice_apply, nullptr, "POST"},
    {"/api/hub/exchanges", hub_exchanges, nullptr, nullptr, "GET,HEAD"},
    {"/api/monitor", monitor_now, nullptr, nullptr, "GET,HEAD"},
    {"/api/monitor/history", monitor_history, nullptr, nullptr, "GET,HEAD"},
    {"/api/settings", settings, nullptr, nullptr, "GET,HEAD"},
    {"/api/devices", devices, nullptr, nullptr, "GET,HEAD"},
    {"/api/settings/apply", nullptr, settings_apply, nullptr, "POST"},
    {"/pairing", pairing_redirect, nullptr, nullptr, "GET,HEAD"},
    {"/api/pairing/start", nullptr, pairing_start, nullptr, "POST"},
    {"/api/pairing/discover", pairing_discover, nullptr, nullptr, "GET,HEAD"},
    {"/api/pairing/poll", nullptr, pairing_poll, nullptr, "POST"},
    {"/api/pairing/cancel", nullptr, pairing_cancel, nullptr, "POST"},
    {"/api/pairing/restart", nullptr, pairing_restart, nullptr, "POST"},
    {"/api/settings/ssr-check", ssr_check, nullptr, nullptr, "GET,HEAD"},
    {"/api/settings/copy-diff", copy_diff, nullptr, nullptr, "GET,HEAD"},
    {"/api/settings/ssr-state", nullptr, ssr_state, nullptr, "POST"},
    {"/api/journal/etats", journal_etats, nullptr, nullptr, "GET,HEAD"},
    {"/api/notify/test", nullptr, notify_test, nullptr, "POST"},
    {"/api/agents", agents_report, nullptr, nullptr, "GET,HEAD"},
    {"/api/flux/history", flux_history, nullptr, nullptr, "GET,HEAD"},
    {"/api/flux/report", flux_report, nullptr, nullptr, "GET,HEAD"},
    {"/api/pilier", pilier_status, nullptr, nullptr, "GET,HEAD"},
    {"/api/records", records_list, nullptr, nullptr, "GET,HEAD"},
    {"/api/records/file", records_file, nullptr, nullptr, "GET,HEAD"},
    {"/api/backup", backup_list, nullptr, nullptr, "GET,HEAD"},
    {"/api/backup/now", nullptr, backup_now, nullptr, "POST"},
    {"/api/outputs/reconnect", nullptr, outputs_reconnect, nullptr, "POST"},
    {"/api/records/purge", nullptr, records_purge, nullptr, "POST"},
    {"/api/records/push", records_push, nullptr, nullptr, "GET,HEAD"},
    {"/api/records/check", records_check, nullptr, nullptr, "GET,HEAD"},
    {"/api/records/delete", nullptr, records_delete, nullptr, "POST"},
    /* Enregistrements (page Vigie), propre au C. */
    {"/api/records/push/retry", nullptr, records_push_retry, nullptr, "POST"},
    {"/api/system", system_info, nullptr, nullptr, "GET,HEAD"},
    {"/api/system/technical-report", rapport_technique, nullptr, nullptr, "GET,HEAD"},
    {"/api/system/storage", nullptr, storage_action, nullptr, "POST"},
    {"/api/system/logs", system_logs, nullptr, nullptr, "GET,HEAD"},
    {"/api/system/logs.txt", system_logs_txt, nullptr, nullptr, "GET,HEAD"},
    {"/api/diagnostics", diag_now, nullptr, nullptr, "GET,HEAD"},
    {"/api/diagnostics/logs", diag_logs, nullptr, nullptr, "GET,HEAD"},
    {"/api/diagnostics/logs.txt", diag_logs_txt, nullptr, nullptr, "GET,HEAD"},
    {"/api/diagnostics/report.txt", diag_report, nullptr, nullptr, "GET,HEAD"},
    {"/api/system/restart", nullptr, system_restart, nullptr, "POST"},
    {"/api/system/power", nullptr, system_power, nullptr, "POST"},
    {"/api/system/os", os_status, os_request, nullptr, "GET,HEAD,POST"},
    {"/api/position", position_view, nullptr, nullptr, "GET,HEAD"},
    {"/api/position/parse", nullptr, position_parse, nullptr, "POST"},
    {"/api/login", login_state, login_open, nullptr, "GET,HEAD,POST"},
    {"/api/login/local", nullptr, login_local, nullptr, "POST"},
    {"/api/login/setup", nullptr, login_setup, nullptr, "POST"},
    {"/api/login/forgot", nullptr, login_forgot, nullptr, "POST"},
    {"/api/login/reset", nullptr, login_reset, nullptr, "POST"},
    {"/api/logout", nullptr, logout, nullptr, "POST"},
    {"/api/maintenance", maint_status, nullptr, nullptr, "GET,HEAD"},
    {"/api/maintenance/open", nullptr, maint_open, nullptr, "POST"},
    {"/api/maintenance/extend", nullptr, maint_extend, nullptr, "POST"},
    {"/api/maintenance/close", nullptr, maint_close, nullptr, "POST"},
    {"/api/update", update_state, nullptr, nullptr, "GET,HEAD"},
    {"/api/setup/test-caster", nullptr, test_caster, nullptr, "POST"},
    {"/api/setup/detect", nullptr, rx_detect_route, nullptr, "POST"},
    {"/api/setup/survey", rx_survey_route, rx_survey_route, rx_survey_route, "POST,GET,HEAD,DELETE"},
    {"/api/setup/receiver/preview", nullptr, rx_preview_route, nullptr, "POST"},
    {"/api/setup/receiver/configure", nullptr, rx_configure_route, nullptr, "POST"},
    {"/api/setup/receiver/apply", nullptr, rx_apply_route, nullptr, "POST"},
    {"/api/setup/receiver/restore", nullptr, rx_restore_route, nullptr, "POST"},
    /* Vigie, pages Diagnostics */
    {"/api/diagnostics/run", nullptr, diag_run, nullptr, "POST"},
};
#undef NP

/* Seuls POST admis sans session quand un mot de passe existe : la connexion et un simple calcul. Toute autre
 * route qui écrit demande une session, sans avoir à le dire. Liste tenue par controle/routes-protegees.py. */
static const char *const SANS_SESSION[] = {"/api/login",       "/api/login/setup", "/api/login/forgot",
                                           "/api/login/reset", "/api/logout",      "/api/position/parse"};

static bool ecriture_fermee(const ctx_t *c)
{
    const st_req *r = c->r;
    if (!strcmp(r->method, "GET") || !strcmp(r->method, "HEAD") || st_mode_herite() || sans_mot_de_passe(c->a)) return false;
    for (size_t i = 0; i < sizeof SANS_SESSION / sizeof *SANS_SESSION; i++)
        if (!strcmp(r->path, SANS_SESSION[i])) return false;
    return true;
}

/* ---- Traitement -------------------------------------------------------------------------- */
static bool peer_local(const char *ip)
{
    uint8_t b[16];
    if (inet_pton(AF_INET, ip, b) == 1) return st_is_local_peer_v4(b);
    if (inet_pton(AF_INET6, ip, b) == 1) return st_is_local_peer_v6(b);
    return false;
}

static void dispatch(ctx_t *c, st_resp *out)
{
    const st_req *r = c->r;
    const char *p = r->path;
    /* `/ui/{name}` : un segment non vide */
    if (strncmp(p, "/ui/", 4) == 0 && p[4] && !strchr(p + 4, '/')) {
        if (strcmp(r->method, "GET") != 0 && strcmp(r->method, "HEAD") != 0) {
            out->status = 405;
            hdr(out, "allow", "GET,HEAD");
            return;
        }
        bool nul = false;
        char *name = pct_decode(p + 4, strlen(p + 4), &nul);
        if (!name) {
            text_resp(out, 400, "Invalid URL: Cannot parse `name` with value `…`");
            return;
        }
        ui_script(c, out, nul ? "" : name);
        free(name);
        return;
    }
    if ((strcmp(r->method, "GET") == 0 || strcmp(r->method, "HEAD") == 0) && police(r, out)) return;
    /* Les anciens favoris mènent à l’accueil. */
    if ((strcmp(r->method, "GET") == 0 || strcmp(r->method, "HEAD") == 0) && strcmp(p, "/vigie/mise-en-route.html") == 0) {
        out->status = 302;
        hdr(out, "location", "/vigie/accueil.html");
        hdr(out, "cache-control", "no-store");
        return;
    }
    if (vigie_ui(r, out)) return;
    for (size_t i = 0; i < sizeof ROUTES / sizeof ROUTES[0]; i++) {
        const route_t *rt = &ROUTES[i];
        if (strcmp(rt->path, p) != 0) continue;
        route_fn f = nullptr;
        if (strcmp(r->method, "GET") == 0 || strcmp(r->method, "HEAD") == 0)
            f = rt->get;
        else if (strcmp(r->method, "POST") == 0)
            f = rt->post;
        else if (strcmp(r->method, "DELETE") == 0)
            f = rt->del;
        if (!f) {
            out->status = 405;
            hdr(out, "allow", rt->allow);
            return;
        }
        if (ecriture_fermee(c) && need_session(c, out)) {
            hdr(out, "cache-control", "no-store");
            return;
        }
        f(c, out);
        return;
    }
    not_found(out);
}

/* mark_session : cookie valable, sinon HTTP Basic. Id de session à libérer, ou nullptr. */
static char *mark_session(st_api *a, const st_req *r)
{
    if (origine_interdite(a, r) || (!st_mode_herite() && st_login_origine(a->login))) return nullptr;
    char *id = nullptr, *tok = session_cookie(r);
    if (tok) {
        const char *v = st_sessions_validate(&a->sessions, tok, strlen(tok));
        if (v) id = st_strdup(v);
        OPENSSL_cleanse(tok, strlen(tok));
        free(tok);
    }
    if (id) return id;
    const char *au = hv(r, "authorization");
    return au && st_login_check_basic(a->login, au, strlen(au)) == ST_VERDICT_OK ? st_strdup("basic") : nullptr;
}

static bool garde_admise(const st_api *a, const st_req *r, st_resp *out);

/* Limite de corps d'après les en-têtes (st_cnx.h) : les deux envois de fichier, et seulement une fois
 * prouvé le droit que leur route demandera (session, et jeton de la maintenance ouverte pour le firmware). 1 Kio de plus
 * que le fichier : la route refuse elle-même un fichier à peine trop gros. */
size_t st_api_corps_admis(void *arg, const st_req *r)
{
    st_api *a = arg;
    if (strcmp(r->method, "POST") != 0 || !garde_admise(a, r, nullptr)) return ST_CNX_CORPS_MAX;
    bool firmware = strcmp(r->path, "/api/maintenance/firmware") == 0;
    if (firmware) {
        const char *token = hv(r, "x-setup-code");
        if (!token || !st_maint_token_ok(a->maint, token)) return ST_CNX_CORPS_MAX;
    } else if (strcmp(r->path, "/api/update/upload") != 0) {
        return ST_CNX_CORPS_MAX;
    }
    char *id = mark_session(a, r);
    bool ok = id != nullptr;
    free(id);
    return !ok ? ST_CNX_CORPS_MAX : firmware ? FIRMWARE_MAX_BYTES + 1024u : ST_MU_MAX_BYTES + 1024;
}

/* garde::layer : Host attendu, puis Origin de toute écriture. Faux et le refus (403) dans out. Station en service. */
static bool garde_admise(const st_api *a, const st_req *r, st_resp *out)
{
    const char *host = hv(r, "host");
    if (host && !st_host_allowed(host, strlen(host), a->declared, a->n_declared)) {
        if (!out) return false;
        ge_ds n = {0};
        st_host_name(&n, host, strlen(host));
        fprintf(stderr,
                "requête refusée : nom d'hôte « %s » inattendu (STATION_ALLOWED_HOSTS s'il est à vous)\n",
                n.s ? n.s : "");
        ge_ds_free(&n);
        sj *o = sj_obj();
        if (o && sj_set(o, "error", sj_str("nom d'hôte inattendu : à déclarer dans STATION_ALLOWED_HOSTS s'il "
                                           "désigne bien cette station")) &&
            sj_set(o, "code", sj_str("host_refused")) && sj_set(o, "retryable", sj_bool(false)))
            json_resp(out, 403, o);
        else
            sj_free(o);
        return false;
    }
    const char *up = r->header ? r->header(r->hctx, "upgrade") : nullptr;
    if (st_is_write(r->method, up) && !st_origin_allowed(hv(r, "origin"), hv(r, "host"), hv(r, "sec-fetch-site"))) {
        if (!out) return false;
        sj *o = sj_obj();
        if (o && sj_set(o, "error", sj_str("écriture refusée : la demande vient d'une page d'un autre site")) &&
            sj_set(o, "code", sj_str("origin_refused")) && sj_set(o, "retryable", sj_bool(false)))
            json_resp(out, 403, o);
        else
            sj_free(o);
        return false;
    }
    return true;
}

void st_api_handle(st_api *a, const st_req *r, st_resp *out)
{
    *out = (st_resp){0};
    if (!garde_admise(a, r, out)) return;
    ctx_t c = {.a = a, .r = r};
    c.local = demande_locale(r);
    c.session = mark_session(a, r);
    /* require_login : lecture protégée par l'ancien réglage `[api] user`, ou visiteur ni connecté ni en
     * accès local libre dès qu'un mot de passe existe (lectures seulement : chaque écriture demande déjà
     * son droit). Un chemin inconnu reçoit la même réponse. */
    bool tout = st_login_read_protected(a->login) && !c.session;
    bool lecture = strcmp(r->method, "GET") == 0 || strcmp(r->method, "HEAD") == 0;
    if (tout || (lecture && lecture_fermee(&c))) {
        const char *p = r->path;
        bool open = (!tout && strcmp(p, "/api/status") == 0) || strcmp(p, "/") == 0 || strcmp(p, "/health") == 0 || strcmp(p, "/pairing") == 0 ||
                    strncmp(p, "/ui/", 4) == 0 || strncmp(p, "/polices/", 9) == 0 || strcmp(p, "/vigie") == 0 ||
                    strncmp(p, "/vigie/", 7) == 0 || strcmp(p, "/api/login") == 0 || strcmp(p, "/api/login/setup") == 0 ||
                    strcmp(p, "/api/login/forgot") == 0 || strcmp(p, "/api/login/reset") == 0 ||
                    strcmp(p, "/api/logout") == 0;
        if (!open) {
            need_login(&c, out);
            if (!tout) hdr(out, "cache-control", "no-store");
            return;
        }
    }
    /* Propre au C : journal des accès à la page (réglage journal_acces, désactivé par défaut). */
    st_vigie_access_note(a->vigie, r->peer_ip, c.session != nullptr, demande_relayee(r), st_now_ms());
    dispatch(&c, out);
    if (!c.session && strncmp(r->path, "/api/", 5) == 0) {
        effacer_alertes(a->cfg, &out->body);
        effacer_depots(a->cfg, &out->body);
    }
    free(c.session);
}

/* ---- Serveur evhttp ---------------------------------------------------------------------- */
static const char *method_name(enum evhttp_cmd_type t)
{
    switch (t) {
    case EVHTTP_REQ_GET: return "GET";
    case EVHTTP_REQ_POST: return "POST";
    case EVHTTP_REQ_HEAD: return "HEAD";
    case EVHTTP_REQ_PUT: return "PUT";
    case EVHTTP_REQ_DELETE: return "DELETE";
    case EVHTTP_REQ_OPTIONS: return "OPTIONS";
    case EVHTTP_REQ_TRACE: return "TRACE";
    case EVHTTP_REQ_CONNECT: return "CONNECT";
    case EVHTTP_REQ_PATCH: return "PATCH";
    default: return "?";
    }
}

/* hyper (httparse) refuse une valeur d'en-tête qui contient un caractère de contrôle autre que la
 * tabulation : 400 sans corps, connexion fermée. */
static bool headers_ok(struct evkeyvalq *h)
{
    for (struct evkeyval *kv = h->tqh_first; kv; kv = kv->next.tqe_next)
        for (const unsigned char *p = (const unsigned char *)kv->value; *p; p++)
            if ((*p < 0x20 && *p != '\t') || *p == 0x7f) return false;
    return true;
}

/* Fin d'un téléchargement : fichier envoyé en entier, ou connexion fermée avant (client parti). */
static void download_done(struct evhttp_connection *con, void *arg)
{
    (void)con;
    st_api *a = arg;
    if (a->downloads) a->downloads--;
}

/* Réponse différée par `st_resp.later` (points 4 et 5) : la structure `st_later` est commune
 * avec les réponses différées de l'appairage (station-appairage/src/st_api_apply.inc). */

static void send_out(st_api *a, struct evhttp_request *req, struct evhttp_connection *con, st_resp *pout);

static void later_gone(struct evhttp_connection *con, void *arg)
{
    (void)con;
    st_later *l = arg;
    l->req = nullptr;
    l->con = nullptr;
    void (*fn)(void *) = l->gone_fn;
    l->gone_fn = nullptr;
    if (fn) fn(l->gone_arg); /* dernier accès à l : le rappel le libère */
}

/* La requête est lue en entier : evhttp ne lit plus la connexion avant la réponse et ne voit donc
 * pas le client partir. hyper, lui, la surveille et lâche le futur du gestionnaire : même chose
 * ici, par un coup d'oeil (MSG_PEEK) quand la socket devient lisible. */
static void later_watch(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    st_later *l = arg;
    char c;
    ssize_t k = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    event_free(l->watch);
    l->watch = nullptr;
    if (k > 0) return; /* requête suivante déjà envoyée : rien à conclure */
    struct evhttp_connection *con = l->con;
    if (con) {
        st_cnx_fermeture(con, nullptr, nullptr);
        l->req = nullptr;
        l->con = nullptr;
        evhttp_connection_free(con);
    }
    void (*fn)(void *) = l->gone_fn;
    l->gone_fn = nullptr;
    if (fn) fn(l->gone_arg);
}

void st_later_on_gone(st_later *l, void (*fn)(void *arg), void *arg)
{
    l->gone_fn = fn;
    l->gone_arg = arg;
    struct bufferevent *bev = l->con ? evhttp_connection_get_bufferevent(l->con) : nullptr;
    evutil_socket_t fd = bev ? bufferevent_getfd(bev) : -1;
    if (fd >= 0 && l->watch == nullptr) {
        l->watch = event_new(l->a->base, fd, EV_READ | EV_PERSIST, later_watch, l);
        if (l->watch && event_add(l->watch, nullptr) != 0) {
            event_free(l->watch);
            l->watch = nullptr;
        }
    }
}

void st_later_reply(st_later *l, st_resp *out)
{
    if (l->watch) event_free(l->watch);
    if (l->req) {
        if (l->con) st_cnx_fermeture(l->con, nullptr, nullptr);
        send_out(l->a, l->req, l->con, out);
    }
    st_resp_free(out);
    free(l);
}

st_api *st_later_api(const st_later *l) { return l->a; }

static void on_request(struct evhttp_request *req, void *arg)
{
    st_api *a = arg;
    struct evhttp_connection *con = evhttp_request_get_connection(req);
    st_cnx_requete(req);
    if (!headers_ok(evhttp_request_get_input_headers(req))) {
        struct evkeyvalq *oh = evhttp_request_get_output_headers(req);
        evhttp_add_header(oh, "Connection", "close");
        evhttp_send_reply(req, 400, "Bad Request", nullptr);
        return;
    }
    const char *uri = evhttp_request_get_uri(req);
    /* chemin brut et requête */
    char *path = nullptr;
    const char *q = strchr(uri, '?');
    path = st_strndup(uri, q ? (size_t)(q - uri) : strlen(uri));
    if (!path) {
        evhttp_send_error(req, 500, nullptr);
        return;
    }
    char ip[ST_CNX_IP_MAX];
    st_cnx_ip(con, ip);
    struct evbuffer *in = evhttp_request_get_input_buffer(req);
    size_t bn = evbuffer_get_length(in);
    const char *body = bn ? (const char *)evbuffer_pullup(in, -1) : "";
    st_req r = {
        .method = method_name(evhttp_request_get_command(req)),
        .path = path,
        .query = q ? q + 1 : nullptr,
        .body = body,
        .body_n = bn,
        .peer_ip = ip,
        .tunnel = st_cnx_sur_tunnel(con),
        .passage = st_cnx_passage(con),
        .header = st_cnx_entete,
        .hctx = evhttp_request_get_input_headers(req),
    };
    st_resp out;
    st_api_handle(a, &r, &out);
    free(path);
    if (out.later) {
        /* Réponse différée (points 4 et 5) : la route la rendra par st_later_reply. */
        st_later *l = calloc(1, sizeof *l);
        void (*fn)(st_later *, void *) = out.later;
        void *arg = out.later_arg;
        if (l) out.later = nullptr; /* la route garde `arg` : st_resp_free ne le libère pas */
        st_resp_free(&out);
        if (!l) {
            evhttp_send_error(req, 500, nullptr);
            return;
        }
        l->a = a;
        l->req = req;
        l->con = con;
        if (con) st_cnx_fermeture(con, later_gone, l);
        fn(l, arg);
        return;
    }
    if (out.deferred) {
        later_attach(out.deferred, req);
        return;
    }
    send_out(a, req, con, &out);
}

static void send_out(st_api *a, struct evhttp_request *req, struct evhttp_connection *con, st_resp *pout)
{
    st_resp out = *pout;
    *pout = (st_resp){0};
    if (out.status < 0) {
        /* tâche du Rust arrêtée par une panique : connexion fermée sans réponse */
        evhttp_connection_free(con);
        st_resp_free(&out);
        return;
    }
    send_resp(a, req, &out);
    st_resp_free(&out);
}

/* Envoi d'une réponse construite (directe ou différée). */
static void send_resp(st_api *a, struct evhttp_request *req, st_resp *outp)
{
    st_resp out = *outp;
    struct evkeyvalq *oh = evhttp_request_get_output_headers(req);
    for (size_t i = 0; i < out.nh; i++) evhttp_add_header(oh, out.h[i].name, out.h[i].value);
    if (evhttp_request_get_command(req) == EVHTTP_REQ_HEAD && !out.fd_plus1 && out.status != 304) {
        /* hyper annonce la longueur du corps qu'aurait eu GET */
        char n[32];
        snprintf(n, sizeof n, "%zu", out.web_head_size ? out.web_head_size : out.body.len);
        evhttp_add_header(oh, "Content-Length", n);
    }
    struct evbuffer *b = evbuffer_new();
    if (b && out.body.len) evbuffer_add(b, out.body.s, out.body.len);
    if (out.slot) {
        struct evhttp_connection *con = evhttp_request_get_connection(req);
        a->downloads++;
        st_cnx_fin(con, download_done, a);
    }
    if (b && out.fd_plus1 && evhttp_request_get_command(req) != EVHTTP_REQ_HEAD) {
        /* le tampon prend le descripteur (fermé après l'envoi) */
        if (evbuffer_add_file(b, out.fd_plus1 - 1, 0, (ev_off_t)out.fd_len) == 0) out.fd_plus1 = 0;
    }
    evhttp_send_reply(req, out.status, st_http_reason(out.status), b);
    if (b) evbuffer_free(b);
    outp->fd_plus1 = out.fd_plus1;
}

/* Dossier de station.toml (possédé). */
static char *dossier_config(const char *config_path)
{
    const char *slash = strrchr(config_path, '/');
    if (!slash) return st_strdup(".");
    return slash == config_path ? st_strdup("/") : st_strndup(config_path, (size_t)(slash - config_path));
}

st_api *st_api_new(struct event_base *base, const st_config *cfg, const char *config_path, st_edition edition,
                   st_shared *shared)
{
    st_api *a = calloc(1, sizeof *a);
    if (!a) return nullptr;
    a->base = base;
    a->cfg = cfg;
    a->shared = shared;
    a->edition = edition;
    a->config_path = st_strdup(config_path);
    a->dir = dossier_config(config_path);
    if (!a->config_path || !a->dir) goto fail;
    a->login = st_login_from_config(cfg->api_password_file, cfg->api_user != nullptr, a->dir);
    if (!a->login) goto fail;
    a->local_password = protection_locale(a->dir, a->login);
    if (st_login_read_protected(a->login))
        fprintf(stderr, "connexion : la lecture aussi demande le mot de passe ([api] user)\n");
    char fp[65];
    st_sess_fingerprint(st_login_line(a->login), fp);
    if (!st_sessions_load(&a->sessions, a->dir, fp)) goto fail;
    st_per_address_init(&a->per_address);
    st_preuve_essais_lire(&a->preuve_essais, a->dir, st_mono_ns());
    a->mon = st_mon_state_new();
    if (!a->mon) goto fail;
    a->sd = st_sd_new(base, cfg, a->dir, a->config_path, st_shared_started_ms(shared));
    if (!a->sd || !st_sd_start_agents(a->sd, shared, a->mon)) goto fail;
    /* `maintenance::Maint::new` et son chien de garde ; `status`/`busy` lus par la page Système. */
    a->maint = st_maint_new(base);
    if (!a->maint) goto fail;
    a->rx = st_rxhost_new(base, a->config_path, maint_rx_lock, maint_rx_unlock, a->maint);
    if (!a->rx) goto fail;
    st_maint_set_on_close(a->maint, maint_survey_stop, a->rx);
    st_sd_set_maint(a->sd, (st_sd_maint){.status = maint_status_of, .busy = maint_busy_of, .ctx = a->maint});
    a->vigie = st_vigie_new(a->dir);
    if (!a->vigie) goto fail;
    a->online=st_online_new(a->base,mu_base(a),online_restart,a);
    if(!a->online)goto fail;
    /* OSNMA (propre au C) : réglages lus avant le démarrage des chaînes ; fichier illisible = éteint. */
    {
        ge_ds oe = {0};
        if (!st_osnma_settings_load(a->dir, &a->osnma, &oe)) st_log("warn", "station_core::api", "%s", oe.s ? oe.s : "osnma.json illisible");
        ge_ds_free(&oe);
        st_osnma_publish(&a->osnma);
    }
    /* groupe « systeme » : accord de la Station avant une mise à jour du hub (vigie.json) */
    st_upd_set_consent(st_vigie_maj_consent, a->vigie);
    a->antennes = st_antennes_new(base, a->dir);
    if (!a->antennes) goto fail;
    st_declared_hosts(getenv("STATION_ALLOWED_HOSTS") ? getenv("STATION_ALLOWED_HOSTS") : "", &a->declared,
                      &a->n_declared);
    pair_boot(a);
    return a;
fail:
    st_api_free(a);
    return nullptr;
}

typedef struct {
    int64_t wall_ms;
    uint64_t mono_ns;
} clock_pair;

/* La surveillance et Vigie comparent l'écart entre les deux horloges. Encadrer la
 * lecture murale pour éviter de compter un délai de traitement comme un saut.
 * Au-delà de la résolution du relevé (1 ms), réessayer et garder la paire la plus serrée. */
static clock_pair sample_clocks(void)
{
    clock_pair best = {0};
    uint64_t width = UINT64_MAX;
    for (unsigned i = 0; i < 3; i++) {
        uint64_t before = st_mono_ns();
        int64_t wall = st_now_ms();
        uint64_t elapsed = st_mono_ns() - before;
        if (elapsed < width) {
            best = (clock_pair){wall, before + elapsed / 2};
            width = elapsed;
        }
        if (width <= 1000000u) break;
    }
    return best;
}

static void mon_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_api *a = arg;
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(a->shared, &np);
    clock_pair clocks = sample_clocks();
    /* Contrôle de position de l'antenne (pilier::conditions) parmi les conditions. */
    st_mon_cond *pc = nullptr;
    size_t npc = 0;
    if (!st_sd_pilier_conditions(a->sd, clocks.wall_ms, &pc, &npc)) npc = 0;
    /* Place des enregistrements : avertissement avant tout effacement, puis ce qui est fait. */
    st_place_etat place;
    bool grave;
    st_place_lire(st_shared_place(a->shared), &place);
    char *texte = st_place_alerte(&place, &grave);
    st_mon_cond *v = texte ? realloc(pc, (npc + 1) * sizeof *v) : nullptr;
    if (v) {
        pc = v;
        v[npc] = (st_mon_cond){.key = st_strdup("enregistrements"), .level = grave ? "critical" : "warning"};
        if (v[npc].key) {
            v[npc++].message = texte;
            texte = nullptr;
        }
    }
    free(texte);
    /* Deux jours ou moins : une seconde alerte, à part, pour qu'elle soit envoyée elle aussi. */
    if (place.alerter && place.niveau == ST_PLACE_PROCHE && (v = realloc(pc, (npc + 1) * sizeof *v))) {
        ge_ds m = {0};
        st_ds_printf(&m, "enregistrements : il reste %u jour(s) au débit mesuré avant %s", (unsigned)place.restants,
                     place.choix == ST_PLACE_EFFACER ? "d'effacer les jours les plus anciens" : "la mise en pause");
        pc = v;
        v[npc] = (st_mon_cond){.key = st_strdup("enregistrements-deux-jours"), .level = "warning", .message = st_ds_take(&m)};
        if (v[npc].key && v[npc].message) {
            npc++;
        } else {
            free(v[npc].key);
            free(v[npc].message);
        }
    }
    st_mon_tick(a->mon, ps, np, st_shared_started_ms(a->shared), a->dir, clocks.wall_ms, clocks.mono_ns, pc, npc);
    {
        const st_mon_host *h;
        const st_mon_pipe *mp;
        size_t nmp;
        const st_mon_alerts *al;
        st_mon_view(a->mon, &h, &mp, &nmp, &al);
        /* Chien de garde systemd : la boucle vit, et l'état en une ligne (monitor.rs). */
        st_sd_monitor_beat(np, al);
    }
    for (size_t k = 0; k < npc; k++) {
        free(pc[k].key);
        free(pc[k].message);
    }
    free(pc);
}

static void vigie_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_api *a = arg;
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(a->shared, &np);
    clock_pair clocks = sample_clocks();
    int64_t now = clocks.wall_ms;
    /* Heure remise à l'heure depuis le relevé précédent : la coupure se mesure sans le saut. */
    int64_t saut = st_horloge_saut(&a->vigie_horloge, now, (int64_t)(clocks.mono_ns / 1000000u), ST_HORLOGE_SEUIL_MS);
    if (saut) st_vigie_clock_step(a->vigie, saut);
    const st_vigie_settings *pref=st_vigie_get_settings(a->vigie);
    st_online_tick(a->online,pref->update_check_daily,!strcmp(pref->maj_canal,"essai"),now);
    st_shared_important(a->shared,st_online_important(a->online));
    sj *pil = st_sd_pilier_status(a->sd, now);
    st_hub_rtt rtt;
    st_hub_rtt_take(&rtt);
    st_vigie_sample(a->vigie, now, pil, ps, np, a->cfg->n_hub ? &rtt : nullptr);
    sj_free(pil);
    osnma_tick(a, ps, np, now);
    etat_references_releve(a, now); /* Vigie, groupe « état » : une fois, au premier relevé */
}

int st_api_listen(st_api *a, const char *listen, ge_ds *err)
{
    /* Surveillance : un relevé tout de suite (base des débits), puis toutes les 10 s. */
    a->mon_timer = event_new(a->base, -1, EV_PERSIST, mon_tick, a);
    struct timeval tv = {ST_MON_STEP_S, 0};
    if (!a->mon_timer || event_add(a->mon_timer, &tv)) {
        ge_ds_cat(err, "minuteur de la surveillance");
        return -1;
    }
    mon_tick(-1, 0, a);
    /* Historiques propres au C (st_vigie.h) : un relevé toutes les 10 s, écrits par seaux de 5 min. */
    a->vigie_timer = event_new(a->base, -1, EV_PERSIST, vigie_tick, a);
    struct timeval tvv = {ST_VIGIE_STEP_MS / 1000, 0};
    if (!a->vigie_timer || event_add(a->vigie_timer, &tvv)) {
        ge_ds_cat(err, "minuteur des historiques");
        return -1;
    }
    char host[256];
    const char *colon = strrchr(listen, ':');
    if (!colon || (size_t)(colon - listen) >= sizeof host) {
        st_ds_printf(err, "écoute de l'API locale sur %s: adresse illisible", listen);
        return -1;
    }
    size_t hn = (size_t)(colon - listen);
    memcpy(host, listen, hn);
    host[hn] = 0;
    if (hn >= 2 && host[0] == '[' && host[hn - 1] == ']') {
        memmove(host, host + 1, hn - 2);
        host[hn - 2] = 0;
    }
    char *end;
    unsigned long port = strtoul(colon + 1, &end, 10);
    if (*end || port > 65535) {
        st_ds_printf(err, "écoute de l'API locale sur %s: port illisible", listen);
        return -1;
    }
    a->http = evhttp_new(a->base);
    if (!a->http) {
        ge_ds_cat(err, "evhttp_new");
        return -1;
    }
    evhttp_set_default_content_type(a->http, nullptr);
    evhttp_set_allowed_methods(a->http, EVHTTP_REQ_GET | EVHTTP_REQ_POST | EVHTTP_REQ_HEAD | EVHTTP_REQ_PUT |
                                            EVHTTP_REQ_DELETE | EVHTTP_REQ_OPTIONS | EVHTTP_REQ_PATCH);
    (void)st_cnx_reseaux(getenv("STATION_LOCAL_NETWORKS"));
    a->cnx = st_cnxs_new(a->base, a->http, ST_CNX_SILENCE_MS, st_api_corps_admis, a);
    if (!a->cnx) {
        ge_ds_cat(err, "mémoire épuisée");
        return -1;
    }
    evhttp_set_gencb(a->http, on_request, a);
    struct evhttp_bound_socket *s = evhttp_bind_socket_with_handle(a->http, host, (uint16_t)port);
    if (!s) {
        st_ds_printf(err, "écoute de l'API locale sur %s: %s", listen, strerror(errno));
        return -1;
    }
    struct sockaddr_storage sa;
    socklen_t len = sizeof sa;
    if (!getsockname(evhttp_bound_socket_get_fd(s), (struct sockaddr *)(void *)&sa, &len)) {
        bool six = sa.ss_family == AF_INET6;
        const struct sockaddr_in *v4 = (const void *)&sa;
        const struct sockaddr_in6 *v6 = (const void *)&sa;
        a->ecoute_port = ntohs(six ? v6->sin6_port : v4->sin_port);
        if (!inet_ntop(sa.ss_family, six ? (const void *)&v6->sin6_addr : (const void *)&v4->sin_addr, a->ecoute_ip,
                       sizeof a->ecoute_ip)) a->ecoute_ip[0] = 0;
    }
    st_cnxs_ecoute(a->cnx, s);
    return 0;
}

const st_mon_state *st_api_monitor(const st_api *a) { return a->mon; }

struct st_sd *st_api_sd(st_api *a) { return a->sd; }

uint64_t st_api_max_age_ms(const st_api *a)
{
    uint64_t s = a && a->vigie ? st_vigie_get_settings(a->vigie)->age_max_s : ST_VIGIE_AGE_MAX_DEFAUT;
    return s * 1000u;
}

st_place_reglage st_api_place(const st_api *a)
{
    return a && a->vigie ? st_vigie_place(a->vigie) : ST_PLACE_REGLAGE_ORIGINE;
}

void st_api_close(st_api *a)
{
    if (!a) return;
    if (a->pair_timer) {
        event_free(a->pair_timer);
        a->pair_timer = nullptr;
    }
    if (a->flow) a->flow->session.closing = true;
    st_webrelay_close();
    if (a->http) evhttp_free(a->http);
    a->http = nullptr;
    /* Avant tout autre tour de boucle : la reprise d'un accueil refusé (st_cnx.c) toucherait l'écoute qui vient
     * d'être libérée. */
    st_cnxs_free(a->cnx);
    a->cnx = nullptr;
}

void st_api_free(st_api *a)
{
    if (!a) return;
    st_api_close(a);
    sj_free(a->pair_book);
    free(a->pair_dir);
    flow_free(a->flow);
    while (a->qc) { /* au plus celui qui tourne : les autres sont partis avec leur connexion */
        st_qc *j = a->qc;
        a->qc = j->next;
        if (j->lance) pthread_join(j->th, nullptr);
        qc_free(j);
    }
    /* après evhttp_free : les réponses en attente n'ont plus de requête */
    st_rxhost_free(a->rx);
    if (a->mon_timer) event_free(a->mon_timer);
    if (a->vigie_timer) event_free(a->vigie_timer);
    if (a->vigie) st_upd_set_consent(nullptr, nullptr);
    st_vigie_free(a->vigie);
    st_antennes_free(a->antennes);
    st_mon_state_free(a->mon);
    st_sd_free(a->sd);
    st_online_free(a->online);
    if (a->upd_exit) event_free(a->upd_exit);
    if (a->restart_ev) event_free(a->restart_ev);
    st_maint_free(a->maint);
    st_login_free(a->login);
    st_sessions_free(&a->sessions);
    st_per_address_free(&a->per_address);
    for (size_t i = 0; i < a->n_declared; i++) free(a->declared[i]);
    free(a->declared);
    free(a->config_path);
    free(a->dir);
    free(a);
}

/* Assistant de mise en route autonome (lot A, tranche 2, point 7) : mêmes réponses, extracteur JSON
 * et envoi que l'API de la station en service. */
#include "st_api_caster.inc"
#include "../../station-cli/src/st_api_rx.inc"
#include "st_api_vigie.inc"
#include "../../station-antennes/src/st_api_antennes.inc"
#include "../../station-osnma/src/st_api_osnma.inc"
