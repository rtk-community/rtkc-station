/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Blocage OSNMA en option : voir st_osnma_bloc.h (la copie sortante seulement, jamais le récepteur). */
#include "station/st_osnma_bloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_frame.h"

/* ---- Décision ------------------------------------------------------------------------------------ */
static bool view_fresh(const st_osnma_view *v, int64_t now)
{
    return v && v->seen && now - v->last_ms <= ST_OSNMA_STALE_MS;
}

uint64_t st_osnma_gate_decide(st_osnma_gate *g, uint64_t present, const st_osnma_view *v, const st_osnma_settings *s,
                              int64_t now)
{
    if (!s->actif || !s->bloquer) {
        st_osnma_gate_release_all(g);
        return 0;
    }
    bool fresh = view_fresh(v, now);
    for (unsigned i = 0; i < 64; i++) {
        uint64_t bit = UINT64_C(1) << i;
        if (!(present & bit)) continue;
        bool spoof = fresh && v->has_spoof && (v->spoof_mask & bit);
        bool auth = fresh && v->has_auth && (v->auth_mask & bit);
        bool actif = fresh && v->code == ST_OSNMA_C_ACTIVE && v->has_auth;
        /* Mesure de la durée « vu sans être authentifié » : seulement quand le service OSNMA du récepteur
         * est en marche (sinon rien n'est dit sur ce satellite), refaite après un long silence. */
        if (!actif || auth) g->unauth_since[i] = 0;
        else if (g->unauth_since[i] == 0 || now - g->last_seen[i] > ST_OSNMA_GATE_FORGET_MS) g->unauth_since[i] = now;
        g->last_seen[i] = now;
        bool want = spoof || (actif && !auth && g->unauth_since[i] > 0 &&
                              now - g->unauth_since[i] >= (int64_t)s->delai_s * 1000);
        if (want) {
            g->clear_since[i] = 0;
            if (!(g->blocked & bit)) {
                g->blocked |= bit;
                g->ev_on |= bit;
                g->ev_off &= ~bit;
            }
        } else if (g->blocked & bit) {
            if (g->clear_since[i] == 0) g->clear_since[i] = now;
            if (now - g->clear_since[i] >= ST_OSNMA_GATE_HOLD_MS) {
                g->blocked &= ~bit;
                g->ev_off |= bit;
                g->ev_on &= ~bit;
                g->clear_since[i] = 0;
            }
        }
    }
    return g->blocked & present;
}

void st_osnma_gate_release_all(st_osnma_gate *g)
{
    if (g->blocked) {
        g->ev_off |= g->blocked;
        g->ev_on &= ~g->blocked;
        g->blocked = 0;
    }
    memset(g->clear_since, 0, sizeof g->clear_since);
    memset(g->unauth_since, 0, sizeof g->unauth_since);
}

void st_osnma_gate_events(st_osnma_gate *g, uint64_t *on, uint64_t *off)
{
    *on = g->ev_on;
    *off = g->ev_off;
    g->ev_on = g->ev_off = 0;
}

void st_osnma_sats_text(uint64_t mask, char *buf, size_t cap)
{
    size_t l = 0;
    if (cap) buf[0] = 0;
    for (unsigned i = 0; i < 64 && l + 5 < cap; i++)
        if (mask >> i & 1) l += (size_t)snprintf(buf + l, cap - l, "%sE%02u", l ? " " : "", i + 1);
}

/* ---- Message MSM Galileo ------------------------------------------------------------------------- */
#define HDR_BITS 73u   /* numéro, station, époque, drapeau, IODS, réservé, horloge, lissage */
#define SAT_BITS 64u
#define SIG_BITS 32u
#define FIXED_BITS (HDR_BITS + SAT_BITS + SIG_BITS)

typedef struct {
    unsigned n_sat_w, n_cell_w;
    unsigned sat_w[4], cell_w[6];
} msm_shape;

