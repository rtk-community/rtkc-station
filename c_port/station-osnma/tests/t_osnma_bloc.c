/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Essais unitaires du blocage OSNMA (st_osnma_bloc.h) sur des trames RTCM MSM inventées.
 *
 * La preuve principale : pour chaque niveau MSM1 à MSM7, le message réécrit sans un ou plusieurs
 * satellites est identique, octet pour octet, au message que fabrique directement (par un autre code,
 * écrit ici) un émetteur qui n'aurait jamais vu ces satellites. Les messages non touchés passent sans
 * un seul octet changé (même pointeur, aucune allocation). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_msm.h"
#include "station/st_osnma.h"
#include "station/st_osnma_bloc.h"
#include "osnma_msm.h"

static int g_ok, g_ko;
#define CHECK(c, msg) \
    do { \
        if (c) g_ok++; \
        else { \
            g_ko++; \
            fprintf(stderr, "ÉCHEC %s:%d : %s\n", __FILE__, __LINE__, msg); \
        } \
    } while (0)

/* ---- Réglages et vues ----------------------------------------------------------------------------- */
static st_osnma_settings reglages(bool bloquer, uint32_t delai)
{
    return (st_osnma_settings){.actif = true, .alerte = true, .delai_s = delai, .bloquer = bloquer};
}
static st_osnma_view vue(uint8_t code, uint64_t auth, uint64_t spoof, int64_t last_ms)
{
    return (st_osnma_view){.seen = true, .code = code, .has_auth = true, .auth_mask = auth, .has_spoof = true,
                           .spoof_mask = spoof, .last_ms = last_ms, .code_since_ms = 0, .blocks = 1};
}
#define SAT(n) (UINT64_C(1) << ((n) - 1))

/* ---- Essais ------------------------------------------------------------------------------------------ */
static void essai_reecriture(void)
{
    const unsigned sats[] = {2, 5, 11, 24, 30};
    const unsigned sigs[] = {2, 6, 7};
    for (unsigned level = 1; level <= 7; level++) {
        size_t fn;
        uint8_t *f = fabrique(level, sats, 5, sigs, 3, &fn);
        /* écarter E05 (spoof) */
        struct {
            uint64_t spoof;
            unsigned reste[5], n;
        } cas[] = {
            {SAT(5), {2, 11, 24, 30}, 4},
            {SAT(2), {5, 11, 24, 30}, 4},
            {SAT(30), {2, 5, 11, 24}, 4},
            {SAT(2) | SAT(24), {5, 11, 30}, 3},
            {SAT(5) | SAT(11) | SAT(24) | SAT(30), {2}, 1},
            {SAT(7) | SAT(9), {2, 5, 11, 24, 30}, 5}, /* satellites absents du message : rien à ôter */
        };
        for (size_t c = 0; c < sizeof cas / sizeof *cas; c++) {
            st_osnma_gate g = {0};
            st_osnma_settings s = reglages(true, 600);
            st_osnma_view v = vue(ST_OSNMA_C_ACTIVE, ~cas[c].spoof, cas[c].spoof, 1000);
            uint8_t *o = nullptr;
            size_t on = 0;
            int r = st_osnma_gate_frame(&g, f, fn, &v, &s, 1000, &o, &on);
            if (cas[c].n == 5) {
                CHECK(r == ST_GATE_PASS && o == nullptr, "aucun satellite à ôter : la trame passe telle quelle");
            } else {
                size_t en;
                uint8_t *e = fabrique(level, cas[c].reste, cas[c].n, sigs, 3, &en);
                CHECK(r == ST_GATE_REWRITTEN, "trame réécrite");
                CHECK(r == ST_GATE_REWRITTEN && on == en && memcmp(o, e, en) == 0, "réécriture identique à la trame fabriquée sans ces satellites");
                if (r == ST_GATE_REWRITTEN && on >= 6) {
                    CHECK(gc_crc24q(o, on - 3) == ((uint32_t)o[on - 3] << 16 | (uint32_t)o[on - 2] << 8 | o[on - 1]), "CRC valide");
                    gc_msm_header h;
                    CHECK(gc_decode_msm_header(o + 3, on - 6, &h) == GC_OK && h.n_satellites == cas[c].n && h.msg_type == 1090 + level &&
                              h.station_id == 1234 && h.multiple_message,
                          "en-tête relu par le codec : satellites restants, type, station, drapeau conservés");
                    for (unsigned k = 0; k < cas[c].n && k < h.n_satellites; k++) CHECK(h.satellites[k] == cas[c].reste[k], "liste des satellites");
                }
                CHECK(g.rewritten_msgs == (r == ST_GATE_REWRITTEN ? 1u : 0u), "compteur de messages réécrits");
                free(e);
                free(o);
            }
        }
        /* tous écartés : message supprimé */
        {
            st_osnma_gate g = {0};
            st_osnma_settings s = reglages(true, 600);
            uint64_t tous = SAT(2) | SAT(5) | SAT(11) | SAT(24) | SAT(30);
            st_osnma_view v = vue(ST_OSNMA_C_ACTIVE, 0, tous, 1000);
            uint8_t *o = nullptr;
            size_t on = 0;
            CHECK(st_osnma_gate_frame(&g, f, fn, &v, &s, 1000, &o, &on) == ST_GATE_DROPPED && !o, "tous les satellites écartés : message supprimé");
            CHECK(g.dropped_msgs == 1 && g.dropped_sats == 5, "compteurs de suppression");
        }
        free(f);
    }
}

