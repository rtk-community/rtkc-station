/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Routes propres à la Station C (données de la maquette Vigie, st_vigie.h), sans équivalent Rust :
 * le Rust répond 404 à ces chemins, les bancs de parité ne les appellent pas. Inclus à la fin de
 * st_api.c (mêmes réponses, mêmes contrôles de connexion que les routes portées). */

/* `GET /api/vigie/settings` : réglages propres au C. */
static void vigie_settings_get(ctx_t *c, st_resp *out)
{
    sj *o = st_vigie_settings_json(st_vigie_get_settings(c->a->vigie));
    if (o && st_vigie_place_temporaire(c->a->vigie)) {
        st_place_reglage place = st_vigie_place(c->a->vigie);
        if (!sj_set(o, "enregistrements_plein", sj_str(st_place_choix_nom(place.choix))) ||
            !sj_set(o, "place_temporary", sj_bool(true)) ||
            !sj_set(o, "place_saved",
                    sj_str(st_place_choix_nom(st_vigie_get_settings(c->a->vigie)->enregistrements_plein)))) {
            sj_free(o);
            o = nullptr;
        }
    }
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `POST /api/vigie/settings` (corps JSON partiel, p. ex. `{"historiques":false}`) : connexion
 * demandée ; enregistré dans vigie.json (et vigie-ajouts.json), noté au journal des états ; rend les réglages. */
static void vigie_settings_post(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    sj *patch = c->r->body_n <= 65536 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    if (!patch) {
        err(out, 422, "settings_refused", "corps JSON illisible", false);
        return;
    }
    /* groupe « systeme » : l'accord à une offre du hub passe par POST /api/vigie/maj (qui la vérifie) */
    if (patch->kind == SJ_OBJ && sj_count_key(patch, "maj_accord")) {
        sj_free(patch);
        err(out, 422, "settings_refused", "maj_accord : l'accord se donne par POST /api/vigie/maj", false);
        return;
    }
    ge_ds e = {0};
    bool ok = st_vigie_apply(c->a->vigie, patch, st_now_ms(), &e);
    sj_free(patch);
    if (!ok) {
        err(out, 422, "settings_refused", e.s ? e.s : "réglage refusé", false);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    vigie_settings_get(c, out);
}

/* Paramètre entier `hours` (défaut `def`) ; faux et 400 s'il est illisible. */
static bool vigie_u64_param(ctx_t *c, st_resp *out, const char *key, uint64_t def, uint64_t *v)
{
    *v = def;
    char *s = query_get(c->r->query, key);
    if (!s) return true;
    uint64_t x;
    bool ok = ge_parse_uint(ge_sv_cstr(s), UINT64_MAX, &x);
    free(s);
    if (!ok) {
        err(out, 400, "bad_query", "paramètre entier illisible", false);
        return false;
    }
    *v = x;
    return true;
}

/* `GET /api/pilier/history?chain=&hours=24` : écart de position, un point par 5 min, 182 jours. */
static void pilier_history(ctx_t *c, st_resp *out)
{
    uint64_t hours;
    if (!vigie_u64_param(c, out, "hours", 24, &hours)) return;
    char *chain = query_get(c->r->query, "chain");
    sj *o = st_vigie_pilier_history(c->a->vigie, chain, hours, st_now_ms());
    free(chain);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/hub/history?hours=24` : temps de réponse du hub par 5 min (182 jours), moyenne des 10
 * derniers échanges et valeur habituelle (médiane sur 7 jours). */
static void hub_history(ctx_t *c, st_resp *out)
{
    uint64_t hours;
    if (!vigie_u64_param(c, out, "hours", 24, &hours)) return;
    double recent = -1.0;
    if (!st_hub_rtt_recent(&recent)) recent = -1.0;
    sj *o = st_vigie_hub_history(c->a->vigie, hours, st_now_ms(), recent);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/flux/disponibilite?days=30` : disponibilité par chaîne et par jour (182 jours au plus). */
static void flux_dispo(ctx_t *c, st_resp *out)
{
    uint64_t days;
    if (!vigie_u64_param(c, out, "days", 30, &days)) return;
    sj *o = st_vigie_dispo(c->a->vigie, days, st_now_ms());
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/flux/constellations?chain=&hours=24` : C/N0 moyen par constellation, par 5 min. */
static void flux_constellations(ctx_t *c, st_resp *out)
{
    uint64_t hours;
    if (!vigie_u64_param(c, out, "hours", 24, &hours)) return;
    char *chain = query_get(c->r->query, "chain");
    sj *o = st_vigie_constellations(c->a->vigie, chain, hours, st_now_ms());
    free(chain);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/vigie/24h?chain=` : dernières 24 heures par 5 min (accueil de la page). */
static void vigie_24h(ctx_t *c, st_resp *out)
{
    char *chain = query_get(c->r->query, "chain");
    sj *o = st_vigie_24h(c->a->vigie, chain, st_now_ms());
    free(chain);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/flux/skymap?chain=&hours=24` ou `&days=30` : signal par direction (cases de 10°). */
static void flux_skymap(ctx_t *c, st_resp *out)
{
    uint64_t hours, days;
    if (!vigie_u64_param(c, out, "hours", 24, &hours) || !vigie_u64_param(c, out, "days", 0, &days)) return;
    char *chain = query_get(c->r->query, "chain");
    sj *o = st_vigie_skymap(c->a->vigie, chain, hours, days, st_now_ms());
    free(chain);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/vigie` : identité de la Station pour la page (code court, récepteurs, numéro de série). */
static sj *etat_demarrage(const char *dir)
{
    sj *o = read_json_file(dir, "demarrage.json");
    bool masque;
    if (o && sj_len(o) == 1 && sj_as_bool(sj_get(o, "masque"), &masque)) return o;
    sj_free(o);
    return nullptr;
}

static void masquer_demarrage(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    sj *o = etat_demarrage(c->a->dir);
    if (!o) {
        err(out, 409, "no_startup", "aucune liste de démarrage", false);
        return;
    }
    ge_ds p = {0};
    st_ds_printf(&p, "%s/demarrage.json", c->a->dir);
    static const char texte[] = "{\"masque\":true}\n";
    int rc = p.oom ? -ENOMEM : st_cf_publish(p.s, texte, sizeof texte - 1, true);
    ge_ds_free(&p);
    if (!rc && sj_set(o, "masque", sj_bool(true)))
        json_resp(out, 200, o);
    else {
        sj_free(o);
        err(out, 500, "startup", "impossible de masquer la liste", true);
    }
}

/* Les types cumulés de la chaîne ne disent pas si une entrée de secours
 * ni si le récepteur rebranché sur le même port produit des observations. */
static sj *serial_inputs(const st_config *cfg, const st_pipeline_status *ps, size_t np)
{
    sj *list = sj_arr();
    if (!list) return nullptr;
    for (size_t i = 0; i < np; i++) {
        const st_pipeline *p = nullptr;
        for (size_t j = 0; j < cfg->n_pipelines && !p; j++)
            if (!strcmp(cfg->pipelines[j].id, ps[i].id)) p = &cfg->pipelines[j];
        if (!p) continue;
        for (size_t k = 0; k < ps[i].n_inputs && k < p->n_inputs; k++) {
            if (p->inputs[k].kind != ST_IN_SERIAL) continue;
            const st_input_status *in = &ps[i].inputs[k];
            sj *o = sj_obj();
            if (!o || !sj_set(o, "pipeline", sj_str(ps[i].id)) || !sj_set(o, "index", sj_u64(k)) ||
                !sj_set(o, "data", sj_bool(in->serial_data)) ||
                !sj_set(o, "observations", sj_bool(in->serial_observations))) {
                sj_free(o);
                sj_free(list);
                return nullptr;
            }
            if (!sj_push(list, o)) {
                sj_free(list);
                return nullptr;
            }
        }
    }
    return list;
}

/* Débit mesuré de chaque enregistrement (octets par jour complet), et place qu'il occupe ; `par_jour` null : inconnu. */
static sj *place_sorties(const st_api *a)
{
    sj *l = sj_arr();
    for (size_t i = 0; l && i < a->cfg->n_pipelines; i++)
        for (size_t j = 0; j < a->cfg->pipelines[i].n_outputs; j++) {
            const st_pipeline *q = &a->cfg->pipelines[i];
            const st_output *s = &q->outputs[j];
            if (s->kind != ST_OUT_FILE && s->kind != ST_OUT_RINEX) continue;
            uint64_t d, n;
            bool connu = st_place_debit(st_shared_place(a->shared), q->id ? q->id : "", j, &d, &n);
            sj *o = sj_obj();
            if (!o || !sj_set(o, "pipeline", sj_str(q->id ? q->id : "")) || !sj_set(o, "index", sj_u64(j)) ||
                !sj_set(o, "par_jour", connu ? sj_u64(d) : sj_null()) || !sj_set(o, "octets", sj_u64(n)) || !sj_push(l, o)) {
                sj_free(o);
                sj_free(l);
                return nullptr;
            }
        }
    return l;
}

/* Place des enregistrements au dernier passage (st_place.h) ; `null` avant le premier, ou sans
 * enregistrement. */
static sj *place_json(const st_api *a)
{
    st_place_etat e;
    st_place_lire(st_shared_place(a->shared), &e);
    if (!e.connu) return sj_null();
    /* `prevu` : ce que le choix « effacer » ferait perdre maintenant ; `null` : rien. */
    sj *p = e.prevu.jours ? sj_obj() : sj_null();
    if (e.prevu.jours && !(sj_set(p, "jours", sj_u64(e.prevu.jours)) && sj_set(p, "octets", sj_u64(e.prevu.octets)) &&
                           sj_set(p, "premier", sj_str(e.prevu.premier)) && sj_set(p, "dernier", sj_str(e.prevu.dernier)) &&
                           sj_set(p, "jamais_envoyes", sj_u64(e.prevu.attente)))) {
        sj_free(p);
        return nullptr;
    }
    sj *o = sj_obj();
    if (sj_set(o, "prevu", p) && sj_set(o, "choix", sj_str(st_place_choix_nom(e.choix))) && sj_set(o, "etat", sj_str(st_place_niveau_nom(e.niveau))) && sj_set(o, "pct", sj_f64(e.pct)) &&
        sj_set(o, "libre", sj_u64(e.libre)) && sj_set(o, "reserve", sj_u64(e.reserve)) && sj_set(o, "a_publier", sj_u64(e.engage)) && sj_set(o, "effacer_sous", sj_u64(st_place_effacement(e.reserve) + e.engage)) && sj_set(o, "seuil", sj_u64(e.seuil)) && sj_set(o, "jours_effaces", sj_u64(e.jours)) &&
        sj_set(o, "jours_laisses", sj_u64(e.etrangers)) && sj_set(o, "dossier_lien", sj_bool(e.lien)) && sj_set(o, "gain", sj_str(st_place_gain_nom(e.gain))) &&
        sj_set(o, "par_jour", e.debit_connu ? sj_u64(e.par_jour) : sj_null()) &&
        sj_set(o, "jours_restants", e.debit_connu && e.restants < ST_PLACE_JOURS_MAX ? sj_u64(e.restants) : sj_null()) &&
        sj_set(o, "jours_possibles", e.debit_connu ? sj_u64(e.possibles) : sj_null()) && sj_set(o, "sorties", place_sorties(a)) &&
        sj_set(o, "jours_demandes", sj_u64(e.demandes)) && sj_set(o, "pause_depuis_ms", e.depuis ? sj_i64(e.depuis) : sj_null()) &&
        sj_set(o, "disque_absent", e.absent[0] ? sj_str(e.absent) : sj_null()) &&
        sj_set(o, "dernier_jour", e.dernier[0] ? sj_str(e.dernier) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

static void vigie_identity(ctx_t *c, st_resp *out)
{
    const char *sp = getenv("STATION_SERIAL_PATH");
    char *serial = st_vigie_read_serial(sp ? sp : "/proc/device-tree/serial-number");
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(c->a->shared, &np);
    sj *o = st_vigie_identity(c->a->vigie, c->a->cfg, ps, np, serial);
    free(serial);
    if (o) {
        sj *etat = etat_demarrage(c->a->dir);
        st_api *a = c->a;
        if (!sj_set(o, "demarrage", etat ? etat : sj_null()) || !sj_set(o, "place", place_json(a)) ||
            !sj_set(o, "recording_days", a->recording_days ? a->recording_days(a->recording_arg) : sj_arr()) ||
            !sj_set(o, "receiver_inputs", serial_inputs(a->cfg, ps, np)) ||
            !sj_set(o, "receiver_pending", st_rx_pending_list(a->dir, a->cfg)) ||
            !sj_set(o, "detectes", a->detected ? a->detected(a->detected_arg, nullptr) : sj_arr())) {
            sj_free(o);
            o = nullptr;
        }
    }
    /* Toutes les fonctions pour toutes les Stations (décision du 16/12/2026) : plus de champ `mode`,
     * 4 récepteurs au plus (`max_receivers`, posé par st_vigie_identity). Date d'installation du
     * programme : date de modification de l'exécutable (rien si elle est illisible). */
    struct stat sb;
    bool inst = stat("/proc/self/exe", &sb) == 0;
    if (!o || !sj_set(o, "installed_ms", inst ? sj_i64((int64_t)sb.st_mtim.tv_sec * 1000 + sb.st_mtim.tv_nsec / 1000000) : sj_null())) {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/records/push?limit=50` : état des envois RINEX (lecture de push.jsonl). */
static void envois_travail(st_disque *j)
{
    sj *o = st_vigie_push_report(j->a->cfg, j->a->dir, (size_t)j->n);
    if (!o) {
        err(&j->r, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(&j->r, 200, o);
    hdr(&j->r, "cache-control", "no-store");
}

static void records_push(ctx_t *c, st_resp *out)
{
    uint64_t limit;
    if (!vigie_u64_param(c, out, "limit", 50, &limit)) return;
    st_disque *j = disque_demande(c, out, envois_travail);
    if (j) j->n = limit > ST_VIGIE_PUSH_LIMIT ? ST_VIGIE_PUSH_LIMIT : limit;
}

/* `POST /api/outputs/reconnect` (bouton « Relancer la liaison ») : les sources NTRIP qui attendent
 * leur prochaine tentative repartent tout de suite. Demande la connexion ; ne change aucun réglage. */
static void outputs_reconnect(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!c->a->reconnect) {
        err(out, 501, "not_ported", "relance des sorties indisponible", false);
        return;
    }
    size_t n = c->a->reconnect(c->a->reconnect_arg);
    fprintf(stderr, "sorties : %zu source(s) NTRIP relancée(s) depuis la page\n", n);
    sj *o = sj_obj();
    if (o && sj_set(o, "reconnected", sj_u64(n))) {
        json_resp(out, 200, o);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", false);
    }
}

/* `GET /api/backup?limit=50` : liste des sauvegardes (lecture de backups.jsonl). */
static void backup_list(ctx_t *c, st_resp *out)
{
    uint64_t limit;
    if (!vigie_u64_param(c, out, "limit", 50, &limit)) return;
    if (limit > ST_VIGIE_PUSH_LIMIT) limit = ST_VIGIE_PUSH_LIMIT;
    sj *o = st_vigie_backup_report(c->a->cfg, c->a->sd ? st_sd_state_dir(c->a->sd) : nullptr, st_sd_backup_busy(c->a->sd),
                                   (size_t)limit);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `POST /api/backup/now` (bouton « Créer une sauvegarde ») : demande la connexion ; seulement si
 * la sauvegarde est réglée (`[backup]`). La restauration reste hors de la page (la Station n'a
 * jamais la clé qui déchiffre). */
static void backup_now(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    ge_ds e = {0};
    int k = st_sd_backup_now(c->a->sd, &e);
    if (k == -2) {
        err(out, 503, "backup_start_failed", e.s ? e.s : "la sauvegarde n'a pas pu démarrer", true);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    if (k < 0) {
        err(out, 409, "backup_not_configured", "sauvegarde non réglée ([backup] dans les réglages)", false);
        return;
    }
    if (k == 0) {
        err(out, 409, "backup_running", "une sauvegarde est déjà en cours", false);
        return;
    }
    fprintf(stderr, "sauvegarde lancée depuis la page\n");
    sj *o = sj_obj();
    if (o && sj_set(o, "started", sj_bool(true))) {
        json_resp(out, 202, o);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", false);
    }
}

static void purge_travail(st_disque *j)
{
    st_resp *out = &j->r;
    ge_ds e = {0};
    sj *o = j->apercu ? st_vigie_records_purge_preview(j->a->cfg, j->a->dir, j->n, st_now_ms(), &j->octets, &e)
                      : st_vigie_records_purge(j->a->cfg, j->a->dir, j->n, st_now_ms(), &j->octets, &e);
    if (!o) {
        err(out, 422, "purge_refused", e.s ? e.s : j->apercu ? "aperçu refusé" : "purge refusée", false);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    j->jours = sj_len(sj_get(o, "deleted"));
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

static void purge_note(st_disque *j)
{
    if (j->r.status != 200) return;
    const int64_t now = st_now_ms();
    ge_ds why = {0}, at = {0};
    st_ds_printf(&why, "%zu jour(s) supprimé(s), %llu octets libérés (plus vieux que %llu jours)", j->jours,
                 (unsigned long long)j->octets, (unsigned long long)j->n);
    st_rfc3339(&at, now / 1000, (uint32_t)(now % 1000) * 1000000u);
    st_etats_record_event_at(j->a->dir, "Station", "good", "Enregistrements supprimés pour faire de la place",
                             why.s ? why.s : "", "demande faite depuis la page", "", now, at.s ? at.s : "");
    fprintf(stderr, "enregistrements : %s\n", why.s ? why.s : "");
    ge_ds_free(&why);
    ge_ds_free(&at);
}

/* `POST /api/records/purge` {"older_than_days": N, "confirm": true} (« Faire de la place ») : mot
 * de passe et confirmation ; chaque purge est notée au journal des états. */
static void records_purge(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    sj *b = c->r->body_n <= 4096 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    uint64_t days = 0;
    bool confirm = false, preview = false;
    bool good = b && b->kind == SJ_OBJ && sj_as_u64(sj_get(b, "older_than_days"), &days) &&
                (!sj_get(b, "preview") || sj_as_bool(sj_get(b, "preview"), &preview)) &&
                (preview || sj_as_bool(sj_get(b, "confirm"), &confirm));
    sj_free(b);
    if (good && preview) {
        /* Ce qui serait supprimé (jours, octets, fichiers) et gardé : rien n'est supprimé ni noté. */
        st_disque *j = disque_demande(c, out, purge_travail);
        if (j) j->n = days;
        if (j) j->apercu = true;
        return;
    }
    if (!good) {
        err(out, 422, "purge_refused", "corps attendu : {\"older_than_days\": N, \"confirm\": true}", false);
        return;
    }
    if (!confirm) {
        err(out, 422, "purge_unconfirmed", "confirmation requise (confirm: true)", false);
        return;
    }
    st_disque *j = disque_demande(c, out, purge_travail);
    if (!j) return;
    j->n = days;
    j->efface = true;
    j->note = purge_note;
}

/* ---- Enregistrements (page Vigie Enregistrements) --------------------------------------------- */
/* `POST /api/records/push/retry` (bouton « Réessayer » du dépôt de sauvegarde) : chaque sortie RINEX
 * qui envoie vers un dépôt relance tout de suite sa passe de reprise, qui renvoie les périodes dont
 * l'envoi a échoué (leur tampon est gardé) ; sans ce bouton, elle repart au tour suivant (1 min en
 * horaire, 1 h en journalier). Demande la connexion ; ne change aucun réglage. */
static void records_push_retry(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!c->a->push_retry) {
        err(out, 501, "not_ported", "renvoi des enregistrements indisponible", false);
        return;
    }
    size_t n = c->a->push_retry(c->a->push_retry_arg);
    fprintf(stderr, "enregistrements : renvoi demandé depuis la page (%zu sortie(s) RINEX)\n", n);
    sj *o = sj_obj();
    if (o && sj_set(o, "retried", sj_u64(n))) {
        json_resp(out, 200, o);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", false);
    }
}

/* ---- Groupe « flux » (pages Flux) -------------------------------------------------------------- */
#include "gnss_engine/ge_sigqc.h"
#include "station/st_sigqual.h"

/* Minuit du jour en cours à l'heure de l'appareil (TZ), en ms ; minuit UTC si l'heure locale ne se
 * calcule pas. */
static int64_t flux_local_midnight(int64_t now_ms)
{
    time_t s = (time_t)(now_ms / 1000);
    struct tm tm;
    if (localtime_r(&s, &tm)) {
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        tm.tm_isdst = -1;
        time_t m = mktime(&tm);
        if (m != (time_t)-1 && (int64_t)m * 1000 <= now_ms && now_ms - (int64_t)m * 1000 < 90000000LL)
            return (int64_t)m * 1000;
    }
    return now_ms - (now_ms % 86400000LL + 86400000LL) % 86400000LL;
}

/* `GET /api/flux/compteurs` : trames perdues sur 24 heures, octets envoyés aujourd'hui (par
 * chaîne, en mémoire), masque de hauteur des indicateurs de qualité du signal. */
static void flux_compteurs(ctx_t *c, st_resp *out)
{
    int64_t now = st_now_ms();
    sj *o = st_vigie_flux_counters(c->a->vigie, now, flux_local_midnight(now));
    if (!o || !sj_set(o, "elevation_mask_deg", sj_f64(GE_COMPLETENESS_MASK_DEG)) ||
        !sj_set(o, "signal_window_s", sj_i64(st_sigqual_window_ms(getenv("STATION_SIGQC_WINDOW_S")) / 1000))) {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/flux/coupures?days=30` : coupures de chaque chaîne (182 jours au plus). */
static void flux_coupures(ctx_t *c, st_resp *out)
{
    uint64_t days;
    if (!vigie_u64_param(c, out, "days", 30, &days)) return;
    sj *o = st_vigie_outages(c->a->vigie, days, st_now_ms());
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/vigie/access?days=30` : journal des accès à la page (adresses IP, donnée personnelle) ;
 * mot de passe demandé, même en lecture. */
static void vigie_access(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    uint64_t days;
    if (!vigie_u64_param(c, out, "days", ST_VIGIE_ACCESS_KEEP_DAYS, &days)) return;
    sj *o = st_vigie_access(c->a->vigie, days, st_now_ms());
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* ---- Groupe reglages (pages Vigie « Réglages ») : plusieurs changements en une fois, réglages
 * en fichier (« Restauration »), remise aux réglages d'usine. Connexion demandée pour chacune (même
 * le téléchargement : la configuration entière) ; écritures contrôlées comme toute écriture (origine de la
 * page, garde::layer) ; chaque écriture garde une copie de station.toml, est notée au journal des
 * réglages et relance la Station dans 2 s, comme POST /api/settings/apply. ---------------------- */

/* Corps JSON objet (Content-Type vérifié) ; nullptr et la réponse de refus sinon. */
static sj *reglages_corps(ctx_t *c, st_resp *out, size_t max)
{
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return nullptr;
    }
    sj *b = c->r->body_n <= max ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    if (!b || b->kind != SJ_OBJ) {
        sj_free(b);
        err(out, 422, "settings_refused", c->r->body_n > max ? "corps trop gros" : "corps JSON (objet) illisible", false);
        return nullptr;
    }
    return b;
}

/* Écriture faite : journal, alerte « settings », puis relance dans 2 s (réponse 202). `vif` : enregistrement
 * arrêté ou repris, déjà appliqué ; rien n'est relancé (réponse 200, restart_in_s = 0) et la porte des
 * écritures se rouvre. */
static void reglages_fait(ctx_t *c, st_resp *out, const char *what, const char *backup, const char *cause,
                          const char *relance, bool vif)
{
    st_api *a = c->a;
    st_settings_journal_at(a->dir, what, backup, -1);
    fprintf(stderr, "%s : %s ; copie %s ; %s\n", cause, what, backup, vif ? "sans relance" : "relance dans 2 s");
    ge_ds m = {0};
    st_ds_printf(&m, "%s depuis la page : %s%s", cause, what, vif ? "" : " ; redémarrage");
    st_notify_publish("settings", "settings", "info", m.s ? m.s : "");
    ge_ds_free(&m);
    if (vif) {
        st_secours_retenir(a->config_path); /* sans relance, rien d'autre ne mettrait à jour la dernière configuration bonne */
        st_write_permit_release();
    } else {
        restart_later(a, relance);
    }
    sj *o = sj_obj();
    if (o && sj_set(o, "applied", sj_bool(true)) && sj_set(o, "what", sj_str(what)) &&
        sj_set(o, "backup", sj_str(base_of(backup))) && sj_set(o, "restart_in_s", sj_u64(vif ? 0 : 2))) {
        json_resp(out, vif ? 200 : 202, o);
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
}

#include "st_profiles.h"

static void profiles(ctx_t *c, st_resp *out)
{
    sj *cfg = redacted(c->a->cfg);
    if (!cfg) {
        err(out, 500, "internal", "aperçu indisponible", true);
        return;
    }
    out->status = 200;
    hdr(out, "content-type", "text/html; charset=utf-8");
    hdr(out, "cache-control", "no-store");
    hdr(out, "content-security-policy", ST_CSP_VIGIE);
    hdr(out, "referrer-policy", "no-referrer");
    ge_ds_cat(&out->body, "<!doctype html><html lang=fr><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
              "<title>Profils NTRIP · Vigie</title><link rel=stylesheet href=/vigie/vigie.css>"
              "<body class=app><main style='max-width:48rem;margin:auto;padding:1rem'>"
              "<nav class=tabs><a href=/vigie/etat-liaisons.html>Retour aux liaisons</a></nav>"
              "<h1>Préparer une sortie NTRIP</h1><p>Ouvrir un choix pour voir la ligne à utiliser. Cette vue ne modifie rien.</p>"
              "<p>Lors de la maintenance, dans la section [[pipeline.output]] correspondante de station.toml, remplacer la clé "
              "existante ou ajouter la ligne une seule fois. Compter toutes les sorties de chaque chaîne à partir de 1. "
              "Conserver les autres lignes. Vérifier la prise en charge par la version installée avant application.</p>");
    profile_cards(&out->body, cfg);
    ge_ds_cat(&out->body, "</main></body></html>");
    sj_free(cfg);
}

/* `POST /api/vigie/settings/apply` {"changes": [changement, …]} : les changements de
 * /api/settings/apply (même forme), appliqués dans l'ordre et écrits en une fois. */
static void reglages_many(ctx_t *c, st_resp *out)
{
    if (need_login(c, out) || reglage_en_cours(c, out)) return;
    sj *b = reglages_corps(c, out, 65536);
    if (!b) return;
    const sj *l = sj_get(b, "changes");
    size_t n = l && l->kind == SJ_ARR ? sj_len(l) : 0;
    if (!n || n > ST_SETTINGS_MANY_MAX || b->o.n != 1) {
        st_resp_free(out);
        ge_ds m = {0};
        st_ds_printf(&m, "corps attendu : {\"changes\": [1 à %u changements]}", (unsigned)ST_SETTINGS_MANY_MAX);
        err(out, 422, "settings_refused", m.s ? m.s : "", false);
        ge_ds_free(&m);
        sj_free(b);
        return;
    }
    st_change cs[ST_SETTINGS_MANY_MAX];
    st_settings_extra xs[ST_SETTINGS_MANY_MAX];
    size_t k = 0, kx = 0;
    bool ok = true;
    ge_ds e = {0};
    for (size_t i = 0; ok && i < n; i++) {
        int r = st_settings_extra_from_json(sj_at(l, i), &xs[kx], &e);
        if (r == 1)
            kx++;
        else if (r < 0 || !st_change_from_json(sj_at(l, i), &cs[k]))
            ok = false;
        else
            k++;
    }
    sj_free(b);
    for (size_t i = 0; ok && i < k; ++i)
        if (reglage_protege(c, &cs[i]) && need_session(c, out)) goto fini;
    for (size_t i = 0; ok && i < k; ++i)
        if (lecture_refusee(c->a, out, &cs[i])) goto fini;
    if (!ok) {
        err(out, 422, "settings_refused", e.len ? e.s : "changement illisible (forme de /api/settings/apply)", false);
    } else if (write_permit(out, "restart_pending",
                            "un changement vient d'être enregistré : la station redémarre, rechargez la page")) {
        ge_ds backup = {0}, what = {0};
        bool vif = !kx && sans_relance(c->a, cs, k);
        int r = st_settings_rewrite_many(c->a->config_path, edition_mode_of(c->a), cs, k, xs, kx, &backup, &what, &e);
        if (r) {
            st_write_permit_release();
            reglage_refuse(out, r, &e);
        } else {
            reglages_fait(c, out, what.s ? what.s : "", backup.s ? backup.s : "", "réglages appliqués",
                          "réglages appliqués", vif && appliquer_enregistrements(c->a, cs, k));
            hdr(out, "cache-control", "no-store");
        }
        ge_ds_free(&backup);
        ge_ds_free(&what);
    }
fini:
    ge_ds_free(&e);
    for (size_t i = 0; i < k; i++) st_change_free(&cs[i]);
    for (size_t i = 0; i < kx; i++) st_settings_extra_free(&xs[i]);
}

/* Restauration sur une Station en service, y compris sans récepteur. */
#define RESTO_CORPS_MAX ST_CNX_CORPS_MAX
#define RESTO_DERNIER "dernier-export"

/* Session, sans rien garder de la réponse dans un cache. */
static bool resto_session(ctx_t *c, st_resp *out)
{
    if (!need_login(c, out)) return true;
    hdr(out, "cache-control", "no-store");
    return false;
}

static void resto_refus(st_resp *out, st_resto_refus *e)
{
    const char *code = e->code ? e->code : "ecriture";
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "code", sj_str(code)) && sj_set(o, "error", sj_str(e->detail.s ? e->detail.s : code));
    if (ok && e->detail.len) ok = sj_set(o, "detail", sj_str(e->detail.s));
    if (ok && e->liste.len) ok = sj_set(o, "liste", sj_str(e->liste.s));
    if (ok && e->champ[0]) ok = sj_set(o, "champ", sj_str(e->champ));
    if (ok && e->version[0]) ok = sj_set(o, "version", sj_str(e->version)) && sj_set(o, "ici", sj_str(ST_VERSION));
    if (ok) {
        json_resp(out, st_resto_statut(code), o);
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
    hdr(out, "cache-control", "no-store");
}

/* Nom court d'un port : « u-blox · USB » ; l'appareil en plus quand deux ports ont le même nom. */
static void resto_nom_port(ge_ds *d, const sj *p)
{
    const char *l = nullptr, *path = nullptr;
    size_t n;
    (void)sj_as_str(sj_get(p, "label"), &l, &n);
    (void)sj_as_str(sj_get(p, "path"), &path, &n);
    const char *m = path && !strncmp(path, "/dev/serial/by-id/", 18) && l ? model_hint(l) : nullptr;
    static const char A[] = "adaptateur série ";
    if (m && !strncmp(m, A, sizeof A - 1)) m += sizeof A - 1;
    if (m)
        st_ds_printf(d, "%s · USB", m);
    else
        ge_ds_cat(d, l ? l : "");
}

static sj *resto_ports(void)
{
    sj *l = serial_candidates();
    for (size_t i = 0; i < sj_len(l); i++) {
        ge_ds a = {0};
        resto_nom_port(&a, sj_at(l, i));
        bool meme = false;
        for (size_t j = 0; j < sj_len(l) && !meme; j++) {
            ge_ds b = {0};
            if (j != i) resto_nom_port(&b, sj_at(l, j));
            meme = j != i && a.s && b.s && !strcmp(a.s, b.s);
            ge_ds_free(&b);
        }
        const char *dv;
        size_t n;
        /* `label` d'origine gardé jusqu'à la fin : les noms se comparent entre eux. */
        if (meme && sj_as_str(sj_get(sj_at(l, i), "device"), &dv, &n)) st_ds_printf(&a, " (%s)", base_of(dv));
        (void)sj_set(l->a.v[i], "nom", sj_str(a.s ? a.s : ""));
        ge_ds_free(&a);
    }
    for (size_t i = 0; i < sj_len(l); i++) (void)sj_set(l->a.v[i], "label", sj_clone(sj_get(l->a.v[i], "nom")));
    return l;
}

/* Corps {"file_b64", …} : fichier décodé (à effacer par resto_fini), ou la réponse de refus. */
static sj *resto_corps(ctx_t *c, st_resp *out, uint8_t **fic, size_t *n)
{
    *fic = nullptr;
    sj *b = reglages_corps(c, out, RESTO_CORPS_MAX);
    if (!b) {
        hdr(out, "cache-control", "no-store");
        return nullptr;
    }
    const char *t;
    size_t tn;
    ge_ds e = {0};
    if (!sj_as_str(sj_get(b, "file_b64"), &t, &tn) || st_b64_decode(t, tn, fic, n, &e)) {
        ge_ds_free(&e);
        st_resto_json_efface(b);
        err(out, 400, "corps", "corps attendu : {\"file_b64\": \"…\"}", false);
        hdr(out, "cache-control", "no-store");
        return nullptr;
    }
    ge_ds_free(&e);
    return b;
}

static void resto_fini(sj *b, uint8_t *fic, size_t n)
{
    st_resto_json_efface(b);
    if (fic) OPENSSL_cleanse(fic, n);
    free(fic);
}

/* `POST …/apercu` : rien n'est écrit, rien n'est gardé. */
static void resto_apercu(ctx_t *c, st_resp *out, st_resto_lieu l)
{
    uint8_t *f;
    size_t n = 0;
    sj *b = resto_corps(c, out, &f, &n);
    if (!b) return;
    sj *ports = resto_ports();
    l.ports = ports;
    st_resto_refus e = {0};
    sj *o = st_resto_apercu(&l, f ? (const char *)f : "", n, &e);
    if (o) {
        json_resp(out, 200, o);
        hdr(out, "cache-control", "no-store");
    } else {
        resto_refus(out, &e);
    }
    st_resto_refus_free(&e);
    sj_free(ports);
    resto_fini(b, f, n);
}

static void journal_reglages(const char *dir, const char *level, const char *title, const char *why, int64_t now)
{
    ge_ds at = {0};
    st_rfc3339(&at, now / 1000, (uint32_t)(now % 1000) * 1000000u);
    if (!at.oom && at.len)
        st_etats_record_event_at(dir, "Station", level, title, why, "demande faite depuis la page", "", now, at.s);
    ge_ds_free(&at);
}

/* `POST /api/vigie/place/carte` {"confirm": true} : disque d'enregistrement absent, enregistrer désormais sur celui du
 * système. Sans effet si aucun disque ne manque. Rend `place`. */
static void vigie_place_carte(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    sj *b = json_content_type(c->r) && c->r->body_n <= 4096 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    bool oui = false;
    if (!b || !sj_as_bool(sj_get(b, "confirm"), &oui) || !oui) {
        sj_free(b);
        err(out, 422, "corps", "corps attendu : {\"confirm\": true}", false);
        return;
    }
    sj_free(b);
    st_place *p = st_shared_place(c->a->shared);
    st_place_etat e;
    st_place_lire(p, &e);
    if (e.absent[0]) {
        ge_ds q = {0};
        st_place_accepter(p);
        st_ds_printf(&q, "enregistrements de « %s » acceptés sur le disque du système", e.absent);
        journal_reglages(c->a->dir, "info", "Disque d'enregistrement changé", q.s ? q.s : "", st_now_ms());
        ge_ds_free(&q);
    }
    json_resp(out, 200, place_json(c->a));
}

/* `POST …/appliquer` : vrai si station.toml est écrit ; l'appelant redémarre. */
static bool resto_appliquer(ctx_t *c, st_resp *out, st_resto_lieu l, const char *dir)
{
    if (reglage_en_cours(c, out)) return false;
    uint8_t *f;
    size_t n = 0;
    sj *b = resto_corps(c, out, &f, &n);
    if (!b) return false;
    if (!write_permit(out, "restart_pending",
                      "un changement vient d'être enregistré : la station redémarre, rechargez la page")) {
        hdr(out, "cache-control", "no-store");
        resto_fini(b, f, n);
        return false;
    }
    sj *ports = resto_ports();
    l.ports = ports;
    const char *a = nullptr;
    size_t an;
    (void)sj_as_str(sj_get(b, "apercu"), &a, &an);
    st_resto_refus e = {0};
    st_resto_bilan r = {0};
    bool ok = st_resto_appliquer(&l, f ? (const char *)f : "", n, a, sj_get(b, "choix"), &r, &e);
    if (!ok) {
        st_write_permit_release();
        resto_refus(out, &e);
    } else {
        const char *q = r.hub_maj ? r.mots_de_passe ? "réglages restaurés, avec mots de passe ; mises à jour par le hub autorisées"
                                                     : "réglages restaurés, sans mots de passe ; mises à jour par le hub autorisées"
                        : r.mots_de_passe ? "réglages restaurés, avec mots de passe" : "réglages restaurés, sans mots de passe";
        if (r.copie.len) st_settings_journal_at(dir, q, r.copie.s, -1);
        journal_reglages(dir, "info", "Réglages restaurés", q, st_now_ms());
        fprintf(stderr, "%s ; relance\n", q);
        sj *o = sj_obj();
        if (o && sj_set(o, "ok", sj_bool(true)) && sj_set(o, "restart", sj_bool(true)) &&
            sj_set(o, "outputs_off", sj_bool(r.sorties_arretees)) && sj_set(o, "hub_off", sj_bool(r.hub_non_remis))) {
            json_resp(out, 200, o);
        } else {
            sj_free(o);
            err(out, 500, "internal", "mémoire épuisée", true);
        }
        hdr(out, "cache-control", "no-store");
    }
    ge_ds_free(&r.copie);
    st_resto_refus_free(&e);
    sj_free(ports);
    resto_fini(b, f, n);
    return ok;
}

/* `GET /api/vigie/restauration` : date du dernier téléchargement. */
static void restauration_get(ctx_t *c, st_resp *out)
{
    if (!resto_session(c, out)) return;
    ge_ds p = {0};
    st_ds_printf(&p, "%s/" RESTO_DERNIER, c->a->dir);
    size_t n = 0;
    char *t = p.oom ? nullptr : st_read_small(p.s, 32, &n);
    ge_ds_free(&p);
    uint64_t ms = 0;
    bool ok = t && ge_parse_uint(ge_sv_trim(ge_sv_of(t, n)), INT64_MAX, &ms) && ms;
    free(t);
    sj *o = sj_obj();
    if (o && sj_set(o, "dernier_ms", ok ? sj_u64(ms) : sj_null())) {
        json_resp(out, 200, o);
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
    hdr(out, "cache-control", "no-store");
}

/* `POST /api/vigie/restauration/export` {"passwords": booléen} : le fichier, composé en mémoire. */
static void restauration_export(ctx_t *c, st_resp *out)
{
    /* Même sans mots de passe, le fichier contient la position et l'adresse de courriel des alertes. */
    if (need_session(c, out)) {
        hdr(out, "cache-control", "no-store");
        return;
    }
    sj *b = reglages_corps(c, out, 4096);
    bool avec = false, ok = b && sj_as_bool(sj_get(b, "passwords"), &avec) && b->o.n == 1;
    sj_free(b);
    if (!ok) {
        if (b) err(out, 400, "corps", "corps attendu : {\"passwords\": true} ou false", false);
        hdr(out, "cache-control", "no-store");
        return;
    }
    ge_ds t = {0}, nom = {0}, d = {0};
    st_resto_refus e = {0};
    int64_t now = st_now_ms();
    if (st_resto_export(c->a->config_path, avec, now, &t, &nom, &e)) {
        out->status = 200;
        hdr(out, "content-type", "application/json");
        st_ds_printf(&d, "attachment; filename=\"%s\"", nom.s);
        hdr(out, "content-disposition", d.s ? d.s : "attachment");
        hdr(out, "cache-control", "no-store");
        out->body = t;
        t = (ge_ds){0};
        ge_ds p = {0}, v = {0};
        st_ds_printf(&p, "%s/" RESTO_DERNIER, c->a->dir);
        st_ds_printf(&v, "%lld\n", (long long)now);
        if (!p.oom && !v.oom) (void)st_cf_publish(p.s, v.s, v.len, true);
        ge_ds_free(&p);
        ge_ds_free(&v);
        const char *q = avec ? "réglages téléchargés, avec mots de passe" : "réglages téléchargés, sans mots de passe";
        journal_reglages(c->a->dir, "info", "Réglages téléchargés", q, now);
        fprintf(stderr, "%s\n", q);
    } else {
        resto_refus(out, &e);
    }
    st_resto_refus_free(&e);
    st_secret_free(&t);
    ge_ds_free(&nom);
    ge_ds_free(&d);
}

static void restauration_apercu(ctx_t *c, st_resp *out)
{
    st_place_etat e;
    st_place_lire(st_shared_place(c->a->shared), &e);
    if (resto_session(c, out))
        resto_apercu(c, out, (st_resto_lieu){.config_path = c->a->config_path,
                                             .effacer_sous = e.connu ? st_place_effacement(e.reserve) + e.engage : 0});
}

static void restauration_appliquer(ctx_t *c, st_resp *out)
{
    if (need_session(c, out)) {
        hdr(out, "cache-control", "no-store");
        return;
    }
    if (!resto_appliquer(c, out, (st_resto_lieu){.config_path = c->a->config_path}, c->a->dir)) return;
    st_notify_publish("settings", "settings", "info", "réglages restaurés depuis la page ; redémarrage");
    restart_later(c->a, "réglages restaurés");
}

/* Fichiers ordinaires de `<dossier de station.toml>/secrets` effacés (liens ignorés). */
static size_t reglages_secrets_effaces(const char *config_path)
{
    const char *slash = strrchr(config_path, '/');
    ge_ds p = {0};
    if (slash) ge_ds_catn(&p, config_path, (size_t)(slash - config_path) + 1);
    ge_ds_cat(&p, "secrets");
    size_t n = 0;
    int d = p.oom ? -1 : open(p.s, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    ge_ds_free(&p);
    if (d < 0) return 0;
    int d2 = dup(d);
    DIR *dd = d2 >= 0 ? fdopendir(d2) : nullptr;
    if (!dd && d2 >= 0) close(d2);
    for (struct dirent *x; dd && (x = readdir(dd));) {
        struct stat sb;
        if (x->d_name[0] == '.' || fstatat(d, x->d_name, &sb, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(sb.st_mode)) continue;
        if (unlinkat(d, x->d_name, 0) == 0) n++;
    }
    if (dd) closedir(dd);
    close(d);
    return n;
}

/* `POST /api/vigie/reset` {"confirm": true} : réglages d'usine (nom « Ma base », accès à la page
 * gardé, premier récepteur gardé), secrets effacés (mot de passe de la page, liaison au hub,
 * mots de passe des sorties), vigie.json et vigie-ajouts.json effacés ; enregistrements et historiques
 * gardés ; une copie de l'ancien station.toml reste dans la liste des copies. */
static void reglages_reset(ctx_t *c, st_resp *out)
{
    if (need_session(c, out) || reglage_en_cours(c, out)) return;
    sj *b = reglages_corps(c, out, 4096);
    if (!b) return;
    bool confirm = false;
    bool good = sj_as_bool(sj_get(b, "confirm"), &confirm) && b->o.n == 1;
    sj_free(b);
    if (!good || !confirm) {
        err(out, 422, "reset_unconfirmed", "confirmation requise : {\"confirm\": true}", false);
        return;
    }
    if (!write_permit(out, "restart_pending",
                      "un changement vient d'être enregistré : la station redémarre, rechargez la page"))
        return;
    ge_ds backup = {0}, what = {0}, e = {0};
    int r = st_settings_rewrite_factory(c->a->config_path, edition_mode_of(c->a), c->a->cfg, &backup, &what, &e);
    if (r) {
        st_write_permit_release();
        err(out, 422, "reset_refused", r == -2 ? "mémoire épuisée" : e.s ? e.s : "", false);
    } else {
        size_t ns = reglages_secrets_effaces(c->a->config_path);
        const char *slash = strrchr(c->a->config_path, '/');
        ge_ds vp = {0};
        if (slash) ge_ds_catn(&vp, c->a->config_path, (size_t)(slash - c->a->config_path) + 1);
        ge_ds_cat(&vp, ST_VIGIE_FILE);
        bool vj = !vp.oom && unlink(vp.s) == 0;
        vp.len -= strlen(ST_VIGIE_FILE);
        ge_ds_cat(&vp, ST_VIGIE_AJOUTS);
        if (!vp.oom) {
            (void)unlink(vp.s);
            vp.len -= strlen(ST_VIGIE_AJOUTS);
        }
        ge_ds_cat(&vp, "acces-local.json");
        if (!vp.oom) {
            (void)unlink(vp.s);
            vp.len -= strlen("acces-local.json");
        }
        ge_ds_cat(&vp, ST_RESTO_ATTENTE);
        if (!vp.oom) (void)unlink(vp.s);
        ge_ds_free(&vp);
        st_ds_printf(&what, " ; %zu secret(s) effacé(s)%s", ns, vj ? ", vigie.json effacé" : "");
        journal_reglages(c->a->dir, "warn", "Réglages remis à zéro depuis la page", what.s ? what.s : "", st_now_ms());
        reglages_fait(c, out, what.s ? what.s : "", backup.s ? backup.s : "", "remise à zéro", "remise à zéro", false);
        hdr(out, "cache-control", "no-store");
    }
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&e);
}

/* `GET /api/vigie/mots-de-passe` (session) : le mot de passe de la page est-il celui d'origine ?
 * `ssh` : null, la Station ne gère pas le compte de la machine. */
static void mots_de_passe(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    sj *o = sj_obj(), *p = sj_obj();
    bool ok = sj_set(p, "origine", sj_bool(st_login_origine(c->a->login)));
    ok = sj_set(o, "page", p) && ok;
    if (ok && sj_set(o, "ssh", sj_null())) {
        json_resp(out, 200, o);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
}

/* `GET /api/vigie/reglages` (groupe reglages) : ce que les pages Réglages ne trouvent pas ailleurs.
 *  - technique : niveau du journal (variable RUST_LOG, défaut « info »), fuseau horaire de la
 *    machine (TZ, /etc/localtime, /etc/timezone), serveurs de temps lus dans la configuration de
 *    chrony, systemd-timesyncd ou ntpd ; chacun avec sa source, null si rien n'est lisible ;
 *  - appairage : ce que la station envoie au hub avec une demande, chaîne par chaîne
 *    (st_pair_request_extra : position arrondie à 0,01°, récepteur, point de montage proposé) ;
 *    liaisons au hub (adresse, clé présente, droits accordés, empreinte SHA-256 du certificat de
 *    l'autorité du hub) ;
 *    demande en cours (code, chaînes, temps restant), accès local autorisé ou session. */
#include <openssl/pem.h>
#include <openssl/x509.h>

/* Première ligne utile (sans espaces autour) de `path` ; nullptr sinon. */
static sj *reglages_ligne(const char *path)
{
    size_t n = 0;
    char *t = st_read_small(path, 4096, &n);
    sj *v = nullptr;
    if (t && ge_utf8_valid(t, n)) {
        ge_sv l = ge_sv_trim(ge_sv_of(t, strcspn(t, "\n")));
        if (l.n && l.n < 128) v = sj_strn(l.p, l.n);
    }
    free(t);
    return v;
}

static void reglages_fuseau(sj *o)
{
    const char *tz = getenv("TZ");
    sj *v = nullptr;
    const char *src = nullptr;
    if (tz && *tz && strlen(tz) < 128 && ge_utf8_valid(tz, strlen(tz))) {
        v = sj_str(*tz == ':' ? tz + 1 : tz);
        src = "TZ";
    }
    char buf[512];
    ssize_t k = v ? -1 : readlink("/etc/localtime", buf, sizeof buf - 1);
    if (k > 0) {
        buf[k] = 0;
        const char *z = strstr(buf, "zoneinfo/");
        if (z && z[9] && ge_utf8_valid(z + 9, strlen(z + 9))) {
            v = sj_str(z + 9);
            src = "/etc/localtime";
        }
    }
    if (!v && (v = reglages_ligne("/etc/timezone"))) src = "/etc/timezone";
    (void)(sj_set(o, "timezone", v ? v : sj_null()) && sj_set(o, "timezone_source", src ? sj_str(src) : sj_null()));
}

/* Serveurs de temps : lignes « server »/« pool » (chrony, ntpd), « NTP= » (timesyncd). */
static void reglages_ntp(sj *o)
{
    static const char *const F[] = {"/etc/chrony/chrony.conf", "/etc/chrony.conf", "/etc/systemd/timesyncd.conf",
                                    "/etc/ntp.conf", "/etc/ntpsec/ntp.conf"};
    sj *l = sj_arr();
    const char *src = nullptr;
    for (size_t f = 0; l && !src && f < sizeof F / sizeof *F; f++) {
        size_t n = 0;
        char *t = st_read_small(F[f], (size_t)1 << 20, &n);
        if (!t || !ge_utf8_valid(t, n)) {
            free(t);
            continue;
        }
        bool tsd = strstr(F[f], "timesyncd") != nullptr;
        ge_lines it;
        ge_sv line = {"", 0};
        ge_lines_init(&it, t, n);
        while (ge_lines_next(&it, &line) && sj_len(l) < 8) {
            ge_sv s = ge_sv_trim(line);
            const char *p = s.p, *end = s.p + s.n;
            size_t kw = tsd ? 4 : (s.n > 7 && !memcmp(p, "server ", 7)) ? 7 : (s.n > 5 && !memcmp(p, "pool ", 5)) ? 5 : 0;
            if (tsd && !(s.n > 4 && !memcmp(p, "NTP=", 4))) kw = 0;
            if (!kw) continue;
            p += kw;
            while (p < end) {
                while (p < end && (*p == ' ' || *p == '\t')) p++;
                const char *q = p;
                while (q < end && *q != ' ' && *q != '\t') q++;
                if (q > p && q - p < 128 && !sj_push(l, sj_strn(p, (size_t)(q - p)))) break;
                p = tsd ? q : end; /* chrony, ntpd : le nom seul, pas les options */
            }
        }
        if (sj_len(l)) src = F[f];
        free(t);
    }
    if (l && !src) {
        sj_free(l);
        l = nullptr;
    }
    (void)(sj_set(o, "ntp_servers", l ? l : sj_null()) && sj_set(o, "ntp_source", src ? sj_str(src) : sj_null()));
}

/* Empreinte SHA-256 (hexadécimal majuscule, octets séparés par « : ») du premier certificat PEM. */
static sj *reglages_empreinte(const char *base, const char *ca_file)
{
    ge_ds pem = {0}, e = {0};
    sj *v = nullptr;
    if (st_tls_ca(base, ca_file, &pem, &e) == 1 && pem.len) {
        BIO *b = BIO_new_mem_buf(pem.s, (int)pem.len);
        X509 *x = b ? PEM_read_bio_X509(b, nullptr, nullptr, nullptr) : nullptr;
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int mn = 0;
        if (x && X509_digest(x, EVP_sha256(), md, &mn) == 1) {
            ge_ds h = {0};
            for (unsigned int i = 0; i < mn; i++) st_ds_printf(&h, "%s%02X", i ? ":" : "", md[i]);
            if (!h.oom) v = sj_strn(h.s ? h.s : "", h.len);
            ge_ds_free(&h);
        }
        X509_free(x);
        BIO_free(b);
    }
    ge_ds_free(&pem);
    ge_ds_free(&e);
    return v ? v : sj_null();
}

static void reglages_vue(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    const st_config *cfg = a->cfg;
    sj *o = sj_obj(), *t = sj_obj(), *p = sj_obj(), *prev = sj_arr(), *hubs = sj_arr();
    bool ok = o && t && p && prev && hubs;
    const char *lv = getenv("RUST_LOG");
    bool lv_ok = lv && *lv && strlen(lv) < 128 && ge_utf8_valid(lv, strlen(lv));
    ok = ok && sj_set(t, "log_level", sj_str(lv_ok ? lv : "info")) &&
         sj_set(t, "log_source", sj_str(lv_ok ? "RUST_LOG" : "défaut"));
    if (ok) {
        reglages_fuseau(t);
        reglages_ntp(t);
    }
    for (size_t i = 0; ok && i < cfg->n_pipelines; i++) {
        char *id = cfg->pipelines[i].id;
        sj *x = st_pair_proposals(cfg, &id, 1, true);
        /* Pendant la demande, montrer le modèle effectivement annoncé au hub. */
        const st_pairing_flow *flow = a->flow;
        for (size_t j = 0; x && flow && flow->extra && j < flow->np; j++) {
            if (strcmp(flow->pipelines[j], id)) continue;
            const sj *model = sj_at(sj_get(flow->extra, "receivers"), j);
            sj *rx = sj_get_mut(x, "receivers");
            if (model && sj_at(rx, 0)) {
                sj *copy = sj_clone(model);
                if (copy) {
                    sj_free(rx->a.v[0]);
                    rx->a.v[0] = copy;
                }
            }
            break;
        }
        if (!x || !sj_set(x, "pipeline", sj_str(id))) {
            sj_free(x);
            ok = false;
        } else {
            ok = sj_push(prev, x);
        }
    }
    for (size_t h = 0; ok && h < cfg->n_hub; h++) {
        const st_hub_config *x = &cfg->hub[h];
        sj *e = sj_obj();
        const char *pl = x->pipeline ? x->pipeline : cfg->n_pipelines ? cfg->pipelines[0].id : "";
        const sj *receipt = sj_get(sj_get(a->pair_book, "links"), pl);
        if (!pair_matches(a, x, receipt)) receipt = nullptr;
        if (!e || !sj_set(e, "pipeline", sj_str(pl)) || !sj_set(e, "url", sj_str(x->url ? x->url : "")) ||
            (receipt && (!sj_set(e, "verified", sj_bool(pair_bool(receipt, "verified"))) ||
                         !sj_set(e, "proposed", sj_str(pair_text(receipt, "proposed"))) ||
                         !sj_set(e, "mountpoint", sj_str(pair_text(receipt, "mountpoint"))))) ||
            !sj_set(e, "token", sj_bool(x->token_file != nullptr)) || !sj_set(e, "telemetry", sj_bool(x->telemetry)) ||
            !sj_set(e, "events", sj_bool(x->events)) || !sj_set(e, "reports", sj_bool(x->reports)) ||
            !sj_set(e, "metadata", sj_bool(x->metadata)) || !sj_set(e, "update", sj_bool(x->update)) ||
            !sj_set(e, "receiver_updates", sj_bool(x->receiver_updates)) ||
            !sj_set(e, "ca_sha256", x->ca_file ? reglages_empreinte(a->dir, x->ca_file) : sj_null())) {
            sj_free(e);
            ok = false;
        } else {
            ok = sj_push(hubs, e);
        }
    }
    sj *flow = gere(c) ? pair_view(a->flow) : sj_null();
    if (ok && gere(c)) ok = pair_kept_view(a, p);
    ok = ok && sj_set(p, "previews", prev) && (prev = nullptr, true) && sj_set(p, "hubs", hubs) && (hubs = nullptr, true) &&
         sj_set(p, "flow", flow) && (flow = nullptr, true) && sj_set(o, "technique", t) && (t = nullptr, true) &&
         sj_set(o, "pairing", p) && (p = nullptr, true);
    sj_free(prev);
    sj_free(hubs);
    sj_free(flow);
    sj_free(t);
    sj_free(p);
    if (ok) {
        json_resp(out, 200, o);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
    }
}

/* ==== Vigie, groupe « état » (pages État › Liaisons et État › Position) ======================= */

/* `POST /api/vigie/hub/relancer` (bouton « Relancer la liaison au hub ») : chaque liaison au hub
 * repart tout de suite (st_hub_link_relancer) ; la diffusion vers les rovers n'est pas touchée.
 * Demande la connexion ; ne change aucun réglage. 409 `no_hub` sans hub réglé. */
static void etat_hub_relancer(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    int64_t now = st_now_ms();
    size_t n = st_shared_hub_relancer(c->a->shared, now);
    if (!n) {
        err(out, 409, "no_hub", "aucun hub réglé : il n'y a pas de liaison à relancer", false);
        return;
    }
    fprintf(stderr, "hub : %zu liaison(s) relancée(s) depuis la page\n", n);
    sj *o = sj_obj();
    if (o && sj_set(o, "links", sj_u64(n)) && sj_set(o, "asked_ms", sj_i64(now))) {
        json_resp(out, 202, o);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", false);
    }
}

/* `GET /api/vigie/hub/relance` : résultat de la dernière relance de chaque liaison (`links[]`,
 * vide sans hub). */
static void etat_hub_relance(ctx_t *c, st_resp *out)
{
    sj *l = st_shared_hub_relance(c->a->shared), *o = l ? sj_obj() : nullptr;
    if (!o || !sj_set(o, "links", l)) {
        if (!o) sj_free(l);
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* ==== Vigie, page État › Position : demande de nouvelle moyenne au hub (propre au C) ===========
 * Document 23 (docs/contrat-api/23-demande-moyenne.md) : la Station demande au hub un nouveau levé
 * de 24 h de sa position, l'opérateur du hub l'accepte ou la refuse ; le hub ne lance rien seul. */
static const char *const MOYENNE_MOTIFS[] = {"antenna_moved", "antenna_replaced", "receiver_replaced", "other"};

/* Chaîne servie par la liaison n° i (`[[hub]] pipeline`, sinon la première chaîne). */
static const char *moyenne_chaine(const st_config *cfg, size_t i)
{
    if (i < cfg->n_hub && cfg->hub[i].pipeline) return cfg->hub[i].pipeline;
    return cfg->n_pipelines ? cfg->pipelines[0].id : "";
}

/* Commentaire : 280 octets UTF-8 au plus, une ligne, sans caractère de commande (C0, DEL, C1) ;
 * rend 1 s'il a un caractère visible, 0 s'il est vide ou blanc, -1 s'il est refusé. */
static int moyenne_commentaire(const char *p, size_t n)
{
    if (n > 280) return -1;
    const unsigned char *u = (const unsigned char *)p;
    bool visible = false;
    for (size_t i = 0; i < n; i++) {
        if (u[i] < 0x20 || u[i] == 0x7F) return -1;
        if (u[i] == 0xC2 && i + 1 < n && u[i + 1] >= 0x80 && u[i + 1] < 0xA0) return -1;
        if (u[i] > 0x20) visible = true;
    }
    return visible ? 1 : 0;
}

/* `GET /api/vigie/hub/moyenne` : état connu de chaque liaison (`links[]`, vide sans hub). Connecté :
 * relu auprès du hub (au plus toutes les 20 s), avec le commentaire et le motif du refus. */
static void etat_hub_moyenne(ctx_t *c, st_resp *out)
{
    bool details = gere(c);
    int64_t now = st_now_ms();
    sj *l = sj_arr(), *o = l ? sj_obj() : nullptr;
    bool ok = o != nullptr;
    for (size_t i = 0; ok; i++) {
        st_hub_link *h = st_shared_hub_link(c->a->shared, i);
        if (!h) break;
        if (details) (void)st_hub_link_moyenne_lire(h, now);
        sj *x = st_hub_link_moyenne_json(h, details);
        if (!x || !sj_set(x, "pipeline", sj_str(moyenne_chaine(c->a->cfg, i)))) {
            sj_free(x);
            ok = false;
        } else {
            ok = sj_push(l, x); /* x libéré si faux */
        }
    }
    if (!ok || !sj_set(o, "links", l)) {
        if (!ok || !o) sj_free(l);
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `POST /api/vigie/hub/moyenne` {"pipeline", "reason", "comment"} (bouton « Demander une nouvelle
 * moyenne au hub ») : connexion demandée ; 202 quand la demande part vers le hub (sa réponse se lit
 * par GET) ; 409 `no_hub` sans hub pour cette chaîne, `hub_not_linked` si la liaison n'est pas
 * reliée, `busy` si un échange est déjà en cours ; 422 `invalid_reason`, `invalid_comment`,
 * `invalid_pipeline`, `payload_fields`. */
static void etat_hub_moyenne_post(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    sj *b = c->r->body_n <= 16384 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    if (!b || b->kind != SJ_OBJ) {
        sj_free(b);
        err(out, 400, "invalid_json", "corps JSON illisible (objet attendu, 16 Kio au plus)", false);
        return;
    }
    size_t nk = 0;
    nk += sj_count_key(b, "pipeline") + sj_count_key(b, "reason") + sj_count_key(b, "comment");
    if (nk != b->o.n) {
        sj_free(b);
        err(out, 422, "payload_fields", "champs permis : pipeline, reason, comment", false);
        return;
    }
    const sj *pv = sj_get(b, "pipeline"), *rv = sj_get(b, "reason"), *cv = sj_get(b, "comment");
    const char *pp = nullptr, *rp = nullptr, *cp = nullptr;
    size_t pn = 0, rn = 0, cn = 0;
    if (pv && !sj_as_str(pv, &pp, &pn)) {
        sj_free(b);
        err(out, 422, "invalid_pipeline", "pipeline : chaîne attendue", false);
        return;
    }
    size_t motif = sizeof MOYENNE_MOTIFS / sizeof *MOYENNE_MOTIFS;
    if (rv && sj_as_str(rv, &rp, &rn))
        for (size_t k = 0; k < sizeof MOYENNE_MOTIFS / sizeof *MOYENNE_MOTIFS; k++)
            if (rn == strlen(MOYENNE_MOTIFS[k]) && memcmp(rp, MOYENNE_MOTIFS[k], rn) == 0) motif = k;
    if (motif == sizeof MOYENNE_MOTIFS / sizeof *MOYENNE_MOTIFS) {
        sj_free(b);
        err(out, 422, "invalid_reason", "reason : antenna_moved, antenna_replaced, receiver_replaced ou other", false);
        return;
    }
    int ct = 0;
    if (cv && (!sj_as_str(cv, &cp, &cn) || (ct = moyenne_commentaire(cp, cn)) < 0)) {
        sj_free(b);
        err(out, 422, "invalid_comment",
            "comment : 280 octets au plus, sur une ligne, sans caractère de commande", false);
        return;
    }
    char *comment = ct == 1 ? st_strndup(cp, cn) : nullptr;
    /* Liaison de la chaîne demandée (sans pipeline : la première liaison). */
    st_hub_link *h = nullptr;
    const char *chaine = nullptr;
    for (size_t i = 0; !h; i++) {
        st_hub_link *x = st_shared_hub_link(c->a->shared, i);
        if (!x) break;
        const char *ch = moyenne_chaine(c->a->cfg, i);
        if (!pp || (pn == strlen(ch) && memcmp(pp, ch, pn) == 0)) {
            h = x;
            chaine = ch;
        }
    }
    sj_free(b);
    if (ct == 1 && !comment) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    if (!h) {
        free(comment);
        err(out, 409, "no_hub", "aucun hub n'est réglé pour cette chaîne : la demande ne peut pas partir", false);
        return;
    }
    int64_t now = st_now_ms();
    int r = st_hub_link_moyenne_demander(h, MOYENNE_MOTIFS[motif], comment, now);
    free(comment);
    if (r == 1) {
        err(out, 409, "hub_not_linked", "la Station n'est pas reliée au hub en ce moment : réessayez quand la liaison est rétablie", true);
        return;
    }
    if (r == 2) {
        err(out, 409, "busy", "un échange avec le hub est déjà en cours pour cette demande", true);
        return;
    }
    if (r != 0) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    fprintf(stderr, "hub : demande de nouvelle moyenne envoyée depuis la page (chaîne %s, motif %s)\n", chaine,
            MOYENNE_MOTIFS[motif]);
    sj *o = sj_obj();
    if (o && sj_set(o, "pipeline", sj_str(chaine)) && sj_set(o, "asked_ms", sj_i64(now))) {
        json_resp(out, 202, o);
        hdr(out, "cache-control", "no-store");
    } else {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", false);
    }
}

/* Position déclarée de chaque chaîne (GET /api/position en précis), possédée ; nullptr si absente. */
static sj *etat_positions(st_api *a)
{
    sj *s = st_shared_snapshot(a->shared, st_now_ms());
    sj *v = s ? st_position_view(a->cfg, s, true) : nullptr;
    sj_free(s);
    return v;
}

typedef struct {
    st_api *a;
    const sj *pos;
    sj *arr;
    bool oom;
    int64_t now;
} etat_rovers_ctx;

static void etat_rover_cb(void *arg, const st_chaines_rover *r)
{
    etat_rovers_ctx *x = arg;
    if (x->oom) return;
    st_vigie_rover_in in = {.pipeline = r->pipeline, .mountpoint = r->mountpoint, .peer = r->peer,
                            .since_ms = r->since_ms, .gga = r->gga, .gga_n = r->gga_n, .gga_ms = r->gga_ms,
                            .wrote_obs = r->wrote_obs, .obs_age_ms = r->obs_age_ms};
    const sj *pipes = sj_get(x->pos, "pipelines");
    for (size_t i = 0; i < sj_len(pipes); i++) {
        const sj *p = sj_at(pipes, i), *llh = sj_get(p, "llh");
        const char *id;
        size_t idn;
        if (r->pipeline && sj_as_str(sj_get(p, "id"), &id, &idn) && idn == strlen(r->pipeline) &&
            !memcmp(id, r->pipeline, idn) && sj_len(llh) == 3 && sj_as_f64(sj_at(llh, 0), &in.base_lat) &&
            sj_as_f64(sj_at(llh, 1), &in.base_lon))
            in.has_base = true;
    }
    sj *o = st_vigie_rover(&in, x->a->rover_salt, x->now);
    if (!o || !sj_push(x->arr, o)) x->oom = true;
}

/* `GET /api/vigie/rovers` : rovers servis en ce moment par les casters locaux de la Station
 * (st_vigie_rover : identifiant masqué, solution et distance tirées de leur GGA, jamais leur
 * position) ; `local_casters` : sorties « caster local » réglées. Les rovers d'un caster extérieur
 * ne sont connus que de lui (`clients` de /api/status pour un caster local seulement). */
static void etat_rovers(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    if (!a->rover_salt) {
        uint64_t s = 0;
        if (getrandom(&s, sizeof s, 0) != (ssize_t)sizeof s) s = (uint64_t)st_now_ms() * 0x9E3779B97F4A7C15ull ^ (uint64_t)getpid();
        a->rover_salt = s ? s : 1;
    }
    size_t lc = 0;
    for (size_t i = 0; i < a->cfg->n_pipelines; i++)
        for (size_t j = 0; j < a->cfg->pipelines[i].n_outputs; j++)
            if (a->cfg->pipelines[i].outputs[j].kind == ST_OUT_NTRIP_CASTER) lc++;
    etat_rovers_ctx x = {.a = a, .pos = nullptr, .arr = sj_arr(), .now = st_now_ms()};
    sj *pos = a->rovers ? etat_positions(a) : nullptr;
    x.pos = pos;
    if (a->rovers && x.arr) a->rovers(a->rovers_arg, etat_rover_cb, &x);
    sj_free(pos);
    sj *o = x.arr && !x.oom ? sj_obj() : nullptr;
    if (!o || !sj_set(o, "rovers", x.arr) || !sj_set(o, "local_casters", sj_u64(lc)) ||
        !sj_set(o, "known", sj_bool(a->rovers != nullptr))) {
        if (!o) sj_free(x.arr);
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* Les rangs désignent les entrées et sorties de la chaîne, sans adresse ni contenu RTCM. */
static void etat_releves(ctx_t *c, st_resp *out)
{
    sj *v = st_shared_releves(c->a->shared);
    if (!v) {
        err(out, 500, "internal", "journal des relèves indisponible", true);
        return;
    }
    json_resp(out, 200, v);
    hdr(out, "cache-control", "no-store");
}

#include "st_permanence.h"

/* Aucun rafraîchissement périodique ni lecture de fichier pour la vue courante. */
static void permanence(ctx_t *c, st_resp *out)
{
    uint64_t days;
    if (!vigie_u64_param(c, out, "days", 0, &days)) return;
    size_t n = 0;
    const st_pipeline_status *ps = st_shared_pipelines(c->a->shared, &n);
    int64_t now = st_now_ms(), mono = st_mono_ms();
    sj *v = days ? st_vigie_dispo(c->a->vigie, 30, now) : st_shared_rtcm(c->a->shared);
    out->status = 200;
    hdr(out, "content-type", "text/html; charset=utf-8");
    hdr(out, "cache-control", "no-store");
    hdr(out, "content-security-policy", ST_CSP_VIGIE);
    hdr(out, "referrer-policy", "no-referrer");
    ge_ds *d = &out->body;
    ge_ds_cat(d, "<!doctype html><html lang=fr><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
              "<title>Continuité · Vigie</title><link rel=stylesheet href=/vigie/vigie.css>"
              "<body class=app><main style='max-width:60rem;margin:auto;padding:1rem;overflow-wrap:anywhere'>"
              "<nav class=tabs><a href=/vigie/accueil.html>Vigie</a><a href=/api/vigie/permanence>Maintenant</a>"
              "<a href='?days=30'>30 jours</a><a href=/vigie/etat-liaisons.html>Liaisons</a>"
              "<a href=/vigie/flux-qualite.html>Signal et multitrajets</a></nav>");
    if (days) st_ds_printf(d, "<h1>Continuité sur %llu jours UTC</h1><p>Intervalles de 10 s. Un envoi vers au moins "
                          "une destination suffit. Une base lente peut laisser des intervalles vides.</p>",
                          (unsigned long long)permanence_count(v, "days"));
    else ge_ds_cat(d, "<h1>État de la diffusion</h1><p>Relevé à l’ouverture. Une connexion ouverte ne garantit pas la réception chez le rover.</p>");
    if (!n || !v) ge_ds_cat(d, "<p>Relevé indisponible.</p>");
    for (size_t i = 0; v && i < n; i++) {
        ge_ds_cat(d, "<section class=p><h2>");
        permanence_id(d, ps[i].id);
        ge_ds_cat(d, "</h2>");
        if (days) permanence_history(d, permanence_find(sj_get(v, "chains"), "id", ps[i].id, SIZE_MAX));
        else permanence_live(d, &ps[i], v, mono, now);
        ge_ds_cat(d, "</section>");
    }
    ge_ds_cat(d, "</main></body></html>");
    sj_free(v);
}

/* GET /api/vigie/rtcm : état des écritures par type et par sortie, sans adresse,
 * identifiants de connexion, coordonnées ni contenu des trames. */
static void etat_rtcm(ctx_t *c, st_resp *out)
{
    sj *v = st_shared_rtcm(c->a->shared);
    if (!v) {
        err(out, 500, "internal", "relevé RTCM indisponible", true);
        return;
    }
    json_resp(out, 200, v);
    hdr(out, "cache-control", "no-store");
}

/* Relevé de l'historique de la référence : une fois, 5 min après le démarrage (la position déclarée
 * ne change qu'au redémarrage ; rien n'est écrit pendant un démarrage bref). */
static void etat_references_releve(st_api *a, int64_t now)
{
    if (a->refs_vues || now - st_shared_started_ms(a->shared) < ST_VIGIE_BUCKET_MS) return;
    a->refs_vues = true;
    sj *v = etat_positions(a);
    if (v && !st_vigie_refs_note(a->dir, v, now))
        fprintf(stderr, "vigie : historique de la référence non écrit (%s)\n", ST_VIGIE_REFS_FILE);
    sj_free(v);
}

/* `GET /api/vigie/references?chain=` : historique de la référence (st_vigie_refs) ; coordonnées
 * seulement pour un utilisateur connecté (comme /api/position). N'écrit rien. */
static void etat_references(ctx_t *c, st_resp *out)
{
    char *chain = query_get(c->r->query, "chain");
    sj *v = etat_positions(c->a);
    sj *o = st_vigie_refs(c->a->dir, chain, autorise(c), v);
    sj_free(v);
    free(chain);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* ==== Groupe « systeme » (pages Vigie Système : Sauvegardes, Mises à jour, Disques et données) ==== */

/* `POST /api/vigie/sauvegarde` {"why": "…"} (bouton « Créer une sauvegarde ») : connexion demandée ;
 * copie des réglages gardée sur le boîtier ; lance aussi la sauvegarde chiffrée quand `[backup]`
 * est réglé (`backup` : started, running, not_configured ou le texte de l'échec). */
static void vigie_sauvegarde_post(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    sj *b = c->r->body_n <= 4096 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    const char *why = "";
    size_t wn = 0;
    const sj *w = b && b->kind == SJ_OBJ ? sj_get(b, "why") : nullptr;
    bool good = b && b->kind == SJ_OBJ && (!w || w->kind == SJ_NULL || sj_as_str(w, &why, &wn));
    if (!good) {
        sj_free(b);
        err(out, 422, "backup_refused", "corps attendu : {\"why\": \"…\"}", false);
        return;
    }
    int status = 500;
    ge_ds e = {0};
    sj *o = st_vigie_sauvegarde(c->a->config_path, why, wn, st_now_ms(), ST_VIGIE_SAUVEGARDE_MIN_FREE, &status, &e);
    sj_free(b);
    if (!o) {
        err(out, status, status == 507 ? "backup_no_space" : status == 422 ? "backup_refused" : "backup_failed",
            e.s ? e.s : "sauvegarde impossible", false);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    const char *chiffree = "not_configured";
    ge_ds be = {0};
    int k = c->a->sd ? st_sd_backup_now(c->a->sd, &be) : -1;
    if (k == -2)
        chiffree = be.s ? be.s : "la sauvegarde chiffrée n'a pas pu démarrer";
    else if (k == 0)
        chiffree = "running";
    else if (k > 0)
        chiffree = "started";
    bool ok = sj_set(o, "backup", sj_str(chiffree));
    ge_ds_free(&be);
    if (!ok) {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", false);
        return;
    }
    fprintf(stderr, "réglages : sauvegarde créée depuis la page\n");
    json_resp(out, 201, o);
    hdr(out, "cache-control", "no-store");
}

/* Lecture d'une copie des réglages sans prendre le verrou d'écriture (une lecture ne laisse aucun
 * fichier `.station.toml.write.lock` derrière elle) : dossier ouvert sans lien symbolique, fichier
 * ordinaire à un seul lien, au plus ST_CONFIG_MAX_BYTES, en UTF-8. */
static int vigie_copie_lire(const char *config_path, const char *file, const char *name, ge_ds *out)
{
    size_t pn = (size_t)(file - config_path);
    char *parent = pn > 1 ? strndup(config_path, pn - 1) : strdup(pn == 1 ? "/" : ".");
    if (!parent) return -ENOMEM;
    int dir = st_ad_open(parent);
    free(parent);
    if (dir < 0) return dir;
    int fd = st_ad_read_child(dir, name);
    close(dir);
    if (fd < 0) return fd;
    ge_ds t = {0};
    ge_ds_catn(&t, "", 0);
    char buf[65536];
    int r = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0) {
            r = -errno;
            break;
        }
        if (n == 0) break;
        ge_ds_catn(&t, buf, (size_t)n);
        if (t.len > ST_CONFIG_MAX_BYTES) break;
    }
    close(fd);
    if (!r && (t.oom || t.len > ST_CONFIG_MAX_BYTES || !ge_utf8_valid(t.s, t.len))) r = -EINVAL;
    if (r) {
        ge_ds_free(&t);
        return r;
    }
    *out = t;
    return 0;
}

/* `GET /api/vigie/sauvegarde?name=` (bouton « Télécharger ») : une copie des réglages, connexion
 * demandée (même contenu que /api/settings/copy-diff). */
static void vigie_sauvegarde_get(ctx_t *c, st_resp *out)
{
    if (need_session(c, out)) return;
    char *name = query_get(c->r->query, "name");
    const char *slash = strrchr(c->a->config_path, '/');
    const char *file = slash ? slash + 1 : c->a->config_path;
    if (!name || !st_copy_name_ok(file, name)) {
        free(name);
        err(out, 400, "bad_query", "nom de copie invalide", false);
        return;
    }
    ge_ds t = {0};
    int r = vigie_copie_lire(c->a->config_path, file, name, &t);
    if (r) {
        ge_ds_free(&t);
        free(name);
        if (r == -ENOENT)
            err(out, 404, "not_found", "copie absente", false);
        else
            err(out, 500, "backup_unreadable", "copie illisible", false);
        return;
    }
    ge_ds disp = {0};
    st_ds_printf(&disp, "attachment; filename=\"%s\"", name);
    free(name);
    out->status = 200;
    hdr(out, "content-type", "text/plain; charset=utf-8");
    hdr(out, "cache-control", "no-store");
    hdr(out, "content-disposition", disp.s ? disp.s : "attachment");
    ge_ds_free(&disp);
    ge_ds_catn(&out->body, t.s ? t.s : "", t.len);
    ge_ds_free(&t);
}

/* Offre de mise à jour du hub (groupe « systeme », suites) : première liaison dont la ressource
 * `update` porte un `update_id` ; *etat : état de la mise à jour de cette liaison (ou de la première
 * liaison), possédé, sj_null() sans liaison. Rend l'offre {update_id, version, notes, not_before_utc,
 * not_after_utc} (possédée) ou sj_null() ; nullptr : mémoire épuisée. */
static sj *vigie_maj_offre(st_api *a, sj **etat)
{
    *etat = sj_null();
    sj *offre = sj_null();
    for (size_t i = 0; offre && *etat; i++) {
        st_hub_link *l = st_shared_hub_link(a->shared, i);
        if (!l) break;
        sj *st = st_hub_link_status(l);
        if (!st) continue;
        const sj *res = sj_get(sj_get(st, "resources"), "update");
        const sj *body = res ? sj_get(res, "body") : nullptr;
        int64_t id;
        bool has = body && sj_as_i64(sj_get(body, "update_id"), &id);
        if (has || sj_is_null(*etat)) {
            const sj *u = sj_get(st, "update");
            sj_free(*etat);
            *etat = u ? sj_clone(u) : sj_null();
        }
        if (has) {
            const sj *rel = sj_get(body, "release");
            sj *o = sj_obj();
            const sj *x;
            bool ok = o && sj_set(o, "update_id", sj_i64(id)) &&
                      sj_set(o, "version", (x = rel ? sj_get(rel, "version") : nullptr) ? sj_clone(x) : sj_null()) &&
                      sj_set(o, "notes", (x = rel ? sj_get(rel, "notes") : nullptr) ? sj_clone(x) : sj_null()) &&
                      sj_set(o, "not_before_utc", (x = sj_get(body, "not_before_utc")) ? sj_clone(x) : sj_null()) &&
                      sj_set(o, "not_after_utc", (x = sj_get(body, "not_after_utc")) ? sj_clone(x) : sj_null());
            sj_free(st);
            if (!ok) {
                sj_free(o);
                sj_free(*etat);
                *etat = nullptr;
                sj_free(offre);
                return nullptr;
            }
            sj_free(offre);
            return o;
        }
        sj_free(st);
    }
    if (!*etat) {
        sj_free(offre);
        return nullptr;
    }
    return offre;
}

/* `GET /api/vigie/maj` : historique des mises à jour du programme (page Mises à jour) ; groupe
 * « systeme » (suites) : offre du hub (`offer`), état de la mise à jour (`state`), préférences et
 * accord de la Station (`prefs`), nombre de liaisons au hub (`hubs`). */
static void vigie_maj(ctx_t *c, st_resp *out)
{
    sj *o = st_vigie_maj_history(mu_base(c->a), ST_VIGIE_MAJ_LIMIT);
    sj *etat = nullptr, *offre = o ? vigie_maj_offre(c->a, &etat) : nullptr;
    sj *reg = o ? st_vigie_settings_json(st_vigie_get_settings(c->a->vigie)) : nullptr, *prefs = sj_obj();
    size_t nh = 0;
    while (st_shared_hub_link(c->a->shared, nh)) nh++;
    static const char *const K[] = {"maj_canal", "maj_auto", "maj_creneau", "maj_accord"};
    bool ok = o && offre && etat && reg && prefs;
    for (size_t k = 0; ok && k < 4; k++) {
        const sj *x = sj_get(reg, K[k]);
        ok = sj_set(prefs, K[k], x ? sj_clone(x) : sj_null());
    }
    sj_free(reg);
    if (ok) {
        ok = sj_set(o, "offer", offre) && sj_set(o, "state", etat) && sj_set(o, "prefs", prefs) && sj_set(o, "hubs", sj_u64(nh));
        offre = etat = prefs = nullptr;
    }
    sj_free(offre);
    sj_free(etat);
    sj_free(prefs);
    if (!ok) {
        sj_free(o);
        o = nullptr;
    }
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `POST /api/vigie/maj` {"action": "installer" | "programmer" | "annuler", "update_id": N} (boutons
 * « Installer la … », « Programmer cette nuit à … » de la page Mises à jour) : connexion demandée ;
 * l'offre doit être celle que le hub propose maintenant. L'accord est gardé dans vigie.json, noté
 * au journal des états et des réglages ; la mise à jour elle-même reste celle du contrat 17
 * (vérification de la signature, A/B, retour arrière), prise au prochain passage (30 s au plus).
 * Rend la même réponse que GET. */
static void vigie_maj_post(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    sj *b = c->r->body_n <= 4096 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    const char *act = "";
    size_t an = 0;
    int64_t id = 0;
    bool good = b && b->kind == SJ_OBJ && sj_as_str(sj_get(b, "action"), &act, &an);
    bool annuler = good && an == 7 && !memcmp(act, "annuler", 7);
    bool installer = good && an == 9 && !memcmp(act, "installer", 9);
    bool programmer = good && an == 10 && !memcmp(act, "programmer", 10);
    good = good && (annuler || installer || programmer) && (annuler || (sj_as_i64(sj_get(b, "update_id"), &id) && id > 0));
    sj_free(b);
    if (!good) {
        err(out, 422, "update_refused",
            "corps attendu : {\"action\": \"installer\" | \"programmer\" | \"annuler\", \"update_id\": N}", false);
        return;
    }
    sj *patch = sj_obj(), *acc;
    if (!patch) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    if (annuler) {
        if (!sj_set(patch, "maj_accord", sj_null())) {
            sj_free(patch);
            err(out, 500, "internal", "mémoire épuisée", true);
            return;
        }
    } else {
        sj *etat = nullptr, *offre = vigie_maj_offre(c->a, &etat);
        sj_free(etat);
        int64_t oid = 0;
        const char *vp = nullptr;
        size_t vn = 0;
        if (!offre || sj_is_null(offre) || !sj_as_i64(sj_get(offre, "update_id"), &oid) || oid != id ||
            !sj_as_str(sj_get(offre, "version"), &vp, &vn)) {
            bool none = !offre || sj_is_null(offre);
            sj_free(offre);
            sj_free(patch);
            err(out, 409, none ? "no_offer" : "offer_changed",
                none ? "le hub ne propose aucune mise à jour en ce moment" : "l'offre du hub a changé : rechargez la page", false);
            return;
        }
        const st_vigie_settings *s = st_vigie_get_settings(c->a->vigie);
        int m = s->maj_creneau >= 0 ? s->maj_creneau : 180; /* « cette nuit à 03:00 » sans créneau choisi */
        char hm[16];
        snprintf(hm, sizeof hm, "%02d:%02d", m / 60, m % 60);
        acc = sj_obj();
        bool ok = acc && sj_set(acc, "update_id", sj_i64(id)) && sj_set(acc, "version", sj_strn(vp, vn)) &&
                  sj_set(acc, "creneau", programmer ? sj_str(hm) : sj_null());
        if (ok)
            ok = sj_set(patch, "maj_accord", acc); /* sj_set prend acc, même en cas d'échec */
        else
            sj_free(acc);
        sj_free(offre);
        if (!ok) {
            sj_free(patch);
            err(out, 500, "internal", "mémoire épuisée", true);
            return;
        }
    }
    ge_ds e = {0};
    bool ok = st_vigie_apply(c->a->vigie, patch, st_now_ms(), &e);
    sj_free(patch);
    if (!ok) {
        err(out, 422, "update_refused", e.s ? e.s : "accord refusé", false);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    fprintf(stderr, "mises à jour : %s depuis la page\n", annuler ? "accord retiré" : installer ? "installation demandée" : "installation programmée");
    vigie_maj(c, out);
}
