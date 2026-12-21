/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_etats.rs (journal
 * des états sur un vrai dossier, lifecycle).
 *
 * Horloge : la famille `etats` de l'oracle Rust tourne, au gel, sous une horloge murale figée
 * (libfaketime, FAKETIME="2026-12-17 12:30:00" de station/gel_oracles.sh) : chaque entrée écrite
 * porte l'instant 1797510600000 ms (2026-12-17T12:30:00+00:00). Le générateur tient le même
 * journal avec les fonctions `_at` du C à cet instant, et relit, comme l'oracle, l'identifiant et
 * l'instant de la dernière ligne. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_etats.h"

#define FIGE_MS 1797510600000ll
#define FIGE_AT "2026-12-17T12:30:00+00:00"

static const char *const SUJETS[4] = {"hub", "ssr", "securite", "\xc3\xa9"};
static const char *const NIVEAUX[5] = {"good", "info", "warn", "crit", ""};

static int64_t instant(sg_rng *g)
{
    static const int64_t BORNES[8] = {INT64_MIN, INT64_MAX, -8334601228800001ll, -8334601228800000ll,
                                      8210266876799999ll, 8210266876800000ll, -1, 0};
    if (sg_chance(g, 1, 5)) return SG_PICK(g, BORNES);
    return 1796175102000ll + sg_range(g, -10000000, 10000000);
}

/* Dernière ligne du journal (`lines().last()`), lue en JSON : identifiant (milliseconde après le
 * dernier « - ») et instant ; faux si absente ou illisible. */
static bool derniere(const char *file, int64_t *ms, sg_txt *at, bool *has_id)
{
    *has_id = false;
    FILE *f = fopen(file, "rb");
    if (!f) return false;
    sg_txt t = {0};
    char b[4096];
    size_t r;
    sg_cat_n(&t, "", 0);
    while ((r = fread(b, 1, sizeof b, f)) > 0) sg_cat_n(&t, b, r);
    fclose(f);
    gs_liste l = {0};
    gs_lines(&l, t.s, t.n);
    sg_free(&t);
    if (!l.n) {
        gs_lfree(&l);
        return false;
    }
    sj *v = sj_parse(sg_str(&l.v[l.n - 1]), l.v[l.n - 1].n);
    gs_lfree(&l);
    if (!v) return false;
    const char *p;
    size_t n;
    *ms = 0;
    if (sj_as_str(sj_get(v, "id"), &p, &n)) {
        *has_id = true;
        const char *d = p;
        for (size_t k = 0; k < n; k++)
            if (p[k] == '-') d = p + k + 1;
        size_t dn = (size_t)(p + n - d);
        /* `parse::<i64>()` : signe facultatif, chiffres seuls. */
        char buf[32];
        bool ok = dn > 0 && dn < sizeof buf;
        if (ok) {
            memcpy(buf, d, dn);
            buf[dn] = 0;
            size_t s = (buf[0] == '+' || buf[0] == '-') ? 1 : 0;
            ok = buf[s] != 0;
            for (size_t k = s; buf[k] && ok; k++)
                if (buf[k] < '0' || buf[k] > '9') ok = false;
            if (ok) {
                errno = 0;
                char *e;
                long long x = strtoll(buf, &e, 10);
                ok = errno == 0 && *e == 0;
                if (ok) *ms = x;
            }
        }
        if (!ok) *ms = 0;
    }
    if (sj_as_str(sj_get(v, "at_utc"), &p, &n)) sg_cat_n(at, p, n);
    sj_free(v);
    return true;
}

static void xs6(sb_t *i, int64_t op, const char *s, const char *lv, const sg_txt *title, const sg_txt *reason,
                const sg_txt *cause, const sg_txt *todo)
{
    sb_u(i, (uint64_t)op);
    sb_xs(i, s);
    sb_xs(i, lv);
    gs_xt(i, title);
    gs_xt(i, reason);
    gs_xt(i, cause);
    gs_xt(i, todo);
}

