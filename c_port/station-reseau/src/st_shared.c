/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* État partagé de la Station (lot A, tranche 2). Voir st_shared.h. */
#include "station/st_version.h"
#include "station/st_shared.h"
#include "station/st_backup.h"

#include "station/st_hub_run.h"
#include "station/st_hub_avis.h"

#include <stdlib.h>
#include <string.h>

#include "station/st_advice.h"
#include "station/st_capacity.h"
#include "station/st_correction.h"
#include "station/st_provenance.h"
#include "../../station/src/st_util.h"

#define VERSION ST_VERSION

struct st_shared {
    const st_config *cfg;
    char *base;
    st_edition edition;
    int64_t started_ms;
    st_pipeline_status *pipes;
    size_t n_pipes;
    char **owned; /* libellés possédés */
    size_t n_owned;
    st_input_status **inputs;
    st_output_status **outputs;
    char important[96];
    sj *corrections, *advice;
    st_hub_link **links; /* liaisons au hub en marche (empruntées), ou nullptr */
    size_t n_links;
    bool has_cap;
    uint64_t cap_at;
    sj *cap;
    void (*sync)(void *); /* recopie des états tenus ailleurs (sorties RINEX) */
    void *sync_arg;
    st_shared_extra_fn extra; /* champs propres au C des sorties (durées des clôtures RINEX) */
    void *extra_arg;
    sj *(*rtcm)(void *);
    void *rtcm_arg;
    sj *(*releves)(void *);
    void *releves_arg;
    st_place *place;
};

static sj *take(sj **x)
{
    sj *v = *x;
    *x = nullptr;
    return v;
}

static char *keep(st_shared *s, ge_ds *d)
{
    char *t = st_ds_take(d);
    if (!t) return nullptr;
    char **n = realloc(s->owned, (s->n_owned + 1) * sizeof *n);
    if (!n) {
        free(t);
        return nullptr;
    }
    s->owned = n;
    s->owned[s->n_owned++] = t;
    return t;
}

st_shared *st_shared_new(const st_config *cfg, const char *base, st_edition edition, int64_t started_ms)
{
    st_shared *s = calloc(1, sizeof *s);
    if (!s) return nullptr;
    s->cfg = cfg;
    s->edition = edition;
    s->started_ms = started_ms;
    s->base = st_strdup(base);
    s->n_pipes = cfg->n_pipelines;
    s->pipes = calloc(s->n_pipes + 1, sizeof *s->pipes);
    s->inputs = calloc(s->n_pipes + 1, sizeof *s->inputs);
    s->outputs = calloc(s->n_pipes + 1, sizeof *s->outputs);
    if (!s->base || !s->pipes || !s->inputs || !s->outputs) goto fail;
    for (size_t i = 0; i < s->n_pipes; i++) {
        const st_pipeline *p = &cfg->pipelines[i];
        st_pipeline_status *ps = &s->pipes[i];
        ps->id = p->id;
        double e[3];
        ps->position_declared = p->has_station && st_station_position_ecef(&p->station, e);
        s->inputs[i] = calloc(p->n_inputs + 1, sizeof **s->inputs);
        s->outputs[i] = calloc(p->n_outputs + 1, sizeof **s->outputs);
        ps->switch_times_ms = calloc(201, sizeof *ps->switch_times_ms);
        if (!s->inputs[i] || !s->outputs[i] || !ps->switch_times_ms) goto fail;
        for (size_t j = 0; j < p->n_inputs; j++) {
            ge_ds l = {0};
            st_input_label(&l, &p->inputs[j]);
            st_input_status *in = &s->inputs[i][j];
            in->label = keep(s, &l);
            if (!in->label) goto fail;
            in->state = p->enabled ? "connecting" : "disabled";
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_output *o = &p->outputs[j];
            ge_ds l = {0};
            st_output_label(&l, o);
            st_output_status *out = &s->outputs[i][j];
            out->label = keep(s, &l);
            if (!out->label) goto fail;
            out->kind = st_output_kind_name(o);
            out->name = o->kind == ST_OUT_NTRIP ? o->name : nullptr;
            out->antenna = o->kind == ST_OUT_NTRIP && o->antenna == ST_ANT_NULL ? "null" : "declared";
            out->state = !p->enabled || !st_output_enabled(o) ? "disabled" : "waiting_data";
        }
        ps->inputs = s->inputs[i];
        ps->n_inputs = p->n_inputs;
        ps->outputs = s->outputs[i];
        ps->n_outputs = p->n_outputs;
        /* Chaîne qui lit le récepteur d'une autre : pas de groupe d'antenne. */
        bool chain = p->n_inputs && p->inputs[0].kind == ST_IN_CHAIN;
        ps->antenna_group = !chain && p->has_station ? p->station.antenna_group : nullptr;
        ps->obs.hardware_declared = p->has_station && st_station_declares_hardware(&p->station);
    }
    s->corrections = st_read_journal(base, ST_CORRECTION_JOURNAL, 10);
    s->advice = st_read_journal(base, ST_ADVICE_JOURNAL, 10);
    if (!s->corrections || !s->advice) goto fail;
    return s;
fail:
    st_shared_free(s);
    return nullptr;
}

