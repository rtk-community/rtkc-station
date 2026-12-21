/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle de l'appairage (oracle-station-appairage), sans Rust (sortie
 * du Rust, étape 5 : c_port/station/gel-oracles/LISEZ-MOI.md). Refait, octet pour octet, la colonne
 * des entrées de l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de tok.rs, gen.rs
 * de oracle-station). Les entrées que l'oracle tire d'une fonction (clé publique ed25519 d'une
 * graine, signature, `Config::parse`) sont calculées par le C : une entrée différente changerait la
 * somme figée des entrées.
 *
 *   GC_GEL_GENERER=<entrées> test_station_appairage /dev/null
 *   ST_GEL_SEULS=code,session,config,enroll : seulement ces parties (comme ST_ORACLE_SEULS) */
#define _POSIX_C_SOURCE 200809L
#include "st_test/sgel_json.h"

#include "station/st_appairage.h"

static sg_sortie O;

static void b64_piece(sg_rng *g, size_t n, sg_txt *out)
{
    uint8_t b[128];
    sg_bytes(g, b, n);
    sg_txt s = {0};
    sg_b64(&s, b, n);
    switch (sg_below(g, 12)) {
    case 0:
        sg_cat(&s, "=");
        break;
    case 1:
        if (s.n) s.s[--s.n] = 0;
        break;
    case 2:
        if (s.n) s.s[0] = '-';
        break;
    case 3:
        while (s.n && s.s[s.n - 1] == '=') s.s[--s.n] = 0;
        break;
    case 4:
        if (s.n > 2) {
            size_t l = s.n;
            while (l && s.s[l - 1] == '=') l--;
            size_t i = l - 1;
            s.s[i] = s.s[i] == 'A' ? 'B' : 'A';
        }
        break;
    default:
        break;
    }
    sg_cat_n(out, sg_str(&s), s.n);
    sg_free(&s);
}

static void fp_of(sg_rng *g, sg_txt *t)
{
    uint8_t b[32];
    sg_bytes(g, b, 32);
    switch (sg_below(g, 8)) {
    case 0:
        sg_hex(t, b, 32, true, ":");
        break;
    case 1:
        sg_hex(t, b, 32, false, ":");
        break;
    case 2:
        sg_hex(t, b, 32, true, nullptr);
        break;
    case 3:
        sg_chaine(g, 70, t);
        break;
    case 4: {
        static const char *const R[] = {"g", ":", " ", "\xc3\xa9"};
        sg_txt s = {0};
        sg_hex(&s, b, 32, false, nullptr);
        size_t i = (size_t)sg_below(g, 64);
        const char *r = SG_PICK(g, R);
        sg_cat_n(t, s.s, i);
        sg_cat(t, r);
        sg_cat_n(t, s.s + i + 1, s.n - i - 1);
        sg_free(&s);
        break;
    }
    case 5: {
        static const char *const S[] = {":", "-", "::"};
        sg_hex(t, b, 32, false, SG_PICK(g, S));
        break;
    }
    case 6:
        sg_hex(t, b, 31, false, nullptr);
        sg_cat(t, ":");
        break;
    default:
        sg_hex(t, b, 32, false, nullptr);
    }
}

static void pub_of(sg_rng *g, sg_txt *t)
{
    static const size_t N[] = {31, 32, 33, 0};
    switch (sg_below(g, 6)) {
    case 0:
        sg_chaine(g, 20, t);
        break;
    case 1: {
        size_t n = SG_PICK(g, N);
        sg_cat(t, "ed25519:");
        b64_piece(g, n, t);
        break;
    }
    case 2: {
        uint8_t b[32];
        sg_bytes(g, b, 32);
        sg_cat(t, "ED25519:");
        sg_b64(t, b, 32);
        break;
    }
    default:
        sg_cat(t, "ed25519:");
        b64_piece(g, 32, t);
    }
}

static void nonce_of(sg_rng *g, sg_txt *t)
{
    static const size_t N[] = {15, 17, 0, 32};
    switch (sg_below(g, 6)) {
    case 0:
        sg_chaine(g, 26, t);
        break;
    case 1:
        b64_piece(g, SG_PICK(g, N), t);
        break;
    default:
        b64_piece(g, 16, t);
    }
}

/* `HeaderValue::from_bytes` (crate http) : octets visibles, espaces et tabulations. */
static bool header_ok(const sg_txt *t)
{
    for (size_t k = 0; k < t->n; k++) {
        unsigned char c = (unsigned char)t->s[k];
        if (!((c >= 32 && c != 127) || c == '\t')) return false;
    }
    return true;
}