/* Largeurs des champs (RTCM 10403.3) : par satellite, puis par cellule, dans l'ordre des tableaux. */
static bool shape_of(unsigned level, msm_shape *m)
{
    static const msm_shape T[8] = {
        [1] = {1, 1, {10}, {15}},
        [2] = {1, 3, {10}, {22, 4, 1}},
        [3] = {1, 4, {10}, {15, 22, 4, 1}},
        [4] = {2, 5, {8, 10}, {15, 22, 4, 1, 6}},
        [5] = {4, 6, {8, 4, 10, 14}, {15, 22, 4, 1, 6, 15}},
        [6] = {2, 5, {8, 10}, {20, 24, 10, 1, 10}},
        [7] = {4, 6, {8, 4, 10, 14}, {20, 24, 10, 1, 10, 15}},
    };
    if (level < 1 || level > 7) return false;
    *m = T[level];
    return true;
}

typedef struct {
    msm_shape sh;
    uint64_t satmask;  /* bit 63 : satellite 1 */
    uint32_t sigmask;  /* bit 31 : signal 1 */
    unsigned nsat, nsig, ncell;
    uint64_t present;  /* bit i : satellite i+1 */
    uint64_t cellmask; /* rangée-colonne : bit (nsat*nsig - 1 - k) pour la cellule k */
    size_t pbits;
} msm_view;

static unsigned pop64(uint64_t x)
{
    unsigned n = 0;
    for (; x; x &= x - 1) n++;
    return n;
}

/* Lit l'en-tête et vérifie que la longueur correspond (au bourrage de fin d'octet près). */
static bool msm_parse(const uint8_t *payload, size_t len, unsigned level, msm_view *m)
{
    if (!shape_of(level, &m->sh)) return false;
    m->pbits = len * 8;
    if (m->pbits < FIXED_BITS) return false;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    uint64_t sm, sg;
    if (!gc_br_skip(&r, HDR_BITS) || !gc_br_u(&r, 64, &sm) || !gc_br_u(&r, 32, &sg)) return false;
    m->satmask = sm;
    m->sigmask = (uint32_t)sg;
    m->nsat = pop64(sm);
    m->nsig = pop64(sg);
    if (!m->nsat || !m->nsig || m->nsat * m->nsig > 64) return false;
    uint64_t cm = 0;
    unsigned nc = m->nsat * m->nsig;
    for (unsigned k = 0; k < nc; k++) {
        bool b;
        if (!gc_br_bool(&r, &b)) return false;
        cm = cm << 1 | (b ? 1u : 0u);
    }
    m->cellmask = cm;
    m->ncell = pop64(cm);
    size_t satw = 0, cellw = 0;
    for (unsigned i = 0; i < m->sh.n_sat_w; i++) satw += m->sh.sat_w[i];
    for (unsigned i = 0; i < m->sh.n_cell_w; i++) cellw += m->sh.cell_w[i];
    size_t need = FIXED_BITS + nc + (size_t)m->nsat * satw + (size_t)m->ncell * cellw;
    if (need > m->pbits || m->pbits - need >= 8) return false;
    m->present = 0;
    for (unsigned k = 0; k < 64; k++)
        if (sm >> (63 - k) & 1) m->present |= UINT64_C(1) << k;
    return true;
}

static bool copy_bits(gc_bitreader *r, gc_bitwriter *w, size_t n)
{
    while (n) {
        size_t k = n > 32 ? 32 : n;
        uint64_t v;
        if (!gc_br_u(r, k, &v)) return false;
        gc_bw_u(w, v, k);
        n -= k;
    }
    return true;
}

/* Réécrit le message sans les satellites de `drop` (masque bit i : satellite i+1) ; *out : trame
 * complète (possédée). Faux : mémoire ou incohérence. */
