/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Courriel des alertes : ce que `notify::send_mail` demande à lettre (lot A, tranche 2). Voir
 * st_mail.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_mail.h"

#include <stdio.h>
#include <strings.h>

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_unicode.h"
#include "station/st_uiauth.h"
#include "station/st_url.h"
#include "station/st_provenance.h"
#include "../../station/src/st_util.h"

/* ---- caractères --------------------------------------------------------------------------- */

typedef struct {
    const char *s;
    size_t n;
} src;

/* Caractère en i (UTF-8 valide) : longueur, et *cp ; 0 en fin. */
static size_t ch(const src *p, size_t i, uint32_t *cp)
{
    if (i >= p->n) return 0;
    size_t w = gc_utf8_decode((const uint8_t *)p->s + i, p->n - i, cp);
    if (w == 0) {
        *cp = 0xFFFD;
        return 1;
    }
    return w;
}

static bool is_alpha(uint32_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static bool is_digit(uint32_t c) { return c >= '0' && c <= '9'; }

/* rfc2822::atext (lettre) : ALPHA, DIGIT, spéciaux, ou tout caractère hors ASCII. */
static bool l_atext(uint32_t c) { return is_alpha(c) || is_digit(c) || (c < 128 && c && strchr("!#$%&'*+-/=?^_`{|}~", (int)c)) || c >= 128; }
static bool no_ws_ctl(uint32_t c) { return (c >= 1 && c <= 8) || c == 11 || c == 12 || (c >= 14 && c <= 31) || c == 127; }
static bool l_text(uint32_t c) { return (c >= 1 && c <= 9) || c == 11 || c == 12 || (c >= 14 && c <= 127); }
static bool l_qtext(uint32_t c) { return c == 33 || (c >= 35 && c <= 91) || (c >= 93 && c <= 126) || no_ws_ctl(c); }

/* ---- analyseur RFC 2822 de lettre (nom, sans flux : aucun « Incomplete ») ------------------ */

/* fws : [WSP] *WSP ; rend vrai si un blanc a été pris. Réussit toujours. */
static size_t fws(const src *p, size_t i, bool *ws)
{
    *ws = false;
    if (i < p->n && (p->s[i] == ' ' || p->s[i] == '\t')) {
        *ws = true;
        i++;
    }
    while (i < p->n && (p->s[i] == ' ' || p->s[i] == '\t')) i++;
    return i;
}

/* 1*atext à partir de i : fin, ou i si aucun. */
static size_t atexts(const src *p, size_t i)
{
    uint32_t c;
    size_t w;
    while ((w = ch(p, i, &c)) && l_atext(c)) i += w;
    return i;
}

/* atom : [CFWS] 1*atext. */
static bool atom(const src *p, size_t *i, ge_ds *v)
{
    bool ws;
    size_t a = fws(p, *i, &ws), b = atexts(p, a);
    if (b == a) return false;
    ge_ds_catn(v, p->s + a, b - a);
    *i = b;
    return true;
}

/* dot-atom-text : 1*atext *("." 1*atext). */
static bool dot_atom_text(const src *p, size_t *i, ge_ds *v)
{
    size_t a = *i, b = atexts(p, a);
    if (b == a) return false;
    for (;;) {
        if (b < p->n && p->s[b] == '.') {
            size_t c = atexts(p, b + 1);
            if (c > b + 1) {
                b = c;
                continue;
            }
        }
        break;
    }
    ge_ds_catn(v, p->s + a, b - a);
    *i = b;
    return true;
}

static bool dot_atom(const src *p, size_t *i, ge_ds *v)
{
    bool ws;
    size_t a = fws(p, *i, &ws);
    if (!dot_atom_text(p, &a, v)) return false;
    *i = a;
    return true;
}

/* qcontent : qtext / quoted-pair / UTF8-non-ascii. */
static size_t qcontent(const src *p, size_t i, uint32_t *out)
{
    uint32_t c;
    size_t w = ch(p, i, &c);
    if (!w) return 0;
    if (l_qtext(c)) {
        *out = c;
        return w;
    }
    if (c == '\\') {
        uint32_t c2;
        size_t w2 = ch(p, i + 1, &c2);
        if (w2 && l_text(c2)) {
            *out = c2;
            return 1 + w2;
        }
    }
    if (c >= 128) {
        *out = c;
        return w;
    }
    return 0;
}

/* quoted-string : DQUOTE *([FWS] qcontent) [FWS] DQUOTE (contenu sans guillemets). */
static bool quoted_string(const src *p, size_t *i, ge_ds *v)
{
    size_t a = *i;
    if (a >= p->n || p->s[a] != '"') return false;
    a++;
    ge_ds t = {0};
    ge_ds_catn(&t, "", 0);
    for (;;) {
        bool ws;
        size_t b = fws(p, a, &ws);
        uint32_t c;
        size_t w = qcontent(p, b, &c);
        if (!w) break;
        if (ws) ge_ds_ch(&t, p->s[a]);
        ge_ds_cp(&t, c);
        a = b + w;
    }
    bool ws;
    a = fws(p, a, &ws);
    if (a >= p->n || p->s[a] != '"') {
        ge_ds_free(&t);
        return false;
    }
    ge_ds_catn(v, t.s, t.len);
    if (t.oom) v->oom = true;
    ge_ds_free(&t);
    *i = a + 1;
    return true;
}

static bool word(const src *p, size_t *i, ge_ds *v) { return quoted_string(p, i, v) || atom(p, i, v); }

/* phrase = obs-phrase : word *(word / "." / CFWS), mots séparés par une espace s'il y en avait. */
static bool phrase(const src *p, size_t *i, ge_ds *v)
{
    size_t a = *i;
    ge_ds t = {0};
    ge_ds_catn(&t, "", 0);
    if (!word(p, &a, &t)) {
        ge_ds_free(&t);
        return false;
    }
    for (;;) {
        bool ws;
        size_t b = fws(p, a, &ws);
        ge_ds part = {0};
        ge_ds_catn(&part, "", 0);
        if (word(p, &b, &part)) {
        } else if (b < p->n && p->s[b] == '.') {
            ge_ds_ch(&part, '.');
            b++;
        } else {
            ge_ds_free(&part);
            break;
        }
        if (ws) ge_ds_ch(&t, ' ');
        ge_ds_catn(&t, part.s, part.len);
        ge_ds_free(&part);
        a = b;
    }
    ge_ds_catn(v, t.s, t.len);
    if (t.oom) v->oom = true;
    ge_ds_free(&t);
    *i = a;
    return true;
}

/* obs-local-part : word *("." word) ; obs-domain : atom *("." atom). */
static bool dotted(const src *p, size_t *i, ge_ds *v, bool (*part)(const src *, size_t *, ge_ds *))
{
    size_t a = *i;
    ge_ds t = {0};
    ge_ds_catn(&t, "", 0);
    if (!part(p, &a, &t)) {
        ge_ds_free(&t);
        return false;
    }
    for (;;) {
        if (a < p->n && p->s[a] == '.') {
            size_t b = a + 1;
            ge_ds w = {0};
            ge_ds_catn(&w, "", 0);
            if (part(p, &b, &w)) {
                ge_ds_ch(&t, '.');
                ge_ds_catn(&t, w.s, w.len);
                ge_ds_free(&w);
                a = b;
                continue;
            }
            ge_ds_free(&w);
        }
        break;
    }
    ge_ds_catn(v, t.s, t.len);
    if (t.oom) v->oom = true;
    ge_ds_free(&t);
    *i = a;
    return true;
}

/* local-part (lettre 0.11.24, rfc2822::local_part) : dot-atom, sinon quoted-string puis
 * obs-local-part précédés du CFWS de tête et gardés tels qu'écrits (`recognize` : guillemets,
 * paires et blancs compris). Leur contenu déchiffré désignerait une autre partie locale
 * qu'`Address::from_str` (GHSA-62w5-58xq-p27j) ; 0.11.23 rendait ce contenu. */
static bool local_part(const src *p, size_t *i, ge_ds *v)
{
    if (dot_atom(p, i, v)) return true;
    bool ws;
    size_t a = fws(p, *i, &ws), b = a;
    ge_ds t = {0};
    ge_ds_catn(&t, "", 0);
    bool ok = quoted_string(p, &b, &t) || dotted(p, &b, &t, word);
    bool oom = t.oom;
    ge_ds_free(&t);
    if (!ok) return false;
    ge_ds_catn(v, p->s + a, b - a);
    if (oom) v->oom = true;
    *i = b;
    return true;
}

/* Chiffres et lettres ASCII, indépendants de la locale. */
static bool alnum_c(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static bool hex_ascii(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'); }

/* dtext (lettre 0.11.26, rfc2822.rs) : 33..=90, 94..=126, ou tout caractère hors ASCII. */
static bool l_dtext(uint32_t c) { return (c >= 33 && c <= 90) || (c >= 94 && c <= 126) || c >= 128; }

/* domain-literal (lettre 0.11.26) : [CFWS] "[" *dtext "]", gardé tel quel, crochets compris. */
static bool domain_literal(const src *p, size_t *i, ge_ds *v)
{
    bool ws;
    size_t a = fws(p, *i, &ws);
    if (a >= p->n || p->s[a] != '[') return false;
    size_t b = a + 1, w;
    uint32_t c;
    while ((w = ch(p, b, &c)) && l_dtext(c)) b += w;
    if (b >= p->n || p->s[b] != ']') return false;
    b++;
    ge_ds_catn(v, p->s + a, b - a);
    *i = b;
    return true;
}

/* ipv6_address (lettre 0.11.26) : [CFWS] 1*(HEXDIG / ":" / "."), retenu seulement si c'est
 * une adresse IPv6 (`Ipv6Addr::from_str`). */
static bool ipv6_address(const src *p, size_t *i, ge_ds *v)
{
    bool ws;
    size_t a = fws(p, *i, &ws), b = a;
    while (b < p->n && (hex_ascii(p->s[b]) || p->s[b] == ':' || p->s[b] == '.')) b++;
    if (b == a) return false;
    bool v6;
    uint8_t ip[16];
    if (!st_ip_parse(p->s + a, b - a, &v6, ip) || !v6) return false;
    ge_ds_catn(v, p->s + a, b - a);
    *i = b;
    return true;
}

/* domain (lettre 0.11.26) : ipv6_address / dot_atom / domain_literal / obs_domain. */
static bool domain(const src *p, size_t *i, ge_ds *v)
{
    return ipv6_address(p, i, v) || dot_atom(p, i, v) || domain_literal(p, i, v) || dotted(p, i, v, atom);
}

static bool addr_spec(const src *p, size_t *i, ge_ds *user, ge_ds *dom)
{
    size_t a = *i;
    size_t ul = user->len, dl = dom->len;
    if (!local_part(p, &a, user) || a >= p->n || p->s[a] != '@') goto non;
    a++;
    if (!domain(p, &a, dom)) goto non;
    *i = a;
    return true;
non:
    user->len = ul;
    if (user->s) user->s[ul] = 0;
    dom->len = dl;
    if (dom->s) dom->s[dl] = 0;
    return false;
}

static bool angle_addr(const src *p, size_t *i, ge_ds *user, ge_ds *dom)
{
    bool ws;
    size_t a = fws(p, *i, &ws);
    if (a >= p->n || p->s[a] != '<') return false;
    a++;
    if (!addr_spec(p, &a, user, dom)) return false;
    if (a >= p->n || p->s[a] != '>') {
        user->len = dom->len = 0;
        if (user->s) user->s[0] = 0;
        if (dom->s) dom->s[0] = 0;
        return false;
    }
    *i = fws(p, a + 1, &ws);
    return true;
}

/* name-addr : [display-name] angle-addr (sans retour en arrière dans l'option). */
static bool name_addr(const src *p, size_t *i, bool *has_name, ge_ds *name, ge_ds *user, ge_ds *dom)
{
    size_t a = *i;
    *has_name = phrase(p, &a, name);
    if (!angle_addr(p, &a, user, dom)) {
        *has_name = false;
        name->len = 0;
        if (name->s) name->s[0] = 0;
        return false;
    }
    *i = a;
    return true;
}

typedef struct {
    bool has_name;
    ge_ds name, user, dom;
} raw_mb;

static void raw_free(raw_mb *r)
{
    ge_ds_free(&r->name);
    ge_ds_free(&r->user);
    ge_ds_free(&r->dom);
}

static bool one(const src *p, size_t *i, raw_mb *r)
{
    *r = (raw_mb){0};
    ge_ds_catn(&r->name, "", 0);
    ge_ds_catn(&r->user, "", 0);
    ge_ds_catn(&r->dom, "", 0);
    if (name_addr(p, i, &r->has_name, &r->name, &r->user, &r->dom)) return true;
    r->has_name = false;
    if (addr_spec(p, i, &r->user, &r->dom)) return true;
    raw_free(r);
    return false;
}

static size_t skip_uws(const src *p, size_t i)
{
    uint32_t c;
    size_t w;
    while ((w = ch(p, i, &c)) && gc_is_unicode_whitespace(c)) i += w;
    return i;
}

/* ---- adresse : email_address 0.2.9 et lettre::Address --------------------------------------- */

/* email_address::is_utf8_non_ascii : sur la valeur du point de code (octets gros-boutistes). */
static bool ea_utf8_non_ascii(uint32_t c)
{
    uint8_t b0 = (uint8_t)(c >> 24), b1 = (uint8_t)(c >> 16), b2 = (uint8_t)(c >> 8), b3 = (uint8_t)c;
    bool t1 = b1 >= 0x80 && b1 <= 0xBF, t2 = b2 >= 0x80 && b2 <= 0xBF, t3 = b3 >= 0x80 && b3 <= 0xBF;
    if (b0 == 0 && b1 == 0 && b2 >= 0xC2 && b2 <= 0xDF && t3) return true;
    if (b0 == 0 && b1 == 0xE0 && b2 >= 0xA0 && b2 <= 0xBF && t3) return true;
    if (b0 == 0 && b1 >= 0xE1 && b1 <= 0xEC && t2 && t3) return true;
    if (b0 == 0 && b1 == 0xED && b2 >= 0x80 && b2 <= 0x9F && t3) return true;
    if (b0 == 0 && b1 >= 0xEE && b1 <= 0xEF && t2 && t3) return true;
    if (b0 == 0xF0 && b1 >= 0x90 && b1 <= 0xBF && t2 && t3) return true;
    if (b0 >= 0xF1 && b0 <= 0xF3 && t1 && t2 && t3) return true;
    if (b0 == 0xF4 && b1 >= 0x80 && b1 <= 0x8F && t2 && t3) return true;
    return false;
}

static bool ea_atext(uint32_t c)
{
    return st_is_alphanumeric(c) || (c < 128 && c && strchr("!#$%&'*+-/=?^_`{|}~", (int)c)) || ea_utf8_non_ascii(c);
}

static bool ea_atom(const char *s, size_t n)
{
    if (!n) return false;
    src p = {s, n};
    for (size_t i = 0; i < n;) {
        uint32_t c;
        size_t w = ch(&p, i, &c);
        if (!ea_atext(c)) return false;
        i += w;
    }
    return true;
}

static bool ea_dot_atom_text(const char *s, size_t n)
{
    size_t a = 0;
    for (size_t i = 0; i <= n; i++)
        if (i == n || s[i] == '.') {
            if (!ea_atom(s + a, i - a)) return false;
            a = i + 1;
        }
    return true;
}

static bool ea_qtext(uint32_t c) { return c == 0x21 || (c >= 0x23 && c <= 0x5B) || (c >= 0x5D && c <= 0x7E) || ea_utf8_non_ascii(c); }

static bool ea_qcontent(const char *s, size_t n)
{
    src p = {s, n};
    for (size_t i = 0; i < n;) {
        uint32_t c;
        size_t w = ch(&p, i, &c);
        i += w;
        if (c == '\\') {
            uint32_t c2;
            size_t w2 = ch(&p, i, &c2);
            if (!w2 || !(c2 >= 0x21 && c2 <= 0x7E)) return false;
            i += w2;
        } else if (!(c == ' ' || c == '\t' || ea_qtext(c))) {
            return false;
        }
    }
    return true;
}

static bool ea_local_part(const char *s, size_t n)
{
    if (n == 0 || n > 64) return false;
    if (s[0] == '"' && s[n - 1] == '"') {
        if (n <= 2) return false;
        return ea_qcontent(s + 1, n - 2);
    }
    return ea_dot_atom_text(s, n);
}

static bool ea_dtext(uint32_t c) { return (c >= 0x21 && c <= 0x5A) || (c >= 0x5E && c <= 0x7E) || ea_utf8_non_ascii(c); }

static bool ea_domain(const char *s, size_t n)
{
    if (n == 0 || n > 254) return false;
    src p = {s, n};
    if (s[0] == '[' && s[n - 1] == ']') {
        if (n < 2) return false; /* « [ » seul ne finit pas par « ] » */
        for (size_t i = 1; i + 1 < n;) {
            uint32_t c;
            size_t w = ch(&p, i, &c);
            if (!ea_dtext(c)) return false;
            i += w;
        }
        return true;
    }
    size_t a = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && s[i] != '.') continue;
        size_t ln = i - a;
        if (!ln) return false;
        uint32_t c0, cl;
        (void)ch(&p, a, &c0);
        /* dernier caractère du sous-domaine */
        size_t k = i - 1;
        while (k > a && ((uint8_t)s[k] & 0xC0) == 0x80) k--;
        (void)ch(&p, k, &cl);
        if (!st_is_alphanumeric(c0) || !st_is_alphanumeric(cl)) return false;
        if (ln > 63) return false;
        if (!ea_atom(s + a, ln)) return false;
        a = i + 1;
    }
    return true;
}

/* `Address::check_domain_ascii` (lettre 0.11.26) : ASCII seulement ; une adresse entre
 * crochets doit être une IPv4, ou une IPv6 avec ou sans l'étiquette « IPv6: » (toute casse) ;
 * sinon un nom de domaine (email_address), ou une adresse IP nue. */
static bool domain_ascii_ok(const char *d, size_t n)
{
    for (size_t k = 0; k < n; k++)
        if ((uint8_t)d[k] >= 128) return false;
    bool v6;
    uint8_t b[16];
    if (n >= 2 && d[0] == '[' && d[n - 1] == ']') {
        const char *lit = d + 1, *ip6 = lit;
        size_t m = n - 2, m6 = m;
        if (m >= 5 && strncasecmp(lit, "IPv6:", 5) == 0) {
            ip6 = lit + 5;
            m6 = m - 5;
        }
        if (st_ip_parse(lit, m, &v6, b) && !v6) return true;
        return st_ip_parse(ip6, m6, &v6, b) && v6;
    }
    if (ea_domain(d, n)) return true;
    return st_ip_parse(d, n, &v6, b);
}

/* is_ascii_atext (lettre 0.11.26) : caractère ASCII d'un atome. */
static bool ascii_atext(char c) { return alnum_c(c) || (c != 0 && strchr("!#$%&'*+-/=?^_`{|}~", c)); }

/* `contains(is_non_ascii_space_or_control)` (lettre 0.11.24, address/types.rs) : blanc ou
 * contrôle hors ASCII (`char::is_whitespace`, `char::is_control`). email_address 0.2.9 les
 * refuse déjà ; lettre 0.11.24 les refuse aussi de lui-même dans `check_user` et
 * `check_domain`. */
static bool non_ascii_space_or_control(const char *s, size_t n)
{
    src p = {s, n};
    for (size_t i = 0; i < n;) {
        uint32_t c;
        size_t w = ch(&p, i, &c);
        if (c >= 128 && (gc_is_unicode_whitespace(c) || c <= 0x9F)) return true;
        i += w;
    }
    return false;
}

/* `Address::check_domain` (lettre 0.11.26) : longueur (254 octets) avant la conversion, blancs
 * et contrôles hors ASCII refusés ; sinon, forme ASCII, ou nom internationalisé : aucun
 * caractère ASCII hors atome et point, et la conversion doit donner un nom d'hôte (ni adresse
 * entre crochets, ni adresse IP). */
static st_addr_err check_domain(const char *d, size_t n)
{
    if (n > 254) return ST_ADDR_INVALID_DOMAIN;
    if (non_ascii_space_or_control(d, n)) return ST_ADDR_INVALID_DOMAIN;
    if (domain_ascii_ok(d, n)) return ST_ADDR_OK;
    for (size_t k = 0; k < n; k++)
        if ((uint8_t)d[k] < 128 && d[k] != '.' && !ascii_atext(d[k])) return ST_ADDR_INVALID_DOMAIN;
    ge_ds a = {0};
    int r = st_idna_to_ascii_empty((const uint8_t *)d, n, &a);
    st_addr_err e = ST_ADDR_INVALID_DOMAIN;
    if (r < 0) {
        e = ST_ADDR_OOM;
    } else if (r == 0) {
        const char *s = a.s ? a.s : "";
        bool v6;
        uint8_t b[16];
        if (ea_domain(s, a.len) && !(a.len > 0 && s[0] == '[') && !st_ip_parse(s, a.len, &v6, b)) e = ST_ADDR_OK;
    }
    ge_ds_free(&a);
    return e;
}

const char *st_addr_err_text(st_addr_err e)
{
    switch (e) {
    case ST_ADDR_MISSING_PARTS: return "Missing domain or user";
    case ST_ADDR_UNBALANCED: return "Unbalanced angle bracket";
    case ST_ADDR_INVALID_USER: return "Invalid email user";
    case ST_ADDR_INVALID_DOMAIN: return "Invalid email domain";
    case ST_ADDR_INVALID_INPUT: return "Invalid input";
    case ST_ADDR_OOM: return "mémoire épuisée";
    case ST_ADDR_OK: break;
    }
    return "";
}

void st_mailbox_free(st_mailbox *m)
{
    if (!m) return;
    free(m->name);
    free(m->email);
    *m = (st_mailbox){0};
}

void st_mailboxes_free(st_mailbox *v, size_t n)
{
    for (size_t i = 0; i < n; i++) st_mailbox_free(&v[i]);
    free(v);
}

/* `Mailbox::new(name, Address::new(user, domain)?)`. */
static st_addr_err make(raw_mb *r, st_mailbox *out)
{
    if (r->name.oom || r->user.oom || r->dom.oom) return ST_ADDR_OOM;
    /* `Address::check_user` (lettre 0.11.24) */
    if (!ea_local_part(r->user.s, r->user.len) || non_ascii_space_or_control(r->user.s, r->user.len))
        return ST_ADDR_INVALID_USER;
    st_addr_err e = check_domain(r->dom.s, r->dom.len);
    if (e != ST_ADDR_OK) return e;
    ge_ds a = {0};
    ge_ds_catn(&a, r->user.s, r->user.len);
    ge_ds_ch(&a, '@');
    ge_ds_catn(&a, r->dom.s, r->dom.len);
    if (a.oom) {
        ge_ds_free(&a);
        return ST_ADDR_OOM;
    }
    *out = (st_mailbox){0};
    out->at = r->user.len;
    out->email = st_ds_take(&a);
    if (r->has_name) {
        out->name = st_ds_take(&r->name);
        if (!out->name) out->name = st_strdup("");
    }
    if (!out->email || (r->has_name && !out->name)) {
        st_mailbox_free(out);
        return ST_ADDR_OOM;
    }
    return ST_ADDR_OK;
}

st_addr_err st_mailbox_parse(const char *s, size_t n, st_mailbox *out)
{
    src p = {s, n};
    size_t i = skip_uws(&p, 0);
    raw_mb r;
    if (!one(&p, &i, &r)) return ST_ADDR_INVALID_INPUT;
    i = skip_uws(&p, i);
    if (i != n) {
        raw_free(&r);
        return ST_ADDR_INVALID_INPUT;
    }
    st_addr_err e = make(&r, out);
    raw_free(&r);
    return e;
}

st_addr_err st_mailboxes_parse(const char *s, size_t n, st_mailbox **v, size_t *nv)
{
    src p = {s, n};
    *v = nullptr;
    *nv = 0;
    raw_mb *rs = nullptr;
    size_t nr = 0, i = 0;
    raw_mb r;
    if (one(&p, &i, &r)) {
        for (;;) {
            raw_mb *g = realloc(rs, (nr + 1) * sizeof *g);
            if (!g) {
                raw_free(&r);
                for (size_t k = 0; k < nr; k++) raw_free(&rs[k]);
                free(rs);
                return ST_ADDR_OOM;
            }
            rs = g;
            rs[nr++] = r;
            size_t b = skip_uws(&p, i);
            if (b >= n || s[b] != ',') break;
            b = skip_uws(&p, b + 1);
            if (!one(&p, &b, &r)) break;
            i = b;
        }
    }
    st_addr_err e = i == n ? ST_ADDR_OK : ST_ADDR_INVALID_INPUT;
    st_mailbox *out = nullptr;
    size_t no = 0;
    if (e == ST_ADDR_OK && nr) {
        out = calloc(nr, sizeof *out);
        if (!out) e = ST_ADDR_OOM;
        for (size_t k = 0; e == ST_ADDR_OK && k < nr; k++) {
            e = make(&rs[k], &out[k]);
            if (e == ST_ADDR_OK) no++;
        }
    }
    for (size_t k = 0; k < nr; k++) raw_free(&rs[k]);
    free(rs);
    if (e != ST_ADDR_OK) {
        st_mailboxes_free(out, no);
        return e;
    }
    *v = out;
    *nv = no;
    return ST_ADDR_OK;
}

/* `write_word` de lettre 0.11.26 (Display d'un nom ; 0.11.24 mettait entre guillemets un nom
 * qui contenait un 9). */
static bool atom_char(uint8_t c)
{
    return c == '\t' || c == ' ' || (c != 0 && strchr("!#$%&'*+-/=?^_`{|}~", c)) || (c >= '0' && c <= '9') ||
           (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c >= 128;
}

void st_mailbox_display(ge_ds *d, const st_mailbox *m)
{
    if (m->name) {
        size_t a, b, n = strlen(m->name);
        gc_str_trim(m->name, n, &a, &b);
        if (b > a) {
            const char *s = m->name + a;
            size_t k = b - a;
            bool plain = true;
            for (size_t i = 0; i < k; i++)
                if (!atom_char((uint8_t)s[i])) plain = false;
            if (plain) {
                ge_ds_catn(d, s, k);
            } else {
                ge_ds_ch(d, '"');
                for (size_t i = 0; i < k; i++) {
                    uint8_t c = (uint8_t)s[i];
                    /* write_quoted_string_char (lettre 0.11.24) : CR et LF écrits en espace
                     * (0.11.23 rendait une erreur de formatage, une panique dans l'en-tête). */
                    if (c == '\r' || c == '\n') {
                        ge_ds_ch(d, ' ');
                        continue;
                    }
                    bool raw = c == '\t' || c == ' ' || no_ws_ctl(c) || c == 33 || (c >= 35 && c <= 91) ||
                               (c >= 93 && c <= 126) || c >= 128;
                    if (!raw) ge_ds_ch(d, '\\');
                    ge_ds_ch(d, (char)c);
                }
                ge_ds_ch(d, '"');
            }
            ge_ds_cat(d, " <");
            ge_ds_cat(d, m->email);
            ge_ds_ch(d, '>');
            return;
        }
    }
    ge_ds_cat(d, m->email);
}

static void mailboxes_display(ge_ds *d, const st_mailbox *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (i) ge_ds_cat(d, ", ");
        st_mailbox_display(d, &v[i]);
    }
}

/* ---- email-encoding : EmailWriter ------------------------------------------------------- */

#define MAX_LINE_LEN 76u

/* EmailWriter (email-encoding 0.4.3). `lws` : `line_is_white_space`, la ligne en cours ne tient
 * encore que des blancs ; on ne va pas à la ligne après elle (une ligne faite de blancs seuls). */
typedef struct {
    ge_ds *out;
    size_t line_len, spaces;
    bool can_nl, lws;
} ew;

/* `EmailWriter::new` (0.4.3) : une ligne non vide tient autre chose que des blancs (le nom de
 * l'en-tête). */
static ew ew_new(ge_ds *out, size_t line_len, size_t spaces, bool can_nl)
{
    /* email-encoding 0.4.4 : une ligne vide ne se replie pas (elle finirait les en-têtes). */
    return (ew){out, line_len, spaces, can_nl && line_len != 0, line_len == 0};
}

/* `is_white_space` (0.4.3) : rien que des espaces et des tabulations. */
static bool ew_is_ws(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (s[i] != ' ' && s[i] != '\t') return false;
    return true;
}

/* `EmailWriter::wrote` (0.4.3). */
static void ew_wrote(ew *w, bool white_space)
{
    if (!white_space) w->lws = false;
    if (!w->lws) w->can_nl = true;
}

static void ew_spaces(ew *w)
{
    while (w->spaces > 0) {
        ge_ds_ch(w->out, ' ');
        w->line_len++;
        w->spaces--;
    }
}

static void ew_new_line(ew *w)
{
    ge_ds_cat(w->out, "\r\n");
    w->line_len = 0;
    w->can_nl = false;
    w->lws = true;
}

static void ew_str(ew *w, const char *s, size_t n)
{
    ew_spaces(w);
    size_t k = n;
    while (k > 0 && s[k - 1] == ' ') k--;
    w->spaces += n - k;
    if (k) {
        ge_ds_catn(w->out, s, k);
        w->line_len += k;
        ew_wrote(w, ew_is_ws(s, k));
    }
}

static void ew_char(ew *w, char c)
{
    if (c == ' ') {
        w->spaces++;
    } else {
        ew_spaces(w);
        ew_wrote(w, c == '\t');
        ge_ds_ch(w->out, c);
        w->line_len++;
    }
}

/* FoldingEmailWriter::write_str (0.4.3) : pas de nouvelle ligne devant un morceau fait de
 * blancs seuls (elle pourrait finir sans rien d'autre). */
static void ew_fold(ew *w, const char *s, size_t n)
{
    while (n) {
        if (s[0] == ' ') {
            w->spaces++;
            s++;
            n--;
            continue;
        }
        const char *sp = memchr(s, ' ', n);
        size_t k = sp ? (size_t)(sp - s) : n;
        if (w->can_nl && w->spaces >= 1 && w->line_len + w->spaces + k > MAX_LINE_LEN && !ew_is_ws(s, k))
            ew_new_line(w);
        ew_str(w, s, k);
        s += k;
        n -= k;
    }
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64(ge_ds *d, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        ge_ds_ch(d, B64[(v >> 18) & 63]);
        ge_ds_ch(d, B64[(v >> 12) & 63]);
        ge_ds_ch(d, i + 1 < n ? B64[(v >> 6) & 63] : '=');
        ge_ds_ch(d, i + 2 < n ? B64[v & 63] : '=');
    }
}

/* rfc2047::encode. */
static void rfc2047(ew *w, const char *s, size_t n)
{
    bool wrote = false;
    while (n) {
        size_t need = 10 + 2 + w->line_len + 2;
        size_t rem = MAX_LINE_LEN > need ? MAX_LINE_LEN - need : 0;
        size_t un = rem / 4 * 3;
        size_t k = un < n ? un : n;
        while (k > 0 && k < n && ((uint8_t)s[k] & 0xC0) == 0x80) k--;
        if (k == 0) {
            if (wrote || w->spaces >= 1) {
                ew_new_line(w);
                if (w->spaces < 1) w->spaces++;
                continue;
            }
            k = 1;
            while (k < n && ((uint8_t)s[k] & 0xC0) == 0x80) k++;
        }
        ew_str(w, "=?utf-8?b?", 10);
        ge_ds t = {0};
        b64(&t, (const uint8_t *)s, k);
        ew_str(w, t.s ? t.s : "", t.len);
        ge_ds_free(&t);
        ew_str(w, "?=", 2);
        s += k;
        n -= k;
        wrote = true;
    }
}

/* quoted_string::encode (nom d'une adresse). */
static bool alnum_ascii(uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static void quoted_name(ew *w, const char *v)
{
    size_t n = strlen(v), i = 0;
    int strategy = 0; /* 0 Plain, 1 Quoted, 2 QuotedEscaped, 3 Rfc2047 */
    for (; i < n; i++) {
        uint8_t b = (uint8_t)v[i];
        if (!alnum_ascii(b) && b != '-' && b != '_' && b != '.') {
            strategy = 1;
            break;
        }
    }
    for (; i < n; i++) {
        uint8_t b = (uint8_t)v[i];
        if (!alnum_ascii(b) && b != ' ' && b != '-' && b != '_' && b != '.') {
            strategy = 2;
            break;
        }
    }
    for (; i < n; i++) {
        uint8_t b = (uint8_t)v[i];
        if (!alnum_ascii(b) && b != '\\' && b != '"' && b != ' ' && b != '-' && b != '_' && b != '.') {
            strategy = 3;
            break;
        }
    }
    if (strategy == 0) {
        ew_str(w, v, n);
    } else if (strategy == 1) {
        ew_char(w, '"');
        ew_fold(w, v, n);
        ew_char(w, '"');
    } else if (strategy == 2) {
        ew_char(w, '"');
        for (size_t k = 0; k < n; k++) {
            if (v[k] == '\\')
                ew_fold(w, "\\\\", 2);
            else if (v[k] == '"')
                ew_fold(w, "\\\"", 2);
            else if (v[k] == ' ')
                w->spaces++;
            else
                ew_fold(w, v + k, 1);
        }
        ew_char(w, '"');
    } else {
        rfc2047(w, v, n);
    }
}

static void mailboxes_encode(ew *w, const st_mailbox *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (i) {
            ew_char(w, ',');
            w->spaces++;
        }
        if (v[i].name) {
            quoted_name(w, v[i].name);
            w->spaces++;
            ew_char(w, '<');
        }
        ew_str(w, v[i].email, strlen(v[i].email));
        if (v[i].name) ew_char(w, '>');
    }
}

/* `allowed_char` (lettre 0.11.26) : tabulation et ASCII imprimable ; les autres contrôles sont
 * encodés comme les caractères hors ASCII. */
static bool allowed_byte(uint8_t c) { return c == '\t' || (c >= ' ' && c <= '~'); }

/* HeaderValueEncoder::encode(name, value). */
static void header_encode(ge_ds *out, const char *name, const char *v)
{
    ew w = ew_new(out, strlen(name) + 2, 0, false);
    ge_ds buf = {0};
    size_t n = strlen(v), a = 0;
    while (a < n) {
        const char *sp = memchr(v + a, ' ', n - a);
        size_t b = sp ? (size_t)(sp - v) + 1 : n;
        bool ok = true;
        for (size_t i = a; i < b; i++)
            if (!allowed_byte((uint8_t)v[i])) ok = false;
        if (ok) {
            if (buf.len) {
                size_t k = buf.len;
                while (k > 0 && buf.s[k - 1] == ' ') k--;
                rfc2047(&w, buf.s, k);
                w.spaces += buf.len - k;
                buf.len = 0;
            }
            ew_fold(&w, v + a, b - a);
        } else {
            ge_ds_catn(&buf, v + a, b - a);
        }
        a = b;
    }
    if (buf.len) {
        size_t k = buf.len;
        while (k > 0 && buf.s[k - 1] == ' ') k--;
        rfc2047(&w, buf.s, k);
        w.spaces += buf.len - k;
    }
    ge_ds_free(&buf);
    ew_spaces(&w);
}

/* ---- corps : choix du codage, quoted-printable, base64 -------------------------------------- */

static bool line_too_long(const char *b, size_t n)
{
    size_t last = 0;
    for (size_t i = 0; i < n; i++)
        if (b[i] == '\n') {
            if (i - last >= 76) return true;
            last = i;
        }
    return n - last >= 76;
}

/* `has_nul_or_bare_line_ending` (email-encoding 0.4.3) d'une `str` : un NUL, ou un CR qui ne
 * précède pas un LF (un LF seul passe : les fins de ligne d'une `str` deviennent CRLF). Ni 7bit
 * ni 8bit ne les représentent (RFC 2045, 2.7 et 2.8). */
static bool has_nul_or_bare_cr(const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (b[i] == '\0' || (b[i] == '\r' && (i + 1 >= n || b[i + 1] != '\n'))) return true;
    return false;
}

/* 0 7bit, 1 8bit, 2 quoted-printable, 3 base64 (`Encoding::choose(s, false)` d'une String,
 * email-encoding 0.4.3 : `must_encode` = ligne trop longue, NUL ou CR nu). */
static int choose(const char *b, size_t n)
{
    bool ascii = true;
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)b[i] >= 128) ascii = false;
    bool must_encode = line_too_long(b, n) || has_nul_or_bare_cr(b, n);
    if (ascii && !must_encode) return 0;
    size_t esc = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)b[i];
        if (!(c == '\t' || (c >= ' ' && c <= '~'))) esc++;
    }
    return esc <= n / 3 ? 2 : 3;
}

