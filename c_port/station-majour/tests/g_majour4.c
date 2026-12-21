/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle des mises à jour : m_rxjob.rs (file_name_ok, check_order,
 * Job, JobResult, authorize_restart, managed_firmware, puis job_lock/queue_job, read_firmware,
 * ResultDirectory et run_pending sur un vrai dossier). Les dates de run_pending sont prises à
 * l'instant de l'horloge figée du gel (FIGE de station/gel_oracles.sh : 2026-12-17 12:30:00 UTC),
 * sous laquelle l'oracle Rust tourne pour cette famille. Les cas de authorize_restart que l'oracle
 * saute (Job ou configuration refusés) sont sautés de même, par les fonctions C de la Station
 * (st_rxj_job_from_value, st_config_parse), prouvées par smj_rx_job et le socle. */
#include "g_majour.h"

#include <time.h>

#include "station/st_config.h"
#include "station/st_rxjob.h"

/* Instant de l'horloge figée (FIGE) : 2026-12-17T12:30:00Z. */
#define MG_FIGE 1797510600LL

static const struct {
    const char *s;
    size_t n;
} NOMS[] = {
    {"fw.suf", 6},     {"a", 1},     {"A9._-+", 6},   {"-x", 2},     {"x..y", 4},
    {".x", 2},         {"\303\251.suf", 6}, {"x/y", 3}, {"UM980_R4.pkg", 12}, {"ab..", 4},
    {"a.b.c", 5},      {"", 0},      {" a", 2},       {"a ", 2},     {"a\000", 2},
    {"mosaic-x5_4.14.4.suf", 20}, {"9", 1}, {"a+b", 3}, {"a--b", 4}, {"a__", 3}, {"Z.", 2},
};

static void nom(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 12)) {
    case 0: {
        size_t n = 127 + (size_t)sg_below(g, 3);
        for (size_t k = 0; k < n; k++) sg_cat(t, "a");
        break;
    }
    case 1: {
        size_t n = (size_t)sg_below(g, 8);
        mg_oct b = mg_bytes(g, n);
        sg_utf8_lossy(b.p, b.n, t);
        mg_oct_free(&b);
        break;
    }
    default: {
        size_t k = (size_t)sg_below(g, SG_N(NOMS));
        sg_cat_n(t, NOMS[k].s, NOMS[k].n);
        break;
    }
    }
}

static void maj(sg_txt *t, const char *s)
{
    for (; *s; s++) {
        char c = *s >= 'a' && *s <= 'z' ? (char)(*s - 32) : *s;
        sg_cat_n(t, &c, 1);
    }
}

/* `ordre(g, k, autre, bytes)`. */
static sj *ordre(sg_rng *g, const mg_cle *k, const mg_cle *autre, const mg_oct *b)
{
    static const char *const BR[] = {"septentrio", "unicore", "septentrio", "unicore", "ublox", "Septentrio", ""};
    static const char *const PR[] = {"mosaic-X5", "UM980", "", "\303\251"};
    static const char *const VE[] = {"4.14.4", "R4.10Build11833", "Build5", "", "x"};
    char h[65];
    mg_sha(b->p, b->n, h);
    const char *brand = SG_PICK(g, BR);
    sj *m = sg_j(sj_obj());
    mg_set(m, "kind", mg_s("receiver_firmware"));
    mg_set(m, "brand", mg_s(brand));
    mg_set(m, "product", mg_s(SG_PICK(g, PR)));
    mg_set(m, "version", mg_s(SG_PICK(g, VE)));
    sg_txt n = {0};
    nom(g, &n);
    mg_set(m, "file_name", mg_sn(sg_str(&n), n.n));
    sg_free(&n);
    mg_set(m, "size", mg_u(b->n));
    mg_set(m, "sha256", mg_s(h));
    switch (sg_below(g, 14)) {
    case 0:
        mg_set(m, "kind", mg_s("station"));
        break;
    case 1: {
        static const char *const F[] = {"kind", "brand", "size", "sha256", "file_name", "product"};
        sj_remove(m, SG_PICK(g, F));
        break;
    }
    case 2: {
        static const uint64_t S[] = {0, 128u << 20, (128u << 20) + 1, UINT64_MAX};
        mg_set(m, "size", mg_u(SG_PICK(g, S)));
        break;
    }
    case 3:
        switch (sg_below(g, 4)) {
        case 0:
            mg_set(m, "size", sg_j(sj_f64(5.0)));
            break;
        case 1:
            mg_set(m, "size", mg_i(-1));
            break;
        case 2:
            mg_set(m, "size", mg_s("5"));
            break;
        default:
            mg_set(m, "size", sg_j(sj_null()));
            break;
        }
        break;
    case 4: {
        sg_txt t = {0};
        maj(&t, h);
        mg_set(m, "sha256", mg_s(sg_str(&t)));
        sg_free(&t);
        break;
    }
    case 5: {
        static const char *const S[] = {"", "00", "zz",
                                        "gggggggggggggggggggggggggggggggggggggggggggggggggggggggggggggggg"};
        mg_set(m, "sha256", mg_s(SG_PICK(g, S)));
        break;
    }
    case 6:
        mg_set(m, "brand", mg_u(7));
        break;
    case 7:
        mg_set(m, "extra", mg_json_aleatoire(g, 1));
        break;
    case 8:
        mg_set(m, "kind", sg_j(sj_null()));
        break;
    default:
        break;
    }
    const mg_cle *signer = sg_chance(g, 1, 12) ? autre : k;
    sg_txt sig = {0};
    mg_signe(signer, m, &sig);
    if (sg_chance(g, 1, 20)) {
        static const char *const S[] = {"", "ed25519:", "x", "ed25519:AAAA"};
        sg_vide(&sig);
        sg_cat(&sig, SG_PICK(g, S));
    }
    sj *f = sj_clone(m);
    if (!f) sg_panne("mémoire");
    sj_remove(f, "kind");
    mg_set(f, "manifest", m);
    mg_set(f, "signature", mg_s(sg_str(&sig)));
    sg_free(&sig);
    mg_set(f, "url", mg_s("/api/v1/station/receiver-update/7/file"));
    switch (sg_below(g, 12)) {
    case 0: {
        static const char *const F[] = {"brand", "product", "version", "file_name", "size", "sha256"};
        sj *v = mg_json_aleatoire(g, 2);
        mg_set(f, SG_PICK(g, F), v);
        break;
    }
    case 1: {
        static const char *const F[] = {"brand", "size", "signature", "manifest"};
        sj_remove(f, SG_PICK(g, F));
        break;
    }
    case 2:
        mg_set(f, "signature", mg_u(5));
        break;
    case 3:
        mg_set(f, "size", sg_j(sj_f64((double)b->n)));
        break;
    default:
        break;
    }
    sj *body = sg_j(sj_obj());
    mg_set(body, "receiver_update_id", mg_u(7));
    mg_set(body, "firmware", f);
    switch (sg_below(g, 25)) {
    case 0:
        sj_free(body);
        body = sg_j(sj_null());
        break;
    case 1:
        sj_free(body);
        body = sg_j(sj_arr());
        sg_jpush(body, mg_u(1));
        sg_jpush(body, mg_u(2));
        break;
    case 2:
        mg_set(body, "firmware", mg_s("x"));
        break;
    default:
        break;
    }
    return body;
}

