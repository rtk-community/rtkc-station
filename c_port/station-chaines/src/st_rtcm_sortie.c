/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Relevé local des écritures de la Station. Aucune hypothèse sur le traitement par le caster. */
#include "st_rtcm_sortie.h"

#include <stdlib.h>
#include <string.h>

void st_rtcm_mark(st_rtcm_types *set, uint16_t type)
{
    if (type < 4096) set->bits[type / 64] |= UINT64_C(1) << (type % 64);
}

static bool has(const st_rtcm_types *set, uint16_t type)
{
    return (set->bits[type / 64] & (UINT64_C(1) << (type % 64))) != 0;
}

/* Même en cas de panne de mémoire du relevé, l'écriture du flux doit continuer. */
static st_rtcm_stat *entry(st_rtcm_tx *tx, uint16_t type)
{
    if (tx->incomplete || type >= 4096) return nullptr;
    size_t lo = 0, hi = tx->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (tx->stats[mid].type < type)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < tx->n && tx->stats[lo].type == type) return &tx->stats[lo];
    if (tx->n == tx->cap) {
        size_t cap = tx->cap ? 2 * tx->cap : 8; /* au plus 4 096 types distincts */
        st_rtcm_stat *v = realloc(tx->stats, cap * sizeof *v);
        if (!v) {
            tx->incomplete = true;
            return nullptr;
        }
        tx->stats = v;
        tx->cap = cap;
    }
    memmove(tx->stats + lo + 1, tx->stats + lo, (tx->n - lo) * sizeof *tx->stats);
    tx->n++;
    tx->stats[lo] = (st_rtcm_stat){.type = type};
    return &tx->stats[lo];
}

void st_rtcm_missed(st_rtcm_tx *tx, uint16_t type, st_rtcm_result reason)
{
    st_rtcm_stat *s = entry(tx, type);
    if (s) s->result = reason;
}

bool st_rtcm_drained(st_rtcm_tx *tx, bool *writing, size_t remaining, int64_t now, int64_t mono)
{
    if (!*writing || remaining) return false;
    *writing = false;
    st_rtcm_stat *s = entry(tx, tx->current);
    if (s) {
        if (s->sent < UINT64_MAX) s->sent++;
        s->last_ms = now;
        s->mono_ms = mono;
        s->result = ST_RTCM_WRITTEN;
    }
    return true;
}

/* Une exclusion est explicable même en l'absence du type. La lecture de la chaîne
 * se fait après ses réécritures et injections, celle de la sortie après le filtre. */
static sj *type_json(const st_pipeline *p, const st_output *o, uint16_t t, bool produced, bool pending,
                     const st_rtcm_stat *stat)
{
    bool allowed = st_filter_passes(o->drop_types, o->n_drop, o->keep_types, o->n_keep, t);
    /* La sélection porte sur le type reçu avant conversion. */
    if ((o->msm_profile & 1) && t >= 1074 && t <= 1134 && t % 10 == 4 && stat && stat->sent)
        allowed |= st_filter_passes(o->drop_types, o->n_drop, o->keep_types, o->n_keep, t + 3);
    bool active = p->enabled && st_output_enabled(o);
    pending = active && allowed && pending;
    const char *state = "unavailable", *reason = nullptr;
    if (!allowed) {
        state = "excluded";
        reason = st_filter_passes(o->drop_types, o->n_drop, nullptr, 0, t) ? "keep" : "drop";
    } else if (pending) {
        state = "pending";
    } else if (active && stat) {
        if (stat->result == ST_RTCM_WRITTEN)
            state = "sent";
        else if (stat->result == ST_RTCM_OSNMA)
            reason = "osnma";
    } else if (active && !produced) {
        state = "not_produced";
        if (!st_filter_passes(p->drop_types, p->n_drop, p->keep_types, p->n_keep, t)) reason = "pipeline";
    }

    sj *r = sj_obj();
    if (r && sj_set(r, "type", sj_u64(t)) && sj_set(r, "produced", sj_bool(produced)) &&
        sj_set(r, "allowed", sj_bool(allowed)) && sj_set(r, "pending", sj_bool(pending)) &&
        sj_set(r, "sent", sj_u64(stat ? stat->sent : 0)) &&
        sj_set(r, "last_ms", stat && stat->sent ? sj_i64(stat->last_ms) : sj_null()) &&
        sj_set(r, "state", sj_str(state)) && sj_set(r, "reason", reason ? sj_str(reason) : sj_null()))
        return r;
    sj_free(r);
    return nullptr;
}

