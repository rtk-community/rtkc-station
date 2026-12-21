/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle de la tranche 2 (oracle-station-rinex : boucles de fond,
 * déclaration au hub, rinex dans le temps), sans Rust (sortie du Rust, étape 5 :
 * c_port/station/gel-oracles/LISEZ-MOI.md). Refait, octet pour octet, la colonne des entrées de
 * l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de tok.rs).
 *
 * Les familles qui lisent l'horloge du système (srx_sigqual, srx_declare, srx_run, srx_run_long)
 * prennent ici les instants (et le numéro de processus de srx_sigqual) du passage figé de
 * l'oracle : table T_FIGES ci-dessous, relevée dans le corpus du gel. Le reste de leurs entrées
 * est tiré comme dans l'oracle (flux RTCM du monde simulé par le moteur C, identique au Rust).
 *
 *   GC_GEL_GENERER=<entrées> test_station_rinex /dev/null
 *   ST_GEL_SEULS=loops,declare,run : seulement ces parties (comme ST_ORACLE_SEULS) */
#define _POSIX_C_SOURCE 200809L
#include "st_test/sgel_json.h"

#include <math.h>
#include <time.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sim.h"
#include "station/st_appairage.h"
#include "station/st_rinex.h"

static sg_sortie O;

/* ---- fluxhist (m_loops.rs) ---------------------------------------------------------------- */
#define FH_KEEP 8640

typedef struct {
    uint16_t ty[4];
    uint64_t count[4];
    size_t n;
} fh_types;

typedef struct {
    char sat[8];
    double el;
    const char *band[3];
    double cnr[3];
    size_t ncnr;
} fh_sat;

typedef struct {
    char id[32];
    uint64_t bytes[2];
    size_t nin;
    fh_types types;
    const char *satk[3];
    uint64_t satv[3];
    size_t nsat;
    bool has_lat;
    int64_t lat;
    fh_sat sky[6];
    size_t nsky;
} fh_pipe;

static void jnum(sg_txt *t, double v)
{
    sj *x = sg_j(sj_f64(v));
    sg_jtexte(t, x, false);
    sj_free(x);
}

/* serde_json::to_string(PipelineStatus) pour les chaînes de fluxhist (champs dans l'ordre de la
 * structure, comme serde). */
static void fh_json(sg_txt *t, const fh_pipe *p)
{
    sg_catf(t, "{\"id\":\"%s\",\"position_declared\":false,\"active_input\":0,\"inputs\":[", p->id);
    for (size_t k = 0; k < p->nin; k++) {
        if (k) sg_cat(t, ",");
        sg_catf(t,
                "{\"label\":\"i\",\"state\":\"connecting\",\"bytes\":%llu,\"frames\":0,\"crc_errors\":0,"
                "\"discarded_bytes\":0,\"last_frame_ms\":null,\"state_since_ms\":null,\"connections\":0,"
                "\"last_error\":null,\"ubx\":false,\"sbf\":false,\"rx_health\":null,\"rx_health_ms\":null,"
                "\"antenna_seen_ok\":false}",
                (unsigned long long)p->bytes[k]);
    }
    sg_cat(t, "],\"outputs\":[],\"frames_out\":0,\"filtered\":0,\"rewritten\":0,\"injected\":0,\"standby_frames\":0,"
              "\"switches\":0,\"types\":{");
    for (size_t k = 0; k < p->types.n; k++)
        sg_catf(t, "%s\"%u\":{\"count\":%llu,\"last_ms\":0}", k ? "," : "", (unsigned)p->types.ty[k],
                (unsigned long long)p->types.count[k]);
    sg_cat(t, "},\"obs\":{\"satellites\":{");
    for (size_t k = 0; k < p->nsat; k++)
        sg_catf(t, "%s\"%s\":%llu", k ? "," : "", p->satk[k], (unsigned long long)p->satv[k]);
    sg_cat(t, "},\"bands\":{},\"latency_ms\":");
    if (p->has_lat)
        sg_catf(t, "%lld", (long long)p->lat);
    else
        sg_cat(t, "null");
    sg_cat(t, ",\"station_id\":null,\"position_source\":null,\"receiver_offset_m\":null,\"hardware_declared\":false},"
              "\"sky\":[");
    for (size_t k = 0; k < p->nsky; k++) {
        const fh_sat *s = &p->sky[k];
        sg_catf(t, "%s{\"sat\":\"%s\",\"sys\":\"G\",\"az\":null,\"el\":", k ? "," : "", s->sat);
        jnum(t, s->el);
        sg_cat(t, ",\"cnr\":{");
        for (size_t q = 0; q < s->ncnr; q++) {
            sg_catf(t, "%s\"%s\":", q ? "," : "", s->band[q]);
            jnum(t, s->cnr[q]);
        }
        sg_cat(t, "}}");
    }
    sg_cat(t, "],\"sky_position\":null,\"autonomous_position\":null,\"antenna_group\":null}");
}

/* Insertion dans une table triée (BTreeMap) : remplace la valeur d'une clé présente. */
static void map_str_u(const char **k, uint64_t *v, size_t *n, const char *key, uint64_t val)
{
    for (size_t q = 0; q < *n; q++)
        if (!strcmp(k[q], key)) {
            v[q] = val;
            return;
        }
    size_t q = *n;
    while (q > 0 && strcmp(k[q - 1], key) > 0) {
        k[q] = k[q - 1];
        v[q] = v[q - 1];
        q--;
    }
    k[q] = key;
    v[q] = val;
    (*n)++;
}

