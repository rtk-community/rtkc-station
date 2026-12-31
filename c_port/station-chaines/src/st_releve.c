/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Une période par changement d'entrée ou de disponibilité. Aucune allocation à la
 * réception d'une trame, aucune écriture sur disque ni dans le statut destiné au Hub. */
#include "st_releve.h"

#include <stdlib.h>
#include <string.h>

enum { CAPACITE = 32 };

typedef struct {
    bool connue, disponible, figee;
    int64_t observation;
} entree;

typedef struct {
    uint64_t ecrites, trou_ms;
    int64_t derniere;
} diffusion;

typedef struct {
    int64_t mur, debut, fin;
    uint64_t sequence;
    size_t avant, active, disponibles;
    const char *motif;
} periode;

struct st_releve {
    const st_pipeline *p;
    uint64_t delai_ms;
    size_t courant, n;
    periode periodes[CAPACITE];
    entree *entrees, *mesure;
    diffusion *sorties;
};

static bool diffuse(const st_output *o)
{
    return st_output_enabled(o) && o->kind != ST_OUT_FILE && o->kind != ST_OUT_RINEX;
}

static uint64_t duree(int64_t debut, int64_t fin)
{
    return fin > debut ? (uint64_t)fin - (uint64_t)debut : 0;
}

st_releve *st_releve_new(const st_pipeline *p)
{
    size_t n = 0;
    for (size_t i = 0; i < p->n_inputs; ++i)
        if (st_input_role_of(&p->inputs[i]) == ST_ROLE_RECEIVER) ++n;
    if (n < 2) return nullptr;
    st_releve *j = calloc(1, sizeof *j);
    if (!j) return nullptr;
    j->p = p;
    j->delai_ms = (p->failover_after_s > 1 ? p->failover_after_s : 1) * 1000;
    j->entrees = calloc(p->n_inputs, CAPACITE * sizeof *j->entrees);
    j->mesure = calloc(p->n_inputs, sizeof *j->mesure);
    if (p->n_outputs) j->sorties = calloc(p->n_outputs, CAPACITE * sizeof *j->sorties);
    if (!j->entrees || !j->mesure || (p->n_outputs && !j->sorties)) {
        st_releve_free(j);
        return nullptr;
    }
    return j;
}

void st_releve_free(st_releve *j)
{
    if (!j) return;
    free(j->entrees);
    free(j->mesure);
    free(j->sorties);
    free(j);
}

static const char *motif(const st_releve *j, const periode *avant, size_t active, size_t disponibles)
{
    if (!j->n || avant->active == SIZE_MAX) return active == SIZE_MAX ? "waiting" : j->n ? "resume" : "start";
    if (avant->active != active) {
        const entree *ancienne = &j->mesure[avant->active];
        if (ancienne->figee) return "frozen";
        if (!ancienne->disponible) return "silence";
        return "priority";
    }
    if (disponibles > avant->disponibles) return "restored";
    if (disponibles < avant->disponibles) return "lost";
    return "changed";
}

void st_releve_pas(st_releve *j, const st_router *r, const st_pipeline_status *ps, int64_t mur, int64_t mono)
{
    if (!j) return;
    const st_pipeline *p = j->p;
    size_t active = ps->has_active_input ? ps->active_input : SIZE_MAX, n = 0;
    periode *avant = &j->periodes[j->courant];
    bool changement = !j->n || avant->active != active;
    for (size_t i = 0; i < p->n_inputs; i++) {
        entree *e = &j->mesure[i];
        bool disponible = e->disponible;
        e->connue = st_router_observation(r, i, &e->observation, &e->figee);
        e->disponible = e->connue && !e->figee && mono >= e->observation &&
                        duree(e->observation, mono) < j->delai_ms;
        if (disponible != e->disponible) changement = true;
        if (e->disponible) ++n;
    }
    if (!changement) return;
    periode suite = {.mur = mur, .debut = mono, .sequence = avant->sequence + 1,
                     .avant = j->n ? avant->active : SIZE_MAX, .active = active,
                     .disponibles = n, .motif = motif(j, avant, active, n)};
    if (j->n) {
        avant->fin = mono;
        j->courant = (j->courant + 1) % CAPACITE;
    }
    if (j->n < CAPACITE) ++j->n;
    j->periodes[j->courant] = suite;
    memcpy(j->entrees + j->courant * p->n_inputs, j->mesure, p->n_inputs * sizeof *j->mesure);
    if (j->sorties)
        memset(j->sorties + j->courant * p->n_outputs, 0, p->n_outputs * sizeof *j->sorties);
}

