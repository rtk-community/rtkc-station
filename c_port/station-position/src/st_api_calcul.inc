/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Routes du calcul de la position (st_service.h), propres à la Station C. Incluses à la fin de st_api.c :
 * mêmes réponses et mêmes contrôles de connexion que les autres routes. La page n'envoie jamais de
 * coordonnées. */

/* ---- Ce que le service apprend de la Station ----------------------------------------------- */
#define CALCUL_SILENCE_MS 10000

static void calcul_diffusion(void *ctx, st_svc_diffusion *d)
{
    const st_api *a = ctx;
    size_t n = 0;
    const st_pipeline_status *p = a->shared ? st_shared_pipelines(a->shared, &n) : nullptr;
    int64_t t = st_mono_ms();
    *d = (st_svc_diffusion){0};
    for (size_t i = 0; p && i < n; i++) {
        if (p[i].has_last_obs_mono && t - p[i].last_obs_mono_ms > CALCUL_SILENCE_MS) d->retard = true;
        if (p[i].obs.has_latency_ms && p[i].obs.latency_ms > ST_LATENCY_WARN_MS) d->retard = true;
        for (size_t k = 0; k < p[i].n_outputs; k++) d->perdues += p[i].outputs[k].lagged_frames;
    }
}

static const st_pipeline *calcul_chaine(const st_api *a, const char *id)
{
    for (size_t i = 0; i < a->cfg->n_pipelines; i++)
        if (!strcmp(a->cfg->pipelines[i].id, id)) return &a->cfg->pipelines[i];
    return nullptr;
}

/* Une sortie RINEX quotidienne dont le pas divise 30 s, celle qui marche d'abord : la journée est extraite à
 * 30 s. */
static const st_output *calcul_sortie(const st_pipeline *p)
{
    const st_output *r = nullptr;
    for (size_t k = 0; p && k < p->n_outputs; k++) {
        const st_output *o = &p->outputs[k];
        long pas = lround(o->interval_s);
        if (o->kind == ST_OUT_RINEX && o->period == ST_RINEX_DAILY && fabs(o->interval_s - (double)pas) < 0.01 && pas > 0 &&
            30 % pas == 0 && (!r || !r->enabled))
            r = o;
    }
    return r;
}

static bool calcul_dossier_rinex(void *ctx, const char *pipeline, ge_ds *dir)
{
    const st_api *a = ctx;
    const st_output *o = calcul_sortie(calcul_chaine(a, pipeline));
    if (!o || !o->dir) return false;
    if (o->dir[0] == '/')
        ge_ds_cat(dir, o->dir);
    else
        st_ds_printf(dir, "%s/%s", a->dir, o->dir);
    return !dir->oom;
}

static const char *calcul_indisponible(const st_api *a);
static const st_pipeline *calcul_chaine_veillee(const st_api *a);
static sj *calcul_texte_ou_nul(const char *s);
static const st_pipeline *calcul_chaine(const st_api *a, const char *id);
static bool calcul_en_service(const st_pipeline *p, st_svc_position *pos);
static const char *calcul_refus_chaine(const st_pipeline *p);
static void calcul_antenne(const st_station_rewrite *s, char type[21], char radome[21]);
static const st_output *calcul_sortie(const st_pipeline *p);

static bool calcul_veille_occupe(void *ctx)
{
    const st_api *a = ctx;
    return a->veille && st_veille_travaille(a->veille);
}
static bool calcul_manuel_occupe(void *ctx)
{
    const st_api *a = ctx;
    return a->calcul && st_svc_travaille(a->calcul);
}

/* Ce qui empêche de surveiller cette chaîne ; nul : tout est là. */
static const char *calcul_refus_veille(const st_pipeline *p)
{
    const char *r = calcul_refus_chaine(p);
    return !r && (!p->enabled || !calcul_sortie(p)->enabled) ? "enregistrement_arrete" : r;
}

/* La chaîne surveillée : la première où tout est là. La même pour le calcul et pour les écarts. */
static const st_pipeline *calcul_chaine_veillee(const st_api *a)
{
    for (size_t i = 0; i < a->cfg->n_pipelines; i++)
        if (!calcul_refus_veille(&a->cfg->pipelines[i])) return &a->cfg->pipelines[i];
    return nullptr;
}

/* La première chaîne où tout est là, ou ce qui manque à la première. La surveillance n'allume jamais un
 * enregistrement. */
static const char *calcul_surveillee(void *ctx, st_svc_demande *d, ge_ds *dossier)
{
    st_api *a = ctx;
    const char *manque = calcul_indisponible(a);
    if (manque) return manque;
    const st_pipeline *p = calcul_chaine_veillee(a);
    if (!p || !calcul_dossier_rinex(a, p->id, dossier))
        return a->cfg->n_pipelines ? calcul_refus_veille(&a->cfg->pipelines[0]) : "chaine_inconnue";
    /* Valables jusqu'à l'appel suivant : la boucle est seule. */
    static char type[21], radome[21];
    calcul_antenne(&p->station, type, radome);
    const st_station_rewrite *s = &p->station;
    *d = (st_svc_demande){.pipeline = p->id, .antenne = type, .radome = radome, .serie = s->antenna_serial,
                          .recepteur = s->receiver, .hauteur_m = s->has_antenna_height ? s->antenna_height_m : 0};
    return nullptr;
}

/* La réserve de la carte pleine, comme pour les enregistrements. */
static bool calcul_place(void *ctx, const char *pipeline, uint64_t octets)
{
    const st_api *a = ctx;
    const st_place *place = a->shared ? st_shared_place(a->shared) : nullptr;
    const st_pipeline *p = calcul_chaine(a, pipeline);
    const st_output *o = calcul_sortie(p);
    return !place || !o || st_place_peut(place, pipeline, (size_t)(o - p->outputs), octets);
}

