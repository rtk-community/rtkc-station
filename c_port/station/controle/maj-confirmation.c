/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Une mise à jour n'est confirmée que si la base diffuse comme avant. Une base déjà muette, sans récepteur ou
 * à régler se met à jour aussi, depuis la page ou par le hub. Horloge simulée, lancé dans un dossier vide. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <event2/event.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "station/st_diffusion.h"
#include "station/st_manualupd.h"
#include "station/st_monitor_run.h"
#include "station/st_shared.h"
#include "station/st_system.h"
#include "station/st_update.h"
#include "station/st_vigie.h"
#include "../../station-majour/src/mj_hub.h"

#define S INT64_C(1000)
#define MAJ INT64_C(1798099320000) /* 2026-12-24T08:02:00Z, instant de la mise à jour */
#define JOUR (86400 * S)
#define VERSION_NEUVE "9.9.9"

static int echecs;
static int64_t heure = 1000 * S; /* horloge monotone simulée, ms */
static struct event *attendu;
static int64_t echeance;

int __real_clock_gettime(clockid_t id, struct timespec *t);
int __wrap_clock_gettime(clockid_t id, struct timespec *t);
int __wrap_clock_gettime(clockid_t id, struct timespec *t)
{
    if (id != CLOCK_MONOTONIC) return __real_clock_gettime(id, t);
    *t = (struct timespec){heure / S, heure % S * 1000000};
    return 0;
}

int __wrap_event_add(struct event *ev, const struct timeval *tv);
int __wrap_event_add(struct event *ev, const struct timeval *tv)
{
    attendu = ev;
    echeance = heure + (tv ? tv->tv_sec * S + tv->tv_usec / 1000 : 0);
    return 0;
}

/* Liaison au hub simulée : toujours « ok », rapports acceptés. Le téléchargement commence, puis échoue : l'offre
 * de l'essai n'a pas de programme. */
static bool telechargement;
static const sj *offre;
static int code;
const char *__wrap_mj_hub_state(st_hub_link *l);
const char *__wrap_mj_hub_state(st_hub_link *l) { return l ? "" : "ok"; }
bool __wrap_mj_hub_stopping(st_hub_link *l);
bool __wrap_mj_hub_stopping(st_hub_link *l) { return l != nullptr; }
const sj *__wrap_mj_hub_resource(st_hub_link *l, const char *nom);
const sj *__wrap_mj_hub_resource(st_hub_link *l, const char *nom) { return !l && strcmp(nom, "update") == 0 ? offre : nullptr; }
void __wrap_mj_hub_set_status(st_hub_link *l, bool recepteur, sj *v);
void __wrap_mj_hub_set_status(st_hub_link *l, bool recepteur, sj *v)
{
    const char *t;
    size_t n;
    if (!l && !recepteur && sj_as_str(sj_get(v, "state"), &t, &n)) telechargement = telechargement || (n == 11 && memcmp(t, "downloading", n) == 0);
    sj_free(v);
}
void __wrap_mj_hub_post_json(st_hub_link *l, const char *route, const sj *corps, mj_json_cb cb, void *ctx);
void __wrap_mj_hub_post_json(st_hub_link *l, const char *route, const sj *corps, mj_json_cb cb, void *ctx)
{
    (void)l;
    (void)route;
    (void)corps;
    cb(ctx, 202, nullptr, nullptr);
}
bool __wrap_st_upd_check_delivery(const sj *o, const char *cle, const char *ed, const char *arch, const char *v, ge_ds *e);
bool __wrap_st_upd_check_delivery(const sj *o, const char *cle, const char *ed, const char *arch, const char *v, ge_ds *e)
{
    (void)cle;
    (void)ed;
    (void)arch;
    (void)v;
    (void)e;
    return o != nullptr; /* la signature a ses propres essais */
}
void __wrap_st_sd_exit(struct event_base *b, const char *dir, int c, const char *cause);
void __wrap_st_sd_exit(struct event_base *b, const char *dir, int c, const char *cause)
{
    (void)b;
    (void)dir;
    (void)cause;
    code = c;
}

static void controle(bool ok, const char *nom)
{
    printf("%s %s\n", ok ? "ok   " : "ÉCHEC", nom);
    echecs += !ok;
}

