/* Corrections SSR : messages RTCM 3 (1057–1068, 1240–1263, 1264, 1265–1270) et IGS SSR 4076.
 * Port de `ssr.rs` (décodage, encodage, encodage découpé). */
#ifndef GC_SSR_H
#define GC_SSR_H

#include "gc_common.h"

#define GC_IGS_SSR_MSG 4076u
/* IGS SSR v1.00, tableau 7 : IDF001 (extension réservée) et IDF003 (temps de semaine).
 * https://files.igs.org/pub/data/format/igs_ssr_v1.pdf#page=26 */
#define GC_IGS_SSR_VERSION_EXTENSION 7u
#define GC_IGS_SSR_MAX_EPOCH_S 604799u
/* Charge SSR la plus longue qu'un encodeur puisse produire avant toute vérification de
 * longueur de trame (63 satellites × 31 biais de phase : 8 043 octets). */
#define GC_SSR_MAX_LEN 8192u

/* `SsrKind`, dans l'ordre de déclaration Rust. */
typedef enum {
    GC_SSR_ORBIT = 0,
    GC_SSR_CLOCK,
    GC_SSR_CODE_BIAS,
    GC_SSR_ORBIT_CLOCK,
    GC_SSR_URA,
    GC_SSR_HIGH_RATE_CLOCK,
    GC_SSR_PHASE_BIAS,
    GC_SSR_VTEC
} gc_ssr_kind;

/* Nom serde (`snake_case`) : « orbit », « code_bias »… */
const char *gc_ssr_kind_name(gc_ssr_kind k);

/* `rtcm_ssr_kind` : *c reçoit GC_CONST_NONE pour le VTEC. GC_OK ou GC_NONE. */
[[nodiscard]] int gc_rtcm_ssr_kind(uint16_t msg_type, gc_constellation *c, gc_ssr_kind *k);
/* `rtcm_ssr_msg(c, kind)` (c = GC_CONST_NONE pour `None`). */
[[nodiscard]] int gc_rtcm_ssr_msg(gc_constellation c, gc_ssr_kind k, uint16_t *out);
/* `igs_ssr_kind(subtype)`. */
[[nodiscard]] int gc_igs_ssr_kind(uint8_t subtype, gc_constellation *c, gc_ssr_kind *k);
/* `igs_ssr_subtype(c, kind)`. */
[[nodiscard]] int gc_igs_ssr_subtype(gc_constellation c, gc_ssr_kind k, uint8_t *out);

/* Intervalles discrets DF391 (RTCM) et IDF004 (IGS SSR, v1.00, tableau 7). */
static inline unsigned gc_ssr_update_interval_seconds(uint8_t index)
{
    static const unsigned secondes[] = {1, 2, 5, 10, 15, 30, 60, 120, 240, 300, 600, 900, 1800, 3600, 7200, 10800};
    return secondes[index & 15u];
}

/* `update_interval_s(index)` (DF391). */
double gc_update_interval_s(uint8_t index);
/* `update_interval_index(secs)`. */
uint8_t gc_update_interval_index(double secs);
/* Instant de référence des corrections, en secondes après l'époque du message : la moitié de l'intervalle annoncé, ou
 * l'époque elle-même pour l'indice 0 (RTCM DF391, IGS SSR v1.00 IDF013). */
double gc_ssr_reference_offset_s(uint8_t index);
/* Numéro d'éphéméride des messages IGS SSR (v1.00, IDF012) : les 8 bits de poids faible de `issue`, sauf BeiDou, désignée par
 * son heure de référence `toe_s` (secondes de la semaine BeiDou) : toe/720 modulo 240. Rend le nombre de numéros : 1, ou 0
 * si toe n'est pas un multiple de 720 s, car ce numéro désignerait aussi une autre heure. */
[[nodiscard]] size_t gc_igs_iod(gc_constellation c, uint32_t issue, double toe_s, uint32_t out[3]);
/* `ssr_ura_m(raw)` (DF389). */
double gc_ssr_ura_m(uint8_t raw);
/* `ssr_ura_index(ura_m)`. */
uint8_t gc_ssr_ura_index(double ura_m);

/* Tables des indicateurs de signal RTCM et IGS SSR. GC_OK, GC_NONE, GC_ERR_ARG. */
[[nodiscard]] int gc_rtcm_signal(gc_constellation c, uint8_t indicator, gc_signal *out);
[[nodiscard]] int gc_rtcm_signal_indicator(gc_constellation c, gc_signal sig, uint8_t *out);
[[nodiscard]] int gc_igs_signal(gc_constellation c, uint8_t indicator, gc_signal *out);
[[nodiscard]] int gc_igs_signal_indicator(gc_constellation c, gc_signal sig, uint8_t *out);

