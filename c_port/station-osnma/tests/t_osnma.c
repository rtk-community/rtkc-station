/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Essais unitaires d'OSNMA en lecture seule (st_osnma.h). Trames fabriquées (osnma_trames.h). */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "osnma_trames.h"
#include "../../station/src/st_util.h"

static int g_ok, g_ko;
#define CHECK(c, msg) \
    do { \
        if (c) g_ok++; \
        else { \
            g_ko++; \
            fprintf(stderr, "ÉCHEC %s:%d : %s\n", __FILE__, __LINE__, msg); \
        } \
    } while (0)

static bool push_all(st_osnma_tap *t, const uint8_t *p, size_t n, size_t step, int64_t now)
{
    for (size_t i = 0; i < n; i += step)
        if (!st_osnma_tap_push(t, p + i, n - i < step ? n - i : step, now)) return false;
    return true;
}

static void essai_analyse(void)
{
    size_t n;
    uint8_t *b = ot_osnma(36, 3, 0.0025f, 0x5ull | 1ull << 35, 0x2ull, &n);
    st_osnma_view v = {0};
    CHECK(st_osnma_parse(b, n, &v), "bloc de 36 octets lu");
    CHECK(v.code == 3 && v.has_time_delta && fabsf(v.time_delta_s - 0.0025f) < 1e-9f, "code et écart");
    CHECK(v.has_auth && v.auth_mask == (0x5ull | 1ull << 35), "masque authentifié");
    CHECK(v.has_spoof && v.spoof_mask == 2, "masque refusé");
    free(b);
    const unsigned tailles[] = {16, 20, 28, 36};
    for (size_t k = 0; k < 4; k++) {
        b = ot_osnma(tailles[k], 1, 1.5f, 7, 8, &n);
        st_osnma_view w = {0};
        CHECK(st_osnma_parse(b, n, &w), "bloc de taille valide");
        CHECK(w.has_time_delta == (tailles[k] >= 20), "écart présent selon la taille");
        CHECK(w.has_auth == (tailles[k] >= 28) && w.has_spoof == (tailles[k] >= 36), "masques présents selon la taille");
        free(b);
    }
    /* écart « absent » (valeur de non-usage) et non fini */
    b = ot_osnma(20, 3, -2.0e10f, 0, 0, &n);
    st_osnma_view w = {0};
    CHECK(st_osnma_parse(b, n, &w) && !w.has_time_delta, "écart -2e10 = absent");
    free(b);
    b = ot_osnma(20, 3, INFINITY, 0, 0, &n);
    CHECK(st_osnma_parse(b, n, &w) && !w.has_time_delta, "écart infini = absent");
    free(b);
    /* mauvais numéro, bloc trop court, pointeurs nuls */
    b = ot_autre(4027, 20, &n);
    CHECK(!st_osnma_parse(b, n, &w), "autre numéro de bloc refusé");
    free(b);
    b = ot_osnma(16, 3, 0, 0, 0, &n);
    CHECK(!st_osnma_parse(b, 15, &w), "bloc tronqué refusé");
    b[6] = 8;
    b[7] = 0;
    CHECK(!st_osnma_parse(b, n, &w), "longueur annoncée trop courte refusée");
    b[6] = 200;
    CHECK(!st_osnma_parse(b, n, &w), "longueur annoncée plus grande que le tampon refusée");
    free(b);
    CHECK(!st_osnma_parse(nullptr, 40, &w) && !st_osnma_parse((const uint8_t *)"x", 1, nullptr), "pointeurs nuls");
}

