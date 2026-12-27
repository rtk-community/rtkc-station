/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_LIAISON_SORTIE_H
#define ST_LIAISON_SORTIE_H

#include <string.h>
#include "station/st_config.h"
#include "station/st_url.h"

/* L'adresse de la nouvelle liaison peut désigner le même hub sous un autre nom.
 * Chercher sur l'ancienne adresse du seul récepteur concerné, sans résolution DNS.
 * Avant la liaison en un clic le fichier était commun au format des casters manuels,
 * mais l'appairage écrivait aussi un nom particulier. L'utilisateur a pu le changer :
 * une sortie vers le même point de montage du même hub est aussi celle de la liaison.
 * Sans sortie sur l'ancienne adresse, reprendre celle qui vise déjà la nouvelle.
 *
 * Même choix lors du calcul de la limite et au moment de l'écriture.
 * 1 et indice si trouvé, 0 sans sortie, -1 en cas de doute, -2 par manque de mémoire. */
static bool st_same_caster(const st_output *o, uint16_t port, const char *mountpoint)
{
    return o->port == port && o->mountpoint && !strcmp(o->mountpoint, mountpoint);
}

static int st_current_caster(const st_pipeline *pl, const char *host, uint16_t port, const char *mountpoint,
                             size_t *idx)
{
    for (size_t j = 0; j < pl->n_outputs; j++) {
        const st_output *o = &pl->outputs[j];
        if (o->kind != ST_OUT_NTRIP || !o->host || strcmp(o->host, host) || !st_same_caster(o, port, mountpoint))
            continue;
        if (idx) *idx = j;
        return 1;
    }
    return 0;
}

static int st_previous_caster(const st_config *cur, const st_pipeline *pl, const char *next, uint16_t port,
                              const char *mountpoint, size_t *idx)
{
    const char *url = nullptr;
    for (size_t i = 0; i < cur->n_hub; i++) {
        const st_hub_config *h = &cur->hub[i];
        if (!strcmp(h->pipeline ? h->pipeline : cur->pipelines[0].id, pl->id)) {
            url = h->url;
            break;
        }
    }
    if (!url) return st_current_caster(pl, next, port, mountpoint, idx);
    st_url u;
    st_url_err e = st_url_parse(url, strlen(url), &u);
    if (e == ST_URL_OOM) return -2;
    if (e) return -1;
    ge_sv host;
    size_t found = 0, same = 0, candidate = 0, match = 0;
    if (st_url_host_str(&u, &host)) {
        if (host.n >= 2 && host.p[0] == '[' && host.p[host.n - 1] == ']') {
            host.p++;
            host.n -= 2;
        }
        for (size_t j = 0; j < pl->n_outputs; j++) {
            const st_output *o = &pl->outputs[j];
            if (o->kind != ST_OUT_NTRIP || !o->host || strlen(o->host) != host.n ||
                memcmp(o->host, host.p, host.n)) continue;
            const char *file = o->secret.password_file ? o->secret.password_file : "";
            bool exact = st_same_caster(o, port, mountpoint);
            bool modern = !strncmp(file, "secrets/liaison-source-", sizeof "secrets/liaison-source-" - 1);
            bool former = !strncmp(file, "secrets/caster-", sizeof "secrets/caster-" - 1) && o->name &&
                          (!strcmp(o->name, "RTKC Hub") || !strcmp(o->name, "Hub de RTK Community"));
            if (!modern && !former && !exact) continue;
            found++;
            candidate = j;
            if (exact) {
                same++;
                match = j;
            }
        }
    }
    st_url_free(&u);
    if (!found) return st_current_caster(pl, next, port, mountpoint, idx);
    if (found > 1 && same != 1) return -1;
    if (idx) *idx = same ? match : candidate;
    return 1;
}

#endif
