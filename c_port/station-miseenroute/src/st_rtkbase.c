/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rtkbase.rs : voir include/station/st_rtkbase.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_rtkbase.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>

#include "station/st_config.h"
#include "station/st_rxlogin.h"
#include "station/st_provenance.h"
#include "sm_util.h"
#include "../../station/src/st_util.h"

/* ---- Settings ------------------------------------------------------------------------------ */
static st_rtk_section *section_find(const st_rtk_settings *s, const char *p, size_t n)
{
    for (size_t i = 0; i < s->n; i++)
        if (strlen(s->s[i].name) == n && memcmp(s->s[i].name, p, n) == 0) return &s->s[i];
    return nullptr;
}

static int cmp_bytes(const char *a, const char *b)
{
    /* ordre de String (octets non signés) */
    return strcmp(a, b);
}

static st_rtk_section *section_add(st_rtk_settings *s, const char *p, size_t n)
{
    st_rtk_section *f = section_find(s, p, n);
    if (f) return f;
    if (s->n == s->cap) {
        size_t c = s->cap ? s->cap * 2 : 8;
        st_rtk_section *v = realloc(s->s, c * sizeof *v);
        if (!v) return nullptr;
        s->s = v;
        s->cap = c;
    }
    char *name = st_strndup(p, n);
    if (!name) return nullptr;
    size_t at = s->n;
    while (at > 0 && cmp_bytes(s->s[at - 1].name, name) > 0) at--;
    memmove(&s->s[at + 1], &s->s[at], (s->n - at) * sizeof *s->s);
    s->s[at] = (st_rtk_section){.name = name};
    s->n++;
    return &s->s[at];
}

static bool kv_set(st_rtk_section *sec, ge_sv k, ge_sv v)
{
    for (size_t i = 0; i < sec->n; i++)
        if (strlen(sec->kv[i].k) == k.n && memcmp(sec->kv[i].k, k.p, k.n) == 0) {
            char *nv = st_strndup(v.p, v.n);
            if (!nv) return false;
            free(sec->kv[i].v);
            sec->kv[i].v = nv;
            return true;
        }
    if (sec->n == sec->cap) {
        size_t c = sec->cap ? sec->cap * 2 : 8;
        st_rtk_kv *nv = realloc(sec->kv, c * sizeof *nv);
        if (!nv) return false;
        sec->kv = nv;
        sec->cap = c;
    }
    char *a = st_strndup(k.p, k.n), *b = st_strndup(v.p, v.n);
    if (!a || !b) {
        free(a);
        free(b);
        return false;
    }
    sec->kv[sec->n++] = (st_rtk_kv){a, b};
    return true;
}

bool st_rtk_parse_settings(st_rtk_settings *s, const char *text, size_t n)
{
    *s = (st_rtk_settings){0};
    char *cur = st_strdup("general");
    if (!cur) return false;
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    bool ok = true;
    while (ok && ge_lines_next(&it, &line)) {
        ge_sv l = ge_sv_trim(line);
        if (l.n == 0 || l.p[0] == '#' || l.p[0] == ';') continue;
        if (l.n >= 2 && l.p[0] == '[' && l.p[l.n - 1] == ']') {
            ge_sv nm = ge_sv_trim(ge_sv_of(l.p + 1, l.n - 2));
            char *c = st_strndup(nm.p, nm.n);
            if (!c) {
                ok = false;
                break;
            }
            free(cur);
            cur = c;
            continue;
        }
        const char *eq = memchr(l.p, '=', l.n);
        if (!eq) continue;
        ge_sv k = ge_sv_trim(ge_sv_of(l.p, (size_t)(eq - l.p)));
        ge_sv v = ge_sv_trim(ge_sv_of(eq + 1, l.n - (size_t)(eq - l.p) - 1));
        if (v.n >= 2 && ((v.p[0] == '\'' && v.p[v.n - 1] == '\'') || (v.p[0] == '"' && v.p[v.n - 1] == '"')))
            v = ge_sv_of(v.p + 1, v.n - 2);
        st_rtk_section *sec = section_add(s, cur, strlen(cur));
        ok = sec && kv_set(sec, k, v);
    }
    free(cur);
    if (!ok) st_rtk_settings_free(s);
    return ok;
}

void st_rtk_settings_free(st_rtk_settings *s)
{
    for (size_t i = 0; i < s->n; i++) {
        for (size_t j = 0; j < s->s[i].n; j++) {
            free(s->s[i].kv[j].k);
            if (s->s[i].kv[j].v) OPENSSL_cleanse(s->s[i].kv[j].v, strlen(s->s[i].kv[j].v));
            free(s->s[i].kv[j].v);
        }
        free(s->s[i].kv);
        free(s->s[i].name);
    }
    free(s->s);
    *s = (st_rtk_settings){0};
}

const char *st_rtk_get(const st_rtk_settings *s, const char *sec, const char *k)
{
    const st_rtk_section *x = section_find(s, sec, strlen(sec));
    if (!x) return nullptr;
    for (size_t i = 0; i < x->n; i++)
        if (strcmp(x->kv[i].k, k) == 0) return x->kv[i].v;
    return nullptr;
}

