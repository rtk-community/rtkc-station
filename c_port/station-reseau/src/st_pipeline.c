/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/pipeline.rs (Processor) et du Shaper d'output.rs (lot A,
 * tranche 2). Voir st_pipeline.h. */
#include "station/st_pipeline.h"
#ifdef ST_REPLAY_IDS
#include "../../station-chaines/tests/route_ids.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_station.h"
#include "gnss_codec/gc_time.h"

#define NEVER (INT64_MIN / 2)

struct st_processor {
    const st_station_rewrite *rewrite; /* emprunté */
    bool has_ecef;
    double ecef[3];
    uint16_t *drop, *keep;
    size_t nd, nk;
    uint16_t input;
    st_station_id_slot *ids; /* empruntés au routeur */
    size_t n_ids;
    int64_t last_receiver_pos_ms, last_receiver_1033_ms, last_receiver_1230_ms, last_obs_ms;
    int64_t last_inject_pos_ms, last_inject_1033_ms, last_inject_1230_ms;
    bool has_seen;
    uint16_t seen_station_id;
};

static uint16_t *dup16(const uint16_t *v, size_t n)
{
    uint16_t *d = malloc((n + 1) * sizeof *d);
    if (d && n) memcpy(d, v, n * sizeof *d);
    return d;
}

st_processor *st_processor_new(const st_station_rewrite *rewrite, const uint16_t *drop, size_t nd,
                               const uint16_t *keep, size_t nk)
{
    st_processor *p = calloc(1, sizeof *p);
    if (!p) return nullptr;
    p->rewrite = rewrite;
    p->has_ecef = rewrite && st_station_position_ecef(rewrite, p->ecef);
    p->drop = dup16(drop, nd);
    p->keep = dup16(keep, nk);
    p->nd = nd;
    p->nk = nk;
    if (!p->drop || !p->keep) {
        st_processor_free(p);
        return nullptr;
    }
    p->last_receiver_pos_ms = p->last_receiver_1033_ms = p->last_receiver_1230_ms = p->last_obs_ms = NEVER;
    p->last_inject_pos_ms = p->last_inject_1033_ms = p->last_inject_1230_ms = NEVER;
    return p;
}

void st_processor_free(st_processor *p)
{
    if (!p) return;
    free(p->drop);
    free(p->keep);
    free(p);
}

bool st_processor_observations_recent(const st_processor *p, int64_t now) { return now >= p->last_obs_ms && now - p->last_obs_ms <= 3000; }

void st_processor_set_input(st_processor *p, size_t k) { p->input = (uint16_t)(k & 0x0fff); }

void st_processor_share_ids(st_processor *p, st_station_id_slot *slots, size_t count)
{
    p->ids = slots;
    p->n_ids = count;
}

static bool passes(const st_processor *p, uint16_t t) { return st_filter_passes(p->drop, p->nd, p->keep, p->nk, t); }

static bool carries_station_id(uint16_t t)
{
    return (t >= 1001 && t <= 1012) || t == 1033 || (t >= 1071 && t <= 1137) || t == 1230;
}

static void set_station_id(uint8_t *payload, size_t n, uint16_t id)
{
    if (n < 3) return;
    id &= 0x0fff;
    payload[1] = (uint8_t)((payload[1] & 0xf0) | ((id >> 8) & 0x0f));
    payload[2] = (uint8_t)(id & 0xff);
}

static bool station_id_of(const uint8_t *payload, size_t n, uint16_t *id)
{
    if (n < 3) return false;
    *id = (uint16_t)(((payload[1] & 0x0f) << 8) | payload[2]);
    return true;
}

/* Le rang seul ne suffit pas : 8 sur la première entrée et 7 sur la
 * deuxième donneraient tous deux 8. La première attribution reste stable
 * au fil des bascules. Une recherche n'est nécessaire qu'à l'arrivée
 * d'une nouvelle origine ou après un changement de son identifiant.
 * Certains récepteurs annoncent leur position sous un autre numéro que leurs
 * observations : elle ne doit pas libérer celui des observations. */
