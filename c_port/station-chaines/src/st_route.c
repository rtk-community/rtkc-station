/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cœur des chaînes : choix de l'entrée, complément, boucle `route` (lot A, tranche 2). Voir
 * st_route.h. */
#include "station/st_route.h"
#include "st_fin.h"
#include "st_releve.h"

#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_eph.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_msm.h"
#include "gnss_codec/gc_station.h"
#include "gnss_codec/gc_time.h"
#include "st_integrity.h"

#ifdef ST_REPLAY_BOUNDARY
#include "../tests/route_boundary.h"
#endif

#define NEVER (INT64_MIN / 2)
#define EPOCH_WAIT_MAX_MS 3000
#define EPH_REPEAT_MS 25000
#define DAY_MS 86400000LL

static int64_t rem_euclid(int64_t a, int64_t m)
{
    int64_t r = a % m;
    return r < 0 ? r + m : r;
}

static void payload_of(const uint8_t *raw, size_t n, const uint8_t **p, size_t *pn)
{
    size_t off;
    gc_frame_payload(raw, n, &off, pn);
    *p = raw + off;
}

bool st_is_observation(uint16_t t) { return (t >= 1001 && t <= 1004) || (t >= 1009 && t <= 1012) || (t >= 1071 && t <= 1137); }

static bool closes_legacy(const uint8_t *payload, size_t n)
{
    uint16_t t = gc_msg_type(payload, n);
    size_t bit;
    if (t >= 1001 && t <= 1004)
        bit = 54;
    else if (t >= 1009 && t <= 1012)
        bit = 51;
    else
        return false;
    return bit / 8 < n && ((payload[bit / 8] >> (7 - bit % 8)) & 1) == 0;
}

bool st_closes_epoch(const uint8_t *payload, size_t n)
{
    gc_msm_header h;
    return gc_decode_msm_header(payload, n, &h) == GC_OK ? !h.multiple_message : closes_legacy(payload, n);
}

/* ---- Selector ----------------------------------------------------------------------------- */

/* Les octets continuent parfois alors que le temps des mesures ne progresse
 * plus. Une horloge douteuse ou un flux non MSM ne permettent pas de conclure. */
typedef struct st_progress {
    int64_t epoch, advanced, interval, observed, age;
    uint64_t connection;
    unsigned repeats, resumed;
    bool valid, progressing, frozen, recovering, emitting;
} st_progress;

static void measure(st_selector *s, size_t i, uint64_t connection, const uint8_t *p, size_t n,
                    int64_t wall, int64_t mono)
{
    st_progress *v = &s->progress[i];
    gc_msm_header h;
    int64_t age, epoch;
    if (gc_decode_msm_header(p, n, &h) != GC_OK) {
        *v = (st_progress){0};
        return;
    }
    if (gc_latency_ms(&h.epoch, wall, &age) != GC_OK || age < -1000 ||
        ckd_sub(&epoch, wall, age)) {
        /* L'heure GPS se replie : une mesure figée paraît future au bout d'une
         * demi-semaine. Elle n'a pas avancé pour autant. */
        if (!v->frozen) *v = (st_progress){0};
        return;
    }
    if (h.multiple_message) return;
    /* Une nouvelle connexion ou un silence ne fait pas avancer la mesure. */
    bool newer = v->connection != connection && epoch > v->epoch;
    bool silent = mono < v->observed || mono - v->observed >= s->failover_ms;
    /* Pendant le délai de retour, une coupure efface la preuve de reprise. */
    if (v->recovering && (silent || v->connection != connection)) {
        v->frozen = true;
        v->recovering = false;
        v->resumed = 0;
    }
    if (!v->valid || (!v->frozen && (newer || silent))) {
        *v = (st_progress){.valid = true, .connection = connection, .epoch = epoch,
                           .advanced = mono, .observed = mono};
        return;
    }
    v->observed = mono;
    v->connection = connection;
    int64_t gap = mono - v->advanced;
    if (epoch > v->epoch) {
        if (v->recovering && (age >= 5000 || gap >= s->failover_ms)) {
            v->frozen = true;
            v->recovering = false;
            v->resumed = 0;
        } else if (v->recovering && mono - s->alive_since[i] >= s->failover_ms) {
            v->recovering = false;
        }
        if (v->frozen) {
            /* Une époque isolée ne prouve pas la reprise, une file en retard
             * qui défile à vitesse normale non plus. */
            v->resumed = age >= 5000 ? 0 : gap < s->failover_ms ? v->resumed + 1 : 1;
            if (v->resumed >= 3) {
                v->frozen = false;
                v->recovering = true;
                s->alive_since[i] = mono;
            }
        } else if (gap > v->interval) v->interval = gap;
        v->age = age;
        v->progressing = age < 5000;
        v->advanced = mono;
        v->epoch = epoch;
        v->repeats = 0;
    } else {
        /* Nécessite des fins d'époque répétées. Ne pas traiter les fragments
         * d'une même mesure ou un simple silence comme un blocage. */
        if (v->repeats < 3) v->repeats++;
        /* Avant la première avancée, la cadence reste inconnue : attendre plus
         * d'une minute avant de conclure. */
        if (v->repeats >= 3 && gap >= (v->interval ? 5000 : 90000) && gap >= s->failover_ms &&
            gap / 4 >= v->interval && age >= 5000) {
            v->frozen = true;
            v->recovering = false;
            v->resumed = 0;
        }
    }
}

bool st_selector_init(st_selector *s, size_t n, int64_t failover_ms)
{
    *s = (st_selector){.failover_ms = failover_ms, .n = n};
    s->last_obs = malloc((n + 1) * sizeof *s->last_obs);
    s->alive_since = malloc((n + 1) * sizeof *s->alive_since);
    s->progress = calloc(n + 1, sizeof *s->progress);
    if (!s->last_obs || !s->alive_since || !s->progress) {
        st_selector_free(s);
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        s->last_obs[i] = NEVER;
        s->alive_since[i] = INT64_MAX;
    }
    return true;
}

void st_selector_free(st_selector *s)
{
    free(s->last_obs);
    free(s->alive_since);
    free(s->progress);
    s->progress = nullptr;
    s->last_obs = s->alive_since = nullptr;
}

static bool fresh(const st_selector *s, size_t i, int64_t now)
{
    const st_progress *v = &s->progress[i];
    if (!v->progressing || v->frozen || now < v->advanced) return false;
    int64_t elapsed = now - v->advanced;
    return elapsed < s->failover_ms && elapsed <= 2000 && v->age + elapsed < 5000;
}

static bool has_fresh(const st_selector *s, int64_t now)
{
    for (size_t i = 0; i < s->n; i++)
        if (fresh(s, i, now)) return true;
    return false;
}

/* Des époques arrivent encore de cette entrée, figées ou non. */
static bool speaking(const st_selector *s, size_t i, int64_t now)
{
    const st_progress *v = &s->progress[i];
    return now >= v->observed && now - v->observed < s->failover_ms;
}

/* L'entrée active est figée mais son époque est déjà partie en partie : la
 * laisser finir, comme pour une bascule en attente et dans la même limite. */
static bool finishing(const st_selector *s, int64_t now)
{
    if (!s->has_active || !s->progress[s->active].frozen || !s->progress[s->active].emitting) return false;
    int64_t last = s->last_obs[s->active];
    return now >= last && now - last < s->failover_ms && now - last <= EPOCH_WAIT_MAX_MS;
}

