/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer des entrées lues par le port de station-core (lot A, tranche 1).
 * FZ_CIBLE choisit la cible (ordre de STFUZZ_CIBLES dans station/station.mk). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_etats.h"
#include "station/st_garde.h"
#include "station/st_json.h"
#include "station/st_redact.h"
#include "station/st_reports.h"
#include "station/st_position_report.h"
#include "station/st_sky.h"
#include "station/st_config.h"
#include "station/st_toml.h"
#include "station/st_ubxcfg.h"
#include "station/st_records.h"
#include "station/st_rinex_controle.h"
#include "station/st_correction.h"
#include "station/st_tedit.h"
#include "station/st_advice.h"
#include "station/st_settings.h"
#include "station/st_url.h"
#include "station/st_intent.h"
#include "station/st_keyrot.h"
#include "station/st_rinex.h"
#include "station/st_storage_lease.h"
#include "station/st_provenance.h"
#include "../../engine/src/ge_text.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

/* Rotation des clés : premier octet = mode ; date chrono, `audit` d'une chaîne JSON,
 * historique [hub] (`validate`, `advance`), journal de confiance relu d'un vrai fichier. */
[[maybe_unused]] static void fz_keyrot(const uint8_t *data, size_t size)
{
    static const char ANCHOR[] = "ed25519:Zs1gi5KLiOUODv6qM/rxxDzv4HKUsLh+n+CrpqPPdjM=";
    static const char URL[] = "http://127.0.0.1:9999";
    const st_utc now = {1794099600, 0}; /* 2026-11-08T01:00:00Z */
    if (!size) return;
    uint8_t mode = data[0] & 3;
    data++;
    size--;
    st_utc t;
    (void)st_chrono_parse_utc((const char *)data, size, &t);
    ge_ds e = {0};
    if (mode == 0) {
        sj *v = sj_parse((const char *)data, size);
        if (!v) return;
        st_candidate c = {0};
        (void)st_key_audit(ANCHOR, 0, v, now, &c, &e);
        st_candidate_free(&c);
        ge_ds_free(&e);
        sj_free(v);
    } else if (mode == 1) {
        char *txt = malloc(size + 1);
        if (!txt) abort();
        if (size) memcpy(txt, data, size);
        txt[size] = 0;
        st_hub_config h = {0};
        h.url = (char *)URL;
        h.update_signing_key = (char *)ANCHOR;
        h.update_key_history = txt;
        (void)st_keyrot_validate(&h, now, &e);
        ge_ds_free(&e);
        sj *remote = sj_arr();
        bool has;
        ge_ds k = {0}, x = {0};
        (void)st_keyrot_advance(&h, remote, now, &has, &k, &x, &e);
        ge_ds_free(&k);
        ge_ds_free(&x);
        ge_ds_free(&e);
        sj_free(remote);
        free(txt);
    } else {
        static char base[128];
        if (!base[0]) {
            snprintf(base, sizeof base, "/tmp/essai-0/station-b3-fuzz-keyrot-%ld", (long)getpid());
            mkdir("/tmp/essai-0", 0700);
            mkdir(base, 0700);
        }
        char p[200];
        snprintf(p, sizeof p, "%s/journal.json", base);
        int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) abort();
        if (size && write(fd, data, size) != (ssize_t)size) abort();
        close(fd);
        st_binding b = {(char *)URL, (char *)ANCHOR};
        st_checkpoint cp = {0};
        st_kjournal j;
        if (st_kjournal_open(&j, p, &b, &cp, now, &e) == 0) st_kjournal_close(&j);
        ge_ds_free(&e);
    }
}

/* RINEX : premier octet = réglages (gzip, Hatanaka, période, pas, version) ; le reste est le
 * tampon RTCM d'une période, relu en deux passes et publié, puis repris (`recover_one`) ; le
 * même octet sert aussi de nom de tampon à `recovery_start` et de trames à `EpochFrames`. */
