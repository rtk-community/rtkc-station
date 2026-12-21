/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_valid.rs,
 * m_correction.rs, m_keyrot.rs. Les chaînes de rotation de clés sont signées Ed25519 par
 * OpenSSL à partir des mêmes graines que l'oracle (ring, `from_seed_unchecked([n; 32])`) : les
 * signatures Ed25519 sont déterministes (RFC 8032). Les décisions qui dépendent d'une fonction
 * de la Station (configuration lisible, adresse du hub, journal des clés initialisé) sont prises
 * par le C. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include <openssl/evp.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_config.h"
#include "station/st_correction.h"
#include "station/st_keyrot.h"
#include "station/st_url.h"
#include "station/st_valid.h"

/* ---- Outils ------------------------------------------------------------------------------ */
static void debug_str(sg_txt *t, const char *s, size_t n)
{
    ge_ds d = {0};
    st_debug_str(&d, s, n);
    sg_cat_n(t, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}

static bool config_ok(const sg_txt *t)
{
    st_config c;
    if (!st_config_parse(sg_str(t), t->n, &c)) return false;
    st_config_free(&c);
    return true;
}

static void jtexte(sg_txt *t, const sj *v)
{
    sg_jtexte(t, v, false);
}

static void cas_t(const char *nom, const sg_txt *t)
{
    sb_t i = {0};
    gs_xt(&i, t);
    gs_cas(nom, &i);
    sg_sb_free(&i);
}

static void utf8_lossy_trunc(sg_txt *s, size_t n)
{
    sg_txt r = {0};
    sg_cat_n(&r, "", 0);
    sg_utf8_lossy((const unsigned char *)sg_str(s), n, &r);
    sg_free(s);
    *s = r;
}

/* ---- Ed25519 (m_keyrot.rs : key, public, enc) -------------------------------------------- */
/* base64 STANDARD avec bourrage (EVP_EncodeBlock d'OpenSSL : même alphabet, même bourrage). */
static void b64(sg_txt *t, const uint8_t *p, size_t n)
{
    unsigned char o[128];
    if (n > 90) sg_panne("base64");
    int l = EVP_EncodeBlock(o, p, (int)n);
    sg_cat_n(t, o, (size_t)l);
}
static EVP_PKEY *CLES[256];
static char PUB[256][64];

static EVP_PKEY *cle(uint8_t n)
{
    if (!CLES[n]) {
        uint8_t seed[32];
        memset(seed, n, sizeof seed);
        CLES[n] = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed, 32);
        if (!CLES[n]) sg_panne("clé Ed25519");
        uint8_t pk[32];
        size_t l = 32;
        if (EVP_PKEY_get_raw_public_key(CLES[n], pk, &l) != 1 || l != 32) sg_panne("clé publique Ed25519");
        sg_txt t = {0};
        sg_cat(&t, "ed25519:");
        b64(&t, pk, 32);
        snprintf(PUB[n], sizeof PUB[n], "%s", sg_str(&t));
        sg_free(&t);
    }
    return CLES[n];
}
static const char *public_(uint8_t n)
{
    (void)cle(n);
    return PUB[n];
}
[[gnu::destructor]] static void cles_libres(void)
{
    for (int k = 0; k < 256; k++) EVP_PKEY_free(CLES[k]);
}

static void signe(uint8_t n, const char *m, size_t mn, sg_txt *out)
{
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    if (!c) sg_panne("mémoire");
    uint8_t sig[64];
    size_t sl = sizeof sig;
    if (EVP_DigestSignInit(c, nullptr, nullptr, nullptr, cle(n)) != 1 ||
        EVP_DigestSign(c, sig, &sl, (const uint8_t *)m, mn) != 1 || sl != 64)
        sg_panne("signature Ed25519");
    EVP_MD_CTX_free(c);
    sg_cat(out, "ed25519:");
    b64(out, sig, 64);
}

static const char *const STAMPS[6] = {"2026-11-07T12:00:00Z", "2026-11-08T00:00:00Z", "2020-01-01T00:00:00Z",
                                      "2026-11-07 12:00:00+01:00", "2030-01-01T00:00:00Z", "2026-11-07T23:59:60Z"};

static sj *jstr_(const char *s) { return sg_j(sj_str(s)); }

static sj *step(sg_rng *g, uint8_t a, uint8_t b, uint64_t seq, const char *stamp)
{
    static const char *const HI[] = {"fixture", "restored"};
    sj *st = sg_j(sj_obj());
    sg_jset(st, "kind", jstr_("rtkc-update-key-rotation"));
    sg_jset(st, "hub_instance_id", jstr_(SG_PICK(g, HI)));
    sg_jset(st, "seq", sj_u64(seq));
    sg_jset(st, "old_key", jstr_(public_(a)));
    sg_jset(st, "new_key", jstr_(public_(b)));
    sg_jset(st, "rotated_at_utc", jstr_(stamp));
    ge_ds text = {0};
    st_update_canonical(&text, st);
    sg_txt so = {0}, sn = {0};
    signe(a, text.s ? text.s : "", text.len, &so);
    signe(b, text.s ? text.s : "", text.len, &sn);
    ge_ds_free(&text);
    sj *e = sg_j(sj_obj());
    sg_jset(e, "statement", sj_clone(st));
    sg_jset(e, "signature_old", sj_str(sg_str(&so)));
    sg_jset(e, "signature_new", sj_str(sg_str(&sn)));
    switch (sg_below(g, 30)) {
    case 0:
        sg_jset(st, "seq", sj_u64(seq + 100));
        sg_jset(e, "statement", st);
        st = nullptr;
        break;
    case 1:
        sg_jset(e, "signature_old", sj_str(sg_str(&sn)));
        break;
    case 2:
        sg_jset(e, "extra", sj_u64(1));
        break;
    case 3:
        sg_jset(sj_get_mut(e, "statement"), "note", jstr_("x"));
        break;
    case 4:
        sg_jset(sj_get_mut(e, "statement"), "kind", jstr_("autre"));
        break;
    case 5:
        sg_jset(sj_get_mut(e, "statement"), "hub_instance_id", jstr_(""));
        break;
    case 6: {
        sg_txt s = {0};
        sg_cat_n(&s, sg_str(&sn), 94);
        sg_cat(&s, "A=");
        sg_jset(e, "signature_new", sj_str(sg_str(&s)));
        sg_free(&s);
        break;
    }
    default:
        break;
    }
    sj_free(st);
    sg_free(&so);
    sg_free(&sn);
    return e;
}

typedef struct {
    sj *ch;
    uint8_t keys[16];
    size_t nk;
} chaine_t;

static void chain(sg_rng *g, uint8_t s0, size_t n, uint64_t seq0, chaine_t *c)
{
    c->nk = 0;
    c->keys[c->nk++] = s0;
    c->ch = sg_j(sj_arr());
    uint64_t seq = seq0;
    size_t stamp = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t next = sg_chance(g, 1, 25) ? s0 : (uint8_t)(s0 + 1 + (uint8_t)i);
        c->keys[c->nk++] = next;
        if (sg_chance(g, 1, 20))
            seq += 0;
        else
            seq += 1 + sg_below(g, 3);
        if (sg_chance(g, 1, 6)) stamp = (size_t)sg_below(g, 6);
        sg_jpush(c->ch, step(g, c->keys[i], c->keys[i + 1], seq, STAMPS[stamp]));
    }
}

static void endpoint_of(const char *url, sg_txt *ep)
{
    bool tls;
    ge_ds norm = {0}, err = {0};
    sg_cat_n(ep, "", 0);
    if (st_hub_check_url(url, strlen(url), &tls, &norm, &err) == 0) sg_cat_n(ep, norm.s ? norm.s : "", norm.len);
    ge_ds_free(&norm);
    ge_ds_free(&err);
}

