/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Un enregistrement dans son propre fil (st_enreg.h) : file pleine, arrêt et reprise dans l'ordre, place pas encore connue. */
#define _DEFAULT_SOURCE
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "../src/st_enreg.h"
#include "gc_test/harness.h"
#include "gnss_codec/gc_frame.h"
#include "station/st_config.h"

#define CHECK(name, c) C_CHECK(c, name)

/* Trame MSM7 vide de l'époque `k` ; `suite` : une autre trame de cette époque la suit. */
static size_t en_trame(uint8_t m[64], uint32_t k, bool suite)
{
    uint8_t p[22] = {0x43, 0x50, 0x07};
    for (int b = 0; b < 30; b++)
        if (k >> (29 - b) & 1) p[3 + b / 8] |= (uint8_t)(0x80 >> b % 8);
    if (suite) p[6] |= 0x02;
    size_t n = 0;
    return gc_encode_frame(p, sizeof p, m, 64, &n) == GC_OK ? n : 0;
}

static void en_rien(void *arg) { (void)arg; }

/* Trames écrites, et s'il n'y a que des époques entières de trois trames, dans l'ordre. */
static size_t en_lire(const char *dir, bool *entieres)
{
    char motif[300];
    size_t n = 0;
    uint32_t avant = 0;
    unsigned k = 0;
    glob_t g;
    snprintf(motif, sizeof motif, "%s/r/2*/*.rtcm3", dir);
    *entieres = true;
    if (glob(motif, 0, nullptr, &g) != 0) return 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        FILE *f = strstr(g.gl_pathv[i], "/20200101/") ? nullptr : fopen(g.gl_pathv[i], "rb");
        for (uint8_t m[28]; f && fread(m, 1, sizeof m, f) == sizeof m; n++) {
            uint32_t e = 0;
            for (int b = 0; b < 30; b++) e = e << 1 | (m[6 + b / 8] >> (7 - b % 8) & 1);
            const bool suite = m[9] & 0x02;
            if (k ? e != avant : e <= avant && n) *entieres = false;
            avant = e;
            k = suite ? k + 1 : 0;
            if (k > 2 || (!suite && n % 3 != 2)) *entieres = false;
        }
        if (f) fclose(f);
    }
    globfree(&g);
    if (k) *entieres = false;
    return n;
}

