/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag.rs et diag/{kernel,network,host,receiver}.rs (lot A, tranche 2,
 * point 6) : diagnostic du récepteur (chaîne par chaîne), du réseau et du micro-ordinateur,
 * journaux (station, service, noyau), rapport texte pour le support. `diag/redact.rs` est porté
 * en tranche 1 (st_redact.h).
 *
 * Les fonctions pures sont exposées pour le banc de parité ; la tâche (`run`) tourne sur la
 * boucle libevent, ses lectures du système (commandes, essais réseau, /sys, /proc) dans un fil
 * à part. */
#ifndef ST_DIAG_H
#define ST_DIAG_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_json.h"
#include "station/st_state.h"

#define ST_DG_UNIT "rtkc-station"
#define ST_DG_BOOTS_FILE "diag-demarrages.json"

/* ---- Lignes et événements (diag.rs) ------------------------------------------------------ */
typedef struct {
    char *key, *title;
    const char *level; /* statique : ok, info, warning, critical, unknown */
    char *detail;
    bool has_since;
    int64_t since_ms;
    char *cause; /* nullable */
    char **check;
    size_t n_check;
    const char *source; /* statique, nullable */
} st_dg_check;

typedef struct {
    int64_t at_ms;
    const char *kind; /* statique */
    char *text;
} st_dg_event;

/* `Check::new(key, title)`. */
[[nodiscard]] bool st_dg_check_init(st_dg_check *c, const char *key, const char *title);
void st_dg_check_free(st_dg_check *c);
void st_dg_checks_free(st_dg_check *v, size_t n);
[[nodiscard]] bool st_dg_check_add(st_dg_check *c, const char *s);
void st_dg_set(char **dst, char *s); /* remplace (prend s) */
[[nodiscard]] sj *st_dg_check_json(const st_dg_check *c);
[[nodiscard]] sj *st_dg_checks_json(const st_dg_check *v, size_t n);
[[nodiscard]] sj *st_dg_event_json(const st_dg_event *e);

/* `dur(s)`, `utc(ms)` (vide hors domaine), `strip_ansi`, `line_level`, `journal_denied`. */
void st_dg_dur(ge_ds *d, int64_t s);
void st_dg_utc(ge_ds *d, int64_t ms);
void st_dg_strip_ansi(ge_ds *d, const char *s, size_t n);
const char *st_dg_line_level(const char *text, size_t n, bool has_prio, uint8_t prio);
bool st_dg_journal_denied(const char *s, size_t n);
int st_dg_rank(const char *l);

/* ---- kernel.rs --------------------------------------------------------------------------- */
typedef enum {
    ST_KC_NONE = -1,
    ST_KC_USB_DISCONNECT = 0,
    ST_KC_USB_NEW,
    ST_KC_USB_RESET,
    ST_KC_USB_ENUM_ERROR,
    ST_KC_USB_OVERCURRENT,
    ST_KC_UAS,
    ST_KC_DISK_IO,
    ST_KC_EXT4,
    ST_KC_READ_ONLY,
    ST_KC_MMC,
    ST_KC_UNDERVOLTAGE,
    ST_KC_VOLTAGE_OK,
    ST_KC_THERMAL,
    ST_KC_OOM,
    ST_KC_SERIAL,
    ST_KC_OTHER_ERROR,
} st_kcat;
const char *st_kcat_label(st_kcat c);
const char *st_kcat_level(st_kcat c);
const char *st_kcat_name(st_kcat c); /* serde snake_case */

typedef struct {
    bool has_at;
    int64_t at_ms;
    bool has_prio;
    uint8_t prio;
    char *text;
    size_t text_n;
} st_kline;
void st_klines_free(st_kline *v, size_t n);
[[nodiscard]] bool st_klines_clone(const st_kline *v, size_t n, st_kline **out);

st_kcat st_kclassify(const char *text, size_t n, bool has_prio, uint8_t prio);
[[nodiscard]] bool st_kparse_journal_json(const char *s, size_t n, st_kline **out, size_t *nout);
[[nodiscard]] bool st_kparse_dmesg(const char *s, size_t n, st_kline **out, size_t *nout);
/* `usb_port(text)` : tranche dans text (faux si aucun). */
bool st_kusb_port(const char *text, size_t n, const char **p, size_t *pn);

typedef struct {
    st_kcat cat;
    size_t count;
    bool has_last;
    int64_t last_ms;
    char *last;
    size_t last_n;
} st_kcat_summary;
void st_ksum_free(st_kcat_summary *v, size_t n);
[[nodiscard]] bool st_ksummarize(const st_kline *l, size_t n, st_kcat_summary **out, size_t *nout);
[[nodiscard]] sj *st_ksum_json(const st_kcat_summary *v, size_t n);
/* `relevant(lines, n)` : tableau JSON. */
[[nodiscard]] sj *st_krelevant(const st_kline *l, size_t nl, size_t n);