static void crlf(ge_ds *d, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) ge_ds_ch(d, '\r');
        ge_ds_ch(d, s[i]);
    }
}

typedef struct {
    ge_ds *r;
    size_t on_line, backup;
} qp;

static void qp_append(qp *q, const char *t, size_t k)
{
    if (q->on_line + k > 76) {
        if (q->on_line == 76) {
            size_t bp = q->backup;
            q->on_line = q->r->len - bp;
            /* insert_str(backup, "=\r\n") */
            ge_ds_catn(q->r, "   ", 3);
            if (!q->r->oom) {
                memmove(q->r->s + bp + 3, q->r->s + bp, q->r->len - 3 - bp);
                memcpy(q->r->s + bp, "=\r\n", 3);
            }
        } else {
            ge_ds_cat(q->r, "=\r\n");
            q->on_line = 0;
        }
    }
    ge_ds_catn(q->r, t, k);
    q->on_line += k;
    q->backup = q->r->len - k;
}

static void qp_trailing(qp *q)
{
    if (!q->r->len) return;
    char c = q->r->s[q->r->len - 1];
    if (c != ' ' && c != '\t') return;
    q->on_line = q->on_line ? q->on_line - 1 : 0;
    q->r->len--;
    q->r->s[q->r->len] = 0;
    qp_append(q, c == ' ' ? "=20" : "=09", 3);
}

