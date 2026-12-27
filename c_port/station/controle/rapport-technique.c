/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Requêtes en mémoire dans un dossier jetable. Aucun port, aucun service. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_api.h"
#include "station/st_monitor_run.h"
#include "station/st_shared.h"
#include "station/st_version.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const st_req lecture = {.method = "GET", .path = "/api/system/technical-report",
                               .peer_ip = "127.0.0.1", .body = ""};

/* Aucun capteur lu. Seul l'hôte du dernier relevé est remplacé pendant l'essai des mesures. */
static const st_mon_host *simule;
extern typeof(st_mon_view) __real_st_mon_view;
void __wrap_st_mon_view(const st_mon_state *s, const st_mon_host **h, const st_mon_pipe **p, size_t *n,
                        const st_mon_alerts **a)
{
    __real_st_mon_view(s, h, p, n, a);
    if (simule) *h = simule;
}

static void mesures(st_api *api)
{
    st_mon_host h = {.model = "Raspberry Pi TEMOIN", .temp_c = {true, 45}, .mem_used_pct = {true, 36},
                     .disk_used_pct = {true, 52}, .has_clock_synced = true, .clock_synced = true,
                     .has_throttled = true, .power_measured = true};
    simule = &h;
    const uint32_t bits[] = {0, 0x1, 0x2, 0x4, 0x8, 0xf, 0xf0000};
    st_resp r;
    for (size_t i = 0; i < sizeof bits / sizeof *bits; ++i) {
        h.throttled = bits[i];
        st_api_handle(api, &lecture, &r);
        const char *s = r.body.s;
        assert(r.status == 200 && s && !strstr(s, "TEMOIN"));
        assert(strstr(s, "[RIEN VU] disque\n"));
        assert(strstr(s, "[RIEN VU] horloge\n"));
        assert(strstr(s, bits[i] & 15 ? "[GRAVE] machine\n" : "[RIEN VU] machine\n"));
        assert(strstr(s, bits[i] & 1 ? "Sous-tension : oui\n" : "Sous-tension : non\n"));
        assert(strstr(s, bits[i] & 6 ? "Processeur bridé : oui\n" : "Processeur bridé : non\n"));
        assert(strstr(s, bits[i] & 8 ? "Limite thermique atteinte : oui\n" : "Limite thermique atteinte : non\n"));
        st_resp_free(&r);
    }
    h.clock_synced = false;
    h.disk_used_pct.v = 80;
    h.has_throttled = false;
    const char *alarmes[] = {"under_voltage"};
    h.power = alarmes;
    h.n_power = 1;
    st_api_handle(api, &lecture, &r);
    assert(r.status == 200 && strstr(r.body.s, "[À SURVEILLER] disque\n") && strstr(r.body.s, "[À SURVEILLER] horloge\n"));
    assert(strstr(r.body.s, "[GRAVE] machine\n") && strstr(r.body.s, "Sous-tension : oui\n"));
    assert(strstr(r.body.s, "Limite thermique atteinte : inconnu\n"));
    st_resp_free(&r);
    h.disk_used_pct.v = 90;
    h.has_clock_synced = false;
    st_api_handle(api, &lecture, &r);
    assert(r.status == 200 && strstr(r.body.s, "[GRAVE] disque\n") && strstr(r.body.s, "[NON MESURÉ] horloge\n"));
    st_resp_free(&r);
    simule = nullptr;
}

static bool entete(const st_resp *r, const char *nom, const char *valeur)
{
    for (size_t i = 0; i < r->nh; ++i)
        if (!strcmp(r->h[i].name, nom) && !strcmp(r->h[i].value, valeur)) return true;
    return false;
}