static bool alive(const st_selector *s, size_t i, int64_t now) {
    if (s->progress[i].frozen) {
        /* Une fois sur le secours, ne pas revenir vers une mesure figée tant
         * qu'il fournit des mesures, même en retard. */
        size_t a = s->active;
        if (s->has_active && a != i && !s->progress[a].frozen && now >= s->last_obs[a] &&
            now - s->last_obs[a] < s->failover_ms) return false;
        if (has_fresh(s, now)) return false;
    }
    /* Une observation datée d'avant une remise à l'heure ne garde pas la priorité. */
    return now >= s->last_obs[i] && now - s->last_obs[i] < s->failover_ms;
}

/* `desired(now)` : faux pour None. */
static bool desired(const st_selector *s, int64_t now, size_t *out)
{
    bool active_alive = s->has_active && alive(s, s->active, now);
    /* Si le gel justifie de passer outre une priorité, seuls les secours
     * qui en apportent la preuve sont candidats. Garder l'ordre à fraîcheur
     * égale et la sélection habituelle en l'absence de mesure fraîche. */
    bool require_fresh = s->has_active && s->progress[s->active].frozen && has_fresh(s, now);
    /* Cette preuve se demande pour prendre une entrée, pas pour la garder : un
     * secours lent mais sain serait quitté puis repris à chacune de ses époques
     * tant que le principal reste figé, débranché ou non. Un secours dont les
     * mesures arrivent en retard cède, lui, sa place à un secours à jour. */
    bool keep = active_alive && s->progress[s->active].progressing && !s->progress[s->active].frozen &&
                !s->progress[s->active].recovering;
    for (size_t i = 0; i < s->n; i++) {
        /* Pendant le délai de retour du principal, ne pas intercaler
         * un secours mieux classé dont les observations restent en retard.
         * S'il se tait, plus de retour en cours : la sélection habituelle
         * évite l'aller-retour avec un secours lent mais sain. */
        if (!require_fresh && (s->progress[i].frozen || (s->progress[i].recovering && speaking(s, i, now))))
            require_fresh = has_fresh(s, now);
        if (!(keep && s->active == i) && (require_fresh ? !fresh(s, i, now) : !alive(s, i, now))) continue;
        if ((s->has_active && s->active == i) || !active_alive) {
            *out = i;
            return true;
        }
        if (now - s->alive_since[i] >= s->failover_ms) {
            *out = i;
            return true;
        }
    }
    if (active_alive) {
        *out = s->active;
        return true;
    }
    return false;
}

/* Une fin observée sur la même entrée en veille prouve que le MSM
 * suivant commence une époque. Une reconnexion retire cette preuve. */
typedef struct st_boundary {
    uint64_t connection;
    uint16_t station;
    bool closed, starts;
} st_boundary;

static bool switch_to(st_selector *s, bool has, size_t to, int64_t now)
{
    s->has_pending = false;
    if (has == s->has_active && (!has || to == s->active)) return false;
    bool had = s->has_active;
    if (had) s->progress[s->active].emitting = false;
    s->has_await = had && has;
    if (s->has_await) s->await_since = now;
    s->has_active = has;
    s->active = has ? to : 0;
    return had && has;
}

st_route_kind st_selector_on_frame(st_selector *s, size_t idx, uint16_t t, bool end_of_epoch, int64_t now,
                                   bool *switched)
{
    *switched = false;
    if (st_is_observation(t)) {
        if (!alive(s, idx, now) || s->alive_since[idx] > now) s->alive_since[idx] = now;
        s->last_obs[idx] = now;
    }
    size_t w = 0;
    bool hw = desired(s, now, &w);
    bool same = hw == s->has_active && (!hw || w == s->active);
    if (!same) {
        /* Le gel se constate sur la fin du MSM. Si les premières trames
         * sont déjà parties, finir sous le même identifiant avant la relève,
         * comme pour une bascule en attente. Ne pas rejouer une trame seule. */
        if (hw && s->has_active && s->active == idx && s->progress[idx].frozen &&
            s->progress[idx].emitting && end_of_epoch && st_is_observation(t)) {
            *switched = switch_to(s, true, w, now);
            return ST_ROUTE_EMIT;
        }
        bool active_alive = s->has_active && (alive(s, s->active, now) || finishing(s, now));
        if (active_alive && hw && s->has_pending && s->pending == w) {
            if (now - s->pending_since > EPOCH_WAIT_MAX_MS) *switched = switch_to(s, hw, w, now);
        } else if (active_alive && hw) {
            s->has_pending = true;
            s->pending = w;
            s->pending_since = now;
        } else {
            *switched = switch_to(s, hw, w, now);
        }
    } else {
        s->has_pending = false;
    }
    if (!s->has_active || s->active != idx) return ST_ROUTE_STANDBY;
    if (s->has_await && s->boundaries && st_is_observation(t) && s->boundaries[idx].starts)
        s->has_await = false;
    if (s->has_await && st_is_observation(t)) {
        if (end_of_epoch || now - s->await_since > EPOCH_WAIT_MAX_MS) s->has_await = false;
        if (end_of_epoch || s->has_await) return ST_ROUTE_STANDBY;
    }
    if (st_is_observation(t)) s->progress[idx].emitting = !end_of_epoch;
    if (end_of_epoch && st_is_observation(t) && s->has_pending) *switched |= switch_to(s, true, s->pending, now);
    return ST_ROUTE_EMIT;
}

bool st_selector_on_tick(st_selector *s, int64_t now)
{
    bool active_alive = s->has_active && (alive(s, s->active, now) || finishing(s, now));
    if (active_alive) {
        if (s->has_pending && now - s->pending_since > EPOCH_WAIT_MAX_MS) {
            /* La fin d'époque a tardé : la cible peut s'être tue entre-temps. */
            size_t w;
            if (desired(s, now, &w) && w == s->pending) return switch_to(s, true, w, now);
            s->has_pending = false;
        }
        return false;
    }
    size_t w = 0;
    bool hw = desired(s, now, &w);
    if (hw == s->has_active && (!hw || w == s->active)) return false;
    return switch_to(s, hw, w, now);
}

/* ---- EphSeen ------------------------------------------------------------------------------ */

void st_eph_seen_free(st_eph_seen *e)
{
    free(e->v);
    *e = (st_eph_seen){0};
}

void st_eph_seen_clear(st_eph_seen *e) { e->n = 0; }

static st_eph_seen_e *eph_find(st_eph_seen *e, const gc_eph_id *id)
{
    for (size_t i = 0; i < e->n; i++)
        if (e->v[i].t == id->msg_type && e->v[i].sys == id->sys && e->v[i].prn == id->prn) return &e->v[i];
    return nullptr;
}

static bool eph_set(st_eph_seen *e, const gc_eph_id *id, int64_t now)
{
    st_eph_seen_e *x = eph_find(e, id);
    if (!x) {
        if (e->n == e->cap) {
            size_t c = e->cap ? e->cap * 2 : 32;
            st_eph_seen_e *v = realloc(e->v, c * sizeof *v);
            if (!v) return false;
            e->v = v;
            e->cap = c;
        }
        x = &e->v[e->n++];
        *x = (st_eph_seen_e){.t = id->msg_type, .sys = id->sys, .prn = id->prn};
    }
    x->issue = id->issue;
    x->at = now;
    return true;
}

bool st_eph_seen_note_receiver(st_eph_seen *e, const uint8_t *raw, size_t n, int64_t now)
{
    const uint8_t *p;
    size_t pn;
    payload_of(raw, n, &p, &pn);
    gc_eph_id id;
    if (gc_ephemeris_id(p, pn, &id) != GC_OK) return true;
    return eph_set(e, &id, now);
}

