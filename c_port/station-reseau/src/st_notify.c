/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/notify.rs, partie sans réseau (lot A, tranche 2). Voir st_notify.h. */
#include "station/st_notify.h"

#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_provenance.h"
#include "../../station/src/st_util.h"

/* `char::is_whitespace` (propriété White_Space d'Unicode). */
static bool is_ws(uint32_t c)
{
    return (c >= 0x09 && c <= 0x0d) || c == 0x20 || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

static bool has_ws(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (w == 0) {
            i++;
            continue;
        }
        if (is_ws(cp)) return true;
        i += w;
    }
    return false;
}

static bool prefix(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

bool st_parse_smtp(const char *u, st_smtp_tls *tls, char **host, uint16_t *port, ge_ds *err)
{
    const char *rest;
    st_smtp_tls t;
    uint16_t def;
    if (prefix(u, "smtps://")) {
        rest = u + 8;
        t = ST_SMTP_IMPLICIT;
        def = 465;
    } else if (prefix(u, "smtp://")) {
        rest = u + 7;
        t = ST_SMTP_STARTTLS;
        def = 587;
    } else {
        ge_ds_cat(err, "[notify] email_smtp : smtps://hôte:465 ou smtp://hôte:587 attendu");
        return false;
    }
    size_t an = strlen(rest);
    while (an && rest[an - 1] == '/') an--;
    bool bad = an == 0 || has_ws(u, strlen(u));
    for (size_t i = 0; i < an && !bad; i++) bad = rest[i] == '@' || rest[i] == '/' || rest[i] == ' ';
    if (bad) {
        ge_ds_cat(err, "[notify] email_smtp : serveur sans identifiant ni chemin (le mot de passe va dans un fichier "
                       "de secrets/)");
        return false;
    }
    size_t colon = SIZE_MAX;
    for (size_t i = 0; i < an; i++)
        if (rest[i] == ':') colon = i;
    size_t hn = an;
    uint16_t p = def;
    if (colon != SIZE_MAX) {
        hn = colon;
        uint64_t v;
        if (!ge_parse_uint(ge_sv_of(rest + colon + 1, an - colon - 1), 65535, &v) || v == 0) {
            ge_ds_cat(err, "[notify] email_smtp : port invalide");
            return false;
        }
        p = (uint16_t)v;
    }
    ge_sv h = ge_sv_of(rest, hn);
    bool local = ge_sv_eq(h, "127.0.0.1") || ge_sv_eq(h, "localhost") || ge_sv_eq(h, "[::1]");
    if (t == ST_SMTP_STARTTLS && local) t = ST_SMTP_LOCAL;
    size_t a = 0, b = hn;
    while (a < b && (rest[a] == '[' || rest[a] == ']')) a++;
    while (b > a && (rest[b - 1] == '[' || rest[b - 1] == ']')) b--;
    *host = st_strndup(rest + a, b - a);
    if (!*host) {
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    *tls = t;
    *port = p;
    return true;
}

bool st_notify_check_url(const char *what, const char *u, ge_ds *err)
{
    const char *rest = prefix(u, "https://") ? u + 8 : prefix(u, "http://") ? u + 7 : nullptr;
    if (!rest) {
        st_ds_printf(err, "[notify] %s : URL http(s) attendue", what);
        return false;
    }
    size_t an = strcspn(rest, "/");
    if (an == 0 || memchr(rest, '@', an) || has_ws(u, strlen(u))) {
        st_ds_printf(err, "[notify] %s : URL sans identifiant ni espace (le jeton va dans un fichier de secrets/)",
                     what);
        return false;
    }
    return true;
}

static bool looks_like_address(const char *s, size_t n)
{
    ge_sv a = ge_sv_trim(ge_sv_of(s, n));
    if (a.n > 254 || has_ws(a.p, a.n)) return false;
    const char *at = a.n ? memchr(a.p, '@', a.n) : nullptr;
    if (!at) return false;
    size_t un = (size_t)(at - a.p);
    const char *d = at + 1;
    size_t dn = a.n - un - 1;
    return un > 0 && dn > 0 && memchr(d, '.', dn) && d[0] != '.';
}

size_t st_notify_channels(const st_notify_config *c)
{
    return (c->ntfy != nullptr) + (c->webhook != nullptr) + (c->telegram_chat_id != nullptr) + (c->email_to != nullptr);
}

const char *st_notify_email_sender(const st_notify_config *c)
{
    if (c->email_from) return c->email_from;
    if (c->email_user && looks_like_address(c->email_user, strlen(c->email_user))) return c->email_user;
    return nullptr;
}

/* `NotifyConfig::validate` : st_notify_validate de la tranche 1 (st_valid.h, avec config::validate). */

static sj *ostr(const char *s) { return s ? sj_str(s) : sj_null(); }

sj *st_notify_status(const st_notify_config *c)
{
    sj *o = sj_obj();
    sj *ch = c ? sj_obj() : sj_null();
    bool ok = o && ch;
    if (ok && c)
        ok = sj_set(ch, "ntfy", ostr(c->ntfy)) && sj_set(ch, "ntfy_token", sj_bool(c->ntfy_token_file != nullptr)) &&
             sj_set(ch, "webhook", ostr(c->webhook)) &&
             sj_set(ch, "webhook_token", sj_bool(c->webhook_token_file != nullptr)) &&
             sj_set(ch, "telegram_chat_id", ostr(c->telegram_chat_id)) &&
             sj_set(ch, "telegram_token", sj_bool(c->telegram_token_file != nullptr)) &&
             sj_set(ch, "email_to", ostr(c->email_to)) && sj_set(ch, "email_smtp", ostr(c->email_smtp)) &&
             sj_set(ch, "email_user", ostr(c->email_user)) &&
             sj_set(ch, "email_password", sj_bool(c->email_password_file != nullptr)) &&
             sj_set(ch, "email_from", ostr(c->email_from)) &&
             sj_set(ch, "min_level", sj_str(c->min_level ? c->min_level : "warning")) &&
             sj_set(ch, "quiet_s", sj_u64(c->quiet_s)) && sj_set(ch, "resolved", sj_bool(c->resolved));
    if (ok) {
        ok = sj_set(o, "channels", ch);
        ch = nullptr;
        ok = ok && st_notify_queue_status(o);
    }
    sj_free(ch);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

int st_notify_rang(const char *l)
{
    if (strcmp(l, "critical") == 0) return 3;
    if (strcmp(l, "warning") == 0) return 2;
    if (strcmp(l, "info") == 0) return 1;
    return 0;
}

void st_notify_quiet_free(st_notify_quiet *q)
{
    if (!q) return;
    for (size_t i = 0; i < q->n; i++) free(q->keys[i]);
    free(q->keys);
    free(q->at);
    *q = (st_notify_quiet){0};
}

bool st_notify_admit(const st_notify_config *c, st_notify_quiet *q, const st_note *n, uint64_t now)
{
    if (strcmp(n->event, "test") == 0) return true;
    if (st_notify_rang(n->level) < st_notify_rang(c->min_level ? c->min_level : "warning")) return false;
    bool resolved = strcmp(n->event, "resolved") == 0;
    if (resolved && !c->resolved) return false;
    ge_ds k = {0};
    st_ds_printf(&k, "%s:%s", n->key, resolved ? "true" : "false");
    size_t at = SIZE_MAX;
    for (size_t i = 0; i < q->n && at == SIZE_MAX; i++)
        if (strcmp(q->keys[i], k.s ? k.s : "") == 0) at = i;
    if (c->quiet_s > 0 && at != SIZE_MAX) {
        uint64_t d = now > q->at[at] ? now - q->at[at] : 0;
        /* quiet_s ≤ 86 400 après validation : pas de débordement */
        if (d / 1000 < c->quiet_s) {
            ge_ds_free(&k);
            return false;
        }
    }
    if (at == SIZE_MAX) {
        if (q->n == q->cap) {
            size_t nc = q->cap ? q->cap * 2 : 8;
            char **nk = realloc(q->keys, nc * sizeof *nk);
            if (nk) q->keys = nk;
            uint64_t *na = nk ? realloc(q->at, nc * sizeof *na) : nullptr;
            if (na) {
                q->at = na;
                q->cap = nc;
            }
        }
        if (q->n < q->cap) {
            q->keys[q->n] = st_ds_take(&k);
            if (q->keys[q->n]) q->at[q->n++] = now;
        }
    } else {
        q->at[at] = now;
    }
    ge_ds_free(&k);
    return true;
}

void st_notify_texts(const char *station, const st_note *n, ge_ds *title, ge_ds *body)
{
    const char *tag = strcmp(n->event, "resolved") == 0   ? "résolu"
                      : strcmp(n->event, "test") == 0     ? "essai"
                      : strcmp(n->level, "critical") == 0 ? "CRITIQUE"
                      : strcmp(n->level, "warning") == 0  ? "attention"
                                                          : "info";
    /* Nom du produit : « RTKC Station » pour le programme unique (règle du nom servi), le texte exact
     * du Rust sinon (parité). */
    st_ds_printf(title, "%s %s", st_prov_texte("Station de RTK Community", "RTKC Station"), station);
    st_ds_printf(body, "[%s] %s", tag, n->message);
}

#define JOURNAL_LINE_MAX (16u * 1024u)

bool st_notify_journal_line(const st_note *n, const char *const *errs, size_t nerrs, ge_ds *line, ge_ds *err)
{
    size_t sum = strlen(n->message) + strlen(n->event) + strlen(n->key) + strlen(n->level);
    for (size_t i = 0; i < nerrs; i++) sum += strlen(errs[i]);
    if (sum > JOURNAL_LINE_MAX) {
        ge_ds_cat(err, "journal des notifications : entrée trop longue");
        return false;
    }
    sj *o = sj_obj(), *e = sj_arr();
    bool ok = o && e;
    for (size_t i = 0; ok && i < nerrs; i++) ok = sj_push(e, sj_str(errs[i]));
    if (ok) {
        ok = sj_set(o, "at_utc", sj_str(n->at_utc)) && sj_set(o, "event", sj_str(n->event)) &&
             sj_set(o, "key", sj_str(n->key)) && sj_set(o, "level", sj_str(n->level)) &&
             sj_set(o, "message", sj_str(n->message)) && sj_set(o, "ok", sj_bool(nerrs == 0)) &&
             sj_set(o, "errors", e);
        e = nullptr;
    }
    sj_free(e);
    if (!ok) {
        sj_free(o);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    size_t a = line->len;
    sj_write(line, o);
    ge_ds_ch(line, '\n');
    sj_free(o);
    if (line->len - a > JOURNAL_LINE_MAX) {
        line->len = a;
        if (line->s) line->s[a] = 0;
        ge_ds_cat(err, "journal des notifications : entrée trop longue");
        return false;
    }
    return true;
}
