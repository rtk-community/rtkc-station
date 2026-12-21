/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du réseau (oracle-station-reseau), sans Rust (sortie du
 * Rust : c_port/station/gel-oracles/README.md). Refait, octet pour octet, la colonne des entrées
 * de l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de tok.rs) : m_monitor.rs,
 * m_snmp.rs, m_auth.rs, m_serde.rs, m_notify.rs, m_pipeline.rs, m_mail.rs, m_hub.rs,
 * m_pairing.rs. Les tirages qui dépendent d'une fonction de la Station (conditions d'alerte,
 * objets SNMP, requêtes et valeurs BER, trames RTCM, empreinte des sessions) passent par la même
 * fonction du C, dont la parité est celle de l'oracle.
 *
 *   GC_GEL_GENERER=<entrées> test_station_reseau /dev/null
 *   ST_GEL_SEULS=monitor,snmp,auth,serde,notify,pipeline,mail,hub,pairing : seulement ces parties */
#define _POSIX_C_SOURCE 200809L
#include "st_test/sgel_json.h"

#include <float.h>

#include <openssl/evp.h>
#include <openssl/sha.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "station/st_snmp.h"
#include "station/st_uiauth.h"

static sg_sortie O;

/* ---- outils ------------------------------------------------------------------------------ */
typedef struct {
    const char *s;
    size_t n;
} bs; /* octets (avec NUL possibles) */
#define BS(lit) {lit, sizeof(lit) - 1}

/* Jeton `x…` lu dans t (sans tr_x : ses tampons vivent jusqu'au cas suivant du banc). */
static void x_lire(tr_t *r, sg_txt *t)
{
    const char *p;
    size_t n;
    sg_vide(t);
    if (!tr_tok(r, &p, &n) || n < 1 || p[0] != 'x' || n % 2 != 1) {
        r->err = true;
        return;
    }
    for (size_t k = 1; k + 1 < n; k += 2) {
        char h[3] = {p[k], p[k + 1], 0};
        char c = (char)strtoul(h, nullptr, 16);
        sg_cat_n(t, &c, 1);
    }
}
static void cat_sb(sb_t *d, const sb_t *s)
{
    if (s->n) sb_tok(d, s->s);
}
static void sb_txt(sb_t *b, const sg_txt *t) { sb_x(b, sg_str(t), t->n); }
static void txt_set(sg_txt *t, const char *s)
{
    sg_vide(t);
    sg_cat(t, s);
}
static void txt_copy(sg_txt *d, const sg_txt *s)
{
    sg_vide(d);
    sg_cat_n(d, sg_str(s), s->n);
}
/* `serde_json::to_string(&String)` ajouté à t. */
static void json_str(sg_txt *t, const char *p, size_t n)
{
    sj *v = sg_j(sj_strn(p, n));
    sg_jtexte(t, v, false);
    sj_free(v);
}
/* `s.replace(a, b)` (toutes les occurrences, de gauche à droite). */
static void remplacer(sg_txt *t, const char *a, const char *b, size_t max)
{
    size_t la = strlen(a);
    sg_txt r = {0};
    size_t i = 0, fait = 0;
    while (i < t->n) {
        if (fait < max && i + la <= t->n && memcmp(t->s + i, a, la) == 0) {
            sg_cat(&r, b);
            i += la;
            fait++;
        } else {
            sg_cat_n(&r, t->s + i, 1);
            i++;
        }
    }
    sg_cat_n(&r, "", 0);
    sg_free(t);
    *t = r;
}
static void repeter(sg_txt *t, const char *s, uint64_t n)
{
    for (uint64_t k = 0; k < n; k++) sg_cat(t, s);
}
/* `format!("{:?}", v)` d'un f64 fini (Debug de Rust : décimal entre 1e-4 et 1e16, « .0 » pour un
 * entier ; exposant sinon, chiffres les plus courts). */
static void f64_debug(sg_txt *t, double v)
{
    double a = fabs(v);
    if (v == 0.0 || (a >= 1e-4 && a < 1e16)) {
        size_t avant = t->n;
        sg_f64_display(t, v);
        if (!memchr(t->s + avant, '.', t->n - avant)) sg_cat(t, ".0");
        return;
    }
    char b[64];
    int p = 1;
    for (; p <= 17; p++) {
        snprintf(b, sizeof b, "%.*e", p - 1, v);
        if (strtod(b, nullptr) == v) break;
    }
    const char *q = b;
    if (*q == '-') {
        sg_cat(t, "-");
        q++;
    }
    char dig[32];
    int nd = 0;
    for (; *q && *q != 'e'; q++)
        if (*q != '.') dig[nd++] = *q;
    while (nd > 1 && dig[nd - 1] == '0') nd--;
    int e = atoi(q + 1);
    sg_cat_n(t, dig, 1);
    if (nd > 1) {
        sg_cat(t, ".");
        sg_cat_n(t, dig + 1, (size_t)(nd - 1));
    }
    sg_catf(t, "e%d", e);
}

