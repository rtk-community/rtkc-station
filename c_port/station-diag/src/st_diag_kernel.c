/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag/kernel.rs : classement des lignes du noyau, lecture de
 * `journalctl -o json` et de `dmesg -x --time-format iso`, résumé et lignes utiles. */
#define _POSIX_C_SOURCE 200809L
#include "sd_diag_int.h"

#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_redact.h"
#include "sd_util.h"
#include "../../station/src/st_util.h"

static const char *const LABEL[] = {
    "appareil USB retiré",
    "appareil USB branché",
    "appareil USB remis à zéro",
    "appareil USB non reconnu (erreur d'énumération)",
    "surintensité sur un port USB",
    "disque USB : pilote UAS en difficulté",
    "erreur de lecture ou d'écriture d'un disque",
    "erreur du système de fichiers ext4",
    "système de fichiers passé en lecture seule",
    "carte SD ou eMMC : erreur ou délai dépassé",
    "sous-tension détectée",
    "tension revenue à la normale",
    "température critique ou bridage thermique",
    "mémoire épuisée : processus tué",
    "port série USB créé ou retiré",
    "autre erreur du noyau",
};
static const char *const NAME[] = {
    "usb_disconnect", "usb_new",      "usb_reset",  "usb_enum_error", "usb_overcurrent", "uas",
    "disk_io",        "ext4",         "read_only",  "mmc",            "undervoltage",    "voltage_ok",
    "thermal",        "oom",          "serial",     "other_error",
};

const char *st_kcat_label(st_kcat c) { return c >= 0 && c <= ST_KC_OTHER_ERROR ? LABEL[c] : ""; }
const char *st_kcat_name(st_kcat c) { return c >= 0 && c <= ST_KC_OTHER_ERROR ? NAME[c] : ""; }

const char *st_kcat_level(st_kcat c)
{
    switch (c) {
    case ST_KC_READ_ONLY:
    case ST_KC_EXT4:
    case ST_KC_DISK_IO:
    case ST_KC_OOM:
    case ST_KC_UNDERVOLTAGE:
        return "critical";
    case ST_KC_USB_ENUM_ERROR:
    case ST_KC_USB_OVERCURRENT:
    case ST_KC_UAS:
    case ST_KC_MMC:
    case ST_KC_THERMAL:
    case ST_KC_USB_RESET:
    case ST_KC_OTHER_ERROR:
        return "warning";
    default:
        return "info";
    }
}

void st_klines_free(st_kline *v, size_t n)
{
    for (size_t k = 0; k < n; k++) free(v[k].text);
    free(v);
}

bool st_klines_clone(const st_kline *v, size_t n, st_kline **out)
{
    *out = nullptr;
    if (!n) return true;
    st_kline *c = calloc(n, sizeof *c);
    if (!c) return false;
    for (size_t k = 0; k < n; k++) {
        c[k] = v[k];
        c[k].text = malloc(v[k].text_n + 1);
        if (!c[k].text) {
            st_klines_free(c, k);
            return false;
        }
        memcpy(c[k].text, v[k].text, v[k].text_n);
        c[k].text[v[k].text_n] = 0;
    }
    *out = c;
    return true;
}

/* ---- classify ---------------------------------------------------------------------------- */
typedef struct {
    const char *p;
    size_t n;
} lw;

static bool has(lw l, const char *s)
{
    size_t m = strlen(s);
    if (m > l.n) return false;
    for (size_t i = 0; i + m <= l.n; i++)
        if (!memcmp(l.p + i, s, m)) return true;
    return false;
}

static bool starts(lw l, const char *s)
{
    size_t m = strlen(s);
    return m <= l.n && !memcmp(l.p, s, m);
}

