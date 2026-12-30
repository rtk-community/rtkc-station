/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag/receiver.rs : suivi d'une chaîne d'un pas à l'autre (`Track`)
 * et ses neuf lignes de diagnostic (données, trames, messages, constellations, signal, antenne,
 * redémarrages, USB, heure), avec les constats des agents repris. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "sd_diag_int.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "station/st_agents.h"
#include "station/st_horloge.h"
#include "station/st_redact.h"
#include "sd_util.h"
#include "../../station/src/st_util.h"

#define RATE_WINDOW_MS 300000
#define GAP_MS 10000
#define HOUR_MS 3600000LL
#define DAY_MS (24 * HOUR_MS)
#define EVENTS_MAX 100

static int64_t wsub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }

typedef struct {
    int64_t t;
    uint64_t bytes, frames, crc, disc;
} wpt;

typedef struct {
    int64_t t;
    char **keys;
    size_t *v;
    size_t n;
} spt;

typedef struct {
    char *key;
    int64_t v;
} kvi;

struct st_dg_track {
    wpt *win;
    size_t nwin, capwin;
    bool has_conn;
    uint64_t connections;
    int64_t observe_mur, observe_mono;
    bool has_silent, has_silent_mono;
    int64_t silent_since, silent_since_mono;
    bool has_recv;
    int64_t receiving_since;
    bool has_up;
    uint32_t rx_uptime;
    spt *sats;
    size_t nsats;
    kvi *gone;
    size_t ngone;
    bool has_lat;
    int64_t latency;
    st_dg_event *ev;
    size_t nev;
    kvi *since;
    size_t nsince;
    bool ok;
};

st_dg_track *st_dg_track_new(void)
{
    st_dg_track *t = calloc(1, sizeof *t);
    if (t) {
        t->ok = true;
        t->observe_mono = INT64_MIN;
    }
    return t;
}

static void spt_free(spt *s)
{
    sd_sv_free(s->keys, s->n);
    free(s->v);
}

void st_dg_track_free(st_dg_track *t)
{
    if (!t) return;
    free(t->win);
    for (size_t k = 0; k < t->nsats; k++) spt_free(&t->sats[k]);
    free(t->sats);
    for (size_t k = 0; k < t->ngone; k++) free(t->gone[k].key);
    free(t->gone);
    for (size_t k = 0; k < t->nev; k++) free(t->ev[k].text);
    free(t->ev);
    for (size_t k = 0; k < t->nsince; k++) free(t->since[k].key);
    free(t->since);
    free(t);
}

const st_dg_event *st_dg_track_events(const st_dg_track *t, size_t *n)
{
    *n = t->nev;
    return t->ev;
}

bool st_dg_track_receiving_since(const st_dg_track *t, int64_t *out)
{
    if (t->has_recv) *out = t->receiving_since;
    return t->has_recv;
}

static void event(st_dg_track *t, int64_t at, const char *kind, char *text)
{
    if (!text) {
        t->ok = false;
        return;
    }
    if (t->nev >= EVENTS_MAX) {
        free(t->ev[0].text);
        memmove(t->ev, t->ev + 1, (t->nev - 1) * sizeof *t->ev);
        t->nev--;
    }
    st_dg_event *nv = realloc(t->ev, (t->nev + 1) * sizeof *nv);
    if (!nv) {
        free(text);
        t->ok = false;
        return;
    }
    t->ev = nv;
    nv[t->nev++] = (st_dg_event){at, kind, text};
}

static size_t count(const st_dg_track *t, const char *kind, int64_t now, int64_t within)
{
    size_t n = 0;
    for (size_t k = 0; k < t->nev; k++)
        if (!strcmp(t->ev[k].kind, kind) && wsub(now, t->ev[k].at_ms) <= within) n++;
    return n;
}

static const st_dg_event *last_of(const st_dg_track *t, const char *a, const char *b)
{
    for (size_t k = t->nev; k-- > 0;)
        if (!strcmp(t->ev[k].kind, a) || (b && !strcmp(t->ev[k].kind, b))) return &t->ev[k];
    return nullptr;
}

static const st_input_status *active_input(const st_pipeline_status *p)
{
    if (p->has_active_input && p->active_input < p->n_inputs) return &p->inputs[p->active_input];
    return p->n_inputs ? &p->inputs[0] : nullptr;
}

int64_t sd_age_trame_ms(const st_input_status *inp, int64_t now, int64_t mono)
{
    if (!inp->has_last_frame_ms) return 0;
    bool use_mono = mono != INT64_MIN && inp->has_last_frame_mono;
    int64_t age = st_horloge_duree_ms(inp->last_frame_ms, now, use_mono, inp->last_frame_mono_ms, mono);
    /* Une trame peut arriver pendant les sondes du bilan, après le relevé des deux horloges. */
    return use_mono && age < 0 ? 0 : age;
}

bool st_dg_track_observe(st_dg_track *t, const st_pipeline_status *p, int64_t now)
{
    return st_dg_track_observe_mono(t, p, now, INT64_MIN);
}