static bool qp_needs(uint8_t c) { return c == '=' || !(c == '\t' || (c >= ' ' && c <= '~')); }

static void qp_encode(ge_ds *r, const uint8_t *in, size_t n)
{
    qp q = {r, 0, 0};
    bool was_cr = false;
    static const char HX[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        uint8_t b = in[i];
        if (was_cr) {
            if (b == '\n') {
                qp_trailing(&q);
                ge_ds_cat(r, "\r\n");
                q.on_line = 0;
                was_cr = false;
                continue;
            }
            qp_append(&q, "=0D", 3);
        }
        if (b == '\r') {
            was_cr = true;
            continue;
        }
        was_cr = false;
        if (76 - q.on_line >= 3 && !qp_needs(b)) {
            size_t run = 1, max = 76 - q.on_line - 2;
            ge_ds_ch(r, (char)b);
            while (i + 1 < n && run < max && !qp_needs(in[i + 1])) {
                ge_ds_ch(r, (char)in[++i]);
                run++;
            }
            q.on_line += run;
            q.backup = r->len;
            continue;
        }
        if (b == '=') {
            qp_append(&q, "=3D", 3);
        } else if (b == '\t' || (b >= ' ' && b <= '~')) {
            char c = (char)b;
            qp_append(&q, &c, 1);
        } else {
            char h[3] = {'=', HX[b >> 4], HX[b & 15]};
            qp_append(&q, h, 3);
        }
    }
    if (was_cr)
        qp_append(&q, "=0D", 3);
    else
        qp_trailing(&q);
}