static const char CONFIG[] = "version = 1\n[station]\nname = \"Essai\"\n[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\n"
                             "id = \"base\"\n[[pipeline.input]]\nkind = \"serial\"\ndevice = \"/dev/recepteur\"\nbaud = 115200\n"
                             "[[pipeline.output]]\nkind = \"tcp_server\"\nlisten = \"127.0.0.1:2\"\n";

typedef struct {
    char dir[64], pending[96];
    st_config cfg;
    st_shared *sh;
    st_output_status sorties[2];
} station;

static void ecrire(const char *f, const char *t)
{
    FILE *p = fopen(f, "w");
    if (!p || fputs(t, p) < 0 || fclose(p)) exit(2);
}

static void installer(station *s, const char *nom)
{
    *s = (station){0};
    snprintf(s->dir, sizeof s->dir, "%s", nom);
    snprintf(s->pending, sizeof s->pending, "%s/bin/pending.json", nom);
    char d[96];
    snprintf(d, sizeof d, "%s/bin", nom);
    if (mkdir(s->dir, 0700) || mkdir(d, 0700) || !st_config_parse(CONFIG, strlen(CONFIG), &s->cfg)) exit(2);
    s->sh = st_shared_new(&s->cfg, s->dir, ST_EDITION_STATION, MAJ);
    if (!s->sh) exit(2);
}

static void enlever(station *s)
{
    st_shared_free(s->sh);
    st_config_free(&s->cfg);
}

static const char OFFRE[] = "{\"update_id\":7,\"release\":{\"version\":\"" VERSION_NEUVE "\"},"
                            "\"not_before_utc\":\"2020-01-01T00:00:00Z\",\"not_after_utc\":\"2100-01-01T00:00:00Z\"}";

/* Ce que donne le récepteur, et l'état de la sortie. */
typedef struct {
    const char *entree, *sortie;
    bool mesures;
} marche;

static void etat(station *s, marche m)
{
    st_pipeline_status *p = st_shared_pipeline_mut(s->sh, 0);
    st_input_status *i = st_shared_input_mut(s->sh, 0, 0);
    i->state = m.entree;
    st_shared_output_mut(s->sh, 0, 0)->state = m.sortie;
    if (p->outputs == s->sorties) s->sorties[0].state = m.sortie;
    if (strcmp(m.entree, "receiving") == 0) {
        i->has_last_frame_ms = i->has_last_frame_mono = true;
        i->last_frame_ms = MAJ + heure;
        i->last_frame_mono_ms = heure;
    }
    if (!m.mesures) return;
    p->has_last_obs_mono = true;
    p->last_obs_mono_ms = heure;
}

static void oublier(station *s) /* relance du programme */
{
    st_pipeline_status *p = st_shared_pipeline_mut(s->sh, 0);
    st_input_status *i = st_shared_input_mut(s->sh, 0, 0);
    p->has_last_obs_mono = i->has_last_frame_ms = i->has_last_frame_mono = false;
}

static void relever(st_mon_state *m, station *s)
{
    size_t n;
    const st_pipeline_status *ps = st_shared_pipelines(s->sh, &n);
    st_mon_tick(m, ps, n, MAJ, s->dir, MAJ + heure, (uint64_t)heure * 1000000u, nullptr, 0);
}

static st_mon_state *surveiller(const station *s)
{
    st_mon_state *m = st_mon_state_new();
    if (!m || !st_mon_service_dir(m, s->dir)) exit(2);
    return m;
}

/* `secondes` de marche avant la mise à jour, avec une version qui retient l'état des chaînes. */
static void avant(station *s, marche m, int secondes)
{
    st_mon_state *mon = surveiller(s);
    for (int k = 0; k < secondes; k += 10, heure += 10 * S) {
        etat(s, m);
        relever(mon, s);
    }
    st_mon_state_free(mon);
}

/* Relevé de la page laissé par une version qui ne retient pas cet état. */
static void releve(station *s, int64_t t, const char *valeurs)
{
    char l[256];
    snprintf(l, sizeof l, "{\"t\":%lld,\"chain\":\"base\",%s}\n", (long long)t, valeurs);
    if (!st_histo_append(s->dir, ST_VIGIE_24H, l, strlen(l), 1 << 20)) exit(2);
}