/* ---- m_monitor.rs ------------------------------------------------------------------------ */
static float f32_any(sg_rng *g)
{
    switch (sg_below(g, 12)) {
    case 0: {
        const float V[] = {NAN, INFINITY, -INFINITY, -0.0f, 0.0f, FLT_MAX, FLT_MIN, 1e-45f, -1.0f};
        return SG_PICK(g, V);
    }
    case 1: {
        uint32_t b = (uint32_t)sg_next(g);
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
    case 2:
    case 3: {
        static const float V[] = {29.999998f, 30.0f,  30.000002f, 76.9f, 77.0f, 79.99f, 80.0f,      84.99f, 85.0f, 86.0f,
                                  87.9f,      88.0f,  89.9f,      90.0f, 91.9f, 92.0f,  96.9f,      97.0f,  99.5f, 100.4f,
                                  100.5f,     0.5f,   1.5f,       2.5f,  72.0f, 74.9f,  75.0f,      0.49999997f};
        return SG_PICK(g, V);
    }
    case 4: {
        float a = (float)sg_range(g, -20, 120);
        float b = (float)sg_below(g, 8);
        return a + b * 0.125f;
    }
    case 5:
        return (float)(sg_next(g) % 100000) / 7.0f;
    default:
        return (float)sg_f64_in(g, 110.0);
    }
}
typedef struct {
    bool has;
    float v;
} of32_t;
static of32_t of32(sg_rng *g)
{
    of32_t r = {0};
    if (sg_chance(g, 3, 4)) {
        r.has = true;
        r.v = f32_any(g);
    }
    return r;
}
static void w_of(sb_t *w, of32_t v) { sb_of(w, v.has, (double)v.v); }

static const char *const ETATS_ENTREE[9] = {"receiving", "maintenance", "silent",   "connecting", "error",
                                            "absent",    "disabled",    "unplugged", "é"};
static const char *const ETATS_SORTIE[11] = {"connected", "auth_refused", "not_found", "error",      "retry",   "conflict",
                                             "listening", "writing",      "idle",      "connecting", "disabled"};
static const char *const POWER[9] = {"under_voltage",          "freq_capped",          "throttled",
                                     "soft_temp_limit",        "under_voltage_occurred", "freq_capped_occurred",
                                     "throttled_occurred",     "soft_temp_limit_occurred", "x"};
static const char *const IDS[8] = {"base", "b", "EXA1", "chaîne-é", "a:b", "", "Pilier «nord»", "rover—2"};
static const char *const LABELS[9] = {"ntrip v2 c:2101/M",  "serveur tcp :2102", "caster local :2101",
                                      "série /dev/ttyACM0", "rinex 1s",          "fichier /tmp/x",
                                      "ntrip v1 caster.example:2101/MP", "", "NTRIP"};

static void texte(sg_rng *g, const char *const *ids, size_t n, sg_txt *t)
{
    sg_vide(t);
    if (sg_chance(g, 1, 2))
        sg_cat(t, ids[sg_below(g, n)]);
    else
        sg_chaine(g, 6, t);
}
#define TEXTE(g, tab, t) texte((g), (tab), SG_N(tab), (t))

typedef struct {
    sg_txt name;
    float rx, tx;
    uint64_t rxb, txb;
} netif_t;
typedef struct {
    sg_txt hostname, model, kernel, disk_path;
    uint64_t cpus;
    of32_t cpu_pct, cpu_freq, temp, mem_total, mem_used, swap, disk_total, disk_used, rss;
    float load[3];
    bool has_uptime;
    uint64_t uptime;
    netif_t net[3];
    size_t nnet;
    bool has_thr;
    uint32_t thr;
    const char *power[4];
    size_t npower;
    bool measured, has_clock, clock;
} host_t;

static void host_free(host_t *h)
{
    sg_free(&h->hostname);
    sg_free(&h->model);
    sg_free(&h->kernel);
    sg_free(&h->disk_path);
    for (size_t k = 0; k < h->nnet; k++) sg_free(&h->net[k].name);
    *h = (host_t){0};
}

static void hote(sg_rng *g, host_t *h)
{
    *h = (host_t){0};
    static const char *const HN[] = {"station", "rtkc", "pi-é", ""};
    static const char *const MO[] = {"Raspberry Pi 4 Model B Rev 1.4", ""};
    static const char *const KE[] = {"6.6.31+rpt-rpi-v8", ""};
    static const char *const DP[] = {"/etc/rtkc", "/var/lib/station"};
    TEXTE(g, HN, &h->hostname);
    TEXTE(g, MO, &h->model);
    TEXTE(g, KE, &h->kernel);
    h->cpus = sg_below(g, 9);
    h->cpu_pct = of32(g);
    h->load[0] = f32_any(g);
    if (sg_chance(g, 1, 2))
        h->load[1] = (float)sg_below(g, 20) + 0.5f;
    else
        h->load[1] = f32_any(g);
    h->load[2] = f32_any(g);
    h->cpu_freq = of32(g);
    h->temp = of32(g);
    h->mem_total = of32(g);
    h->mem_used = of32(g);
    h->swap = of32(g);
    TEXTE(g, DP, &h->disk_path);
    h->disk_total = of32(g);
    h->disk_used = of32(g);
    if (sg_chance(g, 3, 4)) {
        h->has_uptime = true;
        switch (sg_below(g, 3)) {
        case 0:
            h->uptime = sg_next(g);
            break;
        case 1:
            h->uptime = (uint64_t)UINT32_MAX + sg_below(g, 3) - 1;
            break;
        default:
            h->uptime = sg_below(g, 1000000);
        }
    }
    if (sg_chance(g, 1, 3)) {
        h->has_thr = true;
        h->thr = (uint32_t)sg_next(g) & 0xf000fu;
    }
    h->measured = sg_chance(g, 1, 2);
    if (!sg_chance(g, 1, 4)) {
        h->has_clock = true;
        h->clock = sg_chance(g, 1, 2);
    }
    h->rss = of32(g);
    uint64_t nn = sg_below(g, 4);
    static const char *const NI[] = {"eth0", "wlan0", "wg0"};
    for (uint64_t k = 0; k < nn; k++) {
        netif_t *n = &h->net[h->nnet++];
        TEXTE(g, NI, &n->name);
        n->rx = f32_any(g);
        n->tx = f32_any(g);
        n->rxb = sg_next(g);
        n->txb = sg_below(g, 1ull << 40);
    }
    uint64_t np = sg_below(g, 5);
    for (uint64_t k = 0; k < np; k++) h->power[h->npower++] = SG_PICK(g, POWER);
}

static void w_host(sb_t *w, const host_t *h)
{
    sb_txt(w, &h->hostname);
    sb_txt(w, &h->model);
    sb_txt(w, &h->kernel);
    sb_u(w, h->cpus);
    w_of(w, h->cpu_pct);
    for (int k = 0; k < 3; k++) sb_f(w, (double)h->load[k]);
    w_of(w, h->cpu_freq);
    w_of(w, h->temp);
    w_of(w, h->mem_total);
    w_of(w, h->mem_used);
    w_of(w, h->swap);
    sb_txt(w, &h->disk_path);
    w_of(w, h->disk_total);
    w_of(w, h->disk_used);
    sb_ou(w, h->has_uptime, h->uptime);
    sb_u(w, h->nnet);
    for (size_t k = 0; k < h->nnet; k++) {
        sb_txt(w, &h->net[k].name);
        sb_f(w, (double)h->net[k].rx);
        sb_f(w, (double)h->net[k].tx);
        sb_u(w, h->net[k].rxb);
        sb_u(w, h->net[k].txb);
    }
    sb_ou(w, h->has_thr, h->thr);
    sb_u(w, h->npower);
    for (size_t k = 0; k < h->npower; k++) sb_xs(w, h->power[k]);
    sb_b(w, h->measured);
    sb_ob(w, h->has_clock, h->clock);
    w_of(w, h->rss);
}

/* `sante` et `chaine_now` : écrites au fil des tirages (même ordre que w_pipe). */
static void sante(sg_rng *g, sb_t *w)
{
    sb_u(w, sg_below(g, 5)); /* Antenna : Ok, Short, Open, NoCurrent, Unknown */
    if (sg_chance(g, 3, 4)) {
        double v;
        switch (sg_below(g, 3)) {
        case 0:
            v = sg_f64_any(g);
            break;
        case 1: {
            static const double V[] = {71.9, 72.0, 74.99, 75.0, 84.9, 85.0, 86.0, 85.5, 84.5};
            v = SG_PICK(g, V);
            break;
        }
        default: {
            double a = (double)sg_range(g, -40, 100);
            double b = (double)sg_below(g, 4);
            v = a + b * 0.25;
        }
        }
        sb_f(w, v);
    } else {
        sb_none(w);
    }
    bool c = sg_chance(g, 1, 2);
    uint8_t load = c ? (uint8_t)sg_next(g) : 0;
    bool over = sg_chance(g, 1, 3);
    bool j = sg_chance(g, 1, 2);
    uint8_t jam = j ? (uint8_t)sg_below(g, 5) : 0;
    bool u = sg_chance(g, 1, 2);
    uint32_t up = u ? (uint32_t)sg_next(g) : 0;
    sb_ou(w, c, load);
    sb_b(w, over);
    sb_ou(w, j, jam);
    sb_ou(w, u, up);
}

static void chaine_now(sg_rng *g, sb_t *w)
{
    static const char *const OIDS[] = {"EXA1", "Centipede", "é"};
    static const char *const ERRS[] = {"connexion refusée", "délai dépassé", ""};
    static const char *const KINDS[] = {"ntrip", "tcp_server", "file", "rinex", "ntrip_caster", "serial"};
    sg_txt t = {0};
    TEXTE(g, IDS, &t);
    sb_txt(w, &t);
    bool susp = sg_chance(g, 1, 8);
    bool unpl = sg_chance(g, 1, 8);
    sb_b(w, susp);
    sb_b(w, unpl);
    if (sg_chance(g, 2, 3))
        sb_u(w, sg_below(g, 3));
    else
        sb_none(w);
    if (sg_chance(g, 2, 3)) {
        TEXTE(g, LABELS, &t);
        sb_txt(w, &t);
    } else {
        sb_none(w);
    }
    if (sg_chance(g, 5, 6))
        sb_xs(w, SG_PICK(g, ETATS_ENTREE));
    else
        sb_none(w);
    sb_f(w, (double)f32_any(g));
    sb_f(w, (double)f32_any(g));
    if (sg_chance(g, 5, 6))
        sb_f(w, (double)f32_any(g));
    else
        sb_none(w);
    uint64_t crc = sg_chance(g, 1, 2) ? 0 : sg_below(g, 1000);
    sb_u(w, crc);
    sb_u(w, sg_below(g, 80));
    if (sg_chance(g, 3, 4)) {
        int64_t l;
        switch (sg_below(g, 3)) {
        case 0:
            l = (int64_t)sg_next(g);
            break;
        case 1:
            l = sg_range(g, 2900, 3100);
            break;
        default:
            l = sg_range(g, -100, 20000);
        }
        sb_i(w, l);
    } else {
        sb_none(w);
    }
    if (sg_chance(g, 1, 2)) {
        double v;
        switch (sg_below(g, 3)) {
        case 0:
            v = sg_f64_any(g);
            break;
        case 1: {
            static const double V[] = {0.3, 0.30000000000000004, 0.29, 2.5, 0.12, 0.305, 1.005};
            v = SG_PICK(g, V);
            break;
        }
        default:
            v = sg_f64_in(g, 3.0);
        }
        sb_f(w, v);
    } else {
        sb_none(w);
    }
    if (sg_chance(g, 2, 3))
        sante(g, w);
    else
        sb_none(w);
    sb_b(w, sg_chance(g, 1, 2));
    uint64_t no = sg_below(g, 4);
    sb_u(w, no);
    for (uint64_t k = 0; k < no; k++) {
        sb_xs(w, SG_PICK(g, KINDS));
        TEXTE(g, LABELS, &t);
        sb_txt(w, &t);
        if (sg_chance(g, 1, 2)) {
            TEXTE(g, OIDS, &t);
            sb_txt(w, &t);
        } else {
            sb_none(w);
        }
        sb_xs(w, SG_PICK(g, ETATS_SORTIE));
        sb_f(w, (double)f32_any(g));
        sb_u(w, sg_next(g));
        sb_u(w, sg_below(g, 5));
        w_of(w, of32(g));
        if (sg_chance(g, 1, 2)) {
            TEXTE(g, ERRS, &t);
            sb_txt(w, &t);
        } else {
            sb_none(w);
        }
    }
    sg_free(&t);
}

/* `chaines` : w_pipes au fil des tirages. */
static void chaines(sg_rng *g, sb_t *w)
{
    uint64_t n = sg_below(g, 4);
    sb_u(w, n);
    for (uint64_t k = 0; k < n; k++) chaine_now(g, w);
}

/* `alertes(g, h, pipes)` : `conditions(h, pipes, &[])` par la même fonction du C (gestionnaire
 * st_mon_cond : ses premières sorties sont les conditions). hp : w_host puis w_pipes. */
static void alertes(sg_rng *g, const sb_t *hp, sb_t *w)
{
    sb_t in = {0}, out = {0};
    cat_sb(&in, hp);
    sb_u(&in, 0);
    sb_i(&in, 0);
    if (!gel_appeler("st_mon_cond", in.s, in.n, &out)) sg_panne("st_mon_cond");
    tr_t r;
    tr_init(&r, out.s, out.n);
    uint64_t nc = tr_u(&r);
    typedef struct {
        sg_txt key, lvl, msg;
        int64_t since;
    } alerte;
    size_t cap = nc + 3;
    alerte *v = calloc(cap, sizeof *v);
    if (!v) sg_panne("mémoire");
    size_t n = 0;
    for (uint64_t k = 0; k < nc; k++) {
        sg_txt ck = {0}, cl = {0}, cm = {0};
        x_lire(&r, &ck);
        x_lire(&r, &cl);
        x_lire(&r, &cm);
        if (r.err) sg_panne("conditions illisibles");
        if (sg_chance(g, 1, 2)) {
            alerte *a = &v[n++];
            sg_cat_n(&a->key, sg_str(&ck), ck.n);
            if (sg_chance(g, 1, 4))
                sg_cat(&a->lvl, "warning");
            else
                sg_cat_n(&a->lvl, sg_str(&cl), cl.n);
            sg_cat_n(&a->msg, sg_str(&cm), cm.n);
            a->since = (int64_t)sg_next(g);
        }
        sg_free(&ck);
        sg_free(&cl);
        sg_free(&cm);
    }
    uint64_t extra = sg_below(g, 3);
    for (uint64_t e = 0; e < extra; e++) {
        sg_txt key = {0};
        switch (sg_below(g, 4)) {
        case 0: {
            static const char *const K[] = {"temp", "disk", "mem", "load", "clock", "power:throttled"};
            sg_cat(&key, SG_PICK(g, K));
            break;
        }
        case 1:
            sg_catf(&key, "rx:%s:temp", SG_PICK(g, IDS));
            break;
        case 2:
            sg_catf(&key, "output:%s:0", SG_PICK(g, IDS));
            break;
        default:
            sg_chaine(g, 5, &key);
        }
        bool dup = false;
        for (size_t k = 0; k < n; k++)
            if (v[k].key.n == key.n && memcmp(sg_str(&v[k].key), sg_str(&key), key.n) == 0) dup = true;
        if (dup) {
            sg_free(&key);
            continue;
        }
        alerte *a = &v[n++];
        a->key = key;
        static const char *const L[] = {"warning", "critical"};
        sg_cat(&a->lvl, SG_PICK(g, L));
        sg_chaine(g, 10, &a->msg);
        switch (sg_below(g, 3)) {
        case 0:
            a->since = (int64_t)sg_next(g);
            break;
        case 1:
            a->since = sg_range(g, -5000, 5000);
            break;
        default:
            a->since = 1700000000000 + (int64_t)sg_below(g, 1ull << 40);
        }
    }
    sb_u(w, n);
    for (size_t k = 0; k < n; k++) {
        sb_txt(w, &v[k].key);
        sb_txt(w, &v[k].lvl);
        sb_txt(w, &v[k].msg);
        sb_i(w, v[k].since);
        sg_free(&v[k].key);
        sg_free(&v[k].lvl);
        sg_free(&v[k].msg);
    }
    free(v);
    sg_sb_free(&in);
    sg_sb_free(&out);
}

static void ligne_proc(sg_rng *g, const char *const *cles, size_t nc, sg_txt *s)
{
    if (sg_below(g, 6) == 0) {
        sg_chaine(g, 12, s);
        return;
    }
    sg_cat(s, cles[sg_below(g, nc)]);
    uint64_t n = sg_below(g, 12);
    static const char *const SEP[] = {" ", "  ", "\t", "\xc2\xa0", "\xe3\x80\x80"};
    for (uint64_t k = 0; k < n; k++) {
        sg_cat(s, SG_PICK(g, SEP));
        switch (sg_below(g, 8)) {
        case 0:
            sg_catf(s, "%llu", (unsigned long long)sg_next(g));
            break;
        case 1:
            sg_cat(s, "+12");
            break;
        case 2:
            sg_cat(s, "-3");
            break;
        case 3:
            sg_cat(s, "x");
            break;
        case 4:
            sg_cat(s, "18446744073709551616");
            break;
        case 5:
            sg_cat(s, "1.5");
            break;
        default:
            sg_catf(s, "%llu", (unsigned long long)sg_below(g, 100000));
        }
    }
}
static void texte_proc(sg_rng *g, const char *const *cles, size_t nc, sg_txt *s)
{
    uint64_t n = sg_below(g, 7);
    static const char *const FL[] = {"\n", "\n", "\r\n", "\r"};
    for (uint64_t i = 0; i < n; i++) {
        ligne_proc(g, cles, nc, s);
        if (i + 1 < n || sg_chance(g, 1, 2)) sg_cat(s, SG_PICK(g, FL));
    }
}

static void p_monitor(void)
{
    sg_rng g = {0x4D04170};
    sb_t in = {0};
    sg_txt s = {0};
    static const char *const CS[] = {"cpu ", "cpu", "cpu0", "cpu1", "cpu12", "cpux", "intr", "cpu9 ", " cpu1"};
    for (int k = 0; k < 4000; k++) {
        sg_vide(&s);
        if (k == 0)
            sg_cat(&s, "cpu  4705 356 584 3699 23 23 0 0 0 0\ncpu0 1393 280 260 914 4 6 0 0 0 0\ncpu1 1100 20 100 900 "
                       "6 5 0 0 0 0\nintr 1\n");
        else
            texte_proc(&g, CS, SG_N(CS), &s);
        sb_txt(&in, &s);
        sg_cas(&O, "st_mon_stat", &in);
    }
    static const char *const CM[] = {"MemTotal:", "MemAvailable:", "SwapTotal:", "SwapFree:", "MemTotal:x", "Mem",
                                     "SwapFreeX:"};
    for (int k = 0; k < 4000; k++) {
        sg_vide(&s);
        if (k == 0)
            sg_cat(&s, "MemTotal:        3884188 kB\nMemFree:          230000 kB\nMemAvailable:    2913141 kB\nSwapTotal:"
                       "        102396 kB\nSwapFree:          51198 kB\n");
        else
            texte_proc(&g, CM, SG_N(CM), &s);
        sb_txt(&in, &s);
        sg_cas(&O, "st_mon_meminfo", &in);
    }
    static const char *const CN[] = {"  eth0:", "lo:", " wlan0: ", "wg0:", "x", "eth0:", ":", "a:b:"};
    static const char *const FL[] = {"\n", "\r\n"};
    for (int k = 0; k < 4000; k++) {
        sg_vide(&s);
        uint64_t n = sg_below(&g, 6);
        for (uint64_t j = 0; j < n; j++) {
            sg_txt l = {0};
            ligne_proc(&g, CN, SG_N(CN), &l);
            if (sg_chance(&g, 1, 3)) {
                sg_vide(&l);
                sg_chaine(&g, 3, &l);
                sg_cat(&l, ":");
                uint64_t m = sg_below(&g, 18);
                for (uint64_t q = 0; q < m; q++) sg_catf(&l, " %llu", (unsigned long long)sg_below(&g, 3));
            }
            sg_cat_n(&s, sg_str(&l), l.n);
            sg_free(&l);
            sg_cat(&s, SG_PICK(&g, FL));
        }
        sb_txt(&in, &s);
        sg_cas(&O, "st_mon_netdev", &in);
    }
    for (int k = 0; k < 2000; k++) {
        uint32_t w = sg_chance(&g, 1, 2) ? (uint32_t)sg_next(&g) : ((uint32_t)sg_next(&g) & 0xf000fu);
        sb_u(&in, w);
        sg_cas(&O, "st_mon_throttled", &in);
    }
    for (int k = 0; k < 12000; k++) {
        host_t h;
        hote(&g, &h);
        sb_t hp = {0};
        w_host(&hp, &h);
        chaines(&g, &hp);
        sb_t al = {0};
        alertes(&g, &hp, &al);
        int64_t now;
        switch (sg_below(&g, 4)) {
        case 0:
            now = (int64_t)sg_next(&g);
            break;
        case 1: {
            static const int64_t V[] = {INT64_MIN, INT64_MAX, 8210298412799999, 8210298412800000,
                                        -8334632851200000, -8334632851200001, -1, 0};
            now = SG_PICK(&g, V);
            break;
        }
        default:
            now = 1700000000000 + (int64_t)sg_below(&g, 1ull << 41);
        }
        cat_sb(&in, &hp);
        cat_sb(&in, &al);
        sb_i(&in, now);
        sg_cas(&O, "st_mon_cond", &in);
        sg_sb_free(&hp);
        sg_sb_free(&al);
        host_free(&h);
    }
    for (int k = 0; k < 3000; k++) {
        uint64_t n;
        switch (sg_below(&g, 4)) {
        case 0:
            n = sg_below(&g, 4);
            break;
        case 1:
            n = sg_below(&g, 300);
            break;
        default:
            n = sg_below(&g, 40);
        }
        uint64_t np = sg_below(&g, 3);
        sb_t lay = {0}, sam = {0};
        uint64_t nl = sg_below(&g, 3);
        sb_u(&lay, nl);
        static const char *const OX[] = {"EXA1", "x"};
        for (uint64_t j = 0; j < nl; j++) {
            sg_txt t = {0};
            TEXTE(&g, IDS, &t);
            sb_txt(&lay, &t);
            uint64_t no = sg_below(&g, 3);
            sb_u(&lay, no);
            for (uint64_t q = 0; q < no; q++) {
                TEXTE(&g, OX, &t);
                sb_txt(&lay, &t);
            }
            sg_free(&t);
        }
        for (uint64_t j = 0; j < n; j++) {
            int64_t t = sg_chance(&g, 1, 8) ? (int64_t)sg_next(&g) : (int64_t)j * 10000;
            sb_i(&sam, t);
            w_of(&sam, of32(&g));
            w_of(&sam, of32(&g));
            w_of(&sam, of32(&g));
            w_of(&sam, of32(&g));
            sb_f(&sam, (double)f32_any(&g));
            sb_f(&sam, (double)f32_any(&g));
            sb_f(&sam, (double)f32_any(&g));
            uint64_t npp = sg_chance(&g, 1, 6) ? sg_below(&g, 4) : np;
            sb_u(&sam, npp);
            for (uint64_t q = 0; q < npp; q++) {
                uint64_t no = sg_below(&g, 3);
                sb_f(&sam, (double)f32_any(&g));
                sb_u(&sam, (uint16_t)sg_next(&g));
                if (sg_chance(&g, 2, 3))
                    sb_i(&sam, (int32_t)(uint32_t)sg_next(&g));
                else
                    sb_none(&sam);
                uint64_t nb = sg_chance(&g, 1, 5) ? sg_below(&g, 3) : no;
                sb_u(&sam, nb);
                for (uint64_t z = 0; z < nb; z++) sb_f(&sam, (double)f32_any(&g));
                uint64_t nk = sg_chance(&g, 1, 5) ? sg_below(&g, 3) : no;
                sb_u(&sam, nk);
                for (uint64_t z = 0; z < nk; z++) sb_b(&sam, sg_chance(&g, 4, 5));
            }
        }
        uint64_t maxp;
        switch (sg_below(&g, 3)) {
        case 0:
            maxp = sg_below(&g, 12);
            break;
        case 1:
            maxp = sg_below(&g, 400);
            break;
        default: {
            static const uint64_t V[] = {UINT64_MAX, 10, 288, 360};
            maxp = SG_PICK(&g, V);
        }
        }
        sb_u(&in, n);
        cat_sb(&in, &sam);
        cat_sb(&in, &lay);
        sb_u(&in, maxp);
        sg_cas(&O, "st_mon_hist", &in);
        sg_sb_free(&lay);
        sg_sb_free(&sam);
    }
    sg_free(&s);
    sg_sb_free(&in);
}

/* ---- m_snmp.rs --------------------------------------------------------------------------- */
typedef struct {
    uint32_t *a;
    size_t n, cap;
} oidv;
static void oid_push(oidv *o, uint32_t v)
{
    if (o->n == o->cap) {
        size_t c = o->cap ? o->cap * 2 : 8;
        uint32_t *q = realloc(o->a, c * sizeof *q);
        if (!q) sg_panne("mémoire");
        o->a = q;
        o->cap = c;
    }
    o->a[o->n++] = v;
}
static void oid_set(oidv *o, const uint32_t *a, size_t n)
{
    o->n = 0;
    for (size_t k = 0; k < n; k++) oid_push(o, a[k]);
}
static void w_oid(sb_t *w, const oidv *o)
{
    sb_u(w, o->n);
    for (size_t k = 0; k < o->n; k++) sb_u(w, o->a[k]);
}

static void oid_texte(sg_rng *g, sg_txt *s)
{
    sg_vide(s);
    switch (sg_below(g, 8)) {
    case 0:
        sg_chaine(g, 10, s);
        return;
    case 1: {
        static const char *const V[] = {ST_SNMP_DEFAULT_ROOT,
                                        ".1.3.6.1.4.1.99999",
                                        " 1.3.6.1.4.1.1 ",
                                        "1.3",
                                        "1",
                                        "",
                                        "0.39",
                                        "0.40",
                                        "1.40",
                                        "2.40",
                                        "3.1",
                                        "2.4294967295",
                                        "1.3.6.1.4.1.4294967296",
                                        "1..3",
                                        "1.3.",
                                        "+1.3",
                                        "-1.3",
                                        "1.3.6.1.2.1.1",
                                        "1.3.6.1.4",
                                        "1.3.6.1.4.1",
                                        "1.3.6.2.4.1",
                                        "..1.3.6.1.4.1.5",
                                        "1.3.6.1.4.1.٣"};
        sg_cat(s, SG_PICK(g, V));
        return;
    }
    default: {
        uint64_t n = sg_below(g, 10);
        if (sg_chance(g, 1, 6)) sg_cat(s, ".");
        for (uint64_t k = 0; k < n; k++) {
            if (k > 0) sg_cat(s, ".");
            switch (sg_below(g, 6)) {
            case 0:
                sg_catf(s, "%llu", (unsigned long long)sg_next(g));
                break;
            case 1:
                sg_catf(s, "%u", (unsigned)(uint32_t)sg_next(g));
                break;
            case 2:
                sg_cat(s, "0");
                break;
            default:
                sg_catf(s, "%llu", (unsigned long long)sg_below(g, 50));
            }
        }
    }
    }
}

static void oid_au_hasard(sg_rng *g, const oidv *objs, size_t nobjs, const uint32_t *root, size_t nroot, oidv *o)
{
    o->n = 0;
    uint64_t m = sg_below(g, 8);
    if ((m == 0 || m == 1) && nobjs) {
        const oidv *x = &objs[sg_below(g, nobjs)];
        oid_set(o, x->a, x->n);
        return;
    }
    if (m == 2 && nobjs) {
        const oidv *x = &objs[sg_below(g, nobjs)];
        oid_set(o, x->a, x->n);
        switch (sg_below(g, 4)) {
        case 0:
            if (o->n) o->n--;
            break;
        case 1:
            oid_push(o, (uint32_t)sg_below(g, 3));
            break;
        case 2:
            if (o->n) o->a[o->n - 1] += 1;
            break;
        default: {
            size_t n = o->n ? o->n - 1 : 0;
            size_t t = (size_t)sg_below(g, (uint64_t)n + 1);
            if (t < o->n) o->n = t;
            if (o->n < 2) {
                const uint32_t B[] = {1, 3};
                oid_set(o, B, 2);
            }
        }
        }
        return;
    }
    switch (m) {
    case 3: {
        oid_set(o, root, nroot);
        uint64_t k = sg_below(g, 5);
        for (uint64_t j = 0; j < k; j++) oid_push(o, (uint32_t)sg_below(g, 12));
        return;
    }
    case 4: {
        static const uint32_t V[] = {0, 1, 2};
        oid_push(o, SG_PICK(g, V));
        oid_push(o, (uint32_t)sg_below(g, 40));
        return;
    }
    case 5:
        oid_push(o, 2);
        oid_push(o, UINT32_MAX);
        oid_push(o, (uint32_t)sg_next(g));
        return;
    case 6: {
        const uint32_t B[] = {1, 3, 6, 1, 2, 1, 1};
        oid_set(o, B, 7);
        oid_push(o, (uint32_t)sg_below(g, 9));
        return;
    }
    default: {
        oid_push(o, (uint32_t)sg_below(g, 3));
        oid_push(o, (uint32_t)sg_below(g, 40));
        uint64_t k = sg_below(g, 12);
        for (uint64_t j = 0; j < k; j++) {
            uint32_t v = sg_chance(g, 1, 4) ? (uint32_t)sg_next(g) : (uint32_t)sg_below(g, 200);
            oid_push(o, v);
        }
    }
    }
}

typedef struct {
    uint8_t *p;
    size_t n, cap;
} octets;
static void oc_cat(octets *o, const void *p, size_t n)
{
    if (o->n + n > o->cap) {
        size_t c = o->cap ? o->cap : 64;
        while (c < o->n + n) c *= 2;
        uint8_t *q = realloc(o->p, c);
        if (!q) sg_panne("mémoire");
        o->p = q;
        o->cap = c;
    }
    if (n) memcpy(o->p + o->n, p, n);
    o->n += n;
}
static void oc_ch(octets *o, uint8_t c) { oc_cat(o, &c, 1); }
static void oc_ds(octets *o, ge_ds *d)
{
    oc_cat(o, d->s, d->len);
    ge_ds_free(d);
}
static void oc_insert(octets *o, size_t i, const void *p, size_t n)
{
    oc_cat(o, p, n); /* place */
    memmove(o->p + i + n, o->p + i, o->n - n - i);
    memcpy(o->p + i, p, n);
}
static void oc_bytes(sg_rng *g, octets *o, size_t k)
{
    for (size_t j = 0; j < k; j++) oc_ch(o, (uint8_t)sg_next(g));
}

static void paquet(sg_rng *g, const oidv *objs, size_t nobjs, const uint32_t *root, size_t nroot, const sg_txt *comm,
                   octets *p)
{
    static const int64_t VER[] = {0, 1, 1, 0, 2, 3, -1, 1ll << 40};
    int64_t version = SG_PICK(g, VER);
    sg_txt community = {0};
    if (sg_chance(g, 5, 6))
        sg_cat_n(&community, sg_str(comm), comm->n);
    else
        sg_chaine(g, 6, &community);
    static const uint8_t PDU[] = {ST_SNMP_GET,     ST_SNMP_GETNEXT, ST_SNMP_GETBULK, ST_SNMP_SET,
                                  ST_SNMP_RESPONSE, 0xa4,           0xa6,            0xa7,
                                  0x30,            ST_SNMP_GET,     ST_SNMP_GETNEXT, ST_SNMP_GETBULK};
    uint8_t pdu = SG_PICK(g, PDU);
    int64_t id, a, b;
    switch (sg_below(g, 3)) {
    case 0:
        id = (int64_t)sg_next(g);
        break;
    case 1:
        id = sg_range(g, -200, 200);
        break;
    default:
        id = (int64_t)sg_below(g, 1ull << 31);
    }
    switch (sg_below(g, 4)) {
    case 0:
        a = (int64_t)sg_next(g);
        break;
    case 1:
        a = sg_range(g, -3, 5);
        break;
    default:
        a = 0;
    }
    switch (sg_below(g, 4)) {
    case 0:
        b = (int64_t)sg_next(g);
        break;
    case 1:
        b = sg_range(g, -3, 80);
        break;
    default:
        b = sg_range(g, 0, 12);
    }
    uint64_t n;
    switch (sg_below(g, 10)) {
    case 0:
        n = sg_below(g, 140);
        break;
    case 1:
        n = 0;
        break;
    default:
        n = sg_below(g, 5) + 1;
    }
    oidv *v = calloc(n ? n : 1, sizeof *v);
    st_oid *so = calloc(n ? n : 1, sizeof *so);
    if (!v || !so) sg_panne("mémoire");
    for (uint64_t k = 0; k < n; k++) {
        oid_au_hasard(g, objs, nobjs, root, nroot, &v[k]);
        so[k].a = v[k].a;
        so[k].n = v[k].n;
    }
    ge_ds d = {0};
    st_snmp_encode_request(&d, version, (const uint8_t *)sg_str(&community), community.n, pdu, id, a, b, so, n);
    p->n = 0;
    oc_ds(p, &d);
    for (uint64_t k = 0; k < n; k++) free(v[k].a);
    free(v);
    free(so);
    sg_free(&community);
    uint64_t m = sg_below(g, 12);
    if (m == 0 && p->n) {
        p->n = (size_t)sg_below(g, p->n);
    } else if (m == 1 && p->n) {
        size_t i = (size_t)sg_below(g, p->n);
        p->p[i] = (uint8_t)sg_next(g);
    } else if (m == 2) {
        size_t i = (size_t)sg_below(g, (uint64_t)p->n + 1);
        size_t k = (size_t)sg_below(g, 4) + 1;
        uint8_t ins[4];
        for (size_t j = 0; j < k; j++) ins[j] = (uint8_t)sg_next(g);
        oc_insert(p, i, ins, k);
    } else if (m == 3) {
        oc_ch(p, 0);
    } else if (m == 4) {
        size_t k = (size_t)sg_below(g, 64);
        p->n = 0;
        oc_bytes(g, p, k);
        if (sg_chance(g, 1, 2) && p->n) p->p[0] = 0x30;
    }
}

static void ber_len(octets *o, size_t n)
{
    if (n < 0x80) {
        oc_ch(o, (uint8_t)n);
        return;
    }
    uint8_t b[sizeof(size_t)];
    for (size_t k = 0; k < sizeof b; k++) b[k] = (uint8_t)(n >> (8 * (sizeof b - 1 - k)));
    size_t i = 0;
    while (i < sizeof b - 1 && b[i] == 0) i++;
    oc_ch(o, (uint8_t)(0x80 | (sizeof b - i)));
    oc_cat(o, b + i, sizeof b - i);
}
static void enc_val(octets *o, const st_snmp_value *v)
{
    ge_ds d = {0};
    st_snmp_encode_value(&d, v);
    oc_ds(o, &d);
}
static void enc_int(octets *o, int64_t i) { enc_val(o, &(st_snmp_value){.kind = ST_SV_INT, .i = i}); }

/* Objets SNMP (`objects`) par le gestionnaire st_snmp_objects du C : w_vbs. */
static oidv *objets(const sb_t *base, size_t *nobjs)
{
    sb_t out = {0};
    if (!gel_appeler("st_snmp_objects", base->s, base->n, &out)) sg_panne("st_snmp_objects");
    tr_t r;
    tr_init(&r, out.s, out.n);
    uint64_t n = tr_u(&r);
    oidv *v = calloc(n ? n : 1, sizeof *v);
    if (!v) sg_panne("mémoire");
    for (uint64_t k = 0; k < n; k++) {
        uint64_t l = tr_u(&r);
        for (uint64_t j = 0; j < l; j++) oid_push(&v[k], (uint32_t)tr_u(&r));
        sg_txt x = {0};
        x_lire(&r, &x);
        sg_free(&x);
    }
    if (r.err) sg_panne("objets SNMP illisibles");
    *nobjs = n;
    sg_sb_free(&out);
    return v;
}

static void p_snmp(void)
{
    sg_rng g = {0x54E4F};
    sb_t in = {0};
    sg_txt s = {0};
    for (int k = 0; k < 6000; k++) {
        oid_texte(&g, &s);
        sb_txt(&in, &s);
        sg_cas(&O, "st_snmp_oid", &in);
    }
    for (int k = 0; k < 4000; k++) {
        static const char *const L[] = {"127.0.0.1:1161", "0.0.0.0:161", "[::1]:1161", "localhost:161",
                                        "1.2.3.4",        "",            "[::]:0"};
        const char *listen = SG_PICK(&g, L);
        bool cf = sg_chance(&g, 1, 2);
        bool ce = sg_chance(&g, 1, 3);
        oid_texte(&g, &s);
        static const uint64_t MR[] = {0, 1, 50, 1000, 1001, UINT32_MAX};
        uint64_t mr = SG_PICK(&g, MR);
        sb_xs(&in, listen);
        sb_b(&in, cf);
        sb_b(&in, ce);
        sb_txt(&in, &s);
        sb_u(&in, mr);
        sg_cas(&O, "st_snmp_validate", &in);
    }
    const uint32_t R8072[] = {1, 3, 6, 1, 4, 1, 8072}, R13[] = {1, 3};
    for (int k = 0; k < 4000; k++) {
        octets b = {0};
        uint64_t nv = sg_below(&g, 5);
        for (uint64_t j = 0; j < nv; j++) {
            oidv o = {0};
            oid_au_hasard(&g, nullptr, 0, R8072, 7, &o);
            st_snmp_value v = {0};
            oidv o2 = {0};
            sg_txt str = {0};
            switch (sg_below(&g, 10)) {
            case 0:
                v.kind = ST_SV_INT;
                v.i = (int64_t)sg_next(&g);
                break;
            case 1:
                v.kind = ST_SV_STR;
                sg_chaine(&g, 8, &str);
                v.s = (uint8_t *)(str.s ? str.s : "");
                v.sn = str.n;
                break;
            case 2:
                v.kind = ST_SV_NULL;
                break;
            case 3:
                v.kind = ST_SV_OID;
                oid_au_hasard(&g, nullptr, 0, R13, 2, &o2);
                v.oid = (st_oid){o2.a, o2.n};
                break;
            case 4:
                v.kind = ST_SV_COUNTER32;
                v.u = (uint32_t)sg_next(&g);
                break;
            case 5:
                v.kind = ST_SV_GAUGE32;
                v.u = (uint32_t)sg_next(&g);
                break;
            case 6:
                v.kind = ST_SV_TIMETICKS;
                v.u = (uint32_t)sg_next(&g);
                break;
            case 7:
                v.kind = ST_SV_NO_SUCH_OBJECT;
                break;
            case 8:
                v.kind = ST_SV_NO_SUCH_INSTANCE;
                break;
            default:
                v.kind = ST_SV_END_OF_MIB_VIEW;
            }
            octets x = {0}, ob = {0};
            oc_ch(&x, 0x06);
            enc_val(&ob, &(st_snmp_value){.kind = ST_SV_OID, .oid = {o.a, o.n}});
            if (ob.n > 1) oc_cat(&x, ob.p + 1, ob.n - 1);
            enc_val(&x, &v);
            oc_ch(&b, 0x30);
            ber_len(&b, x.n);
            oc_cat(&b, x.p, x.n);
            free(x.p);
            free(ob.p);
            free(o.a);
            free(o2.a);
            sg_free(&str);
        }
        octets pdu = {0};
        enc_int(&pdu, (int64_t)sg_next(&g));
        enc_int(&pdu, sg_range(&g, -1, 6));
        enc_int(&pdu, sg_range(&g, -1, 6));
        oc_ch(&pdu, 0x30);
        ber_len(&pdu, b.n);
        oc_cat(&pdu, b.p, b.n);
        octets m = {0};
        enc_int(&m, 1);
        enc_val(&m, &(st_snmp_value){.kind = ST_SV_STR, .s = (uint8_t *)"public", .sn = 6});
        oc_ch(&m, sg_chance(&g, 5, 6) ? ST_SNMP_RESPONSE : ST_SNMP_GET);
        ber_len(&m, pdu.n);
        oc_cat(&m, pdu.p, pdu.n);
        octets p = {0};
        oc_ch(&p, 0x30);
        ber_len(&p, m.n);
        oc_cat(&p, m.p, m.n);
        if (sg_chance(&g, 1, 3) && p.n) {
            size_t i = (size_t)sg_below(&g, p.n);
            if (sg_chance(&g, 1, 2))
                p.p[i] = (uint8_t)sg_next(&g);
            else
                p.n = i;
        }
        sb_x(&in, p.p, p.n);
        sg_cas(&O, "st_snmp_decresp", &in);
        free(b.p);
        free(pdu.p);
        free(m.p);
        free(p.p);
    }
    for (int k = 0; k < 6000; k++) {
        oidv root = {0};
        if (sg_chance(&g, 3, 4)) {
            const uint32_t D[] = {1, 3, 6, 1, 4, 1, 8072, 9999, 9999, 1};
            oid_set(&root, D, 10);
        } else {
            const uint32_t D[] = {1, 3, 6, 1, 4, 1};
            oid_set(&root, D, 6);
            uint64_t q = sg_below(&g, 4);
            for (uint64_t j = 0; j < q; j++) oid_push(&root, (uint32_t)sg_next(&g));
        }
        bool has_host = sg_chance(&g, 7, 8);
        host_t h = {0};
        if (has_host) hote(&g, &h);
        sb_t hw = {0}, pw = {0}, hp = {0}, al = {0};
        w_host(&hw, &h); /* Host::default() si absent */
        chaines(&g, &pw);
        cat_sb(&hp, &hw);
        cat_sb(&hp, &pw);
        alertes(&g, &hp, &al);
        static const char *const VE[] = {"0.9.1", "1.0.0-rc.1", "é—«x»", ""};
        static const char *const ED[] = {"station", "master"};
        const char *version = SG_PICK(&g, VE);
        const char *edition = SG_PICK(&g, ED);
        uint32_t ticks = (uint32_t)sg_next(&g);
        sb_t base = {0};
        w_oid(&base, &root);
        sb_b(&base, has_host);
        if (has_host) cat_sb(&base, &hw);
        cat_sb(&base, &pw);
        cat_sb(&base, &al);
        sb_xs(&base, version);
        sb_xs(&base, edition);
        sb_u(&base, ticks);
        size_t nobjs = 0;
        oidv *objs = objets(&base, &nobjs);
        sg_txt comm = {0};
        sg_chaine(&g, 8, &comm);
        if (k % 4 == 0) {
            cat_sb(&in, &base);
            sg_cas(&O, "st_snmp_objects", &in);
        }
        for (int j = 0; j < 3; j++) {
            octets p = {0};
            paquet(&g, objs, nobjs, root.a, root.n, &comm, &p);
            cat_sb(&in, &base);
            sb_x(&in, p.p, p.n);
            sg_cas(&O, "st_snmp_answer", &in);
            free(p.p);
        }
        for (size_t j = 0; j < nobjs; j++) free(objs[j].a);
        free(objs);
        free(root.a);
        sg_free(&comm);
        sg_sb_free(&hw);
        sg_sb_free(&pw);
        sg_sb_free(&hp);
        sg_sb_free(&al);
        sg_sb_free(&base);
        host_free(&h);
    }
    sg_free(&s);
    sg_sb_free(&in);
}

/* ---- m_auth.rs --------------------------------------------------------------------------- */
static const bs MDP[8] = {BS("motdepasse"), BS("station-é😀"), BS(""),         BS("x"),
                          BS("12345678"),   BS("Pa$$w0rd:x"),  BS(" espace "), BS("\0nul\0")};

static void ligne(sg_rng *g, const char *pw, size_t pn, uint32_t iters, size_t sel, sg_txt *l)
{
    uint8_t salt[80], out[32];
    sg_bytes(g, salt, sel);
    if (PKCS5_PBKDF2_HMAC(pw, (int)pn, salt, (int)sel, (int)(iters ? iters : 1), EVP_sha256(), 32, out) != 1)
        sg_panne("PBKDF2");
    sg_vide(l);
    sg_catf(l, "pbkdf2-sha256$%u$", iters);
    sg_b64(l, salt, sel);
    sg_cat(l, "$");
    sg_b64(l, out, 32);
}

/* Parties séparées par '$' (au plus 8). */
static size_t parts(const sg_txt *s, const char **p, size_t *n)
{
    size_t k = 0, a = 0;
    for (size_t i = 0; i <= s->n; i++)
        if (i == s->n || s->s[i] == '$') {
            if (k < 8) {
                p[k] = s->s + a;
                n[k] = i - a;
            }
            k++;
            a = i + 1;
        }
    return k;
}

static void alterer(sg_rng *g, sg_txt *s)
{
    switch (sg_below(g, 14)) {
    case 0: {
        static const char *const V[] = {"pbkdf2-sha512", "PBKDF2-SHA256", ""};
        remplacer(s, "pbkdf2-sha256", SG_PICK(g, V), 1);
        break;
    }
    case 1: {
        static const char *const V[] = {"$", "$x", "\n", "  ", "\r\n"};
        sg_cat(s, SG_PICK(g, V));
        break;
    }
    case 2: {
        static const char *const V[] = {" ", "\n", "\t"};
        sg_txt r = {0};
        sg_cat(&r, SG_PICK(g, V));
        sg_cat_n(&r, sg_str(s), s->n);
        sg_free(s);
        *s = r;
        break;
    }
    case 3: {
        const char *p[8];
        size_t n[8];
        if (parts(s, p, n) == 4) {
            static const char *const V[] = {"999", "1000", "10000000", "10000001", "4294967296",
                                            "-5",  "+1000", "",        "0",        "1e3"};
            const char *it = SG_PICK(g, V);
            sg_txt r = {0};
            sg_cat_n(&r, p[0], n[0]);
            sg_catf(&r, "$%s$", it);
            sg_cat_n(&r, p[2], n[2]);
            sg_cat(&r, "$");
            sg_cat_n(&r, p[3], n[3]);
            sg_free(s);
            *s = r;
        }
        break;
    }
    case 4:
        remplacer(s, "=", "", SIZE_MAX);
        break;
    case 5:
        remplacer(s, "+", "-", SIZE_MAX);
        break;
    case 6: {
        size_t n = (size_t)sg_below(g, (uint64_t)s->n + 1);
        s->n = n;
        if (s->s) s->s[n] = 0;
        break;
    }
    case 7: {
        uint64_t n = sg_below(g, 1100) + 900;
        sg_vide(s);
        repeter(s, "x", n);
        break;
    }
    case 8:
        sg_vide(s);
        sg_chaine(g, 20, s);
        break;
    case 9: {
        const char *p[8];
        size_t n[8];
        if (parts(s, p, n) == 4) {
            static const size_t V[] = {31, 33, 0, 32};
            size_t k = SG_PICK(g, V);
            uint8_t b[40];
            sg_bytes(g, b, k);
            sg_txt r = {0};
            sg_cat_n(&r, p[0], n[0]);
            sg_cat(&r, "$");
            sg_cat_n(&r, p[1], n[1]);
            sg_cat(&r, "$");
            sg_cat_n(&r, p[2], n[2]);
            sg_cat(&r, "$");
            sg_b64(&r, b, k);
            sg_free(s);
            *s = r;
        }
        break;
    }
    default:
        break;
    }
}

static void pick_mdp(sg_rng *g, sg_txt *t)
{
    bs m = SG_PICK(g, MDP);
    sg_vide(t);
    sg_cat_n(t, m.s, m.n);
}

static void sha256_hex(const char *p, size_t n, char out[65])
{
    uint8_t h[32];
    SHA256((const uint8_t *)p, n, h);
    for (int k = 0; k < 32; k++) snprintf(out + 2 * k, 3, "%02x", h[k]);
}

static void p_auth(void)
{
    sg_rng g = {0xA07E57};
    sb_t in = {0};
    sg_txt pw = {0}, src = {0}, l = {0}, t = {0};
    for (int k = 0; k < 3000; k++) {
        if (sg_chance(&g, 1, 2))
            pick_mdp(&g, &pw);
        else {
            sg_vide(&pw);
            sg_chaine(&g, 12, &pw);
        }
        static const uint32_t IT[] = {1000, 1000, 1001, 1500, 999};
        static const size_t SEL[] = {16, 16, 8, 64, 7, 65, 12};
        uint32_t iters = SG_PICK(&g, IT);
        size_t sel = SG_PICK(&g, SEL);
        if (sg_chance(&g, 3, 4))
            txt_copy(&src, &pw);
        else
            pick_mdp(&g, &src);
        ligne(&g, sg_str(&src), src.n, iters, sel, &l);
        if (sg_chance(&g, 1, 3)) alterer(&g, &l);
        sb_txt(&in, &l);
        sb_txt(&in, &pw);
        sg_cas(&O, "st_auth_verify", &in);
    }
    for (int k = 0; k < 3000; k++) {
        sg_vide(&t);
        switch (sg_below(&g, 5)) {
        case 0:
            sg_chaine(&g, 20, &t);
            break;
        case 1: {
            static const char *const V[] = {"Basic ", "basic ", "BASIC ", "Basic", "Bearer "};
            sg_cat(&t, SG_PICK(&g, V));
            sg_txt u = {0};
            sg_chaine(&g, 4, &u);
            sg_cat(&u, ":");
            sg_chaine(&g, 6, &u);
            sg_b64(&t, (const uint8_t *)sg_str(&u), u.n);
            sg_free(&u);
            break;
        }
        case 2: {
            size_t n = (size_t)sg_below(&g, 12);
            uint8_t b[12];
            sg_bytes(&g, b, n);
            sg_cat(&t, "Basic ");
            sg_b64(&t, b, n);
            break;
        }
        case 3: {
            static const char *const A[] = {" ", "\t", ""};
            static const char *const B[] = {" ", "=", "", "\xc2\xa0", "\xe3\x80\x80"};
            sg_cat(&t, "Basic ");
            sg_cat(&t, SG_PICK(&g, A));
            sg_txt u = {0};
            sg_chaine(&g, 8, &u);
            sg_b64(&t, (const uint8_t *)sg_str(&u), u.n);
            sg_free(&u);
            sg_cat(&t, SG_PICK(&g, B));
            break;
        }
        default: {
            sg_txt u = {0}, b = {0};
            sg_cat(&u, "u:");
            bs m = SG_PICK(&g, MDP);
            sg_cat_n(&u, m.s, m.n);
            sg_b64(&b, (const uint8_t *)sg_str(&u), u.n);
            while (b.n && b.s[b.n - 1] == '=') b.n--;
            sg_cat(&t, "Basic ");
            sg_cat_n(&t, sg_str(&b), b.n);
            sg_free(&u);
            sg_free(&b);
        }
        }
        sb_txt(&in, &t);
        sg_cas(&O, "st_auth_basic", &in);
    }
    for (int k = 0; k < 300; k++) {
        if (sg_chance(&g, 1, 2))
            pick_mdp(&g, &pw);
        else {
            sg_vide(&pw);
            sg_chaine(&g, 10, &pw);
        }
        sb_txt(&in, &pw);
        sg_cas(&O, "st_auth_hash", &in);
    }
    for (int k = 0; k < 3000; k++) {
        bool has_l = !sg_chance(&g, 1, 8);
        sg_vide(&l);
        if (has_l) sg_chaine(&g, 30, &l);
        sg_vide(&t);
        switch (sg_below(&g, 4)) {
        case 0:
            sg_chaine(&g, 30, &t);
            break;
        case 1:
            sg_cat(&t, "a=b; rtkc_session=");
            sg_chaine(&g, 10, &t);
            sg_cat(&t, "; c=d");
            break;
        case 2: {
            static const char *const A[] = {"", " ", ";", "x=1;", "rtkc_session=;"};
            static const char *const B[] = {"", "tok", "a=b", "é"};
            static const char *const C[] = {"", ";", " ; y=2", "\t"};
            const char *a = SG_PICK(&g, A);
            const char *b = SG_PICK(&g, B);
            const char *c = SG_PICK(&g, C);
            sg_catf(&t, "%srtkc_session=%s%s", a, b, c);
            break;
        }
        default: {
            static const char *const A[] = {"Rtkc_session=y", "rtkc_session=z", ""};
            sg_catf(&t, "rtkc_session = x; %s", SG_PICK(&g, A));
        }
        }
        sg_txt tok = {0};
        sg_chaine(&g, 10, &tok);
        bool https = sg_chance(&g, 1, 2);
        if (has_l)
            sb_txt(&in, &l);
        else
            sb_none(&in);
        sb_txt(&in, &t);
        sb_txt(&in, &tok);
        sb_b(&in, https);
        sg_cas(&O, "st_auth_cookie", &in);
        sg_free(&tok);
    }
    for (int k = 0; k < 400; k++) {
        static const char *const P3[] = {"motdepasse", "station-é😀", "12345678"};
        txt_set(&pw, SG_PICK(&g, P3));
        uint64_t st = sg_below(&g, 6);
        if (st == 0)
            sb_none(&in);
        else if (st == 1)
            sb_xs(&in, "");
        else {
            ligne(&g, sg_str(&pw), pw.n, 1000, 16, &l);
            sb_txt(&in, &l);
        }
        uint64_t n = sg_below(&g, 25) + 1;
        sb_u(&in, n);
        uint64_t tt = 0;
        for (uint64_t j = 0; j < n; j++) {
            switch (sg_below(&g, 5)) {
            case 0:
                break;
            case 1:
                tt += sg_below(&g, 200);
                break;
            case 2:
                tt += sg_below(&g, 5000);
                break;
            case 3:
                tt += sg_below(&g, 61000);
                break;
            default: {
                static const uint64_t V[] = {59999, 60000, 60001, 1};
                tt += SG_PICK(&g, V);
            }
            }
            if (sg_chance(&g, 1, 3))
                txt_copy(&t, &pw);
            else
                pick_mdp(&g, &t);
            sb_u(&in, tt);
            sb_txt(&in, &t);
        }
        sg_cas(&O, "st_auth_check", &in);
    }
    for (int k = 0; k < 600; k++) {
        static const char *const LA[] = {"ligne-a", "ligne-b"};
        char fp[65], fpf[65];
        st_sess_fingerprint(SG_PICK(&g, LA), fp);
        if (sg_chance(&g, 4, 5))
            memcpy(fpf, fp, 65);
        else
            st_sess_fingerprint("autre", fpf);
        uint64_t nt = sg_below(&g, 20);
        sg_txt toks[20] = {0};
        for (uint64_t j = 0; j < nt; j++) {
            sg_catf(&toks[j], "jeton-%d-%llu-", k, (unsigned long long)j);
            sg_chaine(&g, 4, &toks[j]);
        }
        sg_txt ids[20] = {0};
        sj *arr = sg_j(sj_arr());
        for (uint64_t j = 0; j < nt; j++) {
            sj *e = sg_j(sj_obj());
            sg_catf(&ids[j], "%012llx", (unsigned long long)(sg_next(&g) & 0xffffffffffffull));
            char h[65];
            sha256_hex(sg_str(&toks[j]), toks[j].n, h);
            uint64_t a = sg_below(&g, 100);
            uint64_t b = 1 + sg_below(&g, 9);
            char ls[64];
            snprintf(ls, sizeof ls, "29%02llu-0%llu-01T00:00:%02lluZ", (unsigned long long)a, (unsigned long long)b,
                     (unsigned long long)(j % 60));
            sg_txt peer = {0}, agent = {0};
            sg_chaine(&g, 6, &peer);
            sg_chaine(&g, 8, &agent);
            sg_jset(e, "id", sj_strn(sg_str(&ids[j]), ids[j].n));
            sg_jset(e, "token_sha256", sj_str(h));
            sg_jset(e, "created_utc", sj_str("2026-11-01T10:00:00Z"));
            sg_jset(e, "last_seen_utc", sj_str(ls));
            sg_jset(e, "peer", sj_strn(sg_str(&peer), peer.n));
            sg_jset(e, "agent", sj_strn(sg_str(&agent), agent.n));
            sg_jpush(arr, e);
            sg_free(&peer);
            sg_free(&agent);
        }
        sg_txt contenu = {0};
        switch (sg_below(&g, 10)) {
        case 0:
            sg_chaine(&g, 20, &contenu);
            break;
        case 1:
            break;
        default: {
            sj *v = sg_j(sj_obj());
            sg_jset(v, "fingerprint", sj_str(fpf));
            sg_jset(v, "sessions", sj_clone(arr));
            sg_jtexte(&contenu, v, sg_chance(&g, 1, 2));
            sj_free(v);
        }
        }
        sj_free(arr);
        bool present = sg_chance(&g, 9, 10);
        sb_xs(&in, fp);
        sb_b(&in, present);
        sb_txt(&in, &contenu);
        uint64_t nops = sg_below(&g, 8);
        sb_u(&in, nops);
        for (uint64_t j = 0; j < nops; j++) {
            uint64_t op = sg_below(&g, 6);
            sb_u(&in, op);
            switch (op) {
            case 0:
            case 1:
                if (nt && sg_chance(&g, 3, 4)) {
                    sb_txt(&in, &toks[sg_below(&g, nt)]);
                } else {
                    sg_vide(&t);
                    sg_chaine(&g, 30, &t);
                    sb_txt(&in, &t);
                }
                break;
            case 2:
                if (nt && sg_chance(&g, 3, 4))
                    sb_txt(&in, &ids[sg_below(&g, nt)]);
                else
                    sb_xs(&in, "x");
                break;
            case 3:
                break;
            case 4: {
                sg_vide(&t);
                sg_chaine(&g, 5, &t);
                char f2[65];
                st_sess_fingerprint(sg_str(&t), f2);
                sb_xs(&in, f2);
                break;
            }
            default:
                if (nt && sg_chance(&g, 1, 2))
                    sb_txt(&in, &ids[sg_below(&g, nt)]);
                else
                    sb_none(&in);
            }
        }
        sg_cas(&O, "st_auth_sessions", &in);
        for (uint64_t j = 0; j < nt; j++) {
            sg_free(&toks[j]);
            sg_free(&ids[j]);
        }
        sg_free(&contenu);
    }
    sg_free(&pw);
    sg_free(&src);
    sg_free(&l);
    sg_free(&t);
    sg_sb_free(&in);
}

/* ---- m_serde.rs -------------------------------------------------------------------------- */
static const char *const CLES[13] = {"password", "text", "pipeline", "index",      "path",  "id",  "all",
                                     "x",        "",     "passé",    "in_service", "level", "todo"};

static void valeur(sg_rng *g, unsigned prof, sg_txt *s)
{
    switch (sg_below(g, prof > 2 ? 8 : 10)) {
    case 0:
        sg_cat(s, "null");
        break;
    case 1: {
        static const char *const V[] = {"true", "false", "tru", "nul", "fals", "truex"};
        sg_cat(s, SG_PICK(g, V));
        break;
    }
    case 2: {
        sg_txt c = {0};
        sg_chaine(g, 8, &c);
        json_str(s, sg_str(&c), c.n);
        sg_free(&c);
        break;
    }
    case 3: {
        static const char *const V[] = {"0",
                                        "-0",
                                        "1",
                                        "-1",
                                        "18446744073709551615",
                                        "18446744073709551616",
                                        "-9223372036854775808",
                                        "-9223372036854775809",
                                        "1.5",
                                        "1e3",
                                        "1E-2",
                                        "-0.0",
                                        "1e400",
                                        "-1e400",
                                        "1e-400",
                                        "01",
                                        "1.",
                                        "-",
                                        "1e",
                                        "1e+",
                                        ".5",
                                        "2.5e",
                                        "123456789012345678901234567890",
                                        "1e2147483648",
                                        "0e99999999999",
                                        "-1e-99999999999"};
        sg_cat(s, SG_PICK(g, V));
        break;
    }
    case 4: {
        static const char *const V[] = {"\"\\u00e9\"",      "\"\\ud83d\\ude00\"", "\"\\ud83d\"",
                                        "\"\\ude00\"",      "\"\\x\"",            "\"a\nb\"",
                                        "\"\\u12\"",        "\"é\"",              "\"\\/\\b\\f\\n\\r\\t\"",
                                        "\"\\ud83dx\"",     "\"\\ud83d\\u0041\""};
        sg_cat(s, SG_PICK(g, V));
        break;
    }
    case 5:
        sg_catf(s, "%lld", (long long)(int64_t)sg_next(g));
        break;
    case 6:
        sg_catf(s, "%llu", (unsigned long long)sg_below(g, 100));
        break;
    case 7:
        f64_debug(s, sg_f64_in(g, 1e6));
        break;
    case 8: {
        uint64_t n = sg_below(g, 3);
        sg_cat(s, "[");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(s, ",");
            valeur(g, prof + 1, s);
        }
        sg_cat(s, "]");
        break;
    }
    default: {
        uint64_t n = sg_below(g, 3);
        sg_cat(s, "{");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(s, ",");
            sg_catf(s, "\"%s\":", SG_PICK(g, CLES));
            valeur(g, prof + 1, s);
        }
        sg_cat(s, "}");
    }
    }
}

