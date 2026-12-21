/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C de l'appairage : clé tirée au hasard, aller-retour signature et
 * vérification, refus d'une signature altérée, vecteur de pairing-protocol (« G704-5RRN »). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_appairage.h"
#include "station/st_provenance.h"
#include "station/st_uiauth.h"

void run_c_specific(void)
{
    for (int k = 0; k < 50; k++) {
        st_pair_key key;
        C_CHECK(st_pair_key_generate(&key), "aléa de la clé");
        ge_ds pub = {0}, msg = {0}, sig = {0};
        C_CHECK(st_pair_key_public(&key, &pub), "clé publique");
        C_CHECK(st_pair_sign(&key, "POST", "/api/v1/pairing/pr1.x/reveal", 1800000000, "{}", 2, &msg, &sig), "signature");
        uint8_t pk[32];
        C_CHECK(st_pair_parse_pub(pub.s, pub.len, pk), "clé relue");
        C_CHECK(st_pair_verify(pk, 32, "POST", "/api/v1/pairing/pr1.x/reveal", "{}", 2, "1800000000", 10, sig.s, sig.len,
                               1800000060) == nullptr,
                "vérification");
        C_CHECK(st_pair_verify(pk, 32, "POST", "/api/v1/pairing/pr1.x/reveal", "{ }", 3, "1800000000", 10, sig.s,
                               sig.len, 1800000000) != nullptr,
                "corps altéré refusé");
        st_pair_key_clear(&key);
        uint8_t zero[32] = {0};
        C_CHECK(memcmp(key.seed, zero, 32) == 0, "graine effacée");
        ge_ds_free(&pub);
        ge_ds_free(&msg);
        ge_ds_free(&sig);
    }
    /* Vecteur des essais de pairing-protocol (calcul indépendant en Python). */
    char fp[65];
    for (int i = 0; i < 64; i++) fp[i] = i % 2 ? 'b' : 'a';
    fp[64] = 0;
    uint8_t k42[32], n1[16];
    memset(k42, 42, 32);
    memset(n1, 1, 16);
    ge_ds key = {0}, nonce = {0};
    ge_ds_cat(&key, "ed25519:");
    st_b64_encode(&key, k42, 32, false);
    st_b64_encode(&nonce, n1, 16, false);
    char code[10];
    const char *e;
    C_CHECK(st_pair_code(fp, 64, key.s, key.len, nonce.s, nonce.len, nonce.s, nonce.len, code, &e) &&
                strcmp(code, "G704-5RRN") == 0,
            "code de référence");
    ge_ds_free(&key);
    ge_ds_free(&nonce);

    /* Nom d'un hub trouvé (annonce /.well-known/rtkc-hub) : celui qu'il annonce, sinon, pour le
     * programme unique, le nom du produit « RTKC Hub » (décision du 17/12/2026) ; jamais l'ancien nom
     * inventé par la Station. Les éditions gardent le texte exact du Rust (contre-épreuve plus bas). */
    st_prov_unique_set(true);
    struct {
        const char *ann, *attendu;
    } noms[] = {
        {"{\"service\":\"rtkc-hub\"}", "RTKC Hub"},
        {"{\"service\":\"rtkc-hub\",\"name\":null}", "RTKC Hub"},
        {"{\"service\":\"rtkc-hub\",\"name\":7}", "RTKC Hub"},
        {"[]", "RTKC Hub"},
        {"{\"name\":\"RTKC Hub\"}", "RTKC Hub"},
        {"{\"name\":\"Réseau Bocage — Alpes\"}", "Réseau Bocage — Alpes"},
        /* Contre-épreuve : un ancien hub qui s'annonce sous l'ancien nom le garde, tel quel. */
        {"{\"name\":\"Hub de RTK Community — Fin\"}", "Hub de RTK Community — Fin"},
        {"{\"name\":\"\"}", ""},
    };
    for (size_t i = 0; i < sizeof noms / sizeof noms[0]; i++) {
        sj *a = sj_parse(noms[i].ann, strlen(noms[i].ann));
        C_CHECK(a != nullptr, "annonce lue");
        char *n = st_pair_hub_name(a);
        C_CHECK(n && strcmp(n, noms[i].attendu) == 0, "nom du hub trouvé");
        free(n);
        sj_free(a);
    }
    char *sans = st_pair_hub_name(nullptr);
    C_CHECK(sans && strcmp(sans, "RTKC Hub") == 0 && !strstr(sans, "RTK Community"), "hub d'avant l'annonce : RTKC Hub");
    free(sans);
    /* Éditions (parité avec le Rust) : « Hub de RTK Community » quand l'annonce n'a pas de nom ; un nom annoncé
     * est gardé tel quel. */
    st_prov_unique_set(false);
    sans = st_pair_hub_name(nullptr);
    C_CHECK(sans && strcmp(sans, "Hub de RTK Community") == 0, "édition, hub d'avant l'annonce : texte du Rust");
    free(sans);
    sj *nomme = sj_parse("{\"name\":\"RTKC Hub\"}", strlen("{\"name\":\"RTKC Hub\"}"));
    char *nn = nomme ? st_pair_hub_name(nomme) : nullptr;
    C_CHECK(nn && strcmp(nn, "RTKC Hub") == 0, "édition, nom annoncé gardé");
    free(nn);
    sj_free(nomme);
    /* état par défaut (éditions) pour la suite des essais */
    /* 120 caractères au plus (ici 130 « é », 2 octets chacun). */
    ge_ds long_nom = {0};
    ge_ds_cat(&long_nom, "{\"name\":\"");
    for (int i = 0; i < 130; i++) ge_ds_cat(&long_nom, "é");
    ge_ds_cat(&long_nom, "\"}");
    sj *a = sj_parse(long_nom.s, long_nom.len);
    char *n = a ? st_pair_hub_name(a) : nullptr;
    C_CHECK(n && strlen(n) == 240, "nom tronqué à 120 caractères");
    free(n);
    sj_free(a);
    ge_ds_free(&long_nom);
}
