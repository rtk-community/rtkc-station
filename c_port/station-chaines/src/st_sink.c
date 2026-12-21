/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* `Sink` d'input.rs : tramage RTCM et conversion des données brutes (lot A, tranche 2). Voir
 * st_route.h. */
#include "station/st_route.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_time.h"
#include "station/st_hub_run.h"
#include "../../station/src/st_util.h"

void st_sink_init(st_sink *s, uint64_t connection)
{
    gc_framer_init(&s->framer);
    ge_ubx_converter_new(&s->ubx, 0);
    ge_sbf_converter_new(&s->sbf, 0);
    ge_msm7_encoder_init(&s->msm7);
    s->native_obs_ms = s->native_eph_ms = s->rebroadcast_ms = INT64_MIN / 2;
    s->connection = connection;
    s->osnma = (st_osnma_tap){0};
}

void st_sink_free(st_sink *s)
{
    gc_framer_free(&s->framer);
    ge_ubx_converter_free(&s->ubx);
    ge_sbf_converter_free(&s->sbf);
    ge_msm7_encoder_free(&s->msm7);
    st_osnma_tap_free(&s->osnma);
}

static bool is_obs(uint16_t t) { return (t >= 1071 && t <= 1137) || (t >= 1001 && t <= 1004) || (t >= 1009 && t <= 1012); }
static bool is_eph(uint16_t t) { return t == 1019 || t == 1020 || t == 1041 || t == 1042 || t == 1044 || t == 1045 || t == 1046; }

/* `rtcm(payload)` : trame, ou message journalisé et écarté. */
static bool push_rtcm(st_frames *v, const uint8_t *p, size_t n)
{
    uint8_t *f = malloc(GC_MAX_FRAME);
    if (!f) return false;
    size_t fl = 0;
    gc_frame_error fe;
    if (gc_try_encode_frame(p, n, f, GC_MAX_FRAME, &fl, &fe) != GC_OK) {
        free(f);
        ge_ds m = {0};
        st_ds_printf(&m, "message %u écarté : charge RTCM3 de %zu octets (1 023 au plus)", (unsigned)gc_msg_type(p, n), n);
        fprintf(stderr, "WARN %s\n", m.s ? m.s : "");
        st_hub_report("warning", "station_core::input", m.s ? m.s : "");
        ge_ds_free(&m);
        return true;
    }
    return st_frames_push_own(v, f, fl);
}

static bool push_eph(st_frames *v, const ge_ephemeris *e)
{
    uint8_t p[GE_RTCM_MAX_PAYLOAD];
    size_t n = 0;
    int r = e->glonass ? ge_eph_to_rtcm_glonass(&e->g, p, sizeof p, &n) : ge_eph_to_rtcm(&e->k, p, sizeof p, &n);
    if (r != GC_OK) return true;
    return push_rtcm(v, p, n);
}

/* Ordre de `Vec<u8>` : octets, puis longueur. */
static int frame_cmp(const void *a, const void *b)
{
    const st_frame *x = a, *y = b;
    size_t n = x->n < y->n ? x->n : y->n;
    int c = n ? memcmp(x->p, y->p, n) : 0;
    if (c) return c;
    return (x->n > y->n) - (x->n < y->n);
}