static void code(void)
{
    sg_rng g = {0xA99A1ull};
    sb_t i = {0};
    sg_txt fp = {0}, pk = {0}, sn = {0}, hn = {0};
    for (int k = 0; k < 6000; k++) {
        sg_vide(&fp);
        sg_vide(&pk);
        sg_vide(&sn);
        sg_vide(&hn);
        fp_of(&g, &fp);
        pub_of(&g, &pk);
        nonce_of(&g, &sn);
        if (sg_chance(&g, 1, 8))
            sg_cat_n(&hn, sg_str(&sn), sn.n);
        else
            nonce_of(&g, &hn);
        sb_x(&i, sg_str(&fp), fp.n);
        sb_x(&i, sg_str(&pk), pk.n);
        sb_x(&i, sg_str(&sn), sn.n);
        sb_x(&i, sg_str(&hn), hn.n);
        sg_cas(&O, "sa_code", &i);
    }
    for (int k = 0; k < 2000; k++) {
        sg_vide(&pk);
        pub_of(&g, &pk);
        sb_x(&i, sg_str(&pk), pk.n);
        sg_cas(&O, "sa_pub", &i);
    }
    static const char *const METHODS[] = {"POST", "GET", "post", "PUT"};
    static const char *const PATHS[] = {
        "/api/v1/pairing/pr1.test/confirm",
        "/api/v1/pairing/pr1.x",
        "/api/v1/pairing/pr1.x/reveal",
        "/api/v1/station-enrollment/inv-1/confirm",
        "",
    };
    static const int64_t TS[] = {INT64_MIN, INT64_MAX, 0, -1};
    static const char *const BODIES[] = {"{}", "", "{\"station_nonce\":\"AAAA\"}"};
    static const int64_t DT[] = {-121, -120, 120, 121, 0};
    sg_txt path = {0}, body = {0}, tv = {0}, sv = {0};
    for (int k = 0; k < 3000; k++) {
        st_pair_key key;
        sg_bytes(&g, key.seed, 32);
        const char *method = SG_PICK(&g, METHODS);
        sg_vide(&path);
        if (sg_chance(&g, 1, 6))
            sg_chaine(&g, 12, &path);
        else
            sg_cat(&path, SG_PICK(&g, PATHS));
        int64_t t;
        switch (sg_below(&g, 5)) {
        case 0:
            t = (int64_t)sg_next(&g);
            break;
        case 1:
            t = SG_PICK(&g, TS);
            break;
        default:
            t = 1800000000 + sg_range(&g, -1000, 1000);
        }
        sg_vide(&body);
        if (sg_chance(&g, 1, 3))
            sg_chaine(&g, 40, &body);
        else
            sg_cat(&body, SG_PICK(&g, BODIES));
        sb_x(&i, key.seed, 32);
        sb_xs(&i, method);
        sb_x(&i, sg_str(&path), path.n);
        sb_i(&i, t);
        sb_x(&i, sg_str(&body), body.n);
        sg_cas(&O, "sa_sign", &i);
        /* Signature et clé publique (C, identique au Rust : sommes figées). */
        ge_ds msg = {0}, sig = {0}, pubt = {0};
        if (!st_pair_sign(&key, method, sg_str(&path), t, sg_str(&body), body.n, &msg, &sig)) sg_panne("signature");
        if (!st_pair_key_public(&key, &pubt)) sg_panne("clé publique");
        uint8_t pkraw[32];
        if (!st_pair_parse_pub(pubt.s, pubt.len, pkraw)) sg_panne("clé publique relue");
        bool has_t = true, has_s = true;
        sg_vide(&tv);
        sg_vide(&sv);
        sg_catf(&tv, "%lld", (long long)t);
        sg_cat_n(&sv, sig.s ? sig.s : "", sig.len);
        switch (sg_below(&g, 10)) {
        case 0:
            has_t = false;
            break;
        case 1:
            has_s = false;
            break;
        case 2:
            sg_vide(&tv);
            sg_catf(&tv, " %lld\t", (long long)t);
            break;
        case 3:
            sg_vide(&tv);
            sg_catf(&tv, "+%lld", (long long)t);
            break;
        case 4:
            sg_vide(&sv);
            sg_cat(&sv, " ");
            sg_cat_n(&sv, sig.s ? sig.s : "", sig.len);
            sg_cat(&sv, " ");
            break;
        case 5:
            sg_vide(&sv);
            b64_piece(&g, 64, &sv);
            break;
        case 6: {
            sg_txt c = {0};
            sg_chaine(&g, 6, &c);
            sg_vide(&tv);
            for (size_t q = 0; q < c.n; q++) {
                unsigned char x = (unsigned char)c.s[q];
                if (x >= 0x20 && x != 0x7f) sg_cat_n(&tv, &c.s[q], 1);
            }
            sg_free(&c);
            break;
        }
        case 7:
            sg_vide(&sv);
            sg_cat(&sv, "A\xc3\xa9");
            break;
        default:
            break;
        }
        uint8_t vk[32];
        size_t vkn = 32;
        switch (sg_below(&g, 8)) {
        case 0:
            sg_bytes(&g, vk, 32);
            break;
        case 1:
            sg_bytes(&g, vk, 31);
            vkn = 31;
            break;
        default:
            memcpy(vk, pkraw, 32);
        }
        const char *vmethod = sg_chance(&g, 1, 10) ? "GET" : method;
        bool vb = sg_chance(&g, 1, 10);
        int64_t now;
        switch (sg_below(&g, 4)) {
        case 0:
            now = (int64_t)sg_next(&g);
            break;
        case 1:
            now = (int64_t)((uint64_t)t + (uint64_t)SG_PICK(&g, DT));
            break;
        default:
            now = (int64_t)((uint64_t)t + (uint64_t)sg_range(&g, -200, 200));
        }
        sb_x(&i, vk, vkn);
        sb_xs(&i, vmethod);
        sb_x(&i, sg_str(&path), path.n);
        if (vb)
            sb_xs(&i, "{ }");
        else
            sb_x(&i, sg_str(&body), body.n);
        if (has_t && header_ok(&tv))
            sb_x(&i, sg_str(&tv), tv.n);
        else
            sb_none(&i);
        if (has_s && header_ok(&sv))
            sb_x(&i, sg_str(&sv), sv.n);
        else
            sb_none(&i);
        sb_i(&i, now);
        sg_cas(&O, "sa_verify", &i);
        ge_ds_free(&msg);
        ge_ds_free(&sig);
        ge_ds_free(&pubt);
    }
    sg_free(&fp);
    sg_free(&pk);
    sg_free(&sn);
    sg_free(&hn);
    sg_free(&path);
    sg_free(&body);
    sg_free(&tv);
    sg_free(&sv);
    sg_sb_free(&i);
}