[[maybe_unused]] static void fz_rinex(const uint8_t *data, size_t size)
{
    static char base[128];
    if (!base[0]) {
        snprintf(base, sizeof base, "/tmp/essai-0/station-b3-fuzz-rinex-%ld", (long)getpid());
        mkdir("/tmp/essai-0", 0700);
    }
    if (!size) return;
    uint8_t f = data[0];
    data++;
    size--;
    static const double steps[4] = {1.0, 30.0, 0.0, 0.5};
    static const double versions[4] = {3.04, 3.05, 4.02, 2.11};
    st_station_rewrite st = {.has_ecef = true, .ecef = {4201000.0, 177000.0, 4779000.0}};
    st_rinex_settings c = {.dir = base, .version = versions[(f >> 5) & 3], .period = (f & 4) ? ST_RINEX_DAILY : ST_RINEX_HOURLY,
                           .interval_s = steps[(f >> 3) & 3], .gzip = f & 1, .hatanaka = f & 2, .marker = "BASE00FRA",
                           .push = (f & 128) ? "depot:x" : nullptr, .station = &st};
    int64_t start = c.period == ST_RINEX_DAILY ? 1793404800 : 1793440800; /* 2026-10-31 (10 h) */
    ge_ds p = {0}, err = {0};
    st_rinex_spool_path(&c, start, &p);
    char day[200];
    snprintf(day, sizeof day, "%s/20261031", base);
    mkdir(base, 0700);
    mkdir(day, 0700);
    int fd = open(p.s, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) abort();
    if (size && write(fd, data, size) != (ssize_t)size) abort();
    close(fd);
    ge_nav_store live;
    ge_nav_store_new(&live);
    uint64_t b;
    (void)st_rinex_write_period_spool(&c, p.s, start, &live, &b, &err);
    ge_nav_store_free(&live);
    ge_ds_free(&err);
    st_rinex_candidate *v;
    size_t n;
    bool partial;
    if (st_rinex_inventory(&c, start + 86400, 64, 4, -1, &v, &n, &partial, &err) == 0) {
        for (size_t k = 0; k < n; k++) {
            st_rinex_published pub;
            ge_ds e2 = {0};
            (void)st_rinex_recover_one(&c, &v[k], &pub, &e2);
            ge_ds_free(&e2);
        }
        st_rinex_candidates_free(v, n);
    }
    ge_ds_free(&err);
    char name[64];
    size_t m = size < 40 ? size : 40;
    memcpy(name, data, m);
    name[m] = 0;
    int64_t out;
    (void)st_rinex_recovery_start(name, "20261031", INT64_MAX, c.period, &out);
    st_epoch_frames ef;
    st_epoch_frames_new(&ef, 4096, 8);
    for (size_t i = 0; i < size; i += 1 + data[i] % 64) {
        bool oom;
        size_t len = size - i < 100 ? size - i : 100;
        if (data[i] & 1) {
            st_epoch_frames r;
            if (st_epoch_frames_rotate(&ef, &r)) st_epoch_frames_free(&r);
        } else {
            (void)st_epoch_frames_push(&ef, data + i, len, &oom);
        }
    }
    st_epoch_frames_free(&ef);
    /* Dossier du jour vidé (fichiers publiés, temporaires). */
    char cmd[300];
    DIR *d = opendir(day);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
                snprintf(cmd, sizeof cmd, "%s/%s", day, e->d_name);
                unlink(cmd);
            }
        closedir(d);
    }
    ge_ds_free(&p);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