int st_eph_seen_admit(st_eph_seen *e, const uint8_t *raw, size_t n, int64_t now)
{
    const uint8_t *p;
    size_t pn;
    payload_of(raw, n, &p, &pn);
    gc_eph_id id;
    if (gc_ephemeris_id(p, pn, &id) != GC_OK) return 0;
    st_eph_seen_e *x = eph_find(e, &id);
    if (x && x->issue == id.issue && now - x->at < EPH_REPEAT_MS) return 0;
    return eph_set(e, &id, now) ? 1 : -1;
}

/* ---- Completer ---------------------------------------------------------------------------- */

int32_t st_complete_constellation_of(uint16_t t)
{
    if ((t >= 1071 && t <= 1077) || t == 1019) return 'G';
    if ((t >= 1081 && t <= 1087) || t == 1020) return 'R';
    if ((t >= 1091 && t <= 1097) || t == 1045 || t == 1046) return 'E';
    if (t >= 1101 && t <= 1107) return 'S';
    if ((t >= 1111 && t <= 1117) || t == 1044) return 'J';
    if ((t >= 1121 && t <= 1127) || t == 1042) return 'C';
    if ((t >= 1131 && t <= 1137) || t == 1041) return 'I';
    return 0;
}

static bool is_eph(uint16_t t) { return t == 1019 || t == 1020 || t == 1041 || t == 1042 || t == 1044 || t == 1045 || t == 1046; }

int64_t st_complete_epoch_key(const gc_msm_epoch *e)
{
    int64_t ms;
    switch (e->kind) {
    case GC_EPOCH_GPS_TOW: ms = (int64_t)e->tow; break;
    case GC_EPOCH_BDS_TOW: ms = (int64_t)e->tow + 14000; break;
    default: ms = (int64_t)e->tod_ms - 3 * 3600000LL + gc_current_gps_utc_leap_s() * 1000; break;
    }
    return rem_euclid(ms, DAY_MS);
}

static bool same_epoch(int64_t a, int64_t b)
{
    int64_t d = rem_euclid(a - b, DAY_MS);
    return d <= 10 || d >= DAY_MS - 10;
}

void st_frames_free(st_frames *f)
{
    for (size_t i = 0; i < f->n; i++) free(f->v[i].p);
    free(f->v);
    *f = (st_frames){0};
}

bool st_frames_push_own(st_frames *f, uint8_t *p, size_t n)
{
    if (f->n == f->cap) {
        size_t c = f->cap ? f->cap * 2 : 8;
        st_frame *v = realloc(f->v, c * sizeof *v);
        if (!v) {
            free(p);
            return false;
        }
        f->v = v;
        f->cap = c;
    }
    f->v[f->n++] = (st_frame){p, n};
    return true;
}

bool st_frames_push(st_frames *f, const uint8_t *p, size_t n)
{
    uint8_t *c = malloc(n + 1);
    if (!c) return false;
    memcpy(c, p, n);
    return st_frames_push_own(f, c, n);
}

void st_completer_init(st_completer *c) { *c = (st_completer){0}; }

void st_completer_free(st_completer *c)
{
    for (size_t i = 0; i < c->n_pending; i++) free(c->pending[i].p);
    free(c->pending);
    free(c->closed_other);
    free(c->held_p);
    *c = (st_completer){0};
}

void st_completer_reset_source(st_completer *c)
{
    uint64_t added = c->added;
    st_completer_free(c);
    c->added = added;
}

static bool is_missing(const st_completer *c, uint32_t ch, int64_t now)
{
    return ch >= 128 || !c->has_own_obs[ch] || now - c->own_obs[ch] > ST_COMPLETE_MISSING_AFTER_MS;
}

size_t st_completer_missing(const st_completer *c, int64_t now, const uint32_t *seen, size_t n, uint32_t *out)
{
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (is_missing(c, seen[i], now)) out[k++] = seen[i];
    return k;
}

bool st_completer_deadline(const st_completer *c, int64_t *d)
{
    if (!c->has_held) return false;
    *d = c->held_since + ST_COMPLETE_HOLD_MS;
    return true;
}

/* `release(e, closing)` : la trame de clôture (possédée) est prise. */
static bool release(st_completer *c, int64_t e, uint8_t *closing, size_t cn, st_frames *out)
{
    size_t keep = 0;
    bool ok = true;
    for (size_t i = 0; i < c->n_pending; i++) {
        st_complete_pending *q = &c->pending[i];
        if (same_epoch(q->e, e)) {
            uint8_t *f = malloc(GC_MAX_FRAME);
            size_t fl = 0;
            gc_frame_error fe;
            if (f && gc_try_encode_frame(q->p, q->n, f, GC_MAX_FRAME, &fl, &fe) == GC_OK) {
                if (st_frames_push_own(out, f, fl))
                    c->added++;
                else
                    ok = false;
            } else {
                if (!f) ok = false;
                free(f);
            }
            free(q->p);
        } else if (rem_euclid(q->e - e, DAY_MS) < DAY_MS / 2) {
            c->pending[keep++] = *q;
        } else {
            free(q->p);
        }
    }
    c->n_pending = keep;
    c->has_released = true;
    c->released = e;
    if (!st_frames_push_own(out, closing, cn)) ok = false;
    return ok;
}

static bool has_pending_or_soon(const st_completer *c, int64_t e, int64_t now)
{
    for (size_t i = 0; i < c->n_pending; i++)
        if (same_epoch(c->pending[i].e, e)) return true;
    return c->active_recently && now - c->last_other_ms <= 3000;
}

static void set_ch(bool *has, int64_t *v, size_t *count, uint32_t ch, int64_t now)
{
    if (ch >= 128) return;
    if (!has[ch] && count) (*count)++;
    has[ch] = true;
    v[ch] = now;
}

bool st_completer_own(st_completer *c, const uint8_t *raw, size_t n, int64_t now, st_frames *out)
{
    const uint8_t *p;
    size_t pn;
    payload_of(raw, n, &p, &pn);
    uint16_t t = gc_frame_msg_type(raw, n);
    if (is_eph(t)) {
        int32_t ch = st_complete_constellation_of(t);
        if (ch) set_ch(c->has_own_eph, c->own_eph, nullptr, (uint32_t)ch, now);
        return st_frames_push(out, raw, n);
    }
    gc_msm_header h;
    if (gc_decode_msm_header(p, pn, &h) != GC_OK) return st_frames_push(out, raw, n);
    int32_t ch = st_complete_constellation_of(h.msg_type);
    if (ch) set_ch(c->has_own_obs, c->own_obs, &c->n_own_obs, (uint32_t)ch, now);
    c->has_station_id = true;
    c->station_id = h.station_id;
    if (h.multiple_message) return st_frames_push(out, raw, n);
    int64_t e = st_complete_epoch_key(&h.epoch);
    bool ok = true;
    if (c->has_held) {
        c->has_held = false;
        uint8_t *hp = c->held_p;
        c->held_p = nullptr;
        ok = release(c, c->held_e, hp, c->held_n, out);
    }
    uint8_t *copy = malloc(n + 1);
    if (!copy) return false;
    memcpy(copy, raw, n);
    bool closed = false;
    for (size_t i = 0; i < c->n_closed && !closed; i++) closed = same_epoch(c->closed_other[i], e);
    if (closed || !has_pending_or_soon(c, e, now)) {
        ok = release(c, e, copy, n, out) && ok;
    } else {
        c->has_held = true;
        c->held_e = e;
        c->held_p = copy;
        c->held_n = n;
        c->held_since = now;
    }
    return ok;
}

