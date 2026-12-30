/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/monitor.rs, partie pure (lot A, tranche 2). Voir st_monitor.h. */
#include "station/st_monitor.h"

#include "station/st_place.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../../station/src/st_util.h"

/* ---- /proc ------------------------------------------------------------------------------- */
bool st_mon_parse_stat(const char *s, size_t n, uint64_t *busy, uint64_t *total, size_t *cpus)
{
    ge_lines l;
    ge_sv first;
    ge_lines_init(&l, s, n);
    if (!ge_lines_next(&l, &first)) return false;
    uint64_t v[8] = {0};
    size_t nv = 0;
    ge_ws_iter it = ge_ws(first);
    ge_sv tok;
    bool skip = true;
    while (ge_ws_next(&it, &tok)) {
        if (skip) {
            skip = false;
            continue;
        }
        uint64_t x;
        if (!ge_parse_uint(tok, UINT64_MAX, &x)) continue;
        if (nv < 8) v[nv] = x;
        nv++;
    }
    if (nv < 4) return false;
    uint64_t t = 0; /* somme modulaire (version optimisée du Rust) */
    for (size_t i = 0; i < 8 && i < nv; i++) t += v[i];
    uint64_t idle = v[3] + (nv > 4 ? v[4] : 0);
    size_t c = 0;
    ge_lines_init(&l, s, n);
    ge_sv line;
    while (ge_lines_next(&l, &line))
        if (line.n >= 4 && memcmp(line.p, "cpu", 3) == 0 && line.p[3] >= '0' && line.p[3] <= '9') c++;
    *busy = t - idle;
    *total = t;
    *cpus = c ? c : 1;
    return true;
}

/* `get(k)` de parse_meminfo : première ligne qui commence par k, deuxième mot en f64. */
static bool mem_get(const char *s, size_t n, const char *k, double *out)
{
    ge_lines l;
    ge_sv line;
    ge_lines_init(&l, s, n);
    while (ge_lines_next(&l, &line)) {
        if (!ge_sv_starts_with(line, k)) continue;
        ge_ws_iter it = ge_ws(line);
        ge_sv tok;
        if (!ge_ws_next(&it, &tok) || !ge_ws_next(&it, &tok)) return false;
        return ge_parse_f64(tok, out);
    }
    return false;
}

void st_mon_parse_meminfo(const char *s, size_t n, st_of32 out[3])
{
    double t, a, st, sf;
    bool ht = mem_get(s, n, "MemTotal:", &t), ha = mem_get(s, n, "MemAvailable:", &a);
    out[0] = (st_of32){ht, ht ? (float)(t / 1024.0) : 0.0f};
    out[1] = (st_of32){false, 0.0f};
    if (ht && ha && t > 0.0) out[1] = (st_of32){true, (float)((t - a) / t * 100.0)};
    bool hst = mem_get(s, n, "SwapTotal:", &st), hsf = mem_get(s, n, "SwapFree:", &sf);
    out[2] = (st_of32){false, 0.0f};
    if (hst && hsf) out[2] = (st_of32){true, st > 0.0 ? (float)((st - sf) / st * 100.0) : 0.0f};
}

void st_mon_netdev_free(st_mon_netdev *v, size_t n)
{
    if (!v) return;
    for (size_t i = 0; i < n; i++) free(v[i].name);
    free(v);
}

bool st_mon_parse_net_dev(const char *s, size_t n, st_mon_netdev **out, size_t *nout)
{
    st_mon_netdev *v = nullptr;
    size_t nv = 0, cap = 0;
    ge_lines l;
    ge_sv line;
    ge_lines_init(&l, s, n);
    size_t k = 0;
    while (ge_lines_next(&l, &line)) {
        if (k++ < 2) continue;
        const char *colon = line.n ? memchr(line.p, ':', line.n) : nullptr;
        if (!colon) continue;
        ge_sv name = ge_sv_trim(ge_sv_of(line.p, (size_t)(colon - line.p)));
        ge_sv rest = ge_sv_of(colon + 1, line.n - (size_t)(colon - line.p) - 1);
        if (ge_sv_eq(name, "lo")) continue;
        uint64_t x[9] = {0};
        size_t nx = 0;
        ge_ws_iter it = ge_ws(rest);
        ge_sv tok;
        while (ge_ws_next(&it, &tok)) {
            uint64_t y;
            if (!ge_parse_uint(tok, UINT64_MAX, &y)) continue;
            if (nx < 9) x[nx] = y;
            nx++;
        }
        if (nx < 9 || (x[0] == 0 && x[8] == 0)) continue;
        /* BTreeMap : place triée par octets, la dernière valeur l'emporte. */
        size_t lo = 0, hi = nv;
        bool found = false;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            int c = ge_sv_cmp(ge_sv_cstr(v[mid].name), name);
            if (c == 0) {
                lo = mid;
                found = true;
                break;
            }
            if (c < 0)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (found) {
            v[lo].rx = x[0];
            v[lo].tx = x[8];
            continue;
        }
        if (nv == cap) {
            size_t nc = cap ? cap * 2 : 4;
            st_mon_netdev *nvp = realloc(v, nc * sizeof *v);
            if (!nvp) goto oom;
            v = nvp;
            cap = nc;
        }
        char *nm = st_strndup(name.p, name.n);
        if (!nm) goto oom;
        memmove(v + lo + 1, v + lo, (nv - lo) * sizeof *v);
        v[lo] = (st_mon_netdev){nm, x[0], x[8]};
        nv++;
    }
    *out = v;
    *nout = nv;
    return true;
oom:
    st_mon_netdev_free(v, nv);
    return false;
}

