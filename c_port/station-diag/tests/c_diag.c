/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C du point 6 de la tranche 2. */
#include "sd_th.h"

#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_backup.h"
#include "station/st_diag.h"
#include "station/st_pilier.h"
#include "station/st_storage.h"
#include "station/st_system.h"
#include "../src/sd_diag_int.h"
#include "../src/sd_util.h"
#include "../../station-reseau/tests/muet.h"

static void c_pilier(void)
{
    st_pilier *p = st_pilier_new();
    C_CHECK(p != nullptr, "pilier : état créé");
    if (!p) return;
    st_pilier_task *t = (st_pilier_task *)1;
    C_CHECK(st_pilier_task_new(p, "a", "b", nullptr, nullptr, 600000, &t) && t == nullptr,
            "pilier : sans position déclarée, aucune tâche");
    sj *s = st_pilier_status(p, 0, 600000);
    C_CHECK(s && sj_len(sj_get(s, "chains")) == 0, "pilier : aucune chaîne suivie");
    sj_free(s);
    double e[3] = {4201000.0, 177000.0, 4779000.0};
    C_CHECK(st_pilier_task_new(p, "a", "b", e, nullptr, 600000, &t) && t, "pilier : tâche créée");
    /* Trames vides ou absurdes : aucune panique. */
    uint8_t z[1] = {0};
    C_CHECK(st_pilier_task_frame(t, true, z, 0, 1) && st_pilier_task_frame(t, false, z, 1, 2), "pilier : trames vides");
    st_pilier_task_free(t);
    C_CHECK(st_pilier_window_of("1") == 10000 && st_pilier_window_of(nullptr) == 600000, "pilier : fenêtre");
    st_pilier_free(p);
}

static bool ecrire_fichier(const char *chemin, const char *texte)
{
    FILE *f = fopen(chemin, "w");
    if (!f) return false;
    bool ok = fputs(texte, f) >= 0;
    return fclose(f) == 0 && ok;
}

/* Sans la table des montages on ne peut pas conclure qu'un disque est à monter. */
static void c_montages(void)
{
    char d[] = "/tmp/c-diag-montages-XXXXXX";
    if (!mkdtemp(d)) {
        C_CHECK(false, "montages : dossier temporaire");
        return;
    }
    char bloc[128], disque[128], dev[128], taille[128], mi[128];
    snprintf(bloc, sizeof bloc, "%s/block", d);
    snprintf(disque, sizeof disque, "%s/block/sda", d);
    snprintf(dev, sizeof dev, "%s/block/sda/dev", d);
    snprintf(taille, sizeof taille, "%s/block/sda/size", d);
    snprintf(mi, sizeof mi, "%s/mountinfo", d);
    C_CHECK(sd_create_dir_all(disque) == 0 && ecrire_fichier(dev, "8:0\n") && ecrire_fichier(taille, "2048\n"),
            "montages : faux disque");
    static const struct {
        const char *table;
        bool disponible, non_monte;
    } cas[] = {
        {nullptr, false, false},
        {"", false, false},
        {"1 0 8:0 / / rw - ext4 /dev/sda rw\n", true, false},
        {"1 0 0:42 / / rw - tmpfs tmpfs rw\n", true, true},
    };
    for (size_t i = 0; i < sizeof cas / sizeof cas[0]; i++) {
        if (cas[i].table) C_CHECK(ecrire_fichier(mi, cas[i].table), "montages : écriture de mountinfo");
        sj *inv = st_storage_collect(d, mi, d, nullptr, 0);
        bool disponible;
        C_CHECK(sj_as_bool(sj_get(inv, "available"), &disponible) && disponible == cas[i].disponible,
                "montages : disponibilité de l'inventaire");
        if (!cas[i].disponible) {
            const char *raison;
            size_t n;
            C_CHECK(sj_as_str(sj_get(inv, "reason"), &raison, &n) && !strcmp(raison, "inventory_unavailable"),
                    "montages : raison de l'indisponibilité");
        }
        st_dg_check *checks = nullptr;
        sj *disques = nullptr;
        size_t nc = 0;
        C_CHECK(st_dg_storage_checks(inv, nullptr, 0, nullptr, 0, nullptr, 0, d, nullptr, 0, &checks, &nc, &disques),
                "montages : diagnostic");
        bool alerte = false;
        for (size_t j = 0; j < nc; j++) alerte |= !strcmp(checks[j].key, "disk_unmounted");
        C_CHECK(alerte == cas[i].non_monte, "montages : alerte seulement si le disque est réellement non monté");
        st_dg_checks_free(checks, nc);
        sj_free(disques);
        sj_free(inv);
    }
    unlink(mi);
    unlink(taille);
    unlink(dev);
    rmdir(disque);
    rmdir(bloc);
    rmdir(d);
}

