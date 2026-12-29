/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Essais du second calcul qui se passent de PRIDE : lecture du « pos_ », comparaison, échange, lancement.
 * Le calcul entier est dans banc/faux_pride.py. */
#define _GNU_SOURCE 1
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "gnss_codec/gc_geo.h"
#include "station/st_pride.h"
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

static const double XYZ[3] = {4231162.32583, -332746.28718, 4745131.15152};

/* Résultat fabriqué ; `saute` : champ omis, `double_` : champ répété. */
static void pos(ge_ds *t, const char *saute, const char *double_, const char *fin)
{
    static const char *const L[][2] = {{"base", "STATION"},
                                       {"Static      10.000000", "POS MODE/PRIORI (meter)"},
                                       {"2026 12  6  0  0  0.00", "OBS FIRST EPOCH"},
                                       {"2026 12  6 23 59 30.00", "OBS LAST EPOCH"},
                                       {"   30.00", "OBS INTERVAL (sec)"},
                                       {"orbites", "SAT ORBIT"},
                                       {"horloges", "SAT CLOCK"},
                                       {"biais", "SAT BIAS"},
                                       {"rotation", "EARTH ROTATION PARAMETERS"},
                                       {"TRM57971.00     NONE", "SITE ANTENNA TYPE"},
                                       {"0.0000 0.0000 2.0431", "SITE ANTENNA E/N/H (meter)"},
                                       {"G  L1   1       0.32      0.77     64.24", "SITE ANTENNA PCO E/N/H (millimeter)"},
                                       {"R  G1   1       0.35      0.70     62.96", "SITE ANTENNA PCO E/N/H (millimeter)"},
                                       {"IGS20_2447", "TABLE ANTEX"},
                                       {"SOLID  POLE OCEAN(Scherneck)", "TIDES"},
                                       {"YES  GPS    49  GAL    40  BDS2    0", "AMB FIXING"},
                                       {"", "END OF HEADER"}};
    t->len = 0;
    for (size_t i = 0; i < sizeof L / sizeof *L; i++)
        for (int k = 0; k < (strcmp(L[i][1], double_) == 0 ? 2 : 1); k++)
            if (strcmp(L[i][1], saute) != 0) st_ds_printf(t, "%-60s%s\n", L[i][0], L[i][1]);
    st_ds_printf(t, "*Name Mjd X\n%s", fin);
}
#define LIGNE_BONNE " base 61380.4998 4231162.32583 -332746.28718 4745131.15152 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836\n"

static void essai_pos(void)
{
    ge_ds t = {0};
    st_pride_pos p;
    pos(&t, "", "", LIGNE_BONNE);
    CHECK(st_pride_pos_lire(t.s, t.len, &p), "fichier complet lu");
    CHECK(p.ecef_m[0] == XYZ[0] && p.ecef_m[2] == XYZ[2] && p.mesures == 50836 && p.fixees[ST_PRIDE_G] == 49 &&
              p.fixees[ST_PRIDE_E] == 40 && p.ambiguites && p.maree_ocean && p.pco_lu[ST_PRIDE_G][0] && !p.pco_lu[ST_PRIDE_G][1] &&
              p.pco_mm[ST_PRIDE_G][0][2] == 64.24 && fabs(p.fin_mjd - 61380.99965) < 1e-5,
          "valeurs lues");
    size_t n = t.len;
    for (size_t k = 0; k + 1 < n; k++)
        if (st_pride_pos_lire(t.s, k, &p) && k < n - 6) { /* le dernier nombre peut perdre des chiffres */
            CHECK(false, "fichier coupé refusé");
            break;
        }
    static const char *const C[] = {"STATION", "SAT CLOCK", "SITE ANTENNA TYPE", "TIDES", "AMB FIXING", "TABLE ANTEX", "END OF HEADER"};
    for (size_t i = 0; i < sizeof C / sizeof *C; i++) {
        pos(&t, C[i], "", LIGNE_BONNE);
        CHECK(!st_pride_pos_lire(t.s, t.len, &p), "champ absent refusé");
        pos(&t, "", C[i], LIGNE_BONNE);
        CHECK(!st_pride_pos_lire(t.s, t.len, &p), "champ répété refusé");
    }
    static const char *const MAL[] = {
        "", LIGNE_BONNE LIGNE_BONNE,
        " autre 61380.4998 4231162.32583 -332746.28718 4745131.15152 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836\n",
        " base 61380.4998 NaN -332746.28718 4745131.15152 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836\n",
        " base 61380.4998 ************* -332746.28718 4745131.15152 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836\n",
        " base 61380.4998 0 0 0 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836\n",
        " base 61390.4998 4231162.32583 -332746.28718 4745131.15152 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836\n",
        " base 61380.4998 4231162.32583 -332746.28718 4745131.15152 0 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836\n",
        " base 61380.4998 4231162.32583 -332746.28718 4745131.15152 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 0\n",
        " base 61380.4998 4231162.32583 -332746.28718 4745131.15152 1E-8 1E-9 1E-8 1E-9 1E-8 1E-9 0.18E+01 50836 7\n"};
    for (size_t i = 0; i < sizeof MAL / sizeof *MAL; i++) {
        pos(&t, "", "", MAL[i]);
        CHECK(!st_pride_pos_lire(t.s, t.len, &p), "position refusée");
    }
    ge_ds_free(&t);
}

