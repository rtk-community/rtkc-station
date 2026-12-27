/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Réglages NTRIP historiques et preuve d'écriture. Tout le rejeu s'effectue en mémoire. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "station/st_pipeline.h"
#include "station/st_provenance.h"
#include "station/st_settings.h"
#include "../src/st_rtcm_sortie.h"

#define CHECK(what, cond) ((cond) ? c_ok() : c_fail(what, #cond))

/* Même série de trames avant et après relecture du TOML. Les types ne sont pas
 * réordonnés par le filtre. Les trames acceptées gardent tous leurs octets. */
static bool replay(const st_output *o, const char *expected)
{
    static const uint16_t types[] = {1005, 1077, 1006, 4072, 1033, 1077};
    st_shaper sh;
    if (!st_shaper_init(&sh, o->drop_types, o->n_drop, o->keep_types, o->n_keep, false, nullptr)) return false;
    bool ok = true;
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
        uint16_t t = types[i];
        uint8_t bytes[] = {(uint8_t)(t >> 4), (uint8_t)(t << 4), (uint8_t)i};
        uint8_t frame[32], *out = nullptr;
        size_t n, len = 0;
        bool keep = expected[i] == '1';
        if (gc_encode_frame(bytes, sizeof bytes, frame, sizeof frame, &n) != GC_OK ||
            st_shaper_apply(&sh, frame, n, &out, &len) != (int)keep ||
            (keep && (n != len || memcmp(frame, out, n) != 0)))
            ok = false;
        free(out);
    }
    st_shaper_free(&sh);
    return ok;
}

static void legacy(const char *filter, const char *expected)
{
    char toml[1024];
    int n = snprintf(toml, sizeof toml,
                     "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"file\"\npath = \"exemple.rtcm\"\n"
                     "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"127.0.0.1\"\nport = 2101\n"
                     "mountpoint = \"ESSAI3\"\n%s\n", filter);
    st_config cfg;
    bool ok = st_config_parse(toml, (size_t)n, &cfg);
    CHECK("RTCM : relecture de station.toml", ok);
    if (!ok) return;
    CHECK("RTCM : ancien filtre à l'ouverture", replay(&cfg.pipelines[0].outputs[0], expected));
    st_te_doc doc;
    if (st_te_parse(toml, (size_t)n, &doc) == 0) {
        st_change ch = {.op = ST_CH_STATION_NAME, .f = {{.has = true, .s = "Autre nom"}}};
        st_applied a;
        ge_ds text = {0}, err = {0};
        st_config other;
        ok = st_settings_apply(&doc, &ch, &cfg, &a, &err) == 0 && st_te_display(&doc, &text) &&
             st_config_parse(text.s, text.len, &other);
        CHECK("RTCM : changement indépendant du nom de la station", ok);
        if (ok) {
            CHECK("RTCM : même filtre après réécriture et relecture",
                  !strcmp(other.name, "Autre nom") && replay(&other.pipelines[0].outputs[0], expected));
            st_config_free(&other);
        }
        st_applied_free(&a);
        ge_ds_free(&text);
        ge_ds_free(&err);
        st_te_doc_free(&doc);
    } else {
        c_fail("RTCM : document de réglages", filter);
    }
    st_config_free(&cfg);
}

/* Une ancienne liste retire 1005 tout en la nommant dans les types gardés. Seul
 * un changement qui laisse ces deux listes intactes sur la même sortie est permis. */
static void overlap(const char *index, const char *keep, const char *drop, bool accept)
{
    static const char toml[] =
        "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"file\"\npath = \"exemple.rtcm\"\n"
        "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"127.0.0.1\"\nport = 2101\n"
        "mountpoint = \"ESSAI3\"\nkeep_types = [1077, 1005]\ndrop_types = [1005]\n"
        "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"127.0.0.1\"\nport = 2101\nmountpoint = \"ESSAI4\"\n";
    char json[512];
    int n = snprintf(json, sizeof json,
                     "{\"op\":\"caster_set\",\"pipeline\":\"base\",\"index\":%s,\"name\":\"Nouveau\","
                     "\"host\":\"127.0.0.1\",\"port\":2102,\"mountpoint\":\"ESSAI3\","
                     "\"keep_types\":%s,\"drop_types\":%s}", index, keep, drop);
    sj *v = sj_parse(json, (size_t)n);
    st_change ch;
    st_config cfg;
    st_te_doc doc;
    bool ok = v && st_change_from_json(v, &ch);
    sj_free(v);
    CHECK("RTCM : demande caster_set", ok);
    if (!ok) return;
    ok = st_config_parse(toml, sizeof toml - 1, &cfg);
    CHECK("RTCM : anciennes listes qui se recoupent", ok);
    if (ok && st_te_parse(toml, sizeof toml - 1, &doc) == 0) {
        st_applied a;
        ge_ds text = {0}, err = {0};
        int rc = st_settings_apply(&doc, &ch, &cfg, &a, &err);
        if (accept) {
            st_config other;
            bool read = rc == 0 && st_te_display(&doc, &text) && st_config_parse(text.s, text.len, &other);
            CHECK("RTCM : modification acceptée si les listes n'ont pas changé", read);
            if (read) {
                const st_output *o = &other.pipelines[0].outputs[0];
                CHECK("RTCM : mêmes listes et même filtrage, port modifié",
                      o->port == 2102 && o->n_keep == 2 && o->keep_types[0] == 1077 && o->keep_types[1] == 1005 &&
                      o->n_drop == 1 && o->drop_types[0] == 1005 && replay(o, "010001"));
                st_config_free(&other);
            }
        } else {
            CHECK("RTCM : nouveau chevauchement refusé", rc == -1 && err.s && strstr(err.s, "retiré et gardé"));
        }
        st_applied_free(&a);
        ge_ds_free(&text);
        ge_ds_free(&err);
        st_te_doc_free(&doc);
    } else {
        c_fail("RTCM : lecture du document", index);
    }
    if (ok) st_config_free(&cfg);
    st_change_free(&ch);
}