static void c_system(void)
{
    char d[256], helper[300], req[320];
    snprintf(d, sizeof d, "/tmp/essai-0/sd-c-power-%d", (int)getpid());
    snprintf(helper, sizeof helper, "%s-helper", d);
    FILE *f = fopen(helper, "w");
    if (f) fclose(f);
    ge_ds e = {0};
    C_CHECK(st_request_power(d, "reboot", 6, helper, &e), "alimentation : demande déposée");
    snprintf(req, sizeof req, "%s/power/request", d);
    size_t n = 0;
    char *r = st_read_small(req, 64, &n);
    C_CHECK(r && n == 6 && !memcmp(r, "reboot", 6), "alimentation : contenu de la demande");
    free(r);
    ge_ds_free(&e);
    C_CHECK(!st_request_power(d, "poweroff", 8, "/nonexistent/x", &e) && e.len, "alimentation : service absent");
    ge_ds_free(&e);
    unlink(req);
    snprintf(req, sizeof req, "%s/power", d);
    rmdir(req);
    rmdir(d);
    /* Renommage rtkc : unité sous son nouveau nom, ou l'ancienne (Station installée avant). */
    C_CHECK(st_unite_installee(helper, "/nonexistent/ancien"), "unité : nouveau nom");
    C_CHECK(st_unite_installee("/nonexistent/nouveau", helper), "unité : ancien nom reconnu");
    C_CHECK(!st_unite_installee("/nonexistent/nouveau", "/nonexistent/ancien") &&
                !st_unite_installee("/nonexistent/nouveau", nullptr),
            "unité : ni l'une ni l'autre (contre-épreuve)");
    C_CHECK(strcmp(ST_POWER_HELPER_PATH, "/etc/systemd/system/rtkc-station-power.path") == 0 &&
                strcmp(ST_POWER_HELPER_PATH_ANCIEN, "/etc/systemd/system/rtkc-station-power.path") == 0,
            "unité : noms du service d'alimentation");
    unlink(helper);
    /* Commandes : sortie, code, introuvable, délai, sortie bornée. */
    sd_cmd c;
    const char *a1[] = {"/bin/sh", "-c", "printf abc; printf err >&2; exit 3", nullptr};
    C_CHECK(sd_cmd_run(a1, 5000, 1024, true, &c) == 0 && c.code == 3 && c.out.len == 3 && c.err.len == 3,
            "commande : sorties et code");
    sd_cmd_free(&c);
    const char *a2[] = {"/nonexistent/prog", nullptr};
    C_CHECK(sd_cmd_run(a2, 5000, 1024, true, &c) == 1, "commande : introuvable");
    sd_cmd_free(&c);
    const char *a3[] = {"/bin/sh", "-c", "sleep 5", nullptr};
    C_CHECK(sd_cmd_run(a3, 200, 1024, true, &c) == 2, "commande : délai dépassé");
    sd_cmd_free(&c);
    const char *a4[] = {"/bin/sh", "-c", "head -c 70000 /dev/zero", nullptr};
    C_CHECK(sd_cmd_run(a4, 5000, 65537, false, &c) == 0 && c.out.len == 65537 && c.out_over, "commande : sortie bornée");
    sd_cmd_free(&c);
    /* Filtre RUST_LOG (sous-ensemble d'EnvFilter). */
    setenv("RUST_LOG", "warn,station_core::api=debug,station_core::api::x=off", 1);
    st_log_init();
    C_CHECK(st_log_enabled("warn", "autre") && !st_log_enabled("info", "autre") &&
                st_log_enabled("debug", "station_core::api") && !st_log_enabled("error", "station_core::api::x"),
            "journal : filtre");
    setenv("RUST_LOG", "n'importe=quoi=", 1);
    st_log_init();
    C_CHECK(st_log_enabled("info", "x") && !st_log_enabled("debug", "x"), "journal : filtre illisible -> info");
    unsetenv("RUST_LOG");
    st_log_clear();
    /* Battement : sans socket, rien. */
    struct event_base *b = event_base_new();
    C_CHECK(st_keepalive_start(b, nullptr, 20) == nullptr, "battement : sans socket");
    st_keepalive *k = st_keepalive_start(b, "/nonexistent/sock", 20);
    C_CHECK(k != nullptr, "battement : lancé");
    struct timeval tv = {0, 60000};
    event_base_loopexit(b, &tv);
    event_base_dispatch(b);
    st_keepalive_stop(k);
    event_base_free(b);
}