/* ---- session ------------------------------------------------------------------------------ */
static sj *jstr(const sg_txt *t) { return sg_j(sj_strn(sg_str(t), t->n)); }

static void token_of(sg_rng *g, sg_txt *t)
{
    static const size_t N[] = {4092, 4093};
    switch (sg_below(g, 8)) {
    case 0:
        sg_chaine(g, 10, t);
        break;
    case 1:
        sg_cat(t, "st1.");
        sg_chaine(g, 4, t);
        sg_cat(t, " x");
        break;
    case 2: {
        size_t n = SG_PICK(g, N);
        sg_cat(t, "st1.");
        for (size_t q = 0; q < n; q++) sg_cat(t, "a");
        break;
    }
    case 3:
        sg_cat(t, "st1.a\xe3\x80\x80" "b");
        break;
    default: {
        uint64_t a = sg_below(g, 1000);
        uint8_t b[8];
        sg_bytes(g, b, 8);
        sg_catf(t, "st1.%llu.", (unsigned long long)a);
        sg_hex(t, b, 8, false, nullptr);
    }
    }
}

static void mount_of(sg_rng *g, sg_txt *t)
{
    static const size_t N[] = {100, 101};
    static const char *const M[] = {"EXA", "BASE_1", "a-b", "X0", "TEST"};
    switch (sg_below(g, 8)) {
    case 0:
        sg_chaine(g, 8, t);
        break;
    case 1: {
        size_t n = SG_PICK(g, N);
        for (size_t q = 0; q < n; q++) sg_cat(t, "M");
        break;
    }
    case 2:
        break;
    default:
        sg_cat(t, SG_PICK(g, M));
    }
}

static sj *texte_v(sg_rng *g)
{
    static const char *const A[] = {"admin", "auto", "Admin", ""};
    switch (sg_below(g, 6)) {
    case 0:
        return sg_valeur(g, 3);
    case 1: {
        uint64_t n = sg_below(g, 320);
        sg_txt t = {0};
        for (uint64_t q = 0; q < n; q++) sg_cat(&t, "\xc3\xa9");
        sj *v = jstr(&t);
        sg_free(&t);
        return v;
    }
    case 2:
        return sg_j(sj_str(SG_PICK(g, A)));
    default: {
        sg_txt t = {0};
        sg_chaine(g, 12, &t);
        sj *v = jstr(&t);
        sg_free(&t);
        return v;
    }
    }
}