/* Fichiers de `dir` écrits à l'instant `t`. */
static void dater(const char *dir, int64_t t)
{
    DIR *d = opendir(dir);
    if (!d) exit(2);
    const struct timespec h[2] = {{t / S, 0}, {t / S, 0}};
    for (struct dirent *e; (e = readdir(d));)
        if (e->d_name[0] != '.' && utimensat(dirfd(d), e->d_name, h, AT_SYMLINK_NOFOLLOW) != 0) exit(2);
    closedir(d);
}

static void sortie(void *arg, int c, const char *cause)
{
    (void)arg;
    (void)cause;
    code = c;
}

/* Nouvelle version lancée : secondes avant la confirmation, ou -secondes avant l'arrêt pour retour arrière.
 * `par_hub` : mise à jour ordonnée par le hub, sinon envoyée depuis la page. */
static int lancee(station *s, marche m, bool par_hub, int64_t posee)
{
    if (access(s->pending, F_OK) != 0) {
        char t[400], sha[65] = "", jour[40];
        time_t h = (time_t)(posee / S);
        struct tm tm;
        if (!gmtime_r(&h, &tm) || !strftime(jour, sizeof jour, "%Y-%m-%dT%H:%M:%SZ", &tm) || !st_upd_self_sha256(sha)) exit(2);
        snprintf(t, sizeof t, "{\"update_id\": %d, \"origin\": \"%s\", \"version\": \"" VERSION_NEUVE
                 "\", \"attempts\": 1, \"confirm_within_s\": 300, \"sha256\": \"%s\", \"applied_at_utc\": \"%s\"}",
                 par_hub ? 5 : 0, par_hub ? "hub" : "manual", sha, jour);
        ecrire(s->pending, t);
    }
    oublier(s);
    heure += 5 * S;
    int64_t debut = heure;
    struct event_base *b = event_base_new();
    if (!b) exit(2);
    code = 0;
    attendu = nullptr;
    st_mu_confirm *c = nullptr;
    st_upd_run *h = nullptr;
    if (par_hub) h = st_upd_run_start(nullptr, b, s->dir, s->dir, s->sh, false, 0, "cle");
    else c = st_mu_confirm_start(b, s->sh, s->dir, s->dir, st_upd_read_json(s->pending), sortie, nullptr);
    if (!c && !h) exit(2);
    st_mon_state *mon = surveiller(s);
    int r = 0;
    while (!r && attendu) {
        for (; heure < echeance; heure += S) etat(s, m);
        relever(mon, s);
        struct event *e = attendu;
        attendu = nullptr;
        event_active(e, EV_TIMEOUT, 1);
        event_base_loop(b, EVLOOP_NONBLOCK);
        if (code) r = -(int)((heure - debut) / S);
        else if (access(s->pending, F_OK) != 0) r = (int)((heure - debut) / S);
    }
    st_mon_state_free(mon);
    st_mu_confirm_free(c);
    st_upd_run_free(h);
    event_base_free(b);
    return r;
}

static int neuve(station *s, marche m) { return lancee(s, m, false, MAJ); }

/* Offre du hub reçue par une Station en marche depuis dix minutes : le téléchargement commence-t-il ? */
static bool offerte(const char *nom, marche av)
{
    station s;
    installer(&s, nom);
    avant(&s, av, 600);
    offre = sj_parse(OFFRE, strlen(OFFRE));
    struct event_base *b = event_base_new();
    if (!b || !offre) exit(2);
    telechargement = false;
    st_upd_run *h = st_upd_run_start(nullptr, b, s.dir, s.dir, s.sh, false, 300, "cle");
    if (!h) exit(2);
    for (int k = 0; k < 40 && attendu && !telechargement; k++) {
        for (; heure < echeance; heure += S) etat(&s, av);
        struct event *e = attendu;
        attendu = nullptr;
        event_active(e, EV_TIMEOUT, 1);
        event_base_loop(b, EVLOOP_NONBLOCK);
    }
    st_upd_run_free(h);
    event_base_free(b);
    sj_free((sj *)offre);
    offre = nullptr;
    enlever(&s);
    return telechargement;
}

