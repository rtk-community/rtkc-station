/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Rejeu de trois constellations dans le moteur C, avec trois filtres de sortie.
 * Le rappel d’émission applique les filtres sans ouvrir de fichier ni de connexion.
 * Les compteurs portent sur les trames filtrées en mémoire, avant la file de sortie. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_sat.h"
#include "gnss_codec/gc_station.h"
#include "station/st_route.h"

enum { EPOQUES = 400, TRAMES_MAX = EPOQUES * 4, SORTIES = 3 };
static const uint16_t types[] = {1005, 1077, 1097, 1127};

typedef struct {
    uint8_t octets[GC_MAX_FRAME];
    size_t longueur;
    int64_t instant;
    uint16_t type;
} trame;

typedef struct {
    st_shaper filtre;
    size_t trames, octets;
} sortie;

typedef struct {
    const trame *courante;
    sortie sorties[SORTIES];
    size_t brutes, emises;
} rejeu;

static void verifier(bool ok, const char *attendu)
{
    if (ok) return;
    fprintf(stderr, "Échec du rejeu C Station — %s\n", attendu);
    exit(EXIT_FAILURE);
}

static bool garder(size_t i, uint16_t type)
{
    if (i == 0) return true;
    if (i == 1) return type != 1127;
    return type == 1005 || type == 1077;
}

static void identique(const trame *t, const uint8_t *p, size_t n)
{
    verifier(n == t->longueur && memcmp(t->octets, p, n) == 0, "octets et ordre de la trame");
}

static void brute(void *arg, const uint8_t *p, size_t n)
{
    rejeu *r = arg;
    identique(r->courante, p, n);
    r->brutes++;
}

static void emettre(void *arg, const uint8_t *p, size_t n)
{
    rejeu *r = arg;
    identique(r->courante, p, n);
    r->emises++;
    for (size_t i = 0; i < SORTIES; i++) {
        sortie *s = &r->sorties[i];
        uint8_t *octets = nullptr;
        size_t longueur = 0;
        bool attendue = garder(i, r->courante->type);
        int code = st_shaper_apply(&s->filtre, p, n, &octets, &longueur);
        verifier(code == (int)attendue, "règle de filtrage par sortie");
        if (attendue) {
            verifier(octets != nullptr, "trame acceptée disponible");
            identique(r->courante, octets, longueur);
            s->trames++;
            s->octets += longueur;
        }
        free(octets);
    }
}

static void preparer(trame *t, const uint8_t *p, size_t n, int64_t instant)
{
    verifier(gc_encode_frame(p, n, t->octets, sizeof t->octets, &t->longueur) == GC_OK,
             "encodage de l'enveloppe RTCM");
    t->type = gc_frame_msg_type(t->octets, t->longueur);
    t->instant = instant;
}

static size_t construire(trame *trames)
{
    const gc_constellation constellations[] = {GC_GPS, GC_GALILEO, GC_BEIDOU};
    ge_sat_obs satellites[24];
    ge_obs_signal signaux[24];
    for (size_t i = 0; i < 24; i++) {
        signaux[i] = (ge_obs_signal){
            .sig = gc_signal_new(i < 16 ? 1 : 2, i < 16 ? 'C' : 'I'),
            .has_code = true, .code = 22000000.0 + 50000.0 * (double)i,
            .has_cnr = true, .cnr = 42.0, .has_lock = true, .lock_ms = 20000,
        };
        satellites[i] = (ge_sat_obs){
            .sat = gc_sat_new(constellations[i / 8], (uint8_t)(i % 8 + 1)),
            .signals = &signaux[i], .n_signals = 1, .cap_signals = 1,
        };
    }
    gc_station_position position = {.msg_type = 1005, .station_id = 42, .x = 4201000.5, .y = 177000.25, .z = 4779000.75};
    uint8_t pos[GC_1005_MAX_LEN];
    size_t longueur_pos = 0, nombre = 0;
    verifier(gc_encode_1005(&position, pos, sizeof pos, &longueur_pos) == GC_OK, "charge utile 1005");

    for (size_t i = 0; i < EPOQUES; i++) {
        ge_epoch_obs e = {
            .t = ge_epoch_from_gps(2400, 3600.0 + (double)i), .station_id = 42,
            .sats = satellites, .n_sats = 24, .cap_sats = 24,
        };
        ge_payloads p = {0};
        verifier(ge_encode_msm7(&e, 42, &p) == GC_OK && p.n == 3, "une trame par constellation");
        int64_t instant = (int64_t)(ge_epoch_to_unix_utc(e.t, nullptr) * 1000.0);
        for (size_t j = 0; j < p.n; j++) preparer(&trames[nombre++], p.items[j].data, p.items[j].len, instant);
        ge_payloads_free(&p);
        if (i % 10 == 0) preparer(&trames[nombre++], pos, longueur_pos, instant);
    }
    return nombre;
}

