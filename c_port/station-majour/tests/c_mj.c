/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C du point 5 de la tranche 2 (mises à jour). */
#define _POSIX_C_SOURCE 200809L
#include "mj_th.h"

#include <netdb.h>
#include <stdatomic.h>
#include <time.h>

#include <openssl/evp.h>

#include <event2/event.h>

#include "station/st_keyrot.h"
#include "station/st_rxjob.h"
#include "station/st_sd.h"
#include "station/st_update.h"
#include "station/st_settings.h"
#include "station/st_system.h"
#include "station/st_uiauth.h"

static int prec(const char *a, const char *b)
{
    st_semver x, y;
    if (!st_semver_parse(a, strlen(a), &x) || !st_semver_parse(b, strlen(b), &y)) return 9;
    return st_semver_cmp_precedence(&x, &y);
}

static void c_semver(void)
{
    /* Ordre de la spécification SemVer 2.0.0 (§ 11). */
    static const char *const O[] = {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta",
                                    "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0"};
    for (size_t i = 0; i + 1 < 8; i++) C_CHECK(prec(O[i], O[i + 1]) == -1 && prec(O[i + 1], O[i]) == 1, O[i]);
    C_CHECK(prec("1.0.0+a", "1.0.0+b") == 0, "métadonnées de construction ignorées");
    st_semver v;
    C_CHECK(!st_semver_parse("01.0.0", 6, &v) && !st_semver_parse("1.0.0-01", 8, &v), "zéros de tête");
    C_CHECK(st_semver_parse("1.0.0+01", 8, &v), "zéro de tête permis dans la construction");
}

/* Versions candidates telles que le paquet les annonce (« X.Y.Z-rc.N », station.mk) : la version
 * précédente, puis chaque candidate dans l'ordre des nombres (rc.9 avant rc.10 : SemVer compare
 * comme un nombre un identifiant fait de chiffres), puis la version définitive, puis la suivante. */
static void c_candidates(void)
{
    static const char *const O[] = {"0.9.9",       "1.0.0-rc.1",  "1.0.0-rc.2",  "1.0.0-rc.3", "1.0.0-rc.9",
                                    "1.0.0-rc.10", "1.0.0-rc.11", "1.0.0-rc.99", "1.0.0",      "1.0.1-rc.1",
                                    "1.0.1",       "1.1.0-rc.1",  "1.1.0"};
    const size_t n = sizeof O / sizeof O[0];
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < n; j++) {
            int attendu = i < j ? -1 : i > j;
            C_CHECK(prec(O[i], O[j]) == attendu, O[i]);
        }
    /* Pourquoi le point : sans lui, « rc10 » est un texte, classé avant « rc2 » ; et toute forme à
     * point se classe avant toute forme collée (« rc » est plus court que « rc1 »). Les deux
     * formes ne se mélangent donc pas : le paquet n'en écrit qu'une, « rc.N ». */
    C_CHECK(prec("1.0.0-rc10", "1.0.0-rc2") == -1 && prec("1.0.0-rc10", "1.0.0-rc9") == -1, "rc10 collé avant rc2");
    C_CHECK(prec("1.0.0-rc.2", "1.0.0-rc1") == -1 && prec("1.0.0-rc.10", "1.0.0-rc1") == -1, "rc.N avant rcN collé");
    C_CHECK(st_upd_version_name_ok("1.0.0-rc.1", 10) && st_upd_version_name_ok("1.0.0-rc.10", 11),
            "dossier de version d'une candidate");
}

/* Annonce de mise à jour signée par une clé jetable, tirée à chaque exécution (aucune clé d'essai
 * dans le dépôt) : `installee` est ce que le programme annonce, `annoncee` la version du manifeste.
 * Rend 1 (acceptée), 0 (refusée, texte dans err) ou -1 (essai impossible). */
