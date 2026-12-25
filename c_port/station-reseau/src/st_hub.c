/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/hub.rs, partie pure (lot A, tranche 2). Voir st_hub.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_hub.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/rand.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_url.h"
#include "../../station/src/st_util.h"

void st_call_error_free(st_call_error *e)
{
    if (!e) return;
    free(e->code);
    free(e->message);
    sj_free(e->body);
    *e = (st_call_error){0};
}

void st_call_error_text(ge_ds *d, const st_call_error *e)
{
    if (e->has_http)
        st_ds_printf(d, "%u %s : %s", (unsigned)e->http, e->code ? e->code : "", e->message ? e->message : "");
    else
        st_ds_printf(d, "%s : %s", e->code ? e->code : "", e->message ? e->message : "");
}

/* `char::is_control` (catégorie Cc) ou `is_whitespace`, ou « \ ». */
static bool bad_path_char(const char *s)
{
    size_t n = strlen(s), i = 0;
    while (i < n) {
        uint32_t c;
        size_t w = gc_utf8_decode((const uint8_t *)s + i, n - i, &c);
        if (!w) return true;
        if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || gc_is_unicode_whitespace(c) || c == '\\') return true;
        i += w;
    }
    return false;
}

bool st_hub_resource_url(const char *base, const char *path, ge_ds *url, ge_ds *err)
{
    if (path[0] != '/' || path[1] == '/' || bad_path_char(path)) {
        ge_ds_cat(err, "chemin de ressource Hub invalide");
        return false;
    }
    st_url b;
    if (st_url_parse(base, strlen(base), &b) != ST_URL_OK) {
        ge_ds_cat(err, "origine Hub invalide");
        return false;
    }
    if (st_url_cannot_be_a_base(&b)) {
        st_url_free(&b);
        ge_ds_cat(err, "chemin de ressource Hub invalide");
        return false;
    }
    /* base.join("/…") : même schéma et même autorité, chemin absolu relu */
    ge_ds s = {0};
    ge_ds_catn(&s, b.ser.s, b.path_start);
    ge_ds_cat(&s, path);
    st_url u;
    st_url_err e = st_url_parse(s.s ? s.s : "", s.len, &u);
    ge_ds_free(&s);
    if (e != ST_URL_OK) {
        st_url_free(&b);
        ge_ds_cat(err, "chemin de ressource Hub invalide");
        return false;
    }
    ge_sv f;
    bool bad = st_url_fragment(&u, &f) || st_url_username(&u).n || st_url_password(&u, &f);
    /* même origine : schéma, hôte, port */
    ge_sv h1, h2, sc = st_url_scheme(&u);
    /* origine en tuple pour http, https, ws, wss et ftp seulement ; opaque (jamais égale) sinon */
    bool tuple = ge_sv_eq(sc, "http") || ge_sv_eq(sc, "https") || ge_sv_eq(sc, "ws") || ge_sv_eq(sc, "wss") ||
                 ge_sv_eq(sc, "ftp");
    bool same = tuple && ge_sv_eq_sv(sc, st_url_scheme(&b)) && st_url_host_str(&u, &h1) &&
                st_url_host_str(&b, &h2) && ge_sv_eq_sv(h1, h2) && u.has_port == b.has_port &&
                (!u.has_port || u.port == b.port);
    if (bad || !same) {
        st_url_free(&u);
        st_url_free(&b);
        ge_ds_cat(err, "ressource hors de l'origine Hub autorisée");
        return false;
    }
    ge_ds_catn(url, u.ser.s, u.ser.len);
    st_url_free(&u);
    st_url_free(&b);
    return true;
}

/* ---- expurgation ------------------------------------------------------------------------- */

static char *replace_all(const char *s, size_t n, const char *tok, size_t *out_n)
{
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    size_t tn = strlen(tok);
    for (size_t i = 0; i < n;) {
        if (tn && i + tn <= n && memcmp(s + i, tok, tn) == 0) {
            ge_ds_cat(&d, "***");
            i += tn;
        } else {
            ge_ds_ch(&d, s[i++]);
        }
    }
    *out_n = d.len;
    return d.oom ? (ge_ds_free(&d), nullptr) : st_ds_take(&d);
}