static sj *job_base(const mg_cle *k, sg_rng *g, const mg_oct *b, const char *brand, const char *product, int64_t id)
{
    sg_txt name = {0};
    if (sg_chance(g, 1, 10))
        nom(g, &name);
    else
        sg_cat(&name, "fw.suf");
    char h[65];
    mg_sha(b->p, b->n, h);
    sj *m = sg_j(sj_obj());
    mg_set(m, "kind", mg_s("receiver_firmware"));
    mg_set(m, "brand", mg_s(brand));
    mg_set(m, "product", mg_s(product));
    mg_set(m, "version", mg_s("4.14.4"));
    mg_set(m, "file_name", mg_sn(sg_str(&name), name.n));
    mg_set(m, "size", mg_u(b->n));
    mg_set(m, "sha256", mg_s(h));
    sg_txt sig = {0};
    mg_signe(k, m, &sig);
    sj *v = sg_j(sj_obj());
    mg_set(v, "receiver_update_id", mg_i(id));
    mg_set(v, "pipeline", mg_s("base"));
    mg_set(v, "brand", mg_s(brand));
    mg_set(v, "product", mg_s(product));
    mg_set(v, "version", mg_s("4.14.4"));
    sg_txt file = {0};
    sg_catf(&file, "@D/%lld-", (long long)id);
    sg_cat_n(&file, sg_str(&name), name.n);
    mg_set(v, "file", mg_sn(sg_str(&file), file.n));
    sg_free(&file);
    mg_set(v, "file_name", mg_sn(sg_str(&name), name.n));
    mg_set(v, "sha256", mg_s(h));
    mg_set(v, "size", mg_u(b->n));
    mg_set(v, "target", mg_s("/dev/ttyACM0"));
    mg_set(v, "baud", mg_u(115200));
    mg_set(v, "not_after_utc", mg_s("2026-11-21T12:00:00Z"));
    mg_set(v, "created_at_utc", mg_s("2026-11-21T10:00:00Z"));
    sj *p = sg_j(sj_obj());
    mg_set(p, "hub_url", mg_s("http://127.0.0.1:9"));
    mg_set(p, "not_before_utc", mg_s("2026-11-21T09:00:00Z"));
    mg_set(p, "manifest", m);
    mg_set(p, "signature", mg_s(sg_str(&sig)));
    mg_set(v, "proof", p);
    sg_free(&sig);
    sg_free(&name);
    return v;
}

static const char *const DATES[] = {
    "2026-11-21T10:00:00Z", "2026-11-21T10:00:00.5Z", "2026-11-21T10:00:00.123456789Z", "2026-11-21T11:00:00+01:00",
    "2026-11-21 10:00:00Z", "2016-12-31T23:59:60Z", "2016-12-31T23:59:60.25Z", "0000-01-01T00:00:00+01:00",
    "9999-12-31T23:59:59-01:00", "2026-11-21", "", "x", "2026-13-01T00:00:00Z", "2026-11-21T10:00:00z",
    "2026-11-21T10:00:00.000100Z", "2026-11-21T10:00:00Z ",
};

static sj *arr_proof(int n)
{
    sj *a = sg_j(sj_arr());
    sg_jpush(a, mg_s("http://127.0.0.1:9"));
    sg_jpush(a, mg_s("2026-11-21T09:00:00Z"));
    sg_jpush(a, sg_j(sj_obj()));
    if (n >= 4) sg_jpush(a, mg_s("s"));
    if (n >= 5) sg_jpush(a, mg_u(5));
    return a;
}

