/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer du point 5 de la tranche 2 (mises à jour). FZ_CIBLE choisit l'entrée lue :
 *   0 mj_announce : réponse du hub à `GET /api/v1/station/update` (annonce, manifeste, signature,
 *                   versions SemVer, dates de la fenêtre), contrôlée comme par `update::run`, puis
 *                   le binaire (les derniers octets) contre le manifeste
 *   1 mj_marker   : marqueurs `bin/pending.json` et `bin/rollback.json` (lecture bornée, sans
 *                   suivre de lien), archivage dans `bin/history/` et bascule A/B sur un dossier
 *                   temporaire, nom de version tiré des premiers octets ; puis les mêmes octets
 *                   lus comme relevés de cinq minutes (st_diffusion.h)
 *   2 mj_extract  : envoi de mise à jour manuelle (binaire ou archive `.tar.gz` : gzip de flate2,
 *                   TAR de tar 0.4.46), extrait pour les deux éditions avec des bornes réduites
 *   3 mj_version  : réponse d'un binaire à `--version` (UTF-8, préfixe d'édition, version) et
 *                   champ machine d'un en-tête ELF
 *   4 mj_fw_ident : réponse d'un Septentrio à `lif, Identification` (UTF-8 « lossy », lignes,
 *                   invite), puis sa forme JSON
 *   5 mj_fw_proc  : flux d'un récepteur Septentrio pendant `upgrade` (liaison simulée : morceaux
 *                   coupés après chaque octet 0xFE, fin de flux à la fin), avec et sans utilisateur,
 *                   version et produit attendus
 *   6 mj_fwu_pkg  : en-tête d'un paquet `.pkg` Unicore (produit), réponse à `VERSIONA` (modèle,
 *                   version, numéro de build), paquet XMODEM-1K
 *   7 mj_fwu_proc : flux d'un récepteur Unicore pendant `upgrade` (même liaison simulée que 5),
 *                   avec et sans build attendu
 *   8 mj_rx_order : ordre du hub `GET /api/v1/station/receiver-update` (receiver_job.rs) : contrôle
 *                   de l'ordre signé (`check_order`), identifiant, dates de la fenêtre
 *   9 mj_rx_job   : fichiers de la tâche récepteur relus au démarrage et par la boucle : `job.json`
 *                   (`Job`, serde from_value, puis réécrit et autorisé contre une configuration)
 *                   et `result-<id>.json` (`JobResult`, serde from_slice, puis réécrit)
 *  10 mj_rx_flash : envoi de firmware depuis la page (`POST /api/maintenance/firmware` :
 *                   nom du fichier, version attendue, corps) : `Maint::flash` sur une maintenance
 *                   ouverte (port série absent : la procédure s'arrête à l'ouverture du port), puis
 *                   la même requête par la route HTTP (jeton faux)
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "station/st_diffusion.h"
#include "station/st_firmware.h"
#include "station/st_firmware_unicore.h"
#include "station/st_keyrot.h"
#include "station/st_manualupd.h"
#include "station/st_update.h"
#include "station/st_rxjob.h"
#include "station/st_maint.h"
#include "station/st_api.h"
#include "station/st_vigie.h"
#include "station/st_shared.h"
#include <event2/event.h>
#include "../../station-miseenroute/src/sm_util.h"
#include "../src/mj_rxlink.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t cut = size > 16 ? size - 16 : size;
    sj *v = sj_parse((const char *)data, cut);
    if (!v) return 0;
    ge_ds e = {0};
    static const char KEY[] = "ed25519:11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
    (void)st_upd_check_announce(v, KEY, "station", "x86_64-gnu", "0.1.0", &e);
    ge_ds_free(&e);
    (void)st_upd_check_announce(v, "", "master", "aarch64-musl", "1.0.0-rc.1+b", &e);
    ge_ds_free(&e);
    const sj *rel = sj_get(v, "release"), *m = rel ? sj_get(rel, "manifest") : nullptr;
    (void)st_upd_check_binary(data + cut, size - cut, m, &e);
    ge_ds_free(&e);
    const char *s;
    size_t n;
    st_utc u;
    const sj *nb = sj_get(v, "not_before_utc");
    if (nb && sj_as_str(nb, &s, &n)) (void)st_chrono_parse_utc(s, n, &u);
    const sj *ver = m ? sj_get(m, "version") : nullptr;
    st_semver a, b;
    if (ver && sj_as_str(ver, &s, &n) && st_semver_parse(s, n, &a) && st_semver_parse("0.1.0-rc.1", 10, &b))
        (void)st_semver_cmp_precedence(&a, &b);
    ge_ds c = {0};
    st_update_canonical(&c, v);
    ge_ds_free(&c);
    sj_free(v);
    return 0;
}
#elif FZ_CIBLE == 1
/* Instantané de l'exécutable en cours : vide (le fuzzeur est gros). */
static int vide(void *ctx)
{
    (void)ctx;
    return open("/dev/null", O_RDONLY | O_CLOEXEC);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static char root[256];
    if (!root[0]) {
        const char *t = getenv("TMPDIR");
        snprintf(root, sizeof root, "%s/fz-majour-%ld", t && *t ? t : "/tmp", (long)getpid());
    }
    sm_rm_rf(root);
    char bin[300], p[340];
    snprintf(bin, sizeof bin, "%s/bin", root);
    if (sm_create_dir_all(bin) != 0) return 0;
    size_t vn = size ? data[0] % 12 : 0;
    if (vn + 1 > size) vn = size ? size - 1 : 0;
    const char *ver = size ? (const char *)data + 1 : "";
    const char *body = ver + vn;
    size_t bn = size > vn + 1 ? size - vn - 1 : 0;
    snprintf(p, sizeof p, "%s/pending.json", bin);
    if (sm_write_file(p, body, bn) != 0) return 0;
    snprintf(p, sizeof p, "%s/rollback.json", bin);
    if (sm_write_file(p, body, bn) != 0) return 0;
    sj *pd, *rb;
    st_upd_start_state(root, "00", &pd, &rb);
    ge_ds e = {0};
    if (rb) (void)st_upd_archive(root, "rollback", rb, &e);
    ge_ds_free(&e);
    snprintf(p, sizeof p, "%s/pending.json", bin);
    sj *pv = st_upd_read_json(p);
    if (pv) {
        unlink(p);
        (void)st_upd_apply(root, ver, vn, data, size, pv, vide, nullptr, &e);
        ge_ds_free(&e);
    }
    sj_free(pv);
    sj_free(pd);
    sj_free(rb);
    snprintf(p, sizeof p, "%s/" ST_HISTO_DIR, root);
    if (sm_create_dir_all(p) == 0) {
        snprintf(p, sizeof p, "%s/" ST_HISTO_DIR "/" ST_VIGIE_24H, root);
        if (sm_write_file(p, body, bn) == 0) {
            st_pipeline_status ps = {.id = "base"};
            st_diffusion *d = st_diffusion_new(root, root, &ps, 1, 1000000);
            (void)st_diffusion_comme_avant(d, &ps, 1, 0);
            (void)st_diffusion_sorties(d, root, &ps, 1);
            (void)st_diffusion_deja_muette(d);
            st_diffusion_free(d);
        }
    }
    sm_rm_rf(root);
    return 0;
}
#elif FZ_CIBLE == 2
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    for (int master = 0; master < 2; master++) {
        ge_ds bin = {0}, e = {0};
        (void)st_mu_extract(data, size, master, (size_t)1 << 20, (uint64_t)4 << 20, &bin, &e);
        ge_ds_free(&bin);
        ge_ds_free(&e);
    }
    return 0;
}
#elif FZ_CIBLE == 3
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    for (int master = 0; master < 2; master++) {
        ge_ds v = {0}, e = {0};
        (void)st_mu_version_text(data, size, master, &v, &e);
        ge_ds_free(&v);
        ge_ds_free(&e);
    }
    ge_ds u = {0};
    (void)st_mu_utf8_error(data, size, &u);
    ge_ds_free(&u);
    uint16_t m;
    (void)st_mu_elf_machine(data, size, &m);
    return 0;
}
#elif FZ_CIBLE == 4
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    ge_ds t = {0}, j = {0};
    mj_lossy(&t, data, size);
    st_fw_ident id;
    if (st_fw_ident_parse(t.s ? t.s : "", t.len, &id)) {
        st_fw_ident_json(&j, &id);
        st_fw_ident_free(&id);
    }
    ge_ds_free(&t);
    ge_ds_free(&j);
    return 0;
}
#elif FZ_CIBLE == 5
typedef struct {
    st_rxlink l;
    const uint8_t *p;
    size_t n, at;
} fz_link;