static bool field(const sj *o, const char *key, const char *expected)
{
    const char *p;
    size_t n;
    return sj_as_str(sj_get(o, key), &p, &n) && n == strlen(expected) && !memcmp(p, expected, n);
}

/* La chaîne peut annoncer une 1006 à partir d'une 1005 lorsque la hauteur est déclarée. */
static void rewrite(void)
{
    gc_station_position sp = {.msg_type = 1005, .station_id = 1, .gps = true};
    uint8_t pl[GC_1005_MAX_LEN], raw[GC_MAX_FRAME];
    size_t pn, n;
    st_station_rewrite r = {.has_ecef = true, .ecef = {4e6, 1e6, 5e6},
                            .has_antenna_height = true, .antenna_height_m = 2.0};
    st_processor *p = st_processor_new(&r, nullptr, 0, nullptr, 0);
    st_out_frame f = {0};
    st_proc_status s;
    st_proc_status_init(&s);
    bool ok = p && gc_encode_1005(&sp, pl, sizeof pl, &pn) == GC_OK &&
              gc_encode_frame(pl, pn, raw, sizeof raw, &n) == GC_OK && gc_frame_msg_type(raw, n) == 1005 &&
              st_processor_process(p, raw, n, 900, &s, &f) == 1 && gc_frame_msg_type(f.frame, f.len) == 1006;
    CHECK("RTCM : 1005 réécrite en 1006", ok);
    if (ok) {
        st_shaper sh;
        uint16_t t = 1006;
        bool init = st_shaper_init(&sh, nullptr, 0, &t, 1, false, nullptr);
        uint8_t *v = nullptr;
        size_t vn;
        CHECK("RTCM : le filtre 1006 seule travaille sur la trame réécrite",
              init && st_shaper_apply(&sh, f.frame, f.len, &v, &vn) == 1 && gc_frame_msg_type(v, vn) == 1006);
        free(v);
        if (init) st_shaper_free(&sh);
    }
    st_processor_free(p);
    free(f.frame);
}

/* Position de la base (constat A7) : un cas par raison, sur des réglages et des relevés en mémoire. */
static bool pos_is(const st_rtcm_pos *v, bool sent, const char *reason, uint16_t type)
{
    bool same = v->reason && reason ? !strcmp(v->reason, reason) : !v->reason && !reason;
    if (v->sent != sent || !same || v->type != type)
        fprintf(stderr, "position : sent=%d reason=%s type=%u\n", v->sent, v->reason ? v->reason : "-", v->type);
    return v->sent == sent && same && v->type == type;
}

/* État de la chaîne et de la sortie vu par le verdict, en temps écoulés (ms). Au repos : récepteur
 * vivant, observations depuis 90 s, position au rythme de 10 s, sortie reliée depuis 90 s. */
typedef struct {
    const st_rtcm_types *received;
    int64_t heard, first, obs, since, linked_for, gap[2];
    int64_t made; /* dernière position sortie de la chaîne */
    bool mute, blind, unlinked, borrowed; /* mute : rien reçu ; blind : aucune observation reçue */
} ctx_t;
static const ctx_t CTX_DEFAULT = {.heard = 500, .first = 90000, .obs = 500, .made = 500, .since = 90000, .linked_for = 90000, .gap = {10000, 10000}};
static ctx_t ctx;
static st_rtcm_pos verdict(const st_rtcm_tx *tx, const st_pipeline *p, size_t index, const st_rtcm_types *produced,
                           const st_rtcm_types *pending, int64_t now)
{
    st_rtcm_chain seen = {.heard_ms = ctx.mute ? 0 : now - ctx.heard,
                          .first_ms = ctx.mute ? 0 : now - ctx.first,
                          .obs_ms = ctx.mute || ctx.blind ? 0 : now - ctx.obs,
                          .since_ms = ctx.mute || ctx.blind ? 0 : now - ctx.since};
    if (ctx.received) seen.received = *ctx.received;
    for (int i = 0; i < 2; i++) {
        bool made = produced->bits[(1005 + i) / 64] >> ((1005 + i) % 64) & 1;
        seen.pos[i] = (st_rtcm_rhythm){.last_ms = made ? now - ctx.made : 0, .gap_ms = ctx.gap[i]};
    }
    st_rtcm_pos_ctx c = {.produced = produced, .pending = pending, .seen = &seen,
                         .station = p->has_station ? &p->station : nullptr, .borrowed = ctx.borrowed,
                         .linked = !ctx.unlinked, .linked_ms = now - ctx.linked_for};
    return st_rtcm_position(tx, p, index, &c, now);
}