static int annonce(EVP_PKEY *cle, const char *pub, const char *installee, const char *annoncee, ge_ds *err)
{
    static const char H[] = "0000000000000000000000000000000000000000000000000000000000000000";
    int r = -1;
    sj *m = sj_obj(), *rel = sj_obj(), *body = sj_obj();
    ge_ds canon = {0}, sig = {0};
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    uint8_t brut[64];
    size_t bl = sizeof brut;
    if (!m || !rel || !body || !c) goto fin;
    if (!sj_set(m, "version", sj_str(annoncee)) || !sj_set(m, "edition", sj_str("station")) ||
        !sj_set(m, "arch", sj_str("aarch64-musl")) || !sj_set(m, "size", sj_u64(4096)) ||
        !sj_set(m, "sha256", sj_str(H)))
        goto fin;
    st_update_canonical(&canon, m);
    if (EVP_DigestSignInit(c, nullptr, nullptr, nullptr, cle) != 1 ||
        EVP_DigestSign(c, brut, &bl, (const uint8_t *)canon.s, canon.len) != 1 || bl != 64)
        goto fin;
    ge_ds_cat(&sig, "ed25519:");
    st_b64_encode(&sig, brut, 64, false);
    if (!sj_set(rel, "version", sj_str(annoncee)) || !sj_set(rel, "edition", sj_str("station")) ||
        !sj_set(rel, "arch", sj_str("aarch64-musl")) || !sj_set(rel, "size", sj_u64(4096)) ||
        !sj_set(rel, "sha256", sj_str(H)) || !sj_set(rel, "signature", sj_strn(sig.s, sig.len)))
        goto fin;
    sj *mm = m;
    m = nullptr;
    if (!sj_set(rel, "manifest", mm)) goto fin;
    sj *rr = rel;
    rel = nullptr;
    if (!sj_set(body, "release", rr) || !sj_set(body, "update_id", sj_i64(7))) goto fin;
    r = st_upd_check_announce(body, pub, "station", "aarch64-musl", installee, err) ? 1 : 0;
fin:
    EVP_MD_CTX_free(c);
    ge_ds_free(&canon);
    ge_ds_free(&sig);
    sj_free(m);
    sj_free(rel);
    sj_free(body);
    return r;
}

/* Le chemin réel d'une mise à jour par manifeste : une candidate passe à la candidate suivante et
 * à la version définitive, jamais l'inverse ; rien ne change entre versions X.Y.Z. */
static void c_annonce_candidate(void)
{
    static const struct {
        const char *installee, *annoncee;
        bool acceptee;
    } CAS[] = {
        {"1.0.0-rc.1", "1.0.0", true},       {"1.0.0-rc.1", "1.0.0-rc.2", true},   {"1.0.0-rc.9", "1.0.0", true},
        {"0.9.9", "1.0.0-rc.1", true},       {"1.0.0-rc.2", "1.0.1-rc.1", true},   {"1.0.0", "1.0.1-rc.1", true},
        {"1.0.0-rc.9", "1.0.0-rc.10", true}, {"1.0.0-rc.2", "1.0.0-rc.10", true},  {"1.0.0-rc.10", "1.0.0", true},
        {"1.0.0-rc.1", "1.0.0-rc.1", false}, {"1.0.0-rc.2", "1.0.0-rc.1", false},  {"1.0.0", "1.0.0-rc.1", false},
        {"1.0.0", "1.0.0-rc.9", false},      {"1.0.1-rc.1", "1.0.0", false},       {"1.0.0-rc.10", "1.0.0-rc.9", false},
        {"1.0.0-rc.10", "1.0.0-rc.2", false}, {"1.0.0-rc.10", "1.0.0-rc.10", false},
        /* versions X.Y.Z : comme avant */
        {"1.0.0", "1.0.1", true},            {"1.0.0", "1.0.0", false},            {"1.0.1", "1.0.0", false},
        {"0.1.0", "1.0.0", true},
    };
    EVP_PKEY *cle = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
    uint8_t pk[32];
    size_t l = sizeof pk;
    ge_ds pub = {0};
    bool pret = cle && EVP_PKEY_get_raw_public_key(cle, pk, &l) == 1 && l == 32;
    C_CHECK(pret, "clé jetable Ed25519");
    if (pret) {
        ge_ds_cat(&pub, "ed25519:");
        st_b64_encode(&pub, pk, 32, false);
        for (size_t i = 0; i < sizeof CAS / sizeof CAS[0]; i++) {
            ge_ds e = {0};
            int r = annonce(cle, pub.s, CAS[i].installee, CAS[i].annoncee, &e);
            char quoi[96];
            snprintf(quoi, sizeof quoi, "%s -> %s", CAS[i].installee, CAS[i].annoncee);
            C_CHECK(r == (CAS[i].acceptee ? 1 : 0), quoi);
            if (r == 0)
                C_CHECK(e.s && strcmp(e.s, "version déjà installée ou antérieure") == 0, quoi);
            ge_ds_free(&e);
        }
        /* La signature compte bien : la même annonce avec une autre clé publique est refusée. */
        EVP_PKEY *autre = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
        ge_ds pub2 = {0}, e = {0};
        l = sizeof pk;
        bool pret2 = autre && EVP_PKEY_get_raw_public_key(autre, pk, &l) == 1 && l == 32;
        C_CHECK(pret2, "seconde clé jetable");
        if (pret2) {
            ge_ds_cat(&pub2, "ed25519:");
            st_b64_encode(&pub2, pk, 32, false);
            C_CHECK(annonce(cle, pub2.s, "1.0.0-rc.1", "1.0.0", &e) == 0 && e.s &&
                        strcmp(e.s, "signature du manifeste invalide") == 0,
                    "autre clé refusée");
        }
        ge_ds_free(&pub2);
        ge_ds_free(&e);
        EVP_PKEY_free(autre);
    }
    ge_ds_free(&pub);
    EVP_PKEY_free(cle);
}