static int fz_read(st_rxlink *l, uint8_t *buf, size_t cap, int64_t deadline_ns, int *e)
{
    (void)deadline_ns;
    (void)e;
    fz_link *f = l->ctx;
    if (f->at >= f->n) return 0;
    size_t k = 0;
    while (f->at < f->n && k < cap) {
        uint8_t b = f->p[f->at++];
        buf[k++] = b;
        if (b == 0xFE) break;
    }
    return (int)k;
}

static int fz_write(st_rxlink *l, const void *p, size_t n, int *e)
{
    (void)l;
    (void)p;
    (void)n;
    (void)e;
    return 0;
}

static int fz_sleep(st_rxlink *l, uint64_t ms)
{
    (void)l;
    (void)ms;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const uint8_t B[] = {1, 2, 3, 4, 5};
    st_suf suf = {.name = (char *)"f.suf", .size = sizeof B, .bytes = (uint8_t *)B};
    st_rxlogin lg = {0};
    ge_ds e = {0};
    if (!st_rxlogin_new(&lg, "base", 4, "mot", 3, &e)) return 0;
    ge_ds_free(&e);
    for (int k = 0; k < 2; k++) {
        fz_link f = {.p = data, .n = size};
        f.l = (st_rxlink){.read = fz_read, .write = fz_write, .sleep = fz_sleep, .ctx = &f, .fd = -1, .cancel_fd = -1};
        st_fw_options o = st_fw_options_default();
        o.restart_ms = k ? 1 : 0;
        o.chunk = 2;
        if (k) {
            o.login = &lg;
            o.expect_version = "4.15.0";
            o.expect_product = "mosaic-X5";
        }
        st_fw_report r;
        ge_ds err = {0}, j = {0};
        if (st_fw_upgrade(&f.l, &suf, &o, &r, &err) == 0) {
            st_fw_report_json(&j, &r);
            st_fw_report_free(&r);
        }
        ge_ds_free(&err);
        ge_ds_free(&j);
    }
    st_rxlogin_free(&lg);
    return 0;
}
#elif FZ_CIBLE == 6
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *p = st_fwu_pkg_product(data, size);
    free(p);
    ge_ds t = {0};
    mj_lossy(&t, data, size);
    st_fwu_version v;
    if (st_fwu_version_parse(t.s ? t.s : "", t.len, &v)) {
        uint64_t b;
        (void)st_fwu_version_build(&v, &b);
        st_fwu_version_free(&v);
    }
    ge_ds_free(&t);
    size_t on;
    uint8_t *k = st_fwu_packet(size ? data[0] : 0, data, size > 1100 ? 1100 : size, &on);
    free(k);
    return 0;
}
#elif FZ_CIBLE == 7
typedef struct {
    st_rxlink l;
    const uint8_t *p;
    size_t n, at;
} fz_link;

