/* Lecture d'un flux RTCM brut : port de crates/gnss-engine/src/stream.rs. */
#include "gnss_engine/ge_stream.h"

#include <stdlib.h>
#include <string.h>

#include "ge_text.h"
#include "gnss_codec/gc_classify.h"
#include "gnss_codec/gc_ssr.h"

static bool grow(void **p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return true;
    size_t nc = *cap ? *cap : 4, bytes;
    while (nc < need)
        if (ckd_mul(&nc, nc, (size_t)2)) return false;
    if (ckd_mul(&bytes, nc, elem)) return false;
    void *q = realloc(*p, bytes);
    if (!q) return false;
    *p = q;
    *cap = nc;
    return true;
}

void ge_feeder_new(ge_feeder *f)
{
    if (!f) return;
    memset(f, 0, sizeof *f);
    gc_framer_init(&f->framer);
    ge_epoch_assembler_init(&f->assembler);
    ge_nav_store_new(&f->nav);
    ge_ssr_store_init(&f->ssr, nullptr);
}

void ge_feeder_replay(ge_feeder *f)
{
    if (!f) return;
    ge_feeder_new(f);
    ge_nav_store_free(&f->nav);
    ge_nav_store_unbounded(&f->nav);
}

void ge_feeder_free(ge_feeder *f)
{
    if (!f) return;
    gc_framer_free(&f->framer);
    ge_epoch_assembler_free(&f->assembler);
    ge_nav_store_free(&f->nav);
    ge_ssr_store_free(&f->ssr);
    free(f->channels);
    free(f->fresh);
    free(f->types);
    free(f->rejected_types);
    memset(f, 0, sizeof *f);
}

int ge_feeder_summary(const ge_feeder *f, ge_string *out)
{
    if (!f || !out) return GC_ERR_NULL;
    ge_ds d = {0};
    ge_ds_uint(&d, f->stats.frames, 0, false);
    ge_ds_cat(&d, " trames (");
    if (f->n_types == 0) ge_ds_cat(&d, "aucune");
    for (size_t i = 0; i < f->n_types; i++) {
        if (i) ge_ds_ch(&d, ' ');
        ge_ds_uint(&d, f->types[i].type, 0, false);
        ge_ds_cat(&d, "\xc3\x97");
        ge_ds_uint(&d, f->types[i].n, 0, false);
    }
    ge_ds_cat(&d, "), ");
    ge_ds_uint(&d, f->stats.msm, 0, false);
    ge_ds_cat(&d, " MSM d\xc3\xa9" "cod\xc3\xa9s, ");
    ge_ds_uint(&d, f->stats.msm_rejected, 0, false);
    ge_ds_cat(&d, " refus\xc3\xa9s");
    if (f->n_rejected_types) {
        ge_ds_cat(&d, " (");
        for (size_t i = 0; i < f->n_rejected_types; i++) {
            if (i) ge_ds_ch(&d, ' ');
            ge_ds_uint(&d, f->rejected_types[i], 0, false);
        }
        ge_ds_ch(&d, ')');
    }
    ge_ds_cat(&d, ", ");
    ge_ds_uint(&d, f->stats.epochs, 0, false);
    ge_ds_cat(&d, " \xc3\xa9poques");
    if (d.oom) {
        ge_ds_free(&d);
        return GC_ERR_NOMEM;
    }
    out->s = d.s;
    out->len = d.len;
    return GC_OK;
}

void ge_feeder_take_new_ephemerides(ge_feeder *f, ge_ephemeris **out, size_t *n)
{
    if (!f || !out || !n) return;
    *out = f->fresh;
    *n = f->n_fresh;
    f->fresh = nullptr;
    f->n_fresh = f->cap_fresh = 0;
}

static bool count_type(ge_feeder *f, uint16_t mt)
{
    size_t i = 0;
    while (i < f->n_types && f->types[i].type < mt) i++;
    if (i < f->n_types && f->types[i].type == mt) {
        f->types[i].n++;
        return true;
    }
    if (!grow((void **)&f->types, &f->cap_types, f->n_types + 1, sizeof *f->types)) return false;
    memmove(&f->types[i + 1], &f->types[i], (f->n_types - i) * sizeof *f->types);
    f->types[i] = (ge_type_count){mt, 1};
    f->n_types++;
    return true;
}

static bool reject_type(ge_feeder *f, uint16_t mt)
{
    size_t i = 0;
    while (i < f->n_rejected_types && f->rejected_types[i] < mt) i++;
    if (i < f->n_rejected_types && f->rejected_types[i] == mt) return true;
    if (!grow((void **)&f->rejected_types, &f->cap_rejected_types, f->n_rejected_types + 1, sizeof(uint16_t)))
        return false;
    memmove(&f->rejected_types[i + 1], &f->rejected_types[i], (f->n_rejected_types - i) * sizeof(uint16_t));
    f->rejected_types[i] = mt;
    f->n_rejected_types++;
    return true;
}