static void corps(sg_rng *g, sg_txt *s)
{
    sg_vide(s);
    switch (sg_below(g, 10)) {
    case 0:
        valeur(g, 0, s);
        break;
    case 1: {
        uint64_t n = sg_below(g, 4);
        sg_cat(s, "[");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(s, ",");
            valeur(g, 1, s);
        }
        sg_cat(s, "]");
        break;
    }
    default: {
        uint64_t n = sg_below(g, 5);
        sg_cat(s, "{");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(s, ",");
            sg_txt key = {0};
            if (sg_chance(g, 1, 8)) {
                sg_txt c = {0};
                sg_chaine(g, 4, &c);
                json_str(&key, sg_str(&c), c.n);
                sg_free(&c);
            } else {
                sg_catf(&key, "\"%s\"", SG_PICK(g, CLES));
            }
            static const char *const SP[] = {"", " ", "\n", "\t", "\r\n "};
            const char *sp = SG_PICK(g, SP);
            sg_cat(s, sp);
            sg_cat_n(s, sg_str(&key), key.n);
            sg_cat(s, sp);
            sg_cat(s, ":");
            sg_cat(s, sp);
            valeur(g, 1, s);
            sg_free(&key);
        }
        sg_cat(s, "}");
    }
    }
    if (sg_chance(g, 1, 4)) {
        static const char *const A[] = {"", " ", "\n\n"};
        static const char *const B[] = {"", " ", "\n", "x", " {}", ",", "]"};
        const char *a = SG_PICK(g, A);
        const char *b = SG_PICK(g, B);
        sg_txt r = {0};
        sg_cat(&r, a);
        sg_cat_n(&r, sg_str(s), s->n);
        sg_cat(&r, b);
        sg_free(s);
        *s = r;
    }
    uint64_t m = sg_below(g, 8);
    if (m == 0 && s->n) {
        size_t k = (size_t)sg_below(g, s->n);
        s->n = k;
        s->s[k] = 0;
    } else if (m == 1 && s->n) {
        size_t i = (size_t)sg_below(g, s->n);
        static const uint8_t V[] = {'"', ',', '}', ']', '\\', 0xff, '0', ':', '\n', 0x01, '{', '['};
        s->s[i] = (char)SG_PICK(g, V);
    } else if (m == 2) {
        size_t i = (size_t)sg_below(g, (uint64_t)s->n + 1);
        static const bs V[] = {BS(","), BS("\xc3"), BS("\xe9"), BS("\":1"), BS("}"), BS(" "), BS("\n")};
        bs ins = SG_PICK(g, V);
        sg_txt r = {0};
        sg_cat_n(&r, sg_str(s), i);
        sg_cat_n(&r, ins.s, ins.n);
        sg_cat_n(&r, sg_str(s) + i, s->n - i);
        sg_free(s);
        *s = r;
    }
}