static sj *hub_reply(sg_rng *g, const char *codev, const char *ca)
{
    static const char *const ST[] = {"pending", "accepted", "accepted", "accepted", "refused",
                                     "done",    "expired",  "cancelled", "autre"};
    sj *v = sg_j(sj_obj());
    const char *st = SG_PICK(g, ST);
    if (!sg_chance(g, 1, 30)) sg_jset(v, "state", sg_chance(g, 1, 40) ? sj_u64(1) : sj_str(st));
    static const char *const KS[] = {"decided_by", "reason", "decided_at", "message"};
    for (size_t q = 0; q < SG_N(KS); q++)
        if (sg_chance(g, 1, 2)) sg_jset(v, KS[q], texte_v(g));
    if (sg_chance(g, 29, 30)) sg_jset(v, "code", sj_str(sg_chance(g, 1, 15) ? "ABCD-EFGH" : codev));
    if (sg_chance(g, 29, 30)) {
        sj *h = sg_j(sj_obj());
        sg_txt key = {0}, tok = {0}, mp = {0};
        if (sg_chance(g, 1, 12)) {
            pub_of(g, &key);
        } else {
            uint8_t b[32];
            sg_bytes(g, b, 32);
            sg_cat(&key, "ed25519:");
            sg_b64(&key, b, 32);
        }
        const char *cav = sg_chance(g, 1, 15) ? "autre" : ca;
        token_of(g, &tok);
        mount_of(g, &mp);
        sj *fields[4] = {sg_j(sj_str(cav)), jstr(&key), jstr(&tok), jstr(&mp)};
        static const char *const FK[] = {"ca_pem", "update_signing_key", "token", "mountpoint"};
        for (int q = 0; q < 4; q++) {
            if (sg_chance(g, 39, 40))
                sg_jset(h, FK[q], fields[q]);
            else
                sj_free(fields[q]);
        }
        sg_free(&key);
        sg_free(&tok);
        sg_free(&mp);
        if (sg_chance(g, 2, 3)) {
            uint64_t n = sg_below(g, 5);
            n += sg_chance(g, 1, 20) ? 15 : 0;
            sj *a = sg_j(sj_arr());
            static const char *const RM[] = {"mountpoint", "token"};
            static const char *const PL[] = {"a", "b", "c", "zz"};
            static const char *const SU[] = {"u", "", "u v", "utilisateur"};
            for (uint64_t r = 0; r < n; r++) {
                sj *b = sg_j(sj_obj());
                sg_txt m = {0}, t2 = {0};
                mount_of(g, &m);
                sg_jset(b, "mountpoint", jstr(&m));
                token_of(g, &t2);
                sg_jset(b, "token", jstr(&t2));
                sg_free(&m);
                sg_free(&t2);
                if (sg_chance(g, 1, 20)) sj_remove(b, SG_PICK(g, RM));
                if (sg_chance(g, 2, 3)) sg_jset(b, "pipeline", sj_str(SG_PICK(g, PL)));
                if (sg_chance(g, 2, 3)) {
                    sg_jset(b, "source_user", sj_str(SG_PICK(g, SU)));
                    sg_txt pw = {0};
                    switch (sg_below(g, 5)) {
                    case 0:
                        break;
                    case 1:
                        sg_cat(&pw, "p\tq");
                        break;
                    case 2:
                        for (int z = 0; z < 201; z++) sg_cat(&pw, "p");
                        break;
                    default:
                        sg_cat(&pw, "secret");
                    }
                    sg_jset(b, "source_password", jstr(&pw));
                    sg_free(&pw);
                }
                sg_jpush(a, b);
            }
            if (sg_chance(g, 1, 20)) {
                sj_free(a);
                sj *x = sg_j(sj_obj());
                sg_jset(x, "x", sj_u64(1));
                sg_jset(h, "bases", x);
            } else {
                sg_jset(h, "bases", a);
            }
        }
        if (sg_chance(g, 2, 3)) {
            sj *p;
            switch (sg_below(g, 6)) {
            case 0:
                p = sj_u64(0);
                break;
            case 1:
                p = sj_u64(65536);
                break;
            case 2:
                p = sj_i64(-1);
                break;
            case 3:
                p = sj_f64(2101.0);
                break;
            default:
                p = sj_u64(sg_below(g, 65536));
            }
            sg_jset(h, "caster_port", p);
        }
        sg_jset(v, "hub", h);
    }
    return v;
}