/* Sauvegarde lancée depuis la page (`POST /api/backup/now`) : la boucle sauvegarde tout de suite,
 * une seule à la fois, une ligne au journal backups.jsonl. */
typedef struct {
    st_bk_loop *l;
    struct event_base *b;
    int n;
} bk_wait;

static void bk_tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    bk_wait *w = arg;
    if (!st_backup_loop_busy(w->l) || ++w->n > 200) event_base_loopbreak(w->b);
}

static void c_backup_now(void)
{
    char d[] = "/tmp/c-diag-sauvegarde-XXXXXX";
    if (!mkdtemp(d)) return;
    char p[512], cle[512];
    snprintf(cle, sizeof cle, "%s/cle.txt", d);
    ge_ds pub = {0}, e = {0};
    C_CHECK(st_backup_keygen(cle, &pub, &e), "sauvegarde : paire de clés");
    snprintf(p, sizeof p, "%s/station.toml", d);
    FILE *f = fopen(p, "w");
    if (f) {
        fputs("# réglages\n", f);
        fclose(f);
    }
    char copies[512];
    snprintf(copies, sizeof copies, "%s/copies", d);
    char *recips[1] = {pub.s};
    st_backup_config cfg = {.dir = copies, .recipients = recips, .n_recipients = 1, .every_h = 24, .keep = 3};
    setenv("STATION_BACKUP_DELAY_S", "100000", 1);
    struct event_base *b = event_base_new();
    const char *ex[1] = {cle};
    st_bk_loop *l = b && pub.s ? st_backup_loop_start(b, &cfg, "essai", d, d, ex, 1) : nullptr;
    unsetenv("STATION_BACKUP_DELAY_S");
    C_CHECK(l != nullptr, "sauvegarde : boucle lancée");
    ge_ds why = {0};
    C_CHECK(st_backup_loop_now(nullptr, &why) == -1 && why.len, "sauvegarde : sans boucle");
    ge_ds_free(&why);
    if (l) {
        C_CHECK(!st_backup_loop_busy(l), "sauvegarde : rien en cours avant");
        C_CHECK(st_backup_loop_now(l, &why) == 1, "sauvegarde : lancée tout de suite");
        if (st_backup_loop_busy(l)) C_CHECK(st_backup_loop_now(l, &why) == 0, "sauvegarde : une seule à la fois");
        bk_wait w = {.l = l, .b = b};
        struct event *t = event_new(b, -1, EV_PERSIST, bk_tick, &w);
        struct timeval tv = {0, 20000};
        if (t && event_add(t, &tv) == 0 && st_backup_loop_busy(l)) event_base_dispatch(b);
        if (t) event_free(t);
        C_CHECK(!st_backup_loop_busy(l), "sauvegarde : terminée");
        snprintf(p, sizeof p, "%s/backups.jsonl", d);
        char buf[4096] = {0};
        f = fopen(p, "r");
        size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
        if (f) fclose(f);
        size_t lines = 0;
        for (size_t k = 0; k < n; k++) lines += buf[k] == '\n';
        C_CHECK(lines == 1 && strstr(buf, "\"ok\":true"), "sauvegarde : une ligne réussie au journal");
        st_backup_loop_stop(l);
    }
    /* Clé publique illisible : la sauvegarde n'est pas annoncée comme lancée, la raison est donnée,
     * rien n'est lancé ni écrit. */
    char *bad[1] = {(char *)"age1pasunecle"};
    st_backup_config cb = {.dir = copies, .recipients = bad, .n_recipients = 1, .every_h = 24, .keep = 3};
    setenv("STATION_BACKUP_DELAY_S", "100000", 1);
    st_bk_loop *lb = b ? st_backup_loop_start(b, &cb, "essai", d, d, ex, 1) : nullptr;
    unsetenv("STATION_BACKUP_DELAY_S");
    if (lb) {
        ge_ds_free(&why);
        C_CHECK(st_backup_loop_now(lb, &why) == -1 && why.len && strstr(why.s, "clés") && !st_backup_loop_busy(lb),
                "sauvegarde : échec de démarrage visible");
        st_backup_loop_stop(lb);
    }
    ge_ds_free(&why);
    if (b) event_base_free(b);
    ge_ds_free(&pub);
    ge_ds_free(&e);
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", d);
    C_CHECK(system(cmd) == 0, "sauvegarde : dossier d'essai effacé");
}