/* Rythme observé : intervalles d'un type, sans ceux qui enjambent une coupure du récepteur. */
static void rhythm(void)
{
    st_rtcm_chain c = {0};
    st_rtcm_heard(&c, false, 500);
    CHECK("rythme : trame sans observation", c.heard_ms == 500 && !c.obs_ms && !c.since_ms);
    st_rtcm_heard(&c, true, 1000);
    st_rtcm_made(&c, 1005, 1000);
    CHECK("rythme : une seule position, inconnu", c.pos[0].last_ms == 1000 && !c.pos[0].gap_ms && c.since_ms == 1000);
    for (int64_t t = 2000; t <= 301000; t += 1000) st_rtcm_heard(&c, true, t);
    st_rtcm_made(&c, 1005, 301000);
    st_rtcm_made(&c, 1006, 301000);
    st_rtcm_made(&c, 1077, 301000);
    CHECK("rythme : intervalle par type", c.pos[0].gap_ms == 300000 && !c.pos[1].gap_ms && c.pos[1].last_ms == 301000 &&
                                          c.since_ms == 1000);
    st_rtcm_made(&c, 1005, 302000);
    CHECK("rythme : répétition proche, intervalle long gardé", c.pos[0].gap_ms == 300000 && c.pos[0].last_ms == 302000);
    st_rtcm_heard(&c, true, 301000 + ST_RTCM_POS_LIVE_MS);
    CHECK("rythme : observations espacées, même suite", c.since_ms == 1000);
    st_rtcm_heard(&c, true, 4000000);
    st_rtcm_made(&c, 1005, 4000000);
    CHECK("rythme : coupure du récepteur non comptée", c.since_ms == 4000000 && c.pos[0].gap_ms == 300000 &&
                                                      c.pos[0].last_ms == 4000000);
    CHECK("rythme : début de la suite de trames", c.first_ms == 4000000);
    st_rtcm_heard(&c, false, 4000000 + ST_RTCM_POS_LIVE_MS);
    CHECK("rythme : trames espacées, même suite", c.first_ms == 4000000);
}

/* Observations chaque seconde et 1005 écrite aussitôt, aux secondes voulues. Rend, pour chaque
 * seconde, si la position est dite envoyée ('+') ou plus écrite ('-') ; '?' : autre verdict. */
static char *replay_rhythm(const char *name, bool (*at)(int), int seconds)
{
    st_output o = {.kind = ST_OUT_NTRIP, .enabled = true, .mountpoint = "ESSAI3"};
    st_pipeline p = {.id = "base", .enabled = true, .outputs = &o, .n_outputs = 1};
    st_rtcm_chain seen = {0};
    st_rtcm_types produced = {0}, none = {0};
    st_rtcm_tx tx = {.current = 1005};
    char *out = calloc((size_t)seconds + 1, 1);
    if (!out) {
        c_fail("rythme : mémoire", name);
        return nullptr;
    }
    bool written = true;
    for (int s = 0; s < seconds; s++) {
        int64_t now = 1000000 + (int64_t)s * 1000;
        st_rtcm_heard(&seen, true, now);
        if (at(s)) {
            bool writing = true;
            st_rtcm_mark(&produced, 1005);
            st_rtcm_made(&seen, 1005, now);
            written = st_rtcm_drained(&tx, &writing, 0, now, now) && written;
        }
        st_rtcm_pos_ctx c = {.produced = &produced, .pending = &none, .seen = &seen, .linked = true, .linked_ms = 1000000};
        st_rtcm_pos v = st_rtcm_position(&tx, &p, 0, &c, now);
        out[s] = v.sent ? '+' : v.reason && !strcmp(v.reason, "stale") ? '-' : '?';
    }
    free(tx.stats);
    CHECK(name, written);
    return out;
}

static bool only(const char *s, int from, int to, char want)
{
    for (int i = from; i < to; i++)
        if (s[i] != want) {
            fprintf(stderr, "rythme : seconde %d, '%c' au lieu de '%c'\n", i, s[i], want);
            return false;
        }
    return true;
}

static bool at_burst(int s) { return s % 150 < 3; }
static bool at_outage(int s) { return (s <= 600 && s % 10 == 0) || s == 4200; }
static bool at_outages(int s) { return (s <= 600 || (s >= 4200 && s <= 20000) || s == 23600) && s % 10 == 0; }
static bool at_slower(int s) { return s < 5 || s % 600 == 0; }
static bool at_faster(int s) { return s <= 1200 ? s % 600 == 0 : s <= 4000; }