static uint16_t distinct_id(const st_processor *p, uint16_t preferred, bool obs)
{
    if (!p->ids || p->input >= p->n_ids) return preferred;
#ifdef ST_REPLAY_IDS
    if (route_pass == ROUTE_PREVIOUS) return preferred;
    if (route_pass == ROUTE_MODEL) return model_id(p->ids, p->n_ids, p->input, preferred, obs);
#endif
    st_station_id_slot *own = &p->ids[p->input];
    if (own->used && own->preferred == preferred) {
        own->obs |= obs;
        return own->assigned;
    }
    uint16_t id = preferred;
    for (size_t step = 0; step < p->n_ids; step++) {
        size_t i = 0;
        for (; i < p->n_ids; i++) {
            const st_station_id_slot *v = &p->ids[i];
            if (v != own && v->used && v->assigned == id) break;
        }
        if (i == p->n_ids) break;
        id = (uint16_t)((id + 1u) & 0x0fff);
    }
    if (obs || !own->obs)
        *own = (st_station_id_slot){.preferred = preferred, .assigned = id, .used = true, .obs = obs};
    return id;
}

static bool target_station_id_for(const st_processor *p, bool has_received, uint16_t received, bool obs, uint16_t *out)
{
    if (!p->rewrite && !has_received) return false;
    uint16_t base = p->rewrite ? p->rewrite->station_id : received;
    *out = distinct_id(p, (uint16_t)((base + p->input) & 0x0fff), obs);
    return p->rewrite || p->input > 0 || *out != received;
}

static bool target_station_id(const st_processor *p, uint16_t *out)
{
    return target_station_id_for(p, p->has_seen, p->seen_station_id, true, out);
}

/* ---- Résumé des observations (`update_obs`) ---------------------------------------------- */
void st_proc_status_init(st_proc_status *s) { *s = (st_proc_status){0}; }

static bool epoch_eq(const gc_msm_epoch *a, const gc_msm_epoch *b)
{
    if (a->kind != b->kind) return false;
    if (a->kind == GC_EPOCH_GLONASS) return a->day == b->day && a->tod_ms == b->tod_ms;
    return a->tow == b->tow;
}

static void obs_refresh(st_proc_status *st)
{
    st_obs_store *s = &st->store;
    for (size_t i = 0; i < s->n_pending; i++) {
        const st_pending_epoch *p = &s->pending[i];
        size_t c = 0;
        for (int k = 0; k < 4; k++)
            for (uint64_t v = p->sats[k]; v; v &= v - 1) c++;
        memcpy(s->sat_keys[i], p->code, 4);
        s->sat_entries[i] = (st_count_entry){s->sat_keys[i], c};
        for (size_t b = 0; b < p->n_bands; b++) s->band_lists[i][b] = p->bands[b];
        s->band_entries[i] = (st_bands_entry){s->sat_keys[i], s->band_lists[i], p->n_bands};
    }
    s->n_sats = s->n_bands = s->n_pending;
    st->obs.satellites = s->sat_entries;
    st->obs.n_satellites = s->n_pending;
    st->obs.bands = s->band_entries;
    st->obs.n_bands = s->n_pending;
}