static const char *const ORIGINS[] = {
    "https://192.0.2.8:8443", "https://hub.exemple.fr",  "https://[fe80::1]:8443",
    "https://127.0.0.1:9443",   "https://[::1]",           "https://xn--bcher-kva.example:8443",
};

static void session(void)
{
    sg_rng g = {0x5E5510ull};
    sb_t i = {0};
    for (int k = 0; k < 3000; k++) {
        sj *v = sg_chance(&g, 1, 2) ? sg_valeur(&g, 0) : hub_reply(&g, "ABCD-1234", "ca");
        sg_sb_json(&i, v);
        sj_free(v);
        sg_cas(&O, "sa_decision", &i);
    }
    const char *ca = "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n";
    for (int k = 0; k < 6000; k++) {
        const char *codev = sg_chance(&g, 1, 2) ? "G704-5RRN" : "ABCD-1234";
        sj *v = hub_reply(&g, codev, ca);
        const char *origin = SG_PICK(&g, ORIGINS);
        sg_sb_json(&i, v);
        sj_free(v);
        sb_xs(&i, codev);
        sb_xs(&i, ca);
        sb_xs(&i, origin);
        sg_cas(&O, "sa_poll", &i);
    }
    static const char *const BOUTS[] = {
        "hub injoignable", "certificat du serveur absent", "AC invalide", "empreinte de l'AC incoh\xc3\xa9rente",
        "le code du hub ne correspond pas \xc3\xa0 cette Station", "appairage refus\xc3\xa9 (HTTP 404)",
        "appairage refus\xc3\xa9 (HTTP 405)", "appairage refus\xc3\xa9 (HTTP 429)", "appairage refus\xc3\xa9 (HTTP 403)",
        "appairage refus\xc3\xa9 (HTTP 500)", "r\xc3\xa9ponse d'appairage illisible",
        "r\xc3\xa9ponse d'appairage incompl\xc3\xa8te", "r\xc3\xa9ponse d'appairage trop grande", "error sending request",
        "demande expir\u00e9e", "HTTP 4", "HTTP 12\xc3\xa9", "AC ", "identifiant de demande invalide", "invalid nonce",
        "connection refused", "le certificat du hub ne correspond pas \xc3\xa0 son AC ou \xc3\xa0 son adresse",
    };
    for (int k = 0; k < 4000; k++) {
        uint64_t n = 1 + sg_below(&g, 3);
        sg_txt parts[3] = {0};
        for (uint64_t q = 0; q < n; q++) {
            if (sg_chance(&g, 1, 4))
                sg_chaine(&g, 10, &parts[q]);
            else
                sg_cat(&parts[q], SG_PICK(&g, BOUTS));
        }
        sg_txt e = {0};
        for (uint64_t q = n; q-- > 0;) {
            sg_cat_n(&e, sg_str(&parts[q]), parts[q].n);
            if (q) sg_cat(&e, ": ");
        }
        sb_x(&i, sg_str(&e), e.n);
        sg_free(&e);
        for (int q = 0; q < 3; q++) sg_free(&parts[q]);
        sg_cas(&O, "sa_explain", &i);
    }
    sg_sb_free(&i);
}

/* ---- config ------------------------------------------------------------------------------- */
static void jquote(sg_txt *t, const char *s)
{
    sj *v = sg_j(sj_str(s));
    sg_jtexte(t, v, false);
    sj_free(v);
}

