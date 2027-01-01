/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Position de la base, de demande.json à resultat.json (include/station/st_calcul.h). Le calcul et la
 * règle qui le juge sont ceux du hub (c_port/leve) : ce fichier leur donne ce que seule la Station sait,
 * et choisit ce qui s'écrit. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../leve/leve_adoption_texte.h"
#include "../../leve/leve_calcul.h"
#include "../../leve/ppp_cli.h"
#include "station/st_calcul.h"
#include "../../station/src/st_util.h"

/* Dossier de travail, à côté de la demande : le calcul lit toutes les tables « .atx » voisines de la
 * sienne, elle doit donc y être seule. */
#define PREPARE "prepare"
#define ETIQUETTE "calcul"

/* ==== Jugement ================================================================================ */
bool st_calc_raison_regle(const char *code)
{
    for (int r = 0; code && r < MH_LEVE_N_RAISONS; r++)
        if (*mh_leve_raison_controle((mh_leve_raison)r) && !strcmp(code, mh_leve_raison_code((mh_leve_raison)r))) return true;
    return false;
}

static void juger(const mh_leve_decision *d, const char *codes[MH_LEVE_N_RAISONS], st_calc_avis *a)
{
    for (size_t k = 0; k < d->n; k++) codes[k] = mh_leve_raison_code(d->raisons[k]);
    a->raisons = codes;
    a->n_raisons = d->n;
    a->verdict = d->verdict == MH_LEVE_ACCEPTE        ? ST_VERDICT_OK
                 : d->verdict == MH_LEVE_A_CONFIRMER ? ST_VERDICT_CONFIRM
                                                     : ST_VERDICT_REFUSE;
}

/* Antenne refusée dès la préparation : la règle le dit, et rien d'autre n'a été mesuré. */
static void juger_antenne(const char *nom, const char *codes[MH_LEVE_N_RAISONS], st_calc_avis *a)
{
    mh_leve_mesures m = mh_leve_mesures_vides();
    m.antenne = nom;
    m.antenne_dans_table = MH_LEVE_NON;
    m.satellites_dans_table = MH_LEVE_SANS_OBJET;
    m.satellites_ecartes = 0.0; /* aucun calcul : aucun satellite écarté */
    const mh_leve_decision d = mh_leve_controler(&m);
    mh_leve_decision n1 = {.verdict = MH_LEVE_REFUSE};
    for (size_t k = 0; k < d.n; k++)
        if (!strcmp(mh_leve_raison_controle(d.raisons[k]), "N1")) n1.raisons[n1.n++] = d.raisons[k];
    juger(&n1, codes, a);
}

/* ==== Repères ================================================================================= */
typedef struct {
    double lon, lat;
} sommet;

