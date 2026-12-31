/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Essais du calcul de position, de demande.json à resultat.json (st_calc_executer), sur une journée simulée
 * (journee.h). Chaque calcul vit dans son processus : ses limites sont définitives.
 *   test_station_position_calcul <référence> <dossier vide> <autre dossier>
 * ST_ESSAI_REFERENCE=<fichier> : écrit la réponse de la journée normale, pour refaire la référence. */
#define _DEFAULT_SOURCE 1
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../leve/leve_adoption_texte.h"
#include "../../leve/leve_calcul.h"
#include "../../leve/ppp_cli.h"
#include "station/st_calcul.h"
#include "journee.h"

static int echecs, essais;
#define VERIFIE(c)                                                                                 \
    do {                                                                                           \
        essais++;                                                                                  \
        if (!(c)) {                                                                                \
            echecs++;                                                                              \
            fprintf(stderr, "%s:%d : échec : %s\n", __FILE__, __LINE__, #c);                       \
        }                                                                                          \
    } while (0)

#if defined(__SANITIZE_ADDRESS__)
#define ASSAINI 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ASSAINI 1
#endif
#endif
#ifndef ASSAINI
#define ASSAINI 0
#endif
static bool lent(void) { return ASSAINI || getenv("ST_ESSAI_VALGRIND"); }

static const char *g_dir;
static pj_verite g_v;

static const char *ch(const char *nom)
{
    static char b[4][400];
    static unsigned k;
    k = (k + 1) % 4;
    snprintf(b[k], sizeof b[k], "%s/%s", g_dir, nom);
    return b[k];
}

static bool existe(const char *nom)
{
    struct stat s;
    return lstat(ch(nom), &s) == 0;
}

/* Fils : le calcul, puis la ligne d'erreur sur `fd` et le code de sortie. */
[[noreturn]] static void fils(const char *dossier, uint64_t memoire, int fd)
{
    ge_ds e = {0};
    int r = (int)st_calc_executer(dossier, memoire, &e);
    if (r != 0) (void)!write(fd, st_calc_ligne(&e), strlen(st_calc_ligne(&e)));
    ge_ds_free(&e);
    exit(r); /* et non _exit : OpenSSL rend sa mémoire à la sortie, valgrind la compte */
}

/* Calcule dans un fils ; rend le code de sortie, et dans `ligne` ce que la commande écrirait. */
/* Un fichier de résultat : un dossier de ce nom, posé par un essai, n'en est pas un. */
static bool resultat_ecrit(void)
{
    struct stat s;
    return stat(ch("resultat.json"), &s) == 0 && S_ISREG(s.st_mode);
}

static int executer(uint64_t memoire, char ligne[200])
{
    int t[2];
    ligne[0] = '\0';
    if (pipe(t) != 0) pj_echec("tube");
    fflush(nullptr);
    pid_t p = fork();
    if (p == 0) {
        if (memoire == ST_CALC_MEMOIRE) fils(g_dir, lent() ? UINT64_MAX : memoire, t[1]);
        /* Programme relancé : la mémoire déjà prise par les essais compterait dans une petite limite. */
        char m[24], fd[12];
        snprintf(m, sizeof m, "%llu", (unsigned long long)memoire);
        snprintf(fd, sizeof fd, "%d", t[1]);
        execl("/proc/self/exe", "essai", "fils", g_dir, m, fd, (char *)nullptr);
        _exit(127);
    }
    close(t[1]);
    size_t n = 0;
    for (ssize_t k; n < 199 && (k = read(t[0], ligne + n, 199 - n)) > 0;) n += (size_t)k;
    ligne[n] = '\0';
    close(t[0]);
    int s = -1;
    while (p > 0 && waitpid(p, &s, 0) < 0 && errno == EINTR) {
    }
    const int code = p > 0 && WIFEXITED(s) ? WEXITSTATUS(s) : -1;
    /* Rien ne reste du travail ; un résultat si, et seulement si, un verdict est rendu. */
    VERIFIE(!existe("prepare") && resultat_ecrit() == (code == 0));
    /* Une ligne, un mot de la liste fermée, ni chemin ni nombre. */
    char mot[64];
    if (code == 0)
        VERIFIE(n == 0);
    else
        VERIFIE(sscanf(ligne, "%63s : ", mot) == 1 && st_calc_mot_connu(mot) && !strpbrk(ligne, "/\n0123456789"));
    return code;
}

/* Résultat relu comme le fera le service : 0 ok, 1 à confirmer, 2 refusé ; -1 : autre chose. */
static int calcul(st_calc_resultat *r)
{
    char ligne[200];
    *r = (st_calc_resultat){.verdict = ST_VERDICT_REFUSE};
    int code = executer(ST_CALC_MEMOIRE, ligne);
    if (code != 0) {
        fprintf(stderr, "sortie %d : %s\n", code, ligne);
        return -1;
    }
    if (!st_calc_resultat_lire(g_dir, "essai", st_calc_raison_regle, r) || r->raison_inconnue) return -1;
    return (int)r->verdict;
}

static bool raison(const st_calc_resultat *r, const char *code)
{
    const sj *t = sj_get(r->o, "raisons");
    const char *p;
    size_t n;
    for (size_t k = 0; k < sj_len(t); k++)
        if (sj_as_str(sj_at(t, k), &p, &n) && !strcmp(p, code)) return true;
    return false;
}

static bool vrai(const sj *o, const char *cle)
{
    bool b = false;
    return sj_as_bool(sj_get(o, cle), &b) && b;
}

static double nombre(const sj *o, const char *cle)
{
    double v = NAN;
    (void)sj_as_f64(sj_get(o, cle), &v);
    return v;
}

static bool arp(const sj *o, const char *repere, double p[3])
{
    for (size_t k = 0; k < 3; k++)
        if (!sj_as_f64(sj_at(sj_get(sj_get(o, repere), "arp"), k), &p[k])) return false;
    return true;
}

static double distance(const double a[3], const double b[3])
{
    double d[3];
    ge_sub(a, b, d);
    return ge_norm(d);
}

/* Un refus : la raison attendue, et aucune coordonnée nulle part dans le fichier. */
static void refus(const char *code)
{
    st_calc_resultat r;
    VERIFIE(calcul(&r) == ST_VERDICT_REFUSE && raison(&r, code));
    sj_free(r.o);
    size_t n = 0;
    char *t = st_read_small(ch("resultat.json"), ST_CALC_RESULTAT_MAX, &n);
    if (t) {
        char x[3][24];
        for (size_t k = 0; k < 3; k++) snprintf(x[k], sizeof x[k], "%ld", labs((long)g_v.arp[k]) / 10);
        VERIFIE(!strstr(t, x[0]) && !strstr(t, x[1]) && !strstr(t, x[2]) && !strstr(t, "arp") && !strstr(t, "ecef") && !strstr(t, "llh"));
    }
    free(t);
}

static void demande(const char *a, const char *b) { pj_demande(g_dir, &g_v, a, b); }

/* ---- Journée normale ------------------------------------------------------------------------- */
/* Les mêmes fichiers, entiers, donnés aux seules sources communes : même réponse, à l'arrondi de la
 * lecture du JSON près. */
static void t_entiers(const sj *o)
{
    fflush(nullptr);
    pid_t p = fork();
    if (p == 0) {
        int64_t j;
        mh_survey_products s = {.family = "CODE rapide", .kind = "rapid"};
        char err[MH_CLI_ERR] = "";
        json_t *r = nullptr, *g = nullptr;
        const char *source[2] = {"--obs"};
        /* Seul écart voulu : les époques hors du jour, sans horloge, sont déjà retirées. */
        if (!st_prep_jour(2026, 12, 23, &j) || st_prep_rinex(ch("mesures.rnx"), ch("prep.rnx"), j) != ST_PREP_OK) _exit(2);
        char prep[400];
        snprintf(prep, sizeof prep, "%s", ch("prep.rnx"));
        source[1] = prep;
        const mh_survey_input in = {.tag = "entier", .source = source, .n_source = 2, .starts_at = {.secs = j * 86400},
                                    .ends_at = {.secs = j * 86400 + 86370}, .antenna = PJ_ANTENNE, .has_arp_height = true,
                                    .arp_height_m = PJ_HAUTEUR};
        if (setenv("SURVEY_DIR", g_dir, 1) != 0 || setenv("PPP_ANTEX", ch("antennes.essai"), 1) != 0 ||
            mh_paths_push(&s.sp3, ch("orbites.essai")) != 0 || mh_paths_push(&s.clk, ch("horloges.essai")) != 0 ||
            mh_paths_push(&s.bia, ch("biais.essai")) != 0 ||
            mh_survey_compute(mh_survey_post_direct, nullptr, &in, &s, &r, &g, err, sizeof err) != 0)
            _exit(3);
        double a[3];
        const json_t *v = json_object_get(json_object_get(r, "itrf2020"), "arp");
        bool ok = arp(o, "itrf2020", a);
        for (size_t k = 0; k < 3; k++) ok = ok && fabs(json_number_value(json_array_get(v, k)) - a[k]) < 5e-9;
        for (size_t k = 0; ok && k < 3; k++) {
            double x = NAN;
            ok = sj_as_f64(sj_at(sj_get(o, "sigma_enu"), k), &x) &&
                 fabs(json_number_value(json_array_get(json_object_get(r, "sigma_enu"), k)) - x) < 1e-12;
        }
        _exit(ok ? 0 : 1);
    }
    int s = -1;
    while (p > 0 && waitpid(p, &s, 0) < 0 && errno == EINTR) {
    }
    VERIFIE(p > 0 && WIFEXITED(s) && WEXITSTATUS(s) == 0);
}

/* Réponse enregistrée : mêmes comptes et mêmes raisons, position à 0,01 mm. */
static void t_reference(const char *fichier, const sj *o)
{
    size_t n = 0;
    char *t = st_read_small(fichier, (size_t)1 << 20, &n);
    sj *r = t ? sj_parse(t, n) : nullptr;
    VERIFIE(r != nullptr);
    static const char *const NOMBRES[] = {"solutions", "fixed", "epoch_year", "sans_antenne", "hours"};
    static const char *const TEXTES[] = {"verdict", "repere", "systems", "solution", "raisons", "galileo_non_utilise"};
    for (size_t k = 0; r && k < sizeof NOMBRES / sizeof *NOMBRES; k++) VERIFIE(fabs(nombre(o, NOMBRES[k]) - nombre(r, NOMBRES[k])) < 1e-9);
    for (size_t k = 0; r && k < sizeof TEXTES / sizeof *TEXTES; k++) VERIFIE(sj_get(r, TEXTES[k]) && sj_eq(sj_get(o, TEXTES[k]), sj_get(r, TEXTES[k])));
    static const char *const REPERES[] = {"itrf2020", "etrf2000"};
    for (size_t k = 0; r && k < 2; k++) {
        double a[3], b[3];
        VERIFIE(arp(o, REPERES[k], a) && arp(r, REPERES[k], b) && distance(a, b) < 1e-5);
    }
    static const char *const MESURES[] = {"duree_h", "trou_h", "part_5gps", "part_4gal", "ecart_plan_m", "ecart_haut_m", "moities_plan_m", "moities_haut_m"};
    for (size_t k = 0; r && k < sizeof MESURES / sizeof *MESURES; k++)
        VERIFIE(fabs(nombre(sj_get(o, "mesures_n"), MESURES[k]) - nombre(sj_get(r, "mesures_n"), MESURES[k])) < 2e-5);
    sj_free(r);
    free(t);
}

/* Au-delà d'une minute entre deux époques, le moteur ne suit plus la phase : une journée à 60 s est la plus
 * courte à calculer qui soit acceptée. Les journées à 300 s ne servent qu'à des refus et à des pannes. */
#define ACCEPTABLE 60

static void t_normale(const char *reference)
{
    st_calc_resultat r;
    double a[3], b[3];
    pj_fabriquer(g_dir, &(pj_options){.pas_s = ACCEPTABLE}, &g_v);
    VERIFIE(calcul(&r) == ST_VERDICT_OK);
    if (!r.o) return;
    const char *copie = getenv("ST_ESSAI_REFERENCE");
    if (copie) {
        size_t n;
        char *t = st_read_small(ch("resultat.json"), ST_CALC_RESULTAT_MAX, &n);
        FILE *f = t ? fopen(copie, "wb") : nullptr;
        if (!f || fwrite(t, 1, n, f) != n || fclose(f) != 0) pj_echec(copie);
        free(t);
    }
    /* Position juste, dans les deux repères nommés, sans centre de phase ni repère au sol. */
    VERIFIE(arp(r.o, "itrf2020", a) && distance(a, g_v.arp) < 0.02);
    VERIFIE(arp(r.o, "etrf2000", b) && distance(a, b) > 0.3 && distance(a, b) < 2.0);
    VERIFIE(sj_len(sj_get(r.o, "itrf2020")) == 2 && sj_len(sj_get(r.o, "etrf2000")) == 2);
    /* 24 h UTC : la dernière époque, à 0 h GPS le lendemain, n'a pas servi. */
    VERIFIE(g_v.epoques == 1440 && nombre(r.o, "solutions") <= 1439.0 && nombre(r.o, "solutions") > 1400.0);
    VERIFIE(!vrai(r.o, "galileo_non_utilise") && nombre(r.o, "sans_antenne") == 0.0);
    const char *centre;
    size_t longueur;
    VERIFIE(sj_as_str(sj_get(r.o, "products"), &centre, &longueur) && !strcmp(centre, "ESS"));
    VERIFIE(sj_as_str(sj_get(r.o, "products_kind"), &centre, &longueur) && !strcmp(centre, "rapid"));
    VERIFIE(nombre(r.o, "satellites_with_antenna") > 0);
    t_reference(reference, r.o);
    t_entiers(r.o);
    sj_free(r.o);

    /* Une mesure d’une autre constellation dans une époque ne change aucun résultat. */
    size_t nr, ns;
    char *avant = st_read_small(ch("resultat.json"), ST_CALC_RESULTAT_MAX, &nr);
    char *obs = st_read_small(ch("mesures.rnx"), 64U << 20, &ns);
    char *ep = obs ? strstr(obs, "\n> ") : nullptr;
    char *suite = ep ? strchr(ep + 1, '\n') : nullptr;
    if (!avant || !suite || suite - ep < 36) pj_echec("époque");
    char compte[4];
    memcpy(compte, ep + 33, 3);
    compte[3] = '\0';
    char corrige[4];
    if (snprintf(corrige, sizeof corrige, "%3d", atoi(compte) + 1) != 3) pj_echec("compte");
    memcpy(ep + 33, corrige, 3);
    ge_ds mixte = {0};
    ge_ds_catn(&mixte, obs, (size_t)(suite - obs));
    ge_ds_cat(&mixte, "\nR01  200.00");
    ge_ds_cat(&mixte, suite);
    if (mixte.oom) pj_echec("mémoire");
    pj_ecrire(g_dir, "mesures.rnx", mixte.s, mixte.len);
    ge_ds_free(&mixte);
    char erreur[200];
    VERIFIE(executer(ST_CALC_MEMOIRE, erreur) == ST_SORTIE_VERDICT);
    size_t na;
    char *apres = st_read_small(ch("resultat.json"), ST_CALC_RESULTAT_MAX, &na);
    VERIFIE(apres && nr == na && !memcmp(avant, apres, na));
    memcpy(ep + 33, compte, 3);
    pj_ecrire(g_dir, "mesures.rnx", obs, ns);
    free(obs);
    free(avant);
    free(apres);

    /* La hauteur déclarée ne change pas le bas de l'antenne. Position autonome inconnue : à confirmer. */
    pj_demande(g_dir, &g_v, "\"hauteur_m\":1.5", "\"hauteur_m\":1.6");
    size_t n;
    char *t = st_read_small(ch("demande.json"), ST_CALC_DEMANDE_MAX, &n), *p = t ? strstr(t, "\"autonome_ecef_m\":[") : nullptr;
    char *f = p ? strchr(p, ']') : nullptr;
    if (!f) pj_echec("demande");
    char *conf = strstr(t, "\"antenne_confirmee\":false");
    if (!conf) pj_echec("confirmation");
    memcpy(conf + strlen("\"antenne_confirmee\":"), "true ", 5);
    memset(p + 18, ' ', (size_t)(f + 1 - (p + 18)));
    memcpy(p + 18, "null", 4);
    pj_ecrire(g_dir, "demande.json", t, n);
    free(t);
    VERIFIE(calcul(&r) == ST_VERDICT_CONFIRM && raison(&r, "autonomous_unknown") && sj_len(sj_get(r.o, "raisons")) == 1);
    VERIFIE(arp(r.o, "itrf2020", b) && distance(a, b) < 1e-4);
    sj_free(r.o);
}

/* ---- Ce que la Station sait ------------------------------------------------------------------ */
static void t_station(void)
{
    st_calc_resultat r;
    pj_fabriquer(g_dir, &(pj_options){0}, &g_v);
    demande("\"voisine\":false", "\"voisine\":true");
    refus("neighbour_data");
    char avant[80], apres[80];
    snprintf(avant, sizeof avant, "[%.1f", g_v.arp[0] + 1.0);
    snprintf(apres, sizeof apres, "[%.1f", g_v.arp[0] + 60.0);
    demande(avant, apres);
    refus("far_from_autonomous");
    /* Antenne non déclarée, nulle ou inconnue : la règle le dit, sans calcul. */
    static const char *const SANS[][2] = {{"\"\"", "antenna_missing"}, {"\"ADVNULLANTENNA\"", "antenna_missing"}, {"\"INCONNUE\"", "antenna_not_in_table"}};
    for (size_t k = 0; k < 3; k++) {
        demande("\"ESSAI900.00\"", SANS[k][0]);
        VERIFIE(calcul(&r) == ST_VERDICT_REFUSE && raison(&r, SANS[k][1]) && sj_len(sj_get(r.o, "raisons")) == 1);
        sj_free(r.o);
    }
    /* Antenne réglée autre que celle de l'en-tête : refus, sauf si elle était en place ce jour-là. */
    demande("\"ESSAI900.00\",\"radome\":\"DOME\"", "\"AUTRE123\",\"radome\":\"NONE\"");
    refus("antenna_differs_from_file");
    demande("\"ESSAI900.00\",\"radome\":\"DOME\",\"serie\":\"\",\"hauteur_m\":1.5,\"antenne_confirmee\":false",
            "\"AUTRE123\",\"radome\":\"NONE\",\"serie\":\"\",\"hauteur_m\":1.5,\"antenne_confirmee\":true");
    VERIFIE(calcul(&r) >= 0 && !raison(&r, "antenna_differs_from_file"));
    sj_free(r.o);
}

/* ---- Ce qui sert vraiment au calcul --------------------------------------------------------- */
/* Ajoute `ajout` secondes à l'heure des époques à partir de l'époque `depuis`. */
static void decaler_heures(size_t depuis, double ajout)
{
    size_t n, k = 0;
    char *obs = st_read_small(ch("mesures.rnx"), 64U << 20, &n);
    if (!obs) pj_echec("mesures");
    for (char *p = strstr(obs, "\n> "); p; p = strstr(p + 1, "\n> "), k++) {
        char *sec = p + 19; /* « > 2026 12 23 00 00 » puis les secondes en F11.7 */
        char texte[12];
        if (k < depuis) continue;
        memcpy(texte, sec, 11);
        texte[11] = '\0';
        const int ecrit = snprintf(texte, sizeof texte, "%11.7f", strtod(texte, nullptr) + ajout);
        if (ecrit != 11) pj_echec("heure");
        memcpy(sec, texte, 11);
    }
    pj_ecrire(g_dir, "mesures.rnx", obs, n);
    free(obs);
}

/* Retire les horloges Galileo à partir de l'heure `h`. */
static void horloges_galileo_jusqu_a(int h)
{
    size_t n;
    char *t = st_read_small(ch("horloges.essai"), 64U << 20, &n);
    if (!t) pj_echec("horloges");
    ge_ds d = {0};
    for (const char *p = t, *f; p < t + n; p = f) {
        const char *fin = memchr(p, '\n', (size_t)(t + n - p));
        f = fin ? fin + 1 : t + n;
        /* « AS E01  2026 12 23 HH … » */
        if (f - p > 22 && !memcmp(p, "AS E", 4) && atoi(p + 19) >= h) continue;
        ge_ds_catn(&d, p, (size_t)(f - p));
    }
    if (d.oom) pj_echec("mémoire");
    pj_ecrire(g_dir, "horloges.essai", d.s, d.len);
    ge_ds_free(&d);
    free(t);
}

static void t_employe(void)
{
    st_calc_resultat r;
    /* Une journée à 30 s donne un fichier de plus d'un Mio : la réserve faite pour un hub ne l'arrête pas. */
    pj_fabriquer(g_dir, &(pj_options){.pas_s = 30}, &g_v);
    VERIFIE(calcul(&r) == ST_VERDICT_OK);
    sj_free(r.o);
    /* « Sans radôme » s'écrit « NONE » ou rien : la même antenne. */
    pj_fabriquer(g_dir, &(pj_options){.entete = "AUTRE123"}, &g_v);
    demande("\"ESSAI900.00\",\"radome\":\"DOME\"", "\"AUTRE123\",\"radome\":\"NONE\"");
    VERIFIE(calcul(&r) >= 0 && !raison(&r, "antenna_differs_from_file"));
    sj_free(r.o);
    /* La seconde partie de la journée datée une milliseconde plus tard : elle reste employée. */
    pj_fabriquer(g_dir, &(pj_options){.pas_s = ACCEPTABLE}, &g_v);
    decaler_heures(660, 0.001);
    VERIFIE(calcul(&r) >= 0 && nombre(sj_get(r.o, "mesures_n"), "duree_calcul_h") > 23.9);
    VERIFIE(!sj_get(sj_get(r.o, "mesures_n"), "epochs_off_time"));
    sj_free(r.o);
    /* Plus d'une demi-seconde : écartées, et dit ; la durée se juge sur ce qui sert au calcul. */
    pj_fabriquer(g_dir, &(pj_options){.pas_s = ACCEPTABLE}, &g_v);
    decaler_heures(660, 0.6);
    VERIFIE(calcul(&r) == ST_VERDICT_REFUSE && raison(&r, "too_short") && sj_get(sj_get(r.o, "mesures_n"), "epochs_off_time"));
    sj_free(r.o);
    /* Galileo observé toute la journée, mais corrigé ses trois premières heures seulement : pas de second avis. */
    pj_fabriquer(g_dir, &(pj_options){.pas_s = ACCEPTABLE}, &g_v);
    horloges_galileo_jusqu_a(3);
    VERIFIE(calcul(&r) >= 0 && raison(&r, "no_second_opinion"));
    sj_free(r.o);
}

/* ---- Journées qui ne valent pas -------------------------------------------------------------- */
static void t_journees(void)
{
    st_calc_resultat r;
    double a[3];
    /* E1 et E5b, sans biais E5b dans les produits : calculée en GPS seul, sans second avis. */
    pj_fabriquer(g_dir, &(pj_options){.pas_s = ACCEPTABLE, .e5b = true}, &g_v);
    VERIFIE(calcul(&r) == ST_VERDICT_CONFIRM && vrai(r.o, "galileo_non_utilise") && raison(&r, "no_second_opinion"));
    VERIFIE(arp(r.o, "itrf2020", a) && distance(a, g_v.arp) < 0.03);
    sj_free(r.o);
    pj_fabriquer(g_dir, &(pj_options){.une_frequence = true}, &g_v);
    refus("too_few_dual_gps");
    pj_fabriquer(g_dir, &(pj_options){.heures = 6}, &g_v);
    refus("too_short");
    pj_fabriquer(g_dir, &(pj_options){.pas_s = ACCEPTABLE, .saut_m = 0.10}, &g_v);
    refus("halves_disagree");
    /* Table trop ancienne : à reprendre une fois, puis calcul sans ces satellites, nommés. */
    char ligne[200];
    pj_fabriquer(g_dir, &(pj_options){.sans_antenne = 3}, &g_v);
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_PRODUITS && !strncmp(ligne, "table_antennes_ancienne : ", 26));
    demande("\"table_reprise\":false", "\"table_reprise\":true");
    VERIFIE(calcul(&r) >= 0 && nombre(r.o, "sans_antenne") == 3.0);
    VERIFIE(nombre(sj_get(r.o, "mesures_n"), "satellites_ecartes") == 3.0);
    sj_free(r.o);
}

