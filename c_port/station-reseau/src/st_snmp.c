/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/snmp.rs, partie pure (lot A, tranche 2). Voir st_snmp.h. */
#include "station/st_snmp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_provenance.h"
#include "station/st_valid.h"
#include "../../station/src/st_util.h"

/* ---- OID --------------------------------------------------------------------------------- */
void st_oid_free(st_oid *o)
{
    if (!o) return;
    free(o->a);
    *o = (st_oid){0};
}

void st_snmp_value_free(st_snmp_value *v)
{
    if (!v) return;
    free(v->s);
    st_oid_free(&v->oid);
    *v = (st_snmp_value){0};
}

void st_snmp_vbs_free(st_snmp_vb *v, size_t n)
{
    if (!v) return;
    for (size_t i = 0; i < n; i++) {
        st_oid_free(&v[i].oid);
        st_snmp_value_free(&v[i].v);
    }
    free(v);
}

int st_oid_cmp(const uint32_t *a, size_t na, const uint32_t *b, size_t nb)
{
    size_t n = na < nb ? na : nb;
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return na < nb ? -1 : na > nb;
}

static bool oid_dup(st_oid *dst, const uint32_t *a, size_t n)
{
    dst->a = malloc((n ? n : 1) * sizeof *dst->a);
    if (!dst->a) return false;
    if (n) memcpy(dst->a, a, n * sizeof *a);
    dst->n = n;
    return true;
}

/* `str::parse::<u32>` : 0, ou le texte de ParseIntError. */
static const char *parse_u32(ge_sv s, uint32_t *out)
{
    if (s.n == 0) return "cannot parse integer from empty string";
    size_t i = 0;
    if (s.p[0] == '+') {
        if (s.n == 1) return "invalid digit found in string";
        i = 1;
    }
    uint32_t v = 0;
    for (; i < s.n; i++) {
        unsigned char c = (unsigned char)s.p[i];
        if (c < '0' || c > '9') return "invalid digit found in string";
        if (ckd_mul(&v, v, 10u) || ckd_add(&v, v, (uint32_t)(c - '0'))) return "number too large to fit in target type";
    }
    *out = v;
    return nullptr;
}

