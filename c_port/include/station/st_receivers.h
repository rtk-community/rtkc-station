/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/receivers.rs (lot A, tranche 2, moteur des chaînes) : profils de
 * récepteurs (u-blox ZED-X20P en base RTCM 3 et en sortie brute, débit des ports série u-blox,
 * Unicore UM980/UM982, Septentrio mosaic), rendu lisible (`render`) et récepteurs simulés qui
 * relisent les commandes (`sim_ublox`, `sim_unicore`, `sim_septentrio`). Rien n'est envoyé à un
 * récepteur. Erreurs : texte de l'`anyhow::Error` Rust. */
#ifndef ST_RECEIVERS_H
#define ST_RECEIVERS_H

#include <stddef.h>
#include <stdint.h>

#include "../../engine/src/ge_text.h"

typedef enum { ST_RX_UBLOX_X20P, ST_RX_UBLOX_RAW, ST_RX_UNICORE_UM980, ST_RX_SEPTENTRIO_MOSAIC } st_rx_model;
typedef enum { ST_RXP_UART1, ST_RXP_UART2, ST_RXP_USB, ST_RXP_USB2 } st_rx_port;

/* `ReceiverModel::parse`, `name`, `is_ublox` ; `RxPort::parse`. 0, ou -1 et err. */
int st_rx_model_parse(const char *s, st_rx_model *out, ge_ds *err);
const char *st_rx_model_name(st_rx_model m);
bool st_rx_model_is_ublox(st_rx_model m);
int st_rx_port_parse(const char *s, st_rx_port *out, ge_ds *err);

typedef struct {
    st_rx_port port;
    uint32_t rate_hz;
    uint8_t msm;
    uint32_t *systems; /* caractères */
    size_t n_systems;
    bool has_ecef;
    double ecef[3];
    uint32_t survey_s, position_every_s, ephemeris_every_s;
    bool persist;
} st_base_setup;

int st_base_setup_validate(const st_base_setup *s, ge_ds *err);
/* `messages()` : au plus 2 × n_systems + 2 couples (type, période). */
size_t st_base_setup_messages(const st_base_setup *s, uint16_t *t, uint32_t *every);

/* Trames (u-blox) ou lignes (Unicore, Septentrio) : chaînes d'octets possédées. */
typedef struct {
    ge_ds *v;
    size_t n;
} st_rx_list;
void st_rx_list_free(st_rx_list *l);

int st_rx_ublox_x20p(const st_base_setup *s, st_rx_list *out, ge_ds *err);
int st_rx_ublox_raw(const st_base_setup *s, st_rx_list *out, ge_ds *err);
int st_rx_ublox_uart_baud(st_rx_port port, uint32_t baud, bool persist, st_rx_list *out, ge_ds *err);
int st_rx_unicore_um980(const st_base_setup *s, st_rx_list *out, ge_ds *err);
int st_rx_septentrio_mosaic(const st_base_setup *s, st_rx_list *out, ge_ds *err);
int st_rx_render(st_rx_model m, const st_base_setup *s, ge_ds *out, ge_ds *err);

typedef struct {
    char key[24];
    double v;
    char s[16];
} st_rx_entry;
typedef struct {
    st_rx_entry ubx[8], sbf[16]; /* rangées comme BTreeMap (clé texte) */
    double rtcm_v[64];             /* rangées par type */
    uint16_t rtcm_t[64];
    size_t n_rtcm, n_ubx, n_sbf;
    char mode[8];
    bool has_ecef, has_llh, has_rate, saved, has_ubx_out, ubx_out, has_dynmodel;
    double ecef[3], llh[3], rate_hz;
    int64_t dynmodel;
} st_sim_state;

/* 0 et l'état, -1 et err ; -2 : le Rust panique sur cette entrée (VALSET dont la dernière clé
 * déborde de la charge : `p[i..i + 4]` hors bornes) — le C refuse proprement. */
int st_rx_sim_ublox(const st_rx_list *frames, st_rx_port port, st_sim_state *st, ge_ds *err);
int st_rx_sim_unicore(const st_rx_list *lines, st_sim_state *st, ge_ds *err);
int st_rx_sim_septentrio(const st_rx_list *lines, st_sim_state *st, ge_ds *err);

#endif