size_t st_mon_decode_throttled(uint32_t w, const char *out[8])
{
    static const struct {
        uint32_t b;
        const char *n;
    } BITS[8] = {
        {0x1, "under_voltage"},          {0x2, "freq_capped"},          {0x4, "throttled"},
        {0x8, "soft_temp_limit"},        {0x10000, "under_voltage_occurred"}, {0x20000, "freq_capped_occurred"},
        {0x40000, "throttled_occurred"}, {0x80000, "soft_temp_limit_occurred"},
    };
    size_t n = 0;
    for (size_t i = 0; i < 8; i++)
        if (w & BITS[i].b) out[n++] = BITS[i].n;
    return n;
}

/* ---- Conditions -------------------------------------------------------------------------- */
typedef struct {
    st_mon_cond *v;
    size_t n, cap;
    bool oom;
} conds_t;

void st_mon_conds_free(st_mon_cond *c, size_t n)
{
    if (!c) return;
    for (size_t i = 0; i < n; i++) {
        free(c[i].key);
        free(c[i].message);
    }
    free(c);
}

/* Ajoute (clé, niveau, message) ; prend les deux ds. */
static void push(conds_t *c, ge_ds *key, const char *level, ge_ds *msg)
{
    char *k = st_ds_take(key), *m = st_ds_take(msg);
    if (c->oom || !k || !m || key->oom || msg->oom) goto oom;
    if (c->n == c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 8;
        st_mon_cond *nv = realloc(c->v, nc * sizeof *nv);
        if (!nv) goto oom;
        c->v = nv;
        c->cap = nc;
    }
    c->v[c->n++] = (st_mon_cond){k, level, m};
    return;
oom:
    free(k);
    free(m);
    c->oom = true;
}

static void push_lit(conds_t *c, const char *key, const char *level, const char *msg)
{
    ge_ds k = {0}, m = {0};
    ge_ds_cat(&k, key);
    ge_ds_cat(&m, msg);
    push(c, &k, level, &m);
}

static bool was(const st_mon_alerts *a, const char *k, size_t kn)
{
    for (size_t i = 0; a && i < a->n; i++)
        if (strlen(a->v[i].key) == kn && memcmp(a->v[i].key, k, kn) == 0) return true;
    return false;
}

static void key_id(ge_ds *d, const char *pre, const char *id, const char *post)
{
    ge_ds_cat(d, pre);
    ge_ds_cat(d, id);
    ge_ds_cat(d, post);
}

static void rx_conditions(conds_t *c, const st_mon_pipe *p, const st_mon_alerts *active)
{
    if (!p->has_rx_health) return;
    const ge_rx_health *h = &p->rx_health;
    const char *id = p->id;
    const char *amsg = nullptr;
    switch (h->antenna) {
    case GE_ANT_SHORT:
        amsg = " : le récepteur signale un court-circuit ou une surintensité sur l'antenne (câble écrasé, connecteur "
               "humide, antenne en panne)";
        break;
    case GE_ANT_OPEN:
        amsg = " : le récepteur voit l'antenne en circuit ouvert (câble coupé ou débranché)";
        break;
    case GE_ANT_NO_CURRENT:
        if (p->antenna_seen_ok)
            amsg = " : l'antenne ne tire plus de courant alors qu'elle en tirait (câble coupé ou débranché ?)";
        break;
    default:
        break;
    }
    if (amsg) {
        ge_ds k = {0}, m = {0};
        key_id(&k, "rx:", id, ":antenna");
        key_id(&m, "chaîne ", id, amsg);
        push(c, &k, "critical", &m);
    }
    if (h->has_temperature) {
        double t = h->temperature_c;
        ge_ds k = {0};
        key_id(&k, "rx:", id, ":temp");
        double warn = was(active, k.s ? k.s : "", k.len) ? ST_MON_RX_TEMP_WARN_C - 3.0 : ST_MON_RX_TEMP_WARN_C;
        ge_ds m = {0};
        if (t >= ST_MON_RX_TEMP_CRIT_C) {
            key_id(&m, "chaîne ", id, " : récepteur à ");
            ge_ds_fixed(&m, t, 0, 0);
            ge_ds_cat(&m, " °C, à la limite de fonctionnement : ombrer ou aérer le boîtier");
            push(c, &k, "critical", &m);
        } else if (t >= warn) {
            key_id(&m, "chaîne ", id, " : récepteur à ");
            ge_ds_fixed(&m, t, 0, 0);
            ge_ds_cat(&m, " °C");
            push(c, &k, "warning", &m);
        } else {
            ge_ds_free(&k);
        }
    }
    if (h->cpu_overload) {
        ge_ds k = {0}, m = {0};
        key_id(&k, "rx:", id, ":cpu");
        key_id(&m, "chaîne ", id,
               " : processeur du récepteur surchargé (époques perdues possibles : trop de messages ou de signaux)");
        push(c, &k, "warning", &m);
    }
    if (h->has_jamming && h->jamming == 3) {
        ge_ds k = {0}, m = {0};
        key_id(&k, "rx:", id, ":jam");
        key_id(&m, "chaîne ", id, " : le récepteur signale un brouillage");
        push(c, &k, "warning", &m);
    }
}