void gs_etats(void)
{
    sg_rng g = {0xE7A7ull};
    char dir[160], file[256];
    mkdir("/tmp/essai-0", 0700);
    snprintf(dir, sizeof dir, "/tmp/essai-0/station-gen-etats-%ld", (long)getpid());
    snprintf(file, sizeof file, "%s/%s", dir, ST_ETATS_FILE);
    for (int k = 0; k < 600; k++) {
        unlink(file);
        rmdir(dir);
        if (mkdir(dir, 0700) != 0) sg_panne("dossier du journal des états");
        sb_t i = {0};
        sg_txt init = {0};
        bool has_init = true;
        switch (sg_below(&g, 6)) {
        case 0:
            has_init = false;
            break;
        case 1:
            sg_cat(&init, "\xff\xfe pas utf8\n");
            break;
        case 2: {
            int64_t n = sg_range(&g, 490, 520);
            for (int64_t q = 0; q < n; q++) sg_catf(&init, "{\"subject\":\"hub\",\"level\":\"warn\",\"n\":%lld}\n", (long long)q);
            break;
        }
        case 3: {
            const char *s = SG_PICK(&g, SUJETS);
            const char *lv = SG_PICK(&g, NIVEAUX);
            sg_catf(&init, "{\"subject\":\"%s\",\"level\":\"%s\"}\nnimporte\n\r\n{}\n{\"subject\":\"hub\",\"level\":3}", s, lv);
            break;
        }
        default:
            sg_cat(&init, "{\"subject\":\"hub\",\"level\":\"crit\"}\n{\"subject\":\"ssr\",\"level\":\"good\"}\r\n");
            break;
        }
        if (has_init) {
            FILE *f = fopen(file, "wb");
            if (!f) sg_panne("journal des états");
            if (init.n) fwrite(init.s, 1, init.n, f);
            fclose(f);
            gs_xt(&i, &init);
        } else {
            sb_none(&i);
        }
        int64_t n = sg_range(&g, 1, 30);
        sb_i(&i, n);
        for (int64_t q = 0; q < n; q++) {
            const char *s = SG_PICK(&g, SUJETS);
            const char *lv = SG_PICK(&g, NIVEAUX);
            sg_txt title = {0}, reason = {0}, cause = {0}, todo = {0}, link = {0};
            sg_cat_n(&title, "", 0);
            sg_cat_n(&reason, "", 0);
            sg_cat_n(&cause, "", 0);
            sg_cat_n(&todo, "", 0);
            sg_chaine(&g, 6, &title);
            if (sg_chance(&g, 1, 8)) {
                int64_t r = sg_range(&g, 390, 410);
                for (int64_t z = 0; z < r; z++) sg_cat(&reason, "\xc3\xa9");
            } else {
                sg_chaine(&g, 10, &reason);
            }
            sg_chaine(&g, 6, &cause);
            sg_chaine(&g, 6, &todo);
            bool has_link = sg_chance(&g, 1, 2);
            if (has_link) {
                sg_cat_n(&link, "", 0);
                sg_chaine(&g, 4, &link);
            }
            const char *lk = has_link ? sg_str(&link) : nullptr;
            switch (sg_below(&g, 8)) {
            case 2: {
                bool has_since = !sg_chance(&g, 1, 4);
                int64_t since = has_since ? instant(&g) : 0;
                bool r = st_etats_record_since_at(dir, s, lv, sg_str(&title), sg_str(&reason), sg_str(&cause),
                                                  sg_str(&todo), lk, has_since, since, FIGE_MS, FIGE_AT);
                int64_t ms = 0;
                sg_txt at = {0};
                sg_cat_n(&at, "", 0);
                if (r) {
                    bool hid;
                    if (!derniere(file, &ms, &at, &hid) || !hid) sg_panne("journal : dernière ligne");
                }
                xs6(&i, 3, s, lv, &title, &reason, &cause, &todo);
                if (has_link)
                    gs_xt(&i, &link);
                else
                    sb_none(&i);
                sb_i(&i, ms);
                gs_xt(&i, &at);
                if (has_since)
                    sb_i(&i, since);
                else
                    sb_none(&i);
                sg_free(&at);
                break;
            }
            case 3: {
                int64_t since = instant(&g);
                int64_t now = instant(&g);
                (void)st_etats_record_brief(dir, s, sg_str(&title), sg_str(&reason), sg_str(&cause), since, now);
                xs6(&i, 4, s, lv, &title, &reason, &cause, &todo);
                sb_i(&i, since);
                sb_i(&i, now);
                break;
            }
            case 0: {
                uint64_t m = sg_below(&g, 600);
                sb_u(&i, 2);
                sb_u(&i, m);
                break;
            }
            case 1: {
                st_etats_record_event_at(dir, s, lv, sg_str(&title), sg_str(&reason), sg_str(&cause), sg_str(&todo),
                                         FIGE_MS, FIGE_AT);
                int64_t ms = 0;
                sg_txt at = {0};
                sg_cat_n(&at, "", 0);
                bool hid = false;
                if (!derniere(file, &ms, &at, &hid)) {
                    ms = 0;
                    sg_vide(&at);
                } else if (!hid) {
                    ms = 0; /* « x-0 » */
                }
                xs6(&i, 1, s, lv, &title, &reason, &cause, &todo);
                sb_i(&i, ms);
                gs_xt(&i, &at);
                sg_free(&at);
                break;
            }
            default: {
                bool r = st_etats_record_at(dir, s, lv, sg_str(&title), sg_str(&reason), sg_str(&cause), sg_str(&todo),
                                            lk, FIGE_MS, FIGE_AT);
                int64_t ms = 0;
                sg_txt at = {0};
                sg_cat_n(&at, "", 0);
                if (r) {
                    bool hid;
                    if (!derniere(file, &ms, &at, &hid) || !hid) sg_panne("journal : dernière ligne");
                }
                xs6(&i, 0, s, lv, &title, &reason, &cause, &todo);
                if (has_link)
                    gs_xt(&i, &link);
                else
                    sb_none(&i);
                sb_i(&i, ms);
                gs_xt(&i, &at);
                sg_free(&at);
                break;
            }
            }
            sg_free(&title);
            sg_free(&reason);
            sg_free(&cause);
            sg_free(&todo);
            sg_free(&link);
        }
        gs_cas("st_etats", &i);
        sg_sb_free(&i);
        sg_free(&init);
    }
    unlink(file);
    rmdir(dir);
    for (int k = 0; k < 3000; k++) {
        static const char *const ST[] = {"ok", "refused", "error", "retry", "connecting", ""};
        uint64_t ns = sg_below(&g, 4);
        const char *states[4];
        for (uint64_t q = 0; q < ns; q++) states[q] = SG_PICK(&g, ST);
        sg_txt err = {0};
        bool has_err = true;
        switch (sg_below(&g, 4)) {
        case 0:
            has_err = false;
            break;
        case 1: {
            static const char *const E[] = {
                "Certificat invalide", "r\xc3\xa9seau INJOIGNABLE", "Network down", "operation TIMED OUT",
                "R\xc3\x89SEAU coup\xc3\xa9", "\xce\xa3\xce\x91\xce\xa3", "network : error sending request",
                "503 unavailable : service momentan\xc3\xa9ment indisponible",
            };
            sg_cat(&err, SG_PICK(&g, E));
            break;
        }
        default:
            sg_cat_n(&err, "", 0);
            sg_chaine(&g, 8, &err);
            break;
        }
        static const int NET[] = {-1, 1, 0};
        int net = SG_PICK(&g, NET);
        sb_t i = {0};
        sb_u(&i, ns);
        for (uint64_t q = 0; q < ns; q++) sb_xs(&i, states[q]);
        if (has_err)
            gs_xt(&i, &err);
        else
            sb_none(&i);
        if (net < 0)
            sb_none(&i);
        else
            sb_b(&i, net == 1);
        gs_cas("st_hub_meaning", &i);
        sg_sb_free(&i);
        sg_free(&err);
    }
}