/* Appelé après une écriture locale d'observation, jamais sur une mise en file. */
void st_releve_ecrit(st_releve *j, size_t sortie, int64_t mono)
{
    if (!j || !j->n || sortie >= j->p->n_outputs || !diffuse(&j->p->outputs[sortie])) return;
    diffusion *d = &j->sorties[j->courant * j->p->n_outputs + sortie];
    uint64_t trou = duree(d->ecrites ? d->derniere : j->periodes[j->courant].debut, mono);
    if (trou > d->trou_ms) d->trou_ms = trou;
    ++d->ecrites;
    d->derniere = mono;
}

static sj *rang(size_t i) { return i == SIZE_MAX ? sj_null() : sj_u64(i); }

static sj *ligne(const st_releve *j, size_t k, int64_t mono)
{
    const st_pipeline *p = j->p;
    const periode *v = &j->periodes[k];
    bool ouverte = k == j->courant;
    int64_t fin = ouverte ? mono : v->fin;
    sj *o = sj_obj();
    if (!o || !sj_set(o, "chain", sj_str(p->id)) || !sj_set(o, "at_ms", sj_i64(v->mur)) ||
        !sj_set(o, "sequence", sj_u64(v->sequence)) || !sj_set(o, "age_ms", sj_u64(duree(v->debut, mono))) ||
        !sj_set(o, "duration_ms", sj_u64(duree(v->debut, fin))) || !sj_set(o, "current", sj_bool(ouverte)) ||
        !sj_set(o, "from", rang(v->avant)) || !sj_set(o, "to", rang(v->active)) ||
        !sj_set(o, "reason", sj_str(v->motif)) || !sj_set(o, "available", sj_u64(v->disponibles)) ||
        !sj_set(o, "inputs", sj_arr()) || !sj_set(o, "outputs", sj_arr())) goto fail;
    for (size_t i = 0; i < p->n_inputs; ++i) {
        if (st_input_role_of(&p->inputs[i]) != ST_ROLE_RECEIVER) continue;
        const entree *e = &j->entrees[k * p->n_inputs + i];
        sj *in = sj_obj();
        if (!in || !sj_set(in, "index", sj_u64(i)) || !sj_set(in, "available", sj_bool(e->disponible)) ||
            (p->inputs[i].kind == ST_IN_CHAIN && !sj_set(in, "source", sj_str(p->inputs[i].id))) ||
            !sj_set(in, "frozen", sj_bool(e->figee)) ||
            !sj_set(in, "age_ms", e->connue ? sj_u64(duree(e->observation, v->debut)) : sj_null())) {
            sj_free(in);
            goto fail;
        }
        if (!sj_push(sj_get_mut(o, "inputs"), in)) goto fail;
    }
    for (size_t i = 0; i < p->n_outputs; ++i) {
        if (!diffuse(&p->outputs[i])) continue;
        const diffusion *d = &j->sorties[k * p->n_outputs + i];
        uint64_t trou = duree(d->ecrites ? d->derniere : v->debut, fin);
        if (trou < d->trou_ms) trou = d->trou_ms;
        sj *out = sj_obj();
        if (!out || !sj_set(out, "index", sj_u64(i)) || !sj_set(out, "writes", sj_u64(d->ecrites)) ||
            !sj_set(out, "max_gap_ms", sj_u64(trou)) || !sj_set(out, "gap", sj_bool(trou >= j->delai_ms))) {
            sj_free(out);
            goto fail;
        }
        if (!sj_push(sj_get_mut(o, "outputs"), out)) goto fail;
    }
    return o;
fail:
    sj_free(o);
    return nullptr;
}

bool st_releve_ajouter(const st_releve *j, sj *liste, int64_t mono)
{
    if (!j) return true;
    for (size_t i = 0; i < j->n; ++i)
        if (!sj_push(liste, ligne(j, (j->courant + CAPACITE - i) % CAPACITE, mono))) return false;
    return true;
}