static void rhythm_replay(void)
{
    /* Rafales de trois toutes les 150 s : le rythme est appris au deuxième long intervalle. */
    char *s = replay_rhythm("rythme : rafales", at_burst, 1500);
    if (s) CHECK("rythme : rafales, plus d'alerte une fois le rythme appris", only(s, 0, 100, '+') && only(s, 300, 1500, '+'));
    free(s);
    /* Une heure de panne n'est pas un rythme : une position isolée ne rend le vert que deux minutes. */
    s = replay_rhythm("rythme : panne", at_outage, 5000);
    if (s) CHECK("rythme : panne déjà signalée, non prise pour un rythme",
                 only(s, 0, 721, '+') && only(s, 721, 4200, '-') && only(s, 4200, 4321, '+') && only(s, 4321, 5000, '-'));
    free(s);
    s = replay_rhythm("rythme : deux pannes", at_outages, 24000);
    if (s) CHECK("rythme : deux pannes éloignées, toujours pas un rythme", only(s, 23600, 23721, '+') && only(s, 23721, 24000, '-'));
    free(s);
    /* Rythme qui ralentit pour de bon : appris au deuxième intervalle long, plus d'alerte ensuite. */
    s = replay_rhythm("rythme : ralenti", at_slower, 6000);
    if (s) CHECK("rythme : ralenti pour de bon, appris", only(s, 1200, 6000, '+'));
    free(s);
    /* Rythme qui accélère : l'ancien intervalle est oublié, l'arrêt est vu après deux minutes. */
    s = replay_rhythm("rythme : accéléré", at_faster, 4500);
    if (s) CHECK("rythme : accéléré, arrêt vu après deux minutes", only(s, 0, 4121, '+') && only(s, 4121, 4500, '-'));
    free(s);
}