static void ciel(sg_rng *g, fh_pipe *p)
{
    static const char *const B[] = {"1C", "2W", "5Q", "7Q"};
    p->nsky = (size_t)sg_below(g, 6);
    for (size_t k = 0; k < p->nsky; k++) {
        fh_sat *s = &p->sky[k];
        s->ncnr = 0;
        uint64_t nc = sg_below(g, 3);
        for (uint64_t q = 0; q < nc; q++) {
            const char *b = SG_PICK(g, B);
            double v = (double)sg_range(g, 100, 520) / 10.0;
            size_t r = 0;
            for (; r < s->ncnr; r++)
                if (!strcmp(s->band[r], b)) break;
            if (r < s->ncnr) {
                s->cnr[r] = v;
                continue;
            }
            r = s->ncnr;
            while (r > 0 && strcmp(s->band[r - 1], b) > 0) {
                s->band[r] = s->band[r - 1];
                s->cnr[r] = s->cnr[r - 1];
                r--;
            }
            s->band[r] = b;
            s->cnr[r] = v;
            s->ncnr++;
        }
        snprintf(s->sat, sizeof s->sat, "G%02lld", (long long)sg_range(g, 1, 32));
        s->el = (double)sg_range(g, 0, 900) / 10.0;
    }
}

static void evolue(sg_rng *g, fh_pipe *p)
{
    for (size_t k = 0; k < p->nin; k++)
        p->bytes[k] = sg_chance(g, 1, 8) ? p->bytes[k] / 2 : p->bytes[k] + sg_below(g, 20000);
    static const uint16_t TY[] = {1005, 1077, 1087, 1230};
    uint64_t nt = sg_below(g, 3);
    for (uint64_t q = 0; q < nt; q++) {
        uint16_t ty = SG_PICK(g, TY);
        size_t r = 0;
        for (; r < p->types.n; r++)
            if (p->types.ty[r] == ty) break;
        if (r == p->types.n) {
            r = p->types.n;
            while (r > 0 && p->types.ty[r - 1] > ty) {
                p->types.ty[r] = p->types.ty[r - 1];
                p->types.count[r] = p->types.count[r - 1];
                r--;
            }
            p->types.ty[r] = ty;
            p->types.count[r] = 0;
            p->types.n++;
        }
        p->types.count[r] += sg_below(g, 200);
    }
    p->nsat = 0;
    static const char *const SY[] = {"G", "R", "E", "C"};
    uint64_t ns = sg_below(g, 3);
    for (uint64_t q = 0; q < ns; q++) {
        const char *k = SG_PICK(g, SY);
        uint64_t v = sg_below(g, 40);
        map_str_u(p->satk, p->satv, &p->nsat, k, v);
    }
    if (sg_chance(g, 1, 3)) {
        p->has_lat = false;
    } else {
        p->has_lat = true;
        p->lat = sg_range(g, 0, 3000);
    }
    ciel(g, p);
}

static void fluxhist(void)
{
    sg_rng g = {0xF1A50002ull};
    sb_t i = {0};
    sg_txt t = {0};
    static const int64_t PAS[] = {10000, 10000, 10000, 10001, 9999, 0, 40000};
    static const uint64_t MIN[] = {0, 1, 5, 60, 1440, 5000};
    static const uint64_t MP[] = {0, 10, 360, 3};
    static const uint64_t HR[] = {0, 1, 24, 30};
    for (int k = 0; k < 150; k++) {
        size_t nc = 1 + (size_t)sg_below(&g, 3);
        fh_pipe pipes[3];
        memset(pipes, 0, sizeof pipes);
        for (size_t q = 0; q < nc; q++) {
            snprintf(pipes[q].id, sizeof pipes[q].id, "fh%d-%zu", k, q);
            pipes[q].nin = 1 + (size_t)sg_below(&g, 2);
        }
        bool lng = k == 0;
        size_t n = lng ? FH_KEEP + 40 : (size_t)sg_range(&g, 1, 80);
        int64_t tm = 1795200000000 + sg_range(&g, 0, 1000);
        sb_u(&i, n);
        for (size_t s = 0; s < n; s++) {
            tm += lng ? 10000 : SG_PICK(&g, PAS);
            size_t snap[3], ns = 0;
            for (size_t q = 0; q < nc; q++) {
                if (!lng) evolue(&g, &pipes[q]);
                if (lng || q == 0 || !sg_chance(&g, 1, 6)) snap[ns++] = q;
            }
            if (lng && s % 500 != 0) {
                sb_tok(&i, "=");
                sb_i(&i, tm);
            } else {
                sb_u(&i, ns);
                for (size_t q = 0; q < ns; q++) {
                    sg_vide(&t);
                    fh_json(&t, &pipes[snap[q]]);
                    sb_x(&i, t.s, t.n);
                }
                sb_i(&i, tm);
            }
        }
        int64_t now = tm + sg_range(&g, -20000, 600000);
        uint64_t minutes = SG_PICK(&g, MIN);
        uint64_t mp = SG_PICK(&g, MP);
        uint64_t hours = SG_PICK(&g, HR);
        sb_i(&i, now);
        sb_u(&i, minutes);
        sb_u(&i, mp);
        sb_u(&i, hours);
        sg_cas(&O, "srx_fluxhist", &i);
    }
    sg_free(&t);
    sg_sb_free(&i);
}