static void p_serde(void)
{
    sg_rng g = {0x5E7DE};
    sb_t in = {0};
    sg_txt b = {0};
    static const char *const NOMS[5] = {"st_serde_login", "st_serde_report", "st_serde_delete", "st_serde_ssr",
                                        "st_serde_logout"};
    for (int k = 0; k < 30000; k++) {
        corps(&g, &b);
        sb_txt(&in, &b);
        sg_cas(&O, NOMS[k % 5], &in);
    }
    sg_free(&b);
    sg_sb_free(&in);
}

/* ---- m_notify.rs ------------------------------------------------------------------------- */
static const char *const SMTP[22] = {
    "smtps://smtp.example.org:465", "smtp://smtp.example.org:587", "smtp://127.0.0.1:25", "smtp://localhost",
    "smtp://[::1]:25",              "smtps://[2001:db8::1]:465",   "smtp://user@host:587", "smtp://host/x",
    "smtp://host:0",                "smtp://host:65536",           "smtp://host:abc",     "smtp://",
    "smtps:///",                    "http://host",                 "smtp://host:587/",    "smtp://host :587",
    "smtp://h\xc2\xa0x",            "SMTP://host",                 "smtp://host:+25",     "smtp://a:b:25",
    "smtp://host:",                 "smtp://[::1]"};
