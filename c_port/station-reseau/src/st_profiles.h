/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_PROFILES_H
#define ST_PROFILES_H

#include <string.h>
#include "station/st_json.h"
#include "../../station/src/st_util.h"

/* Vue de préparation. Aucun texte de la configuration ne va dans le HTML.
 * Indices humains à partir de 1, dans l'ordre des tables du fichier. */
static inline bool profile_value(const sj *o, const char *key, const char *s)
{
    const char *text;
    size_t n;
    return sj_as_str(sj_get(o, key), &text, &n) && n == strlen(s) && !memcmp(text, s, n);
}

static inline void profile_card(ge_ds *d, const sj *out, size_t i, size_t j)
{
    static const char *const keys[] = {"original", "msm4", "1hz", "msm4_1hz"};
    static const char *const names[] = {"Flux original", "MSM4", "Une époque par seconde au plus", "MSM4 à 1 Hz au plus"};
    bool local = profile_value(out, "kind", "ntrip_caster");
    const char *option = local ? "auto_description" : "rover_check";
    const char *label = local ? "Description automatique du flux local" : "Rover de contrôle";
    bool on = false;
    (void)sj_as_bool(sj_get(out, option), &on);
    st_ds_printf(d, "<section class=p><h2>Chaîne %zu · sortie %zu</h2><p>%s</p>",
                 i + 1, j + 1, local ? "Caster local" : "Envoi NTRIP");
    for (size_t k = 0; k < 4; k++) {
        bool current = profile_value(out, "msm", keys[k]) || (!k && !sj_get(out, "msm"));
        st_ds_printf(d, "<details name='m%zu-%zu'><summary style='padding:.55rem;cursor:pointer'>%s%s</summary>"
                     "<pre>msm = &quot;%s&quot;</pre></details>", i, j, names[k],
                     current ? " · valeur active" : "", keys[k]);
    }
    st_ds_printf(d, "<p>%s · %s</p><details><summary style='padding:.55rem;cursor:pointer'>Préparer %s</summary>"
                 "<pre>%s = %s</pre><p>%s</p></details></section>", label, on ? "actif" : "inactif",
                 on ? "la désactivation" : "l’activation", option, on ? "false" : "true",
                 local ? "La description est réservée au caster local." :
                 "Une relecture anonyme peut ouvrir une connexion au caster. Laisser inactif sans autorisation.");
}

static inline void profile_cards(ge_ds *d, const sj *config)
{
    const sj *pipes = sj_get(config, "pipeline");
    size_t count = 0;
    for (size_t i = 0; i < sj_len(pipes); i++) {
        const sj *outputs = sj_get(sj_at(pipes, i), "output");
        for (size_t j = 0; j < sj_len(outputs); j++) {
            const sj *o = sj_at(outputs, j);
            if (!profile_value(o, "kind", "ntrip") && !profile_value(o, "kind", "ntrip_caster")) continue;
            profile_card(d, o, i, j);
            count++;
        }
    }
    if (!count) ge_ds_cat(d, "<p>Aucune sortie NTRIP configurée.</p>");
}
#endif