/* Trou de flux et saut de l'heure murale (C seulement) : chrony remet à l'heure une Station partie
 * 69 min en retard (Raspberry Pi sans pile d'horloge, coupure de courant). */
static size_t gaps(const st_dg_track *t, const char **texte)
{
    size_t n = 0, g = 0;
    const st_dg_event *e = st_dg_track_events(t, &n);
    for (size_t k = 0; k < n; k++)
        if (!strcmp(e[k].kind, "gap")) {
            g++;
            *texte = e[k].text;
        }
    return g;
}

static bool pas(st_dg_track *t, bool mono_connue, int64_t mur, int64_t mono, int64_t trame_mur, int64_t trame_mono)
{
    st_input_status in = {.label = "tcp://127.0.0.1:1", .state = "receiving", .frames = 1, .has_last_frame_ms = true,
                          .last_frame_ms = trame_mur, .has_last_frame_mono = true, .last_frame_mono_ms = trame_mono};
    st_pipeline_status p = {.id = "toit", .has_active_input = true, .active_input = 0, .inputs = &in, .n_inputs = 1};
    return mono_connue ? st_dg_track_observe_mono(t, &p, mur, mono) : st_dg_track_observe(t, &p, mur);
}

static bool c_age_recepteur(int64_t saut, int64_t age, bool mono_pas, bool mono_trame,
                            const char *niveau, const char *texte)
{
    const int64_t mur = 1797600000000, mono = 100000;
    st_input_status in = {.label = "tcp://127.0.0.1:1", .state = "receiving", .bytes = 100, .frames = 2,
                          .has_last_frame_ms = true, .last_frame_ms = mur - age,
                          .has_last_frame_mono = mono_trame, .last_frame_mono_ms = mono - age};
    st_pipeline_status p = {.id = "toit", .has_active_input = true, .inputs = &in, .n_inputs = 1};
    st_dg_track *t = st_dg_track_new();
    st_dg_check *c = nullptr;
    size_t n = 0;
    bool ok = t && (mono_pas ? st_dg_track_observe_mono(t, &p, mur + saut, mono)
                             : st_dg_track_observe(t, &p, mur + saut)) &&
              st_dg_rx_evaluate(&p, t, mur + saut, nullptr, nullptr, nullptr, 0, nullptr, 0, &c, &n) &&
              n && !strcmp(c[0].key, "donnees") && !strcmp(c[0].level, niveau) && strstr(c[0].detail, texte);
    st_dg_checks_free(c, n);
    st_dg_track_free(t);
    return ok;
}