/* ---- Pannes ---------------------------------------------------------------------------------- */
static int panne;
static const char *borne;
int __real_mh_survey_post_direct(void *, int, char *const [], mh_buf *, char *, size_t);
int __wrap_mh_survey_post_direct(void *, int, char *const [], mh_buf *, char *, size_t);
int __wrap_mh_survey_post_direct(void *ctx, int argc, char *const argv[], mh_buf *buf, char *err, size_t n)
{
    for (int i = 0; panne && i < argc; i++)
        if (!strcmp(argv[i], borne)) {
            if (panne == -1) {
                FILE *f = fopen(argv[argc - 1], "w");
                if (!f || fputs("{", f) < 0 || fclose(f)) pj_echec("résumé incomplet");
                return 0;
            }
            mh_buf_putf(buf, "essai (os error %d)", panne);
            return 1;
        }
    return __real_mh_survey_post_direct(ctx, argc, argv, buf, err, n);
}

static void t_entete(void)
{
    char ligne[200];
    st_calc_resultat r;
    pj_fabriquer(g_dir, &(pj_options){0}, &g_v);
    demande("\"hauteur_m\":1.5", "\"hauteur_m\":1.501");
    refus("antenna_differs_from_file");
    demande("\"hauteur_m\":1.5", "\"hauteur_m\":1.5001");
    VERIFIE(calcul(&r) >= 0 && !raison(&r, "antenna_differs_from_file"));
    sj_free(r.o);
    demande("\"rapide\"", "\"final\"");
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_PRODUITS && strstr(ligne, "famille_produits"));
    pj_fabriquer(g_dir, &(pj_options){.final = true}, &g_v);
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_PRODUITS && strstr(ligne, "famille_produits"));
    pj_fabriquer(g_dir, &(pj_options){.serie = true}, &g_v);
    demande("\"serie\":\"\"", "\"serie\":\"SN002\"");
    refus("antenna_differs_from_file");
    demande("\"serie\":\"\",\"hauteur_m\":1.5,\"antenne_confirmee\":false",
            "\"serie\":\"SN002\",\"hauteur_m\":1.51,\"antenne_confirmee\":true");
    VERIFIE(calcul(&r) >= 0 && !raison(&r, "antenna_differs_from_file"));
    const sj *m = sj_get(r.o, "mesures_n");
    const char *serie;
    size_t n;
    VERIFIE(nombre(m, "hauteur_fichier_m") == 1.5 && vrai(m, "hauteur_differe") && vrai(m, "serie_differe"));
    VERIFIE(sj_as_str(sj_get(m, "serie_fichier"), &serie, &n) && !strcmp(serie, "SN001"));
    sj_free(r.o);
}