static void pipeline_toml(sg_rng *g, const char *id, sg_txt *s)
{
    sg_catf(s, "\n[[pipeline]]\nid = \"%s\"\nenabled = false\n", id);
    if (sg_chance(g, 3, 4)) {
        sg_catf(s, "\n[pipeline.station]\nstation_id = %llu\n", (unsigned long long)sg_below(g, 4096));
        switch (sg_below(g, 4)) {
        case 0:
            break;
        case 1: {
            double a = (double)sg_range(g, -89, 89) + 0.123456789;
            double b = (double)sg_range(g, -179, 179) + 0.987654321;
            sg_cat(s, "llh = [");
            sg_f64_display(s, a);
            sg_cat(s, ", ");
            sg_f64_display(s, b);
            sg_cat(s, ", ");
            sg_f64_display(s, 100.5);
            sg_cat(s, "]\n");
            break;
        }
        default: {
            double x = 4200000.0 + (double)sg_range(g, -100000, 100000) * 1.37;
            double y = 170000.0 + (double)sg_range(g, -100000, 100000) * 0.91;
            double z = 4780000.0 + (double)sg_range(g, -100000, 100000) * 1.11;
            sg_cat(s, "ecef = [");
            sg_f64_display(s, x);
            sg_cat(s, ", ");
            sg_f64_display(s, y);
            sg_cat(s, ", ");
            sg_f64_display(s, z);
            sg_cat(s, "]\n");
        }
        }
        if (sg_chance(g, 1, 2)) {
            static const char *const R[] = {"SEPT MOSAIC-X5", "UM980", "", "\xc3\xa9"};
            sg_cat(s, "receiver = ");
            jquote(s, SG_PICK(g, R));
            sg_cat(s, "\n");
        }
    }
    sg_cat(s, "\n[[pipeline.input]]\nkind = \"file\"\npath = \"/dev/null\"\n");
    uint64_t n = sg_below(g, 5);
    static const char *const HOSTS[] = {"192.0.2.8", "hub.exemple.fr", "fe80::1", "caster.example"};
    static const unsigned PORTS[] = {2101, 2102, 8443};
    static const char *const MPS[] = {"EXA", "BASE_1", "a b", "\xc3\xa9", "mp/x", "TEST"};
    for (uint64_t q = 0; q < n; q++) {
        const char *host = SG_PICK(g, HOSTS);
        unsigned port = SG_PICK(g, PORTS);
        const char *mp = SG_PICK(g, MPS);
        sg_cat(s, "\n[[pipeline.output]]\nkind = \"ntrip\"\nhost = ");
        jquote(s, host);
        sg_catf(s, "\nport = %u\nmountpoint = ", port);
        jquote(s, mp);
        sg_cat(s, "\n");
        if (sg_chance(g, 1, 3)) sg_cat(s, "user = \"u\"\npassword_file = \"secrets/p\"\n");
    }
    if (sg_chance(g, 1, 3)) sg_cat(s, "\n[[pipeline.output]]\nkind = \"rinex\"\ndir = \"r\"\n");
}

static const char *const POOL[] = {"a", "b", "c", "rx-1", "Base_2"};

static size_t config_text(sg_rng *g, sg_txt *t, const char *ids[3])
{
    sg_txt head = {0};
    switch (sg_below(g, 4)) {
    case 0:
        sg_cat(&head, "mode = \"pro\"\n");
        break;
    case 1:
        sg_cat(&head, "mode = \"simple\"\n");
        break;
    default:
        break;
    }
    sg_cat(&head, "[station]\nname = \"x\"\n");
    sg_cat_n(t, sg_str(&head), head.n);
    sg_free(&head);
    size_t n = 1 + (size_t)sg_below(g, 3), m = 0;
    while (m < n) {
        const char *id = SG_PICK(g, POOL);
        bool dja = false;
        for (size_t q = 0; q < m; q++)
            if (!strcmp(ids[q], id)) dja = true;
        if (!dja) ids[m++] = id;
    }
    for (size_t q = 0; q < m; q++) pipeline_toml(g, ids[q], t);
    uint64_t nh = sg_below(g, 3);
    for (uint64_t q = 0; q < nh; q++) {
        sg_txt p = {0};
        if (!sg_chance(g, 1, 3)) sg_catf(&p, "pipeline = \"%s\"\n", ids[sg_below(g, m)]);
        sg_catf(t,
                "\n[[hub]]\nurl = \"https://hub.exemple.fr:8443\"\ntoken_file = \"secrets/t\"\nca_file = "
                "\"secrets/ca.pem\"\n%s",
                sg_str(&p));
        sg_free(&p);
    }
    return m;
}