/* ---- network.rs -------------------------------------------------------------------------- */
typedef struct {
    char *name, *state;
    bool has_carrier, carrier;
    bool wireless;
    char **addresses;
    size_t n_addresses;
    bool has_speed;
    int64_t speed_mbps;
    bool has_wifi;
    double wifi_quality;
} st_dg_iface;
void st_dg_ifaces_free(st_dg_iface *v, size_t n);
/* `interfaces(sys)` : adresses par getifaddrs, /proc/net/wireless. */
[[nodiscard]] bool st_dg_interfaces(const char *sys, st_dg_iface **out, size_t *n);
bool st_dg_parse_wireless(const char *s, size_t n, const char *iface, double *q);
/* `default_route_v4` : interface et passerelle possédées. */
bool st_dg_route_v4(const char *s, size_t n, char **iface, char **gw);
bool st_dg_route_v6(const char *s, size_t n, char **iface);
[[nodiscard]] bool st_dg_nameservers(const char *s, size_t n, char ***out, size_t *nout);
/* `host_port(url)` : hôte possédé. */
bool st_dg_host_port(const char *url, char **host, uint16_t *port);

typedef struct {
    char *name, *host;
    uint16_t port;
    bool has_dns, has_tcp;
    uint64_t dns_ms, tcp_ms;
    char *dns_error, *tcp_error; /* nullable */
    int64_t at_ms;
} st_dg_probe;
void st_dg_probes_free(st_dg_probe *v, size_t n);
[[nodiscard]] bool st_dg_probe_clone(st_dg_probe *dst, const st_dg_probe *s);
/* `probe(name, host, port)` (bloquant, 5 s par étape au plus). cancel_fd (négatif : aucun) lisible :
 * rend la main aussitôt, le résultat ne vaut alors rien. */
[[nodiscard]] bool st_dg_probe_run(const char *name, const char *host, uint16_t port, int cancel_fd, st_dg_probe *p);
[[nodiscard]] sj *st_dg_probe_json(const st_dg_probe *p);
/* `clock()` : faux pour (None, None). */
bool st_dg_clock(bool *synced, int64_t *maxerror);
const char *st_dg_time_daemon(void);

typedef struct {
    char *chain, *name, *host;
    uint16_t port;
    const char *state;
    uint64_t sessions;
    bool has_bps;
    double bps;
    char *last_error; /* nullable */
} st_dg_outview;
void st_dg_outviews_free(st_dg_outview *v, size_t n);
[[nodiscard]] sj *st_dg_outview_json(const st_dg_outview *o);

typedef struct {
    const st_dg_iface *ifaces;
    size_t n_ifaces;
    const char *route4_iface, *route4_gw; /* nullptr : aucune */
    const char *route6;                   /* nullable */
    char *const *dns;
    size_t n_dns;
    const st_dg_probe *probes;
    size_t n_probes;
    bool has_internet, internet;
    const st_dg_outview *outputs;
    size_t n_outputs;
    bool has_synced, synced, has_maxerror;
    int64_t maxerror;
    const char *daemon;
} st_dg_facts;
[[nodiscard]] bool st_dg_net_checks(const st_dg_facts *f, st_dg_check **out, size_t *n);

/* ---- host.rs ----------------------------------------------------------------------------- */
typedef struct {
    char *port, *id, *name;
    const char *kind;
    bool has_speed;
    uint32_t speed_mbps;
    char **drivers;
    size_t n_drivers;
    char **disks;
    size_t n_disks;
    bool has_power;
    uint32_t max_power_ma;
} st_dg_usb;
void st_dg_usbs_free(st_dg_usb *v, size_t n);
[[nodiscard]] bool st_dg_usb_devices(const char *sys, st_dg_usb **out, size_t *n);
[[nodiscard]] sj *st_dg_usb_json(const st_dg_usb *u);

typedef struct {
    char *dev, *mount, *fstype, *source;
    bool rw_here, rw_super;
} st_dg_mount;
void st_dg_mounts_free(st_dg_mount *v, size_t n);
[[nodiscard]] bool st_dg_parse_mountinfo(const char *s, size_t n, st_dg_mount **out, size_t *nout);
/* `readonly_disks` : indices dans mounts (tableau alloué). */
[[nodiscard]] bool st_dg_readonly_disks(const st_dg_mount *m, size_t nm, char *const *data, size_t nd, size_t **out,
                                        size_t *nout);

typedef struct {
    const char *label; /* statique */
    char *path;
    bool relative;
    char *abs;
} st_dg_datapath;
void st_dg_datapaths_free(st_dg_datapath *v, size_t n);
const char *st_dg_fr_label(const char *l);
/* `data_paths(cfg, base)`, `storage_paths` (étiquette, chemin possédé). */
[[nodiscard]] bool st_dg_data_paths(const st_config *cfg, const char *base, st_dg_datapath **out, size_t *n);