static void update_obs(st_proc_status *st, const gc_msm_header *h, int64_t now)
{
    st_obs_store *s = &st->store;
    const char *code = gc_constellation_code(h->constellation);
    if (!code) code = "?";
    size_t i = 0;
    while (i < s->n_pending && strcmp(s->pending[i].code, code) < 0) i++;
    if (i == s->n_pending || strcmp(s->pending[i].code, code) != 0) {
        if (s->n_pending == 8) return;
        memmove(&s->pending[i + 1], &s->pending[i], (s->n_pending - i) * sizeof s->pending[0]);
        s->pending[i] = (st_pending_epoch){0};
        snprintf(s->pending[i].code, sizeof s->pending[i].code, "%s", code);
        s->n_pending++;
    }
    st_pending_epoch *p = &s->pending[i];
    if (!p->has_epoch || !epoch_eq(&p->epoch, &h->epoch)) {
        p->has_epoch = true;
        p->epoch = h->epoch;
        memset(p->sats, 0, sizeof p->sats);
        p->n_bands = 0;
    }
    for (size_t k = 0; k < h->n_satellites; k++) {
        unsigned v = h->satellites[k];
        p->sats[v / 64] |= 1ull << (v % 64);
    }
    const char *b[32];
    size_t nb = 0;
    if (gc_msm_bands(h, b, &nb) == GC_OK) {
        for (size_t k = 0; k < nb; k++) {
            size_t j = 0;
            while (j < p->n_bands && strcmp(p->bands[j], b[k]) < 0) j++;
            if (j < p->n_bands && strcmp(p->bands[j], b[k]) == 0) continue;
            if (p->n_bands == 32) continue;
            memmove(&p->bands[j + 1], &p->bands[j], (p->n_bands - j) * sizeof p->bands[0]);
            p->bands[j] = b[k];
            p->n_bands++;
        }
    }
    obs_refresh(st);
    int64_t l;
    if (gc_latency_ms(&h->epoch, now, &l) == GC_OK) {
        st->obs.has_latency_ms = true;
        st->obs.latency_ms = l;
    }
    st->obs.has_station_id = true;
    st->obs.station_id = h->station_id;
}

/* ---- 1033 -------------------------------------------------------------------------------- */
static void set_str(gc_rtcm_str *d, const char *s) { gc_rtcm_str_set(d, s ? s : "", s ? strlen(s) : 0); }

static void merge_receiver_info(gc_receiver_info *got, const st_station_rewrite *r)
{
    if (r->antenna) {
        set_str(&got->antenna, r->antenna);
        got->antenna_setup_id = 0;
        set_str(&got->antenna_serial, r->antenna_serial);
    } else if (r->antenna_serial) {
        set_str(&got->antenna_serial, r->antenna_serial);
    }
    if (r->receiver) set_str(&got->receiver, r->receiver);
    if (r->firmware) set_str(&got->firmware, r->firmware);
    if (r->receiver_serial) set_str(&got->receiver_serial, r->receiver_serial);
}

static void receiver_info(const st_station_rewrite *r, uint16_t station_id, gc_receiver_info *i)
{
    *i = (gc_receiver_info){0};
    i->station_id = station_id;
    set_str(&i->antenna, r->antenna);
    set_str(&i->antenna_serial, r->antenna_serial);
    set_str(&i->receiver, r->receiver);
    set_str(&i->firmware, r->firmware);
    set_str(&i->receiver_serial, r->receiver_serial);
}

/* Trame complète d'une charge (encode_frame) dans out (possédée). */
static int frame_of(const uint8_t *payload, size_t n, st_out_frame *out, uint16_t t)
{
    uint8_t *b = malloc(GC_MAX_FRAME);
    if (!b) return -1;
    size_t len = 0;
    if (gc_encode_frame(payload, n, b, GC_MAX_FRAME, &len) != GC_OK) len = 0;
    *out = (st_out_frame){b, len, t};
    return 1;
}

