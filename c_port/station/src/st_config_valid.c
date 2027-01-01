/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Port de `Config::validate` (station-core/src/config.rs) et des petites fonctions qu'il appelle :
 * `SocketAddr::from_str` de Rust, `backup::check_remote`, `update::public_key_valid`, `{:?}`
 * d'une chaîne, sections [hub] (historique des clés, `hub::check_url`), [backup] (destinataires
 * age), [notify], [snmp]. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_config.h"

#include <math.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "gnss_codec/gc_station.h"
#include "station/st_valid.h"

#include <time.h>

#include "station/st_keyrot.h"
#include "station/st_url.h"
#include "station/st_provenance.h"
#include "st_unicode_tables.h"
#include "st_util.h"

/* ---- `{:?}` d'une chaîne ------------------------------------------------------------------ */
static bool esc_cp(uint32_t cp)
{
    size_t lo = 0, hi = sizeof ST_DEBUG_ESC / sizeof ST_DEBUG_ESC[0];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < ST_DEBUG_ESC[mid][0])
            hi = mid;
        else if (cp > ST_DEBUG_ESC[mid][1])
            lo = mid + 1;
        else
            return true;
    }
    return false;
}

void st_debug_str(ge_ds *d, const char *s, size_t n)
{
    ge_ds_ch(d, '"');
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t l = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (!l) {
            cp = 0xFFFD;
            l = 1;
        }
        switch (cp) {
        case '\t': ge_ds_cat(d, "\\t"); break;
        case '\r': ge_ds_cat(d, "\\r"); break;
        case '\n': ge_ds_cat(d, "\\n"); break;
        case '\\': ge_ds_cat(d, "\\\\"); break;
        case '"': ge_ds_cat(d, "\\\""); break;
        case 0: ge_ds_cat(d, "\\0"); break;
        default:
            if (esc_cp(cp))
                st_ds_printf(d, "\\u{%x}", cp);
            else
                ge_ds_catn(d, s + i, l);
        }
        i += l;
    }
    ge_ds_ch(d, '"');
}

/* ---- SocketAddr (core::net::parser) ------------------------------------------------------- */
typedef struct {
    const char *s;
    size_t n, i;
} prs;

static int digit(int c, int radix)
{
    int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
    return v < radix ? v : -1;
}

/* read_number : max_digits 0 = sans borne ; valeur ≤ max. */
static bool read_number(prs *p, int radix, size_t max_digits, bool zero_prefix, uint64_t max, uint64_t *out)
{
    size_t save = p->i, count = 0;
    bool lead = p->i < p->n && p->s[p->i] == '0';
    uint64_t r = 0;
    while (p->i < p->n) {
        int dg = digit((unsigned char)p->s[p->i], radix);
        if (dg < 0) break;
        if (r > (max - (uint64_t)dg) / (uint64_t)radix) { /* checked_mul / checked_add du type */
            p->i = save;
            return false;
        }
        r = r * (uint64_t)radix + (uint64_t)dg;
        p->i++;
        count++;
        if (max_digits && count == max_digits) break;
    }
    if (count == 0 || (!zero_prefix && lead && count > 1)) {
        p->i = save;
        return false;
    }
    *out = r;
    return true;
}

static bool given(prs *p, char c)
{
    if (p->i < p->n && p->s[p->i] == c) {
        p->i++;
        return true;
    }
    return false;
}

static bool read_ipv4(prs *p, uint8_t o[4])
{
    size_t save = p->i;
    for (int k = 0; k < 4; k++) {
        uint64_t v;
        if ((k && !given(p, '.')) || !read_number(p, 10, 3, false, 255, &v)) {
            p->i = save;
            return false;
        }
        o[k] = (uint8_t)v;
    }
    return true;
}

static size_t read_groups(prs *p, uint16_t *g, size_t limit, bool *ipv4)
{
    *ipv4 = false;
    for (size_t i = 0; i < limit; i++) {
        if (i < limit - 1) {
            size_t save = p->i;
            uint8_t o[4];
            if ((i == 0 || given(p, ':')) && read_ipv4(p, o)) {
                g[i] = (uint16_t)(o[0] << 8 | o[1]);
                g[i + 1] = (uint16_t)(o[2] << 8 | o[3]);
                *ipv4 = true;
                return i + 2;
            }
            p->i = save;
        }
        size_t save = p->i;
        uint64_t v;
        if ((i && !given(p, ':')) || !read_number(p, 16, 4, true, 0xFFFF, &v)) {
            p->i = save;
            return i;
        }
        g[i] = (uint16_t)v;
    }
    return limit;
}

static bool read_ipv6(prs *p)
{
    size_t save = p->i;
    uint16_t head[8], tail[7];
    bool v4;
    size_t hs = read_groups(p, head, 8, &v4);
    if (hs == 8) return true;
    if (v4 || !given(p, ':') || !given(p, ':')) {
        p->i = save;
        return false;
    }
    (void)read_groups(p, tail, 8 - (hs + 1), &v4);
    return true;
}

static bool read_port(prs *p)
{
    uint64_t v;
    return given(p, ':') && read_number(p, 10, 0, true, 0xFFFF, &v);
}