/* ---- Envoi au hub (contrat 24) : seulement dans une version dont le calcul a réussi son épreuve ----------- */
static st_hub_client *calcul_client(void *ctx, const char *pipeline)
{
    const st_api *a = ctx;
    const st_hub_config *h = hub_of(a->cfg, pipeline);
    if (!h) return nullptr;
    ge_ds err = {0};
    st_hub_client *c = st_hub_client_from_config(a->base, h, a->dir, &err);
    ge_ds_free(&err);
    return c;
}

/* Les champs que le calcul ne connaît pas. `diffusee` : écart à la position diffusée, ou nul. `jours` : la
 * surveillance, journées gardées ; 0 : position appliquée. */
static void calcul_deposer(st_api *a, const char *pipeline, sj *c, const char *applique_le, sj *diffusee, unsigned jours,
                           const char *etat)
{
    sj *serie = jours ? sj_obj() : sj_null();
    bool ok = c && serie && diffusee && (!jours || (sj_set(serie, "days", sj_u64(jours)) && sj_set(serie, "state", sj_str(etat)))) &&
              sj_set(c, "kind", sj_str(applique_le ? "applied" : "monitoring")) &&
              sj_set(c, "applied_at_utc", calcul_texte_ou_nul(applique_le));
    if (ok) ok = sj_set(c, "from_broadcast", diffusee), diffusee = nullptr;
    if (ok) ok = sj_set(c, "series", serie), serie = nullptr;
    ok = ok && sj_set(c, "software_version", sj_str(ST_VERSION));
    sj_free(diffusee);
    sj_free(serie);
    if (ok)
        (void)st_envoi_deposer(a->envoi, pipeline, c);
    else
        sj_free(c);
}

/* Écart d'une position (ITRF2020 hors d'Europe, ETRF2000 en Europe) à la position diffusée de la chaîne. */
static bool calcul_ecart(const st_pipeline *p, const double itrf[3], const double *etrf, double *plat, double *haut)
{
    st_svc_position service;
    if (!p || !calcul_en_service(p, &service)) return false;
    bool europe = !strncmp(service.repere, "ETRF", 4) || !strncmp(service.repere, "ETRS", 4) || !strncmp(service.repere, "RGF93", 5);
    const double *x = europe ? etrf : itrf;
    if (!x) return false;
    double e, n;
    gc_enu_delta((gc_ecef){service.ecef_m[0], service.ecef_m[1], service.ecef_m[2]}, (gc_ecef){x[0], x[1], x[2]}, &e, &n, haut);
    *plat = hypot(e, n);
    return true;
}

static void calcul_journee_envoyee(void *ctx, const st_svc *svc, const st_svc_demande *d, unsigned retenues, const char *etat)
{
    st_api *a = ctx;
    if (!a->envoi) return;
    sj *c = st_svc_envoi(svc, true);
    if (!c) c = st_svc_envoi(svc, false);
    if (!c) return;
    bool retenu = false;
    (void)sj_as_bool(sj_get(c, "retained"), &retenu);
    sj *ecart = sj_null();
    st_svc_bilan b;
    st_svc_resume(svc, &b);
    double plat, haut;
    if (retenu && calcul_ecart(calcul_chaine(a, d->pipeline), b.itrf_m, b.etrf ? b.etrf_m : nullptr, &plat, &haut)) {
        sj_free(ecart);
        ecart = sj_obj();
        if (ecart && !(sj_set(ecart, "horizontal_m", sj_f64(plat)) && sj_set(ecart, "up_m", sj_f64(haut)))) {
            sj_free(ecart);
            ecart = nullptr;
        }
    }
    /* Journée écartée comprise : la suite compte au moins elle. */
    /* Le contrat ne connaît pas « plaque inconnue » : rien n'est jugé. */
    calcul_deposer(a, d->pipeline, c, nullptr, ecart, retenues ? retenues : 1,
                   !strcmp(etat, "plate_unknown") ? "not_enough" : etat);
}

/* La position vient d'être écrite : la dire au hub. La file est sur la carte, elle survit à la relance. */
static void calcul_applique_envoyee(st_api *a, const char *pipeline, bool final)
{
    if (!a->envoi) return;
    sj *c = st_svc_envoi(a->calcul, final);
    if (!c) return;
    time_t t = time(nullptr);
    struct tm tm;
    char quand[32] = "";
    if (gmtime_r(&t, &tm)) (void)strftime(quand, sizeof quand, "%Y-%m-%dT%H:%M:%SZ", &tm);
    calcul_deposer(a, pipeline, c, quand, sj_null(), 0, nullptr);
}

/* La position diffusée par la chaîne surveillée, si elle est donnée en Europe. */
static bool calcul_diffusee(void *ctx, double etrf[3])
{
    st_svc_position s;
    if (!calcul_en_service(calcul_chaine_veillee(ctx), &s) ||
        (strncmp(s.repere, "ETRF", 4) && strncmp(s.repere, "ETRS", 4) && strncmp(s.repere, "RGF93", 5)))
        return false;
    memcpy(etrf, s.ecef_m, sizeof s.ecef_m);
    return true;
}

static st_svc *calcul_nouveau(st_api *a)
{
    ge_ds d = {0};
    st_ds_printf(&d, "%s/position", mu_base(a));
    const st_svc_env env = {.diffusion = calcul_diffusion, .dossier_rinex = calcul_dossier_rinex, .ctx = a,
                            .programme = "/proc/self/exe", .pride_moteur = ST_PRIDE_MOTEUR, .pride_echange = ST_PRIDE_ECHANGE,
                            .seuil_eprouve = ST_PRIDE_EPROUVE != 0,
                            .pride_sortie = ST_PRIDE_SORTIE, .occupe = calcul_veille_occupe};
    st_svc *s = d.oom ? nullptr : st_svc_new(a->base, d.s, &env);
    if (s && st_svc_possible(s)) {
        const st_veille_env ve = {.chaine = calcul_surveillee, .place = calcul_place, .manuel_occupe = calcul_manuel_occupe,
                                  .calculee = calcul_journee_envoyee,
                                  .diffusee = calcul_diffusee, .ctx = a};
        ge_ds v = {0};
        st_ds_printf(&v, "%s/surveillance", d.s);
        if (!v.oom) a->veille = st_veille_new(a->base, v.s, &env, &ve);
        ge_ds_free(&v);
        if (ST_LEVE_NIVEAU <= 2) {
            const st_envoi_env ee = {.client = calcul_client, .ctx = a};
            a->envoi = st_envoi_new(a->base, d.s, &ee);
        }
    }
    ge_ds_free(&d);
    return s;
}