bool st_snmp_parse_oid(const char *s, size_t n, st_oid *out, ge_ds *err)
{
    ge_sv t = ge_sv_trim(ge_sv_of(s, n));
    while (t.n && t.p[0] == '.') t = ge_sv_of(t.p + 1, t.n - 1);
    size_t cap = 1;
    for (size_t i = 0; i < t.n; i++) cap += t.p[i] == '.';
    st_oid o = {malloc(cap * sizeof(uint32_t)), 0};
    if (!o.a) {
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    size_t a = 0;
    for (size_t i = 0; i <= t.n; i++) {
        if (i < t.n && t.p[i] != '.') continue;
        const char *e = parse_u32(ge_sv_of(t.p + a, i - a), &o.a[o.n]);
        if (e) {
            ge_ds_cat(err, "OID : nombres séparés par des points: ");
            ge_ds_cat(err, e);
            st_oid_free(&o);
            return false;
        }
        o.n++;
        a = i + 1;
    }
    if (o.n < 2 || o.a[0] > 2 || (o.a[0] < 2 && o.a[1] >= 40)) {
        ge_ds_cat(err, "OID invalide");
        st_oid_free(&o);
        return false;
    }
    *out = o;
    return true;
}

bool st_snmp_config_validate(const st_snmp_config *c, ge_ds *err)
{
    const char *listen = c->listen ? c->listen : "";
    if (!st_rust_socket_addr_ok(listen, strlen(listen))) {
        st_ds_printf(err, "[snmp] listen : adresse UDP illisible « %s »: invalid socket address syntax", listen);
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
    const char *r = c->root_oid ? c->root_oid : "";
    st_oid root;
    ge_ds e = {0};
    if (!st_snmp_parse_oid(r, strlen(r), &root, &e)) {
        st_ds_printf(err, "[snmp] root_oid illisible « %s »: %s", r, e.s ? e.s : "");
        ge_ds_free(&e);
        return false;
    }
    static const uint32_t P[4] = {1, 3, 6, 1};
    bool bad = root.n < 6 || memcmp(root.a, P, sizeof P) != 0;
    st_oid_free(&root);
    if (bad) {
        ge_ds_cat(err, "[snmp] root_oid : sous 1.3.6.1 (p. ex. 1.3.6.1.4.1.<numéro IANA>)");
        return false;
    }
    if (c->max_rate < 1 || c->max_rate > 1000) {
        ge_ds_cat(err, "[snmp] max_rate : 1 à 1000 requêtes par seconde");
        return false;
    }
    return true;
}

/* ---- BER --------------------------------------------------------------------------------- */
static void push_len(ge_ds *o, size_t n)
{
    if (n < 0x80) {
        ge_ds_ch(o, (char)n);
        return;
    }
    uint8_t b[sizeof(size_t)];
    for (size_t k = 0; k < sizeof b; k++) b[k] = (uint8_t)(n >> (8 * (sizeof b - 1 - k)));
    size_t i = 0;
    while (i < sizeof b - 1 && b[i] == 0) i++;
    ge_ds_ch(o, (char)(0x80 | (sizeof b - i)));
    ge_ds_catn(o, (const char *)b + i, sizeof b - i);
}

static void tlv(ge_ds *o, uint8_t tag, const char *body, size_t n)
{
    ge_ds_ch(o, (char)tag);
    push_len(o, n);
    ge_ds_catn(o, body, n);
}

static void tlv_ds(ge_ds *o, uint8_t tag, ge_ds *body)
{
    tlv(o, tag, body->s ? body->s : "", body->len);
    if (body->oom) o->oom = true;
    ge_ds_free(body);
}

static size_t int_body(int64_t v, uint8_t out[8])
{
    uint8_t b[8];
    for (int k = 0; k < 8; k++) b[k] = (uint8_t)((uint64_t)v >> (56 - 8 * k));
    size_t i = 0;
    while (i < 7 && ((b[i] == 0 && !(b[i + 1] & 0x80)) || (b[i] == 0xff && (b[i + 1] & 0x80)))) i++;
    memcpy(out, b + i, 8 - i);
    return 8 - i;
}

static void tlv_int(ge_ds *o, uint8_t tag, int64_t v)
{
    uint8_t b[8];
    size_t n = int_body(v, b);
    tlv(o, tag, (const char *)b, n);
}

static void oid_body(ge_ds *o, const uint32_t *a, size_t n)
{
    uint64_t first = (uint64_t)(n > 0 ? a[0] : 0) * 40 + (uint64_t)(n > 1 ? a[1] : 0);
    for (size_t k = 1; k < n || k == 1; k++) {
        uint64_t v = k == 1 ? first : a[k];
        uint8_t tmp[10];
        size_t m = 0;
        do {
            tmp[m++] = (uint8_t)(v & 0x7f);
            v >>= 7;
        } while (v);
        while (m--) ge_ds_ch(o, (char)(tmp[m] | (m > 0 ? 0x80 : 0)));
    }
}

static void tlv_oid(ge_ds *o, const uint32_t *a, size_t n)
{
    ge_ds b = {0};
    oid_body(&b, a, n);
    tlv_ds(o, 0x06, &b);
}

void st_snmp_encode_value(ge_ds *out, const st_snmp_value *v)
{
    switch (v->kind) {
    case ST_SV_INT:
        tlv_int(out, 0x02, v->i);
        break;
    case ST_SV_STR:
        tlv(out, 0x04, (const char *)v->s, v->sn);
        break;
    case ST_SV_NULL:
        ge_ds_catn(out, "\x05\x00", 2);
        break;
    case ST_SV_OID:
        tlv_oid(out, v->oid.a, v->oid.n);
        break;
    case ST_SV_COUNTER32:
        tlv_int(out, 0x41, v->u);
        break;
    case ST_SV_GAUGE32:
        tlv_int(out, 0x42, v->u);
        break;
    case ST_SV_TIMETICKS:
        tlv_int(out, 0x43, v->u);
        break;
    case ST_SV_NO_SUCH_OBJECT:
        ge_ds_catn(out, "\x80\x00", 2);
        break;
    case ST_SV_NO_SUCH_INSTANCE:
        ge_ds_catn(out, "\x81\x00", 2);
        break;
    case ST_SV_END_OF_MIB_VIEW:
        ge_ds_catn(out, "\x82\x00", 2);
        break;
    }
}

/* Lecteur BER. */
typedef struct {
    const uint8_t *p;
    size_t n;
} rd_t;

static bool rd_next(rd_t *r, uint8_t *tag, const uint8_t **body, size_t *len)
{
    if (r->n < 2) return false;
    *tag = r->p[0];
    uint8_t l0 = r->p[1];
    const uint8_t *rest = r->p + 2;
    size_t rn = r->n - 2;
    size_t l;
    if (!(l0 & 0x80)) {
        l = l0;
    } else {
        size_t k = l0 & 0x7f;
        if (k == 0 || k > 4 || rn < k) return false;
        l = 0;
        for (size_t i = 0; i < k; i++) l = (l << 8) | rest[i];
        rest += k;
        rn -= k;
    }
    if (rn < l) return false;
    *body = rest;
    *len = l;
    r->p = rest + l;
    r->n = rn - l;
    return true;
}

static bool dec_int(const uint8_t *b, size_t n, int64_t *out)
{
    if (n == 0 || n > 8) return false;
    uint64_t v = (b[0] & 0x80) ? UINT64_MAX : 0;
    for (size_t i = 0; i < n; i++) v = (v << 8) | b[i];
    *out = (int64_t)v;
    return true;
}

static bool dec_oid(const uint8_t *b, size_t n, st_oid *out)
{
    uint64_t *arcs = malloc((n + 1) * sizeof *arcs);
    if (!arcs) return false;
    size_t na = 0;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        v = (v << 7) | (uint64_t)(b[i] & 0x7f);
        uint64_t limit = (uint64_t)UINT32_MAX + (na == 0 ? 80 : 0);
        if (v > limit) {
            free(arcs);
            return false;
        }
        if (!(b[i] & 0x80)) {
            arcs[na++] = v;
            v = 0;
        }
    }
    if (n == 0 || (b[n - 1] & 0x80)) {
        free(arcs);
        return false;
    }
    uint32_t *o = malloc((na + 1) * sizeof *o);
    if (!o) {
        free(arcs);
        return false;
    }
    uint64_t f = arcs[0];
    if (f < 40) {
        o[0] = 0;
        o[1] = (uint32_t)f;
    } else if (f < 80) {
        o[0] = 1;
        o[1] = (uint32_t)(f - 40);
    } else {
        o[0] = 2;
        o[1] = (uint32_t)(f - 80);
    }
    for (size_t i = 1; i < na; i++) o[i + 1] = (uint32_t)arcs[i];
    free(arcs);
    *out = (st_oid){o, na + 1};
    return true;
}

void st_snmp_request_free(st_snmp_request *r)
{
    if (!r) return;
    free(r->community);
    for (size_t i = 0; i < r->n_oids; i++) st_oid_free(&r->oids[i]);
    free(r->oids);
    *r = (st_snmp_request){0};
}

bool st_snmp_decode_request(const uint8_t *pkt, size_t n, st_snmp_request *out)
{
    *out = (st_snmp_request){0};
    rd_t top = {pkt, n};
    uint8_t t, t2, t3;
    const uint8_t *msg, *v, *comm, *body, *rid, *a, *b, *vbl;
    size_t msgn, vn, commn, bodyn, ridn, an, bn, vbln;
    if (!rd_next(&top, &t, &msg, &msgn) || t != 0x30 || top.n) return false;
    rd_t m = {msg, msgn};
    if (!rd_next(&m, &t, &v, &vn) || t != 0x02) return false;
    int64_t version;
    if (!dec_int(v, vn, &version)) return false;
    if (!rd_next(&m, &t, &comm, &commn) || t != 0x04) return false;
    uint8_t pdu;
    if (!rd_next(&m, &pdu, &body, &bodyn) || m.n) return false;
    rd_t p = {body, bodyn};
    if (!rd_next(&p, &t, &rid, &ridn) || !rd_next(&p, &t2, &a, &an) || !rd_next(&p, &t3, &b, &bn)) return false;
    if (t != 0x02 || t2 != 0x02 || t3 != 0x02) return false;
    if (!rd_next(&p, &t, &vbl, &vbln) || t != 0x30 || p.n) return false;
    st_snmp_request r = {.version = version, .pdu = pdu};
    rd_t l = {vbl, vbln};
    size_t cap = 0;
    while (l.n) {
        const uint8_t *vb, *o, *nv;
        size_t vbn, on, nvn;
        if (!rd_next(&l, &t, &vb, &vbn) || t != 0x30) goto bad;
        rd_t x = {vb, vbn};
        if (!rd_next(&x, &t, &o, &on) || t != 0x06) goto bad;
        if (!rd_next(&x, &t, &nv, &nvn) || t != 0x05 || nvn || x.n) goto bad;
        if (r.n_oids == cap) {
            size_t nc = cap ? cap * 2 : 4;
            st_oid *no = realloc(r.oids, nc * sizeof *no);
            if (!no) goto bad;
            r.oids = no;
            cap = nc;
        }
        if (!dec_oid(o, on, &r.oids[r.n_oids])) goto bad;
        r.n_oids++;
        if (r.n_oids > 128) goto bad;
    }
    if (!dec_int(rid, ridn, &r.request_id) || !dec_int(a, an, &r.a) || !dec_int(b, bn, &r.b)) goto bad;
    r.community = malloc(commn ? commn : 1);
    if (!r.community) goto bad;
    if (commn) memcpy(r.community, comm, commn);
    r.community_n = commn;
    *out = r;
    return true;
bad:
    st_snmp_request_free(&r);
    return false;
}

static void varbind(ge_ds *o, const uint32_t *a, size_t n, const st_snmp_value *v)
{
    ge_ds b = {0};
    tlv_oid(&b, a, n);
    st_snmp_encode_value(&b, v);
    tlv_ds(o, 0x30, &b);
}

void st_snmp_encode_request(ge_ds *out, int64_t version, const uint8_t *community, size_t cn, uint8_t pdu, int64_t id,
                            int64_t a, int64_t b, const st_oid *oids, size_t n)
{
    ge_ds list = {0}, p = {0}, msg = {0};
    st_snmp_value null = {.kind = ST_SV_NULL};
    for (size_t i = 0; i < n; i++) varbind(&list, oids[i].a, oids[i].n, &null);
    tlv_int(&p, 0x02, id);
    tlv_int(&p, 0x02, a);
    tlv_int(&p, 0x02, b);
    tlv_ds(&p, 0x30, &list);
    tlv_int(&msg, 0x02, version);
    tlv(&msg, 0x04, (const char *)community, cn);
    tlv_ds(&msg, pdu, &p);
    tlv_ds(out, 0x30, &msg);
}

/* Réponse complète, ou faux si elle dépasse ST_SNMP_MAX_RESPONSE. */
static bool response(const st_snmp_request *req, int64_t status, int64_t index, const st_snmp_vb *vbs, size_t n,
                     ge_ds *out)
{
    ge_ds list = {0}, pdu = {0}, msg = {0}, o = {0};
    for (size_t i = 0; i < n; i++) varbind(&list, vbs[i].oid.a, vbs[i].oid.n, &vbs[i].v);
    tlv_int(&pdu, 0x02, req->request_id);
    tlv_int(&pdu, 0x02, status);
    tlv_int(&pdu, 0x02, index);
    tlv_ds(&pdu, 0x30, &list);
    tlv_int(&msg, 0x02, req->version);
    tlv(&msg, 0x04, (const char *)req->community, req->community_n);
    tlv_ds(&msg, ST_SNMP_RESPONSE, &pdu);
    tlv_ds(&o, 0x30, &msg);
    if (o.oom || o.len > ST_SNMP_MAX_RESPONSE) {
        ge_ds_free(&o);
        return false;
    }
    *out = o;
    return true;
}

bool st_snmp_decode_response(const uint8_t *pkt, size_t n, int64_t *status, int64_t *index, st_snmp_vb **vbs,
                             size_t *nvbs)
{
    rd_t top = {pkt, n};
    uint8_t t;
    const uint8_t *msg, *x, *body, *vbl;
    size_t msgn, xn, bodyn, vbln;
    if (!rd_next(&top, &t, &msg, &msgn)) return false;
    rd_t m = {msg, msgn};
    if (!rd_next(&m, &t, &x, &xn) || !rd_next(&m, &t, &x, &xn)) return false;
    if (!rd_next(&m, &t, &body, &bodyn) || t != ST_SNMP_RESPONSE) return false;
    rd_t p = {body, bodyn};
    if (!rd_next(&p, &t, &x, &xn)) return false;
    if (!rd_next(&p, &t, &x, &xn) || !dec_int(x, xn, status)) return false;
    if (!rd_next(&p, &t, &x, &xn) || !dec_int(x, xn, index)) return false;
    if (!rd_next(&p, &t, &vbl, &vbln)) return false;
    rd_t l = {vbl, vbln};
    st_snmp_vb *v = nullptr;
    size_t nv = 0, cap = 0;
    while (l.n) {
        const uint8_t *vb, *o, *val;
        size_t vbn, on, valn;
        if (!rd_next(&l, &t, &vb, &vbn)) goto bad;
        rd_t r = {vb, vbn};
        if (!rd_next(&r, &t, &o, &on)) goto bad;
        st_snmp_vb e = {0};
        if (!dec_oid(o, on, &e.oid)) goto bad;
        if (!rd_next(&r, &t, &val, &valn)) {
            st_oid_free(&e.oid);
            goto bad;
        }
        bool ok = true;
        uint8_t z[9] = {0};
        int64_t iv;
        switch (t) {
        case 0x02:
            e.v.kind = ST_SV_INT;
            ok = dec_int(val, valn, &e.v.i);
            break;
        case 0x04:
            e.v.kind = ST_SV_STR;
            e.v.s = malloc(valn ? valn : 1);
            ok = e.v.s != nullptr;
            if (ok && valn) memcpy(e.v.s, val, valn);
            e.v.sn = valn;
            break;
        case 0x05:
            e.v.kind = ST_SV_NULL;
            break;
        case 0x06:
            e.v.kind = ST_SV_OID;
            ok = dec_oid(val, valn, &e.v.oid);
            break;
        case 0x41:
        case 0x42:
        case 0x43:
            e.v.kind = t == 0x41 ? ST_SV_COUNTER32 : t == 0x42 ? ST_SV_GAUGE32 : ST_SV_TIMETICKS;
            /* `dec_int(&[0, v...])` : 1 + len octets, au plus 8. */
            ok = valn + 1 <= 8;
            if (ok) {
                if (valn) memcpy(z + 1, val, valn);
                ok = dec_int(z, valn + 1, &iv);
                e.v.u = (uint32_t)iv;
            }
            break;
        case 0x80:
            e.v.kind = ST_SV_NO_SUCH_OBJECT;
            break;
        case 0x81:
            e.v.kind = ST_SV_NO_SUCH_INSTANCE;
            break;
        case 0x82:
            e.v.kind = ST_SV_END_OF_MIB_VIEW;
            break;
        default:
            ok = false;
        }
        if (ok && nv == cap) {
            size_t nc = cap ? cap * 2 : 4;
            st_snmp_vb *nvb = realloc(v, nc * sizeof *nvb);
            if (nvb) {
                v = nvb;
                cap = nc;
            } else {
                ok = false;
            }
        }
        if (!ok) {
            st_oid_free(&e.oid);
            st_snmp_value_free(&e.v);
            goto bad;
        }
        v[nv++] = e;
    }
    *vbs = v;
    *nvbs = nv;
    return true;
bad:
    st_snmp_vbs_free(v, nv);
    return false;
}

/* ---- Objets ------------------------------------------------------------------------------ */
/* `s.replace(from, to)` sur une chaîne possédée. */
static char *replace(char *s, const char *from, const char *to)
{
    if (!s) return nullptr;
    size_t fl = strlen(from);
    ge_ds d = {0};
    const char *p = s;
    for (;;) {
        const char *q = strstr(p, from);
        if (!q) break;
        ge_ds_catn(&d, p, (size_t)(q - p));
        ge_ds_cat(&d, to);
        p = q + fl;
    }
    ge_ds_cat(&d, p);
    free(s);
    return st_ds_take(&d);
}

/* `ascii(s)` : DisplayString ASCII imprimable, 255 caractères au plus. */
static bool ascii(const char *s, st_snmp_value *v)
{
    char *t = st_strdup(s ? s : "");
    static const char *const SP[3] = {" ", " ", " "};
    for (int k = 0; k < 3 && t; k++) {
        char a[8], b[8];
        snprintf(a, sizeof a, "«%s", SP[k]);
        snprintf(b, sizeof b, "%s»", SP[k]);
        t = replace(t, a, "\"");
        t = replace(t, b, "\"");
    }
    if (!t) return false;
    uint8_t *o = malloc(256);
    if (!o) {
        free(t);
        return false;
    }
    size_t n = 0, i = 0, len = strlen(t);
    while (i < len && n < 255) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)t + i, len - i, &cp);
        if (w == 0) w = 1, cp = 0xfffd;
        i += w;
        char c;
        switch (cp) {
        case 0xe0: case 0xe2: case 0xe4: c = 'a'; break;
        case 0xe9: case 0xe8: case 0xea: case 0xeb: c = 'e'; break;
        case 0xee: case 0xef: c = 'i'; break;
        case 0xf4: case 0xf6: c = 'o'; break;
        case 0xf9: case 0xfb: case 0xfc: c = 'u'; break;
        case 0xe7: c = 'c'; break;
        case 0xc0: case 0xc2: c = 'A'; break;
        case 0xc9: case 0xc8: case 0xca: c = 'E'; break;
        case 0xc7: c = 'C'; break;
        case 0x2019: c = '\''; break;
        case 0xab: case 0xbb: c = '"'; break;
        case 0x2014: case 0x2013: c = '-'; break;
        case 0xa0: case 0x202f: c = ' '; break;
        default:
            c = (cp < 0x80 && cp >= 0x20 && cp != 0x7f) ? (char)cp : '?';
        }
        o[n++] = (uint8_t)c;
    }
    free(t);
    *v = (st_snmp_value){.kind = ST_SV_STR, .s = o, .sn = n};
    return true;
}