/* `SsrFormat` : RTCM, ou IGS avec sa version. */
typedef struct {
    bool igs;
    uint8_t version;
} gc_ssr_format;

/* `SsrHeader` (`has_*` faux = `None`). */
typedef struct {
    gc_ssr_format format;
    gc_ssr_kind kind;
    gc_constellation constellation;
    uint32_t epoch_s;
    bool epoch_is_tod;
    uint8_t update_interval;
    bool multiple_message;
    bool has_regional_crs, regional_crs;
    uint8_t iod_ssr;
    uint16_t provider_id;
    uint8_t solution_id;
    bool has_dispersive_bias_consistency, dispersive_bias_consistency;
    bool has_mw_consistency, mw_consistency;
} gc_ssr_header;

/* `SsrHeader::update_interval_s()`. */
double gc_ssr_header_update_interval_s(const gc_ssr_header *h);

typedef struct {
    uint8_t prn;
    uint32_t iod;
    bool has_iod_extra;
    uint32_t iod_extra;
    double radial, along, cross, dot_radial, dot_along, dot_cross;
} gc_orbit_corr;

typedef struct {
    uint8_t prn;
    double c0, c1, c2;
} gc_clock_corr;

typedef struct {
    gc_orbit_corr orbit;
    gc_clock_corr clock;
} gc_orbit_clock;

typedef struct {
    uint8_t indicator;
    bool has_signal;
    gc_signal signal;
    double bias;
} gc_code_bias;

typedef struct {
    uint8_t prn;
    gc_code_bias *biases;
    size_t n_biases;
} gc_code_bias_entry;

typedef struct {
    uint8_t indicator;
    bool has_signal;
    gc_signal signal;
    bool integer_indicator;
    uint8_t wl_integer_indicator;
    uint8_t discontinuity_counter;
    double bias;
} gc_phase_bias;

typedef struct {
    uint8_t prn;
    double yaw_deg, yaw_rate_deg_s;
    gc_phase_bias *biases;
    size_t n_biases;
} gc_phase_bias_entry;

typedef struct {
    uint8_t prn;
    uint8_t ura_raw;
    double ura_m;
} gc_ura_entry;

typedef struct {
    uint8_t prn;
    double dclk;
} gc_high_rate_clock;

/* Une rangée de coefficients (`Vec<f64>`). */
typedef struct {
    double *v;
    size_t n;
} gc_f64_row;

/* `VtecLayer` : `cos[ni].v[mi]`, `sin[ni].v[mi]` (formes libres à l'encodage, un coefficient
 * absent vaut 0 comme en Rust). */
typedef struct {
    double height_km;
    uint8_t degree, order;
    gc_f64_row *cos;
    size_t n_cos;
    gc_f64_row *sin;
    size_t n_sin;
} gc_vtec_layer;

typedef struct {
    double quality_tecu;
    gc_vtec_layer *layers;
    size_t n_layers;
} gc_vtec;

/* `SsrBody` : `kind` choisit le tableau utilisé (`n` éléments) ; `vtec` pour GC_SSR_VTEC. */
typedef struct {
    gc_ssr_kind kind;
    size_t n;
    union {
        gc_orbit_corr *orbit;
        gc_clock_corr *clock;
        gc_orbit_clock *orbit_clock;
        gc_code_bias_entry *code_bias;
        gc_phase_bias_entry *phase_bias;
        gc_ura_entry *ura;
        gc_high_rate_clock *high_rate_clock;
    } v;
    gc_vtec vtec;
} gc_ssr_body;

typedef struct {
    gc_ssr_header header;
    gc_ssr_body body;
} gc_ssr_message;

/* `SsrBody::kind()`, `n_satellites()`, `prn_at(i)` (corps NULL : GC_SSR_VTEC, 0, GC_ERR_NULL). */
gc_ssr_kind gc_ssr_body_kind(const gc_ssr_body *b);
size_t gc_ssr_body_n_satellites(const gc_ssr_body *b);
[[nodiscard]] int gc_ssr_body_prn_at(const gc_ssr_body *b, size_t i, uint8_t *out);
/* `SsrBody::select(idx)` : copie profonde (à libérer par gc_ssr_body_free) ; GC_ERR_NOMEM. */
[[nodiscard]] int gc_ssr_body_select(const gc_ssr_body *b, const size_t *idx, size_t n_idx, gc_ssr_body *out);
/* Libère tout ce qu'un corps alloué par la bibliothèque (ou par malloc, rangée par rangée)
 * possède, puis le remet à zéro. */