static void c_saut_horloge(void)
{
    const int64_t W = 1797600000000, M = 100000, J = 4140000;
    C_CHECK(c_age_recepteur(J, 500, true, true, "ok", "il y a 0 s"), "heure avancée, flux continu");
    C_CHECK(c_age_recepteur(-J, 1250, true, true, "ok", "il y a 1 s"), "heure reculée, âge positif");
    C_CHECK(c_age_recepteur(J, 30999, true, true, "ok", "il y a 30 s"), "seuil de silence strict");
    C_CHECK(c_age_recepteur(-J, 31000, true, true, "critical", "muet depuis 31 s"), "vrai silence malgré le recul");
    C_CHECK(c_age_recepteur(-J, -1500, true, true, "ok", "il y a 0 s"), "trame reçue pendant le bilan");
    C_CHECK(c_age_recepteur(J, 500, false, true, "critical", "muet depuis 4140 s"), "pas sans horloge monotone");
    C_CHECK(c_age_recepteur(J, 500, true, false, "critical", "muet depuis 4140 s"), "trame sans horloge monotone");
    st_input_status in = {.has_last_frame_ms = true, .last_frame_ms = W - 1250,
                          .has_last_frame_mono = true, .last_frame_mono_ms = M - 1250};
    C_CHECK(sd_age_trame_ms(&in, W - J, M) == 1250 && sd_age_trame_ms(&in, W + J, M) == 1250,
            "agents : âge en millisecondes conservé dans les deux sens");
    int64_t dernier = M;
    C_CHECK(!sd_bilan_du(M + 29999, false, &dernier) && dernier == M &&
                sd_bilan_du(M + 30000, false, &dernier) && dernier == M + 30000,
            "bilan périodique après 30 s monotones");
    C_CHECK(sd_bilan_du(M + 31000, true, &dernier) && !sd_bilan_du(M + 60000, false, &dernier) &&
                sd_bilan_du(M + 61000, false, &dernier),
            "bilan demandé tout de suite puis reprise de la cadence");
    const char *txt = "";
    for (int mono = 0; mono < 2; mono++) {
        /* Flux continu (une trame par seconde) ; l'heure saute entre la dernière trame et le pas. */
        st_dg_track *t = st_dg_track_new();
        bool ok = t && pas(t, mono, W, M, W - 500, M - 500) && pas(t, mono, W + 5000 + J, M + 5000, W + 4500, M + 4500) &&
                  pas(t, mono, W + 10000 + J, M + 10000, W + 9500 + J, M + 9500);
        if (mono)
            C_CHECK(ok && gaps(t, &txt) == 0, "flux continu, heure remise à l'heure : aucun trou (horloge monotone)");
        else
            C_CHECK(ok && gaps(t, &txt) == 1 && strstr(txt, "interrompu 4145 s"),
                    "heure murale seule (comme le Rust) : le saut fait un faux trou de 4145 s");
        st_dg_track_free(t);
        /* Vrai trou de 20 s, l'heure saute pendant le trou. */
        t = st_dg_track_new();
        ok = t && pas(t, mono, W, M, W - 500, M - 500) && pas(t, mono, W + 20000, M + 20000, W + 5000, M + 5000) &&
             pas(t, mono, W + 25000 + J, M + 25000, W + 24800 + J, M + 24800);
        if (mono)
            C_CHECK(ok && gaps(t, &txt) == 1 && strstr(txt, "interrompu 20 s"),
                    "vrai trou de 20 s pendant le saut : 20 s (horloge monotone)");
        else
            C_CHECK(ok && gaps(t, &txt) == 1 && strstr(txt, "interrompu 4160 s"),
                    "heure murale seule : 4160 s (saut compté)");
        st_dg_track_free(t);
    }
}