static void mutation(sg_rng *g, sj *v)
{
    static const char *const CH[] = {
        "receiver_update_id", "pipeline", "brand", "product", "version", "file", "file_name", "sha256", "size", "target",
        "baud", "not_after_utc", "created_at_utc", "proof",
    };
    uint64_t n = sg_below(g, 3);
    for (uint64_t r = 0; r < n; r++) {
        const char *c = SG_PICK(g, CH);
        switch (sg_below(g, 10)) {
        case 0:
            sj_remove(v, c);
            break;
        case 1:
        case 2:
            mg_set(v, c, mg_json_aleatoire(g, 2));
            break;
        case 3: {
            sj *x;
            switch (sg_below(g, 12)) {
            case 0:
                x = mg_i(-1);
                break;
            case 1:
                x = mg_u(0);
                break;
            case 2:
                x = mg_u(UINT64_MAX);
                break;
            case 3:
                x = mg_u(4294967296u);
                break;
            case 4:
                x = mg_u(4294967295u);
                break;
            case 5:
                x = sg_j(sj_f64(1.5));
                break;
            case 6:
                x = sg_j(sj_f64(1e300));
                break;
            case 7:
                x = mg_u(9223372036854775807u);
                break;
            case 8:
                x = mg_u(9223372036854775808u);
                break;
            case 9:
                x = mg_i(-9223372036854775807);
                break;
            case 10:
                x = sg_j(sj_f64(2.0));
                break;
            default:
                x = sg_j(sj_f64(1e-7));
                break;
            }
            mg_set(v, c, x);
            break;
        }
        case 4:
            mg_set(v, c, mg_s(SG_PICK(g, DATES)));
            break;
        case 5: {
            sj *x;
            switch (sg_below(g, 6)) {
            case 0:
                x = sg_j(sj_null());
                break;
            case 1:
                x = arr_proof(4);
                break;
            case 2:
                x = arr_proof(3);
                break;
            case 3:
                x = arr_proof(5);
                break;
            case 4:
                x = sg_j(sj_obj());
                mg_set(x, "hub_url", mg_s("u"));
                mg_set(x, "manifest", sg_j(sj_null()));
                break;
            default:
                x = mg_json_aleatoire(g, 1);
                break;
            }
            mg_set(v, "proof", x);
            break;
        }
        case 6: {
            sj *p = sj_get_mut(v, "proof");
            if (p && p->kind == SJ_OBJ) {
                static const char *const K[] = {"hub_url", "not_before_utc", "manifest", "signature"};
                const char *k = SG_PICK(g, K);
                if (sg_chance(g, 1, 2))
                    sj_remove(p, k);
                else
                    mg_set(p, k, mg_json_aleatoire(g, 2));
            }
            break;
        }
        case 7:
            mg_set(v, "zzz", mg_json_aleatoire(g, 1));
            break;
        default: {
            static const struct {
                const char *s;
                size_t n;
            } S[] = {{"", 0}, {"x", 1}, {"\000a", 2}, {"\303\251", 2}, {"\"\\", 2}};
            size_t k = (size_t)sg_below(g, 5);
            mg_set(v, c, mg_sn(S[k].s, S[k].n));
            break;
        }
        }
    }
}

/* `resultat(g, pipeline, id)`. */
static void resultat(sg_rng *g, const char *pl, int64_t id, sg_txt *out)
{
    const char *at = SG_PICK(g, DATES);
    bool before_null = sg_chance(g, 1, 2);
    bool pretty = sg_chance(g, 1, 2);
    sj *r = sg_j(sj_obj());
    mg_set(r, "receiver_update_id", mg_i(id));
    mg_set(r, "pipeline", mg_s(pl));
    mg_set(r, "state", mg_s("installed"));
    mg_set(r, "before_version", before_null ? sg_j(sj_null()) : mg_s("4.14.0"));
    mg_set(r, "after_version", mg_s("4.14.4"));
    mg_set(r, "reason", mg_s("ok"));
    mg_set(r, "at_utc", mg_s(at));
    sg_txt base = {0};
    sg_jtexte(&base, r, pretty);
    sj_free(r);
    long long i = (long long)id;
    const char *Q = ",\"receiver_update_id\":%lld,\"pipeline\":\"%s\",\"state\":\"s\",\"reason\":\"r\",\"at_utc\":\"%s\"}";
    switch (sg_below(g, 22)) {
    case 0:
        sg_catf(out, "[%lld,\"%s\",\"failed\",null,\"x\",\"r\",\"%s\"]", i, pl, at);
        break;
    case 1:
        sg_catf(out, "[%lld,\"%s\",\"failed\",null,\"x\",\"r\"]", i, pl);
        break;
    case 2:
        sg_catf(out, "[%lld,\"%s\",\"failed\",null,\"x\",\"r\",\"%s\",1]", i, pl, at);
        break;
    case 3:
        sg_catf(out,
                "{\"receiver_update_id\":%lld,\"receiver_update_id\":%lld,\"pipeline\":\"%s\",\"state\":\"s\","
                "\"reason\":\"r\",\"at_utc\":\"%s\"}",
                i, i, pl, at);
        break;
    case 4:
        sg_cat(out, "{\"x\":1,\"x\":2");
        sg_catf(out, Q, i, pl, at);
        break;
    case 5: {
        static const struct {
            const char *s;
            size_t n;
        } Z[] = {{"\"\377\376\"", 4}, {"\"\\ud800\"", 8}, {"[[[[1]]]]", 9}, {"\"\\uZZZZ\"", 8}, {"01", 2},
                 {"-", 1},           {"1.", 2},          {"[1,]", 4},      {"{\"a\" 1}", 7}, {"tru", 3},
                 {"\"\001\"", 3},    {"1e5", 3},         {"-0.0e-0", 7}};
        sg_cat(out, "{\"z\":");
        size_t k = (size_t)sg_below(g, SG_N(Z));
        sg_cat_n(out, Z[k].s, Z[k].n);
        sg_catf(out, Q, i, pl, at);
        break;
    }
    case 6: {
        static const char *const E[] = {" \n", "x", "{}", "\t"};
        sg_cat_n(out, base.s, base.n);
        sg_cat(out, SG_PICK(g, E));
        break;
    }
    case 7: {
        size_t l = base.n - 1 - (size_t)sg_below(g, base.n - 1);
        sg_cat_n(out, base.s, l);
        break;
    }
    case 8:
        sg_catf(out, "{\"receiver_update_id\":%lld.0,\"pipeline\":\"%s\",\"state\":\"s\",\"reason\":\"r\",\"at_utc\":\"%s\"}", i,
                pl, at);
        break;
    case 9:
        sg_catf(out, "{\"pipeline\":\"%s\",\"state\":\"s\",\"reason\":\"r\",\"at_utc\":\"%s\"}", pl, at);
        break;
    case 10:
        sg_catf(out,
                "{\"receiver_update_id\":%lld,\"pipeline\":\"%s\",\"state\":\"s\",\"reason\":\"r\",\"at_utc\":\"%s\","
                "\"before_version\":5}",
                i, pl, at);
        break;
    case 11:
        sg_catf(out,
                "{\"receiver_update_id\":%lld,\"pipeline\":\"p\\u00e9\",\"state\":\"\\ud83d\\ude00\",\"reason\":\"\\u0000\","
                "\"at_utc\":\"%s\"}",
                i, at);
        break;
    case 12:
        sg_cat(out, "[]");
        break;
    case 13:
        sg_cat(out, "null");
        break;
    case 14:
        sg_catf(out,
                "{\"receiver_update_id\":%lld,\"pipeline\":\"%s\",\"state\":\"s\",\"reason\":\"r\",\"at_utc\":\"%s\",}",
                i, pl, at);
        break;
    case 15:
        sg_catf(out,
                "{\"r\\u0065ceiver_update_id\":%lld,\"pipeline\":\"%s\",\"state\":\"s\",\"reason\":\"r\",\"at_utc\":\"%s\"}",
                i, pl, at);
        break;
    default:
        sg_cat_n(out, base.s, base.n);
        break;
    }
    sg_free(&base);
}

