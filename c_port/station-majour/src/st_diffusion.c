/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* La base diffuse-t-elle comme avant la mise à jour ? Voir st_diffusion.h. */
#include "station/st_diffusion.h"

#include "station/st_json.h"
#include "station/st_monitor.h"
#include "station/st_monitor_run.h"
#include "station/st_vigie.h"

#include <stdlib.h>
#include <string.h>

#include "../../station/src/st_util.h"

/* Un relevé plus ancien ne dit plus ce que faisait la base au moment de la mise à jour. */
#define RELEVE_MS INT64_C(900000)

typedef struct {
    char *id;
    st_mon_service avant;
    st_mon_service *casters;
    size_t n_sorties;
    enum { ENVOI_INCONNU = 0, ENVOI_NON, ENVOI_OUI } envoi;
} chaine;

struct st_diffusion {
    chaine *v;
    size_t n;
};

static bool est(const char *a, const char *b) { return a && strcmp(a, b) == 0; }

static bool de_chaine(const sj *o, void *arg)
{
    const char *s;
    size_t n;
    return sj_as_str(sj_get(o, "chain"), &s, &n) && n == strlen(arg) && memcmp(s, arg, n) == 0;
}

/* Dernier relevé entièrement antérieur à la mise à jour. Il l'emporte sur un état retenu bien avant lui (`note_ms`) :
 * la Station a tourné depuis avec une version qui ne tient pas cet état à jour. */
static void relever(chaine *c, const char *dir, int64_t applied_ms, int64_t note_ms)
{
    int64_t depuis = applied_ms - RELEVE_MS, t = 0, dernier = 0;
    sj *l = st_histo_read(dir, ST_VIGIE_24H, depuis, de_chaine, c->id);
    const sj *o = nullptr;
    for (size_t k = 0; k < sj_len(l); k++)
        if (sj_as_i64(sj_get(sj_at(l, k), "t"), &t) && t <= applied_ms && t >= dernier) {
            o = sj_at(l, k);
            dernier = t;
        }
    double sats, debit = 0, recu;
    if (o) {
        bool mesures = sj_as_f64(sj_get(o, "sats"), &sats) && sats > 0;
        bool envoi = sj_as_f64(sj_get(o, "out_bps"), &debit);
        /* Des observations sans force du signal ne comptent aucun satellite : la base envoie quand même. */
        bool muette = !mesures && (!envoi || !(debit > 0) || (sj_as_f64(sj_get(o, "up_pct"), &recu) && !(recu > 0)));
        /* Le relevé couvre les cinq minutes avant `dernier`. Les cinq précédentes laissent finir un changement. */
        if (c->avant == ST_MON_SERVICE_INCONNU ||
            ((mesures || muette) && note_ms <= dernier - 2 * ST_VIGIE_BUCKET_MS))
            c->avant = mesures ? ST_MON_SERVICE_DIFFUSE : ST_MON_SERVICE_MUETTE;
        if (c->avant == ST_MON_SERVICE_DIFFUSE && envoi && !muette)
            c->envoi = debit > 0 ? ENVOI_OUI : ENVOI_NON;
    }
    sj_free(l);
}

st_diffusion *st_diffusion_new(const char *state_dir, const char *config_dir, const st_pipeline_status *ps, size_t n,
                               int64_t applied_ms)
{
    st_diffusion *d = calloc(1, sizeof *d);
    if (!d) return nullptr;
    d->v = calloc(n + 1, sizeof *d->v);
    if (!d->v) goto echec;
    for (; d->n < n; d->n++) {
        chaine *c = &d->v[d->n];
        c->id = st_strdup(ps[d->n].id ? ps[d->n].id : "");
        const st_pipeline_status *p = &ps[d->n];
        c->n_sorties = p->n_outputs;
        c->casters = calloc(p->n_outputs + 1, sizeof *c->casters);
        if (!c->id || !c->casters) {
            free(c->id);
            free(c->casters);
            goto echec;
        }
        for (size_t i = 0; i < p->n_outputs; i++)
            if (est(p->outputs[i].kind, "ntrip")) c->casters[i] = st_mon_caster_lire(state_dir, p, i);
        int64_t note;
        c->avant = st_mon_service_lire(state_dir, &ps[d->n], &note);
        relever(c, config_dir, applied_ms, note);
        if (c->avant == ST_MON_SERVICE_DIFFUSE) st_mon_service_noter(state_dir, &ps[d->n]);
    }
    return d;
echec:
    st_diffusion_free(d);
    return nullptr;
}