typedef struct {
    st_snmp_vb *v;
    size_t n, cap;
    bool oom;
} vbs_t;

/* Ajoute (oid de base + suffixe, valeur prise). */
static void add(vbs_t *l, const uint32_t *base, size_t nb, const uint32_t *suf, size_t ns, st_snmp_value val)
{
    if (l->oom) goto oom;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 32;
        st_snmp_vb *nv = realloc(l->v, nc * sizeof *nv);
        if (!nv) goto oom;
        l->v = nv;
        l->cap = nc;
    }
    uint32_t *a = malloc((nb + ns + 1) * sizeof *a);
    if (!a) goto oom;
    if (nb) memcpy(a, base, nb * sizeof *a);
    if (ns) memcpy(a + nb, suf, ns * sizeof *a);
    l->v[l->n++] = (st_snmp_vb){{a, nb + ns}, val};
    return;
oom:
    st_snmp_value_free(&val);
    l->oom = true;
}

static void add_str(vbs_t *l, const uint32_t *base, size_t nb, const uint32_t *suf, size_t ns, const char *s)
{
    st_snmp_value v;
    if (!ascii(s, &v)) {
        l->oom = true;
        return;
    }
    add(l, base, nb, suf, ns, v);
}

static st_snmp_value gauge(uint32_t u) { return (st_snmp_value){.kind = ST_SV_GAUGE32, .u = u}; }
static st_snmp_value integer(int64_t i) { return (st_snmp_value){.kind = ST_SV_INT, .i = i}; }

