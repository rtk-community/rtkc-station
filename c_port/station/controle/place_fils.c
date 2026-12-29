/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Place des enregistrements, plusieurs fils à la fois : un fil enchaîne les passages, les autres appellent tout ce que la
 * diffusion, la page et les fils RINEX appellent. À jouer sous ThreadSanitizer (cible tsan-place). */
#define _DEFAULT_SOURCE
#include "station/st_place.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MIDI 1798372800000LL
#define PASSAGES 400

static atomic_bool fini;
static atomic_uint tour;

/* Disque qui change sans cesse : plein ou non, du système ou non, parfois illisible. */
static bool mesurer(void *arg, const char *dir, st_place_mesure *m)
{
    (void)arg;
    const unsigned t = atomic_load(&tour), b = strchr(dir, 'b') != nullptr;
    if (t % 11 == 0) return false;
    *m = (st_place_mesure){.disque = 1 + (t / 3 + b) % 2, .pct = t % 5 ? 40 : 97, .libre = t % 5 ? 600000 : 1000, .taille = 1000000,
                           .identite = 1 + t / 40 % 2, .systeme = t / 20 % 2};
    return true;
}

static void *appels(void *arg)
{
    st_place *p = arg;
    for (unsigned k = 0; !atomic_load(&fini); k++) {
        const char *q = k % 2 ? "nord" : "sud";
        st_place_etat e;
        uint64_t a, b;
        bool grave;
        (void)st_place_prendre(p, q, 0, 10);
        (void)st_place_peut(p, q, 0, 10);
        (void)st_place_absent(p, q, 0);
        (void)st_place_motif(p, q, 0);
        (void)st_place_debit(p, q, 0, &a, &b);
        st_place_lire(p, &e);
        free(st_place_alerte(&e, &grave));
        st_place_engager(p, q, 0, k % 100);
        if (k % 8 == 3) st_place_occupe(p, q, 0, (const char[2][9]){"20261201", ""}, k % 24 == 3);
        if (k % 16 == 0) st_place_arret(p, q, 0, k % 32 == 0);
        if (k % 16 == 1) st_place_vouloir(p, &(st_place_reglage){.choix = k % 32 == 1 ? ST_PLACE_EFFACER : ST_PLACE_PAUSER, .seuil = 95});
        if (k % 64 == 2) st_place_accepter(p);
    }
    return nullptr;
}

int main(void)
{
    st_output a = {.kind = ST_OUT_FILE, .enabled = true, .dir = (char[]){"a"}, .keep_days = 30}, b = a;
    b.dir = (char[]){"b"};
    st_pipeline q[] = {{.id = (char[]){"nord"}, .enabled = true, .outputs = &a, .n_outputs = 1},
                       {.id = (char[]){"sud"}, .enabled = true, .outputs = &b, .n_outputs = 1}};
    const st_config cfg = {.pipelines = q, .n_pipelines = 2};
    char ici[512];
    if (!getcwd(ici, sizeof ici) || mkdir("a", 0755) != 0 || mkdir("b", 0755) != 0) return 2;
    st_place *p = st_place_new(&cfg, ici, &(st_place_opts){.mesurer = mesurer, .fstab = "absent", .reserve = 50000});
    pthread_t f[3];
    if (!p) return 2;
    for (size_t k = 0; k < 3; k++)
        if (pthread_create(&f[k], nullptr, appels, p) != 0) return 2;
    for (int k = 0; k < PASSAGES; k++) {
        size_t n;
        atomic_store(&tour, (unsigned)k + 1);
        st_place_jour *v = st_place_passe(p, MIDI + k * 10000, k * 600000LL,
                                          &(st_place_reglage){.choix = k / 50 % 2 ? ST_PLACE_EFFACER : ST_PLACE_PAUSER, .seuil = 95}, true, &n);
        st_place_jours_free(v, n);
    }
    atomic_store(&fini, true);
    for (size_t k = 0; k < 3; k++) pthread_join(f[k], nullptr);
    st_place_free(p);
    puts("place, plusieurs fils : tout est bon");
    return 0;
}