/* ---- lifecycle --------------------------------------------------------------------------- */
static void jstr(sg_txt *t, const char *s)
{
    sj *v = sg_j(sj_str(s));
    sg_jtexte(t, v, false);
    sj_free(v);
}

void gs_lifecycle(void)
{
    sg_rng g = {0x11FEull};
    for (int k = 0; k < 6000; k++) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        switch (sg_below(&g, 6)) {
        case 0: {
            static const char *const VE[] = {"0.1.0", "0.0.9", "\xc3\xa9"};
            st_run r = {0};
            r.version = (char *)SG_PICK(&g, VE);
            uint64_t x = sg_next(&g);
            r.started_ms = (int64_t)x >> sg_below(&g, 64);
            r.has_exit_ms = sg_chance(&g, 1, 2);
            if (r.has_exit_ms) r.exit_ms = (int64_t)sg_next(&g);
            sg_txt cause = {0};
            if (sg_chance(&g, 1, 2)) {
                sg_cat_n(&cause, "", 0);
                sg_chaine(&g, 8, &cause);
                r.exit_cause = cause.s;
            }
            if (sg_chance(&g, 1, 2)) {
                ge_ds d = {0};
                st_run_json_pretty(&d, &r);
                sg_cat_n(&t, d.s ? d.s : "", d.len);
                ge_ds_free(&d);
            } else {
                sg_cat(&t, "{\"version\":");
                jstr(&t, r.version);
                sg_catf(&t, ",\"started_ms\":%lld,\"exit_ms\":", (long long)r.started_ms);
                if (r.has_exit_ms)
                    sg_catf(&t, "%lld", (long long)r.exit_ms);
                else
                    sg_cat(&t, "null");
                sg_cat(&t, ",\"exit_cause\":");
                if (r.exit_cause)
                    jstr(&t, r.exit_cause);
                else
                    sg_cat(&t, "null");
                sg_cat(&t, "}");
            }
            sg_free(&cause);
            break;
        }
        case 1: {
            static const char *const F[] = {
                "{\"version\":\"0.1.0\",\"started_ms\":5}",
                "{\"version\":\"0.1.0\",\"started_ms\":5,\"version\":\"x\"}",
                "{\"version\":\"0.1.0\",\"started_ms\":5,\"autre\":1,\"autre\":2}",
                "{\"version\":\"0.1.0\",\"started_ms\":5.0}",
                "{\"version\":\"0.1.0\",\"started_ms\":9223372036854775808}",
                "{\"version\":\"0.1.0\",\"started_ms\":-9223372036854775808,\"exit_ms\":null,\"exit_cause\":null}",
                "{\"version\":1,\"started_ms\":5}",
                "{\"started_ms\":5}",
                "[\"0.1.0\",5]",
                "[\"0.1.0\",5,7,\"c\"]",
                "[\"0.1.0\",5,7,\"c\",1]",
                "[\"0.1.0\"]",
                "[]",
                "{\"version\":\"0.1.0\",\"started_ms\":5,\"exit_ms\":\"x\"}",
                "{\"version\":\"0.1.0\",\"started_ms\":5,\"exit_cause\":3}",
                "null",
                "",
            };
            sg_cat(&t, SG_PICK(&g, F));
            break;
        }
        default: {
            sg_txt j = {0};
            sg_texte_json(&g, &j);
            sg_utf8_lossy((const unsigned char *)sg_str(&j), j.n, &t);
            sg_free(&j);
            break;
        }
        }
        st_run prev;
        bool has_prev = st_run_parse(sg_str(&t), t.n, &prev);
        static const char *const VER[] = {"0.1.0", "0.1.1"};
        const char *version = SG_PICK(&g, VER);
        bool has_boot = false;
        int64_t boot = 0;
        if (sg_below(&g, 3) != 0) {
            has_boot = true;
            int64_t b = has_prev ? prev.started_ms : 0;
            int64_t d = sg_range(&g, -5, 5);
            int64_t r;
            boot = __builtin_add_overflow(b, d, &r) ? (d > 0 ? INT64_MAX : INT64_MIN) : r;
        }
        if (has_prev) st_run_free(&prev);
        sb_t i = {0};
        gs_xt(&i, &t);
        sb_xs(&i, version);
        sb_ou(&i, has_boot, (uint64_t)boot);
        gs_cas("st_lifecycle", &i);
        sg_sb_free(&i);
        sg_free(&t);
    }
    for (int k = 0; k < 3000; k++) {
        int64_t ms;
        switch (sg_below(&g, 5)) {
        case 0: {
            static const int64_t P[] = {0, -1, 1, INT64_MIN, INT64_MAX, 253402300799999ll, 253402300800000ll,
                                        -62135596800000ll, -62135596800001ll, 8210266876799999ll, 8210266876800000ll,
                                        -8334601228800000ll, -8334601228800001ll};
            ms = SG_PICK(&g, P);
            break;
        }
        case 1:
            ms = (int64_t)sg_next(&g);
            break;
        default:
            ms = sg_range(&g, 0, 4102444800000ll);
            break;
        }
        sb_t i = {0};
        sb_i(&i, ms);
        gs_cas("st_fmt_ms", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 1000; k++) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        switch (sg_below(&g, 4)) {
        case 0: {
            uint64_t x = sg_next(&g);
            int64_t v = (int64_t)x >> sg_below(&g, 64);
            sg_catf(&t, "cpu 1 2 3\nbtime %lld\nprocesses 5\n", (long long)v);
            break;
        }
        case 1:
            sg_catf(&t, "btime  %lld \r\n", (long long)sg_range(&g, -5, 5));
            break;
        case 2:
            sg_cat(&t, "btime\nbtime x\nbtime 7\n");
            break;
        default:
            sg_chaine(&g, 10, &t);
            break;
        }
        sb_t i = {0};
        gs_xt(&i, &t);
        gs_cas("st_boot_ms", &i);
        sg_sb_free(&i);
        sg_free(&t);
    }
}
