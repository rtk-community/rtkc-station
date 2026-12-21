/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Chiffrement age v1 (https://c2sp.org/age) tel que le crate age 0.12 le fait pour la sauvegarde
 * de la Station (backup.rs) : destinataires X25519 en Bech32 (`age1…`), identités
 * `AGE-SECRET-KEY-1…`, en-tête avec la strophe « grease » aléatoire, MAC HMAC-SHA256, charge
 * en STREAM ChaCha20-Poly1305 par morceaux de 64 Kio. Primitives : OpenSSL (X25519, HKDF par
 * HMAC-SHA256, ChaCha20-Poly1305, RAND_bytes). Les clés privées sont effacées par
 * OPENSSL_cleanse. */
#ifndef ST_AGE_H
#define ST_AGE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "../../engine/src/ge_text.h"

/* Bech32 de BIP-173 sans limite de longueur (`Bech32Long` d'age-core) : HRP rendue en
 * minuscules, données en octets (bits restants ignorés). Faux : « invalid Bech32 encoding ». */
[[nodiscard]] bool st_bech32_decode(const char *s, size_t n, ge_ds *hrp, ge_ds *data);
/* Encodage (minuscules ; `upper` : tout en majuscules, comme `to_uppercase`). */
void st_bech32_encode(ge_ds *d, const char *hrp, const uint8_t *data, size_t n, bool upper);

/* `Recipient::from_str` : nullptr (pk rempli) ou le texte de l'erreur d'age. */
const char *st_age_recipient(const char *s, size_t n, uint8_t pk[32]);
/* `Identity::from_str`. */
const char *st_age_identity(const char *s, size_t n, uint8_t sk[32]);
/* Clé publique (`Recipient` affiché) d'une clé privée. */
[[nodiscard]] bool st_age_public(const uint8_t sk[32], uint8_t pk[32]);
/* `Identity::generate` : clé privée tirée (RAND_bytes). */
[[nodiscard]] bool st_age_generate(uint8_t sk[32]);

/* `Encryptor::with_recipients(…).wrap_output(out)` puis tout le texte clair et `finish` :
 * fichier age entier ajouté à `out`. Faux si un tirage ou une primitive échoue. */
[[nodiscard]] bool st_age_encrypt(const uint8_t (*pks)[32], size_t n_pk, const uint8_t *pt, size_t len, ge_ds *out);

/* Déchiffrement : 0 (texte clair ajouté à `pt`), sinon le genre d'erreur et son texte (age) dans
 * `err` : ST_AGE_E_HEADER (`Decryptor::new` : « Header is invalid », « Unknown age format… »),
 * ST_AGE_E_KEY (`decrypt` : « No matching keys found », « Header MAC is invalid »),
 * ST_AGE_E_STREAM (lecture du texte clair : « decryption error », « age file is truncated »…). */
enum { ST_AGE_OK = 0, ST_AGE_E_HEADER = 1, ST_AGE_E_KEY = 2, ST_AGE_E_STREAM = 3, ST_AGE_E_MEM = 4 };
[[nodiscard]] int st_age_decrypt(const uint8_t *in, size_t n, const uint8_t (*sks)[32], size_t n_sk, ge_ds *pt,
                                 ge_ds *err);

/* `IdentityFile::from_buffer(…).into_identities()` : 0 et les clés (tableau alloué, à effacer et
 * libérer par st_age_keys_free), sinon le texte de l'erreur (io::Error : « identity file contains
 * non-identity data on line N », « stream did not contain valid UTF-8 »). */
[[nodiscard]] bool st_age_identity_file(const char *text, size_t n, uint8_t (**sks)[32], size_t *n_sk, ge_ds *err);
void st_age_keys_free(uint8_t (*sks)[32], size_t n);

/* Base64 standard sans remplissage (encodage, et décodage canonique strict). */
void st_b64_nopad(ge_ds *d, const uint8_t *p, size_t n);
[[nodiscard]] bool st_b64_nopad_decode(const char *s, size_t n, ge_ds *out);

#endif
