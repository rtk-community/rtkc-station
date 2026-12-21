/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du diagnostic (oracle-station-diag), sans Rust (sortie du
 * Rust, étape 7 : c_port/station/gel-oracles/README.md). Refait, octet pour octet, la colonne des
 * entrées de l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de tok.rs) :
 * m_system.rs, m_serde.rs, m_backup.rs, m_agents.rs, m_diag.rs, m_pilier.rs. Les décisions de
 * l'oracle qui passent par une fonction de la Station (minuscules de Rust, hôte d'une sortie,
 * mémoire apprise écrite en JSON) sont prises par la même fonction du C, dont la parité est celle
 * de l'oracle ; les flux du contrôle de position viennent du simulateur du moteur C (même port
 * que flux_pilier, prouvé au bit près par make essai-flux-pilier).
 *
 * Mis à part (station/geler_oracles.py, SPECIAUX) :
 * - sd_bk_archive n'est pas écrit : l'oracle tire ses clés age et chiffre au hasard (clé de
 *   fichier, nonce), l'entrée porte l'archive ; vérifiée à part par l'aller-retour en C
 *   (c_diag.c, `bk_aller_retour`) ;
 * - sd_bk_run porte la clé de sauvegarde tirée par l'oracle : le générateur tire la sienne (même
 *   forme) ; seules les sorties sont jugées.
 *
 * Effets de bord voulus : comme l'oracle, le générateur pose les arborescences /sys factices du cas
 * sd_dg_storage sous /tmp/essai-0/sd-oracle-diag (le programme d'essai les relit).
 *
 *   GC_GEL_GENERER=<entrées> test_station_diag /dev/null
 *   ST_GEL_SEULS=system,backup,agents,diag,pilier : seulement ces parties (comme ST_ORACLE_SEULS) */
#define _DEFAULT_SOURCE
#include "st_test/sgel_json.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sim.h"
#include "gnss_engine/ge_time.h"
#include "station/st_agents.h"
#include "station/st_backup.h"

static sg_sortie O;

static void cas(const char *nom, sb_t *in) { sg_cas(&O, nom, in); }

/* ---- Outils ------------------------------------------------------------------------------- */
static void xs(sb_t *b, const char *s) { sb_x(b, s, strlen(s)); }
static void xt(sb_t *b, const sg_txt *t) { sb_x(b, sg_str(t), t->n); }

/* Sortie hexadécimale « x… » d'un gestionnaire du C, relue en octets. */
static void appel_x(const char *nom, const char *p, size_t n, sg_txt *res)
{
    sb_t e = {0}, s = {0};
    sb_x(&e, p, n);
    if (!gel_appeler(nom, e.s, e.n, &s) || s.n < 1 || s.s[0] != 'x') sg_panne(nom);
    for (size_t k = 1; k + 1 < s.n && s.s[k] != ' '; k += 2) {
        char h[3] = {s.s[k], s.s[k + 1], 0};
        char c = (char)strtoul(h, nullptr, 16);
        sg_cat_n(res, &c, 1);
    }
    sg_sb_free(&e);
    sg_sb_free(&s);
}

static void majuscules_ascii(sg_txt *t)
{
    for (size_t k = 0; k < t->n; k++)
        if (t->s[k] >= 'a' && t->s[k] <= 'z') t->s[k] = (char)(t->s[k] - 32);
}

static sj *js(const char *s) { return sg_j(sj_str(s)); }
static sj *jst(const sg_txt *t) { return sg_j(sj_strn(sg_str(t), t->n)); }
static sj *ji(int64_t v) { return sg_j(v < 0 ? sj_i64(v) : sj_u64((uint64_t)v)); }
static sj *ju(uint64_t v) { return sg_j(sj_u64(v)); }
static sj *jf(double v) { return sg_j(sj_f64(v)); }
static sj *jb(bool v) { return sg_j(sj_bool(v)); }
static sj *jnul(void) { return sg_j(sj_null()); }
static void jx(sb_t *b, sj *v)
{
    sg_sb_json(b, v);
    sj_free(v);
}

/* Écriture de fichiers (arborescences des cas). */
static void mkdir_p(const char *p)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(b, 0755);
            *s = '/';
        }
    mkdir(b, 0755);
}
static void parent_p(const char *p)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    char *s = strrchr(b, '/');
    if (s && s != b) {
        *s = 0;
        mkdir_p(b);
    }
}
static void ecrire_f(const char *p, const void *d, size_t n)
{
    parent_p(p);
    FILE *f = fopen(p, "wb");
    if (!f) sg_panne(p);
    if (n && fwrite(d, 1, n, f) != n) sg_panne(p);
    if (fclose(f) != 0) sg_panne(p);
}
static void lien(const char *cible, const char *p)
{
    parent_p(p);
    if (symlink(cible, p) != 0) sg_panne(p);
}
static void rm_rf(const char *p)
{
    char cmd[4200];
    struct stat st;
    if (lstat(p, &st) != 0) return;
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", p);
    if (system(cmd) != 0) sg_panne("rm -rf");
}

/* Petite table triée (BTreeMap<String, _> de Rust : ordre des octets). */
typedef struct {
    char *k;
    double v;
    uint64_t u;
} kv;
typedef struct {
    kv *e;
    size_t n, cap;
} kvs;
static kv *kv_entree(kvs *m, const char *k, bool *neuf)
{
    size_t i = 0;
    for (; i < m->n; i++) {
        int c = strcmp(m->e[i].k, k);
        if (c == 0) {
            if (neuf) *neuf = false;
            return &m->e[i];
        }
        if (c > 0) break;
    }
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 8;
        kv *q = realloc(m->e, m->cap * sizeof *q);
        if (!q) sg_panne("mémoire");
        m->e = q;
    }
    memmove(m->e + i + 1, m->e + i, (m->n - i) * sizeof *m->e);
    m->n++;
    m->e[i] = (kv){.k = strdup(k)};
    if (!m->e[i].k) sg_panne("mémoire");
    if (neuf) *neuf = true;
    return &m->e[i];
}
static void kvs_free(kvs *m)
{
    for (size_t i = 0; i < m->n; i++) free(m->e[i].k);
    free(m->e);
    *m = (kvs){0};
}

/* ================================================================================================
 * m_system.rs
 * ============================================================================================== */
static const char *const MOTS[] = {
    "démarrage", "caster EXA1 coupé", "port absent", "EXA1 relié", "ΣΟΦΟΣ", "ΟΔΟΣ ΣΑΣ", "Σ", "ΑΣ b", "ὈΔΥΣΣΕΎΣ",
    "İstanbul", "code NBV83-8TTQN", "ABCDE-FGHJK.", "XABCDE-FGHJK", "ﬃ ligature", "ǅ titre", "ß straße", "Ꭰ cherokee",
    "x\u0345Σ", "A\u0307Σ\u0300", "a'Σ", "a.Σ.b", "ΣΣΣ", "  ", "", "\U00010400Σ", "ΑΣ\U0001F600",
};
static const char *const CIBLES[] = {"station_core::api", "station_core::output", "station_core::hub", "noyau", "SERVICE Σ"};
static const char *const NIVEAUX[] = {"error", "warn", "info", "debug", "trace"};

static void s_logs(void)
{
    sg_rng g = {0x5157e3};
    sb_t in = {0};
    for (int sc = 0; sc < 60; sc++) {
        size_t n_ev;
        switch (sc % 6) {
        case 0:
            n_ev = 0;
            break;
        case 1:
            n_ev = 2100 + (size_t)sg_below(&g, 200);
            break;
        default:
            n_ev = 1 + (size_t)sg_below(&g, 60);
        }
        sb_u(&in, n_ev);
        for (size_t k = 0; k < n_ev; k++) {
            char at[64];
            snprintf(at, sizeof at, "2026-11-21T10:%02zu:%02zu.%03zuZ", k / 60 % 60, k % 60, k % 1000);
            const char *lv = SG_PICK(&g, NIVEAUX);
            const char *tg = SG_PICK(&g, CIBLES);
            sg_txt m = {0};
            uint64_t nm = 1 + sg_below(&g, 3);
            for (uint64_t j = 0; j < nm; j++) {
                if (m.n) sg_cat(&m, " ");
                sg_cat(&m, SG_PICK(&g, MOTS));
            }
            if (n_ev > 1000) sg_catf(&m, " %zu", k);
            xs(&in, at);
            sb_tok(&in, lv);
            xs(&in, tg);
            xt(&in, &m);
            sg_free(&m);
        }
        uint64_t nq = 1 + sg_below(&g, 8);
        sb_u(&in, nq);
        for (uint64_t q = 0; q < nq; q++) {
            uint64_t n;
            switch (sg_below(&g, 4)) {
            case 0:
                n = 0;
                break;
            case 1:
                n = 1 + sg_below(&g, 5);
                break;
            case 2:
                n = 300;
                break;
            default:
                n = 2000;
            }
            static const char *const LV[] = {"error", "warn", "info", "debug", "trace", "", "WARN", "x"};
            const char *lv = SG_PICK(&g, LV);
            sg_txt t = {0};
            switch (sg_below(&g, 5)) {
            case 0:
                break;
            case 1:
                sg_cat(&t, SG_PICK(&g, MOTS));
                break;
            case 2: {
                const char *m = SG_PICK(&g, MOTS);
                appel_x("sd_lower", m, strlen(m), &t);
                break;
            }
            case 3: {
                static const char *const P[] = {"σ", "ς", "exa1", "ΣΑΣ", "Σ", "api", "service σ", "i\u0307stanbul", "ss", "•••"};
                sg_cat(&t, SG_PICK(&g, P));
                break;
            }
            default:
                sg_cat(&t, SG_PICK(&g, CIBLES));
                majuscules_ascii(&t);
            }
            sb_u(&in, n);
            xs(&in, lv);
            xt(&in, &t);
            sg_free(&t);
        }
        cas("sd_logs", &in);
    }
    static const char *const POOL[] = {"Σ", "Α", "Β", "Γ", "σ", "ς", "a", "A", " ", ".", "'", "\u0300", "\u0345", "\u0307",
                                       "ǅ", "İ", "1", "Σ", "X", "x", "-", "_", "\U00010400", "\U0001F600", "ß", "\u03c3",
                                       "\u2019", "·", ":"};
    for (int k = 0; k < 4000; k++) {
        uint64_t n = sg_below(&g, 12);
        sg_txt s = {0};
        for (uint64_t j = 0; j < n; j++) sg_cat(&s, SG_PICK(&g, POOL));
        xt(&in, &s);
        sg_free(&s);
        cas("sd_lower", &in);
    }
    sg_sb_free(&in);
}

static void s_power_watchdog(void)
{
    sb_t in = {0};
    static const char *const W[] = {"reboot", "poweroff", "", "x", "Reboot", "reboot\n", "é", "poweroff ", "halt"};
    for (size_t k = 0; k < SG_N(W); k++) {
        xs(&in, W[k]);
        cas("sd_power", &in);
    }
    static const char *const SOCK[][2] = {
        {nullptr, nullptr}, {"/run/x", nullptr}, {"", "120000000"},   {nullptr, "120000000"},
        {"@abstrait", ""},  {nullptr, "abc"},     {nullptr, "+5000000"}, {nullptr, "-1"},
        {nullptr, "18446744073709551615"}, {nullptr, "18446744073709551616"}, {nullptr, " 1"}, {nullptr, "999999"},
    };
    for (size_t k = 0; k < SG_N(SOCK); k++) {
        for (int j = 0; j < 2; j++) {
            if (SOCK[k][j])
                xs(&in, SOCK[k][j]);
            else
                sb_none(&in);
        }
        cas("sd_watchdog", &in);
    }
    static const char *const ST[] = {"READY=1", "WATCHDOG=1", "STATUS=é ok", ""};
    for (size_t k = 0; k < SG_N(ST); k++)
        for (int a = 0; a < 2; a++) {
            sb_b(&in, a);
            xs(&in, ST[k]);
            cas("sd_notify", &in);
        }
    sg_sb_free(&in);
}

static void trim_slash(const char *s, sg_txt *t)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == '/') n--;
    if (!n)
        sg_cat(t, "/");
    else
        sg_cat_n(t, s, n);
}

static void s_info(void)
{
    sg_rng g = {0x1f0};
    sb_t in = {0};
    for (int sc = 0; sc < 40; sc++) {
        bool with_bin = sc % 5 != 0;
        sb_b(&in, with_bin);
        if (with_bin) {
            static const char *const NAMES[] = {"0.9.0", "1.0.0", "history", "zz", "a b", "é", "0.10.0"};
            const char *made[7];
            size_t nm = 0;
            for (size_t k = 0; k < 7; k++)
                if (sg_chance(&g, 2, 3)) made[nm++] = NAMES[k];
            bool fich = sg_chance(&g, 1, 2);
            sb_u(&in, nm);
            for (size_t k = 0; k < nm; k++) xs(&in, made[k]);
            sb_b(&in, fich);
            static const char *const CUR[] = {"0.9.0", "1.0.0", "../bin/1.0.0", "/abs/2.0.0", "x/..", ".", "a/./"};
            static const char *const PREV[] = {"0.9.0", "1.0.0/.", "inexistant", "..", "/"};
            const char *cur = SG_PICK(&g, CUR);
            const char *prev = SG_PICK(&g, PREV);
            const char *nl_[3] = {"current", "previous", "lien-vers-dossier"};
            const char *tg[3] = {cur, prev, "1.0.0"};
            sb_t li = {0};
            size_t nl = 0;
            for (int k = 0; k < 3; k++)
                if (sg_chance(&g, 3, 4)) {
                    sg_txt t = {0};
                    trim_slash(tg[k], &t);
                    xs(&li, nl_[k]);
                    xt(&li, &t);
                    sg_free(&t);
                    nl++;
                }
            sb_u(&in, nl);
            if (li.n) sb_tok(&in, li.s);
            sg_sb_free(&li);
        }
        int64_t started;
        switch (sc % 4) {
        case 0:
            started = 1793440800123;
            break;
        case 1:
            started = -5;
            break;
        case 2:
            started = INT64_MAX;
            break;
        default:
            started = (int64_t)sg_below(&g, 1ull << 45);
        }
        bool inv = sg_chance(&g, 1, 3);
        bool master = sg_chance(&g, 1, 2);
        const char *cfgp = sg_chance(&g, 1, 2) ? "/etc/rtkc-station/station.toml" : "station é.toml";
        sb_i(&in, started);
        sb_b(&in, inv);
        sb_b(&in, master);
        xs(&in, cfgp);
        cas("sd_info", &in);
    }
    sg_sb_free(&in);
}

typedef struct {
    char *p;
    sg_txt b;
} spec_t;
typedef struct {
    spec_t *e;
    size_t n, cap;
} specs;
static void spec_push(specs *s, const char *p, const void *b, size_t n)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 32;
        spec_t *q = realloc(s->e, s->cap * sizeof *q);
        if (!q) sg_panne("mémoire");
        s->e = q;
    }
    s->e[s->n] = (spec_t){.p = strdup(p)};
    if (!s->e[s->n].p) sg_panne("mémoire");
    sg_cat_n(&s->e[s->n].b, b, n);
    s->n++;
}
static void specs_free(specs *s)
{
    for (size_t k = 0; k < s->n; k++) {
        free(s->e[k].p);
        sg_free(&s->e[k].b);
    }
    free(s->e);
    *s = (specs){0};
}