bool st_completer_other(st_completer *c, const uint8_t *raw, size_t n, int64_t now, st_frames *out)
{
    uint16_t t = gc_frame_msg_type(raw, n);
    size_t keep = 0;
    for (size_t i = 0; i < c->n_pending; i++) {
        if (now - c->pending[i].at <= 2000)
            c->pending[keep++] = c->pending[i];
        else
            free(c->pending[i].p);
    }
    c->n_pending = keep;
    if (c->n_closed > 8) {
        size_t drop = c->n_closed - 8;
        memmove(c->closed_other, c->closed_other + drop, 8 * sizeof *c->closed_other);
        c->n_closed = 8;
    }
    if (is_eph(t)) {
        int32_t ch = st_complete_constellation_of(t);
        if (!ch) return true;
        bool own_eph_recent = c->has_own_eph[ch] && now - c->own_eph[ch] < 300000;
        if (is_missing(c, (uint32_t)ch, now) && !own_eph_recent && c->n_own_obs) {
            c->added++;
            return st_frames_push(out, raw, n);
        }
        return true;
    }
    const uint8_t *p;
    size_t pn;
    payload_of(raw, n, &p, &pn);
    gc_msm_header h;
    if (gc_decode_msm_header(p, pn, &h) != GC_OK) return true;
    int64_t e = st_complete_epoch_key(&h.epoch);
    bool closes = !h.multiple_message;
    int32_t ch = st_complete_constellation_of(h.msg_type);
    bool keepit = ch && is_missing(c, (uint32_t)ch, now) && c->n_own_obs;
    bool late = c->has_released && same_epoch(c->released, e);
    if (keepit) {
        c->active_recently = true;
        c->last_other_ms = now;
        if (!late) {
            if (c->n_pending == c->cap_pending) {
                size_t cap = c->cap_pending ? c->cap_pending * 2 : 16;
                st_complete_pending *v = realloc(c->pending, cap * sizeof *v);
                if (!v) return false;
                c->pending = v;
                c->cap_pending = cap;
            }
            uint8_t *q = malloc(pn + 1);
            if (!q) return false;
            memcpy(q, p, pn);
            if (pn > 6) q[6] |= 0x02;
            if (c->has_station_id && pn >= 3) {
                uint16_t id = c->station_id & 0x0fff;
                q[1] = (uint8_t)((q[1] & 0xf0) | ((id >> 8) & 0x0f));
                q[2] = (uint8_t)(id & 0xff);
            }
            c->pending[c->n_pending++] = (st_complete_pending){e, now, q, pn};
        }
    }
    if (closes) {
        if (c->n_closed == c->cap_closed) {
            size_t cap = c->cap_closed ? c->cap_closed * 2 : 16;
            int64_t *v = realloc(c->closed_other, cap * sizeof *v);
            if (!v) return false;
            c->closed_other = v;
            c->cap_closed = cap;
        }
        c->closed_other[c->n_closed++] = e;
        if (c->has_held && same_epoch(c->held_e, e)) {
            c->has_held = false;
            uint8_t *hp = c->held_p;
            c->held_p = nullptr;
            return release(c, c->held_e, hp, c->held_n, out);
        }
    }
    return true;
}

bool st_completer_flush(st_completer *c, st_frames *out)
{
    if (!c->has_held) return true;
    c->has_held = false;
    uint8_t *hp = c->held_p;
    c->held_p = nullptr;
    return release(c, c->held_e, hp, c->held_n, out);
}

bool st_completer_on_timeout(st_completer *c, int64_t now, st_frames *out)
{
    int64_t d;
    return !st_completer_deadline(c, &d) || now < d || st_completer_flush(c, out);
}

/* ---- route ------------------------------------------------------------------------------- */

typedef struct {
    size_t input; /* rang dans p->inputs */
    st_processor *proc;
    st_station_rewrite st; /* déclaration de l'autre chaîne (chaînes empruntées à la configuration) */
} alt_proc;

/* Une position, une description d'antenne, le récepteur et les biais GLONASS.
 * Ne jamais conserver les observations pour une reconnexion. */
typedef struct {
    gc_frame frame;
    int64_t at;
    uint64_t connection;
} reference;

static int slot(uint16_t t)
{
    switch (t) {
    case 1005: case 1006: return 0;
    case 1007: case 1008: return 1;
    case 1033: return 2;
    case 1230: return 3;
    default: return -1;
    }
}

static uint16_t station_of(const uint8_t *f) { return (uint16_t)((f[4] & 15) * 256 + f[5]); }

static void remember(reference *refs, const uint8_t *f, size_t n, int64_t now, uint64_t connection)
{
    if (n < 10 || n > GC_MAX_FRAME) return;
    uint16_t t = gc_frame_msg_type(f, n);
    int index = slot(t);
    if (index < 0 || !refs || gc_crc24q(f, n)) return;
    gc_station_position pos;
    gc_receiver_info info;
    gc_glonass_bias bias;
    if ((index == 0 && gc_decode_1005(f + 3, n - 6, &pos) != GC_OK) ||
        (index == 2 && gc_decode_1033(f + 3, n - 6, &info) != GC_OK) ||
        (index == 3 && gc_decode_1230(f + 3, n - 6, &bias) != GC_OK)) return;
    if (index == 1) {
        size_t end = 8u + f[6];
        if (end > n - 3 || (t == 1008 && (end >= n - 3 || end + 1 + f[end] != n - 3))) return;
    }
    reference *v = refs + index;
    v->at = now;
    v->connection = connection;
    v->frame.len = n;
    memcpy(v->frame.raw, f, n);
}

static bool recent_ref(const reference *v, int64_t now)
{
    return v->frame.len && now >= v->at && now - v->at <= 300000;
}

struct st_router {
    const st_pipeline *p;
    st_pipeline_status *ps;
    st_route_out_fn emit, raw;
    void *arg;
    st_processor *proc;
    st_proc_status pst;
    st_sky sky;
    st_integrity integrity;
    bool *is_chain;
    ptrdiff_t *rank; /* -1 : complément */
    size_t n_receivers;
    st_station_id_slot *ids;
    alt_proc *alt;
    size_t n_alt;
    const st_processor *emetteur; /* traitement de la trame émise en ce moment */
    bool filter_msm;
    st_out_frame tail;
    st_fin_key tail_key;
    const st_processor *tail_source;
    int64_t tail_at, tail_seen; /* trame retenue, dernière trame de la même époque */
    bool has_complete;
    bool herite; /* comportement de l'oracle Rust (essais de parité seulement) */
    st_completer comp;
    uint32_t seen_other[16];
    size_t n_seen_other;
    uint32_t missing[16];
    st_selector sel;
    st_eph_seen eph;
    reference *early; /* reçues avant sélection, par entrée */
    reference refs[ST_REFERENCES];
    bool has_id;
    uint16_t id;
    int64_t obs_at;
    st_type_stat *types;
    size_t n_types, cap_types;
    bool has_auto;
    st_sat_view *vsky; /* copie de la vue du ciel (`s.sky`) */
    char (*vstr)[16];
    st_cnr *vcnr;
    char (*vsig)[12];
};

bool st_router_observation(const st_router *r, size_t index, int64_t *mono, bool *figee)
{
    if (index >= r->p->n_inputs || r->rank[index] < 0) return false;
    size_t i = (size_t)r->rank[index];
    if (r->sel.last_obs[i] == NEVER) return false;
    const st_progress *v = &r->sel.progress[i];
    *figee = v->frozen;
    /* Les répétitions d'une époque figée ne sont pas de nouvelles observations. */
    *mono = v->valid ? v->advanced : r->sel.last_obs[i];
    return true;
}