bool st_dg_track_observe_mono(st_dg_track *t, const st_pipeline_status *p, int64_t now, int64_t mono)
{
    t->observe_mur = now;
    t->observe_mono = mono;
    const st_input_status *inp = active_input(p);
    if (!inp) return t->ok;
    if (t->has_conn && inp->connections > t->connections)
        event(t, now, "reconnect",
              sd_fmt("port rouvert (%U fois depuis le démarrage de la station)",
                     (unsigned long long)(inp->connections ? inp->connections - 1 : 0)));
    bool reconnected = t->has_conn && inp->connections > t->connections;
    t->has_conn = true;
    t->connections = inp->connections;
    bool has_age = inp->has_last_frame_ms;
    /* C seulement : âge et trou mesurés sur l'horloge monotone quand elle est connue (un saut de
     * l'heure murale, heure remise à l'heure après une coupure de courant, n'est pas un trou). */
    bool use_mono = mono != INT64_MIN && inp->has_last_frame_mono;
    int64_t age = sd_age_trame_ms(inp, now, mono);
    if (has_age && age >= GAP_MS) {
        if (!t->has_silent) {
            t->has_silent = true;
            t->silent_since = inp->last_frame_ms;
            t->has_silent_mono = use_mono;
            t->silent_since_mono = inp->last_frame_mono_ms;
        }
    } else if (has_age) {
        if (t->has_silent) {
            t->has_silent = false;
            if (!reconnected && !strcmp(inp->state, "receiving"))
                event(t, now, "gap",
                      sd_fmt("flux interrompu %I s puis repris sans débranchement",
                             (long long)(st_horloge_duree_ms(t->silent_since, now, use_mono && t->has_silent_mono,
                                                             t->silent_since_mono, mono) /
                                         1000)));
        }
    }
    if (!strcmp(inp->state, "receiving") && has_age && age < GAP_MS) {
        if (!t->has_recv) {
            t->has_recv = true;
            t->receiving_since = now;
        }
    } else if (!has_age || age >= 60000) {
        t->has_recv = false;
    }
    if (inp->has_rx_health && inp->has_rx_health_ms && wsub(now, inp->rx_health_ms) < 120000 &&
        inp->rx_health.has_uptime) {
        uint32_t u = inp->rx_health.uptime_s;
        if (t->has_up && (uint32_t)(u + 30) < t->rx_uptime)
            event(t, now, "reset", sd_fmt("le récepteur a redémarré (en marche depuis %U s)", (unsigned long long)u));
        t->has_up = true;
        t->rx_uptime = u;
    }
    if (p->obs.has_latency_ms) {
        int64_t l = p->obs.latency_ms;
        if (t->has_lat) {
            int64_t d = wsub(l, t->latency);
            int64_t ad = d == INT64_MIN ? d : (d < 0 ? -d : d);
            if (ad > 1000 && has_age && age < GAP_MS)
                event(t, now, "time_jump",
                      sd_fmt("décalage d'heure de %+.1f s entre le récepteur et la station", (double)d / 1000.0));
        }
        t->has_lat = true;
        t->latency = l;
    }
    if (t->nwin == t->capwin) {
        size_t nc = t->capwin ? t->capwin * 2 : 16;
        wpt *nv = realloc(t->win, nc * sizeof *nv);
        if (!nv) return t->ok = false;
        t->win = nv;
        t->capwin = nc;
    }
    t->win[t->nwin++] = (wpt){now, inp->bytes, inp->frames, inp->crc_errors, inp->discarded_bytes};
    size_t drop = 0;
    while (drop < t->nwin && wsub(now, t->win[drop].t) > RATE_WINDOW_MS) drop++;
    if (drop) {
        memmove(t->win, t->win + drop, (t->nwin - drop) * sizeof *t->win);
        t->nwin -= drop;
    }
    if (!t->nsats || wsub(now, t->sats[t->nsats - 1].t) >= 60000) {
        spt s = {.t = now};
        s.keys = p->obs.n_satellites ? calloc(p->obs.n_satellites, sizeof *s.keys) : nullptr;
        s.v = p->obs.n_satellites ? calloc(p->obs.n_satellites, sizeof *s.v) : nullptr;
        bool ok = !p->obs.n_satellites || (s.keys && s.v);
        for (size_t k = 0; ok && k < p->obs.n_satellites; k++) {
            s.keys[k] = st_strdup(p->obs.satellites[k].key);
            s.v[k] = p->obs.satellites[k].n;
            s.n = k + 1;
            ok = s.keys[k] != nullptr;
        }
        spt *nv = ok ? realloc(t->sats, (t->nsats + 1) * sizeof *nv) : nullptr;
        if (!nv) {
            spt_free(&s);
            return t->ok = false;
        }
        t->sats = nv;
        nv[t->nsats++] = s;
        size_t d2 = 0;
        while (d2 < t->nsats && wsub(now, t->sats[d2].t) > HOUR_MS) spt_free(&t->sats[d2++]);
        if (d2) {
            memmove(t->sats, t->sats + d2, (t->nsats - d2) * sizeof *t->sats);
            t->nsats -= d2;
        }
    }
    return t->ok;
}

/* Table triée (clé → instant) : position d'une clé. */
static size_t kpos(const kvi *v, size_t n, const char *k, bool *found)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        int c = strcmp(v[m].key, k);
        if (c == 0) {
            *found = true;
            return m;
        }
        if (c < 0)
            lo = m + 1;
        else
            hi = m;
    }
    *found = false;
    return lo;
}

static bool kinsert(kvi **v, size_t *n, const char *k, int64_t val, int64_t *out)
{
    bool f;
    size_t p = kpos(*v, *n, k, &f);
    if (f) {
        if (out) *out = (*v)[p].v;
        return true;
    }
    char *c = st_strdup(k);
    kvi *nv = c ? realloc(*v, (*n + 1) * sizeof *nv) : nullptr;
    if (!nv) {
        free(c);
        return false;
    }
    *v = nv;
    memmove(nv + p + 1, nv + p, (*n - p) * sizeof *nv);
    nv[p] = (kvi){c, val};
    (*n)++;
    if (out) *out = val;
    return true;
}

static void kremove(kvi *v, size_t *n, const char *k)
{
    bool f;
    size_t p = kpos(v, *n, k, &f);
    if (!f) return;
    free(v[p].key);
    memmove(v + p, v + p + 1, (*n - p - 1) * sizeof *v);
    (*n)--;
}

bool st_dg_track_since(st_dg_track *t, const char *key, const char *level, int64_t now, int64_t *out, bool *some)
{
    if (!strcmp(level, "ok") || !strcmp(level, "unknown")) {
        kremove(t->since, &t->nsince, key);
        *some = false;
        return true;
    }
    *some = true;
    return kinsert(&t->since, &t->nsince, key, now, out);
}