static void contenu(const st_resp *r, bool equipe)
{
    assert(r->status == 200);
    assert(entete(r, "content-type", "text/plain; charset=utf-8"));
    assert(entete(r, "cache-control", "no-store"));
    const char *s = r->body.s;
    assert(s && r->body.len <= 65536 && strlen(s) == r->body.len && ge_utf8_valid(s, r->body.len));
    const char debut[] = "RAPPORT TECHNIQUE RTKC\nformat : 1\nproduit : station\nversion : " ST_VERSION
                         "\nétabli le : ";
    const char fin[] = "\nFIN DU RAPPORT\n";
    assert(!strncmp(s, debut, sizeof debut - 1) && strstr(s, "\npériode lue : "));
    assert(r->body.len >= sizeof fin - 1 && !strcmp(s + r->body.len - (sizeof fin - 1), fin));
    /* Avant le premier relevé, ne pas prêter de mesures à la machine. */
    assert(strstr(s, "\nTempérature (°C) : inconnu\n"));
    assert(strstr(s, "\nProcesseur bridé : inconnu\n"));
    assert(strstr(s, "\nSous-tension : inconnu\n"));
    assert(strstr(s, "\nLimite thermique atteinte : inconnu\n"));
    assert(strstr(s, "[NON MESURÉ] disque\n") && strstr(s, "[NON MESURÉ] horloge\n"));
    assert(strstr(s, "\nMémoire utilisée (%) : inconnu\n"));
    assert(strstr(s, "\nEspace utilisé (%) : inconnu\n"));
    assert(strstr(s, "\nSynchronisation à la dernière mesure : inconnu\n"));
    size_t largeur = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        assert(*p == '\n' || *p >= 32);
        if (*p == '\n') largeur = 0;
        else if ((*p & 0xc0) != 0x80) ++largeur;
        assert(largeur <= 110);
    }
    const char *titres[] = {"Signes", "Machine", "Mémoire des programmes", "Retards", "Reconnexions",
                            "Redémarrages", "Essais internes", "Files et tâches", "Disque et sauvegardes",
                            "Horloge", "Erreurs comptées", "Ce que ce fichier ne dit pas"};
    const char *suite = s;
    for (size_t i = 0; i < sizeof titres / sizeof *titres; ++i) {
        char titre[90];
        snprintf(titre, sizeof titre, "\n== %s ==\n", titres[i]);
        suite = strstr(suite, titre);
        assert(suite);
        ++suite;
    }
    const char *interdits[] = {"TEMOIN", "192.0.2.77", "2001:db8", "127.0.0.1", "fictif.invalid",
                               "48.876543", "48,876543", "789543", "683514", "987654321", "@", "://"};
    for (size_t i = 0; i < sizeof interdits / sizeof *interdits; ++i) assert(!strstr(s, interdits[i]));
    assert(strstr(s, equipe ? "Entrées de réception : 1\n" : "Entrées de réception : 0\n"));
    if (equipe) {
        assert(strstr(s, "Erreurs CRC : 23\n"));
        assert(strstr(s, "Trames perdues en sortie : 19\n"));
        assert(strstr(s, "[À SURVEILLER] reconnexions"));
    }
}

/* La seconde demande arrive pendant la copie de l'état, avant la fin de la première. */
typedef struct { st_api *api; bool vu; } simultane;
static void seconde(void *arg)
{
    simultane *s = arg;
    if (s->vu) return;
    s->vu = true;
    st_resp r;
    st_api_handle(s->api, &lecture, &r);
    assert(r.status == 409 && r.body.s && strstr(r.body.s, "report_busy"));
    st_resp_free(&r);
}

