/*
 * Éphémérides radiodiffusées (port de crates/gnss-engine/src/eph.rs, partie calcul) : orbites
 * képlériennes (GPS, Galileo, BeiDou dont GEO, QZSS), GLONASS par Runge-Kutta 4, horloges,
 * variances URA/SISA, semaines, et magasin `NavStore`.
 *
 * Partie RTCM (lot 2b, engine/src/ge_eph_rtcm.c) : `from_rtcm`, `to_rtcm`, `to_rtcm_glonass` et
 * `near_week`, avec le codage des messages 1019, 1020, 1042, 1044, 1045 et 1046 de rtcm-rs 0.11.
 */
#ifndef GE_EPH_H
#define GE_EPH_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_sat.h"
#include "gnss_engine/ge_time.h"

#define GE_OMEGA_E_GPS 7.2921151467e-5
#define GE_OMEGA_E_BDS 7.292115e-5
#define GE_MU_GPS 3.986005e14
#define GE_MU_GAL 3.986004418e14
#define GE_MU_BDS 3.986004418e14
#define GE_MU_GLO 398600.4418e9
#define GE_RE_GLO 6378136.0
#define GE_J2_GLO 1.0826257e-3
#define GE_GLO_STEP 60.0
#define GE_GLO_MAX_SPAN (30.0 * 86400.0)
#define GE_RETENTION_FLUX_S (4.0 * 3600.0)

typedef enum {
    GE_SRC_GPS_LNAV = 0,
    GE_SRC_GAL_INAV,
    GE_SRC_GAL_FNAV,
    GE_SRC_BDS_D1D2,
    GE_SRC_QZSS_LNAV,
    GE_SRC_GLONASS
} ge_eph_source;

typedef struct {
    gc_sat sat;
    ge_eph_source source;
    uint32_t iode, iodc;
    ge_epoch toe, toc;
    double sqrt_a, e, i0, omega0, omega, m0, delta_n, omega_dot, idot;
    double cuc, cus, crc, crs, cic, cis;
    double af0, af1, af2;
    double tgd[2];
    uint8_t ura_index;
    uint32_t health;
    bool healthy;
    bool health_rinex; /* Santé Galileo déjà au format du fichier. */
} ge_kepler_eph;

typedef struct {
    gc_sat sat;
    int8_t channel;
    uint32_t iode;
    ge_epoch toe;
    double pos[3], vel[3], acc[3];
    double taun, gamn, dtaun;
    uint32_t age_days;
    bool healthy;
    uint16_t tk_slot; /* Trame RTCM 1020 : créneau de 30 s de la journée GLONASS + 1, 0 si absent. */
} ge_glo_eph;

/* `Ephemeris` : glonass faux → k, vrai → g. */
typedef struct {
    bool glonass;
    ge_kepler_eph k;
    ge_glo_eph g;
} ge_ephemeris;

typedef struct {
    double pos[3], vel[3];
    double clk, clk_drift, var;
    uint32_t iode;
} ge_sat_state;

double ge_ura_variance(uint8_t index);
double ge_sisa_variance(uint8_t index);
double ge_kepler_e(double m, double e);

/* KeplerEph::position : position ECEF et anomalie excentrique (ek facultatif). */
void ge_kepler_position(const ge_kepler_eph *k, ge_epoch t, double pos[3], double *ek);
double ge_kepler_clock(const ge_kepler_eph *k, ge_epoch t);
ge_sat_state ge_kepler_state(const ge_kepler_eph *k, ge_epoch t);

/* GloEph::integrate : vecteur d'état (position, vitesse) à t. Durée proportionnelle à |t − tb|
 * (pas de 60 s), comme en Rust. Écart voulu : au-delà de GE_GLO_MAX_SPAN (30 jours), les six
 * composantes valent NaN, sans intégrer (le Rust ne rend pas la main : un instant tiré d'une
 * mesure abîmée bloquait l'appelant). Un instant NaN ou infini (écart NaN) rend l'état à tb,
 * comme en Rust. */
void ge_glo_integrate(const ge_glo_eph *g, ge_epoch t, double x[6]);
double ge_glo_clock(const ge_glo_eph *g, ge_epoch t);
ge_sat_state ge_glo_state(const ge_glo_eph *g, ge_epoch t);

gc_sat ge_eph_sat(const ge_ephemeris *e);
ge_epoch ge_eph_toe(const ge_ephemeris *e);
uint32_t ge_eph_iode(const ge_ephemeris *e);
bool ge_eph_healthy(const ge_ephemeris *e);
ge_eph_source ge_eph_source_of(const ge_ephemeris *e);
double ge_eph_max_age(const ge_ephemeris *e);
ge_sat_state ge_eph_state(const ge_ephemeris *e, ge_epoch t);
double ge_eph_clock(const ge_ephemeris *e, ge_epoch t);
/* `PartialEq` dérivé (NaN différent de lui-même). */
bool ge_eph_eq(const ge_ephemeris *a, const ge_ephemeris *b);