/* ---- Enabled ------------------------------------------------------------------------------- */
bool st_rtk_enabled_parse(st_rtk_enabled *e, const char *list, size_t n, ge_ds *err)
{
    *e = (st_rtk_enabled){0};
    size_t a = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && list[i] != ',') continue;
        ge_sv w0 = ge_sv_trim(ge_sv_of(list + a, i - a));
        a = i + 1;
        if (w0.n == 0) continue;
        char *w = st_strndup(w0.p, w0.n);
        if (!w) return false;
        for (char *p = w; *p; p++)
            if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
        bool ok = true;
        if (strncmp(w, "ntrip_", 6) == 0) {
            if (w0.n == 7 && w[6] >= 'a' && w[6] <= 'f')
                e->ntrip[w[6] - 'a'] = true;
            else
                ok = false;
        } else if (!strcmp(w, "local_caster") || !strcmp(w, "local_ntrip_caster"))
            e->local_caster = true;
        else if (!strcmp(w, "rtcm_server") || !strcmp(w, "rtcm_svr"))
            e->rtcm_server = true;
        else if (!strcmp(w, "file"))
            e->file = true;
        else
            ok = false;
        if (!ok) st_ds_printf(err, "service RTKBase inconnu : %s", w);
        free(w);
        if (!ok) return false;
    }
    return true;
}

/* ---- Import -------------------------------------------------------------------------------- */
static const char CHANNELS[6] = {'A', 'B', 'C', 'D', 'E', 'F'};

typedef struct {
    char *id, *label, *device, *format, *model, *firmware;
    uint32_t baud;
} rx_t;

typedef struct {
    char letter;
    char *host, *mount, *pwd, *source;
    uint16_t port;
} caster_t;

/* Liste de chaînes possédées. */
typedef struct {
    char **v;
    size_t n, cap;
    bool oom;
} strs_t;

static void strs_take(strs_t *l, char *s)
{
    if (!s) {
        l->oom = true;
        return;
    }
    if (l->n == l->cap) {
        size_t c = l->cap ? l->cap * 2 : 8;
        char **v = realloc(l->v, c * sizeof *v);
        if (!v) {
            free(s);
            l->oom = true;
            return;
        }
        l->v = v;
        l->cap = c;
    }
    l->v[l->n++] = s;
}

[[gnu::format(printf, 2, 3)]] static void strs_fmt(strs_t *l, const char *fmt, ...);
static void strs_fmt(strs_t *l, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap);
    char *s = n >= 0 ? malloc((size_t)n + 1) : nullptr;
    if (s) vsnprintf(s, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    va_end(ap);
    strs_take(l, s);
}

static void strs_free(strs_t *l)
{
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    *l = (strs_t){0};
}

/* Avertissements et leurs codes (st_rtk_code), toujours posés ensemble. */
typedef struct {
    strs_t txt;
    st_rtk_code *c;
    size_t n;
} avis_t;

static void coder(avis_t *a, const char *code, const char *nom, bool muet)
{
    st_rtk_code *v = realloc(a->c, (a->n + 1) * sizeof *v);
    char *nm = nom ? st_strdup(nom) : nullptr;
    if (v) a->c = v;
    if (!v || (nom && !nm)) {
        free(nm);
        a->txt.oom = true;
        return;
    }
    a->c[a->n++] = (st_rtk_code){code, nm, muet};
}

[[gnu::format(printf, 4, 5)]] static void avertir(avis_t *a, const char *code, const char *nom, const char *fmt, ...);
static void avertir(avis_t *a, const char *code, const char *nom, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap);
    char *s = n >= 0 ? malloc((size_t)n + 1) : nullptr;
    if (s) vsnprintf(s, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    va_end(ap);
    coder(a, code, nom, false);
    strs_take(&a->txt, s);
}

static void avis_free(avis_t *a)
{
    strs_free(&a->txt);
    for (size_t i = 0; i < a->n; i++) free(a->c[i].nom);
    free(a->c);
    *a = (avis_t){0};
}

static const char *get(const st_rtk_settings *s, const char *sec, const char *k)
{
    const char *v = st_rtk_get(s, sec, k);
    return v ? v : "";
}

static char *trim_dup(const char *s)
{
    ge_sv t = ge_sv_trim(ge_sv_cstr(s));
    return st_strndup(t.p, t.n);
}

static bool is_blank(const char *s) { return ge_sv_trim(ge_sv_cstr(s)).n == 0; }

static void lower_ascii(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
}

static char *lower_dup(const char *s)
{
    char *d = st_strdup(s);
    if (d) lower_ascii(d);
    return d;
}

static bool trimmed_lower_is(const char *f, const char *lit)
{
    ge_sv t = ge_sv_trim(ge_sv_cstr(f));
    return strlen(lit) == t.n && ge_sv_eq_ignore_ascii_case(t, ge_sv_cstr(lit));
}