static const st_rtcm_stat *find(const st_rtcm_tx *tx, uint16_t type)
{
    for (size_t i = 0; i < tx->n; i++)
        if (tx->stats[i].type == type) return &tx->stats[i];
    return nullptr;
}

void st_rtcm_heard(st_rtcm_chain *c, bool observation, int64_t now)
{
    if (!c->heard_ms || now - c->heard_ms > ST_RTCM_POS_LIVE_MS) c->first_ms = now;
    c->heard_ms = now;
    if (!observation) return;
    if (!c->obs_ms || now - c->obs_ms > ST_RTCM_POS_LIVE_MS) c->since_ms = now;
    c->obs_ms = now;
}

/* Temps sans position au-delà duquel un intervalle habituel est nettement dépassé. */
static int64_t limit_for(int64_t gap)
{
    gap = gap < INT64_MAX / ST_RTCM_POS_MISSED ? gap * ST_RTCM_POS_MISSED : INT64_MAX;
    return gap > ST_RTCM_POS_FRESH_MS ? gap : ST_RTCM_POS_FRESH_MS;
}

/* L'intervalle habituel suit les plus longs. Une répétition rapprochée (rafale) ne le raccourcit que
 * si aucun intervalle comparable n'est revenu depuis deux fois sa durée. Un intervalle déjà dit trop
 * long est d'abord une panne : il ne devient le rythme que si le suivant est aussi long. */
static void rhythm_note(st_rtcm_rhythm *r, int64_t gap, int64_t now)
{
    if (r->gap_ms && gap > limit_for(r->gap_ms) && !(r->late_ms && now - r->late_ms <= gap + gap / 2)) {
        r->late_ms = now;
        return;
    }
    if (gap < r->gap_ms / 2 && now - r->gap_at_ms <= 2 * r->gap_ms) return;
    r->gap_ms = gap;
    r->gap_at_ms = now;
}

void st_rtcm_made(st_rtcm_chain *c, uint16_t type, int64_t now)
{
    if (type != 1005 && type != 1006) return;
    st_rtcm_rhythm *r = &c->pos[type == 1006];
    /* Un intervalle qui enjambe une interruption du récepteur n'est pas un rythme. */
    if (r->last_ms && r->last_ms >= c->since_ms) rhythm_note(r, now - r->last_ms, now);
    r->last_ms = now;
}

/* Temps sans position au-delà duquel elle est dite manquante : le rythme réglé (position ajoutée par
 * la Station) ou observé (position du récepteur), nettement dépassé. */
static int64_t limit_of(const st_rtcm_rhythm *r, const st_station_rewrite *declared)
{
    int64_t gap = r->gap_ms;
    if (declared) {
        uint64_t every = declared->inject_every_s;
        int64_t set = every < INT64_MAX / 1000 ? (int64_t)every * 1000 : INT64_MAX;
        if (set > gap) gap = set;
    } else if (!gap) {
        return ST_RTCM_POS_ONCE_MS;
    }
    return limit_for(gap);
}

/* Codes de `reason`, dans l'ordre où ils sont examinés :
 *   chain_off, output_off   la chaîne ou la sortie est éteinte ;
 *   output_filter           la sélection de messages de cette sortie retire la position ;
 *   chain_filter            le filtre de la chaîne la retire avant toutes les sorties (réglage qui
 *                           retire le type attendu, ou type reçu du récepteur puis retiré) ;
 *   no_data                 aucune trame reçue du récepteur ;
 *   receiver_silent         plus aucune trame reçue depuis ST_RTCM_POS_LIVE_MS ;
 *   no_observations         des trames arrivent, mais pas les observations dont la Station a besoin ;
 *   waiting                 premières trames il y a moins de ST_RTCM_POS_LIVE_MS, sans observations,
 *                           ou premières observations il y a moins de ST_RTCM_POS_START_MS, position
 *                           pas encore passée ;
 *   source_chain            l'entrée est une autre chaîne, qui ne donne pas ou plus ses trames, ses
 *                           observations ou la position (remplace alors no_data, receiver_silent et
 *                           no_observations : c'est l'autre récepteur qu'il faut regarder) ;
 *   not_declared            position non réglée, et le récepteur ne la fournit pas ;
 *   not_connected           la sortie n'est pas reliée à son caster ;
 *   pending                 la sortie est reliée, la position n'y est pas encore écrite ;
 *   stale                   plus d'écriture de la position depuis nettement plus que son rythme. */
