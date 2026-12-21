/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Boucles de fond de la Station sur libevent (voir st_loops.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_loops.h"

#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <event2/event.h>

#include "station/st_etats.h"
#include "../../station/src/st_util.h"

static int64_t sys_clock(void *arg)
{
    (void)arg;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct timeval tv_ms(uint32_t ms) { return (struct timeval){(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000}; }

/* ==== sigqual ================================================================================ */
struct st_sigqual_task {
    struct event_base *base;
    char *id;
    st_sigqual s;
    st_clock_fn clock;
    void *clock_arg;
    struct event *tick;
    bool closed;
    st_sigqual_task *next;
};

static st_sigqual_task *sq_live; /* tâches vivantes (boucle unique) */

static void sq_tick(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    st_sigqual_task *t = p;
    if (t->closed) return;
    (void)st_sigqual_tick(&t->s, t->clock(t->clock_arg), st_sigqual_window_ms(getenv("STATION_SIGQC_WINDOW_S")));
}

st_sigqual_task *st_sigqual_task_start(struct event_base *base, const char *id, const double *ecef, st_clock_fn clock,
                                       void *clock_arg, uint32_t tick_ms)
{
    st_sigqual_task *t = calloc(1, sizeof *t);
    if (!t) return nullptr;
    t->base = base;
    t->clock = clock ? clock : sys_clock;
    t->clock_arg = clock_arg;
    t->id = st_strdup(id);
    t->tick = event_new(base, -1, EV_PERSIST, sq_tick, t);
    struct timeval tv = tv_ms(tick_ms ? tick_ms : 5000);
    if (!t->id || !t->tick || event_add(t->tick, &tv)) {
        if (t->tick) event_free(t->tick);
        free(t->id);
        free(t);
        return nullptr;
    }
    st_sigqual_init(&t->s, ecef, t->clock(t->clock_arg));
    t->next = sq_live;
    sq_live = t;
    return t;
}

bool st_sigqual_task_frame(st_sigqual_task *t, const uint8_t *raw, size_t n)
{
    if (t->closed) return true;
    return st_sigqual_frame(&t->s, raw, n, t->clock(t->clock_arg));
}

void st_sigqual_task_close(st_sigqual_task *t)
{
    t->closed = true;
    event_del(t->tick);
}

void st_sigqual_task_free(st_sigqual_task *t)
{
    if (!t) return;
    for (st_sigqual_task **pp = &sq_live; *pp; pp = &(*pp)->next)
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    event_free(t->tick);
    st_sigqual_free(&t->s);
    free(t->id);
    free(t);
}

sj *st_sigqual_of_id(const char *id, int64_t since_ms)
{
    /* Une seule entrée par chaîne dans le Rust (`WINDOWS`) : la plus récente tâche l'emporte. */
    for (st_sigqual_task *t = sq_live; t; t = t->next)
        if (!strcmp(t->id, id)) return st_sigqual_of(&t->s, since_ms);
    return sj_null();
}

/* ==== fluxhist =============================================================================== */
typedef struct {
    char *id;
    st_flux_chain ch;
    st_flux_point *pts; /* file circulaire */
    size_t head, n, cap;
} fh_chain;

struct st_fluxhist {
    fh_chain *c;
    size_t n, cap;
};

st_fluxhist *st_fluxhist_new(void) { return calloc(1, sizeof(st_fluxhist)); }

void st_fluxhist_free(st_fluxhist *h)
{
    if (!h) return;
    for (size_t k = 0; k < h->n; k++) {
        fh_chain *c = &h->c[k];
        for (size_t i = 0; i < c->n; i++) st_flux_point_free(&c->pts[(c->head + i) % c->cap]);
        free(c->pts);
        st_flux_chain_free(&c->ch);
        free(c->id);
    }
    free(h->c);
    free(h);
}

static bool fh_push(fh_chain *c, st_flux_point *p)
{
    if (c->n >= ST_FLUX_KEEP) {
        st_flux_point_free(&c->pts[c->head]);
        c->head = (c->head + 1) % c->cap;
        c->n--;
    }
    if (c->n == c->cap) {
        size_t nc = c->cap ? 2 * c->cap : 64;
        if (nc > ST_FLUX_KEEP) nc = ST_FLUX_KEEP;
        st_flux_point *v = malloc(nc * sizeof *v);
        if (!v) return false;
        for (size_t i = 0; i < c->n; i++) v[i] = c->pts[(c->head + i) % c->cap];
        free(c->pts);
        c->pts = v;
        c->head = 0;
        c->cap = nc;
    }
    c->pts[(c->head + c->n) % c->cap] = *p;
    c->n++;
    return true;
}

bool st_fluxhist_tick(st_fluxhist *h, const st_pipeline_status *ps, size_t n, int64_t t)
{
    for (size_t k = 0; k < n; k++) {
        const char *id = ps[k].id ? ps[k].id : "";
        size_t i = 0;
        while (i < h->n && strcmp(h->c[i].id, id)) i++;
        if (i == h->n) {
            if (h->n == h->cap) {
                size_t nc = h->cap ? 2 * h->cap : 4;
                fh_chain *v = realloc(h->c, nc * sizeof *v);
                if (!v) return false;
                h->c = v;
                h->cap = nc;
            }
            fh_chain *c = &h->c[h->n];
            *c = (fh_chain){.id = st_strdup(id)};
            if (!c->id) return false;
            st_flux_chain_init(&c->ch);
            h->n++;
        }
        fh_chain *c = &h->c[i];
        st_flux_point pt;
        bool oom = false;
        if (st_flux_sample(&c->ch, &ps[k], t, &pt, &oom)) {
            if (!fh_push(c, &pt)) {
                st_flux_point_free(&pt);
                return false;
            }
        }
        if (oom) return false;
    }
    return true;
}

/* Points de la chaîne avec t ≥ since (pointeurs empruntés). */
static const st_flux_point **fh_since(const fh_chain *c, int64_t since, size_t *n)
{
    const st_flux_point **v = malloc((c->n + 1) * sizeof *v);
    *n = 0;
    if (!v) return nullptr;
    for (size_t i = 0; i < c->n; i++) {
        const st_flux_point *p = &c->pts[(c->head + i) % c->cap];
        if (p->t >= since) v[(*n)++] = p;
    }
    return v;
}

static int64_t sat_mul(int64_t a, int64_t b)
{
    int64_t r;
    return ckd_mul(&r, a, b) ? (a > 0) == (b > 0) ? INT64_MAX : INT64_MIN : r;
}

sj *st_fluxhist_history(const st_fluxhist *h, int64_t now, uint64_t minutes, size_t max_points)
{
    uint64_t m = minutes < 1 ? 1 : minutes > 1440 ? 1440 : minutes;
    int64_t since = now - (int64_t)m * 60000;
    sj *o = sj_obj(), *chains = sj_arr();
    bool ok = o && chains;
    for (size_t k = 0; ok && k < h->n; k++) {
        size_t np;
        const st_flux_point **v = fh_since(&h->c[k], since, &np);
        sj *col = v ? st_flux_columns(v, np, max_points) : nullptr;
        free(v);
        ok = col && sj_set(col, "id", sj_str(h->c[k].id)) && sj_push(chains, col);
        if (!ok) sj_free(col);
    }
    ok = ok && sj_set(o, "chains", chains);
    if (!ok) sj_free(chains);
    chains = nullptr;
    ok = ok && sj_set(o, "step_s", sj_u64(ST_FLUX_STEP_S));
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_fluxhist_report(const st_fluxhist *h, int64_t now, uint64_t hours, st_signal_fn signal, void *arg)
{
    uint64_t hc = hours < 1 ? 1 : hours > 24 ? 24 : hours;
    int64_t to = now;
    sj *o = sj_obj(), *chains = sj_arr();
    bool ok = o && chains;
    for (size_t k = 0; ok && k < h->n; k++) {
        const fh_chain *c = &h->c[k];
        int64_t since = to - sat_mul((int64_t)hc, 3600000);
        int64_t first = c->n ? c->pts[c->head].t : to;
        int64_t fm = first - ST_FLUX_STEP_S * 1000;
        int64_t from = since > fm ? since : fm;
        size_t np;
        const st_flux_point **v = fh_since(c, from, &np);
        sj *r = v ? st_flux_report_of(v, np, from, to) : nullptr;
        free(v);
        sj *sig = signal ? signal(arg, c->id, from) : sj_null();
        ok = r && sig && sj_set(r, "id", sj_str(c->id)) && sj_set(r, "signal", sig);
        if (!ok) {
            sj_free(r);
            if (!r) sj_free(sig);
            break;
        }
        ok = sj_push(chains, r);
        if (!ok) sj_free(r);
    }
    ok = ok && sj_set(o, "chains", chains);
    if (!ok) sj_free(chains);
    ok = ok && sj_set(o, "hours", sj_u64(hc));
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

struct st_fluxhist_task {
    st_fluxhist *h;
    st_pipelines_fn fn;
    void *arg;
    st_clock_fn clock;
    void *clock_arg;
    struct event *tick;
};

static void fh_tick(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    st_fluxhist_task *t = p;
    size_t n = 0;
    const st_pipeline_status *ps = t->fn(t->arg, &n);
    (void)st_fluxhist_tick(t->h, ps, n, t->clock(t->clock_arg));
}

st_fluxhist_task *st_fluxhist_task_start(struct event_base *base, st_fluxhist *h, st_pipelines_fn fn, void *arg,
                                         st_clock_fn clock, void *clock_arg, uint32_t step_ms)
{
    st_fluxhist_task *t = calloc(1, sizeof *t);
    if (!t) return nullptr;
    *t = (st_fluxhist_task){h, fn, arg, clock ? clock : sys_clock, clock_arg, nullptr};
    t->tick = event_new(base, -1, EV_PERSIST, fh_tick, t);
    struct timeval tv = tv_ms(step_ms ? step_ms : ST_FLUX_STEP_S * 1000);
    if (!t->tick || event_add(t->tick, &tv)) {
        if (t->tick) event_free(t->tick);
        free(t);
        return nullptr;
    }
    event_active(t->tick, EV_TIMEOUT, 0); /* premier tic de `interval` : tout de suite */
    return t;
}

void st_fluxhist_task_free(st_fluxhist_task *t)
{
    if (!t) return;
    event_free(t->tick);
    free(t);
}

/* ==== etats ================================================================================== */
void st_etats_mem_free(st_etats_mem *m)
{
    free(m->reason);
    free(m->cause);
    *m = (st_etats_mem){0};
}

bool st_etats_tick(const char *base, const sj *snapshot, int64_t now_ms, st_etats_mem *mem)
{
    const sj *hubs = sj_get(snapshot, "hubs");
    size_t nh = hubs ? sj_len(hubs) : 0;
    if (hubs && sj_at(hubs, 0) == nullptr) nh = 0; /* pas un tableau */
    const char **states = malloc((nh + 1) * sizeof *states);
    if (!states) return false;
    size_t ns = 0;
    const char *error = nullptr;
    for (size_t k = 0; k < nh; k++) {
        const sj *h = sj_at(hubs, k);
        const char *p;
        size_t n;
        /* `starting` : la liaison n'a pas encore fait son premier essai (démarrage ou mise à jour
         * lents). Ce n'est pas une coupure : on n'en tient pas compte, comme de `disabled`. */
        if (sj_as_str(sj_get(h, "state"), &p, &n) && (n != 8 || (memcmp(p, "disabled", 8) && memcmp(p, "starting", 8))))
            states[ns++] = p;
        if (!error && sj_as_str(sj_get(h, "last_error"), &p, &n)) error = p;
    }
    st_hub_meaning m;
    bool rec = false;
    if (!st_etats_hub_meaning(states, ns, error, st_etats_network_evidence(snapshot), &m)) {
        free(states);
        return false;
    }
    const char *reason = error ? error : "";
    if (strcmp(m.level, "good") == 0) {
        /* Un incident déjà inscrit (par ce passage ou avant un redémarrage) se ferme par un retour
         * au vert ordinaire ; sinon la coupure, courte, tient une seule ligne. */
        st_etats_mem was = *mem;
        *mem = (st_etats_mem){0};
        char *last = st_etats_last_level(base, "hub");
        bool incident = last && (strcmp(last, "warn") == 0 || strcmp(last, "crit") == 0);
        free(last);
        if (was.has_since && !was.open && !incident)
            rec = st_etats_record_brief(base, "hub", ST_ETATS_BRIEF_TITLE, was.reason ? was.reason : "",
                                        was.cause ? was.cause : "", was.since_ms, now_ms);
        else
            rec = st_etats_record(base, "hub", m.level, m.title, reason, m.cause, m.todo, m.link);
        st_etats_mem_free(&was);
    } else if (strcmp(m.level, "warn") == 0) {
        if (!mem->has_since) {
            mem->has_since = true;
            mem->since_ms = now_ms;
            free(mem->reason);
            free(mem->cause);
            mem->reason = strdup(reason);
            mem->cause = strdup(m.cause);
        }
        int64_t d;
        if (__builtin_sub_overflow(now_ms, mem->since_ms, &d)) d = now_ms < mem->since_ms ? INT64_MIN : INT64_MAX;
        if (mem->open || d >= ST_ETATS_BRIEF_MS) {
            mem->open = true;
            rec = st_etats_record_since(base, "hub", m.level, m.title, reason, m.cause, m.todo, m.link, true,
                                        mem->since_ms);
        }
    } else {
        /* Jeton révoqué, certificat refusé : réessayer n'y changera rien, on le dit aussitôt. */
        if (!mem->has_since) {
            mem->has_since = true;
            mem->since_ms = now_ms;
        }
        mem->open = true;
        rec = st_etats_record_since(base, "hub", m.level, m.title, reason, m.cause, m.todo, m.link, true,
                                    mem->since_ms);
    }
    free(states);
    return rec;
}

struct st_etats_task {
    char *dir;
    st_snapshot_fn fn;
    void *arg;
    uint32_t period_ms;
    struct event *ev;
    st_etats_mem mem;
};

static void et_fire(evutil_socket_t fd, short what, void *p)
{
    (void)fd;
    (void)what;
    st_etats_task *t = p;
    sj *snap = t->fn(t->arg);
    if (snap) {
        (void)st_etats_tick(t->dir, snap, st_now_ms(), &t->mem);
        sj_free(snap);
    }
    struct timeval tv = tv_ms(t->period_ms);
    event_add(t->ev, &tv);
}

st_etats_task *st_etats_task_start(struct event_base *base, const char *dir, st_snapshot_fn fn, void *arg,
                                   uint32_t period_ms)
{
    st_etats_task *t = calloc(1, sizeof *t);
    if (!t) return nullptr;
    *t = (st_etats_task){st_strdup(dir), fn, arg, period_ms ? period_ms : ST_ETATS_STEP_MS, nullptr, {0}};
    t->ev = event_new(base, -1, 0, et_fire, t);
    struct timeval tv = tv_ms(t->period_ms);
    if (!t->dir || !t->ev || event_add(t->ev, &tv)) {
        if (t->ev) event_free(t->ev);
        free(t->dir);
        free(t);
        return nullptr;
    }
    return t;
}

void st_etats_task_free(st_etats_task *t)
{
    if (!t) return;
    event_free(t->ev);
    st_etats_mem_free(&t->mem);
    free(t->dir);
    free(t);
}