/* Morceaux coupés après chaque octet 0xFE ; une lecture d'un octet (wait_byte) en rend un. */
static int fz_read(st_rxlink *l, uint8_t *buf, size_t cap, int64_t deadline_ns, int *e)
{
    (void)deadline_ns;
    (void)e;
    fz_link *f = l->ctx;
    size_t k = 0;
    while (f->at < f->n && k < cap) {
        uint8_t b = f->p[f->at++];
        buf[k++] = b;
        if (b == 0xFE) break;
    }
    return (int)k;
}

static int fz_write(st_rxlink *l, const void *p, size_t n, int *e)
{
    (void)l;
    (void)p;
    (void)n;
    (void)e;
    return 0;
}

static int fz_sleep(st_rxlink *l, uint64_t ms)
{
    (void)l;
    (void)ms;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static uint8_t B[0xC0 + 2100];
    B[0] = 0xA5, B[1] = 0xA4, B[2] = 0xA3, B[3] = 0xA2;
    memcpy(B + 0x9C, "UM980", 5);
    st_pkg pkg = {.name = (char *)"u.pkg", .size = sizeof B, .product = (char *)"UM980", .bytes = B};
    for (int k = 0; k < 2; k++) {
        fz_link f = {.p = data, .n = size};
        f.l = (st_rxlink){.read = fz_read, .write = fz_write, .sleep = fz_sleep, .ctx = &f, .fd = -1, .cancel_fd = -1};
        st_fwu_options o = st_fwu_options_default();
        o.restart_ms = 0;
        o.menu_ms = 200;
        o.has_build = k == 1;
        o.expect_build = 20739;
        st_fwu_report r;
        ge_ds err = {0}, j = {0};
        if (st_fwu_upgrade(&f.l, &pkg, &o, &r, &err) == 0) {
            st_fwu_report_json(&j, &r);
            st_fwu_report_free(&r);
        }
        ge_ds_free(&err);
        ge_ds_free(&j);
    }
    return 0;
}
#endif