static bool sensitive_key(const char *k, size_t n)
{
    char b[512];
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        char c = k[i];
        bool an = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!an) continue;
        if (m + 1 >= sizeof b) return false; /* clé très longue : pas un des noms ci-dessous */
        b[m++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    b[m] = 0;
    static const char *const K[] = {"token",  "accesstoken", "refreshtoken", "password", "passwd",    "secret",
                                    "clientsecret", "apikey", "authorization", "cookie", "setcookie", "credentials"};
    for (size_t i = 0; i < sizeof K / sizeof *K; i++)
        if (strcmp(b, K[i]) == 0) return true;
    static const char *const S[] = {"token", "password", "secret"};
    for (size_t i = 0; i < 3; i++) {
        size_t l = strlen(S[i]);
        if (m >= l && strcmp(b + m - l, S[i]) == 0) return true;
    }
    return false;
}

static bool redact_str(sj *v, const char *tok)
{
    if (tok[0]) {
        size_t nn;
        char *r = replace_all(v->s.p, v->s.n, tok, &nn);
        if (!r) return false;
        free(v->s.p);
        v->s.p = r;
        v->s.n = nn;
    }
    st_url u;
    if (st_url_parse(v->s.p, v->s.n, &u) == ST_URL_OK) {
        ge_sv pw;
        if (st_url_username(&u).n || st_url_password(&u, &pw)) {
            ge_ds d = {0};
            ge_ds_catn(&d, u.ser.s, u.scheme_end + 3);
            ge_ds_cat(&d, "***@");
            ge_ds_catn(&d, u.ser.s + u.host_start, u.ser.len - u.host_start);
            if (d.oom) {
                st_url_free(&u);
                ge_ds_free(&d);
                return false;
            }
            free(v->s.p);
            v->s.n = d.len;
            v->s.p = st_ds_take(&d);
        }
        st_url_free(&u);
    }
    return true;
}

bool st_hub_redact(sj **pv, const char *tok)
{
    sj *v = *pv;
    if (!v) return true;
    if (v->kind == SJ_STR) return redact_str(v, tok);
    if (v->kind == SJ_ARR) {
        for (size_t i = 0; i < v->a.n; i++)
            if (!st_hub_redact(&v->a.v[i], tok)) return false;
        return true;
    }
    if (v->kind != SJ_OBJ) return true;
    /* retire tous les membres (ordre des clés d'origine), puis les remet sous la clé expurgée */
    sj_member *m = v->o.m;
    size_t n = v->o.n;
    v->o.m = nullptr;
    v->o.n = v->o.cap = 0;
    bool ok = true;
    for (size_t i = 0; i < n; i++) {
        sj *val = m[i].v;
        m[i].v = nullptr;
        size_t kn = m[i].kn;
        char *safe = tok[0] ? replace_all(m[i].k, m[i].kn, tok, &kn) : st_strndup(m[i].k, m[i].kn);
        if (ok && safe) {
            if (sensitive_key(m[i].k, m[i].kn)) {
                sj_free(val);
                val = sj_str("***");
            } else if (!st_hub_redact(&val, tok)) {
                ok = false;
            }
            if (ok && !(val && sj_setn(v, safe, kn, val))) ok = false;
            val = ok ? nullptr : val;
        } else {
            ok = false;
        }
        sj_free(val);
        free(safe);
        free(m[i].k);
    }
    free(m);
    return ok;
}

sj *st_hub_exchange_body(const char *text, size_t n, const char *token)
{
    sj *b;
    if (n <= 4096) {
        b = sj_parse(text, n);
        if (!b) b = sj_str("corps non JSON non conservé");
    } else {
        ge_ds t = {0};
        st_ds_printf(&t, "corps non conservé (%zu octets)", n);
        b = sj_str(t.s ? t.s : "");
        ge_ds_free(&t);
    }
    if (b && !st_hub_redact(&b, token)) {
        sj_free(b);
        return nullptr;
    }
    return b;
}

const char *st_hub_exchange_metadata(const char *v, size_t max) { return strlen(v) <= max ? v : "champ omis : trop long"; }

/* ---- reculs et états ----------------------------------------------------------------------- */