/* `config(g, pk, pk2, v)` : TOML dans toml, instant dans *now. */
static void config(sg_rng *g, const char *pk, const char *pk2, sj *v, sg_txt *toml, const char **now)
{
    const char *hub_pipeline;
    switch (sg_below(g, 4)) {
    case 0:
        hub_pipeline = "pipeline = \"base\"\n";
        break;
    case 1:
        hub_pipeline = "pipeline = \"rover\"\n";
        break;
    default:
        hub_pipeline = "";
        break;
    }
    const char *target;
    switch (sg_below(g, 5)) {
    case 0:
        target = "receiver_target = \"tcp:127.0.0.1:5000\"\n";
        break;
    case 1:
        target = "receiver_target = \"/dev/ttyACM0\"\n";
        break;
    default:
        target = "";
        break;
    }
    const char *baud;
    switch (sg_below(g, 5)) {
    case 0:
        baud = "receiver_baud = 9600\n";
        break;
    case 1:
        baud = "receiver_baud = 115200\n";
        break;
    default:
        baud = "";
        break;
    }
    sg_txt key = {0};
    switch (sg_below(g, 8)) {
    case 0:
        break;
    case 1:
        sg_cat(&key, "update_signing_key = \"\"\n");
        break;
    case 2:
        sg_catf(&key, "update_signing_key = \"%s\"\n", pk2);
        break;
    default:
        sg_catf(&key, "update_signing_key = \"%s\"\n", pk);
        break;
    }
    const char *rupd = sg_chance(g, 1, 10) ? "false" : "true";
    const char *url = sg_chance(g, 1, 10) ? "http://127.0.0.1:8" : "http://127.0.0.1:9";
    const char *input;
    switch (sg_below(g, 4)) {
    case 0:
        input = "kind = \"tcp\"\naddress = \"127.0.0.1:5000\"\n";
        break;
    case 1:
        input = "kind = \"serial\"\ndevice = \"/dev/ttyACM0\"\nbaud = 9600\n";
        break;
    default:
        input = "kind = \"serial\"\ndevice = \"/dev/ttyACM0\"\nbaud = 115200\n";
        break;
    }
    const char *first = sg_chance(g, 1, 6) ? "rover" : "base";
    const char *second = strcmp(first, "base") == 0 ? "rover" : "base";
    sg_catf(toml,
            "[[pipeline]]\nid = \"%s\"\n[[pipeline.input]]\n%s\n[[pipeline]]\nid = \"%s\"\n[[pipeline.input]]\nkind = "
            "\"tcp\"\naddress = \"127.0.0.1:5001\"\n\n[[hub]]\nurl = \"%s\"\ntoken_file = \"t\"\nreceiver_updates = "
            "%s\n%s%s%s%s",
            first, input, second, url, rupd, hub_pipeline, target, baud, sg_str(&key));
    sg_free(&key);
    switch (sg_below(g, 8)) {
    case 0:
        mg_set(v, "target", mg_s("tcp:127.0.0.1:5000"));
        break;
    case 1:
        mg_set(v, "baud", mg_u(9600));
        break;
    case 2: {
        static const char *const P[] = {"rover", "autre"};
        mg_set(v, "pipeline", mg_s(SG_PICK(g, P)));
        break;
    }
    case 3: {
        static const int64_t I[] = {0, -1};
        mg_set(v, "receiver_update_id", mg_i(SG_PICK(g, I)));
        break;
    }
    case 4: {
        static const char *const C[] = {"2026-11-21T08:00:00Z", "2026-11-21T13:00:00Z", "2026-11-22T00:00:00Z"};
        mg_set(v, "created_at_utc", mg_s(SG_PICK(g, C)));
        break;
    }
    default:
        break;
    }
    static const char *const NOW[] = {"2026-11-21T10:30:00Z", "2026-11-21T10:00:00Z",          "2026-11-21T08:59:59Z",
                                      "2026-11-21T09:00:00Z", "2026-11-21T09:59:59.999999999Z", "2026-11-22T10:00:00Z"};
    *now = SG_PICK(g, NOW);
}

/* Nom de fichier de v (`as_str().unwrap_or(défaut)`). */
static void nom_de(const sj *v, const char *defaut, sg_txt *t)
{
    const char *p;
    size_t n;
    if (sj_as_str(sj_get(v, "file_name"), &p, &n))
        sg_cat_n(t, p, n);
    else
        sg_cat(t, defaut);
}

