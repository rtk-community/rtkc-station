/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Routes d'OSNMA en lecture seule (propres au C, sans équivalent Rust : le Rust répond 404), incluses
 * à la fin de st_api.c (mêmes réponses et mêmes contrôles de connexion que les routes portées).
 * Voir include/station/st_osnma.h et docs/guides/osnma.md. */

static const st_input_status *osnma_input(const st_pipeline_status *p) { return st_osnma_input_of(p); }

/* `GET /api/osnma` : réglages et, par chaîne, l'état lu dans le récepteur. Éteint (par défaut) : la
 * liste des chaînes est vide, aucun flux n'est lu. */
static void osnma_get(ctx_t *c, st_resp *out)
{
    size_t np;
    const st_pipeline_status *ps = st_shared_pipelines(c->a->shared, &np);
    int64_t now = st_now_ms();
    sj *o = sj_obj(), *chains = sj_arr();
    bool ok = o && chains && sj_set(o, "enabled", sj_bool(c->a->osnma.actif)) &&
              sj_set(o, "settings", st_osnma_settings_json(&c->a->osnma));
    for (size_t i = 0; ok && c->a->osnma.actif && i < np; i++) {
        const st_input_status *in = osnma_input(&ps[i]);
        st_osnma_view none = {0};
        sj *e = st_osnma_view_json(in ? &in->osnma : &none, &c->a->osnma, now);
        const char *label = st_vigie_label(st_vigie_get_settings(c->a->vigie), ps[i].id);
        /* Blocage en option : satellites écartés de la copie sortante en ce moment et compteurs (copies). */
        sj *bl = sj_obj();
        sj *sats = sj_arr();
        bool bok = bl && sats && sj_set(bl, "enabled", sj_bool(c->a->osnma.bloquer));
        for (unsigned b = 0; bok && b < 64; b++) {
            if (!(ps[i].osnma_blocked >> b & 1)) continue;
            char one[8];
            snprintf(one, sizeof one, "E%02u", b + 1);
            bok = sj_push(sats, sj_str(one));
        }
        if (bok) {
            bok = sj_set(bl, "blocked_sats", sats) && sj_set(bl, "dropped_messages", sj_u64(ps[i].osnma_dropped_msgs)) &&
                  sj_set(bl, "rewritten_messages", sj_u64(ps[i].osnma_rewritten_msgs)) &&
                  sj_set(bl, "dropped_satellites", sj_u64(ps[i].osnma_dropped_sats));
            sats = nullptr;
        }
        sj_free(sats);
        if (bok && e) {
            bok = sj_set(e, "blocking", bl);
            bl = nullptr;
        }
        sj_free(bl);
        if (!bok) {
            sj_free(e);
            e = nullptr;
        }
        if (e && sj_set(e, "id", sj_str(ps[i].id)) && sj_set(e, "label", label ? sj_str(label) : sj_null()))
            ok = sj_push(chains, e);
        else {
            sj_free(e);
            ok = false;
        }
    }
    if (ok) {
        ok = sj_set(o, "chains", chains);
        chains = nullptr;
    }
    if (!ok) {
        sj_free(chains);
        sj_free(o);
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/osnma/settings` : réglages seuls. */
static void osnma_settings_get(ctx_t *c, st_resp *out)
{
    sj *o = st_osnma_settings_json(&c->a->osnma);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `POST /api/osnma/settings` (corps JSON partiel, p. ex. `{"actif":true}`) : connexion demandée ;
 * enregistré dans osnma.json, noté au journal des états ; rend les réglages. */
static void osnma_settings_post(ctx_t *c, st_resp *out)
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
    ge_ds e = {0};
    st_osnma_settings n = c->a->osnma;
    bool ok = st_osnma_settings_patch(&n, patch, &e);
    if (ok && !st_osnma_settings_save(c->a->dir, &n)) {
        ge_ds_cat(&e, "écriture de " ST_OSNMA_FILE " impossible");
        ok = false;
    }
    if (!ok) {
        sj_free(patch);
        err(out, 422, "settings_refused", e.s ? e.s : "réglage refusé", false);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    c->a->osnma = n;
    st_osnma_publish(&n);
    ge_ds why = {0};
    if (sj_get(patch, "actif")) st_ds_printf(&why, "actif = %s", n.actif ? "oui" : "non");
    if (sj_get(patch, "alerte")) st_ds_printf(&why, "%salerte = %s", why.len ? ", " : "", n.alerte ? "oui" : "non");
    if (sj_get(patch, "bloquer")) st_ds_printf(&why, "%sblocage = %s", why.len ? ", " : "", n.bloquer ? "oui" : "non");
    if (sj_get(patch, "delai_s")) st_ds_printf(&why, "%sdélai = %u s", why.len ? ", " : "", (unsigned)n.delai_s);
    sj_free(patch);
    int64_t now = st_now_ms();
    ge_ds at = {0};
    st_rfc3339(&at, now / 1000, (uint32_t)(now % 1000) * 1000000u);
    st_etats_record_event_at(c->a->dir, "Station", "good", "Lecture OSNMA : réglages changés", why.s ? why.s : "",
                             "changement fait depuis la page (aucune commande n'est jamais envoyée au récepteur)", "", now,
                             at.s ? at.s : "");
    ge_ds_free(&at);
    ge_ds_free(&why);
    osnma_settings_get(c, out);
}

/* Relevé de 10 s : une ligne au journal des états quand l'alerte d'une chaîne commence ou finit. */
static void osnma_tick(st_api *a, const st_pipeline_status *ps, size_t np, int64_t now)
{
    if (!a->osnma.actif) {
        a->n_osnma_prev = 0;
        return;
    }
    for (size_t i = 0; i < np && i < ST_OSNMA_PREV_MAX; i++) {
        const st_input_status *in = osnma_input(&ps[i]);
        st_osnma_alert al = in ? st_osnma_alert_of(&in->osnma, &a->osnma, now) : (st_osnma_alert){false, nullptr};
        size_t k = 0;
        while (k < a->n_osnma_prev && strcmp(a->osnma_prev[k].id, ps[i].id) != 0) k++;
        if (k == a->n_osnma_prev) {
            if (a->n_osnma_prev == ST_OSNMA_PREV_MAX) continue;
            snprintf(a->osnma_prev[k].id, sizeof a->osnma_prev[k].id, "%s", ps[i].id);
            a->osnma_prev[k].on = false;
            a->n_osnma_prev++;
        }
        if (a->osnma_prev[k].on == al.active) continue;
        a->osnma_prev[k].on = al.active;
        ge_ds title = {0}, at = {0};
        st_ds_printf(&title, al.active ? "Alerte OSNMA sur la chaîne %s" : "Alerte OSNMA terminée sur la chaîne %s", ps[i].id);
        st_rfc3339(&at, now / 1000, (uint32_t)(now % 1000) * 1000000u);
        st_etats_record_event_at(a->dir, "Station", al.active ? "warn" : "good", title.s ? title.s : "",
                                 al.active ? al.reason : "retour à la normale",
                                 "état d'authentification Galileo OSNMA lu dans le récepteur (rien n'est commandé)",
                                 al.active ? "vérifier l'antenne et les alentours (brouillage, leurrage possible)" : "", now,
                                 at.s ? at.s : "");
        ge_ds_free(&title);
        ge_ds_free(&at);
    }
}