void st_shared_free(st_shared *s)
{
    if (!s) return;
    for (size_t i = 0; i < s->n_pipes; i++) {
        if (s->inputs) free(s->inputs[i]);
        if (s->outputs) free(s->outputs[i]);
        if (s->pipes) free(s->pipes[i].switch_times_ms);
    }
    free(s->inputs);
    free(s->outputs);
    free(s->pipes);
    for (size_t i = 0; i < s->n_owned; i++) free(s->owned[i]);
    free(s->owned);
    sj_free(s->corrections);
    sj_free(s->advice);
    sj_free(s->cap);
    free(s->base);
    free(s);
}

int64_t st_shared_started_ms(const st_shared *s) { return s->started_ms; }

void st_shared_set_sync(st_shared *s, void (*fn)(void *), void *arg)
{
    s->sync = fn;
    s->sync_arg = arg;
}

void st_shared_set_extra(st_shared *s, st_shared_extra_fn fn, void *arg)
{
    s->extra = fn;
    s->extra_arg = arg;
}

void st_shared_set_rtcm(st_shared *s, sj *(*fn)(void *), void *arg)
{
    s->rtcm = fn;
    s->rtcm_arg = arg;
}

void st_shared_set_releves(st_shared *s, sj *(*fn)(void *), void *arg)
{
    s->releves = fn;
    s->releves_arg = arg;
}

sj *st_shared_releves(const st_shared *s)
{
    return s->releves ? s->releves(s->releves_arg) : sj_arr();
}

void st_shared_set_place(st_shared *s, st_place *p) { s->place = p; }

st_place *st_shared_place(const st_shared *s) { return s->place; }

sj *st_shared_rtcm(const st_shared *s)
{
    if (s->rtcm) return s->rtcm(s->rtcm_arg);
    sj *v = sj_obj();
    if (v && sj_set(v, "known", sj_bool(false)) && sj_set(v, "outputs", sj_arr())) return v;
    sj_free(v);
    return nullptr;
}

/* Champs propres au C ajoutés à chaque sortie de la chaîne `p` (objet JSON `v`). */
static bool output_extras(const st_shared *s, const st_pipeline_status *p, sj *v)
{
    if (!s->extra) return true;
    sj *outs = sj_get_mut(v, "outputs");
    if (!outs || outs->kind != SJ_ARR) return true;
    for (size_t j = 0; j < p->n_outputs && j < outs->a.n; j++)
        if (!s->extra(s->extra_arg, &p->outputs[j], outs->a.v[j])) return false;
    return true;
}

st_pipeline_status *st_shared_pipeline_mut(st_shared *s, size_t i) { return i < s->n_pipes ? &s->pipes[i] : nullptr; }
st_input_status *st_shared_input_mut(st_shared *s, size_t i, size_t j) { return &s->inputs[i][j]; }
st_output_status *st_shared_output_mut(st_shared *s, size_t i, size_t j) { return &s->outputs[i][j]; }

const st_pipeline_status *st_shared_pipelines(const st_shared *s, size_t *n)
{
    if (s->sync) s->sync(s->sync_arg);
    *n = s->n_pipes;
    return s->pipes;
}