int st_hub_retry_delay(const st_call_error *e, uint32_t attempts, double jitter, uint64_t *secs, uint32_t *ms)
{
    if (e->has_http && (e->http == 401 || e->http == 403)) {
        *secs = 600;
        *ms = 0;
        return 1;
    }
    if (!e->retryable) return 0;
    uint32_t a = attempts < 16 ? attempts : 16;
    double j = isnan(jitter) ? jitter : jitter < 0.5 ? 0.5 : jitter > 1.0 ? 1.0 : jitter;
    double exp2 = 2.0 * ldexp(1.0, (int)a);
    double x = (exp2 < 300.0 ? exp2 : 300.0) * j;
    double mn = e->has_retry_after ? (double)e->retry_after_s : 0.0;
    double y = fmax(fmax(x, mn), 2.0);
    /* Duration::from_secs_f64 (au plus proche ; panique au-delà de u64::MAX s) puis as_millis */
    if (y >= 18446744073709551616.0) return -1;
    double s = floor(y);
    long double frac = (long double)y - (long double)s;
    long long ns = llroundl(frac * 1000000000.0L);
    uint64_t sec = (uint64_t)s;
    if (ns >= 1000000000LL) {
        sec++;
        ns -= 1000000000LL;
    }
    *secs = sec;
    *ms = (uint32_t)(ns / 1000000);
    return 1;
}

const char *st_hub_link_state(const st_call_error *e)
{
    if (e->has_http && (e->http == 401 || e->http == 403)) return "refused";
    if (e->code && strcmp(e->code, "certificate") == 0) return "error";
    if (e->has_http && e->http == 409 && e->code && strcmp(e->code, "no_observation") == 0) return "ok";
    return "retry";
}

static sj *unavailable(const st_call_error *e)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "unavailable", sj_str(e->code ? e->code : "")) &&
        sj_set(o, "message", sj_str(e->message ? e->message : "")))
        return o;
    sj_free(o);
    return nullptr;
}

sj *st_hub_optional_unavailable(const char *name, const st_call_error *e)
{
    if (strcmp(name, "fleet_context") == 0 && e->has_http && (e->http == 403 || e->http == 404)) return unavailable(e);
    if ((strcmp(name, "update") != 0 && strcmp(name, "receiver_update") != 0) || !e->has_http || e->http != 403)
        return nullptr;
    if (!e->code || (strcmp(e->code, "vpn_required") != 0 && strcmp(e->code, "scope_missing") != 0)) return nullptr;
    return unavailable(e);
}

/* ---- événements ---------------------------------------------------------------------------- */

void st_hub_cursor_free(st_hub_cursor *c)
{
    if (!c) return;
    free(c->hub_instance_id);
    *c = (st_hub_cursor){0};
}

static bool as_i64(const sj *v, int64_t *out) { return v && sj_as_i64(v, out); }

static bool inst_ok(const sj *v, const char **p, size_t *n)
{
    return v && sj_as_str(v, p, n) && *n > 0 && *n <= 128;
}

int st_hub_validate_event_page(const sj *v, int64_t after, int64_t *next, const char **why)
{
    const char *p;
    size_t n;
    if (after < 0 || !inst_ok(sj_get(v, "hub_instance_id"), &p, &n)) {
        *why = "instance ou curseur absent/invalide";
        return -1;
    }
    int64_t oldest, last, nx;
    if (!as_i64(sj_get(v, "oldest_available_seq"), &oldest)) {
        *why = "borne ancienne absente";
        return -1;
    }
    if (!as_i64(sj_get(v, "last_seq"), &last)) {
        *why = "borne récente absente";
        return -1;
    }
    if (!as_i64(sj_get(v, "next_after"), &nx)) {
        *why = "curseur suivant absent";
        return -1;
    }
    int64_t last1 = last == INT64_MAX ? INT64_MAX : last + 1;
    if (oldest < 1 || last < after || oldest > last1 || after < oldest - 1) {
        *why = "bornes de rétention incohérentes";
        return -1;
    }
    const sj *ev = sj_get(v, "events");
    if (!ev || ev->kind != SJ_ARR) {
        *why = "liste d'événements absente";
        return -1;
    }
    if (ev->a.n > 256) {
        *why = "page d'événements trop grande";
        return -1;
    }
    int64_t expected = after;
    for (size_t i = 0; i < ev->a.n; i++) {
        if (expected == INT64_MAX) {
            *why = "séquence hors limites";
            return -1;
        }
        expected++;
        int64_t seq;
        const sj *t = sj_get(ev->a.v[i], "type");
        if (!as_i64(sj_get(ev->a.v[i], "seq"), &seq) || seq != expected || !t || t->kind != SJ_STR) {
            *why = "séquence d'événements discontinue";
            return -1;
        }
    }
    if (nx != expected || nx > last || (ev->a.n == 0 && nx != last)) {
        *why = "curseur sans événements correspondants";
        return -1;
    }
    *next = nx;
    return 0;
}

