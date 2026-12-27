/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_PERMANENCE_H
#define ST_PERMANENCE_H
#include <string.h>
#include "station/st_state.h"
#include "../../station/src/st_util.h"

/* N'afficher ni nom d'hôte ni adresse. Seul l'identifiant local est repris,
 * en texte, jamais dans un attribut. */
static inline void permanence_id(ge_ds *d, const char *id)
{
    for (size_t i = 0; id && id[i]; i++) {
        if (id[i] == '<') ge_ds_cat(d, "&lt;");
        else if (id[i] == '>') ge_ds_cat(d, "&gt;");
        else if (id[i] == '&') ge_ds_cat(d, "&amp;");
        else ge_ds_catn(d, id + i, 1);
    }
}

static inline bool permanence_eq(const sj *o, const char *key, const char *value)
{
    const char *s;
    size_t n;
    return value && sj_as_str(sj_get(o, key), &s, &n) && n == strlen(value) && !memcmp(s, value, n);
}

static inline uint64_t permanence_count(const sj *o, const char *key)
{
    uint64_t u;
    return sj_as_u64(sj_get(o, key), &u) ? u : 0;
}

static inline const sj *permanence_find(const sj *rows, const char *key, const char *id, size_t index)
{
    for (size_t i = 0; i < sj_len(rows); i++) {
        const sj *o = sj_at(rows, i);
        uint64_t j;
        if (permanence_eq(o, key, id) &&
            (index == SIZE_MAX || (sj_as_u64(sj_get(o, "index"), &j) && index == j))) return o;
    }
    return nullptr;
}

static inline void permanence_live(ge_ds *d, const st_pipeline_status *p, const sj *rtcm, int64_t mono, int64_t now)
{
    ge_ds_cat(d, "<h3>Réception</h3>");
    if (!p->has_active_input || p->active_input >= p->n_inputs)
        ge_ds_cat(d, "<p>Aucune entrée active. Vérifier la mise en service et la liaison du récepteur.</p>");
    else {
        const st_input_status *in = &p->inputs[p->active_input];
        st_ds_printf(d, "<p>Entrée %zu · ", p->active_input + 1);
        if (in->has_last_frame_mono && in->last_frame_mono_ms >= 0 && mono >= in->last_frame_mono_ms)
            st_ds_printf(d, "dernière trame il y a %lld s", (long long)((mono - in->last_frame_mono_ms) / 1000));
        else ge_ds_cat(d, "âge de la trame inconnu");
        if (p->obs.has_latency_ms) st_ds_printf(d, " · dernier retard GNSS mesuré %lld ms", (long long)p->obs.latency_ms);
        ge_ds_cat(d, "</p>");
    }
    if (p->has_autonomous && st_auto_view_warning(&p->autonomous_position))
        ge_ds_cat(d, "<p>Écart de position autonome. Vérifier le support et le point de référence.</p>");
    const sj *diag = permanence_find(sj_get(rtcm, "integrity"), "chain", p->id, SIZE_MAX);
    if (permanence_count(diag, "mixed_epochs") || permanence_count(diag, "time_reversals"))
        ge_ds_cat(d, "<p>Incohérence de temps observée. Comparer les époques des constellations.</p>");
    if (permanence_count(diag, "itrf_changes") || permanence_count(diag, "offset_confirmations"))
        ge_ds_cat(d, "<p>Référence annoncée modifiée. Contrôler les coordonnées et le repère.</p>");
    int64_t duration;
    if (sj_as_i64(sj_get(diag, "offset_duration_ms"), &duration) && duration >= 0)
        st_ds_printf(d, "<p>Écart annoncé supérieur à 5 cm sur %.1f s entre observations. "
                     "Un déplacement physique reste à vérifier.</p>", (double)duration / 1000);
    ge_ds_cat(d, "<h3>Diffusion</h3>");
    size_t n = 0;
    for (size_t j = 0; j < p->n_outputs; j++) {
        const st_output_status *o = &p->outputs[j];
        if (!o->kind) continue;
        if (!strcmp(o->kind, "ntrip_caster")) {
            st_ds_printf(d, "<p>Caster local · %zu client(s)</p>", o->clients);
            n++;
        }
        if (strcmp(o->kind, "ntrip")) continue;
        n++;
        st_ds_printf(d, "<p>Sortie %zu · ", j + 1);
        if (!o->state || strcmp(o->state, "connected")) {
            ge_ds_cat(d, "sans connexion. Vérifier l’activation et le dernier essai dans Liaisons.</p>");
            continue;
        }
        const sj *out = permanence_find(sj_get(rtcm, "outputs"), "chain", p->id, j);
        const sj *pos = sj_get(out, "base_position");
        bool sent;
        int64_t at;
        ge_ds_cat(d, "connectée · ");
        if (sj_as_bool(sj_get(pos, "sent"), &sent) && sent && o->has_connected_since_ms &&
            sj_as_i64(sj_get(pos, "last_ms"), &at) && at >= o->connected_since_ms && at <= now)
            ge_ds_cat(d, "position écrite sur la connexion");
        else ge_ds_cat(d, "position à confirmer. Vérifier les messages 1005 ou 1006");
        const sj *check = sj_get(out, "rover_check");
        bool fresh = sj_as_i64(sj_get(check, "checked_ms"), &at) && at > 0 && at <= now &&
                     o->has_connected_since_ms && at >= o->connected_since_ms && now - at <= 120000;
        if (fresh && permanence_eq(check, "state", "ok"))
            st_ds_printf(d, " · flux relu il y a %lld s", (long long)((now - at) / 1000));
        else if (!check) ge_ds_cat(d, " · relecture locale non activée");
        else if (fresh && permanence_eq(check, "state", "different"))
            ge_ds_cat(d, " · flux différent. Vérifier le point de montage et le profil de sortie.");
        else if (fresh && permanence_eq(check, "state", "auth_required"))
            ge_ds_cat(d, " · relecture anonyme refusée. Vérifier le témoin du Hub.");
        else if (fresh && (permanence_eq(check, "state", "one_epoch") || permanence_eq(check, "state", "stale")))
            ge_ds_cat(d, " · progression non confirmée. Comparer les époques à la source.");
        else ge_ds_cat(d, " · relecture non confirmée");
        ge_ds_cat(d, "</p>");
    }
    if (!n) ge_ds_cat(d, "<p>Aucune sortie NTRIP.</p>");
}

static inline void permanence_history(ge_ds *d, const sj *row)
{
    const sj *o = sj_get(row, "continuity");
    uint64_t n = permanence_count(o, "observed_steps");
    if (!n) {
        ge_ds_cat(d, "<p>Aucun relevé comparable. Vérifier les historiques et les sorties NTRIP.</p>");
        return;
    }
    st_ds_printf(d, "<p>Sur %llu intervalles observés, %.2f %% avec réception et %.2f %% avec envoi NTRIP.</p>"
                 "<p>%llu intervalles sans mesure comparable.</p>", (unsigned long long)n,
                 100.0 * permanence_count(o, "input_steps") / n, 100.0 * permanence_count(o, "sent_steps") / n,
                 (unsigned long long)permanence_count(o, "unknown_steps"));
}
#endif