static void pures(void)
{
    sg_rng g = {0x5eed12b0};
    sb_t i = {0};
    for (int n = 0; n < 2000; n++) {
        sg_txt t = {0};
        nom(&g, &t);
        sb_x(&i, sg_str(&t), t.n);
        mg_cas("smj_rx_name", &i);
        sg_free(&t);
    }
    mg_cle k = mg_cle_tirer(&g);
    mg_cle autre = mg_cle_tirer(&g);
    for (int n = 0; n < 4000; n++) {
        size_t l = (size_t)sg_below(&g, 40);
        mg_oct b = mg_bytes(&g, l + 1);
        sj *body0 = ordre(&g, &k, &autre, &b);
        mg_oct_free(&b);
        sj *body = mg_relu(body0);
        sj_free(body0);
        const char *key;
        switch (sg_below(&g, 14)) {
        case 0:
            key = "";
            break;
        case 1:
            key = autre.pk;
            break;
        case 2:
            key = "ed25519:";
            break;
        default:
            key = k.pk;
            break;
        }
        mg_xj(&i, body);
        sb_xs(&i, key);
        mg_cas("smj_rx_order", &i);
        sj_free(body);
    }
    for (int n = 0; n < 4000; n++) {
        mg_oct b = mg_bytes(&g, 1 + (size_t)sg_below(&g, 20));
        int64_t id = 1 + (int64_t)sg_below(&g, 9);
        sj *v = job_base(&k, &g, &b, "septentrio", "mosaic-X5", id);
        mg_oct_free(&b);
        if (sg_chance(&g, 1, 3)) {
            mg_set(v, "not_after_utc", mg_s(SG_PICK(&g, DATES)));
            mg_set(v, "created_at_utc", mg_s(SG_PICK(&g, DATES)));
        }
        if (sg_chance(&g, 4, 5)) mutation(&g, v);
        mg_xj(&i, v);
        mg_cas("smj_rx_job", &i);
        sj_free(v);
    }
    for (int n = 0; n < 4000; n++) {
        int64_t id = 1 + (int64_t)sg_below(&g, 9);
        sg_txt t = {0};
        resultat(&g, "base", id, &t);
        sb_x(&i, sg_str(&t), t.n);
        mg_cas("smj_rx_result", &i);
        sg_free(&t);
    }
    for (int n = 0; n < 3000; n++) {
        mg_oct b = mg_bytes(&g, 1 + (size_t)sg_below(&g, 20));
        static const char *const BR[] = {"septentrio", "unicore"};
        const char *brand = SG_PICK(&g, BR);
        int64_t id = 1 + (int64_t)sg_below(&g, 9);
        sj *v = job_base(&k, &g, &b, brand, "UM980", id);
        mg_oct_free(&b);
        sg_txt toml = {0};
        const char *now;
        config(&g, k.pk, autre.pk, v, &toml, &now);
        if (sg_chance(&g, 1, 4)) mutation(&g, v);
        st_rxj_job job;
        ge_ds err = {0};
        bool ok = st_rxj_job_from_value(v, &job, &err);
        ge_ds_free(&err);
        if (ok) {
            st_rxj_job_free(&job);
            st_config cfg;
            ok = st_config_parse(sg_str(&toml), toml.n, &cfg);
            if (ok) st_config_free(&cfg);
        }
        if (ok) {
            mg_xj(&i, v);
            sb_x(&i, sg_str(&toml), toml.n);
            sb_xs(&i, now);
            mg_cas("smj_rx_auth", &i);
        }
        sg_free(&toml);
        sj_free(v);
    }
    for (int n = 0; n < 2000; n++) {
        mg_oct b = mg_bytes(&g, 3);
        static const int64_t ID[] = {1, 7, 0, -3, 123456789012};
        int64_t id = SG_PICK(&g, ID);
        sj *v = job_base(&k, &g, &b, "septentrio", "x", id);
        mg_oct_free(&b);
        static const char *const DIR[] = {"/a/b", "/a/b/", "a", "", "./a", "/", "a//b", "/a/./b", "/a/../b"};
        const char *dir = SG_PICK(&g, DIR);
        sg_txt name = {0};
        nom_de(v, "", &name);
        const char *nm = sg_str(&name);
        sg_txt f = {0};
        long long li = (long long)id;
        bool slash_fin = false;
        switch (sg_below(&g, 10)) {
        case 0:
            sg_catf(&f, "%s//%lld-", dir, li);
            break;
        case 1:
            sg_catf(&f, "%s/./%lld-", dir, li);
            slash_fin = true;
            break;
        case 2:
            sg_catf(&f, "%s/../%lld-", dir, li);
            break;
        case 3:
            sg_catf(&f, "%s/%lld-", dir, li + 1);
            break;
        case 4:
            sg_catf(&f, "./%s/%lld-", dir, li);
            break;
        case 5:
            sg_catf(&f, "%lld-", li);
            break;
        default: /* Path::new(dir).join(…) */
            sg_cat(&f, dir);
            if (*dir && dir[strlen(dir) - 1] != '/') sg_cat(&f, "/");
            sg_catf(&f, "%lld-", li);
            break;
        }
        sg_cat_n(&f, nm, name.n);
        if (slash_fin) sg_cat(&f, "/");
        mg_set(v, "file", mg_sn(sg_str(&f), f.n));
        sg_free(&f);
        sg_free(&name);
        mg_xj(&i, v);
        sb_xs(&i, dir);
        mg_cas("smj_rx_managed", &i);
        sj_free(v);
    }
    mg_cle_free(&k);
    mg_cle_free(&autre);
    sg_sb_free(&i);
}

/* Deuxième champ (séparé par des espaces) du texte entier e (`e.split(' ').nth(1)`), comparé à c. */
static bool champ2_est(const char *e, const char *c)
{
    const char *p = strchr(e, ' ');
    if (!p) return false;
    p++;
    const char *q = strchr(p, ' ');
    size_t n = q ? (size_t)(q - p) : strlen(p);
    return n == strlen(c) && memcmp(p, c, n) == 0;
}

