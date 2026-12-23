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

bool st_rtcm_drained(st_rtcm_tx *tx, bool *writing, size_t remaining, int64_t now)
{
    if (!*writing || remaining) return false;
    *writing = false;
    st_rtcm_stat *s = entry(tx, tx->current);
    if (s) {
        if (s->sent < UINT64_MAX) s->sent++;
        s->last_ms = now;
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

/* Codes de `reason`, du plus certain au moins certain :
 *   chain_off, output_off   la chaîne ou la sortie est éteinte ;
 *   output_filter           la sélection de messages de cette sortie retire la position ;
 *   chain_filter            le filtre de la chaîne la retire avant toutes les sorties (réglage qui
 *                           retire le type attendu, ou type reçu du récepteur puis retiré) ;
 *   pending                 la trame attend son écriture, ou vient d'être produite ;
 *   osnma                   le contrôle OSNMA a retenu la trame ;
 *   no_data                 la chaîne n'a encore produit aucun message ;
 *   receiver_silent         la chaîne ne produit plus rien depuis ST_RTCM_POS_LIVE_MS ;
 *   not_declared            position non réglée, et le récepteur ne la fournit pas ;
 *   no_observations         position réglée, mais aucune observation à accompagner ;
 *   not_connected           la chaîne produit, mais rien n'est écrit vers ce caster ;
 *   stale                   pas d'écriture de la position depuis ST_RTCM_POS_FRESH_MS alors que
 *                           les autres messages partent. */
st_rtcm_pos st_rtcm_position(const st_rtcm_tx *tx, const st_pipeline *p, size_t index, const st_rtcm_pos_ctx *c,
                             int64_t now)
{
    const st_output *o = &p->outputs[index];
    const st_rtcm_types *produced = c->produced, *pending = c->pending;
    st_rtcm_pos v = {0};
    double ecef[3];
    bool declared = p->has_station && st_station_position_ecef(&p->station, ecef);
    uint16_t own = p->has_station && p->station.has_antenna_height ? 1006 : 1005; /* type injecté */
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
            if (cf[i] || !c->received || !has(c->received, POS[i])) continue;
            v.type = POS[i];
            v.reason = "chain_filter";
            return v;
        }
    }
    int64_t live = 0;
    bool any_type = false;
    for (size_t i = 0; i < tx->n; i++)
        if (tx->stats[i].sent && tx->stats[i].last_ms > live) live = tx->stats[i].last_ms;
    for (size_t i = 0; i < 64; i++) any_type = any_type || produced->bits[i];
    bool waits = false, held = false;
    v.type = pass[0] ? 1005 : 1006;
    for (int i = 0; i < 2; i++) {
        if (!pass[i]) continue;
        const st_rtcm_stat *s = find(tx, POS[i]);
        if (s && s->sent && s->last_ms >= v.last_ms) {
            v.type = POS[i];
            v.count = s->sent;
            v.last_ms = s->last_ms;
            if (s->result == ST_RTCM_WRITTEN && now - s->last_ms <= ST_RTCM_POS_FRESH_MS) v.sent = true;
        }
        waits = waits || has(pending, POS[i]);
        held = held || (s && s->result == ST_RTCM_OSNMA);
    }
    if (v.sent) return v;
    bool writing = live && now - live <= ST_RTCM_POS_LIVE_MS;
    bool silent = !c->made_ms || now - c->made_ms > ST_RTCM_POS_LIVE_MS;
    /* Ancienneté de la position : sa dernière écriture ici, à défaut sa dernière sortie de la chaîne. */
    int64_t ref = v.last_ms ? v.last_ms : c->pos_ms;
    if (waits)
        v.reason = "pending";
    else if (held)
        v.reason = "osnma";
    else if (!any_type)
        v.reason = "no_data";
    else if (silent)
        v.reason = "receiver_silent";
    else if (!any_made)
        v.reason = declared ? "no_observations" : "not_declared";
    else if (!writing)
        v.reason = "not_connected";
    else
        v.reason = ref && now - ref > ST_RTCM_POS_FRESH_MS ? "stale" : "pending";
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