static void s_storage(void)
{
    sg_rng g = {0x5704};
    sb_t in = {0};
    for (int sc = 0; sc < 80; sc++) {
        specs spec = {0}, links = {0};
        static const char *const TYPES[] = {"SD", "MMC", "", "SD \n", "sd", "\u00a0SD"};
        static const char *const DISKS[][2] = {{"mmcblk0", "179:0"}, {"sda", "8:0"}, {"nvme0n1", "259:0"}, {"loop0", "7:0"},
                                               {"sdb", "8:16"},      {"zram0", "252:0"}, {"ram1", "1:1"}};
        char *used[64];
        size_t nu = 0;
        char p[128], q[512];
        if (sc % 9 != 0) {
            for (size_t k = 0; k < 7; k++) {
                if (k > 0 && sg_chance(&g, 1, 3)) continue;
                const char *name = DISKS[k][0], *dev = DISKS[k][1];
                snprintf(p, sizeof p, "sys/block/%s/", name);
                spec_push(&spec, p, "", 0);
                if (sg_chance(&g, 3, 4)) {
                    const char *t = SG_PICK(&g, TYPES);
                    snprintf(q, sizeof q, "%sdevice/type", p);
                    spec_push(&spec, q, t, strlen(t));
                }
                if (sg_chance(&g, 3, 4)) {
                    static const char *const R[] = {"0", "1", " 0\n", "2"};
                    const char *t = SG_PICK(&g, R);
                    snprintf(q, sizeof q, "%squeue/rotational", p);
                    spec_push(&spec, q, t, strlen(t));
                }
                if (sg_chance(&g, 1, 2)) {
                    static const char *const M[] = {"Samsung SSD 870", "ssd", "USB Disk", ""};
                    size_t mi = (size_t)sg_below(&g, 4);
                    snprintf(q, sizeof q, "%sdevice/model", p);
                    if (mi == 3)
                        spec_push(&spec, q, "\0", 1);
                    else
                        spec_push(&spec, q, M[mi], strlen(M[mi]));
                }
                char dv[64];
                snprintf(dv, sizeof dv, "%s\n", dev);
                snprintf(q, sizeof q, "%sdev", p);
                spec_push(&spec, q, dv, strlen(dv));
                char size[64];
                switch (sg_below(&g, 5)) {
                case 0:
                    size[0] = 0;
                    break;
                case 1:
                    snprintf(size, sizeof size, "abc");
                    break;
                case 2:
                    snprintf(size, sizeof size, "36028797018963968");
                    break;
                case 3:
                    snprintf(size, sizeof size, "36028797018963967");
                    break;
                default:
                    snprintf(size, sizeof size, "%llu", (unsigned long long)sg_below(&g, 1ull << 30));
                }
                snprintf(q, sizeof q, "%ssize", p);
                spec_push(&spec, q, size, strlen(size));
                if (sg_chance(&g, 1, 2)) {
                    char ds[32];
                    snprintf(ds, sizeof ds, "%llu", (unsigned long long)sg_below(&g, 40));
                    snprintf(q, sizeof q, "%sdiskseq", p);
                    spec_push(&spec, q, ds, strlen(ds));
                }
                uint64_t np = sg_below(&g, 3);
                for (uint64_t j = 1; j <= np; j++) {
                    char pn[64];
                    snprintf(pn, sizeof pn, "%sp%llu", name, (unsigned long long)j);
                    snprintf(q, sizeof q, "%s%s/partition", p, pn);
                    spec_push(&spec, q, "1", 1);
                    const char *colon = strchr(dev, ':');
                    char pd[64];
                    snprintf(pd, sizeof pd, "%.*s:%lu", (int)(colon - dev), dev, strtoul(colon + 1, nullptr, 10) + (unsigned long)j);
                    snprintf(q, sizeof q, "%s%s/dev", p, pn);
                    spec_push(&spec, q, pd, strlen(pd));
                    used[nu++] = strdup(pd);
                }
                if (sg_chance(&g, 1, 4)) {
                    snprintf(q, sizeof q, "%spas-partition/dev", p);
                    spec_push(&spec, q, "9:9", 3);
                }
                used[nu++] = strdup(dev);
            }
        }
        spec_push(&spec, "root/", "", 0);
        static const char *const POINTS[] = {"/", "/ssd", "/media/a b", "/data", "/ssd/archive", "/boot"};
        sg_txt mi = {0};
        bool ssd = false;
        for (size_t k = 0; k < 6; k++) {
            const char *mp = POINTS[k];
            if (k > 0 && sg_chance(&g, 1, 3)) continue;
            const char *dev = "0:42";
            if (nu && sg_chance(&g, 5, 6)) dev = used[sg_below(&g, nu)];
            sg_txt esc = {0};
            for (const char *c = mp; *c; c++) {
                if (*c == ' ')
                    sg_cat(&esc, "\\040");
                else
                    sg_cat_n(&esc, c, 1);
            }
            static const char *const OPTS[] = {"rw,relatime", "ro,noatime", "rw", "rwx", "ro"};
            const char *opts = SG_PICK(&g, OPTS);
            sg_catf(&mi, "%zu 1 %s / %s %s shared:1 - ext4 /dev/x rw\n", 20 + k, dev, sg_str(&esc), opts);
            sg_free(&esc);
            if (sg_chance(&g, 4, 5) && strcmp(mp, "/") != 0) {
                snprintf(q, sizeof q, "root%s/", mp);
                spec_push(&spec, q, "", 0);
            }
            if (!strcmp(mp, "/ssd")) ssd = true;
        }
        if (sg_chance(&g, 1, 4)) sg_cat(&mi, "court 1 2\n\n");
        if (sg_chance(&g, 1, 6)) {
            sg_vide(&mi);
            sg_cat(&mi, "\xef\xbf\xbd\xef\xbf\xbd");
        }
        spec_push(&spec, "mounts", sg_str(&mi), mi.n);
        sg_free(&mi);
        if (sg_chance(&g, 2, 3))
            spec_push(&spec, "root/proc/sys/kernel/random/boot_id", "0f1e2d3c-aaaa-bbbb-cccc-1234567890ab\n", 37);
        spec_push(&spec, "root/state/", "", 0);
        if (ssd) {
            spec_push(&spec, "root/ssd/archive/", "", 0);
            spec_push(&links, "root/archives", "ssd/archive", 11);
        }
        spec_push(&links, "root/boucle", "boucle", 6);
        sb_u(&in, spec.n);
        for (size_t k = 0; k < spec.n; k++) {
            xs(&in, spec.e[k].p);
            xt(&in, &spec.e[k].b);
        }
        sb_u(&in, links.n);
        for (size_t k = 0; k < links.n; k++) {
            xs(&in, links.e[k].p);
            xt(&in, &links.e[k].b);
        }
        sb_b(&in, sc % 13 == 5);
        cas("sd_storage", &in);
        for (size_t k = 0; k < nu; k++) free(used[k]);
        specs_free(&spec);
        specs_free(&links);
    }
    sg_rng h = {0x53a7};
    static const char *const BODIES[] = {
        "{\"smart_status\":{\"passed\":true}}", "{\"smart_status\":{\"passed\":false}}", "{\"smart_status\":{}}", "{}", "",
        "pas du json", "{\"smart_status\":{\"passed\":1}}", "{\"smart_status\":{\"passed\":true}} x", "[1]",
    };
    for (int k = 0; k < 400; k++) {
        const char *b = SG_PICK(&h, BODIES);
        int64_t code;
        switch (sg_below(&h, 4)) {
        case 0:
            code = -1;
            break;
        case 1:
            code = (int64_t)sg_below(&h, 8);
            break;
        case 2:
            code = (int64_t)sg_below(&h, 32) << 3;
            break;
        default:
            code = (int64_t)sg_below(&h, 256);
        }
        xs(&in, b);
        sb_i(&in, code);
        cas("sd_smart", &in);
    }
    /* storage_control : commandes (json! compact, clés triées). */
    char a64[65], a63[64], A64[65], a65[66];
    memset(a64, 'a', 64);
    a64[64] = 0;
    memset(a63, 'a', 63);
    a63[63] = 0;
    memset(A64, 'A', 64);
    A64[64] = 0;
    memset(a65, 'a', 65);
    a65[65] = 0;
    for (int k = 0; k < 15; k++) {
        sj *o = sg_j(sj_obj());
        static const char *const CMD[] = {"status", "status", "preview", "preview", "preview", "preview", "preview", "preview",
                                          "apply",  "apply",  "apply",   "apply",   "apply",   "autre",   "status"};
        sg_jset(o, "command", js(CMD[k]));
        switch (k) {
        case 1:
            sg_jset(o, "target", js("ssd"));
            break;
        case 2:
            sg_jset(o, "dataset", js("archives"));
            sg_jset(o, "target", js("ssd-one"));
            break;
        case 3:
            sg_jset(o, "dataset", js("../database"));
            sg_jset(o, "target", js("ssd"));
            break;
        case 4:
            sg_jset(o, "dataset", js(""));
            sg_jset(o, "target", js("ssd"));
            break;
        case 5:
            sg_jset(o, "dataset", js(a65));
            sg_jset(o, "target", js("ssd"));
            break;
        case 6:
            sg_jset(o, "dataset", js(a64));
            sg_jset(o, "target", js("b"));
            break;
        case 7:
            sg_jset(o, "dataset", js("é"));
            sg_jset(o, "target", js("b"));
            break;
        case 8:
            sg_jset(o, "plan_token", js(a64));
            sg_jset(o, "confirmed", jb(true));
            break;
        case 9:
            sg_jset(o, "plan_token", js(a64));
            sg_jset(o, "confirmed", jb(false));
            break;
        case 10:
            sg_jset(o, "plan_token", js(A64));
            sg_jset(o, "confirmed", jb(true));
            break;
        case 11:
            sg_jset(o, "plan_token", js(a63));
            sg_jset(o, "confirmed", jb(true));
            break;
        case 12:
            sg_jset(o, "plan_token", js(a64));
            break;
        case 14:
            sg_jset(o, "confirmed", jnul());
            break;
        default:
            break;
        }
        jx(&in, o);
        cas("sd_storage_cmd", &in);
    }
    static const char *const REP[][2] = {
        {"status", "{\"available\":true,\"datasets\":[{\"id\":\"archives\",\"path\":\"PRIVATE\"}],\"phase\":\"idle\",\"targets\":[{\"free_bytes\":500,\"id\":\"ssd-one\",\"kind\":\"ssd\",\"path\":\"P\"}]}"},
        {"status", "{\"available\":\"oui\",\"datasets\":[],\"phase\":\"applied\",\"targets\":[]}"},
        {"status", "{\"available\":true,\"datasets\":[],\"phase\":\"autre\",\"targets\":[]}"},
        {"status", "{\"available\":true,\"datasets\":[{\"id\":\"a\"},{\"id\":\"a\"}],\"phase\":\"idle\",\"targets\":[]}"},
        {"status", "{\"available\":true,\"datasets\":[{\"id\":\"a\"}],\"phase\":\"idle\",\"targets\":[{\"free_bytes\":1,\"id\":\"t\",\"kind\":\"hdd\"}]}"},
        {"status", "{\"available\":true,\"datasets\":[{\"id\":\"a\"}],\"phase\":\"idle\",\"targets\":[{\"free_bytes\":-1,\"id\":\"t\",\"kind\":\"ssd\"}]}"},
        {"status", "{\"available\":true,\"datasets\":[{\"id\":\"a/b\"}],\"phase\":\"idle\",\"targets\":[]}"},
        {"status", "{\"available\":true,\"phase\":\"idle\",\"targets\":[]}"},
        {"status", nullptr},
        {"preview", "{\"bytes\":4096,\"files\":3,\"plan_token\":\"B64\"}"},
        {"preview", "{\"files\":3,\"plan_token\":\"B64\"}"},
        {"preview", "{\"bytes\":1,\"files\":3,\"plan_token\":\"xyz\"}"},
        {"apply", "{\"original_retained\":true,\"phase\":\"switching\"}"},
        {"apply", "{\"original_retained\":1,\"phase\":\"switching\"}"},
        {"apply", "{\"phase\":3}"},
        {"autre", "{}"},
        {"status", "null"},
    };
    char b64[65];
    memset(b64, 'b', 64);
    b64[64] = 0;
    for (size_t k = 0; k < SG_N(REP); k++) {
        xs(&in, REP[k][0]);
        sg_txt t = {0};
        if (!REP[k][1]) {
            sg_cat(&t, "{\"available\":true,\"datasets\":[");
            for (int d = 0; d < 129; d++) sg_catf(&t, "%s{\"id\":\"d%d\"}", d ? "," : "", d);
            sg_cat(&t, "],\"phase\":\"idle\",\"targets\":[]}");
        } else {
            const char *s = REP[k][1], *b = strstr(s, "B64");
            if (b) {
                sg_cat_n(&t, s, (size_t)(b - s));
                sg_cat(&t, b64);
                sg_cat(&t, b + 3);
            } else
                sg_cat(&t, s);
        }
        sj *v = sj_parse(sg_str(&t), t.n);
        if (!v) sg_panne("sd_storage_reply");
        jx(&in, v);
        sg_free(&t);
        cas("sd_storage_reply", &in);
    }
    sg_sb_free(&in);
}

/* ---- m_serde.rs --------------------------------------------------------------------------- */
static const char *const SCLES[12] = {"command", "dataset", "target", "plan_token", "confirmed", "request",
                                      "code",    "action",  "x",      "",           "?",         "commandé"};
static void sd_objet(sg_rng *g, unsigned prof, sg_txt *t);
static void sd_valeur(sg_rng *g, unsigned prof, sg_txt *t)
{
    switch (sg_below(g, prof > 2 ? 7 : 10)) {
    case 0:
        sg_cat(t, "null");
        break;
    case 1: {
        static const char *const B[] = {"true", "false", "tru", "nul", "fals"};
        sg_cat(t, SG_PICK(g, B));
        break;
    }
    case 2:
    case 3: {
        static const char *const P[] = {"status", "preview", "apply", "archives", "ssd-1", "a",
                                        "",       "é",       "\\u0041", "\\\"",   "\\ud83d", "a\\nb"};
        sg_cat(t, "\"");
        sg_cat(t, SG_PICK(g, P));
        sg_cat(t, "\"");
        break;
    }
    case 4: {
        static const char *const N[] = {"0", "-1", "1.5", "1e3", "18446744073709551616", "-", "01", "1e"};
        sg_cat(t, SG_PICK(g, N));
        break;
    }
    case 5:
        sg_cat(t, "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"");
        break;
    case 6:
        sg_catf(t, "%llu", (unsigned long long)sg_below(g, 100));
        break;
    case 7: {
        uint64_t n = sg_below(g, 6);
        sg_cat(t, "[");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(t, ",");
            sd_valeur(g, prof + 1, t);
        }
        sg_cat(t, "]");
        break;
    }
    default:
        sd_objet(g, prof + 1, t);
    }
}
static void sd_objet(sg_rng *g, unsigned prof, sg_txt *t)
{
    uint64_t n = sg_below(g, 5);
    sg_cat(t, "{");
    for (uint64_t k = 0; k < n; k++) {
        const char *c = SG_PICK(g, SCLES);
        static const char *const SP[] = {"", " ", "\n", "\t"};
        const char *sp = SG_PICK(g, SP);
        if (k) sg_cat(t, ",");
        sg_catf(t, "%s\"%s\"%s:%s", sp, c, sp, sp);
        sd_valeur(g, prof, t);
    }
    sg_cat(t, "}");
}
static void sd_corps(sg_rng *g, sg_txt *out)
{
    sg_txt cmd = {0};
    switch (sg_below(g, 4)) {
    case 0:
        sg_cat(&cmd, "{\"command\":\"status\"}");
        break;
    case 1:
        sg_cat(&cmd, "{\"command\":\"preview\",\"dataset\":\"archives\",\"target\":\"ssd-1\"}");
        break;
    case 2:
        sg_cat(&cmd, "{\"command\":\"apply\",\"plan_token\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
                     "\"confirmed\":true}");
        break;
    default:
        sd_objet(g, 1, &cmd);
    }
    sg_txt s = {0};
    switch (sg_below(g, 10)) {
    case 0:
        sd_valeur(g, 0, &s);
        break;
    case 1: {
        uint64_t n = sg_below(g, 3);
        sg_cat(&s, "[");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(&s, ",");
            sd_valeur(g, 1, &s);
        }
        sg_cat(&s, "]");
        break;
    }
    case 2: {
        uint64_t n = sg_below(g, 6);
        sg_cat(&s, "{\"request\":[");
        for (uint64_t k = 0; k < n; k++) {
            if (k) sg_cat(&s, ",");
            sd_valeur(g, 2, &s);
        }
        sg_cat(&s, "]}");
        break;
    }
    case 3:
        sd_objet(g, 0, &s);
        break;
    default: {
        sg_txt code = {0}, extra = {0};
        bool hc = sg_chance(g, 1, 3);
        if (hc) {
            sg_cat(&code, "\"code\":");
            sd_valeur(g, 1, &code);
        }
        bool he = sg_chance(g, 1, 6);
        if (he) {
            const char *c = SG_PICK(g, SCLES);
            sg_catf(&extra, "\"%s\":", c);
            sd_valeur(g, 1, &extra);
        }
        sg_cat(&s, "{");
        if (hc) {
            sg_cat_n(&s, sg_str(&code), code.n);
            sg_cat(&s, ",");
        }
        sg_cat(&s, "\"request\":");
        sg_cat_n(&s, sg_str(&cmd), cmd.n);
        if (he) {
            sg_cat(&s, ",");
            sg_cat_n(&s, sg_str(&extra), extra.n);
        }
        sg_cat(&s, "}");
        sg_free(&code);
        sg_free(&extra);
    }
    }
    sg_free(&cmd);
    if (sg_chance(g, 1, 5)) {
        static const char *const A[] = {"", " ", "\n"};
        static const char *const B[] = {"", " ", "x", ",", "]"};
        const char *a = SG_PICK(g, A);
        const char *b = SG_PICK(g, B);
        sg_txt r = {0};
        sg_cat(&r, a);
        sg_cat_n(&r, sg_str(&s), s.n);
        sg_cat(&r, b);
        sg_free(&s);
        s = r;
    }
    switch (sg_below(g, 7)) {
    case 0:
        if (s.n) {
            s.n = (size_t)sg_below(g, s.n);
            s.s[s.n] = 0;
        }
        break;
    case 1:
        if (s.n) {
            static const unsigned char P[] = {'"', ',', '}', ']', '\\', 0xff, '0', ':', '\n', 0x01, '{', '['};
            size_t i = (size_t)sg_below(g, s.n);
            s.s[i] = (char)SG_PICK(g, P);
        }
        break;
    case 2: {
        static const char *const INS[] = {",", "\xc3", "\":1", "}", " ", "{"};
        size_t i = (size_t)sg_below(g, s.n + 1);
        const char *ins = SG_PICK(g, INS);
        sg_txt r = {0};
        sg_cat_n(&r, sg_str(&s), i);
        sg_cat(&r, ins);
        sg_cat_n(&r, sg_str(&s) + i, s.n - i);
        sg_free(&s);
        s = r;
        break;
    }
    default:
        break;
    }
    sg_cat_n(out, sg_str(&s), s.n);
    sg_free(&s);
}

static void s_serde(void)
{
    sg_rng g = {0x5e7d1a};
    sb_t in = {0};
    for (int k = 0; k < 12000; k++) {
        sg_txt b = {0};
        sd_corps(&g, &b);
        xt(&in, &b);
        sg_free(&b);
        cas(k % 4 == 0 ? "sd_serde_action" : "sd_serde_storage", &in);
    }
    sg_sb_free(&in);
}

static void p_system(void)
{
    s_logs();
    s_power_watchdog();
    s_info();
    s_storage();
    s_serde();
}