static void essai_passage(void)
{
    const unsigned sats[] = {3, 8};
    const unsigned sigs[] = {2, 6};
    size_t fn;
    uint8_t *f = fabrique(7, sats, 2, sigs, 2, &fn);
    st_osnma_gate g = {0};
    st_osnma_view v = vue(ST_OSNMA_C_ACTIVE, 0, SAT(3), 1000);
    uint8_t *o = nullptr;
    size_t on = 0;
    /* option éteinte : rien ne change, rien n'est écarté, même avec un satellite refusé */
    st_osnma_settings s = reglages(false, 600);
    CHECK(st_osnma_gate_frame(&g, f, fn, &v, &s, 1000, &o, &on) == ST_GATE_PASS, "option éteinte : passe");
    /* lecture éteinte : idem */
    s = reglages(true, 600);
    s.actif = false;
    CHECK(st_osnma_gate_frame(&g, f, fn, &v, &s, 1000, &o, &on) == ST_GATE_PASS, "lecture éteinte : passe");
    /* autres messages : octet pour octet, quelle que soit la situation */
    s = reglages(true, 600);
    uint8_t autres[3][40];
    size_t an[3] = {0};
    const unsigned types[3] = {1077, 1005, 1087};
    for (int i = 0; i < 3; i++) {
        uint8_t pay[19] = {0};
        pay[0] = (uint8_t)(types[i] >> 4);
        pay[1] = (uint8_t)(types[i] << 4);
        gc_frame_error fe;
        CHECK(gc_try_encode_frame(pay, sizeof pay, autres[i], sizeof autres[i], &an[i], &fe) == GC_OK, "trame d'essai");
        CHECK(st_osnma_gate_frame(&g, autres[i], an[i], &v, &s, 1000, &o, &on) == ST_GATE_PASS && !o, "message non Galileo : passe");
    }
    /* trames trop courtes, mauvais préambule, longueur incohérente */
    uint8_t petit[4] = {0xD3, 0, 0, 0};
    CHECK(st_osnma_gate_frame(&g, petit, 4, &v, &s, 1000, &o, &on) == ST_GATE_PASS, "trame trop courte");
    uint8_t mauv[200];
    memcpy(mauv, f, fn);
    mauv[0] = 0x55;
    CHECK(st_osnma_gate_frame(&g, mauv, fn, &v, &s, 1000, &o, &on) == ST_GATE_PASS, "mauvais préambule");
    CHECK(st_osnma_gate_frame(&g, f, fn - 1, &v, &s, 1000, &o, &on) == ST_GATE_PASS, "longueur incohérente");
    CHECK(st_osnma_gate_frame(nullptr, f, fn, &v, &s, 1000, &o, &on) == ST_GATE_PASS, "état nul");
    free(f);
}