static void essai_noms(void)
{
    st_osnma_view v = {0};
    CHECK(!strcmp(st_osnma_state_name(&v, 1000), "non_disponible"), "jamais vu = non_disponible");
    v.seen = true;
    v.last_ms = 1000;
    const char *noms[] = {"desactive", "initialisation", "attente_heure", "en_service", "echec", "inconnu", "inconnu", "inconnu"};
    for (unsigned c = 0; c < 8; c++) {
        v.code = (uint8_t)c;
        CHECK(!strcmp(st_osnma_state_name(&v, 1000), noms[c]), noms[c]);
    }
    v.code = 3;
    CHECK(!strcmp(st_osnma_state_name(&v, 1000 + ST_OSNMA_STALE_MS), "en_service"), "limite de péremption incluse");
    CHECK(!strcmp(st_osnma_state_name(&v, 1001 + ST_OSNMA_STALE_MS), "perime"), "bloc trop vieux = perime");
}

static void essai_flux(void)
{
    /* Récepteur sans OSNMA : UBX valides, autre bloc SBF, octets quelconques. */
    st_osnma_tap t = {0};
    uint8_t ubx[128], pl[92] = {1, 2, 3};
    size_t k = ot_ubx(0x01, 0x07, pl, sizeof pl, ubx);
    CHECK(push_all(&t, ubx, k, 7, 1000), "UBX avalé");
    size_t n;
    uint8_t *o = ot_autre(4007, 52, &n);
    CHECK(push_all(&t, o, n, 5, 1000), "autre bloc SBF avalé");
    free(o);
    CHECK(!t.v.seen, "récepteur sans OSNMA : jamais vu, sans erreur");
    /* flux mêlé, octet par octet : parasite, UBX, bloc OSNMA, bloc d'un autre numéro */
    uint8_t *a = ot_osnma(36, 2, 0.5f, 3, 0, &n);
    uint8_t flux[512];
    size_t m = 0;
    memset(flux, 0x24, 3); /* « $$$ » parasites */
    m += 3;
    memcpy(flux + m, ubx, k);
    m += k;
    memcpy(flux + m, a, n);
    m += n;
    CHECK(push_all(&t, flux, m, 1, 5000), "flux mêlé octet par octet");
    CHECK(t.v.seen && t.v.code == 2 && t.v.blocks == 1 && t.v.last_ms == 5000 && t.v.code_since_ms == 5000, "bloc lu au milieu du flux");
    /* même code plus tard : depuis quand ne bouge pas ; code différent : il bouge */
    CHECK(push_all(&t, a, n, 36, 9000) && t.v.code_since_ms == 5000 && t.v.last_ms == 9000 && t.v.blocks == 2, "même code : code_since_ms inchangé");
    uint8_t *c3 = ot_osnma(36, 3, 0.5f, 3, 0, &n);
    CHECK(push_all(&t, c3, n, 1000, 12000) && t.v.code == 3 && t.v.code_since_ms == 12000, "code changé : nouvelle date");
    /* CRC faux : ignoré, aucune lecture */
    c3[10] ^= 0xFF;
    uint64_t av = t.v.blocks;
    CHECK(push_all(&t, c3, n, n, 13000) && t.v.blocks == av && t.v.last_ms == 12000, "CRC faux ignoré");
    free(c3);
    free(a);
    st_osnma_tap_free(&t);
    CHECK(!t.v.seen && !t.d.buf.cap, "libération : tout remis à zéro");
    CHECK(!st_osnma_tap_push(nullptr, flux, 4, 0) && !st_osnma_tap_push(&t, nullptr, 4, 0), "arguments nuls refusés");
    CHECK(st_osnma_tap_push(&t, nullptr, 0, 0), "rien à lire : accepté");
    st_osnma_tap_free(&t);
    st_osnma_tap_free(nullptr);
}