/* ---- Installation de PRIDE depuis la page --------------------------------------------------- */
/* La Station ne peut rien installer : elle dépose une demande, et une unité systemd posée par l'installateur
 * (deploy/station/install.sh) lance « rtkc-pride installer » en administrateur, sans aucun paramètre venu d'ici.
 * RTKC_PRIDE_RACINE : préfixe des essais, comme dans rtkc-pride. */
#define CALCUL_UNITE "/etc/systemd/system/rtkc-pride-install.path"
#define CALCUL_ETAT "/var/lib/rtkc-pride-install/etat"

static void calcul_chemin(const char *chemin, ge_ds *out)
{
    const char *racine = getenv("RTKC_PRIDE_RACINE");
    st_ds_printf(out, "%s%s", racine ? racine : "", chemin);
}

static bool calcul_installable(void)
{
    ge_ds c = {0};
    calcul_chemin(CALCUL_UNITE, &c);
    struct stat s;
    bool la = !c.oom && stat(c.s, &s) == 0;
    ge_ds_free(&c);
    return la;
}

/* « en_cours », « attente » (sans internet), « echec » ou « fait », écrit par l'unité ; nul : rien. Une demande pas encore prise compte comme
 * en cours. */
static const char *calcul_installation(const st_api *a)
{
    ge_ds c = {0}, d = {0};
    calcul_chemin(CALCUL_ETAT, &c);
    st_ds_printf(&d, "%s/pride-install/demande", mu_base(a));
    struct stat s;
    const char *r = !d.oom && stat(d.s, &s) == 0 ? "en_cours" : nullptr;
    int fd = r || c.oom ? -1 : open(c.s, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
        char t[16] = "";
        ssize_t n = read(fd, t, sizeof t - 1);
        close(fd);
        if (n > 0) r = !strncmp(t, "en_cours", 8) ? "en_cours" : !strncmp(t, "echec", 5) ? "echec" : !strncmp(t, "attente", 7) ? "attente" : !strncmp(t, "fait", 4) ? "fait" : nullptr;
    }
    ge_ds_free(&c);
    ge_ds_free(&d);
    return r;
}

/* ---- Ce qui manque pour calculer ------------------------------------------------------------ */
/* Code court, ou nul. Toute la Station d'abord, puis la chaîne. */
static const char *calcul_indisponible(const st_api *a)
{
    const char *oom = getenv("STATION_OOM");
    if (!a->calcul || !st_svc_possible(a->calcul)) return "disque";
    if (!oom || strcmp(oom, "continue") != 0) return "unite_ancienne";
    return nullptr;
}

/* Type et radôme du réglage « antenna » (« TRM57971.00     NONE ») ; vide : aucune antenne utilisable. */
static void calcul_antenne(const st_station_rewrite *s, char type[21], char radome[21])
{
    type[0] = radome[0] = '\0';
    const char *p = s->antenna;
    if (!p) return;
    while (*p == ' ') p++;
    size_t n = strcspn(p, " ");
    if (!n || n > 20 || !strncmp(p, "ADVNULLANTENNA", 14)) return;
    memcpy(type, p, n);
    type[n] = '\0';
    p += n;
    while (*p == ' ') p++;
    n = strcspn(p, " ");
    if (n && n <= 20 && strncmp(p, "NONE", n) != 0) {
        memcpy(radome, p, n);
        radome[n] = '\0';
    }
}

static const char *calcul_refus_chaine(const st_pipeline *p)
{
    if (!p) return "chaine_inconnue";
    bool propre = false;
    for (size_t i = 0; i < p->n_inputs; i++)
        if (p->inputs[i].role == ST_ROLE_RECEIVER && p->inputs[i].kind != ST_IN_NTRIP && p->inputs[i].kind != ST_IN_CHAIN)
            propre = true;
    if (!propre) return "chaine_externe";
    char type[21], radome[21];
    if (!p->has_station) return "antenne_absente";
    calcul_antenne(&p->station, type, radome);
    if (!type[0]) return "antenne_absente";
    if (!calcul_sortie(p)) return "enregistrement_absent";
    return nullptr;
}

/* ---- Réponse -------------------------------------------------------------------------------- */
/* Sans connexion : ni coordonnées, ni écarts à la position (ils la diraient). */
static void calcul_cacher(sj *o)
{
    static const char *const RESULTATS[] = {"resultat", "resultat_final"};
    static const char *const CACHES[] = {"itrf2020", "etrf2000", "mesures_n", "check_retained_enu",
                                         "check_retained_minus_last_enu"};
    for (size_t k = 0; k < 2; k++) {
        sj *r = sj_get_mut(o, RESULTATS[k]);
        for (size_t i = 0; r && r->kind == SJ_OBJ && i < sizeof CACHES / sizeof *CACHES; i++) sj_remove(r, CACHES[i]);
    }
    (void)sj_set(o, "applique", sj_null());
    (void)sj_set(o, "provenance", sj_null());
    (void)sj_set(o, "jugement", sj_null()); /* sa phrase peut donner un écart */
    (void)sj_set(o, "envoi", sj_null()); /* le contrôle du hub donne des écarts */
    sj *v = sj_get_mut(o, "surveillance");
    if (v && v->kind == SJ_OBJ) {
        (void)sj_set(v, "jours", sj_arr());
        (void)sj_set(v, "dernier", sj_null());
    }
}