/* `x as u32` d'un flottant (saturé, NaN → 0). */
static uint32_t sat_u32(double x)
{
    if (isnan(x) || x <= 0.0) return 0;
    if (x >= 4294967295.0) return UINT32_MAX;
    return (uint32_t)x;
}
static int64_t sat_i64(double x)
{
    if (isnan(x)) return 0;
    if (x <= -9223372036854775808.0) return INT64_MIN;
    if (x >= 9223372036854775808.0) return INT64_MAX;
    return (int64_t)x;
}
/* `pct` : Gauge32(x.round().clamp(0, 100) as u32). */
static st_snmp_value pct(float x)
{
    float r = roundf(x);
    if (!isnan(r)) r = r < 0.0f ? 0.0f : r > 100.0f ? 100.0f : r;
    return gauge(sat_u32((double)r));
}
/* `deci` : Int((x * 10).round() as i64). */
static st_snmp_value deci(double x) { return integer(sat_i64(round(x * 10.0))); }
/* `f32::max(x, 0.0)` (NaN ignoré). */
static float fmax0(float x) { return isnan(x) ? 0.0f : (x < 0.0f ? 0.0f : x); }

static const char *antenna_code(ge_antenna_state a)
{
    switch (a) {
    case GE_ANT_OK:
        return "ok";
    case GE_ANT_SHORT:
        return "short";
    case GE_ANT_OPEN:
        return "open";
    case GE_ANT_NO_CURRENT:
        return "no_current";
    default:
        return "unknown";
    }
}

