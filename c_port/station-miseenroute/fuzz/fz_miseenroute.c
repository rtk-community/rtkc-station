/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer des points 4 et 5 de la tranche 2. FZ_CIBLE choisit l'entrée lue :
 *   0 sm_rxlogin : fichier `secrets/septentrio-login` ou réglage RTKBase (parse, ligne `login`),
 *                  réponse du récepteur à `login` (masquage)
 *   1 sm_rtkbase : `settings.conf` quelconque (lecture, liste des services, import avec options
 *                  tirées des premiers octets)
 *   2 sm_maint   : corps des routes /api/maintenance/… (MaintOpen, MaintToken), ouverture sur
 *                  une configuration fixe, jeton et code `X-Setup-Code` quelconques
 *   3 sm_os      : état et avancement du service système, sortie d'`apt-get -s`, noms de noyaux
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_maint.h"
#include "station/st_osupdate.h"
#include "station/st_rtkbase.h"
#include "station/st_rxlogin.h"
#include "station/st_serde.h"
#include "station/st_setup.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *t = (const char *)data;
    st_rxlogin l;
    ge_ds e = {0};
    if (st_rxlogin_parse(&l, t, size, &e)) {
        ge_ds a = {0}, why = {0};
        st_rxlogin_command_line(&l, &a);
        st_rxlogin_label(&l, &a);
        st_rxlogin_mask(&l, t, size, &a);
        (void)st_rxlogin_reply(&l, t, size, &why);
        ge_ds_free(&a);
        ge_ds_free(&why);
        st_rxlogin_free(&l);
    }
    ge_ds_free(&e);
    if (st_rxlogin_from_command_file(&l, t, size)) st_rxlogin_free(&l);
    return 0;
}
#endif

#if FZ_CIBLE == 1
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t f = size ? data[0] : 0;
    const char *t = size ? (const char *)data + 1 : "";
    size_t n = size ? size - 1 : 0;
    st_rtk_settings s;
    if (!st_rtk_parse_settings(&s, t, n)) return 0;
    st_rtk_enabled en;
    ge_ds e = {0};
    bool has_en = st_rtk_enabled_parse(&en, t, n < 64 ? n : 64, &e);
    ge_ds_free(&e);
    static const st_rtk_device dev[] = {{"main", "/dev/serial/by-id/x"}, {"usb_1", "/dev/ttyACM1"}};
    static const char *const ready[] = {"all"};
    st_rtk_options o = {.has_enabled = has_en && (f & 1),
                        .enabled = has_en ? en : (st_rtk_enabled){0},
                        .devices = dev,
                        .n_devices = (f & 2) ? 2 : 0,
                        .rtcm_ready = ready,
                        .n_rtcm_ready = (f & 4) ? 1 : 0,
                        .master = f & 8,
                        .receiver_cfg = (f & 16) ? t : nullptr,
                        .receiver_cfg_n = n};
    st_rtk_import imp;
    if (st_rtk_import_run(&s, &o, &imp, &e)) st_rtk_import_free(&imp);
    ge_ds_free(&e);
    st_rtk_settings_free(&s);
    return 0;
}
#endif

#if FZ_CIBLE == 3
/* sm_os : fichier `state` | lignes `progress` (séparés par le premier octet nul), sortie
 * d'`apt-get -s`, noms de noyaux (lignes). */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *t = (const char *)data;
    const char *z = memchr(t, 0, size);
    size_t sn = z ? (size_t)(z - t) : size;
    const char *pr = z ? z + 1 : "";
    size_t pn = z ? size - sn - 1 : 0;
    st_os_progress p;
    if (st_os_parse(t, sn, pr, pn, INT64_C(1700000000), &p)) {
        sj_free(st_os_progress_json(&p));
        st_os_progress_free(&p);
    }
    char **v;
    size_t n;
    bool ok = st_os_parse_simulation(t, size, &v, &n);
    const char *ks[8];
    size_t nk = 0;
    for (size_t i = 0; ok && i < 2 * n; i++)
        if (nk < 8) ks[nk++] = v[i];
    if (ok && n) (void)st_os_newer_kernel(v[0], ks, nk);
    for (size_t i = 0; ok && i < 2 * n; i++) free(v[i]);
    if (ok) free(v);
    return 0;
}
#endif

#if FZ_CIBLE == 2
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const sf_field OPEN[] = {{"pipeline", SF_STRING, false}, {"input", SF_OPT_USIZE, true}};
    static const sf_field TOKEN[] = {{"token", SF_STRING, false}};
    const char *t = (const char *)data;
    st_input in[2] = {{.kind = ST_IN_TCP, .address = (char *)"127.0.0.1:1"},
                      {.kind = ST_IN_SERIAL, .device = (char *)"/dev/x", .baud = 9600}};
    st_pipeline p = {.id = (char *)"base", .enabled = false, .inputs = in, .n_inputs = 2};
    st_config cfg = {.pipelines = &p, .n_pipelines = 1};
    st_maint *m = st_maint_new(nullptr);
    if (!m) return 0;
    sf_value v[2];
    ge_ds msg = {0}, err = {0};
    if (st_serde_struct(t, size, "MaintOpen", OPEN, 2, v, &msg) == 0) {
        sj *o = st_maint_open(m, &cfg, size & 1, size % 3, v[0].s, v[1].present && !v[1].is_null, (size_t)v[1].u,
                              &err);
        sj_free(o);
        st_serde_values_free(v, 2);
    }
    ge_ds_free(&msg);
    ge_ds_free(&err);
    if (st_serde_struct(t, size, "MaintToken", TOKEN, 1, v, &msg) == 0) {
        (void)st_maint_token_ok(m, v[0].s);
        const char *c, *s;
        for (int k = 0; k < 7; k++) (void)st_maint_setup_check(m, v[0].s, &c, &s);
        (void)st_maint_setup_allowed(m, size & 2, v[0].s);
        st_serde_values_free(v, 1);
    }
    ge_ds_free(&msg);
    uint64_t secs;
    (void)st_maint_extend(m, &secs);
    sj_free(st_maint_status(m));
    (void)st_maint_close(m, "essai", &err);
    ge_ds_free(&err);
    st_maint_free(m);
    return 0;
}
#endif