/* ================================================================================================
 * m_backup.rs
 * ============================================================================================== */
static void p_backup(void)
{
    sg_rng g = {0xbac0};
    sb_t in = {0};
    static const char *const NOMS[] = {"Base de l'Église n°2", "  ", "", "BASE", "a--b", "ÉÉÉ", nullptr, "Station B (.2)",
                                       "a b c", "日本", "-", "z9"};
    for (size_t k = 0; k < SG_N(NOMS); k++) {
        if (NOMS[k])
            xs(&in, NOMS[k]);
        else {
            char x[61];
            memset(x, 'x', 60);
            x[60] = 0;
            xs(&in, x);
        }
        cas("sd_bk_slug", &in);
    }
    for (int k = 0; k < 300; k++) {
        static const char *const P[] = {"é", "a", "B", "1", " ", "-", "_", "ß", "\U0001F600", "Z"};
        uint64_t n = sg_below(&g, 50);
        sg_txt s = {0};
        for (uint64_t j = 0; j < n; j++) sg_cat(&s, SG_PICK(&g, P));
        xt(&in, &s);
        sg_free(&s);
        cas("sd_bk_slug", &in);
    }
    for (int k = 0; k < 200; k++) {
        static const char *const SL[] = {"a", "ab", "station", "base-de-l-glise"};
        static const char *const P[] = {
            "rtkc-station-a-20261104T010000Z.tar.gz.age",
            "rtkc-station-ab-20261101T010000Z.tar.gz.age",
            "rtkc-station-a-20261103T010000Z.tar.gz.age",
            "autre.tar.gz.age",
            "rtkc-station-a-20261105T010000Z.tar.gz.age.part",
            "rtkc-station-station-x.tar.gz.age",
            "rtkc-station-a-.tar.gz.age",
            "RTKC-station-a-1.tar.gz.age",
            "rtkc-station-base-de-l-glise-2026.tar.gz.age",
        };
        const char *slug = SG_PICK(&g, SL);
        uint64_t n = sg_below(&g, 8);
        xs(&in, slug);
        sb_u(&in, n);
        for (uint64_t j = 0; j < n; j++) xs(&in, SG_PICK(&g, P));
        cas("sd_bk_ours", &in);
    }
    const char *good = "age1t7rxyev2z3rw82stdlrrepyc39nvn86l5078zqkf5uasdy86jp6svpy7pa";
    char up[128], sp[160], agf[128], gx[128];
    snprintf(up, sizeof up, "%s", good);
    for (char *c = up; *c; c++)
        if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
    snprintf(sp, sizeof sp, "  %s\n", good);
    snprintf(agf, sizeof agf, "agf1%s", good + 4);
    snprintf(gx, sizeof gx, "%sx", good);
    const char *const L[][2] = {
        {nullptr, nullptr},
        {good, nullptr},
        {sp, nullptr},
        {up, nullptr},
        {"age1pasunecle", nullptr},
        {agf, nullptr},
        {gx, nullptr},
        {"AGE-SECRET-KEY-1GQ9778VQXMMJVE8SK7J6VT8UJ4HDQAJUVSFCWCM02D8GEWQ72PVQ2Y5J33", nullptr},
        {good, ""},
        {"age1Abc", nullptr},
        {"é1qqqqqq", nullptr},
        {"age1qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq", nullptr},
    };
    for (size_t k = 0; k < SG_N(L); k++) {
        size_t n = L[k][0] ? (L[k][1] ? 2 : 1) : 0;
        sb_u(&in, n);
        for (size_t j = 0; j < n; j++) xs(&in, L[k][j]);
        cas("sd_bk_recipients", &in);
    }
    /* sd_bk_archive : mis à part (clés et archive tirées au hasard par l'oracle), voir l'en-tête ;
     * vérifié par l'aller-retour en C (c_diag.c). */
    /* sd_bk_run : la clé de sauvegarde du générateur est tirée par le C (sorties seules). */
    if (!getenv("ST_FAUX_RCLONE_SAUVEGARDE") || !*getenv("ST_FAUX_RCLONE_SAUVEGARDE")) {
        sg_sb_free(&in);
        return;
    }
    sg_rng h = {0x2b0};
    char dir[256];
    snprintf(dir, sizeof dir, "/tmp/essai-0/sd-gen-bkrun-%d", (int)getpid());
    mkdir_p(dir);
    char kf[300];
    snprintf(kf, sizeof kf, "%s/cle.txt", dir);
    for (int k = 0; k < 30; k++) {
        unlink(kf);
        ge_ds pub = {0}, err = {0};
        if (!st_backup_keygen(kf, &pub, &err)) sg_panne("keygen");
        FILE *f = fopen(kf, "rb");
        if (!f) sg_panne(kf);
        sg_txt key = {0};
        char buf[4096];
        size_t r;
        while ((r = fread(buf, 1, sizeof buf, f)) > 0) sg_cat_n(&key, buf, r);
        fclose(f);
        bool with_dir = k % 4 != 1, with_remote = k % 4 != 0;
        uint64_t keep = 1 + sg_below(&h, 3);
        static const char *const ST[] = {"Base", "Base é", ""};
        const char *station = SG_PICK(&h, ST);
        ge_ds slug = {0};
        st_backup_slug(&slug, station);
        uint64_t n_old = sg_below(&h, 4);
        sb_b(&in, with_dir);
        sb_b(&in, with_remote);
        sb_u(&in, keep);
        xs(&in, station);
        xt(&in, &key);
        sb_u(&in, 1);
        if (k % 9 == 7)
            xs(&in, "age1mauvaise");
        else
            sb_x(&in, pub.s, pub.len);
        sb_b(&in, k % 10 == 3);
        xs(&in, k % 8 == 6 ? "depot:chemin///" : "depot:chemin");
        sb_u(&in, n_old + 1);
        for (uint64_t j = 0; j < n_old; j++) {
            char o[256];
            snprintf(o, sizeof o, "rtkc-station-%.*s-2020010%lluT000000Z.tar.gz.age", (int)slug.len, slug.s ? slug.s : "",
                     (unsigned long long)(j + 1));
            xs(&in, o);
        }
        xs(&in, "autre.txt");
        static const char *const CTL[] = {"", "", "failcopy\n", "faillsf\n",
                                          "faildelete\nextra rtkc-station-zz.tar.gz.age\n", "silent\n"};
        xs(&in, CTL[k % 6]);
        /* Audit ST-14 (m_backup.rs) : « .part » posés comme liens vers « victime » par le programme d'essai. */
        sb_b(&in, with_dir && k % 10 == 8);
        cas("sd_bk_run", &in);
        sg_free(&key);
        ge_ds_free(&pub);
        ge_ds_free(&err);
        ge_ds_free(&slug);
    }
    rm_rf(dir);
    sg_sb_free(&in);
}

/* ================================================================================================
 * m_agents.rs
 * ============================================================================================== */
static void a_simples(void)
{
    sb_t in = {0};
    static const char *const CLASSES[] = {
        "signal.sats_low", "signal.sats_drop", "signal.cn0_low", "diag.antenna_group", "signal.band_drop:5",
        "diag.interference:2", "signal.sys_missing:R", "diag.constellation:E", "flux.caster_auth", "flux.dns",
        "diag.internet", "flux.receiver_silent", "diag.receiver_flapping", "flux.latency", "materiel.undervoltage",
        "diag.power", "materiel.temp_rising", "diag.disk", "position.hub_moved", "diag.position", "autre", "x:y:z", "",
        "diag.clock", "diag.cpu", "diag.records", "signal.cn0_drop:1", "flux.caster_mount_taken:x", "diag.power_past",
    };
    for (size_t k = 0; k < SG_N(CLASSES); k++) {
        xs(&in, CLASSES[k]);
        cas("sd_ag_family", &in);
    }
    static const char *const B[] = {"1", "2", "5", "6", "7", "8", "9", "", "G", "R", "E", "C", "J", "S", "I", "X"};
    for (size_t k = 0; k < SG_N(B); k++) {
        xs(&in, B[k]);
        cas("sd_ag_noms", &in);
    }
    sg_rng g = {0x51de};
    for (int k = 0; k < 2000; k++) {
        int64_t t;
        switch (k % 5) {
        case 0:
            t = (int64_t)sg_next(&g);
            break;
        case 1:
            t = -(int64_t)sg_below(&g, 1ull << 50);
            break;
        case 2:
            t = INT64_MAX - (int64_t)sg_below(&g, 1000);
            break;
        case 3:
            t = INT64_MIN + (int64_t)sg_below(&g, 1000);
            break;
        default:
            t = 1790000000000 + (int64_t)sg_below(&g, 1ull << 40);
        }
        sb_i(&in, t);
        cas("sd_ag_sidereal", &in);
    }
    for (int k = 0; k < 200; k++) {
        uint64_t n = 1 + sg_below(&g, 900);
        int64_t t = 1790000000000 + (int64_t)sg_below(&g, 1ull << 36);
        static const int64_t ST[] = {30000, 60000, 600000, 1000};
        int64_t step = SG_PICK(&g, ST);
        sb_u(&in, n);
        for (uint64_t j = 0; j < n; j++) {
            double x = (double)sg_below(&g, 400) / 10.0;
            sb_i(&in, t);
            sb_f(&in, x);
            t += step + (int64_t)sg_below(&g, 3);
        }
        sb_i(&in, t);
        cas("sd_ag_bank", &in);
    }
    for (int k = 0; k < 500; k++) {
        uint64_t n = sg_below(&g, 400);
        static const int64_t KEEP[] = {3600000, 10800000, 600000};
        int64_t keep = SG_PICK(&g, KEEP);
        int64_t t = 1790000000000;
        sb_u(&in, n);
        sb_i(&in, keep);
        for (uint64_t j = 0; j < n; j++) {
            double x = sg_chance(&g, 1, 20) ? -0.0 : (double)sg_below(&g, 1000) / 7.0 - 50.0;
            t += (int64_t)sg_below(&g, 60000);
            sb_i(&in, t);
            sb_f(&in, x);
        }
        for (int j = 0; j < 4; j++) {
            int64_t a = t - (int64_t)sg_below(&g, 7200000);
            int64_t b = a + (int64_t)sg_below(&g, 7200000);
            uint64_t m = 1 + sg_below(&g, 30);
            sb_i(&in, a);
            sb_i(&in, b);
            sb_u(&in, m);
        }
        cas("sd_ag_window", &in);
    }
    for (int k = 0; k < 300; k++) {
        uint64_t n = sg_below(&g, 12);
        sb_u(&in, n);
        for (uint64_t j = 0; j < n; j++) {
            bool has_el = !sg_chance(&g, 1, 4);
            double el = has_el ? (double)sg_below(&g, 90) : 0.0;
            kvs cnr = {0};
            uint64_t ns = sg_below(&g, 5);
            for (uint64_t q = 0; q < ns; q++) {
                static const char *const SIG[] = {"1C", "2W", "5Q", "7Q", "1X", "6C", "é"};
                const char *sig = SG_PICK(&g, SIG);
                double v = sg_chance(&g, 1, 10) ? 0.0 : 20.0 + (double)sg_below(&g, 300) / 10.0;
                kv_entree(&cnr, sig, nullptr)->v = v;
            }
            if (has_el)
                sb_f(&in, el);
            else
                sb_none(&in);
            sb_u(&in, cnr.n);
            for (size_t q = 0; q < cnr.n; q++) {
                xs(&in, cnr.e[q].k);
                sb_f(&in, cnr.e[q].v);
            }
            kvs_free(&cnr);
        }
        cas("sd_ag_cn0", &in);
    }
    static const char *const OUTS[] = {"ntrip v2 caster.example.org:2101/MP", "ntrip caster:2101", "ntrip", "ntrip x a:b:c/d",
                                       "rinex jour", "fichiers 1h", "serveur tcp 0.0.0.0:5000", "caster local",
                                       "série /dev/ttyUSB0", "autre", "ntrip [::1]:2101/x", "ntrip a b/c:1"};
    for (size_t k = 0; k < SG_N(OUTS); k++) {
        xs(&in, OUTS[k]);
        cas("sd_ag_outkind", &in);
    }
    sg_sb_free(&in);
}

/* Simulation du moteur (Sim, st, tirer_obs). */
typedef struct {
    char id[8];
    const char *group;
    kvs sats, cn0;
    size_t n_out;
} sim_ch;
typedef struct {
    sim_ch ch[3];
    size_t nch;
    kvs stick;
    int64_t t0;
    uint64_t antenne;
} sim_t;

static uint64_t st_(sg_rng *g, sim_t *s, const char *key, uint64_t p, uint64_t n)
{
    bool redraw = sg_chance(g, 1, p);
    kv *e = kv_entree(&s->stick, key, nullptr);
    if (redraw) e->u = sg_below(g, n);
    return e->u;
}
[[gnu::format(printf, 5, 6)]] static uint64_t stf(sg_rng *g, sim_t *s, uint64_t p, uint64_t n, const char *f, ...)
{
    char k[64];
    va_list a;
    va_start(a, f);
    vsnprintf(k, sizeof k, f, a);
    va_end(a);
    return st_(g, s, k, p, n);
}

typedef struct {
    bool has;
    uint32_t reporting;
    size_t nev;
    struct {
        const char *family;
        uint32_t count;
        const char *cause;
        bool includes_you;
    } ev[4];
} fleet_t;

static sj *fleet_json(const fleet_t *f)
{
    if (!f->has) return jnul();
    sj *o = sg_j(sj_obj());
    sg_jset(o, "reporting", ju(f->reporting));
    sj *a = sg_j(sj_arr());
    for (size_t k = 0; k < f->nev; k++) {
        sj *e = sg_j(sj_obj());
        sg_jset(e, "family", js(f->ev[k].family));
        sg_jset(e, "count", ju(f->ev[k].count));
        sg_jset(e, "total", ju(5));
        sg_jset(e, "label", js("x"));
        sg_jset(e, "cause", js(f->ev[k].cause));
        sg_jset(e, "since_utc", jnul());
        sg_jset(e, "includes_you", jb(f->ev[k].includes_you));
        sg_jpush(a, e);
    }
    sg_jset(o, "events", a);
    return o;
}

static sj *jopt_f32(bool has, float v) { return has ? jf((double)v) : jnul(); }