int st_processor_process(st_processor *p, const uint8_t *raw, size_t n, int64_t now, st_proc_status *st,
                         st_out_frame *out)
{
    size_t off, plen;
    gc_frame_payload(raw, n, &off, &plen);
    const uint8_t *payload = raw + off;
    uint16_t t = gc_frame_msg_type(raw, n);
    gc_msm_header h;
    bool obs = gc_decode_msm_header(payload, plen, &h) == GC_OK;
    if (obs) {
        p->last_obs_ms = now;
        p->has_seen = true;
        p->seen_station_id = h.station_id;
        update_obs(st, &h, now);
        uint16_t id;
        if (target_station_id(p, &id)) {
            st->obs.has_station_id = true;
            st->obs.station_id = id;
        }
    }
    if (!passes(p, t)) {
        st->filtered++;
        return 0;
    }
    uint8_t buf[GC_MAX_PAYLOAD + GC_1033_MAX_LEN];
    size_t bn = plen;
    memcpy(buf, payload, plen);
    bool changed = false;
    if (t == 1005 || t == 1006) {
        p->last_receiver_pos_ms = now;
        gc_station_position sp;
        if (p->has_ecef && gc_decode_1005(buf, bn, &sp) == GC_OK) {
            double x = p->ecef[0], y = p->ecef[1], z = p->ecef[2];
            bool has_fix = sqrt(sp.x * sp.x + sp.y * sp.y + sp.z * sp.z) > 1000000.0;
            st->obs.has_receiver_offset_m = has_fix;
            if (has_fix) {
                double dx = sp.x - x, dy = sp.y - y, dz = sp.z - z;
                double d = sqrt(dx * dx + dy * dy + dz * dz);
                st->obs.receiver_offset_m = round(d * 1000.0) / 1000.0;
            }
            sp.x = x;
            sp.y = y;
            sp.z = z;
            if (p->rewrite->has_antenna_height) {
                sp.has_antenna_height = true;
                sp.antenna_height = p->rewrite->antenna_height_m;
            }
            if (gc_encode_1005(&sp, buf, sizeof buf, &bn) != GC_OK) return -1;
            changed = true;
            st->obs.position_source = "declared";
        } else if (!st->obs.position_source || strcmp(st->obs.position_source, "declared") != 0) {
            st->obs.position_source = "receiver";
        }
    }
    if (t == 1230) p->last_receiver_1230_ms = now;
    if (t == 1033) {
        p->last_receiver_1033_ms = now;
        if (p->rewrite && st_station_declares_hardware(p->rewrite)) {
            gc_receiver_info info;
            if (gc_decode_1033(buf, bn, &info) == GC_OK) {
                merge_receiver_info(&info, p->rewrite);
            } else {
                uint16_t sid = 0;
                (void)station_id_of(buf, bn, &sid);
                receiver_info(p->rewrite, sid, &info);
            }
            if (gc_encode_1033(&info, buf, sizeof buf, &bn) != GC_OK) return -1;
            changed = true;
        }
    }
    if (carries_station_id(t)) {
        uint16_t cur = 0, id;
        bool has = station_id_of(buf, bn, &cur);
        /* Les observations d'un récepteur RTCM 3.0 (1001 à 1004, 1009 à 1012) fixent son numéro aussi. */
        obs |= (t >= 1001 && t <= 1004) || (t >= 1009 && t <= 1012);
        if (target_station_id_for(p, has, cur, obs, &id) && (!has || cur != id)) {
            set_station_id(buf, bn, id);
            changed = true;
        }
    }
    if (changed) st->rewritten++;
    uint8_t *o = malloc(n > GC_MAX_FRAME ? n : GC_MAX_FRAME);
    if (!o) return -1;
    size_t on = 0;
    gc_frame_error fe;
    if (!changed || gc_try_encode_frame(buf, bn, o, GC_MAX_FRAME, &on, &fe) != GC_OK) {
        /* réécriture trop longue pour une trame : la trame d'origine passe telle quelle */
        memcpy(o, raw, n);
        on = n;
    }
    *out = (st_out_frame){o, on, t};
    return 1;
}