static const marche DIFFUSE = {"receiving", "listening", true}, POSITION = {"receiving", "listening", false},
                    MUET = {"silent", "listening", false}, MUET_SANS_CLIENT = {"silent", "waiting_data", false},
                    ABSENT = {"absent", "listening", false}, SANS_SORTIE = {"receiving", "retry", true},
                    COUPEE = {"disabled", "disabled", false};

static int essayer(const char *nom, marche av, marche ap, bool par_hub)
{
    station s;
    installer(&s, nom);
    avant(&s, av, 120);
    int r = lancee(&s, ap, par_hub, MAJ);
    if (r < 0) { /* le lanceur relance la même version avant de revenir : même verdict */
        int r2 = lancee(&s, ap, par_hub, MAJ);
        if (r2 >= 0) r = 0;
    }
    enlever(&s);
    return r;
}

static int cas(const char *nom, marche av, marche ap) { return essayer(nom, av, ap, false); }
static int hub(const char *nom, marche av, marche ap) { return essayer(nom, av, ap, true); }

static int releves(const char *nom, const char *valeurs, marche ap, bool par_hub)
{
    station s;
    installer(&s, nom);
    releve(&s, MAJ - 420 * S, "\"up_pct\":100,\"out_bps\":300,\"sats\":20,\"cn0\":40");
    if (valeurs) releve(&s, MAJ - 120 * S, valeurs);
    releve(&s, MAJ + 180 * S, "\"up_pct\":0,\"out_bps\":0,\"sats\":null,\"cn0\":null");
    int r = lancee(&s, ap, par_hub, MAJ);
    enlever(&s);
    return r;
}

static int ancienne(const char *nom, const char *valeurs, marche ap) { return releves(nom, valeurs, ap, false); }

/* Une version qui retient l'état a tourné, puis une version qui ne le tient pas à jour, et ses relevés disent
 * `valeurs` un jour plus tard, juste avant une nouvelle mise à jour. */
static int le_lendemain(const char *nom, marche retenue, const char *valeurs, marche ap, bool par_hub)
{
    station s;
    installer(&s, nom);
    avant(&s, DIFFUSE, 600);
    if (retenue.mesures) {
        if (neuve(&s, MUET) >= 0 || unlink(s.pending) != 0) return 0; /* revenue à l'ancienne version */
    } else {
        avant(&s, retenue, 600);
    }
    char d[96];
    snprintf(d, sizeof d, "%s/" ST_MON_SERVICE_DIR, nom);
    dater(d, MAJ);
    releve(&s, MAJ + JOUR - 120 * S, valeurs);
    int r = lancee(&s, ap, par_hub, MAJ + JOUR);
    if (r < 0 && lancee(&s, ap, par_hub, MAJ + JOUR) >= 0) r = 0; /* relance par le lanceur : même verdict */
    enlever(&s);
    return r;
}

static void casters(bool par_hub, bool historique, const char *autre, const char *panne, bool deja)
{
    static int numero;
    char dir[40], bilan[200];
    snprintf(dir, sizeof dir, "caster-%d", ++numero);
    station s;
    installer(&s, dir);
    st_pipeline_status *p = st_shared_pipeline_mut(s.sh, 0);
    const st_output_status *origine = p->outputs;
    s.sorties[0] = (st_output_status){.kind = "ntrip", .label = "A"};
    s.sorties[1] = (st_output_status){.kind = autre, .label = "B", .state =
        !strcmp(autre, "rinex") ? "writing" : !strcmp(autre, "tcp_server") ? "listening" : "connected"};
    p->outputs = s.sorties;
    p->n_outputs = *autre ? 2 : 1;
    avant(&s, (marche){"receiving", deja ? panne : "connected", true}, 120);
    if (historique) releve(&s, MAJ - 120 * S, "\"up_pct\":100,\"out_bps\":300,\"sats\":20");
    marche ap = {"receiving", panne, true};
    int r = lancee(&s, ap, par_hub, MAJ);
    bool garder = deja || !strcmp(panne, "connected");
    snprintf(bilan, sizeof bilan, "%s, %s relevé, NTRIP %s %s + %s, %d s : %s", par_hub ? "hub" : "page",
             historique ? "avec" : "sans", deja ? "déjà" : "puis", panne, *autre ? autre : "rien", r,
             garder ? "confirmation" : "retour, même après relance");
    controle(garder ? r > 0 && r <= 60 : r < -300 && lancee(&s, ap, par_hub, MAJ) < -300, bilan);
    p->outputs = origine;
    p->n_outputs = 1;
    enlever(&s);
}