/* Une trame Galileo dont le corps est coupé ou abîmé : jamais de plantage ; sans blocage en cours elle passe,
 * avec un blocage en cours elle est supprimée ; toute trame réécrite a un CRC valide. */
static void essai_illisible(void)
{
    const unsigned sats[] = {4, 9, 17};
    const unsigned sigs[] = {2, 6, 7};
    size_t fn;
    uint8_t *f = fabrique(5, sats, 3, sigs, 3, &fn);
    st_osnma_settings s = reglages(true, 600);
    uint8_t *m = malloc(fn);
    for (size_t k = 0; k < 8 * fn; k++) {
        memcpy(m, f, fn);
        m[k / 8] ^= (uint8_t)(1u << (k % 8));
        if (k / 8 >= 1 && k / 8 <= 2) continue; /* la longueur n'est pas testée ici (essai précédent) */
        st_osnma_gate g = {0};
        st_osnma_view v = vue(ST_OSNMA_C_ACTIVE, ~SAT(9), SAT(9), 1000);
        uint8_t *o = nullptr;
        size_t on = 0;
        int r = st_osnma_gate_frame(&g, m, fn, &v, &s, 1000, &o, &on);
        CHECK(r == ST_GATE_PASS || r == ST_GATE_REWRITTEN || r == ST_GATE_DROPPED, "résultat connu");
        if (r == ST_GATE_REWRITTEN) {
            CHECK(on >= 6 && gc_crc24q(o, on - 3) == ((uint32_t)o[on - 3] << 16 | (uint32_t)o[on - 2] << 8 | o[on - 1]), "réécrite : CRC valide");
            free(o);
        }
    }
    /* illisible sans blocage en cours : passe ; avec blocage en cours : supprimée */
    uint8_t pay[40] = {0};
    pay[0] = (uint8_t)(1097 >> 4);
    pay[1] = (uint8_t)(1097 << 4);
    uint8_t tr[64];
    size_t tn;
    gc_frame_error fe;
    CHECK(gc_try_encode_frame(pay, 40, tr, sizeof tr, &tn, &fe) == GC_OK, "trame creuse");
    st_osnma_gate g = {0};
    st_osnma_view v = vue(ST_OSNMA_C_ACTIVE, ~SAT(9), SAT(9), 1000);
    uint8_t *o = nullptr;
    size_t on = 0;
    CHECK(st_osnma_gate_frame(&g, tr, tn, &v, &s, 1000, &o, &on) == ST_GATE_PASS, "illisible, aucun blocage : passe");
    g.blocked = SAT(9);
    CHECK(st_osnma_gate_frame(&g, tr, tn, &v, &s, 1000, &o, &on) == ST_GATE_DROPPED, "illisible, blocage en cours : supprimée");
    free(m);
    free(f);
}