size_t st_processor_tick(st_processor *p, int64_t now, st_proc_status *st, st_out_frame out[3])
{
    const st_station_rewrite *r = p->rewrite;
    if (!r || !st_processor_observations_recent(p, now)) return 0;
    /* Après un recul, attendre une observation de la nouvelle période, puis
     * ne pas garder des dates futures qui bloqueraient le prochain envoi. */
    if (p->last_inject_pos_ms > now) p->last_inject_pos_ms = NEVER;
    if (p->last_inject_1033_ms > now) p->last_inject_1033_ms = NEVER;
    if (p->last_inject_1230_ms > now) p->last_inject_1230_ms = NEVER;
    if (p->last_receiver_pos_ms > now) p->last_receiver_pos_ms = NEVER;
    if (p->last_receiver_1033_ms > now) p->last_receiver_1033_ms = NEVER;
    if (p->last_receiver_1230_ms > now) p->last_receiver_1230_ms = NEVER;
    uint64_t every = r->inject_every_s ? r->inject_every_s : 1;
    int64_t period = (int64_t)(every * 1000u), quiet = period * 3 / 2;
    uint16_t id;
    if (!target_station_id(p, &id)) id = r->station_id;
    uint16_t pos_type = r->has_antenna_height ? 1006 : 1005;
    size_t k = 0;
    uint8_t buf[GC_1033_MAX_LEN + GC_1005_MAX_LEN];
    size_t bn;
    if (p->has_ecef && passes(p, pos_type) && now - p->last_receiver_pos_ms > quiet &&
        now - p->last_inject_pos_ms >= period) {
        gc_station_position sp = {.msg_type = pos_type, .station_id = id, .itrf_year = 0, .gps = true,
                                  .glonass = true, .galileo = true, .x = p->ecef[0], .y = p->ecef[1],
                                  .z = p->ecef[2], .has_antenna_height = r->has_antenna_height,
                                  .antenna_height = r->has_antenna_height ? r->antenna_height_m : 0.0};
        if (gc_encode_1005(&sp, buf, sizeof buf, &bn) == GC_OK && frame_of(buf, bn, &out[k], pos_type) == 1) {
            p->last_inject_pos_ms = now;
            st->obs.position_source = "injected";
            k++;
        }
    }
    if (st_station_declares_hardware(r) && passes(p, 1033) && now - p->last_receiver_1033_ms > quiet &&
        now - p->last_inject_1033_ms >= period) {
        gc_receiver_info info;
        receiver_info(r, id, &info);
        p->last_inject_1033_ms = now;
        if (gc_encode_1033(&info, buf, sizeof buf, &bn) == GC_OK && frame_of(buf, bn, &out[k], 1033) == 1) k++;
    }
    if (r->glonass_aligned && passes(p, 1230) && now - p->last_receiver_1230_ms > quiet &&
        now - p->last_inject_1230_ms >= period) {
        p->last_inject_1230_ms = now;
        gc_glonass_bias b = {.station_id = id, .aligned = true};
        if (gc_encode_1230(&b, buf, sizeof buf, &bn) == GC_OK && frame_of(buf, bn, &out[k], 1230) == 1) k++;
    }
    st->injected += k;
    return k;
}

/* ---- Shaper ------------------------------------------------------------------------------ */
static void set_pco(st_shaper *s, const st_station_rewrite *station)
{
    s->has_pco = station && station->has_pco;
    if (s->has_pco)
        for (int i = 0; i < 3; i++) s->pco_l1_neu_m[i] = station->antenna_pco_l1_neu_mm[i] / 1000.0;
}

bool st_shaper_init(st_shaper *s, const uint16_t *drop, size_t nd, const uint16_t *keep, size_t nk, bool null_antenna,
                    const st_station_rewrite *station)
{
    *s = (st_shaper){0};
    s->drop = dup16(drop, nd);
    s->keep = dup16(keep, nk);
    s->nd = nd;
    s->nk = nk;
    s->null_antenna = null_antenna;
    set_pco(s, station);
    if (!s->drop || !s->keep) {
        st_shaper_free(s);
        return false;
    }
    return true;
}

void st_shaper_free(st_shaper *s)
{
    if (!s) return;
    free(s->drop);
    free(s->keep);
    *s = (st_shaper){0};
}

static int copy(const uint8_t *f, size_t n, uint8_t **out, size_t *on)
{
    *out = malloc(n ? n : 1);
    if (!*out) return -1;
    if (n) memcpy(*out, f, n);
    *on = n;
    return 1;
}