static sj *tirer_obs(sg_rng *g, sim_t *s, int64_t t, uint64_t k, uint64_t mode, const fleet_t *fleet, bool hub0, int hub1)
{
    static const char *const ETATS[] = {"receiving", "receiving",   "receiving", "receiving", "connecting",
                                        "error",     "silent",      "absent",    "maintenance", "disabled"};
    static const char *const SORTIES[] = {"connected", "connected", "connected",  "retry",        "auth_refused", "not_found",
                                          "conflict",  "connecting", "waiting_data", "disabled", "error"};
    static const char *const ERREURS[] = {
        nullptr,
        "dns error: failed to lookup address",
        "envoi rclone : échec",
        "Connexion refusée par le CASTER — RÉSOLUTION impossible",
        "Connexion refusée par le CASTER — RÉSOLUTION impossibleConnexion refusée par le CASTER — RÉSOLUTION "
        "impossibleConnexion refusée par le CASTER — RÉSOLUTION impossible",
        "",
        "timed out",
    };
    if (s->antenne > 0)
        s->antenne--;
    else if (sg_chance(g, 1, 500))
        s->antenne = 20 + sg_below(g, 60);
    int64_t day;
    size_t slot;
    st_ag_sidereal(t, &day, &slot);
    int64_t jour = (t - s->t0) / 86400000;
    bool chute = mode == 7 && jour >= 3 && (t - s->t0) % 86400000 < 7200000;
    sj *chains = sg_j(sj_arr());
    for (size_t ci = 0; ci < s->nch; ci++) {
        sim_ch *c = &s->ch[ci];
        uint64_t p_etat = mode == 1 ? 40 : (mode == 4 && ci == 0) ? 3 : 400;
        uint64_t e = stf(g, s, p_etat, 10, "%zuetat", ci);
        if (mode == 4 && ci == 0) e = e % 2 == 0 ? 0 : 5;
        if (mode == 5 && ci == 0 && k < 800) e = 7;
        if (mode == 7) {
            kv_entree(&c->sats, "G", nullptr)->u = chute ? 2 : 8 + slot % 5;
            kv_entree(&c->cn0, "1", nullptr)->v = 40.0 + (double)(slot % 7) * 0.5;
        }
        static const char *const SYS[] = {"G", "R", "E", "C"};
        if (sg_chance(g, 1, 300)) {
            const char *sys = SG_PICK(g, SYS);
            uint64_t v = sg_chance(g, 1, 2) ? 0 : sg_below(g, 4);
            kv_entree(&c->sats, sys, nullptr)->u = v;
        } else if (sg_chance(g, 1, 100)) {
            const char *sys = SG_PICK(g, SYS);
            kv_entree(&c->sats, sys, nullptr)->u = 5 + sg_below(g, 8);
        }
        if (sg_chance(g, 1, 200)) {
            static const char *const BD[] = {"1", "2", "5"};
            const char *b = SG_PICK(g, BD);
            double d = (double)sg_below(g, 15);
            bool neuf;
            kv *x = kv_entree(&c->cn0, b, &neuf);
            if (neuf) x->v = 42.0;
            x->v = fmax(x->v - d, 20.0);
        } else if (sg_chance(g, 1, 60)) {
            for (size_t q = 0; q < c->cn0.n; q++) c->cn0.e[q].v = 38.0 + (double)sg_below(g, 80) / 10.0;
        }
        sj *outputs = sg_j(sj_arr());
        for (size_t j = 0; j < c->n_out; j++) {
            const char *kind;
            char label[96];
            switch (j % 3) {
            case 0:
                kind = "ntrip";
                snprintf(label, sizeof label, "ntrip v2 caster%zu.ex:2101/MP%zu", (ci + j) % 2, j);
                break;
            case 1:
                kind = "rinex";
                snprintf(label, sizeof label, "rinex jour");
                break;
            default:
                kind = "tcp_server";
                snprintf(label, sizeof label, "serveur tcp 0.0.0.0:5000");
            }
            char *host = nullptr;
            (void)st_ag_out_kind_host(label, &host);
            uint64_t so = stf(g, s, 150, SG_N(SORTIES), "%zuo%zu", ci, j);
            uint64_t le = stf(g, s, 200, SG_N(ERREURS), "%zue%zu", ci, j);
            sj *ob = sg_j(sj_obj());
            sg_jset(ob, "kind", js(kind));
            sg_jset(ob, "label", js(label));
            sg_jset(ob, "host", host ? js(host) : jnul());
            sg_jset(ob, "state", js(SORTIES[so]));
            sg_jset(ob, "last_error", ERREURS[le] ? js(ERREURS[le]) : jnul());
            sg_jpush(outputs, ob);
            free(host);
        }
        bool suspended = stf(g, s, 300, 8, "%zususp", ci) == 7;
        uint64_t lat = stf(g, s, 60, 40, "%zulat", ci);
        uint64_t off = stf(g, s, 200, 10, "%zuoff", ci);
        uint64_t au = stf(g, s, 150, 8, "%zuauto", ci);
        uint64_t age = stf(g, s, 20, 50, "%zuage", ci);
        sj *ch = sg_j(sj_obj());
        sg_jset(ch, "id", js(c->id));
        sg_jset(ch, "group", c->group ? js(c->group) : jnul());
        sg_jset(ch, "suspended", jb(suspended));
        bool none = stf(g, s, 300, 30, "%zunone", ci) == 0;
        sg_jset(ch, "input_state", none ? jnul() : js(ETATS[e]));
        sg_jset(ch, "input_connections", ju(stf(g, s, 100, 5, "%zucx", ci)));
        sg_jset(ch, "age", age < 40 ? jf((double)age + 0.25) : jnul());
        sj *sats = sg_j(sj_arr());
        for (size_t q = 0; q < c->sats.n; q++) {
            sj *p = sg_j(sj_arr());
            sg_jpush(p, js(c->sats.e[q].k));
            sg_jpush(p, ju(c->sats.e[q].u));
            sg_jpush(sats, p);
        }
        sg_jset(ch, "sats", sats);
        bool baisse = (s->antenne > 0 && !(c->group && !strcmp(c->group, "B"))) || chute;
        sj *cn0 = sg_j(sj_arr());
        for (size_t q = 0; q < c->cn0.n; q++) {
            sj *p = sg_j(sj_arr());
            sg_jpush(p, js(c->cn0.e[q].k));
            sg_jpush(p, jf(baisse ? c->cn0.e[q].v - 9.0 : c->cn0.e[q].v));
            sg_jpush(cn0, p);
        }
        sg_jset(ch, "cn0", cn0);
        sj *latj;
        if (lat <= 5)
            latj = jnul();
        else if (lat == 6)
            latj = ji(2000 + 100 * (int64_t)lat);
        else
            latj = ji(200 + 7 * (int64_t)lat + (int64_t)sg_below(g, 20));
        sg_jset(ch, "latency", latj);
        static const double OFF[] = {0.01, 0.2, 0.45, 0.9, 0.31};
        sg_jset(ch, "offset", off < 5 ? jnul() : jf(OFF[off - 5]));
        if (au < 3) {
            sj *a = sg_j(sj_obj());
            sj *m = sg_j(sj_arr());
            sg_jpush(m, jf((double)au * 3.1));
            sg_jpush(m, jf(-((double)au) * 1.7));
            sg_jpush(m, jf((double)au * 6.0 - 3.0));
            sg_jset(a, "m", m);
            sg_jset(a, "n", ju(30 + au * 40));
            static const int64_t LAST[] = {1000, 80000, 20000};
            sg_jset(a, "last", ji(t - LAST[au]));
            sg_jset(ch, "auto", a);
        } else
            sg_jset(ch, "auto", jnul());
        sg_jset(ch, "outputs", outputs);
        sg_jpush(chains, ch);
    }
    uint64_t temp = st_(g, s, "temp", 30, 50);
    uint64_t pw = st_(g, s, "pw", 200, 12);
    sj *host = sg_j(sj_obj());
    if (mode == 2)
        sg_jset(host, "temp", jopt_f32(true, 50.0f + (float)k * 0.05f));
    else
        sg_jset(host, "temp", jopt_f32(temp < 40, 40.0f + (float)temp * 0.5f));
    sj *power = sg_j(sj_arr());
    if (pw == 0)
        sg_jpush(power, js("under_voltage"));
    else if (pw == 1) {
        sg_jpush(power, js("under_voltage_occurred"));
        sg_jpush(power, js("throttled"));
    } else if (pw == 2)
        sg_jpush(power, js("freq_capped"));
    sg_jset(host, "power", power);
    if (mode == 2)
        sg_jset(host, "disk", jopt_f32(true, 60.0f + (float)k * 0.002f));
    else
        sg_jset(host, "disk", jopt_f32(true, 70.0f + (float)st_(g, s, "disk", 100, 10)));
    sg_jset(host, "cpu", jopt_f32(true, mode == 3 ? 95.0f : (float)st_(g, s, "cpu", 10, 100)));
    if (mode == 2)
        sg_jset(host, "rss", jopt_f32(true, 30.0f + (float)k * 0.05f));
    else
        sg_jset(host, "rss", jopt_f32(true, 40.0f + (float)st_(g, s, "rss", 50, 10)));
    uint64_t clk = st_(g, s, "clock", 300, 6);
    sg_jset(host, "clock", clk == 0 ? jnul() : jb(clk != 1));
    uint64_t pv = st_(g, s, "verdict", 300, 6);
    static const char *const PV[] = {"ok", "moved", "ambiguous"};
    sj *hub = sg_j(sj_obj());
    sg_jset(hub, "configured", jb(hub0));
    sg_jset(hub, "linked", hub1 < 0 ? jnul() : jb(hub1 == 1));
    sg_jset(hub, "fleet", fleet_json(fleet));
    sg_jset(hub, "verdict", pv < 3 ? js(PV[pv]) : jnul());
    sj *o = sg_j(sj_obj());
    sg_jset(o, "t", ji(t));
    sg_jset(o, "host", host);
    sg_jset(o, "chains", chains);
    sg_jset(o, "hub", hub);
    return o;
}