/* eph::resolve_week(raw, bits, near) (bits < 63). */
int64_t ge_eph_resolve_week(int64_t raw, uint32_t bits, ge_epoch near);

/* ---- Partie RTCM ------------------------------------------------------------------------------ */
/* Longueur maximale d'une charge utile 1019/1020/1042/1046 produite ici (1042 : 511 bits). */
#define GE_EPH_RTCM_MAX_LEN 64

/* `near_week` : époque (semaine, secondes) ramenée à moins d'une demi-semaine de `near`. */
ge_epoch ge_eph_near_week(int64_t week, double sow, ge_epoch near);
/* `near_week_bdt` : la même chose en temps BeiDou (semaine BDT, secondes). */
ge_epoch ge_eph_near_week_bdt(int64_t week, double sow, ge_epoch near);
/* `from_rtcm` sur la charge utile d'une trame (numéro de message sur les 12 premiers bits) :
 * GC_OK et *out pour un message 1019, 1020, 1042, 1044, 1045 ou 1046 complet ; GC_NONE pour tout
 * autre message, une charge de moins de deux octets ou un message tronqué (rtcm-rs : `Corrupt`).
 * Les octets au-delà du dernier champ sont ignorés, comme en Rust. `now` lève les ambiguïtés
 * de semaine et de jour (source globale de secondes intercalaires). */
[[nodiscard]] int ge_eph_from_rtcm(const uint8_t *payload, size_t len, ge_epoch now, ge_ephemeris *out);
/* `to_rtcm` : charge utile 1019 (GPS), 1046 (Galileo I/NAV) ou 1042 (BeiDou), sans tramage ;
 * GC_NONE pour les autres systèmes. Tampon fourni (GE_EPH_RTCM_MAX_LEN suffit) : GC_ERR_BUF et
 * *out_len = longueur nécessaire s'il est trop petit. */
[[nodiscard]] int ge_eph_to_rtcm(const ge_kepler_eph *e, uint8_t *out, size_t cap, size_t *out_len);
/* `to_rtcm_glonass` : charge utile 1020 ; GC_NONE si rtcm-rs refuse (canal < −7, année N4
 * antérieure à 1992). */
[[nodiscard]] int ge_eph_to_rtcm_glonass(const ge_glo_eph *g, uint8_t *out, size_t cap, size_t *out_len);

/* ---- NavStore ------------------------------------------------------------------------------- */
typedef struct {
    gc_sat sat;
    ge_eph_source src;
    ge_ephemeris *list;
    size_t n, cap;
} ge_nav_list;

typedef struct {
    ge_nav_list *lists;
    size_t n_lists, cap_lists;
    bool gal_prefer_inav;
    double retention_s;
} ge_nav_store;

/* `NavStore::default()` (sans préférence I/NAV), `new()`, `unbounded()`. */
void ge_nav_store_default(ge_nav_store *s);
void ge_nav_store_new(ge_nav_store *s);
void ge_nav_store_unbounded(ge_nav_store *s);
void ge_nav_store_free(ge_nav_store *s);
/* `insert` : *added = vrai si l'éphéméride était nouvelle. GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_nav_store_insert(ge_nav_store *s, const ge_ephemeris *e, bool *added);
[[nodiscard]] int ge_nav_store_merge(ge_nav_store *s, const ge_nav_store *other);
size_t ge_nav_store_len(const ge_nav_store *s);
/* `sats()` : satellites triés, sans doublon ; rend le nombre écrit (au plus cap) et le nombre
 * total dans *total. */
size_t ge_nav_store_sats(const ge_nav_store *s, gc_sat *out, size_t cap, size_t *total);
/* `all(sat)` : k-ième éphéméride (sources préférées d'abord), nullptr au-delà. */
const ge_ephemeris *ge_nav_store_all(const ge_nav_store *s, gc_sat sat, size_t k);
const ge_ephemeris *ge_nav_store_select(const ge_nav_store *s, gc_sat sat, ge_epoch t);
const ge_ephemeris *ge_nav_store_select_iode(const ge_nav_store *s, gc_sat sat, uint32_t iode, ge_epoch t);
/* `glo_channel` : GC_OK (*out) ou GC_NONE. */
[[nodiscard]] int ge_nav_store_glo_channel(const ge_nav_store *s, gc_sat sat, int8_t *out);

#endif