static void config(void)
{
    sg_rng g = {0xC0F16ull};
    sb_t i = {0};
    sg_txt t = {0};
    static const char *const MPS[] = {"EXA", "TEST", "BASE_1"};
    static const unsigned PORTS[] = {2101, 2102, 8443};
    for (int k = 0; k < 4000; k++) {
        const char *ids[3];
        sg_vide(&t);
        size_t nid = config_text(&g, &t, ids);
        st_config cfg;
        bool ok = st_config_parse(sg_str(&t), t.n, &cfg);
        sb_x(&i, sg_str(&t), t.n);
        sg_cas(&O, "sa_fingerprint", &i);
        if (!ok) continue;
        st_config_free(&cfg);
        uint64_t ns = sg_below(&g, 5);
        sb_x(&i, sg_str(&t), t.n);
        sb_u(&i, ns);
        for (uint64_t q = 0; q < ns; q++) sb_xs(&i, sg_chance(&g, 1, 8) ? "zz" : ids[sg_below(&g, nid)]);
        sg_cas(&O, "sa_extra", &i);
        const char *flow[3];
        size_t nf = 0;
        uint64_t nfl = 1 + sg_below(&g, 3);
        for (uint64_t q = 0; q < nfl; q++) {
            const char *id = ids[sg_below(&g, nid)];
            bool dja = false;
            for (size_t r = 0; r < nf; r++)
                if (!strcmp(flow[r], id)) dja = true;
            if (!dja) flow[nf++] = id;
        }
        bool master = sg_chance(&g, 1, 2);
        bool replace = sg_chance(&g, 1, 2);
        uint8_t eb[4];
        sg_bytes(&g, eb, 4);
        sg_txt expected = {0}, url = {0};
        sg_hex(&expected, eb, 4, false, nullptr);
        if (sg_chance(&g, 1, 10))
            sg_chaine(&g, 10, &url);
        else
            sg_cat(&url, SG_PICK(&g, ORIGINS));
        uint64_t nb = sg_below(&g, 4);
        sb_t bi = {0};
        for (uint64_t q = 0; q < nb; q++) {
            const char *pl = nullptr;
            switch (sg_below(&g, 5)) {
            case 0:
                break;
            case 1:
                pl = "zz";
                break;
            default:
                pl = sg_chance(&g, 1, 2) ? flow[q % nf] : flow[sg_below(&g, nf)];
            }
            bool src = sg_chance(&g, 2, 3);
            const char *mp = SG_PICK(&g, MPS);
            char tok[32];
            snprintf(tok, sizeof tok, "st1.%llu.s", (unsigned long long)q);
            if (pl)
                sb_xs(&bi, pl);
            else
                sb_none(&bi);
            sb_xs(&bi, mp);
            sb_xs(&bi, tok);
            sb_b(&bi, src);
        }
        unsigned cport = SG_PICK(&g, PORTS);
        sb_x(&i, sg_str(&t), t.n);
        sb_b(&i, master);
        sb_b(&i, replace);
        sb_x(&i, sg_str(&expected), expected.n);
        sb_x(&i, sg_str(&url), url.n);
        sb_u(&i, cport);
        sb_u(&i, nf);
        for (size_t q = 0; q < nf; q++) sb_xs(&i, flow[q]);
        sb_u(&i, nb);
        if (bi.n) sb_tok(&i, bi.s);
        sg_sb_free(&bi);
        sg_free(&expected);
        sg_free(&url);
        sg_cas(&O, "sa_paired", &i);
    }
    sg_free(&t);
    sg_sb_free(&i);
}

