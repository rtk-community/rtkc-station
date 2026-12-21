/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_reecriture.rs
 * (correction::rewrite_config, advice::find_patch, rewrite_config, journal). Les correctifs
 * (`Patch`) sont écrits en JSON et décrits par les fonctions C de advice, dont la parité vient de
 * l'oracle. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include "station/st_advice.h"

static void texte_station(sg_rng *g, size_t k, sg_txt *t)
{
    const gs_liste *fx = gs_fixtures();
    sg_cat_n(t, "", 0);
    size_t m = k % 9;
    if (m == 0 && fx->n) {
        const sg_txt *f = &fx->v[k / 9 % fx->n];
        sg_cat_n(t, sg_str(f), f->n);
    } else if (m == 1) {
        sg_txt d = {0};
        gs_tedit_doc_station(g, false, &d);
        gs_toml_alterer(g, sg_str(&d), d.n, t);
        sg_free(&d);
    } else if (m == 2) {
        gs_tedit_doc_station(g, false, t);
    } else {
        gs_tedit_doc_station(g, true, t);
    }
}

static double r_coord(sg_rng *g, double m)
{
    switch (sg_below(g, 30)) {
    case 0:
        return sg_f64_any(g);
    case 1: {
        const double P[] = {sg_bits(0x7ff8000000000000ull), sg_bits(0x7ff0000000000000ull), 0.0, -0.0, 1e300};
        return SG_PICK(g, P);
    }
    case 2:
        return round(sg_f64_in(g, m) * 1e4) / 1e4;
    default:
        return sg_f64_in(g, m);
    }
}

static void patch_json(sb_t *i, const st_patch *p)
{
    sj *v = sg_j(st_patch_to_json(p));
    sg_sb_json(i, v);
    sj_free(v);
}

static sj *types(sg_rng *g)
{
    sj *a = sg_j(sj_arr());
    uint64_t n = sg_below(g, 5);
    for (uint64_t k = 0; k < n; k++) {
        sj *v;
        switch (sg_below(g, 13)) {
        case 0: v = sj_u64(1004); break;
        case 1: v = sj_u64(1012); break;
        case 2: v = sj_u64(1230); break;
        case 3: v = sj_u64(1005); break;
        case 4: v = sj_u64(1033); break;
        case 5: v = sj_u64(1300); break;
        case 6: v = sj_u64(1001); break;
        case 7: v = sj_u64(1299); break;
        case 8: v = sj_u64(65535); break;
        case 9: v = sj_u64(65536); break;
        case 10: v = sj_i64(-1); break;
        case 11: v = sj_f64(1004.0); break;
        default: v = sj_str("1004"); break;
        }
        sg_jpush(a, v);
    }
    return a;
}

static sj *obj_op(const char *op)
{
    sj *o = sg_j(sj_obj());
    sg_jset(o, "op", sj_str(op));
    return o;
}

static sj *station_patch(sg_rng *g)
{
    switch (sg_below(g, 12)) {
    case 0: {
        static const char *const V[] = {"aligned", "biais", ""};
        sj *o = obj_op("glonass_biases");
        sg_jset(o, "value", sj_str(SG_PICK(g, V)));
        return o;
    }
    case 1: {
        sj *o = obj_op("glonass_biases");
        sg_jset(o, "value", sj_u64(1));
        return o;
    }
    case 2:
        return obj_op("drop_types");
    case 3: {
        sj *o = obj_op("drop_types");
        sg_jset(o, "types", types(g));
        sg_jset(o, "extra", sj_u64(1));
        return o;
    }
    case 4: {
        static const char *const V[] = {"rm_rf", "Drop_types", "", "glonass"};
        sj *o = obj_op(SG_PICK(g, V));
        sg_jset(o, "path", sj_str("/"));
        return o;
    }
    case 5: {
        sj *a = sg_j(sj_arr());
        sg_jpush(a, sj_str("drop_types"));
        sg_jpush(a, types(g));
        return a;
    }
    case 6: {
        sj *a = sg_j(sj_arr());
        sg_jpush(a, sj_str("glonass_biases"));
        sg_jpush(a, sj_str("aligned"));
        return a;
    }
    case 7: {
        sj *a;
        switch (sg_below(g, 8)) {
        case 0:
            a = sg_j(sj_arr());
            sg_jpush(a, sj_str("drop_types"));
            return a;
        case 1: {
            a = sg_j(sj_arr());
            sg_jpush(a, sj_str("drop_types"));
            sj *b = sg_j(sj_arr());
            sg_jpush(b, sj_u64(1004));
            sg_jpush(a, b);
            sg_jpush(a, sj_u64(1));
            return a;
        }
        case 2: {
            a = sg_j(sj_arr());
            sg_jpush(a, sj_u64(0));
            sj *b = sg_j(sj_arr());
            sg_jpush(b, sj_u64(1004));
            sg_jpush(a, b);
            return a;
        }
        case 3: {
            a = sg_j(sj_obj());
            sg_jset(a, "op", sj_u64(0));
            sj *b = sg_j(sj_arr());
            sg_jpush(b, sj_u64(1004));
            sg_jset(a, "types", b);
            return a;
        }
        case 4:
            return sg_j(sj_null());
        case 5:
            return sg_j(sj_str("drop_types"));
        case 6: {
            a = sg_j(sj_obj());
            sj *b = sg_j(sj_arr());
            sg_jpush(b, sj_u64(1004));
            sg_jset(a, "types", b);
            return a;
        }
        default:
            return sg_j(sj_obj());
        }
    }
    default: {
        sj *o = obj_op("drop_types");
        sg_jset(o, "types", types(g));
        return o;
    }
    }
}