static void enu_to_ecef_delta(const double p[3], const double enu[3], double d[3])
{
    gc_llh g = gc_ecef_to_llh((gc_ecef){p[0], p[1], p[2]});
    const double pi = 3.14159265358979323846; /* f64::consts::PI */
    double lat = g.lat * (pi / 180.0), lon = g.lon * (pi / 180.0);
    double sl = sin(lat), cl = cos(lat), so = sin(lon), co = cos(lon);
    double e = enu[0], n = enu[1], u = enu[2];
    d[0] = -so * e - sl * co * n + cl * co * u;
    d[1] = co * e - sl * so * n + cl * so * u;
    d[2] = cl * n + sl * u;
}

int st_shaper_from(const st_shaper *s, const st_station_rewrite *source, const uint8_t *f, size_t n,
                   uint8_t **out, size_t *on)
{
    if (!source || !s->null_antenna) return st_shaper_apply(s, f, n, out, on);
    /* L'abonné peut encore vider sa file après une bascule. Ne jamais modifier
     * le filtre ni l'antenne du principal à partir d'une trame de secours. */
    st_shaper local = *s;
    set_pco(&local, source);
    return st_shaper_apply(&local, f, n, out, on);
}

int st_shaper_apply(const st_shaper *s, const uint8_t *f, size_t n, uint8_t **out, size_t *on)
{
    if (n < 8) return copy(f, n, out, on);
    size_t len = ((size_t)(f[1] & 0x03) << 8) | f[2];
    if (n < len + 6) return copy(f, n, out, on);
    const uint8_t *payload = f + 3;
    uint16_t t = len < 2 ? 0 : (uint16_t)((payload[0] << 4) | (payload[1] >> 4));
    for (size_t i = 0; i < s->nd; i++)
        if (s->drop[i] == t) return 0;
    if (s->nk) {
        bool k = false;
        for (size_t i = 0; i < s->nk; i++) k = k || s->keep[i] == t;
        if (!k) return 0;
    }
    if (!s->null_antenna) return copy(f, n, out, on);
    uint8_t buf[GC_1033_MAX_LEN + GC_1005_MAX_LEN + 32];
    size_t bn = 0;
    if (t == 1005 || t == 1006) {
        gc_station_position p;
        if (gc_decode_1005(payload, len, &p) != GC_OK) return 0;
        if (s->has_pco) {
            double pos[3] = {p.x, p.y, p.z}, enu[3] = {s->pco_l1_neu_m[1], s->pco_l1_neu_m[0], s->pco_l1_neu_m[2]}, d[3];
            enu_to_ecef_delta(pos, enu, d);
            p.x += d[0];
            p.y += d[1];
            p.z += d[2];
        }
        if (p.has_antenna_height) p.antenna_height = 0.0;
        if (gc_encode_1005(&p, buf, sizeof buf, &bn) != GC_OK) return -1;
    } else if (t == 1033) {
        gc_receiver_info i;
        if (gc_decode_1033(payload, len, &i) != GC_OK) return 0;
        set_str(&i.antenna, "ADVNULLANTENNA");
        set_str(&i.antenna_serial, "");
        i.antenna_setup_id = 0;
        if (gc_encode_1033(&i, buf, sizeof buf, &bn) != GC_OK) return -1;
    } else if (t == 1007 || t == 1008) {
        uint16_t sid = 0;
        (void)station_id_of(payload, len, &sid);
        static const char NA[] = "ADVNULLANTENNA";
        buf[0] = (uint8_t)(t >> 4);
        buf[1] = (uint8_t)(((t & 0x0f) << 4) | ((sid >> 8) & 0x0f));
        buf[2] = (uint8_t)(sid & 0xff);
        buf[3] = (uint8_t)(sizeof NA - 1);
        memcpy(buf + 4, NA, sizeof NA - 1);
        bn = 4 + sizeof NA - 1;
        buf[bn++] = 0;
        if (t == 1008) buf[bn++] = 0;
    } else {
        return copy(f, n, out, on);
    }
    st_out_frame o;
    if (frame_of(buf, bn, &o, t) != 1) return -1;
    *out = o.frame;
    *on = o.len;
    return 1;
}