void st_diffusion_free(st_diffusion *d)
{
    if (!d) return;
    for (size_t k = 0; d->v && k < d->n; k++) {
        free(d->v[k].casters);
        free(d->v[k].id);
    }
    free(d->v);
    free(d);
}

/* Chaîne coupée dans les réglages. */
static bool coupee(const st_pipeline_status *p)
{
    for (size_t i = 0; i < p->n_inputs; i++)
        if (!est(p->inputs[i].state, "disabled")) return false;
    return p->n_inputs > 0;
}

/* Une sortie locale prête suffit au démarrage sans caster. Elle ne prouve jamais un envoi NTRIP.
 * Sans marqueur individuel, le débit historique ne permet de demander qu'une liaison. */
static bool sorties(const chaine *c, const st_pipeline_status *p, bool verifier_demarrage)
{
    bool ntrip = false, connecte = false, inconnu = false, locale = false, active = false;
    for (size_t i = 0; i < p->n_outputs; i++) {
        const st_output_status *o = &p->outputs[i];
        if (est(o->state, "disabled")) continue;
        active = true;
        if (!est(o->kind, "ntrip")) {
            locale |= est(o->state, "listening") || est(o->state, "writing") || est(o->state, "connected");
            continue;
        }
        ntrip = true;
        bool ok = est(o->state, "connected");
        connecte |= ok;
        st_mon_service avant = c && i < c->n_sorties ? c->casters[i] : ST_MON_SERVICE_INCONNU;
        if (avant == ST_MON_SERVICE_DIFFUSE && !ok) return false;
        inconnu |= avant == ST_MON_SERVICE_INCONNU;
    }
    if (!active) return true;
    bool exiger = verifier_demarrage ? !c || c->envoi != ENVOI_NON : c && c->envoi == ENVOI_OUI;
    if (!ntrip) return !exiger || locale;
    return !inconnu || !exiger || connecte;
}

static bool diffuse(const chaine *c, const st_pipeline_status *p, int64_t mono_ms)
{
    for (size_t i = 0; i < p->n_inputs; i++)
        if (est(p->inputs[i].state, "maintenance")) return true;
    if (coupee(p)) return true;
    if (!p->has_last_obs_mono || (float)(mono_ms - p->last_obs_mono_ms) / 1000.0f > ST_MON_SANS_MESURE_S) return false;
    return sorties(c, p, false);
}

bool st_diffusion_sorties(const st_diffusion *d, const char *state_dir, const st_pipeline_status *ps, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        if (!ps[k].n_outputs || coupee(&ps[k])) continue;
        const chaine *c = d && k < d->n ? &d->v[k] : nullptr;
        st_mon_service avant = c ? c->avant : st_mon_service_lire(state_dir, &ps[k], nullptr);
        if (avant != ST_MON_SERVICE_MUETTE && !sorties(c, &ps[k], true)) return false;
    }
    return true;
}

bool st_diffusion_comme_avant(const st_diffusion *d, const st_pipeline_status *ps, size_t n, int64_t mono_ms)
{
    for (size_t k = 0; d && k < d->n && k < n; k++)
        if (d->v[k].avant == ST_MON_SERVICE_DIFFUSE && !diffuse(&d->v[k], &ps[k], mono_ms)) return false;
    return true;
}

bool st_diffusion_deja_muette(const st_diffusion *d)
{
    for (size_t k = 0; d && k < d->n; k++)
        if (d->v[k].avant != ST_MON_SERVICE_MUETTE) return false;
    return d != nullptr;
}