static void essai_alerte(void)
{
    st_osnma_settings s;
    st_osnma_settings_default(&s);
    CHECK(!s.actif && !s.alerte && s.delai_s == ST_OSNMA_DELAY_DEFAULT_S, "défauts : tout éteint");
    st_osnma_view v = {.seen = true, .code = 4, .has_spoof = true, .last_ms = 1000, .code_since_ms = 1000};
    st_osnma_alert a = st_osnma_alert_of(&v, &s, 1000);
    CHECK(!a.active, "alerte éteinte par défaut, même en échec");
    s.alerte = true;
    a = st_osnma_alert_of(&v, &s, 1000);
    CHECK(a.active && !strcmp(a.reason, "echec"), "échec = alerte");
    v.code = 3;
    v.spoof_mask = 1ull << 4;
    a = st_osnma_alert_of(&v, &s, 1000);
    CHECK(a.active && !strcmp(a.reason, "usurpation"), "satellite refusé = alerte usurpation");
    v.spoof_mask = 0;
    a = st_osnma_alert_of(&v, &s, 1000);
    CHECK(!a.active, "en service sans refus : pas d'alerte");
    v.code = 1;
    v.code_since_ms = 1000;
    s.delai_s = 60;
    v.last_ms = 1000 + 59000;
    a = st_osnma_alert_of(&v, &s, 1000 + 59000);
    CHECK(!a.active, "initialisation depuis moins du délai : pas d'alerte");
    v.last_ms = 1000 + 60000;
    a = st_osnma_alert_of(&v, &s, 1000 + 60000);
    CHECK(a.active && !strcmp(a.reason, "non_authentifie"), "initialisation au-delà du délai : alerte");
    v.code = 0;
    a = st_osnma_alert_of(&v, &s, 1000 + 60000);
    CHECK(!a.active, "OSNMA coupé dans le récepteur : pas d'alerte");
    v.code = 4;
    a = st_osnma_alert_of(&v, &s, 1000 + 60000 + ST_OSNMA_STALE_MS + 1);
    CHECK(!a.active, "bloc périmé : pas d'alerte (plus d'information)");
    st_osnma_view rien = {0};
    a = st_osnma_alert_of(&rien, &s, 99999999);
    CHECK(!a.active && !a.reason, "récepteur sans OSNMA : jamais d'alerte");
}

static char *texte(sj *j)
{
    ge_ds d = {0};
    sj_write(&d, j);
    sj_free(j);
    return st_ds_take(&d);
}

static void essai_json(void)
{
    st_osnma_settings s;
    st_osnma_settings_default(&s);
    s.alerte = true;
    st_osnma_view rien = {0};
    char *t = texte(st_osnma_view_json(&rien, &s, 5000));
    CHECK(t && !strcmp(t, "{\"age_s\":null,\"alert\":{\"active\":false,\"reason\":null},\"authenticated_sats\":null,"
                          "\"code\":null,\"since_s\":null,\"spoofed_sats\":null,\"state\":\"non_disponible\",\"time_delta_s\":null}"),
          "JSON d'un récepteur sans OSNMA");
    free(t);
    st_osnma_view v = {.seen = true, .code = 3, .has_auth = true, .auth_mask = 0x5 | 1ull << 35, .has_spoof = true, .spoof_mask = 0x8,
                       .has_time_delta = true, .time_delta_s = 0.5f, .last_ms = 4000, .code_since_ms = 1000};
    t = texte(st_osnma_view_json(&v, &s, 5000));
    CHECK(t && !strcmp(t, "{\"age_s\":1.0,\"alert\":{\"active\":true,\"reason\":\"usurpation\"},"
                          "\"authenticated_sats\":[\"E01\",\"E03\",\"E36\"],\"code\":3,\"since_s\":4.0,"
                          "\"spoofed_sats\":[\"E04\"],\"state\":\"en_service\",\"time_delta_s\":0.5}"),
          "JSON d'un état en service avec un satellite refusé");
    free(t);
}