[[maybe_unused]] static void fz_json(const uint8_t *data, size_t size)
{
    st_run run;
    if (st_run_parse((const char *)data, size, &run)) {
        ge_ds r = {0};
        st_run_json_pretty(&r, &run);
        ge_ds_free(&r);
        st_run_free(&run);
    }
    sj *v = sj_parse((const char *)data, size);
    if (!v) return;
    /* Réglage proposé par le hub (advice::find_patch, Patch de serde). */
    st_patch pt;
    if (st_patch_from_json(v, &pt)) {
        ge_ds e = {0}, w = {0};
        (void)st_patch_check(&pt, &e);
        st_patch_describe(&w, &pt, "MP");
        sj_free(st_patch_to_json(&pt));
        ge_ds_free(&e);
        ge_ds_free(&w);
        st_patch_free(&pt);
    }
    const sj *f0 = sj_at(sj_get(v, "findings"), 0);
    const char *code = "x";
    size_t cn;
    (void)sj_as_str(sj_get(f0, "code"), &code, &cn);
    if (st_advice_find_patch(v, code, &pt)) st_patch_free(&pt);
    /* Changement de la page des réglages, appliqué à une petite configuration. */
    st_change ch;
    if (st_change_from_json(v, &ch)) {
        static const char cfg_text[] = "[station]\nname = \"x\" # n\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\n"
                                       "kind = \"serial\"\ndevice = \"/dev/ttyACM0\"\n[pipeline.station]\n"
                                       "ecef = [4200000.0, 170000.0, 4780000.0]\n[[pipeline.output]]\nkind = \"ntrip\"\n"
                                       "host = \"h\"\nmountpoint = \"M\"\npassword_env = \"PW\"\n[[pipeline]]\n"
                                       "id = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"h:1\"\n";
        st_config cur;
        st_te_doc doc;
        if (st_config_parse(cfg_text, sizeof cfg_text - 1, &cur)) {
            if (st_te_parse(cfg_text, sizeof cfg_text - 1, &doc) == 0) {
                st_applied ap;
                ge_ds e = {0}, t = {0};
                if (st_settings_apply(&doc, &ch, &cur, &ap, &e) == 0 && !st_te_display(&doc, &t)) abort();
                st_applied_free(&ap);
                ge_ds_free(&e);
                ge_ds_free(&t);
                st_te_doc_free(&doc);
            }
            st_config_free(&cur);
        }
        st_change_free(&ch);
    }
    ge_ds a = {0}, b = {0};
    sj_write(&a, v);
    sj_write_pretty(&b, v);
    /* écrit puis relu : les formes compacte et indentée se relisent en la même valeur (pas
     * forcément l'originale : la lecture des flottants de serde_json n'est pas exacte) */
    sj *w = sj_parse(a.s, a.len);
    sj *p = sj_parse(b.s, b.len);
    if (!w || !p || !sj_eq(w, p)) abort();
    ge_ds_free(&a);
    ge_ds_free(&b);
    sj_free(v);
    sj_free(w);
    sj_free(p);
}

/* Texte (UTF-8 valide, comme un &str) : masquage du diagnostic et des rapports. */
[[maybe_unused]] static void fz_texte(const uint8_t *data, size_t size)
{
    const char *s = (const char *)data;
    int64_t ms;
    int32_t off;
    (void)st_parse_rfc3339(s, size, &ms, &off);
    if (!ge_utf8_valid(s, size)) return;
    size_t n;
    char *a = st_redact_text(s, size, &n);
    if (a && !ge_utf8_valid(a, n)) abort();
    free(a);
    char *b = st_reports_scrub(s, size, &n);
    if (b && !ge_utf8_valid(b, n)) abort();
    free(b);
    char *c = st_reports_fingerprint("c", 1, s, size, &n);
    free(c);
    (void)st_redact_secret_name(s, size);
    int64_t boot;
    (void)st_lifecycle_boot_ms(s, size, &boot);
    (void)st_host_allowed(s, size, nullptr, 0);
    char *z = malloc(size + 1);
    if (z) {
        memcpy(z, s, size);
        z[size] = 0;
        (void)st_origin_allowed(z, z, z);
        free(z);
    }
    sj *v = sj_parse(s, size);
    if (v && !st_redact_json(v)) abort();
    sj_free(v);
}

/* Rapport de calcul de position collé (UTF-8 valide). */
[[maybe_unused]] static void fz_rapport(const uint8_t *data, size_t size)
{
    const char *s = (const char *)data;
    if (!ge_utf8_valid(s, size)) return;
    st_pr_parsed p;
    const char *err;
    if (st_pr_parse(s, size, &p, &err) == ST_PR_OK) {
        ge_ds d = {0};
        st_pr_json(&d, &p);
        ge_ds_free(&d);
        st_pr_free(&p);
    }
}