bool st_hub_resync_cursor(const sj *v, st_hub_cursor *out)
{
    int64_t oldest, last;
    const char *p;
    size_t n;
    if (!as_i64(sj_get(v, "oldest_available_seq"), &oldest) || !as_i64(sj_get(v, "last_seq"), &last)) return false;
    const sj *iv = sj_get(v, "hub_instance_id");
    if (!iv || !sj_as_str(iv, &p, &n)) return false;
    int64_t last1 = last == INT64_MAX ? INT64_MAX : last + 1;
    if (oldest < 1 || last < 0 || oldest > last1 || n == 0 || n > 128) return false;
    out->hub_instance_id = st_strndup(p, n);
    out->after = oldest - 1;
    return out->hub_instance_id != nullptr;
}

/* Struct `Cursor` (serde) : objet (champs inconnus ignorés, doublon refusé) ou séquence. */
static bool cursor_from(const sj *v, st_hub_cursor *c)
{
    const sj *iv = nullptr, *av = nullptr;
    if (v->kind == SJ_OBJ) {
        if (sj_count_key(v, "hub_instance_id") > 1 || sj_count_key(v, "after") > 1) return false;
        iv = sj_get(v, "hub_instance_id");
        av = sj_get(v, "after");
    } else if (v->kind == SJ_ARR) {
        if (v->a.n != 2) return false;
        iv = v->a.v[0];
        av = v->a.v[1];
    } else {
        return false;
    }
    if (!av || (av->kind != SJ_U64 && av->kind != SJ_I64)) return false;
    if (!sj_as_i64(av, &c->after)) return false;
    c->hub_instance_id = nullptr;
    if (iv && iv->kind != SJ_NULL) {
        const char *p;
        size_t n;
        if (!sj_as_str(iv, &p, &n)) return false;
        c->hub_instance_id = st_strndup(p, n);
        if (!c->hub_instance_id) return false;
    }
    return true;
}

bool st_hub_load_cursor(const char *path, st_hub_cursor *out){return st_hub_load_events(path,out,nullptr);}
bool st_hub_load_events(const char *path, st_hub_cursor *out,sj **events)
{
    *out = (st_hub_cursor){0};
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return false;
    }
    off_t limit=events?2097152:1024;
    if(st.st_size<=0||st.st_size>limit){close(fd);return false;}
    size_t size=(size_t)st.st_size,n=0;
    char *b=malloc(size);
    while(b&&n<size){
        ssize_t r=read(fd,b+n,size-n);
        if(r<0&&errno==EINTR)continue;
        if(r<=0)break;
        n+=(size_t)r;
    }
    close(fd);
    sj *v=n==size?sj_parse_multi(b,n):nullptr;
    free(b);
    if (!v) return false;
    st_hub_cursor c = {0};
    bool ok = cursor_from(v, &c);
    const sj *list=sj_get(v,"events");
    if(events&&list&&(list->kind!=SJ_ARR||sj_len(list)>30))ok=false;
    if (!ok) {
        sj_free(v);st_hub_cursor_free(&c);
        return false;
    }
    size_t il = c.hub_instance_id ? strlen(c.hub_instance_id) : 0;
    if (c.after < 0 || !c.hub_instance_id || il == 0 || il > 128) {
        sj_free(v);st_hub_cursor_free(&c);
        return false;
    }
    if(events&&list){
        sj *copy=sj_clone(list);
        if(!copy){sj_free(v);st_hub_cursor_free(&c);return false;}
        sj_free(*events);*events=copy;
    }
    sj_free(v);
    *out = c;
    return true;
}