/* `convert_raw(data, native)`. */
static bool convert(st_sink *s, const uint8_t *data, size_t n, const st_frames *native, int64_t now, st_frames *v,
                    bool *ubx, bool *sbf)
{
    for (size_t i = 0; i < native->n; i++) {
        uint16_t t = gc_frame_msg_type(native->v[i].p, native->v[i].n);
        if (is_obs(t)) s->native_obs_ms = now;
        if (is_eph(t)) s->native_eph_ms = now;
    }
    s->ubx.has_time_hint = true;
    s->ubx.time_hint = ge_epoch_from_unix_utc((double)now / 1000.0, nullptr);
    ge_rx_output out = {0}, fs = {0};
    bool ok = ge_ubx_converter_push(&s->ubx, data, n, &out) >= 0;
    ok = ge_sbf_converter_push(&s->sbf, data, n, &fs) >= 0 && ok;
    *ubx = out.n_epochs > 0;
    *sbf = fs.n_epochs > 0;
    /* `extend` : les époques du SBF passent à `out` (copie superficielle, déplacée). */
    size_t moved = 0;
    for (; ok && moved < fs.n_epochs; moved++) ok = ge_rx_output_push_epoch(&out, &fs.epochs[moved]) == GC_OK;
    if (!ok && moved) moved--;
    for (size_t i = moved; i < fs.n_epochs; i++) ge_epoch_obs_free(&fs.epochs[i]);
    fs.n_epochs = 0;
    for (size_t i = 0; ok && i < fs.n_ephs; i++) ok = ge_rx_output_push_eph(&out, &fs.ephs[i]) == GC_OK;
    if (ok && now - s->native_obs_ms > 5000) {
        for (size_t i = 0; ok && i < out.n_epochs; i++) {
            ge_payloads ps = {0};
            ok = ge_msm7_encode(&s->msm7, &out.epochs[i], 0, &ps) == GC_OK;
            for (size_t k = 0; ok && k < ps.n; k++) ok = push_rtcm(v, ps.items[k].data, ps.items[k].len);
            ge_payloads_free(&ps);
        }
    }
    if (ok && now - s->native_eph_ms > 120000) {
        for (size_t i = 0; ok && i < out.n_ephs; i++) ok = push_eph(v, &out.ephs[i]);
        if (ok && out.n_epochs && now - s->rebroadcast_ms >= 60000) {
            s->rebroadcast_ms = now;
            /* Le Rust parcourt un HashMap (ordre au hasard) : trames rangées par octets ici. */
            st_frames rb = {0};
            for (int which = 0; ok && which < 2; which++) {
                const ge_ephemeris **e = nullptr;
                size_t ne = 0;
                ok = ge_nav_decoder_ephemerides(which ? &s->sbf.nav : &s->ubx.nav, &e, &ne) == GC_OK;
                for (size_t k = 0; ok && k < ne; k++) ok = push_eph(&rb, e[k]);
                free(e);
            }
            if (rb.n) qsort(rb.v, rb.n, sizeof *rb.v, frame_cmp);
            for (size_t k = 0; k < rb.n; k++) {
                if (ok && !st_frames_push_own(v, rb.v[k].p, rb.v[k].n)) ok = false;
                else if (!ok) free(rb.v[k].p);
                rb.v[k].p = nullptr;
            }
            free(rb.v);
        }
    }
    ge_rx_output_free(&out);
    ge_rx_output_free(&fs);
    return ok;
}

bool st_sink_push(st_sink *s, const uint8_t *data, size_t n, int64_t now, st_input_status *i, st_frames *frames)
{
    bool ok = gc_framer_push(&s->framer, data, n) == GC_OK;
    gc_frame fr;
    while (ok && gc_framer_next_frame(&s->framer, &fr) == GC_OK) ok = st_frames_push(frames, fr.raw, fr.len);
    st_frames conv = {0};
    bool ubx = false, sbf = false;
    ok = convert(s, data, n, frames, now, &conv, &ubx, &sbf) && ok;
    bool used = conv.n > 0;
    for (size_t k = 0; k < conv.n; k++) {
        if (!st_frames_push_own(frames, conv.v[k].p, conv.v[k].n)) ok = false;
        conv.v[k].p = nullptr;
    }
    free(conv.v);
    /* OSNMA (propre au C) : le récepteur le calcule, on le lit ; rien n'est envoyé au récepteur. */
    if (st_osnma_enabled()) {
        if (!st_osnma_tap_push(&s->osnma, data, n, now)) ok = false;
        i->osnma = s->osnma.v;
    } else if (s->osnma.v.seen || s->osnma.d.buf.cap) {
        st_osnma_tap_free(&s->osnma);
        i->osnma = (st_osnma_view){0};
    }
    i->bytes += n;
    i->frames += frames->n;
    if (s->sbf.meas > 0) {
        i->crc_errors = s->sbf.deframer.crc_errors;
        i->discarded_bytes = 0;
    } else if (s->ubx.rawx > 0) {
        i->crc_errors = s->ubx.deframer.checksum_errors;
        i->discarded_bytes = 0;
    } else {
        i->crc_errors = s->framer.crc_errors;
        i->discarded_bytes = s->framer.discarded;
    }
    if (used && ubx) i->ubx = true;
    if (used && sbf) i->sbf = true;
    bool hh = false;
    ge_rx_health h;
    if (s->sbf.has_health) {
        h = s->sbf.health;
        s->sbf.has_health = false;
        hh = true;
    } else if (s->ubx.has_health) {
        h = s->ubx.health;
        s->ubx.has_health = false;
        hh = true;
    }
    if (hh) {
        if (h.antenna == GE_ANT_OK) i->antenna_seen_ok = true;
        i->has_rx_health = true;
        i->rx_health = h;
        i->has_rx_health_ms = true;
        i->rx_health_ms = now;
    }
    return ok;
}