static void b64_body(ge_ds *d, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i += 57) {
        if (i) ge_ds_cat(d, "\r\n");
        b64(d, p + i, n - i < 57 ? n - i : 57);
    }
}

/* ---- message --------------------------------------------------------------------------- */

typedef struct {
    char *name;
    char *raw;
    ge_ds enc;
} hdr;

typedef struct {
    hdr h[8];
    size_t n;
} hdrs;

static hdr *hfind(hdrs *hs, const char *name)
{
    for (size_t i = 0; i < hs->n; i++)
        if (strcasecmp(hs->h[i].name, name) == 0) return &hs->h[i];
    return nullptr;
}

/* `Headers::insert_raw` : remplace en place, sinon ajoute. */
static void hset(hdrs *hs, const char *name, char *raw, ge_ds *enc)
{
    hdr *h = hfind(hs, name);
    if (!h) {
        h = &hs->h[hs->n++];
        h->name = (char *)name;
    } else {
        free(h->raw);
        ge_ds_free(&h->enc);
    }
    h->raw = raw;
    h->enc = *enc;
    *enc = (ge_ds){0};
}

static void hfree(hdrs *hs)
{
    for (size_t i = 0; i < hs->n; i++) {
        free(hs->h[i].raw);
        ge_ds_free(&hs->h[i].enc);
    }
    hs->n = 0;
}