static int vb_cmp(const void *a, const void *b)
{
    const st_snmp_vb *x = a, *y = b;
    return st_oid_cmp(x->oid.a, x->oid.n, y->oid.a, y->oid.n);
}

bool st_snmp_objects(const uint32_t *root, size_t nroot, const st_mon_host *host, const st_mon_pipe *pipes, size_t np,
                     const st_mon_alerts *alerts, const char *version, const char *edition, uint32_t uptime_ticks,
                     st_snmp_vb **out, size_t *nout)
{
    vbs_t l = {0};
    static const uint32_t SYS[7] = {1, 3, 6, 1, 2, 1, 1};
    st_mon_host empty = {0};
    const st_mon_host *h = host ? host : &empty;
    uint32_t s[2];
    ge_ds descr = {0};
    /* sysDescr : « RTKC Station » pour le programme unique (règle du nom servi), texte exact du Rust
     * sinon (parité) ; l'édition entre parenthèses garde son code d'origine (décision D2). */
    st_ds_printf(&descr, "%s %s (%s)", st_prov_texte("Station de RTK Community", "RTKC Station"), version, edition);
    s[1] = 0;
    s[0] = 1;
    add_str(&l, SYS, 7, s, 2, descr.s ? descr.s : "");
    ge_ds_free(&descr);
    st_snmp_value rv = {.kind = ST_SV_OID};
    if (oid_dup(&rv.oid, root, nroot)) {
        s[0] = 2;
        add(&l, SYS, 7, s, 2, rv);
    } else {
        l.oom = true;
    }
    s[0] = 3;
    add(&l, SYS, 7, s, 2, (st_snmp_value){.kind = ST_SV_TIMETICKS, .u = uptime_ticks});
    s[0] = 4;
    add_str(&l, SYS, 7, s, 2, "");
    s[0] = 5;
    add_str(&l, SYS, 7, s, 2, h->hostname ? h->hostname : "");
    s[0] = 6;
    add_str(&l, SYS, 7, s, 2, "");
    s[0] = 7;
    add(&l, SYS, 7, s, 2, integer(72));
    bool crit = false;
    for (size_t i = 0; i < alerts->n; i++) crit = crit || strcmp(alerts->v[i].level, "critical") == 0;
    int64_t worst = crit ? 2 : alerts->n == 0 ? 0 : 1;
    uint32_t sc[3] = {1, 1, 0};
    add_str(&l, root, nroot, sc, 3, version);
    sc[1] = 2;
    add(&l, root, nroot, sc, 3, gauge((uint32_t)alerts->n));
    sc[1] = 3;
    add(&l, root, nroot, sc, 3, integer(worst));
    if (h->cpu_pct.has) {
        sc[1] = 4;
        add(&l, root, nroot, sc, 3, pct(h->cpu_pct.v));
    }
    if (h->temp_c.has) {
        sc[1] = 5;
        add(&l, root, nroot, sc, 3, deci((double)h->temp_c.v));
    }
    if (h->mem_used_pct.has) {
        sc[1] = 6;
        add(&l, root, nroot, sc, 3, pct(h->mem_used_pct.v));
    }
    if (h->disk_used_pct.has) {
        sc[1] = 7;
        add(&l, root, nroot, sc, 3, pct(h->disk_used_pct.v));
    }
    if (h->has_uptime_s) {
        sc[1] = 8;
        add(&l, root, nroot, sc, 3, gauge(h->uptime_s > UINT32_MAX ? UINT32_MAX : (uint32_t)h->uptime_s));
    }
    if (h->has_clock_synced) {
        sc[1] = 9;
        add(&l, root, nroot, sc, 3, integer(h->clock_synced ? 1 : 2));
    }
    sc[1] = 10;
    add(&l, root, nroot, sc, 3, gauge((uint32_t)np));
    /* Table des chaînes, colonne par colonne. */
    for (uint32_t col = 1; col <= 10; col++) {
        for (size_t i = 0; i < np; i++) {
            const st_mon_pipe *p = &pipes[i];
            uint32_t c[4] = {2, 1, col, (uint32_t)i + 1};
            switch (col) {
            case 1:
                add_str(&l, root, nroot, c, 4, p->id);
                break;
            case 2: {
                const char *st = p->suspended   ? "suspended"
                                 : p->unplugged ? "unplugged"
                                 : p->input_state ? p->input_state
                                                  : "none";
                add_str(&l, root, nroot, c, 4, st);
                break;
            }
            case 3:
                add(&l, root, nroot, c, 4, gauge(sat_u32((double)roundf(fmax0(p->in_bps)))));
                break;
            case 4:
                add(&l, root, nroot, c, 4, gauge((uint32_t)p->satellites));
                break;
            case 5:
                if (p->last_frame_age_s.has) {
                    float x = roundf(fmax0(p->last_frame_age_s.v) * 1000.0f);
                    if (x > 4294967296.0f) x = 4294967296.0f;
                    add(&l, root, nroot, c, 4, gauge(sat_u32((double)x)));
                }
                break;
            case 6:
                if (p->has_latency_ms) add(&l, root, nroot, c, 4, integer(p->latency_ms));
                break;
            case 7: {
                uint32_t k = 0;
                for (size_t j = 0; j < p->n_outputs; j++) {
                    const char *st = p->outputs[j].state;
                    k += strcmp(st, "connected") == 0 || strcmp(st, "listening") == 0 || strcmp(st, "writing") == 0;
                }
                add(&l, root, nroot, c, 4, gauge(k));
                break;
            }
            case 8:
                add(&l, root, nroot, c, 4, gauge((uint32_t)p->n_outputs));
                break;
            case 9:
                if (p->has_rx_health && p->rx_health.has_temperature)
                    add(&l, root, nroot, c, 4, deci(p->rx_health.temperature_c));
                break;
            default:
                if (p->has_rx_health) add_str(&l, root, nroot, c, 4, antenna_code(p->rx_health.antenna));
                break;
            }
        }
    }
    for (uint32_t col = 1; col <= 4; col++) {
        for (size_t i = 0; i < alerts->n; i++) {
            const st_mon_alert *a = &alerts->v[i];
            uint32_t c[4] = {3, 1, col, (uint32_t)i + 1};
            if (col == 1)
                add_str(&l, root, nroot, c, 4, a->key);
            else if (col == 2)
                add_str(&l, root, nroot, c, 4, a->level);
            else if (col == 3)
                add_str(&l, root, nroot, c, 4, a->message);
            else {
                int64_t t = a->since_ms / 1000;
                add(&l, root, nroot, c, 4, gauge(t < 0 ? 0 : t > UINT32_MAX ? UINT32_MAX : (uint32_t)t));
            }
        }
    }
    if (l.oom) {
        st_snmp_vbs_free(l.v, l.n);
        return false;
    }
    /* `sort_by` (stable) : les OID sont distincts, qsort suffit. */
    if (l.n > 1) qsort(l.v, l.n, sizeof *l.v, vb_cmp);
    *out = l.v;
    *nout = l.n;
    return true;
}