/* `date(d)` de run_pending : instant figé + d, `to_rfc3339_secs`. */
static void date_(long long d, char out[32])
{
    time_t t = (time_t)(MG_FIGE + d);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 32, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

typedef struct {
    char **l;
    size_t n, cap;
} lignes;
static void l_push(lignes *s, const char *x, size_t n)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? 2 * s->cap : 16;
        s->l = realloc(s->l, s->cap * sizeof *s->l);
        if (!s->l) sg_panne("mémoire");
    }
    s->l[s->n] = strndup(x, n);
    if (!s->l[s->n]) sg_panne("mémoire");
    s->n++;
}
static void l_pushs(lignes *s, const char *x) { l_push(s, x, strlen(x)); }
static void l_free(lignes *s)
{
    for (size_t k = 0; k < s->n; k++) free(s->l[k]);
    free(s->l);
    *s = (lignes){0};
}
static void l_joindre(const lignes *s, sg_txt *t)
{
    for (size_t k = 0; k < s->n; k++) {
        if (k) sg_cat(t, "\n");
        sg_cat(t, s->l[k]);
    }
}

static void disque(void)
{
    sg_rng g = {0xd15c0a77};
    sb_t i = {0};
    mg_cle k = mg_cle_tirer(&g);
    /* job_lock et queue_job. */
    for (int n = 0; n < 1200; n++) {
        mg_oct bytes = mg_bytes(&g, 1 + (size_t)sg_below(&g, 30));
        int64_t id = 1 + (int64_t)sg_below(&g, 4);
        sj *v = job_base(&k, &g, &bytes, "septentrio", "mosaic-X5", id);
        sg_txt name = {0};
        nom_de(v, "", &name);
        lignes sc = {0};
        const char *rdir;
        switch (sg_below(&g, 12)) {
        case 0:
            rdir = "";
            break;
        case 1:
            rdir = "f receiver 644 00";
            break;
        case 2:
            rdir = "l receiver autre";
            break;
        default:
            rdir = "d receiver 755";
            break;
        }
        if (sg_chance(&g, 1, 12)) l_pushs(&sc, "d autre 755");
        if (*rdir) l_pushs(&sc, rdir);
        if (rdir[0] == 'd') {
            uint64_t m = sg_below(&g, 3);
            for (uint64_t r = 0; r < m; r++) {
                uint64_t c = sg_below(&g, 9);
                if (c == 5 && !st_rxj_file_name_ok(sg_str(&name), name.n)) c = 8;
                switch (c) {
                case 0:
                    l_pushs(&sc, "f receiver/job.json 600 7b7d");
                    break;
                case 1:
                    l_pushs(&sc, "l receiver/job.running.json nulle-part");
                    break;
                case 2:
                    l_pushs(&sc, "f receiver/.job.lock 644 ");
                    break;
                case 3:
                    l_pushs(&sc, "d receiver/.job.lock 700");
                    break;
                case 4:
                    l_pushs(&sc, "l receiver/.job.lock ../x");
                    break;
                case 5: {
                    sg_txt t = {0};
                    sg_catf(&t, "f receiver/%lld-", (long long)id);
                    sg_cat_n(&t, sg_str(&name), name.n);
                    sg_cat(&t, " 600 00");
                    l_push(&sc, sg_str(&t), t.n);
                    sg_free(&t);
                    break;
                }
                case 6:
                    l_pushs(&sc, "f receiver/.job.lock 600 ");
                    break;
                case 7:
                    l_pushs(&sc, "f x 600 \nh receiver/.job.lock x");
                    break;
                default:
                    l_pushs(&sc, "d receiver/job.running.json 700");
                    break;
                }
            }
        }
        /* Un seul ordre par chemin (le premier) : lignes du texte joint, vides écartées. */
        sg_txt j = {0};
        l_joindre(&sc, &j);
        lignes vus = {0}, out = {0};
        const char *p = sg_str(&j);
        while (*p) {
            const char *e = strchr(p, '\n');
            size_t ln = e ? (size_t)(e - p) : strlen(p);
            if (ln) {
                char *l = strndup(p, ln);
                if (!l) sg_panne("mémoire");
                const char *a = strchr(l, ' ');
                const char *c2 = "";
                size_t c2n = 0;
                if (a) {
                    c2 = a + 1;
                    const char *b = strchr(c2, ' ');
                    c2n = b ? (size_t)(b - c2) : strlen(c2);
                }
                bool neuf = true;
                for (size_t x = 0; x < vus.n; x++)
                    if (strlen(vus.l[x]) == c2n && memcmp(vus.l[x], c2, c2n) == 0) neuf = false;
                if (neuf) {
                    l_push(&vus, c2, c2n);
                    l_pushs(&out, l);
                }
                free(l);
            }
            p += ln;
            if (*p == '\n') p++;
        }
        sg_txt sct = {0};
        l_joindre(&out, &sct);
        l_free(&vus);
        l_free(&out);
        sg_free(&j);
        mg_oct payload = {.p = malloc(bytes.n + 1), .n = bytes.n};
        if (!payload.p) sg_panne("mémoire");
        memcpy(payload.p, bytes.p, bytes.n);
        switch (sg_below(&g, 10)) {
        case 0:
            payload.p[payload.n++] = 0;
            break;
        case 1: {
            char h[65];
            mg_sha(bytes.p, bytes.n, h);
            sg_txt t = {0};
            maj(&t, h);
            mg_set(v, "sha256", mg_s(sg_str(&t)));
            sg_free(&t);
            break;
        }
        case 2:
            mg_set(v, "file", mg_s("@D/../x"));
            break;
        case 3:
            mg_set(v, "receiver_update_id", mg_u(0));
            break;
        default:
            break;
        }
        /* `v["file"] == "@D/{id}-{name}" || g.chance(1, 2)` : le remplacement de @D par le
         * dossier, défait ensuite dans le texte, ne change pas l'entrée ; seul le tirage compte. */
        {
            sg_txt attendu = {0};
            sg_catf(&attendu, "@D/%lld-", (long long)id);
            sg_cat_n(&attendu, sg_str(&name), name.n);
            const char *fp;
            size_t fn;
            bool egal = sj_as_str(sj_get(v, "file"), &fp, &fn) && fn == attendu.n && memcmp(fp, attendu.s, fn) == 0;
            if (!egal) (void)sg_chance(&g, 1, 2);
            sg_free(&attendu);
        }
        bool held = sg_chance(&g, 1, 10);
        sb_x(&i, sg_str(&sct), sct.n);
        mg_xj(&i, v);
        sb_x(&i, payload.p, payload.n);
        sb_b(&i, held);
        mg_cas("smj_rx_queue", &i);
        mg_oct_free(&payload);
        sg_free(&sct);
        l_free(&sc);
        sg_free(&name);
        sj_free(v);
        mg_oct_free(&bytes);
    }
    /* read_firmware. */
    for (int n = 0; n < 800; n++) {
        uint64_t size = sg_below(&g, 6);
        sg_txt sc = {0};
        switch (sg_below(&g, 7)) {
        case 0: {
            mg_oct b = mg_bytes(&g, (size_t)size);
            sg_cat(&sc, "f fw 600 ");
            mg_hex(&sc, b.p, b.n);
            mg_oct_free(&b);
            break;
        }
        case 1:
            sg_cat(&sc, "l fw cible\nf cible 600 0102");
            break;
        case 2:
            sg_cat(&sc, "d fw 700");
            break;
        case 3:
            sg_cat(&sc, "p fw");
            break;
        case 4:
            sg_catf(&sc, "s fw %llu", (unsigned long long)((128ull << 20) + sg_below(&g, 2)));
            break;
        case 5:
            break;
        default: {
            mg_oct b = mg_bytes(&g, 1 + (size_t)sg_below(&g, 4));
            sg_cat(&sc, "f fw 600 ");
            mg_hex(&sc, b.p, b.n);
            mg_oct_free(&b);
            break;
        }
        }
        static const uint64_t EXP[] = {0, 1, 2, 3, 4, 5, 128u << 20, (128u << 20) + 1};
        uint64_t expected = SG_PICK(&g, EXP);
        sb_x(&i, sg_str(&sc), sc.n);
        sb_u(&i, expected);
        mg_cas("smj_rx_readfw", &i);
        sg_free(&sc);
    }
    /* ResultDirectory. */
    for (int n = 0; n < 1500; n++) {
        lignes sc = {0};
        uint64_t mode = sg_below(&g, 14);
        if (mode == 1)
            l_pushs(&sc, "f receiver 644 00");
        else if (mode == 2)
            l_pushs(&sc, "d cible 755\nl receiver cible");
        else if (mode >= 3)
            l_pushs(&sc, "d receiver 755");
        if (mode >= 3) {
            uint64_t h = sg_below(&g, 8);
            switch (h) {
            case 0:
                l_pushs(&sc, "d receiver/history 755");
                break;
            case 1:
                l_pushs(&sc, "f receiver/history 644 00");
                break;
            case 2:
                l_pushs(&sc, "l receiver/history ../ailleurs");
                break;
            case 3:
                l_pushs(&sc, "d ailleurs 755\nl receiver/history ../ailleurs");
                break;
            default:
                break;
            }
            uint64_t m = sg_below(&g, 7);
            for (uint64_t r = 0; r < m; r++) {
                static const int64_t ID[] = {1, 2, 3, 7, 0, 12};
                long long id = SG_PICK(&g, ID);
                char nm[64];
                switch (sg_below(&g, 10)) {
                case 0:
                    snprintf(nm, sizeof nm, "result-0.json");
                    break;
                case 1:
                    snprintf(nm, sizeof nm, "result-+%lld.json", id);
                    break;
                case 2:
                    snprintf(nm, sizeof nm, "result-0%lld.json", id);
                    break;
                case 3:
                    snprintf(nm, sizeof nm, "result-x.json");
                    break;
                case 4:
                    snprintf(nm, sizeof nm, "autre-%lld.json", id);
                    break;
                default:
                    snprintf(nm, sizeof nm, "result-%lld.json", id);
                    break;
                }
                char pth[96];
                snprintf(pth, sizeof pth, "receiver/%s", nm);
                bool deja = false;
                for (size_t x = 0; x < sc.n; x++)
                    if (champ2_est(sc.l[x], pth)) deja = true;
                if (deja) continue;
                const char *pl = sg_chance(&g, 1, 6) ? "rover" : "base";
                long long rid = sg_chance(&g, 1, 8) ? id + 1 : id;
                uint64_t c = sg_below(&g, 14);
                if ((c == 4 || c == 6) && h != 0) c = 13;
                sg_txt t = {0};
                switch (c) {
                case 0:
                    sg_catf(&t, "d %s 700", pth);
                    l_push(&sc, t.s, t.n);
                    break;
                case 1:
                    sg_catf(&t, "l %s ../dehors.json", pth);
                    l_push(&sc, t.s, t.n);
                    break;
                case 2:
                    sg_catf(&t, "p %s", pth);
                    l_push(&sc, t.s, t.n);
                    break;
                case 3:
                    sg_catf(&t, "s %s %llu", pth, (unsigned long long)(65536 + sg_below(&g, 2)));
                    l_push(&sc, t.s, t.n);
                    break;
                default: {
                    sg_txt res = {0};
                    resultat(&g, pl, rid, &res);
                    sg_catf(&t, "f %s 600 ", pth);
                    mg_hex(&t, res.s, res.n);
                    sg_free(&res);
                    l_push(&sc, t.s, t.n);
                    sg_vide(&t);
                    if (c == 4) {
                        sg_catf(&t, "h receiver/history/%s %s", nm, pth);
                        l_push(&sc, t.s, t.n);
                    } else if (c == 5) {
                        sg_catf(&t, "h receiver/copie-%s %s", nm, pth);
                        l_push(&sc, t.s, t.n);
                    } else if (c == 6) {
                        sg_catf(&t, "f receiver/history/%s 600 00", nm);
                        l_push(&sc, t.s, t.n);
                    }
                    break;
                }
                }
                sg_free(&t);
            }
        }
        sg_txt sct = {0};
        l_joindre(&sc, &sct);
        static const uint64_t EL[] = {4096, 1, 2, 3, 5}, RL[] = {128, 0, 1, 2};
        uint64_t el = SG_PICK(&g, EL);
        uint64_t rl = SG_PICK(&g, RL);
        static const int64_t IDS[] = {1, 2, 3, 7, 0, -1, 12};
        int64_t ids[3];
        for (int x = 0; x < 3; x++) ids[x] = SG_PICK(&g, IDS);
        sj *body = sg_j(sj_obj());
        mg_set(body, "state", mg_s(sg_chance(&g, 1, 8) ? "running" : "planned"));
        sb_x(&i, sg_str(&sct), sct.n);
        sb_u(&i, el);
        sb_u(&i, rl);
        mg_xj(&i, body);
        for (int x = 0; x < 3; x++) sb_i(&i, ids[x]);
        mg_cas("smj_rx_results", &i);
        sj_free(body);
        sg_free(&sct);
        l_free(&sc);
    }
    /* run_pending, sans récepteur (dates à l'instant figé). */
    for (int n = 0; n < 1200; n++) {
        mg_oct bytes = mg_bytes(&g, 1 + (size_t)sg_below(&g, 30));
        int64_t id = 1 + (int64_t)sg_below(&g, 4);
        static const char *const BR[] = {"septentrio", "unicore", "septentrio"};
        const char *brand = SG_PICK(&g, BR);
        sj *v = job_base(&k, &g, &bytes, brand, "UM980", id);
        static const char *const TG[] = {"/nonexistent/ttyX", "@R/tty", "@R/receiver"};
        const char *tgt = SG_PICK(&g, TG);
        mg_set(v, "target", mg_s(tgt));
        char d[32];
        date_(-3600, d);
        mg_set(v, "created_at_utc", mg_s(d));
        static const long long NA[] = {3600, -600, -1800, 3600};
        date_(SG_PICK(&g, NA), d);
        mg_set(v, "not_after_utc", mg_s(d));
        date_(-7200, d);
        mg_set(mg_get(v, "proof"), "not_before_utc", mg_s(d));
        if (sg_chance(&g, 1, 5)) mutation(&g, v);
        sg_txt name = {0};
        nom_de(v, "x", &name);
        lignes sc = {0};
        l_pushs(&sc, "f tty 644 00");
        uint64_t rmode = sg_below(&g, 12);
        if (rmode == 1)
            l_pushs(&sc, "f receiver 644 00");
        else if (rmode == 2)
            l_pushs(&sc, "d cible 755\nl receiver cible");
        else if (rmode >= 3)
            l_pushs(&sc, "d receiver 755");
        if (rmode >= 3) {
            sg_txt jt = {0};
            sg_jtexte(&jt, v, true);
            sg_txt t = {0};
            switch (sg_below(&g, 10)) {
            case 0:
                sg_cat(&t, "f receiver/job.running.json 600 ");
                mg_hex(&t, jt.s, jt.n);
                break;
            case 1:
                sg_cat(&t, "f receiver/job.running.json 600 7b7d");
                break;
            case 2:
                sg_cat(&t, "f receiver/job.json 600 ");
                mg_hexs(&t, "{\"receiver_update_id\":\"x\"}");
                break;
            case 3:
                sg_cat(&t, "p receiver/job.json");
                break;
            case 4:
                break;
            case 5:
                sg_cat(&t, "f receiver/.job.lock 644 ");
                break;
            default:
                sg_cat(&t, "f receiver/job.json 600 ");
                mg_hex(&t, jt.s, jt.n);
                break;
            }
            if (t.n) l_push(&sc, t.s, t.n);
            sg_vide(&t);
            uint64_t c = st_rxj_file_name_ok(sg_str(&name), name.n) ? sg_below(&g, 6) : 0;
            if (c != 0) {
                if (c == 2)
                    sg_catf(&t, "l receiver/%lld-", (long long)id);
                else
                    sg_catf(&t, "f receiver/%lld-", (long long)id);
                sg_cat_n(&t, sg_str(&name), name.n);
                if (c == 1) {
                    mg_oct b = mg_bytes(&g, bytes.n);
                    sg_cat(&t, " 600 ");
                    mg_hex(&t, b.p, b.n);
                    mg_oct_free(&b);
                } else if (c == 2)
                    sg_cat(&t, " ../tty");
                else {
                    sg_cat(&t, " 600 ");
                    mg_hex(&t, bytes.p, bytes.n);
                }
                l_push(&sc, t.s, t.n);
            }
            sg_free(&t);
            sg_free(&jt);
        }
        sg_txt sct = {0};
        l_joindre(&sc, &sct);
        sg_txt toml = {0};
        sg_catf(&toml,
                "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5000\"\n\n[[hub]]\n"
                "url = \"http://127.0.0.1:9\"\ntoken_file = \"t\"\nreceiver_updates = true\nreceiver_target = \"%s\"\n"
                "receiver_baud = 115200\nupdate_signing_key = \"%s\"\n",
                tgt, k.pk);
        sb_x(&i, sg_str(&sct), sct.n);
        sb_x(&i, sg_str(&toml), toml.n);
        mg_xj(&i, v);
        mg_cas("smj_rx_pending", &i);
        sg_free(&toml);
        sg_free(&sct);
        l_free(&sc);
        sg_free(&name);
        sj_free(v);
        mg_oct_free(&bytes);
    }
    mg_cle_free(&k);
    sg_sb_free(&i);
}

void mg_rxjob(void)
{
    pures();
    disque();
}
