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

void c_rtcm_sortie(void)
{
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