/* Trames RTCM reçues par la vue du ciel : morceaux de longueur tirée du premier octet. */
[[maybe_unused]] static void fz_sky(const uint8_t *data, size_t size)
{
    double decl[3] = {4201575.0, 189856.0, 4779066.0};
    st_sky s;
    st_sky_new(&s, size && (data[0] & 1) ? decl : nullptr);
    int64_t now = 1700000000000;
    size_t i = 0;
    while (i < size) {
        size_t l = (size_t)data[i] * 2 + 1;
        if (l > size - i) l = size - i;
        if (!st_sky_push(&s, data + i, l, now)) break;
        now += (int64_t)(data[i] % 7) * 500;
        i += l;
        const st_sat_view *v;
        size_t n;
        if (!st_sky_view(&s, now, &v, &n)) break;
        st_auto_view a;
        (void)st_sky_autonomous_view(&s, now, &a);
    }
    st_sky_free(&s);
}

/* Texte TOML (configuration). */
[[maybe_unused]] static void fz_toml(const uint8_t *data, size_t size)
{
    st_tv *v = st_toml_parse((const char *)data, size);
    if (v) (void)st_tv_all_i64(v);
    st_tv_free(v);
    st_config c;
    if (st_config_parse((const char *)data, size, &c)) {
        ge_ds d = {0};
        st_config_json(&d, &c);
        ge_ds_free(&d);
        st_config_free(&c);
    }
}

/* Trames UBX (VALSET, VALGET), sauvegarde JSON, doublure. */
[[maybe_unused]] static void fz_ubx(const uint8_t *data, size_t size)
{
    st_ubx_kv *v;
    size_t nv;
    ge_ds e = {0};
    if (st_ubx_valset_items(data, size, &v, &nv, &e) == 0) free(v);
    ge_ds_free(&e);
    if (st_ubx_find_valget_reply(data, size, &v, &nv) == ST_SEEN_VALUES) free(v);
    st_ubx_backup b;
    if (st_ubx_backup_load((const char *)data, size, "f", &b, &e) == 0) st_ubx_backup_free(&b);
    ge_ds_free(&e);
    st_ubx_sim s;
    memset(&s, 0, sizeof s);
    size_t rn;
    uint8_t *r = st_ubx_sim_handle(&s, data, size, &rn);
    free(r);
    r = st_ubx_sim_tick(&s, &rn);
    free(r);
    st_ubx_sim_free(&s);
}

/* Contrôle RINEX : gzip (en-tête, deflate, CRC, membres) et CRINEX, lus d'un vrai fichier. */
[[maybe_unused]] static void fz_records(const uint8_t *data, size_t size)
{
    static int dir = -1;
    if (dir < 0) {
        char p[128];
        snprintf(p, sizeof p, "/tmp/essai-0/station-fuzz-rec-%ld", (long)getpid());
        mkdir("/tmp/essai-0", 0700);
        mkdir(p, 0700);
        dir = open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir < 0) abort();
    }
    const char *noms[2] = {"f.gz", "f"};
    for (int k = 0; k < 2; k++) {
        int fd = openat(dir, noms[k], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) abort();
        if (size && write(fd, data, size) != (ssize_t)size) abort();
        close(fd);
        ge_ds t = {0}, e = {0};
        if (st_records_read_check_text(dir, noms[k], 1u << 16, 1u << 20, &t, &e) == ST_REC_OK) ge_ds_free(&t);
        ge_ds_free(&e);
        if (st_records_check_text(dir, noms[k], &t, &e) == ST_REC_OK) {
            ge_obs_report r = {0};
            if (st_rinex_controle("X_R_20263050200_01H_30S_MO.rnx", t.s, t.len, &r) == GC_OK) ge_obs_report_free(&r);
            ge_ds_free(&t);
        }
        ge_ds_free(&e);
    }
}

/* Document TOML sans perte (toml_edit) : lu, écrit, modifié (valeurs, tables, retraits) selon
 * le dernier octet, réécrit. */