static void a_moteur(void)
{
    sg_rng g = {0xa9e7};
    sb_t in = {0};
    size_t n_sc = 48;
    const char *e = getenv("ST_AGENTS_SCENARIOS");
    if (e && *e) n_sc = (size_t)strtoull(e, nullptr, 10);
    for (size_t sc = 0; sc < n_sc; sc++) {
        bool longue = sc % 24 == 23;
        uint64_t mode = sc % 8;
        size_t nch = 1 + (size_t)sg_below(&g, 3);
        sim_t sim = {0};
        sim.nch = nch;
        for (size_t k = 0; k < nch; k++) {
            sim_ch *c = &sim.ch[k];
            c->group = sg_chance(&g, 1, 2) ? (k < 2 ? "A" : "B") : nullptr;
            snprintf(c->id, sizeof c->id, "ch%zu", k);
            kv_entree(&c->sats, "G", nullptr)->u = 10;
            kv_entree(&c->sats, "R", nullptr)->u = 7;
            kv_entree(&c->sats, "E", nullptr)->u = 8;
            kv_entree(&c->cn0, "1", nullptr)->v = 44.0;
            kv_entree(&c->cn0, "2", nullptr)->v = 40.0;
            kv_entree(&c->cn0, "5", nullptr)->v = 45.0;
            c->n_out = 1 + (size_t)sg_below(&g, 3);
        }
        fleet_t fleet = {0};
        if (sg_chance(&g, 1, 2)) {
            fleet.has = true;
            fleet.reporting = (uint32_t)sg_below(&g, 6);
            fleet.nev = (size_t)sg_below(&g, 4);
            for (size_t k = 0; k < fleet.nev; k++) {
                static const char *const FAM[] = {"signal.cn0", "flux.caster", "flux.caster_refused", "signal.sys:R",
                                                  "materiel.power", "flux.receiver"};
                fleet.ev[k].family = SG_PICK(&g, FAM);
                fleet.ev[k].count = (uint32_t)sg_below(&g, 5);
                fleet.ev[k].cause = sg_chance(&g, 1, 2) ? "" : "ionosphère agitée";
                fleet.ev[k].includes_you = sg_chance(&g, 1, 2);
            }
        }
        bool hub0 = sg_chance(&g, 1, 2);
        int hub1 = sg_chance(&g, 1, 3) ? -1 : (sg_chance(&g, 1, 2) ? 1 : 0);
        size_t n_steps;
        if (longue)
            n_steps = 9000;
        else if (mode == 2 || mode == 5)
            n_steps = 760 + (size_t)sg_below(&g, 200);
        else
            n_steps = 60 + (size_t)sg_below(&g, 400);
        size_t every = longue ? 300 : 10;
        st_ag_learned l = {0};
        if (sg_chance(&g, 1, 4)) {
            st_ag_bank b = {0};
            for (int64_t k = 0; k < 40; k++)
                if (!st_ag_bank_push(&b, 1790000000000 + k * 30000, 20.0)) sg_panne("banque");
            l.keys = malloc(sizeof *l.keys);
            l.banks = malloc(sizeof *l.banks);
            if (!l.keys || !l.banks) sg_panne("mémoire");
            l.keys[0] = strdup("ch0|sats");
            l.banks[0] = b;
            l.n = l.cap = 1;
        }
        ge_ds d = {0};
        st_ag_learned_json(&d, &l);
        sb_x(&in, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        st_ag_learned_free(&l);
        sb_u(&in, n_steps);
        sb_u(&in, every);
        int64_t t = 1790000000000 + (int64_t)sg_below(&g, 86400000);
        sim.t0 = t;
        for (size_t k = 0; k < n_steps; k++) {
            sj *ob = tirer_obs(&g, &sim, t, k, mode, &fleet, hub0, hub1);
            jx(&in, ob);
            t += sg_chance(&g, 1, 50) ? 30000 * (1 + (int64_t)sg_below(&g, 20)) : 30000;
        }
        sb_i(&in, t);
        cas("sd_ag_engine", &in);
        for (size_t k = 0; k < nch; k++) {
            kvs_free(&sim.ch[k].sats);
            kvs_free(&sim.ch[k].cn0);
        }
        kvs_free(&sim.stick);
    }
    sb_u(&in, 0);
    cas("sd_ag_report0", &in);
    sg_sb_free(&in);
}

static void a_appris(void)
{
    static const char *const CAS[] = {
        "", "{}", "[]", "null", "{\"version\":2}", "{\"version\":-1}", "{\"version\":1.0}", "{\"version\":4294967296}",
        "{\"banks\":{}}", "{\"banks\":{\"a|sats\":{\"slots\":[]}}}", "{\"banks\":{\"a|sats\":{}}}",
        "{\"banks\":{\"a|sats\":{\"slots\":[{\"days\":3,\"mean\":10,\"var\":0.5}],\"cur\":[1,2,3.5,4]}},\"saved_utc\":\"x\"}",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":3,\"mean\":10}]}}}", "{\"banks\":{\"a\":{\"slots\":[{\"days\":3.0,\"mean\":1,\"var\":1}]}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,-2,3,4]}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[-1,2,3,4]}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,2,3]}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":null}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"x\":1}},\"y\":[1,2]}", "{\"saved_utc\":null}", "{\"saved_utc\":3}",
        "{\"version\":1,\"version\":2}", "{\"banks\":{\"a\":{\"slots\":[]},\"a\":{\"slots\":[{\"days\":1,\"mean\":1,\"var\":1}]}}}",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"mean\":1e400,\"var\":1}]}}}", "  {\"version\":3}  ", "{\"version\":3} x",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"mean\":-0.0,\"var\":5e-324}],\"cur\":[18446744073709551615,-9223372036854775808,0,4294967295]}}}",
        "[2]", "[2,{}]", "[2,{},\"x\"]", "[2,{},null,4]", "[null]", "[2,{\"a\":[[]]}]", "[2,{\"a\":[[[3,10,0.5]],[1,2,3,4]]}]",
        "{\"banks\":{\"a\":{\"slots\":[[3,10,0.5]]}}}", "{\"banks\":{\"a\":{\"slots\":[[3,10]]}}}", "{\"banks\":{\"a\":[]}}",
        "{\"banks\":{\"a\":[[],null,1]}}", "{\"banks\":{\"a\":{\"slots\":[],\"slots\":[]}}}",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"days\":1,\"mean\":1,\"var\":1}]}}}",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"mean\":1,\"var\":1,\"x\":[{}]}]}}}",
        "{\"banks\":{\"b\":{\"slots\":[]},\"a\":{\"slots\":[{\"days\":2,\"mean\":1,\"var\":1}]},\"a\":{\"slots\":[]}}}",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":2,\"mean\":1,\"var\":1}]},\"a\":{\"slots\":[{\"days\":2}]}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,2,3,4,5]}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":{\"0\":1}}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,9223372036854775808,3,4]}}}", "{\"saved_utc\":\"\\u00e9\\ud800\"}",
        "{\"saved_utc\":\"\\u00e9t\\u00e9\"}", "{\"banks\":{\"a\":{\"slots\":[]}},\"banks\":{}}",
    };
    sb_t in = {0};
    for (size_t k = 0; k < SG_N(CAS); k++) {
        xs(&in, CAS[k]);
        cas("sd_ag_learned", &in);
    }
    sg_sb_free(&in);
}

static sj *tirer_evenement(sg_rng *g, unsigned prof);
static sj *tirer_valeur(sg_rng *g, unsigned prof)
{
    switch (sg_below(g, prof > 2 ? 7 : 9)) {
    case 0:
        return jnul();
    case 1:
        return jb(sg_chance(g, 1, 2));
    case 2: {
        static const uint64_t U[] = {0, 1, 7, 4294967295ull, 4294967296ull, UINT64_MAX};
        return ju(SG_PICK(g, U));
    }
    case 3: {
        static const int64_t I[] = {-1, INT64_MIN};
        return ji(SG_PICK(g, I));
    }
    case 4: {
        static const double F[] = {0.0, 3.0, 2.5, -0.0, 1e300};
        return jf(SG_PICK(g, F));
    }
    case 5: {
        static const char *const S[] = {"", "signal.cn0", "flux.caster", "é\U0001F600", "2026-11-22T00:00:00Z", "a\"b\\c"};
        return js(SG_PICK(g, S));
    }
    case 6:
        return ju(sg_below(g, 100));
    case 7: {
        uint64_t n = sg_below(g, 4);
        sj *a = sg_j(sj_arr());
        for (uint64_t k = 0; k < n; k++) sg_jpush(a, tirer_valeur(g, prof + 1));
        return a;
    }
    default:
        return tirer_evenement(g, prof + 1);
    }
}
static sj *bon_champ(sg_rng *g, size_t k)
{
    switch (k) {
    case 0:
    case 3:
    case 4: {
        static const char *const S[] = {"signal.cn0", "flux.caster", "", "Panne commune"};
        return js(SG_PICK(g, S));
    }
    case 1:
    case 2:
        return ju(sg_below(g, 30));
    case 5:
        return sg_chance(g, 1, 2) ? jnul() : js("2026-11-21T10:00:00Z");
    case 6:
        return jb(sg_chance(g, 1, 2));
    default: {
        sj *o = sg_j(sj_obj()), *a = sg_j(sj_arr());
        sg_jpush(a, ju(1));
        sg_jset(o, "x", a);
        return o;
    }
    }
}
static sj *tirer_evenement(sg_rng *g, unsigned prof)
{
    static const char *const CH[] = {"family", "count", "total", "label", "cause", "since_utc", "includes_you", "autre"};
    if (sg_chance(g, 1, 6)) {
        uint64_t n = sg_below(g, 9);
        sj *a = sg_j(sj_arr());
        for (uint64_t k = 0; k < n; k++) {
            if (sg_chance(g, 1, 8))
                sg_jpush(a, tirer_valeur(g, prof + 1));
            else
                sg_jpush(a, bon_champ(g, k < 7 ? (size_t)k : 7));
        }
        return a;
    }
    sj *m = sg_j(sj_obj());
    for (size_t k = 0; k < 8; k++) {
        if (sg_chance(g, k < 3 ? 9 : 5, 10)) {
            sj *v = sg_chance(g, 1, 10) ? tirer_valeur(g, prof + 1) : bon_champ(g, k);
            sg_jset(m, CH[k], v);
        }
    }
    return m;
}

static void a_flotte(void)
{
    static const char *const FIXES[] = {
        "{}", "[]", "null", "3", "\"x\"", "{\"reporting\":4}", "{\"reporting\":4,\"events\":[]}", "{\"reporting\":null}",
        "{\"reporting\":-1}", "{\"reporting\":4.0}", "{\"reporting\":4294967296}", "{\"reporting\":4294967295,\"x\":1}",
        "{\"events\":null}", "{\"events\":{}}", "{\"events\":[{}]}", "{\"events\":[{\"family\":\"f\",\"count\":1}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"label\":\"L\",\"cause\":\"C\",\"since_utc\":\"s\",\"includes_you\":true,\"autre\":[]}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"since_utc\":null}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"label\":null}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"includes_you\":1}]}",
        "{\"events\":[{\"family\":3,\"count\":1,\"total\":2}]}", "{\"events\":[[\"f\",1,2]]}", "{\"events\":[[\"f\",1]]}",
        "{\"events\":[[\"f\",1,2,\"l\",\"c\",null,true]]}", "{\"events\":[[\"f\",1,2,\"l\",\"c\",null,true,0]]}", "[1]", "[1,[]]",
        "[1,[],2]", "[null]", "[1,[[\"f\",1,2]]]", "{\"reporting\":1,\"reporting\":2}", "{\"unavailable\":true}",
        "{\"events\":[{\"family\":\"f\",\"family\":\"g\",\"count\":1,\"total\":2}]}",
        "{\"events\":[{\"family\":\"\\u00e9\",\"count\":0,\"total\":0}]}",
    };
    sb_t in = {0};
    for (size_t k = 0; k < SG_N(FIXES); k++) {
        sj *v = sj_parse(FIXES[k], strlen(FIXES[k]));
        if (!v) continue;
        sj_free(v);
        xs(&in, FIXES[k]);
        cas("sd_ag_fleet", &in);
    }
    sg_rng g = {0xf1ee7};
    for (int k = 0; k < 3000; k++) {
        sj *v;
        if (sg_chance(&g, 1, 10))
            v = tirer_valeur(&g, 0);
        else {
            sj *rep = nullptr, *ev = nullptr, *ex = nullptr;
            if (sg_chance(&g, 4, 5)) rep = sg_chance(&g, 1, 8) ? tirer_valeur(&g, 1) : ju(sg_below(&g, 50));
            if (sg_chance(&g, 4, 5)) {
                if (sg_chance(&g, 1, 12))
                    ev = tirer_valeur(&g, 1);
                else {
                    uint64_t n = sg_below(&g, 5);
                    ev = sg_j(sj_arr());
                    for (uint64_t j = 0; j < n; j++) sg_jpush(ev, tirer_evenement(&g, 1));
                }
            }
            if (sg_chance(&g, 1, 5)) ex = tirer_valeur(&g, 1);
            if (sg_chance(&g, 1, 10)) {
                v = sg_j(sj_arr());
                sg_jpush(v, rep ? rep : ju(0));
                sg_jpush(v, ev ? ev : sg_j(sj_arr()));
                if (ex) sj_free(ex);
            } else {
                v = sg_j(sj_obj());
                if (rep) sg_jset(v, "reporting", rep);
                if (ev) sg_jset(v, "events", ev);
                if (ex) sg_jset(v, "extra", ex);
            }
        }
        sg_txt t = {0};
        sg_jtexte(&t, v, false);
        sj_free(v);
        xt(&in, &t);
        sg_free(&t);
        cas("sd_ag_fleet", &in);
    }
    sg_sb_free(&in);
}

static void p_agents(void)
{
    a_simples();
    a_appris();
    a_moteur();
    a_flotte();
}

/* ================================================================================================
 * m_diag.rs
 * ============================================================================================== */
static const char *const FRAG[] = {
    "usb 1-1.2: USB disconnect, device number 5",
    "usb 1-1.2: new high-speed USB device number 6 using xhci-hcd",
    "usb 2-1: reset SuperSpeed USB device number 2 using xhci-hcd",
    "usb 2-1: device descriptor read/64, error -71",
    "usb usb2-port1: Cannot enable. Maybe the USB cable is bad?",
    "usb usb1-port2: over-current condition",
    "sd 0:0:0:0: [sda] tag#3 uas_eh_abort_handler 0 uas-tag 1 inflight: CMD OUT",
    "blk_update_request: I/O error, dev sda, sector 2048 op 0x1:(WRITE)",
    "EXT4-fs error (device mmcblk0p2): ext4_lookup:1700: inode #2",
    "EXT4-fs (mmcblk0p2): Remounting filesystem read-only",
    "EXT4-fs (sda1): mounted filesystem, error count 2",
    "mmc0: Timeout waiting for hardware interrupt.",
    "hwmon hwmon1: Undervoltage detected!",
    "hwmon hwmon1: Voltage normalised",
    "Out of memory: Killed process 812 (rtkrcv)",
    "cdc_acm 1-1.3:1.0: ttyACM0: USB ACM device",
    "ftdi_sio ttyUSB0: FTDI USB Serial Device converter now disconnected from ttyUSB0",
    "Booting Linux on physical CPU 0x0",
    "brcmfmac: brcmf_set_channel: set chanspec fail",
    "thermal thermal_zone0: critical temperature reached",
    "cpu clock throttled",
    "uas: probe of 2-1:1.0 failed with error -110 reset",
    "usb 3-1.4.2: device not accepting address 7, error -110",
    "usb 1-1: unable to enumerate USB device",
    "oom-kill:constraint=CONSTRAINT_NONE",
    "remount-ro after errors",
    "UNDER-VOLTAGE DETECTED",
    "usb 1-1.x: new full-speed USB device number 3",
    "usb : rien",
    "usb 1-1.2 sans deux-points",
    "ÉTÉ usb 1-1.2: USB disconnect",
    "",
    " ",
    "usb 1-1.2:",
};

static void ligne(sg_rng *g, sg_txt *out)
{
    sg_txt s = {0};
    uint64_t n = 1 + sg_below(g, 2);
    for (uint64_t k = 0; k < n; k++) {
        if (s.n) {
            static const char *const SEP[] = {" ", " ; ", "", " ERROR ", " WARN  ", "\t"};
            sg_cat(&s, SG_PICK(g, SEP));
        }
        sg_cat(&s, SG_PICK(g, FRAG));
    }
    if (sg_chance(g, 1, 6)) majuscules_ascii(&s);
    if (sg_chance(g, 1, 8)) {
        static const char *const PRE[] = {"\x1b[2m", "\x1b[0m \x1b[33m WARN\x1b[0m ", ("\x1b" "x"), "\x1b[", "Ω"};
        const char *p = SG_PICK(g, PRE);
        sg_txt r = {0};
        sg_cat(&r, p);
        sg_cat_n(&r, sg_str(&s), s.n);
        sg_free(&s);
        s = r;
    }
    sg_cat_n(out, sg_str(&s), s.n);
    sg_free(&s);
}

static int prio(sg_rng *g)
{
    if (sg_chance(g, 1, 4)) return -1;
    return (int)sg_below(g, 9);
}

static void line_out(sb_t *b, bool has_at, int64_t at, int p, const sg_txt *text)
{
    if (has_at)
        sb_i(b, at);
    else
        sb_none(b);
    if (p >= 0)
        sb_u(b, (uint64_t)p);
    else
        sb_none(b);
    xt(b, text);
}

/* `format!("{:w}", s)` (chaîne alignée à gauche, largeur en caractères). */
static void pad(sg_txt *t, const char *s, size_t w)
{
    sg_cat(t, s);
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if ((*p & 0xc0) != 0x80) n++;
    for (; n < w; n++) sg_cat(t, " ");
}

static void d_noyau(void)
{
    sg_rng g = {0xd1a6};
    sb_t in = {0};
    for (int k = 0; k < 3000; k++) {
        sg_txt s = {0};
        ligne(&g, &s);
        int p = prio(&g);
        xt(&in, &s);
        if (p >= 0)
            sb_u(&in, (uint64_t)p);
        else
            sb_none(&in);
        sg_free(&s);
        cas("sd_dg_kline", &in);
    }
    for (int k = 0; k < 400; k++) {
        sg_txt t = {0};
        uint64_t n = sg_below(&g, 12);
        for (uint64_t j = 0; j < n; j++) {
            sg_txt v = {0};
            switch (sg_below(&g, 10)) {
            case 0:
                sg_cat(&v, "pas du json");
                break;
            case 1: {
                uint64_t a = sg_below(&g, 300), b = sg_below(&g, 256);
                static const char *const P[] = {"-1", "1.5", "200", "\"x\""};
                const char *c = SG_PICK(&g, P);
                uint64_t d = sg_below(&g, 300);
                sg_catf(&v, "{\"MESSAGE\":[%llu,%llu,%s],\"PRIORITY\":\"%llu\"}", (unsigned long long)a, (unsigned long long)b, c,
                        (unsigned long long)d);
                break;
            }
            case 2:
                sg_catf(&v, "{\"MESSAGE\":null,\"__REALTIME_TIMESTAMP\":\"%llu\"}", (unsigned long long)sg_next(&g));
                break;
            case 3:
                sg_catf(&v, "[%llu]", (unsigned long long)sg_below(&g, 9));
                break;
            case 4: {
                uint64_t a = sg_below(&g, 256), b = sg_below(&g, 1ull << 50), c = sg_below(&g, 9);
                sg_catf(&v, "{\"MESSAGE\":[195,169,255,%llu],\"__REALTIME_TIMESTAMP\":\"-%llu\",\"PRIORITY\":\"+%llu\"}",
                        (unsigned long long)a, (unsigned long long)b, (unsigned long long)c);
                break;
            }
            case 5: {
                sg_txt l = {0};
                ligne(&g, &l);
                sj *m = jst(&l);
                sg_cat(&v, "{\"MESSAGE\":");
                sg_jtexte(&v, m, false);
                sj_free(m);
                sg_catf(&v, ",\"MESSAGE\":\"double\",\"__REALTIME_TIMESTAMP\":\"%lld9\"}", (long long)INT64_MAX);
                sg_free(&l);
                break;
            }
            default: {
                sj *o = sg_j(sj_obj());
                if (sg_chance(&g, 1, 8))
                    sg_jset(o, "__REALTIME_TIMESTAMP", ju(sg_next(&g)));
                else {
                    char b[32];
                    snprintf(b, sizeof b, "%llu", (unsigned long long)(1762855200000000ull + sg_below(&g, 1ull << 40)));
                    sg_jset(o, "__REALTIME_TIMESTAMP", js(b));
                }
                if (sg_chance(&g, 1, 6))
                    sg_jset(o, "PRIORITY", ju(3));
                else {
                    char b[32];
                    snprintf(b, sizeof b, "%llu", (unsigned long long)sg_below(&g, 8));
                    sg_jset(o, "PRIORITY", js(b));
                }
                sg_txt l = {0};
                ligne(&g, &l);
                sg_jset(o, "MESSAGE", jst(&l));
                sg_free(&l);
                sg_jtexte(&v, o, false);
                sj_free(o);
            }
            }
            sg_cat_n(&t, sg_str(&v), v.n);
            sg_free(&v);
            static const char *const NL[] = {"\n", "\r\n", "\n\n"};
            sg_cat(&t, SG_PICK(&g, NL));
        }
        uint64_t nn = sg_below(&g, 8);
        xt(&in, &t);
        sb_u(&in, nn);
        sg_free(&t);
        cas("sd_dg_kjournal", &in);
    }
    static const char *const TS[] = {
        "2026-11-11T10:00:00,123456+01:00",
        "2026-11-11T10:00:00,123456789+01:00",
        "2026-11-11T10:00:00,1234567891+01:00",
        "2026-11-11T10:00:00,0+00:00",
        "2026-11-11T10:00:60,5-05:30",
        "2026-02-29T10:00:00,1+01:00",
        "2024-02-29T23:59:59,999999999-23:59",
        "2026-13-01T10:00:00,1+01:00",
        "2026-11-11T24:00:00,1+01:00",
        "2026-11-11T10:00:00+01:00",
        "2026-11-11T10:00:00,1+0100",
        "2026-11-11T10:00:00,1+01::30",
        "2026-11-11T10:00:00,1+01:60",
        "2026-11-11T10:00:00,1Z",
        "2026-11-11T10:00:00,1+1:00",
        "2026-11-11T10:00:00,1\u221201:00",
        "2026-11-11T10:00:00,1+01:00x",
        "26-1-1T1:2:3,4+00:00",
        "+12026-11-11T10:00:00,1+01:00",
        "-0001-12-31T23:00:00,1-01:00",
        "+262143-12-31T23:59:59,1-00:01",
        "-262144-01-01T00:00:00,1+00:01",
        "99999-11-11T10:00:00,1+01:00",
        "2026-11-11T10:00:00,1+99:00",
        "2026-11-11T10:00:00,1+24:00",
        "2026-11-11T10:00:00,1+23:59",
        "2026-11-11T\u00a010:00:00,1+01:00",
        "2026-11-11T10:00:00,\u30001+\u200301:00",
        "2026-11-11T10:00:00,1 +01:00",
        "",
        "2026-11-11T10:00:00,",
        "2026-04-31T10:00:00,1+01:00",
        "1900-02-29T10:00:00,1+01:00",
        "2000-02-29T10:00:00,1+01:00",
    };
    for (int k = 0; k < 900; k++) {
        sg_txt t = {0};
        uint64_t n = 1 + sg_below(&g, 6);
        for (uint64_t j = 0; j < n; j++) {
            static const char *const FAC[] = {"kern", "user", "", "kern x", "daemon"};
            static const char *const LV[] = {"err", "warn", "info", "notice", "debug", "emerg", "alert", "crit", "x", ""};
            const char *fac = SG_PICK(&g, FAC);
            const char *lv = SG_PICK(&g, LV);
            sg_txt s = {0};
            if (k % 7 == 0)
                sg_cat(&s, SG_PICK(&g, TS));
            else {
                uint64_t a = 1 + sg_below(&g, 12), b = 1 + sg_below(&g, 28), c = sg_below(&g, 24), d = sg_below(&g, 60),
                         e = sg_below(&g, 61), f = sg_below(&g, 1000000), h = sg_below(&g, 9);
                sg_catf(&s, "2026-%02llu-%02lluT%02llu:%02llu:%02llu,%llu+0%llu:00", (unsigned long long)a, (unsigned long long)b,
                        (unsigned long long)c, (unsigned long long)d, (unsigned long long)e, (unsigned long long)f,
                        (unsigned long long)h);
            }
            sg_txt line = {0};
            switch (sg_below(&g, 8)) {
            case 0:
                ligne(&g, &line);
                break;
            case 1:
                sg_catf(&line, "%s:%s", fac, lv);
                break;
            case 2:
                sg_catf(&line, "%s  :", fac);
                pad(&line, lv, 6);
                sg_cat(&line, ": ");
                sg_cat_n(&line, sg_str(&s), s.n);
                break;
            default: {
                pad(&line, fac, 6);
                sg_cat(&line, ":");
                pad(&line, lv, 6);
                sg_cat(&line, ": ");
                static const char *const SP[] = {"", " ", "\t"};
                sg_cat(&line, SG_PICK(&g, SP));
                if (sg_chance(&g, 1, 4))
                    sg_cat(&line, SG_PICK(&g, TS));
                else
                    sg_cat_n(&line, sg_str(&s), s.n);
                sg_cat(&line, " ");
                ligne(&g, &line);
            }
            }
            sg_cat_n(&t, sg_str(&line), line.n);
            sg_cat(&t, "\n");
            sg_free(&line);
            sg_free(&s);
        }
        xt(&in, &t);
        sg_free(&t);
        cas("sd_dg_kdmesg", &in);
    }
    sg_sb_free(&in);
}

static void d_texte(void)
{
    sg_rng g = {0xd1a7};
    sb_t in = {0};
    for (int k = 0; k < 400; k++) {
        int64_t s;
        switch (k % 4) {
        case 0:
            s = (int64_t)sg_below(&g, 200);
            break;
        case 1:
            s = (int64_t)sg_below(&g, 1ull << 20);
            break;
        case 2:
            s = (int64_t)sg_next(&g);
            break;
        default:
            s = -(int64_t)sg_below(&g, 1ull << 30);
        }
        int64_t ms;
        switch (k % 3) {
        case 0:
            ms = (int64_t)sg_next(&g);
            break;
        case 1:
            ms = 1762855200000 + (int64_t)sg_below(&g, 1ull << 40);
            break;
        default: {
            static const int64_t P[] = {INT64_MIN, INT64_MAX, 0, -1, 8210298412800000, -8334632851200001};
            ms = SG_PICK(&g, P);
        }
        }
        sb_i(&in, s);
        sb_i(&in, ms);
        cas("sd_dg_dur", &in);
    }
    static const char *const LV[] = {"error", "warn", "info", "debug", "", "x"};
    for (int k = 0; k < 300; k++) {
        uint64_t n = sg_below(&g, 6);
        sj *lines = sg_j(sj_arr());
        for (uint64_t j = 0; j < n; j++) {
            sj *m = sg_j(sj_obj());
            if (sg_chance(&g, 4, 5)) sg_jset(m, "at_utc", sg_chance(&g, 1, 5) ? jnul() : js("2026-11-11T10:00:00Z"));
            if (sg_chance(&g, 9, 10)) sg_jset(m, "level", js(SG_PICK(&g, LV)));
            if (sg_chance(&g, 9, 10)) {
                static const char *const T[] = {"service", "noyau", "station_core::x"};
                sg_jset(m, "target", js(SG_PICK(&g, T)));
            }
            if (sg_chance(&g, 9, 10)) {
                if (sg_chance(&g, 1, 10))
                    sg_jset(m, "message", ju(3));
                else {
                    sg_txt l = {0};
                    ligne(&g, &l);
                    sg_jset(m, "message", jst(&l));
                    sg_free(&l);
                }
            }
            sg_jpush(lines, m);
        }
        sj *v = sg_j(sj_obj());
        sg_jset(v, "lines", lines);
        if (sg_chance(&g, 1, 3)) {
            static const char *const R[] = {"journal non lisible", "é"};
            sg_jset(v, "reason", js(SG_PICK(&g, R)));
        }
        if (sg_chance(&g, 1, 10)) {
            sj_free(v);
            v = sg_j(sj_arr());
            sg_jpush(v, ju(1));
        }
        sj *checks = sg_j(sj_arr());
        uint64_t nc = sg_below(&g, 5);
        for (uint64_t j = 0; j < nc; j++) {
            sj *c = sg_j(sj_obj());
            sg_txt l = {0};
            ligne(&g, &l);
            sg_jset(c, "title", jst(&l));
            sg_free(&l);
            sg_jset(c, "detail", js("d"));
            static const char *const LL[] = {"critical", "warning", "info", "ok", "unknown", "x"};
            sg_jset(c, "level", js(SG_PICK(&g, LL)));
            if (sg_chance(&g, 1, 2))
                sg_jset(c, "since_ms", ji((int64_t)sg_next(&g) / 1000));
            else
                sg_jset(c, "since_ms", jnul());
            sg_jset(c, "cause", sg_chance(&g, 1, 2) ? js("c") : jnul());
            uint64_t nv = sg_below(&g, 3);
            sj *a = sg_j(sj_arr());
            for (uint64_t q = 0; q < nv; q++) {
                char b[16];
                snprintf(b, sizeof b, "v%llu", (unsigned long long)q);
                sg_jpush(a, js(b));
            }
            sg_jset(c, "check", a);
            sg_jpush(checks, c);
        }
        jx(&in, v);
        jx(&in, checks);
        cas("sd_dg_text", &in);
    }
    sg_sb_free(&in);
}

static void d_reseau(void)
{
    sg_rng g = {0xd1a8};
    sb_t in = {0};
    static const char *const ROUTE[] = {
        "Iface\tDestination\tGateway \tFlags\nwlan0\t0000A8C0\t00000000\t0001\neth0\t00000000\t0101A8C0\t0003\n",
        "Iface\n",
        "",
        "eth0\t00000000\t0101A8C0\n",
        "h\nx 00000000 +FFFFFFFF\ny 00000000 1FFFFFFFF\nz 00000000 g\nw 00000000 abc\n",
        "h\nx 00000000\ny 00000000 -1\nz 00000000 0100007F 1\n",
        "h\r\neth1 00000000 00000000\r\n",
    };
    static const char *const R6[] = {
        ("00000000000000000000000000000000 00 00000000000000000000000000000000 00 fe800000000000000000000000000001 00000400 "
         "00000001 00000000 00000003 eth0\n"),
        "00000000000000000000000000000000 00 0 0 0 0 0 0 0 lo\n0 00 0 0 0 0 0 0 0 wlan0\n",
        "x 00 0 0 0 0 0 0 0 a\n0 01 0 0 0 0 0 0 0 b\n",
        "",
        "0 00 0 0 0 0 0 0 0\n",
    };
    const char *wl = "Inter-| sta-|   Quality        |\n face | tus | link level noise\n wlan0: 0000   54.  -56.  -256\n "
                     "wlan1: 0000   x.  -56\n wlan1: 0 7.5..\n eth0:0 1e2\nwlan2 : 0 3\n";
    static const char *const RC[] = {"# x\nnameserver 127.0.0.53\nsearch lan\nnameserver ::1", "nameserverX\n  nameserver\t1.1.1.1  \n", ""};
    static const char *const URLS[] = {
        "https://hub.example/api", "http://u:p@10.0.0.2:8080/x", "https://[::1]:9/", "https://[::1]/", "https://[::1]x/",
        "https://[::1", "ftp://h", "h", "https://h:", "https://h:99999", "https://h:+80", "https://a@b@c:5/", "https://:5",
        "http://h:80:90", "://x", "https://[fe80::1%eth0]:443", "HTTPS://h", "https://h/a:5", "https://h?x:5",
    };
    for (size_t k = 0; k < 60; k++) {
        static const char *const W[] = {"wlan0", "wlan1", "eth0", "wlan2", "x"};
        const char *w = SG_PICK(&g, W);
        xs(&in, ROUTE[k % SG_N(ROUTE)]);
        xs(&in, R6[k % SG_N(R6)]);
        xs(&in, wl);
        xs(&in, w);
        xs(&in, RC[k % SG_N(RC)]);
        xs(&in, URLS[k % SG_N(URLS)]);
        cas("sd_dg_net", &in);
    }
    static const char *const HOSTS[] = {"a.ex", "b.ex", "127.0.0.1"};
    static const uint64_t PORTS[] = {2101, 443};
    for (int k = 0; k < 600; k++) {
        sj *ifaces = sg_j(sj_arr());
        uint64_t ni = sg_below(&g, 4);
        for (uint64_t j = 0; j < ni; j++) {
            sj *o = sg_j(sj_obj());
            char b[32];
            snprintf(b, sizeof b, "if%llu", (unsigned long long)j);
            sg_jset(o, "name", js(b));
            static const char *const ST[] = {"up", "down", "unknown", "dormant"};
            sg_jset(o, "state", js(SG_PICK(&g, ST)));
            uint64_t c = sg_below(&g, 3);
            sg_jset(o, "carrier", c == 0 ? jnul() : jb(c == 1));
            sg_jset(o, "wireless", jb(sg_chance(&g, 1, 2)));
            uint64_t na = sg_below(&g, 3);
            sj *a = sg_j(sj_arr());
            for (uint64_t q = 0; q < na; q++) {
                snprintf(b, sizeof b, "192.168.1.%llu", (unsigned long long)q);
                sg_jpush(a, js(b));
            }
            sg_jset(o, "addresses", a);
            sg_jset(o, "speed_mbps", jnul());
            if (sg_chance(&g, 1, 2))
                sg_jset(o, "wifi_quality", jf((double)sg_below(&g, 80) + 0.5));
            else
                sg_jset(o, "wifi_quality", jnul());
            sg_jpush(ifaces, o);
        }
        sj *probes = sg_j(sj_arr());
        uint64_t np = sg_below(&g, 4);
        for (uint64_t j = 0; j < np; j++) {
            sj *o = sg_j(sj_obj());
            char b[32];
            snprintf(b, sizeof b, "c%llu", (unsigned long long)j);
            sg_jset(o, "name", js(b));
            sg_jset(o, "host", js(SG_PICK(&g, HOSTS)));
            sg_jset(o, "port", ju(SG_PICK(&g, PORTS)));
            sg_jset(o, "at_ms", ju(5));
            sj *dns_ms = jnul(), *dns_error = jnul(), *tcp_ms = jnul(), *tcp_error = jnul();
            switch (sg_below(&g, 3)) {
            case 0:
                sj_free(dns_error);
                dns_error = js("nom introuvable (x)");
                break;
            case 1:
                sj_free(dns_ms);
                dns_ms = ju(sg_below(&g, 3000));
                sj_free(tcp_error);
                tcp_error = js("connexion refusée (port fermé)");
                break;
            default:
                sj_free(dns_ms);
                dns_ms = ju(sg_below(&g, 3000));
                sj_free(tcp_ms);
                tcp_ms = ju(sg_below(&g, 2500));
            }
            sg_jset(o, "dns_ms", dns_ms);
            sg_jset(o, "dns_error", dns_error);
            sg_jset(o, "tcp_ms", tcp_ms);
            sg_jset(o, "tcp_error", tcp_error);
            sg_jpush(probes, o);
        }
        sj *outputs = sg_j(sj_arr());
        uint64_t no = sg_below(&g, 4);
        for (uint64_t j = 0; j < no; j++) {
            sj *o = sg_j(sj_obj());
            char b[32];
            snprintf(b, sizeof b, "ch%llu", (unsigned long long)j);
            sg_jset(o, "chain", js(b));
            sg_jset(o, "name", js("n"));
            sg_jset(o, "host", js(SG_PICK(&g, HOSTS)));
            sg_jset(o, "port", ju(SG_PICK(&g, PORTS)));
            static const char *const ST[] = {"connected", "retry", "auth_refused", "not_found", "conflict", "connecting",
                                             "waiting_data", "error"};
            sg_jset(o, "state", js(SG_PICK(&g, ST)));
            static const uint64_t SE[] = {0, 1, 2, 21, 50};
            sg_jset(o, "sessions", ju(SG_PICK(&g, SE)));
            if (sg_chance(&g, 1, 2))
                sg_jset(o, "bps", jf((double)sg_below(&g, 100000) / 7.0));
            else
                sg_jset(o, "bps", jnul());
            sg_jset(o, "last_error", jnul());
            sg_jpush(outputs, o);
        }
        uint64_t nd = sg_below(&g, 3);
        sj *dns = sg_j(sj_arr());
        for (uint64_t j = 0; j < nd; j++) {
            char b[32];
            snprintf(b, sizeof b, "10.0.0.%llu", (unsigned long long)j);
            sg_jpush(dns, js(b));
        }
        bool r4 = sg_chance(&g, 1, 2);
        bool r6 = sg_chance(&g, 1, 2);
        uint64_t inet = sg_below(&g, 3);
        uint64_t clk = sg_below(&g, 5);
        static const char *const DAE[] = {"systemd-timesyncd", "chrony", "inconnu"};
        const char *daemon = SG_PICK(&g, DAE);
        sj *v = sg_j(sj_obj());
        sg_jset(v, "ifaces", ifaces);
        if (r4) {
            sj *a = sg_j(sj_arr());
            sg_jpush(a, js("eth0"));
            sg_jpush(a, js("192.168.1.1"));
            sg_jset(v, "route4", a);
        } else
            sg_jset(v, "route4", jnul());
        sg_jset(v, "route6", r6 ? js("eth1") : jnul());
        sg_jset(v, "dns", dns);
        sg_jset(v, "probes", probes);
        sg_jset(v, "internet", inet == 0 ? jnul() : jb(inet == 1));
        sg_jset(v, "outputs", outputs);
        sj *c = sg_j(sj_arr());
        switch (clk) {
        case 0:
            sg_jpush(c, jnul());
            sg_jpush(c, jnul());
            break;
        case 1:
            sg_jpush(c, jb(true));
            sg_jpush(c, ji(20000));
            break;
        case 2:
            sg_jpush(c, jb(true));
            sg_jpush(c, jnul());
            break;
        case 3:
            sg_jpush(c, jb(false));
            sg_jpush(c, ji(3));
            break;
        default:
            sg_jpush(c, jb(true));
            sg_jpush(c, ji(-1500));
        }
        sg_jset(v, "clock", c);
        sg_jset(v, "daemon", js(daemon));
        jx(&in, v);
        cas("sd_dg_netchecks", &in);
    }
    sg_sb_free(&in);
}

static void d_machine(void)
{
    sg_rng g = {0xd1a9};
    sb_t in = {0};
    static const char *const MI[] = {
        "29 1 179:2 / / ro,noatime shared:1 - ext4 /dev/mmcblk0p2 rw,errors=remount-ro",
        "40 29 8:1 / /mnt/rtkbase-ssd ro,relatime shared:5 - ext4 /dev/sda1 rw",
        "41 29 179:3 / /data rw,relatime shared:6 - ext4 /dev/mmcblk0p3 ro,errors=remount-ro",
        "42 29 0:5 / /run rw - tmpfs tmpfs rw",
        "43 29 8:2 / /mnt/a\\040b\\134040 rw - xfs /dev/sdb1 ro",
        "44 29 8:3 / /data/sous rw - btrfs /dev/sdc1 ro",
        "45 29 8:3 / /data/sous/x rw - vfat /dev/sdc2 ro",
        "pas assez - x",
        "1 2 3 4 5 6 -  ",
        "1 2 3 4 /x ro,rw - f2fs /dev/x ro,rw",
        "1 2 3 4 / rw - ext4 notdev ro",
    };
    for (int k = 0; k < 300; k++) {
        sg_txt s = {0};
        uint64_t n = sg_below(&g, 7);
        for (uint64_t j = 0; j < n; j++) {
            sg_cat(&s, SG_PICK(&g, MI));
            sg_cat(&s, "\n");
        }
        uint64_t nd = sg_below(&g, 4);
        static const char *const D[] = {"/data/sous/x/y", "/data", "/mnt/rtkbase-ssd/a", "/", "/srv", "/data//sous/./x", "rel/x",
                                        "/mnt/a b\\040"};
        xt(&in, &s);
        sb_u(&in, nd);
        for (uint64_t j = 0; j < nd; j++) xs(&in, SG_PICK(&g, D));
        sg_free(&s);
        cas("sd_dg_mount", &in);
    }
    static const char *const FLAGS[] = {"under_voltage", "under_voltage_occurred", "throttled", "freq_capped",
                                        "soft_temp_limit", "freq_capped_occurred"};
    for (int k = 0; k < 400; k++) {
        int64_t now = 1762855200000 + (int64_t)sg_below(&g, 1ull << 30);
        sj *p = sg_j(sj_obj());
        if (sg_chance(&g, 1, 2))
            sg_jset(p, "throttled", ju(sg_below(&g, 1ull << 20)));
        else
            sg_jset(p, "throttled", jnul());
        uint64_t nf = sg_below(&g, 3);
        sj *f = sg_j(sj_arr());
        for (uint64_t j = 0; j < nf; j++) sg_jpush(f, js(SG_PICK(&g, FLAGS)));
        sg_jset(p, "flags", f);
        uint64_t rv = sg_below(&g, 3);
        sg_jset(p, "rpi_volt_alarm", rv == 0 ? jnul() : jb(rv == 1));
        static const int KU[] = {-1, 0, 1, 7};
        int ku = SG_PICK(&g, KU);
        sg_jset(p, "kernel_undervoltage", ku < 0 ? jnul() : ju((uint64_t)ku));
        if (sg_chance(&g, 1, 2))
            sg_jset(p, "kernel_last_ms", ji(now - (int64_t)sg_below(&g, 7200000)));
        else
            sg_jset(p, "kernel_last_ms", jnul());
        bool pi = sg_chance(&g, 1, 2);
        jx(&in, p);
        sb_b(&in, pi);
        sb_i(&in, now);
        cas("sd_dg_power", &in);
    }
    static const char *const TAILS[] = {"",
                                        "  \n",
                                        "systemd-shutdown[1]: Syncing",
                                        "Reached target System Reboot.",
                                        "kernel: panic",
                                        "JOURNAL STOPPED",
                                        "x\nreboot: Power down\n",
                                        "shutting down"};
    for (int k = 0; k < 400; k++) {
        int64_t now = 1762855200000 + (int64_t)sg_below(&g, 1ull << 32);
        uint64_t nb = sg_below(&g, 24);
        sj *boots = sg_j(sj_arr());
        for (uint64_t j = 0; j < nb; j++) {
            sj *b = sg_j(sj_obj());
            char id[16];
            snprintf(id, sizeof id, "b%llu", (unsigned long long)sg_below(&g, 4));
            sg_jset(b, "id", js(id));
            sg_jset(b, "started_ms", ji(now - ((int64_t)j + 1) * 86400000));
            sg_jset(b, "last_seen_ms", ji(now - (int64_t)sg_below(&g, 15ull * 86400000)));
            static const char *const END[] = {nullptr, "propre", "brutale", "inconnue"};
            const char *e = SG_PICK(&g, END);
            sg_jset(b, "end", e ? js(e) : jnul());
            sg_jpush(boots, b);
        }
        const char *tail = SG_PICK(&g, TAILS);
        char id[16];
        snprintf(id, sizeof id, "b%llu", (unsigned long long)sg_below(&g, 5));
        bool has_up = !sg_chance(&g, 1, 4);
        uint64_t up = has_up ? sg_below(&g, 1ull << 24) : 0;
        jx(&in, boots);
        xs(&in, tail);
        xs(&in, id);
        sb_i(&in, now);
        if (has_up)
            sb_u(&in, up);
        else
            sb_none(&in);
        cas("sd_dg_boots", &in);
    }
    static const char *const DOCS[] = {
        "[]", "", "{}", "[{\"id\":\"a\",\"started_ms\":1,\"last_seen_ms\":2}]",
        "[{\"id\":\"a\",\"started_ms\":1,\"last_seen_ms\":2,\"end\":null}]",
        "[{\"id\":\"a\",\"started_ms\":-1,\"last_seen_ms\":2,\"end\":\"brutale\",\"x\":[1]}]", "[[\"a\",1,2]]",
        "[[\"a\",1,2,\"propre\"]]", "[[\"a\",1]]", "[[\"a\",1,2,null,5]]",
        "[{\"id\":\"a\",\"id\":\"b\",\"started_ms\":1,\"last_seen_ms\":2}]",
        "[{\"id\":\"a\",\"started_ms\":1.0,\"last_seen_ms\":2}]",
        "[{\"id\":\"a\",\"started_ms\":9223372036854775808,\"last_seen_ms\":2}]",
        "[{\"id\":1,\"started_ms\":1,\"last_seen_ms\":2}]", "[{\"id\":\"a\",\"started_ms\":1,\"last_seen_ms\":2,\"end\":3}]",
        " [] ", "[] x", "[{\"started_ms\":1,\"last_seen_ms\":2}]", "\ufeff[]",
    };
    for (size_t k = 0; k < SG_N(DOCS); k++) {
        xs(&in, DOCS[k]);
        cas("sd_dg_bootparse", &in);
    }
    static const char *const LB[] = {"configuration", "state", "recordings", "archives", "x", ""};
    for (size_t k = 0; k < SG_N(LB); k++) {
        xs(&in, LB[k]);
        cas("sd_dg_frlabel", &in);
    }
    sg_sb_free(&in);
}

/* `faux_sys` : arborescence /sys simulée (fichiers posés comme l'oracle). */
static void ecrire_s(const char *p, const char *s) { ecrire_f(p, s, strlen(s)); }
static void faux_sys(sg_rng *g, const char *root)
{
    rm_rf(root);
    char dev[600], bus[600], p[1200], q[1200];
    snprintf(dev, sizeof dev, "%s/devices/platform/usb1", root);
    snprintf(bus, sizeof bus, "%s/bus/usb/devices", root);
    mkdir_p(bus);
    snprintf(p, sizeof p, "%s/block", root);
    mkdir_p(p);
    uint64_t n = sg_below(g, 6);
    for (uint64_t k = 0; k < n; k++) {
        char port[64];
        if (sg_chance(g, 1, 8))
            snprintf(port, sizeof port, "usb%llu", (unsigned long long)k);
        else if (sg_chance(g, 1, 10))
            snprintf(port, sizeof port, "1-%llu:1.0", (unsigned long long)k);
        else
            snprintf(port, sizeof port, "1-%llu", (unsigned long long)k);
        char d[800];
        snprintf(d, sizeof d, "%s/%s", dev, port);
        mkdir_p(d);
        snprintf(p, sizeof p, "%s/%s", bus, port);
        lien(d, p);
        if (sg_chance(g, 4, 5)) {
            char v[16];
            snprintf(v, sizeof v, "%04llx\n", (unsigned long long)sg_below(g, 65536));
            snprintf(p, sizeof p, "%s/idVendor", d);
            ecrire_s(p, v);
            snprintf(p, sizeof p, "%s/idProduct", d);
            ecrire_s(p, "5740\n");
        }
        if (sg_chance(g, 1, 2)) {
            static const char *const M[] = {"u-blox AG", " ", "Ω"};
            snprintf(p, sizeof p, "%s/manufacturer", d);
            ecrire_s(p, SG_PICK(g, M));
        }
        if (sg_chance(g, 1, 2)) {
            static const char *const P[] = {"ZED-F9P", "Disque", ""};
            snprintf(p, sizeof p, "%s/product", d);
            ecrire_s(p, SG_PICK(g, P));
        }
        static const char *const CL[] = {"09", "00", "ef"};
        snprintf(p, sizeof p, "%s/bDeviceClass", d);
        ecrire_s(p, SG_PICK(g, CL));
        if (sg_chance(g, 2, 3)) {
            static const char *const S[] = {"480", "12", "5000.5", "x", "-3", "1e20"};
            snprintf(p, sizeof p, "%s/speed", d);
            ecrire_s(p, SG_PICK(g, S));
        }
        if (sg_chance(g, 2, 3)) {
            static const char *const S[] = {"500mA", "100mAmA", "2mA", "x", "4294967296mA"};
            snprintf(p, sizeof p, "%s/bMaxPower", d);
            ecrire_s(p, SG_PICK(g, S));
        }
        uint64_t ni = sg_below(g, 3);
        for (uint64_t j = 0; j < ni; j++) {
            char i[900];
            snprintf(i, sizeof i, "%s/%s:1.%llu", d, port, (unsigned long long)j);
            mkdir_p(i);
            static const char *const IC[] = {"08", "02", "ff", "0a"};
            snprintf(p, sizeof p, "%s/bInterfaceClass", i);
            ecrire_s(p, SG_PICK(g, IC));
            if (sg_chance(g, 2, 3)) {
                static const char *const DRV[] = {"uas", "usb-storage", "cdc_acm", "ftdi_sio", "option", "hub", "x"};
                snprintf(q, sizeof q, "%s/bus/usb/drivers/%s", root, SG_PICK(g, DRV));
                mkdir_p(q);
                snprintf(p, sizeof p, "%s/driver", i);
                lien(q, p);
            }
            if (sg_chance(g, 1, 3)) {
                char b[1000];
                snprintf(b, sizeof b, "%s/host%llu/block/sd%c%llu", i, (unsigned long long)j, (char)('a' + k), (unsigned long long)j);
                mkdir_p(b);
                snprintf(p, sizeof p, "%s/block/sd%c%llu", root, (char)('a' + k), (unsigned long long)j);
                lien(b, p);
                snprintf(p, sizeof p, "%s/device/vendor", b);
                ecrire_s(p, "ATA ");
                static const char *const MO[] = {"Samsung SSD", ""};
                snprintf(p, sizeof p, "%s/device/model", b);
                ecrire_s(p, SG_PICK(g, MO));
            }
        }
    }
    if (sg_chance(g, 1, 3)) {
        snprintf(p, sizeof p, "%s/devices/platform/mmc/block/mmcblk0", root);
        mkdir_p(p);
        snprintf(q, sizeof q, "%s/block/mmcblk0", root);
        lien(p, q);
    }
}

static void d_disques(void)
{
    sg_rng g = {0xd1aa};
    sb_t in = {0};
    const char *base = "/tmp/essai-0/sd-oracle-diag";
    for (int k = 0; k < 120; k++) {
        char root[256];
        snprintf(root, sizeof root, "%s/sys%d", base, k);
        faux_sys(&g, root);
        uint64_t nd = sg_below(&g, 4);
        sj *disks = sg_j(sj_arr());
        for (uint64_t j = 0; j < nd; j++) {
            static const char *const DEV[] = {"/dev/sda", "/dev/sdb", "/dev/mmcblk0", "/dev/nvme0n1", "/dev//dev/sda0"};
            const char *dev = SG_PICK(&g, DEV);
            uint64_t nv = sg_below(&g, 3);
            sj *vols = sg_j(sj_arr());
            for (uint64_t q = 0; q < nv; q++) {
                static const char *const M[] = {"/", "/boot/firmware", "/mnt/ssd", "/srv/data", "/tmp", "/nonexistent-x"};
                sj *v = sg_j(sj_obj());
                sg_jset(v, "mount", js(SG_PICK(&g, M)));
                sg_jset(v, "free_bytes", ju(5));
                sg_jpush(vols, v);
            }
            sj *d = sg_j(sj_obj());
            sg_jset(d, "device", js(dev));
            static const char *const KIND[] = {"SSD", "HDD", "SD", "eMMC", "NVMe", "unknown"};
            sg_jset(d, "kind", js(SG_PICK(&g, KIND)));
            switch (sg_below(&g, 5)) {
            case 0:
                sg_jset(d, "size_bytes", ju(0));
                break;
            case 1:
                sg_jset(d, "size_bytes", ju(1ull << 40));
                break;
            case 2:
                sg_jset(d, "size_bytes", jnul());
                break;
            case 3:
                sg_jset(d, "size_bytes", ji(-1));
                break;
            default:
                sg_jset(d, "size_bytes", jf(1.5));
            }
            sg_jset(d, "volumes", vols);
            sj *sm = sg_j(sj_obj());
            sg_jset(sm, "health", js("ok"));
            sg_jset(d, "smart", sm);
            if (j == 2) sg_jset(d, "volumes", js("x"));
            sg_jpush(disks, d);
        }
        uint64_t np = sg_below(&g, 4);
        sj *pl = sg_j(sj_arr());
        for (uint64_t j = 0; j < np; j++) {
            static const char *const K[] = {"SD", "eMMC", "SSD"};
            static const char *const D[] = {"recordings", "archives", "state", "configuration"};
            static const char *const V[] = {"/dev/sda", "/dev/mmcblk0", "/dev/sdb"};
            sj *o = sg_j(sj_obj());
            sg_jset(o, "kind", js(SG_PICK(&g, K)));
            sg_jset(o, "data", js(SG_PICK(&g, D)));
            sg_jset(o, "device", js(SG_PICK(&g, V)));
            sg_jpush(pl, o);
        }
        sj *inv;
        if (sg_chance(&g, 1, 15)) {
            sj_free(disks);
            sj_free(pl);
            inv = jnul();
        } else {
            inv = sg_j(sj_obj());
            sg_jset(inv, "disks", disks);
            sg_jset(inv, "placements", pl);
        }
        uint64_t ndp = sg_below(&g, 4);
        static const char *const DP[][2] = {{"recordings", "enregistrements"}, {"archives", "/srv/data/rinex"},
                                            {"state", "/var/lib/x"},           {"configuration", "/etc/m"}};
        size_t dpi[4];
        for (uint64_t j = 0; j < ndp; j++) dpi[j] = (size_t)sg_below(&g, 4);
        uint64_t nl = sg_below(&g, 6);
        int pr[6];
        sg_txt tx[6] = {0};
        for (uint64_t j = 0; j < nl; j++) {
            pr[j] = prio(&g);
            ligne(&g, &tx[j]);
        }
        xs(&in, root);
        jx(&in, inv);
        sb_u(&in, ndp);
        for (uint64_t j = 0; j < ndp; j++) {
            const char *l = DP[dpi[j]][0], *p = DP[dpi[j]][1];
            bool rel = p[0] != '/';
            char abs[128];
            if (rel)
                snprintf(abs, sizeof abs, "/etc/m/%s", p);
            else
                snprintf(abs, sizeof abs, "%s", p);
            xs(&in, l);
            xs(&in, p);
            sb_b(&in, rel);
            xs(&in, abs);
        }
        sb_u(&in, nl);
        for (uint64_t j = 0; j < nl; j++) {
            line_out(&in, true, 5, pr[j], &tx[j]);
            sg_free(&tx[j]);
        }
        cas("sd_dg_storage", &in);
    }
    sg_sb_free(&in);
}

/* Chaîne simulée (recepteur) : état écrit comme `pipe_json`. */
typedef struct {
    const char *label, *state;
    uint64_t bytes, frames, crc, disc, conn;
    bool has_last;
    int64_t last;
    const char *err;
    bool has_health;
    const char *ant;
    bool has_temp;
    double temp;
    bool has_up;
    uint32_t up;
    bool has_hms;
    int64_t hms;
    bool seen_ok;
} rx_in;
typedef struct {
    uint16_t ty;
    int64_t last;
} rx_ty;

static void d_recepteur(void)
{
    sg_rng g = {0xd1ab};
    sb_t in = {0};
    static const char *const STATES[] = {"receiving", "receiving", "receiving", "connecting", "silent",
                                         "error",     "absent",    "disabled",  "maintenance"};
    static const char *const LABELS[] = {"série /dev/ttyACM0 à 115200 bauds", "série /dev/null", "tcp 127.0.0.1:5000", "série  à x",
                                         "série /dev/ttyUSB0 à 9600 bauds"};
    for (size_t sc = 0; sc < 120; sc++) {
        int64_t now = 1762855200000 + (int64_t)sg_below(&g, 1ull << 30);
        size_t ninp = (size_t)sg_below(&g, 3);
        char id[8];
        snprintf(id, sizeof id, "ch%zu", sc % 3);
        bool has_active = !sg_chance(&g, 1, 5);
        uint64_t active = has_active ? sg_below(&g, 3) : 0;
        rx_in inp[2] = {0};
        for (size_t k = 0; k < ninp; k++) inp[k] = (rx_in){.label = LABELS[(sc + k) % 5], .state = "connecting"};
        bool has_lat = false;
        int64_t lat = 0;
        kvs sats = {0};
        const char *pos = nullptr;
        rx_ty types[16];
        size_t nty = 0;
        sj *sky = sg_j(sj_arr());
        sj *jumps = sg_j(sj_arr());
        uint64_t steps = 20 + sg_below(&g, 200);
        sb_u(&in, steps);
        for (uint64_t k = 0; k < steps; k++) {
            static const int64_t DT[] = {5000, 5000, 5000, 30000, 65000, 900000, 3600000};
            now += SG_PICK(&g, DT);
            for (size_t q = 0; q < ninp; q++) {
                rx_in *x = &inp[q];
                if (sg_chance(&g, 1, 20)) x->state = SG_PICK(&g, STATES);
                if (sg_chance(&g, 3, 4)) {
                    uint64_t b = sg_below(&g, 5000);
                    x->bytes += b;
                    if (sg_chance(&g, 4, 5)) {
                        x->frames += b / 100;
                        uint64_t m = sg_chance(&g, 1, 10) ? 70000 : 3000;
                        x->has_last = true;
                        x->last = now - (int64_t)sg_below(&g, m);
                    }
                    if (sg_chance(&g, 1, 5)) x->crc += sg_below(&g, 10);
                    if (sg_chance(&g, 1, 4)) x->disc += sg_below(&g, 2000);
                }
                if (sg_chance(&g, 1, 30)) x->conn++;
                if (sg_chance(&g, 1, 40)) x->err = sg_chance(&g, 1, 2) ? "ntrip://u:secret@h:2101/x refusé" : nullptr;
                if (sg_chance(&g, 1, 10)) {
                    static const char *const ANT[] = {"Ok", "Short", "Open", "NoCurrent", "Unknown"};
                    x->has_health = true;
                    x->ant = SG_PICK(&g, ANT);
                    x->has_temp = sg_chance(&g, 1, 2);
                    if (x->has_temp) x->temp = (double)sg_below(&g, 900) / 10.0 - 20.0;
                    x->has_up = sg_chance(&g, 3, 4);
                    if (x->has_up) {
                        if (sg_chance(&g, 1, 5))
                            x->up = (uint32_t)sg_below(&g, 100);
                        else
                            x->up = (uint32_t)k * 300 + (uint32_t)sg_below(&g, 10);
                    }
                    x->has_hms = true;
                    x->hms = now - (int64_t)sg_below(&g, 200000);
                    x->seen_ok = sg_chance(&g, 1, 2);
                }
            }
            if (sg_chance(&g, 1, 5)) {
                if (sg_chance(&g, 1, 6))
                    has_lat = false;
                else {
                    has_lat = true;
                    lat = sg_chance(&g, 1, 8) ? (int64_t)sg_below(&g, 20000) - 2000 : 300 + (int64_t)sg_below(&g, 300);
                }
            }
            if (sg_chance(&g, 1, 4)) {
                static const char *const SYS[] = {"G", "R", "E", "C"};
                const char *sys = SG_PICK(&g, SYS);
                uint64_t v = sg_chance(&g, 1, 3) ? 0 : sg_below(&g, 14);
                kv_entree(&sats, sys, nullptr)->u = v;
            }
            if (sg_chance(&g, 1, 6)) {
                static const char *const P[] = {nullptr, "declared", "injected", "receiver"};
                pos = SG_PICK(&g, P);
            }
            if (sg_chance(&g, 1, 3)) {
                static const uint16_t TY[] = {1074, 1084, 1094, 1124, 1005, 1006, 1019, 1020, 1045, 1042, 1046, 1230, 1077, 1137};
                uint16_t ty = SG_PICK(&g, TY);
                int64_t last = now - (int64_t)sg_below(&g, 1000000);
                size_t i = 0;
                while (i < nty && types[i].ty < ty) i++;
                if (i < nty && types[i].ty == ty)
                    types[i].last = last;
                else {
                    memmove(types + i + 1, types + i, (nty - i) * sizeof *types);
                    types[i] = (rx_ty){ty, last};
                    nty++;
                }
            }
            if (sg_chance(&g, 1, 8)) {
                sj_free(sky);
                sky = sg_j(sj_arr());
                uint64_t ns = sg_below(&g, 9);
                for (uint64_t j = 0; j < ns; j++) {
                    sj *o = sg_j(sj_obj());
                    if (sg_chance(&g, 1, 5))
                        sg_jset(o, "el", jnul());
                    else
                        sg_jset(o, "el", jf((double)sg_below(&g, 90)));
                    kvs cnr = {0};
                    uint64_t nc = sg_below(&g, 3);
                    for (uint64_t q = 0; q < nc; q++) {
                        static const char *const S[] = {"1C", "1W", "2W", "5Q", "1X"};
                        const char *s = SG_PICK(&g, S);
                        double v = sg_chance(&g, 1, 10) ? 0.0 : 20.0 + (double)sg_below(&g, 300) / 10.0;
                        kv_entree(&cnr, s, nullptr)->v = v;
                    }
                    sj *a = sg_j(sj_arr());
                    for (size_t q = 0; q < cnr.n; q++) {
                        sj *p = sg_j(sj_arr());
                        sg_jpush(p, js(cnr.e[q].k));
                        sg_jpush(p, jf(cnr.e[q].v));
                        sg_jpush(a, p);
                    }
                    kvs_free(&cnr);
                    sg_jset(o, "cnr", a);
                    sg_jpush(sky, o);
                }
            }
            if (sg_chance(&g, 1, 40)) {
                sj *e = sg_j(sj_obj());
                sg_jset(e, "at_ms", ji(now - (int64_t)sg_below(&g, 4000000)));
                sg_jset(e, "kind", js("clock_jump"));
                sg_jset(e, "text", js("l'heure a sauté de +5 s"));
                sg_jpush(jumps, e);
            }
            /* pipe_json */
            sj *pj = sg_j(sj_obj());
            sg_jset(pj, "id", js(id));
            sg_jset(pj, "active", has_active ? ju(active) : jnul());
            sj *ins = sg_j(sj_arr());
            for (size_t q = 0; q < ninp; q++) {
                rx_in *x = &inp[q];
                sj *o = sg_j(sj_obj());
                sg_jset(o, "label", js(x->label));
                sg_jset(o, "state", js(x->state));
                sg_jset(o, "bytes", ju(x->bytes));
                sg_jset(o, "frames", ju(x->frames));
                sg_jset(o, "crc", ju(x->crc));
                sg_jset(o, "disc", ju(x->disc));
                sg_jset(o, "last", x->has_last ? ji(x->last) : jnul());
                sg_jset(o, "conn", ju(x->conn));
                sg_jset(o, "err", x->err ? js(x->err) : jnul());
                if (x->has_health) {
                    sj *h = sg_j(sj_obj());
                    sg_jset(h, "ant", js(x->ant));
                    sg_jset(h, "temp", x->has_temp ? jf(x->temp) : jnul());
                    sg_jset(h, "up", x->has_up ? ju(x->up) : jnul());
                    sg_jset(o, "health", h);
                } else
                    sg_jset(o, "health", jnul());
                sg_jset(o, "health_ms", x->has_hms ? ji(x->hms) : jnul());
                sg_jset(o, "seen_ok", jb(x->seen_ok));
                sg_jpush(ins, o);
            }
            sg_jset(pj, "inputs", ins);
            sg_jset(pj, "lat", has_lat ? ji(lat) : jnul());
            sj *so = sg_j(sj_obj());
            for (size_t q = 0; q < sats.n; q++) sg_jset(so, sats.e[q].k, ju(sats.e[q].u));
            sg_jset(pj, "sats", so);
            sg_jset(pj, "pos", pos ? js(pos) : jnul());
            sj *ty = sg_j(sj_arr());
            for (size_t q = 0; q < nty; q++) {
                sj *p = sg_j(sj_arr());
                sg_jpush(p, ju(types[q].ty));
                sg_jpush(p, ji(types[q].last));
                sg_jpush(ty, p);
            }
            sg_jset(pj, "types", ty);
            sg_txt skt = {0};
            sg_jtexte(&skt, sky, false);
            sj *skc = sj_parse(sg_str(&skt), skt.n);
            sg_free(&skt);
            sg_jset(pj, "sky", skc);
            jx(&in, pj);
            sb_i(&in, now);
            bool ev = sg_chance(&g, 1, 5) || k == steps - 1;
            sb_b(&in, ev);
            if (ev) {
                bool pris[6];
                for (int q = 0; q < 6; q++) pris[q] = sg_chance(&g, 1, 3);
                sj *ag = sg_j(sj_arr());
                for (int q = 0; q < 6; q++) {
                    if (!pris[q]) continue;
                    sj *o = sg_j(sj_obj());
                    sj *ch = sg_j(sj_arr());
                    sj *ac = sg_j(sj_arr());
                    switch (q) {
                    case 0:
                        sg_jset(o, "class", js("flux.receiver_silent"));
                        sg_jpush(ch, js(id));
                        sg_jset(o, "level", js("warning"));
                        sg_jset(o, "title", js("Muet"));
                        sg_jset(o, "cause", js("c1"));
                        sg_jpush(ac, js("a1"));
                        sg_jpush(ac, js("a2"));
                        break;
                    case 1:
                        sg_jset(o, "class", js("signal.sats_low"));
                        sg_jpush(ch, js("autre"));
                        sg_jpush(ch, js(id));
                        sg_jset(o, "level", js("critical"));
                        sg_jset(o, "title", js("Sats"));
                        sg_jset(o, "cause", js(""));
                        sg_jpush(ac, js("a1"));
                        break;
                    case 2:
                        sg_jset(o, "class", js("signal.cn0_drop"));
                        sg_jpush(ch, js(id));
                        sg_jset(o, "level", js("info"));
                        sg_jset(o, "title", js("C/N0"));
                        sg_jpush(ac, ju(1));
                        sg_jpush(ac, js("a3"));
                        break;
                    case 3:
                        sg_jset(o, "class", js("flux.input_flapping"));
                        sg_jpush(ch, js(id));
                        sg_jset(o, "level", js("x"));
                        sg_jset(o, "title", js("Flap"));
                        sg_jset(o, "cause", js("c4"));
                        break;
                    case 4:
                        sg_jset(o, "class", js("flux.unplugged_long"));
                        sg_jpush(ch, js("autre"));
                        sg_jset(o, "level", js("warning"));
                        sg_jset(o, "title", js("Autre"));
                        break;
                    default:
                        sg_jset(o, "class", js("signal.sys_missing:R"));
                        sg_jpush(ch, js(id));
                        sg_jset(o, "level", js("warning"));
                    }
                    sg_jset(o, "chains", ch);
                    if (q <= 3)
                        sg_jset(o, "actions", ac);
                    else
                        sj_free(ac);
                    sg_jpush(ag, o);
                }
                uint64_t u = sg_below(&g, 3);
                sj *usb;
                if (u == 0)
                    usb = jnul();
                else {
                    usb = sg_j(sj_obj());
                    sg_jset(usb, "port", js(u == 1 ? "1-1.2" : "1-1.3"));
                    sg_jset(usb, "product", js(u == 1 ? "u-blox ZED" : ""));
                    sg_jset(usb, "speed_mbps", u == 1 ? ju(12) : jnul());
                }
                uint64_t nk = sg_below(&g, 5);
                jx(&in, ag);
                jx(&in, usb);
                sb_u(&in, nk);
                for (uint64_t q = 0; q < nk; q++) {
                    bool has_at = !sg_chance(&g, 1, 4);
                    int64_t at = has_at ? now - (int64_t)sg_below(&g, 100000000) : 0;
                    int p = prio(&g);
                    static const char *const T[] = {"usb 1-1.2: USB disconnect, device number 5",
                                                    "usb 1-1.2: device descriptor read/64, error -71",
                                                    "usb 1-1.2: reset high-speed USB device number 3", "usb 1-1.3: USB disconnect"};
                    sg_txt tx = {0};
                    sg_cat(&tx, SG_PICK(&g, T));
                    line_out(&in, has_at, at, p, &tx);
                    sg_free(&tx);
                }
                sg_txt jt = {0};
                sg_jtexte(&jt, jumps, false);
                xt(&in, &jt);
                sg_free(&jt);
            }
        }
        cas("sd_dg_rx", &in);
        kvs_free(&sats);
        sj_free(sky);
        sj_free(jumps);
    }
    static const char *const SER[] = {"série /dev/ttyACM0 à 115200 bauds", "série ", "série à x", "série /dev/x à y à z",
                                      "serie /dev/x", "tcp x", "série  à "};
    for (size_t k = 0; k < SG_N(SER); k++) {
        xs(&in, SER[k]);
        cas("sd_dg_serial", &in);
    }
    for (unsigned ty = 1000; ty < 1240; ty++) {
        sb_u(&in, ty);
        cas("sd_dg_msm", &in);
    }
    sg_sb_free(&in);
}

static void p_diag(void)
{
    d_noyau();
    d_texte();
    d_reseau();
    d_machine();
    d_disques();
    d_recepteur();
}

/* ================================================================================================
 * m_pilier.rs
 * ============================================================================================== */
typedef struct {
    uint8_t *p;
    size_t n, cap;
} octets;
typedef struct {
    octets *v;
    size_t n, cap;
} trames;
static void trames_push(trames *t, const uint8_t *p, size_t n, bool tete)
{
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 64;
        octets *q = realloc(t->v, t->cap * sizeof *q);
        if (!q) sg_panne("mémoire");
        t->v = q;
    }
    octets o = {.p = malloc(n ? n : 1), .n = n, .cap = n};
    if (!o.p) sg_panne("mémoire");
    if (n) memcpy(o.p, p, n);
    if (tete) {
        memmove(t->v + 1, t->v, t->n * sizeof *t->v);
        t->v[0] = o;
    } else
        t->v[t->n] = o;
    t->n++;
}
static void trames_free(trames *t)
{
    for (size_t k = 0; k < t->n; k++) free(t->v[k].p);
    free(t->v);
    *t = (trames){0};
}
static void trame_enc(trames *t, const uint8_t *payload, size_t len, bool coupe, bool tete)
{
    uint8_t b[GC_MAX_FRAME];
    size_t n = 0;
    if (gc_encode_frame(payload, len, b, sizeof b, &n) != GC_OK) sg_panne("trame");
    if (coupe) n /= 2;
    trames_push(t, b, n, tete);
}
/* `frames_of` (même tirage que flux_pilier.c). */
static void frames_of(ge_sim_world *w, ge_epoch t, bool eph, sg_rng *g, trames *out)
{
    if (eph) {
        size_t total = 0;
        (void)ge_nav_store_sats(&w->nav, nullptr, 0, &total);
        gc_sat *sats = calloc(total ? total : 1, sizeof *sats);
        if (!sats) sg_panne("mémoire");
        (void)ge_nav_store_sats(&w->nav, sats, total, &total);
        for (size_t s = 0; s < total; s++) {
            const ge_ephemeris *e;
            for (size_t k = 0; (e = ge_nav_store_all(&w->nav, sats[s], k)); k++) {
                if (e->glonass) continue;
                uint8_t p[GC_MAX_PAYLOAD];
                size_t pl = 0;
                int r = ge_eph_to_rtcm(&e->k, p, sizeof p, &pl);
                if (r == GC_OK)
                    trame_enc(out, p, pl, false, false);
                else if (r != GC_NONE)
                    sg_panne("éphéméride");
            }
        }
        free(sats);
    }
    ge_epoch_obs ob;
    if (ge_sim_next_epoch(w, t, &ob, nullptr) != GC_OK) sg_panne("simulateur");
    ge_payloads pls = {0};
    if (ge_encode_msm7(&ob, 7, &pls) != GC_OK) sg_panne("msm7");
    for (size_t q = 0; q < pls.n; q++) {
        bool coupe = sg_chance(g, 1, 400);
        trame_enc(out, pls.items[q].data, pls.items[q].len, coupe, false);
    }
    ge_payloads_free(&pls);
    ge_epoch_obs_free(&ob);
    if (sg_chance(g, 1, 200)) {
        size_t nb = 1 + (size_t)sg_below(g, 30);
        uint8_t b[30];
        sg_bytes(g, b, nb);
        trames_push(out, b, nb, false);
    }
}