static sj *calcul_raisons(const st_svc *s)
{
    sj *o = sj_obj();
    const char *fr = st_svc_raison(s, false), *en = st_svc_raison(s, true);
    if (o && sj_set(o, "fr", fr ? sj_str(fr) : sj_null()) && sj_set(o, "en", en ? sj_str(en) : sj_null())) return o;
    sj_free(o);
    return nullptr;
}

static sj *calcul_jugement(const st_svc *s)
{
    ge_ds fr = {0}, en = {0};
    bool a = st_svc_jugement(s, false, &fr), b = st_svc_jugement(s, true, &en);
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "fr", a ? sj_str(fr.s) : sj_null()) && sj_set(o, "en", b ? sj_str(en.s) : sj_null());
    ge_ds_free(&fr);
    ge_ds_free(&en);
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

static sj *calcul_chaines(const st_api *a)
{
    sj *l = sj_arr();
    for (size_t i = 0; l && i < a->cfg->n_pipelines; i++) {
        const st_pipeline *p = &a->cfg->pipelines[i];
        const char *refus = calcul_refus_chaine(p);
        char type[21] = "", radome[21] = "";
        if (p->has_station) calcul_antenne(&p->station, type, radome);
        sj *o = sj_obj();
        bool ok = o && sj_set(o, "id", sj_str(p->id)) && sj_set(o, "raison", refus ? sj_str(refus) : sj_null()) &&
                  sj_set(o, "antenne", sj_str(type)) && sj_set(o, "radome", sj_str(radome)) &&
                  sj_set(o, "hauteur_m", sj_f64(p->has_station && p->station.has_antenna_height ? p->station.antenna_height_m : 0)) &&
                  sj_push(l, o);
        if (!ok) {
            sj_free(o);
            sj_free(l);
            return nullptr;
        }
    }
    return l;
}