static const char *const URLS[16] = {"https://ntfy.sh/ma-station",
                                     "https://ntfy.sh",
                                     "https://ntfy.sh/",
                                     "http://192.168.1.10/alertes/x",
                                     "https://u:p@ntfy.sh/a",
                                     "ftp://x/y",
                                     "https:///x",
                                     "https://ntfy.sh/a b",
                                     "https://hook.example/x",
                                     "http://",
                                     "https://h/\xe3\x80\x80",
                                     "HTTPS://ntfy.sh/x",
                                     "https://a/b/c/",
                                     "https://a//",
                                     "http://h:80/t/u",
                                     "https://@/x"};
static const char *const NADR[12] = {"moi@example.org",
                                     "a@b.c",
                                     "x@.fr",
                                     "@d.fr",
                                     "a@bfr",
                                     " moi@example.org ",
                                     "a b@c.d",
                                     "a@b.c,d@e.f",
                                     "a@b.c, d@e.f, g@h.i",
                                     "a@b.c,d@e.f,g@h.i,j@k.l",
                                     "",
                                     ","};

static void opt(sg_rng *g, const char *const *v, size_t n, sb_t *w)
{
    if (sg_chance(g, 1, 2)) {
        if (sg_chance(g, 1, 5)) {
            sg_txt t = {0};
            sg_chaine(g, 10, &t);
            sb_txt(w, &t);
            sg_free(&t);
        } else {
            sb_xs(w, v[sg_below(g, n)]);
        }
    } else {
        sb_none(w);
    }
}

static void p_notify(void)
{
    sg_rng g = {0x707F};
    sb_t in = {0};
    sg_txt t = {0};
    for (int k = 0; k < 4000; k++) {
        sg_vide(&t);
        if (sg_chance(&g, 1, 4))
            sg_chaine(&g, 12, &t);
        else
            sg_cat(&t, SG_PICK(&g, SMTP));
        sb_txt(&in, &t);
        sg_cas(&O, "st_ntf_smtp", &in);
    }
    for (int k = 0; k < 3000; k++) {
        sg_vide(&t);
        if (sg_chance(&g, 1, 4))
            sg_chaine(&g, 12, &t);
        else
            sg_cat(&t, SG_PICK(&g, URLS));
        static const char *const W[] = {"ntfy", "webhook", "é"};
        sb_xs(&in, SG_PICK(&g, W));
        sb_txt(&in, &t);
        sg_cas(&O, "st_ntf_url", &in);
    }
    for (int k = 0; k < 8000; k++) {
        /* Champs dans l'ordre de NotifyConfig ; entrée : les sept textes, puis les fichiers. */
        sb_t tx[7] = {0};
        opt(&g, URLS, 16, &tx[0]);
        bool f_ntfy = sg_chance(&g, 1, 4);
        opt(&g, URLS, 16, &tx[1]);
        bool f_hook = sg_chance(&g, 1, 4);
        static const char *const TG[] = {"123456", "-100200300", "", "12a", "-", "--5", "٣"};
        opt(&g, TG, SG_N(TG), &tx[2]);
        bool f_tg = sg_chance(&g, 1, 2);
        opt(&g, NADR, 12, &tx[3]);
        opt(&g, SMTP, 22, &tx[4]);
        static const char *const EU[] = {"moi@example.org", "compte", "a@b"};
        opt(&g, EU, SG_N(EU), &tx[5]);
        bool f_pw = sg_chance(&g, 1, 3);
        opt(&g, NADR, 12, &tx[6]);
        static const char *const ML[] = {"info", "warning", "critical", "debug", "Warning"};
        const char *ml = SG_PICK(&g, ML);
        static const uint64_t Q[] = {0, 300, 86400, 86401, UINT64_MAX};
        uint64_t q = SG_PICK(&g, Q);
        bool res = sg_chance(&g, 1, 2);
        for (int j = 0; j < 7; j++) {
            cat_sb(&in, &tx[j]);
            sg_sb_free(&tx[j]);
        }
        sb_b(&in, f_ntfy);
        sb_b(&in, f_hook);
        sb_b(&in, f_tg);
        sb_b(&in, f_pw);
        sb_xs(&in, ml);
        sb_u(&in, q);
        sb_b(&in, res);
        sg_cas(&O, "st_ntf_validate", &in);
    }
    for (int k = 0; k < 3000; k++) {
        static const char *const ML[] = {"info", "warning", "critical", "x"};
        static const uint64_t Q[] = {0, 1, 5, 300};
        static const char *const ST[] = {"Base", "é «x»", ""};
        const char *ml = SG_PICK(&g, ML);
        uint64_t q = SG_PICK(&g, Q);
        bool res = sg_chance(&g, 1, 2);
        const char *station = SG_PICK(&g, ST);
        sb_xs(&in, ml);
        sb_u(&in, q);
        sb_b(&in, res);
        sb_xs(&in, station);
        uint64_t n = sg_below(&g, 20) + 1;
        sb_u(&in, n);
        uint64_t tt = 0;
        for (uint64_t j = 0; j < n; j++) {
            static const uint64_t DT[] = {0, 100, 999, 1000, 4999, 5000, 300000, 299999};
            tt += SG_PICK(&g, DT);
            static const char *const EV[] = {"raised", "changed", "resolved", "test", "start", "restart"};
            static const char *const KE[] = {"temp", "disk", "input:base", "x"};
            static const char *const LV[] = {"info", "warning", "critical", "", "debug"};
            const char *ev = SG_PICK(&g, EV);
            const char *ke = SG_PICK(&g, KE);
            const char *lv = SG_PICK(&g, LV);
            sg_vide(&t);
            sg_chaine(&g, 12, &t);
            sb_u(&in, tt);
            sb_xs(&in, ev);
            sb_xs(&in, ke);
            sb_xs(&in, lv);
            sb_txt(&in, &t);
            uint64_t ne = sg_below(&g, 3);
            sg_txt errs[3] = {0};
            for (uint64_t e = 0; e < ne; e++) sg_chaine(&g, 8, &errs[e]);
            bool big = sg_chance(&g, 1, 20);
            uint64_t blen = big ? 16 * 1024 - sg_below(&g, 120) : 0;
            sb_b(&in, big);
            sb_u(&in, ne);
            if (big) sb_u(&in, blen);
            for (uint64_t e = 0; e < ne; e++) {
                sb_txt(&in, &errs[e]);
                sg_free(&errs[e]);
            }
        }
        sg_cas(&O, "st_ntf_admit", &in);
    }
    sg_free(&t);
    sg_sb_free(&in);
}

/* ---- m_pairing.rs ------------------------------------------------------------------------ */
static void p_pairing(void)
{
    static const char *const AD[30] = {"192.0.2.8:8443",
                                       "https://192.0.2.8:8443",
                                       "https://192.0.2.8:8443/",
                                       "http://hub.local",
                                       "hub.local",
                                       "https://hub.example:443",
                                       "https://u:p@hub/x",
                                       "https://hub/chemin",
                                       "https://hub?x=1",
                                       "https://hub#f",
                                       "  https://HUB.Example.  ",
                                       "",
                                       "   ",
                                       "https://",
                                       "ftp://hub",
                                       "https://[::1]:8443",
                                       "[fe80::1]:8443",
                                       "https://xn--bcher-kva.example",
                                       "https://bücher.example",
                                       "https://300.1.1.1",
                                       "https://1.2.3.4:99999",
                                       "https://hub:0",
                                       "hub.local:8443/",
                                       "https://hub/%2e",
                                       "https://0x7f.1",
                                       "HTTPS://hub",
                                       "https://hub:8443/./",
                                       "https://a b",
                                       "https://ex%41mple.org",
                                       "file:///etc/x"};
    sg_rng g = {0x9A112};
    sb_t in = {0};
    sg_txt s = {0};
    for (int k = 0; k < 6000; k++) {
        sg_vide(&s);
        switch (sg_below(&g, 4)) {
        case 0:
            sg_chaine(&g, 16, &s);
            break;
        case 1: {
            static const char *const SUF[] = {"", "/", ":1", "x", "?", "#"};
            sg_cat(&s, SG_PICK(&g, AD));
            sg_cat(&s, SG_PICK(&g, SUF));
            break;
        }
        default:
            sg_cat(&s, SG_PICK(&g, AD));
        }
        sb_txt(&in, &s);
        sg_cas(&O, "st_pair_norm", &in);
    }
    sg_free(&s);
    sg_sb_free(&in);
}