static void sans_envoi(bool par_hub, const char *nom, const char *genre, marche etat_initial)
{
    station s;
    installer(&s, nom);
    st_shared_output_mut(s.sh, 0, 0)->kind = genre;
    avant(&s, etat_initial, 120);
    int r = lancee(&s, etat_initial, par_hub, MAJ);
    controle(r > 0 && r <= 240, nom);
    enlever(&s);
}

int main(void)
{
    const marche fichier = {"receiving", "writing", true}, absent = {"absent", "retry", false};
    sans_envoi(false, "page-rinex-seul", "rinex", fichier);
    sans_envoi(true, "hub-rinex-seul", "rinex", fichier);
    sans_envoi(false, "page-ntrip-sans-recepteur", "ntrip", absent);
    sans_envoi(true, "hub-ntrip-sans-recepteur", "ntrip", absent);
    sans_envoi(false, "page-ntrip-deja-muet", "ntrip", MUET_SANS_CLIENT);
    sans_envoi(true, "hub-ntrip-deja-muet", "ntrip", MUET_SANS_CLIENT);
    const char *autres[] = {"", "rinex", "tcp_server", "ntrip"};
    for (int h = 0; h <= 1; h++)
        for (int r = 0; r <= 1; r++)
            for (size_t j = 0; j < sizeof autres / sizeof *autres; j++) {
                casters(h, r, autres[j], "retry", false);
                casters(h, r, autres[j], "auth_refused", false);
                casters(h, r, autres[j], "retry", true);
                casters(h, r, autres[j], "connected", false);
            }
    controle(cas("suite", DIFFUSE, DIFFUSE) == 60, "la base diffuse comme avant : confirmée après une minute");
    controle(cas("muet", DIFFUSE, MUET) < -300, "récepteur muet depuis la mise à jour : retour à l'ancienne version");
    controle(cas("position", DIFFUSE, POSITION) < -300, "plus de mesures depuis la mise à jour : retour à l'ancienne version");
    controle(cas("absent", DIFFUSE, ABSENT) < -300, "récepteur perdu depuis la mise à jour : retour à l'ancienne version");
    controle(cas("deja", MUET, MUET_SANS_CLIENT) == 240, "récepteur jamais entendu avant : confirmée");
    controle(cas("sans", ABSENT, ABSENT) == 60, "sans récepteur : confirmée");
    controle(cas("regler", POSITION, POSITION) == 60, "récepteur à régler : confirmée");
    controle(cas("coupee", COUPEE, COUPEE) == 60, "chaîne coupée dans les réglages : confirmée");
    {
        station s;
        installer(&s, "panne");
        avant(&s, DIFFUSE, 120);
        avant(&s, MUET, 120);
        controle(neuve(&s, MUET_SANS_CLIENT) == 240, "récepteur en panne avant la mise à jour : confirmée");
        avant(&s, DIFFUSE, 60);
        controle(neuve(&s, MUET) < -300, "récepteur réparé, puis muet à la mise à jour suivante : retour");
        enlever(&s);
    }
    {
        station s;
        installer(&s, "neuve");
        controle(neuve(&s, MUET_SANS_CLIENT) < -300 && unlink(s.pending) == 0, "rien de connu et rien ne marche : retour");
        controle(neuve(&s, MUET) == 240, "rien de connu, sortie reliée : confirmée après quatre minutes");
        enlever(&s);
    }
#define BON "\"up_pct\":100,\"out_bps\":300,\"sats\":20,\"cn0\":40"
#define BAS "\"up_pct\":100,\"out_bps\":0,\"sats\":20,\"cn0\":40"
#define RIEN "\"up_pct\":0,\"out_bps\":0,\"sats\":null,\"cn0\":null"
    controle(ancienne("a-suite", BON, DIFFUSE) == 60, "depuis une version plus ancienne, base qui diffuse : confirmée");
    controle(ancienne("a-muet", BON, MUET) < -300, "depuis une version plus ancienne, base devenue muette : retour");
    controle(ancienne("a-deja", RIEN, MUET_SANS_CLIENT) == 240, "depuis une version plus ancienne, base déjà muette : confirmée");
    controle(ancienne("a-sortie", BON, SANS_SORTIE) < -300, "envoi perdu depuis la mise à jour : retour");
    controle(ancienne("a-caster", BAS, SANS_SORTIE) == 60, "caster déjà injoignable avant : confirmée");
    controle(le_lendemain("l-muette", DIFFUSE, RIEN, MUET_SANS_CLIENT, false) == 240,
             "retour à une version plus ancienne, base muette depuis : la mise à jour suivante est confirmée");
    controle(le_lendemain("l-reparee", MUET, BON, MUET, false) < -300,
             "base réparée sous une version plus ancienne, puis muette à la mise à jour : retour");
    controle(le_lendemain("l-suite", DIFFUSE, BON, MUET, false) < -300,
             "retour à une version plus ancienne, base qui diffuse, puis muette à la mise à jour : retour");
    controle(le_lendemain("l-signal", DIFFUSE, "\"up_pct\":100,\"out_bps\":300,\"sats\":null,\"cn0\":null", MUET, false) < -300,
             "base qui diffuse sans donner la force du signal, puis muette à la mise à jour : retour");

    const marche sans_recepteur = {"absent", "waiting_data", false};
    int r = hub("h-suite", DIFFUSE, DIFFUSE);
    controle(r > 0 && r <= 60, "par le hub, la base diffuse comme avant : confirmée");
    r = hub("h-sans", sans_recepteur, sans_recepteur);
    controle(r > 0 && r <= 60, "par le hub, sans récepteur : confirmée");
    r = hub("h-deja", MUET_SANS_CLIENT, MUET_SANS_CLIENT);
    controle(r > 0 && r <= 60, "par le hub, récepteur déjà muet : confirmée");
    r = hub("h-coupee", COUPEE, COUPEE);
    controle(r > 0 && r <= 60, "par le hub, chaîne coupée dans les réglages : confirmée");
    controle(hub("h-muet", DIFFUSE, MUET) < -300, "par le hub, récepteur muet depuis la mise à jour : retour");
    controle(hub("h-absent", DIFFUSE, sans_recepteur) < -300, "par le hub, récepteur perdu depuis la mise à jour : retour");
    controle(hub("h-envoi", DIFFUSE, SANS_SORTIE) < -300, "par le hub, envoi d'avant inconnu et aucune sortie reliée : retour");
    r = releves("h-caster", BAS, SANS_SORTIE, true);
    controle(r > 0 && r <= 60, "par le hub, caster déjà injoignable avant : confirmée");
    controle(releves("h-sortie", BON, SANS_SORTIE, true) < -300, "par le hub, envoi perdu depuis la mise à jour : retour");
    r = le_lendemain("h-lendemain", DIFFUSE, RIEN, MUET_SANS_CLIENT, true);
    controle(r > 0 && r <= 60, "par le hub, base muette sous une version plus ancienne : confirmée");
    {
        station s;
        installer(&s, "h-neuve");
        controle(lancee(&s, sans_recepteur, true, MAJ) < -300, "par le hub, rien de connu et rien ne marche : retour");
        enlever(&s);
    }
    controle(offerte("o-diffuse", DIFFUSE), "offre du hub, base qui diffuse : installée");
    controle(offerte("o-sans", sans_recepteur), "offre du hub, sans récepteur : installée");
    controle(offerte("o-muet", MUET_SANS_CLIENT), "offre du hub, récepteur jamais entendu : installée");
    controle(offerte("o-coupee", COUPEE), "offre du hub, chaîne coupée dans les réglages : installée");
    controle(!offerte("o-sortie", SANS_SORTIE), "offre du hub, sortie pas encore reliée : attend");
    st_log_clear();
    printf("confirmation des mises à jour : %d échec(s)\n", echecs);
    return echecs ? 1 : 0;
}