/* En-tête de boîtes (From, To) : valeur brute (Display) et valeur codée. */
static void set_mailboxes(hdrs *hs, const char *name, const st_mailbox *v, size_t n)
{
    ge_ds raw = {0}, enc = {0};
    ge_ds_catn(&raw, "", 0);
    ge_ds_catn(&enc, "", 0);
    mailboxes_display(&raw, v, n);
    ew w = ew_new(&enc, strlen(name) + 2, 0, false);
    mailboxes_encode(&w, v, n);
    ew_spaces(&w);
    hset(hs, name, st_ds_take(&raw), &enc);
}

void st_mailboxes_display(ge_ds *d, const st_mailbox *v, size_t n) { mailboxes_display(d, v, n); }

void st_mailboxes_header(ge_ds *d, const char *name, const st_mailbox *v, size_t n)
{
    ge_ds_cat(d, name);
    ge_ds_cat(d, ": ");
    ew w = ew_new(d, strlen(name) + 2, 0, false);
    mailboxes_encode(&w, v, n);
    ew_spaces(&w);
    ge_ds_cat(d, "\r\n");
}

/* `MessageBuilder::mailbox(H(mbox))` : relit l'en-tête existant et y ajoute, ou le remplace. */
static void add_mailbox(hdrs *hs, const char *name, const st_mailbox *m)
{
    hdr *h = hfind(hs, name);
    if (h) {
        st_mailbox *v;
        size_t nv;
        if (st_mailboxes_parse(h->raw, strlen(h->raw), &v, &nv) == ST_ADDR_OK) {
            st_mailbox *g = realloc(v, (nv + 1) * sizeof *g);
            if (g) {
                g[nv] = *m;
                set_mailboxes(hs, name, g, nv + 1);
                st_mailboxes_free(g, nv);
                return;
            }
            st_mailboxes_free(v, nv);
        }
    }
    set_mailboxes(hs, name, m, 1);
}