/* La dernière journée de la suite, et son écart à la position diffusée : jamais de coordonnée. */
static sj *calcul_dernier(const st_api *a, const sj *vue)
{
    const sj *jours = sj_get(vue, "jours");
    size_t n = jours ? sj_len(jours) : 0;
    if (!n) return sj_null();
    const sj *j = sj_at(jours, n - 1);
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "jour", sj_clone(sj_get(j, "jour"))) && sj_set(o, "retenu", sj_clone(sj_get(j, "retenu"))) &&
              sj_set(o, "pride", sj_clone(sj_get(j, "pride")));
    const st_pipeline *p = calcul_chaine_veillee(a);
    st_svc_position service;
    if (ok && p && calcul_en_service(p, &service)) {
        bool europe = !strncmp(service.repere, "ETRF", 4) || !strncmp(service.repere, "ETRS", 4) || !strncmp(service.repere, "RGF93", 5);
        const sj *v = sj_get(j, europe ? "etrf2000" : "itrf2020");
        double x[3];
        if (v && sj_len(v) == 3 && sj_as_f64(sj_at(v, 0), &x[0]) && sj_as_f64(sj_at(v, 1), &x[1]) && sj_as_f64(sj_at(v, 2), &x[2])) {
            double e, nn, u;
            gc_enu_delta((gc_ecef){service.ecef_m[0], service.ecef_m[1], service.ecef_m[2]}, (gc_ecef){x[0], x[1], x[2]}, &e, &nn, &u);
            ok = sj_set(o, "plat_m", sj_f64(hypot(e, nn))) && sj_set(o, "haut_m", sj_f64(u));
        }
    }
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* `GET /api/position/calcul` */
static void calcul_vue(ctx_t *c, st_resp *out)
{
    st_api *a = c->a;
    ge_ds t = {0};
    sj *o = a->calcul && st_svc_json(a->calcul, &t) ? sj_parse(t.s, t.len) : nullptr;
    ge_ds_free(&t);
    if (!o) o = sj_obj();
    bool ok = o != nullptr;
    if (ok && a->calcul) {
        st_prod_avance av;
        st_svc_avancement(a->calcul, &av);
        sj *pride = sj_obj(), *avance = av.en_cours ? sj_obj() : sj_null();
        ok = pride && avance &&
             sj_set(pride, "allume", sj_bool(st_svc_pride_allume(a->calcul))) &&
             sj_set(pride, "installe", sj_bool(st_svc_pride_installe(a->calcul))) &&
             sj_set(pride, "installable", sj_bool(calcul_installable())) &&
             sj_set(pride, "installation", calcul_texte_ou_nul(calcul_installation(a))) &&
             (!av.en_cours || (sj_set(avance, "n", sj_u64(av.n)) && sj_set(avance, "total", sj_u64(av.total))));
        if (ok) {
            ok = sj_set(o, "pride", pride);
            ok = sj_set(o, "avancement", avance) && ok;
            ok = ok && sj_set(o, "raison_texte", calcul_raisons(a->calcul)) && sj_set(o, "jugement", calcul_jugement(a->calcul));
        } else {
            sj_free(pride);
            sj_free(avance);
        }
    }
    const char *bloque = calcul_indisponible(a);
    sj *veille = a->veille ? st_veille_vue(a->veille) : nullptr;
    if (veille) (void)sj_set(veille, "dernier", calcul_dernier(a, veille));
    ok = ok && sj_set(o, "surveillance", veille ? veille : sj_null());
    ok = ok && sj_set(o, "envoi", a->envoi ? st_envoi_vue(a->envoi) : sj_null());
    ok = ok && sj_set(o, "hub", sj_bool(a->cfg->n_hub > 0));
    ok = ok && sj_set(o, "indisponible", bloque ? sj_str(bloque) : sj_null()) && sj_set(o, "chaines", calcul_chaines(a)) &&
         sj_set(o, "niveau", sj_u64(ST_LEVE_NIVEAU)) && sj_set(o, "gere", sj_bool(autorise(c)));
    if (!ok) {
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    if (!autorise(c)) calcul_cacher(o);
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* Corps JSON : objet de 4 Kio au plus, sans clé inconnue ni en double. */
static sj *calcul_corps(ctx_t *c, st_resp *out, const char *const *cles)
{
    if (need_login(c, out)) return nullptr;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return nullptr;
    }
    sj *o = c->r->body_n <= 4096 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    bool ok = o && o->kind == SJ_OBJ;
    size_t vues = 0;
    for (size_t k = 0; ok && cles[k]; k++) {
        ok = sj_count_key(o, cles[k]) <= 1;
        vues += sj_count_key(o, cles[k]);
    }
    if (ok && vues == sj_len(o)) return o;
    sj_free(o);
    err(out, 422, "corps_invalide", "demande refusée", false);
    return nullptr;
}

typedef struct {
    const char *code;
    int statut;
    const char *fr, *en;
} calcul_erreur;

static void calcul_refuser(st_resp *out, const char *code)
{
    static const calcul_erreur T[] = {
        {"chaine_inconnue", 404, "cette chaîne n'existe pas", "this chain does not exist"},
        {"jour_inconnu", 404, "jour refusé", "day refused"},
        {"calcul_en_cours", 409, "un calcul est déjà en cours", "a computation is already running"},
        {"unite_ancienne", 409, "relancez l'installateur une fois pour permettre ce calcul",
         "run the installer once to allow this computation"},
        {"disque", 409, "le dossier du calcul n'est pas utilisable", "the computation folder cannot be used"},
        {"antenne_absente", 422, "aucune antenne étalonnée n'est déclarée", "no calibrated antenna is declared"},
        {"enregistrement_absent", 422, "aucun enregistrement quotidien des mesures", "no daily recording of the measurements"},
        {"chaine_externe", 422, "cette chaîne reçoit les mesures d'une autre base", "this chain receives another base's measurements"},
    };
    for (size_t k = 0; k < sizeof T / sizeof *T; k++)
        if (!strcmp(code, T[k].code)) {
            sj *o = sj_obj();
            if (o && sj_set(o, "error", sj_str(T[k].fr)) && sj_set(o, "error_en", sj_str(T[k].en)) && sj_set(o, "code", sj_str(code)) &&
                sj_set(o, "retryable", sj_bool(false)) && sj_set(o, "retry_after_s", sj_null()) && sj_set(o, "request_id", sj_null())) {
                json_resp(out, T[k].statut, o);
                hdr(out, "cache-control", "no-store");
                return;
            }
            sj_free(o);
        }
    err(out, 500, "internal", "mémoire épuisée", true);
}

/* Sans « jour » : la veille si sa journée est là, sinon le prochain jour entier. */
static bool calcul_jour(const sj *v, const st_api *a, const char *pipeline, int64_t maintenant_ms, int64_t *jour)
{
    const long MJD_1970 = 40587;
    int64_t aujourdhui = maintenant_ms / 86400000;
    if (v && !sj_is_null(v)) {
        const char *p;
        size_t n;
        char t[11];
        unsigned m, d;
        int an, lu = 0;
        long mjd;
        if (!sj_as_str(v, &p, &n) || n != 10) return false;
        memcpy(t, p, 10);
        t[10] = '\0';
        if (sscanf(t, "%4d-%2u-%2u%n", &an, &m, &d, &lu) != 3 || lu != 10 || !st_pride_mjd(an, m, d, &mjd)) return false;
        *jour = mjd - MJD_1970;
        return *jour >= aujourdhui - 24 && *jour <= aujourdhui + 1;
    }
    *jour = aujourdhui + 1;
    ge_ds dir = {0};
    if (calcul_dossier_rinex((void *)(uintptr_t)a, pipeline, &dir)) {
        int64_t an;
        uint32_t m, d;
        ge_civil_from_days(aujourdhui - 1, &an, &m, &d);
        st_ds_printf(&dir, "/%04d%02u%02u", (int)an, (unsigned)m, (unsigned)d);
        struct stat s;
        if (!dir.oom && stat(dir.s, &s) == 0 && S_ISDIR(s.st_mode)) *jour = aujourdhui - 1;
    }
    ge_ds_free(&dir);
    return true;
}

/* `POST /api/position/calcul/lancer` : {"pipeline", "jour"?, "final"?, "antenne_en_place"?} */
static void calcul_lancer(ctx_t *c, st_resp *out)
{
    static const char *const CLES[] = {"pipeline", "jour", "final", "antenne_en_place", nullptr};
    st_api *a = c->a;
    sj *q = calcul_corps(c, out, CLES);
    if (!q) return;
    const char *p;
    size_t n;
    char pipeline[33] = "";
    bool final = false, en_place = false;
    if (!sj_as_str(sj_get(q, "pipeline"), &p, &n) || !n || n >= sizeof pipeline ||
        (sj_get(q, "final") && !sj_as_bool(sj_get(q, "final"), &final)) ||
        (sj_get(q, "antenne_en_place") && !sj_as_bool(sj_get(q, "antenne_en_place"), &en_place))) {
        err(out, 422, "corps_invalide", "demande refusée", false);
        sj_free(q);
        return;
    }
    memcpy(pipeline, p, n);
    const st_pipeline *chaine = calcul_chaine(a, pipeline);
    const char *refus = calcul_indisponible(a);
    if (!refus) refus = calcul_refus_chaine(chaine);
    int64_t jour = 0;
    if (!refus && !calcul_jour(sj_get(q, "jour"), a, pipeline, st_now_ms(), &jour)) refus = "jour_inconnu";
    sj_free(q);
    if (refus) {
        calcul_refuser(out, refus);
        return;
    }
    const st_station_rewrite *s = &chaine->station;
    char type[21], radome[21];
    calcul_antenne(s, type, radome);
    const st_svc_demande d = {.pipeline = pipeline, .jour = jour, .final = final, .antenne = type, .radome = radome,
                              .serie = s->antenna_serial, .recepteur = s->receiver,
                              .hauteur_m = s->has_antenna_height ? s->antenna_height_m : 0, .antenne_en_place = en_place};
    if (a->veille) st_veille_ceder(a->veille);
    switch (st_svc_lancer(a->calcul, &d)) {
    case ST_SVC_OK:
        calcul_vue(c, out);
        out->status = 202;
        return;
    case ST_SVC_EN_COURS: calcul_refuser(out, "calcul_en_cours"); return;
    case ST_SVC_INVALIDE: err(out, 422, "corps_invalide", "demande refusée (antenne ou hauteur)", false); return;
    case ST_SVC_PANNE: calcul_refuser(out, "disque"); return;
    }
}

/* `POST /api/position/calcul/arreter` : {} ; sans effet s'il n'y a rien à arrêter. */
static void calcul_arreter(ctx_t *c, st_resp *out)
{
    static const char *const CLES[] = {nullptr};
    sj *q = calcul_corps(c, out, CLES);
    if (!q) return;
    sj_free(q);
    if (c->a->calcul) st_svc_arreter(c->a->calcul);
    calcul_vue(c, out);
}

/* `POST /api/position/calcul/pride` : {"allume": bool} */
static void calcul_pride(ctx_t *c, st_resp *out)
{
    static const char *const CLES[] = {"allume", nullptr};
    sj *q = calcul_corps(c, out, CLES);
    if (!q) return;
    bool allume;
    bool lu = sj_as_bool(sj_get(q, "allume"), &allume);
    sj_free(q);
    if (!lu) err(out, 422, "corps_invalide", "demande refusée", false);
    else if (!c->a->calcul || !st_svc_possible(c->a->calcul) || !st_svc_pride_regler(c->a->calcul, allume)) calcul_refuser(out, "disque");
    else calcul_vue(c, out);
}

/* ---- Appliquer, remettre ------------------------------------------------------------------------ */
static void calcul_non(st_resp *out, int statut, const char *code, const char *fr, const char *en)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "error", sj_str(fr)) && sj_set(o, "error_en", sj_str(en)) && sj_set(o, "code", sj_str(code)) &&
        sj_set(o, "retryable", sj_bool(false)) && sj_set(o, "retry_after_s", sj_null()) && sj_set(o, "request_id", sj_null())) {
        json_resp(out, statut, o);
        hdr(out, "cache-control", "no-store");
        return;
    }
    sj_free(o);
    err(out, 500, "internal", "mémoire épuisée", true);
}