/* ---- fonctions pures --------------------------------------------------------------------- */
bool st_dg_serial_device(const char *label, const char **p, size_t *n)
{
    const char *pre = "série ";
    size_t pl = strlen(pre);
    if (strncmp(label, pre, pl)) return false;
    const char *rest = label + pl;
    const char *a = strstr(rest, " à ");
    *p = rest;
    *n = a ? (size_t)(a - rest) : strlen(rest);
    return true;
}

char st_dg_msm_sys(uint16_t t)
{
    if (t >= 1071 && t <= 1077) return 'G';
    if (t >= 1081 && t <= 1087) return 'R';
    if (t >= 1091 && t <= 1097) return 'E';
    if (t >= 1101 && t <= 1107) return 'S';
    if (t >= 1111 && t <= 1117) return 'J';
    if (t >= 1121 && t <= 1127) return 'C';
    if (t >= 1131 && t <= 1137) return 'I';
    return 0;
}

char st_dg_eph_sys(uint16_t t)
{
    switch (t) {
    case 1019: return 'G';
    case 1020: return 'R';
    case 1045:
    case 1046: return 'E';
    case 1042: return 'C';
    case 1044: return 'J';
    case 1041: return 'I';
    default: return 0;
    }
}

void st_dg_usblink_free(st_dg_usblink *u)
{
    free(u->port);
    free(u->product);
    *u = (st_dg_usblink){0};
}

static char *rdt(const char *dir, const char *f)
{
    char *p = sd_fmt("%s/%s", dir, f);
    char *s = p ? sd_rd_trim(p) : nullptr;
    free(p);
    return s ? s : st_strdup("");
}

bool st_dg_usb_link(const char *device, st_dg_usblink *out)
{
    *out = (st_dg_usblink){0};
    char *dev = realpath(device, nullptr);
    if (!dev) return false;
    const char *b = strrchr(dev, '/');
    b = b ? b + 1 : dev;
    if (!*b) {
        free(dev);
        return false;
    }
    ge_ds nm = {0};
    sd_lossy(&nm, b, strlen(b));
    free(dev);
    char *q = nm.s ? sd_fmt("/sys/class/tty/%s/device", nm.s) : nullptr;
    ge_ds_free(&nm);
    char *sys = q ? realpath(q, nullptr) : nullptr;
    free(q);
    if (!sys) return false;
    bool found = false;
    for (;;) {
        char *slash = strrchr(sys, '/');
        if (!slash || !slash[1]) break; /* racine : plus de nom */
        const char *n = slash + 1;
        ge_ds ln = {0};
        sd_lossy(&ln, n, strlen(n));
        bool cand = ln.s && !strchr(ln.s, ':') && strchr(ln.s, '-');
        char *idv = cand ? sd_fmt("%s/idVendor", sys) : nullptr;
        struct stat st;
        if (cand && idv && stat(idv, &st) == 0) {
            char *man = rdt(sys, "manufacturer"), *prod = rdt(sys, "product"), *sp = rdt(sys, "speed");
            char *x = man && prod ? sd_fmt("%s %s", man, prod) : nullptr;
            if (x) {
                ge_sv t = ge_sv_trim(ge_sv_cstr(x));
                out->product = sd_strn(t.p, t.n);
            }
            out->port = st_ds_take(&ln);
            double v;
            if (sp && ge_parse_f64(ge_sv_cstr(sp), &v)) {
                out->has_speed = true;
                out->speed_mbps = v != v ? 0 : v <= 0 ? 0 : v >= 4294967295.0 ? UINT32_MAX : (uint32_t)v;
            }
            free(man);
            free(prod);
            free(sp);
            free(x);
            free(idv);
            found = out->port && out->product;
            if (!found) st_dg_usblink_free(out);
            break;
        }
        free(idv);
        ge_ds_free(&ln);
        if (slash == sys) {
            /* parent de « /x » : « / », qui n'a pas de nom */
            break;
        }
        *slash = 0;
    }
    free(sys);
    return found;
}

/* ---- evaluate ---------------------------------------------------------------------------- */
[[gnu::noinline]] static int lrank(const char *l)
{
    return !strcmp(l, "critical") ? 4 : !strcmp(l, "warning") ? 3 : !strcmp(l, "info") ? 2 : !strcmp(l, "ok") ? 1 : 0;
}

static const char *worse(const char *a, const char *b) { return lrank(b) > lrank(a) ? b : a; }

typedef bool (*class_pred)(const char *k);

static const char *jstr(const sj *o, const char *k)
{
    const sj *v = o && o->kind == SJ_OBJ ? sj_get(o, k) : nullptr;
    return v && v->kind == SJ_STR ? v->s.p : nullptr;
}

static bool merge_agents(st_dg_check *c, const sj *const *mine, size_t nmine, class_pred pred)
{
    bool ok = true;
    for (size_t i = 0; ok && i < nmine; i++) {
        const sj *d = mine[i];
        const char *cl = jstr(d, "class");
        if (!pred(cl ? cl : "")) continue;
        const char *lv = jstr(d, "level");
        const char *l = lv && !strcmp(lv, "critical") ? "critical" : lv && !strcmp(lv, "warning") ? "warning" : "info";
        c->level = worse(c->level, l);
        const char *title = jstr(d, "title"), *cause = jstr(d, "cause");
        st_dg_set(&c->detail, sd_fmt("%s · agents : %s", c->detail ? c->detail : "", title ? title : ""));
        if (!c->cause && cause && cause[0]) st_dg_set(&c->cause, st_strdup(cause));
        const sj *ac = d->kind == SJ_OBJ ? sj_get(d, "actions") : nullptr;
        for (size_t j = 0; ok && ac && ac->kind == SJ_ARR && j < ac->a.n; j++) {
            const sj *a = ac->a.v[j];
            if (a->kind != SJ_STR) continue;
            bool dup = false;
            for (size_t q = 0; q < c->n_check; q++) dup |= !strcmp(c->check[q], a->s.p);
            if (!dup) ok = st_dg_check_add(c, a->s.p);
        }
        c->source = "agents";
        ok = ok && c->detail;
    }
    return ok;
}