/* ---- etats (m_loops.rs) ------------------------------------------------------------------- */
static sj *jparse(const char *s)
{
    sj *v = sj_parse(s, strlen(s));
    if (!v) sg_panne("JSON constant");
    return v;
}

static void etats(void)
{
    sg_rng g = {0xE7A70003ull};
    sb_t i = {0};
    static const char *const OUTST[] = {"connected", "retry"};
    static const char *const HST[] = {"ok",    "ok",       "ok",         "ok",       "retry",    "retry",   "retry",
                                      "refused", "error", "disabled", "connecting", "starting", "starting", "startin"};
    static const char *const ERRS[] = {
        "hub injoignable : connexion refus\u00e9e",
        "network : error sending request",
        "503 unavailable : service momentan\xc3\xa9ment indisponible",
        "certificat refus\xc3\xa9",
        "timed out",
        "R\xc3\xa9seau coup\xc3\xa9",
        "erreur 500",
        "",
        "\xc3\x89TRANGE \xf0\x9f\x92\xa5 r\xc3\xa9ponse",
    };
    static const char *const KIND[] = {"ntrip", "ntrip", "file", "tcp_server", ""};
    static const char *const OST[] = {"connected", "retry", "retry", "waiting_data", "writing", "error"};
    for (int c = 0; c < 600; c++) {
        uint64_t n = 1 + sg_below(&g, 40);
        sb_u(&i, n);
        int64_t now = 1796175102000 + sg_range(&g, 0, 999);
        uint64_t boot = sg_below(&g, 5) == 0 ? 1 + sg_below(&g, 5) : 0;
        for (uint64_t j = 0; j < n; j++) {
            uint64_t m = j < boot ? 99 : sg_below(&g, 10);
            sj *snap;
            if (m == 99) {
                sj *st = sg_below(&g, 4) == 0 ? jparse("[{\"state\":\"starting\"},{\"state\":\"disabled\"}]")
                                              : jparse("[{\"state\":\"starting\",\"last_error\":null}]");
                snap = sg_j(sj_obj());
                sg_jset(snap, "hubs", st);
                sj *o = sg_j(sj_obj());
                sg_jset(o, "kind", sj_str("ntrip"));
                sg_jset(o, "state", sj_str(SG_PICK(&g, OUTST)));
                sj *outs = sg_j(sj_arr());
                sg_jpush(outs, o);
                sj *p = sg_j(sj_obj());
                sg_jset(p, "id", sj_str("A"));
                sg_jset(p, "outputs", outs);
                sj *pl = sg_j(sj_arr());
                sg_jpush(pl, p);
                sg_jset(snap, "pipelines", pl);
            } else if (m == 0) {
                snap = jparse("{}");
            } else if (m == 1) {
                snap = jparse("{\"hubs\":{\"state\":\"ok\"}}");
            } else if (m == 2) {
                snap = jparse("{\"hubs\":[]}");
            } else {
                uint64_t nh = sg_below(&g, 4);
                sj *hubs = sg_j(sj_arr());
                for (uint64_t q = 0; q < nh; q++) {
                    sj *h = sg_j(sj_obj());
                    switch (sg_below(&g, 8)) {
                    case 0:
                        break;
                    case 1:
                        sg_jset(h, "state", sj_u64(3));
                        break;
                    default:
                        sg_jset(h, "state", sj_str(SG_PICK(&g, HST)));
                    }
                    switch (sg_below(&g, 6)) {
                    case 0:
                    case 1:
                        break;
                    case 2:
                        sg_jset(h, "last_error", sj_null());
                        break;
                    default:
                        sg_jset(h, "last_error", sj_str(SG_PICK(&g, ERRS)));
                    }
                    sg_jpush(hubs, h);
                }
                sj *pipelines;
                switch (sg_below(&g, 6)) {
                case 0:
                    pipelines = sg_j(sj_null());
                    break;
                case 1:
                    pipelines =
                        jparse("[{\"outputs\":3},7,{\"outputs\":[{\"kind\":\"ntrip\"},{\"state\":\"connected\"}]}]");
                    break;
                default: {
                    uint64_t no = sg_below(&g, 4);
                    sj *outs = sg_j(sj_arr());
                    for (uint64_t q = 0; q < no; q++) {
                        sj *o = sg_j(sj_obj());
                        sg_jset(o, "kind", sj_str(SG_PICK(&g, KIND)));
                        sg_jset(o, "state", sj_str(SG_PICK(&g, OST)));
                        sg_jpush(outs, o);
                    }
                    pipelines = sg_j(sj_arr());
                    sj *a = sg_j(sj_obj());
                    sg_jset(a, "id", sj_str("A"));
                    sg_jset(a, "outputs", outs);
                    sg_jpush(pipelines, a);
                    sg_jpush(pipelines, jparse("{\"id\":\"B\",\"outputs\":[]}"));
                }
                }
                snap = sg_j(sj_obj());
                sg_jset(snap, "hubs", hubs);
                sg_jset(snap, "pipelines", pipelines);
                sg_jset(snap, "autre", sj_u64(1));
            }
            uint64_t a = sg_below(&g, 50);
            if (a == 0)
                now -= sg_range(&g, 1, 400000);
            else if (a <= 30)
                now += 10000;
            else if (a <= 40)
                now += sg_range(&g, 0, 60000);
            else
                now += sg_range(&g, 100000, 400000);
            sg_sb_json(&i, snap);
            sj_free(snap);
            sb_i(&i, now);
        }
        sg_cas(&O, "srx_etats", &i);
    }
    sg_sb_free(&i);
}