static void position(void)
{
    uint16_t msm[] = {1077, 1087}, only5 = 1005, only6 = 1006;
    st_output o = {.kind = ST_OUT_NTRIP, .enabled = true, .mountpoint = "ESSAI3"};
    st_pipeline p = {.id = "base", .enabled = true, .outputs = &o, .n_outputs = 1};
    ctx = CTX_DEFAULT;
    st_rtcm_types none = {0}, obs = {0}, with5 = {0}, with6 = {0}, wait5 = {0}, wait6 = {0}, recv5 = {0};
    st_rtcm_mark(&wait6, 1006);
    st_rtcm_mark(&recv5, 1077);
    st_rtcm_mark(&recv5, 1005);
    st_rtcm_mark(&obs, 1077);
    with5 = obs;
    st_rtcm_mark(&with5, 1005);
    with6 = obs;
    st_rtcm_mark(&with6, 1006);
    st_rtcm_mark(&wait5, 1005);
    st_rtcm_stat live[] = {{.type = 1005, .result = ST_RTCM_WRITTEN, .sent = 3, .last_ms = 99000, .mono_ms = 99000},
                           {.type = 1077, .result = ST_RTCM_WRITTEN, .sent = 90, .last_ms = 100000, .mono_ms = 100000}};
    st_rtcm_tx idle = {0}, tx = {.stats = live, .n = 2, .cap = 2}, obs_only = {.stats = live + 1, .n = 1, .cap = 1};
    int64_t now = 100500;

    st_rtcm_pos v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : envoyée, type et dernière écriture", pos_is(&v, true, nullptr, 1005) && v.count == 3 &&
                                                          v.last_ms == 99000 && v.age_ms == 1500 &&
                                                          !st_rtcm_pos_setting(&v));
    sj *j = st_rtcm_pos_json(&v);
    bool sent = false;
    uint64_t type = 0;
    CHECK("position : relevé JSON", sj_as_bool(sj_get(j, "sent"), &sent) && sent && sj_is_null(sj_get(j, "reason")) &&
                                    sj_as_u64(sj_get(j, "type"), &type) && type == 1005);
    sj_free(j);

    /* Sélection de la sortie sans 1005 ni 1006 : le cas du constat (ESSAI3). */
    o.keep_types = msm;
    o.n_keep = 2;
    v = verdict(&obs_only, &p, 0, &with5, &none, now);
    CHECK("position : retirée par la sélection de la sortie", pos_is(&v, false, "output_filter", 1005) &&
                                                             st_rtcm_pos_setting(&v));
    j = st_rtcm_pos_json(&v);
    CHECK("position : raison dans le relevé JSON", field(j, "reason", "output_filter"));
    sj_free(j);
    /* La chaîne produit la 1006 (hauteur d'antenne), la sortie ne garde que la 1005. */
    o.keep_types = &only5;
    o.n_keep = 1;
    v = verdict(&idle, &p, 0, &with6, &none, now);
    CHECK("position : la sortie garde l'autre type", pos_is(&v, false, "output_filter", 1006));
    o.keep_types = &only6;
    ctx.mute = true;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : un des deux types suffit", pos_is(&v, false, "no_data", 1006) && !st_rtcm_pos_setting(&v));
    ctx.mute = false;
    o.keep_types = nullptr;
    o.n_keep = 0;
    o.drop_types = &only5;
    o.n_drop = 1;
    p.has_station = true;
    p.station = (st_station_rewrite){.has_ecef = true, .ecef = {4200000.0, 170000.0, 4780000.0}};
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : position réglée, son type exclu par la sortie", pos_is(&v, false, "output_filter", 1005));
    o.drop_types = nullptr;
    o.n_drop = 0;

    /* Filtre de la chaîne : rien n'arrive aux sorties. */
    p.drop_types = &only5;
    p.n_drop = 1;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : retirée par le filtre de la chaîne", pos_is(&v, false, "chain_filter", 1005) &&
                                                         st_rtcm_pos_setting(&v));
    /* Position non réglée, le filtre de la chaîne retire la seule 1005 : tant que le récepteur ne
     * l'a pas envoyée, rien ne dit que le filtre est en cause ; dès qu'il l'envoie, c'est le filtre. */
    p.has_station = false;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : filtre partiel, récepteur sans position", pos_is(&v, false, "not_declared", 1005) &&
                                                               !st_rtcm_pos_setting(&v));
    ctx.received = &recv5;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : 1005 du récepteur retirée par le filtre de la chaîne",
          pos_is(&v, false, "chain_filter", 1005) && st_rtcm_pos_setting(&v));
    /* Le récepteur envoie aussi la 1006, que le filtre laisse passer : la position part. */
    v = verdict(&obs_only, &p, 0, &with6, &wait6, now);
    CHECK("position : l'autre type passe le filtre de la chaîne", pos_is(&v, false, "pending", 1006));
    p.drop_types = &only6;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : filtre partiel sur l'autre type, 1005 reçue sans effet",
          pos_is(&v, false, "not_declared", 1005));
    ctx.received = nullptr;
    p.has_station = true;
    p.drop_types = nullptr;
    p.n_drop = 0;

    /* Démarrage : la position a une minute pour passer, réglée ou non. */
    ctx.since = ST_RTCM_POS_START_MS;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : réglée mais pas encore ajoutée", pos_is(&v, false, "waiting", 1005));
    p.has_station = false;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : démarrage, première 1005 attendue", pos_is(&v, false, "waiting", 1005));
    ctx.since = ST_RTCM_POS_START_MS + 1;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : non réglée, absente du récepteur", pos_is(&v, false, "not_declared", 1005) &&
                                                       !st_rtcm_pos_setting(&v));
    ctx.borrowed = true;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : entrée prise sur une autre chaîne sans position", pos_is(&v, false, "source_chain", 1005));
    ctx.borrowed = false;
    /* Position réglée, trames qui passent, mais jamais ajoutée : observations d'un autre format que MSM. */
    p.has_station = true;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : réglée, observations inutilisables", pos_is(&v, false, "no_observations", 1005));
    ctx.borrowed = true;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : réglée sur l'autre chaîne, observations inutilisables", pos_is(&v, false, "source_chain", 1005));
    ctx.borrowed = false;
    p.has_station = false;

    /* Récepteur : rien, des trames sans observations, puis le silence. */
    ctx = CTX_DEFAULT;
    ctx.mute = true;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : le récepteur ne donne rien", pos_is(&v, false, "no_data", 1005));
    ctx.mute = false;
    ctx.blind = true;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : trames reçues sans observations", pos_is(&v, false, "no_observations", 1005));
    ctx.first = ST_RTCM_POS_LIVE_MS;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : premières trames, observations attendues", pos_is(&v, false, "waiting", 1005));
    ctx.first = ST_RTCM_POS_LIVE_MS + 1;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : observations attendues trop longtemps", pos_is(&v, false, "no_observations", 1005));
    /* Les mêmes cas derrière une autre chaîne : ni câble ni récepteur à vérifier ici. */
    ctx.borrowed = true;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : l'autre chaîne ne donne pas d'observations", pos_is(&v, false, "source_chain", 1005));
    ctx.mute = true;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : l'autre chaîne ne donne rien", pos_is(&v, false, "source_chain", 1005));
    ctx.mute = ctx.blind = false;
    ctx.heard = ctx.obs = ST_RTCM_POS_LIVE_MS + 1;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : l'autre chaîne ne donne plus rien", pos_is(&v, false, "source_chain", 1005));
    ctx.borrowed = false;
    ctx.heard = 500;
    /* Délai de bascule long : la position passe encore sans observations, et le caster la reçoit. */
    ctx.obs = 5 * ST_RTCM_POS_LIVE_MS;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : observations arrêtées, position toujours envoyée", pos_is(&v, true, nullptr, 1005));
    ctx.made = ST_RTCM_POS_LIVE_MS + 1;
    ctx.obs = ST_RTCM_POS_LIVE_MS + 1;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : observations arrêtées, autres trames reçues", pos_is(&v, false, "no_observations", 1005));
    ctx.heard = ST_RTCM_POS_LIVE_MS - 500;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : récepteur muet, dernière trame juste après les observations", pos_is(&v, false, "receiver_silent", 1005));

    /* Caster non joint : ni « en attente », ni « envoyée », même avec des trames en file. */
    ctx = CTX_DEFAULT;
    ctx.unlinked = true;
    v = verdict(&idle, &p, 0, &with5, &none, now);
    CHECK("position : rien n'est écrit vers le caster", pos_is(&v, false, "not_connected", 1005));
    v = verdict(&idle, &p, 0, &with5, &wait5, now);
    CHECK("position : caster non joint, trames en file", pos_is(&v, false, "not_connected", 1005));
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : caster coupé juste après une écriture", pos_is(&v, false, "not_connected", 1005) && v.age_ms == 1500);
    ctx.unlinked = false;
    v = verdict(&obs_only, &p, 0, &with5, &wait5, now);
    CHECK("position : trame en attente", pos_is(&v, false, "pending", 1005));

    /* Plus écrite : le délai part de la dernière écriture, au moins ST_RTCM_POS_FRESH_MS. */
    ctx.since = ctx.linked_for = 5000000;
    int64_t base = 10000000; /* loin du zéro de l'horloge : `since` et `linked_for` restent positifs */
    live[0].mono_ms = base;
    live[0].last_ms = 99000;
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS);
    CHECK("position : délai juste atteint", pos_is(&v, true, nullptr, 1005) && v.age_ms == ST_RTCM_POS_FRESH_MS);
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : plus écrite alors que le reste part", pos_is(&v, false, "stale", 1005) && v.count == 3 &&
                                                          v.last_ms == 99000 && v.age_ms == ST_RTCM_POS_FRESH_MS + 1);
    ctx.borrowed = true;
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : plus donnée par l'autre chaîne", pos_is(&v, false, "source_chain", 1005));
    ctx.borrowed = false;
    /* L'heure murale peut sauter dans un sens ou dans l'autre : elle ne compte pas. */
    live[0].last_ms = INT64_MAX / 2;
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : heure murale reculée, défaut vu", pos_is(&v, false, "stale", 1005));
    live[0].last_ms = 1;
    v = verdict(&tx, &p, 0, &with5, &none, base + 1000);
    CHECK("position : heure murale avancée, pas de défaut", pos_is(&v, true, nullptr, 1005) && v.age_ms == 1000);
    live[0].last_ms = 99000;

    /* Récepteur qui envoie sa 1005 rarement : rythme inconnu, puis connu, puis nettement dépassé. */
    ctx.gap[0] = 0;
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_ONCE_MS);
    CHECK("position : une seule venue, pas d'alerte", pos_is(&v, true, nullptr, 1005) && v.age_ms == ST_RTCM_POS_ONCE_MS);
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_ONCE_MS + 1);
    CHECK("position : une seule venue, délai dépassé", pos_is(&v, false, "stale", 1005));
    ctx.gap[0] = 600000;
    v = verdict(&tx, &p, 0, &with5, &none, base + 600000 * ST_RTCM_POS_MISSED);
    CHECK("position : toutes les 10 minutes, rythme suivi", pos_is(&v, true, nullptr, 1005));
    v = verdict(&tx, &p, 0, &with5, &none, base + 600000 * ST_RTCM_POS_MISSED + 1);
    CHECK("position : toutes les 10 minutes, rythme dépassé", pos_is(&v, false, "stale", 1005));
    /* Position ajoutée par la Station : le rythme est réglé, connu avant le premier intervalle. */
    p.has_station = true;
    p.station.inject_every_s = 300;
    ctx.gap[0] = 0;
    v = verdict(&tx, &p, 0, &with5, &none, base + 300000 * ST_RTCM_POS_MISSED);
    CHECK("position : ajoutée toutes les 300 s, délai suivi", pos_is(&v, true, nullptr, 1005));
    v = verdict(&tx, &p, 0, &with5, &none, base + 300000 * ST_RTCM_POS_MISSED + 1);
    CHECK("position : ajoutée toutes les 300 s, délai dépassé", pos_is(&v, false, "stale", 1005));
    p.station.inject_every_s = 10;
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : ajoutée toutes les 10 s, délai minimal", pos_is(&v, false, "stale", 1005));
    ctx.borrowed = true;
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : réglée sur l'autre chaîne, plus écrite ici", pos_is(&v, false, "stale", 1005));
    ctx.borrowed = false;
    ctx.gap[0] = 600000;
    v = verdict(&tx, &p, 0, &with5, &none, base + 600000 * ST_RTCM_POS_MISSED);
    CHECK("position : réglée, rythme observé plus lent suivi", pos_is(&v, true, nullptr, 1005));
    ctx.gap[0] = 0;
    p.station.inject_every_s = UINT64_MAX;
    v = verdict(&tx, &p, 0, &with5, &none, base + 5000000);
    CHECK("position : délai réglé immense, sans débordement", pos_is(&v, true, nullptr, 1005));
    p.station.inject_every_s = 0;
    p.has_station = false;
    ctx.gap[0] = 10000;

    /* 1006 : hauteur d'antenne réglée, rythme propre à chaque type, deux types à la fois. */
    p.has_station = p.station.has_antenna_height = true;
    p.station.antenna_height_m = 1.5;
    o.keep_types = &only5;
    o.n_keep = 1;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : hauteur réglée, la sortie ne garde que la 1005", pos_is(&v, false, "output_filter", 1006));
    o.keep_types = &only6;
    ctx.since = ST_RTCM_POS_START_MS;
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : hauteur réglée, la 1006 est attendue", pos_is(&v, false, "waiting", 1006));
    ctx.since = 5000000;
    o.keep_types = nullptr;
    o.n_keep = 0;
    p.has_station = p.station.has_antenna_height = false;
    st_rtcm_stat pair[] = {{.type = 1005, .result = ST_RTCM_WRITTEN, .sent = 3, .last_ms = 98000, .mono_ms = base - 1000},
                           {.type = 1006, .result = ST_RTCM_WRITTEN, .sent = 5, .last_ms = 99000, .mono_ms = base}};
    st_rtcm_tx one6 = {.stats = pair + 1, .n = 1, .cap = 1}, both = {.stats = pair, .n = 2, .cap = 2};
    st_rtcm_types with56 = with5;
    st_rtcm_mark(&with56, 1006);
    ctx.gap[1] = 600000;
    v = verdict(&one6, &p, 0, &with6, &none, base + 600000);
    CHECK("position : 1006, son propre rythme", pos_is(&v, true, nullptr, 1006) && v.count == 5);
    ctx.gap[0] = 600000;
    ctx.gap[1] = 10000;
    v = verdict(&one6, &p, 0, &with6, &none, base + 600000);
    CHECK("position : 1006, pas le rythme de la 1005", pos_is(&v, false, "stale", 1006));
    v = verdict(&both, &p, 0, &with56, &none, base + 1000);
    CHECK("position : deux types, le plus récent affiché", pos_is(&v, true, nullptr, 1006) && v.count == 5 &&
                                                         v.last_ms == 99000 && v.age_ms == 1000);
    ctx.gap[0] = 10000;
    pair[0].mono_ms = base - 1000000; /* 1005 arrêtée depuis longtemps, 1006 ratée à l'instant */
    pair[1].result = ST_RTCM_FAILED;
    v = verdict(&both, &p, 0, &with56, &none, base + 1000);
    CHECK("position : un seul des deux types en retard, pas d'alerte", pos_is(&v, false, "pending", 1006));
    pair[0].mono_ms = base; /* l'inverse */
    pair[0].result = ST_RTCM_FAILED;
    pair[1].mono_ms = base - 1000000;
    v = verdict(&both, &p, 0, &with56, &none, base + 1000);
    CHECK("position : la 1006 seule en retard, pas d'alerte", pos_is(&v, false, "pending", 1005));

    /* Le récepteur s'est tu après avoir fonctionné : ce n'est pas le caster qu'il faut regarder. */
    ctx = CTX_DEFAULT;
    live[0].mono_ms = 99000;
    ctx.heard = ctx.obs = ST_RTCM_POS_LIVE_MS + 1;
    v = verdict(&idle, &p, 0, &with5, &none, now);
    CHECK("position : récepteur muet après avoir fonctionné, sortie jamais écrite",
          pos_is(&v, false, "receiver_silent", 1005));
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : récepteur muet, écriture récente", pos_is(&v, false, "receiver_silent", 1005));
    v = verdict(&tx, &p, 0, &with5, &none, 99000 + ST_RTCM_POS_FRESH_MS + ST_RTCM_POS_LIVE_MS + 2);
    CHECK("position : récepteur muet, écritures anciennes", pos_is(&v, false, "receiver_silent", 1005) &&
                                                          v.count == 3);
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : récepteur muet avant toute position", pos_is(&v, false, "receiver_silent", 1005));
    ctx.heard = ctx.obs = ST_RTCM_POS_LIVE_MS;
    ctx.unlinked = true;
    v = verdict(&idle, &p, 0, &with5, &none, now);
    CHECK("position : chaîne encore vivante, caster non joint", pos_is(&v, false, "not_connected", 1005));

    /* Écriture ratée de la 1005 il y a quelques secondes, le reste part : en attente, pas « plus de
     * deux minutes ». Passé le délai, l'alerte revient. */
    ctx = CTX_DEFAULT;
    ctx.since = ctx.linked_for = 5000000;
    live[0] = (st_rtcm_stat){.type = 1005, .result = ST_RTCM_FAILED, .sent = 3, .last_ms = 95000, .mono_ms = base};
    v = verdict(&tx, &p, 0, &with5, &none, base + 5500);
    CHECK("position : écriture ratée récente, en attente", pos_is(&v, false, "pending", 1005) && v.count == 3);
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS);
    CHECK("position : écriture ratée, délai juste atteint", pos_is(&v, false, "pending", 1005));
    v = verdict(&tx, &p, 0, &with5, &none, base + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : écriture ratée, délai dépassé", pos_is(&v, false, "stale", 1005));
    /* Caster ou récepteur revenus après une longue coupure : la position a le temps de repartir. */
    ctx.linked_for = 1000;
    v = verdict(&tx, &p, 0, &with5, &none, base + 3600000);
    CHECK("position : caster revenu après une heure, en attente", pos_is(&v, false, "pending", 1005));
    ctx.linked_for = 5000000;
    ctx.since = 1000;
    v = verdict(&tx, &p, 0, &with5, &none, base + 3600000);
    CHECK("position : récepteur revenu après une heure, en attente", pos_is(&v, false, "pending", 1005));
    live[0] = (st_rtcm_stat){.type = 1005, .result = ST_RTCM_WRITTEN, .sent = 3, .last_ms = 99000, .mono_ms = 99000};
    ctx.linked_for = 100;
    v = verdict(&tx, &p, 0, &with5, &none, 101000);
    CHECK("la session précédente ne confirme pas la nouvelle", !v.sent && v.count == 3);
    /* Jamais écrite sur cette sortie : l'attente part de l'ouverture de la session. */
    ctx.since = 5000000;
    ctx.linked_for = ST_RTCM_POS_FRESH_MS;
    v = verdict(&obs_only, &p, 0, &with5, &none, base);
    CHECK("position : jamais écrite ici, session récente", pos_is(&v, false, "pending", 1005) && !v.count);
    ctx.linked_for = ST_RTCM_POS_FRESH_MS + 1;
    v = verdict(&obs_only, &p, 0, &with5, &none, base);
    CHECK("position : jamais écrite ici, session ancienne", pos_is(&v, false, "stale", 1005) && !v.last_ms && !v.age_ms);
    ctx = CTX_DEFAULT;

    o.enabled = false;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : sortie éteinte", pos_is(&v, false, "output_off", 1005));
    o.enabled = true;
    p.enabled = false;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : chaîne éteinte", pos_is(&v, false, "chain_off", 1005));
}