static void controler(const trame *trames, size_t n, const size_t *trames_sortie, const size_t *octets_sortie)
{
    uint16_t drop[] = {1127};
    uint16_t keep[] = {1005, 1077};
    st_input entree = {.kind = ST_IN_TCP, .role = ST_ROLE_RECEIVER};
    st_output outputs[SORTIES] = {
        {.enabled = true, .kind = ST_OUT_FILE},
        {.enabled = true, .kind = ST_OUT_NTRIP_CASTER, .drop_types = drop, .n_drop = 1},
        {.enabled = true, .kind = ST_OUT_NTRIP, .keep_types = keep, .n_keep = 2},
    };
    st_pipeline chaine = {
        .id = "rtcm-simule", .enabled = true, .inputs = &entree, .n_inputs = 1,
        .outputs = outputs, .n_outputs = SORTIES,
    };
    st_config cfg = {.pipelines = &chaine, .n_pipelines = 1};
    st_pipeline_status etat = {.id = chaine.id};
    rejeu r = {0};
    for (size_t i = 0; i < SORTIES; i++)
        verifier(st_shaper_init(&r.sorties[i].filtre, outputs[i].drop_types, outputs[i].n_drop,
                               outputs[i].keep_types, outputs[i].n_keep, false, nullptr), "création du filtre");
    st_router *route = st_router_new(&cfg, &chaine, &etat, emettre, brute, &r);
    verifier(route != nullptr, "création du routeur");
    for (size_t i = 0; i < n; i++) {
        r.courante = &trames[i];
        verifier(st_router_input(route, 0, 1, r.courante->octets, r.courante->longueur, r.courante->instant),
                 "injection d'une trame");
    }
    verifier(r.brutes == n && r.emises == n && etat.frames_out == n, "compteurs des trames");
    verifier(etat.has_active_input && etat.active_input == 0, "entrée attendue active");
    verifier(etat.n_types == sizeof types / sizeof types[0], "ensemble des types observés");
    for (size_t i = 0; i < etat.n_types; i++) {
        verifier(etat.types[i].type == types[i], "type observé");
        verifier(etat.types[i].count == (i == 0 ? EPOQUES / 10 : EPOQUES), "compteur par type observé");
    }
    for (size_t i = 0; i < SORTIES; i++) {
        verifier(r.sorties[i].trames == trames_sortie[i], "compteur par sortie");
        verifier(r.sorties[i].octets == octets_sortie[i], "volume par sortie");
        st_shaper_free(&r.sorties[i].filtre);
    }
    st_router_free(route);
}

typedef struct {
    const trame *ordre[4];
    size_t nombre, lues, ecrites;
} demarrage;

static void verifier_lecture(void *arg, const uint8_t *p, size_t n)
{
    demarrage *d = arg;
    verifier(d->lues < d->nombre, "aucune trame brute en double");
    identique(d->ordre[d->lues++], p, n);
}

static void verifier_ecriture(void *arg, const uint8_t *p, size_t n)
{
    demarrage *d = arg;
    verifier(d->ecrites < d->nombre, "aucune trame émise en double");
    identique(d->ordre[d->ecrites++], p, n);
}