/* ---- Instants du passage figé ------------------------------------------------------------- */
/* Fichier ST_GEL_INSTANTS (gel-oracles/station-rinex.instants) : « sigqual <pid> <t0> »,
 * « declare <t0 en ms> », « run <t0> » (un par scénario, dans l'ordre). */
typedef struct {
    bool has_sigqual, has_declare;
    int64_t sq_pid, sq_t0, decl_t0;
    int64_t run[64];
    size_t n_run;
} instants;

static instants INST;

static void lire_instants(void)
{
    const char *p = getenv("ST_GEL_INSTANTS");
    if (!p || !*p) sg_panne("ST_GEL_INSTANTS absent (instants du passage figé)");
    FILE *f = fopen(p, "r");
    if (!f) sg_panne("ST_GEL_INSTANTS illisible");
    char mot[32];
    while (fscanf(f, "%31s", mot) == 1) {
        long long a = 0, b = 0;
        if (!strcmp(mot, "sigqual") && fscanf(f, "%lld %lld", &a, &b) == 2) {
            INST.has_sigqual = true;
            INST.sq_pid = a;
            INST.sq_t0 = b;
        } else if (!strcmp(mot, "declare") && fscanf(f, "%lld", &a) == 1) {
            INST.has_declare = true;
            INST.decl_t0 = a;
        } else if (!strcmp(mot, "run") && fscanf(f, "%lld", &a) == 1 && INST.n_run < SG_N(INST.run)) {
            INST.run[INST.n_run++] = a;
        } else {
            fclose(f);
            sg_panne("ST_GEL_INSTANTS mal formé");
        }
    }
    fclose(f);
}

/* ---- Flux RTCM du monde simulé (m_run.rs, `flux_idx`) -------------------------------------- */
typedef struct {
    uint8_t **f;
    size_t *len;
    size_t n, cap;
    size_t *idx;
    size_t nidx;
} trames;

static void tr_push(trames *t, const uint8_t *p, size_t n)
{
    if (t->n == t->cap) {
        size_t c = t->cap ? t->cap * 2 : 256;
        uint8_t **f = realloc(t->f, c * sizeof *f);
        if (!f) sg_panne("mémoire");
        t->f = f;
        size_t *l = realloc(t->len, c * sizeof *l);
        if (!l) sg_panne("mémoire");
        t->len = l;
        t->cap = c;
    }
    uint8_t *b = malloc(n ? n : 1);
    if (!b) sg_panne("mémoire");
    if (n) memcpy(b, p, n);
    t->f[t->n] = b;
    t->len[t->n++] = n;
}
static void tr_insert(trames *t, size_t at, const uint8_t *p, size_t n)
{
    tr_push(t, p, n);
    uint8_t *b = t->f[t->n - 1];
    for (size_t k = t->n - 1; k > at; k--) {
        t->f[k] = t->f[k - 1];
        t->len[k] = t->len[k - 1];
    }
    t->f[at] = b;
    t->len[at] = n;
}
static void tr_free(trames *t)
{
    for (size_t k = 0; k < t->n; k++) free(t->f[k]);
    free(t->f);
    free(t->len);
    free(t->idx);
    *t = (trames){0};
}

static void frame_of(trames *t, const uint8_t *payload, size_t len, bool coupe)
{
    uint8_t b[GC_MAX_FRAME];
    size_t n = 0;
    if (gc_encode_frame(payload, len, b, sizeof b, &n) != GC_OK) sg_panne("encode_frame");
    if (coupe) n /= 2;
    tr_push(t, b, n);
}

static void flux_idx(sg_rng *g, uint64_t seed, ge_epoch start, size_t n, double pas, trames *out)
{
    ge_sim_config cfg;
    ge_sim_config_default(&cfg);
    cfg.seed = seed;
    cfg.start = start;
    ge_sim_world w;
    if (ge_sim_world_new(&w, &cfg) != GC_OK) sg_panne("SimWorld::new");
    out->idx = calloc(n ? n : 1, sizeof *out->idx);
    if (!out->idx) sg_panne("mémoire");
    out->nidx = n;
    for (size_t e = 0; e < n; e++) {
        out->idx[e] = out->n;
        ge_epoch t = ge_epoch_add_secs(start, (double)e * pas);
        if (e % 20 == 0) {
            size_t total = 0;
            (void)ge_nav_store_sats(&w.nav, nullptr, 0, &total);
            gc_sat *sats = calloc(total ? total : 1, sizeof *sats);
            if (!sats) sg_panne("mémoire");
            (void)ge_nav_store_sats(&w.nav, sats, total, &total);
            for (size_t s = 0; s < total; s++) {
                const ge_ephemeris *eph;
                for (size_t k = 0; (eph = ge_nav_store_all(&w.nav, sats[s], k)); k++) {
                    if (eph->glonass) continue;
                    uint8_t p[GC_MAX_PAYLOAD];
                    size_t pl = 0;
                    int r = ge_eph_to_rtcm(&eph->k, p, sizeof p, &pl);
                    if (r == GC_OK)
                        frame_of(out, p, pl, false);
                    else if (r != GC_NONE)
                        sg_panne("to_rtcm");
                }
            }
            free(sats);
        }
        ge_epoch_obs ob;
        if (ge_sim_next_epoch(&w, t, &ob, nullptr) != GC_OK) sg_panne("next_epoch");
        ge_payloads pls = {0};
        if (ge_encode_msm7(&ob, 7, &pls) != GC_OK) sg_panne("encode_msm7");
        for (size_t q = 0; q < pls.n; q++) {
            bool coupe = sg_chance(g, 1, 300);
            frame_of(out, pls.items[q].data, pls.items[q].len, coupe);
        }
        ge_payloads_free(&pls);
        ge_epoch_obs_free(&ob);
        if (sg_chance(g, 1, 150)) {
            size_t nb = 1 + (size_t)sg_below(g, 40);
            uint8_t b[40];
            sg_bytes(g, b, nb);
            tr_push(out, b, nb);
        }
    }
    ge_sim_world_free(&w);
}

