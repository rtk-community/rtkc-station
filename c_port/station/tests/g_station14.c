/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_intent.rs. Un
 * accusé tiré (opération 2) prend l'intention du journal ouvert s'il en a une : le générateur
 * tient donc le même journal que le banc (h_intent.c), dans son propre dossier, par les
 * fonctions C de correction_intent (parité : oracle). Les enregistrements écrits d'avance sont
 * mis en JSON par st_irecord_json (même parité). */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "st_th_dir.h"
#include "station/st_intent.h"

static const char SHA[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static sj *jint(int64_t v) { return sg_j(v < 0 ? sj_i64(v) : sj_u64((uint64_t)v)); }

static void intent(sg_rng *g, st_intent *a)
{
    static const char *const MP[] = {"MP", "MP", "AUTRE", ""};
    static const int64_t RG[] = {2, 3, 5, 0, -1};
    const char *mp = SG_PICK(g, MP);
    int64_t rg = SG_PICK(g, RG);
    sj *body = sg_j(sj_obj());
    sg_jset(body, "mountpoint", sj_str(mp));
    sg_jset(body, "expected_reference_generation", jint(rg));
    sj *d = sg_j(sj_arr());
    sg_jpush(d, sj_f64(0.01));
    sg_jpush(d, sj_f64(-0.02));
    sg_jpush(d, sj_f64(0.0));
    sg_jset(body, "delta_enu_m", d);
    if (sg_chance(g, 1, 8)) sg_jset(body, "mountpoint", sj_str("X"));
    if (sg_chance(g, 1, 8)) sg_jset(body, "expected_reference_generation", jint(rg + 1));
    static const char *const KEY[] = {
        "550e8400-e29b-41d4-a716-446655440000", "550e8400-e29b-41d4-a716-446655440000", "550E8400E29B41D4A716446655440000",
        "{550e8400-e29b-41d4-a716-446655440000}", "URN:uuid:550e8400-e29b-41d4-a716-446655440000",
        "550e8400-e29b-41d4-a716-44665544000", "pas-une-cl\xc3\xa9", "550e8400_e29b-41d4-a716-446655440000"};
    static const char *const PIPE[] = {"base", "base", "a", ""};
    static const char *const HUB[] = {"https://hub.example.org", "https://hub.example.org", "http://127.0.0.1:8080",
                                      "http://hub.example.org", "ftp://x"};
    static const char *const INST[] = {"inst-1", "inst-1", "inst-2", ""};
    static const int64_t SG[] = {1, 1, 4, -3};
    static const int64_t CR[] = {1700000000000ll, 1700000000000ll, 0, -1};
    static const char *const CS[] = {SHA, SHA, "abc", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"};
    *a = (st_intent){0};
    a->key = strdup(SG_PICK(g, KEY));
    a->pipeline = strdup(SG_PICK(g, PIPE));
    a->hub = strdup(SG_PICK(g, HUB));
    a->instance = strdup(SG_PICK(g, INST));
    a->mountpoint = strdup(mp);
    a->source_generation = SG_PICK(g, SG);
    a->reference_generation = rg;
    a->created_ms = SG_PICK(g, CR);
    a->config_sha256 = strdup(SG_PICK(g, CS));
    const double DE[6][3] = {{0.01, -0.02, 0.0}, {0.01, -0.02, 0.0}, {3.0, 4.0, 0.0},
                             {3.0, 4.0, 0.1},    {NAN, 0.0, 0.0},    {1e-9, 2.5, -1.25}};
    size_t q = (size_t)sg_below(g, 6);
    memcpy(a->delta, DE[q], sizeof a->delta);
    a->body = body;
    if (!a->key || !a->pipeline || !a->hub || !a->instance || !a->mountpoint || !a->config_sha256) sg_panne("mémoire");
}

static sj *ack(sg_rng *g, const st_intent *it)
{
    sj *v = sg_j(sj_obj());
    sg_jset(v, "accepted", sj_bool(true));
    sg_jset(v, "applied", sj_bool(false));
    sg_jset(v, "kind", sj_str("reference_change"));
    sg_jset(v, "mountpoint", sj_str(it->mountpoint));
    sg_jset(v, "declaration_id", sj_u64(5));
    sg_jset(v, "reference_generation", jint(it->reference_generation));
    if (sg_chance(g, 1, 5)) sg_jset(v, "accepted", sj_bool(false));
    if (sg_chance(g, 1, 6)) sg_jset(v, "mountpoint", sj_str("AUTRE"));
    return v;
}

static void put_intent(sb_t *i, const st_intent *a)
{
    sb_xs(i, a->key);
    sb_xs(i, a->pipeline);
    sb_xs(i, a->hub);
    sb_xs(i, a->instance);
    sb_xs(i, a->mountpoint);
    sb_i(i, a->source_generation);
    sb_i(i, a->reference_generation);
    sb_i(i, a->created_ms);
    sb_xs(i, a->config_sha256);
    for (int k = 0; k < 3; k++) sb_f(i, a->delta[k]);
    sg_sb_json(i, a->body);
}

static void ecrit(const char *p, const char *t, size_t n, mode_t m)
{
    FILE *f = fopen(p, "wb");
    if (!f) sg_panne("écriture du journal d'essai");
    if (n) fwrite(t, 1, n, f);
    fclose(f);
    if (chmod(p, m) != 0) sg_panne("droits du journal d'essai");
}

static void journal(sg_rng *g)
{
    char dir[256];
    th_fresh_dir(dir, sizeof dir, "gen-intent");
    char d[512], name[65], p[700];
    snprintf(d, sizeof d, "%s/correction-intents", dir);
    st_digest_hex("base", 4, name);
    for (int c = 0; c < 3000; c++) {
        th_rm_rf(dir);
        mkdir(dir, 0755);
        sb_t i = {0};
        uint64_t prep = sg_below(g, 12);
        sb_u(&i, prep);
        if (prep >= 1) {
            mkdir(d, 0700);
            chmod(d, prep == 1 ? 0755 : 0700);
        }
        if (prep >= 3) {
            st_irecord rec = {0};
            intent(g, &rec.intent);
            put_intent(&i, &rec.intent);
            static const st_phase PH[] = {ST_PH_PENDING, ST_PH_ACKNOWLEDGED, ST_PH_APPLIED};
            rec.phase = SG_PICK(g, PH);
            if (sg_chance(g, 1, 2)) {
                rec.ack = sg_j(sj_obj());
                sg_jset(rec.ack, "x", sj_u64(1));
            }
            ge_ds rj = {0};
            st_irecord_json(&rj, &rec);
            sj *rv = sg_j(sj_parse(rj.s, rj.len));
            char sha[65];
            st_digest_hex(rj.s, rj.len, sha);
            sg_txt t = {0};
            sg_cat_n(&t, "", 0);
            const char *r = rj.s ? rj.s : "";
            switch (prep) {
            case 3:
                sg_catf(&t, "{\"version\":1,\"record\":%s,\"sha256\":\"%s\"}", r, sha);
                break;
            case 4:
                sg_catf(&t, "{\"version\":1,\"record\":%s,\"sha256\":\"%064d\"}", r, 0);
                break;
            case 5:
                sg_catf(&t, "{\"version\":2,\"record\":%s,\"sha256\":\"%s\"}", r, sha);
                break;
            case 6: {
                sg_txt w = {0};
                sg_jtexte(&w, rv, false);
                sg_catf(&t, "[1,%s,\"%s\"]", sg_str(&w), sha);
                sg_free(&w);
                break;
            }
            case 7:
                sg_catf(&t, "{\"version\":1,\"record\":%s,\"sha256\":\"%s\",\"x\":1}", r, sha);
                break;
            case 8: {
                sg_txt w = {0};
                sg_jtexte(&w, rv, true);
                sg_catf(&t, "{\"version\":1, \"record\":%s , \"sha256\":\"%s\"}", sg_str(&w), sha);
                sg_free(&w);
                break;
            }
            case 9:
                sg_cat(&t, "{\"version\":1");
                break;
            case 10: {
                sg_catf(&t, "{\"version\":1,\"record\":%s,\"sha256\":\"%s\",\"pad\":\"", r, sha);
                for (int z = 0; z < 17000; z++) sg_cat(&t, "x");
                sg_cat(&t, "\"}");
                break;
            }
            default:
                sg_catf(&t, "{\"version\":1,\"version\":1,\"record\":%s,\"sha256\":\"%s\"}", r, sha);
                break;
            }
            gs_xt(&i, &t);
            snprintf(p, sizeof p, "%s/%s.json", d, name);
            mode_t mode = sg_chance(g, 1, 10) ? 0644 : 0600;
            ecrit(p, t.s, t.n, mode);
            sb_u(&i, mode);
            const char *lk = sg_chance(g, 1, 2) ? "1" : "";
            sb_xs(&i, lk);
            snprintf(p, sizeof p, "%s/%s.lock", d, name);
            ecrit(p, lk, strlen(lk), 0600);
            sg_free(&t);
            sj_free(rv);
            ge_ds_free(&rj);
            st_intent_free(&rec.intent);
            sj_free(rec.ack);
        } else if (prep == 2) {
            bool l = sg_chance(g, 1, 2);
            sb_b(&i, l);
            if (l) {
                snprintf(p, sizeof p, "%s/%s.lock", d, name);
                ecrit(p, "1", 1, 0600);
            }
        }
        int64_t nop = sg_range(g, 1, 6);
        sb_i(&i, nop);
        st_ijournal j = {.lock = -1, .dir = -1};
        bool have = false;
        for (int64_t k = 0; k < nop; k++) {
            uint64_t op = sg_below(g, 6);
            sb_u(&i, op);
            ge_ds e = {0};
            int r;
            switch (op) {
            case 0:
            case 5: {
                if (have) st_ijournal_close(&j);
                have = false;
                const char *pipe = op == 5 ? "a" : "base";
                sb_xs(&i, pipe);
                r = st_ijournal_open(&j, dir, pipe, &e);
                if (r == -2) sg_panne("mémoire (journal d'intention)");
                have = r == 0;
                break;
            }
            case 1: {
                st_intent a;
                intent(g, &a);
                put_intent(&i, &a);
                if (have && st_ijournal_begin(&j, &a, &e) == -2) sg_panne("mémoire (begin)");
                st_intent_free(&a);
                break;
            }
            case 2: {
                st_intent tmp;
                bool propre = !(have && j.has_record); /* intention tirée faute d'enregistrement */
                if (propre) intent(g, &tmp);
                sj *a = ack(g, propre ? &tmp : &j.record.intent);
                if (propre) st_intent_free(&tmp);
                sg_sb_json(&i, a);
                if (have && st_ijournal_acknowledge(&j, a, &e) == -2) sg_panne("mémoire (acknowledge)");
                sj_free(a);
                break;
            }
            case 3:
                if (have && st_ijournal_applied(&j, &e) == -2) sg_panne("mémoire (applied)");
                break;
            default: {
                st_ijournal j2;
                r = st_ijournal_open(&j2, dir, "base", &e);
                if (r == -2) sg_panne("mémoire (journal d'intention)");
                if (r == 0) st_ijournal_close(&j2);
                break;
            }
            }
            ge_ds_free(&e);
        }
        if (have) st_ijournal_close(&j);
        gs_cas("st_intent_journal", &i);
        sg_sb_free(&i);
    }
    th_rm_rf(dir);
}

void gs_intent(void)
{
    sg_rng g = {0x1D7Eull};
    journal(&g);
    for (int k = 0; k < 6000; k++) {
        st_intent a, b;
        intent(&g, &a);
        if (sg_chance(&g, 1, 2)) {
            if (!st_intent_clone(&b, &a)) sg_panne("mémoire");
        } else {
            intent(&g, &b);
        }
        if (sg_chance(&g, 1, 4)) b.delta[sg_below(&g, 3)] += 1e-12;
        static const int64_t DN[] = {0, 1000, -1, 86100000, 86099999, INT64_MAX};
        int64_t now = (int64_t)((uint64_t)a.created_ms + (uint64_t)SG_PICK(&g, DN));
        static const char *const LK[] = {"l-1", "l-2"};
        const char *lookup = SG_PICK(&g, LK);
        sb_t i = {0};
        put_intent(&i, &a);
        put_intent(&i, &b);
        sb_i(&i, now);
        sb_xs(&i, lookup);
        int64_t obs = 1700000000000ll + sg_range(&g, -1000, 40000);
        time_t ts = (time_t)(obs / 1000);
        struct tm tm;
        gmtime_r(&ts, &tm);
        char at[96];
        snprintf(at, sizeof at, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                 tm.tm_min, tm.tm_sec, (int)(obs % 1000));
        sj *reply = sg_j(sj_obj());
        sg_jset(reply, "time_scale", sj_str("UTC"));
        sg_jset(reply, "stale_after_s", sj_u64(300));
        sg_jset(reply, "observed_at_utc", sj_str(at));
        sg_jset(reply, "key", sj_str(a.key));
        sg_jset(reply, "kind", sj_str("reference_change"));
        sg_jset(reply, "state", sj_str("committed"));
        sg_jset(reply, "lookup_id", sj_str(lookup));
        sg_jset(reply, "hub_instance_id", sj_str(a.instance));
        sg_jset(reply, "source_generation", jint(a.source_generation));
        sg_jset(reply, "reference_generation", jint(a.reference_generation));
        {
            sg_txt bt = {0};
            sg_jtexte(&bt, a.body, false);
            char h[65];
            st_digest_hex(sg_str(&bt), bt.n, h);
            sg_jset(reply, "body_sha256", sj_str(h));
            sg_free(&bt);
        }
        sg_jset(reply, "status_code", sj_u64(202));
        sg_jset(reply, "result", ack(&g, &a));
        if (sg_chance(&g, 1, 4)) {
            static const char *const K[] = {"key", "kind", "state", "lookup_id", "hub_instance_id", "source_generation",
                                            "status_code", "body_sha256", "time_scale"};
            const char *kk = SG_PICK(&g, K);
            sj *v;
            switch (sg_below(&g, 4)) {
            case 0: v = sj_str("x"); break;
            case 1: v = sj_u64(203); break;
            case 2: v = sj_null(); break;
            default: v = sj_u64(1); break;
            }
            sg_jset(reply, kk, v);
        }
        int64_t rnow = 1700000000000ll + sg_range(&g, 0, 40000);
        sg_sb_json(&i, reply);
        sb_i(&i, rnow);
        gs_cas("st_intent_pure", &i);
        sg_sb_free(&i);
        sj_free(reply);
        st_intent_free(&a);
        st_intent_free(&b);
    }
    for (int k = 0; k < 500; k++) {
        uint8_t b[70];
        size_t n = (size_t)(k % 70);
        sg_bytes(&g, b, n);
        sb_t i = {0};
        sb_x(&i, b, n);
        gs_cas("st_digest", &i);
        sg_sb_free(&i);
    }
}