static st_pride_nous nous(st_pride_verdict v)
{
    st_pride_nous n = {.verdict = v, .annee = 2026, .mois = 12, .jour = 6, .debut_mjd = 61380, .fin_mjd = 61380.9996, .hauteur_m = 2.0431, .itrf2020 = true};
    snprintf(n.antenne, sizeof n.antenne, "TRM57971.00     NONE");
    memcpy(n.ecef_m, XYZ, sizeof XYZ);
    return n;
}

/* Second calcul à (est, nord, haut) mm du nôtre. */
static st_pride_second second(double e, double n, double u)
{
    st_pride_second s = {.annee = 2026, .mois = 12, .jour = 6, .debut_mjd = 61380, .fin_mjd = 61380.9996, .hauteur_m = 2.0431};
    snprintf(s.antenne, sizeof s.antenne, "TRM57971.00     NONE");
    gc_llh g = gc_ecef_to_llh((gc_ecef){XYZ[0], XYZ[1], XYZ[2]});
    double a = g.lat * M_PI / 180, b = g.lon * M_PI / 180;
    s.ecef_m[0] = XYZ[0] + 1e-3 * (-sin(b) * e - sin(a) * cos(b) * n + cos(a) * cos(b) * u);
    s.ecef_m[1] = XYZ[1] + 1e-3 * (cos(b) * e - sin(a) * sin(b) * n + cos(a) * sin(b) * u);
    s.ecef_m[2] = XYZ[2] + 1e-3 * (cos(a) * n + sin(a) * u);
    return s;
}