void gc_ssr_body_free(gc_ssr_body *b);
void gc_ssr_message_free(gc_ssr_message *m);

/* `decode_ssr(payload)` : GC_OK (message alloué, à libérer par gc_ssr_message_free),
 * GC_NONE, GC_ERR_NOMEM, GC_ERR_NULL. */
[[nodiscard]] int gc_decode_ssr(const uint8_t *payload, size_t len, gc_ssr_message *out);

typedef enum {
    GC_SSR_ENC_UNSUPPORTED = 0,
    GC_SSR_ENC_HEADER,        /* field, value */
    GC_SSR_ENC_OUT_OF_RANGE,  /* prn, field, value */
    GC_SSR_ENC_TOO_MANY_SATS, /* n, max */
    GC_SSR_ENC_TOO_LONG       /* prn, len */
} gc_ssr_enc_err_kind;

/* `SsrEncodeError` (`field` : chaîne statique UTF-8). */
typedef struct {
    gc_ssr_enc_err_kind kind;
    const char *field;
    double value;
    uint8_t prn;
    size_t n, max, len;
} gc_ssr_encode_error;

/* `SsrEncodeError::satellite()`. */
[[nodiscard]] int gc_ssr_encode_error_satellite(const gc_ssr_encode_error *e, uint8_t *out);
/* `Display` (même texte que thiserror). Convention snprintf. */
size_t gc_ssr_encode_error_format(const gc_ssr_encode_error *e, char *out, size_t cap);

/* `encode_ssr_rtcm` / `encode_ssr_igs` : GC_OK, GC_ERR_DOMAIN (*err), GC_ERR_BUF (longueur
 * nécessaire dans *out_len ; une erreur du domaine l'emporte), GC_ERR_NULL. */
[[nodiscard]] int gc_encode_ssr_rtcm(const gc_ssr_message *m, uint8_t *out, size_t cap, size_t *out_len,
                       gc_ssr_encode_error *err);
[[nodiscard]] int gc_encode_ssr_igs(const gc_ssr_message *m, uint8_t *out, size_t cap, size_t *out_len,
                      gc_ssr_encode_error *err);

/* `SsrEncoded`. */
typedef struct {
    uint8_t **payloads;
    size_t *payload_lens;
    size_t n_payloads;
    gc_ssr_encode_error *skipped;
    size_t n_skipped;
    bool has_error;
    gc_ssr_encode_error error;
} gc_ssr_encoded;

/* `encode_ssr_rtcm_split` / `encode_ssr_igs_split` : GC_OK (résultat alloué dans *out, à
 * libérer par gc_ssr_encoded_free), GC_ERR_NOMEM, GC_ERR_NULL. */
[[nodiscard]] int gc_encode_ssr_rtcm_split(const gc_ssr_message *m, gc_ssr_encoded *out);
[[nodiscard]] int gc_encode_ssr_igs_split(const gc_ssr_message *m, gc_ssr_encoded *out);
void gc_ssr_encoded_free(gc_ssr_encoded *e);
/* `SsrEncoded::frames()` : trames bout à bout dans out[0..cap] ; GC_ERR_BUF sinon. */
[[nodiscard]] int gc_ssr_encoded_frames(const gc_ssr_encoded *e, uint8_t *out, size_t cap, size_t *out_len);
/* `SsrEncoded::problems()` : nombre, puis i-ième (erreur globale d'abord, puis écartés). */
size_t gc_ssr_encoded_n_problems(const gc_ssr_encoded *e);
const gc_ssr_encode_error *gc_ssr_encoded_problem(const gc_ssr_encoded *e, size_t i);

/* `IgsSsrHeader`. */
typedef struct {
    uint8_t version;
    uint8_t subtype;
    gc_constellation constellation;
    gc_ssr_kind kind;
    uint32_t epoch_s;
    uint8_t update_interval;
    bool multiple_message;
    bool has_regional_crs, regional_crs;
    uint8_t iod_ssr;
    uint16_t provider_id;
    uint8_t solution_id;
    bool has_dispersive_bias_consistency, dispersive_bias_consistency;
    bool has_mw_consistency, mw_consistency;
    bool has_n_satellites;
    uint8_t n_satellites;
} gc_igs_ssr_header;

/* `decode_igs_ssr_header`. */
[[nodiscard]] int gc_decode_igs_ssr_header(const uint8_t *payload, size_t len, gc_igs_ssr_header *out);

#endif