[[maybe_unused]] static void fz_tedit(const uint8_t *data, size_t size)
{
    st_te_doc d;
    if (st_te_parse((const char *)data, size, &d) != 0) return;
    ge_ds a = {0};
    if (!st_te_display(&d, &a)) abort();
    ge_ds_free(&a);
    unsigned sel = size ? data[size - 1] : 0;
    st_te *t = d.root;
    st_te *p = st_te_get(t, "pipeline");
    if (p && p->kind == ST_TE_AOT && p->n) t = p->el[(sel >> 4) % p->n];
    st_te *st = st_te_get(t, "station");
    if (st_te_is_table_like(st) && (sel & 1)) t = st;
    const char *k = (sel & 2) ? "ecef" : "x y";
    switch ((sel >> 2) & 3) {
    case 0: {
        st_te *arr = st_te_arr();
        if (!arr || !st_te_push(arr, st_te_float(1.5)) || !st_te_push(arr, st_te_int(-3))) {
            st_te_free(arr);
            break;
        }
        st_te *old = st_te_get(t, k);
        if (old && st_te_is_value(old) && !st_te_set_decor(arr, &old->decor)) {
            st_te_free(arr);
            break;
        }
        (void)st_te_insert(t, k, arr);
        break;
    }
    case 1: (void)st_te_insert(t, k, st_te_str("a\\\"\n'b", 6)); break;
    case 2:
        if (t->kind == ST_TE_TAB) (void)st_te_insert(t, k, st_te_table());
        break;
    default: st_te_remove(t, k); break;
    }
    if (!st_te_display(&d, &a)) abort();
    ge_ds_free(&a);
    st_te_doc_free(&d);
}

/* Adresse : IDNA sur les octets, puis (UTF-8 valide) `Url::parse` et `hub::check_url`. */
[[maybe_unused]] static void fz_url(const uint8_t *data, size_t size)
{
    ge_ds a = {0};
    (void)st_idna_to_ascii(data, size, &a);
    ge_ds_free(&a);
    if (!ge_utf8_valid((const char *)data, size)) return;
    if (st_idna_map_normalize((const char *)data, size, &a)) ge_ds_free(&a);
    ge_ds_free(&a);
    st_url u;
    if (st_url_parse((const char *)data, size, &u) == ST_URL_OK) {
        ge_sv v;
        (void)st_url_host_str(&u, &v);
        (void)st_url_path(&u);
        st_url_free(&u);
    }
    bool tls;
    ge_ds n = {0}, e = {0};
    (void)st_hub_check_url((const char *)data, size, &tls, &n, &e);
    ge_ds_free(&n);
    ge_ds_free(&e);
}

/* Journal d'intention de correction relu d'un vrai fichier (enveloppe, empreinte, Intent). */
[[maybe_unused]] static void fz_intent(const uint8_t *data, size_t size)
{
    static char base[128];
    static char name[65];
    if (!base[0]) {
        snprintf(base, sizeof base, "/tmp/essai-0/station-b3-fuzz-intent-%ld", (long)getpid());
        mkdir("/tmp/essai-0", 0700);
        mkdir(base, 0700);
        char d[200];
        snprintf(d, sizeof d, "%s/correction-intents", base);
        mkdir(d, 0700);
        st_digest_hex("base", 4, name);
    }
    char p[300];
    snprintf(p, sizeof p, "%s/correction-intents/%s.json", base, name);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) abort();
    if (size && write(fd, data, size) != (ssize_t)size) abort();
    close(fd);
    st_ijournal j;
    ge_ds e = {0};
    if (st_ijournal_open(&j, base, "base", &e) == 0) st_ijournal_close(&j);
    ge_ds_free(&e);
}

/* Baux de stockage (RTKC_STORAGE_DATASETS, RTKC_STORAGE_LOCK_DIR) : premier octet pair,
 * liste quelconque sur un dossier de baux bâti une fois (porte, « archives », « database ») ;
 * impair, chemin quelconque (jusqu'au premier NUL) et liste fixe. Baux rendus après chaque essai. */