static uint64_t last_seq(const sj *ch)
{
    uint64_t r = 0;
    for (size_t k = 0; k < sj_len(ch); k++) {
        uint64_t v;
        const sj *st = sj_get(sj_at(ch, k), "statement");
        if (st && sj_as_u64(sj_get(st, "seq"), &v)) r = v;
    }
    return r;
}

static sj *rec_of(const char *ep, uint8_t anchor, const sj *ch, uint64_t seq)
{
    sj *r = sg_j(sj_obj());
    sg_jset(r, "schema", sj_u64(1));
    sg_jset(r, "endpoint", sj_str(ep));
    sg_jset(r, "anchor", sj_str(public_(anchor)));
    sg_jset(r, "chain", sj_clone(ch));
    sg_jset(r, "seq", sj_u64(seq));
    return r;
}

static void hub_sections(sg_rng *g, sg_txt *t)
{
    uint64_t a = sg_below(g, 2);
    uint64_t b = sg_below(g, 2);
    uint64_t c = sg_below(g, 2);
    uint64_t n = 1 + a + b * c;
    for (uint64_t q = 0; q < n; q++) {
        sg_cat(t, "[[hub]]\n");
        static const char *const U[] = {"https://hub.example.org", "https://hub.example.org", "http://127.0.0.1:18080",
                                        "http://hub.example.org",  "https://Hub.Example.org//", "ftp://x",
                                        "https://u@hub.example.org", "https://m\xc3\xbcnchen.de"};
        const char *url = SG_PICK(g, U);
        sg_cat(t, "url = ");
        debug_str(t, url, strlen(url));
        sg_cat(t, "\n");
        if (sg_chance(g, 3, 4)) sg_cat(t, "ca_file = \"secrets/ca.pem\"\n");
        if (sg_chance(g, 4, 5)) {
            static const char *const T[] = {"secrets/hub", "secrets/hub", "secrets/h2"};
            sg_catf(t, "token_file = \"%s\"\n", SG_PICK(g, T));
        }
        if (sg_chance(g, 2, 3)) {
            static const char *const P[] = {"base", "base", "a", "zz"};
            sg_catf(t, "pipeline = \"%s\"\n", SG_PICK(g, P));
        }
        uint8_t s0 = (uint8_t)(1 + (uint8_t)sg_below(g, 50));
        size_t len = (size_t)sg_below(g, 4);
        chaine_t ch;
        chain(g, s0, len, 0, &ch);
        sg_txt ep = {0};
        endpoint_of(url, &ep);
        uint64_t seq = last_seq(ch.ch);
        switch (sg_below(g, 6)) {
        case 0:
            break;
        case 1:
            sg_cat(t, "update_signing_key = \"ed25519:abc\"\n");
            break;
        default: {
            const char *p = public_(ch.keys[ch.nk - 1]);
            sg_cat(t, "update_signing_key = ");
            debug_str(t, p, strlen(p));
            sg_cat(t, "\n");
            break;
        }
        }
        switch (sg_below(g, 5)) {
        case 0:
        case 1:
            break;
        case 2:
            sg_cat(t, "update_key_history = '{\"schema\":1}'\n");
            break;
        default: {
            sj *rec = rec_of(sg_str(&ep), ch.keys[0], ch.ch, seq);
            sg_txt rt = {0};
            jtexte(&rt, rec);
            sg_cat(t, "update_key_history = ");
            debug_str(t, sg_str(&rt), rt.n);
            sg_cat(t, "\n");
            sg_free(&rt);
            sj_free(rec);
            break;
        }
        }
        if (sg_chance(g, 1, 4)) sg_catf(t, "update = %s\n", sg_chance(g, 1, 2) ? "true" : "false");
        sj_free(ch.ch);
        sg_free(&ep);
    }
}

/* ---- m_valid.rs -------------------------------------------------------------------------- */
static const char *const IDS[6] = {"base", "b2", "x-y", "z_1", "base", "\xc3\xa9"};

static void v_sortie(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 6)) {
    case 0: {
        static const char *const MP[] = {"MP1", "", "a/b", "M P"};
        static const int V[] = {1, 2, 2, 3};
        static const char *const A[] = {"declared", "null"};
        const char *mp = SG_PICK(g, MP);
        int v = SG_PICK(g, V);
        const char *a = SG_PICK(g, A);
        const char *sec = sg_chance(g, 4, 5) ? "password_file = \"secrets/pw\"\n" : "";
        sg_catf(t, "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"caster.example\"\nmountpoint = \"%s\"\nversion = %d\nantenna = \"%s\"\n%s",
                mp, v, a, sec);
        break;
    }
    case 1: {
        static const char *const L[] = {"0.0.0.0:2101", "127.0.0.1:2102", "[::1]:2103", "[::]:2101", "1.2.3.4:99999",
                                        "01.2.3.4:5", "localhost:5", "[fe80::1%2]:7", "0.0.0.0:8080"};
        static const char *const MP[] = {"LOCAL", "", "a b"};
        const char *l = SG_PICK(g, L);
        const char *mp = SG_PICK(g, MP);
        const char *u = sg_chance(g, 1, 2) ? "user = \"u\"\n" : "";
        const char *sec = sg_chance(g, 4, 5) ? "password_file = \"secrets/pw\"\n" : "";
        sg_catf(t, "[[pipeline.output]]\nkind = \"ntrip_caster\"\nlisten = \"%s\"\nmountpoint = \"%s\"\n%s%s", l, mp, u, sec);
        break;
    }
    case 2: {
        static const char *const D[] = {"/dev/ttyUSB1", "", "/dev/ttyACM0"};
        sg_catf(t, "[[pipeline.output]]\nkind = \"serial\"\ndevice = \"%s\"\n", SG_PICK(g, D));
        break;
    }
    case 3: {
        static const char *const L[] = {"0.0.0.0:2101", "0.0.0.0:5000", "x:5001"};
        sg_catf(t, "[[pipeline.output]]\nkind = \"tcp_server\"\nlisten = \"%s\"\n", SG_PICK(g, L));
        break;
    }
    case 4:
        sg_cat(t, "[[pipeline.output]]\nkind = \"file\"\ndir = \"rtcm\"\n");
        break;
    default: {
        static const char *const V[] = {"3.04", "3.05", "4.02", "2.11"};
        static const char *const I[] = {"1.0", "0.0", "3600.0", "3600.5", "-1.0", "nan", "inf"};
        const char *v = SG_PICK(g, V);
        const char *iv = SG_PICK(g, I);
        sg_catf(t, "[[pipeline.output]]\nkind = \"rinex\"\ndir = \"rinex\"\nversion = \"%s\"\ninterval_s = %s\n", v, iv);
        if (sg_chance(g, 1, 2)) {
            static const char *const M[] = {"MABA00FRA", "ABC", "ABCDEFGHIJ", "AB-D", "\xc3\211COLE"};
            sg_catf(t, "marker = \"%s\"\n", SG_PICK(g, M));
        }
        if (sg_chance(g, 1, 3)) {
            static const char *const P[] = {"s3:seau/rinex", "-x:y", "nom:-c", "a,b:c", ":x", "mon d\xc3\xa9p\xc3\xb4t:x", "\xc3\xa9:x"};
            sg_catf(t, "push = \"%s\"\n", SG_PICK(g, P));
        }
        break;
    }
    }
}