static void t_pannes(void)
{
    char ligne[200];
    pj_fabriquer(g_dir, &(pj_options){0}, &g_v);
    demande("\"voisine\":false", "\"voisine\":0");
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_DEMANDE && !strncmp(ligne, "demande_invalide : ", 19));
    demande("mesures.rnx", "absent.rnx");
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_DEMANDE && !strncmp(ligne, "lecture : ", 10));
    demande(PJ_JOUR, "2026-12-22");
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_PRODUITS && !strncmp(ligne, "autre_jour : ", 13));
    demande("\"orbites\":\"orbites.essai\"", "\"orbites\":\"mesures.rnx\"");
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_DEMANDE); /* deux fois le même fichier */
    demande(nullptr, nullptr);
    static const int PANNES[] = {ENOMEM, ENOSPC, EIO, EDQUOT, -1};
    for (size_t i = 0; i < sizeof PANNES / sizeof *PANNES; i++) {
        borne = i % 2 ? "--start" : "--end";
        panne = PANNES[i];
        VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_LIMITE);
    }
    panne = 0;
    /* Un ancien résultat qui ne se retire pas n'est pas un « dossier absent » : le dossier est là. */
    (void)unlink(ch("resultat.json"));
    VERIFIE(mkdir(ch("resultat.json"), 0700) == 0);
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == ST_SORTIE_PANNE);
    VERIFIE(rmdir(ch("resultat.json")) == 0);
    VERIFIE(mkdir(ch("prepare"), 0700) == 0);
    pj_ecrire(g_dir, "prepare/ancien", "x", 1);
    VERIFIE(symlink("../mesures.rnx", ch("prepare/lien")) == 0);
    VERIFIE(executer(ST_CALC_MEMOIRE, ligne) == 0 && existe("mesures.rnx"));
    if (lent()) return;
    /* Mémoire trop petite, à la préparation puis pendant le calcul : code clair, rien ne reste. */
    static const uint64_t MIO[] = {1, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
    size_t n0;
    char *avant = st_read_small(ch("resultat.json"), ST_CALC_RESULTAT_MAX, &n0);
    VERIFIE(avant != nullptr);
    for (size_t k = 0; k < sizeof MIO / sizeof *MIO; k++) {
        const int c = executer(MIO[k] << 20, ligne);
        if (c != ST_SORTIE_LIMITE && c != 0) fprintf(stderr, "%d Mio : sortie %d : %s\n", (int)MIO[k], c, ligne);
        VERIFIE(c == ST_SORTIE_LIMITE || (k > 0 && c == 0));
        if (c) VERIFIE(!strncmp(ligne, "memoire : ", 10));
        else {
            size_t n;
            char *apres = st_read_small(ch("resultat.json"), ST_CALC_RESULTAT_MAX, &n);
            VERIFIE(avant && apres && n == n0 && !memcmp(avant, apres, n));
            free(apres);
        }
    }
    free(avant);
}