static void essai_comparer(void)
{
    static const struct {
        double e, n, u;
        st_pride_avis avis;
        bool grand;
    } T[] = {{0, 0, 0, ST_PRIDE_AVIS_ACCORD, false},     {9.9, 0, 0, ST_PRIDE_AVIS_ACCORD, false},
             {0, -10.1, 0, ST_PRIDE_AVIS_EXAMINER, false}, {7.5, 7.5, 0, ST_PRIDE_AVIS_EXAMINER, false},
             {0, 0, -19.9, ST_PRIDE_AVIS_ACCORD, false},  {0, 0, 20.1, ST_PRIDE_AVIS_EXAMINER, false},
             {0, 0, -51, ST_PRIDE_AVIS_EXAMINER, true},   {0, 51, 0, ST_PRIDE_AVIS_EXAMINER, true}};
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        st_pride_second s = second(T[i].e, T[i].n, T[i].u);
        for (int v = ST_PRIDE_NOUS_ACCEPTE; v <= ST_PRIDE_NOUS_REFUSE; v++) {
            st_pride_nous n = nous((st_pride_verdict)v);
            st_pride_comparaison c = st_pride_comparer(&n, &s);
            CHECK(c.mesure && fabs(c.plat_mm - hypot(T[i].e, T[i].n)) < 0.01 && fabs(c.haut_mm - T[i].u) < 0.01 && c.grand == T[i].grand, "écarts");
            if (v == ST_PRIDE_NOUS_REFUSE)
                CHECK(c.avis == ST_PRIDE_AVIS_REFUSE && c.verdict == ST_PRIDE_NOUS_REFUSE, "notre refus reste, même d'accord");
            else
                CHECK(c.avis == T[i].avis && c.verdict >= n.verdict && c.verdict != ST_PRIDE_NOUS_REFUSE &&
                          (c.avis != ST_PRIDE_AVIS_EXAMINER || c.verdict == ST_PRIDE_NOUS_CONFIRMER),
                      "avis, jamais plus favorable ni refus ajouté");
        }
    }
    /* Absent ou en échec : notre règle, intacte. */
    for (int e = 1; e < ST_PRIDE_N; e++) {
        st_pride_second s = {.err = (st_pride_err)e};
        st_pride_nous n = nous(ST_PRIDE_NOUS_ACCEPTE);
        st_pride_comparaison c = st_pride_comparer(&n, &s);
        CHECK(c.avis == ST_PRIDE_AVIS_SEUL && c.verdict == ST_PRIDE_NOUS_ACCEPTE && !c.mesure, "échec sans effet");
        for (int en = 0; en < 2; en++) {
            ge_ds p = {0};
            st_pride_phrase(&p, &c, &s, en);
            CHECK((p.len == 0) == (e == ST_PRIDE_ABSENT), "phrase d'échec, rien si PRIDE est absent");
            ge_ds_free(&p);
        }
    }
    st_pride_nous n = nous(ST_PRIDE_NOUS_CONFIRMER);
    st_pride_second s = second(0, 0, 0);
    CHECK(st_pride_comparer(&n, nullptr).verdict == ST_PRIDE_NOUS_CONFIRMER, "second absent");
    CHECK(st_pride_comparer(&n, &s).verdict == ST_PRIDE_NOUS_CONFIRMER, "accord : la confirmation demandée reste demandée");
    /* Bas de l'antenne contre repère au sol. */
    n = nous(ST_PRIDE_NOUS_ACCEPTE);
    n.bas_antenne = true;
    s = second(0, 0, -2043.1);
    CHECK(st_pride_comparer(&n, &s).avis == ST_PRIDE_AVIS_ACCORD, "hauteur d'antenne retirée une seule fois");
    /* Jamais comparés : autre jour, session, antenne, hauteur ou repère. */
    s = second(0, 0, 0);
    s.jour = 7;
    CHECK(strcmp(st_pride_comparer(&n, &s).different, "jour") == 0, "autre jour");
    s = second(0, 0, 0);
    s.debut_mjd += 0.1;
    CHECK(st_pride_comparer(&n, &s).avis == ST_PRIDE_AVIS_SEUL, "autre session");
    s = second(0, 0, 0);
    s.antenne[0] = 'X';
    CHECK(st_pride_comparer(&n, &s).avis == ST_PRIDE_AVIS_SEUL, "autre antenne");
    s = second(0, 0, 0);
    s.hauteur_m = 1;
    CHECK(st_pride_comparer(&n, &s).avis == ST_PRIDE_AVIS_SEUL, "autre hauteur");
    s = second(0, 0, 0);
    n.itrf2020 = false;
    CHECK(st_pride_comparer(&n, &s).avis == ST_PRIDE_AVIS_SEUL, "autre repère");
    n = nous(ST_PRIDE_NOUS_ACCEPTE);
    s = second(10.4, 0, -3);
    st_pride_comparaison c = st_pride_comparer(&n, &s);
    ge_ds p = {0};
    st_pride_phrase(&p, &c, &s, false);
    CHECK(p.s && strstr(p.s, "À examiner : 11 mm d'écart à plat, 3 mm en hauteur."), "arrondi vers le haut");
    ge_ds_free(&p);
}

static void ecrire(const char *p, const char *t)
{
    FILE *f = fopen(p, "wb");
    if (!f || fputs(t, f) < 0 || fclose(f) != 0) {
        perror(p);
        exit(1);
    }
}