/* ---- m_pipeline.rs ----------------------------------------------------------------------- */
typedef struct {
    octets b;
    size_t n;
} bits_t;
static void bits_u(bits_t *w, uint64_t v, size_t k)
{
    for (size_t i = k; i-- > 0;) {
        if (w->n % 8 == 0) oc_ch(&w->b, 0);
        if ((v >> i) & 1) w->b.p[w->b.n - 1] |= (uint8_t)(0x80 >> (w->n % 8));
        w->n++;
    }
}

static void msm(sg_rng *g, uint16_t t, uint16_t station, uint32_t epoch, octets *out)
{
    bits_t w = {0};
    bits_u(&w, t, 12);
    bits_u(&w, station, 12);
    bits_u(&w, epoch, 30);
    bits_u(&w, sg_below(g, 2), 1);
    bits_u(&w, 0, 18);
    uint64_t nsat = sg_below(g, 9), sats = 0;
    for (uint64_t k = 0; k < nsat; k++) sats |= 1ull << sg_below(g, 64);
    uint64_t nsig = sg_below(g, 4) + 1, sigs = 0;
    for (uint64_t k = 0; k < nsig; k++) sigs |= 1ull << sg_below(g, 32);
    bits_u(&w, sats, 64);
    bits_u(&w, sigs, 32);
    size_t ncell = (size_t)__builtin_popcountll(sats) * (size_t)__builtin_popcountll(sigs);
    if (ncell <= 64) {
        uint64_t v = sg_next(g);
        uint64_t mask = ncell == 64 ? UINT64_MAX : (1ull << ncell) - 1;
        bits_u(&w, v & mask, ncell);
    }
    *out = w.b;
    size_t k = (size_t)sg_below(g, 6);
    oc_bytes(g, out, k);
}

static void rtcm_str(gc_rtcm_str *d, const char *s) { gc_rtcm_str_set(d, s, strlen(s)); }

static void trame(sg_rng *g, octets *raw)
{
    uint16_t r = (uint16_t)sg_below(g, 4096);
    const uint16_t ST[] = {0, 1, 4095, 2003, r};
    uint16_t station = SG_PICK(g, ST);
    octets pl = {0};
    uint8_t buf[256];
    size_t len = 0;
    uint64_t m = sg_below(g, 10);
    if (m <= 2) {
        static const uint16_t T[] = {1074, 1077, 1084, 1087, 1094, 1097, 1124, 1127, 1117, 1137, 1071};
        uint16_t t = SG_PICK(g, T);
        uint32_t a = (uint32_t)sg_below(g, 604800000);
        uint32_t b = (uint32_t)sg_next(g) & 0x3fffffffu;
        const uint32_t E[] = {a, 1000, 2000, 1000, b};
        uint32_t e = SG_PICK(g, E);
        msm(g, t, station, e, &pl);
    } else if (m == 3) {
        gc_station_position p = {0};
        static const uint16_t MT[] = {1005, 1006};
        p.msg_type = SG_PICK(g, MT);
        p.station_id = station;
        p.gps = true;
        p.glonass = sg_chance(g, 1, 2);
        p.galileo = true;
        static const double X[] = {4201000.5, 0.0, 6378137.0, -1.0, 1000000.0, 4201000.123};
        static const double Y[] = {177000.25, 0.0, 12.5};
        static const double Z[] = {4779000.75, 0.0, -10.0};
        p.x = SG_PICK(g, X);
        p.y = SG_PICK(g, Y);
        p.z = SG_PICK(g, Z);
        if (sg_chance(g, 1, 2)) {
            static const double H[] = {0.0, 1.5, 0.1234};
            p.has_antenna_height = true;
            p.antenna_height = SG_PICK(g, H);
        }
        if (gc_encode_1005(&p, buf, sizeof buf, &len) != 0) sg_panne("encode_1005");
        oc_cat(&pl, buf, len);
    } else if (m == 4) {
        gc_receiver_info ri = {0};
        static const char *const AN[] = {"TRM59800.00     NONE", "", "LEIAR25.R4      LEIT"};
        static const char *const AS[] = {"", "5111354062"};
        static const char *const RC[] = {"SEPT POLARX5", "", "u-blox ZED-F9P"};
        static const char *const FW[] = {"5.6.0", "HPG 1.32"};
        static const char *const RS[] = {"", "3014248"};
        ri.station_id = station;
        rtcm_str(&ri.antenna, SG_PICK(g, AN));
        ri.antenna_setup_id = (uint8_t)sg_below(g, 4);
        rtcm_str(&ri.antenna_serial, SG_PICK(g, AS));
        rtcm_str(&ri.receiver, SG_PICK(g, RC));
        rtcm_str(&ri.firmware, SG_PICK(g, FW));
        rtcm_str(&ri.receiver_serial, SG_PICK(g, RS));
        if (gc_encode_1033(&ri, buf, sizeof buf, &len) != 0) sg_panne("encode_1033");
        oc_cat(&pl, buf, len);
    } else if (m == 5) {
        gc_glonass_bias gb = {0};
        gb.station_id = station;
        gb.aligned = sg_chance(g, 1, 2);
        if (gc_encode_1230(&gb, buf, sizeof buf, &len) != 0) sg_panne("encode_1230");
        oc_cat(&pl, buf, len);
    } else if (m == 6) {
        bits_t w = {0};
        static const uint16_t T[] = {1007, 1008, 1019, 1020, 1042, 1045, 1046, 4072, 1013, 1230};
        bits_u(&w, SG_PICK(g, T), 12);
        bits_u(&w, station, 12);
        pl = w.b;
        size_t k = (size_t)sg_below(g, 30);
        oc_bytes(g, &pl, k);
    } else if (m == 7) {
        size_t k = (size_t)sg_below(g, 3);
        oc_bytes(g, &pl, k);
    } else {
        bits_t w = {0};
        static const uint16_t T[] = {1004, 1012, 1001, 1002, 1009, 1010};
        bits_u(&w, SG_PICK(g, T), 12);
        bits_u(&w, station, 12);
        pl = w.b;
        size_t k = (size_t)sg_below(g, 20) + 3;
        oc_bytes(g, &pl, k);
    }
    uint8_t fr[1100];
    size_t fl = 0;
    if (gc_encode_frame(pl.p ? pl.p : (const uint8_t *)"", pl.n, fr, sizeof fr, &fl) != 0) sg_panne("encode_frame");
    raw->n = 0;
    oc_cat(raw, fr, fl);
    free(pl.p);
}

static void config(sg_rng *g, sg_txt *s)
{
    sg_vide(s);
    sg_cat(s, "[[pipeline]]\nid = \"base\"\n");
    switch (sg_below(g, 4)) {
    case 0:
        sg_cat(s, "[pipeline.filter]\ndrop_types = [1230]\n");
        break;
    case 1:
        sg_cat(s, "[pipeline.filter]\nkeep_types = [1005, 1006, 1033, 1077, 1087, 1127]\n");
        break;
    default:
        break;
    }
    if (sg_chance(g, 4, 5)) {
        static const int SI[] = {0, 1, 4095, 17, 2003};
        sg_catf(s, "[pipeline.station]\nstation_id = %d\n", SG_PICK(g, SI));
        if (sg_chance(g, 3, 4)) {
            static const char *const X[] = {"4201000.5", "4201010.0", "0.0"};
            static const char *const Y[] = {"177000.25", "177001.5"};
            static const char *const Z[] = {"4779000.75", "4779002.0"};
            const char *x = SG_PICK(g, X);
            const char *y = SG_PICK(g, Y);
            const char *z = SG_PICK(g, Z);
            sg_catf(s, "ecef = [%s, %s, %s]\n", x, y, z);
        }
        if (sg_chance(g, 1, 2)) {
            static const char *const H[] = {"0.0", "1.5", "0.0815"};
            sg_catf(s, "antenna_height_m = %s\n", SG_PICK(g, H));
        }
        if (sg_chance(g, 1, 2)) {
            static const char *const A[] = {"TRM59800.00     NONE", "ADVNULLANTENNA", "é"};
            sg_catf(s, "antenna = \"%s\"\n", SG_PICK(g, A));
        }
        if (sg_chance(g, 1, 3)) sg_cat(s, "antenna_serial = \"12345\"\n");
        if (sg_chance(g, 1, 3)) sg_cat(s, "receiver = \"SEPT MOSAIC-X5\"\nfirmware = \"4.14.4\"\n");
        if (sg_chance(g, 1, 4)) sg_cat(s, "receiver_serial = \"99\"\n");
        if (sg_chance(g, 1, 2)) {
            static const int IE[] = {0, 1, 5, 10};
            sg_catf(s, "inject_every_s = %d\n", SG_PICK(g, IE));
        }
        if (sg_chance(g, 1, 3)) sg_cat(s, "glonass_biases = \"aligned\"\n");
        if (sg_chance(g, 1, 2)) {
            static const char *const A[] = {"1.2", "0.0", "-3.5"};
            static const char *const B[] = {"0.5", "0.0"};
            static const char *const C[] = {"66.3", "120.0"};
            const char *a = SG_PICK(g, A);
            const char *b = SG_PICK(g, B);
            const char *c = SG_PICK(g, C);
            sg_catf(s, "antenna_pco_l1_neu_mm = [%s, %s, %s]\n", a, b, c);
        }
    }
    sg_cat(s, "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n");
    uint64_t no = sg_below(g, 3) + 1;
    for (uint64_t k = 0; k < no; k++) {
        sg_catf(s, "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"127.0.0.1\"\nport = 9\nmountpoint = \"M%llu\"\n",
                (unsigned long long)k);
        if (sg_chance(g, 1, 2)) sg_cat(s, "antenna = \"null\"\n");
        switch (sg_below(g, 4)) {
        case 0:
            sg_cat(s, "drop_types = [1033]\n");
            break;
        case 1:
            sg_cat(s, "keep_types = [1005, 1006, 1007, 1008, 1033, 1077]\n");
            break;
        default:
            break;
        }
    }
}

static void p_pipeline(void)
{
    sg_rng g = {0x919E11E};
    sb_t in = {0};
    sg_txt toml = {0};
    for (int k = 0; k < 4000; k++) {
        config(&g, &toml);
        sb_txt(&in, &toml);
        uint64_t n = sg_below(&g, 40) + 1;
        sb_u(&in, n);
        int64_t now = 1763700000000 + (int64_t)sg_below(&g, 1ull << 30);
        for (uint64_t j = 0; j < n; j++) {
            static const int64_t DT[] = {0, 1, 500, 1000, 2999, 3000, 3001, 5000, 10000, 15000, 60000};
            now += SG_PICK(&g, DT);
            uint64_t op = sg_below(&g, 10);
            sb_u(&in, op);
            sb_i(&in, now);
            if (op <= 6) {
                octets raw = {0};
                trame(&g, &raw);
                sb_x(&in, raw.p, raw.n);
                free(raw.p);
            } else if (op == 9) {
                sb_u(&in, sg_below(&g, 3));
            }
        }
        sg_cas(&O, "st_pipe_proc", &in);
    }
    sg_free(&toml);
    sg_sb_free(&in);
}

/* ---- m_mail.rs --------------------------------------------------------------------------- */
static const char *const MBOUTS[40] = {
    "a", "b", "Z",  "0",  "9", ".", ".", "@", "@", "<", ">", "\"", "\\", " ", " ", "\t", ",", "é", "中", "\xe3\x80\x80",
    "\xc2\xa0", "(", ")", "[", "]", ":", ";", "!", "#", "-", "_", "=", "?", "\x01", "\x7f", "ﬁ", "Ａ", "x", "\xc2\x85",
    "'"};
static const char *const ADR[24] = {"moi@example.org",
                                    "a@b.c",
                                    "Base <base@exemple.fr>",
                                    "\"Jean Dupont\" <jd@ex.fr>",
                                    "a.b@c.d",
                                    "été@exemple.fr",
                                    "x@été.fr",
                                    "a@[127.0.0.1]",
                                    "a@127.0.0.1",
                                    "a@b",
                                    "a@b.c, d@e.f",
                                    "  a@b.c  ",
                                    "a..b@c.d",
                                    "\"a b\"@c.d",
                                    "a@-b.c",
                                    "a@b-.c",
                                    "a@B.C",
                                    "x@ÉTÉ.fr",
                                    "Moi<moi@ex.fr>",
                                    "\"\"<a@b.c>",
                                    "a b c <a@b.c>",
                                    "a.<a@b.c>",
                                    "a@xn--t-bga.fr",
                                    "\"q\\\"x\" <a@b.c>"};
static const char *const ADR_Q[26] = {"\"d \"@d",
                                      "\"\\\"x\\\"\"@y",
                                      "\"\\\".\\\"\"@A",
                                      "\"a b\"@example.com",
                                      "\"john..doe\"@example.com",
                                      "\"abc\"@example.com",
                                      "<\"a b\"@c.d>",
                                      "K. <\"a b\"@c.d>",
                                      "\"Q, R\" <  \"x y\"@e.f>",
                                      "  \"abc\"@ex.fr",
                                      "\"a\tb\"@c.d",
                                      "\"a\".\"b\"@c.d",
                                      "\"a\\ b\"@c.d",
                                      "\"é è\"@c.d",
                                      "\"a\"@c.d, x@e.f",
                                      "\"\xc2\xa0\"@c.d",
                                      "x@exa\xc2\xa0mple.com",
                                      "\"some\xe3\x80\x80thing\"@x.y",
                                      "some\xe2\x80\xa8thing@x.y",
                                      "\"a  b\"@c.d",
                                      "Nom <\t\"a\"@c.d>",
                                      "\"\"@c.d",
                                      "\" \"@c.d",
                                      "\"a\xc2\x85\"@c.d",
                                      "a@[192.0.2.1\xc2\xa0]",
                                      "\"a\\\"b\" <\"c d\"@e.f>"};

/* Longueur en octets du caractère UTF-8 qui commence en p (texte valide). */
static size_t u8len(unsigned char c) { return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4; }

static void adresse(sg_rng *g, sg_txt *s)
{
    sg_vide(s);
    switch (sg_below(g, 5)) {
    case 0:
        sg_cat(s, SG_PICK(g, ADR));
        return;
    case 4:
        sg_cat(s, SG_PICK(g, ADR_Q));
        return;
    case 1: {
        uint64_t n = sg_below(g, 14) + 1;
        for (uint64_t k = 0; k < n; k++) sg_cat(s, SG_PICK(g, MBOUTS));
        return;
    }
    case 2: {
        const char *base = SG_PICK(g, ADR);
        size_t nb = strlen(base), nc = 0;
        for (size_t i = 0; i < nb; i += u8len((unsigned char)base[i])) nc++;
        size_t k = (size_t)sg_below(g, (uint64_t)nc + 1);
        const char *b = SG_PICK(g, MBOUTS);
        size_t i = 0;
        for (size_t c = 0; c < k; c++) i += u8len((unsigned char)base[i]);
        sg_cat_n(s, base, i);
        sg_cat(s, b);
        sg_cat(s, base + i);
        return;
    }
    default: {
        static const char *const U[] = {"a", "é", ".", "+", "x", "\"", "1", "Ａ"};
        static const char *const D[] = {"b", ".", "-", "é", "c", "9", "ﬁ", "Ü", "_"};
        static const char *const N[] = {"Jo", " ", "é", ".", "\"", ",", "9"};
        sg_txt user = {0}, dom = {0}, name = {0};
        uint64_t nu = sg_below(g, 6) + 1;
        for (uint64_t k = 0; k < nu; k++) sg_cat(&user, SG_PICK(g, U));
        uint64_t nd = sg_below(g, 8) + 1;
        for (uint64_t k = 0; k < nd; k++) sg_cat(&dom, SG_PICK(g, D));
        if (sg_chance(g, 1, 2)) {
            uint64_t nn = sg_below(g, 5);
            for (uint64_t k = 0; k < nn; k++) sg_cat(&name, SG_PICK(g, N));
            sg_cat(&name, " <");
        }
        sg_cat_n(s, sg_str(&name), name.n);
        sg_cat_n(s, sg_str(&user), user.n);
        sg_cat(s, "@");
        sg_cat_n(s, sg_str(&dom), dom.n);
        if (name.n) sg_cat(s, ">");
        sg_free(&user);
        sg_free(&dom);
        sg_free(&name);
    }
    }
}