static bool input_of(const st_router *r, size_t *out)
{
    if (!r->sel.has_active) return false;
    for (size_t i = 0; i < r->p->n_inputs; i++)
        if (r->rank[i] == (ptrdiff_t)r->sel.active) {
            *out = i;
            return true;
        }
    return false;
}

/* Traitement (position, identifiant) des trames de l'entrée `i`. */
static st_processor *proc_of(const st_router *r, size_t i)
{
    for (size_t k = 0; k < r->n_alt; k++)
        if (r->alt[k].input == i) return r->alt[k].proc;
    return r->proc;
}

static st_processor *current_proc(st_router *r)
{
    size_t i;
    return input_of(r, &i) ? proc_of(r, i) : r->proc;
}

/* Le complément vient d'un récepteur de la même antenne que la chaîne (st_config_valid.c). Quand la
 * chaîne diffuse le secours d'une autre antenne, ses mesures ne vont pas avec : complément à l'arrêt.
 * Un secours lu directement (seconde entrée qui n'est pas une chaîne) ne déclare pas son antenne : il
 * est tenu pour une autre. */
static bool completes(const st_router *r)
{
    size_t i;
    if (!r->has_complete) return false;
    if (r->herite || !input_of(r, &i)) return true;
    return r->is_chain[i] ? proc_of(r, i) == r->proc : r->rank[i] == 0;
}

const st_station_rewrite *st_router_station(const st_router *r, bool *borrowed)
{
    size_t in = 0;
    (void)input_of(r, &in);
    *borrowed = false;
    for (size_t k = 0; k < r->n_alt; k++)
        if (r->alt[k].input == in) {
            *borrowed = true;
            return &r->alt[k].st;
        }
    return r->p->has_station ? &r->p->station : nullptr;
}

const st_station_rewrite *st_router_voisine(const st_router *r)
{
    for (size_t k = 0; k < r->n_alt; k++)
        if (r->alt[k].proc == r->emetteur) return &r->alt[k].st;
    return nullptr;
}

/* Recopie des compteurs du Processor dans l'état de la chaîne. */
static void sync(st_router *r)
{
    st_pipeline_status *s = r->ps;
    s->filtered = r->pst.filtered;
    s->rewritten = r->pst.rewritten;
    s->injected = r->pst.injected;
    s->obs = r->pst.obs;
    s->types = r->types;
    s->n_types = r->n_types;
}

static bool note_type(st_router *r, uint16_t t, int64_t now)
{
    size_t lo = 0, hi = r->n_types;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (r->types[m].type < t)
            lo = m + 1;
        else
            hi = m;
    }
    if (lo == r->n_types || r->types[lo].type != t) {
        if (r->n_types == r->cap_types) {
            size_t c = r->cap_types ? r->cap_types * 2 : 16;
            st_type_stat *v = realloc(r->types, c * sizeof *v);
            if (!v) return false;
            r->types = v;
            r->cap_types = c;
        }
        memmove(&r->types[lo + 1], &r->types[lo], (r->n_types - lo) * sizeof *r->types);
        r->types[lo] = (st_type_stat){.type = t};
        r->n_types++;
    }
    r->types[lo].count++;
    r->types[lo].last_ms = now;
    return true;
}

const gc_frame *st_router_reference(const st_router *r, size_t index, int64_t now)
{
    if (r->herite || !r->has_id || !r->sel.has_active || index >= ST_REFERENCES ||
        now < r->obs_at || now - r->obs_at > 30000) return nullptr;
    const reference *v = r->refs + index;
    return recent_ref(v, now) && station_of(v->frame.raw) == r->id ? &v->frame : nullptr;
}

static bool emit_one(st_router *r, st_out_frame *o, int64_t now)
{
    r->ps->frames_out++;
    uint16_t type = r->herite ? o->msg_type : gc_frame_msg_type(o->frame, o->len);
    if (!r->herite) {
        if (st_is_observation(type) && o->len >= 9) {
            uint16_t id = station_of(o->frame);
            if (r->has_id && r->id != id) {
                /* La nouvelle base peut annoncer ses références avant son
                 * premier MSM. Un changement de source ou de connexion vide
                 * déjà tout le cache dans st_router_input_mono. */
                for (size_t j = 0; j < ST_REFERENCES; j++) {
                    gc_frame *f = &r->refs[j].frame;
                    if (f->len && station_of(f->raw) != id) f->len = 0;
                }
            }
            r->id = id;
            r->has_id = true;
            r->obs_at = now;
        }
        remember(r->refs, o->frame, o->len, now, 0);
    }
    bool ok = note_type(r, type, now);
    r->emit(r->arg, o->frame, o->len);
    free(o->frame);
    o->frame = nullptr;
    return ok;
}

/* Le complément peut retenir la dernière trame de l'époque. */
static int64_t tail_until(const st_router *r)
{
    int64_t last = r->tail_seen + ST_FIN_MS + (completes(r) ? ST_COMPLETE_HOLD_MS : 0);
    int64_t most = r->tail_at + ST_FIN_MAX_MS;
    return last < most ? last : most;
}

static bool tail_due(const st_router *r, int64_t now)
{
    return r->tail.frame && (now < r->tail_at || now >= tail_until(r));
}

static bool flush_tail(st_router *r, bool close_epoch)
{
    if (!r->tail.frame) return true;
    if (close_epoch) st_fin_close(r->tail.frame, r->tail.len);
    r->emetteur = r->tail_source;
    return emit_one(r, &r->tail, r->tail_at);
}

/* Texte annoncé par le récepteur, caractères visibles seulement (l'UTF-8 du décodeur est gardé,
 * sans couper un caractère). */
static void rcv_txt(char *d, const gc_rtcm_str *s)
{
    size_t k = 0;
    for (size_t i = 0; i < s->len && i < sizeof s->s;) {
        unsigned char c = (unsigned char)s->s[i];
        size_t w = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
        if (i + w > s->len || k + w >= ST_RCV_TXT) break;
        if (w > 1 || (c >= 0x20 && c != 0x7f)) {
            memcpy(d + k, s->s + i, w);
            k += w;
        }
        i += w;
    }
    while (k && d[k - 1] == ' ') k--;
    d[k] = 0;
}

/* Propre au C (données Vigie) : matériel annoncé par le récepteur dans son 1033, lu avant toute
 * réécriture ; ne change ni la trame ni l'état comparé au Rust. */