static void essai(struct event_base *base, const char *dossier, const char *chemin, bool equipe)
{
    /* Les textes viennent de toutes les familles de données que la page peut afficher. */
    const char *toml = equipe ?
        "version=1\n[station]\nname='TEMOIN_BASE'\ntagline='TEMOIN_LEGENDE'\n"
        "update_signing_key='TEMOIN_CLE_MAJ'\n"
        "[[hub]]\nurl='https://fictif.invalid/TEMOIN_HUB'\ntoken_file='TEMOIN_JETON_HUB'\n"
        "pipeline='TEMOIN_CANAL'\nupdate_signing_key='TEMOIN_CLE_HUB'\n"
        "[notify]\nntfy='https://fictif.invalid/TEMOIN_NTFY'\nntfy_token_file='TEMOIN_JETON'\n"
        "webhook='https://fictif.invalid/TEMOIN_WEBHOOK'\nemail_to='TEMOIN_MAIL@fictif.invalid'\n"
        "email_user='TEMOIN_SMTP'\nemail_password_file='TEMOIN_MDP'\ntelegram_chat_id='987654321'\n"
        "[[pipeline]]\nid='TEMOIN_CANAL'\n[[pipeline.input]]\nkind='ntrip'\nhost='192.0.2.77'\n"
        "mountpoint='TEMOIN_POINT'\nuser='TEMOIN_ENTREE'\npassword_file='TEMOIN_MDP_ENTREE'\n"
        "[[pipeline.output]]\nkind='ntrip'\nhost='fictif.invalid'\nmountpoint='TEMOIN_SORTIE'\n"
        "name='TEMOIN_CASTER'\nuser='TEMOIN_UTILISATEUR'\npassword_file='TEMOIN_MDP_SORTIE'\n"
        : "version=1\n[station]\nauto_receivers=true\n";
    st_config cfg;
    assert(st_config_parse(toml, strlen(toml), &cfg));
    if (equipe) {
        assert(cfg.has_notify && cfg.notify.ntfy && cfg.notify.email_to && cfg.notify.ntfy_token_file);
        assert(cfg.update_signing_key && cfg.n_hub == 1 && cfg.hub[0].update_signing_key);
        assert(cfg.n_pipelines == 1 && cfg.pipelines[0].n_inputs == 1 && cfg.pipelines[0].n_outputs == 1);
        const char *fichiers[] = {cfg.hub[0].token_file, cfg.notify.ntfy_token_file, cfg.notify.email_password_file,
                                  cfg.pipelines[0].inputs[0].secret.password_file,
                                  cfg.pipelines[0].outputs[0].secret.password_file};
        for (size_t i = 0; i < sizeof fichiers / sizeof *fichiers; ++i) {
            assert(fichiers[i] && !strncmp(fichiers[i], "TEMOIN_", 7));
            FILE *f = fopen(fichiers[i], "wx");
            assert(f && fprintf(f, "TEMOIN_VALEUR_%zu\n", i) > 0 && !fclose(f));
        }
        cfg.pipelines[0].has_station = true;
        cfg.pipelines[0].station.has_llh = true;
        cfg.pipelines[0].station.llh[0] = 48.876543;
        cfg.pipelines[0].station.llh[1] = 2.789543;
        cfg.pipelines[0].station.llh[2] = 683514;
    }
    st_shared *partage = st_shared_new(&cfg, dossier, ST_EDITION_STATION, (int64_t)time(nullptr) * 1000 - 7200000);
    assert(partage);
    st_api *api = st_api_new(base, &cfg, chemin, ST_EDITION_STATION, partage);
    assert(api);
    if (equipe) {
        st_pipeline_status *p = st_shared_pipeline_mut(partage, 0);
        st_input_status *in = st_shared_input_mut(partage, 0, 0);
        st_output_status *out = st_shared_output_mut(partage, 0, 0);
        assert(p && in && out);
        p->announced = (st_rcv_announced){.has = true, .receiver = "TEMOIN_MATERIEL",
                                          .receiver_serial = "TEMOIN_SERIE", .firmware = "TEMOIN_VERSION"};
        p->sky_position = "TEMOIN_POSITION";
        in->last_error = "TEMOIN_ERREUR 2001:db8::17";
        in->connections = 14;
        in->crc_errors = 23;
        out->last_error = "TEMOIN_CLE TEMOIN_JETON";
        out->lagged_frames = 19;
    }
    st_resp r;
    st_api_handle(api, &lecture, &r);
    contenu(&r, equipe);
    st_resp_free(&r);
    st_req distant = lecture;
    distant.tunnel = true;
    st_api_handle(api, &distant, &r);
    assert(r.status == 401 && !strstr(r.body.s, "RAPPORT TECHNIQUE"));
    st_resp_free(&r);
    simultane s = {.api = api};
    st_shared_set_sync(partage, seconde, &s);
    st_api_handle(api, &lecture, &r);
    assert(s.vu);
    contenu(&r, equipe);
    st_resp_free(&r);
    st_shared_set_sync(partage, nullptr, nullptr);
    st_api_handle(api, &lecture, &r);
    contenu(&r, equipe);
    st_resp_free(&r);
    mesures(api);
    st_api_free(api);
    st_shared_free(partage);
    st_config_free(&cfg);
}

int main(void)
{
    char dossier[PATH_MAX], chemin[PATH_MAX];
    assert(getcwd(dossier, sizeof dossier));
    int n = snprintf(chemin, sizeof chemin, "%s/station.toml", dossier);
    assert(n > 0 && (size_t)n < sizeof chemin);
    struct event_base *base = event_base_new();
    assert(base);
    essai(base, dossier, chemin, false);
    essai(base, dossier, chemin, true);
    event_base_free(base);
    puts("Rapport technique sans et avec récepteur, confidentialité, droits et génération exclusive vérifiés");
    return 0;
}