static void essai_echange(const char *base)
{
    char echange[128], sortie[128], p[256], q[256], srcs[ST_PRIDE_F_N][256];
    const char *s[ST_PRIDE_F_N];
    snprintf(echange, sizeof echange, "%s/echange", base);
    snprintf(sortie, sizeof sortie, "%s/sortie", base);
    CHECK(mkdir(echange, 0755) == 0 && mkdir(sortie, 0755) == 0, "dossiers");
    for (int i = 0; i < ST_PRIDE_F_N; i++) {
        snprintf(srcs[i], sizeof srcs[i], "%s/source-%d", base, i);
        ecrire(srcs[i], "contenu\n");
        s[i] = srcs[i];
    }
    st_pride_demande d = {.id = "demande-1", .annee = 2026, .mois = 12, .jour = 6, .final = true, .antenne = "TRM57971.00", .hauteur_m = 2.0431, .gps_utc_s = 18}, e;
    mode_t masque = umask(077);
    CHECK(st_pride_deposer(echange, &d, s) == ST_PRIDE_OK, "demande déposée");
    size_t n;
    snprintf(p, sizeof p, "%s/demande/demande.json", echange);
    char *t = st_read_small(p, 4096, &n);
    CHECK(t && st_pride_demande_lire(t, n, &e) && strcmp(e.id, d.id) == 0 && e.hauteur_m == d.hauteur_m && e.final, "demande relue");
    free(t);
    struct stat st;
    snprintf(p, sizeof p, "%s/demande/antennes.atx", echange);
    CHECK(stat(p, &st) == 0 && (st.st_mode & 0777) == 0644, "lisible par l'autre compte malgré le masque");
    snprintf(p, sizeof p, "%s/depart", echange);
    CHECK(stat(p, &st) == 0, "départ signalé");
    CHECK(st_pride_arreter(echange), "arrêt demandé");
    snprintf(p, sizeof p, "%s/demande/arret", echange);
    CHECK(stat(p, &st) == 0 && st_pride_arreter(echange), "fichier d'arrêt posé, une fois");
    s[ST_PRIDE_F_MAREE] = nullptr;
    CHECK(st_pride_deposer(echange, &d, s) == ST_PRIDE_OK && stat(p, &st) != 0, "nouvelle demande, sans l'ancien arrêt");
    s[ST_PRIDE_F_ORBITES] = nullptr;
    CHECK(st_pride_deposer(echange, &d, s) == ST_PRIDE_PRODUIT_ABSENT, "orbites absentes");
    snprintf(q, sizeof q, "%s/lien", base);
    CHECK(symlink(srcs[0], q) == 0, "lien");
    s[ST_PRIDE_F_ORBITES] = q;
    CHECK(st_pride_deposer(echange, &d, s) != ST_PRIDE_OK, "lien refusé");
    snprintf(p, sizeof p, "%s/nouvelle", echange);
    CHECK(stat(p, &st) != 0, "aucune demande à moitié faite");
    snprintf(d.id, sizeof d.id, "../x");
    CHECK(st_pride_deposer(echange, &d, s) == ST_PRIDE_DEMANDE, "identifiant refusé");
    umask(masque);

    st_pride_second r;
    snprintf(p, sizeof p, "%s/resultat.json", sortie);
    CHECK(st_pride_relire(sortie, "a", &r) == ST_PRIDE_ATTENTE, "pas encore de réponse");
    ecrire(p, "{\"version\":1,\"id\":\"a\",\"code\":\"produit_absent\"}");
    CHECK(st_pride_relire(sortie, "a", &r) == ST_PRIDE_FAIT && r.err == ST_PRIDE_PRODUIT_ABSENT, "échec relu");
    CHECK(st_pride_relire(sortie, "b", &r) == ST_PRIDE_ATTENTE, "réponse à une autre demande");
    static const char *const MAL[] = {"", "{", "[]", "{\"version\":2,\"id\":\"a\",\"code\":\"ok\"}", "{\"version\":1,\"id\":\"a\",\"code\":\"ok\"}",
                                      "{\"version\":1,\"id\":\"a\",\"code\":\"inconnu\"}"};
    for (size_t i = 0; i < sizeof MAL / sizeof *MAL; i++) {
        ecrire(p, MAL[i]);
        CHECK(st_pride_relire(sortie, "a", &r) == ST_PRIDE_ILLISIBLE && r.err == ST_PRIDE_PANNE, "réponse illisible");
    }
    unlink(p);
    CHECK(symlink(srcs[0], p) == 0 && st_pride_relire(sortie, "a", &r) == ST_PRIDE_ILLISIBLE, "réponse en lien refusée");

    /* Ce que nous écrivons se relit. */
    st_pride_resultat x = {.demande = {.id = "a", .annee = 2026, .mois = 12, .jour = 6, .hauteur_m = 2.0431}, .bilan = {.galileo = true, .maree = true}};
    snprintf(x.bilan.antenne, sizeof x.bilan.antenne, "TRM57971.00     NONE");
    memcpy(x.pos.ecef_m, XYZ, sizeof XYZ);
    x.pos.debut_mjd = 61380;
    x.pos.fin_mjd = 61380.99;
    x.pos.fixees[ST_PRIDE_G] = x.pos.fixees[ST_PRIDE_E] = 10;
    sj *o = st_pride_resultat_json(&x);
    ge_ds j = {0};
    if (o) sj_write(&j, o);
    sj_free(o);
    CHECK(j.s && st_pride_second_lire(j.s, j.len, &r) && !r.err && r.ecef_m[0] == XYZ[0] && !r.gps_seul && !r.sans_maree && r.jour == 6, "résultat relu");
    char *date = j.s ? strstr(j.s, "2026-12-06") : nullptr;
    if (date) memcpy(date, "2026-12-6x", 10);
    CHECK(date && !st_pride_second_lire(j.s, j.len, &r) && r.err, "date de résultat tronquée avec reste");
    ge_ds_free(&j);
}