static bool streq(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

bool st_mon_pipe_muette(const st_mon_pipe *p)
{
    if (!p->connue || p->suspended || streq(p->input_state, "maintenance")) return false;
    return p->unplugged || (p->mesure_age_s.has && p->mesure_age_s.v > ST_MON_SANS_MESURE_S);
}

/* Récepteur parti, ou récepteur relié qui n'envoie plus de mesures (antenne coupée, réglages d'usine).
 * Même clé que le récepteur muet : passer de l'un à l'autre ne dit pas « résolu ». */
static void recepteur_perdu(conds_t *c, const st_mon_pipe *p)
{
    ge_ds k = {0}, m = {0};
    if (p->unplugged) {
        if (p->last_frame_age_s.has && p->last_frame_age_s.v <= ST_MON_SILENCE_S) return;
        key_id(&m, "chaîne ", p->id, " : récepteur débranché");
        if (p->last_frame_age_s.has) {
            ge_ds_cat(&m, " depuis ");
            ge_ds_fixed(&m, (double)p->last_frame_age_s.v, 0, 0);
            ge_ds_cat(&m, " s");
        }
        ge_ds_cat(&m, ", plus aucune mesure n'est diffusée (câble USB ou alimentation du récepteur)");
    } else {
        key_id(&m, "chaîne ", p->id, " : le récepteur n'envoie plus de mesures depuis ");
        ge_ds_fixed(&m, (double)p->mesure_age_s.v, 0, 0);
        ge_ds_cat(&m, " s (antenne, câble d'antenne ou réglages du récepteur)");
    }
    key_id(&k, "input:", p->id, "");
    push(c, &k, "critical", &m);
}

/* `key` désigne la chaîne `id` : « sujet:id » ou « sujet:id:suite ». */
static bool cle_de(const char *key, const char *id)
{
    const char *s = strchr(key, ':');
    size_t n = strlen(id);
    return s && strncmp(s + 1, id, n) == 0 && (s[1 + n] == 0 || s[1 + n] == ':');
}

/* Tant que la chaîne ne diffuse rien, ses alertes ouvertes le restent, sauf celles d'une sortie coupée
 * par l'utilisateur. */
static void garder_ouvertes(conds_t *c, const st_mon_pipe *p, const st_mon_alerts *active)
{
    for (size_t i = 0; active && i < active->n; i++) {
        const st_mon_alert *a = &active->v[i];
        if (!cle_de(a->key, p->id)) continue;
        bool deja = false;
        for (size_t j = 0; j < c->n && !deja; j++) deja = strcmp(c->v[j].key, a->key) == 0;
        for (size_t j = 0; j < p->n_outputs && !deja; j++) {
            ge_ds k = {0};
            key_id(&k, "output:", p->id, ":");
            st_ds_u(&k, j);
            deja = !k.oom && strcmp(k.s, a->key) == 0 && streq(p->outputs[j].state, "disabled");
            ge_ds_free(&k);
        }
        if (!deja) push_lit(c, a->key, streq(a->level, "critical") ? "critical" : "warning", a->message);
    }
}

bool st_mon_conditions(const st_mon_host *h, const st_mon_pipe *pipes, size_t np, const st_mon_alerts *active,
                       const st_mon_cond *extra, size_t nextra, st_mon_cond **out, size_t *nout)
{
    conds_t c = {0};
    if (h->temp_c.has) {
        float t = h->temp_c.v;
        float lim = was(active, "temp", 4) ? 77.0f : 80.0f;
        ge_ds m = {0};
        if (t >= 85.0f) {
            ge_ds_cat(&m, "processeur à ");
            ge_ds_fixed(&m, (double)t, 0, 0);
            ge_ds_cat(&m, " °C : le Pi va se brider ; aérer le boîtier");
            ge_ds k = {0};
            ge_ds_cat(&k, "temp");
            push(&c, &k, "critical", &m);
        } else if (t >= lim) {
            ge_ds_cat(&m, "processeur à ");
            ge_ds_fixed(&m, (double)t, 0, 0);
            ge_ds_cat(&m, " °C");
            ge_ds k = {0};
            ge_ds_cat(&k, "temp");
            push(&c, &k, "warning", &m);
        }
    }
    for (size_t i = 0; i < h->n_power; i++) {
        const char *p = h->power[i], *level, *msg;
        if (streq(p, "under_voltage")) {
            level = "critical";
            msg = "sous-tension en ce moment : alimentation ou câble insuffisants (5,1 V, 3 A conseillés)";
        } else if (streq(p, "throttled")) {
            level = "warning";
            msg = "processeur bridé en ce moment";
        } else if (streq(p, "freq_capped")) {
            level = "warning";
            msg = "fréquence du processeur plafonnée";
        } else if (streq(p, "soft_temp_limit")) {
            level = "warning";
            msg = "limite de température douce atteinte";
        } else if (streq(p, "under_voltage_occurred")) {
            level = "warning";
            msg = "une sous-tension a eu lieu depuis le démarrage";
        } else {
            continue;
        }
        ge_ds k = {0};
        key_id(&k, "power:", p, "");
        ge_ds m = {0};
        ge_ds_cat(&m, msg);
        push(&c, &k, level, &m);
    }
    if (h->disk_used_pct.has) {
        float d = h->disk_used_pct.v;
        float lim = was(active, "disk", 4) ? 88.0f : 90.0f;
        ge_ds m = {0};
        if (d >= 97.0f) {
            /* Écart voulu (le Rust annonce l'échec des enregistrements et des journaux) : la réserve les protège, et sur un grand
             * disque il peut rester beaucoup de place (st_place.h). */
            ge_ds_cat(&m, "disque rempli à ");
            ge_ds_fixed(&m, (double)d, 0, 0);
            ge_ds_cat(&m, " % : libérez de la place");
            ge_ds k = {0};
            ge_ds_cat(&k, "disk");
            push(&c, &k, "critical", &m);
        } else if (d >= lim) {
            ge_ds_cat(&m, "disque rempli à ");
            ge_ds_fixed(&m, (double)d, 0, 0);
            ge_ds_cat(&m, " %");
            ge_ds k = {0};
            ge_ds_cat(&k, "disk");
            push(&c, &k, "warning", &m);
        }
    }
    if (h->mem_used_pct.has) {
        float m = h->mem_used_pct.v;
        if (m >= (was(active, "mem", 3) ? 88.0f : 92.0f)) {
            ge_ds k = {0}, d = {0};
            ge_ds_cat(&k, "mem");
            ge_ds_cat(&d, "mémoire utilisée à ");
            ge_ds_fixed(&d, (double)m, 0, 0);
            ge_ds_cat(&d, " %");
            push(&c, &k, "warning", &d);
        }
    }
    if (h->cpus > 0 && h->load[1] > 2.0f * (float)h->cpus) {
        ge_ds k = {0}, d = {0};
        ge_ds_cat(&k, "load");
        ge_ds_cat(&d, "charge de ");
        ge_ds_fixed(&d, (double)h->load[1], 0, 1);
        ge_ds_cat(&d, " sur 5 min pour ");
        st_ds_u(&d, h->cpus);
        ge_ds_cat(&d, " processeur(s)");
        push(&c, &k, "warning", &d);
    }
    if (h->has_clock_synced && !h->clock_synced)
        push_lit(&c, "clock", "warning",
                 "horloge du système non synchronisée (NTP) : horodatage des journaux et des fichiers douteux");
    for (size_t i = 0; i < nextra; i++) push_lit(&c, extra[i].key, extra[i].level, extra[i].message);
    for (size_t i = 0; i < np; i++) {
        const st_mon_pipe *p = &pipes[i];
        if (p->suspended || (p->unplugged && !p->connue)) continue;
        if (p->unplugged) {
            recepteur_perdu(&c, p);
            garder_ouvertes(&c, p, active);
            continue;
        }
        if (streq(p->input_state, "maintenance")) {
            ge_ds k = {0}, m = {0};
            key_id(&k, "input:", p->id, "");
            key_id(&m, "chaîne ", p->id, " : récepteur en maintenance (lecture suspendue)");
            push(&c, &k, "warning", &m);
            if (p->connue) garder_ouvertes(&c, p, active);
            continue;
        }
        if (!p->last_frame_age_s.has) {
            ge_ds k = {0}, m = {0};
            key_id(&k, "input:", p->id, "");
            key_id(&m, "chaîne ", p->id, " : aucune donnée reçue du récepteur");
            push(&c, &k, "critical", &m);
        } else if (p->last_frame_age_s.v > 30.0f) {
            ge_ds k = {0}, m = {0};
            key_id(&k, "input:", p->id, "");
            key_id(&m, "chaîne ", p->id, " : récepteur muet depuis ");
            ge_ds_fixed(&m, (double)p->last_frame_age_s.v, 0, 0);
            ge_ds_cat(&m, " s");
            push(&c, &k, "critical", &m);
        } else if (st_mon_pipe_muette(p)) {
            recepteur_perdu(&c, p);
        }
        if (p->entree_absente) {
            ge_ds k = {0}, m = {0};
            key_id(&k, "receiver:", p->id, "");
            key_id(&m, "chaîne ", p->id, " : récepteur débranché (");
            ge_ds_cat(&m, p->entree_absente);
            ge_ds_cat(&m, "), une autre entrée assure la diffusion");
            push(&c, &k, "warning", &m);
        }
        if (p->crc_errors_step > 0) {
            ge_ds k = {0}, m = {0};
            key_id(&k, "crc:", p->id, "");
            key_id(&m, "chaîne ", p->id, " : ");
            st_ds_u(&m, p->crc_errors_step);
            ge_ds_cat(&m, " trame(s) corrompue(s) en 10 s (câble, vitesse du port)");
            push(&c, &k, "warning", &m);
        }
        rx_conditions(&c, p, active);
        if (p->has_receiver_offset_m && p->receiver_offset_m > ST_MON_POSITION_OFFSET_M) {
            ge_ds k = {0}, m = {0};
            key_id(&k, "position:", p->id, "");
            key_id(&m, "chaîne ", p->id, " : la position fixe du récepteur est à ");
            ge_ds_fixed(&m, p->receiver_offset_m, 0, 2);
            ge_ds_cat(&m, " m de la position déclarée (récepteur à remettre sur la position de la station, ou "
                          "coordonnée déclarée à vérifier) ; le flux porte la position déclarée");
            push(&c, &k, "warning", &m);
        }
        if (p->has_latency_ms && p->latency_ms > 3000) {
            ge_ds k = {0}, m = {0};
            key_id(&k, "latency:", p->id, "");
            key_id(&m, "chaîne ", p->id, " : latence de ");
            ge_ds_fixed(&m, (double)p->latency_ms / 1000.0, 0, 1);
            ge_ds_cat(&m, " s");
            push(&c, &k, "warning", &m);
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_mon_out *o = &p->outputs[j];
            const char *who = o->name ? o->name : o->label;
            ge_ds k = {0}, m = {0};
            key_id(&k, "output:", p->id, ":");
            st_ds_u(&k, j);
            ge_ds_cat(&m, who);
            const char *level = nullptr;
            if (streq(o->state, "auth_refused")) {
                level = "critical";
                ge_ds_cat(&m, " : mot de passe refusé par le caster");
            } else if (streq(o->state, "not_found")) {
                level = "critical";
                ge_ds_cat(&m, " : point de montage inconnu du caster");
            } else if (streq(o->state, "error") && o->last_error && !strncmp(o->last_error, ST_PLACE_MOTIF, strlen(ST_PLACE_MOTIF))) {
                /* Pause faute de place : une seule alerte, « enregistrements », pour toutes les sorties. */
            } else if (streq(o->state, "error")) {
                level = "critical";
                ge_ds_cat(&m, " : ");
                ge_ds_cat(&m, o->last_error ? o->last_error : "erreur");
            } else if ((streq(o->state, "connecting") || streq(o->state, "waiting_data")) && !k.oom &&
                       was(active, k.s, k.len)) {
                /* Ni l'attente de données ni le début de la tentative ne valent rétablissement de la liaison. */
                for (size_t a = 0; a < active->n; a++) {
                    if (strcmp(active->v[a].key, k.s)) continue;
                    level = streq(active->v[a].level, "critical") ? "critical" : "warning";
                    break;
                }
                ge_ds_cat(&m, streq(o->state, "connecting") ? " : liaison coupée, reconnexion en cours"
                                                            : " : liaison coupée, en attente de données à envoyer");
            } else if (streq(o->state, "retry") || streq(o->state, "conflict")) {
                level = "warning";
                ge_ds_cat(&m, " : liaison coupée, nouvel essai");
                if (o->last_error) {
                    ge_ds_cat(&m, " (");
                    ge_ds_cat(&m, o->last_error);
                    ge_ds_cat(&m, ")");
                }
            }
            if (level) {
                push(&c, &k, level, &m);
            } else {
                ge_ds_free(&k);
                ge_ds_free(&m);
            }
        }
        if (st_mon_pipe_muette(p)) garder_ouvertes(&c, p, active);
    }
    if (c.oom) {
        st_mon_conds_free(c.v, c.n);
        return false;
    }
    *out = c.v;
    *nout = c.n;
    return true;
}

/* ---- Alertes ----------------------------------------------------------------------------- */
void st_mon_alerts_free(st_mon_alerts *a)
{
    if (!a) return;
    for (size_t i = 0; i < a->n; i++) {
        free(a->v[i].key);
        free(a->v[i].level);
        free(a->v[i].message);
    }
    free(a->v);
    *a = (st_mon_alerts){0};
}

/* Jours depuis 1970-01-01 → date grégorienne proleptique (H. Hinnant). */
static void civil(int64_t days, int64_t *y, unsigned *m, unsigned *d)
{
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (unsigned)(doy - (153 * mp + 2) / 5 + 1);
    *m = (unsigned)(mp < 10 ? mp + 3 : mp - 9);
    *y = yoe + era * 400 + (*m <= 2);
}

void st_mon_rfc3339_secs_z(ge_ds *d, int64_t ms)
{
    int64_t secs = ms / 1000;
    if (ms % 1000 < 0) secs--;
    int64_t days = secs / 86400, rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    int64_t y;
    unsigned m, dd;
    civil(days, &y, &m, &dd);
    /* chrono 0.4.45 : NaiveDate de -262143-01-01 à +262142-12-31 ; hors de là, l'instant par défaut. */
    if (y < -262143 || y > 262142) {
        y = 1970;
        m = dd = 1;
        rem = 0;
    }
    if (y >= 0 && y <= 9999)
        st_ds_printf(d, "%04lld", (long long)y);
    else
        st_ds_printf(d, "%+05lld", (long long)y);
    st_ds_printf(d, "-%02u-%02uT%02u:%02u:%02uZ", m, dd, (unsigned)(rem / 3600), (unsigned)(rem / 60 % 60),
                 (unsigned)(rem % 60));
}

static sj *event(const char *at, const char *ev, const char *key, const char *level, const char *msg)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "at_utc", sj_str(at)) && sj_set(o, "event", sj_str(ev)) && sj_set(o, "key", sj_str(key)) &&
        sj_set(o, "level", sj_str(level)) && sj_set(o, "message", sj_str(msg)))
        return o;
    sj_free(o);
    return nullptr;
}