static void set_text(hdrs *hs, const char *name, const char *value)
{
    ge_ds enc = {0};
    ge_ds_catn(&enc, "", 0);
    header_encode(&enc, name, value);
    hset(hs, name, st_strdup(value), &enc);
}

static void set_pre(hdrs *hs, const char *name, const char *value)
{
    ge_ds enc = {0};
    ge_ds_cat(&enc, value);
    hset(hs, name, st_strdup(value), &enc);
}

void st_mail_msg_free(st_mail_msg *m)
{
    if (!m) return;
    ge_ds_free(&m->data);
    free(m->from);
    for (size_t i = 0; i < m->n_to; i++) free(m->to[i]);
    free(m->to);
    *m = (st_mail_msg){0};
}

static void http_date(char out[40], int64_t t)
{
    static const char *const D[] = {"Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
    static const char *const M[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int64_t days = t / 86400, sec = t % 86400;
    if (sec < 0) {
        sec += 86400;
        days--;
    }
    int64_t wd = ((days % 7) + 7) % 7;
    /* jours depuis 1970 → date civile (Howard Hinnant) */
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    snprintf(out, 40, "%s, %02d %s %04d %02d:%02d:%02d +0000", D[wd], (int)d, M[m - 1], (int)y, (int)(sec / 3600),
             (int)(sec / 60 % 60), (int)(sec % 60));
}

static void fail(ge_ds *err, const char *ctx, const char *why)
{
    st_ds_printf(err, "%s: %s", ctx, why);
}

bool st_mail_build(const char *from, const char *to, const char *title, const char *body, const char *event,
                   const char *level, const char *key, const char *at_utc, int64_t date, st_mail_msg *out,
                   ge_ds *err)
{
    *out = (st_mail_msg){0};
    st_mailbox fm;
    st_addr_err e = st_mailbox_parse(from, strlen(from), &fm);
    if (e != ST_ADDR_OK) {
        fail(err, "courriel : expéditeur invalide", st_addr_err_text(e));
        return false;
    }
    hdrs hs = {0};
    /* subject : « {title} — {90 premiers caractères du corps} » */
    ge_ds subj = {0};
    ge_ds_cat(&subj, title);
    ge_ds_cat(&subj, " — ");
    ge_ds_sv(&subj, ge_sv_take_chars(ge_sv_cstr(body), 90));
    add_mailbox(&hs, "From", &fm);
    st_mailbox_free(&fm);
    set_text(&hs, "Subject", subj.s ? subj.s : "");
    ge_ds_free(&subj);
    /* destinataires : to.split(',').map(trim).filter(non vide) */
    bool ok = true;
    size_t n = strlen(to), a = 0;
    for (size_t i = 0; ok && i <= n; i++) {
        if (i < n && to[i] != ',') continue;
        size_t s0, s1;
        gc_str_trim(to + a, i - a, &s0, &s1);
        if (s1 > s0) {
            st_mailbox m;
            e = st_mailbox_parse(to + a + s0, s1 - s0, &m);
            if (e != ST_ADDR_OK) {
                fail(err, "courriel : destinataire invalide", st_addr_err_text(e));
                ok = false;
            } else {
                add_mailbox(&hs, "To", &m);
                st_mailbox_free(&m);
            }
        }
        a = i + 1;
    }
    if (!ok) {
        hfree(&hs);
        return false;
    }
    set_text(&hs, "Content-Type", "text/plain; charset=utf-8");
    /* corps */
    ge_ds text = {0};
    st_ds_printf(&text,
                 "%s\n\n%s\nÉvénement : %s (%s), clé %s\nHeure : %s UTC\n\nEnvoyé par %s (Réglages › "
                 "Alertes envoyées).\n",
                 body, title, event, level, key, at_utc,
                 /* « RTKC Station » pour le programme unique (règle du nom servi), texte exact du Rust sinon */
                 st_prov_texte("Station de RTK Community", "RTKC Station"));
    int enc = choose(text.s ? text.s : "", text.len);
    ge_ds c = {0}, coded = {0};
    ge_ds_catn(&c, "", 0);
    ge_ds_catn(&coded, "", 0);
    crlf(&c, text.s ? text.s : "", text.len);
    ge_ds_free(&text);
    if (enc == 2)
        qp_encode(&coded, (const uint8_t *)c.s, c.len);
    else if (enc == 3)
        b64_body(&coded, (const uint8_t *)c.s, c.len);
    else
        ge_ds_catn(&coded, c.s, c.len);
    ge_ds_free(&c);
    set_pre(&hs, "Content-Transfer-Encoding", enc == 0 ? "7bit" : enc == 1 ? "8bit" : enc == 2 ? "quoted-printable" : "base64");
    /* lettre 0.11.25 et suivantes : `MIME-Version: 1.0` après les en-têtes posés avant le corps. */
    set_pre(&hs, "MIME-Version", "1.0");
    char dt[40];
    http_date(dt, date);
    set_pre(&hs, "Date", dt);
    /* build : From relu (un seul), enveloppe relue des en-têtes */
    const char *why = nullptr;
    hdr *fh = hfind(&hs, "From"), *th = hfind(&hs, "To");
    st_mailbox *fv = nullptr, *tv = nullptr;
    size_t nf = 0, nt = 0;
    if (!fh || st_mailboxes_parse(fh->raw, strlen(fh->raw), &fv, &nf) != ST_ADDR_OK) {
        why = "missing source address, invalid envelope";
    } else if (nf > 1) {
        why = "there can only be one source address";
    } else {
        if (th && st_mailboxes_parse(th->raw, strlen(th->raw), &tv, &nt) != ST_ADDR_OK) {
            tv = nullptr;
            nt = 0;
        }
        if (!nt) why = "missing destination address, invalid envelope";
    }
    if (why) {
        fail(err, "courriel : message", why);
        st_mailboxes_free(fv, nf);
        st_mailboxes_free(tv, nt);
        ge_ds_free(&coded);
        hfree(&hs);
        return false;
    }
    if (nf == 1) {
        out->from = fv[0].email;
        fv[0].email = nullptr;
    }
    out->to = calloc(nt, sizeof *out->to);
    for (size_t i = 0; out->to && i < nt; i++) {
        out->to[i] = tv[i].email;
        tv[i].email = nullptr;
    }
    out->n_to = out->to ? nt : 0;
    for (size_t i = 0; i < out->n_to; i++)
        for (const char *p = out->to[i]; *p; p++)
            if ((uint8_t)*p >= 128) out->non_ascii_addr = true;
    if (out->from)
        for (const char *p = out->from; *p; p++)
            if ((uint8_t)*p >= 128) out->non_ascii_addr = true;
    st_mailboxes_free(fv, nf);
    st_mailboxes_free(tv, nt);
    ge_ds_catn(&out->data, "", 0);
    for (size_t i = 0; i < hs.n; i++) {
        ge_ds_cat(&out->data, hs.h[i].name);
        ge_ds_cat(&out->data, ": ");
        ge_ds_catn(&out->data, hs.h[i].enc.s, hs.h[i].enc.len);
        ge_ds_cat(&out->data, "\r\n");
    }
    ge_ds_cat(&out->data, "\r\n");
    ge_ds_catn(&out->data, coded.s, coded.len);
    ge_ds_free(&coded);
    hfree(&hs);
    if (out->data.oom || (nt && !out->to)) {
        st_mail_msg_free(out);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    return true;
}

/* ---- SMTP ------------------------------------------------------------------------------- */

void st_smtp_resp_free(st_smtp_resp *r)
{
    if (!r) return;
    for (size_t i = 0; i < r->n; i++) free(r->lines[i]);
    free(r->lines);
    *r = (st_smtp_resp){0};
}

/* parse_code en flux : 1 ok (*code), 0 incomplet, -1 erreur (Tag, à l'octet *at). */
static int code3(const char *s, size_t n, uint16_t *code, size_t *at)
{
    static const char *const SET[3] = {"2345", "012345", "0123456789"};
    uint16_t v = 0;
    for (size_t k = 0; k < 3; k++) {
        if (k >= n) return 0;
        if (!s[k] || !strchr(SET[k], s[k])) {
            *at = k;
            return -1;
        }
        v = (uint16_t)(v * 10 + (uint16_t)(s[k] - '0'));
    }
    *code = v;
    return 1;
}

static const char *find_crlf(const char *s, size_t n)
{
    for (size_t i = 0; i + 1 < n; i++)
        if (s[i] == '\r' && s[i + 1] == '\n') return s + i;
    return nullptr;
}

static void nom_err(ge_ds *err, const char *kind, const char *at, size_t n)
{
    st_ds_printf(err, "error %s at: ", kind);
    ge_ds_catn(err, at, n);
}

/* parse_line (lettre 0.11.24) en flux sur s[0..k) : code, puis « - » ou « » suivi du texte
 * jusqu'au CRLF, ou CRLF juste après le code (RFC 5321 4.2 : texte facultatif). 1 ligne lue
 * (*code, texte [*txt, *tn), *last, *used octets pris), 0 incomplet, -1 erreur (texte nom :
 * l'erreur d'`alt` est celle de sa dernière branche, `peek(tag("\r\n"))`, après le code). */
static int parse_line(const char *s, size_t k, uint16_t *code, const char **txt, size_t *tn, bool *last,
                      size_t *used, ge_ds *err)
{
    size_t at = 0;
    int r = code3(s, k, code, &at);
    if (r == 0) return 0;
    if (r < 0) {
        nom_err(err, "Tag", s + at, k - at);
        return -1;
    }
    if (k < 4) return 0;
    if (s[3] == '-' || s[3] == ' ') {
        const char *e = find_crlf(s + 4, k - 4);
        if (!e) return 0;
        *txt = s + 4;
        *tn = (size_t)(e - (s + 4));
        *last = s[3] == ' ';
        *used = (size_t)(e + 2 - s);
        return 1;
    }
    if (s[3] == '\r') {
        if (k < 5) return 0;
        if (s[4] == '\n') {
            *txt = s + 3;
            *tn = 0;
            *last = true;
            *used = 5;
            return 1;
        }
    }
    nom_err(err, "Tag", s + 3, k - 3);
    return -1;
}

/* ResponseParser (lettre 0.11.24) : code de la première ligne et lignes du message. */
typedef struct {
    bool has_code;
    uint16_t code;
    char **lines;
    size_t n, cap;
} rparser;

static void rparser_free(rparser *q)
{
    for (size_t i = 0; i < q->n; i++) free(q->lines[i]);
    free(q->lines);
    *q = (rparser){0};
}

/* `ResponseParser::push` : 1 réponse finie (*out, q remis à zéro), 0 ligne ajoutée, -1 code
 * différent de celui de la première ligne (échec nom « Not », entrée vide), -2 mémoire. */
static int rparser_push(rparser *q, uint16_t code, const char *txt, size_t tn, bool last, st_smtp_resp *out)
{
    if (!q->has_code) {
        q->has_code = true;
        q->code = code;
    }
    if (q->code != code) return -1;
    if (q->n == q->cap) {
        size_t nc = q->cap ? q->cap * 2 : 8;
        char **g = realloc(q->lines, nc * sizeof *g);
        if (!g) return -2;
        q->lines = g;
        q->cap = nc;
    }
    char *l = st_strndup(txt, tn);
    if (!l) return -2;
    q->lines[q->n++] = l;
    if (!last) return 0;
    *out = (st_smtp_resp){q->code, q->lines, q->n};
    *q = (rparser){0};
    return 1;
}

st_smtp_parse st_smtp_parse_response(const char *buf, size_t n, st_smtp_resp *out, ge_ds *err)
{
    *out = (st_smtp_resp){0};
    rparser q = {0};
    const char *s = buf;
    size_t k = n;
    /* parse_response (lettre 0.11.24) : parse_line puis ResponseParser::push, ligne à ligne */
    for (;;) {
        uint16_t c;
        const char *t;
        size_t tn, used;
        bool last;
        int r = parse_line(s, k, &c, &t, &tn, &last, &used, err);
        if (r <= 0) {
            rparser_free(&q);
            return r == 0 ? ST_SMTP_PARSE_INCOMPLETE : ST_SMTP_PARSE_ERROR;
        }
        int p = rparser_push(&q, c, t, tn, last, out);
        if (p < 0) {
            rparser_free(&q);
            ge_ds_cat(err, p == -1 ? "error Not at: " : "mémoire épuisée");
            return ST_SMTP_PARSE_ERROR;
        }
        if (p == 1) return ST_SMTP_PARSE_OK;
        s += used;
        k -= used;
    }
}

/* Erreur de `str::from_utf8` (`Utf8Error`, Display) d'une ligne : faux si valide. La ligne finit
 * par un LF : une séquence n'y est jamais tronquée. */
static bool utf8_error(const uint8_t *p, size_t n, ge_ds *err)
{
    for (size_t i = 0; i < n;) {
        uint8_t c = p[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t w = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        size_t bad = 0;
        bool trunc = false;
        if (w == 0) {
            bad = 1;
        } else {
            uint8_t lo = 0x80, hi = 0xbf;
            if (c == 0xe0)
                lo = 0xa0;
            else if (c == 0xed)
                hi = 0x9f;
            else if (c == 0xf0)
                lo = 0x90;
            else if (c == 0xf4)
                hi = 0x8f;
            for (size_t k = 1; k < w; k++) {
                if (i + k >= n) {
                    trunc = true;
                    break;
                }
                uint8_t d = p[i + k];
                if (!(k == 1 ? d >= lo && d <= hi : d >= 0x80 && d <= 0xbf)) {
                    bad = k;
                    break;
                }
            }
            if (!trunc && !bad) {
                i += w;
                continue;
            }
        }
        if (trunc)
            st_ds_printf(err, "incomplete utf-8 byte sequence from index %zu", i);
        else
            st_ds_printf(err, "invalid utf-8 sequence of %zu bytes from index %zu", bad, i);
        return true;
    }
    return false;
}

/* MAX_RESPONSE_BYTES (lettre 0.11.24) : seule borne d'une réponse, plus de borne par ligne
 * (MAX_RESPONSE_LINE_BYTES, 1000, retirée : Microsoft 365 envoie des lignes plus longues). */
#define MAX_RESPONSE_BYTES 100000u

struct st_smtp_reader {
    ge_ds buf;         /* `buffer` : lignes lues de la réponse */
    size_t line_start; /* ResponseParser::line_start */
    rparser q;
};

st_smtp_reader *st_smtp_reader_new(void)
{
    st_smtp_reader *rd = calloc(1, sizeof *rd);
    return rd;
}

static void reader_reset(st_smtp_reader *rd)
{
    ge_ds_free(&rd->buf);
    rparser_free(&rd->q);
    rd->line_start = 0;
}

void st_smtp_reader_reset(st_smtp_reader *rd)
{
    if (rd) reader_reset(rd);
}

void st_smtp_reader_free(st_smtp_reader *rd)
{
    if (!rd) return;
    reader_reset(rd);
    free(rd);
}

static st_smtp_parse read_fail(st_smtp_reader *rd, ge_ds *err, const char *why)
{
    reader_reset(rd);
    ge_ds_cat(err, "response error: ");
    ge_ds_cat(err, why);
    return ST_SMTP_PARSE_ERROR;
}

size_t st_smtp_reader_room(const st_smtp_reader *rd) { return MAX_RESPONSE_BYTES - rd->buf.len; }

st_smtp_parse st_smtp_read_stall(st_smtp_reader *rd, size_t avail, bool eof, ge_ds *err)
{
    /* read_response_line : `take(limit).read_until(b'\n')` rend `limit` octets sans LF */
    size_t limit = MAX_RESPONSE_BYTES - rd->buf.len;
    if (limit == 0 || avail >= limit) return read_fail(rd, err, "SMTP response too large");
    if (!eof) return ST_SMTP_PARSE_INCOMPLETE;
    /* fin du flux : au début d'une ligne (read_response) ou au milieu */
    return read_fail(rd, err, "incomplete response");
}

st_smtp_parse st_smtp_read_line(st_smtp_reader *rd, const char *q, size_t ln, st_smtp_resp *out, ge_ds *err)
{
    *out = (st_smtp_resp){0};
    ge_ds u = {0};
    if (utf8_error((const uint8_t *)q, ln, &u)) {
        st_smtp_parse r = read_fail(rd, err, u.s ? u.s : "");
        ge_ds_free(&u);
        return r;
    }
    ge_ds_catn(&rd->buf, q, ln);
    if (rd->buf.oom) return read_fail(rd, err, "mémoire épuisée");
    /* ResponseParser::parse : seul un CRLF finit une ligne (après un LF nu, la même ligne
     * continue) ; chaque ligne n'est lue qu'une fois (0.11.23 relisait tout le tampon). */
    if (rd->buf.len < 2 || rd->buf.s[rd->buf.len - 2] != '\r') return ST_SMTP_PARSE_INCOMPLETE;
    const char *line = rd->buf.s + rd->line_start;
    size_t lk = rd->buf.len - rd->line_start;
    rd->line_start = rd->buf.len;
    uint16_t c;
    const char *t;
    size_t tn, lu;
    bool last;
    ge_ds e = {0};
    int r = parse_line(line, lk, &c, &t, &tn, &last, &lu, &e);
    if (r <= 0) {
        st_smtp_parse x = read_fail(rd, err, r == 0 ? "incomplete response" : e.s ? e.s : "");
        ge_ds_free(&e);
        return x;
    }
    ge_ds_free(&e);
    int k = rparser_push(&rd->q, c, t, tn, last, out);
    if (k < 0) return read_fail(rd, err, k == -1 ? "error Not at: " : "mémoire épuisée");
    if (k == 0) return ST_SMTP_PARSE_INCOMPLETE;
    reader_reset(rd);
    return ST_SMTP_PARSE_OK;
}

st_smtp_parse st_smtp_read(st_smtp_reader *rd, const char *p, size_t n, bool eof, size_t *used, st_smtp_resp *out,
                           ge_ds *err)
{
    *out = (st_smtp_resp){0};
    *used = 0;
    for (;;) {
        size_t limit = st_smtp_reader_room(rd), avail = n - *used, m = avail < limit ? avail : limit;
        const char *q = p + *used, *nl = m ? memchr(q, '\n', m) : nullptr;
        if (!nl) return st_smtp_read_stall(rd, avail, eof, err);
        size_t ln = (size_t)(nl - q) + 1;
        *used += ln;
        st_smtp_parse r = st_smtp_read_line(rd, q, ln, out, err);
        if (r != ST_SMTP_PARSE_INCOMPLETE) return r;
    }
}

/* `split_whitespace` : mot suivant à partir de *i. */
static bool next_word(const char *line, size_t *i, ge_sv *t)
{
    src p = {line, strlen(line)};
    size_t a = skip_uws(&p, *i), j = a;
    uint32_t c;
    size_t w;
    while ((w = ch(&p, j, &c)) && !gc_is_unicode_whitespace(c)) j += w;
    *t = (ge_sv){line + a, j - a};
    *i = j;
    return j > a;
}

/* Premier mot (split_whitespace) d'une ligne. */
static ge_sv first_word(const char *line)
{
    size_t i = 0;
    ge_sv t;
    (void)next_word(line, &i, &t);
    return t;
}

static bool digits_1_3(ge_sv s)
{
    if (s.n < 1 || s.n > 3) return false;
    for (size_t i = 0; i < s.n; i++)
        if (s.p[i] < '0' || s.p[i] > '9') return false;
    return true;
}

void st_smtp_message_joined(ge_ds *d, const st_smtp_resp *r)
{
    if (!r->n) return;
    /* enhanced_status_code */
    ge_sv rep = {nullptr, 0};
    char cls = r->code / 100 == 2 ? '2' : r->code / 100 == 4 ? '4' : r->code / 100 == 5 ? '5' : 0;
    ge_sv w = first_word(r->lines[0]);
    if (cls && w.n) {
        const char *d1 = memchr(w.p, '.', w.n);
        if (d1) {
            ge_sv a = {w.p, (size_t)(d1 - w.p)}, rest = {d1 + 1, w.n - a.n - 1};
            const char *d2 = memchr(rest.p, '.', rest.n);
            if (d2) {
                ge_sv sub = {rest.p, (size_t)(d2 - rest.p)}, det = {d2 + 1, rest.n - sub.n - 1};
                if (a.n == 1 && a.p[0] == cls && digits_1_3(sub) && digits_1_3(det)) rep = w;
            }
        }
    }
    ge_ds_cat(d, r->lines[0]);
    for (size_t i = 1; i < r->n; i++) {
        ge_ds_ch(d, ' ');
        const char *l = r->lines[i];
        if (rep.p && strncmp(l, rep.p, rep.n) == 0 && l[rep.n] == ' ') {
            ge_sv t = ge_sv_trim_start(ge_sv_cstr(l + rep.n));
            ge_ds_sv(d, t);
        } else {
            ge_ds_cat(d, l);
        }
    }
}

void st_smtp_code_error(ge_ds *d, const st_smtp_resp *r)
{
    unsigned sev = r->code / 100;
    if (sev == 4)
        st_ds_printf(d, "transient error (%u): ", (unsigned)r->code);
    else if (sev == 5)
        st_ds_printf(d, "permanent error (%u): ", (unsigned)r->code);
    else {
        ge_ds_cat(d, "internal client error: Unknown error code");
        return;
    }
    st_smtp_message_joined(d, r);
}

ge_sv st_smtp_first_word(const st_smtp_resp *r) { return r->n ? first_word(r->lines[0]) : (ge_sv){"", 0}; }

/* Égalité après `to_ascii_uppercase` : seules les lettres ASCII sont repliées, indépendamment
 * de la locale. */
static bool sv_eq_ascii_ci(ge_sv t, const char *mot)
{
    size_t n = strlen(mot);
    if (t.n != n) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)t.p[i];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
        if (c != (unsigned char)mot[i]) return false;
    }
    return true;
}

/* `ServerInfo::from_response` (lettre 0.11.26) : une ligne vide ou faite de blancs est passée
 * (0.11.23 paniquait sur `split_whitespace().next().unwrap()`) ; mots-clés et mécanismes lus
 * sans tenir compte de la casse (0.11.26 : « starttls » en minuscules ne fait plus sauter le
 * passage en TLS). */
int st_smtp_server_info(const st_smtp_resp *r, st_smtp_info *out)
{
    *out = (st_smtp_info){0};
    if (!r->n || !first_word(r->lines[0]).n) return 1;
    for (size_t i = 0; i < r->n; i++) {
        const char *l = r->lines[i];
        size_t pos = 0;
        ge_sv t;
        if (!next_word(l, &pos, &t)) continue;
        if (sv_eq_ascii_ci(t, "8BITMIME"))
            out->eight_bit_mime = true;
        else if (sv_eq_ascii_ci(t, "SMTPUTF8"))
            out->smtp_utf8 = true;
        else if (sv_eq_ascii_ci(t, "STARTTLS"))
            out->starttls = true;
        else if (sv_eq_ascii_ci(t, "AUTH"))
            while (next_word(l, &pos, &t)) {
                if (sv_eq_ascii_ci(t, "PLAIN")) out->auth_plain = true;
                if (sv_eq_ascii_ci(t, "LOGIN")) out->auth_login = true;
                if (sv_eq_ascii_ci(t, "XOAUTH2")) out->auth_xoauth2 = true;
            }
    }
    return 0;
}

/* ClientCodec::encode puis ClientCodec::terminator (lettre 0.11.24). Un point en tête de ligne
 * est doublé, une ligne commençant aussi après un CR ou un LF nus (0.11.23 : après un CRLF
 * seulement, d'où l'injection de commandes SMTP par un corps aux fins de ligne nues). La fin
 * des données n'ajoute le CRLF qu'à une dernière ligne qu'un CRLF ne finit pas (#1175). */
void st_smtp_data(ge_ds *d, const char *msg, size_t n)
{
    enum { MIDDLE, STARTING, AFTER_BARE_LF, START } st = START; /* CodecStatus */
    for (size_t i = 0; i < n; i++) {
        char b = msg[i];
        if (b == '.' && st != MIDDLE) ge_ds_ch(d, '.');
        ge_ds_ch(d, b);
        if (b == '\r')
            st = STARTING;
        else if (b == '\n')
            st = st == STARTING ? START : AFTER_BARE_LF;
        else
            st = MIDDLE;
    }
    ge_ds_cat(d, st == START ? ".\r\n" : "\r\n.\r\n");
}

static bool eq_ic(const char *a, size_t n, const char *b) { return strlen(b) == n && strncasecmp(a, b, n) == 0; }

int st_smtp_login_answer(const char *c, size_t n)
{
    if (eq_ic(c, n, "User Name") || eq_ic(c, n, "Username:") || eq_ic(c, n, "Username") ||
        (n == 10 && strncasecmp(c, "User Name", 9) == 0 && c[9] == 0))
        return 0;
    if (eq_ic(c, n, "Password") || eq_ic(c, n, "Password:") || (n == 9 && strncasecmp(c, "Password", 8) == 0 && c[8] == 0))
        return 1;
    return -1;
}