static const char *const LIGNES[46] = {"250 OK\r\n",
                                       "250-essai\r\n",
                                       "250 8BITMIME\r\n",
                                       "250-AUTH PLAIN LOGIN\r\n",
                                       "250-STARTTLS\r\n",
                                       "550 5.1.1 non\r\n",
                                       "550-5.1.1 a\r\n",
                                       "421 4.3.0 occupé\r\n",
                                       "354 suite\r\n",
                                       "334 VXNlcm5hbWU6\r\n",
                                       "250 SMTPUTF8\r\n",
                                       "250-  \r\n",
                                       "250-\r\n",
                                       "220 \r\n",
                                       "2",
                                       "25",
                                       "250",
                                       "250 ",
                                       "250 x",
                                       "250 x\r",
                                       "x50 x\r\n",
                                       "260 a\r\n",
                                       "250\xe3\x80\x80x\r\n",
                                       "250-AUTH XOAUTH2 CRAM-MD5\r\n",
                                       "250 é\r\n",
                                       "550 5.1.1  b\r\n",
                                       "250\r\n",
                                       "550\r\n",
                                       "250\r",
                                       "250x\r\n",
                                       "250\n",
                                       "250-a\n",
                                       "250 b\n",
                                       "250 \r\r\n",
                                       "250-\t\r\n",
                                       "250-   \r\n",
                                       "250-AUTH\xe3\x80\x80PLAIN\r\n",
                                       "251 b\r\n",
                                       "250-8BITMIME\r\n",
                                       "c\r\n",
                                       "250-starttls\r\n",
                                       "250 Auth plain\r\n",
                                       "250-auth Login xoauth2\r\n",
                                       "250 8bitmime\r\n",
                                       "250-SmtpUtf8\r\n",
                                       "250-StartTLS\r\n"};

static void reponse_flux(sg_rng *g, sg_txt *v)
{
    switch (sg_below(g, 12)) {
    case 0: {
        uint64_t n;
        if (sg_chance(g, 1, 25)) {
            static const uint64_t V[] = {99990, 99994, 99995, 99996, 100000, 150000};
            n = SG_PICK(g, V);
        } else {
            static const uint64_t V[] = {999, 1000, 1001, 1500, 5000};
            n = SG_PICK(g, V);
        }
        sg_cat(v, sg_chance(g, 1, 2) ? "250 " : "250-");
        repeter(v, "x", n);
        if (sg_chance(g, 4, 5)) sg_cat(v, "\r\n");
        if (sg_chance(g, 1, 2)) sg_cat(v, "250 fin\r\n");
        break;
    }
    case 1: {
        uint64_t n;
        if (sg_chance(g, 1, 25)) {
            static const uint64_t V[] = {14284, 14285, 14286, 20000};
            n = SG_PICK(g, V);
        } else {
            static const uint64_t V[] = {10, 1000};
            n = SG_PICK(g, V);
        }
        repeter(v, "250-a\r\n", n);
        sg_cat(v, "250 b\r\n");
        break;
    }
    case 2: {
        static const bs V[] = {BS("\xff"),         BS("\xc3"),         BS("\xc3("),        BS("\xe2\x82"), BS("\xe0\x80\x80"),
                               BS("\xed\xa0\x80"), BS("\xf0\x9f\x98"), BS("\xf4\x90\x80\x80"), BS("\xc0\xaf")};
        sg_cat(v, "250-");
        bs b = SG_PICK(g, V);
        sg_cat_n(v, b.s, b.n);
        sg_cat(v, "x\r\n250 8BITMIME\r\n");
        break;
    }
    case 3: {
        static const char *const V[] = {"250-essai\r\n250-   \r\n250 8BITMIME\r\n",
                                        "250-essai\r\n250 \r\r\n",
                                        "250\r\n",
                                        "250-essai\r\n250\r\n",
                                        "250-essai\r\n250-\t \r\n250-\r\n250 STARTTLS\r\n",
                                        "250 \r\n"};
        sg_cat(v, SG_PICK(g, V));
        break;
    }
    default: {
        uint64_t n = sg_below(g, 5) + 1;
        for (uint64_t k = 0; k < n; k++) sg_cat(v, SG_PICK(g, LIGNES));
        if (sg_chance(g, 1, 5)) sg_chaine(g, 6, v);
    }
    }
}

static void p_mail(void)
{
    sg_rng g = {0x3A11};
    sb_t in = {0};
    sg_txt s = {0};
    for (int k = 0; k < 5000; k++) {
        if (sg_chance(&g, 1, 6)) {
            sg_vide(&s);
            sg_chaine(&g, 14, &s);
        } else {
            adresse(&g, &s);
        }
        sb_txt(&in, &s);
        sg_cas(&O, "st_mail_mbox", &in);
    }
    static const char *const TITRES[10] = {
        "Station de RTK Community Base",
        "Station : mot de passe oublié",
        "",
        "T",
        "Station de RTK Community é «x» très long nom de station pour plier l'en-tête",
        ("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA \t "
         "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB \t"),
        "\t BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB",
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA \t\t \t BB",
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\t",
        "a \t b \t c \t d \t e \t f \t g \t h \t i \t j \t k \t l \t m \t n \t o \t p \t q \t r"};
    sg_txt from = {0}, to = {0}, title = {0}, body = {0};
    for (int k = 0; k < 4000; k++) {
        if (sg_chance(&g, 3, 4))
            txt_set(&from, SG_PICK(&g, ADR));
        else
            adresse(&g, &from);
        sg_vide(&to);
        switch (sg_below(&g, 4)) {
        case 0:
            sg_cat(&to, "proprio@exemple.fr, aide@exemple.fr");
            break;
        case 1: {
            uint64_t n = sg_below(&g, 4);
            for (uint64_t j = 0; j < n; j++) {
                if (j) sg_cat(&to, ",");
                adresse(&g, &s);
                sg_cat_n(&to, sg_str(&s), s.n);
            }
            break;
        }
        case 2:
            sg_cat(&to, SG_PICK(&g, ADR));
            break;
        default: {
            const char *a = SG_PICK(&g, ADR);
            const char *b = SG_PICK(&g, ADR);
            sg_catf(&to, "%s , %s", a, b);
        }
        }
        sg_vide(&title);
        if (sg_chance(&g, 1, 5))
            sg_chaine(&g, 30, &title);
        else
            sg_cat(&title, SG_PICK(&g, TITRES));
        sg_vide(&body);
        switch (sg_below(&g, 6)) {
        case 0:
            sg_chaine(&g, 200, &body);
            break;
        case 1:
            repeter(&body, "x", sg_below(&g, 300));
            break;
        case 2:
            sg_cat(&body, "[CRITIQUE] ");
            repeter(&body, "mesure é = 3 ; ", sg_below(&g, 20));
            break;
        case 3: {
            static const char *const V[] = {"a ", "é", "=",  " ",  "\t", "\n", "\r\n", "\r",
                                            ".",  "\n.", "中", "😀", "x",  "    ", "\r.", "\r\r\n"};
            uint64_t n = sg_below(&g, 40);
            for (uint64_t j = 0; j < n; j++) sg_cat(&body, SG_PICK(&g, V));
            break;
        }
        case 4: {
            uint64_t port = sg_below(&g, 65536);
            uint64_t x = sg_next(&g);
            sg_catf(&body,
                    "Une réinitialisation du mot de passe a été demandée depuis 127.0.0.1.\n\nPour choisir :\n"
                    "http://127.0.0.1:%llu/#reinitialiser=%048llx\n",
                    (unsigned long long)port, (unsigned long long)x);
            break;
        }
        default: {
            uint64_t n = sg_below(&g, 200);
            for (uint64_t j = 0; j < n; j++) {
                char c = (char)(0x20 + sg_below(&g, 0x5f));
                sg_cat_n(&body, &c, 1);
            }
        }
        }
        static const char *const EV[] = {"raised", "test", "resolved", "reset", "start"};
        static const char *const LV[] = {"info", "warning", "critical"};
        static const char *const KE[] = {"temp", "securite", "input:base", "é"};
        const char *ev = SG_PICK(&g, EV);
        const char *lv = SG_PICK(&g, LV);
        const char *ke = SG_PICK(&g, KE);
        uint64_t secs = k % 7 == 0 ? sg_below(&g, 1ull << 35) : 1700000000 + sg_below(&g, 400000000);
        sb_txt(&in, &from);
        sb_txt(&in, &to);
        sb_txt(&in, &title);
        sb_txt(&in, &body);
        sb_xs(&in, ev);
        sb_xs(&in, lv);
        sb_xs(&in, ke);
        sb_xs(&in, "2026-11-21T10:32:58Z");
        sb_u(&in, secs);
        sg_cas(&O, "st_mail_build", &in);
    }
    for (int k = 0; k < 6000; k++) {
        sg_vide(&s);
        uint64_t n = sg_below(&g, 5) + 1;
        for (uint64_t j = 0; j < n; j++) sg_cat(&s, SG_PICK(&g, LIGNES));
        if (sg_chance(&g, 1, 5)) sg_chaine(&g, 6, &s);
        if (sg_chance(&g, 1, 8)) {
            sg_vide(&s);
            sg_chaine(&g, 10, &s);
            sg_cat(&s, "\r\n");
        }
        sb_txt(&in, &s);
        sg_cas(&O, "st_smtp_resp", &in);
    }
    for (int k = 0; k < 3000; k++) {
        sg_vide(&s);
        if (k % 3 == 0) {
            reponse_flux(&g, &s);
        } else {
            static const char *const V[] = {"220 essai ESMTP\r\n", "220\r\n", "220-a\r\n220 b\r\n", "220 a\n220 b\r\n"};
            sg_cat(&s, SG_PICK(&g, V));
        }
        if (k % 3 != 2)
            reponse_flux(&g, &s);
        else
            sg_cat(&s, "250-essai\r\n250 8BITMIME\r\n");
        if (sg_chance(&g, 3, 4)) reponse_flux(&g, &s);
        sb_txt(&in, &s);
        sg_cas(&O, "st_smtp_read", &in);
    }
    for (int k = 0; k < 3000; k++) {
        static const bs V[] = {BS("a"), BS("."),    BS("."),        BS("\r"),   BS("\n"),
                               BS("\r\n"), BS(".."), BS("\n."),     BS("\r."),  BS("\r\n."),
                               BS("x"), BS("\xc3\xa9"), BS("\xff"), BS(" "),   BS("\0")};
        sg_vide(&s);
        uint64_t n = sg_below(&g, 30);
        for (uint64_t j = 0; j < n; j++) {
            bs b = SG_PICK(&g, V);
            sg_cat_n(&s, b.s, b.n);
        }
        sb_txt(&in, &s);
        sg_cas(&O, "st_smtp_data", &in);
    }
    static const char *const EMAILS[] = {"kayo@example.com", "a@b.c", "\"a b\"@c.d", "été@exemple.fr", "x@[127.0.0.1]"};
    for (int k = 0; k < 3000; k++) {
        uint64_t n = sg_below(&g, 3) + 1;
        sb_u(&in, n);
        for (uint64_t j = 0; j < n; j++) {
            if (sg_chance(&g, 4, 5)) {
                static const char *const V[] = {"Foo", "Bar", "\r", "\n", "\r\n", " ", "\t", "\"",
                                                "\\",  "é",   ",",  "(",  "x",    "AAAAAAAAAAAAAAAAAAAA", " \t "};
                sg_vide(&s);
                uint64_t m = sg_below(&g, 30);
                for (uint64_t q = 0; q < m; q++) sg_cat(&s, SG_PICK(&g, V));
                sb_txt(&in, &s);
            } else {
                sb_none(&in);
            }
            sb_xs(&in, SG_PICK(&g, EMAILS));
        }
        sg_cas(&O, "st_mail_display", &in);
    }
    for (int k = 0; k < 1500; k++) {
        sg_vide(&s);
        if (sg_chance(&g, 1, 2)) {
            static const bs V[] = {BS("Username:"), BS("username"),   BS("User Name"), BS("User Name\0"), BS("PASSWORD:"),
                                   BS("password\0"), BS("Password"), BS("Pass"),      BS("user name "),  BS("USERNAME:")};
            bs b = SG_PICK(&g, V);
            sg_cat_n(&s, b.s, b.n);
        } else {
            sg_chaine(&g, 10, &s);
        }
        sb_txt(&in, &s);
        sg_cas(&O, "st_smtp_login", &in);
    }
    sg_free(&s);
    sg_free(&from);
    sg_free(&to);
    sg_free(&title);
    sg_free(&body);
    sg_sb_free(&in);
}

/* ---- m_hub.rs ---------------------------------------------------------------------------- */
static const char *const BASES[6] = {"http://127.0.0.1:8443", "https://10.0.0.1:8443", "https://hub.exemple.fr",
                                     "https://[::1]:9",       "pas une url",           "http://127.0.0.1"};
static const char *const CHEMINS[20] = {"/api/v1/meta",
                                        "/api/v1/station/events?after=3&wait_s=30",
                                        "//autre.hote/x",
                                        "relatif",
                                        "/a/../b",
                                        "/a/./b/%2e%2e/c",
                                        "/x#frag",
                                        "/é",
                                        "/a b",
                                        "/a\\b",
                                        "/\x7f",
                                        "/\xc2\x85",
                                        "/?q=1",
                                        "/a/%zz",
                                        "/a@b",
                                        "/:80",
                                        "/..",
                                        "/\xe3\x80\x80",
                                        "/bin/station-1.2.3",
                                        ""};

static sj *valeur_redact(sg_rng *g, unsigned prof, const char *tok)
{
    switch (prof > 3 ? sg_below(g, 4) : sg_below(g, 7)) {
    case 0:
        return sg_j(sj_u64(sg_below(g, 100)));
    case 1: {
        static const char *const V[] = {"https://u:p@hub.exemple/x", "http://user@127.0.0.1:8/", "ftp://:pw@h/",
                                        "pas une url",               "mailto:x@y",               "https://hub/x?token=abc",
                                        "file://u@h/x",              "st1.abc.def",              "",
                                        "https://***@h/"};
        return sg_j(sj_str(SG_PICK(g, V)));
    }
    case 2: {
        sg_txt t = {0};
        sg_catf(&t, "préfixe %s suffixe %s", tok, tok);
        sj *v = sg_j(sj_strn(sg_str(&t), t.n));
        sg_free(&t);
        return v;
    }
    case 3:
        return sg_j(sj_null());
    case 4: {
        sj *a = sg_j(sj_arr());
        uint64_t n = sg_below(g, 4);
        for (uint64_t k = 0; k < n; k++) sg_jpush(a, valeur_redact(g, prof + 1, tok));
        return a;
    }
    default: {
        sj *m = sg_j(sj_obj());
        uint64_t n = sg_below(g, 5);
        static const char *const K[] = {"token",       "Access-Token", "refresh_token", "password",   "passwd",
                                        "secret",      "client_secret", "apiKey",       "Authorization", "cookie",
                                        "Set-Cookie",  "credentials",  "my_token",      "OldPassword", "topsecret",
                                        "nom",         "url",          "é-token",       "tokens",     "pass word",
                                        "x"};
        for (uint64_t k = 0; k < n; k++) {
            sg_txt key = {0};
            sg_cat(&key, SG_PICK(g, K));
            if (sg_chance(g, 1, 4)) sg_cat(&key, tok);
            sj *v = valeur_redact(g, prof + 1, tok);
            sg_jsetn(m, sg_str(&key), key.n, v);
            sg_free(&key);
        }
        return m;
    }
    }
}