static void v_entree(sg_rng *g, sg_txt *t, const char *const *ids, size_t nids)
{
    switch (sg_below(g, 5)) {
    case 0: {
        static const char *const D[] = {"/dev/ttyACM0", "/dev/ttyUSB1"};
        sg_catf(t, "[[pipeline.input]]\nkind = \"serial\"\ndevice = \"%s\"\n", SG_PICK(g, D));
        break;
    }
    case 1: {
        static const char *const R[] = {"receiver", "ephemeris"};
        sg_catf(t, "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5015\"\nrole = \"%s\"\n", SG_PICK(g, R));
        break;
    }
    case 2:
        sg_catf(t, "[[pipeline.input]]\nkind = \"chain\"\nid = \"%s\"\n", ids[sg_below(g, nids)]);
        break;
    case 3:
        sg_cat(t, "[[pipeline.input]]\nkind = \"ntrip\"\nhost = \"h\"\nmountpoint = \"m\"\nrole = \"ephemeris\"\n");
        break;
    default:
        sg_cat(t, "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5016\"\n");
        break;
    }
}

void gs_valid_document(sg_rng *g, sg_txt *t)
{
    sg_cat_n(t, "", 0);
    size_t n = (size_t)sg_range(g, 0, 3);
    const char *ids[3];
    for (size_t k = 0; k < n; k++) ids[k] = SG_PICK(g, IDS);
    if (sg_chance(g, 1, 3)) {
        static const char *const M[] = {"simple", "pro"};
        sg_catf(t, "mode = \"%s\"\n", SG_PICK(g, M));
    }
    if (sg_chance(g, 1, 10)) {
        static const int V[] = {1, 2, 0};
        sg_catf(t, "version = %d\n", SG_PICK(g, V));
    }
    if (sg_chance(g, 1, 6)) {
        static const char A43[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        const char *k;
        char kb[64];
        switch (sg_below(g, 4)) {
        case 0:
            snprintf(kb, sizeof kb, "ed25519:%.43s=", A43);
            k = kb;
            break;
        case 1:
            snprintf(kb, sizeof kb, "ed25519:%.42sB=", A43);
            k = kb;
            break;
        case 2:
            snprintf(kb, sizeof kb, "ed25519:%.42s==", A43);
            k = kb;
            break;
        default:
            k = "ed25519:xyz";
            break;
        }
        sg_catf(t, "[station]\nupdate_signing_key = \"%s\"\n", k);
    }
    if (sg_chance(g, 1, 4)) {
        static const char *const L[] = {"0.0.0.0:8080", "0.0.0.0:2101"};
        const char *l = SG_PICK(g, L);
        sg_catf(t, "[api]\nlisten = \"%s\"\n", l);
        if (sg_chance(g, 1, 2)) {
            static const char *const U[] = {"admin", "", "a:b"};
            sg_catf(t, "user = \"%s\"\n", SG_PICK(g, U));
        }
    }
    for (size_t q = 0; q < n; q++) {
        sg_catf(t, "[[pipeline]]\nid = \"%s\"\n", ids[q]);
        uint64_t ne = sg_below(g, 4);
        for (uint64_t z = 0; z < ne; z++) v_entree(g, t, ids, n);
        if (sg_chance(g, 2, 3)) {
            sg_cat(t, "[pipeline.station]\n");
            switch (sg_below(g, 5)) {
            case 0:
                sg_cat(t, "llh = [45.0, 3.0, 400.0]\n");
                break;
            case 1: {
                static const char *const A[] = {"91.0", "-90.0", "nan"};
                static const char *const B[] = {"181.0", "3.0"};
                static const char *const C[] = {"9000.5", "-501.0", "100.25", "inf"};
                const char *a = SG_PICK(g, A);
                const char *b = SG_PICK(g, B);
                const char *c = SG_PICK(g, C);
                sg_catf(t, "llh = [%s, %s, %s]\n", a, b, c);
                break;
            }
            case 2: {
                static const char *const A[] = {"4201575.0", "0.0", "nan"};
                sg_catf(t, "ecef = [%s, 189856.0, 4779066.0]\n", SG_PICK(g, A));
                break;
            }
            case 3:
                sg_cat(t, "ecef = [4201575.0, 189856.0, 4779066.0]\nllh = [45.0, 3.0, 400.0]\n");
                break;
            default:
                break;
            }
            if (sg_chance(g, 1, 3)) {
                static const int S[] = {1, 4095, 4096};
                sg_catf(t, "station_id = %d\n", SG_PICK(g, S));
            }
            if (sg_chance(g, 1, 3)) {
                static const char *const H[] = {"1.5", "6.5535", "6.6", "-0.1", "nan"};
                sg_catf(t, "antenna_height_m = %s\n", SG_PICK(g, H));
            }
            if (sg_chance(g, 1, 2)) {
                static const char *const P[] = {"1.0", "301.0", "nan"};
                sg_catf(t, "antenna_pco_l1_neu_mm = [%s, 0.0, 60.0]\n", SG_PICK(g, P));
            }
            if (sg_chance(g, 1, 2)) {
                static const char *const G[] = {"toit", "m\xc3\xa2t"};
                sg_catf(t, "antenna_group = \"%s\"\n", SG_PICK(g, G));
            }
        }
        uint64_t ns = sg_below(g, 4);
        for (uint64_t z = 0; z < ns; z++) v_sortie(g, t);
        if (sg_chance(g, 1, 4) && n) {
            uint64_t m = sg_below(g, 3);
            sg_cat(t, "[pipeline.complete]\nfrom = [");
            for (uint64_t z = 0; z < m; z++) {
                if (z) sg_cat(t, ", ");
                sg_catf(t, "\"%s\"", ids[sg_below(g, n)]);
            }
            sg_cat(t, "]\n");
        }
        if (sg_chance(g, 1, 4) && n) sg_catf(t, "[pipeline.monitor]\nreference = \"%s\"\n", ids[sg_below(g, n)]);
    }
}

static void bech32(const char *hrp, const uint8_t *data, size_t n, sg_txt *t)
{
    static const char CS[] = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";
    uint8_t fes[64];
    size_t nf = 0;
    uint32_t acc = 0, bits = 0;
    for (size_t k = 0; k < n; k++) {
        acc = (acc << 8) | data[k];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            fes[nf++] = (uint8_t)((acc >> bits) & 31);
        }
    }
    if (bits > 0) fes[nf++] = (uint8_t)((acc << (5 - bits)) & 31);
    uint8_t v[128];
    size_t nv = 0;
    size_t hl = strlen(hrp);
    for (size_t k = 0; k < hl; k++) v[nv++] = (uint8_t)((unsigned char)hrp[k] >> 5);
    v[nv++] = 0;
    for (size_t k = 0; k < hl; k++) v[nv++] = (uint8_t)((unsigned char)hrp[k] & 31);
    for (size_t k = 0; k < nf; k++) v[nv++] = fes[k];
    for (int k = 0; k < 6; k++) v[nv++] = 0;
    static const uint32_t GEN[5] = {0x3b6a57b2u, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
    uint32_t chk = 1;
    for (size_t k = 0; k < nv; k++) {
        uint32_t b = chk >> 25;
        chk = ((chk & 0x1ffffff) << 5) ^ v[k];
        for (int i = 0; i < 5; i++)
            if ((b >> i) & 1) chk ^= GEN[i];
    }
    uint32_t m = chk ^ 1;
    sg_cat(t, hrp);
    sg_cat(t, "1");
    for (size_t k = 0; k < nf; k++) sg_cat_n(t, &CS[fes[k]], 1);
    for (int i = 0; i < 6; i++) sg_cat_n(t, &CS[(m >> (5 * (5 - i))) & 31], 1);
}

static void recipient(sg_rng *g, sg_txt *t)
{
    uint8_t b[32];
    switch (sg_below(g, 8)) {
    case 0:
        sg_bytes(g, b, 31);
        bech32("age", b, 31, t);
        break;
    case 1:
        sg_bytes(g, b, 32);
        bech32("agf", b, 32, t);
        break;
    case 2: {
        sg_txt r = {0};
        sg_bytes(g, b, 32);
        bech32("age", b, 32, &r);
        size_t k = 4 + (size_t)sg_below(g, r.n - 4);
        r.s[k] = 'q';
        sg_cat_n(t, r.s, r.n);
        sg_free(&r);
        break;
    }
    case 3: {
        sg_txt r = {0};
        sg_bytes(g, b, 32);
        bech32("age", b, 32, &r);
        for (size_t k = 0; k < r.n; k++)
            if (r.s[k] >= 'a' && r.s[k] <= 'z') r.s[k] = (char)(r.s[k] - 32);
        sg_cat_n(t, r.s, r.n);
        sg_free(&r);
        break;
    }
    case 4: {
        static const char *const P[] = {"", "age1", "pas une cl\xc3\xa9", "AGE1QQ", "age1\xc3\xa9"};
        sg_cat(t, SG_PICK(g, P));
        break;
    }
    case 5:
        sg_cat(t, " ");
        sg_bytes(g, b, 32);
        bech32("age", b, 32, t);
        sg_cat(t, " ");
        break;
    default:
        sg_bytes(g, b, 32);
        bech32("age", b, 32, t);
        break;
    }
}

static void opt_kv(sg_rng *g, sg_txt *t, const char *k, const char *const *v, size_t nv)
{
    if (sg_chance(g, 1, 2)) sg_catf(t, "%s = \"%s\"\n", k, v[sg_below(g, nv)]);
}
#define OPT_KV(g, t, k, ...)                                                                       \
    do {                                                                                           \
        static const char *const V_[] = {__VA_ARGS__};                                             \
        opt_kv((g), (t), (k), V_, SG_N(V_));                                                       \
    } while (0)

static void sections(sg_rng *g, sg_txt *t)
{
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[backup]\n");
        if (sg_chance(g, 3, 4)) {
            static const char *const D[] = {"sauvegardes", "/srv/b"};
            sg_catf(t, "dir = \"%s\"\n", SG_PICK(g, D));
        }
        if (sg_chance(g, 1, 3)) {
            static const char *const R[] = {"depot:chemin", "depot", "-x:y", "a,b:c", "d:-e", ":x", "n a.m-e_:p"};
            sg_catf(t, "remote = \"%s\"\n", SG_PICK(g, R));
        }
        uint64_t n = sg_below(g, 3);
        sg_cat(t, "recipients = [");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(t, ", ");
            sg_txt r = {0};
            sg_cat_n(&r, "", 0);
            recipient(g, &r);
            debug_str(t, sg_str(&r), r.n);
            sg_free(&r);
        }
        sg_cat(t, "]\n");
        if (sg_chance(g, 1, 3)) {
            static const int E[] = {0, 1, 24, 168, 169};
            sg_catf(t, "every_h = %d\n", SG_PICK(g, E));
        }
        if (sg_chance(g, 1, 3)) {
            static const int K[] = {0, 1, 30, 365, 366};
            sg_catf(t, "keep = %d\n", SG_PICK(g, K));
        }
    }
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[notify]\n");
        OPT_KV(g, t, "ntfy", "https://ntfy.sh/ma-station", "https://ntfy.sh", "ftp://x", "https://u@ntfy.sh/a", "http://n.local/a/b");
        OPT_KV(g, t, "webhook", "https://example.org/hook", "http://10.0.0.2/x", "x", "https://a b/c");
        OPT_KV(g, t, "telegram_chat_id", "-12345", "12a", "-", "", "42");
        OPT_KV(g, t, "telegram_token_file", "secrets/tg");
        OPT_KV(g, t, "email_to", "a@b.fr", "a@b.fr, c@d.org", "pas-une-adresse", "a@.fr", "a@b.fr,c@d.fr,e@f.fr,g@h.fr", "@b.fr",
               "a@bfr");
        OPT_KV(g, t, "email_smtp", "smtps://smtp.example.org:465", "smtp://127.0.0.1:25", "smtp://localhost", "http://x",
               "smtp://u@h", "smtp://h:0", "smtp://h:+25", "smtp://[::1]", "smtps://h/");
        OPT_KV(g, t, "email_user", "moi@example.org", "moi");
        OPT_KV(g, t, "email_password_file", "secrets/smtp");
        OPT_KV(g, t, "email_from", "station@example.org", "x");
        OPT_KV(g, t, "min_level", "info", "warning", "critical", "debug");
        if (sg_chance(g, 1, 3)) {
            static const int Q[] = {0, 300, 86400, 86401};
            sg_catf(t, "quiet_s = %d\n", SG_PICK(g, Q));
        }
    }
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[snmp]\n");
        if (sg_chance(g, 4, 5)) {
            static const char *const L[] = {"0.0.0.0:161", "[::1]:1161", "localhost:161", "1.2.3.4", "127.0.0.1:1610"};
            sg_catf(t, "listen = \"%s\"\n", SG_PICK(g, L));
        }
        if (sg_chance(g, 3, 4)) {
            static const char *const C[] = {"community_file", "community_env"};
            sg_catf(t, "%s = \"x\"\n", SG_PICK(g, C));
        }
        if (sg_chance(g, 1, 6)) sg_cat(t, "community_env = \"SNMP\"\n");
        if (sg_chance(g, 4, 5)) {
            static const char *const R[] = {"1.3.6.1.4.1.99999", ".1.3.6.1.4.1.5", "1.3.6.1.4", "2.999.1.2.3.4", "1.40.1",
                                            "1.3.6.1.4.1.+5", " 1.3.6.1.4.1.7 ", "1.3.6.1.4.1.4294967296", "1.3..6", "x"};
            sg_catf(t, "root_oid = \"%s\"\n", SG_PICK(g, R));
        }
        if (sg_chance(g, 1, 3)) {
            static const int M[] = {0, 1, 1000, 1001};
            sg_catf(t, "max_rate = %d\n", SG_PICK(g, M));
        }
    }
}