/* `HubStatus` d'une liaison au départ (`starting`), sérialisé, avec la chaîne décrite. */
static sj *hub_json(const st_hub_config *h, const char *first_pipe)
{
    sj *o = sj_obj();
    const char *pipe = h->pipeline ? h->pipeline : first_pipe;
    if (o && sj_set(o, "state", sj_str("starting")) && sj_set(o, "url", sj_str(h->url ? h->url : "")) &&
        sj_set(o, "hub_instance_id", sj_null()) && sj_set(o, "resources", sj_obj()) &&
        sj_set(o, "last_error", sj_null()) && sj_set(o, "last_error_code", sj_null()) &&
        sj_set(o, "next_try_ms", sj_null()) && sj_set(o, "requests", sj_u64(0)) &&
        sj_set(o, "telemetry_sent", sj_u64(0)) && sj_set(o, "telemetry_refused", sj_u64(0)) &&
        sj_set(o, "events", sj_arr()) && sj_set(o, "event_cursor", sj_i64(0)) &&
        sj_set(o, "events_state", sj_str("starting")) && sj_set(o, "resync", sj_bool(false)) &&
        sj_set(o, "reports_sent", sj_u64(0)) && sj_set(o, "reports_dropped", sj_u64(0)) &&
        sj_set(o, "metadata_state", sj_str("")) && sj_set(o, "metadata_revision", sj_null()) &&
        sj_set(o, "update", sj_null()) && sj_set(o, "receiver_update", sj_null()) &&
        sj_set(o, "pipeline", pipe ? sj_str(pipe) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

void st_shared_set_hub_links(st_shared *s, st_hub_link **links, size_t n)
{
    s->links = links;
    s->n_links = n;
}

/* ---- Vigie, groupe « état » (propre au C) : relance de la liaison au hub depuis la page -------- */
size_t st_shared_hub_relancer(st_shared *s, int64_t now_ms)
{
    size_t n = 0;
    for (size_t i = 0; s && s->links && i < s->n_links; i++)
        if (s->links[i] && st_hub_link_relancer(s->links[i], now_ms)) n++;
    return n;
}

sj *st_shared_hub_relance(const st_shared *s)
{
    sj *a = sj_arr();
    for (size_t i = 0; a && s && s->links && i < s->n_links; i++) {
        if (!s->links[i]) continue;
        sj *o = st_hub_link_relance_json(s->links[i]);
        if (!o || !sj_push(a, o)) {
            sj_free(o);
            sj_free(a);
            return nullptr;
        }
    }
    return a;
}

bool st_shared_hub_agents(const st_shared *s, bool *linked, const sj **fleet, const char **verdict, size_t *verdict_n)
{
    if (!s->links || !s->n_links || !s->links[0]) return false;
    st_hub_link_agents_view(s->links[0], linked, fleet, verdict, verdict_n);
    return true;
}

void st_shared_important(st_shared *s,const char *version){
    size_t n=version?strlen(version):0;
    if(n>=sizeof s->important)n=0;
    if(n)memcpy(s->important,version,n);
    s->important[n]=0;
}
const char *st_shared_update_alert(const st_shared *s){return s&&*s->important?s->important:nullptr;}

sj *st_shared_notices(const st_shared *s,sj *hubs,const sj *refs,const sj *read,int64_t now,bool precise){
    sj *out=sj_arr();
    const sj *entries=sj_get(refs,"entries");
    for(size_t i=0;i<sj_len(hubs);i++){
        const sj *h=sj_at(hubs,i);
        const char *id=st_avis_str(h,"pipeline");
        int64_t changed=0;
        for(size_t j=0;j<sj_len(entries);j++)if(!strcmp(st_avis_str(sj_at(entries,j),"chain"),id)){
            changed=st_avis_num(sj_at(entries,j),"t");break;
        }
        for(size_t j=0;j<s->cfg->n_pipelines;j++){
            const st_pipeline *p=&s->cfg->pipelines[j];
            if(!strcmp(id,p->id)){
                const sj *res=sj_get(h,"resources");
                const sj *pc=sj_get(sj_get(res,"position_check"),"body");
                const sj *gens=sj_get(sj_get(res,"generations"),"body");
                if(pc && st_avis_blocked(pc,s->corrections,id,p->station.frame,gens,now)){
                    sj_set(hubs->a.v[i],"alignment_blocked",sj_bool(true));
                    if(st_avis_different_frame(pc,p->station.frame))sj_set(hubs->a.v[i],"alignment_frame_differs",sj_bool(true));
                }
                if(st_avis_large(pc))sj_set(hubs->a.v[i],"alignment_large",sj_bool(true));
                if(st_avis_frame_unknown(pc,p->station.frame)){
                    sj *f=sj_obj();
                    if(f)sj_set(f,"hub",sj_str(st_avis_hub_frame(pc)));
                    sj_set(hubs->a.v[i],"alignment_frame_check",f);
                }
                char key[512];
                int64_t seq=st_avis_read_key(key,h,id)?st_avis_num(read,key):0;
                st_hub_avis(out,h,p,now,changed,s->corrections,seq,precise);
            }
        }
    }
    return out;
}

sj *st_shared_snapshot(st_shared *s, int64_t now)
{
    if (s->sync) s->sync(s->sync_arg);
    st_health health = {0};
    if (!st_overall_health(s->pipes, s->n_pipes, now, &health)) return nullptr;
    st_finding *f = nullptr;
    size_t nf = 0;
    if (!st_crosscheck(s->pipes, s->n_pipes, &f, &nf)) {
        free(health.why);
        return nullptr;
    }
    const char *level = health.level;
    char *why = health.why;
    if (strcmp(level, "ok") == 0 && nf) {
        level = "warn";
        free(why);
        why = st_strdup(f[0].message);
    }
    sj *root = sj_obj(), *pipes = sj_arr(), *hubs = sj_arr();
    bool ok = root && pipes && hubs && why;
    for (size_t i = 0; ok && i < s->n_pipes; i++) {
        ge_ds d = {0};
        st_pipeline_json(&d, &s->pipes[i]);
        sj *v = d.oom ? nullptr : sj_parse(d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        const st_pipeline *p = &s->cfg->pipelines[i];
        bool derived = p->n_inputs && p->inputs[0].kind == ST_IN_CHAIN;
        if (v && ((derived && !sj_set(v, "derived", sj_bool(true))) || !output_extras(s, &s->pipes[i], v))) {
            sj_free(v);
            v = nullptr;
        }
        ok = v && sj_push(pipes, v);
    }
    const char *first = s->n_pipes ? s->pipes[0].id : nullptr;
    for (size_t i = 0; ok && i < s->cfg->n_hub; i++) {
        if (s->links && i < s->n_links && s->links[i]) {
            sj *v = st_hub_link_status(s->links[i]);
            const char *pipe = s->cfg->hub[i].pipeline ? s->cfg->hub[i].pipeline : first;
            ok = v && sj_set(v, "pipeline", pipe ? sj_str(pipe) : sj_null()) && sj_push(hubs, v);
            if (!ok) sj_free(v);
            /* voyant : liaison refusée ou en erreur */
            const char *le;
            const char *hs = st_hub_link_status_state(s->links[i], &le);
            if (ok && strcmp(level, "ok") == 0 && (strcmp(hs, "refused") == 0 || strcmp(hs, "error") == 0)) {
                level = "warn";
                free(why);
                ge_ds w = {0};
                st_ds_printf(&w, "liaison avec le hub : %s", le ? le : "");
                why = st_ds_take(&w);
                ok = why != nullptr;
            }
        } else {
            ok = sj_push(hubs, hub_json(&s->cfg->hub[i], first));
        }
    }
    ge_ds cd = {0};
    st_findings_json(&cd, f, nf);
    sj *cross = ok && !cd.oom ? sj_parse(cd.s ? cd.s : "[]", cd.len ? cd.len : 2) : nullptr;
    ge_ds_free(&cd);
    st_findings_free(f, nf);
    ok = ok && cross;
    /* Liaison au hub en échec : jamais au départ (état `starting`). */
    if (ok) {
        sj *hub = sj_len(hubs) ? sj_clone(sj_at(hubs, 0)) : sj_null();
        ok = sj_set(root, "edition", sj_str(s->edition == ST_EDITION_MASTER ? "master" : "station")) &&
             sj_set(root, "edition_name",
                    sj_str(st_prov_nom(s->edition == ST_EDITION_MASTER))) &&
             sj_set(root, "version", sj_str(VERSION)) &&
             sj_set(root, "name", sj_str(s->cfg->name ? s->cfg->name : "")) && sj_set(root, "now_ms", sj_i64(now)) &&
             sj_set(root, "uptime_s", sj_i64((now - s->started_ms) / 1000)) &&
             sj_set(root, "health", sj_str(level)) && sj_set(root, "health_reason", sj_str(why)) &&
             sj_set(root, "pipelines", take(&pipes)) && sj_set(root, "crosscheck", take(&cross)) &&
             sj_set(root, "hub", hub) && sj_set(root, "hubs", take(&hubs)) &&
             sj_set(root, "corrections", sj_clone(s->corrections)) &&
             sj_set(root, "advice_applied", sj_clone(s->advice)) && sj_set(root, "backup", st_backup_status_json());
    }
    sj_free(pipes);
    sj_free(hubs);
    sj_free(cross);
    free(why);
    if (!ok) {
        sj_free(root);
        return nullptr;
    }
    return root;
}

sj *st_shared_capacity(st_shared *s, const sj *snapshot, uint64_t mono_ns)
{
    if (s->has_cap && mono_ns - s->cap_at < 10ull * 1000000000ull) return sj_clone(s->cap);
    st_cap_inputs m;
    if (!st_cap_machine(&m)) return nullptr;
    st_cap_verdict v;
    bool ok = st_cap_current_with(&m, snapshot, false, &v);
    st_cap_inputs_free(&m);
    if (!ok) return nullptr;
    ge_ds d = {0};
    st_cap_verdict_json(&d, &v);
    st_cap_verdict_free(&v);
    sj *j = d.oom ? nullptr : sj_parse(d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    if (!j) return nullptr;
    sj_free(s->cap);
    s->cap = j;
    s->cap_at = mono_ns;
    s->has_cap = true;
    return sj_clone(j);
}

/* Groupe « systeme » (Vigie) : offre de mise à jour lue par la page Mises à jour. */
st_hub_link *st_shared_hub_link(const st_shared *s, size_t i)
{
    return s && s->links && i < s->n_links ? s->links[i] : nullptr;
}