static bool set_channel(ge_feeder *f, gc_sat sat, int8_t ch)
{
    for (size_t i = 0; i < f->n_channels; i++)
        if (f->channels[i].sat.sys == sat.sys && f->channels[i].sat.prn == sat.prn) {
            f->channels[i].channel = ch;
            return true;
        }
    if (!grow((void **)&f->channels, &f->cap_channels, f->n_channels + 1, sizeof *f->channels)) return false;
    f->channels[f->n_channels++] = (ge_glo_channel){sat, ch};
    return true;
}

typedef struct {
    ge_epoch_obs *v;
    size_t n, cap;
} epochs_t;

static bool epochs_push(epochs_t *e, ge_epoch_obs *o)
{
    if (!grow((void **)&e->v, &e->cap, e->n + 1, sizeof *e->v)) {
        ge_epoch_obs_free(o);
        return false;
    }
    e->v[e->n++] = *o;
    return true;
}

int ge_feeder_push(ge_feeder *f, const uint8_t *bytes, size_t n, ge_epoch now, ge_epoch_obs **out, size_t *n_out)
{
    if (!f || !out || !n_out || (n && !bytes)) return GC_ERR_NULL;
    epochs_t ep = {0};
    int rc = gc_framer_push(&f->framer, bytes, n);
    gc_frame fr;
    while (rc == GC_OK && gc_framer_next_frame(&f->framer, &fr) == GC_OK) {
        f->stats.frames++;
        size_t off, plen;
        gc_frame_payload(fr.raw, fr.len, &off, &plen);
        const uint8_t *payload = fr.raw + off;
        uint16_t mt = gc_msg_type(payload, plen);
        if (!count_type(f, mt)) {
            rc = GC_ERR_NOMEM;
            break;
        }
        switch (gc_family_of(mt)) {
        case GC_FAMILY_EPHEMERIS: {
            ge_ephemeris e;
            if (ge_eph_from_rtcm(payload, plen, now, &e) != GC_OK) break;
            if (e.glonass && !set_channel(f, e.g.sat, e.g.channel)) {
                rc = GC_ERR_NOMEM;
                break;
            }
            bool added;
            if (ge_nav_store_insert(&f->nav, &e, &added) != GC_OK) {
                rc = GC_ERR_NOMEM;
                break;
            }
            if (f->keep_fresh && added) {
                if (!grow((void **)&f->fresh, &f->cap_fresh, f->n_fresh + 1, sizeof *f->fresh)) {
                    rc = GC_ERR_NOMEM;
                    break;
                }
                f->fresh[f->n_fresh++] = e;
            }
            f->stats.ephemerides++;
            break;
        }
        case GC_FAMILY_SSR:
        case GC_FAMILY_IGS_SSR: {
            gc_ssr_message m;
            if (gc_decode_ssr(payload, plen, &m) != GC_OK) break;
            size_t nu;
            int r = ge_ssr_ingest(&f->ssr, &m, now, &nu);
            gc_ssr_message_free(&m);
            if (r == GC_ERR_NOMEM) {
                rc = r;
                break;
            }
            f->stats.ssr++;
            break;
        }
        case GC_FAMILY_MSM: {
            ge_msm_block b;
            int r = ge_msm_from_rtcm(payload, plen, now, f->channels, f->n_channels, &b);
            if (r == GC_ERR_NOMEM) {
                rc = r;
                break;
            }
            if (r != GC_OK) {
                f->stats.msm_rejected++;
                if (!reject_type(f, mt)) rc = GC_ERR_NOMEM;
                break;
            }
            f->stats.msm++;
            ge_epoch_obs e;
            bool has;
            r = ge_epoch_assembler_push(&f->assembler, &b, &e, &has);
            if (r != GC_OK) {
                rc = r;
                break;
            }
            if (has) {
                f->stats.epochs++;
                if (!epochs_push(&ep, &e)) {
                    rc = GC_ERR_NOMEM;
                    break;
                }
            }
            while (ge_epoch_assembler_pop(&f->assembler, &e)) {
                f->stats.epochs++;
                if (!epochs_push(&ep, &e)) {
                    rc = GC_ERR_NOMEM;
                    break;
                }
            }
            f->stats.mixed_station_ids = f->assembler.mixed_station_ids;
            break;
        }
        default: f->stats.unknown++; break;
        }
    }
    *out = ep.v;
    *n_out = ep.n;
    return rc;
}

void ge_feeder_reset_framing(ge_feeder *f)
{
    if (!f) return;
    gc_framer_free(&f->framer);
    gc_framer_init(&f->framer);
}

bool ge_feeder_flush(ge_feeder *f, ge_epoch_obs *out)
{
    if (!f || !out) return false;
    return ge_epoch_assembler_flush(&f->assembler, out);
}