/* `storage_checks(inv, mounts, usb, data, sys, kernel)` : lignes et disques (JSON). */
[[nodiscard]] bool st_dg_storage_checks(const sj *inv, const st_dg_mount *m, size_t nm, const st_dg_usb *u, size_t nu,
                                        const st_dg_datapath *d, size_t nd, const char *sys,
                                        const st_kcat_summary *k, size_t nk, st_dg_check **out, size_t *n,
                                        sj **disks);

typedef struct {
    bool has_throttled;
    uint32_t throttled;
    const char *flags[8];
    size_t n_flags;
    bool has_alarm, alarm;
    bool has_kuv;
    size_t kernel_undervoltage;
    bool has_klast;
    int64_t kernel_last_ms;
} st_dg_power;
[[nodiscard]] bool st_dg_power_check(const st_dg_power *p, bool is_pi, int64_t now, st_dg_check *c);
[[nodiscard]] sj *st_dg_power_json(const st_dg_power *p);

typedef struct {
    char *id;
    int64_t started_ms, last_seen_ms;
    char *end; /* nullable */
} st_dg_boot;
void st_dg_boots_free(st_dg_boot *v, size_t n);
const char *st_dg_boot_end(const char *tail, size_t n);
[[nodiscard]] bool st_dg_note_boot(st_dg_boot **v, size_t *n, const char *id, int64_t started, int64_t now, bool *fresh);
[[nodiscard]] bool st_dg_boots_check(const st_dg_boot *v, size_t n, bool has_up, uint64_t up, int64_t now,
                                     st_dg_check *c);
/* `serde_json::from_slice::<Vec<Boot>>` (faux : refusé) ; `to_vec_pretty`. */
[[nodiscard]] bool st_dg_boots_parse(const char *s, size_t n, st_dg_boot **v, size_t *nv);
[[nodiscard]] sj *st_dg_boot_json(const st_dg_boot *b);

/* ---- receiver.rs ------------------------------------------------------------------------- */
typedef struct st_dg_track st_dg_track;
[[nodiscard]] st_dg_track *st_dg_track_new(void);
void st_dg_track_free(st_dg_track *t);
[[nodiscard]] bool st_dg_track_observe(st_dg_track *t, const st_pipeline_status *p, int64_t now);
/* Même pas, avec l'horloge monotone (st_mono_ms, C seulement) : le silence de l'entrée et la
 * durée d'un trou de flux sont mesurés sur elle quand l'entrée donne l'instant monotone de sa
 * dernière trame ; un saut de l'heure murale n'est alors compté ni comme silence ni comme trou.
 * st_dg_track_observe = mono inconnue (INT64_MIN) : heure murale, comme le Rust. */
[[nodiscard]] bool st_dg_track_observe_mono(st_dg_track *t, const st_pipeline_status *p, int64_t now, int64_t mono);
/* `since(key, level, now)` : faux pour None. */
[[nodiscard]] bool st_dg_track_since(st_dg_track *t, const char *key, const char *level, int64_t now, int64_t *out,
                                     bool *some);
/* Événements gardés, du plus ancien au plus récent (empruntés). */
const st_dg_event *st_dg_track_events(const st_dg_track *t, size_t *n);
bool st_dg_track_receiving_since(const st_dg_track *t, int64_t *out);

/* `serial_device(label)` : tranche dans label. */
bool st_dg_serial_device(const char *label, const char **p, size_t *n);
char st_dg_msm_sys(uint16_t t);
char st_dg_eph_sys(uint16_t t);

typedef struct {
    char *port, *product;
    bool has_speed;
    uint32_t speed_mbps;
} st_dg_usblink;
/* `usb_link(device)` (racines /dev et /sys réelles). */
[[nodiscard]] bool st_dg_usb_link(const char *device, st_dg_usblink *out);
void st_dg_usblink_free(st_dg_usblink *u);

/* `evaluate(p, t, now, agents, usb, klines, host_clock_jumps)` : `agents` = tableau JSON des
 * diagnostics des agents. */
[[nodiscard]] bool st_dg_rx_evaluate(const st_pipeline_status *p, st_dg_track *t, int64_t now, const sj *agents,
                                     const st_dg_usblink *usb, const st_kline *kl, size_t nkl,
                                     const st_dg_event *jumps, size_t njumps, st_dg_check **out, size_t *n);

/* ---- diag.rs : rendu --------------------------------------------------------------------- */
/* `lines_text(v)`. */
void st_dg_lines_text(ge_ds *d, const sj *v);
/* `checks_text(out, title, checks)`. */
void st_dg_checks_text(ge_ds *d, const char *title, const sj *checks);
/* `targets(cfg)` : (nom, hôte, port). */
typedef struct {
    char *name, *host;
    uint16_t port;
} st_dg_target;
[[nodiscard]] bool st_dg_targets(const st_config *cfg, st_dg_target **out, size_t *n);
void st_dg_targets_free(st_dg_target *v, size_t n);

#endif