static double radians(double d) { return d * (3.14159265358979323846 / 180.0); }

/* `window_of(Some(s))` pour une chaîne de chiffres (10 à 119). */
static int64_t window_of_n(uint64_t n) { return (int64_t)(n < 10 ? 10 : n) * 1000; }

typedef struct {
    bool r;
    octets f;
    int64_t now;
} ev_t;

static void p_pilier(void)
{
    sg_rng g = {0x9111e5};
    sb_t in = {0};
    static const char *const ENV[] = {"",    "600",   "+42", "-5", "9",
                                      "10",  "11",    "abc", " 60", "60 ",
                                      "9223372036854775807", "9223372036854776", "-9223372036854775808", "1e3", "0x10",
                                      "\u0663"};
    for (size_t k = 0; k < SG_N(ENV); k++) {
        if (*ENV[k])
            xs(&in, ENV[k]);
        else
            sb_none(&in);
        cas("sd_pilier_window", &in);
    }
    size_t n_sc = 24;
    const char *e = getenv("ST_PILIER_SCENARIOS");
    if (e && *e) n_sc = (size_t)strtoull(e, nullptr, 10);
    for (size_t sc = 0; sc < n_sc; sc++) {
        int64_t t0_s = 1793440800 + (int64_t)sg_below(&g, 86400);
        uint64_t seed = 1 + sg_below(&g, 1000);
        double lat0 = radians(43.0 + (double)sg_below(&g, 1000) / 1000.0);
        double lon0 = radians(4.0 + (double)sg_below(&g, 1000) / 1000.0);
        ge_geodetic m_ref = {lat0, lon0, 80.0 + (double)sg_below(&g, 100)};
        double km = 0.2 + (double)sg_below(&g, 50) / 10.0;
        ge_geodetic m_rov = {lat0 + km / 6371.0 * 0.6, lon0 + km / 6371.0 * 0.8 / cos(lat0), 60.0 + (double)sg_below(&g, 100)};
        size_t n_ep;
        switch (sc % 4) {
        case 0:
            n_ep = 12 + (size_t)sg_below(&g, 30);
            break;
        case 1:
            n_ep = 150 + (size_t)sg_below(&g, 100);
            break;
        default:
            n_ep = 200 + (size_t)sg_below(&g, 220);
        }
        ge_motion motion = {.kind = GE_MOTION_STATIC};
        if (sc % 3 == 2) {
            double a = 0.02 + (double)sg_below(&g, 8) / 100.0;
            double b = -0.01 * (double)sg_below(&g, 4);
            double c = 0.01 * (double)sg_below(&g, 5);
            motion = (ge_motion){.kind = GE_MOTION_STEP, .at_s = floor((double)n_ep * 0.55), .enu = {a, b, c}};
        }
        ge_epoch start = ge_epoch_from_unix_utc((double)t0_s, nullptr);
        ge_sim_world wa, wb;
        for (int k = 0; k < 2; k++) {
            ge_sim_config cfg;
            ge_sim_config_default(&cfg);
            cfg.seed = seed;
            cfg.receiver_seed = k == 0 ? 11 + sc : 900 + sc;
            cfg.start = start;
            cfg.marker = k == 0 ? m_ref : m_rov;
            cfg.motion = k == 0 ? (ge_motion){.kind = GE_MOTION_STATIC} : motion;
            cfg.interval_s = 1.0;
            cfg.duration_s = (double)n_ep + 10.0;
            if (ge_sim_world_new(k == 0 ? &wa : &wb, &cfg) != GC_OK) sg_panne("simulateur");
        }
        int64_t window_ms = 600000;
        if (sg_chance(&g, 1, 2)) window_ms = window_of_n(10 + sg_below(&g, 110));
        bool declared_ref = sg_chance(&g, 1, 2);
        bool with_1005 = sg_chance(&g, 2, 3);
        bool has_exp = !sg_chance(&g, 1, 10);
        double expected[3] = {0};
        if (has_exp) {
            ge_geodetic_to_ecef(m_rov, expected);
            if (sc % 3 == 1) {
                expected[0] += 0.03 + (double)sg_below(&g, 4) / 100.0;
                expected[2] -= 0.02;
            }
        }
        double ref_pos[3] = {0};
        if (declared_ref) ge_geodetic_to_ecef(m_ref, ref_pos);
        const char *id = sg_chance(&g, 1, 2) ? "base" : "chaîne é";
        const char *reference = sg_chance(&g, 1, 2) ? "voisine" : "B2";
        xs(&in, id);
        xs(&in, reference);
        if (has_exp) {
            for (int c = 0; c < 3; c++) sb_f(&in, expected[c]);
        } else
            sb_none(&in);
        if (declared_ref) {
            for (int c = 0; c < 3; c++) sb_f(&in, ref_pos[c]);
        } else
            sb_none(&in);
        sb_i(&in, window_ms);
        bool other = sg_chance(&g, 1, 3);
        sb_b(&in, other);
        if (other) sb_i(&in, t0_s * 1000 - 200000);
        ev_t *evs = nullptr;
        size_t nev = 0, cev = 0;
        uint64_t lag_b = sg_below(&g, 3);
        for (size_t ep = 0; ep < n_ep; ep++) {
            ge_epoch t = ge_epoch_add_secs(start, (double)ep);
            int64_t now = (t0_s + (int64_t)ep) * 1000 + 150 + (int64_t)sg_below(&g, 400);
            bool eph = ep % 30 == 0;
            trames fa = {0}, fb = {0};
            frames_of(&wa, t, eph, &g, &fa);
            bool ephb = eph && sg_chance(&g, 1, 3);
            frames_of(&wb, t, ephb, &g, &fb);
            if (with_1005 && ep % 10 == 3) {
                double p[3];
                ge_geodetic_to_ecef(m_ref, p);
                bool small = sg_chance(&g, 1, 8);
                gc_station_position sp = {.msg_type = 1005, .station_id = 7, .itrf_year = 0, .gps = true, .glonass = false,
                                          .galileo = true, .non_physical = false, .single_oscillator = false,
                                          .quarter_cycle = 0, .x = small ? 1000.0 : p[0], .y = small ? 2000.0 : p[1],
                                          .z = small ? -3000.0 : p[2], .has_antenna_height = false};
                uint8_t pl[GC_1005_MAX_LEN];
                size_t pn = 0;
                if (gc_encode_1005(&sp, pl, sizeof pl, &pn) != GC_OK) sg_panne("1005");
                trame_enc(&fa, pl, pn, false, true);
            }
            bool lose_a = sg_chance(&g, 1, 40);
            bool lose_b = sg_chance(&g, 1, 40);
            bool a_first = sg_chance(&g, 1, 2);
            for (int part = 0; part < 2; part++) {
                bool from_a = (part == 0) == a_first;
                trames *src = from_a ? &fa : &fb;
                if (from_a ? lose_a : lose_b) continue;
                for (size_t q = 0; q < src->n; q++) {
                    if (nev == cev) {
                        cev = cev ? cev * 2 : 1024;
                        ev_t *x = realloc(evs, cev * sizeof *x);
                        if (!x) sg_panne("mémoire");
                        evs = x;
                    }
                    evs[nev++] = (ev_t){.r = from_a, .f = src->v[q], .now = from_a ? now : now + (int64_t)lag_b * 1000};
                    src->v[q] = (octets){0};
                }
            }
            trames_free(&fa);
            trames_free(&fb);
        }
        ge_sim_world_free(&wa);
        ge_sim_world_free(&wb);
        sb_u(&in, nev);
        for (size_t k = 0; k < nev; k++) {
            sb_b(&in, evs[k].r);
            sb_x(&in, evs[k].f.p, evs[k].f.n);
            sb_i(&in, evs[k].now);
            free(evs[k].f.p);
        }
        int64_t fin = (nev ? evs[nev - 1].now : t0_s * 1000) + 700000;
        free(evs);
        sb_i(&in, fin);
        cas("sd_pilier", &in);
    }
    sg_sb_free(&in);
}

int gel_generer(FILE *f)
{
    O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    if (sg_veut(seuls, "system")) p_system();
    if (sg_veut(seuls, "backup")) p_backup();
    if (sg_veut(seuls, "agents")) p_agents();
    if (sg_veut(seuls, "diag")) p_diag();
    if (sg_veut(seuls, "pilier")) p_pilier();
    fprintf(stderr, "générateur du diagnostic : %llu cas écrits\n", O.n);
    return O.erreur ? 1 : 0;
}