st_kcat st_kclassify(const char *text, size_t n, bool has_prio, uint8_t prio)
{
    char *b = malloc(n + 1);
    if (!b) return ST_KC_NONE;
    for (size_t i = 0; i < n; i++) b[i] = (text[i] >= 'A' && text[i] <= 'Z') ? (char)(text[i] + 32) : text[i];
    lw l = {b, n};
    st_kcat r = ST_KC_NONE;
    if (has(l, "remounting filesystem read-only") || (has(l, "remount-ro") && has(l, "error")))
        r = ST_KC_READ_ONLY;
    else if (has(l, "ext4-fs error") || (has(l, "ext4-fs (") && has(l, "error")))
        r = ST_KC_EXT4;
    else if (has(l, "undervoltage detected") || has(l, "under-voltage detected"))
        r = ST_KC_UNDERVOLTAGE;
    else if (has(l, "voltage normalised") || has(l, "voltage normalized"))
        r = ST_KC_VOLTAGE_OK;
    else if (has(l, "over-current") || has(l, "overcurrent"))
        r = ST_KC_USB_OVERCURRENT;
    else if (has(l, "uas_eh_abort_handler") || has(l, "uas_eh_device_reset_handler") ||
             has(l, "uas_eh_bus_reset_handler") ||
             ((has(l, " uas") || starts(l, "uas")) && (has(l, "tag#") || has(l, "abort") || has(l, "reset"))))
        r = ST_KC_UAS;
    else if (has(l, "i/o error") || has(l, "critical medium error") || has(l, "blk_update_request"))
        r = ST_KC_DISK_IO;
    else if (starts(l, "mmc") && (has(l, "timeout") || has(l, "error") || has(l, "timed out")))
        r = ST_KC_MMC;
    else if (has(l, "usb disconnect"))
        r = ST_KC_USB_DISCONNECT;
    else if (has(l, "device descriptor read") || has(l, "device not accepting address") ||
             has(l, "unable to enumerate usb device") || has(l, "cannot enable. maybe the usb cable is bad") ||
             has(l, "error -71") || (has(l, "error -110") && has(l, "usb")))
        r = ST_KC_USB_ENUM_ERROR;
    else if (has(l, "reset") && has(l, "usb device number"))
        r = ST_KC_USB_RESET;
    else if (has(l, "new ") && has(l, "usb device number"))
        r = ST_KC_USB_NEW;
    else if (has(l, "out of memory") || has(l, "oom-kill") || has(l, "oom_reaper"))
        r = ST_KC_OOM;
    else if (has(l, "critical temperature") || (has(l, "thermal") && (has(l, "critical") || has(l, "throttl"))) ||
             has(l, "cpu clock throttled"))
        r = ST_KC_THERMAL;
    else if ((has(l, "ttyusb") || has(l, "ttyacm")) &&
             (has(l, "now attached") || has(l, "now disconnected") || has(l, "usb acm device")))
        r = ST_KC_SERIAL;
    else if (has_prio && prio <= 3)
        r = ST_KC_OTHER_ERROR;
    free(b);
    return r;
}

/* ---- lecture ----------------------------------------------------------------------------- */
typedef struct {
    st_kline *v;
    size_t n, cap;
    bool ok;
} kvec;

static void kpush(kvec *k, st_kline l)
{
    if (!k->ok) {
        free(l.text);
        return;
    }
    if (k->n == k->cap) {
        size_t nc = k->cap ? k->cap * 2 : 64;
        st_kline *nv = realloc(k->v, nc * sizeof *nv);
        if (!nv) {
            free(l.text);
            k->ok = false;
            return;
        }
        k->v = nv;
        k->cap = nc;
    }
    k->v[k->n++] = l;
}

static char *dupn(const char *p, size_t n)
{
    char *s = malloc(n + 1);
    if (s) {
        if (n) memcpy(s, p, n);
        s[n] = 0;
    }
    return s;
}

bool st_kparse_journal_json(const char *s, size_t n, st_kline **out, size_t *nout)
{
    kvec k = {.ok = true};
    ge_lines it;
    ge_lines_init(&it, s, n);
    ge_sv line;
    while (k.ok && ge_lines_next(&it, &line)) {
        sj *v = sj_parse(line.p, line.n);
        if (!v) continue;
        const sj *m = v->kind == SJ_OBJ ? sj_get(v, "MESSAGE") : nullptr;
        st_kline l = {0};
        if (m && m->kind == SJ_STR) {
            l.text = dupn(m->s.p, m->s.n);
            l.text_n = m->s.n;
        } else if (m && m->kind == SJ_ARR) {
            /* message binaire : tableau d'octets (`as u8`), lu sans perte puis en UTF-8 */
            char *raw = malloc(m->a.n + 1);
            size_t rn = 0;
            for (size_t i = 0; raw && i < m->a.n; i++)
                if (m->a.v[i]->kind == SJ_U64) raw[rn++] = (char)(uint8_t)m->a.v[i]->u;
            ge_ds d = {0};
            if (raw) sd_lossy(&d, raw, rn);
            free(raw);
            l.text_n = d.len;
            l.text = raw ? (d.s ? st_ds_take(&d) : dupn("", 0)) : nullptr;
        } else {
            sj_free(v);
            continue;
        }
        if (!l.text) {
            k.ok = false;
            sj_free(v);
            break;
        }
        const sj *ts = sj_get(v, "__REALTIME_TIMESTAMP");
        int64_t us;
        if (ts && ts->kind == SJ_STR && ge_parse_int(ge_sv_of(ts->s.p, ts->s.n), INT64_MIN, INT64_MAX, &us)) {
            l.has_at = true;
            l.at_ms = us / 1000;
        }
        const sj *pr = sj_get(v, "PRIORITY");
        uint64_t p;
        if (pr && pr->kind == SJ_STR && ge_parse_uint(ge_sv_of(pr->s.p, pr->s.n), 255, &p)) {
            l.has_prio = true;
            l.prio = (uint8_t)p;
        }
        sj_free(v);
        kpush(&k, l);
    }
    if (!k.ok) {
        st_klines_free(k.v, k.n);
        return false;
    }
    *out = k.v;
    *nout = k.n;
    return true;
}