bool st_rust_ip_addr_ok(const char *s, size_t n)
{
    /* `IpAddr::from_str` : IPv4 puis IPv6, tout le texte consommé */
    prs p = {s, n, 0};
    uint8_t o[4];
    if (read_ipv4(&p, o) && p.i == n) return true;
    p.i = 0;
    return read_ipv6(&p) && p.i == n;
}

bool st_rust_socket_addr_ok(const char *s, size_t n)
{
    prs p = {s, n, 0};
    uint8_t o[4];
    if (read_ipv4(&p, o) && read_port(&p) && p.i == n) return true;
    p.i = 0;
    if (!given(&p, '[') || !read_ipv6(&p)) return false;
    if (given(&p, '%')) {
        uint64_t sc;
        if (!read_number(&p, 10, 0, true, UINT32_MAX, &sc)) return false;
    }
    return given(&p, ']') && read_port(&p) && p.i == n;
}

/* ---- backup::check_remote, update::public_key_valid -------------------------------------- */
bool st_check_remote(const char *r)
{
    const char *colon = strchr(r, ':');
    if (!colon) return false;
    size_t nl = (size_t)(colon - r);
    const char *path = colon + 1;
    if (nl == 0 || r[0] == '-' || path[0] == '-' || strchr(r, ',') || strchr(r, '\n')) return false;
    for (size_t k = 0; k < nl;) {
        uint32_t cp;
        size_t l = gc_utf8_decode((const uint8_t *)r + k, nl - k, &cp);
        if (!l) return false;
        bool ok = (cp < 0x80 && ((cp >= '0' && cp <= '9') || ((cp | 32) >= 'a' && (cp | 32) <= 'z'))) || cp == '_' ||
                  cp == '-' || cp == '.' || cp == ' ';
        if (!ok) return false;
        k += l;
    }
    return true;
}

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool st_public_key_valid(const char *key)
{
    /* « ed25519: » + base64 STANDARD canonique de 32 octets : 43 caractères, « = », bits de fin nuls */
    if (strlen(key) != 52 || memcmp(key, "ed25519:", 8) != 0) return false;
    const char *b = key + 8;
    for (int k = 0; k < 43; k++)
        if (b64v((unsigned char)b[k]) < 0) return false;
    return b[43] == '=' && (b64v((unsigned char)b[42]) & 3) == 0;
}

/* ---- Config::validate --------------------------------------------------------------------- */
#define FAIL(...)                                                                                            \
    do {                                                                                                     \
        st_ds_printf(err, __VA_ARGS__);                                                                      \
        return ST_VALID_ERR;                                                                                 \
    } while (0)