static ge_epoch from_unix(int64_t s) { return ge_epoch_from_unix_utc((double)s, nullptr); }

/* ---- sigqual (m_loops.rs) ----------------------------------------------------------------- */
static void sigqual(void)
{
    if (!INST.has_sigqual) sg_panne("instants : sigqual absent");
    sg_rng g = {0x51C90004ull};
    int64_t t0 = INST.sq_t0;
    sb_t i = {0};
    sb_u(&i, 6);
    static const double XS[] = {4201000.5, 10.0};
    for (int k = 0; k < 6; k++) {
        char id[64];
        snprintf(id, sizeof id, "sq%lld-%d", (long long)INST.sq_pid, k);
        ge_epoch st = from_unix(t0 - 3600 - (t0 % 60) - 18);
        size_t n = k == 5 ? 0 : 20 + (size_t)sg_below(&g, 60);
        trames fr = {0};
        flux_idx(&g, 400 + (uint64_t)k, st, n, 1.0, &fr);
        if (k % 3 == 1) {
            gc_station_position sp = {0};
            sp.msg_type = 1005;
            sp.station_id = 7;
            sp.gps = true;
            sp.x = SG_PICK(&g, XS);
            sp.y = 177000.0;
            sp.z = 4779000.0;
            uint8_t p[GC_1005_MAX_LEN], b[GC_MAX_FRAME];
            size_t pl = 0, bl = 0;
            if (gc_encode_1005(&sp, p, sizeof p, &pl) != GC_OK || gc_encode_frame(p, pl, b, sizeof b, &bl) != GC_OK)
                sg_panne("1005");
            tr_insert(&fr, 0, b, bl);
            if (sp.x < 1e6) {
                sp.x = 4201000.5;
                if (gc_encode_1005(&sp, p, sizeof p, &pl) != GC_OK || gc_encode_frame(p, pl, b, sizeof b, &bl) != GC_OK)
                    sg_panne("1005");
                tr_insert(&fr, 3, b, bl);
            }
        }
        sb_xs(&i, id);
        if (k % 3 == 0) {
            sb_f(&i, 4201000.123);
            sb_f(&i, 177000.456);
            sb_f(&i, 4779000.789);
        } else {
            sb_none(&i);
        }
        sb_u(&i, fr.n);
        for (size_t q = 0; q < fr.n; q++) sb_x(&i, fr.f[q], fr.len[q]);
        tr_free(&fr);
    }
    sg_cas(&O, "srx_sigqual", &i);
    sg_sb_free(&i);
}

/* ---- declare (m_declare.rs) --------------------------------------------------------------- */
typedef struct {
    const char *key, *instance;
    int64_t sg, rg, created;
} intent_t;

static const char *const KEYS[] = {
    "550e8400-e29b-41d4-a716-446655440000",
    "550e8400-e29b-41d4-a716-446655440000",
    "6ba7b810-9dad-41d1-80b4-00c04fd430c8",
    "550E8400E29B41D4A716446655440000",
    "{550e8400-e29b-41d4-a716-446655440000}",
    "urn:uuid:550e8400-e29b-41d4-a716-446655440000",
    "pas-une-cl\xc3\xa9",
};

static intent_t intent(sg_rng *g, int64_t t0)
{
    static const int64_t RG[] = {3, 3, 5}, SG[] = {1, 4}, AGE[] = {1000, 1000, 90000000};
    intent_t it = {0};
    it.rg = SG_PICK(g, RG);
    it.key = SG_PICK(g, KEYS);
    it.instance = "inst-1";
    it.sg = SG_PICK(g, SG);
    it.created = t0 - SG_PICK(g, AGE);
    return it;
}

static void body_of(sg_txt *t, const intent_t *it)
{
    sg_catf(t,
            "{\"expected_reference_generation\":%lld,\"mountpoint\":\"MP\",\"note\":\"\xc3\xa9 \xc2\xab x "
            "\xc2\xbb\",\"reason\":\"network_suggestion\"}",
            (long long)it->rg);
}