void st_hub_cursor_json(ge_ds *d, const st_hub_cursor *c)
{
    ge_ds_cat(d, "{\"hub_instance_id\":");
    if (c->hub_instance_id) {
        sj *s = sj_str(c->hub_instance_id);
        if (s) sj_write(d, s);
        sj_free(s);
    } else {
        ge_ds_cat(d, "null");
    }
    st_ds_printf(d, ",\"after\":%lld}", (long long)c->after);
}

int st_hub_save_cursor(const char *path, const st_hub_cursor *c){return st_hub_save_events(path,c,nullptr);}
int st_hub_save_events(const char *path,const st_hub_cursor *c,const sj *events)
{
    ge_ds bytes = {0}, tmp = {0};
    st_hub_cursor_json(&bytes, c);
    if(events&&bytes.len&&!bytes.oom){
        bytes.len--;ge_ds_cat(&bytes,",\"events\":");sj_write(&bytes,events);ge_ds_ch(&bytes,'}');
    }
    if(bytes.oom||bytes.len>2097152){ge_ds_free(&bytes);return -1;}
    /* path.with_extension("<uuid>.tmp") */
    uint8_t r[16];
    if (RAND_bytes(r, 16) != 1) {
        ge_ds_free(&bytes);
        return -1;
    }
    r[6] = (uint8_t)((r[6] & 0x0f) | 0x40);
    r[8] = (uint8_t)((r[8] & 0x3f) | 0x80);
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    const char *dot = strrchr(name, '.');
    size_t stem = dot && dot != name ? (size_t)(dot - path) : strlen(path);
    ge_ds_catn(&tmp, path, stem);
    st_ds_printf(&tmp, ".%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x.tmp", r[0], r[1], r[2],
                 r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
    int ret = -1;
    int fd = tmp.s ? open(tmp.s, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600) : -1;
    if (fd >= 0) {
        size_t off = 0;
        bool ok = true;
        while (off < bytes.len) {
            ssize_t w = write(fd, bytes.s + off, bytes.len - off);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) {
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        ok = ok && fsync(fd) == 0;
        close(fd);
        ok = ok && rename(tmp.s, path) == 0;
        if (ok) {
            char *dir = slash ? st_strndup(path, (size_t)(slash - path)) : st_strdup(".");
            int dfd = dir ? open(dir[0] ? dir : "/", O_RDONLY | O_CLOEXEC) : -1;
            ok = dfd >= 0 && fsync(dfd) == 0;
            if (dfd >= 0) close(dfd);
            free(dir);
        }
        if (!ok) unlink(tmp.s);
        ret = ok ? 0 : -1;
    }
    ge_ds_free(&bytes);
    ge_ds_free(&tmp);
    return ret;
}

/* ---- téléchargement ------------------------------------------------------------------------ */

bool st_hub_binary_range_length(const char *value, uint64_t from, uint64_t expected, uint64_t *len)
{
    if (!value || strncmp(value, "bytes ", 6) != 0) return false;
    const char *r = value + 6, *sl = strchr(r, '/');
    if (!sl) return false;
    const char *dash = memchr(r, '-', (size_t)(sl - r));
    if (!dash) return false;
    uint64_t s, e, t;
    if (!ge_parse_uint(ge_sv_of(r, (size_t)(dash - r)), UINT64_MAX, &s) ||
        !ge_parse_uint(ge_sv_of(dash + 1, (size_t)(sl - dash - 1)), UINT64_MAX, &e) ||
        !ge_parse_uint(ge_sv_cstr(sl + 1), UINT64_MAX, &t))
        return false;
    if (!(s == from && s <= e && e < t && t == expected)) return false;
    *len = e - s + 1;
    return true;
}

/* ---- métadonnées ---------------------------------------------------------------------------- */

static sj *ostr(const char *s) { return s ? sj_str(s) : sj_null(); }

sj *st_hub_metadata_doc(const st_pipeline *p)
{
    if (!p->has_station || !p->station.antenna) return nullptr;
    ge_sv a = ge_sv_trim(ge_sv_cstr(p->station.antenna));
    ge_sv w[256];
    size_t nw = 0;
    /* split_whitespace (Unicode) */
    size_t i = 0;
    while (i < a.n && nw < 256) {
        uint32_t c;
        size_t k = gc_utf8_decode((const uint8_t *)a.p + i, a.n - i, &c);
        if (!k) k = 1, c = 0xFFFD;
        if (gc_is_unicode_whitespace(c)) {
            i += k;
            continue;
        }
        size_t j = i;
        while (j < a.n) {
            k = gc_utf8_decode((const uint8_t *)a.p + j, a.n - j, &c);
            if (!k) k = 1, c = 0xFFFD;
            if (gc_is_unicode_whitespace(c)) break;
            j += k;
        }
        w[nw++] = (ge_sv){a.p + i, j - i};
        i = j;
    }
    if (nw == 0 || ge_sv_eq_ignore_ascii_case(w[0], (ge_sv){"ADVNULLANTENNA", 14})) return nullptr;
    ge_ds igs = {0}, radome = {0};
    size_t upto = nw;
    if (nw > 1 && w[nw - 1].n <= 4) {
        upto = nw - 1;
        ge_ds_sv(&radome, w[nw - 1]);
    } else {
        ge_ds_cat(&radome, "NONE");
    }
    ge_ds_catn(&igs, "", 0);
    for (size_t k = 0; k < upto; k++) {
        if (k) ge_ds_ch(&igs, ' ');
        ge_ds_sv(&igs, w[k]);
    }
    sj *o = sj_obj(), *ant = sj_obj(), *rx = sj_obj();
    bool ok = o && ant && rx && sj_set(ant, "igs_type", sj_str(igs.s ? igs.s : "")) &&
              sj_set(ant, "radome", sj_str(radome.s ? radome.s : "")) &&
              sj_set(ant, "serial", ostr(p->station.antenna_serial)) &&
              sj_set(ant, "arp_height_m", p->station.has_antenna_height ? sj_f64(p->station.antenna_height_m) : sj_null()) &&
              sj_set(ant, "height_reference", sj_str("ARP")) && sj_set(rx, "model", ostr(p->station.receiver)) &&
              sj_set(rx, "firmware", ostr(p->station.firmware)) && sj_set(rx, "serial", sj_null());
    if (ok) {
        ok = sj_set(o, "antenna", ant);
        ant = nullptr;
        ok = ok && sj_set(o, "receiver", rx);
        rx = nullptr;
    }
    sj_free(ant);
    sj_free(rx);
    ge_ds_free(&igs);
    ge_ds_free(&radome);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

bool st_hub_ssr_mode(const st_config *cfg, const st_pipeline *p)
{
    if (!p->has_station || !p->station.antenna_group) return false;
    const char *g = p->station.antenna_group;
    bool shared = false;
    for (size_t i = 0; i < cfg->n_pipelines; i++) {
        const st_pipeline *q = &cfg->pipelines[i];
        if (strcmp(q->id, p->id) != 0 && q->has_station && q->station.antenna_group &&
            strcmp(q->station.antenna_group, g) == 0)
            shared = true;
    }
    bool rinex = false;
    for (size_t i = 0; i < p->n_outputs; i++)
        if (p->outputs[i].kind == ST_OUT_RINEX) rinex = true;
    return shared && rinex;
}

sj *st_hub_gate_metadata(const sj *doc, const sj *meta)
{
    bool announced = false;
    const sj *f = meta ? sj_get(meta, "station_features") : nullptr;
    if (f && f->kind == SJ_ARR)
        for (size_t i = 0; i < f->a.n; i++) {
            const char *p;
            size_t n;
            if (sj_as_str(f->a.v[i], &p, &n) && n == 8 && memcmp(p, "ssr_mode", 8) == 0) announced = true;
        }
    sj *d = sj_clone(doc);
    if (d && !announced && d->kind == SJ_OBJ) (void)sj_remove(d, "ssr_mode");
    return d;
}

bool st_hub_source_generation(const sj *gen, const sj *status, int64_t *out)
{
    if (gen) {
        if (as_i64(sj_get(gen, "source_generation"), out)) return true;
        const sj *s = sj_get(gen, "source");
        if (s && as_i64(sj_get(s, "generation"), out)) return true;
    }
    if (status) {
        const sj *s = sj_get(status, "source");
        if (s && as_i64(sj_get(s, "source_generation"), out)) return true;
    }
    return false;
}