/* Métropole, dans le sens des aiguilles d'une montre depuis Dunkerque. */
static const sommet FRANCE[] = {
    {2.4, 51.06}, {2.6, 50.85}, {3.1, 50.68}, {3.5, 50.42}, {4.1, 50.2}, {4.1, 49.95}, {4.7, 49.92}, {5.4, 49.55}, {6.1, 49.42},
    {6.6, 49.2}, {7.0, 49.08}, {7.9, 48.98}, {7.72, 48.5}, {7.52, 48.0}, {7.5, 47.65}, {6.9, 47.42}, {6.3, 46.95}, {6.0, 46.5},
    {5.95, 46.27}, {5.95, 46.08}, {6.3, 46.15}, {6.75, 46.3}, {6.85, 45.95}, {6.8, 45.75}, {6.95, 45.35}, {6.6, 45.08}, {6.85, 44.7},
    {6.85, 44.45}, {7.1, 44.15}, {7.45, 44.05}, {7.38, 43.76}, {7.2, 43.5}, {6.3, 42.9}, {4.5, 43.2}, {3.2, 42.9}, {3.15, 42.52},
    {2.4, 42.45}, {1.95, 42.5}, {1.6, 42.68}, {0.7, 42.8}, {-0.3, 42.9}, {-1.2, 43.12}, {-1.65, 43.35}, {-1.8, 43.5}, {-1.4, 45.0},
    {-2.6, 46.6}, {-3.4, 47.2}, {-5.2, 47.8}, {-5.3, 48.6}, {-3.0, 48.95}, {-1.95, 48.75}, {-1.7, 49.2}, {-2.05, 49.7},
    {-1.2, 49.8}, {0.0, 49.8}, {1.3, 50.2}, {1.5, 50.9},
};
static const sommet CORSE[] = {{8.5, 42.6}, {9.3, 43.05}, {9.6, 42.8}, {9.6, 41.9}, {9.25, 41.36}, {8.9, 41.42}, {8.5, 41.9}};
/* Partie stable de l'Europe : ni l'Islande, ni la Grèce, ni la Turquie, ni les îles de l'Atlantique. */
static const sommet EUROPE[] = {
    {-10.8, 36.5}, {-10.8, 55.6}, {-8.0, 61.0}, {3.0, 63.0}, {14.0, 70.0}, {25.0, 71.5}, {31.0, 70.5}, {29.0, 68.0}, {29.5, 66.0},
    {31.0, 62.8}, {27.7, 60.4}, {27.5, 57.5}, {30.0, 55.5}, {24.0, 50.3}, {22.3, 48.2}, {26.5, 48.1}, {28.0, 46.5}, {28.6, 43.6},
    {27.6, 42.2}, {23.0, 41.5}, {20.0, 41.2}, {18.7, 40.0}, {17.2, 38.7}, {15.4, 36.5}, {12.2, 37.0}, {10.8, 37.9}, {8.0, 38.5},
    {2.5, 38.2}, {-1.5, 36.9}, {-5.2, 36.05}, {-6.2, 35.98}, {-9.2, 36.6},
};

static bool dedans(const sommet *s, size_t n, double lon, double lat)
{
    bool d = false;
    for (size_t i = 0, j = n - 1; i < n; j = i++)
        if ((s[i].lat > lat) != (s[j].lat > lat) &&
            lon < (s[j].lon - s[i].lon) * (lat - s[i].lat) / (s[j].lat - s[i].lat) + s[i].lon)
            d = !d;
    return d;
}

st_calc_zone st_calc_zone_de(double lat, double lon)
{
#define DEDANS(p) dedans(p, sizeof p / sizeof *p, lon, lat)
    if (DEDANS(FRANCE) || DEDANS(CORSE)) return ST_ZONE_FRANCE;
    return DEDANS(EUROPE) ? ST_ZONE_EUROPE : ST_ZONE_MONDE;
#undef DEDANS
}

const char *st_calc_repere(st_calc_zone z)
{
    return z == ST_ZONE_FRANCE ? "ETRF2000 (RGF93 v2b)" : z == ST_ZONE_EUROPE ? "ETRF2000" : "ITRF2020";
}

/* ==== Résultat ================================================================================ */
static sj *convertir(const json_t *v)
{
    sj *r;
    switch (json_typeof(v)) {
    case JSON_TRUE:
    case JSON_FALSE: return sj_bool(json_is_true(v));
    case JSON_STRING: return sj_strn(json_string_value(v), json_string_length(v));
    case JSON_REAL: return sj_f64(json_real_value(v));
    case JSON_INTEGER: {
        json_int_t i = json_integer_value(v);
        return i < 0 ? sj_i64(i) : sj_u64((uint64_t)i);
    }
    case JSON_ARRAY:
        r = sj_arr();
        for (size_t k = 0; r && k < json_array_size(v); k++)
            if (!sj_push(r, convertir(json_array_get(v, k)))) {
                sj_free(r);
                r = nullptr;
            }
        return r;
    case JSON_OBJECT: {
        const char *cle;
        json_t *x;
        r = sj_obj();
        json_object_foreach((json_t *)(uintptr_t)v, cle, x)
            if (r && !sj_set(r, cle, convertir(x))) {
                sj_free(r);
                r = nullptr;
            }
        return r;
    }
    case JSON_NULL: break;
    }
    return sj_null();
}