void c_enreg(void);
void c_enreg(void)
{
    static const char TOML[] = "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n"
                               "[[pipeline.output]]\nkind = \"file\"\ndir = \"r\"\nkeep_days = 1\n";
    char dir[] = "/tmp/c-enreg-XXXXXX", r[64], vieux[96], f[128];
    st_config cfg;
    if (!mkdtemp(dir)) return;
    snprintf(r, sizeof r, "%s/r", dir);
    snprintf(vieux, sizeof vieux, "%s/20200101", r);
    snprintf(f, sizeof f, "%s/00.rtcm3", vieux);
    FILE *x = mkdir(r, 0755) == 0 && mkdir(vieux, 0755) == 0 ? fopen(f, "wb") : nullptr;
    if (x) fclose(x);
    const bool lu = st_config_parse(TOML, strlen(TOML), &cfg);
    CHECK("enregistrement à part : configuration", lu);
    if (!lu) return;
    setenv("ST_HORLOGE_ETAT", "synchro", 1);
    struct event_base *base = event_base_new();
    st_place *place = st_place_new(&cfg, dir, nullptr);
    const st_enreg_opts o = {.sortie = &cfg.pipelines[0].outputs[0], .chaine = &cfg.pipelines[0], .label = "essai", .dir = r,
                             .place = place, .marche = true, .boucle = base, .change = en_rien};
    st_enreg *e = base && place ? st_enreg_new(&o) : nullptr;
    CHECK("enregistrement à part : fil lancé", e != nullptr);
    if (!e) return;
    /* La place n'est pas connue : tout attend, et la file se remplit. */
    const int64_t t = (int64_t)time(nullptr) * 1000;
    const uint32_t trop = ST_ENREG_TRAMES / 3 + 500;
    uint8_t m[64];
    for (uint32_t k = 1; k <= trop; k++)
        for (int j = 0; j < 3; j++) st_enreg_trame(e, m, en_trame(m, k, j < 2), nullptr, t);
    st_enreg_etat s = {0};
    st_enreg_lire(e, &s);
    const size_t gardees = ST_ENREG_TRAMES / 3 * 3;
    CHECK("enregistrement à part, file pleine : pertes comptées", s.perdues == 3 * (size_t)trop - gardees);
    /* Un arrêt n'attend pas le passage de la place : le fil mesure lui-même, et n'efface aucun jour. */
    st_enreg_marche(e, false, 0);
    st_enreg_attendre(e, 30000);
    st_enreg_lire(e, &s);
    bool entieres;
    size_t n = en_lire(dir, &entieres);
    struct stat st;
    CHECK("enregistrement à part, arrêt : la file est écrite avant", s.arrete && n == gardees && s.trames == gardees);
    CHECK("enregistrement à part, file pleine : époques entières, dans l'ordre", entieres);
    CHECK("enregistrement à part, place pas connue : aucun jour effacé", stat(vieux, &st) == 0);
    /* Arrêté : rien ne s'écrit. Reprise après le passage demandé : la durée de conservation s'applique. */
    st_enreg_trame(e, m, en_trame(m, trop + 1, false), nullptr, t);
    st_enreg_marche(e, true, 1);
    for (int j = 0; j < 3; j++) st_enreg_trame(e, m, en_trame(m, trop + 2, j < 2), nullptr, t);
    usleep(200000);
    CHECK("enregistrement à part, reprise : attend la mesure de la place", en_lire(dir, &entieres) == gardees && stat(vieux, &st) == 0);
    size_t effaces = 0;
    const st_place_reglage regle = ST_PLACE_REGLAGE_ORIGINE;
    st_place_jours_free(st_place_passe(place, t, 1000, &regle, true, &effaces), effaces);
    st_enreg_place(e, 1, false);
    for (int k = 0; k < 200 && en_lire(dir, &entieres) != gardees + 3; k++) usleep(20000);
    CHECK("enregistrement à part, reprise : la suite s'écrit, le vieux jour part",
          en_lire(dir, &entieres) == gardees + 3 && entieres && stat(vieux, &st) != 0);
    /* Arrêt, reprise, arrêt : la première fois ne compte pas pour la seconde. */
    const uint64_t passe = gardees + 3;
    bool tot = false;
    for (uint32_t k = 0; k < 50; k++) {
        st_enreg_marche(e, false, 0);
        st_enreg_attendre(e, 5000);
        st_enreg_marche(e, true, 1);
        for (int j = 0; j < 200; j++) st_enreg_trame(e, m, en_trame(m, trop + 10 + 200 * k + (uint32_t)j, false), nullptr, t);
        st_enreg_marche(e, false, 0);
        st_enreg_lire(e, &s);
        tot = tot || (s.arrete && s.trames < passe + 200 * (k + 1));
        st_enreg_attendre(e, 5000);
        st_enreg_marche(e, true, 1);
    }
    st_enreg_attendre(e, 5000);
    st_enreg_lire(e, &s);
    CHECK("enregistrement à part, arrêts répétés : jamais dit fait avant d'avoir tout écrit", !tot && s.trames == passe + 50 * 200);
    CHECK("enregistrement à part : le disque répond", !st_enreg_muet(e));
    st_enreg_finir(e);
    for (int k = 0; k < 500 && !st_enreg_fini(e); k++) usleep(10000);
    CHECK("enregistrement à part : fin", st_enreg_fini(e));
    if (st_enreg_fini(e)) st_enreg_free(e);
    /* Lancé par une reprise : le passage déjà fini ne connaissait pas ce dossier, ses trames attendent le suivant. */
    st_enreg_opts o2 = o;
    o2.tour = 2;
    e = st_enreg_new(&o2);
    CHECK("enregistrement à part, lancé par une reprise", e != nullptr);
    if (e) {
        st_enreg_place(e, 1, false);
        st_enreg_trame(e, m, en_trame(m, trop + 3, false), nullptr, t);
        usleep(300000);
        st_enreg_lire(e, &s);
        CHECK("enregistrement à part, lancé par une reprise : la trame attend", !s.trames && !strcmp(s.etat, "waiting_data"));
        st_enreg_place(e, 2, false);
        for (int k = 0; k < 200 && !s.trames; k++, st_enreg_lire(e, &s)) usleep(20000);
        CHECK("enregistrement à part, lancé par une reprise : puis s'écrit", s.trames == 1);
        CHECK("enregistrement RTCM : première observation à l’heure de son écriture",
              s.observe && s.observe_ms == s.last_write_ms);
        const uint64_t obs_avant = s.observe_ms;
        usleep(20000);
        const uint8_t ref[19] = {0x3e, 0xd0}; /* type 1005 */
        size_t longueur = 0;
        const bool encodee = gc_encode_frame(ref, sizeof ref, m, sizeof m, &longueur) == GC_OK && longueur > 0;
        if (encodee) st_enreg_trame(e, m, longueur, nullptr, t);
        for (int k = 0; k < 200 && s.trames < 2; k++, st_enreg_lire(e, &s)) usleep(20000);
        CHECK("enregistrement RTCM : une référence rajeunit l’écriture, avec la même dernière observation",
              encodee && s.trames == 2 && s.last_write_ms > obs_avant && s.observe_ms == obs_avant);
        st_enreg_finir(e);
        st_enreg_free(e);
    }
    st_enreg_etat_free(&s);
    st_place_free(place);
    event_base_free(base);
    st_config_free(&cfg);
    unsetenv("ST_HORLOGE_ETAT");
    char cmd[80];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    CHECK("enregistrement à part : ménage", system(cmd) == 0);
}