/* ---- enroll ------------------------------------------------------------------------------- */
static void enroll(void)
{
    sg_rng g = {0xE4011ull};
    sb_t i = {0};
    static const char *const FIELDS[] = {"id", "station_id", "pipeline", "mountpoint", "url", "ca_pem", "secret"};
    static const size_t SN[] = {32, 32, 31};
    static const char *const URLS[] = {"https://hub.exemple.fr:8443", "http://127.0.0.1:9", "https://h/x",
                                       "https://[::1]:8443/"};
    static const size_t XN[] = {80, 81};
    static const char *const DEF[] = {"inv-1", "st_2", "a", "EXA"};
    for (int k = 0; k < 5000; k++) {
        sj *m = sg_j(sj_obj());
        for (size_t f = 0; f < SG_N(FIELDS); f++) {
            if (!sg_chance(&g, 29, 30)) continue;
            uint64_t b = sg_below(&g, 6);
            const char *nom = FIELDS[f];
            bool idlike = !strcmp(nom, "id") || !strcmp(nom, "station_id") || !strcmp(nom, "pipeline");
            sj *v;
            if (b == 0) {
                v = sg_valeur(&g, 2);
            } else if (!strcmp(nom, "secret")) {
                sg_txt s = {0};
                size_t n = SG_PICK(&g, SN);
                b64_piece(&g, n, &s);
                v = jstr(&s);
                sg_free(&s);
            } else if (!strcmp(nom, "url")) {
                v = sg_j(sj_str(SG_PICK(&g, URLS)));
            } else if (idlike && b == 1) {
                sg_txt s = {0};
                sg_chaine(&g, 6, &s);
                v = jstr(&s);
                sg_free(&s);
            } else if (idlike && b == 2) {
                size_t n = SG_PICK(&g, XN);
                sg_txt s = {0};
                for (size_t q = 0; q < n; q++) sg_cat(&s, "x");
                v = jstr(&s);
                sg_free(&s);
            } else {
                v = sg_j(sj_str(SG_PICK(&g, DEF)));
            }
            sg_jset(m, nom, v);
        }
        if (sg_chance(&g, 1, 15)) {
            sg_txt s = {0};
            sg_chaine(&g, 4, &s);
            sg_jsetn(m, sg_str(&s), s.n, sj_u64(1));
            sg_free(&s);
        }
        sg_txt text = {0};
        if (sg_chance(&g, 1, 10)) {
            sg_txt raw = {0};
            sg_texte_json(&g, &raw);
            sg_utf8_lossy((const unsigned char *)sg_str(&raw), raw.n, &text);
            sg_free(&raw);
        } else if (sg_chance(&g, 1, 2)) {
            sg_jtexte(&text, m, true);
        } else {
            sg_jtexte(&text, m, false);
        }
        sj_free(m);
        sb_x(&i, sg_str(&text), text.n);
        sg_free(&text);
        sg_cas(&O, "sa_invitation", &i);
    }
    const char *iid = "inv-1", *sid = "st-1", *mp = "EXA",
               *ca = "-----BEGIN CERTIFICATE-----\nX\n-----END CERTIFICATE-----\n";
    for (int k = 0; k < 4000; k++) {
        sj *r = sg_j(sj_obj());
        const char *KK[3] = {"state", "station_id", "invitation_id"};
        const char *VV[3] = {"claimed", sid, iid};
        for (int q = 0; q < 3; q++)
            if (sg_chance(&g, 14, 15)) sg_jset(r, KK[q], sj_str(sg_chance(&g, 1, 20) ? "autre" : VV[q]));
        if (sg_chance(&g, 14, 15)) {
            sj *h = sg_j(sj_obj());
            if (sg_chance(&g, 14, 15)) sg_jset(h, "mountpoint", sj_str(sg_chance(&g, 1, 15) ? "X" : mp));
            if (sg_chance(&g, 14, 15)) sg_jset(h, "ca_pem", sj_str(sg_chance(&g, 1, 15) ? "Y" : ca));
            if (sg_chance(&g, 14, 15)) {
                sg_txt s = {0};
                uint8_t b[39];
                switch (sg_below(&g, 5)) {
                case 0:
                    pub_of(&g, &s);
                    break;
                case 1:
                    sg_bytes(&g, b, 32);
                    sg_b64(&s, b, 32);
                    break;
                case 2:
                    sg_bytes(&g, b, 39);
                    sg_b64(&s, b, 39);
                    break;
                default:
                    sg_bytes(&g, b, 32);
                    sg_cat(&s, "ed25519:");
                    sg_b64(&s, b, 32);
                }
                sg_jset(h, "update_signing_key", jstr(&s));
                sg_free(&s);
            }
            if (sg_chance(&g, 14, 15)) {
                sg_txt s = {0};
                token_of(&g, &s);
                sg_jset(h, "token", jstr(&s));
                sg_free(&s);
            }
            if (sg_chance(&g, 1, 4)) sg_jset(h, "extra", sg_valeur(&g, 2));
            sg_jset(r, "hub", h);
        }
        if (sg_chance(&g, 1, 10)) {
            sj_free(r);
            r = sg_valeur(&g, 0);
        }
        sg_txt t = {0};
        sg_jtexte(&t, r, false);
        sj_free(r);
        sj *r2 = sj_parse(sg_str(&t), t.n);
        if (!r2) sg_panne("reçu relu");
        sg_sb_json(&i, r2);
        sj_free(r2);
        sg_free(&t);
        sb_xs(&i, iid);
        sb_xs(&i, sid);
        sb_xs(&i, mp);
        sb_xs(&i, ca);
        sg_cas(&O, "sa_claim", &i);
    }
    sg_sb_free(&i);
}

int gel_generer(FILE *f)
{
    O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    if (sg_veut(seuls, "code")) code();
    if (sg_veut(seuls, "session")) session();
    if (sg_veut(seuls, "config")) config();
    if (sg_veut(seuls, "enroll")) enroll();
    fprintf(stderr, "générateur de l'appairage : %llu cas écrits\n", O.n);
    return O.erreur ? 1 : 0;
}
