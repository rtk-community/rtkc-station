/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_url.rs (partie
 * corpus ; les tables IDNA sont déjà figées dans le C). Tirages seuls. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

static const char *const PIECES[64] = {
    "a", "b", "z", "Z", "M", "0", "9", "-", ".", "..", "xn--", "XN--", "xn--a", "xn--nxasmq6b", "xn--mnchen-3ya", "xn--ls8h",
    "xn--zca", "xn---", "xn--55qx5d", "xn--a-ecp.ru", "\xc3\xa9", "\xc3\x89", "\xc3\x9f", "\xcf\x82", "\xce\xa3", "\xc4\xb0",
    "\xc4\xb1", "\xef\xac\x80", "\xe2\x85\xa8", "\xe2\x91\xa0", "\xef\xbd\x85", "\xe3\x80\x82", "\xef\xbc\x8e", "\xe2\x80\x8d",
    "\xe2\x80\x8c", "\xcc\x81", "\xe0\xa5\x8d", "\xe0\xa4\x95", "\xd8\xa8", "\xd8\xa7", "\xd9\x84", "\xd7\x90", "\xd9\xa1", "1",
    "\xdb\xb1", "\xe6\x97\xa5\xe6\x9c\xac", "\xe2\x82\xac", "\xf0\x9f\x98\x80", "\xc2\xad", "\xef\xb8\x8f", "\xf3\xa0\x80\x81",
    "\xef\xbf\xbd", "%", "%41", "%c3%a9", "%2e", "%00", " ", "\x09", "@", ":", "[", "]", "/"};

static const char *const DOM[] = {
    "example.org", "EXAMPLE.ORG", "m\xc3\xbcnchen.de", "M\xc3\x9cNCHEN.DE", "xn--mnchen-3ya.de", "stra\xc3\237e.de",
    "\xd0\x9f\xd0\xa0\xd0\x98\xd0\x9c\xd0\x95\xd0\xa0.\xd0\xa0\xd0\xa4", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x80\x82\xef\xbc\xaa\xef\xbc\xb0",
    "a..b", ".", "", "127.0.0.1", "0x7f.1", "0300.0250.1.1", "1.2.3.4.5", "4294967296", "1.2.3.256", "999999999999", "1.2.3.",
    "a.1", "1.a", "0x", "09", "[::1]", "[1:2:3:4:5:6:7:8]", "[::ffff:1.2.3.4]", "[1::2::3]", "[::1", "[]", "a\xe2\x80\214b.com",
    "\xd8\xa8\xe2\x80\x8c\xd8\xa8.com", "ab\xcc\x81.com", "\xcc\201a.com", "a-.com", "-a.com", "ab--c.com", "xn--a.com",
    "xn--ls8h.la", "a%2eb.com", "%xx.com", "a b.com", "a<b.com", "a^b.com", "a|b.com", "a\177b.com", "\xd7\2201.com",
    "1\xd7\x90.com", "\xd7\220a.com", "\xd8\xa7\xd9\xa1\xdb\xb1.com"};