static void p_hub(void)
{
    sg_rng g = {0x4B0B};
    sb_t in = {0};
    sg_txt s = {0}, t = {0};
    for (int k = 0; k < 4000; k++) {
        sg_vide(&s);
        if (sg_chance(&g, 1, 8))
            sg_chaine(&g, 10, &s);
        else
            sg_cat(&s, SG_PICK(&g, BASES));
        sg_vide(&t);
        if (sg_chance(&g, 1, 5)) {
            sg_cat(&t, "/");
            sg_chaine(&g, 8, &t);
        } else {
            sg_cat(&t, SG_PICK(&g, CHEMINS));
        }
        sb_txt(&in, &s);
        sb_txt(&in, &t);
        sg_cas(&O, "st_hub_url", &in);
    }
    for (int k = 0; k < 4000; k++) {
        static const char *const TOK[] = {"st1.abc.secret", "", "ab", "é"};
        const char *tok = SG_PICK(&g, TOK);
        sj *v = valeur_redact(&g, 0, tok);
        sg_vide(&s);
        if (sg_chance(&g, 1, 6)) {
            sg_chaine(&g, 20, &s);
        } else if (sg_chance(&g, 1, 20)) {
            sg_cat(&s, "\"");
            repeter(&s, "x", 4100);
            sg_cat(&s, "\"");
        } else {
            sg_jtexte(&s, v, false);
        }
        sj_free(v);
        sb_xs(&in, tok);
        sb_txt(&in, &s);
        sg_cas(&O, "st_hub_redact", &in);
    }
    for (int k = 0; k < 4000; k++) {
        bool has_http = !sg_chance(&g, 1, 4);
        static const uint64_t HT[] = {200, 400, 401, 403, 404, 409, 429, 500, 503};
        uint64_t http = has_http ? SG_PICK(&g, HT) : 0;
        static const char *const CO[] = {"network",      "certificate", "no_observation", "vpn_required",
                                         "scope_missing", "x",          "http_error"};
        const char *code = SG_PICK(&g, CO);
        sg_vide(&s);
        sg_chaine(&g, 6, &s);
        bool retryable = sg_chance(&g, 1, 2);
        bool has_ra = sg_chance(&g, 1, 3);
        static const uint64_t RA[] = {0, 1, 3, 60, 1000, UINT64_MAX / 2};
        uint64_t ra = has_ra ? SG_PICK(&g, RA) : 0;
        static const uint64_t AT[] = {0, 1, 2, 5, 7, 8, 16, 17, 100};
        uint64_t attempts = SG_PICK(&g, AT);
        static const double JI[] = {0.5, 0.75, 1.0, 0.0, 2.0, 0.6180339887, 0.99999};
        double jitter = SG_PICK(&g, JI);
        if (sg_chance(&g, 1, 3)) jitter = 0.5 + (double)sg_below(&g, 1000000) / 2000000.0;
        static const char *const NA[] = {"update", "receiver_update", "fleet_context", "status"};
        const char *name = SG_PICK(&g, NA);
        sb_ou(&in, has_http, http);
        sb_xs(&in, code);
        sb_txt(&in, &s);
        sb_b(&in, retryable);
        sb_ou(&in, has_ra, ra);
        sb_u(&in, attempts);
        sb_f(&in, jitter);
        sb_xs(&in, name);
        sg_cas(&O, "st_hub_retry", &in);
    }
    for (int k = 0; k < 5000; k++) {
        static const int64_t AF[] = {0, 1, 5, -1, INT64_MAX - 1, 10};
        int64_t after = SG_PICK(&g, AF);
        int64_t n = (int64_t)sg_below(&g, 5);
        int64_t sub3 = after < INT64_MIN + 3 ? INT64_MIN : after - 3;
        const int64_t OL[] = {1, 0, after + 1, sub3 > 1 ? sub3 : 1, 2};
        int64_t oldest = SG_PICK(&g, OL);
        sj *events = sg_j(sj_arr());
        for (int64_t j = 0; j < n; j++) {
            sj *e = sg_j(sj_obj());
            int64_t q = after > INT64_MAX - (j + 1) ? INT64_MAX : after + (j + 1);
            sg_jset(e, "seq", sj_i64(q));
            sg_jset(e, "type", sj_str("state_changed"));
            sg_jpush(events, e);
        }
        if (sg_chance(&g, 1, 6) && n > 0) {
            size_t kk = (size_t)sg_below(&g, (uint64_t)n);
            sj *rep = sg_j(sj_obj());
            switch (sg_below(&g, 3)) {
            case 0:
                sg_jset(rep, "seq", sj_i64(99));
                sg_jset(rep, "type", sj_str("x"));
                break;
            case 1:
                sg_jset(rep, "seq", sj_i64(after + 1));
                break;
            default:
                sg_jset(rep, "seq", sj_f64(1.0));
                sg_jset(rep, "type", sj_str("t"));
            }
            /* events[kk] = rep : tableau refait. */
            sj *ne = sg_j(sj_arr());
            for (size_t j = 0; j < (size_t)n; j++) sg_jpush(ne, j == kk ? rep : sj_clone(sj_at(events, j)));
            sj_free(events);
            events = ne;
        }
        int64_t sat = after > INT64_MAX - n ? INT64_MAX : after + n;
        static const int64_t DL[] = {0, 0, 1, -1, 5};
        static const int64_t DN[] = {0, 0, 0, 1, -1};
        int64_t last = (int64_t)((uint64_t)sat + (uint64_t)SG_PICK(&g, DL));
        int64_t next = (int64_t)((uint64_t)sat + (uint64_t)SG_PICK(&g, DN));
        char h129[130];
        memset(h129, 'h', 129);
        h129[129] = 0;
        const char *HI[] = {"hub-1", "", h129, "x"};
        sj *v = sg_j(sj_obj());
        sg_jset(v, "hub_instance_id", sj_str(SG_PICK(&g, HI)));
        sg_jset(v, "oldest_available_seq", sj_i64(oldest));
        sg_jset(v, "last_seq", sj_i64(last));
        sg_jset(v, "next_after", sj_i64(next));
        sg_jset(v, "events", events);
        if (sg_chance(&g, 1, 8)) {
            static const char *const K[] = {"oldest_available_seq", "last_seq", "next_after", "events",
                                            "hub_instance_id"};
            (void)sj_remove(v, SG_PICK(&g, K));
        }
        if (sg_chance(&g, 1, 10)) sg_jset(v, "events", sj_str("pas une liste"));
        sg_vide(&s);
        sg_jtexte(&s, v, false);
        sj_free(v);
        sb_txt(&in, &s);
        sb_i(&in, after);
        sg_cas(&O, "st_hub_events", &in);
    }
    for (int k = 0; k < 3000; k++) {
        sg_vide(&s);
        switch (sg_below(&g, 6)) {
        case 0: {
            sj *v = sg_j(sj_obj());
            sg_jset(v, "hub_instance_id", sj_str("hub-1"));
            sg_jset(v, "after", sj_u64(sg_below(&g, 100)));
            sg_jtexte(&s, v, false);
            sj_free(v);
            break;
        }
        case 1: {
            static const char *const V[] = {"{\"after\":3}",
                                            "{\"hub_instance_id\":null,\"after\":3}",
                                            "[\"h\",4]",
                                            "[\"h\",4,5]",
                                            "[null,4]",
                                            "{\"hub_instance_id\":\"h\",\"after\":-1}",
                                            "{\"hub_instance_id\":\"h\",\"after\":1.0}",
                                            "{\"hub_instance_id\":\"h\",\"after\":3,\"x\":1}",
                                            "{\"hub_instance_id\":\"h\",\"hub_instance_id\":\"i\",\"after\":3}",
                                            "{\"hub_instance_id\":\"\",\"after\":3}",
                                            " {\"hub_instance_id\":\"h\",\"after\":3} \n",
                                            "",
                                            "{}",
                                            "{\"hub_instance_id\":\"h\",\"after\":9223372036854775808}"};
            sg_cat(&s, SG_PICK(&g, V));
            break;
        }
        case 2: {
            sg_txt h = {0};
            repeter(&h, "h", sg_below(&g, 140));
            sj *v = sg_j(sj_obj());
            sg_jset(v, "hub_instance_id", sj_strn(sg_str(&h), h.n));
            sg_jset(v, "after", sj_u64(1));
            sg_jtexte(&s, v, false);
            sj_free(v);
            sg_free(&h);
            break;
        }
        case 3:
            sg_cat(&s, "{\"hub_instance_id\":\"");
            repeter(&s, "x", 1000 + sg_below(&g, 40));
            sg_cat(&s, "\",\"after\":1}");
            break;
        default:
            sg_chaine(&g, 20, &s);
        }
        sb_txt(&in, &s);
        sg_cas(&O, "st_hub_cursor", &in);
    }
    for (int k = 0; k < 3000; k++) {
        sg_vide(&s);
        if (sg_chance(&g, 1, 5)) {
            sg_chaine(&g, 12, &s);
        } else {
            static const char *const S[] = {"0", "5", "+5", "10", "18446744073709551615", "x", "", "4"};
            static const char *const E[] = {"9", "4", "10", "+9", "99", "x", ""};
            static const char *const T[] = {"10", "100", "+10", "5", ""};
            static const char *const P[] = {"bytes ", "bytes  ", "Bytes ", ""};
            const char *a = SG_PICK(&g, S);
            const char *e = SG_PICK(&g, E);
            const char *tt = SG_PICK(&g, T);
            const char *p = SG_PICK(&g, P);
            sg_catf(&s, "%s%s-%s/%s", p, a, e, tt);
        }
        static const uint64_t FR[] = {0, 5, 4};
        static const uint64_t EX[] = {10, 100, 0};
        uint64_t from = SG_PICK(&g, FR);
        uint64_t ex = SG_PICK(&g, EX);
        sb_txt(&in, &s);
        sb_u(&in, from);
        sb_u(&in, ex);
        sg_cas(&O, "st_hub_range", &in);
    }
    static const char *const TOML_BASE = "[station]\nname = \"x\"\n\n[[pipeline]]\nid = \"a\"\nenabled = false\n\n"
                                         "[pipeline.station]\nstation_id = 1\nANT\n\n[[pipeline.input]]\nkind = \"file\"\n"
                                         "path = \"/dev/null\"\nOUT\n[[pipeline]]\nid = \"b\"\nenabled = false\n\n"
                                         "[pipeline.station]\nstation_id = 2\nGROUPB\n\n[[pipeline.input]]\nkind = "
                                         "\"file\"\npath = \"/dev/null\"\n";
    for (int k = 0; k < 3000; k++) {
        sg_txt ant = {0};
        switch (sg_below(&g, 5)) {
        case 0:
            break;
        case 1: {
            static const char *const V[] = {"TRM59800.00     NONE", "ADVNULLANTENNA", "advnullantenna x",
                                            "  LEIAR20  LEIM ",     "TRM115000.00",   "A B C DE",
                                            "SEPCHOKE_B3E6   SPKE", "",               "  ",
                                            "X\xe3\x80\x80Y",       "UNE ANTENNE TRÈS LONGUE"};
            const char *a = SG_PICK(&g, V);
            sg_cat(&ant, "antenna = ");
            json_str(&ant, a, strlen(a));
            break;
        }
        default: {
            static const char *const V[] = {"TRM59800.00 NONE", "LEIAR25.R4 LEIT", "NOV750.R4"};
            const char *a = SG_PICK(&g, V);
            sg_cat(&ant, "antenna = ");
            json_str(&ant, a, strlen(a));
            sg_cat(&ant, "\n");
            if (sg_chance(&g, 1, 2)) sg_cat(&ant, "antenna_serial = \"1234\"\n");
            if (sg_chance(&g, 1, 2)) {
                static const char *const H[] = {"1.5", "0.0", "2", "0.1234"};
                sg_catf(&ant, "antenna_height_m = %s\n", SG_PICK(&g, H));
            }
            if (sg_chance(&g, 1, 2)) sg_cat(&ant, "receiver = \"SEPT MOSAIC-X5\"\n");
            if (sg_chance(&g, 1, 2)) sg_cat(&ant, "firmware = \"4.14.0\"\n");
        }
        }
        const char *group = sg_chance(&g, 1, 2) ? "antenna_group = \"g\"\n" : "";
        sg_cat(&ant, "\n");
        sg_cat(&ant, group);
        const char *out = sg_chance(&g, 1, 2) ? "\n[[pipeline.output]]\nkind = \"rinex\"\ndir = \"r\"\n" : "";
        const char *groupb = sg_chance(&g, 1, 2) ? "antenna_group = \"g\"" : "";
        txt_set(&s, TOML_BASE);
        remplacer(&s, "ANT", sg_str(&ant), SIZE_MAX);
        remplacer(&s, "OUT", out, SIZE_MAX);
        remplacer(&s, "GROUPB", groupb, SIZE_MAX);
        sg_free(&ant);
        sb_txt(&in, &s);
        switch (sg_below(&g, 3)) {
        case 0:
            sb_none(&in);
            break;
        case 1:
            sb_xs(&in, "{\"station_features\":[\"ssr_mode\"]}");
            break;
        default:
            sb_xs(&in, "{\"station_features\":[\"x\"]}");
        }
        sg_cas(&O, "st_hub_meta", &in);
    }
    for (int k = 0; k < 2000; k++) {
        for (int j = 0; j < 2; j++) {
            switch (sg_below(&g, 6)) {
            case 0:
                sb_none(&in);
                break;
            case 1:
                sg_vide(&s);
                sg_catf(&s, "{\"source_generation\":%llu}", (unsigned long long)sg_below(&g, 10));
                sb_txt(&in, &s);
                break;
            case 2:
                sg_vide(&s);
                sg_catf(&s, "{\"source\":{\"generation\":%llu}}", (unsigned long long)sg_below(&g, 10));
                sb_txt(&in, &s);
                break;
            case 3:
                sb_xs(&in, "{\"source\":{\"source_generation\":-3}}");
                break;
            case 4:
                sb_xs(&in, "{\"source\":{\"generation\":7},\"source_generation\":1.5}");
                break;
            default:
                sb_xs(&in, "{\"x\":1}");
            }
        }
        sg_cas(&O, "st_hub_gen", &in);
    }
    sg_free(&s);
    sg_free(&t);
    sg_sb_free(&in);
}

int gel_generer(FILE *f)
{
    O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    if (sg_veut(seuls, "monitor")) p_monitor();
    if (sg_veut(seuls, "snmp")) p_snmp();
    if (sg_veut(seuls, "auth")) p_auth();
    if (sg_veut(seuls, "serde")) p_serde();
    if (sg_veut(seuls, "notify")) p_notify();
    if (sg_veut(seuls, "pipeline")) p_pipeline();
    if (sg_veut(seuls, "mail")) p_mail();
    if (sg_veut(seuls, "hub")) p_hub();
    if (sg_veut(seuls, "pairing")) p_pairing();
    fprintf(stderr, "générateur du réseau : %llu cas écrits\n", O.n);
    return O.erreur ? 1 : 0;
}