static void c_permit(void)
{
    C_CHECK(st_write_permit_acquire() && !st_write_permit_acquire(), "porte exclusive");
    st_write_permit_release();
    C_CHECK(st_write_permit_acquire(), "porte rouverte");
    C_CHECK(!st_firmware_begin() && !st_firmware_writing(), "changement en attente : pas d'écriture de firmware");
    st_write_permit_release();
    C_CHECK(st_firmware_begin() && st_firmware_writing() && !st_firmware_begin(),
            "une écriture de firmware à la fois");
    C_CHECK(!st_write_permit_acquire(), "écriture de firmware : porte fermée");
    st_firmware_end();
    C_CHECK(st_write_permit_acquire(), "écriture finie : porte rouverte");
    st_write_permit_release();
}

static void fin_firmware(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    *(bool *)arg = true;
    st_firmware_end();
    bool again = st_firmware_begin();
    C_CHECK(!again, "sortie en attente : aucune autre écriture ne commence");
    if (again) st_firmware_end();
}

/* Toute sortie du programme attend la fin de l'écriture ; un arrêt l'emporte sur une relance. */
static void c_sortie_firmware(void)
{
    for (int k = 0; k < 4; k++) {
        struct event_base *b = event_base_new();
        bool fini = false;
        const struct timeval tv = {0, 300000};
        C_CHECK(b && st_firmware_begin() && event_base_once(b, -1, EV_TIMEOUT, fin_firmware, &fini, &tv) == 0,
                "écriture simulée");
        if (!b) return;
        if (k == 0) st_sd_exit(b, "/nonexistent", 76, "essai");
        if (k == 1) st_sd_exit_now(b, 77);
        if (k == 2) st_sd_exit(b, "/nonexistent", 75, "essai");
        if (k >= 2) st_sd_stop(b);
        if (k == 3) st_sd_exit(b, "/nonexistent", 76, "essai");
        event_base_dispatch(b);
        const int code[] = {76, 77, 0, 0};
        C_CHECK(fini, "sortie du programme après la fin de l'écriture seulement");
        C_CHECK(st_sd_exit_code() == code[k], "code de la sortie remise");
        C_CHECK(!st_firmware_writing() && !st_firmware_closed(), "garde rendue à la sortie");
        event_base_free(b);
    }
    st_log_clear();
}

/* `getaddrinfo` est remplacé pour ce programme : « muet » ne répond qu'au bout de MUET_S, tout autre
 * nom est inconnu ; aucune question ne sort. */
#define MUET_S 14
static atomic_bool fini;

int getaddrinfo(const char *restrict nom, const char *restrict service, const struct addrinfo *restrict h,
                struct addrinfo **restrict res)
{
    (void)service;
    *res = nullptr;
    if (strcmp(nom, "muet") != 0 || (h->ai_flags & AI_NUMERICHOST)) return EAI_NONAME;
    (void)nanosleep(&(struct timespec){MUET_S, 0}, nullptr);
    atomic_store(&fini, true);
    return EAI_AGAIN;
}

/* Tâche d'un récepteur désigné par son nom, faite avant la boucle : attente du nom bornée. */
static void c_nom_muet(void)
{
    ge_ds e = {0};
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int fd = st_rxj_open_link("tcp:muet:5015", 115200, &e);
    clock_gettime(CLOCK_MONOTONIC, &b);
    C_CHECK(fd < 0 && b.tv_sec - a.tv_sec <= MUET_S - 2 && e.s && strstr(e.s, "pas de réponse du serveur de noms"),
            "tâche du récepteur : 10 s au plus pour son nom");
    ge_ds_free(&e);
    e = (ge_ds){0};
    C_CHECK(st_rxj_open_link("tcp:inconnu:5015", 115200, &e) < 0 && e.s &&
                strstr(e.s, "failed to lookup address information: Name or service not known"),
            "tâche du récepteur : nom inconnu");
    ge_ds_free(&e);
    /* Le fil de la recherche finit seul. */
    for (int i = 0; i < 100 && !atomic_load(&fini); i++) (void)nanosleep(&(struct timespec){0, 100000000}, nullptr);
    (void)nanosleep(&(struct timespec){0, 200000000}, nullptr);
}

void run_c_specific(void)
{
    c_nom_muet();
    c_semver();
    c_candidates();
    c_annonce_candidate();
    c_permit();
    c_sortie_firmware();
}