bool st_mon_update_alerts(st_mon_alerts *active, st_mon_cond *conds, size_t n, int64_t now, sj *events)
{
    bool ok = true;
    ge_ds at = {0};
    st_mon_rfc3339_secs_z(&at, now);
    const char *ats = at.s ? at.s : "";
    if (at.oom) ok = false;
    /* retain : les alertes disparues sont résolues. */
    size_t w = 0;
    for (size_t i = 0; i < active->n; i++) {
        st_mon_alert *a = &active->v[i];
        bool keep = false;
        for (size_t j = 0; j < n && !keep; j++) keep = strcmp(conds[j].key, a->key) == 0;
        if (keep) {
            active->v[w++] = *a;
            continue;
        }
        if (ok && !sj_push(events, event(ats, "resolved", a->key, a->level, a->message))) ok = false;
        free(a->key);
        free(a->level);
        free(a->message);
    }
    active->n = w;
    for (size_t j = 0; j < n; j++) {
        st_mon_cond *c = &conds[j];
        st_mon_alert *a = nullptr;
        for (size_t i = 0; i < active->n && !a; i++)
            if (strcmp(active->v[i].key, c->key) == 0) a = &active->v[i];
        if (a) {
            if (strcmp(a->level, c->level) != 0) {
                if (ok && !sj_push(events, event(ats, "changed", c->key, c->level, c->message))) ok = false;
                char *l = st_strdup(c->level);
                if (l) {
                    free(a->level);
                    a->level = l;
                } else {
                    ok = false;
                }
            }
            free(a->message);
            a->message = c->message;
            c->message = nullptr;
            free(c->key);
            c->key = nullptr;
        } else {
            if (ok && !sj_push(events, event(ats, "raised", c->key, c->level, c->message))) ok = false;
            char *l = st_strdup(c->level);
            if (active->n == active->cap) {
                size_t nc = active->cap ? active->cap * 2 : 8;
                st_mon_alert *nv = realloc(active->v, nc * sizeof *nv);
                if (nv) {
                    active->v = nv;
                    active->cap = nc;
                }
            }
            if (!l || active->n == active->cap) {
                free(l);
                ok = false;
                free(c->key);
                free(c->message);
            } else {
                active->v[active->n++] = (st_mon_alert){c->key, l, c->message, now};
            }
            c->key = c->message = nullptr;
        }
    }
    free(conds);
    ge_ds_free(&at);
    return ok;
}

