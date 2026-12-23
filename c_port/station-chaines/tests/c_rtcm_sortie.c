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

/* État de la chaîne vu par le verdict : dernière trame et dernière position sorties il y a
 * `ctx_made_ago` et `ctx_pos_ago` millisecondes, types reçus du récepteur `ctx_received`. */
static const st_rtcm_types *ctx_received;
static int64_t ctx_made_ago = 500, ctx_pos_ago = 500;
static st_rtcm_pos verdict(const st_rtcm_tx *tx, const st_pipeline *p, size_t index, const st_rtcm_types *produced,
                           const st_rtcm_types *pending, int64_t now)
{
    st_rtcm_pos_ctx c = {.produced = produced, .pending = pending, .received = ctx_received,
                         .made_ms = now - ctx_made_ago, .pos_ms = now - ctx_pos_ago};
    return st_rtcm_position(tx, p, index, &c, now);
}

static void position(void)
{
    uint16_t msm[] = {1077, 1087}, only5 = 1005, only6 = 1006;
    st_output o = {.kind = ST_OUT_NTRIP, .enabled = true, .mountpoint = "ESSAI3"};
    st_pipeline p = {.id = "base", .enabled = true, .outputs = &o, .n_outputs = 1};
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
    st_rtcm_stat live[] = {{.type = 1005, .result = ST_RTCM_WRITTEN, .sent = 3, .last_ms = 99000},
                           {.type = 1077, .result = ST_RTCM_WRITTEN, .sent = 90, .last_ms = 100000}};
    st_rtcm_tx idle = {0}, tx = {.stats = live, .n = 2, .cap = 2}, obs_only = {.stats = live + 1, .n = 1, .cap = 1};
    int64_t now = 100500;

    st_rtcm_pos v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : envoyée, type et dernière écriture", pos_is(&v, true, nullptr, 1005) && v.count == 3 &&
                                                          v.last_ms == 99000 && !st_rtcm_pos_setting(&v));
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
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : un des deux types suffit", pos_is(&v, false, "no_data", 1006) && !st_rtcm_pos_setting(&v));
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
    ctx_received = &recv5;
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
    ctx_received = nullptr;
    p.has_station = true;
    p.drop_types = nullptr;
    p.n_drop = 0;

    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : réglée mais pas encore ajoutée", pos_is(&v, false, "no_observations", 1005));
    p.has_station = false;
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : non réglée, absente du récepteur", pos_is(&v, false, "not_declared", 1005) &&
                                                       !st_rtcm_pos_setting(&v));
    v = verdict(&idle, &p, 0, &none, &none, now);
    CHECK("position : le récepteur ne donne rien", pos_is(&v, false, "no_data", 1005));
    v = verdict(&idle, &p, 0, &with5, &none, now);
    CHECK("position : rien n'est écrit vers le caster", pos_is(&v, false, "not_connected", 1005));
    v = verdict(&obs_only, &p, 0, &with5, &wait5, now);
    CHECK("position : trame en attente", pos_is(&v, false, "pending", 1005));
    v = verdict(&tx, &p, 0, &with5, &none, 99000 + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : écritures arrêtées partout", pos_is(&v, false, "not_connected", 1005) && v.count == 3);
    live[1].last_ms = 99000 + ST_RTCM_POS_FRESH_MS;
    v = verdict(&tx, &p, 0, &with5, &none, 99000 + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : plus écrite alors que le reste part", pos_is(&v, false, "stale", 1005) && v.last_ms == 99000);
    live[0].result = ST_RTCM_OSNMA;
    v = verdict(&tx, &p, 0, &with5, &none, 99000 + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : retenue par le contrôle OSNMA", pos_is(&v, false, "osnma", 1005));
    live[0].result = ST_RTCM_WRITTEN;

    /* Le récepteur s'est tu après avoir fonctionné : ce n'est pas le caster qu'il faut regarder. */
    ctx_made_ago = ST_RTCM_POS_LIVE_MS + 1;
    v = verdict(&idle, &p, 0, &with5, &none, now);
    CHECK("position : récepteur muet après avoir fonctionné, sortie jamais écrite",
          pos_is(&v, false, "receiver_silent", 1005));
    v = verdict(&tx, &p, 0, &with5, &none, 99000 + ST_RTCM_POS_FRESH_MS + ST_RTCM_POS_LIVE_MS + 2);
    CHECK("position : récepteur muet, écritures anciennes", pos_is(&v, false, "receiver_silent", 1005) &&
                                                          v.count == 3);
    v = verdict(&obs_only, &p, 0, &obs, &none, now);
    CHECK("position : récepteur muet avant toute position", pos_is(&v, false, "receiver_silent", 1005));
    ctx_made_ago = ST_RTCM_POS_LIVE_MS;
    v = verdict(&idle, &p, 0, &with5, &none, now);
    CHECK("position : chaîne encore vivante, caster non joint", pos_is(&v, false, "not_connected", 1005));
    ctx_made_ago = 500;

    /* Écriture ratée de la 1005 il y a quelques secondes, le reste part : en attente, pas « plus de
     * deux minutes ». Passé le délai, l'alerte revient. */
    live[0] = (st_rtcm_stat){.type = 1005, .result = ST_RTCM_FAILED, .sent = 3, .last_ms = 95000};
    live[1].last_ms = 100000;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : écriture ratée récente, en attente", pos_is(&v, false, "pending", 1005) && v.count == 3);
    live[1].last_ms = 95000 + ST_RTCM_POS_FRESH_MS;
    v = verdict(&tx, &p, 0, &with5, &none, 95000 + ST_RTCM_POS_FRESH_MS);
    CHECK("position : écriture ratée, délai juste atteint", pos_is(&v, false, "pending", 1005));
    v = verdict(&tx, &p, 0, &with5, &none, 95000 + ST_RTCM_POS_FRESH_MS + 1);
    CHECK("position : écriture ratée, délai dépassé", pos_is(&v, false, "stale", 1005));
    live[0] = (st_rtcm_stat){.type = 1005, .result = ST_RTCM_WRITTEN, .sent = 3, .last_ms = 99000};
    live[1].last_ms = 100000;
    /* Jamais écrite sur cette sortie : l'ancienneté est celle de sa dernière sortie de la chaîne. */
    ctx_pos_ago = ST_RTCM_POS_FRESH_MS;
    v = verdict(&obs_only, &p, 0, &with5, &none, now);
    CHECK("position : jamais écrite ici, produite récemment", pos_is(&v, false, "pending", 1005) && !v.count);
    ctx_pos_ago = ST_RTCM_POS_FRESH_MS + 1;
    v = verdict(&obs_only, &p, 0, &with5, &none, now);
    CHECK("position : jamais écrite ici, plus produite", pos_is(&v, false, "stale", 1005) && !v.last_ms);
    ctx_pos_ago = 500;

    o.enabled = false;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : sortie éteinte", pos_is(&v, false, "output_off", 1005));
    o.enabled = true;
    p.enabled = false;
    v = verdict(&tx, &p, 0, &with5, &none, now);
    CHECK("position : chaîne éteinte", pos_is(&v, false, "chain_off", 1005));
}

void c_rtcm_sortie(void)
{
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
    CHECK("RTCM : dernier octet en attente", !st_rtcm_drained(&tx, &writing, 1, 1200) && writing && !tx.n);
    sj *r = st_rtcm_output(&tx, &p, 0, &produced, &pending);
    const sj *types = sj_get(r, "types");
    CHECK("RTCM : règle d'exclusion", field(sj_at(types, 0), "state", "excluded") && field(sj_at(types, 0), "reason", "drop"));
    CHECK("RTCM : type jamais produit", field(sj_at(types, 1), "state", "not_produced"));
    CHECK("RTCM : trame incomplète", field(sj_at(types, 3), "state", "pending"));
    sj_free(r);

    CHECK("RTCM : écrit une seule fois après le dernier octet",
          st_rtcm_drained(&tx, &writing, 0, 1300) && !st_rtcm_drained(&tx, &writing, 0, 1400) &&
          tx.n == 1 && tx.stats[0].sent == 1 && tx.stats[0].last_ms == 1300);
    pending = (st_rtcm_types){0};
    r = st_rtcm_output(&tx, &p, 0, &produced, &pending);
    CHECK("RTCM : trame transmise", field(sj_at(sj_get(r, "types"), 3), "state", "sent"));
    sj_free(r);
    writing = true;
    CHECK("RTCM : nouvelle trame en attente", !st_rtcm_drained(&tx, &writing, 8, 1500));
    writing = false; /* abandon à la coupure */
    st_rtcm_missed(&tx, tx.current, ST_RTCM_FAILED);
    CHECK("RTCM : abandon sans crédit, dernier succès conservé", !st_rtcm_drained(&tx, &writing, 0, 1600) &&
          tx.stats[0].sent == 1 && tx.stats[0].last_ms == 1300);
    r = st_rtcm_output(&tx, &p, 0, &produced, &pending);
    CHECK("RTCM : après coupure", field(sj_at(sj_get(r, "types"), 3), "state", "unavailable"));
    sj_free(r);
    writing = true;
    CHECK("RTCM : reprise, seul le nouvel envoi compte", st_rtcm_drained(&tx, &writing, 0, 1700) &&
          tx.stats[0].sent == 2 && tx.stats[0].last_ms == 1700);
    free(tx.stats);
}
