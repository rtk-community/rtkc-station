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

/* La sortie RINEX quotidienne à 30 s, celle qui marche d'abord. */
static const st_output *calcul_sortie(const st_pipeline *p)
{
    const st_output *r = nullptr;
    for (size_t k = 0; p && k < p->n_outputs; k++) {
        const st_output *o = &p->outputs[k];
        if (o->kind == ST_OUT_RINEX && o->period == ST_RINEX_DAILY && fabs(o->interval_s - 30.0) < 0.5 && (!r || !r->enabled)) r = o;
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

static st_svc *calcul_nouveau(st_api *a)
{
    ge_ds d = {0};
    st_ds_printf(&d, "%s/position", a->dir);
    const st_svc_env env = {.diffusion = calcul_diffusion, .dossier_rinex = calcul_dossier_rinex, .ctx = a,
                            .programme = "/proc/self/exe", .pride_moteur = ST_PRIDE_MOTEUR, .pride_echange = ST_PRIDE_ECHANGE,
                            .pride_sortie = ST_PRIDE_SORTIE};
    st_svc *s = d.oom ? nullptr : st_svc_new(a->base, d.s, &env);
    ge_ds_free(&d);
    return s;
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
        {"enregistrement_absent", 422, "aucun enregistrement quotidien à 30 s", "no daily 30 s recording"},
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