/* ---- Réponse ----------------------------------------------------------------------------- */
static const st_snmp_vb *get(const st_snmp_vb *objs, size_t n, const st_oid *o)
{
    for (size_t i = 0; i < n; i++)
        if (st_oid_cmp(objs[i].oid.a, objs[i].oid.n, o->a, o->n) == 0) return &objs[i];
    return nullptr;
}

static const st_snmp_vb *next(const st_snmp_vb *objs, size_t n, const uint32_t *a, size_t na)
{
    for (size_t i = 0; i < n; i++)
        if (st_oid_cmp(objs[i].oid.a, objs[i].oid.n, a, na) > 0) return &objs[i];
    return nullptr;
}

/* Liaison empruntée : OID et valeur pointent vers des données existantes (jamais libérées). */
static st_snmp_vb borrow(const uint32_t *a, size_t n, st_snmp_value v)
{
    return (st_snmp_vb){{(uint32_t *)a, n}, v};
}

static bool echo(const st_snmp_request *req, int64_t status, int64_t index, ge_ds *out)
{
    st_snmp_vb *e = malloc((req->n_oids + 1) * sizeof *e);
    if (!e) return false;
    for (size_t i = 0; i < req->n_oids; i++)
        e[i] = borrow(req->oids[i].a, req->oids[i].n, (st_snmp_value){.kind = ST_SV_NULL});
    bool r = response(req, status, index, e, req->n_oids, out);
    free(e);
    return r;
}

