/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "station/st_vigie.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static const char fichier[] = "disponibilite.jsonl";
static const int64_t debut_jour = INT64_C(1798675200000); /* 31 décembre 2026 UTC */
static const int64_t minuit = INT64_C(1798761600000);
static unsigned erreurs;

static void verifier(const char *etape, const char *champ, const sj *objet, uint64_t attendu)
{
    uint64_t valeur;
    if (!sj_as_u64(sj_get(objet, champ), &valeur)) {
        fprintf(stderr, "%s : %s absent\n", etape, champ);
        erreurs++;
    } else if (valeur != attendu) {
        fprintf(stderr, "%s : %s = %" PRIu64 " au lieu de %" PRIu64 "\n", etape, champ, valeur, attendu);
        erreurs++;
    }
}

static void relever(st_vigie *v, int64_t maintenant, st_input_status *entree, bool recu)
{
    entree->state = recu ? "receiving" : "silent";
    if (recu) entree->bytes += 100;
    st_pipeline_status chaine = {.id = "test", .inputs = entree, .n_inputs = 1};
    st_vigie_sample(v, maintenant, nullptr, &chaine, 1, nullptr);
}

static void verifier_jour(st_vigie *v, const char *etape, int64_t maintenant, size_t index,
                          uint64_t coupures, uint64_t secondes)
{
    sj *bilan = st_vigie_dispo(v, 3, maintenant);
    assert(bilan);
    const sj *chaine = sj_at(sj_get(bilan, "chains"), 0);
    const sj *jour = sj_at(sj_get(chaine, "days"), index);
    verifier(etape, "cuts", jour, coupures);
    verifier(etape, "down_s", jour, secondes);
    sj_free(bilan);
}

int main(void)
{
    char dir[] = "/tmp/rtkc-coupures.XXXXXX";
    assert(mkdtemp(dir));
    /* Une ligne écrite par l'ancienne version, lue avec le compteur existant. */
    const char ancien[] =
        "{\"t\":1798588800000,\"chain\":\"test\",\"day\":\"2026-12-30\",\"from_ms\":1798588800000,"
        "\"to_ms\":1798592390000,\"alive\":355,\"down_s\":50,\"cuts\":1,"
        "\"gaps\":[{\"from_ms\":1798589000000,\"s\":50}]}\n";
    assert(st_histo_append(dir, fichier, ancien, sizeof ancien - 1, ST_HISTO_MAX_BYTES));
    st_vigie *v = st_vigie_new(dir);
    assert(v);
    st_input_status entree = {0};
    int64_t t = debut_jour + ST_VIGIE_STEP_MS;
    relever(v, t, &entree, true);
    verifier_jour(v, "Ancien historique", t, 0, 1, 50);
    verifier_jour(v, "Début de journée", t, 1, 0, 0);

    for (unsigned n = 1; n <= 101; n++) {
        /* Deux relevés sains entre coupures distinctes, puis un retour après 50 s. */
        for (int i = 0; i < 2; i++) relever(v, (t += ST_VIGIE_STEP_MS), &entree, true);
        for (int i = 0; i < 4; i++) relever(v, (t += ST_VIGIE_STEP_MS), &entree, false);
        relever(v, (t += ST_VIGIE_STEP_MS), &entree, true);
        if (n == 1 || n >= 100) verifier_jour(v, "Cumul en mémoire", t, 1, n, 50u * n);
    }
    st_vigie_free(v);

    sj *lignes = st_histo_read(dir, fichier, debut_jour, nullptr, nullptr);
    assert(lignes);
    const sj *enregistre = sj_at(lignes, 0);
    verifier("Ligne écrite à l’arrêt", "cuts", enregistre, 101);
    verifier("Ligne écrite à l’arrêt", "down_s", enregistre, 5050);
    size_t details = sj_len(sj_get(enregistre, "gaps"));
    if (details != 100) {
        fprintf(stderr, "Détails conservés : %zu au lieu de 100\n", details);
        erreurs++;
    }
    sj_free(lignes);

    v = st_vigie_new(dir);
    assert(v);
    verifier_jour(v, "Après redémarrage", t, 1, 101, 5050);
    for (t += ST_VIGIE_STEP_MS; t < minuit; t += ST_VIGIE_STEP_MS)
        relever(v, t, &entree, t <= minuit - 60000);
    relever(v, minuit, &entree, true);
    verifier_jour(v, "Jour clôturé à minuit", minuit, 1, 102, 5110);
    verifier_jour(v, "Nouveau jour après minuit", minuit, 2, 0, 0);
    st_vigie_free(v);
    assert(st_histo_erase(dir));
    assert(rmdir(dir) == 0);

    if (erreurs) fprintf(stderr, "Coupures : %u erreur(s)\n", erreurs);
    else puts("Coupures : cumul, durée, détails bornés, redémarrage et minuit OK");
    return erreurs ? EXIT_FAILURE : EXIT_SUCCESS;
}