/* ---- Règle et repères ------------------------------------------------------------------------ */
static void t_regle(void)
{
    /* Liste fermée : toutes les raisons de la règle, sauf les huit que seul le hub peut rendre. */
    static const char *const HUB[] = {"older_version", "base_archived", "antenna_changed_since", "marker_height_changed",
                                      "too_far_from_base", "antenna_moved_since", "antenna_height_changed", "far_from_base"};
    for (size_t k = 0; k < sizeof HUB / sizeof *HUB; k++) VERIFIE(!st_calc_raison_regle(HUB[k]));
    size_t n = 0;
    for (int k = 0; k < MH_LEVE_N_RAISONS; k++) n += st_calc_raison_regle(mh_leve_raison_code((mh_leve_raison)k));
    VERIFIE(n == MH_LEVE_N_RAISONS - sizeof HUB / sizeof *HUB && !st_calc_raison_regle("autre") && !st_calc_raison_regle(""));
    static const struct {
        const char *ville;
        double lat, lon;
        st_calc_zone z;
    } V[] = {{"Paris", 48.86, 2.35, ST_ZONE_FRANCE}, {"Brest", 48.39, -4.49, ST_ZONE_FRANCE}, {"Lille", 50.63, 3.06, ST_ZONE_FRANCE},
             {"Strasbourg", 48.58, 7.7, ST_ZONE_FRANCE}, {"Nice", 43.70, 7.26, ST_ZONE_FRANCE}, {"Perpignan", 42.69, 2.90, ST_ZONE_FRANCE},
             {"Bayonne", 43.49, -1.47, ST_ZONE_FRANCE}, {"Cherbourg", 49.63, -1.62, ST_ZONE_FRANCE}, {"Grenoble", 45.19, 5.72, ST_ZONE_FRANCE},
             {"Ajaccio", 41.92, 8.74, ST_ZONE_FRANCE}, {"Bastia", 42.70, 9.45, ST_ZONE_FRANCE}, {"Calais", 50.95, 1.86, ST_ZONE_FRANCE},
             {"Bruxelles", 50.85, 4.35, ST_ZONE_EUROPE}, {"Luxembourg", 49.61, 6.13, ST_ZONE_EUROPE}, {"Genève", 46.20, 6.14, ST_ZONE_EUROPE},
             {"Bâle", 47.56, 7.59, ST_ZONE_EUROPE}, {"Sarrebruck", 49.23, 7.0, ST_ZONE_EUROPE}, {"Turin", 45.07, 7.69, ST_ZONE_EUROPE},
             {"Barcelone", 41.39, 2.17, ST_ZONE_EUROPE}, {"Saint-Sébastien", 43.31, -1.98, ST_ZONE_EUROPE}, {"Jersey", 49.19, -2.11, ST_ZONE_EUROPE},
             {"Londres", 51.51, -0.13, ST_ZONE_EUROPE}, {"Sassari", 40.73, 8.56, ST_ZONE_EUROPE}, {"Lisbonne", 38.72, -9.14, ST_ZONE_EUROPE},
             {"Dublin", 53.35, -6.26, ST_ZONE_EUROPE}, {"Tromsø", 69.65, 18.96, ST_ZONE_EUROPE}, {"Varsovie", 52.23, 21.01, ST_ZONE_EUROPE},
             {"Bucarest", 44.43, 26.10, ST_ZONE_EUROPE}, {"Rome", 41.90, 12.50, ST_ZONE_EUROPE}, {"Helsinki", 60.17, 24.94, ST_ZONE_EUROPE},
             {"Saint-Denis", -20.88, 55.45, ST_ZONE_MONDE}, {"Fort-de-France", 14.60, -61.07, ST_ZONE_MONDE}, {"Cayenne", 4.92, -52.31, ST_ZONE_MONDE},
             {"Mamoudzou", -12.78, 45.23, ST_ZONE_MONDE}, {"Nouméa", -22.27, 166.44, ST_ZONE_MONDE}, {"Saint-Pierre", 46.78, -56.18, ST_ZONE_MONDE},
             {"Alger", 36.75, 3.06, ST_ZONE_MONDE}, {"Tunis", 36.81, 10.18, ST_ZONE_MONDE}, {"Tanger", 35.77, -5.80, ST_ZONE_MONDE},
             {"Reykjavik", 64.15, -21.94, ST_ZONE_MONDE}, {"Athènes", 37.98, 23.73, ST_ZONE_MONDE}, {"Istanbul", 41.01, 28.98, ST_ZONE_MONDE},
             {"Las Palmas", 28.12, -15.43, ST_ZONE_MONDE}, {"Montréal", 45.50, -73.57, ST_ZONE_MONDE}};
    for (size_t k = 0; k < sizeof V / sizeof *V; k++) {
        const bool ok = st_calc_zone_de(V[k].lat, V[k].lon) == V[k].z;
        if (!ok) fprintf(stderr, "zone de %s\n", V[k].ville);
        VERIFIE(ok);
    }
    for (int z = 0; z < 3; z++) VERIFIE(strlen(st_calc_repere((st_calc_zone)z)) <= 32);
    VERIFIE(st_calc_zone_de(NAN, NAN) == ST_ZONE_MONDE);
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "fils")) fils(argv[2], strtoull(argv[3], nullptr, 10), atoi(argv[4]));
    if (argc != 4) {
        fputs("usage : test_station_position_calcul <référence> <dossier vide> <autre dossier>\n", stderr);
        return 2;
    }
    g_dir = argv[2];
    t_regle();
    /* Valgrind : une journée refusée après tous les calculs, une sans position ; le reste sous AddressSanitizer. */
    if (getenv("ST_ESSAI_VALGRIND")) {
        pj_fabriquer(g_dir, &(pj_options){0}, &g_v);
        refus("sigma_too_high");
        pj_fabriquer(g_dir, &(pj_options){.une_frequence = true, .heures = 6}, &g_v);
        refus("too_short");
    } else {
        t_normale(argv[1]);
        t_station();
        t_employe();
    t_journees();
        t_entete();
        t_pannes();
    }
    printf("position, calcul : %d vérifications, %d échec(s)\n", essais, echecs);
    return echecs != 0;
}