static bool too_big(const st_snmp_request *req, ge_ds *out) { return response(req, 1, 0, nullptr, 0, out); }

bool st_snmp_answer(const st_snmp_request *req, const st_snmp_vb *objs, size_t n, ge_ds *out)
{
    bool v1 = req->version == 0;
    if (req->pdu == ST_SNMP_SET) return echo(req, v1 ? 2 : 6, 1, out);
    if (req->pdu != ST_SNMP_GET && req->pdu != ST_SNMP_GETNEXT && !(req->pdu == ST_SNMP_GETBULK && !v1)) return false;
    size_t cap = req->pdu == ST_SNMP_GETBULK ? req->n_oids + ST_SNMP_MAX_BULK + 1 : req->n_oids + 1;
    st_snmp_vb *o = malloc(cap * sizeof *o);
    if (!o) return false;
    size_t no = 0;
    bool r = false;
    if (req->pdu == ST_SNMP_GET) {
        for (size_t i = 0; i < req->n_oids; i++) {
            const st_oid *x = &req->oids[i];
            const st_snmp_vb *g = get(objs, n, x);
            if (g) {
                o[no++] = borrow(x->a, x->n, g->v);
            } else if (v1) {
                r = echo(req, 2, (int64_t)i + 1, out);
                goto done;
            } else {
                bool known = false;
                for (size_t k = 0; k < n && !known; k++) {
                    const st_oid *ko = &objs[k].oid;
                    known = ko->n == x->n && st_oid_cmp(ko->a, ko->n - 1, x->a, x->n ? x->n - 1 : 0) == 0;
                }
                o[no++] = borrow(x->a, x->n,
                                 (st_snmp_value){.kind = known ? ST_SV_NO_SUCH_INSTANCE : ST_SV_NO_SUCH_OBJECT});
            }
        }
        r = response(req, 0, 0, o, no, out) || too_big(req, out);
    } else if (req->pdu == ST_SNMP_GETNEXT) {
        for (size_t i = 0; i < req->n_oids; i++) {
            const st_oid *x = &req->oids[i];
            const st_snmp_vb *g = next(objs, n, x->a, x->n);
            if (g) {
                o[no++] = *g;
            } else if (v1) {
                r = echo(req, 2, (int64_t)i + 1, out);
                goto done;
            } else {
                o[no++] = borrow(x->a, x->n, (st_snmp_value){.kind = ST_SV_END_OF_MIB_VIEW});
            }
        }
        r = response(req, 0, 0, o, no, out) || too_big(req, out);
    } else {
        int64_t len = (int64_t)req->n_oids;
        size_t nr = (size_t)(req->a < 0 ? 0 : req->a > len ? len : req->a);
        size_t reps = (size_t)(req->b < 0 ? 0 : req->b > ST_SNMP_MAX_BULK ? ST_SNMP_MAX_BULK : req->b);
        for (size_t i = 0; i < nr; i++) {
            const st_snmp_vb *g = next(objs, n, req->oids[i].a, req->oids[i].n);
            o[no++] = g ? *g
                        : borrow(req->oids[i].a, req->oids[i].n, (st_snmp_value){.kind = ST_SV_END_OF_MIB_VIEW});
        }
        size_t ncur = req->n_oids - nr;
        /* cur : OID courant de chaque répétition (emprunté à la requête puis aux objets). */
        st_oid *cur = malloc((ncur + 1) * sizeof *cur);
        if (!cur) goto done;
        for (size_t i = 0; i < ncur; i++) cur[i] = req->oids[nr + i];
        for (size_t rep = 0; rep < reps && ncur; rep++) {
            bool all_end = true, stop = false;
            for (size_t i = 0; i < ncur; i++) {
                if (no >= ST_SNMP_MAX_BULK) {
                    stop = true;
                    break;
                }
                const st_snmp_vb *g = next(objs, n, cur[i].a, cur[i].n);
                if (g) {
                    all_end = false;
                    cur[i] = g->oid;
                    o[no++] = *g;
                } else {
                    o[no++] = borrow(cur[i].a, cur[i].n, (st_snmp_value){.kind = ST_SV_END_OF_MIB_VIEW});
                }
            }
            if (stop || all_end) break;
        }
        free(cur);
        for (;;) {
            if (response(req, 0, 0, o, no, out)) {
                r = true;
                break;
            }
            if (no <= 1) {
                r = too_big(req, out);
                break;
            }
            no /= 2;
        }
    }
done:
    free(o);
    return r;
}

bool st_snmp_same(const uint8_t *a, size_t na, const uint8_t *b, size_t nb)
{
    if (na != nb) return false;
    uint8_t acc = 0;
    for (size_t i = 0; i < na; i++) acc |= (uint8_t)(a[i] ^ b[i]);
    return acc == 0;
}