static bool p_donnees(const char *k)
{
    return !strcmp(k, "flux.receiver_silent") || !strcmp(k, "flux.input_down") || !strcmp(k, "flux.unplugged_long");
}
static bool p_sats(const char *k) { return !strncmp(k, "signal.sats", 11) || !strncmp(k, "signal.sys_missing", 18); }
static bool p_cn0(const char *k) { return !strncmp(k, "signal.cn0", 10) || !strncmp(k, "signal.band_drop", 16); }
static bool p_flap(const char *k) { return !strcmp(k, "flux.input_flapping"); }

typedef struct {
    st_dg_check *v;
    size_t n;
    bool ok;
} cvec;

static void push(cvec *o, st_dg_track *t, st_dg_check *c, int64_t now)
{
    bool some;
    int64_t s = 0;
    if (!o->ok || !c->key || !st_dg_track_since(t, c->key, c->level, now, &s, &some)) {
        o->ok = false;
        st_dg_check_free(c);
        return;
    }
    c->has_since = some;
    c->since_ms = s;
    st_dg_check *nv = realloc(o->v, (o->n + 1) * sizeof *nv);
    if (!nv) {
        o->ok = false;
        st_dg_check_free(c);
        return;
    }
    o->v = nv;
    nv[o->n++] = *c;
}

#define T(x) do { if (!(x)) ok = false; } while (0)

static const char *sysname(char c)
{
    char s[2] = {c, 0};
    return st_ag_sys_name(s);
}

static void names(ge_ds *d, const char *v, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        if (k) ge_ds_cat(d, ", ");
        ge_ds_cat(d, sysname(v[k]));
    }
}