sj *st_integrity_json(const st_router *r)
{
    if (!r) return sj_obj();
    const st_integrity *v = &r->integrity;
    sj *o = sj_obj();
    if (o && sj_set(o, "msm", sj_u64(v->msm)) && sj_set(o, "time_reversals", sj_u64(v->backwards)) &&
        sj_set(o, "mixed_epochs", sj_u64(v->mixed)) && sj_set(o, "references", sj_u64(v->positions)) &&
        sj_set(o, "itrf_changes", sj_u64(v->frames)) && sj_set(o, "offset_confirmations", sj_u64(v->changes)) &&
        sj_set(o, "offset_duration_ms", v->confirmed ? sj_i64(v->last_offset_ms - v->first_offset_ms) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

static void note_announced(st_router *r, const uint8_t *f, size_t n, int64_t now)
{
    uint16_t t = gc_frame_msg_type(f, n);
    if (t != 1033 && t != 1005 && t != 1006) return;
    size_t off, plen;
    gc_frame_payload(f, n, &off, &plen);
    if (t != 1033) {
        /* Même chemin pour une référence reçue avant le premier MSM
         * et réémise lorsque la source est identifiée. */
        gc_station_position pos;
        if (gc_decode_1005(f + off, plen, &pos) == GC_OK) st_integrity_position(&r->integrity, &pos, now);
        return;
    }
    gc_receiver_info *i = malloc(sizeof *i);
    if (!i) return;
    if (gc_decode_1033(f + off, plen, i) == GC_OK) {
        st_rcv_announced *a = &r->ps->announced;
        a->has = true;
        a->at_ms = now;
        rcv_txt(a->receiver, &i->receiver);
        rcv_txt(a->firmware, &i->firmware);
        rcv_txt(a->receiver_serial, &i->receiver_serial);
        rcv_txt(a->antenna, &i->antenna);
        rcv_txt(a->antenna_serial, &i->antenna_serial);
    }
    free(i);
}

/* `sky.push(f)` puis `pr.process(f)` et émission. */
static bool process(st_router *r, st_processor *pr, const uint8_t *f, size_t n, int64_t now)
{
    bool ok = st_sky_push(&r->sky, f, n, now);
    st_out_frame o = {0};
    int k = st_processor_process(pr, f, n, now, &r->pst, &o);
    /* Une éphéméride ou une référence peut passer devant le MSM retenu. */
    if (r->filter_msm && gc_msm_kind(gc_frame_msg_type(f, n), nullptr, nullptr) == GC_OK) {
        st_fin_key key = st_fin_read(f, n);
        if (r->tail.frame) {
            bool same = r->tail_source == pr && !tail_due(r, now) && st_fin_same(r->tail_key, key);
            if (same && k == 0 && key.more) {
                r->tail_seen = now;
                return ok;
            }
            ok = flush_tail(r, same && k == 0 && !key.more) && ok;
        }
        if (k == 1 && key.more) {
            r->tail = o;
            r->tail_at = r->tail_seen = now;
            r->tail_source = pr;
            r->tail_key = key;
            return ok;
        }
    }
    r->emetteur = pr;
    if (k < 0) ok = false;
    if (k == 1) ok = emit_one(r, &o, now) && ok;
    return ok;
}

/* Les références configurées peuvent déjà avoir été reçues dans le même lot
 * que la première observation. Compléter uniquement au moment de s'abonner. */
void st_router_prime(st_router *r, int64_t now)
{
    if (r->herite || !r->sel.has_active || !r->has_id) return;
    st_processor *pr = current_proc(r);
    st_out_frame refs[3] = {0};
    size_t nr = st_processor_tick(pr, now, &r->pst, refs);
    r->emetteur = pr;
    for (size_t j = 0; j < nr; j++) (void)emit_one(r, &refs[j], now);
    sync(r);
}

static void set_inputs(st_router *r)
{
    size_t k = r->sel.has_active ? r->sel.active : 0;
    st_processor_set_input(r->proc, k);
    for (size_t i = 0; i < r->n_alt; i++) st_processor_set_input(r->alt[i].proc, k);
    size_t in;
    r->ps->has_active_input = input_of(r, &in);
    r->ps->active_input = r->ps->has_active_input ? in : 0;
}

st_router *st_router_new(const st_config *cfg, const st_pipeline *p, st_pipeline_status *ps, st_route_out_fn emit,
                         st_route_out_fn raw, void *arg)
{
    st_router *r = calloc(1, sizeof *r);
    if (!r) return nullptr;
    r->p = p;
    r->ps = ps;
    r->emit = emit;
    r->raw = raw;
    r->arg = arg;
    r->herite = st_mode_herite();
    r->filter_msm = !r->herite && st_fin_filter(p->drop_types, p->n_drop, p->keep_types, p->n_keep);
    st_proc_status_init(&r->pst);
    r->pst.obs.hardware_declared = p->has_station && st_station_declares_hardware(&p->station);
    double e[3];
    bool has_e = p->has_station && st_station_position_ecef(&p->station, e);
    st_sky_new(&r->sky, has_e ? e : nullptr);
    r->proc = st_processor_new(p->has_station ? &p->station : nullptr, p->drop_types, p->n_drop, p->keep_types,
                               p->n_keep);
    for (size_t i = 0; !r->herite && i < p->n_outputs; i++) {
        const st_output *o = p->outputs + i;
        if ((o->kind == ST_OUT_NTRIP || o->kind == ST_OUT_NTRIP_CASTER) && st_output_enabled(o)) {
            r->early = calloc(p->n_inputs, ST_REFERENCES * sizeof *r->early);
            break;
        }
    }
    r->is_chain = calloc(p->n_inputs + 1, sizeof *r->is_chain);
    r->rank = calloc(p->n_inputs + 1, sizeof *r->rank);
    r->alt = calloc(p->n_inputs + 1, sizeof *r->alt);
    if (!r->proc || !r->is_chain || !r->rank || !r->alt) goto fail;
    for (size_t i = 0; i < p->n_inputs; i++) {
        const st_input *in = &p->inputs[i];
        r->is_chain[i] = in->kind == ST_IN_CHAIN;
        r->rank[i] = st_input_role_of(in) == ST_ROLE_RECEIVER ? (ptrdiff_t)r->n_receivers++ : -1;
        if (in->kind != ST_IN_CHAIN) continue;
        /* `chain_processor(p, id)` */
        const st_station_rewrite *theirs = nullptr;
        for (size_t k = 0; k < cfg->n_pipelines; k++)
            if (strcmp(cfg->pipelines[k].id, in->id) == 0) {
                if (cfg->pipelines[k].has_station) theirs = &cfg->pipelines[k].station;
                break;
            }
        const st_station_rewrite *ours = p->has_station ? &p->station : nullptr;
        const char *go = ours ? ours->antenna_group : nullptr;
        const char *gt = theirs ? theirs->antenna_group : nullptr;
        if (go && gt && strcmp(go, gt) == 0) continue;
        alt_proc *a = &r->alt[r->n_alt];
        a->input = i;
        if (theirs) a->st = *theirs;
        else {
            a->st = (st_station_rewrite){0};
        }
        /* Sans position déclarée, les coordonnées reçues peuvent déjà
         * intégrer le décalage. Une déclaration explicite reste prioritaire. */
        if (ours && ours->has_pco && !a->st.has_pco && (a->st.has_ecef || a->st.has_llh)) {
            if (ours->antenna && *ours->antenna && a->st.antenna &&
                strcmp(ours->antenna, a->st.antenna) == 0) {
                a->st.has_pco = true;
                memcpy(a->st.antenna_pco_l1_neu_mm, ours->antenna_pco_l1_neu_mm,
                       sizeof a->st.antenna_pco_l1_neu_mm);
            } else {
                fprintf(stderr, "WARN secours %s : antenne différente ou inconnue, "
                                "décalage de la chaîne non repris\n", in->id);
            }
        }
        else if (theirs && ours && ours->has_pco && !a->st.has_pco)
            fprintf(stderr, "WARN secours %s : position non déclarée, décalage d'antenne de la chaîne non repris\n",
                    in->id);
        if (ours) a->st.station_id = ours->station_id;
        r->n_alt++;
    }
    /* Pointeurs des déclarations recopiées : posés une fois le tableau fixe. */
    for (size_t k = 0; k < r->n_alt; k++) {
        r->alt[k].proc =
            st_processor_new(&r->alt[k].st, p->drop_types, p->n_drop, p->keep_types, p->n_keep);
        if (!r->alt[k].proc) goto fail;
    }
    /* Avec un identifiant imposé par la chaîne, les rangs donnent déjà
     * des numéros distincts. Aucune table sur une chaîne à une entrée. */
    if (!r->herite && !p->has_station && r->n_receivers > 1 && r->n_receivers <= 4096) {
        r->ids = calloc(r->n_receivers, sizeof *r->ids);
        if (!r->ids) goto fail;
        st_processor_share_ids(r->proc, r->ids, r->n_receivers);
        for (size_t k = 0; k < r->n_alt; k++)
            st_processor_share_ids(r->alt[k].proc, r->ids, r->n_receivers);
    }
    /* `failover_after_s.max(1) as i64 * 1000`, replié comme le Rust optimisé. */
    uint64_t fo = (p->failover_after_s > 1 ? p->failover_after_s : 1) * 1000u;
    if (!st_selector_init(&r->sel, r->n_receivers, (int64_t)fo)) goto fail;
    if (!r->herite && r->n_receivers > 1) {
        r->sel.boundaries = calloc(r->n_receivers, sizeof *r->sel.boundaries);
        if (!r->sel.boundaries) goto fail;
#ifdef ST_REPLAY_BOUNDARY
        if (route_pass == ROUTE_MODEL) model_begin(r->n_receivers);
#endif
    }
    r->has_complete = p->has_complete;
    st_completer_init(&r->comp);
    if (p->has_complete) {
        ps->has_complete = true;
        ps->complete = (st_complete_status){.from = (const char *const *)p->complete_from,
                                            .n_from = p->n_complete_from,
                                            .missing = r->missing};
    }
    sync(r);
    return r;
fail:
    st_router_free(r);
    return nullptr;
}

void st_router_free(st_router *r)
{
    if (!r) return;
    st_processor_free(r->proc);
    for (size_t k = 0; k < r->n_alt; k++) st_processor_free(r->alt[k].proc);
    free(r->alt);
    free(r->is_chain);
    free(r->early);
    free(r->rank);
    free(r->ids);
    st_sky_free(&r->sky);
    st_completer_free(&r->comp);
    free(r->sel.boundaries);
    st_selector_free(&r->sel);
    st_eph_seen_free(&r->eph);
    if (r->ps) {
        r->ps->types = nullptr;
        r->ps->n_types = 0;
        r->ps->obs = (st_obs_summary){.hardware_declared = r->pst.obs.hardware_declared};
        r->ps->sky = nullptr;
        r->ps->n_sky = 0;
    }
    free(r->tail.frame);
    free(r->types);
    free(r->vsky);
    free(r->vstr);
    free(r->vcnr);
    free(r->vsig);
    free(r);
}

bool st_router_has_complete(const st_router *r) { return r->has_complete; }

/* À appeler avant `set_inputs` : l'état porte encore l'entrée quittée. */
static void reset_source(st_router *r, int64_t now)
{
    /* Le complément peut retenir la fin de l'époque de l'entrée quittée. Elle
     * part avec la position et l'identifiant de cette entrée. */
    bool finir = !r->herite && r->has_complete && r->comp.has_held;
#ifdef ST_REPLAY_BOUNDARY
    /* Première comparaison du banc : décisions d'avant, comme pour les débuts d'époque. */
    finir = finir && route_pass != ROUTE_PREVIOUS;
#endif
    if (finir) {
        st_processor *old = r->ps->has_active_input ? proc_of(r, r->ps->active_input) : r->proc;
        st_frames fs = {0};
        (void)st_completer_flush(&r->comp, &fs);
        for (size_t i = 0; i < fs.n; i++) (void)process(r, old, fs.v[i].p, fs.v[i].n, now);
        st_frames_free(&fs);
    }
    (void)flush_tail(r, false);
    st_sky_reset_source(&r->sky);
    r->ps->has_autonomous = false;
    r->has_id = false;
    memset(r->refs, 0, sizeof r->refs);
    r->ps->has_msm_station_id = false;
    if (r->has_complete) st_completer_reset_source(&r->comp);
}

bool st_router_input(st_router *r, size_t idx, uint64_t connection, const uint8_t *raw, size_t n, int64_t now)
{
    return st_router_input_mono(r, idx, connection, raw, n, now, now);
}

bool st_router_input_mono(st_router *r, size_t idx, uint64_t connection, const uint8_t *raw, size_t n, int64_t now, int64_t mono)
{
    bool ok = true;
    uint16_t t = gc_frame_msg_type(raw, n);
    st_processor *pr = current_proc(r);
    if (idx >= r->p->n_inputs || r->rank[idx] < 0) {
        /* Complément d'éphémérides : seulement pendant qu'un récepteur émet. */
        int adm = 0;
        if (r->sel.has_active && st_processor_observations_recent(pr, now)) adm = st_eph_seen_admit(&r->eph, raw, n, now);
        if (adm < 0) ok = false;
        if (adm == 1)
            ok = process(r, pr, raw, n, now) && ok;
        else
            r->ps->standby_frames++;
        sync(r);
        return ok;
    }
    const uint8_t *pl;
    size_t pn;
    payload_of(raw, n, &pl, &pn);
    bool end_of_epoch;
#ifdef ST_REPLAY_BOUNDARY
    if (r->sel.boundaries && route_pass != ROUTE_CURRENT) {
        st_boundary *b = &r->sel.boundaries[r->rank[idx]];
        b->starts = route_pass == ROUTE_MODEL &&
                    model_start((size_t)r->rank[idx], connection, pl, pn, t);
        end_of_epoch = st_closes_epoch(pl, pn);
    } else
#endif
    if (r->sel.boundaries && st_is_observation(t)) {
        st_boundary *b = &r->sel.boundaries[r->rank[idx]];
        gc_msm_header h;
        if (gc_decode_msm_header(pl, pn, &h) == GC_OK) {
            b->starts = b->closed && b->connection == connection && b->station == h.station_id;
            b->connection = connection;
            b->station = h.station_id;
            b->closed = end_of_epoch = !h.multiple_message;
        } else {
            *b = (st_boundary){0};
            end_of_epoch = st_closes_epoch(pl, pn);
        }
    } else {
        end_of_epoch = st_closes_epoch(pl, pn);
    }
    gc_msm_header header; /* relevé de cohérence, après le sélecteur */
    bool msm = gc_decode_msm_header(pl, pn, &header) == GC_OK;
    bool had = r->sel.has_active;
    size_t before = r->sel.active;
    bool switched = false;
    if (!r->herite && r->n_receivers > 1 && st_is_observation(t))
        measure(&r->sel, (size_t)r->rank[idx], connection, pl, pn, now, mono);
    st_route_kind k = st_selector_on_frame(&r->sel, (size_t)r->rank[idx], t, end_of_epoch, mono, &switched);
    reference *early = r->early ? r->early + idx * ST_REFERENCES : nullptr;
    if (k == ST_ROUTE_STANDBY) remember(early, raw, n, now, connection);
    if (k == ST_ROUTE_EMIT) {
        if (!r->herite) {
            /* La trame part avec la position et l'identifiant de l'entrée qui l'a donnée, même quand
             * elle vient de rendre cette entrée active. */
            if (switched && r->sel.active == (size_t)r->rank[idx]) reset_source(r, now);
            pr = proc_of(r, idx);
            if (r->sel.has_active && r->sel.active == (size_t)r->rank[idx]) set_inputs(r);
        }
        if (st_sky_begin_source(&r->sky, idx, connection)) {
            ok = flush_tail(r, false) && ok;
            r->ps->has_autonomous = false;
            r->integrity = (st_integrity){0};
            r->ps->has_msm_station_id = false;
            r->ps->announced = (st_rcv_announced){0};
            r->has_id = false;
            memset(r->refs, 0, sizeof r->refs);
            st_eph_seen_clear(&r->eph);
            if (r->has_complete) st_completer_reset_source(&r->comp);
        }
        bool first_obs = !r->herite && !r->has_id && st_is_observation(t) && n >= 9;
        if (early && first_obs) {
            for (size_t j = 0; j < ST_REFERENCES; j++) {
                reference *v = early + j;
                /* Une référence plus récente est peut-être déjà partie. */
                if (!r->refs[j].frame.len && recent_ref(v, now) && v->connection == connection && station_of(v->frame.raw) == station_of(raw)) {
                    if (!r->is_chain[idx]) {
                        r->raw(r->arg, v->frame.raw, v->frame.len);
                        note_announced(r, v->frame.raw, v->frame.len, now);
                    }
                    ok = process(r, pr, v->frame.raw, v->frame.len, now) && ok;
                }
                v->frame.len = 0;
            }
        }
        if (!r->is_chain[idx]) {
            r->raw(r->arg, raw, n);
            note_announced(r, raw, n, now);
        } else if (t == 1005 || t == 1006) {
            note_announced(r, raw, n, now);
        }
        if (msm) st_integrity_msm(&r->integrity, &header);
        ok = st_eph_seen_note_receiver(&r->eph, raw, n, now) && ok;
        if (r->has_complete) {
            st_frames fs = {0};
            ok = st_completer_own(&r->comp, raw, n, now, &fs) && ok;
            for (size_t i = 0; i < fs.n; i++) ok = process(r, pr, fs.v[i].p, fs.v[i].n, now) && ok;
            st_frames_free(&fs);
        } else {
            ok = process(r, pr, raw, n, now) && ok;
        }
    } else {
        r->ps->standby_frames++;
    }
    if (had != r->sel.has_active || (had && before != r->sel.active)) {
        /* Si la trame appartient déjà à la nouvelle source, la remise à
         * zéro a précédé son traitement. Ne pas effacer sa première époque. */
        if (had && (r->herite || k != ST_ROUTE_EMIT || r->sel.active != (size_t)r->rank[idx]))
            reset_source(r, now);
        if (switched) st_pipeline_note_switch(r->ps, now);
        set_inputs(r);
    }
    sync(r);
    return ok;
}

bool st_router_other(st_router *r, const uint8_t *raw, size_t n, int64_t now)
{
    if (!r->sel.has_active) return true;
    const uint8_t *pl;
    size_t pn;
    payload_of(raw, n, &pl, &pn);
    gc_msm_header h;
    if (gc_decode_msm_header(pl, pn, &h) == GC_OK) {
        int32_t c = st_complete_constellation_of(h.msg_type);
        if (c) {
            bool seen = false;
            for (size_t i = 0; i < r->n_seen_other; i++) seen |= r->seen_other[i] == (uint32_t)c;
            if (!seen && r->n_seen_other < 16) r->seen_other[r->n_seen_other++] = (uint32_t)c;
        }
    }
    if (!completes(r)) return true;
    st_frames fs = {0};
    bool ok = st_completer_other(&r->comp, raw, n, now, &fs);
    st_processor *pr = current_proc(r);
    for (size_t i = 0; i < fs.n; i++) ok = process(r, pr, fs.v[i].p, fs.v[i].n, now) && ok;
    st_frames_free(&fs);
    sync(r);
    return ok;
}

bool st_router_deadline(const st_router *r, int64_t *d)
{
    bool set = r->has_complete && st_completer_deadline(&r->comp, d);
    if (r->tail.frame && (!set || tail_until(r) < *d)) {
        *d = tail_until(r);
        return true;
    }
    return set;
}

bool st_router_timeout(st_router *r, int64_t now)
{
    bool ok = true;
    if (tail_due(r, now)) ok = flush_tail(r, false);
    st_frames fs = {0};
    if (r->has_complete) ok = st_completer_on_timeout(&r->comp, now, &fs) && ok;
    st_processor *pr = current_proc(r);
    for (size_t i = 0; i < fs.n; i++) ok = process(r, pr, fs.v[i].p, fs.v[i].n, now) && ok;
    st_frames_free(&fs);
    sync(r);
    return ok;
}

bool st_router_tick(st_router *r, int64_t now)
{
    return st_router_tick_mono(r, now, now);
}

bool st_router_tick_mono(st_router *r, int64_t now, int64_t mono)
{
    bool ok = true;
    if (st_selector_on_tick(&r->sel, mono)) st_pipeline_note_switch(r->ps, now);
    size_t in = 0;
    bool has_in = input_of(r, &in);
    if (has_in != r->ps->has_active_input || (has_in && in != r->ps->active_input)) {
        reset_source(r, now);
        set_inputs(r);
    }
    st_processor *pr = current_proc(r);
    st_out_frame outs[3] = {0};
    size_t no = st_processor_tick(pr, now, &r->pst, outs);
    if (tail_due(r, now)) ok = flush_tail(r, false) && ok;
    r->emetteur = pr;
    for (size_t i = 0; i < no; i++) ok = emit_one(r, &outs[i], now) && ok;
    if (r->has_complete) {
        r->ps->complete.added = r->comp.added;
        r->ps->complete.n_missing =
            completes(r) ? st_completer_missing(&r->comp, now, r->seen_other, r->n_seen_other, r->missing) : 0;
    }
    const st_sat_view *v = nullptr;
    size_t nv = 0;
    if (st_sky_view(&r->sky, now, &v, &nv)) {
        /* `s.sky = sky.view(now)` : copie possédée (la vue du ciel change à chaque trame). */
        size_t ncnr = 0;
        for (size_t i = 0; i < nv; i++) ncnr += v[i].n_cnr;
        st_sat_view *sv = calloc(nv + 1, sizeof *sv);
        char(*str)[16] = calloc(nv + 1, sizeof *str);
        st_cnr *cn = calloc(ncnr + 1, sizeof *cn);
        char(*sig)[12] = calloc(ncnr + 1, sizeof *sig);
        if (sv && str && cn && sig) {
            size_t k = 0;
            for (size_t i = 0; i < nv; i++) {
                sv[i] = v[i];
                snprintf(str[i], 8, "%s", v[i].sat ? v[i].sat : "");
                snprintf(str[i] + 8, 8, "%s", v[i].sys ? v[i].sys : "");
                sv[i].sat = str[i];
                sv[i].sys = str[i] + 8;
                sv[i].cnr = cn + k;
                for (size_t j = 0; j < v[i].n_cnr; j++, k++) {
                    snprintf(sig[k], sizeof sig[k], "%s", v[i].cnr[j].sig ? v[i].cnr[j].sig : "");
                    cn[k] = (st_cnr){.sig = sig[k], .cnr = v[i].cnr[j].cnr};
                }
            }
            free(r->vsky);
            free(r->vstr);
            free(r->vcnr);
            free(r->vsig);
            r->vsky = sv;
            r->vstr = str;
            r->vcnr = cn;
            r->vsig = sig;
            r->ps->sky = sv;
            r->ps->n_sky = nv;
        } else {
            free(sv);
            free(str);
            free(cn);
            free(sig);
            ok = false;
        }
    } else {
        ok = false;
    }
    r->ps->sky_position = st_sky_position_source(&r->sky);
    r->ps->has_msm_station_id = r->sky.has_msm_station_id && !st_sky_mixed_station_ids(&r->sky);
    r->ps->msm_station_id = r->sky.msm_station_id;
    r->ps->has_autonomous = st_sky_autonomous_view(&r->sky, now, &r->ps->autonomous_position);
    sync(r);
    return ok;
}