/* Aucune autre sortie ne doit rendre la conservation des références nécessaire à la place de celle testée. */
static void references_initiales(const trame *trames, st_output_kind kind, uint64_t connexion, int64_t age, uint16_t id)
{
    st_input entree = {.kind = ST_IN_TCP, .role = ST_ROLE_RECEIVER};
    st_output out = {.enabled = true, .kind = kind};
    st_pipeline chaine = {.id = "debut", .enabled = true, .inputs = &entree, .n_inputs = 1, .outputs = &out, .n_outputs = 1};
    st_config cfg = {.pipelines = &chaine, .n_pipelines = 1};
    st_pipeline_status etat = {.id = chaine.id};
    gc_receiver_info info = {.station_id = id};
    const char nom[] = "RX-ESSAI-INCONNU";
    gc_rtcm_str_set(&info.receiver, nom, sizeof nom - 1);
    uint8_t charge[GC_1033_MAX_LEN];
    size_t n = 0;
    verifier(gc_encode_1033(&info, charge, sizeof charge, &n) == GC_OK, "charge utile 1033");
    trame annonce;
    preparer(&annonce, charge, n, trames[0].instant - age);
    const trame *pos = &trames[3];
    verifier(pos->type == 1005 && trames[0].type == 1077, "position puis observation du corpus");
    demarrage d = {0};
    if (connexion == 1 && age <= 300000) {
        d.ordre[d.nombre++] = pos;
        if (id == 42) d.ordre[d.nombre++] = &annonce;
    }
    d.ordre[d.nombre++] = &trames[0];
    d.ordre[d.nombre++] = &trames[1];
    st_router *r = st_router_new(&cfg, &chaine, &etat, verifier_ecriture, verifier_lecture, &d);
    verifier(r != nullptr, "création du routeur sans autre sortie");
    verifier(st_router_input(r, 0, 1, pos->octets, pos->longueur, annonce.instant), "position initiale");
    verifier(st_router_input(r, 0, 1, annonce.octets, annonce.longueur, annonce.instant), "type initial");
    verifier(!d.lues && !d.ecrites, "pas de référence avant sélection de la source");
    for (size_t j = 0; j < 2; j++)
        verifier(st_router_input(r, 0, connexion, trames[j].octets, trames[j].longueur, trames[j].instant),
                 "observations sur la connexion choisie");
    verifier(d.lues == d.nombre && d.ecrites == d.nombre && etat.frames_out == d.nombre,
             "références complètes une seule fois puis observations");
    st_router_free(r);
}

int main(void)
{
    const int series = 50;
    trame *trames = calloc(TRAMES_MAX, sizeof *trames);
    verifier(trames != nullptr, "allocation des trames");
    size_t n = construire(trames), trames_sortie[SORTIES] = {0}, octets_sortie[SORTIES] = {0};
    for (size_t k = 0; k < n; k++) {
        for (size_t i = 0; i < SORTIES; i++) {
            if (garder(i, trames[k].type)) {
                trames_sortie[i]++;
                octets_sortie[i] += trames[k].longueur;
            }
        }
    }
    verifier(trames_sortie[0] == 1240 && trames_sortie[1] == 840 && trames_sortie[2] == 440, "volumes du corpus");
    for (int k = 0; k < series; k++) controler(trames, n, trames_sortie, octets_sortie);
    const st_output_kind debuts[] = {ST_OUT_FILE, ST_OUT_TCP_SERVER, ST_OUT_NTRIP, ST_OUT_NTRIP_CASTER};
    for (size_t i = 0; i < sizeof debuts / sizeof debuts[0]; i++) {
        references_initiales(trames, debuts[i], 1, 1000, 42);
        references_initiales(trames, debuts[i], 2, 1000, 42);
        references_initiales(trames, debuts[i], 1, 1000, 43);
        references_initiales(trames, debuts[i], 1, 300000, 42);
        references_initiales(trames, debuts[i], 1, 300001, 42);
    }
    puts("Références initiales : 4 sorties, 5 cas par sortie.");
    printf("%d séries, %zu trames RTCM par série, sorties ", series, n);
    for (size_t i = 0; i < SORTIES; i++)
        printf("%s%zu trames (%zu octets)", i ? " / " : "", trames_sortie[i], octets_sortie[i]);
    puts(".");
    free(trames);
    return EXIT_SUCCESS;
}