static bool rtcm_format(const char *f)
{
    return trimmed_lower_is(f, "rtcm3") || trimmed_lower_is(f, "rtcm") || trimmed_lower_is(f, "rtcm3.3");
}

static const char *raw_format(const char *f)
{
    if (trimmed_lower_is(f, "ubx")) return "UBX u-blox";
    if (trimmed_lower_is(f, "sbf")) return "SBF Septentrio";
    return nullptr;
}

static const char *profile_hint(const char *model, const char *format)
{
    char *m = lower_dup(model), *f = lower_dup(format);
    const char *r;
    if (!m || !f)
        r = "";
    else if (strstr(m, "septentrio") || strstr(m, "mosaic") || !strcmp(f, "sbf"))
        r = "--print-profile septentrio_mosaic --port usb2, puis --device <identité>=/dev/serial/by-id/…-if04 (second port USB)";
    else if (strstr(m, "x20p") || strstr(m, "blox") || strstr(m, "f9p") || !strcmp(f, "ubx"))
        r = "--print-profile ublox_x20p --port usb";
    else if (strstr(m, "um98") || strstr(m, "unicore") || !strcmp(f, "unicore"))
        r = "--print-profile unicore_um980 (ou unicore_um982)";
    else
        r = "--print-profile ublox_x20p | unicore_um980 | septentrio_mosaic";
    free(m);
    free(f);
    return r;
}

static bool parse_u32_trim(const char *s, size_t n, uint32_t *out)
{
    uint64_t v;
    ge_sv t = ge_sv_trim(ge_sv_of(s, n));
    if (!ge_parse_uint(t, UINT32_MAX, &v)) return false;
    *out = (uint32_t)v;
    return true;
}

static bool firmware_at_least(const char *v, uint32_t major, uint32_t minor)
{
    ge_sv t = ge_sv_trim(ge_sv_cstr(v));
    uint32_t x[2];
    bool ok[2] = {false, false};
    size_t a = 0, k = 0;
    for (size_t i = 0; i <= t.n && k < 2; i++) {
        if (i < t.n && t.p[i] != '.') continue;
        ok[k] = parse_u32_trim(t.p + a, i - a, &x[k]);
        k++;
        a = i + 1;
    }
    if (!ok[0] || !ok[1]) return false;
    return x[0] > major || (x[0] == major && x[1] >= minor);
}

