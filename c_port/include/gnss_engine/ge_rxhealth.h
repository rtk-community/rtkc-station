/*
 * État matériel publié par le récepteur (port de crates/gnss-engine/src/rxhealth.rs, lot 2d) :
 * bloc SBF ReceiverStatus (4014) et UBX-MON-RF.
 */
#ifndef GE_RXHEALTH_H
#define GE_RXHEALTH_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_common.h"

#define GE_SBF_RECEIVER_STATUS 4014
#define GE_UBX_MON 0x0A
#define GE_UBX_MON_RF 0x38

typedef enum { GE_ANT_OK = 0, GE_ANT_SHORT, GE_ANT_OPEN, GE_ANT_NO_CURRENT, GE_ANT_UNKNOWN } ge_antenna_state;

typedef struct {
    ge_antenna_state antenna;
    bool has_temperature, has_cpu_load, cpu_overload, has_jamming, has_uptime;
    double temperature_c;
    uint8_t cpu_load_pct, jamming;
    uint32_t uptime_s;
} ge_rx_health;

/* GC_OK (*out) ou GC_NONE. */
[[nodiscard]] int ge_rx_health_from_sbf(const uint8_t *b, size_t n, ge_rx_health *out);
[[nodiscard]] int ge_rx_health_from_ubx_mon_rf(const uint8_t *p, size_t n, ge_rx_health *out);
/* Encodeurs (essais, simulateur) : tampon alloué. */
[[nodiscard]] int ge_encode_sbf_receiver_status(uint8_t cpu, uint32_t rx_state, uint32_t rx_error, bool has_temp,
                                                double temperature_c, uint8_t **out, size_t *n);
/* blocs : (antStatus, antPower, jamming) par bande. */
[[nodiscard]] int ge_encode_ubx_mon_rf(const uint8_t (*blocks)[3], size_t nb, uint8_t **out, size_t *n);

#endif