/* ---- JSON -------------------------------------------------------------------------------- */
static sj *take(sj **x)
{
    sj *v = *x;
    *x = nullptr;
    return v;
}
static sj *jf32(st_of32 v) { return v.has ? sj_f64((double)v.v) : sj_null(); }
static sj *jstr(const char *s) { return s ? sj_str(s) : sj_null(); }

static const char *ant_name(ge_antenna_state a)
{
    switch (a) {
    case GE_ANT_OK:
        return "ok";
    case GE_ANT_SHORT:
        return "short";
    case GE_ANT_OPEN:
        return "open";
    case GE_ANT_NO_CURRENT:
        return "no_current";
    default:
        return "unknown";
    }
}

sj *st_mon_host_json(const st_mon_host *h)
{
    sj *o = sj_obj(), *net = sj_arr(), *power = sj_arr(), *load = sj_arr();
    bool ok = o && net && power && load;
    for (size_t i = 0; ok && i < 3; i++) ok = sj_push(load, sj_f64((double)h->load[i]));
    for (size_t i = 0; ok && i < h->n_net; i++) {
        const st_mon_netif *x = &h->net[i];
        sj *e = sj_obj();
        ok = e && sj_set(e, "name", sj_str(x->name)) && sj_set(e, "rx_bps", sj_f64((double)x->rx_bps)) &&
             sj_set(e, "tx_bps", sj_f64((double)x->tx_bps)) && sj_set(e, "rx_bytes", sj_u64(x->rx_bytes)) &&
             sj_set(e, "tx_bytes", sj_u64(x->tx_bytes));
        if (!ok || !sj_push(net, e)) {
            if (ok) e = nullptr;
            sj_free(e);
            ok = false;
        }
    }
    for (size_t i = 0; ok && i < h->n_power; i++) ok = sj_push(power, sj_str(h->power[i]));
    if (ok)
        ok = sj_set(o, "hostname", sj_str(h->hostname)) && sj_set(o, "model", sj_str(h->model)) &&
             sj_set(o, "kernel", sj_str(h->kernel)) && sj_set(o, "cpus", sj_u64(h->cpus)) &&
             sj_set(o, "cpu_pct", jf32(h->cpu_pct)) && sj_set(o, "load", take(&load)) &&
             sj_set(o, "cpu_freq_mhz", jf32(h->cpu_freq_mhz)) &&
             sj_set(o, "temp_c", jf32(h->temp_c)) && sj_set(o, "mem_total_mb", jf32(h->mem_total_mb)) &&
             sj_set(o, "mem_used_pct", jf32(h->mem_used_pct)) && sj_set(o, "swap_used_pct", jf32(h->swap_used_pct)) &&
             sj_set(o, "disk_path", sj_str(h->disk_path)) && sj_set(o, "disk_total_gb", jf32(h->disk_total_gb)) &&
             sj_set(o, "disk_used_pct", jf32(h->disk_used_pct)) &&
             sj_set(o, "uptime_s", h->has_uptime_s ? sj_u64(h->uptime_s) : sj_null()) && sj_set(o, "net", take(&net)) &&
             sj_set(o, "throttled", h->has_throttled ? sj_u64(h->throttled) : sj_null()) &&
             sj_set(o, "power", take(&power)) && sj_set(o, "power_measured", sj_bool(h->power_measured)) &&
             sj_set(o, "clock_synced", h->has_clock_synced ? sj_bool(h->clock_synced) : sj_null()) &&
             sj_set(o, "station_rss_mb", jf32(h->station_rss_mb));
    sj_free(load);
    sj_free(net);
    sj_free(power);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

static sj *rx_json(const ge_rx_health *h)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "antenna", sj_str(ant_name(h->antenna))) &&
        sj_set(o, "temperature_c", h->has_temperature ? sj_f64(h->temperature_c) : sj_null()) &&
        sj_set(o, "cpu_load_pct", h->has_cpu_load ? sj_u64(h->cpu_load_pct) : sj_null()) &&
        sj_set(o, "cpu_overload", sj_bool(h->cpu_overload)) &&
        sj_set(o, "jamming", h->has_jamming ? sj_u64(h->jamming) : sj_null()) &&
        sj_set(o, "uptime_s", h->has_uptime ? sj_u64(h->uptime_s) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

sj *st_mon_pipe_json(const st_mon_pipe *p)
{
    sj *o = sj_obj(), *outs = sj_arr();
    bool ok = o && outs;
    for (size_t j = 0; ok && j < p->n_outputs; j++) {
        const st_mon_out *x = &p->outputs[j];
        sj *e = sj_obj();
        ok = e && sj_set(e, "kind", sj_str(x->kind)) && sj_set(e, "label", sj_str(x->label)) &&
             sj_set(e, "name", jstr(x->name)) && sj_set(e, "state", sj_str(x->state)) &&
             sj_set(e, "bps", sj_f64((double)x->bps)) && sj_set(e, "bytes", sj_u64(x->bytes)) &&
             sj_set(e, "reconnects_step", sj_u64(x->reconnects_step)) &&
             sj_set(e, "connected_for_s", jf32(x->connected_for_s)) && sj_set(e, "last_error", jstr(x->last_error));
        if (ok)
            ok = sj_push(outs, e);
        else
            sj_free(e);
    }
    if (ok)
        ok = sj_set(o, "id", sj_str(p->id)) && sj_set(o, "suspended", sj_bool(p->suspended)) &&
             sj_set(o, "unplugged", sj_bool(p->unplugged)) &&
             sj_set(o, "active_input", p->has_active_input ? sj_u64(p->active_input) : sj_null()) &&
             sj_set(o, "input_label", jstr(p->input_label)) && sj_set(o, "input_state", jstr(p->input_state)) &&
             sj_set(o, "in_bps", sj_f64((double)p->in_bps)) && sj_set(o, "in_fps", sj_f64((double)p->in_fps)) &&
             sj_set(o, "last_frame_age_s", jf32(p->last_frame_age_s)) &&
             sj_set(o, "crc_errors_step", sj_u64(p->crc_errors_step)) &&
             sj_set(o, "satellites", sj_u64(p->satellites)) &&
             sj_set(o, "latency_ms", p->has_latency_ms ? sj_i64(p->latency_ms) : sj_null()) &&
             sj_set(o, "receiver_offset_m", p->has_receiver_offset_m ? sj_f64(p->receiver_offset_m) : sj_null()) &&
             sj_set(o, "rx_health", p->has_rx_health ? rx_json(&p->rx_health) : sj_null()) &&
             sj_set(o, "antenna_seen_ok", sj_bool(p->antenna_seen_ok)) && sj_set(o, "outputs", take(&outs));
    sj_free(outs);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_mon_alerts_json(const st_mon_alerts *a)
{
    sj *arr = sj_arr();
    for (size_t i = 0; arr && i < a->n; i++) {
        sj *e = sj_obj();
        if (!e || !sj_set(e, "key", sj_str(a->v[i].key)) || !sj_set(e, "level", sj_str(a->v[i].level)) ||
            !sj_set(e, "message", sj_str(a->v[i].message)) || !sj_set(e, "since_ms", sj_i64(a->v[i].since_ms)) ||
            !sj_push(arr, e)) {
            sj_free(arr);
            return nullptr;
        }
    }
    return arr;
}

/* ---- Historique -------------------------------------------------------------------------- */
/* Moyenne de valeurs f32 présentes (somme f32 depuis −0, comme `Sum for f32`). */
typedef struct {
    float sum;
    size_t n;
} avg_t;
static void avg_add(avg_t *a, bool has, float v)
{
    if (!has) return;
    a->sum = a->sum + v;
    a->n++;
}
static sj *avg_round(const avg_t *a, float d)
{
    if (!a->n) return sj_null();
    float x = a->sum / (float)a->n;
    return sj_f64((double)(roundf(x * d) / d));
}

/* `push_to(&mut v[k], x)`. */
static bool push_key(sj *o, const char *k, sj *x)
{
    sj *a = sj_get_mut(o, k);
    if (!a) {
        sj_free(x);
        return false;
    }
    return sj_push(a, x);
}

sj *st_mon_history_of(const st_mon_sample *const *pts, size_t n, const st_mon_layout *layout, size_t nl,
                      size_t max_points)
{
    if (max_points < 10) max_points = 10;
    size_t chunk = n / max_points + (n % max_points != 0);
    if (chunk < 1) chunk = 1;
    sj *root = sj_obj();
    const char *cols[7] = {"cpu", "temp", "mem", "disk", "load1", "rx_bps", "tx_bps"};
    sj *t = sj_arr(), *cv[7];
    bool ok = root && t;
    for (size_t i = 0; i < 7; i++) {
        cv[i] = sj_arr();
        ok = ok && cv[i];
    }
    sj *pipes = sj_arr();
    ok = ok && pipes;
    for (size_t k = 0; ok && k < nl; k++) {
        sj *pv = sj_obj(), *outs = sj_arr();
        ok = pv && outs && sj_set(pv, "id", sj_str(layout[k].id)) && sj_set(pv, "in_bps", sj_arr()) &&
             sj_set(pv, "sats", sj_arr()) && sj_set(pv, "latency_ms", sj_arr());
        for (size_t j = 0; ok && j < layout[k].n_outs; j++) {
            sj *e = sj_obj();
            ok = e && sj_set(e, "label", sj_str(layout[k].outs[j])) && sj_set(e, "bps", sj_arr()) &&
                 sj_set(e, "ok", sj_arr());
            if (ok)
                ok = sj_push(outs, e);
            else
                sj_free(e);
        }
        if (ok) ok = sj_set(pv, "outputs", take(&outs));
        sj_free(outs);
        if (ok)
            ok = sj_push(pipes, pv);
        else
            sj_free(pv);
    }
    for (size_t a = 0; ok && a < n; a += chunk) {
        size_t len = n - a < chunk ? n - a : chunk;
        const st_mon_sample *const *c = pts + a;
        ok = sj_push(t, sj_i64(c[len / 2]->t));
        avg_t av[7];
        for (size_t i = 0; i < 7; i++) av[i] = (avg_t){-0.0f, 0};
        for (size_t i = 0; i < len; i++) {
            avg_add(&av[0], c[i]->cpu.has, c[i]->cpu.v);
            avg_add(&av[1], c[i]->temp.has, c[i]->temp.v);
            avg_add(&av[2], c[i]->mem.has, c[i]->mem.v);
            avg_add(&av[3], c[i]->disk.has, c[i]->disk.v);
            avg_add(&av[4], true, c[i]->load1);
            avg_add(&av[5], true, c[i]->rx_bps);
            avg_add(&av[6], true, c[i]->tx_bps);
        }
        static const float D[7] = {10.0f, 10.0f, 10.0f, 10.0f, 100.0f, 1.0f, 1.0f};
        for (size_t i = 0; ok && i < 7; i++) ok = sj_push(cv[i], avg_round(&av[i], D[i]));
        for (size_t k = 0; ok && k < nl; k++) {
            sj *pv = (sj *)sj_at(pipes, k);
            avg_t ib = {-0.0f, 0}, sa = {-0.0f, 0}, la = {-0.0f, 0};
            size_t nps = 0;
            for (size_t i = 0; i < len; i++) {
                if (k >= c[i]->n_pipes) continue;
                const st_mon_pipe_sample *p = &c[i]->pipes[k];
                nps++;
                avg_add(&ib, true, p->in_bps);
                avg_add(&sa, true, (float)p->sats);
                avg_add(&la, p->has_latency_ms, (float)p->latency_ms);
            }
            ok = push_key(pv, "in_bps", avg_round(&ib, 1.0f)) && push_key(pv, "sats", avg_round(&sa, 10.0f)) &&
                 push_key(pv, "latency_ms", avg_round(&la, 1.0f));
            sj *outs = sj_get_mut(pv, "outputs");
            size_t n_out = sj_len(outs);
            for (size_t j = 0; ok && j < n_out; j++) {
                avg_t b = {-0.0f, 0};
                bool all = nps > 0;
                for (size_t i = 0; i < len; i++) {
                    if (k >= c[i]->n_pipes) continue;
                    const st_mon_pipe_sample *p = &c[i]->pipes[k];
                    avg_add(&b, j < p->n_out_bps, j < p->n_out_bps ? p->out_bps[j] : 0.0f);
                    if (!(j < p->n_out_ok && p->out_ok[j])) all = false;
                }
                sj *o = (sj *)sj_at(outs, j);
                ok = push_key(o, "bps", avg_round(&b, 1.0f)) && push_key(o, "ok", sj_bool(all));
            }
        }
    }
    if (ok) {
        uint64_t step = (uint64_t)ST_MON_STEP_S * (uint64_t)chunk;
        ok = sj_set(root, "step_s", sj_u64(step)) && sj_set(root, "t", take(&t));
        for (size_t i = 0; i < 7; i++)
            if (ok) ok = sj_set(root, cols[i], take(&cv[i]));
        if (ok) ok = sj_set(root, "pipelines", take(&pipes));
    }
    sj_free(t);
    for (size_t i = 0; i < 7; i++) sj_free(cv[i]);
    sj_free(pipes);
    if (!ok) {
        sj_free(root);
        return nullptr;
    }
    return root;
}