static void put_intent(sb_t *i, const intent_t *it)
{
    sb_xs(i, it->key);
    sb_xs(i, "base");
    sb_xs(i, "http://127.0.0.1:8080");
    sb_xs(i, it->instance);
    sb_xs(i, "MP");
    sb_i(i, it->sg);
    sb_i(i, it->rg);
    sb_i(i, it->created);
    sb_xs(i, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    sb_f(i, 0.01);
    sb_f(i, -0.02);
    sb_f(i, 0.0);
    sg_txt b = {0};
    body_of(&b, it);
    sb_x(i, sg_str(&b), b.n);
    sg_free(&b);
}

static void ack_of(sg_txt *t, const intent_t *it)
{
    sg_catf(t,
            "{\"accepted\":true,\"applied\":false,\"declaration_id\":7,\"kind\":\"reference_change\",\"mountpoint\":"
            "\"MP\",\"reference_generation\":%lld}",
            (long long)it->rg);
}

static void ok_json(sg_txt *t, const char *status, const char *body)
{
    sg_catf(t, "HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: {LEN}\r\nConnection: close\r\n\r\n%s",
            status, body);
}

/* `lookup_ok` (clés triées, comme serde_json::Value). */
static void lookup_of(sg_txt *t, const intent_t *rec, const char *key, const char *observed)
{
    sg_txt b = {0}, a = {0};
    body_of(&b, rec);
    char dg[65];
    st_sha256_hex(sg_str(&b), b.n, dg);
    ack_of(&a, rec);
    sg_catf(t,
            "{\"body_sha256\":\"%s\",\"hub_instance_id\":\"%s\",\"key\":\"%s\",\"kind\":\"reference_change\","
            "\"lookup_id\":\"{LOOKUP}\",\"observed_at_utc\":\"%s\",\"reference_generation\":%lld,\"result\":%s,"
            "\"source_generation\":%lld,\"stale_after_s\":30,\"state\":\"committed\",\"status_code\":202,"
            "\"time_scale\":\"UTC\"}",
            dg, rec->instance, key, observed, (long long)rec->rg, sg_str(&a), (long long)rec->sg);
    sg_free(&b);
    sg_free(&a);
}

static void declare(void)
{
    if (!INST.has_declare) sg_panne("instants : declare absent");
    sg_rng g = {0xDEC10005ull};
    sb_t i = {0};
    for (int c = 0; c < 300; c++) {
        int64_t t0 = INST.decl_t0;
        uint64_t prep = sg_below(&g, 5);
        intent_t rec = intent(&g, t0);
        if (prep > 0 && rec.key[0] != '5' && rec.key[0] != '6') rec.key = KEYS[0];
        if (prep > 0) rec.created = t0 - 1000;
        sb_u(&i, prep);
        if (prep > 0) put_intent(&i, &rec);
        intent_t prop;
        if (prep > 0 && prep < 4 && sg_chance(&g, 3, 4)) {
            prop = rec;
            if (sg_chance(&g, 1, 6)) prop.instance = "inst-2";
        } else {
            prop = intent(&g, t0);
            if (prep == 4) prop.rg = rec.rg + 1;
        }
        put_intent(&i, &prop);
        sg_txt sc = {0}, x = {0};
        switch (sg_below(&g, 13)) {
        case 0:
        case 1:
        case 2:
            ack_of(&x, &prop);
            ok_json(&sc, "202 Accepted", sg_str(&x));
            break;
        case 3:
            ok_json(&sc, "409 Conflict", "{\"code\":\"generation_mismatch\",\"error\":\"g\xc3\xa9n\xc3\xa9ration\",\"retryable\":false}");
            break;
        case 4:
            sg_cat(&sc, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: {LEN}\r\nConnection: close\r\n\r\npanne");
            break;
        case 5:
            ok_json(&sc, "200 OK", "{pas du json");
            break;
        case 6:
            sg_cat(&sc, "CLOSE");
            break;
        case 7:
            sg_cat(&sc, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 400\r\nConnection: close\r\n\r\n{\"a\":");
            break;
        case 8:
            sg_cat(&sc, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 5000000\r\nConnection: close\r\n\r\n");
            break;
        case 9:
            sg_cat(&sc, "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
            break;
        case 10:
            lookup_of(&x, &rec, rec.key, "{NOW}");
            ok_json(&sc, "200 OK", sg_str(&x));
            break;
        case 11:
            lookup_of(&x, &rec, "autre", "{NOW}");
            ok_json(&sc, "200 OK", sg_str(&x));
            break;
        default:
            lookup_of(&x, &rec, rec.key, "2020-01-01T00:00:00Z");
            ok_json(&sc, "200 OK", sg_str(&x));
        }
        if (prep > 0 && prep < 4 && sg_chance(&g, 2, 3)) {
            sg_vide(&sc);
            sg_vide(&x);
            lookup_of(&x, &rec, rec.key, "{NOW}");
            ok_json(&sc, "200 OK", sg_str(&x));
        }
        sb_x(&i, sg_str(&sc), sc.n);
        sg_free(&sc);
        sg_free(&x);
        sg_cas(&O, "srx_declare", &i);
    }
    sg_sb_free(&i);
}

/* ---- run (m_run.rs) ----------------------------------------------------------------------- */
static void day_of(char out[16], int64_t s)
{
    time_t t = (time_t)s;
    struct tm tm;
    if (!gmtime_r(&t, &tm)) sg_panne("gmtime");
    strftime(out, 16, "%Y%m%d", &tm);
}

static double div_euclid(double a, double b)
{
    double q = trunc(a / b);
    if (fmod(a, b) < 0.0) return b > 0.0 ? q - 1.0 : q + 1.0;
    return q;
}

static int cmp_sz(const void *a, const void *b)
{
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return x < y ? -1 : x > y;
}

static void run(void)
{
    sg_rng g = {0x52580001ull};
    size_t n = 24;
    sb_t i = {0};
    if (INST.n_run != n + 1) sg_panne("instants : 25 scénarios de run attendus");
    static const double PAS[] = {30.0, 30.0, 10.0, 15.0};
    static const double VER[] = {3.04, 3.05, 4.02};
    static const double IV[] = {0.0, 1.0, 30.0, 60.0};
    static const uint64_t KEEP[] = {30, 30, 30, 1, 2};
    static const char *const MK[] = {"base", "maba", "x9"};
    for (size_t k = 0; k < n + 1; k++) {
        bool est_long = k == n;
        int64_t t0 = INST.run[k];
        int64_t hour0 = t0 - ((t0 % 3600) + 3600) % 3600;
        int64_t day0 = t0 - ((t0 % 86400) + 86400) % 86400;
        bool daily = !est_long && sg_chance(&g, 1, 5);
        double pas = SG_PICK(&g, PAS);
        int64_t start_s;
        size_t n_ep;
        if (est_long) {
            start_s = hour0 - 3600 + 600;
            n_ep = 40;
        } else if (daily) {
            int64_t d = day0;
            if (t0 - day0 < 1800) d -= 86400;
            start_s = d - 600;
            n_ep = (size_t)(1200.0 / pas);
        } else {
            int64_t back = 1 + (int64_t)sg_below(&g, 2);
            int64_t off = 3600 - 60 * (1 + (int64_t)sg_below(&g, 10));
            int64_t span = 1800 + (int64_t)sg_below(&g, (uint64_t)(3600 * back));
            start_s = hour0 - back * 3600 - 3600 + off;
            n_ep = (size_t)((double)span / pas);
        }
        ge_epoch st = from_unix(start_s - 18);
        if (n_ep < 4) n_ep = 4;
        trames fr = {0};
        flux_idx(&g, 7000 + (uint64_t)k, st, n_ep, pas, &fr);
        const char *push = nullptr;
        switch (sg_below(&g, 10)) {
        case 0:
        case 1:
            break;
        case 2:
            push = "depot:";
            break;
        case 3:
            push = est_long ? "depot:rinex/" : "-mauvais:x";
            break;
        default:
            push = "depot:rinex/";
        }
        double version = SG_PICK(&g, VER);
        double interval = SG_PICK(&g, IV);
        uint64_t keep = SG_PICK(&g, KEEP);
        /* Comme l'oracle (m_run.rs) : scénario journalier lancé moins de 30 min après minuit UTC
         * (jour fermé = avant-hier), keep_days gardé à 2 au moins, pour que la purge ne coure pas
         * contre la publication. Même tirage. Jamais vrai pour les instants figés (12:00 UTC). */
        if (daily && t0 - day0 < 1800 && keep < 2) keep = 2;
        bool gz = sg_chance(&g, 1, 2);
        bool hat = sg_chance(&g, 1, 3);
        const char *mk = SG_PICK(&g, MK);
        ge_ds marker = {0};
        st_marker_from(&marker, mk, strlen(mk));
        bool has_st = sg_chance(&g, 1, 2);
        bool st_rx = false, st_ant = false, st_h = false, st_ecef = false;
        if (has_st) {
            st_rx = sg_chance(&g, 1, 2);
            st_ant = sg_chance(&g, 1, 2);
            st_h = sg_chance(&g, 1, 2);
            st_ecef = sg_chance(&g, 1, 2);
        }
        const char *rclone = sg_chance(&g, 1, 12) ? "/nonexistent/rclone" : "faux";
        sb_t rs = {0};
        size_t nrs = 0;
        if (sg_chance(&g, 1, 3)) {
            int64_t step = daily ? 86400 : 3600;
            int64_t base_p = daily ? day0 - 3 * 86400 : hour0 - 6 * 3600;
            uint64_t nr = 1 + sg_below(&g, 3);
            for (uint64_t r = 0; r < nr; r++) {
                int64_t s = base_p + (int64_t)r * step;
                size_t ne = 6 + (size_t)sg_below(&g, 10);
                trames fl = {0};
                flux_idx(&g, 9000 + (uint64_t)k * 7 + r, from_unix(s + 30 - 18), ne, 30.0, &fl);
                bool vide = sg_chance(&g, 1, 6);
                char day[16], nm[64];
                day_of(day, s);
                snprintf(nm, sizeof nm, ".spool-%lld.rtcm", (long long)s);
                sb_xs(&rs, day);
                sb_xs(&rs, nm);
                sg_txt cat = {0};
                if (!vide)
                    for (size_t q = 0; q < fl.n; q++) sg_cat_n(&cat, fl.f[q], fl.len[q]);
                sb_x(&rs, sg_str(&cat), cat.n);
                sg_free(&cat);
                tr_free(&fl);
                nrs++;
            }
            if (sg_chance(&g, 1, 3)) {
                char day[16];
                day_of(day, base_p);
                sb_xs(&rs, day);
                sb_xs(&rs, "autre.txt");
                sb_xs(&rs, "garde");
                nrs++;
            }
        }
        static const char *const CTL[] = {"fail _MN\n", "fail _MO\n", "failnl rnx\n", "silent _MN\n",
                                          "latin _MO\n", "big\n",     "bigerr\n",     "out bonjour\n"};
        uint64_t c0 = sg_below(&g, 12);
        const char *ctl0 = c0 < 8 ? CTL[c0] : "";
        sb_t steps = {0};
        size_t nsteps = 0;
        bool busy = !est_long && push && !strncmp(push, "depot", 5) && !strcmp(rclone, "faux") && sg_chance(&g, 1, 5);
        if (est_long) {
            size_t a = fr.n / 2;
            sb_tok(&steps, "f");
            sb_u(&steps, 0);
            sb_u(&steps, a);
            sb_tok(&steps, "w");
            sb_u(&steps, 61500);
            sb_u(&steps, 61500);
            sb_tok(&steps, "f");
            sb_u(&steps, a);
            sb_u(&steps, fr.n);
            sb_tok(&steps, "w");
            sb_u(&steps, 0);
            sb_u(&steps, 0);
            nsteps = 4;
        } else if (busy) {
            sb_tok(&steps, "c");
            sb_xs(&steps, "sleep 3\n");
            sb_tok(&steps, "f");
            sb_u(&steps, 0);
            sb_u(&steps, fr.n);
            sb_tok(&steps, "wn");
            sb_u(&steps, 100);
            sb_tok(&steps, "w");
            sb_u(&steps, 0);
            sb_u(&steps, 0);
            nsteps = 4;
        } else {
            double step = daily ? 86400.0 : 3600.0;
            size_t *pos = calloc(n_ep + 4, sizeof *pos);
            if (!pos) sg_panne("mémoire");
            size_t np = 0;
            for (size_t e = 1; e < n_ep; e++) {
                double a = div_euclid((double)(start_s - 18) + (double)(e - 1) * pas, step);
                double b = div_euclid((double)(start_s - 18) + (double)e * pas, step);
                if (a != b) {
                    size_t d = e + 1 + (size_t)sg_below(&g, 4);
                    if (d > n_ep - 1) d = n_ep - 1;
                    pos[np++] = fr.idx[d];
                }
            }
            if (sg_chance(&g, 1, 2)) pos[np++] = (size_t)sg_below(&g, fr.n);
            qsort(pos, np, sizeof *pos, cmp_sz);
            size_t m = 0;
            for (size_t q = 0; q < np; q++)
                if (m == 0 || pos[m - 1] != pos[q]) pos[m++] = pos[q];
            np = m;
            pos[np++] = fr.n;
            size_t a = 0;
            for (size_t q = 0; q < np; q++) {
                if (q == 1 && sg_chance(&g, 1, 4)) {
                    sb_tok(&steps, "c");
                    sb_xs(&steps, "");
                    nsteps++;
                }
                sb_tok(&steps, "f");
                sb_u(&steps, a);
                sb_u(&steps, pos[q]);
                sb_tok(&steps, "w");
                sb_u(&steps, 0);
                sb_u(&steps, 0);
                nsteps += 2;
                a = pos[q];
            }
            free(pos);
        }
        sb_i(&i, t0);
        sb_f(&i, version);
        sb_u(&i, daily ? 1 : 0);
        sb_f(&i, interval);
        sb_u(&i, keep);
        sb_b(&i, gz);
        sb_b(&i, hat);
        if (push)
            sb_xs(&i, push);
        else
            sb_none(&i);
        sb_x(&i, marker.s ? marker.s : "", marker.len);
        ge_ds_free(&marker);
        if (!has_st) {
            sb_none(&i);
        } else {
            sb_tok(&i, "st");
            if (st_rx)
                sb_xs(&i, "SEPT MOSAIC-X5");
            else
                sb_none(&i);
            if (st_ant)
                sb_xs(&i, "TRM59800.00     NONE");
            else
                sb_none(&i);
            sb_none(&i);
            sb_of(&i, st_h, 1.5);
            if (st_ecef) {
                sb_f(&i, 4201000.123);
                sb_f(&i, 177000.456);
                sb_f(&i, 4779000.789);
            } else {
                sb_none(&i);
            }
        }
        sb_xs(&i, rclone);
        sb_xs(&i, ctl0);
        sb_u(&i, nrs);
        if (rs.n) sb_tok(&i, rs.s);
        sg_sb_free(&rs);
        sb_u(&i, fr.n);
        for (size_t q = 0; q < fr.n; q++) sb_x(&i, fr.f[q], fr.len[q]);
        sb_u(&i, nsteps);
        if (steps.n) sb_tok(&i, steps.s);
        sg_sb_free(&steps);
        tr_free(&fr);
        sg_cas(&O, est_long ? "srx_run_long" : "srx_run", &i);
    }
    sg_sb_free(&i);
}

int gel_generer(FILE *f)
{
    O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    bool horloge = sg_veut(seuls, "declare") || sg_veut(seuls, "run") || sg_veut(seuls, "loops");
    if (horloge) lire_instants();
    if (sg_veut(seuls, "loops")) {
        fluxhist();
        etats();
        sigqual();
    }
    if (sg_veut(seuls, "declare")) declare();
    if (sg_veut(seuls, "run")) run();
    fprintf(stderr, "générateur de la tranche 2 (rinex, boucles) : %llu cas écrits\n", O.n);
    return O.erreur ? 1 : 0;
}