bool st_kparse_dmesg(const char *s, size_t n, st_kline **out, size_t *nout)
{
    kvec k = {.ok = true};
    ge_lines it;
    ge_lines_init(&it, s, n);
    ge_sv line;
    while (k.ok && ge_lines_next(&it, &line)) {
        const char *c1 = memchr(line.p, ':', line.n);
        if (!c1) continue;
        size_t r1 = (size_t)(c1 - line.p) + 1;
        const char *c2 = memchr(line.p + r1, ':', line.n - r1);
        if (!c2) continue;
        size_t r2 = (size_t)(c2 - line.p) + 1;
        ge_sv fac = ge_sv_trim(ge_sv_of(line.p, (size_t)(c1 - line.p)));
        ge_sv lvl = ge_sv_trim(ge_sv_of(line.p + r1, (size_t)(c2 - line.p) - r1));
        ge_sv rest = ge_sv_trim_start(ge_sv_of(line.p + r2, line.n - r2));
        st_kline l = {0};
        if (fac.n == 0 || memchr(fac.p, ' ', fac.n)) {
            l.text = dupn(line.p, line.n);
            l.text_n = line.n;
        } else {
            static const char *const LV[] = {"emerg", "alert", "crit", "err", "warn", "notice", "info", "debug"};
            for (uint8_t i = 0; i < 8; i++)
                if (ge_sv_eq(lvl, LV[i])) {
                    l.has_prio = true;
                    l.prio = i;
                }
            const char *sp = memchr(rest.p, ' ', rest.n);
            ge_sv ts = sp ? ge_sv_of(rest.p, (size_t)(sp - rest.p)) : rest;
            ge_sv text = sp ? ge_sv_of(sp + 1, rest.n - (size_t)(sp - rest.p) - 1) : ge_sv_of("", 0);
            int64_t ms;
            if (sd_parse_dmesg_ts(ts.p, ts.n, &ms)) {
                l.has_at = true;
                l.at_ms = ms;
            } else {
                text = rest;
            }
            l.text = dupn(text.p, text.n);
            l.text_n = text.n;
        }
        if (!l.text) {
            k.ok = false;
            break;
        }
        kpush(&k, l);
    }
    if (!k.ok) {
        st_klines_free(k.v, k.n);
        return false;
    }
    *out = k.v;
    *nout = k.n;
    return true;
}

bool st_kusb_port(const char *text, size_t n, const char **p, size_t *pn)
{
    if (n < 4 || memcmp(text, "usb ", 4)) return false;
    const char *rest = text + 4;
    size_t rn = n - 4;
    const char *c = memchr(rest, ':', rn);
    if (!c) return false;
    size_t m = (size_t)(c - rest);
    for (size_t i = 0; i < m; i++)
        if (!((rest[i] >= '0' && rest[i] <= '9') || rest[i] == '-' || rest[i] == '.')) return false;
    *p = rest;
    *pn = m;
    return true;
}

void st_ksum_free(st_kcat_summary *v, size_t n)
{
    for (size_t k = 0; k < n; k++) free(v[k].last);
    free(v);
}