static int cmp_dbl(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

bool st_dg_rx_evaluate(const st_pipeline_status *p, st_dg_track *t, int64_t now, const sj *agents,
                       const st_dg_usblink *usb, const st_kline *kl, size_t nkl, const st_dg_event *jumps,
                       size_t njumps, st_dg_check **out, size_t *nout)
{
    bool ok = true;
    const char *id = p->id;
    const st_input_status *inp = active_input(p);
    size_t na = agents && agents->kind == SJ_ARR ? agents->a.n : 0;
    const sj **mine = calloc(na + 1, sizeof *mine);
    size_t nmine = 0;
    if (!mine) return false;
    for (size_t i = 0; i < na; i++) {
        const sj *d = agents->a.v[i];
        const sj *ch = d->kind == SJ_OBJ ? sj_get(d, "chains") : nullptr;
        bool m = false;
        for (size_t j = 0; ch && ch->kind == SJ_ARR && j < ch->a.n && !m; j++)
            m = ch->a.v[j]->kind == SJ_STR && !strcmp(ch->a.v[j]->s.p, id) && strlen(id) == ch->a.v[j]->s.n;
        if (m) mine[nmine++] = d;
    }
    cvec o = {.ok = true};
    bool suspended = p->n_inputs > 0;
    for (size_t i = 0; i < p->n_inputs; i++) suspended &= !strcmp(p->inputs[i].state, "disabled");
    bool unplugged = st_unplugged(p);
    st_dg_check c;

    /* 1. Données reçues */
    T(st_dg_check_init(&c, "donnees", "Données reçues"));
    if (suspended) {
        c.level = "info";
        st_dg_set(&c.detail, st_strdup("chaîne suspendue dans les réglages : rien n'est lu"));
    } else if (unplugged) {
        c.level = "warning";
        st_dg_set(&c.detail, st_strdup("récepteur débranché : la station attend son retour"));
        st_dg_set(&c.cause, st_strdup("câble USB retiré, récepteur hors tension ou port USB défaillant"));
        T(st_dg_check_add(&c, "Vérifier que le récepteur est sous tension (voyant)"));
        T(st_dg_check_add(&c, "Rebrancher le câble USB, ou essayer un autre port"));
        T(st_dg_check_add(&c, "Micro-ordinateur › Appareils USB : le récepteur doit y figurer"));
    } else if (!inp) {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("aucune entrée déclarée"));
    } else if (!strcmp(inp->state, "maintenance")) {
        c.level = "info";
        st_dg_set(&c.detail, st_strdup("récepteur en maintenance : lecture suspendue"));
    } else if (inp->bytes == 0) {
        c.level = "critical";
        if (inp->last_error) {
            size_t rn;
            char *r = st_redact_text(inp->last_error, strlen(inp->last_error), &rn);
            st_dg_set(&c.detail, r ? sd_fmt("rien n'arrive du récepteur (%S)", r, rn) : nullptr);
            free(r);
        } else {
            st_dg_set(&c.detail, st_strdup("port ouvert mais rien n'arrive : port silencieux"));
        }
        st_dg_set(&c.cause, st_strdup("récepteur éteint, mauvais port, ou récepteur qui n'émet rien sur ce port "
                                      "(messages non configurés)"));
        T(st_dg_check_add(&c, "Vérifier l'alimentation du récepteur (voyant)"));
        char *x = sd_fmt("Vérifier le port de la chaîne %s (Réglages)", id);
        T(x && st_dg_check_add(&c, x));
        free(x);
        T(st_dg_check_add(&c, "Récepteur › Écouter : voir ce qu'il émet"));
    } else if (inp->frames == 0) {
        c.level = "critical";
        st_dg_set(&c.detail, sd_fmt("%U octets reçus mais aucune trame lisible", (unsigned long long)inp->bytes));
        st_dg_set(&c.cause, st_strdup("vitesse du port différente de celle du récepteur, ou format non reconnu (NMEA "
                                      "seul, protocole propriétaire non activé)"));
        T(st_dg_check_add(&c, "Réglages : vitesse du port (essayer 115 200, 460 800, 921 600 bauds)"));
        T(st_dg_check_add(&c, "Récepteur › Écouter : le format détecté s'affiche"));
    } else {
        /* Le bilan porte sur le pas observé. Ne jamais réutiliser sa borne pour un autre instant. */
        int64_t mono = t->observe_mur == now ? t->observe_mono : INT64_MIN;
        int64_t age = sd_age_trame_ms(inp, now, mono) / 1000;
        if (age > 30) {
            c.level = "critical";
            st_dg_set(&c.detail, sd_fmt("récepteur muet depuis %I s", (long long)age));
            st_dg_set(&c.cause, st_strdup("récepteur figé ou redémarré, câble arraché, ou messages désactivés"));
            T(st_dg_check_add(&c, "Récepteur › Écouter"));
            T(st_dg_check_add(&c, "Débrancher et rebrancher le récepteur s'il est figé"));
        } else {
            c.level = "ok";
            st_dg_set(&c.detail, sd_fmt("%U trames reçues ; dernière il y a %I s", (unsigned long long)inp->frames,
                                        (long long)age));
        }
    }
    T(c.detail && merge_agents(&c, mine, nmine, p_donnees));
    push(&o, t, &c, now);

    /* 2. Trames intactes */
    T(st_dg_check_init(&c, "trames", "Trames intactes"));
    if (t->nwin && t->win[t->nwin - 1].bytes > t->win[0].bytes) {
        const wpt *a = &t->win[0], *b = &t->win[t->nwin - 1];
        uint64_t bytes = b->bytes - a->bytes;
        uint64_t frames = b->frames > a->frames ? b->frames - a->frames : 0;
        uint64_t crc = b->crc > a->crc ? b->crc - a->crc : 0;
        uint64_t disc = b->disc > a->disc ? b->disc - a->disc : 0;
        double ratio = (double)disc / (double)bytes;
        double mins = fmax((double)wsub(b->t, a->t) / 60000.0, 0.1);
        st_dg_set(&c.detail, sd_fmt("%U trame(s) corrompue(s) et %.1f %% d'octets illisibles sur %.0f min",
                                    (unsigned long long)crc, ratio * 100.0, mins));
        const char *cause = "vitesse du port mal réglée, câble trop long ou de mauvaise qualité, deux programmes qui "
                            "lisent le même port, ou messages autres que RTCM (NMEA) mêlés au flux";
        if (ratio > 0.3 || (crc > 0 && crc * 20 > frames)) {
            c.level = "warning";
            st_dg_set(&c.cause, st_strdup(cause));
            T(st_dg_check_add(&c, "Réglages : vitesse du port identique à celle du récepteur"));
            T(st_dg_check_add(&c, "Changer le câble USB (court, blindé)"));
            T(st_dg_check_add(&c, "Vérifier qu'aucun autre programme (ancien str2str, RTKBase) n'ouvre le port"));
        } else if (ratio > 0.05 || crc > 0) {
            c.level = "info";
            st_dg_set(&c.cause, st_strdup(cause));
        } else {
            c.level = "ok";
        }
    } else {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("pas de données récentes à contrôler"));
    }
    push(&o, t, &c, now);

    /* 3. Messages */
    T(st_dg_check_init(&c, "messages", "Messages RTCM (position, observations, éphémérides)"));
    char msm[16], eph[16];
    size_t nmsm = 0, neph = 0;
    bool r1005 = false, r1006 = false;
    for (size_t i = 0; i < p->n_types; i++) {
        const st_type_stat *s = &p->types[i];
        int64_t d = wsub(now, s->last_ms);
        char m = st_dg_msm_sys(s->type), e = st_dg_eph_sys(s->type);
        if (d <= 30000 && m && (!nmsm || msm[nmsm - 1] != m) && nmsm < 16) msm[nmsm++] = m;
        if (d <= 900000 && e && neph < 16) eph[neph++] = e;
        if (s->type == 1005 && d <= 60000) r1005 = true;
        if (s->type == 1006 && d <= 60000) r1006 = true;
    }
    /* éphémérides : triées, dédoublonnées */
    for (size_t i = 1; i < neph; i++)
        for (size_t j = i; j > 0 && eph[j] < eph[j - 1]; j--) {
            char x = eph[j];
            eph[j] = eph[j - 1];
            eph[j - 1] = x;
        }
    size_t ne2 = 0;
    for (size_t i = 0; i < neph; i++)
        if (!ne2 || eph[ne2 - 1] != eph[i]) eph[ne2++] = eph[i];
    neph = ne2;
    const char *ps = p->obs.position_source;
    bool pos = r1005 || r1006 || (ps && (!strcmp(ps, "declared") || !strcmp(ps, "injected")));
    bool long_enough = t->has_recv && wsub(now, t->receiving_since) >= 900000;
    const char *missing[3];
    size_t nmiss = 0;
    if (!nmsm) missing[nmiss++] = "observations MSM";
    if (!pos) missing[nmiss++] = "position de la base (1005/1006)";
    if (!neph && long_enough) missing[nmiss++] = "éphémérides";
    char noeph[16];
    size_t nno = 0;
    for (size_t i = 0; i < nmsm; i++)
        if (!memchr(eph, msm[i], neph)) noeph[nno++] = msm[i];
    if (!inp || inp->frames == 0 || suspended || unplugged) {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("aucune trame à contrôler"));
    } else if (nmiss) {
        c.level = nmsm ? "warning" : "critical";
        ge_ds x = {0};
        for (size_t i = 0; i < nmiss; i++) {
            if (i) ge_ds_cat(&x, ", ");
            ge_ds_cat(&x, missing[i]);
        }
        st_dg_set(&c.detail, sd_fmt("absent du flux : %s", x.s ? x.s : ""));
        ge_ds_free(&x);
        st_dg_set(&c.cause,
                  st_strdup(!nmsm ? "le récepteur n'émet pas d'observations RTCM 3 MSM (non activées, ou il n'émet que "
                                    "de la navigation / du NMEA) : les mobiles ne peuvent rien corriger"
                            : !pos ? "sans 1005/1006, les mobiles ne connaissent pas la position de la base : activer "
                                     "1005 dans le récepteur ou déclarer la position de la station"
                                   : "aucune éphéméride émise : certains mobiles et le hub en ont besoin pour démarrer "
                                     "vite"));
        T(st_dg_check_add(&c, "Système › Récepteur › Configurer : remettre les messages conseillés"));
        T(st_dg_check_add(&c, "Onglet Flux : liste des messages reçus"));
    } else if (nno && long_enough) {
        c.level = "info";
        ge_ds a = {0}, b = {0};
        names(&a, msm, nmsm);
        names(&b, noeph, nno);
        st_dg_set(&c.detail, sd_fmt("observations %s ; éphémérides absentes pour %s", a.s ? a.s : "", b.s ? b.s : ""));
        ge_ds_free(&a);
        ge_ds_free(&b);
    } else {
        c.level = "ok";
        ge_ds x = {0};
        ge_ds_cat(&x, "observations ");
        names(&x, msm, nmsm);
        if (pos) ge_ds_cat(&x, " ; position 1005/1006");
        if (neph) {
            ge_ds_cat(&x, " ; éphémérides ");
            names(&x, eph, neph);
        }
        st_dg_set(&c.detail, x.s ? st_ds_take(&x) : nullptr);
        ge_ds_free(&x);
    }
    push(&o, t, &c, now);

    /* 4. Constellations */
    T(st_dg_check_init(&c, "constellations", "Constellations et satellites"));
    size_t total = 0;
    for (size_t i = 0; i < p->obs.n_satellites; i++) total += p->obs.satellites[i].n;
    kvi *best = nullptr;
    size_t nbest = 0, best_total = 0;
    for (size_t s = 0; ok && s < t->nsats; s++) {
        size_t sum = 0;
        for (size_t k = 0; ok && k < t->sats[s].n; k++) {
            sum += t->sats[s].v[k];
            int64_t cur;
            T(kinsert(&best, &nbest, t->sats[s].keys[k], 0, &cur));
            bool f;
            size_t pi = kpos(best, nbest, t->sats[s].keys[k], &f);
            if (f && (int64_t)t->sats[s].v[k] > best[pi].v) best[pi].v = (int64_t)t->sats[s].v[k];
        }
        if (sum > best_total) best_total = sum;
    }
    char **gone = nullptr;
    size_t ngone = 0;
    for (size_t i = 0; ok && i < nbest; i++) {
        if (best[i].v < 4) continue;
        size_t now_v = 0;
        for (size_t k = 0; k < p->obs.n_satellites; k++)
            if (!strcmp(p->obs.satellites[k].key, best[i].key)) now_v = p->obs.satellites[k].n;
        if (now_v == 0) T(sd_sv_push(&gone, &ngone, best[i].key));
    }
    for (size_t i = 0; ok && i < ngone; i++) T(kinsert(&t->gone, &t->ngone, gone[i], now, nullptr));
    for (size_t i = t->ngone; i-- > 0;) {
        bool keep = false;
        for (size_t k = 0; k < ngone; k++) keep |= !strcmp(gone[k], t->gone[i].key);
        if (!keep) kremove(t->gone, &t->ngone, t->gone[i].key);
    }
    ge_ds list = {0};
    bool firstl = true;
    for (size_t k = 0; k < p->obs.n_satellites; k++) {
        if (!p->obs.satellites[k].n) continue;
        if (!firstl) ge_ds_cat(&list, " · ");
        firstl = false;
        sd_dsfmt(&list, "%s %U", st_ag_sys_name(p->obs.satellites[k].key), (unsigned long long)p->obs.satellites[k].n);
    }
    const char *ls = list.s ? list.s : "";
    if (total == 0 && (!inp || inp->frames == 0)) {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("pas d'observations"));
    } else if (ngone) {
        c.level = "warning";
        ge_ds g = {0};
        for (size_t i = 0; i < ngone; i++) {
            if (i) ge_ds_cat(&g, ", ");
            ge_ds_cat(&g, st_ag_sys_name(gone[i]));
        }
        st_dg_set(&c.detail, sd_fmt("%s disparu(s) du flux (présent(s) dans l'heure) ; maintenant : %s", g.s ? g.s : "",
                                    ls[0] ? ls : "aucun"));
        ge_ds_free(&g);
        st_dg_set(&c.cause, st_strdup("constellation désactivée dans le récepteur (configuration, mise à jour du "
                                      "firmware), message MSM retiré, ou panne de la constellation (alors toutes les "
                                      "bases la perdent)"));
        T(st_dg_check_add(&c, "Système › Récepteur › Configurer : constellation et MSM activés"));
        T(st_dg_check_add(&c, "Comparer avec les autres bases du réseau (hub)"));
    } else if (best_total >= 8 && total * 2 < best_total) {
        c.level = "warning";
        st_dg_set(&c.detail, sd_fmt("%U satellites contre %U dans l'heure : %s", (unsigned long long)total,
                                    (unsigned long long)best_total, ls));
        st_dg_set(&c.cause, st_strdup("nouvelle obstruction, antenne ou câble qui faiblit, masque d'élévation modifié"));
        T(st_dg_check_add(&c, "Regarder la vue du ciel (onglet État)"));
    } else {
        c.level = "ok";
        st_dg_set(&c.detail, sd_fmt("%U satellites : %s", (unsigned long long)total, ls));
    }
    ge_ds_free(&list);
    sd_sv_free(gone, ngone);
    for (size_t i = 0; i < nbest; i++) free(best[i].key);
    free(best);
    T(c.detail && merge_agents(&c, mine, nmine, p_sats));
    push(&o, t, &c, now);

    /* 5. Signal */
    T(st_dg_check_init(&c, "signal", "Force du signal (C/N0)"));
    double *cn0 = calloc(p->n_sky + 1, sizeof *cn0);
    size_t ncn0 = 0;
    T(cn0);
    for (size_t i = 0; cn0 && i < p->n_sky; i++) {
        const st_sat_view *s = &p->sky[i];
        if (s->has_el && !(s->el >= 15.0)) continue;
        bool any = false;
        double m = 0;
        for (size_t k = 0; k < s->n_cnr; k++)
            if (s->cnr[k].sig[0] == '1') {
                m = any ? fmax(m, s->cnr[k].cnr) : s->cnr[k].cnr;
                any = true;
            }
        if (any && m > 0.0) cn0[ncn0++] = m;
    }
    if (ncn0 > 1) qsort(cn0, ncn0, sizeof *cn0, cmp_dbl);
    if (ncn0 < 4) {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("C/N0 non mesurable (moins de 4 satellites avec MSM4 ou MSM7)"));
    } else {
        double med = cn0[ncn0 / 2];
        st_dg_set(&c.detail, sd_fmt("C/N0 médian en bande L1 : %.0f dB-Hz sur %U satellites (normal : 40 à 50)", med,
                                    (unsigned long long)ncn0));
        if (med < 35.0) {
            c.level = med < 28.0 ? "critical" : "warning";
            st_dg_set(&c.cause, st_strdup("signal faible sur tous les satellites : antenne, câble ou connecteur "
                                          "endommagé (eau), répartiteur sans amplification, antenne active non "
                                          "alimentée, ou neige sur l'antenne"));
            T(st_dg_check_add(&c, "Inspecter l'antenne et serrer les connecteurs"));
            T(st_dg_check_add(&c, "Vérifier l'état de l'antenne ci-dessous (court-circuit, circuit ouvert)"));
            T(st_dg_check_add(&c, "Essayer un autre câble d'antenne"));
        } else {
            c.level = "ok";
        }
    }
    free(cn0);
    T(c.detail && merge_agents(&c, mine, nmine, p_cn0));
    push(&o, t, &c, now);

    /* 6. Antenne */
    T(st_dg_check_init(&c, "antenne", "Antenne (selon le récepteur)"));
    if (!(inp && inp->has_rx_health_ms && wsub(now, inp->rx_health_ms) < 120000 && inp->has_rx_health)) {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("état non publié par ce récepteur (Septentrio : ReceiverStatus ; u-blox : "
                                       "UBX-MON-RF ; Unicore : non disponible)"));
    } else {
        const ge_rx_health *h = &inp->rx_health;
        ge_ds tp = {0};
        if (h->has_temperature) sd_dsfmt(&tp, " ; récepteur à %.0f °C", h->temperature_c);
        const char *temp = tp.s ? tp.s : "";
        switch (h->antenna) {
        case GE_ANT_OK:
            c.level = "ok";
            st_dg_set(&c.detail, sd_fmt("alimentée, courant normal%s", temp));
            break;
        case GE_ANT_SHORT:
            c.level = "critical";
            st_dg_set(&c.detail, sd_fmt("court-circuit ou surintensité%s", temp));
            st_dg_set(&c.cause, st_strdup("câble d'antenne écrasé, connecteur humide ou antenne en panne"));
            T(st_dg_check_add(&c, "Débrancher l'antenne, sécher et contrôler les connecteurs"));
            T(st_dg_check_add(&c, "Essayer un autre câble ou une autre antenne"));
            break;
        case GE_ANT_OPEN:
            c.level = "critical";
            st_dg_set(&c.detail, sd_fmt("circuit ouvert%s", temp));
            st_dg_set(&c.cause, st_strdup("câble d'antenne coupé ou débranché"));
            T(st_dg_check_add(&c, "Vérifier le câble et les connecteurs d'antenne"));
            break;
        case GE_ANT_NO_CURRENT:
            if (inp->antenna_seen_ok) {
                c.level = "critical";
                st_dg_set(&c.detail, sd_fmt("l'antenne ne tire plus de courant alors qu'elle en tirait%s", temp));
                st_dg_set(&c.cause, st_strdup("câble coupé ou débranché"));
                T(st_dg_check_add(&c, "Vérifier le câble et les connecteurs d'antenne"));
            } else {
                c.level = "info";
                st_dg_set(&c.detail, sd_fmt("aucun courant tiré (antenne passive, ou port d'un répartiteur sans "
                                            "courant continu)%s",
                                            temp));
            }
            break;
        default:
            c.level = "unknown";
            st_dg_set(&c.detail, sd_fmt("le récepteur ne surveille pas l'antenne%s", temp));
            break;
        }
        ge_ds_free(&tp);
    }
    push(&o, t, &c, now);

    /* 7. Redémarrages */
    T(st_dg_check_init(&c, "redemarrages", "Redémarrages et interruptions du récepteur"));
    size_t h1 = count(t, "reset", now, HOUR_MS) + count(t, "gap", now, HOUR_MS);
    size_t d1 = count(t, "reset", now, DAY_MS) + count(t, "gap", now, DAY_MS);
    ge_ds up = {0};
    if (t->has_up && t->rx_uptime > 0) {
        ge_ds_cat(&up, " ; récepteur en marche depuis ");
        st_dg_dur(&up, (int64_t)t->rx_uptime);
    }
    if (d1 == 0) {
        c.level = "ok";
        st_dg_set(&c.detail, sd_fmt("aucune interruption relevée%s", up.s ? up.s : ""));
    } else {
        c.level = h1 > 0 ? "warning" : "info";
        const st_dg_event *l = last_of(t, "reset", "gap");
        st_dg_set(&c.detail, sd_fmt("%U sur 24 h (dernière : %s)%s", (unsigned long long)d1, l ? l->text : "",
                                    up.s ? up.s : ""));
        st_dg_set(&c.cause, st_strdup("redémarrage du récepteur (chute de tension sur l'USB, alimentation "
                                      "insuffisante), blocage du récepteur ou reconfiguration"));
        T(st_dg_check_add(&c, "Micro-ordinateur › Alimentation : sous-tension ?"));
        T(st_dg_check_add(&c, "Alimenter le récepteur par un hub USB alimenté"));
    }
    ge_ds_free(&up);
    push(&o, t, &c, now);

    /* 8. Liaison USB */
    T(st_dg_check_init(&c, "usb", "Liaison USB"));
    const char *dv = nullptr;
    size_t dvn = 0;
    bool has_dev = inp && st_dg_serial_device(inp->label, &dv, &dvn);
    if (!has_dev) {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("entrée qui n'est pas un port série"));
    } else if (!usb && unplugged) {
        c.level = "warning";
        st_dg_set(&c.detail, st_strdup("périphérique absent"));
    } else if (!usb) {
        c.level = "unknown";
        st_dg_set(&c.detail, sd_fmt("%S : pas un appareil USB, ou port USB illisible", dv, dvn));
    } else {
        size_t disc_h = 0, disc_d = 0, errs = 0;
        for (size_t i = 0; i < nkl; i++) {
            const char *pp;
            size_t pn;
            if (!st_kusb_port(kl[i].text, kl[i].text_n, &pp, &pn) || pn != strlen(usb->port) || memcmp(pp, usb->port, pn))
                continue;
            st_kcat cat = st_kclassify(kl[i].text, kl[i].text_n, kl[i].has_prio, kl[i].prio);
            int64_t d = kl[i].has_at ? wsub(now, kl[i].at_ms) : 0;
            bool inh = !kl[i].has_at || d <= HOUR_MS, ind = !kl[i].has_at || d <= DAY_MS;
            if (cat == ST_KC_USB_DISCONNECT) {
                disc_h += inh;
                disc_d += ind;
            }
            if ((cat == ST_KC_USB_ENUM_ERROR || cat == ST_KC_USB_RESET) && ind) errs++;
        }
        size_t rec_h = count(t, "reconnect", now, HOUR_MS), rec_d = count(t, "reconnect", now, DAY_MS);
        ge_ds sp = {0};
        if (usb->has_speed) sd_dsfmt(&sp, ", %U Mb/s", (unsigned long long)usb->speed_mbps);
        st_dg_set(&c.detail,
                  sd_fmt("port USB %s (%s%s) ; 24 h : %U déconnexion(s) vue(s) par le noyau, %U réouverture(s) du "
                         "port, %U erreur(s) USB",
                         usb->port, usb->product[0] ? usb->product : "appareil", sp.s ? sp.s : "",
                         (unsigned long long)disc_d, (unsigned long long)rec_d, (unsigned long long)errs));
        ge_ds_free(&sp);
        if (disc_h > 0 || rec_h > 0)
            c.level = "warning";
        else if (disc_d > 0 || rec_d > 0 || errs > 0)
            c.level = "info";
        else
            c.level = "ok";
        if (strcmp(c.level, "ok")) {
            st_dg_set(&c.cause, st_strdup("câble USB abîmé ou trop long, connecteur lâche, port USB partagé ou hub non "
                                          "alimenté, ou récepteur qui se coupe (alimentation)"));
            T(st_dg_check_add(&c, "Changer le câble USB (court, blindé) ou le port"));
            T(st_dg_check_add(&c, "Brancher le récepteur sur un hub USB alimenté"));
            T(st_dg_check_add(&c, "Journaux › Noyau : lignes « USB disconnect »"));
        }
    }
    T(c.detail && merge_agents(&c, mine, nmine, p_flap));
    push(&o, t, &c, now);

    /* 9. Heure */
    T(st_dg_check_init(&c, "horloge", "Heure du récepteur et de la station"));
    size_t jh = count(t, "time_jump", now, HOUR_MS);
    for (size_t i = 0; i < njumps; i++) jh += wsub(now, jumps[i].at_ms) <= HOUR_MS;
    if (!p->obs.has_latency_ms) {
        c.level = "unknown";
        st_dg_set(&c.detail, st_strdup("pas d'époque d'observation pour comparer"));
    } else {
        int64_t l = p->obs.latency_ms;
        st_dg_set(&c.detail, sd_fmt("écart époque → réception : %.2f s", (double)l / 1000.0));
        if (!(l >= -1000 && l <= 10000) || jh > 0) {
            c.level = "warning";
            const st_dg_event *e = last_of(t, "time_jump", nullptr);
            if (!e && njumps) e = &jumps[njumps - 1];
            if (e && jh > 0) st_dg_set(&c.detail, sd_fmt("%s ; dernier saut : %s", c.detail ? c.detail : "", e->text));
            st_dg_set(&c.cause, st_strdup("heure de la station fausse ou corrigée brutalement (NTP), ou récepteur sans "
                                          "heure GNSS valable (antenne, redémarrage)"));
            T(st_dg_check_add(&c, "Réseau › Horloge : synchronisation NTP"));
            T(st_dg_check_add(&c, "Vérifier que le récepteur a une position (antenne)"));
        } else {
            c.level = "ok";
        }
    }
    push(&o, t, &c, now);
    free(mine);
    if (!ok || !o.ok) {
        st_dg_checks_free(o.v, o.n);
        return false;
    }
    *out = o.v;
    *nout = o.n;
    return true;
}