st_rtcm_pos st_rtcm_position(const st_rtcm_tx *tx, const st_pipeline *p, size_t index, const st_rtcm_pos_ctx *c,
                             int64_t now)
{
    const st_output *o = &p->outputs[index];
    const st_rtcm_types *produced = c->produced, *pending = c->pending;
    const st_rtcm_chain *seen = c->seen;
    st_rtcm_pos v = {0};
    double ecef[3];
    const st_station_rewrite *declared = c->station && st_station_position_ecef(c->station, ecef) ? c->station : nullptr;
    uint16_t own = declared && declared->has_antenna_height ? 1006 : 1005; /* type injecté */
    static const uint16_t POS[2] = {1005, 1006};
    bool made[2], want[2], pass[2], any_made = false;
    for (int i = 0; i < 2; i++) {
        made[i] = has(produced, POS[i]);
        any_made = any_made || made[i];
    }
    /* Types attendus sur le fil : ceux que la chaîne produit ; à défaut, celui que la Station
     * ajouterait (position réglée) ou les deux (position attendue du récepteur). */
    bool any_pass = false;
    for (int i = 0; i < 2; i++) {
        want[i] = any_made ? made[i] : !declared || POS[i] == own;
        pass[i] = want[i] && st_filter_passes(o->drop_types, o->n_drop, o->keep_types, o->n_keep, POS[i]);
        any_pass = any_pass || pass[i];
        if (want[i] && !v.type) v.type = POS[i];
    }
    if (!p->enabled) {
        v.reason = "chain_off";
        return v;
    }
    if (!st_output_enabled(o)) {
        v.reason = "output_off";
        return v;
    }
    if (!any_pass) {
        v.reason = "output_filter";
        return v;
    }
    if (!any_made) {
        bool cf[2];
        for (int i = 0; i < 2; i++) cf[i] = st_filter_passes(p->drop_types, p->n_drop, p->keep_types, p->n_keep, POS[i]);
        if ((!cf[0] && !cf[1]) || (declared && !cf[own == 1006])) {
            v.reason = "chain_filter";
            return v;
        }
        /* Le récepteur envoie bien un des deux types, et le filtre de la chaîne le retire. */
        for (int i = 0; i < 2; i++) {
            if (cf[i] || !has(&seen->received, POS[i])) continue;
            v.type = POS[i];
            v.reason = "chain_filter";
            return v;
        }
    }
    /* Attente comptée depuis la dernière écriture, et au plus tôt depuis que la position peut partir :
     * reprise des observations, ouverture de la session. */
    int64_t start = seen->since_ms > c->linked_ms ? seen->since_ms : c->linked_ms, mono = 0;
    bool waits = false, fresh = false, missing = true, flows = false;
    v.type = pass[0] ? 1005 : 1006;
    for (int i = 0; i < 2; i++) {
        if (!pass[i]) continue;
        const st_rtcm_stat *s = find(tx, POS[i]);
        int64_t limit = limit_of(&seen->pos[i], declared), written = s && s->sent ? s->mono_ms : 0;
        if (written && written >= mono) {
            v.type = POS[i];
            v.count = s->sent;
            v.last_ms = s->last_ms;
            mono = written;
        }
        waits = waits || has(pending, POS[i]);
        flows = flows || (seen->pos[i].last_ms && now - seen->pos[i].last_ms <= ST_RTCM_POS_LIVE_MS);
        fresh = fresh || (written && written >= c->linked_ms && s->result == ST_RTCM_WRITTEN && now - written <= limit);
        missing = missing && now - (written > start ? written : start) > limit;
    }
    if (v.count) v.age_ms = now - mono;
    /* Une trame venue juste après la dernière observation ne prouve pas que le récepteur parle encore. */
    bool blind = !seen->obs_ms || now - seen->obs_ms > ST_RTCM_POS_LIVE_MS;
    bool silent = now - seen->heard_ms > ST_RTCM_POS_LIVE_MS ||
                  (blind && seen->obs_ms && seen->heard_ms - seen->obs_ms <= ST_RTCM_POS_LIVE_MS / 2);
    bool starting = now - seen->since_ms <= ST_RTCM_POS_START_MS;
    if (!seen->heard_ms)
        v.reason = c->borrowed ? "source_chain" : "no_data";
    else if (silent)
        v.reason = c->borrowed ? "source_chain" : "receiver_silent";
    else if (blind && now - seen->first_ms <= ST_RTCM_POS_LIVE_MS)
        v.reason = "waiting";
    else if (blind && !flows) /* délai de bascule long : la position peut encore passer sans observations */
        v.reason = c->borrowed ? "source_chain" : "no_observations";
    else if (!any_made && starting)
        v.reason = "waiting";
    else if (!any_made && c->borrowed)
        v.reason = "source_chain";
    else if (!any_made) /* la Station n'ajoute la position qu'à côté d'observations MSM */
        v.reason = declared ? "no_observations" : "not_declared";
    else if (!c->linked)
        v.reason = "not_connected";
    else if (fresh)
        v.sent = true;
    else if (waits || !missing)
        v.reason = "pending";
    else
        v.reason = c->borrowed && !declared ? "source_chain" : "stale";
    return v;
}