bool st_ksummarize(const st_kline *l, size_t n, st_kcat_summary **out, size_t *nout)
{
    /* au plus une entrée par catégorie, triées par catégorie à la fin */
    st_kcat_summary s[ST_KC_OTHER_ERROR + 1];
    bool seen[ST_KC_OTHER_ERROR + 1] = {0};
    memset(s, 0, sizeof s);
    bool ok = true;
    for (size_t i = 0; ok && i < n; i++) {
        st_kcat c = st_kclassify(l[i].text, l[i].text_n, l[i].has_prio, l[i].prio);
        if (c == ST_KC_NONE) continue;
        char *t = dupn(l[i].text, l[i].text_n);
        if (!t) {
            ok = false;
            break;
        }
        if (seen[c]) {
            s[c].count++;
            if (l[i].has_at) {
                s[c].has_last = true;
                s[c].last_ms = l[i].at_ms;
            }
            free(s[c].last);
        } else {
            seen[c] = true;
            s[c] = (st_kcat_summary){.cat = c, .count = 1, .has_last = l[i].has_at, .last_ms = l[i].at_ms};
        }
        s[c].last = t;
        s[c].last_n = l[i].text_n;
    }
    size_t m = 0;
    for (int c = 0; c <= ST_KC_OTHER_ERROR; c++) m += seen[c];
    st_kcat_summary *v = m ? calloc(m, sizeof *v) : nullptr;
    if (!ok || (m && !v)) {
        for (int c = 0; c <= ST_KC_OTHER_ERROR; c++)
            if (seen[c]) free(s[c].last);
        free(v);
        return false;
    }
    m = 0;
    for (int c = 0; c <= ST_KC_OTHER_ERROR; c++)
        if (seen[c]) v[m++] = s[c];
    *out = v;
    *nout = m;
    return true;
}

static sj *opt_rfc(bool has, int64_t ms)
{
    ge_ds d = {0};
    if (has && sd_date(&d, ms, SD_RFC3339_SECS)) {
        sj *v = sj_strn(d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        return v;
    }
    ge_ds_free(&d);
    return sj_null();
}

sj *st_ksum_json(const st_kcat_summary *v, size_t n)
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < n; k++) {
        sj *o = sj_obj();
        bool ok = o && sj_set(o, "cat", sj_str(st_kcat_name(v[k].cat))) &&
                  sj_set(o, "label", sj_str(st_kcat_label(v[k].cat))) &&
                  sj_set(o, "level", sj_str(st_kcat_level(v[k].cat))) && sj_set(o, "count", sj_u64(v[k].count)) &&
                  sj_set(o, "last_ms", v[k].has_last ? sj_i64(v[k].last_ms) : sj_null()) &&
                  sj_set(o, "last", sj_strn(v[k].last, v[k].last_n)) && sj_push(a, o);
        if (!ok) {
            sj_free(o);
            sj_free(a);
            return nullptr;
        }
    }
    return a;
}

sj *st_krelevant(const st_kline *l, size_t nl, size_t n)
{
    sj *a = sj_arr();
    for (size_t i = 0; a && i < nl; i++) {
        st_kcat c = st_kclassify(l[i].text, l[i].text_n, l[i].has_prio, l[i].prio);
        if (c == ST_KC_NONE) continue;
        const char *lv = st_kcat_level(c);
        size_t rn;
        char *red = st_redact_text(l[i].text, l[i].text_n, &rn);
        sj *o = sj_obj();
        bool ok = red && o && sj_set(o, "at_utc", opt_rfc(l[i].has_at, l[i].at_ms)) &&
                  sj_set(o, "level", sj_str(!strcmp(lv, "critical") ? "error" : !strcmp(lv, "warning") ? "warn" : "info")) &&
                  sj_set(o, "target", sj_str("noyau")) && sj_set(o, "category", sj_str(st_kcat_name(c))) &&
                  sj_set(o, "message", sj_strn(red, rn)) && sj_push(a, o);
        free(red);
        if (!ok) {
            sj_free(o);
            sj_free(a);
            return nullptr;
        }
    }
    /* les n dernières */
    if (a && a->a.n > n) {
        size_t skip = a->a.n - n;
        for (size_t k = 0; k < skip; k++) sj_free(a->a.v[k]);
        memmove(a->a.v, a->a.v + skip, n * sizeof *a->a.v);
        a->a.n = n;
    }
    return a;
}

/* ---- chrono : parse_from_str(ts, "%Y-%m-%dT%H:%M:%S,%f%:z") ------------------------------- */
/* `scan::number(s, 1, max)` : faux (erreur) ou valeur, la tranche avance. */
static bool cnum(ge_sv *s, size_t max, int64_t *v)
{
    if (s->n < 1) return false;
    int64_t n = 0;
    size_t i = 0;
    for (; i < s->n && i < max; i++) {
        unsigned char c = (unsigned char)s->p[i];
        if (c < '0' || c > '9') {
            if (i < 1) return false;
            break;
        }
        if (ckd_mul(&n, n, (int64_t)10) || ckd_add(&n, n, (int64_t)(c - '0'))) return false;
    }
    s->p += i;
    s->n -= i;
    *v = n;
    return true;
}