void gs_reecriture(void)
{
    sg_rng g = {0xC0ECull};
    for (size_t k = 0; k < 4000; k++) {
        sg_txt text = {0};
        texte_station(&g, k, &text);
        static const char *const P[] = {"base", "base", "a", "b", "zz", "\xc3\xa9"};
        const char *pipe = SG_PICK(&g, P);
        uint64_t mode = sg_below(&g, 8);
        bool he = mode == 1 || mode == 2 || mode == 3 || mode == 4;
        bool hl = mode == 1 || mode >= 5;
        double e[3], l[3];
        e[0] = 4.2e6 + r_coord(&g, 1e5);
        e[1] = 1.7e5 + r_coord(&g, 1e5);
        e[2] = 4.78e6 + r_coord(&g, 1e5);
        l[0] = r_coord(&g, 90.0);
        l[1] = r_coord(&g, 180.0);
        l[2] = r_coord(&g, 3000.0);
        sb_t i = {0};
        gs_xt(&i, &text);
        sb_xs(&i, pipe);
        sb_b(&i, he);
        for (int q = 0; q < 3; q++) sb_f(&i, e[q]);
        sb_b(&i, hl);
        for (int q = 0; q < 3; q++) sb_f(&i, l[q]);
        gs_cas("st_correction_rewrite", &i);
        sg_sb_free(&i);
        sg_free(&text);
    }
    sg_rng a = {0xAD71ull};
    static const char *const CODES[] = {"glonass_bias_missing", "legacy_obs_duplicate", "x", "antenna_generic"};
    for (int k = 0; k < 6000; k++) {
        uint64_t n = sg_below(&a, 5);
        sj *f = sg_j(sj_arr());
        for (uint64_t q = 0; q < n; q++) {
            sj *e = sg_j(sj_obj());
            sg_jset(e, "code", sj_str(SG_PICK(&a, CODES)));
            if (sg_chance(&a, 4, 5)) sg_jset(e, "station_patch", station_patch(&a));
            if (sg_chance(&a, 1, 15)) sg_jset(e, "code", sj_u64(5));
            sg_jpush(f, e);
        }
        sj *v;
        switch (sg_below(&a, 15)) {
        case 0:
            v = sg_j(sj_obj());
            sg_jset(v, "findings", sj_str("x"));
            sj_free(f);
            break;
        case 1:
            v = sg_j(sj_arr());
            sj_free(f);
            break;
        default:
            v = sg_j(sj_obj());
            sg_jset(v, "findings", f);
            break;
        }
        const char *code = SG_PICK(&a, CODES);
        static const char *const MP[] = {"MABASE", "\xc3\xa9", ""};
        const char *mp = SG_PICK(&a, MP);
        sb_t i = {0};
        sg_sb_json(&i, v);
        sb_xs(&i, code);
        sb_xs(&i, mp);
        gs_cas("st_advice_find", &i);
        sg_sb_free(&i);
        sj_free(v);
    }
    size_t k = 0;
    for (int n = 0; n < 4000; n++) {
        k++;
        sg_txt text = {0};
        texte_station(&a, k, &text);
        static const char *const P[] = {"base", "base", "a", "b", "zz"};
        static const char *const MP[] = {"MABASE", "MABASE", "AUTRE", "NULLE"};
        const char *pipe = SG_PICK(&a, P);
        const char *mp = SG_PICK(&a, MP);
        bool master = sg_chance(&a, 1, 2);
        st_patch p = {0};
        uint16_t ty[4];
        if (sg_chance(&a, 1, 2)) {
            static const char *const V[] = {"aligned", "aligned", "aligned", "x"};
            p.glonass = true;
            p.value = (char *)SG_PICK(&a, V);
        } else {
            uint64_t nt = sg_below(&a, 4);
            static const uint16_t T[] = {1004, 1012, 1230, 1077, 1005, 1300};
            for (uint64_t q = 0; q < nt; q++) ty[q] = SG_PICK(&a, T);
            p.types = ty;
            p.n = (size_t)nt;
        }
        sb_t i = {0};
        gs_xt(&i, &text);
        sb_b(&i, master);
        sb_xs(&i, pipe);
        sb_xs(&i, mp);
        patch_json(&i, &p);
        gs_cas("st_advice_rewrite", &i);
        sg_sb_free(&i);
        sg_free(&text);
    }
    for (int q = 0; q < 1000; q++) {
        uint64_t nj = sg_below(&a, 4);
        sb_t i = {0};
        sb_b(&i, sg_chance(&a, 1, 3));
        sb_u(&i, nj);
        for (uint64_t z = 0; z < nj; z++) {
            static const char *const P[] = {"base", "\xc3\xa9"};
            static const char *const C[] = {"glonass_bias_missing", "x\"y"};
            const char *pipe = SG_PICK(&a, P);
            const char *code = SG_PICK(&a, C);
            st_patch p = {0};
            uint16_t ty[2] = {1004, 1012};
            if (sg_chance(&a, 1, 2)) {
                p.glonass = true;
                p.value = (char *)"aligned";
            } else {
                p.types = ty;
                p.n = 2;
            }
            ge_ds what = {0};
            st_patch_describe(&what, &p, "MP");
            static const char *const B[] = {"/a/station.toml.avant-conseil-1", "b", "/", ".."};
            const char *backup = SG_PICK(&a, B);
            sb_xs(&i, pipe);
            sb_xs(&i, code);
            patch_json(&i, &p);
            sb_x(&i, what.s ? what.s : "", what.len);
            sb_xs(&i, backup);
            ge_ds_free(&what);
        }
        sb_u(&i, sg_below(&a, 6));
        gs_cas("st_advice_journal", &i);
        sg_sb_free(&i);
    }
}