void gs_valid(void)
{
    sg_rng g = {0x7A11Dull};
    const gs_liste *fx = gs_fixtures();
    for (size_t k = 0; k < 40000; k++) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        if (k < 30) {
            if (k < fx->n) sg_cat_n(&t, sg_str(&fx->v[k]), fx->v[k].n);
        } else {
            gs_valid_document(&g, &t);
        }
        if (k >= 30 && sg_chance(&g, 1, 3)) sections(&g, &t);
        if (config_ok(&t)) cas_t("st_config_validate", &t);
        sg_free(&t);
    }
    for (int k = 0; k < 8000; k++) {
        sg_txt t = {0};
        sg_cat(&t, "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5015\"\n");
        sections(&g, &t);
        if (config_ok(&t)) cas_t("st_config_validate", &t);
        sg_free(&t);
    }
    for (int k = 0; k < 8000; k++) {
        sg_txt t = {0};
        bool extra = sg_chance(&g, 1, 3);
        sg_cat(&t, "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5015\"\n");
        if (extra) sg_cat(&t, "[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5016\"\n");
        hub_sections(&g, &t);
        if (sg_chance(&g, 1, 4)) sections(&g, &t);
        if (config_ok(&t)) cas_t("st_config_validate", &t);
        sg_free(&t);
    }
    static const char *const ADDRS[] = {
        "0.0.0.0:2101", "127.0.0.1:0", "255.255.255.255:65535", "256.0.0.1:1", "1.2.3:4", "1.2.3.4", "1.2.3.4:", "1.2.3.4:65536",
        "01.2.3.4:5", "1.2.3.4:05", "[::1]:80", "[::]:0", "[1:2:3:4:5:6:7:8]:1", "[1:2:3:4:5:6:7:8:9]:1", "[1::2::3]:1",
        "[::ffff:1.2.3.4]:5", "[1:2:3:4:5:6:1.2.3.4]:5", "[1:2:3:4:5:6:7:1.2.3.4]:5", "[fe80::1%2]:7", "[fe80::1%]:7",
        "[fe80::1%4294967296]:7", "[::1]", "::1:80", "[12345::]:1", "[AbCd::eF]:1", "localhost:80", " 1.2.3.4:5", "1.2.3.4:5 ",
        "[::1.2.3.4]:1", "[1::]:1", "[::1::]:1", "1.2.3.4:+5", "[0:0:0:0:0:0:0:0]:1", "[00000::]:1",
    };
    for (size_t k = 0; k < SG_N(ADDRS); k++) {
        sb_t i = {0};
        sb_xs(&i, ADDRS[k]);
        gs_cas("st_socket_addr", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 6000; k++) {
        sg_txt a = {0};
        sg_cat_n(&a, "", 0);
        switch (sg_below(&g, 3)) {
        case 0: {
            uint64_t p[5];
            for (int q = 0; q < 4; q++) p[q] = sg_below(&g, 300);
            p[4] = sg_below(&g, 70000);
            sg_catf(&a, "%llu.%llu.%llu.%llu:%llu", (unsigned long long)p[0], (unsigned long long)p[1], (unsigned long long)p[2],
                    (unsigned long long)p[3], (unsigned long long)p[4]);
            break;
        }
        case 1: {
            int64_t n = sg_range(&g, 0, 9);
            sg_cat(&a, "[");
            for (int64_t q = 0; q < n; q++) {
                if (q) sg_cat(&a, ":");
                if (!sg_chance(&g, 1, 6)) sg_catf(&a, "%llx", (unsigned long long)sg_below(&g, 0x1ffff));
            }
            sg_catf(&a, "]:%llu", (unsigned long long)sg_below(&g, 70000));
            break;
        }
        default:
            sg_chaine(&g, 10, &a);
            break;
        }
        cas_t("st_socket_addr", &a);
        sg_free(&a);
    }
    for (int k = 0; k < 3000; k++) {
        sg_txt r = {0};
        sg_cat_n(&r, "", 0);
        switch (sg_below(&g, 3)) {
        case 0:
            sg_chaine(&g, 4, &r);
            sg_cat(&r, ":");
            sg_chaine(&g, 4, &r);
            break;
        case 1: {
            static const char *const P[] = {"s3:seau", "-a:b", "a:-b", "a,b:c", "a:b\nc", ":x", "x", "mon d\xc3\xa9p\xc3\xb4t:x",
                                            "a.b_c-d e:/x", "a:"};
            sg_cat(&r, SG_PICK(&g, P));
            break;
        }
        default:
            sg_chaine(&g, 8, &r);
            break;
        }
        cas_t("st_check_remote", &r);
        sg_free(&r);
    }
    for (int k = 0; k < 3000; k++) {
        static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        sg_txt key = {0};
        sg_cat(&key, "ed25519:");
        static const size_t L[] = {42, 43, 44, 43, 43};
        size_t l = SG_PICK(&g, L);
        for (size_t q = 0; q < l; q++) sg_cat_n(&key, &B64[sg_below(&g, 64)], 1);
        switch (sg_below(&g, 4)) {
        case 0:
            sg_cat(&key, "=");
            break;
        case 1:
            sg_cat(&key, "==");
            break;
        case 2:
            break;
        default:
            gs_replace(&key, "A", "-");
            break;
        }
        cas_t("st_public_key_valid", &key);
        sg_free(&key);
    }
    for (int k = 0; k < 4000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        switch (sg_below(&g, 3)) {
        case 0:
            sg_chaine(&g, 10, &s);
            break;
        case 1: {
            sg_txt c = {0};
            sg_cat_n(&c, "", 0);
            sg_chaine(&g, 3, &c);
            sg_cat(&s, "a\xcc\201b\xcc\x80\xe2\x80\x8d");
            sg_cat_n(&s, sg_str(&c), c.n);
            sg_cat(&s, "\xee\x80\x80\xf4\x8f\xbf\xbf\xcd\xb8");
            sg_cat_n(&s, "\0", 1);
            sg_free(&c);
            break;
        }
        default: {
            int64_t n = sg_range(&g, 1, 6);
            for (int64_t q = 0; q < n; q++) {
                uint32_t c = (uint32_t)sg_below(&g, 0x110000);
                if (c >= 0xD800 && c <= 0xDFFF) c = 'x';
                unsigned char b[4];
                size_t l;
                if (c < 0x80) {
                    b[0] = (unsigned char)c;
                    l = 1;
                } else if (c < 0x800) {
                    b[0] = (unsigned char)(0xC0 | (c >> 6));
                    b[1] = (unsigned char)(0x80 | (c & 0x3F));
                    l = 2;
                } else if (c < 0x10000) {
                    b[0] = (unsigned char)(0xE0 | (c >> 12));
                    b[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
                    b[2] = (unsigned char)(0x80 | (c & 0x3F));
                    l = 3;
                } else {
                    b[0] = (unsigned char)(0xF0 | (c >> 18));
                    b[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3F));
                    b[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
                    b[3] = (unsigned char)(0x80 | (c & 0x3F));
                    l = 4;
                }
                sg_cat_n(&s, b, l);
            }
            break;
        }
        }
        cas_t("st_debug_str", &s);
        sg_free(&s);
    }
}

/* ---- m_correction.rs --------------------------------------------------------------------- */
void gs_correction_date(sg_rng *g, sg_txt *s)
{
    static const unsigned Y[] = {2026, 1970, 2000, 1900, 2024, 9999, 0, 1};
    static const char *const T[] = {"T", "t", " ", "_"};
    unsigned y = SG_PICK(g, Y);
    int64_t mo = sg_range(g, 0, 13), d = sg_range(g, 0, 32);
    const char *tt = SG_PICK(g, T);
    int64_t h = sg_range(g, 0, 25), mi = sg_range(g, 0, 61), se = sg_range(g, 0, 61);
    sg_catf(s, "%04u-%02lld-%02lld%s%02lld:%02lld:%02lld", y, (long long)mo, (long long)d, tt, (long long)h, (long long)mi,
            (long long)se);
    if (sg_chance(g, 1, 3)) {
        sg_cat(s, ".");
        uint64_t n = sg_below(g, 14);
        for (uint64_t k = 0; k < n; k++) {
            char c = (char)('0' + sg_below(g, 10));
            sg_cat_n(s, &c, 1);
        }
    }
    static const char *const Z[] = {"Z", "z", "+00:00", "-00:00", "+01:00", "\xe2\x88\22200:00", "+0000", "+00", "",
                                    "+23:59", "+24:00", "-23:60", "+99:00", "Z ", "+00:00x", "+0a:00", "UTC"};
    sg_cat(s, SG_PICK(g, Z));
    if (sg_chance(g, 1, 8)) {
        size_t k = (size_t)sg_below(g, s->n);
        static const char B[] = {'x', '0', '-', ':', '9', ' '};
        s->s[k] = SG_PICK(g, B);
        utf8_lossy_trunc(s, s->n);
    }
    if (sg_chance(g, 1, 10)) {
        size_t n = (size_t)sg_below(g, s->n + 1);
        utf8_lossy_trunc(s, n);
    }
}

static double f64_div(sg_rng *g)
{
    switch (sg_below(g, 10)) {
    case 0: {
        const double P[] = {sg_bits(0x7ff8000000000000ull), sg_bits(0x7ff0000000000000ull), sg_bits(0xfff0000000000000ull),
                            -0.0, 0.0, 1e300, -1e300, 0.0005, -0.0005, 0.0625};
        return SG_PICK(g, P);
    }
    case 1:
    case 2:
    case 3:
    case 4:
        return (double)sg_range(g, -6000, 6000) / 1000.0;
    default:
        return sg_f64_in(g, 3.0);
    }
}

void gs_correction(void)
{
    sg_rng g = {0xC0ECull};
    for (int k = 0; k < 4000; k++) {
        sb_t i = {0};
        if (sg_chance(&g, 1, 2)) {
            static const uint8_t P[][2] = {{127, 0}, {10, 88}, {10, 1},   {172, 16}, {172, 31}, {172, 32},
                                           {192, 168}, {169, 254}, {8, 8}, {0, 0},   {255, 255}, {100, 64}};
            const uint8_t *p = P[sg_below(&g, SG_N(P))];
            uint8_t o[4];
            o[0] = p[0];
            o[1] = sg_chance(&g, 1, 4) ? (uint8_t)sg_below(&g, 256) : p[1];
            o[2] = (uint8_t)sg_below(&g, 256);
            o[3] = (uint8_t)sg_below(&g, 256);
            sb_x(&i, o, 4);
        } else {
            uint8_t b[16] = {0};
            switch (sg_below(&g, 6)) {
            case 0: {
                static const uint8_t P[][2] = {{127, 0}, {10, 88}, {10, 1}, {192, 168}, {8, 8}};
                const uint8_t *p = P[sg_below(&g, SG_N(P))];
                b[10] = 0xff;
                b[11] = 0xff;
                b[12] = p[0];
                b[13] = p[1];
                b[15] = 1;
                break;
            }
            case 1:
                b[15] = 1;
                break;
            case 2: {
                static const uint8_t P[][2] = {{0xfc, 0}, {0xfd, 0x12}, {0xfe, 0x80}, {0xfe, 0xbf}, {0xfe, 0xc0}, {0x20, 0x01}};
                const uint8_t *p = P[sg_below(&g, SG_N(P))];
                b[0] = p[0];
                b[1] = p[1];
                b[15] = (uint8_t)sg_below(&g, 256);
                break;
            }
            case 3:
                b[15] = (uint8_t)sg_below(&g, 3);
                break;
            default:
                for (int q = 0; q < 16; q++) b[q] = (uint8_t)sg_below(&g, 256);
                break;
            }
            sb_x(&i, b, 16);
        }
        gs_cas("st_local_peer", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 20000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        gs_correction_date(&g, &s);
        cas_t("st_rfc3339", &s);
        sg_free(&s);
    }
    for (int k = 0; k < 8000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        gs_correction_date(&g, &s);
        int64_t obs;
        int32_t off;
        if (!st_parse_rfc3339(sg_str(&s), s.n, &obs, &off)) obs = 1700000000000ll;
        sj *pc = sg_j(sj_obj());
        if (!sg_chance(&g, 1, 10)) {
            static const char *const TS[] = {"UTC", "UTC", "UTC", "GPS", "utc"};
            sg_jset(pc, "time_scale", sj_str(SG_PICK(&g, TS)));
        }
        if (!sg_chance(&g, 1, 10)) {
            if (sg_chance(&g, 1, 20))
                sg_jset(pc, "observed_at_utc", sj_u64(12));
            else
                sg_jset(pc, "observed_at_utc", sj_strn(sg_str(&s), s.n));
        }
        if (!sg_chance(&g, 1, 10)) {
            switch (sg_below(&g, 9)) {
            case 0:
                sg_jset(pc, "stale_after_s", sj_u64(0));
                break;
            case 1:
                sg_jset(pc, "stale_after_s", sj_u64(1));
                break;
            case 2:
                sg_jset(pc, "stale_after_s", sj_u64(300));
                break;
            case 3:
                sg_jset(pc, "stale_after_s", sj_u64(600));
                break;
            case 4:
                sg_jset(pc, "stale_after_s", sj_u64(601));
                break;
            case 5:
                sg_jset(pc, "stale_after_s", sj_u64(UINT64_MAX));
                break;
            case 6:
                sg_jset(pc, "stale_after_s", sj_i64(-1));
                break;
            case 7:
                sg_jset(pc, "stale_after_s", sj_f64(1.5));
                break;
            default:
                sg_jset(pc, "stale_after_s", sj_str("300"));
                break;
            }
        }
        int64_t now;
        switch (sg_below(&g, 5)) {
        case 0:
            now = (int64_t)((uint64_t)obs + (uint64_t)sg_range(&g, -5000, 700000));
            break;
        case 1:
            now = (int64_t)((uint64_t)obs + (uint64_t)sg_range(&g, 0, 600001));
            break;
        case 2: {
            static const int64_t P[] = {INT64_MIN, INT64_MAX, 0};
            now = SG_PICK(&g, P);
            break;
        }
        default:
            now = (int64_t)((uint64_t)obs + (uint64_t)sg_range(&g, -1000, 301000));
            break;
        }
        sb_t i = {0};
        sg_sb_json(&i, pc);
        sb_i(&i, now);
        gs_cas("st_observation_age", &i);
        sg_sb_free(&i);
        sj_free(pc);
        sg_free(&s);
    }
    for (int k = 0; k < 12000; k++) {
        double delta[3];
        delta[0] = f64_div(&g);
        delta[1] = f64_div(&g);
        delta[2] = f64_div(&g);
        sj *pc = sg_j(sj_obj());
        switch (sg_below(&g, 8)) {
        case 0:
            break;
        case 1: {
            sj *a = sg_j(sj_arr());
            sg_jpush(a, sj_u64(1));
            sg_jpush(a, sj_u64(2));
            sg_jset(pc, "suggested_delta_enu_m", a);
            break;
        }
        case 2: {
            sj *a = sg_j(sj_arr());
            sg_jpush(a, sj_u64(1));
            sg_jpush(a, sj_str("x"));
            sg_jpush(a, sj_u64(3));
            sg_jset(pc, "suggested_delta_enu_m", a);
            break;
        }
        case 3:
            sg_jset(pc, "suggested_delta_enu_m", sj_str("x"));
            break;
        default: {
            bool near = sg_chance(&g, 2, 3);
            sj *a = sg_j(sj_arr());
            for (int q = 0; q < 3; q++) {
                double d;
                if (near && isfinite(delta[q]))
                    d = delta[q] + (double)sg_range(&g, -20, 20) * 0.0001;
                else
                    d = f64_div(&g);
                sg_jpush(a, isfinite(d) ? sj_f64(d) : sj_u64(0));
            }
            sg_jset(pc, "suggested_delta_enu_m", a);
            break;
        }
        }
        if (sg_chance(&g, 2, 3)) {
            sj *r = sg_j(sj_obj());
            static const char *const K[] = {"reference_generation", "generation", "source_generation"};
            for (int q = 0; q < 3; q++) {
                if (sg_chance(&g, 1, 2)) {
                    sj *v;
                    switch (sg_below(&g, 5)) {
                    case 0:
                        v = sj_u64(3);
                        break;
                    case 1:
                        v = sj_i64(-7);
                        break;
                    case 2:
                        v = sj_u64(UINT64_MAX);
                        break;
                    case 3:
                        v = sj_f64(2.5);
                        break;
                    default:
                        v = sj_str("4");
                        break;
                    }
                    sg_jset(r, K[q], v);
                }
            }
            sg_jset(pc, "reference", r);
        }
        int64_t fetched = 1700000000000ll + sg_range(&g, -10, 10);
        int64_t now;
        switch (sg_below(&g, 4)) {
        case 0:
            now = fetched + sg_range(&g, -5, 700000);
            break;
        case 1: {
            static const int64_t P[] = {INT64_MIN, INT64_MAX};
            now = SG_PICK(&g, P);
            break;
        }
        default:
            now = fetched + sg_range(&g, 0, 600001);
            break;
        }
        sb_t i = {0};
        sg_sb_json(&i, pc);
        sb_i(&i, fetched);
        sb_i(&i, now);
        sb_f(&i, delta[0]);
        sb_f(&i, delta[1]);
        sb_f(&i, delta[2]);
        gs_cas("st_against_hub", &i);
        sg_sb_free(&i);
        sj_free(pc);
    }
    for (int k = 0; k < 4000; k++) {
        double d0 = f64_div(&g);
        double d1 = sg_f64_any(&g);
        double d2 = f64_div(&g);
        sb_t i = {0};
        sb_f(&i, d0);
        sb_f(&i, d1);
        sb_f(&i, d2);
        gs_cas("st_fmt_enu", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 6000; k++) {
        sj *v = sg_j(sj_obj());
        sg_jset(v, "accepted", sj_bool(true));
        sg_jset(v, "applied", sj_bool(false));
        sg_jset(v, "kind", sj_str("reference_change"));
        sg_jset(v, "mountpoint", sj_str("MP"));
        sg_jset(v, "declaration_id", sj_u64(5));
        sg_jset(v, "reference_generation", sj_u64(2));
        uint64_t m = sg_below(&g, 3);
        for (uint64_t q = 0; q < m; q++) {
            static const char *const K[] = {"accepted", "applied", "kind", "mountpoint", "declaration_id", "reference_generation"};
            const char *key = SG_PICK(&g, K);
            sj *x;
            switch (sg_below(&g, 10)) {
            case 0:
                x = sj_bool(true);
                break;
            case 1:
                x = sj_bool(false);
                break;
            case 2:
                x = sj_u64(0);
                break;
            case 3:
                x = sj_i64(-1);
                break;
            case 4:
                x = sj_u64(2);
                break;
            case 5:
                x = sj_str("MP");
                break;
            case 6:
                x = sj_str("x");
                break;
            case 7:
                x = sj_null();
                break;
            case 8:
                x = sj_f64(2.0);
                break;
            default:
                x = sj_u64(UINT64_MAX);
                break;
            }
            sg_jset(v, key, x);
        }
        static const char *const MP[] = {"MP", "MP", "", "AUTRE"};
        static const int64_t RG[] = {2, 2, -1, 0, 5};
        const char *mp = SG_PICK(&g, MP);
        int64_t rg = SG_PICK(&g, RG);
        sb_t i = {0};
        sg_sb_json(&i, v);
        sb_xs(&i, mp);
        sb_i(&i, rg);
        gs_cas("st_check_declaration", &i);
        sg_sb_free(&i);
        sj_free(v);
    }
    for (int k = 0; k < 6000; k++) {
        sg_txt st = {0};
        sg_cat(&st, "[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"x\"\n[pipeline.station]\n");
        uint64_t kk = sg_below(&g, 4);
        if (kk == 0 || kk == 2) {
            double v[3];
            const double M[3] = {1e5, 1e5, 1e5};
            const double B[3] = {4.6e6, 1.2e5, 4.37e6};
            for (int q = 0; q < 3; q++) {
                double r = sg_chance(&g, 1, 20) ? sg_f64_any(&g) : sg_f64_in(&g, M[q]);
                v[q] = B[q] + r;
            }
            sg_cat(&st, "ecef = [");
            for (int q = 0; q < 3; q++) {
                if (q) sg_cat(&st, ", ");
                gs_f64_debug(&st, v[q]);
            }
            sg_cat(&st, "]\n");
        }
        if (kk == 1 || kk == 2) {
            double v[3];
            const double M[3] = {90.0, 180.0, 3000.0};
            for (int q = 0; q < 3; q++) v[q] = sg_chance(&g, 1, 20) ? sg_f64_any(&g) : sg_f64_in(&g, M[q]);
            sg_cat(&st, "llh = [");
            for (int q = 0; q < 3; q++) {
                if (q) sg_cat(&st, ", ");
                gs_f64_debug(&st, v[q]);
            }
            sg_cat(&st, "]\n");
        }
        if (!config_ok(&st)) {
            sg_free(&st);
            continue;
        }
        double d[3];
        d[0] = f64_div(&g);
        d[1] = f64_div(&g);
        d[2] = f64_div(&g);
        sb_t i = {0};
        gs_xt(&i, &st);
        sb_f(&i, d[0]);
        sb_f(&i, d[1]);
        sb_f(&i, d[2]);
        gs_cas("st_shifted", &i);
        sg_sb_free(&i);
        sg_free(&st);
    }
    for (int k = 0; k < 1500; k++) {
        sb_t i = {0};
        switch (sg_below(&g, 5)) {
        case 0:
            sb_none(&i);
            break;
        case 1:
            sb_xs(&i, "\xff\n{\"a\":1}\n");
            break;
        case 2:
            sb_xs(&i, "{\"a\":1}\r\n\n[1,2]\nnon\n{\"b\":2}");
            break;
        default: {
            sg_txt v = {0};
            sg_cat_n(&v, "", 0);
            uint64_t n = sg_below(&g, 12);
            for (uint64_t q = 0; q < n; q++) sg_catf(&v, "{\"k\":%llu}\n", (unsigned long long)q);
            gs_xt(&i, &v);
            sg_free(&v);
            break;
        }
        }
        uint64_t nj = sg_below(&g, 3);
        sb_u(&i, nj);
        for (uint64_t q = 0; q < nj; q++) {
            static const char *const P[] = {"base", "\xc3\xa9"};
            const char *pipe = SG_PICK(&g, P);
            double d[3];
            d[0] = f64_div(&g);
            d[1] = f64_div(&g);
            d[2] = f64_div(&g);
            static const char *const DC[] = {"{\"declaration_id\":4,\"reference_generation\":9}", "{}", "null",
                                             "{\"declaration_id\":\"x\"}"};
            const char *dt = SG_PICK(&g, DC);
            static const char *const BK[] = {"/a/station.toml.avant-correction-1", "b", "/", "..", "a/.", "a/b/", "", "."};
            const char *bk = SG_PICK(&g, BK);
            sb_xs(&i, pipe);
            sb_f(&i, d[0]);
            sb_f(&i, d[1]);
            sb_f(&i, d[2]);
            sb_xs(&i, dt);
            sb_xs(&i, bk);
        }
        sb_u(&i, sg_below(&g, 8));
        gs_cas("st_correction_journal", &i);
        sg_sb_free(&i);
    }
}

/* ---- m_keyrot.rs ------------------------------------------------------------------------- */
static void k_date(sg_rng *g, sg_txt *s)
{
    if (sg_below(g, 4) == 0) {
        gs_correction_date(g, s);
    } else {
        static const char *const SG[] = {"", "", " ", "+", "-", "+0"};
        static const int64_t Y[] = {2026, 1970, 0, 9999, 262142, 262143, 99999};
        static const char *const SP[] = {"", "", " "};
        static const char *const T[] = {"T", "t", " ", "  ", "_"};
        static const char *const Z[] = {"Z", "z", " UTC", "utc", "+01:00", "-23:59", "+24:00", "+99:59", "+0100", "+01 00",
                                        "\xe2\x88\22202:00", "+1", "+01:", "+01:6", "+01:60", "", "Z ", " Z", "+00:00x",
                                        "UTCx", "\xc2\xa0Z"};
        const char *a = SG_PICK(g, SG);
        int64_t y = SG_PICK(g, Y);
        const char *b = SG_PICK(g, SP);
        const char *c = SG_PICK(g, SP);
        int64_t mo = sg_range(g, 0, 14), d = sg_range(g, 0, 33);
        const char *t = SG_PICK(g, T);
        int64_t h = sg_range(g, 0, 25), mi = sg_range(g, 0, 61);
        const char *e = SG_PICK(g, SP);
        int64_t se = sg_range(g, 0, 62);
        sg_txt fr = {0};
        sg_cat_n(&fr, "", 0);
        if (sg_chance(g, 1, 3)) sg_catf(&fr, ".%llu", (unsigned long long)sg_below(g, 10000000000ull));
        const char *z = SG_PICK(g, Z);
        sg_catf(s, "%s%04lld%s-%s%02lld-%02lld%s%02lld:%02lld%s:%02lld%s%s", a, (long long)y, b, c, (long long)mo, (long long)d, t,
                (long long)h, (long long)mi, e, (long long)se, sg_str(&fr), z);
        sg_free(&fr);
    }
    if (sg_chance(g, 1, 10)) {
        size_t n = (size_t)sg_below(g, s->n + 1);
        utf8_lossy_trunc(s, n);
    }
}

static void put_utc(sb_t *i, st_utc t)
{
    sb_i(i, t.secs);
    sb_u(i, t.nanos);
}

void gs_keyrot(void)
{
    sg_rng g = {0x0E25ull};
    for (int k = 0; k < 20000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        k_date(&g, &s);
        cas_t("st_chrono_utc", &s);
        sg_free(&s);
    }
    st_utc now;
    if (st_chrono_parse_utc("2026-11-08T01:00:00Z", 20, &now)) sg_panne("instant de keyrot");
    for (int k = 0; k < 3000; k++) {
        uint8_t s0 = (uint8_t)(1 + (uint8_t)sg_below(&g, 50));
        size_t n = (size_t)sg_below(&g, 5);
        static const uint64_t SQ[] = {0, 0, 3};
        uint64_t seq0 = SG_PICK(&g, SQ);
        chaine_t ch;
        chain(&g, s0, n, seq0, &ch);
        const char *pinned;
        switch (sg_below(&g, 10)) {
        case 0:
            pinned = public_(200);
            break;
        case 1:
            pinned = "ed25519:abc";
            break;
        default:
            pinned = public_(ch.keys[0]);
            break;
        }
        sb_t i = {0};
        sb_xs(&i, pinned);
        sb_u(&i, seq0);
        sg_sb_json(&i, ch.ch);
        put_utc(&i, now);
        gs_cas("st_key_audit", &i);
        sg_sb_free(&i);
        sj_free(ch.ch);
    }
    for (int k = 0; k < 3000; k++) {
        uint8_t s0 = (uint8_t)(1 + (uint8_t)sg_below(&g, 50));
        size_t n = (size_t)sg_below(&g, 4);
        chaine_t ch;
        chain(&g, s0, n, 0, &ch);
        static const char *const U[] = {"https://hub.example.org", "https://hub.example.org/", "http://127.0.0.1:18080", "ftp://x"};
        const char *url = SG_PICK(&g, U);
        sg_txt ep = {0};
        endpoint_of(url, &ep);
        const char *last = public_(ch.keys[ch.nk - 1]);
        uint64_t seq = last_seq(ch.ch);
        sj *rec = rec_of(sg_str(&ep), ch.keys[0], ch.ch, seq);
        sg_txt hist = {0};
        bool has_hist = true;
        switch (sg_below(&g, 9)) {
        case 0:
            has_hist = false;
            break;
        case 1:
            sg_cat(&hist, "{\"schema\":1}");
            break;
        case 2: {
            sg_txt r = {0};
            jtexte(&r, rec);
            sg_cat(&hist, "{\"schema\":1,\"schema\":1,");
            sg_cat_n(&hist, r.s + 1, r.n - 1);
            sg_free(&r);
            break;
        }
        case 3: {
            sj *r = sg_j(sj_clone(rec));
            sg_jset(r, "endpoint", sj_str("https://autre.example.org"));
            jtexte(&hist, r);
            sj_free(r);
            break;
        }
        case 4: {
            sj *r = sg_j(sj_clone(rec));
            sg_jset(r, "seq", sj_u64(seq + 1));
            jtexte(&hist, r);
            sj_free(r);
            break;
        }
        case 5: {
            const char *a0 = public_(ch.keys[0]);
            sg_cat(&hist, "[1,");
            debug_str(&hist, sg_str(&ep), ep.n);
            sg_cat(&hist, ",");
            debug_str(&hist, a0, strlen(a0));
            sg_cat(&hist, ",");
            jtexte(&hist, ch.ch);
            sg_catf(&hist, ",%llu]", (unsigned long long)seq);
            break;
        }
        default:
            jtexte(&hist, rec);
            break;
        }
        const char *signing = nullptr;
        switch (sg_below(&g, 8)) {
        case 0:
            break;
        case 1:
            signing = public_(ch.keys[0]);
            break;
        default:
            signing = last;
            break;
        }
        sb_t i = {0};
        sb_xs(&i, url);
        if (signing)
            sb_xs(&i, signing);
        else
            sb_none(&i);
        if (has_hist)
            gs_xt(&i, &hist);
        else
            sb_none(&i);
        put_utc(&i, now);
        size_t extra = (size_t)sg_below(&g, 3);
        chaine_t more;
        chain(&g, s0, n + extra, 0, &more);
        switch (sg_below(&g, 5)) {
        case 0:
            sb_xs(&i, "[]");
            break;
        case 1:
            sb_xs(&i, "\"x\"");
            break;
        default:
            sg_sb_json(&i, more.ch);
            break;
        }
        gs_cas("st_keyrot_state", &i);
        sg_sb_free(&i);
        sj_free(more.ch);
        sj_free(ch.ch);
        sj_free(rec);
        sg_free(&hist);
        sg_free(&ep);
    }
    char dir[160], path[256];
    mkdir("/tmp/essai-0", 0700);
    snprintf(dir, sizeof dir, "/tmp/essai-0/station-gen-kj-%ld", (long)getpid());
    for (int k = 0; k < 1500; k++) {
        snprintf(path, sizeof path, "%s/trust/journal.json", dir);
        uint8_t s0 = (uint8_t)(1 + (uint8_t)sg_below(&g, 50));
        size_t len = 1 + (size_t)sg_below(&g, 4);
        chaine_t full;
        chain(&g, s0, len, 0, &full);
        static const char *const U[] = {"http://127.0.0.1:9999", "https://hub.example.org", "https://Hub.Example.org/", "ftp://x"};
        const char *url = SG_PICK(&g, U);
        const char *anchor = sg_chance(&g, 1, 10) ? "ed25519:x" : public_(full.keys[0]);
        sb_t i = {0};
        sb_xs(&i, url);
        sb_xs(&i, anchor);
        sg_sb_json(&i, full.ch);
        put_utc(&i, now);
        ge_ds err = {0};
        st_binding b = {0};
        int r = st_binding_new(url, anchor, &b, &err);
        ge_ds_free(&err);
        if (r == -2) sg_panne("mémoire (Binding)");
        if (r == 0) {
            bool raw = sg_chance(&g, 1, 6);
            sb_b(&i, raw);
            st_binding b2 = raw ? (st_binding){(char *)url, (char *)anchor} : b;
            char cmd[400];
            snprintf(cmd, sizeof cmd, "%s/trust", dir);
            (void)unlink(path);
            (void)rmdir(cmd);
            (void)rmdir(dir);
            if (mkdir(dir, 0700) != 0) sg_panne("dossier du journal des clés");
            st_checkpoint cp;
            r = st_kjournal_initialize(path, &b2, now, &cp, &err);
            ge_ds_free(&err);
            if (r == -2) sg_panne("mémoire (initialize)");
            if (r == 0) {
                sb_u(&i, sg_below(&g, 8));
                sb_u(&i, sg_below(&g, sj_len(full.ch) + 1));
            }
            (void)unlink(path);
            (void)rmdir(cmd);
            (void)rmdir(dir);
            st_binding_free(&b);
        }
        gs_cas("st_kjournal", &i);
        sg_sb_free(&i);
        sj_free(full.ch);
    }
}