static bool clit(ge_sv *s, char c)
{
    if (s->n < 1 || s->p[0] != c) return false;
    s->p++;
    s->n--;
    return true;
}

/* Numérique non signé de largeur max : espaces de tête ignorés (`trim_start`). */
static bool cfield(ge_sv *s, size_t max, int64_t *v)
{
    *s = ge_sv_trim_start(*s);
    return cnum(s, max, v);
}

/* `colon_or_space` : deux-points et espaces Unicode, mêlés. */
static void ws_or_colon(ge_sv *s)
{
    for (;;) {
        if (s->n && s->p[0] == ':') {
            s->p++;
            s->n--;
            continue;
        }
        ge_sv t = ge_sv_trim_start(*s);
        if (t.n == s->n) return;
        *s = t;
    }
}

bool sd_parse_dmesg_ts(const char *p, size_t n, int64_t *ms)
{
    ge_sv s = ge_sv_of(p, n);
    int64_t y, mo, d, h, mi, se, ns;
    /* %Y : signé si un signe est écrit (chiffres sans limite), sinon 1 à 4 chiffres */
    s = ge_sv_trim_start(s);
    if (s.n && (s.p[0] == '-' || s.p[0] == '+')) {
        bool neg = s.p[0] == '-';
        s.p++;
        s.n--;
        if (!cnum(&s, SIZE_MAX, &y)) return false;
        if (neg) y = -y;
    } else if (!cnum(&s, 4, &y)) {
        return false;
    }
    if (y < INT32_MIN || y > INT32_MAX) return false;
    if (!clit(&s, '-') || !cfield(&s, 2, &mo) || mo < 1 || mo > 12) return false;
    if (!clit(&s, '-') || !cfield(&s, 2, &d) || d < 1 || d > 31) return false;
    if (!clit(&s, 'T') || !cfield(&s, 2, &h) || h > 23) return false;
    if (!clit(&s, ':') || !cfield(&s, 2, &mi) || mi > 59) return false;
    if (!clit(&s, ':') || !cfield(&s, 2, &se) || se > 60) return false;
    /* %f : nombre entier de nanosecondes (1 à 9 chiffres), pas une fraction */
    if (!clit(&s, ',') || !cfield(&s, 9, &ns) || ns > 999999999) return false;
    /* %:z */
    s = ge_sv_trim_start(s);
    bool neg;
    if (s.n >= 1 && s.p[0] == '+') {
        neg = false;
        s.p++, s.n--;
    } else if (s.n >= 1 && s.p[0] == '-') {
        neg = true;
        s.p++, s.n--;
    } else if (s.n >= 3 && !memcmp(s.p, "\xe2\x88\x92", 3)) {
        neg = true;
        s.p += 3, s.n -= 3;
    } else {
        return false;
    }
    if (s.n < 2 || s.p[0] < '0' || s.p[0] > '9' || s.p[1] < '0' || s.p[1] > '9') return false;
    int64_t oh = (s.p[0] - '0') * 10 + (s.p[1] - '0');
    s.p += 2, s.n -= 2;
    ws_or_colon(&s);
    if (s.n < 2) return false;
    if (s.p[0] < '0' || s.p[0] > '5' || s.p[1] < '0' || s.p[1] > '9') return false;
    int64_t om = (s.p[0] - '0') * 10 + (s.p[1] - '0');
    s.p += 2, s.n -= 2;
    if (s.n) return false; /* reste : TOO_LONG */
    int64_t off = (oh * 3600 + om * 60) * (neg ? -1 : 1);
    if (off <= -86400 || off >= 86400) return false;
    /* date valide, dans le domaine de NaiveDate (années −262144 à 262143) */
    if (y < -262144 || y > 262143) return false;
    static const int DM[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (d > DM[mo - 1] + (mo == 2 && leap)) return false;
    int64_t nano = ns;
    if (se == 60) { /* horodate : une seconde intercalaire vaut 59,999999999 */
        se = 59;
        nano = 999999999;
    }
    int64_t days = sd_days_from_civil(y, (unsigned)mo, (unsigned)d);
    int64_t secs = days * 86400 + h * 3600 + mi * 60 + se - off;
    /* instant UTC encore dans le domaine (−262144-01-01 à 262143-12-31) */
    int64_t lo = sd_days_from_civil(-262144, 1, 1) * 86400, hi = sd_days_from_civil(262143, 12, 31) * 86400 + 86399;
    if (secs < lo || secs > hi) return false;
    *ms = secs * 1000 + nano / 1000000;
    return true;
}