bool st_rtcm_pos_setting(const st_rtcm_pos *v)
{
    return v->reason && (!strcmp(v->reason, "output_filter") || !strcmp(v->reason, "chain_filter"));
}

sj *st_rtcm_pos_json(const st_rtcm_pos *v)
{
    sj *r = sj_obj();
    if (r && sj_set(r, "sent", sj_bool(v->sent)) && sj_set(r, "reason", v->reason ? sj_str(v->reason) : sj_null()) &&
        sj_set(r, "type", v->type ? sj_u64(v->type) : sj_null()) && sj_set(r, "count", sj_u64(v->count)) &&
        sj_set(r, "last_ms", v->last_ms ? sj_i64(v->last_ms) : sj_null()))
        return r;
    sj_free(r);
    return nullptr;
}

sj *st_rtcm_output(const st_rtcm_tx *tx, const st_pipeline *p, size_t index, const st_rtcm_types *produced,
                   const st_rtcm_types *pending)
{
    if (tx->incomplete) return nullptr;
    const st_output *o = &p->outputs[index];
    st_rtcm_types show = *produced;
    st_rtcm_mark(&show, 1005);
    st_rtcm_mark(&show, 1006);
    st_rtcm_mark(&show, 1033);
    for (size_t i = 0; i < o->n_keep; i++) st_rtcm_mark(&show, o->keep_types[i]);
    for (size_t i = 0; i < o->n_drop; i++) st_rtcm_mark(&show, o->drop_types[i]);

    sj *out = sj_obj();
    if (!out) return nullptr;
    if (!sj_set(out, "chain", sj_str(p->id)) || !sj_set(out, "index", sj_u64(index)) ||
        !sj_set(out, "mountpoint", sj_str(o->mountpoint)) || !sj_set(out, "types", sj_arr()))
        goto fail;
    sj *types = sj_get_mut(out, "types");
    size_t i = 0;
    for (uint16_t t = 0; t < 4096; t++) {
        const st_rtcm_stat *stat = i < tx->n && tx->stats[i].type == t ? &tx->stats[i++] : nullptr;
        if (!stat && !has(&show, t) && !has(pending, t)) continue;
        if (!sj_push(types, type_json(p, o, t, has(produced, t), has(pending, t), stat))) goto fail;
    }
    return out;
fail:
    sj_free(out);
    return nullptr;
}