static void essai_lancer(const char *base)
{
    static const char OUVERT[] = "Inter-|   Receive\n face |bytes\n    lo: 0 0\n  eth0: 1 2\n";
    CHECK(!st_pride_reseau_ferme(OUVERT, sizeof OUVERT - 1) && st_pride_reseau_ferme(OUVERT, 42), "réseau ouvert ou fermé");
    CHECK(!st_pride_compte_separe(0, "/absent"), "root refusé");
    CHECK(!st_pride_compte_separe(64123, "/etc/passwd") && st_pride_compte_separe(64123, "/absent"), "réglages lisibles refusés");
    char sh[] = "/bin/sh", c[] = "-c", dormir[] = "(setsid sleep 30 &) ; sleep 30", sortir[] = "exit 7", journal[128];
    char *envp[] = {nullptr}, *argv[] = {sh, c, dormir, nullptr};
    st_pride_lancement l = {.dossier = base, .argv = argv, .envp = envp, .journal = journal, .arret_fd = -1, .duree_s = 1,
                            .memoire = 600u << 20, .adresses = 1200u << 20, .fichier = 1 << 20};
    snprintf(journal, sizeof journal, "%s/j1", base);
    time_t t = time(nullptr);
    st_pride_err e = st_pride_lancer(&l);
    if (e == ST_PRIDE_ISOLEMENT) {
        puts("espaces de noms refusés par ce système : lancement non essayé");
        return;
    }
    CHECK(e == ST_PRIDE_DUREE && time(nullptr) - t < 10, "durée dépassée");
    snprintf(journal, sizeof journal, "%s/j2", base);
    l.duree_s = 30;
    l.disque_min = UINT64_MAX;
    CHECK(st_pride_lancer(&l) == ST_PRIDE_DISQUE, "disque plein pendant le calcul");
    snprintf(journal, sizeof journal, "%s/j3", base);
    l.disque_min = 0;
    argv[2] = sortir;
    CHECK(st_pride_lancer(&l) == ST_PRIDE_OK, "code de sortie sans valeur");
    CHECK(st_pride_lancer(&l) == ST_PRIDE_PANNE, "journal déjà là : refusé");
    char absent[] = "/absent";
    argv[0] = absent;
    snprintf(journal, sizeof journal, "%s/j4", base);
    CHECK(st_pride_lancer(&l) == ST_PRIDE_PANNE, "programme absent");
}

int main(int argc, char **argv)
{
    char base[] = "/tmp/second-calcul-XXXXXX", cmd[64];
    if (!mkdtemp(base)) return 1;
    essai_pos();
    essai_comparer();
    essai_echange(base);
    /* valgrind ne sait pas suivre des processus dans de nouveaux espaces de noms, ni sous une limite de mémoire. */
    if (argc < 2 || strcmp(argv[1], "--sans-lancement") != 0) essai_lancer(base);
    snprintf(cmd, sizeof cmd, "rm -r %s", base);
    if (system(cmd) != 0) return 1;
    printf("second calcul : %d vérifications, %d échec(s)\n", g_ok, g_ko);
    return g_ko ? 1 : 0;
}
