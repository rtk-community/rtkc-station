/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer de l'appairage. FZ_CIBLE choisit l'entrée lue :
 *   0 sa_code       : empreinte d'AC, clé publique et aléas reçus (`code`, `parse_pub`)
 *   1 sa_signe      : requête signée reçue (en-têtes X-Pairing-Time et X-Pairing-Signature,
 *                     corps, clé) vérifiée par `verify_request`
 *   2 sa_hub        : réponse JSON du hub à l'appairage (`decision`, lecture de la liaison,
 *                     `paired_change`) et reçu `claimed` de l'inscription
 *   3 sa_invitation : fichier d'invitation (`Invitation`, empreinte canonique), texte d'erreur
 *                     passé à `explain`
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_appairage.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* Morceaux séparés par l'octet 0 (au plus n). */
[[maybe_unused]] static size_t pieces(const uint8_t *d, size_t n, const char **p, size_t *pn, size_t max)
{
    size_t k = 0, s = 0;
    for (size_t i = 0; i <= n && k < max; i++)
        if (i == n || d[i] == 0) {
            p[k] = (const char *)d + s;
            pn[k++] = i - s;
            s = i + 1;
        }
    return k;
}

#if FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *p[4] = {"", "", "", ""};
    size_t pn[4] = {0};
    pieces(data, size, p, pn, 4);
    char code[10];
    const char *e;
    (void)st_pair_code(p[0], pn[0], p[1], pn[1], p[2], pn[2], p[3], pn[3], code, &e);
    uint8_t k[32];
    (void)st_pair_parse_pub(p[0], pn[0], k);
    return 0;
}
#elif FZ_CIBLE == 1
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *p[5] = {"", "", "", "", ""};
    size_t pn[5] = {0};
    size_t k = pieces(data, size, p, pn, 5);
    int64_t now = 0;
    if (pn[4] >= 8) memcpy(&now, p[4], 8);
    (void)st_pair_verify((const uint8_t *)p[0], pn[0], "POST", "/api/v1/pairing/pr1.x/confirm", p[3], pn[3],
                         k > 1 ? p[1] : nullptr, pn[1], k > 2 ? p[2] : nullptr, pn[2], now);
    return 0;
}
#elif FZ_CIBLE == 2
static const char TOML[] = "[station]\nname = \"x\"\n\n[[pipeline]]\nid = \"a\"\nenabled = false\n\n"
                           "[[pipeline.input]]\nkind = \"file\"\npath = \"/dev/null\"\n\n[[pipeline.output]]\n"
                           "kind = \"ntrip\"\nhost = \"127.0.0.1\"\nport = 2101\nmountpoint = \"EXA\"\n\n"
                           "[[pipeline]]\nid = \"b\"\nenabled = false\n\n[[pipeline.input]]\nkind = \"file\"\n"
                           "path = \"/dev/null\"\n";
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    sj *v = sj_parse((const char *)data, size);
    if (!v) return 0;
    sj_free(st_pair_decision(v));
    char *state;
    sj *meta;
    bool has;
    st_pair_binding b;
    const char *e;
    if (st_pair_poll_reply(v, "ABCD-1234", "ca", "https://127.0.0.1:9443", &state, &meta, &has, &b, &e) == 0) {
        if (has) {
            st_config cfg;
            if (st_config_parse(TOML, sizeof TOML - 1, &cfg)) {
                char *ids[2] = {(char *)"a", (char *)"b"};
                st_hub_paired hp;
                if (st_pair_paired_change(&cfg, ST_MODE_SIMPLE, ids, 2, true, "x", &b, &hp) == 1) st_hub_paired_free(&hp);
                st_config_free(&cfg);
            }
        }
        free(state);
        sj_free(meta);
        st_pair_binding_free(&b);
    }
    st_invitation i = {(char *)"inv", (char *)"st", (char *)"a", (char *)"EXA", (char *)"https://h", (char *)"ca",
                       (char *)"s"};
    sj *bd;
    if (!st_enroll_claim_check(v, &i, &bd)) sj_free(bd);
    sj_free(v);
    return 0;
}
#elif FZ_CIBLE == 3
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    st_invitation i;
    if (st_invitation_parse((const char *)data, size, &i) == 0) {
        char h[65];
        (void)st_invitation_hash(&i, h);
        (void)st_enroll_identifier(i.id);
        st_invitation_free(&i);
    }
    char *s = malloc(size + 1);
    if (!s) return 0;
    memcpy(s, data, size);
    s[size] = 0;
    const char *code;
    ge_ds m = {0};
    bool r;
    st_pair_explain(s, &code, &m, &r);
    ge_ds_free(&m);
    free(s);
    return 0;
}
#endif
