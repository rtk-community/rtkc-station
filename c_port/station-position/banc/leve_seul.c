/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Banc du calcul de position, jamais livré :
 *
 *   leve-seul journee <dossier> [pas]   écrit une journée simulée et sa demande (pas : 30 s), à donner
 *                                       ensuite à « rtkc-station --calculer-position »
 *   leve-seul calcul <dossier>          fait le même calcul par les seules sources communes, sur les
 *                                       fichiers entiers, sans préparation ; résultat sur la sortie
 */
#define _POSIX_C_SOURCE 200809L
#include "../tests/journee.h"

#include "../../leve/leve_adoption_texte.h"
#include "../../leve/leve_calcul.h"
#include "../../leve/ppp_cli.h"
#include "station/st_calcul.h"

static const char *ch(const char *dossier, const char *nom)
{
    static char b[6][500];
    static unsigned k;
    k = (k + 1) % 6;
    snprintf(b[k], sizeof b[k], "%s/%s", dossier, nom);
    return b[k];
}

static int calcul(const char *d)
{
    int64_t j;
    if (!st_prep_jour(2026, 12, 23, &j) || setenv("SURVEY_DIR", d, 1) != 0) return 2;
    /* Table seule de son nom : « .essai » n'est pas lue avec les voisines. */
    if (setenv("PPP_ANTEX", ch(d, "antennes.essai"), 1) != 0) return 2;
    const char *source[2] = {"--obs", ch(d, "mesures.rnx")};
    const mh_survey_input in = {.tag = "seul", .source = source, .n_source = 2, .starts_at = {.secs = j * 86400},
                                .ends_at = {.secs = j * 86400 + 86370}, .antenna = PJ_ANTENNE, .has_arp_height = true,
                                .arp_height_m = PJ_HAUTEUR, .controles = true, .antenne_confirmee = MH_LEVE_NON,
                                .voisine = MH_LEVE_NON, .autonome = MH_LEVE_INCONNU};
    mh_survey_products p = {.family = "CODE rapide", .kind = "rapid"};
    char err[MH_CLI_ERR] = "";
    json_t *r = nullptr, *principal = nullptr;
    int rc = 1;
    if (mh_paths_push(&p.sp3, ch(d, "orbites.essai")) == 0 && mh_paths_push(&p.clk, ch(d, "horloges.essai")) == 0 &&
        mh_paths_push(&p.bia, ch(d, "biais.essai")) == 0 &&
        mh_survey_compute(mh_survey_post_direct, nullptr, &in, &p, &r, &principal, err, sizeof err) == 0)
        rc = mh_cli_print_pretty(r) != 0;
    else
        fprintf(stderr, "calcul : %s\n", err);
    json_decref(r);
    json_decref(principal);
    mh_survey_products_free(&p);
    return rc;
}

int main(int argc, char **argv)
{
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "journee")) {
        pj_verite v;
        const pj_options o = {.pas_s = argc == 4 ? (unsigned)strtoul(argv[3], nullptr, 10) : 30};
        if (o.pas_s < 1 || o.pas_s > 600) return 2;
        pj_fabriquer(argv[2], &o, &v);
        printf("%zu époques ; bas de l'antenne : %.4f %.4f %.4f\n", v.epoques, v.arp[0], v.arp[1], v.arp[2]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "calcul")) return calcul(argv[2]);
    fputs("usage : leve-seul journee <dossier> [pas] | leve-seul calcul <dossier>\n", stderr);
    return 2;
}