/* Copie des membres nommés, ceux qui existent. */
static bool copier(sj *o, const json_t *de, const char *const *noms, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        const json_t *v = json_object_get(de, noms[k]);
        if (v && !sj_set(o, noms[k], convertir(v))) return false;
    }
    return true;
}
#define COPIER(o, de, noms) copier(o, de, noms, sizeof noms / sizeof *noms)

static bool champs_mesures(void *ctx, sj *o)
{
    const char *cle;
    json_t *v;
    json_object_foreach(json_object_get(ctx, "mesures_n"), cle, v)
        if (!sj_set(o, cle, convertir(v))) return false;
    /* Des mesures écartées pour leur heure ne passent pas sous silence : la phrase du hub, dans les deux langues. */
    size_t k;
    json_array_foreach(json_object_get(ctx, "warnings_text"), k, v)
        if (json_is_string(json_object_get(v, "code")) && !strcmp(json_string_value(json_object_get(v, "code")), "epochs_off_time") &&
            !sj_set(o, "epochs_off_time", convertir(v)))
            return false;
    return true;
}

/* Position du bas de l'antenne, dans un repère. */
static bool position(sj *o, const json_t *res, const char *repere)
{
    static const char *const ARP[] = {"arp", "arp_llh"};
    sj *p = sj_obj();
    if (!p || !COPIER(p, json_object_get(res, repere), ARP) || sj_len(p) != 2) {
        sj_free(p);
        return false;
    }
    return sj_set(o, repere, p);
}

/* Le centre de phase et le repère au sol ne sont pas proposés comme positions : ils n'y sont pas. Des
 * avertissements du hub, seul « epochs_off_time » est gardé (dans les mesures) : les autres parlent de son
 * recalcul, et les raisons disent le reste. */
static bool champs_calcul(void *ctx, sj *o)
{
    static const char *const CHAMPS[] = {
        "epoch_year", "sigma_enu", "solution", "solutions", "fixed", "hours", "products", "products_kind", "systems", "antenna",
        "check_retained_enu", "check_retained_minus_last_enu", "satellites_without_antenna", "satellites_with_antenna"};
    const json_t *res = ctx, *llh = json_object_get(json_object_get(res, "itrf2020"), "arp_llh");
    const st_calc_zone z = st_calc_zone_de(json_number_value(json_array_get(llh, 0)), json_number_value(json_array_get(llh, 1)));
    return position(o, res, "itrf2020") && (z == ST_ZONE_MONDE || position(o, res, "etrf2000")) &&
           sj_set(o, "repere", sj_str(st_calc_repere(z))) && COPIER(o, res, CHAMPS);
}

/* Calcul retenu en GPS seul, ou aucun moment avec assez de satellites Galileo à deux bandes corrigées. */
static bool sans_galileo(const json_t *res)
{
    const char *s = json_string_value(json_object_get(res, "systems"));
    return (s && !strcmp(s, "GPS")) || !(json_number_value(json_object_get(json_object_get(res, "mesures_n"), "part_4gal")) > 0.0);
}

/* ==== Calcul ================================================================================== */
typedef struct {
    const st_calc_demande *d;
    const char *nom;                  /* antenne, avec son radôme */
    char *prepare, *f[ST_PREP_F_N];   /* dossier de travail et fichiers préparés */
} travail;

/* Mots d'un échec du calcul commun : la cause système s'il la donne, jamais son texte, qui cite des fichiers. */
static int panne_systeme(const char *texte)
{
    static const char MARQUE[] = "(os error ";
    const char *p = strstr(texte, MARQUE);
    const long n = p ? strtol(p + sizeof MARQUE - 1, nullptr, 10) : 0;
    return n == ENOMEM || n == ENOSPC || n == EDQUOT || n == EIO ? (int)n : 0;
}

/* Le moteur permet une moitié sans solution. Une panne de ressources ne doit pas passer pour ce cas. */
typedef struct {
    int panne;
    unsigned moities;
} suivi_post;