static void cat_cp(sg_txt *t, uint32_t c)
{
    unsigned char b[4];
    size_t n;
    if (c < 0x80) {
        b[0] = (unsigned char)c;
        n = 1;
    } else if (c < 0x800) {
        b[0] = (unsigned char)(0xC0 | (c >> 6));
        b[1] = (unsigned char)(0x80 | (c & 0x3F));
        n = 2;
    } else if (c < 0x10000) {
        b[0] = (unsigned char)(0xE0 | (c >> 12));
        b[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        b[2] = (unsigned char)(0x80 | (c & 0x3F));
        n = 3;
    } else {
        b[0] = (unsigned char)(0xF0 | (c >> 18));
        b[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3F));
        b[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        b[3] = (unsigned char)(0x80 | (c & 0x3F));
        n = 4;
    }
    sg_cat_n(t, b, n);
}

static void piece_str(sg_rng *g, uint64_t n, sg_txt *s)
{
    int64_t m = sg_range(g, 1, (int64_t)n);
    for (int64_t k = 0; k < m; k++) {
        if (sg_chance(g, 1, 8)) {
            for (;;) {
                uint32_t cp;
                switch (sg_below(g, 4)) {
                case 0: cp = (uint32_t)sg_below(g, 0x80); break;
                case 1: cp = (uint32_t)sg_below(g, 0x800); break;
                case 2: cp = (uint32_t)sg_below(g, 0x10000); break;
                default: cp = (uint32_t)sg_below(g, 0x110000); break;
                }
                if (cp >= 0xD800 && cp <= 0xDFFF) continue;
                cat_cp(s, cp);
                break;
            }
        } else {
            sg_cat(s, SG_PICK(g, PIECES));
        }
    }
}

static void domain(sg_rng *g, sg_txt *s)
{
    if (sg_below(g, 10) == 0) {
        sg_cat(s, SG_PICK(g, DOM));
        return;
    }
    int64_t n = sg_range(g, 1, 4);
    for (int64_t k = 0; k < n; k++) {
        if (k) sg_cat(s, ".");
        piece_str(g, 5, s);
    }
}

static void url(sg_rng *g, sg_txt *s)
{
    if (sg_chance(g, 1, 12)) {
        piece_str(g, 12, s);
        return;
    }
    static const char *const SCH[] = {"https://", "http://", "HTTPS://", "https:", "https:/", "https:\\\\", "ws://",
                                      "file://", "file:", "file:///", "ftp://", "mailto:", "foo://", "foo:", "a+b-c.d:",
                                      "1a:", "", "//", "h ttps://", " https://", "\thttps://"};
    sg_cat(s, SG_PICK(g, SCH));
    if (sg_chance(g, 1, 6)) {
        static const char *const U[] = {"user", "u:p", ":p", "u:", "@", "a@b", "\xc3\xa9:%41"};
        sg_cat(s, SG_PICK(g, U));
        sg_cat(s, "@");
    }
    domain(g, s);
    if (sg_chance(g, 1, 4)) {
        static const char *const P[] = {"443", "80", "8443", "0", "65535", "65536", "", "a", "08", "4433x"};
        sg_cat(s, ":");
        sg_cat(s, SG_PICK(g, P));
    }
    switch (sg_below(g, 4)) {
    case 0:
        break;
    case 1:
        sg_cat(s, "/");
        break;
    default: {
        static const char *const P[] = {"/a/b", "/a/../b", "/./x", "/%2e%2E/y", "//x", "\\a\\b", "/a?b=c", "?q", "#f",
                                        "/\xc3\xa9", "/a b", "/c:/x", "/..", "/a/.", "/<>"};
        sg_cat(s, SG_PICK(g, P));
        break;
    }
    }
    if (sg_chance(g, 1, 8)) {
        static const char *const Q[] = {"?", "?a=1&b='", "#", "#frag ment", "?q#f", "\t", "\n"};
        sg_cat(s, SG_PICK(g, Q));
    }
    if (sg_chance(g, 1, 10)) {
        static const char *const E[] = {" ", "\x01", "\xc2\xa0", "\xe2\x80\xa8", "\\"};
        sg_cat(s, SG_PICK(g, E));
    }
}

static void cas_t(const char *nom, const sg_txt *t)
{
    sb_t i = {0};
    gs_xt(&i, t);
    gs_cas(nom, &i);
    sg_sb_free(&i);
}

void gs_url(void)
{
    sg_rng g = {0x1D7Aull};
    for (int k = 0; k < 20000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        piece_str(&g, 10, &s);
        cas_t("st_idna_map", &s);
        sg_free(&s);
    }
    for (int k = 0; k < 30000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        domain(&g, &s);
        if (k % 50 == 0 && s.n) {
            size_t j = (size_t)sg_below(&g, s.n);
            s.s[j] = (char)(0x80 | (uint8_t)sg_below(&g, 0x40));
        }
        cas_t("st_idna", &s);
        sg_free(&s);
    }
    for (int k = 0; k < 40000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        url(&g, &s);
        cas_t("st_url", &s);
        cas_t("st_check_url", &s);
        sg_free(&s);
    }
    for (int k = 0; k < 8000; k++) {
        sg_txt h = {0};
        sg_cat_n(&h, "", 0);
        switch (sg_below(&g, 6)) {
        case 0: {
            static const char *const H[] = {"127.0.0.1", "127.1", "[::1]", "[0:0::1]", "10.0.0.1", "192.168.1.10",
                                            "localhost", "[::ffff:127.0.0.1]", "0x7f.0.0.1"};
            sg_cat(&h, SG_PICK(&g, H));
            break;
        }
        case 1: {
            piece_str(&g, 3, &h);
            static const char *const T[] = {"fr", "org", "xn--p1ai"};
            sg_cat(&h, ".");
            sg_cat(&h, SG_PICK(&g, T));
            break;
        }
        default: {
            static const char *const H[] = {"hub.example.org", "HUB.Example.ORG", "m\xc3\xbcnchen.de", "a-b.c-d.fr", "x.y",
                                            "hub-.example.org", "_h.example.org", "a..b", "hub.example.org.", "\xc3\xa9.fr"};
            sg_cat(&h, SG_PICK(&g, H));
            break;
        }
        }
        static const char *const S1[] = {"https://", "http://", "https://", "HTTP://"};
        static const char *const S2[] = {"", "", ":443", ":8443", ":0", ":80", ":"};
        static const char *const S3[] = {"", "/", "", "//", "/x"};
        const char *a = SG_PICK(&g, S1);
        const char *b = SG_PICK(&g, S2);
        const char *c = SG_PICK(&g, S3);
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        sg_cat(&s, a);
        sg_cat_n(&s, sg_str(&h), h.n); /* l'hôte peut contenir U+0000 */
        sg_cat(&s, b);
        sg_cat(&s, c);
        cas_t("st_check_url", &s);
        sg_free(&s);
        sg_free(&h);
    }
}