/* Deux sorties, dont la première désactivée. État et débit gardent leur rang dans les deux tableaux. */
static void c_caster_apres_sortie_desactivee(void)
{
    st_output sorties[] = {
        {.kind = ST_OUT_NTRIP, .enabled = false, .host = "inactif.invalid", .port = 2101},
        {.kind = ST_OUT_NTRIP, .enabled = true, .host = "actif.invalid", .port = 2102},
    };
    st_pipeline chaine = {.id = "toit", .enabled = true, .outputs = sorties, .n_outputs = 2};
    st_config cfg = {.pipelines = &chaine, .n_pipelines = 1};
    st_output_status etats[] = {
        {.name = "arrêt", .state = "disabled"},
        {.name = "actif", .state = "connected", .sessions = 3},
    };
    st_pipeline_status p = {.id = chaine.id, .outputs = etats, .n_outputs = 2};
    const char json[] = "{\"pipelines\":[{\"outputs\":[{\"bps\":0},{\"bps\":2500}]}]}";
    sj *mon = sj_parse(json, sizeof json - 1);
    st_dg_outview *v = nullptr;
    size_t n = 0;
    bool ok = mon && sd_output_views(&cfg, &p, 1, mon, &v, &n);
    C_CHECK(ok && n == 1 && !strcmp(v[0].host, "actif.invalid") && v[0].port == 2102,
            "diagnostic : seul le caster activé est retenu");
    C_CHECK(ok && n == 1 && !strcmp(v[0].name, "actif") && !strcmp(v[0].state, "connected") && v[0].sessions == 3,
            "diagnostic : le caster garde son nom, son état et ses sessions après une sortie désactivée");
    C_CHECK(ok && n == 1 && v[0].has_bps && v[0].bps == 2500,
            "diagnostic : le débit du caster reste celui de la seconde sortie");
    st_dg_outviews_free(v, n);
    sj_free(mon);
}

static double secondes(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Essai d'un caster muet pendant l'arrêt de la Station : la main est rendue aussitôt, pas après 5 s
 * (la même chose pendant la recherche du nom : station-reseau/banc/noms.py). */
static void c_probe_arret(void)
{
    st_muet m;
    st_muet_ouvrir(&m, 0);
    C_CHECK(m.ok, "diagnostic : caster muet simulé");
    int p[2];
    if (pipe(p) == 0) {
        st_dg_probe r;
        double t0 = secondes();
        bool ok = write(p[1], "x", 1) == 1 && st_dg_probe_run("c", "127.0.0.2", ntohs(m.a.sin_port), p[0], &r);
        C_CHECK(ok && !r.has_tcp && secondes() - t0 < 2.0, "diagnostic : arrêt pendant l'essai d'un caster muet");
        free(r.name), free(r.host), free(r.dns_error), free(r.tcp_error);
        close(p[0]);
        close(p[1]);
    }
    st_muet_fermer(&m);
}

void c_bk_aller_retour(void);
void c_bk_purge(void);

void c_agents_ecarts(void);
void c_agents_place(void);
void c_agents_ecart(void);
void run_c_specific(void)
{
    c_probe_arret();
    c_caster_apres_sortie_desactivee();
    c_saut_horloge();
    c_bk_aller_retour();
    c_bk_purge();
    c_backup_now();
    c_pilier();
    c_montages();
    c_system();
    c_agents_ecarts();
    c_agents_place();
    c_agents_ecart();
}