static int calcul_suivi(void *ctx, int argc, char *const argv[], mh_buf *raison, char *err, size_t el)
{
    suivi_post *s = ctx;
    if (s->panne) return -1;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--end")) s->moities |= 1U;
        if (!strcmp(argv[i], "--start")) s->moities |= 2U;
    }
    errno = 0;
    int r = mh_survey_post_direct(nullptr, argc, argv, raison, err, el);
    if (r != 0) {
        const int e = errno;
        s->panne = r > 0 && raison->data ? panne_systeme(raison->data) : 0;
        if (!s->panne && (e == ENOMEM || e == ENOSPC || e == EDQUOT || e == EIO)) s->panne = e;
    }
    return r;
}

static st_calc_sortie calcul_echec(int n, ge_ds *err)
{
    st_prep_err e = n == ENOMEM ? ST_PREP_MEMOIRE : n == ENOSPC || n == EDQUOT ? ST_PREP_PLACE : n == EIO ? ST_PREP_ECRITURE : ST_PREP_OK;
    if (e == ST_PREP_OK) {
        st_calc_ligne_erreur(err, ST_MOT_CALCUL, "le calcul n'a pas donné de position");
        return ST_SORTIE_PANNE;
    }
    st_calc_ligne_prep(err, e);
    return ST_SORTIE_LIMITE;
}

/* Le calcul commun écrit ses notes sur la sortie d'erreur, qui ne doit porter qu'une ligne : elle est coupée. */
static int silence(void)
{
    (void)fflush(stderr);
    int garde = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3), nul = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (nul >= 0) (void)dup2(nul, STDERR_FILENO);
    if (nul >= 0) close(nul);
    return garde;
}

static void parole(int garde)
{
    (void)fflush(stderr);
    if (garde < 0) return;
    (void)dup2(garde, STDERR_FILENO);
    close(garde);
}

/* Pas de position : les mesures seules peuvent suffire à refuser la journée (une seule fréquence, trop
 * courte…). Faux : elles n'y suffisent pas, c'est donc une panne. */
static bool mesures_seules(const travail *t, const mh_survey_input *in, const mh_survey_products *p, json_t **res)
{
    char err[MH_CLI_ERR] = "";
    char *atx = t->f[ST_PREP_F_ANTENNES];
    const char *obs = t->f[ST_PREP_F_RINEX];
    const mh_paths tables = {.v = &atx, .n = 1, .cap = 1};
    const mh_leve_entrees e = {.obs = &obs, .n_obs = 1, .sp3 = &p->sp3, .clk = &p->clk, .bia = &p->bia, .atx = &tables,
                               .antenne = t->nom, .max = 2880};
    mh_leve_mesures m = mh_leve_mesures_vides();
    if (mh_leve_mesurer(&e, &m, err, sizeof err) != 0) return false;
    size_t n = 0;
    mh_survey_day *j = mh_survey_days(in->starts_at, in->ends_at, &n);
    for (size_t k = 0; j && k < n; k++) mh_leve_jours_ajouter(&m.jour, j[k].year * 1000 + (int32_t)j[k].doy);
    free(j);
    m.antenne = t->nom;
    m.satellites_dans_table = MH_LEVE_OUI; /* st_prep_antennes l'a vérifié */
    m.antenne_confirmee = in->antenne_confirmee;
    m.voisine = in->voisine;
    m.autonome = in->autonome;
    m.moyenne_retenue = MH_LEVE_NON; /* aucune position */
    *res = json_pack("{s:o}", "mesures_n", mh_leve_mesures_json(&m, MH_LEVE_CLES_TOUTES));
    /* Refusé par ce qui est mesuré : une valeur inconnue faute de calcul ne fait que demander une confirmation. */
    return *res && mh_leve_controler(&m).verdict == MH_LEVE_REFUSE;
}