static void essai_reglages(void)
{
    st_osnma_settings s;
    st_osnma_settings_default(&s);
    ge_ds e = {0};
    sj *p = sj_parse("{\"actif\":true,\"delai_s\":120}", 28);
    CHECK(p && st_osnma_settings_patch(&s, p, &e) && s.actif && !s.alerte && s.delai_s == 120, "réglage partiel");
    sj_free(p);
    const char *mauvais[] = {"{\"inconnu\":1}", "{\"actif\":1}", "{\"delai_s\":29}", "{\"delai_s\":86401}", "{\"delai_s\":\"x\"}",
                             "{\"delai_s\":-5}", "{\"delai_s\":1.5}", "[]", "{\"alerte\":null}", "{\"bloquer\":\"oui\"}", "{\"bloquer\":0}"};
    for (size_t i = 0; i < sizeof mauvais / sizeof *mauvais; i++) {
        st_osnma_settings avant = s;
        ge_ds er = {0};
        p = sj_parse(mauvais[i], strlen(mauvais[i]));
        CHECK(p && !st_osnma_settings_patch(&s, p, &er) && er.s && avant.actif == s.actif && avant.alerte == s.alerte && avant.delai_s == s.delai_s && avant.bloquer == s.bloquer, mauvais[i]);
        sj_free(p);
        ge_ds_free(&er);
    }
    ge_ds_free(&e);
    /* enregistrement et relecture dans un dossier jetable */
    char dir[] = "/tmp/essai-0/osnma-essai-XXXXXX";
    CHECK(mkdtemp(dir) != nullptr, "dossier jetable");
    st_osnma_settings r;
    ge_ds er = {0};
    CHECK(st_osnma_settings_load(dir, &r, &er) && !r.actif, "fichier absent : défauts");
    CHECK(!s.bloquer && !r.bloquer, "blocage éteint par défaut");
    s.alerte = true;
    s.bloquer = true;
    CHECK(st_osnma_settings_save(dir, &s), "enregistrement");
    CHECK(st_osnma_settings_load(dir, &r, &er) && r.actif && r.alerte && r.delai_s == 120 && r.bloquer, "relecture (blocage compris)");
    char fic[256];
    snprintf(fic, sizeof fic, "%s/%s", dir, ST_OSNMA_FILE);
    FILE *f = fopen(fic, "w");
    fputs("{\"actif\": tru", f);
    fclose(f);
    CHECK(!st_osnma_settings_load(dir, &r, &er) && !r.actif, "fichier illisible : refusé, défauts rendus");
    unlink(fic);
    char cible[256];
    snprintf(cible, sizeof cible, "%s/ailleurs.json", dir);
    f = fopen(cible, "w");
    fputs("{\"actif\":true}", f);
    fclose(f);
    CHECK(symlink(cible, fic) == 0, "lien");
    ge_ds er2 = {0};
    CHECK(!st_osnma_settings_load(dir, &r, &er2) && !r.actif, "lien refusé");
    ge_ds_free(&er2);
    unlink(fic);
    unlink(cible);
    CHECK(!st_osnma_settings_load("/tmp/essai-0/osnma-absent", &r, &er) || !r.actif, "dossier absent : défauts");
    rmdir(dir);
    ge_ds_free(&er);
    CHECK(!st_osnma_enabled(), "interrupteur éteint au départ");
    st_osnma_settings pub = {true, true, 77, true}, lu;
    st_osnma_publish(&pub);
    st_osnma_current(&lu);
    CHECK(st_osnma_enabled() && lu.actif && lu.alerte && lu.delai_s == 77 && lu.bloquer, "réglages publiés relus (blocage compris)");
    st_osnma_publish(&s);
    st_osnma_current(&lu);
    CHECK(st_osnma_enabled() == s.actif && lu.delai_s == s.delai_s, "réglages republiés");
    s = (st_osnma_settings){0};
    st_osnma_publish(&s);
}

int main(void)
{
    mkdir("/tmp/essai-0", 0700);
    essai_analyse();
    essai_noms();
    essai_flux();
    essai_alerte();
    essai_json();
    essai_reglages();
    printf("osnma : %d vérifications, %d échec(s)\n", g_ok + g_ko, g_ko);
    return g_ko ? 1 : 0;
}