static bool id_ok(const char *id)
{
    if (!id[0]) return false;
    for (const char *c = id; *c; c++)
        if (!(((*c | 32) >= 'a' && (*c | 32) <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) return false;
    return true;
}

static const st_pipeline *find_pipe(const st_config *c, const char *id)
{
    for (size_t k = 0; k < c->n_pipelines; k++)
        if (strcmp(c->pipelines[k].id, id) == 0) return &c->pipelines[k];
    return nullptr;
}

static int64_t g_since;
void st_config_valid_since(int64_t unix_s) { g_since = unix_s; }

static const char *port_of(const char *l)
{
    const char *c = strrchr(l, ':');
    return c ? c + 1 : l;
}

static bool in_range(double x, double lo, double hi) { return x >= lo && x <= hi; }

st_valid st_config_validate(const st_config *cfg, st_mode edition_mode, ge_ds *err)
{
    return st_config_validate_mode(cfg, st_config_mode(cfg, edition_mode), err);
}


/* ---- [notify] (notify.rs) ----------------------------------------------------------------- */
static bool uni_ws(uint32_t c)
{
    return (c >= 9 && c <= 13) || c == ' ' || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

static bool has_ws(const char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        uint32_t c;
        size_t l;
        if (!ge_sv_first_char((ge_sv){s + i, n - i}, &c, &l)) return false;
        if (uni_ws(c)) return true;
        i += l;
    }
    return false;
}

static bool looks_like_address(const char *s, size_t n)
{
    ge_sv a = ge_sv_trim((ge_sv){s, n});
    if (a.n > 254 || has_ws(a.p, a.n)) return false;
    const char *at = memchr(a.p, '@', a.n);
    if (!at) return false;
    size_t un = (size_t)(at - a.p);
    const char *d = at + 1;
    size_t dn = a.n - un - 1;
    return un > 0 && memchr(d, '.', dn) && !(dn && d[0] == '.');
}

static bool notify_check_url(const char *what, const char *u, ge_ds *err)
{
    const char *rest = nullptr;
    if (!strncmp(u, "https://", 8))
        rest = u + 8;
    else if (!strncmp(u, "http://", 7))
        rest = u + 7;
    if (!rest) {
        st_ds_printf(err, "[notify] %s : URL http(s) attendue", what);
        return false;
    }
    size_t an = strcspn(rest, "/");
    if (!an || memchr(rest, '@', an) || has_ws(u, strlen(u))) {
        st_ds_printf(err, "[notify] %s : URL sans identifiant ni espace (le jeton va dans un fichier de secrets/)", what);
        return false;
    }
    return true;
}

/* parse_smtp : 0 STARTTLS, 1 TLS direct, 2 relais local ; -1 et err. */
static int parse_smtp(const char *u, ge_ds *err)
{
    int tls;
    const char *rest;
    if (!strncmp(u, "smtps://", 8)) {
        tls = 1;
        rest = u + 8;
    } else if (!strncmp(u, "smtp://", 7)) {
        tls = 0;
        rest = u + 7;
    } else {
        ge_ds_cat(err, "[notify] email_smtp : smtps://hôte:465 ou smtp://hôte:587 attendu");
        return -1;
    }
    size_t an = strlen(rest);
    while (an && rest[an - 1] == '/') an--;
    bool bad = !an || has_ws(u, strlen(u));
    for (size_t i = 0; !bad && i < an; i++) bad = rest[i] == '@' || rest[i] == '/' || rest[i] == ' ';
    if (bad) {
        ge_ds_cat(err, "[notify] email_smtp : serveur sans identifiant ni chemin (le mot de passe va dans un fichier de "
                       "secrets/)");
        return -1;
    }
    size_t hn = an;
    const char *colon = nullptr;
    for (size_t i = an; i-- > 0;)
        if (rest[i] == ':') {
            colon = rest + i;
            break;
        }
    if (colon) {
        hn = (size_t)(colon - rest);
        uint64_t p;
        if (!ge_parse_uint((ge_sv){colon + 1, an - hn - 1}, 65535, &p) || p == 0) {
            ge_ds_cat(err, "[notify] email_smtp : port invalide");
            return -1;
        }
    }
    ge_sv h = {rest, hn};
    bool local = ge_sv_eq(h, "127.0.0.1") || ge_sv_eq(h, "localhost") || ge_sv_eq(h, "[::1]");
    return tls == 0 && local ? 2 : tls;
}

bool st_notify_validate(const st_notify_config *n, ge_ds *err)
{
    if (!n->ntfy && !n->webhook && !n->telegram_chat_id && !n->email_to) {
        ge_ds_cat(err, "[notify] : ntfy, webhook, telegram_chat_id ou email_to, au moins un canal");
        return false;
    }
    if (n->email_to) {
        size_t cnt = 0;
        bool ok = true;
        const char *p = n->email_to;
        for (;;) {
            const char *c = strchr(p, ',');
            size_t ln = c ? (size_t)(c - p) : strlen(p);
            cnt++;
            if (!looks_like_address(p, ln)) ok = false;
            if (!c) break;
            p = c + 1;
        }
        if (!ok || cnt > 3) {
            ge_ds_cat(err, "[notify] email_to : une à trois adresses, séparées par des virgules");
            return false;
        }
        if (!n->email_smtp) {
            ge_ds_cat(err, "[notify] email_smtp : serveur SMTP requis avec email_to");
            return false;
        }
        int tls = parse_smtp(n->email_smtp, err);
        if (tls < 0) return false;
        bool sender = n->email_from || (n->email_user && looks_like_address(n->email_user, strlen(n->email_user)));
        if (!sender) {
            ge_ds_cat(err, "[notify] email_from : adresse d'expéditeur requise (ou un compte SMTP qui en est une)");
            return false;
        }
        if (n->email_from && !looks_like_address(n->email_from, strlen(n->email_from))) {
            ge_ds_cat(err, "[notify] email_from : adresse invalide");
            return false;
        }
        if (n->email_password_file && !n->email_user) {
            ge_ds_cat(err, "[notify] email_user : compte SMTP requis avec un mot de passe");
            return false;
        }
        if (tls == 2 && n->email_password_file) {
            ge_ds_cat(err, "[notify] email_smtp : pas de mot de passe envoyé en clair, même vers un relais local");
            return false;
        }
    }
    if (n->ntfy) {
        if (!notify_check_url("ntfy", n->ntfy, err)) return false;
        size_t ln = strlen(n->ntfy), slashes = 0;
        while (ln && n->ntfy[ln - 1] == '/') ln--;
        for (size_t i = 0; i < ln; i++) slashes += n->ntfy[i] == '/';
        if (slashes < 3) {
            ge_ds_cat(err, "[notify] ntfy : URL du sujet attendue (https://ntfy.sh/mon-sujet)");
            return false;
        }
    }
    if (n->webhook && !notify_check_url("webhook", n->webhook, err)) return false;
    if (n->telegram_chat_id) {
        const char *id = n->telegram_chat_id;
        bool ok = *id != 0;
        const char *q = id;
        while (*q == '-') q++;
        for (; ok && *q; q++) ok = *q >= '0' && *q <= '9';
        if (!ok) {
            ge_ds_cat(err, "[notify] telegram_chat_id : nombre attendu (négatif pour un groupe)");
            return false;
        }
        if (!n->telegram_token_file) {
            ge_ds_cat(err, "[notify] telegram_token_file : jeton du robot requis (fichier dans secrets/)");
            return false;
        }
    }
    const char *ml = n->min_level ? n->min_level : "";
    if (strcmp(ml, "info") && strcmp(ml, "warning") && strcmp(ml, "critical")) {
        ge_ds_cat(err, "[notify] min_level : info, warning ou critical");
        return false;
    }
    if (n->quiet_s > 86400) {
        ge_ds_cat(err, "[notify] quiet_s : 0 à 86 400 s");
        return false;
    }
    return true;
}

/* ---- [backup] (backup.rs, age 0.12 : destinataires x25519 en Bech32) ---------------------- */
static uint32_t bech32_polymod(uint32_t chk, uint8_t v)
{
    static const uint32_t GEN[5] = {0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
    uint8_t b = (uint8_t)(chk >> 25);
    chk = (chk & 0x1ffffff) << 5 ^ v;
    for (int i = 0; i < 5; i++)
        if (b >> i & 1) chk ^= GEN[i];
    return chk;
}

static int fe32(char c)
{
    static const char CS[] = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    const char *p = c ? strchr(CS, c) : nullptr;
    return p ? (int)(p - CS) : -1;
}

/* `s.trim().parse::<age::x25519::Recipient>()` : nullptr (accepté) ou le texte de l'erreur. */
static const char *age_recipient(const char *s0)
{
    ge_sv t = ge_sv_trim((ge_sv){s0, strlen(s0)});
    const char *s = t.p;
    size_t n = t.n;
    bool up = false, lo = false;
    size_t sep = SIZE_MAX;
    /* check_characters : parcours à rebours (caractères Unicode). */
    size_t i = n;
    while (i > 0) {
        size_t a = i - 1;
        while (a > 0 && ((unsigned char)s[a] & 0xC0) == 0x80) a--;
        unsigned char c = (unsigned char)s[a];
        bool ascii1 = i - a == 1;
        if (ascii1 && c == '1' && sep == SIZE_MAX) sep = a;
        if (sep == SIZE_MAX && (!ascii1 || fe32((char)c) < 0)) return "invalid Bech32 encoding";
        if (ascii1 && c >= 'A' && c <= 'Z') up = true;
        if (ascii1 && c >= 'a' && c <= 'z') lo = true;
        i = a;
    }
    if (up && lo) return "invalid Bech32 encoding";
    if (sep == SIZE_MAX) return "invalid Bech32 encoding";
    /* Hrp::parse */
    if (sep == 0 || sep > 83) return "invalid Bech32 encoding";
    for (size_t k = 0; k < sep; k++) {
        unsigned char c = (unsigned char)s[k];
        if (c < 33 || c > 126) return "invalid Bech32 encoding";
    }
    size_t dn = n - sep - 1;
    if (dn < 6) return "invalid Bech32 encoding";
    uint32_t chk = 1;
    for (size_t k = 0; k < sep; k++) {
        unsigned char c = (unsigned char)s[k];
        if (c >= 'A' && c <= 'Z') c += 32;
        chk = bech32_polymod(chk, c >> 5);
    }
    chk = bech32_polymod(chk, 0);
    for (size_t k = 0; k < sep; k++) {
        unsigned char c = (unsigned char)s[k];
        if (c >= 'A' && c <= 'Z') c += 32;
        chk = bech32_polymod(chk, c & 31);
    }
    for (size_t k = sep + 1; k < n; k++) chk = bech32_polymod(chk, (uint8_t)fe32(s[k]));
    if (chk != 1) return "invalid Bech32 encoding";
    if (!(sep == 3 && (s[0] | 32) == 'a' && (s[1] | 32) == 'g' && (s[2] | 32) == 'e')) return "incorrect HRP";
    size_t nfe = dn - 6;
    if (nfe * 5 / 8 != 32) return "incorrect pubkey length";
    return nullptr;
}

bool st_backup_check_remote(const char *r, ge_ds *err)
{
    const char *colon = strchr(r, ':');
    if (!colon) {
        ge_ds_cat(err, "[backup] remote : « nom:chemin » attendu (dépôt déclaré par rclone config)");
        return false;
    }
    if (!st_check_remote(r)) {
        ge_ds_cat(err, "[backup] remote : « nom:chemin » attendu, sans paramètre ni identifiant (ils restent dans "
                       "rclone.conf)");
        return false;
    }
    return true;
}

bool st_backup_validate(const st_backup_config *b, ge_ds *err)
{
    if (!b->dir && !b->remote) {
        ge_ds_cat(err, "[backup] : dir (dossier local) ou remote (dépôt rclone), au moins un");
        return false;
    }
    if (!b->n_recipients) {
        ge_ds_cat(err, "[backup] recipients : au moins une clé publique age (age1…) ; jamais de sauvegarde en clair");
        return false;
    }
    for (size_t i = 0; i < b->n_recipients; i++) {
        const char *e = age_recipient(b->recipients[i]);
        if (e) {
            st_ds_printf(err, "[backup] recipients : « %s » : %s", b->recipients[i], e);
            return false;
        }
    }
    if (b->every_h < 1 || b->every_h > 168) {
        ge_ds_cat(err, "[backup] every_h : 1 à 168 heures");
        return false;
    }
    if (b->keep < 1 || b->keep > 365) {
        ge_ds_cat(err, "[backup] keep : 1 à 365 archives");
        return false;
    }
    if (b->remote && !st_backup_check_remote(b->remote, err)) return false;
    return true;
}

/* ---- [snmp] (snmp.rs) --------------------------------------------------------------------- */
static bool parse_oid_ok(const char *s0, uint32_t *v, size_t *nv)
{
    ge_sv t = ge_sv_trim((ge_sv){s0, strlen(s0)});
    while (t.n && t.p[0] == '.') {
        t.p++;
        t.n--;
    }
    *nv = 0;
    size_t a = 0;
    for (size_t i = 0; i <= t.n; i++) {
        if (i < t.n && t.p[i] != '.') continue;
        uint64_t x;
        if (!ge_parse_uint((ge_sv){t.p + a, i - a}, UINT32_MAX, &x)) return false;
        if (*nv < 8) v[*nv] = (uint32_t)x;
        (*nv)++;
        a = i + 1;
    }
    if (*nv < 2 || v[0] > 2 || (v[0] < 2 && v[1] >= 40)) return false;
    return true;
}

bool st_snmp_validate(const st_snmp_config *c, ge_ds *err)
{
    const char *l = c->listen ? c->listen : "";
    if (!st_rust_socket_addr_ok(l, strlen(l))) {
        st_ds_printf(err, "[snmp] listen : adresse UDP illisible « %s »", l);
        return false;
    }
    if (!c->community_file && !c->community_env) {
        ge_ds_cat(err, "[snmp] : communauté requise (community_file ou community_env)");
        return false;
    }
    if (c->community_file && c->community_env) {
        ge_ds_cat(err, "[snmp] : community_file ou community_env, pas les deux");
        return false;
    }
    uint32_t v[8];
    size_t nv;
    const char *o = c->root_oid ? c->root_oid : "";
    if (!parse_oid_ok(o, v, &nv)) {
        st_ds_printf(err, "[snmp] root_oid illisible « %s »", o);
        return false;
    }
    if (nv < 6 || v[0] != 1 || v[1] != 3 || v[2] != 6 || v[3] != 1) {
        ge_ds_cat(err, "[snmp] root_oid : sous 1.3.6.1 (p. ex. 1.3.6.1.4.1.<numéro IANA>)");
        return false;
    }
    if (c->max_rate < 1 || c->max_rate > 1000) {
        ge_ds_cat(err, "[snmp] max_rate : 1 à 1000 requêtes par seconde");
        return false;
    }
    return true;
}

/* Les noms persistants et les alias peuvent viser le même port. Ne jamais ouvrir le périphérique. */
static bool same_serial(const char *a, const char *b)
{
    if (!a || !b) return false;
    if (!strcmp(a, b)) return true;
    struct stat x, y;
    if (stat(a, &x) || stat(b, &y)) return false;
    if (S_ISCHR(x.st_mode) && S_ISCHR(y.st_mode)) return x.st_rdev == y.st_rdev;
    return x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

/* Au chargement, l'absence de version précédente permet de signaler un
 * conflit sans invalider un ancien fichier. À l'édition on ne vérifie que
 * les affectations modifiées et les réactivations. */
bool st_serial_conflict(const st_config *old, const st_config *cfg, ge_ds *err)
{
    for (size_t pi = 0; pi < cfg->n_pipelines; ++pi) {
        const st_pipeline *p = &cfg->pipelines[pi], *prev = nullptr;
        for (size_t q = 0; old && q < old->n_pipelines; ++q)
            if (!strcmp(old->pipelines[q].id,p->id)) prev = &old->pipelines[q];
        for (size_t j = 0; j < p->n_inputs; ++j) {
            const st_input *in = &p->inputs[j];
            if (in->kind != ST_IN_SERIAL) continue;
            if (prev && (prev->enabled || !p->enabled) && j < prev->n_inputs &&
                prev->inputs[j].kind==ST_IN_SERIAL && !strcmp(in->device,prev->inputs[j].device)) continue;
            for (size_t q = 0; q < cfg->n_pipelines; ++q) {
                const st_pipeline *other = &cfg->pipelines[q];
                if (!other->enabled) continue;
                for (size_t k = 0; k < other->n_outputs; ++k) {
                    const st_output *out = &other->outputs[k];
                    if (out->kind == ST_OUT_SERIAL && same_serial(out->device, in->device)) {
                        st_ds_printf(err, "chaîne %s, port série déjà utilisé en sortie par %s", p->id, other->id);
                        return true;
                    }
                }
                for (size_t k = 0; k < other->n_inputs; ++k) {
                    const st_input *used = &other->inputs[k];
                    if (in != used && used->kind == ST_IN_SERIAL && same_serial(used->device, in->device)) {
                        st_ds_printf(err, "chaîne %s, port série déjà utilisé par %s", p->id, other->id);
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

st_valid st_config_validate_mode(const st_config *cfg, st_mode mode, ge_ds *err)
{
    if (cfg->update_signing_key && !st_public_key_valid(cfg->update_signing_key))
        FAIL("station.update_signing_key : clé Ed25519 invalide");
    if (cfg->version != ST_CONFIG_VERSION)
        FAIL("station.toml version %u non prise en charge (attendu %u)", cfg->version, ST_CONFIG_VERSION);
    /* Seule une Station explicitement en attente du premier récepteur peut
     * fonctionner sans chaîne. Le contrôle des autres sections reste actif. */
    if (!cfg->n_pipelines && (st_mode_herite() || !cfg->has_auto_receivers || !cfg->auto_receivers || cfg->n_hub))
        FAIL("aucune chaîne [[pipeline]] déclarée");
    for (size_t pi = 0; pi < cfg->n_pipelines; pi++) {
        const st_pipeline *p = &cfg->pipelines[pi];
        if (!id_ok(p->id)) {
            ge_ds_cat(err, "identifiant de chaîne invalide : ");
            st_debug_str(err, p->id, strlen(p->id));
            return ST_VALID_ERR;
        }
        for (size_t q = 0; q < pi; q++)
            if (strcmp(cfg->pipelines[q].id, p->id) == 0) FAIL("identifiant de chaîne en double : %s", p->id);
        if (!p->n_inputs) FAIL("chaîne %s : aucune entrée", p->id);
        if (p->has_station) {
            const st_station_rewrite *s = &p->station;
            if (s->has_ecef && s->has_llh) FAIL("chaîne %s : donner `ecef` ou `llh`, pas les deux", p->id);
            if (s->station_id > 4095) FAIL("chaîne %s : station_id au-delà de 4095", p->id);
            if (s->has_llh) {
                if (!in_range(s->llh[0], -90.0, 90.0) || !in_range(s->llh[1], -180.0, 180.0))
                    FAIL("chaîne %s : latitude ou longitude hors domaine", p->id);
                double h = s->llh[2];
                if (!isfinite(h) || !in_range(h, -500.0, 9000.0)) {
                    st_ds_printf(err, "chaîne %s : hauteur ellipsoïdale hors domaine (", p->id);
                    ge_ds_disp(err, h);
                    ge_ds_cat(err, " m)");
                    return ST_VALID_ERR;
                }
            }
            if (s->has_ecef) {
                const double *e = s->ecef;
                double r = sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
                if (!isfinite(r) || !(r >= 6.3e6 && r < 6.4e6))
                    FAIL("chaîne %s : `ecef` hors de la surface terrestre", p->id);
            }
            if (s->has_antenna_height) {
                double h = s->antenna_height_m;
                if (!isfinite(h) || !in_range(h, 0.0, GC_MAX_ANTENNA_HEIGHT_M)) {
                    st_ds_printf(err, "chaîne %s : antenna_height_m doit être entre 0 et ", p->id);
                    ge_ds_disp(err, GC_MAX_ANTENNA_HEIGHT_M);
                    ge_ds_cat(err, " m (champ RTCM DF028)");
                    return ST_VALID_ERR;
                }
            }
        }
        for (size_t oi = 0; oi < p->n_outputs; oi++) {
            const st_output *o = &p->outputs[oi];
            if (o->kind == ST_OUT_NTRIP_CASTER) {
                if (!st_rust_socket_addr_ok(o->listen, strlen(o->listen)))
                    FAIL("chaîne %s : caster local : adresse d'écoute %s invalide (0.0.0.0:2101)", p->id, o->listen);
                if (!o->mountpoint[0] || strchr(o->mountpoint, '/') || strchr(o->mountpoint, ' '))
                    FAIL("chaîne %s : caster local : point de montage invalide", p->id);
                if ((o->user != nullptr) != st_secret_is_set(&o->secret))
                    FAIL("chaîne %s : caster local : utilisateur et mot de passe vont ensemble", p->id);
            }
            if (o->kind == ST_OUT_SERIAL) {
                if (!o->device[0]) FAIL("chaîne %s : sortie série sans port", p->id);
                for (size_t q = 0; q < cfg->n_pipelines; q++)
                    for (size_t k = 0; k < cfg->pipelines[q].n_inputs; k++) {
                        const st_input *in = &cfg->pipelines[q].inputs[k];
                        if (in->kind == ST_IN_SERIAL && strcmp(in->device, o->device) == 0)
                            FAIL("chaîne %s : %s est déjà le port d'un récepteur lu par la station", p->id, o->device);
                    }
            }
            if (o->kind == ST_OUT_RINEX) {
                if (o->push && !st_check_remote(o->push)) FAIL("chaîne %s : push (envoi RINEX)", p->id);
                const char *v = o->rinex_version;
                if (strcmp(v, "3.04") && strcmp(v, "3.05") && strcmp(v, "4.02"))
                    FAIL("chaîne %s : version RINEX %s inconnue (3.04, 3.05 ou 4.02)", p->id, v);
                if (!isfinite(o->interval_s) || o->interval_s < 0.0 || o->interval_s > 3600.0)
                    FAIL("chaîne %s : interval_s RINEX entre 0 et 3600", p->id);
                if (o->marker) {
                    size_t ml = strlen(o->marker);
                    bool ok = ml >= 4 && ml <= 9;
                    for (size_t k = 0; ok && k < ml; k++) {
                        char ch = o->marker[k];
                        ok = ((ch | 32) >= 'a' && (ch | 32) <= 'z') || (ch >= '0' && ch <= '9');
                    }
                    if (!ok)
                        FAIL("chaîne %s : marqueur RINEX de 4 à 9 lettres ou chiffres (p. ex. MABA00FRA)", p->id);
                }
            }
            if (o->kind == ST_OUT_NTRIP && o->antenna == ST_ANT_NULL) {
                bool declared = p->has_station && (p->station.has_ecef || p->station.has_llh);
                bool pco = p->has_station && p->station.has_pco;
                /* Choix habituel de Centipède : sans centre de phase, la position déclarée part telle
                 * quelle (st_shaper_apply) et la page le dit. Le comportement hérité refusait. */
                if (declared && !pco && st_mode_herite()) {
                    ge_ds l = {0};
                    st_output_label(&l, o);
                    st_ds_printf(err,
                                 "chaîne %s : sortie %s en ADVNULLANTENNA avec une position déclarée : "
                                 "antenna_pco_l1_neu_mm requis (sinon la 1005 serait à l'ARP, plusieurs "
                                 "centimètres sous le centre de phase)",
                                 p->id, l.s ? l.s : "");
                    ge_ds_free(&l);
                    return ST_VALID_ERR;
                }
                if (pco) {
                    for (int k = 0; k < 3; k++) {
                        double x = p->station.antenna_pco_l1_neu_mm[k];
                        if (!isfinite(x) || fabs(x) > 300.0) FAIL("chaîne %s : antenna_pco_l1_neu_mm hors de ±300 mm", p->id);
                    }
                }
            }
            if (o->kind == ST_OUT_NTRIP) {
                if (o->version != 1 && o->version != 2) FAIL("chaîne %s : version NTRIP %u inconnue", p->id, (unsigned)o->version);
                if (!o->mountpoint[0] || strchr(o->mountpoint, '/')) FAIL("chaîne %s : point de montage invalide", p->id);
                if (!st_secret_is_set(&o->secret)) {
                    ge_ds l = {0};
                    st_output_label(&l, o);
                    st_ds_printf(err, "chaîne %s : sortie %s sans mot de passe (password_file ou password_env)", p->id,
                                 l.s ? l.s : "");
                    ge_ds_free(&l);
                    return ST_VALID_ERR;
                }
            }
        }
        size_t receivers = 0, chained = 0;
        for (size_t k = 0; k < p->n_inputs; k++) {
            if (st_input_role_of(&p->inputs[k]) == ST_ROLE_RECEIVER) receivers++;
            if (p->inputs[k].kind == ST_IN_CHAIN) chained++;
        }
        if (!receivers)
            FAIL("chaîne %s : aucune entrée de récepteur (les entrées « ephemeris » ne font que compléter)", p->id);
        for (size_t k = 0; k < p->n_inputs; k++) {
            const st_input *in = &p->inputs[k];
            if (in->kind != ST_IN_CHAIN) continue;
            const st_pipeline *other = find_pipe(cfg, in->id);
            if (!other) FAIL("chaîne %s : secours par la chaîne %s, inconnue", p->id, in->id);
            if (strcmp(other->id, p->id) == 0) FAIL("chaîne %s : une chaîne ne se secourt pas elle-même", p->id);
            bool own = false;
            for (size_t j = 0; j < other->n_inputs; j++)
                own |= other->inputs[j].kind != ST_IN_CHAIN && st_input_role_of(&other->inputs[j]) == ST_ROLE_RECEIVER;
            if (!own) FAIL("chaîne %s : la chaîne %s n'a pas de récepteur à elle ; prenez celui qu'elle lit", p->id, in->id);
            size_t twice = 0;
            for (size_t j = 0; j < p->n_inputs; j++)
                twice += p->inputs[j].kind == ST_IN_CHAIN && strcmp(p->inputs[j].id, in->id) == 0;
            if (twice > 1) FAIL("chaîne %s : la chaîne %s est deux fois en secours", p->id, in->id);
        }
        if (p->has_monitor) {
            const char *ref = p->monitor_reference;
            if (strcmp(ref, p->id) == 0)
                FAIL("chaîne %s : le contrôle de position se fait depuis une autre chaîne", p->id);
            const st_pipeline *r = find_pipe(cfg, ref);
            if (!r) FAIL("chaîne %s : contrôle de position depuis la chaîne %s, inconnue", p->id, ref);
            bool own = false;
            for (size_t j = 0; j < r->n_inputs; j++) own |= r->inputs[j].kind != ST_IN_CHAIN;
            if (!own) FAIL("chaîne %s : la chaîne %s n'a pas de récepteur à elle", p->id, ref);
            double e[3];
            if (!p->has_station || !st_station_position_ecef(&p->station, e))
                FAIL("chaîne %s : le contrôle de position compare à la position déclarée ; déclarez-la d'abord", p->id);
        }
        if (p->has_complete) {
            size_t max = mode == ST_MODE_SIMPLE ? 1 : 3;
            if (p->n_complete_from > max)
                FAIL("chaîne %s : complément par %zu récepteurs ; %zu au plus %s (%zu récepteurs en "
                     "tout%s)",
                     p->id, p->n_complete_from, max, st_prov_texte("dans cette édition", "dans ce mode"), max + 1, mode == ST_MODE_SIMPLE ? st_prov_texte(", jusqu'à 4 en Station Master", ", jusqu'à 4 en mode pro") : "");
            if (!p->n_complete_from) FAIL("chaîne %s : [pipeline.complete] sans chaîne (from)", p->id);
            const char *group = p->has_station ? p->station.antenna_group : nullptr;
            for (size_t k = 0; k < p->n_complete_from; k++) {
                const char *id = p->complete_from[k];
                const st_pipeline *other = find_pipe(cfg, id);
                if (!other) FAIL("chaîne %s : complément par la chaîne %s, inconnue", p->id, id);
                if (strcmp(other->id, p->id) == 0) FAIL("chaîne %s : une chaîne ne se complète pas elle-même", p->id);
                const char *og = other->has_station ? other->station.antenna_group : nullptr;
                if (!group || !og || strcmp(group, og) != 0)
                    FAIL("chaîne %s : le complément vient d'un récepteur de la même antenne ; donnez aux chaînes %s "
                         "et %s le même groupe d'antenne (antenna_group)",
                         p->id, p->id, id);
            }
        }
        if (mode == ST_MODE_PRO && receivers > 4) FAIL("chaîne %s : %zu récepteurs ; quatre au plus", p->id, receivers);
        if (mode == ST_MODE_SIMPLE) {
            if (receivers > 2 || (receivers == 2 && chained != 1))
                FAIL("chaîne %s : %s",
                     p->id,
                     st_prov_texte("l'édition Station prend un récepteur, et un second en secours (celui d'une autre "
                                   "chaîne) ; plus de récepteurs ou des entrées de secours directes sont une fonction "
                                   "de Station Master",
                                   "le mode simple prend un récepteur, et un second en secours (celui d'une autre "
                                   "chaîne) ; plus de récepteurs ou des entrées de secours directes demandent le mode "
                                   "pro"));
            size_t casters = 0;
            for (size_t k = 0; k < p->n_outputs; k++) casters += p->outputs[k].kind == ST_OUT_NTRIP;
            if (casters > ST_MAX_STATION_OUTPUTS)
                FAIL(st_prov_unique() ? "chaîne %s : le mode simple accepte %u casters au plus ; au-delà, mode pro"
                                      : "chaîne %s : l'édition Station accepte %u casters au plus ; au-delà, Station Master",
                     p->id, ST_MAX_STATION_OUTPUTS);
        }
    }
    /* Une adresse d'écoute (port) par sortie locale, distincte de l'interface de la station. */
    size_t np = 0;
    for (size_t q = 0; q < cfg->n_pipelines; q++) np += cfg->pipelines[q].n_outputs;
    const char **ports = malloc((np + 2) * sizeof *ports);
    if (!ports) FAIL("mémoire épuisée");
    size_t k = 0;
    ports[k++] = port_of(cfg->listen);
    for (size_t q = 0; q < cfg->n_pipelines; q++)
        for (size_t j = 0; j < cfg->pipelines[q].n_outputs; j++) {
            const st_output *o = &cfg->pipelines[q].outputs[j];
            if (o->kind != ST_OUT_TCP_SERVER && o->kind != ST_OUT_NTRIP_CASTER) continue;
            const char *pt = port_of(o->listen);
            for (size_t z = 0; z < k; z++)
                if (strcmp(ports[z], pt) == 0) {
                    free(ports);
                    FAIL("port de %s pris deux fois (sortie locale ou interface de la station)", o->listen);
                }
            ports[k++] = pt;
        }
    free(ports);
    /* [hub] (horloge du système pour l'historique des clés, comme `chrono::Utc::now()`). */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    st_utc now = {(int64_t)ts.tv_sec, (uint32_t)ts.tv_nsec};
    if (now.secs < g_since) now = (st_utc){g_since, 0};
    for (size_t i = 0; i < cfg->n_hub; i++) {
        const st_hub_config *h = &cfg->hub[i];
        int r = st_keyrot_validate(h, now, err);
        if (r == -2) FAIL("mémoire épuisée");
        if (r) return ST_VALID_ERR;
        if (h->update_signing_key && !st_public_key_valid(h->update_signing_key))
            FAIL("hub.update_signing_key : clé Ed25519 invalide");
        bool tls;
        ge_ds norm = {0};
        const char *u = h->url ? h->url : "";
        r = st_hub_check_url(u, strlen(u), &tls, &norm, err);
        ge_ds_free(&norm);
        if (r) return ST_VALID_ERR;
        if (!strncmp(u, "https://", 8) && !h->ca_file) FAIL("[hub] : ca_file (AC du hub) obligatoire en HTTPS");
        if (cfg->n_hub > 1 && !h->pipeline)
            FAIL("plusieurs liaisons [[hub]] : chacune nomme son récepteur (`pipeline`)");
        if (h->pipeline) {
            bool known = false;
            for (size_t q = 0; q < cfg->n_pipelines && !known; q++) known = !strcmp(cfg->pipelines[q].id, h->pipeline);
            if (!known) FAIL("[hub] : chaîne %s inconnue", h->pipeline);
        }
        for (size_t k = 0; k < i; k++) {
            const st_hub_config *o = &cfg->hub[k];
            bool same_p = (!o->pipeline && !h->pipeline) || (o->pipeline && h->pipeline && !strcmp(o->pipeline, h->pipeline));
            if (same_p) FAIL("deux liaisons [hub] pour le même récepteur");
        }
        for (size_t k = 0; k < i; k++) {
            const st_hub_config *o = &cfg->hub[k];
            bool same_t = (!o->token_file && !h->token_file) ||
                          (o->token_file && h->token_file && !strcmp(o->token_file, h->token_file));
            if (same_t) FAIL("deux liaisons [hub] avec le même fichier de jeton : un jeton par récepteur");
        }
    }
    if (cfg->has_backup && !st_backup_validate(&cfg->backup, err)) return ST_VALID_ERR;
    if (cfg->has_notify && !st_notify_validate(&cfg->notify, err)) return ST_VALID_ERR;
    if (cfg->has_snmp && !st_snmp_validate(&cfg->snmp, err)) return ST_VALID_ERR;
    if (cfg->api_user && (!cfg->api_user[0] || strchr(cfg->api_user, ':')))
        FAIL("[api] user : nom sans deux-points, non vide");
    return ST_VALID_OK;
}