/* Position en service d'une chaîne, telle que station.toml la porte ; faux : aucune. */
static bool calcul_en_service(const st_pipeline *p, st_svc_position *pos)
{
    *pos = (st_svc_position){0};
    if (!p || !p->has_station || !st_station_position_ecef(&p->station, pos->ecef_m)) return false;
    snprintf(pos->repere, sizeof pos->repere, "%s", p->station.frame ? p->station.frame : "");
    snprintf(pos->origine, sizeof pos->origine, "%s", p->station.origin ? p->station.origin : "");
    pos->pco = p->station.has_pco;
    if (pos->pco) memcpy(pos->pco_mm, p->station.antenna_pco_l1_neu_mm, sizeof pos->pco_mm);
    return true;
}

static sj *calcul_trois(const double v[3])
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < 3; k++)
        if (!sj_push(a, sj_f64(v[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

static sj *calcul_texte_ou_nul(const char *s) { return s && *s ? sj_str(s) : sj_null(); }

/* Les changements de station.toml d'une nouvelle position. La table de l'antenne n'est réécrite que si le
 * décalage L1 change : « antenna_set » remplace tout, chaque champ en place est donc repris. */
static size_t calcul_changements(const st_pipeline *p, const st_svc_position *pos, bool pco_change, st_change out[2])
{
    size_t n = 0;
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "op", sj_str("position_set")) && sj_set(o, "pipeline", sj_str(p->id)) &&
              sj_set(o, "ecef", calcul_trois(pos->ecef_m)) && sj_set(o, "frame", calcul_texte_ou_nul(pos->repere)) &&
              sj_set(o, "origin", calcul_texte_ou_nul(pos->origine)) && st_change_from_json(o, &out[0]);
    sj_free(o);
    if (!ok) return 0;
    n = 1;
    if (!pco_change) return n;
    const st_station_rewrite *s = &p->station;
    o = sj_obj();
    ok = o && sj_set(o, "op", sj_str("antenna_set")) && sj_set(o, "pipeline", sj_str(p->id)) &&
         sj_set(o, "antenna", calcul_texte_ou_nul(s->antenna)) && sj_set(o, "antenna_serial", calcul_texte_ou_nul(s->antenna_serial)) &&
         sj_set(o, "antenna_group", calcul_texte_ou_nul(s->antenna_group)) &&
         sj_set(o, "antenna_height_m", s->has_antenna_height ? sj_f64(s->antenna_height_m) : sj_null()) &&
         sj_set(o, "pco_l1_neu_mm", pos->pco ? calcul_trois(pos->pco_mm) : sj_null()) && st_change_from_json(o, &out[1]);
    sj_free(o);
    if (ok) return 2;
    st_change_free(&out[0]);
    return 0;
}

static bool calcul_maj_en_attente(const st_api *a)
{
    ge_ds p = {0};
    st_ds_printf(&p, "%s/bin/pending.json", st_sd_state_dir(a->sd));
    struct stat s;
    bool la = !p.oom && stat(p.s, &s) == 0;
    ge_ds_free(&p);
    return la;
}

/* Écrit station.toml et annonce la relance, comme un réglage. `avant_ecriture` note l'état d'abord. */
static void calcul_ecrire(ctx_t *c, st_resp *out, st_change *chs, size_t n, bool (*avant_ecriture)(void *), void *arg,
                          const char *cause)
{
    st_api *a = c->a;
    if (st_sd_maint_busy(a->sd) || calcul_maj_en_attente(a)) {
        calcul_non(out, 409, "calcul_indisponible", "une mise à jour ou un réglage du récepteur est en cours, réessayez ensuite",
                   "an update or a receiver setup is in progress, try again afterwards");
        return;
    }
    if (!write_permit(out, "restart_pending", "un changement vient d'être enregistré : la station redémarre, rechargez la page"))
        return;
    ge_ds backup = {0}, what = {0}, e = {0};
    int r = -1;
    if (avant_ecriture(arg))
        r = st_settings_rewrite_many(a->config_path, edition_mode_of(a), chs, n, nullptr, 0, &backup, &what, &e);
    if (r) {
        st_write_permit_release();
        reglage_refuse(out, r, &e);
    } else {
        reglages_fait(c, out, what.s ? what.s : "", backup.s ? backup.s : "", cause, "changement de réglage", false);
    }
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&e);
}

typedef struct {
    st_svc *s;
    bool final;
    const st_svc_position *apres, *avant;
} calcul_note;

static bool calcul_noter(void *arg)
{
    const calcul_note *n = arg;
    return st_svc_appliquer(n->s, n->final, n->apres, n->avant);
}

static bool calcul_oublier(void *arg) { return st_svc_remise_faite(arg); }

/* La base a-t-elle bougé depuis la journée ? Écart à plat entre la position autonome actuelle (mesurée autour de
 * la position déclarée) et la position calculée. */
static bool calcul_deplacee(const st_api *a, const st_pipeline *p, const double nouvelle[3], bool *connue)
{
    double declaree[3];
    size_t n = 0;
    const st_pipeline_status *s = a->shared ? st_shared_pipelines(a->shared, &n) : nullptr;
    *connue = false;
    if (!p->has_station || !st_station_position_ecef(&p->station, declaree)) return false;
    for (size_t i = 0; s && i < n; i++) {
        if (strcmp(s[i].id, p->id) != 0 || !s[i].has_autonomous || s[i].autonomous_position.n_solutions < 60) continue;
        double e, nn, u;
        gc_enu_delta((gc_ecef){declaree[0], declaree[1], declaree[2]}, (gc_ecef){nouvelle[0], nouvelle[1], nouvelle[2]}, &e, &nn, &u);
        *connue = true;
        return hypot(e - s[i].autonomous_position.median_enu_m[0], nn - s[i].autonomous_position.median_enu_m[1]) > 10.0;
    }
    return false;
}

/* `POST /api/position/calcul/appliquer` : {"id", "final"?, "antenne_immobile", "confirm"?}. La page n'envoie
 * jamais de coordonnées : elles viennent de l'état gardé. */
static void calcul_appliquer(ctx_t *c, st_resp *out)
{
    static const char *const CLES[] = {"id", "final", "antenne_immobile", "confirm", nullptr};
    st_api *a = c->a;
    sj *q = calcul_corps(c, out, CLES);
    if (!q) return;
    const char *p;
    size_t n;
    char id[65] = "";
    bool final = false, immobile = false, confirme = false;
    bool lu = sj_as_str(sj_get(q, "id"), &p, &n) && n && n < sizeof id &&
              (!sj_get(q, "final") || sj_as_bool(sj_get(q, "final"), &final)) &&
              (!sj_get(q, "antenne_immobile") || sj_as_bool(sj_get(q, "antenne_immobile"), &immobile)) &&
              (!sj_get(q, "confirm") || sj_as_bool(sj_get(q, "confirm"), &confirme));
    if (lu) memcpy(id, p, n);
    sj_free(q);
    st_svc_choix ch;
    const st_pipeline *chaine = nullptr;
    if (!lu) {
        err(out, 422, "corps_invalide", "demande refusée", false);
        return;
    }
    if (ST_LEVE_NIVEAU > 2) {
        calcul_non(out, 409, "calcul_a_l_essai", "le calcul est à l'essai : son résultat est à lire seulement",
                   "the computation is on trial: its result is for reading only");
        return;
    }
    if (!a->calcul || !st_svc_choisir(a->calcul, final, &ch) || strcmp(ch.id, id) != 0) {
        calcul_non(out, 404, "calcul_inconnu", "ce résultat n'existe plus", "this result no longer exists");
        return;
    }
    chaine = calcul_chaine(a, ch.pipeline);
    char type[21] = "", radome[21] = "";
    if (chaine && chaine->has_station) calcul_antenne(&chaine->station, type, radome);
    double hauteur = chaine && chaine->has_station && chaine->station.has_antenna_height ? chaine->station.antenna_height_m : 0;
    if (!chaine || strcmp(type, ch.antenne) != 0 || strcmp(radome, ch.radome) != 0 || fabs(hauteur - ch.hauteur_m) > 1e-4) {
        calcul_non(out, 409, "calcul_perime", "l'antenne ou sa hauteur ont changé depuis ce calcul",
                   "the antenna or its height changed since this computation");
        return;
    }
    if (ch.desaccord) {
        calcul_non(out, 409, "desaccord_pride", "PRIDE ne trouve pas la même position : elle n'est pas appliquée",
                   "PRIDE does not find the same position: it is not applied");
        return;
    }
    if (!immobile) {
        calcul_non(out, 409, "antenne_immobile_requise", "confirmez que l'antenne n'a pas bougé",
                   "confirm that the antenna has not moved");
        return;
    }
    bool connue;
    if (calcul_deplacee(a, chaine, ch.apres.ecef_m, &connue)) {
        calcul_non(out, 409, "base_deplacee", "la position mesurée maintenant est à plus de 10 m : la base a peut-être bougé",
                   "the position measured now is more than 10 m away: the base may have moved");
        return;
    }
    if ((ch.confirmer || !connue) && !confirme) {
        calcul_non(out, 409, "calcul_a_confirmer", "ce résultat est à vérifier avant d'être appliqué",
                   "this result must be checked before it is applied");
        return;
    }
    bool nulle = false;
    for (size_t k = 0; k < chaine->n_outputs; k++)
        if (chaine->outputs[k].kind == ST_OUT_NTRIP && chaine->outputs[k].antenna == ST_ANT_NULL) nulle = true;
    st_svc_position avant;
    bool avait = calcul_en_service(chaine, &avant);
    if (nulle) {
        if (!ch.pco) {
            calcul_non(out, 409, "calcul_refuse", "l'étalonnage de l'antenne n'a pas de centre de phase L1, demandé par une sortie",
                       "the antenna calibration has no L1 phase centre, required by an output");
            return;
        }
        ch.apres.pco = true;
        memcpy(ch.apres.pco_mm, ch.pco_neu_mm, sizeof ch.apres.pco_mm);
    } else {
        ch.apres.pco = avait && avant.pco;
        if (ch.apres.pco) memcpy(ch.apres.pco_mm, avant.pco_mm, sizeof ch.apres.pco_mm);
    }
    st_change chs[2];
    size_t nc = calcul_changements(chaine, &ch.apres, nulle, chs);
    if (!nc) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    calcul_note note = {a->calcul, final, &ch.apres, avait ? &avant : nullptr};
    bool protege = false;
    for (size_t k = 0; k < nc; k++) protege = reglage_protege(c, &chs[k]) || protege;
    if (!protege || !need_session(c, out)) {
        calcul_ecrire(c, out, chs, nc, calcul_noter, &note, "position calculée appliquée");
        if (out->status == 200 || out->status == 202) calcul_applique_envoyee(a, chaine->id, final);
    }
    for (size_t k = 0; k < nc; k++) st_change_free(&chs[k]);
}

/* `POST /api/position/calcul/remettre` : {"id"} */
static void calcul_remettre(ctx_t *c, st_resp *out)
{
    static const char *const CLES[] = {"id", nullptr};
    st_api *a = c->a;
    sj *q = calcul_corps(c, out, CLES);
    if (!q) return;
    const char *p;
    size_t n;
    char id[65] = "";
    bool lu = sj_as_str(sj_get(q, "id"), &p, &n) && n && n < sizeof id;
    if (lu) memcpy(id, p, n);
    sj_free(q);
    if (!lu) {
        err(out, 422, "corps_invalide", "demande refusée", false);
        return;
    }
    const st_pipeline *chaine = nullptr;
    st_svc_position service, avant;
    for (size_t i = 0; a->calcul && i < a->cfg->n_pipelines && !chaine; i++)
        if (calcul_en_service(&a->cfg->pipelines[i], &service) && st_svc_remise(a->calcul, id, &service, &avant))
            chaine = &a->cfg->pipelines[i];
    if (!chaine) {
        calcul_non(out, 409, "calcul_rien_a_remettre", "aucune position d'avant à remettre", "no previous position to restore");
        return;
    }
    bool pco_change = avant.pco != service.pco || (avant.pco && memcmp(avant.pco_mm, service.pco_mm, sizeof avant.pco_mm) != 0);
    st_change chs[2];
    size_t nc = calcul_changements(chaine, &avant, pco_change, chs);
    if (!nc) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    calcul_ecrire(c, out, chs, nc, calcul_oublier, a->calcul, "ancienne position remise");
    if ((out->status == 200 || out->status == 202) && a->envoi) st_envoi_retirer(a->envoi);
    for (size_t k = 0; k < nc; k++) st_change_free(&chs[k]);
}

/* `POST /api/position/calcul/pride/installer` : {} ; dépose la demande, sans effet si elle attend déjà. */
static void calcul_installer(ctx_t *c, st_resp *out)
{
    static const char *const CLES[] = {nullptr};
    st_api *a = c->a;
    sj *q = calcul_corps(c, out, CLES);
    if (!q) return;
    sj_free(q);
    if (!calcul_installable()) {
        calcul_non(out, 409, "unite_ancienne", "relancez l'installateur une fois pour permettre cette installation",
                   "run the installer once to allow this installation");
        return;
    }
    ge_ds d = {0}, f = {0};
    st_ds_printf(&d, "%s/pride-install", mu_base(a));
    st_ds_printf(&f, "%s/pride-install/demande", mu_base(a));
    bool ok = !d.oom && !f.oom && (mkdir(d.s, 0700) == 0 || errno == EEXIST) && st_cf_publish(f.s, "1\n", 2, true) == 0;
    ge_ds_free(&d);
    ge_ds_free(&f);
    if (!ok) {
        calcul_refuser(out, "disque");
        return;
    }
    calcul_vue(c, out);
    out->status = 202;
}

/* `POST /api/position/calcul/surveillance` : {"allumee", "rapide"} */
static void calcul_surveillance(ctx_t *c, st_resp *out)
{
    static const char *const CLES[] = {"allumee", "rapide", "avis_lu", nullptr};
    sj *q = calcul_corps(c, out, CLES);
    if (!q) return;
    bool allumee = false, rapide = false, avis = false;
    bool vu = sj_len(q) == 1 && sj_as_bool(sj_get(q, "avis_lu"), &avis) && avis;
    bool lu = vu || (sj_len(q) == 2 && sj_as_bool(sj_get(q, "allumee"), &allumee) && sj_as_bool(sj_get(q, "rapide"), &rapide));
    sj_free(q);
    if (!lu) err(out, 422, "corps_invalide", "demande refusée", false);
    else if (!c->a->veille || !(vu ? st_veille_avis_lu(c->a->veille) : st_veille_regler(c->a->veille, allumee, rapide)))
        calcul_refuser(out, "disque");
    else calcul_vue(c, out);
}
