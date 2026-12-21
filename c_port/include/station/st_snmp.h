/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/snmp.rs (lot A, tranche 2) : agent SNMP v1/v2c en lecture seule.
 * `parse_oid`, `SnmpConfig::validate`, BER (`encode_value`, `decode_request`, `encode_request`,
 * `decode_response`), objets servis (`objects`) et réponse (`answer`). La boucle UDP (`serve` :
 * communauté comparée en temps constant, débit borné) est dans st_snmp_serve (libevent).
 *
 * Tampons d'octets : ge_ds (les octets nuls sont permis ; .len fait foi). */
#ifndef ST_SNMP_H
#define ST_SNMP_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_monitor.h"

#define ST_SNMP_DEFAULT_ROOT "1.3.6.1.4.1.8072.9999.9999.1"
#define ST_SNMP_MAX_RESPONSE 1400
#define ST_SNMP_MAX_BULK 60

#define ST_SNMP_GET 0xa0
#define ST_SNMP_GETNEXT 0xa1
#define ST_SNMP_RESPONSE 0xa2
#define ST_SNMP_SET 0xa3
#define ST_SNMP_GETBULK 0xa5

typedef struct {
    uint32_t *a; /* possédé */
    size_t n;
} st_oid;

typedef enum {
    ST_SV_INT,
    ST_SV_STR,
    ST_SV_NULL,
    ST_SV_OID,
    ST_SV_COUNTER32,
    ST_SV_GAUGE32,
    ST_SV_TIMETICKS,
    ST_SV_NO_SUCH_OBJECT,
    ST_SV_NO_SUCH_INSTANCE,
    ST_SV_END_OF_MIB_VIEW,
} st_snmp_kind;

typedef struct {
    st_snmp_kind kind;
    int64_t i;  /* INT */
    uint32_t u; /* COUNTER32, GAUGE32, TIMETICKS */
    uint8_t *s; /* STR (possédé) */
    size_t sn;
    st_oid oid; /* OID */
} st_snmp_value;

typedef struct {
    st_oid oid;
    st_snmp_value v;
} st_snmp_vb;

void st_oid_free(st_oid *o);
void st_snmp_value_free(st_snmp_value *v);
void st_snmp_vbs_free(st_snmp_vb *v, size_t n);
int st_oid_cmp(const uint32_t *a, size_t na, const uint32_t *b, size_t nb);

/* `parse_oid(s)` : vrai et l'OID, ou faux et err (texte `{:#}` de l'erreur anyhow). */
[[nodiscard]] bool st_snmp_parse_oid(const char *s, size_t n, st_oid *out, ge_ds *err);
/* `SnmpConfig::validate()` : vrai, ou faux et err (`{:#}`). */
[[nodiscard]] bool st_snmp_config_validate(const st_snmp_config *c, ge_ds *err);

/* `encode_value` (ajouté à out). */
void st_snmp_encode_value(ge_ds *out, const st_snmp_value *v);

typedef struct {
    int64_t version;
    uint8_t *community; /* possédé */
    size_t community_n;
    uint8_t pdu;
    int64_t request_id;
    int64_t a; /* erreur, ou non-repeaters (GETBULK) */
    int64_t b; /* indice d'erreur, ou max-repetitions (GETBULK) */
    st_oid *oids;
    size_t n_oids;
} st_snmp_request;

void st_snmp_request_free(st_snmp_request *r);
/* `decode_request(pkt)` : faux pour None (message mal formé, ou mémoire épuisée). */
[[nodiscard]] bool st_snmp_decode_request(const uint8_t *pkt, size_t n, st_snmp_request *out);
void st_snmp_encode_request(ge_ds *out, int64_t version, const uint8_t *community, size_t cn, uint8_t pdu, int64_t id,
                            int64_t a, int64_t b, const st_oid *oids, size_t n);
/* `decode_response(pkt)` : faux pour None ; liaisons possédées. */
[[nodiscard]] bool st_snmp_decode_response(const uint8_t *pkt, size_t n, int64_t *status, int64_t *index,
                                           st_snmp_vb **vbs, size_t *nvbs);

/* `objects(root, st, version, edition, uptime_ticks)` : host nullptr pour None ; liaisons
 * possédées, triées par OID. Faux si mémoire épuisée. */
[[nodiscard]] bool st_snmp_objects(const uint32_t *root, size_t nroot, const st_mon_host *host,
                                   const st_mon_pipe *pipes, size_t np, const st_mon_alerts *alerts,
                                   const char *version, const char *edition, uint32_t uptime_ticks, st_snmp_vb **out,
                                   size_t *nout);
/* `answer(req, objs)` : vrai et la réponse dans out, faux pour None. */
[[nodiscard]] bool st_snmp_answer(const st_snmp_request *req, const st_snmp_vb *objs, size_t n, ge_ds *out);
/* `same(a, b)` : comparaison en temps constant (longueurs publiques). */
bool st_snmp_same(const uint8_t *a, size_t na, const uint8_t *b, size_t nb);

#endif
