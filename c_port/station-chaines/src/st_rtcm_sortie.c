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