static bool msm_rewrite(const uint8_t *payload, size_t len, const msm_view *m, uint64_t drop, uint8_t **out, size_t *outn)
{
    uint8_t buf[GC_MAX_PAYLOAD + 8];
    gc_bitwriter w;
    gc_bw_init(&w, buf, sizeof buf);
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    if (!copy_bits(&r, &w, HDR_BITS) || !gc_br_skip(&r, SAT_BITS + SIG_BITS)) return false;
    /* satellites présents dans l'ordre, et lesquels restent */
    bool keep[64];
    unsigned ns = 0;
    uint64_t newmask = 0;
    for (unsigned k = 0; k < 64; k++) {
        if (!(m->satmask >> (63 - k) & 1)) continue;
        keep[ns] = !(drop >> k & 1);
        if (keep[ns]) newmask |= UINT64_C(1) << (63 - k);
        ns++;
    }
    gc_bw_u(&w, newmask, 64);
    gc_bw_u(&w, m->sigmask, 32);
    /* masque des cellules : seules les rangées gardées */
    for (unsigned i = 0; i < ns; i++)
        for (unsigned j = 0; j < m->nsig; j++) {
            bool b;
            if (!gc_br_bool(&r, &b)) return false;
            if (keep[i]) gc_bw_bool(&w, b);
        }
    /* tableaux par satellite, champ par champ */
    for (unsigned f = 0; f < m->sh.n_sat_w; f++)
        for (unsigned i = 0; i < ns; i++) {
            if (keep[i]) {
                if (!copy_bits(&r, &w, m->sh.sat_w[f])) return false;
            } else if (!gc_br_skip(&r, m->sh.sat_w[f])) {
                return false;
            }
        }
    /* tableaux par cellule, champ par champ (cellule : rangée i, colonne j, dans l'ordre du masque) */
    unsigned nc = ns * m->nsig;
    for (unsigned f = 0; f < m->sh.n_cell_w; f++)
        for (unsigned k = 0; k < nc; k++) {
            if (!(m->cellmask >> (nc - 1 - k) & 1)) continue;
            if (keep[k / m->nsig]) {
                if (!copy_bits(&r, &w, m->sh.cell_w[f])) return false;
            } else if (!gc_br_skip(&r, m->sh.cell_w[f])) {
                return false;
            }
        }
    if (w.overflow) return false;
    size_t pn = gc_bw_len_bytes(&w);
    uint8_t *fr = malloc(pn + 6);
    if (!fr) return false;
    size_t fn = 0;
    gc_frame_error fe;
    if (gc_try_encode_frame(buf, pn, fr, pn + 6, &fn, &fe) != GC_OK) {
        free(fr);
        return false;
    }
    *out = fr;
    *outn = fn;
    return true;
}

int st_osnma_gate_frame(st_osnma_gate *g, const uint8_t *f, size_t n, const st_osnma_view *v, const st_osnma_settings *s,
                        int64_t now, uint8_t **out, size_t *outn)
{
    if (!g || !f || n < 6 || f[0] != GC_PREAMBLE) return ST_GATE_PASS;
    size_t len = ((size_t)(f[1] & 0x03) << 8) | f[2];
    if (len < 2 || n != len + 6) return ST_GATE_PASS;
    const uint8_t *payload = f + 3;
    unsigned type = (unsigned)(payload[0] << 4 | payload[1] >> 4);
    if (type < 1091 || type > 1097) return ST_GATE_PASS;
    if (!s->actif || !s->bloquer) {
        if (g->blocked) st_osnma_gate_release_all(g);
        return ST_GATE_PASS;
    }
    msm_view m;
    if (!msm_parse(payload, len, type - 1090, &m)) {
        /* illisible : écarté seulement si un blocage est en cours (sinon rien n'est changé) */
        if (g->blocked) {
            g->dropped_msgs++;
            return ST_GATE_DROPPED;
        }
        return ST_GATE_PASS;
    }
    uint64_t drop = st_osnma_gate_decide(g, m.present, v, s, now);
    if (!drop) return ST_GATE_PASS;
    if ((drop & m.present) == m.present) {
        g->dropped_msgs++;
        g->dropped_sats += pop64(drop);
        return ST_GATE_DROPPED;
    }
    if (!msm_rewrite(payload, len, &m, drop, out, outn)) return ST_GATE_NOMEM;
    g->rewritten_msgs++;
    g->dropped_sats += pop64(drop);
    return ST_GATE_REWRITTEN;
}