#if FZ_CIBLE == 8
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    sj *v = sj_parse((const char *)data, size);
    if (!v) return 0;
    static const char KEY[] = "ed25519:11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
    st_rxj_order o;
    ge_ds e = {0};
    if (st_rxj_check_order(v, KEY, &o, &e)) st_rxj_order_free(&o);
    ge_ds_free(&e);
    if (st_rxj_check_order(v, "", &o, &e)) st_rxj_order_free(&o);
    ge_ds_free(&e);
    int64_t id;
    const sj *idv = v->kind == SJ_OBJ ? sj_get(v, "receiver_update_id") : nullptr;
    if (idv) (void)sj_as_i64(idv, &id);
    const char *s;
    size_t n;
    st_utc u;
    const sj *nb = v->kind == SJ_OBJ ? sj_get(v, "not_before_utc") : nullptr;
    if (nb && sj_as_str(nb, &s, &n)) (void)st_chrono_parse_utc(s, n, &u);
    sj_free(v);
    return 0;
}
#elif FZ_CIBLE == 9
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_rxj_result r;
    if (st_rxj_result_from_slice((const char *)data, size, &r)) {
        ge_ds t = {0};
        st_rxj_result_pretty(&t, &r);
        ge_ds_free(&t);
        st_rxj_result_free(&r);
    }
    sj *v = sj_parse((const char *)data, size);
    if (!v) return 0;
    st_rxj_job j;
    ge_ds e = {0};
    if (st_rxj_job_from_value(v, &j, &e)) {
        ge_ds t = {0};
        st_rxj_job_pretty(&t, &j);
        ge_ds_free(&t);
        static const char TOML[] = "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"serial\"\n"
                                   "device = \"/dev/ttyACM0\"\nbaud = 115200\n[[hub]]\nurl = \"http://127.0.0.1:9\"\n"
                                   "token_file = \"t\"\nreceiver_updates = true\nupdate_signing_key = "
                                   "\"ed25519:11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=\"\n";
        st_config cfg;
        if (st_config_parse(TOML, sizeof TOML - 1, &cfg)) {
            ge_ds a = {0};
            (void)st_rxj_authorize_restart(&j, &cfg, st_rxj_now(), &a);
            ge_ds_free(&a);
            char *p = st_rxj_managed_firmware(&j, "/var/lib/rtkc-station/receiver", &a);
            free(p);
            ge_ds_free(&a);
            st_config_free(&cfg);
        }
        st_rxj_job_free(&j);
    }
    ge_ds_free(&e);
    sj_free(v);
    return 0;
}
#endif

#if FZ_CIBLE == 10
static const char *fz_header(const void *ctx, const char *name)
{
    (void)ctx;
    return strcmp(name, "x-setup-code") == 0 ? "faux-jeton" : nullptr;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static struct event_base *base;
    static st_config cfg;
    static st_maint *m;
    static st_api *api;
    static bool init;
    if (!init) {
        init = true;
        static const char T[] = "[[pipeline]]\nid = \"base\"\nenabled = false\n[[pipeline.input]]\nkind = \"serial\"\n"
                                "device = \"/nonexistent/fz-tty\"\nbaud = 115200\n";
        base = event_base_new();
        if (!base || !st_config_parse(T, sizeof T - 1, &cfg)) return 0;
        m = st_maint_new(base);
        static st_shared *sh;
        sh = st_shared_new(&cfg, "/nonexistent", ST_EDITION_STATION, 1700000000000);
        api = sh ? st_api_new(nullptr, &cfg, "/nonexistent/station.toml", ST_EDITION_STATION, sh) : nullptr;
        ge_ds e = {0};
        sj *v = m ? st_maint_open(m, &cfg, false, 0, "base", false, 0, &e) : nullptr;
        sj_free(v);
        ge_ds_free(&e);
    }
    if (!m) return 0;
    /* « nom\nversion\ncorps » */
    const char *p = (const char *)data, *end = p + size;
    const char *a = memchr(p, '\n', size), *b = a ? memchr(a + 1, '\n', (size_t)(end - a - 1)) : nullptr;
    char *name = a ? strndup(p, (size_t)(a - p)) : strndup(p, size);
    char *ver = a && b ? strndup(a + 1, (size_t)(b - a - 1)) : nullptr;
    const uint8_t *body = b ? (const uint8_t *)b + 1 : (const uint8_t *)end;
    size_t bn = (size_t)((const uint8_t *)end - body);
    ge_ds e = {0};
    sj *r = st_maint_flash(m, "/nonexistent", name ? name : "", body, bn, ver, &e);
    if (r) {
        /* procédure dans un fil : attendre son rappel */
        for (int k = 0; k < 2000 && st_maint_busy(m); k++) event_base_loop(base, EVLOOP_ONCE);
    }
    sj_free(r);
    ge_ds_free(&e);
    if (api) {
        ge_ds q = {0};
        ge_ds_cat(&q, "confirm=true&name=");
        ge_ds_cat(&q, name ? name : "");
        st_req rq = {.method = "POST", .path = "/api/maintenance/firmware", .query = q.s, .body = (const char *)body,
                     .body_n = bn, .peer_ip = "127.0.0.1", .header = fz_header};
        st_resp out;
        st_api_handle(api, &rq, &out);
        st_resp_free(&out);
        ge_ds_free(&q);
    }
    free(name);
    free(ver);
    return 0;
}
#endif