[[maybe_unused]] static void fz_lease(const uint8_t *data, size_t size)
{
    static char dir[64];
    if (!dir[0]) {
        snprintf(dir, sizeof dir, "/tmp/essai-0/fz-baux-%d", (int)getpid());
        if (mkdir(dir, 0700) != 0) abort();
        const char *ids[] = {"maintenance-gate", "archives", "database"};
        for (size_t k = 0; k < 3; k++) {
            char p[128];
            snprintf(p, sizeof p, "%s/%s.lock", dir, ids[k]);
            int fd = open(p, O_CREAT | O_WRONLY, 0600);
            if (fd < 0) abort();
            close(fd);
        }
    }
    if (!size) return;
    char *s = malloc(size);
    if (!s) return;
    memcpy(s, data + 1, size - 1);
    s[size - 1] = 0;
    ge_ds e = {0};
    int r = data[0] % 2 ? st_storage_leases_from(s, "archives", true, &e)
                        : st_storage_leases_from(dir, s, ge_utf8_valid(s, strlen(s)), &e);
    if (r < 0 && !e.len) abort();
    st_storage_leases_release();
    ge_ds_free(&e);
    free(s);
}

/* Programme unique : contenu de `legacy-edition` et texte du service systemd (octets
 * quelconques), relus aussi d'un vrai fichier par st_provenance. */
[[maybe_unused]] static void fz_prov(const uint8_t *data, size_t size)
{
    const char *s = (const char *)data;
    int f = st_prov_parse_file(s, size);
    if (f < -1 || f > 1) abort();
    bool u = st_prov_parse_unit(s, size);
    static char dir[64];
    if (!dir[0]) {
        snprintf(dir, sizeof dir, "/tmp/fz-prov-%d", (int)getpid());
        if (mkdir(dir, 0700) != 0) abort();
        char mt[96];
        snprintf(mt, sizeof mt, "%s/mode-transition", dir);
        if (mkdir(mt, 0700) != 0) abort();
    }
    char unit[96], le[128];
    snprintf(unit, sizeof unit, "%s/unite", dir);
    snprintf(le, sizeof le, "%s/mode-transition/legacy-edition", dir);
    int fd = open(unit, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    if (fd < 0) abort();
    if (size && write(fd, data, size) != (ssize_t)size) abort();
    close(fd);
    fd = open(le, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    if (fd < 0) abort();
    if (size && write(fd, data, size) != (ssize_t)size) abort();
    close(fd);
    bool m = false;
    st_prov_source src = st_provenance(dir, nullptr, unit, &m);
    /* Master dès qu'une trace le dit : fichier « master », sinon le service (même texte) ; un
     * fichier « station » ne compte que si le service ne dit rien. */
    if (size <= 64 * 1024) {
        bool attendu = f == 1 || u;
        st_prov_source s_att = f == 1 ? ST_PROV_FICHIER : u ? ST_PROV_SERVICE : f == 0 ? ST_PROV_FICHIER : ST_PROV_DEFAUT;
        if (m != attendu || src != s_att) abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
#if FZ_CIBLE == 13
    fz_prov(data, size);
#elif FZ_CIBLE == 12
    fz_lease(data, size);
#elif FZ_CIBLE == 0
    fz_json(data, size);
#elif FZ_CIBLE == 1
    fz_texte(data, size);
#elif FZ_CIBLE == 2
    fz_rapport(data, size);
#elif FZ_CIBLE == 3
    fz_sky(data, size);
#elif FZ_CIBLE == 4
    fz_toml(data, size);
#elif FZ_CIBLE == 5
    fz_ubx(data, size);
#elif FZ_CIBLE == 6
    fz_records(data, size);
#elif FZ_CIBLE == 7
    fz_tedit(data, size);
#elif FZ_CIBLE == 8
    fz_url(data, size);
#elif FZ_CIBLE == 9
    fz_intent(data, size);
#elif FZ_CIBLE == 10
    fz_keyrot(data, size);
#elif FZ_CIBLE == 11
    fz_rinex(data, size);
#endif
    return 0;
}