void c_age_sortie(void);
void c_rtcm_sortie(void)
{
    c_age_sortie();
    rhythm();
    rhythm_replay();
    position();
    legacy("", "111111");
    legacy("keep_types = []", "111111");
    legacy("keep_types = []\ndrop_types = [1005, 1033]", "011101");
    legacy("keep_types = [4072, 1077]", "010101");
    legacy("keep_types = [1077, 1005]\ndrop_types = [1005]", "010001");
    legacy("keep_types = [1006]", "001000");
    bool unique = st_prov_unique();
    st_prov_unique_set(true);
    overlap("0", "[1077,1005]", "[1005]", true);
    overlap("null", "[1077,1005]", "[1005]", false); /* ajout */
    overlap("1", "[1077,1005]", "[1005]", false); /* autre sortie */
    overlap("0", "[1005,1077]", "[1005]", false); /* ordre changé */
    overlap("0", "[1077,1005]", "[1005,1077]", false);
    overlap("0", "[1077,1005,1006]", "[1005]", false);
    st_prov_unique_set(unique);
    rewrite();

    uint16_t drop = 1005;
    st_output o = {.kind = ST_OUT_NTRIP, .enabled = true, .mountpoint = "ESSAI", .drop_types = &drop, .n_drop = 1};
    st_pipeline p = {.id = "base", .enabled = true, .outputs = &o, .n_outputs = 1};
    st_rtcm_types produced = {0}, pending = {0};
    st_rtcm_mark(&produced, 1005);
    st_rtcm_mark(&produced, 1077);
    st_rtcm_mark(&pending, 1077);
    st_rtcm_tx tx = {.current = 1077};
    bool writing = true;
    CHECK("RTCM : dernier octet en attente", !st_rtcm_drained(&tx, &writing, 1, 1200, 1200) && writing && !tx.n);
    sj *r = st_rtcm_output(&tx, &p, 0, &produced, &pending);
    const sj *types = sj_get(r, "types");
    CHECK("RTCM : règle d'exclusion", field(sj_at(types, 0), "state", "excluded") && field(sj_at(types, 0), "reason", "drop"));
    CHECK("RTCM : type jamais produit", field(sj_at(types, 1), "state", "not_produced"));
    CHECK("RTCM : trame incomplète", field(sj_at(types, 3), "state", "pending"));
    sj_free(r);

    CHECK("RTCM : écrit une seule fois après le dernier octet",
          st_rtcm_drained(&tx, &writing, 0, 1300, 1300) && !st_rtcm_drained(&tx, &writing, 0, 1400, 1400) &&
          tx.n == 1 && tx.stats[0].sent == 1 && tx.stats[0].last_ms == 1300 && tx.stats[0].mono_ms == 1300);
    pending = (st_rtcm_types){0};
    r = st_rtcm_output(&tx, &p, 0, &produced, &pending);
    CHECK("RTCM : trame transmise", field(sj_at(sj_get(r, "types"), 3), "state", "sent"));
    sj_free(r);
    writing = true;
    CHECK("RTCM : nouvelle trame en attente", !st_rtcm_drained(&tx, &writing, 8, 1500, 1500));
    writing = false; /* abandon à la coupure */
    st_rtcm_missed(&tx, tx.current, ST_RTCM_FAILED);
    CHECK("RTCM : abandon sans crédit, dernier succès conservé", !st_rtcm_drained(&tx, &writing, 0, 1600, 1600) &&
          tx.stats[0].sent == 1 && tx.stats[0].last_ms == 1300);
    r = st_rtcm_output(&tx, &p, 0, &produced, &pending);
    CHECK("RTCM : après coupure", field(sj_at(sj_get(r, "types"), 3), "state", "unavailable"));
    sj_free(r);
    writing = true;
    CHECK("RTCM : reprise, seul le nouvel envoi compte", st_rtcm_drained(&tx, &writing, 0, 1700, 1700) &&
          tx.stats[0].sent == 2 && tx.stats[0].last_ms == 1700);
    free(tx.stats);
}
