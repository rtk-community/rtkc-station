/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* GET /api/system/technical-report. Seuls des compteurs et des mesures déjà en mémoire
 * franchissent la limite du rapport. Ne jamais sérialiser la configuration ou le journal. */
#include "rapport_technique.h"
#include "station/st_version.h"
#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>

typedef struct {
    size_t entrees, sorties, erreurs_entree, erreurs_sortie;
    uint64_t connexions, sessions, crc, pertes, trames, bascules;
    int64_t retard;
} bilan_flux;

static uint64_t rapport_somme(uint64_t a, uint64_t b)
{
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

static bilan_flux rapport_flux(st_shared *partage)
{
    bilan_flux b = {.retard = -1};
    size_t n;
    const st_pipeline_status *p = st_shared_pipelines(partage, &n);
    for (size_t i = 0; i < n; ++i) {
        b.entrees += p[i].n_inputs;
        b.sorties += p[i].n_outputs;
        b.bascules = rapport_somme(b.bascules, p[i].switches);
        if (p[i].obs.has_latency_ms && p[i].obs.latency_ms > b.retard)
            b.retard = p[i].obs.latency_ms;
        for (size_t j = 0; j < p[i].n_inputs; ++j) {
            const st_input_status *e = &p[i].inputs[j];
            if (e->connections > b.connexions) b.connexions = e->connections;
            b.trames = rapport_somme(b.trames, e->frames);
            b.crc = rapport_somme(b.crc, e->crc_errors);
            if (e->last_error) ++b.erreurs_entree;
        }
        for (size_t j = 0; j < p[i].n_outputs; ++j) {
            const st_output_status *s = &p[i].outputs[j];
            b.sessions = rapport_somme(b.sessions, s->sessions);
            b.pertes = rapport_somme(b.pertes, s->lagged_frames);
            if (s->last_error) ++b.erreurs_sortie;
        }
    }
    return b;
}

static double rapport_mesure(st_of32 x, double limite)
{
    return x.has && x.v >= 0 && x.v <= limite ? x.v : NAN;
}

static void rapport_ecrire(FILE *f, st_api *a)
{
    bilan_flux b = rapport_flux(a->shared);
    const st_mon_host *h;
    const st_mon_pipe *canaux;
    const st_mon_alerts *alertes;
    size_t n;
    st_mon_view(a->mon, &h, &canaux, &n, &alertes);
    static const st_mon_host sans_releve = {0};
    if (!h) h = &sans_releve;
    const int64_t fin = st_now_ms(), debut = st_shared_started_ms(a->shared);
    const double duree = debut > 0 && debut <= fin ? (double)(fin - debut) / 1000 : NAN;
    const double temp = rapport_mesure(h->temp_c, 150);
    const double mem = rapport_mesure(h->mem_used_pct, 100);
    const double disque = rapport_mesure(h->disk_used_pct, 100);
    /* Les bits hauts décrivent des événements passés. La surveillance peut aussi
     * relever une sous-tension par le capteur d'alimentation sans mot de bridage. */
    const uint32_t actuel = h->has_throttled ? h->throttled & 0x0fu : 0;
    const bool bride = (actuel & 0x06u) != 0, limite = (actuel & 0x08u) != 0;
    bool sous_tension = (actuel & 0x01u) != 0;
    for (size_t i = 0; i < h->n_power && !sous_tension; ++i)
        sous_tension = !strcmp(h->power[i], "under_voltage");
    rt_niveau machine = rt_seuil(temp, 70, 80), ram = rt_seuil(mem, 80, 92);
    if (ram > machine) machine = ram;
    if (bride || limite || sous_tension) machine = RT_GRAVE;
    if (machine == RT_RAS && (!isfinite(mem) || !isfinite(temp) || !h->has_throttled)) machine = RT_COURT;
    /* Les compteurs repartent de zéro avec le processus. Après 24 h on ne peut plus
     * attribuer dix connexions à la dernière journée sans connaître leurs dates. */
    rt_niveau connexions = b.entrees ? RT_COURT : RT_ABSENT;
    if (duree <= 86400 && b.connexions >= 10) connexions = RT_VEILLE;

    rt_debut(f, true, ST_VERSION, (time_t)(fin / 1000));
    rt_texte(f, "dernières mesures et compteurs depuis le lancement de la Station (");
    rt_duree(f, duree);
    rt_texte(f, ")\n");
    rt_section(f, RT_SIGNES);
    rt_signe_ecrire(f, RT_RAM, h->station_rss_mb.has ? RT_COURT : RT_ABSENT);
    rt_signe_ecrire(f, RT_MS, b.retard >= 0 ? RT_COURT : RT_ABSENT);
    rt_signe_ecrire(f, RT_CONN, connexions);
    rt_signe_ecrire(f, RT_REDEM, RT_ABSENT);
    rt_signe_ecrire(f, RT_PROBE, RT_ABSENT);
    rt_signe_ecrire(f, RT_HOTE, machine);
    rt_signe_ecrire(f, RT_DISK, rt_seuil(disque, 80, 90));
    rt_signe_ecrire(f, RT_NTP, !h->has_clock_synced ? RT_ABSENT : h->clock_synced ? RT_RAS : RT_VEILLE);
    rt_signe_ecrire(f, RT_FILE, RT_ABSENT);
    rt_signe_ecrire(f, RT_TACHE, RT_ABSENT);

    rt_section(f, RT_MACHINE);
#if defined(__x86_64__)
    rt_texte(f, "Architecture : x86_64\n");
#elif defined(__aarch64__)
    rt_texte(f, "Architecture : ARM 64 bits\n");
#elif defined(__arm__)
    rt_texte(f, "Architecture : ARM 32 bits\n");
#else
    rt_texte(f, "Architecture : autre\n");
#endif
    rt_texte(f, "Processeurs logiques : ");
    rt_nombre(f, (double)h->cpus, 1, 65536, 0);
    rt_texte(f, "\nProcesseur utilisé (%) : ");
    rt_nombre(f, rapport_mesure(h->cpu_pct, 100), 0, 100, 1);
    rt_texte(f, "\nTempérature (°C) : ");
    rt_nombre(f, temp, 0, 150, 1);
    rt_texte(f, "\nProcesseur bridé : ");
    fputs(!h->has_throttled ? "inconnu\n" : bride ? "oui\n" : "non\n", f);
    rt_texte(f, "Sous-tension : ");
    fputs(sous_tension ? "oui\n" : (h->power_measured || h->has_throttled) ? "non\n" : "inconnu\n", f);
    rt_texte(f, "Limite thermique atteinte : ");
    fputs(!h->has_throttled ? "inconnu\n" : limite ? "oui\n" : "non\n", f);
    rt_texte(f, "Mémoire utilisée (%) : ");
    rt_nombre(f, mem, 0, 100, 1);
    rt_texte(f, "\n");
    rt_section(f, RT_MEM);
    rt_texte(f, "Mémoire résidente de la Station (Mo) : ");
    rt_nombre(f, rapport_mesure(h->station_rss_mb, 1e9), 0, 1e9, 1);
    rt_texte(f, "\n");
    rt_section(f, RT_RETARD);
    rt_texte(f, "Plus grand retard des dernières observations (ms) : ");
    rt_nombre(f, (double)b.retard, 0, 1e15, 0);
    rt_texte(f, "\n");
    rt_section(f, RT_RECO);
    fprintf(f, "Entrées de réception : %zu\nSorties : %zu\n", b.entrees, b.sorties);
    fprintf(f, "Trames reçues : %" PRIu64 "\nBascules : %" PRIu64 "\n", b.trames, b.bascules);
    fprintf(f, "Maximum de connexions sur une même entrée : %" PRIu64 "\n", b.connexions);
    fprintf(f, "Sessions en sortie : %" PRIu64 "\n", b.sessions);
    rt_section(f, RT_BOOT);
    rt_texte(f, "Depuis le démarrage de la machine : ");
    rt_duree(f, h->has_uptime_s ? (double)h->uptime_s : NAN);
    rt_texte(f, "\nNombre de redémarrages non mesuré.\n");
    rt_section(f, RT_ESSAI);
    rt_texte(f, "Aucun essai lancé pour ce rapport. Résultats sur 24 heures non mesurés.\n");
    rt_section(f, RT_FILES);
    fprintf(f, "Trames perdues en sortie : %" PRIu64 "\n", b.pertes);
    rt_texte(f, "Temps d'attente et suivi des tâches non mesurés.\n");
    rt_section(f, RT_DISQUE);
    rt_texte(f, "Espace utilisé (%) : ");
    rt_nombre(f, disque, 0, 100, 1);
    rt_texte(f, "\nÉtat du disque et sauvegardes non contrôlés.\n");
    rt_section(f, RT_HEURE);
    rt_texte(f, "Synchronisation à la dernière mesure : ");
    fputs(!h->has_clock_synced ? "inconnu\n" : h->clock_synced ? "oui\n" : "non\n", f);
    rt_section(f, RT_ERREUR);
    fprintf(f, "Erreurs CRC : %" PRIu64 "\n", b.crc);
    fprintf(f, "Entrées avec erreur mémorisée : %zu\nSorties avec erreur mémorisée : %zu\n",
            b.erreurs_entree, b.erreurs_sortie);
    fprintf(f, "Alertes en cours : %zu\n", alertes->n);
    rt_section(f, RT_LIMITES);
    rt_texte(f, "Aucun historique relu. Les compteurs repartent de zéro au lancement de la Station.\n"
                "Les tendances et les comparaisons entre journées restent inconnues.\n"
                "Les noms, adresses, positions, paramètres et messages d'erreur sont exclus.\n");
    rt_fin(f);
}

static void rapport_technique(ctx_t *c, st_resp *out)
{
    static atomic_flag en_cours = ATOMIC_FLAG_INIT;
    hdr(out, "cache-control", "no-store");
    if (need_login(c, out)) return;
    if (atomic_flag_test_and_set(&en_cours)) {
        err(out, 409, "report_busy", "Un rapport est déjà en cours.", true);
        return;
    }
    /* Un octet de plus pour le zéro de fmemopen. Ne pas livrer de rapport tronqué. */
    char *buf = calloc(RT_MAX + 1, 1);
    FILE *f = buf ? fmemopen(buf, RT_MAX + 1, "w") : nullptr;
    bool ok = false;
    if (f) {
        rapport_ecrire(f, c->a);
        long n = ftell(f);
        ok = !ferror(f) && n > 0 && n <= (long)RT_MAX;
        if (fclose(f) != 0) ok = false;
        if (ok) ok = strlen(buf) == (size_t)n;
    }
    if (ok) {
        text_resp(out, 200, buf);
        effacer_alertes(c->a->cfg, &out->body); /* fait pour être transmis */
        effacer_depots(c->a->cfg, &out->body);
    } else err(out, 500, "report_failed", "Rapport indisponible.", true);
    free(buf);
    atomic_flag_clear(&en_cours);
}