static void essai_decision(void)
{
    st_osnma_settings s = reglages(true, 60);
    st_osnma_gate g = {0};
    int64_t t = 1000000;
    const uint64_t present = SAT(3) | SAT(8) | SAT(21);
    /* en service, E03 et E08 authentifiés, E21 jamais : écartée seulement après 60 s */
    st_osnma_view v = vue(ST_OSNMA_C_ACTIVE, SAT(3) | SAT(8), 0, t);
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t) == 0, "d'abord rien d'écarté");
    v.last_ms = t + 30000;
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 30000) == 0, "30 s : sous le délai");
    v.last_ms = t + 60000;
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 60000) == SAT(21), "60 s : E21 écarté");
    uint64_t on, off;
    st_osnma_gate_events(&g, &on, &off);
    CHECK(on == SAT(21) && off == 0, "événement d'écart noté une fois");
    st_osnma_gate_events(&g, &on, &off);
    CHECK(on == 0 && off == 0, "événements remis à zéro");
    /* E21 devient authentifié : repris après 10 s */
    v = vue(ST_OSNMA_C_ACTIVE, SAT(3) | SAT(8) | SAT(21), 0, t + 61000);
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 61000) == SAT(21), "condition cessée mais tenue 10 s");
    v.last_ms = t + 72000;
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 72000) == 0, "repris après 10 s");
    st_osnma_gate_events(&g, &on, &off);
    CHECK(on == 0 && off == SAT(21), "événement de reprise");
    /* usurpation : écarté tout de suite, sans attendre le délai */
    g = (st_osnma_gate){0};
    v = vue(ST_OSNMA_C_ACTIVE, SAT(3) | SAT(8) | SAT(21), SAT(8), t);
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t) == SAT(8), "satellite refusé : écarté tout de suite");
    /* bloc périmé : plus rien d'écarté après la tenue de 10 s */
    v.last_ms = t;
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 31000) == SAT(8), "bloc périmé : tenue en cours");
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 42000) == 0, "bloc périmé : repris (sans information on ne coupe pas)");
    /* état autre qu'en service : le non-authentifié ne coupe pas */
    uint8_t autres[] = {ST_OSNMA_C_OFF, ST_OSNMA_C_INIT, ST_OSNMA_C_TIME, ST_OSNMA_C_FAILED, 9};
    for (size_t k = 0; k < sizeof autres; k++) {
        g = (st_osnma_gate){0};
        v = vue(autres[k], 0, 0, t);
        (void)st_osnma_gate_decide(&g, present, &v, &s, t);
        v.last_ms = t + 29000;
        CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 29000) == 0, "état autre qu'en service : aucun blocage");
    }
    /* jamais vu (récepteur sans OSNMA) et vue absente : aucun blocage */
    g = (st_osnma_gate){0};
    st_osnma_view rien = {0};
    CHECK(st_osnma_gate_decide(&g, present, &rien, &s, t) == 0 && st_osnma_gate_decide(&g, present, nullptr, &s, t) == 0, "sans OSNMA : aucun blocage");
    /* option éteinte en cours de route : tout est levé et l'événement noté */
    g = (st_osnma_gate){0};
    v = vue(ST_OSNMA_C_ACTIVE, 0, SAT(3), t);
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t) == SAT(3), "écart");
    st_osnma_gate_events(&g, &on, &off);
    s.bloquer = false;
    CHECK(st_osnma_gate_decide(&g, present, &v, &s, t + 1000) == 0 && g.blocked == 0, "option éteinte : tout levé");
    st_osnma_gate_events(&g, &on, &off);
    CHECK(off == SAT(3), "événement de levée à l'extinction");
    /* satellite revu après un long silence : la mesure du non-authentifié recommence */
    s.bloquer = true;
    g = (st_osnma_gate){0};
    v = vue(ST_OSNMA_C_ACTIVE, 0, 0, t);
    (void)st_osnma_gate_decide(&g, SAT(5), &v, &s, t);
    v.last_ms = t + 300000;
    CHECK(st_osnma_gate_decide(&g, SAT(5), &v, &s, t + 300000) == 0, "revu après silence : on recommence à compter");
    /* délai réglé au maximum : très long */
    s.delai_s = ST_OSNMA_DELAY_MAX_S;
    g = (st_osnma_gate){0};
    v = vue(ST_OSNMA_C_ACTIVE, 0, 0, t);
    (void)st_osnma_gate_decide(&g, SAT(5), &v, &s, t);
    v.last_ms = t + 3600000;
    CHECK(st_osnma_gate_decide(&g, SAT(5), &v, &s, t + 3600000) == 0, "délai long : pas d'écart avant");
}

static void essai_texte(void)
{
    char b[64];
    st_osnma_sats_text(SAT(3) | SAT(17) | SAT(36), b, sizeof b);
    CHECK(strcmp(b, "E03 E17 E36") == 0, "texte des satellites");
    st_osnma_sats_text(0, b, sizeof b);
    CHECK(b[0] == 0, "masque vide");
    char p[8];
    st_osnma_sats_text(~UINT64_C(0), p, sizeof p);
    CHECK(strlen(p) < sizeof p, "tampon court respecté");
    st_osnma_settings d;
    st_osnma_settings_default(&d);
    CHECK(!d.bloquer && !d.actif && !d.alerte, "blocage éteint par défaut");
}

int main(void)
{
    essai_reecriture();
    essai_passage();
    essai_illisible();
    essai_decision();
    essai_texte();
    printf("osnma bloc : %d vérifications réussies, %d échec(s)\n", g_ok, g_ko);
    return g_ko ? 1 : 0;
}