/* Le moteur retire un résumé aussitôt relu. Un reste signale une lecture interrompue. */
static bool resume_inacheve(const travail *t)
{
    static const char *const noms[] = {"leve-" ETIQUETTE "-GE-1.json", "leve-" ETIQUETTE "-GE-2.json",
                                       "leve-" ETIQUETTE "-G-1.json", "leve-" ETIQUETTE "-G-2.json"};
    int fd = open(t->prepare, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return true;
    bool reste = false;
    struct stat s;
    for (size_t i = 0; !reste && i < sizeof noms / sizeof *noms; i++)
        reste = fstatat(fd, noms[i], &s, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT;
    close(fd);
    return reste;
}

static st_calc_sortie calculer(const travail *t, const st_prep_bilan *b, st_calc_avis *a, const char *codes[MH_LEVE_N_RAISONS],
                               json_t **res, ge_ds *err)
{
    const st_calc_demande *d = t->d;
    const char *source[2] = {"--obs", t->f[ST_PREP_F_RINEX]};
    const mh_survey_input in = {
        .tag = ETIQUETTE, .source = source, .n_source = 2,
        /* Journée des produits, en temps GPS ; la dernière époque à 30 s est à 23:59:30. */
        .starts_at = {.secs = d->jour * 86400}, .ends_at = {.secs = d->jour * 86400 + 86370},
        .antenna = t->nom, .has_arp_height = true, .arp_height_m = d->hauteur_m, .controles = true,
        .antenne_confirmee = d->antenne_confirmee ? MH_LEVE_OUI : MH_LEVE_NON,
        .voisine = d->voisine ? MH_LEVE_OUI : MH_LEVE_NON,
        .autonome = d->autonome ? MH_LEVE_OUI : MH_LEVE_INCONNU,
        .autonome_ecef = {d->autonome_ecef_m[0], d->autonome_ecef_m[1], d->autonome_ecef_m[2]},
    };
    mh_survey_products p = {.family = b->orbites.centre, .kind = "unknown"};
    json_t *principal = nullptr;
    char texte[MH_CLI_ERR] = "";
    st_calc_sortie r = ST_SORTIE_VERDICT;
    if (setenv("SURVEY_DIR", t->prepare, 1) != 0 || setenv("PPP_ANTEX", t->f[ST_PREP_F_ANTENNES], 1) != 0 ||
        mh_paths_push(&p.sp3, t->f[ST_PREP_F_ORBITES]) != 0 || mh_paths_push(&p.clk, t->f[ST_PREP_F_HORLOGES]) != 0 ||
        mh_paths_push(&p.bia, t->f[ST_PREP_F_BIAIS]) != 0) {
        mh_survey_products_free(&p);
        st_calc_ligne_prep(err, ST_PREP_MEMOIRE);
        return ST_SORTIE_LIMITE;
    }
    int garde = silence();
    suivi_post suivi = {0};
    const bool fait = mh_survey_compute(calcul_suivi, &suivi, &in, &p, res, &principal, texte, sizeof texte) == 0;
    const bool manque = suivi.panne || (!fait && strstr(texte, "(os error "));
    const bool refus = !fait && !manque && mesures_seules(t, &in, &p, res);
    parole(garde);
    json_t *avec = json_object_get(principal, "satellites_with_antenna");
    if (fait && avec && json_object_set(*res, "satellites_with_antenna", avec)) suivi.panne = ENOMEM;
    json_decref(principal);
    mh_survey_products_free(&p);
    if (suivi.panne) return calcul_echec(suivi.panne, err);
    if (fait && resume_inacheve(t)) return calcul_echec(EIO, err);
    if (!fait && !refus) {
        r = calcul_echec(panne_systeme(texte), err);
    } else {
        const mh_leve_mesures m = mh_leve_lire(*res);
        const mh_leve_famille familles[] = {m.famille_orbites, m.famille_horloges, m.famille_biais};
        const char *genre = "unknown";
        for (size_t i = 0; i < sizeof familles / sizeof *familles; i++) {
            if (familles[i] == MH_LEVE_FAMILLE_INCONNUE) continue;
            if (familles[i] != (d->final ? MH_LEVE_FINAL : MH_LEVE_RAPIDE)) {
                st_calc_ligne_erreur(err, ST_MOT_FAMILLE, "la famille lue ne correspond pas à la demande");
                return ST_SORTIE_PRODUITS;
            }
            genre = d->final ? "final" : "rapid";
        }
        if (fait && json_object_set_new(*res, "products_kind", json_string(genre))) return calcul_echec(ENOMEM, err);
        if (fait && json_number_value(json_object_get(*res, "solutions")) > 0 && suivi.moities != 3U)
            return calcul_echec(ENOMEM, err);
        const mh_leve_decision dec = mh_leve_controler(&m);
        juger(&dec, codes, a);
        a->sans_antenne = st_prep_sans_antenne(b);
        a->galileo_non_utilise = fait && sans_galileo(*res);
        a->mesures = champs_mesures;
        a->calcul = champs_calcul;
        a->ctx = *res;
    }
    return r;
}

/* ==== Ensemble ================================================================================ */
static char *chemin(const char *dossier, const char *nom)
{
    ge_ds s = {0};
    st_ds_printf(&s, "%s/%s", dossier, nom);
    return st_ds_take(&s);
}

/* Ce que ce programme a pu laisser dans son dossier de travail, et rien d'autre. */
static void ranger(const travail *t)
{
    static const char *const CALCULS[] = {"GE", "GE-1", "GE-2", "G", "G-1", "G-2", "mesures"};
    if (!t->prepare) return;
    for (size_t k = 0; k < ST_PREP_F_N; k++)
        if (t->f[k]) (void)unlink(t->f[k]);
    for (size_t k = 0; k < sizeof CALCULS / sizeof *CALCULS; k++) {
        ge_ds s = {0};
        st_ds_printf(&s, "%s/leve-" ETIQUETTE "-%s.json", t->prepare, CALCULS[k]);
        if (!s.oom) (void)unlink(s.s);
        ge_ds_free(&s);
    }
    (void)rmdir(t->prepare);
}

static st_calc_sortie dans_travail(const char *dossier, const st_calc_demande *d, travail *t, const char *const source[ST_PREP_F_N],
                                   ge_ds *err)
{
    char nom[48];
    st_prep_demande p;
    st_prep_bilan b;
    const char *codes[MH_LEVE_N_RAISONS];
    st_calc_avis a = {.verdict = ST_VERDICT_REFUSE};
    json_t *res = nullptr;
    st_calc_demande_prep(d, source, t->prepare, nom, &p);
    t->nom = nom;
    st_prep_err e = st_prep_tout(&p, &b);
    st_calc_sortie r = st_calc_sortie_prep(e, b.quoi);
    if (e == ST_PREP_ANTENNE)
        juger_antenne(nom, codes, &a);
    else if (e != ST_PREP_OK)
        st_calc_ligne_prep(err, e);
    else {
        a.entete = &b;
        a.hauteur_differe = b.hauteur_lue && fabs(d->hauteur_m - b.hauteur_m) > 0.0001 + 1e-12;
        a.serie_differe = b.serie[0] && strcmp(d->serie, b.serie) != 0;
        if (!d->antenne_confirmee && (a.hauteur_differe || a.serie_differe)) {
            codes[0] = mh_leve_raison_code(MH_LEVE_REGLAGE_DIFFERENT);
            a.raisons = codes;
            a.n_raisons = 1;
        } else {
            r = calculer(t, &b, &a, codes, &res, err);
        }
    }
    if (r == ST_SORTIE_VERDICT && (r = st_calc_resultat_ecrire(dossier, d, &a)) != ST_SORTIE_VERDICT)
        st_calc_ligne_erreur(err, ST_MOT_RESULTAT, "le résultat ne s'écrit pas");
    json_decref(res);
    return r;
}

/* Retirer seulement les restes du calcul précédent. Aucun parcours de sous-dossier ni de lien.
 * `absent` : le dossier lui-même n'existe pas. */
static bool reprendre(const char *dossier, bool *absent)
{
    int racine = open(dossier, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    *absent = racine < 0 && errno == ENOENT;
    if (racine < 0) return false;
    bool ok = unlinkat(racine, ST_CALC_RESULTAT, 0) == 0 || errno == ENOENT;
    int fd = openat(racine, PREPARE, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        ok = ok && errno == ENOENT;
    } else {
        DIR *dir = fdopendir(fd);
        if (!dir) {
            close(fd);
            ok = false;
        } else {
            while (ok) {
                errno = 0;
                struct dirent *v = readdir(dir);
                if (!v) {
                    ok = errno == 0;
                    break;
                }
                const char *nom = v->d_name;
                if (!strcmp(nom, ".") || !strcmp(nom, "..")) continue;
                struct stat st;
                ok = fstatat(fd, nom, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
                     (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) && unlinkat(fd, nom, 0) == 0;
            }
            if (closedir(dir)) ok = false;
        }
        if (ok) ok = unlinkat(racine, PREPARE, AT_REMOVEDIR) == 0;
    }
    close(racine);
    return ok;
}

st_calc_sortie st_calc_executer(const char *dossier, uint64_t memoire, ge_ds *err)
{
    bool absent;
    if (!reprendre(dossier, &absent)) {
        if (absent) {
            st_calc_ligne_erreur(err, ST_MOT_DEMANDE, "dossier absent");
            return ST_SORTIE_DEMANDE;
        }
        st_calc_ligne_prep(err, ST_PREP_ECRITURE);
        return ST_SORTIE_PANNE;
    }
    uint64_t libre;
    if (memoire == ST_CALC_MEMOIRE && (!st_calc_memoire_libre(&libre) || libre < ST_CALC_MEMOIRE_LIBRE))
        return calcul_echec(ENOMEM, err);
    if (!st_calc_limites(memoire, nullptr)) {
        st_calc_ligne_erreur(err, ST_MOT_LIMITE, "la mémoire du calcul ne se borne pas");
        return ST_SORTIE_LIMITE;
    }
    st_calc_demande d;
    st_calc_sortie r = st_calc_demande_lire(dossier, &d, err);
    if (r != ST_SORTIE_VERDICT) return r;
    travail t = {.d = &d, .prepare = chemin(dossier, PREPARE)};
    char *source[ST_PREP_F_N] = {nullptr};
    bool ok = t.prepare;
    for (size_t k = 0; k < ST_PREP_F_N; k++) {
        source[k] = chemin(dossier, d.fichiers[k]);
        t.f[k] = t.prepare ? chemin(t.prepare, st_prep_nom((st_prep_quoi)k)) : nullptr;
        ok = ok && source[k] && t.f[k];
    }
    struct stat s;
    if (!ok) {
        st_calc_ligne_prep(err, ST_PREP_MEMOIRE);
        r = ST_SORTIE_LIMITE;
    } else if (mkdir(t.prepare, 0700) != 0 || lstat(t.prepare, &s) != 0 || !S_ISDIR(s.st_mode)) {
        st_calc_ligne_prep(err, ST_PREP_ECRITURE);
        r = ST_SORTIE_PANNE;
    } else {
        r = dans_travail(dossier, &d, &t, (const char *const *)source, err);
        ranger(&t);
    }
    for (size_t k = 0; k < ST_PREP_F_N; k++) {
        free(source[k]);
        free(t.f[k]);
    }
    free(t.prepare);
    return r;
}

const char *st_calc_ligne(const ge_ds *err)
{
    return err->s && !err->oom ? err->s : "memoire : la mémoire manque";
}

int st_calc_commande(const char *dossier)
{
    ge_ds err = {0};
    st_calc_sortie r = st_calc_executer(dossier, ST_CALC_MEMOIRE, &err);
    if (r != ST_SORTIE_VERDICT) fprintf(stderr, "%s\n", st_calc_ligne(&err));
    ge_ds_free(&err);
    return (int)r;
}
