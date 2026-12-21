/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Routes propres à la Station C : liste des antennes de l'IGS (st_antennes.h), sans équivalent
 * Rust (le Rust répond 404 à ces chemins ; la page passe alors à la saisie libre). Inclus à la fin
 * de st_api.c (mêmes réponses, mêmes contrôles de connexion que les routes portées). */

/* `GET /api/antennes` : réglages, fichier en service, téléchargement en cours, dernière erreur. */
static void antennes_vue(ctx_t *c, st_resp *out)
{
    sj *o = st_antennes_vue(c->a->antennes);
    if (!o) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `GET /api/antennes/liste` : noms et décalages G01, ou 404 si aucune liste n'est téléchargée. */
static void antennes_liste(ctx_t *c, st_resp *out)
{
    sj *o = st_antennes_liste(c->a->antennes);
    if (!o) {
        err(out, 404, "antennes_absentes", "liste des antennes de l'IGS non téléchargée", false);
        hdr(out, "cache-control", "no-store");
        return;
    }
    json_resp(out, 200, o);
    hdr(out, "cache-control", "no-store");
}

/* `POST /api/antennes/reglages` (JSON : telechargement, adresse, adresse_defaut) : connexion
 * demandée ; enregistré dans antennes.toml ; rend la vue. */
static void antennes_reglages(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return;
    }
    sj *patch = c->r->body_n <= 4096 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
    if (!patch) {
        err(out, 422, "settings_refused", "corps JSON illisible", false);
        return;
    }
    ge_ds e = {0};
    bool ok = st_antennes_appliquer(c->a->antennes, patch, &e);
    sj_free(patch);
    if (!ok) {
        err(out, 422, "settings_refused", e.s ? e.s : "réglage refusé", false);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    antennes_vue(c, out);
}

/* `POST /api/antennes/mettre-a-jour` : connexion demandée ; 202 et la vue si le téléchargement
 * part, 409 s'il est éteint ou déjà en cours. */
static void antennes_maj(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    switch (st_antennes_lancer(c->a->antennes)) {
    case ST_ANT_LANCE:
        antennes_vue(c, out);
        out->status = 202;
        return;
    case ST_ANT_ETEINT:
        err(out, 409, "antennes_eteint", "téléchargement de la liste des antennes éteint (réglages)", false);
        return;
    case ST_ANT_EN_COURS:
        err(out, 409, "antennes_en_cours", "téléchargement déjà en cours", true);
        return;
    case ST_ANT_ECHEC:
        break;
    }
    err(out, 500, "internal", "mémoire épuisée", true);
}