static bool is_alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static char *slug(const char *s)
{
    ge_sv t = ge_sv_trim(ge_sv_cstr(s));
    ge_ds o = {0};
    ge_ds_cat(&o, "");
    for (size_t i = 0; i < t.n; i++) {
        char c = t.p[i];
        /* les octets non ASCII (suite UTF-8) ne sont ni alphanumériques ASCII ni séparateurs */
        if (is_alnum(c))
            ge_ds_ch(&o, (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c);
        else if ((c == '-' || c == '_' || c == ' ' || c == '.') && !(o.len && o.s[o.len - 1] == '-'))
            ge_ds_ch(&o, '-');
    }
    size_t a = 0, b = o.len;
    while (a < b && o.s[a] == '-') a++;
    while (b > a && o.s[b - 1] == '-') b--;
    char *r = st_strndup(o.s ? o.s + a : "", b - a);
    ge_ds_free(&o);
    return r;
}

/* `esc` : \ et " échappés, ajouté à d. */
static void esc(ge_ds *d, const char *s)
{
    for (; *s; s++) {
        if (*s == '\\' || *s == '"') ge_ds_ch(d, '\\');
        ge_ds_ch(d, *s);
    }
}

static const char *dev_of(const st_rtk_options *o, const char *id)
{
    for (size_t i = 0; i < o->n_devices; i++)
        if (!strcmp(o->devices[i].id, id)) return o->devices[i].path;
    return nullptr;
}

static bool ready_has(const st_rtk_options *o, const char *id)
{
    for (size_t i = 0; i < o->n_rtcm_ready; i++)
        if (!strcmp(o->rtcm_ready[i], id)) return true;
    return false;
}

static void rx_free(rx_t *r)
{
    free(r->id);
    free(r->label);
    free(r->device);
    free(r->format);
    free(r->model);
    free(r->firmware);
}

static void caster_free(caster_t *c)
{
    free(c->host);
    free(c->mount);
    if (c->pwd) OPENSSL_cleanse(c->pwd, strlen(c->pwd));
    free(c->pwd);
    free(c->source);
}

static bool parse_u16_raw(const char *s, uint16_t *out)
{
    uint64_t v;
    if (!ge_parse_uint(ge_sv_cstr(s), UINT16_MAX, &v)) return false;
    *out = (uint16_t)v;
    return true;
}

static bool secret_push(st_rtk_import *imp, const char *name, const char *content)
{
    st_rtk_secret *v = realloc(imp->secrets, (imp->n_secrets + 1) * sizeof *v);
    if (!v) return false;
    imp->secrets = v;
    char *a = st_strdup(name), *b = st_strdup(content);
    if (!a || !b) {
        free(a);
        free(b);
        return false;
    }
    imp->secrets[imp->n_secrets++] = (st_rtk_secret){a, b};
    return true;
}

void st_rtk_import_free(st_rtk_import *imp)
{
    ge_ds_free(&imp->toml);
    for (size_t i = 0; i < imp->n_secrets; i++) {
        free(imp->secrets[i].name);
        if (imp->secrets[i].content) OPENSSL_cleanse(imp->secrets[i].content, strlen(imp->secrets[i].content));
        free(imp->secrets[i].content);
    }
    free(imp->secrets);
    for (size_t i = 0; i < imp->n_warnings; i++) free(imp->warnings[i]);
    free(imp->warnings);
    for (size_t i = 0; i < imp->n_codes; i++) free(imp->codes[i].nom);
    free(imp->codes);
    for (size_t i = 0; i < imp->n_blocking; i++) free(imp->blocking[i]);
    free(imp->blocking);
    *imp = (st_rtk_import){0};
}

bool st_rtk_import_run(const st_rtk_settings *s, const st_rtk_options *o, st_rtk_import *imp, ge_ds *err)
{
    *imp = (st_rtk_import){0};
    avis_t warn = {0};
    strs_t block = {0}, ids = {0};
    rx_t *rxs = calloc(s->n + 1, sizeof *rxs);
    caster_t cs[6] = {0};
    size_t nrx = 0, ncs = 0;
    bool ok = false, oom = !rxs;
    ge_ds t = {0};
    if (oom) goto out;

    size_t nstreams = 0;
    for (size_t i = 0; i < s->n; i++)
        if (!strncmp(s->s[i].name, "receiver_stream_", 16)) nstreams++;
    bool multi = nstreams > 0;

    /* Récepteurs : le principal, puis les flux du fork. */
    const char *com = get(s, "main", "com_port");
    ge_sv ct = ge_sv_trim(ge_sv_cstr(com));
    char *main_dev = nullptr;
    const char *md = dev_of(o, "main");
    if (md)
        main_dev = st_strdup(md);
    else if (ct.n == 0)
        main_dev = nullptr;
    else if (ge_sv_starts_with(ct, "/dev/"))
        main_dev = st_strndup(ct.p, ct.n);
    else {
        ge_ds x = {0};
        ge_ds_cat(&x, "/dev/");
        ge_ds_sv(&x, ct);
        main_dev = st_ds_take(&x);
    }
    if (main_dev) {
        rx_t *r = &rxs[nrx++];
        r->id = st_strdup("main");
        char *rv = trim_dup(get(s, "main", "receiver"));
        r->label = rv && *rv && strcmp(rv, "unknown") ? st_strdup(rv) : st_strdup("principal");
        r->device = main_dev;
        const char *cps = get(s, "main", "com_port_settings");
        const char *colon = strchr(cps, ':');
        if (!parse_u32_trim(cps, colon ? (size_t)(colon - cps) : strlen(cps), &r->baud)) {
            r->baud = 115200;
            coder(&warn, "vitesse", r->label, true);
        }
        r->format = st_strdup(get(s, "main", "receiver_format"));
        r->model = rv;
        r->firmware = trim_dup(get(s, "main", "receiver_firmware"));
    } else if (!multi) {
        ge_ds_cat(err, "settings.conf : com_port vide (aucun récepteur configuré dans RTKBase)");
        goto out;
    } else {
        avertir(&warn, "nr_recepteur", "principal", "récepteur principal sans port (com_port vide) : non repris");
    }
    for (size_t i = 0; i < s->n; i++) {
        const char *sec = s->s[i].name;
        if (strncmp(sec, "receiver_stream_", 16) != 0) continue;
        const char *id = sec + 16;
        ge_ds kn = {0};
        st_ds_printf(&kn, "stream_%s_label", id);
        const char *lab0 = get(s, sec, kn.s ? kn.s : "");
        const char *label = is_blank(lab0) ? id : lab0;
        kn.len = 0;
        st_ds_printf(&kn, "stream_%s_device", id);
        const char *dv = dev_of(o, id);
        if (!dv) {
            const char *d2 = get(s, sec, kn.s ? kn.s : "");
            if (!is_blank(d2)) dv = d2;
        }
        if (!dv) {
            avertir(&warn, "nr_recepteur", label, "récepteur « %s » sans périphérique : non repris", label);
            ge_ds_free(&kn);
            continue;
        }
        rx_t *r = &rxs[nrx++];
        r->id = st_strdup(id);
        r->label = trim_dup(label);
        r->device = st_strdup(dv);
        kn.len = 0;
        st_ds_printf(&kn, "stream_%s_baudrate", id);
        const char *bd = get(s, sec, kn.s ? kn.s : "");
        if (!parse_u32_trim(bd, strlen(bd), &r->baud)) {
            r->baud = 115200;
            coder(&warn, "vitesse", r->label, true);
        }
        kn.len = 0;
        st_ds_printf(&kn, "stream_%s_format", id);
        r->format = st_strdup(get(s, sec, kn.s ? kn.s : ""));
        r->model = trim_dup(label);
        r->firmware = st_strdup("");
        ge_ds_free(&kn);
    }
    for (size_t i = 0; i < nrx; i++) {
        rx_t *r = &rxs[i];
        if (!r->id || !r->label || !r->device || !r->format || !r->model || !r->firmware) {
            oom = true;
            goto out;
        }
        if (strncmp(r->device, "/dev/serial/by-id/", 18) && strncmp(r->device, "/dev/serial/by-path/", 20))
            avertir(&warn, "port", r->label,
                     "récepteur « %s » désigné par %s : ce nom peut changer après un redémarrage USB ; préférer "
                     "/dev/serial/by-id/… (l'installateur le cherche)",
                     r->label, r->device);
    }

    /* Position et antenne du récepteur principal. */
    double pos[4];
    size_t npos = 0;
    {
        ge_ws_iter it = ge_ws(ge_sv_cstr(get(s, "main", "position")));
        ge_sv tok;
        while (ge_ws_next(&it, &tok)) {
            double v;
            if (!ge_parse_f64(tok, &v)) continue;
            if (npos < 4) pos[npos] = v;
            npos++;
        }
    }
    bool llh = npos == 3 && pos[0] >= -90.0 && pos[0] <= 90.0 && pos[1] >= -180.0 && pos[1] <= 180.0 &&
               !(pos[0] == 0.0 && pos[1] == 0.0);
    if (!llh)
        avertir(&warn, "position_absente", nullptr,
                "position de la base absente ou illisible dans settings.conf : la 1005 du récepteur passera telle "
                "quelle");
    char *antenna = trim_dup(get(s, "main", "antenna_info"));
    if (!antenna) {
        oom = true;
        goto out;
    }

    /* Sorties NTRIP. */
    for (size_t i = 0; i < 6; i++) {
        char L = CHANNELS[i], l = (char)(L - 'A' + 'a');
        char sec[16], k[48];
        snprintf(sec, sizeof sec, "ntrip_%c", L);
        if (!section_find(s, sec, strlen(sec))) continue;
        caster_t c = {.letter = L};
        snprintf(k, sizeof k, "svr_addr_%c", l);
        c.host = trim_dup(get(s, sec, k));
        snprintf(k, sizeof k, "svr_port_%c", l);
        bool port_lu = parse_u16_raw(get(s, sec, k), &c.port);
        if (!port_lu) c.port = 2101;
        snprintf(k, sizeof k, "mnt_name_%c", l);
        c.mount = trim_dup(get(s, sec, k));
        snprintf(k, sizeof k, "svr_pwd_%c", l);
        c.pwd = st_strdup(get(s, sec, k));
        snprintf(k, sizeof k, "ntrip_%c_source", l);
        c.source = trim_dup(get(s, sec, k));
        if (c.source && !*c.source) {
            free(c.source);
            c.source = st_strdup("main");
        }
        if (!c.host || !c.mount || !c.pwd || !c.source) {
            caster_free(&c);
            oom = true;
            free(antenna);
            goto out;
        }
        bool configured = *c.host && *c.mount && strcmp(c.mount, "Your_mount_name") && *c.pwd;
        bool skip = false;
        if (o->has_enabled && !o->enabled.ntrip[i])
            skip = true;
        else if (o->has_enabled && !configured) {
            avertir(&warn, "nr_caster", *c.host ? c.host : sec,
                     "caster NTRIP %c en service dans RTKBase mais incomplet dans settings.conf : non repris", L);
            skip = true;
        } else if (!configured)
            skip = true;
        if (!skip) {
            snprintf(k, sizeof k, "ntrip_%c_receiver_options", l);
            if (!is_blank(get(s, sec, k)))
                avertir(&warn, "nr_options", c.host,
                         "sortie %c : options de récepteur de str2str non reprises (la station relaie le RTCM du "
                         "récepteur tel quel)",
                         L);
            bool known = false;
            for (size_t j = 0; j < nrx; j++) known |= !strcmp(rxs[j].id, c.source);
            if (!known) {
                avertir(&warn, "nr_caster", c.host, "sortie %c (%s) : récepteur « %s » inconnu ou non repris : sortie non reprise", L,
                         c.mount, c.source);
                skip = true;
            }
        }
        if (skip) {
            caster_free(&c);
        } else {
            if (!port_lu) coder(&warn, "caster_port", c.host, true);
            for (size_t j = 0; j < ncs; j++)
                if (cs[j].port == c.port && !strcmp(cs[j].mount, c.mount) &&
                    ge_sv_eq_ignore_ascii_case(ge_sv_cstr(cs[j].host), ge_sv_cstr(c.host))) {
                    snprintf(k, sizeof k, "ntrip_%c", l);
                    coder(&warn, "doublon", k, true);
                    break;
                }
            cs[ncs++] = c;
        }
    }
    if (!ncs)
        avertir(&warn, "", nullptr,
                "aucun caster repris : la station démarrera sans sortie (à compléter dans station.toml ou "
                "l'interface)");
    for (size_t i = 0; i < ncs; i++)
        for (size_t j = i + 1; j < ncs; j++) {
            if (strcmp(cs[i].source, cs[j].source) || !multi) continue;
            const char *lab = "";
            for (size_t q = 0; q < nrx; q++)
                if (!strcmp(rxs[q].id, cs[i].source)) {
                    lab = rxs[q].label;
                    break;
                }
            avertir(&warn, "", nullptr,
                     "DOUBLON : les sorties %c (%s) et %c (%s) publient le même récepteur « %s » : deux points de "
                     "montage aux mêmes observations",
                     cs[i].letter, cs[i].mount, cs[j].letter, cs[j].mount, lab);
        }

    /* Récepteurs repris. */
    bool all_ready = ready_has(o, "all");
    size_t *kept = calloc(nrx + 1, sizeof *kept), nk = 0;
    if (!kept) {
        oom = true;
        free(antenna);
        goto out;
    }
    for (size_t i = 0; i < nrx; i++) {
        rx_t *r = &rxs[i];
        size_t n = 0;
        for (size_t j = 0; j < ncs; j++) n += !strcmp(cs[j].source, r->id);
        const char *raw = raw_format(r->format);
        bool rr = ready_has(o, r->id);
        if (raw && !rr)
            avertir(&warn, "", nullptr,
                     "le récepteur « %s » envoie des données brutes %s : la station les convertit elle-même en "
                     "RTCM 3 (MSM7 et éphémérides), comme str2str ; rien à changer au récepteur",
                     r->label, raw);
        bool ready = rtcm_format(r->format) || raw || rr || all_ready;
        if (ready && !rtcm_format(r->format) && !raw && !rr) {
            char *ft = trim_dup(r->format);
            coder(&warn, "format_rx", ft && *ft ? ft : "?", true);
            free(ft);
        }
        if (!ready) {
            ge_sv ft = ge_sv_trim(ge_sv_cstr(r->format));
            char *what = ft.n ? st_strndup(ft.p, ft.n) : st_strdup("format inconnu");
            if (n > 0 || !multi) {
                ge_ds h = {0};
                const char *ph = profile_hint(r->model, r->format);
                sm_replace(&h, ph, strlen(ph), "<identité>", strlen("<identité>"), r->id);
                strs_fmt(&block,
                         "le récepteur « %s » envoie du « %s » converti en RTCM par str2str ; %s "
                         "lit du RTCM 3 : passer d'abord le récepteur en sortie RTCM 3 (rtkc-station %s), puis "
                         "relancer l'import avec --rtcm-ready %s",
                         r->label, what ? what : "", st_prov_texte("Station de RTK Community", "RTKC Station"), h.s ? h.s : "", r->id);
                ge_ds_free(&h);
                free(what);
            } else {
                avertir(&warn, "nr_recepteur", r->label, "récepteur « %s » en « %s », sans sortie : non repris", r->label, what ? what : "");
                free(what);
                continue;
            }
        } else if (n == 0 && multi) {
            avertir(&warn, "", nullptr, "récepteur « %s » sans sortie active : lu pour le contrôle croisé seulement", r->label);
        }
        if (!o->master && n > ST_MAX_STATION_OUTPUTS)
            strs_fmt(&block,
                     st_prov_unique() ? "le récepteur « %s » alimente %zu casters : le mode simple en accepte %u ; mode pro"
                                      : "le récepteur « %s » alimente %zu casters : l'édition Station en accepte %u ; Station Master",
                     r->label, n, ST_MAX_STATION_OUTPUTS);
        kept[nk++] = i;
    }
    /* Septentrio en firmware ≥ 4.15. */
    for (size_t q = 0; q < nk; q++) {
        rx_t *r = &rxs[kept[q]];
        char *m = lower_dup(r->model);
        bool sep = m && (strstr(m, "septentrio") || strstr(m, "mosaic"));
        free(m);
        if (!sep && !trimmed_lower_is(r->format, "sbf")) continue;
        st_rxlogin lg;
        if (o->receiver_cfg && st_rxlogin_from_command_file(&lg, o->receiver_cfg, o->receiver_cfg_n)) {
            ge_ds ft = {0};
            st_rxlogin_file_text(&lg, &ft);
            if (!secret_push(imp, ST_RXLOGIN_FILE, ft.s ? ft.s : "")) oom = true;
            if (ft.s) OPENSSL_cleanse(ft.s, ft.len);
            ge_ds_free(&ft);
            st_rxlogin_free(&lg);
            avertir(&warn, "", nullptr,
                     "utilisateur du récepteur « %s » repris du réglage de RTKBase (receiver_cfg) dans secrets/%s : "
                     "la station se connecte avec avant ses commandes (profil, firmware) ; la lecture du SBF n'en "
                     "a pas besoin",
                     r->label, ST_RXLOGIN_FILE);
        } else if (firmware_at_least(r->firmware, 4, 15)) {
            ge_sv fw = ge_sv_trim(ge_sv_cstr(r->firmware));
            avertir(&warn, "nr_sept", nullptr,
                     "le récepteur « %s » (firmware %.*s) refuse ses commandes sans utilisateur : aucun trouvé dans "
                     "le réglage de RTKBase ; l'enregistrer avec --septentrio-login avant d'envoyer un profil ou un "
                     "firmware (la lecture du SBF n'en a pas besoin)",
                     r->label, (int)fw.n, fw.p);
        }
        break;
    }
    st_rtk_enabled e = o->has_enabled ? o->enabled : (st_rtk_enabled){0};
    if (e.file)
        avertir(&warn, "", nullptr,
                "enregistrement de RTKBase repris en fichiers RTCM horaires (/var/lib/rtkc-station/rtcm, 30 jours) ; "
                "le RINEX natif s'ajoute dans Réglages (« Ajouter un enregistrement »)");
    bool group = nk > 1;
    if (group)
        avertir(&warn, "meme_antenne", nullptr,
                "toutes les chaînes reprennent la position et l'antenne du récepteur principal, comme le fork de "
                "RTKBase : juste seulement si les récepteurs partagent une antenne (séparateur) ; elles forment un "
                "groupe d'antenne, que la station contrôle (récepteur lu deux fois, bande affaiblie)");

    /* Écriture. */
    const char *mount_name = ncs ? cs[0].mount : "base";
    for (size_t j = 0; j < ncs; j++)
        if (!strcmp(cs[j].source, "main")) {
            mount_name = cs[j].mount;
            break;
        }
    st_ds_printf(&t, "# %s — repris de RTKBase (settings.conf).\n", st_prov_texte("Station de RTK Community", "RTKC Station"));
    ge_ds_cat(&t, "# Vérifier : rtkc-station --check\n");
    ge_ds_cat(&t, "version = 1\n\n");
    ge_ds_cat(&t, "[station]\nname = \"");
    esc(&t, mount_name);
    ge_ds_cat(&t, "\"\n\n");
    for (size_t q = 0; q < nk; q++) {
        rx_t *r = &rxs[kept[q]];
        char *id;
        if (!multi)
            id = st_strdup("base");
        else {
            if (!strcmp(r->id, "main")) {
                id = slug(r->model);
                if (id && !*id) {
                    free(id);
                    id = st_strdup("principal");
                }
            } else {
                id = slug(r->label);
                if (id && !*id) {
                    free(id);
                    id = slug(r->id);
                }
            }
            bool dup = false;
            for (size_t j = 0; id && j < ids.n; j++) dup |= !strcmp(ids.v[j], id);
            if (dup) {
                char *sr = slug(r->id);
                ge_ds x = {0};
                st_ds_printf(&x, "%s-%s", id, sr ? sr : "");
                free(sr);
                free(id);
                id = st_ds_take(&x);
            }
        }
        if (!id) {
            oom = true;
            break;
        }
        st_ds_printf(&t, "[[pipeline]]\nid = \"%s\"\n\n", id);
        strs_take(&ids, id);
        ge_ds_cat(&t, "[[pipeline.input]]\nkind = \"serial\"\ndevice = \"");
        esc(&t, r->device);
        st_ds_printf(&t, "\"\nbaud = %u\n\n", r->baud);
        ge_ds_cat(&t, "[pipeline.station]\nstation_id = 0\n");
        if (llh) {
            ge_ds_cat(&t, "llh = [");
            ge_ds_fixed(&t, pos[0], 0, 9);
            ge_ds_cat(&t, ", ");
            ge_ds_fixed(&t, pos[1], 0, 9);
            ge_ds_cat(&t, ", ");
            ge_ds_fixed(&t, pos[2], 0, 4);
            ge_ds_cat(&t, "]\n");
        }
        if (*antenna) {
            ge_ds_cat(&t, "antenna = \"");
            esc(&t, antenna);
            ge_ds_cat(&t, "\"\n");
        }
        if (*r->model && strcmp(r->model, "unknown")) {
            ge_ds_cat(&t, "receiver = \"");
            esc(&t, r->model);
            ge_ds_cat(&t, "\"\n");
        }
        if (*r->firmware) {
            ge_ds_cat(&t, "firmware = \"");
            esc(&t, r->firmware);
            ge_ds_cat(&t, "\"\n");
        }
        if (group) {
            ge_ds_cat(&t, "antenna_group = \"");
            esc(&t, mount_name);
            ge_ds_cat(&t, "\"\n");
        }
        bool with_1230 = false;
        for (size_t j = 0; j < ncs && !with_1230; j++) {
            if (strcmp(cs[j].source, r->id)) continue;
            char sec[16], k[24];
            snprintf(sec, sizeof sec, "ntrip_%c", cs[j].letter);
            snprintf(k, sizeof k, "rtcm_msg_%c", (char)(cs[j].letter - 'A' + 'a'));
            const char *ml = get(s, sec, k);
            size_t a = 0, n = strlen(ml);
            for (size_t i = 0; i <= n && !with_1230; i++) {
                if (i < n && ml[i] != ',') continue;
                ge_sv m = ge_sv_trim(ge_sv_of(ml + a, i - a));
                with_1230 = ge_sv_starts_with(m, "1230");
                a = i + 1;
            }
        }
        if (with_1230) {
            ge_ds_cat(&t, "glonass_biases = \"aligned\"\n");
            avertir(&warn, "", nullptr,
                     "« %s » : la 1230 (biais GLONASS « alignés, nuls ») reste émise comme RTKBase le faisait ; à "
                     "retirer (glonass_biases) si des rovers d'une autre marque perdent GLONASS",
                     r->label);
        }
        ge_ds_ch(&t, '\n');
        for (size_t j = 0; j < ncs; j++) {
            caster_t *c = &cs[j];
            if (strcmp(c->source, r->id)) continue;
            char file[16];
            snprintf(file, sizeof file, "ntrip_%c", (char)(c->letter - 'A' + 'a'));
            ge_ds nm = {0};
            st_ds_printf(&nm, "%c %s", c->letter, c->host);
            ge_ds_cat(&t, "[[pipeline.output]]\nkind = \"ntrip\"\nname = \"");
            esc(&t, nm.s ? nm.s : "");
            ge_ds_free(&nm);
            ge_ds_cat(&t, "\"\nhost = \"");
            esc(&t, c->host);
            st_ds_printf(&t, "\"\nport = %u\nmountpoint = \"", (unsigned)c->port);
            esc(&t, c->mount);
            st_ds_printf(&t,
                         "\"\n# NTRIP 1, comme str2str dans RTKBase.\nversion = 1\npassword_file = \"secrets/%s\"\n\n",
                         file);
            if (!secret_push(imp, file, c->pwd)) oom = true;
        }
        if (!strcmp(r->id, "main") && e.local_caster) {
            uint16_t port;
            if (!parse_u16_raw(get(s, "local_ntrip_caster", "local_ntripc_port"), &port)) port = 2101;
            const char *mnt0 = get(s, "local_ntrip_caster", "local_ntripc_mnt_name");
            char *mnt = (is_blank(mnt0) || !strcmp(mnt0, "Your_mount_name")) ? st_strdup("LOCAL") : trim_dup(mnt0);
            const char *user = get(s, "local_ntrip_caster", "local_ntripc_user");
            const char *pwd = get(s, "local_ntrip_caster", "local_ntripc_pwd");
            st_ds_printf(&t,
                         "[[pipeline.output]]\n# Caster NTRIP local de RTKBase, repris.\nkind = \"ntrip_caster\"\n"
                         "listen = \"0.0.0.0:%u\"\nmountpoint = \"",
                         (unsigned)port);
            esc(&t, mnt ? mnt : "");
            ge_ds_cat(&t, "\"\n");
            free(mnt);
            if (!is_blank(user) && *pwd) {
                char *ut = trim_dup(user);
                ge_ds_cat(&t, "user = \"");
                esc(&t, ut ? ut : "");
                ge_ds_cat(&t, "\"\npassword_file = \"secrets/local-caster\"\n");
                free(ut);
                if (!secret_push(imp, "local-caster", pwd)) oom = true;
            }
            ge_ds_ch(&t, '\n');
        }
        if (!strcmp(r->id, "main") && e.rtcm_server) {
            uint16_t port;
            if (!parse_u16_raw(get(s, "rtcm_svr", "rtcm_svr_port"), &port)) port = 5016;
            st_ds_printf(&t, "[[pipeline.output]]\nkind = \"tcp_server\"\nlisten = \"0.0.0.0:%u\"\n\n", (unsigned)port);
        }
        if (!strcmp(r->id, "main") && e.file)
            ge_ds_cat(&t, "[[pipeline.output]]\nkind = \"file\"\ndir = \"/var/lib/rtkc-station/rtcm\"\nkeep_days = "
                          "30\n\n");
    }
    free(kept);
    free(antenna);
    if (!oom && nk == 0) {
        ge_ds_cat(err, "aucun récepteur à reprendre");
        goto out;
    }
    if (oom || warn.txt.oom || block.oom || ids.oom || t.oom) {
        oom = true;
        goto out;
    }
    imp->toml = t;
    t = (ge_ds){0};
    imp->warnings = warn.txt.v;
    imp->n_warnings = warn.txt.n;
    imp->codes = warn.c;
    imp->n_codes = warn.n;
    warn = (avis_t){0};
    imp->blocking = block.v;
    imp->n_blocking = block.n;
    block = (strs_t){0};
    ok = true;
out:
    if (oom) ge_ds_cat(err, "mémoire épuisée");
    if (!ok) {
        st_rtk_import_free(imp);
    }
    ge_ds_free(&t);
    avis_free(&warn);
    strs_free(&block);
    strs_free(&ids);
    for (size_t i = 0; i < nrx; i++) rx_free(&rxs[i]);
    free(rxs);
    for (size_t i = 0; i < ncs; i++) caster_free(&cs[i]);
    return ok;
}
