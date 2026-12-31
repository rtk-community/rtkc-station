/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Suivi du calcul de position (include/station/st_suivi.h). */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_time.h"
#include "station/st_files.h"
#include "station/st_suivi.h"
#include "../../station/src/st_util.h"

#define MIN_MS (60LL * 1000)
#define H_MS (60 * MIN_MS)
#define J_MS (24 * H_MS)
#define FINAL_DEBUT_J 6
#define FINAL_FIN_J 21
#define MESURES_J 25
#define TABLE_J 60
#define REMISES_MAX 3
#define REFUS_MAX 2
#define ESSAIS_MAX 2
#define MS_MAX ((uint64_t)1 << 53) /* entiers exacts pour la page */

/* ==== Noms et textes ========================================================================== */
static const char *const ETAPES[ST_ETAPE_N] = {"inactif", "attente_fichier", "attente_produits", "telechargement", "calcul",
                                               "controle", "pret", "refuse", "echec"};
static const char *const CTRLS[ST_CTRL_N] = {"absent", "en_cours", "accord", "ecart", "echec"};
static const char *const VISE[2] = {"rapide", "final"};

const char *st_suivi_etape_nom(st_suivi_etape e) { return (unsigned)e < ST_ETAPE_N ? ETAPES[e] : ""; }
const char *st_suivi_ctrl_nom(st_suivi_ctrl c) { return (unsigned)c < ST_CTRL_N ? CTRLS[c] : ""; }

const char *st_suivi_issue_code(st_prod_issue i)
{
    static const char *const C[ST_PROD_N] = {
        [ST_PROD_OK] = "", [ST_PROD_ABSENT] = "produits_absents", [ST_PROD_REFUSE] = "acces_refuse",
        [ST_PROD_SERVEUR] = "serveur_en_panne", [ST_PROD_REDIRIGE] = "redirection_refusee", [ST_PROD_RESEAU] = "reseau",
        [ST_PROD_ABIME] = "fichier_abime", [ST_PROD_TROP_GROS] = "fichier_trop_gros", [ST_PROD_MELANGE] = "lot_melange",
        [ST_PROD_SANS_PLACE] = "place_insuffisante", [ST_PROD_DISQUE] = "disque", [ST_PROD_INTERNE] = "panne"};
    return (unsigned)i < ST_PROD_N ? C[i] : "panne";
}

const char *st_suivi_raison_texte(const char *code, bool anglais)
{
    static const struct {
        const char *code, *fr, *en;
    } T[] = {
        {"produits_absents", "Les données précises ne sont pas encore publiées.", "Precise data is not published yet."},
        {"acces_refuse", "Le serveur des données précises refuse la demande.", "The precise data server refuses the request."},
        {"serveur_en_panne", "Le serveur des données précises ne répond pas comme prévu.",
         "The precise data server does not answer as expected."},
        {"redirection_refusee", "Le serveur renvoie vers une adresse non sûre. Rien n’a été téléchargé de là.",
         "The server redirects to an unsafe address. Nothing was downloaded from there."},
        {"reseau", "Le serveur des données précises est injoignable.", "The precise data server cannot be reached."},
        {"fichier_abime", "Un fichier reçu est incomplet ou abîmé.", "A received file is incomplete or damaged."},
        {"fichier_trop_gros", "Un fichier reçu est trop gros pour être le bon.", "A received file is too large to be the right one."},
        {"lot_melange", "Les fichiers reçus n’ont pas été publiés ensemble.", "The received files were not published together."},
        {"place_insuffisante", "Il n’y a plus assez de place sur la carte.", "There is not enough space left on the card."},
        {"disque", "L’écriture sur la carte a échoué.", "Writing to the card failed."},
        {"memoire", "Cette carte n’a pas assez de mémoire libre pour ce calcul.",
         "This board does not have enough free memory for this computation."},
        {"diffusion", "La diffusion des corrections passe d’abord.", "Sending corrections comes first."},
        {"coupures", "Le calcul a été coupé deux fois de suite. Il ne repart pas seul.",
         "The computation was cut short twice in a row. It does not restart by itself."},
        {"duree", "Le calcul a duré trop longtemps.", "The computation took too long."},
        {"raison_inconnue", "Ce résultat vient d’une autre version du programme. Relancez le calcul.",
         "This result comes from another version of the program. Run the computation again."},
        {"mesures_absentes", "La copie de la journée de mesures a disparu.", "The copy of the day of measurements is gone."},
        {"panne", "Le calcul s’est arrêté sur une panne.", "The computation stopped on a failure."},
        {"journee_incomplete", "La journée enregistrée n’est pas complète. La Station attend la suivante.",
         "The recorded day is not complete. The Station waits for the next one."},
        {"journee_trop_courte", "La dernière journée comptait moins de 12 h de mesures. La Station attend la suivante.",
         "The last day had less than 12 h of measurements. The Station waits for the next one."},
        {"journee_trop_grosse", "La journée enregistrée est trop grosse pour être lue : elle est écartée.",
         "The recorded day is too large to be read: it is discarded."},
        {"extrait", "La journée enregistrée n’a pas pu être lue.", "The recorded day could not be read."},
        {"journee_absente", "Aucune journée complète n’a été enregistrée.", "No complete day has been recorded."},
        {"enregistrement_absent", "L’enregistrement quotidien des mesures n’existe plus.", "The daily recording of the measurements is gone."},
        {"demande", "La demande de calcul a été refusée. Relancez le calcul.",
         "The computation request was rejected. Run the computation again."},
    };
    for (size_t k = 0; code && k < sizeof T / sizeof *T; k++)
        if (!strcmp(code, T[k].code)) return anglais ? T[k].en : T[k].fr;
    return nullptr;
}

/* ==== Petits contrôles ======================================================================== */
static bool code_simple(const char *c)
{
    return *c && strlen(c) <= 64 && c[strspn(c, "abcdefghijklmnopqrstuvwxyz0123456789_")] == '\0';
}

static bool nom_simple(const char *s)
{
    if (!*s || *s == '.') return false;
    return s[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")] == '\0';
}

/* Texte affichable : UTF-8, sans caractère de commande. */
static bool affichable(const char *s)
{
    for (const char *p = s; *p; p++)
        if ((unsigned char)*p < ' ' || *p == 0x7f) return false;
    return ge_utf8_valid(s, strlen(s));
}

static bool visible(const char *s, bool mot)
{
    for (const char *p = s; *p; p++)
        if (*p < (mot ? '!' : ' ') || *p > '~') return false;
    return true;
}

static bool hex64(const char *s) { return strlen(s) == 64 && s[strspn(s, "0123456789abcdef")] == '\0'; }

static bool fichier_ok(const st_prod_fichier *f)
{
    return nom_simple(f->nom) && !strncmp(f->adresse, "https://", 8) && visible(f->adresse, true) && f->taille > 0 &&
           f->taille < MS_MAX && f->date_ms >= 0 && f->recu_ms > 0 && hex64(f->sha256);
}

static bool lot_vide(const st_prod_fichier f[ST_PROD_LOT])
{
    for (size_t k = 0; k < ST_PROD_LOT; k++)
        if (f[k].nom[0]) return false;
    return true;
}

static bool lot_ok(const st_prod_fichier f[ST_PROD_LOT])
{
    for (size_t k = 0; k < ST_PROD_LOT; k++)
        if (!fichier_ok(&f[k])) return false;
    return true;
}

static bool xyz_ok(const double v[3], double max)
{
    for (size_t k = 0; k < 3; k++)
        if (!(fabs(v[k]) < max)) return false;
    return true;
}

static bool saisie_ok(const st_suivi_saisie *s)
{
    return visible(s->antenne, true) && visible(s->radome, true) && visible(s->serie, false) && affichable(s->recepteur) &&
           s->hauteur_m >= 0.0 && s->hauteur_m <= GC_MAX_ANTENNA_HEIGHT_M;
}

static bool provenance_ok(const st_suivi_provenance *p)
{
    return (unsigned)p->voisine <= ST_VOISINE_OUI && (!p->autonome || xyz_ok(p->autonome_ecef_m, 1e7));
}

static bool position_ok(const st_suivi_position *p)
{
    return xyz_ok(p->ecef_m, 1e7) && affichable(p->repere) && affichable(p->origine) && (!p->pco || xyz_ok(p->pco_mm, 1e4));
}

static bool jour_ok(int64_t j)
{
    int64_t a;
    uint32_t m, d;
    if (j < 0 || j > 100000) return false;
    ge_civil_from_days(j, &a, &m, &d);
    int64_t v;
    return st_prep_jour((int)a, m, d, &v);
}

static int verdict_de(const sj *r)
{
    const char *p;
    size_t n;
    if (!r || !sj_as_str(sj_get(r, "verdict"), &p, &n)) return ST_VERDICT_REFUSE;
    return !strcmp(p, "ok") ? ST_VERDICT_OK : !strcmp(p, "confirm") ? ST_VERDICT_CONFIRM : ST_VERDICT_REFUSE;
}

bool st_suivi_accepte(const st_suivi *e, int quel) { return e->resultat[quel] && verdict_de(e->resultat[quel]) != ST_VERDICT_REFUSE; }
static bool accepte(const st_suivi *e) { return st_suivi_accepte(e, ST_RAPIDE) || st_suivi_accepte(e, ST_FINAL); }

static st_suivi_ctrl juger(double plat, double haut)
{
    return plat <= ST_CTRL_PLAT_M && haut <= ST_CTRL_HAUT_M ? ST_CTRL_ACCORD : ST_CTRL_ECART;
}

static bool controle_ok(const st_suivi *e, int quel)
{
    const st_suivi_controle *c = &e->controle[quel];
    switch (c->etat) {
    case ST_CTRL_ABSENT: return true;
    case ST_CTRL_EN_COURS: return e->etape == ST_ETAPE_CONTROLE && quel == (int)e->vise_final;
    case ST_CTRL_ACCORD:
    case ST_CTRL_ECART:
        if (!(c->plat_m >= 0.0 && c->haut_m >= 0.0 && isfinite(c->plat_m) && isfinite(c->haut_m)) ||
            c->etat != juger(c->plat_m, c->haut_m))
            return false;
        return st_suivi_accepte(e, quel);
    case ST_CTRL_ECHEC: return st_suivi_accepte(e, quel);
    case ST_CTRL_N: break;
    }
    return false;
}

/* L'étape et le reste disent la même chose. */
static bool coherent(const st_suivi *e)
{
    if ((unsigned)e->etape >= ST_ETAPE_N || e->depuis_ms < 0 || e->prochain_ms < 0 || e->retenu_ms < 0) return false;
    if (e->table.nom[0] && (!fichier_ok(&e->table) || strcmp(e->table.nom, ST_PROD_TABLE) != 0)) return false;
    if (e->raison[0] && !code_simple(e->raison)) return false;
    if (e->applique.est && (!nom_simple(e->applique.id) || e->applique.date_ms <= 0 || !position_ok(&e->applique.apres) ||
                            (e->applique.a_avant && !position_ok(&e->applique.avant))))
        return false;
    if (e->etape == ST_ETAPE_INACTIF) {
        return !e->id[0] && !e->pipeline[0] && !e->jour && !e->prochain_ms && !e->essais && !e->remises && !e->refus &&
               !e->retenu_ms && !e->raison[0] && !e->vise_final && !e->produits_repris && !e->table_reprise &&
               !e->options.final && !e->options.arreter_apres && !e->options.sortie[0] && !e->saisie.antenne[0] &&
               !e->saisie.radome[0] && !e->saisie.serie[0] && !e->saisie.recepteur[0] && e->saisie.hauteur_m == 0.0 &&
               !e->saisie.antenne_confirmee && e->provenance.voisine == ST_VOISINE_INCONNU && !e->provenance.autonome &&
               lot_vide(e->produits[0]) && lot_vide(e->produits[1]) && !e->resultat[0] && !e->resultat[1] &&
               e->controle[0].etat == ST_CTRL_ABSENT && e->controle[1].etat == ST_CTRL_ABSENT && !e->raison_pride[0][0] &&
               !e->raison_pride[1][0];
    }
    if (!nom_simple(e->id) || !nom_simple(e->pipeline) || !jour_ok(e->jour) || !saisie_ok(&e->saisie) ||
        !provenance_ok(&e->provenance) || !affichable(e->options.sortie) || e->options.arreter_apres != (e->options.sortie[0] != 0))
        return false;
    for (int k = 0; k < 2; k++)
        if ((!lot_vide(e->produits[k]) && !lot_ok(e->produits[k])) || !controle_ok(e, k) ||
            (e->raison_pride[k][0] && !code_simple(e->raison_pride[k])))
            return false;
    bool a = accepte(e);
    switch (e->etape) {
    case ST_ETAPE_ATTENTE_FICHIER: return !a && !e->prochain_ms;
    case ST_ETAPE_ATTENTE_PRODUITS: return !a && e->prochain_ms > 0;
    case ST_ETAPE_TELECHARGEMENT: return true;
    case ST_ETAPE_CALCUL: return e->essais > 0 && e->table.nom[0] && lot_ok(e->produits[e->vise_final]);
    case ST_ETAPE_CONTROLE: return a && (e->controle[0].etat == ST_CTRL_EN_COURS || e->controle[1].etat == ST_CTRL_EN_COURS);
    case ST_ETAPE_PRET: return a;
    case ST_ETAPE_REFUSE:
    case ST_ETAPE_ECHEC: return !a && e->raison[0] && !e->prochain_ms;
    case ST_ETAPE_INACTIF:
    case ST_ETAPE_N: break;
    }
    return false;
}

/* ==== Heures ================================================================================== */
static int64_t jour_ms(int64_t jour, int n) { return (jour + n) * J_MS; }

int64_t st_suivi_premier_ms(int64_t jour, bool final, uint32_t hasard)
{
    int64_t base = final ? jour_ms(jour, FINAL_DEBUT_J) : jour_ms(jour, 1) + 16 * H_MS + 30 * MIN_MS;
    return base + (int64_t)(hasard % (uint32_t)(90 * MIN_MS + 1));
}

int64_t st_suivi_limite_ms(int64_t jour) { return jour_ms(jour, FINAL_FIN_J + 1); }

static int64_t max64(int64_t a, int64_t b) { return a > b ? a : b; }

int64_t st_suivi_prochain_ms(int64_t jour, bool *final, int64_t maintenant, uint32_t hasard, const st_prod_fin *f)
{
    int64_t t = maintenant + (*final ? J_MS : 3 * H_MS);
    if (f->issue == ST_PROD_REFUSE) t = max64(t, maintenant + J_MS);
    /* Une attente démesurée passe la limite : abandon, sans débordement. */
    if (f->attendre) t = max64(t, maintenant + (int64_t)(f->attendre_s < 366 * 86400 ? f->attendre_s : 366 * 86400) * 1000);
    bool sans_rapides = f->issue == ST_PROD_ABSENT || f->issue == ST_PROD_ABIME || f->issue == ST_PROD_MELANGE;
    if (!*final && sans_rapides && t >= jour_ms(jour, FINAL_DEBUT_J)) {
        /* Un essai des finals est toujours fait, même pour une journée ancienne. */
        *final = true;
        return max64(t, st_suivi_premier_ms(jour, true, hasard));
    }
    return t < st_suivi_limite_ms(jour) ? t : 0;
}

/* ==== Passages ================================================================================ */
static void vider_resultat(st_suivi *e, int quel)
{
    sj_free(e->resultat[quel]);
    e->resultat[quel] = nullptr;
    e->controle[quel] = (st_suivi_controle){0};
    e->raison_pride[quel][0] = '\0';
}

void st_suivi_liberer(st_suivi *e)
{
    vider_resultat(e, 0);
    vider_resultat(e, 1);
    *e = (st_suivi){0};
}

/* Inactif, en gardant ce qui survit d'un calcul à l'autre. */
static void vider(st_suivi *e)
{
    st_prod_fichier table = e->table;
    st_suivi_applique ap = e->applique;
    st_suivi_liberer(e);
    e->table = table;
    e->applique = ap;
}

static void raison(st_suivi *e, const char *code) { snprintf(e->raison, sizeof e->raison, "%s", code_simple(code) ? code : *code ? "panne" : ""); }

static void etape(st_suivi *e, st_suivi_etape et, int64_t t)
{
    if (e->etape != et) e->depuis_ms = t;
    e->etape = et;
}

/* Attente d'un essai : « pret » si un résultat est déjà là, pour qu'il reste montré et applicable. */
static void attendre(st_suivi *e, int64_t t, int64_t prochain, const char *pourquoi)
{
    etape(e, accepte(e) ? ST_ETAPE_PRET : ST_ETAPE_ATTENTE_PRODUITS, t);
    e->prochain_ms = max64(prochain, 1);
    raison(e, pourquoi);
}

/* Plus d'essai : le premier résultat, s'il existe, reste. */
static void finir(st_suivi *e, int64_t t, st_suivi_etape sinon, const char *pourquoi)
{
    etape(e, accepte(e) ? ST_ETAPE_PRET : sinon, t);
    e->prochain_ms = e->retenu_ms = 0;
    e->essais = 0;
    raison(e, pourquoi);
}

static bool copier(char *out, size_t cap, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n >= cap) return false;
    if (n) memcpy(out, s, n);
    out[n] = '\0';
    return true;
}

bool st_suivi_lancer(st_suivi *e, const st_suivi_demande *d, int64_t maintenant, uint32_t hasard)
{
    if (e->etape != ST_ETAPE_INACTIF && e->etape != ST_ETAPE_PRET && e->etape != ST_ETAPE_REFUSE && e->etape != ST_ETAPE_ECHEC)
        return false;
    st_suivi n = {.jour = d->jour, .depuis_ms = maintenant, .etape = ST_ETAPE_ATTENTE_FICHIER, .saisie = d->saisie,
                  .provenance = d->provenance, .table = e->table, .applique = e->applique};
    n.options.final = d->final && !d->definitives;
    n.vise_final = d->definitives;
    n.options.arreter_apres = d->arreter_apres;
    if (!copier(n.id, sizeof n.id, d->id) || !copier(n.pipeline, sizeof n.pipeline, d->pipeline) ||
        !copier(n.options.sortie, sizeof n.options.sortie, d->arreter_apres ? d->sortie : nullptr) || !coherent(&n))
        return false;
    vider(e);
    *e = n;
    return !d->fichier_pret || st_suivi_fichier_pret(e, &d->provenance, maintenant, hasard);
}

bool st_suivi_fichier_pret(st_suivi *e, const st_suivi_provenance *p, int64_t maintenant, uint32_t hasard)
{
    if (e->etape != ST_ETAPE_ATTENTE_FICHIER || !provenance_ok(p)) return false;
    e->provenance = *p;
    attendre(e, maintenant, max64(maintenant, st_suivi_premier_ms(e->jour, e->vise_final, hasard)), "");
    return true;
}

bool st_suivi_heure_venue(const st_suivi *e, int64_t maintenant)
{
    return (e->etape == ST_ETAPE_ATTENTE_PRODUITS || e->etape == ST_ETAPE_PRET) && e->prochain_ms > 0 &&
           maintenant >= e->prochain_ms;
}

bool st_suivi_telecharger(st_suivi *e, int64_t maintenant)
{
    if (!st_suivi_heure_venue(e, maintenant)) return false;
    etape(e, ST_ETAPE_TELECHARGEMENT, maintenant);
    e->prochain_ms = 0;
    raison(e, "");
    memset(e->produits[e->vise_final], 0, sizeof e->produits[0]);
    return true;
}

bool st_suivi_lot_fini(st_suivi *e, int64_t maintenant, uint32_t hasard, const st_prod_fin *f)
{
    if (e->etape != ST_ETAPE_TELECHARGEMENT || f->table) return false;
    if (f->issue == ST_PROD_OK) {
        if (!lot_ok(f->f)) return false;
        memcpy(e->produits[e->vise_final], f->f, sizeof f->f);
        e->refus = 0;
        return true;
    }
    const char *code = st_suivi_issue_code(f->issue);
    if (f->issue == ST_PROD_REFUSE && ++e->refus >= REFUS_MAX) {
        finir(e, maintenant, ST_ETAPE_ECHEC, code);
        return true;
    }
    int64_t t = st_suivi_prochain_ms(e->jour, &e->vise_final, maintenant, hasard, f);
    if (t)
        attendre(e, maintenant, t, code);
    else
        finir(e, maintenant, ST_ETAPE_ECHEC, code);
    return true;
}

void st_suivi_table_recue(st_suivi *e, const st_prod_fichier *f)
{
    if (fichier_ok(f) && !strcmp(f->nom, ST_PROD_TABLE)) e->table = *f;
}

bool st_suivi_table_perimee(const st_suivi *e, int64_t maintenant)
{
    return !e->table.nom[0] || e->table.recu_ms > maintenant || maintenant - e->table.recu_ms >= TABLE_J * J_MS;
}

bool st_suivi_calculer(st_suivi *e, int64_t maintenant)
{
    if (e->etape != ST_ETAPE_TELECHARGEMENT || !e->table.nom[0] || !lot_ok(e->produits[e->vise_final])) return false;
    etape(e, ST_ETAPE_CALCUL, maintenant);
    e->essais++;
    e->retenu_ms = 0;
    return true;
}

bool st_suivi_verdict(st_suivi *e, int64_t maintenant, uint32_t hasard, st_calc_resultat *r, bool controle)
{
    if (e->etape != ST_ETAPE_CALCUL || !r->o) return false;
    ge_ds t = {0};
    sj_write(&t, r->o);
    bool tient = !t.oom && t.len <= ST_SUIVI_RESULTAT_MAX;
    ge_ds_free(&t);
    if (!tient) return false;
    int q = e->vise_final ? ST_FINAL : ST_RAPIDE;
    vider_resultat(e, q);
    e->resultat[q] = r->o;
    r->o = nullptr;
    e->essais = e->remises = 0;
    e->produits_repris = false;
    if (!st_suivi_accepte(e, q)) {
        const char *p = nullptr;
        size_t n;
        const char *code = !r->raison_inconnue && sj_as_str(sj_at(sj_get(e->resultat[q], "raisons"), 0), &p, &n) ? p : "raison_inconnue";
        /* Un résultat final refusé n'enlève pas le premier. */
        finir(e, maintenant, ST_ETAPE_REFUSE, code);
        return true;
    }
    raison(e, "");
    e->prochain_ms = 0;
    if (controle) e->controle[q].etat = ST_CTRL_EN_COURS;
    etape(e, controle ? ST_ETAPE_CONTROLE : ST_ETAPE_PRET, maintenant);
    if (q == ST_RAPIDE && e->options.final) {
        e->prochain_ms = max64(maintenant, st_suivi_premier_ms(e->jour, true, hasard));
        if (!controle) e->vise_final = true;
    }
    return true;
}

/* Quitte « controle » : le résultat est montré, l'affinage prévu reste prévu. */
static void controle_quitter(st_suivi *e, int64_t t, st_suivi_controle c)
{
    e->controle[e->vise_final] = c;
    if (e->prochain_ms) e->vise_final = true;
    etape(e, ST_ETAPE_PRET, t);
}

bool st_suivi_controle_fini(st_suivi *e, int64_t maintenant, bool rendu, double plat_m, double haut_m)
{
    if (e->etape != ST_ETAPE_CONTROLE) return false;
    st_suivi_controle c = {.etat = ST_CTRL_ECHEC};
    plat_m = fabs(plat_m);
    haut_m = fabs(haut_m);
    if (rendu && isfinite(plat_m) && isfinite(haut_m))
        c = (st_suivi_controle){.etat = juger(plat_m, haut_m), .plat_m = plat_m, .haut_m = haut_m};
    controle_quitter(e, maintenant, c);
    return true;
}

bool st_suivi_produits_mauvais(st_suivi *e, int64_t maintenant, uint32_t hasard)
{
    if (e->etape != ST_ETAPE_CALCUL) return false;
    e->essais = 0;
    if (!e->produits_repris) {
        e->produits_repris = true;
        attendre(e, maintenant, maintenant, "fichier_abime");
        return true;
    }
    e->produits_repris = false;
    /* Même lot, même refus : le redemander toutes les 3 h chargerait le serveur pour rien. */
    st_prod_fin f = {.issue = ST_PROD_ABIME, .attendre = true, .attendre_s = 86400};
    int64_t t = st_suivi_prochain_ms(e->jour, &e->vise_final, maintenant, hasard, &f);
    if (t)
        attendre(e, maintenant, t, "fichier_abime");
    else
        finir(e, maintenant, ST_ETAPE_ECHEC, "fichier_abime");
    return true;
}

bool st_suivi_table_ancienne(st_suivi *e, int64_t maintenant, uint32_t hasard)
{
    if (e->etape != ST_ETAPE_CALCUL) return false;
    if (e->table_reprise) return st_suivi_produits_mauvais(e, maintenant, hasard);
    e->table_reprise = true;
    e->essais = 0;
    e->table = (st_prod_fichier){0};
    attendre(e, maintenant, maintenant, "");
    return true;
}

bool st_suivi_retenir(st_suivi *e, int64_t maintenant, const char *pourquoi)
{
    if (e->etape != ST_ETAPE_ATTENTE_PRODUITS && e->etape != ST_ETAPE_TELECHARGEMENT &&
        !(e->etape == ST_ETAPE_PRET && e->prochain_ms))
        return false;
    if (!e->retenu_ms || e->retenu_ms > maintenant) e->retenu_ms = max64(maintenant, 1);
    if (maintenant - e->retenu_ms >= J_MS)
        finir(e, maintenant, ST_ETAPE_ECHEC, pourquoi);
    else
        attendre(e, maintenant, maintenant + 30 * MIN_MS, pourquoi);
    return true;
}

bool st_suivi_remettre_plus_tard(st_suivi *e, int64_t maintenant)
{
    if (e->etape != ST_ETAPE_CALCUL) return false;
    e->essais = 0;
    if (e->remises >= REMISES_MAX) {
        finir(e, maintenant, ST_ETAPE_ECHEC, "diffusion");
    } else {
        e->remises++;
        attendre(e, maintenant, maintenant + 6 * H_MS, "diffusion");
    }
    return true;
}

static bool active(const st_suivi *e)
{
    return e->etape >= ST_ETAPE_ATTENTE_FICHIER && e->etape <= ST_ETAPE_CALCUL;
}

bool st_suivi_echouer(st_suivi *e, int64_t maintenant, const char *pourquoi)
{
    if (!active(e)) return false;
    finir(e, maintenant, ST_ETAPE_ECHEC, *pourquoi ? pourquoi : "panne");
    return true;
}

bool st_suivi_refuser(st_suivi *e, int64_t maintenant, const char *pourquoi)
{
    if (!active(e)) return false;
    finir(e, maintenant, ST_ETAPE_REFUSE, *pourquoi ? pourquoi : "panne");
    return true;
}

bool st_suivi_arreter(st_suivi *e, int64_t maintenant)
{
    if (e->etape == ST_ETAPE_CONTROLE) controle_quitter(e, maintenant, (st_suivi_controle){0});
    else if (!active(e) && !(e->etape == ST_ETAPE_PRET && e->prochain_ms)) return false;
    if (accepte(e)) {
        finir(e, maintenant, ST_ETAPE_PRET, "");
        e->options.final = false;
    } else {
        vider(e);
        e->depuis_ms = maintenant;
    }
    return true;
}

bool st_suivi_arret_service(st_suivi *e, int64_t maintenant)
{
    if (e->etape == ST_ETAPE_CALCUL) e->essais--;
    else if (e->etape == ST_ETAPE_CONTROLE) return st_suivi_controle_fini(e, maintenant, false, 0, 0);
    else if (e->etape != ST_ETAPE_TELECHARGEMENT) return false;
    attendre(e, maintenant, maintenant, "");
    return true;
}

bool st_suivi_reprise(st_suivi *e, int64_t maintenant)
{
    if (e->etape == ST_ETAPE_CONTROLE) return st_suivi_controle_fini(e, maintenant, false, 0, 0);
    if (e->etape != ST_ETAPE_CALCUL && e->etape != ST_ETAPE_TELECHARGEMENT) return false;
    if (e->etape == ST_ETAPE_CALCUL && e->essais >= ESSAIS_MAX)
        finir(e, maintenant, ST_ETAPE_ECHEC, "coupures");
    else
        attendre(e, maintenant, maintenant, "");
    return true;
}

/* À 0,1 mm près : l'écriture dans les deux fichiers arrondit. */
static bool proches(const double a[3], const double b[3], double tol)
{
    for (size_t k = 0; k < 3; k++)
        if (!(fabs(a[k] - b[k]) <= tol)) return false;
    return true;
}

bool st_suivi_appliquer(st_suivi *e, int64_t maintenant, bool final, const st_suivi_position *apres, const st_suivi_position *avant)
{
    if (e->etape != ST_ETAPE_PRET || !st_suivi_accepte(e, final) || maintenant <= 0 || !position_ok(apres) ||
        (avant && !position_ok(avant)))
        return false;
    st_suivi_applique a = {.est = true, .date_ms = maintenant, .final = final, .apres = *apres, .a_avant = avant != nullptr};
    if (avant) a.avant = *avant;
    memcpy(a.id, e->id, sizeof a.id);
    e->applique = a;
    return true;
}

bool st_suivi_remise_possible(const st_suivi *e, const st_suivi_position *s)
{
    const st_suivi_position *a = &e->applique.apres;
    return e->applique.est && e->applique.a_avant && s && proches(a->ecef_m, s->ecef_m, 1e-4) && !strcmp(a->repere, s->repere) &&
           !strcmp(a->origine, s->origine) && a->pco == s->pco && (!a->pco || proches(a->pco_mm, s->pco_mm, 1e-3));
}

void st_suivi_remise_faite(st_suivi *e) { e->applique = (st_suivi_applique){0}; }

bool st_suivi_mesures_utiles(const st_suivi *e, int64_t maintenant)
{
    if (e->etape == ST_ETAPE_INACTIF || e->etape == ST_ETAPE_ATTENTE_FICHIER) return false;
    if (e->etape == ST_ETAPE_PRET && !e->prochain_ms) return false;
    return maintenant < jour_ms(e->jour, 1 + MESURES_J);
}

/* ==== Écriture ================================================================================ */
static sj *ms_json(int64_t t) { return t ? sj_u64((uint64_t)t) : sj_null(); }

static sj *xyz_json(const double v[3])
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < 3; k++)
        if (!sj_push(a, sj_f64(v[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

/* Rend l'objet si tout y est entré. */
static sj *fini(sj *o, bool ok)
{
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

static sj *fichier_json(const st_prod_fichier *f)
{
    if (!f->nom[0]) return sj_null();
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, "nom", sj_str(f->nom)) && sj_set(o, "adresse", sj_str(f->adresse)) &&
                       sj_set(o, "taille", sj_u64(f->taille)) && sj_set(o, "date_ms", ms_json(f->date_ms)) &&
                       sj_set(o, "recu_ms", sj_u64((uint64_t)f->recu_ms)) && sj_set(o, "sha256", sj_str(f->sha256)));
}

static const char *const LOT[ST_PROD_LOT] = {[ST_PROD_ORBITES] = "orbites", [ST_PROD_BIAIS] = "biais", [ST_PROD_HORLOGES] = "horloges"};

static sj *lot_json(const st_prod_fichier f[ST_PROD_LOT])
{
    if (lot_vide(f)) return sj_null();
    sj *o = sj_obj();
    bool ok = o != nullptr;
    for (size_t k = 0; ok && k < ST_PROD_LOT; k++) ok = sj_set(o, LOT[k], fichier_json(&f[k]));
    return fini(o, ok);
}

static sj *controle_json(const st_suivi_controle *c)
{
    bool m = c->etat == ST_CTRL_ACCORD || c->etat == ST_CTRL_ECART;
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, "etat", sj_str(CTRLS[c->etat])) && sj_set(o, "plat_m", m ? sj_f64(c->plat_m) : sj_null()) &&
                       sj_set(o, "haut_m", m ? sj_f64(c->haut_m) : sj_null()));
}

static sj *position_json(const st_suivi_position *p)
{
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, "ecef_m", xyz_json(p->ecef_m)) && sj_set(o, "repere", sj_str(p->repere)) &&
                       sj_set(o, "origine", sj_str(p->origine)) && sj_set(o, "pco_l1_neu_mm", p->pco ? xyz_json(p->pco_mm) : sj_null()));
}

static sj *applique_json(const st_suivi_applique *a)
{
    if (!a->est) return sj_null();
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, "date_ms", sj_u64((uint64_t)a->date_ms)) && sj_set(o, "id", sj_str(a->id)) &&
                       sj_set(o, "final", sj_bool(a->final)) && sj_set(o, "apres", position_json(&a->apres)) &&
                       sj_set(o, "avant", a->a_avant ? position_json(&a->avant) : sj_null()));
}

static sj *options_json(const st_suivi *e)
{
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, "final", sj_bool(e->options.final)) && sj_set(o, "arreter_apres", sj_bool(e->options.arreter_apres)) &&
                       sj_set(o, "sortie", sj_str(e->options.sortie)));
}

static sj *saisie_json(const st_suivi_saisie *s)
{
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, "antenne", sj_str(s->antenne)) && sj_set(o, "radome", sj_str(s->radome)) &&
                       sj_set(o, "serie", sj_str(s->serie)) && sj_set(o, "hauteur_m", sj_f64(s->hauteur_m)) &&
                       sj_set(o, "recepteur", sj_str(s->recepteur)) && sj_set(o, "antenne_confirmee", sj_bool(s->antenne_confirmee)));
}

static sj *provenance_json(const st_suivi_provenance *p)
{
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, "voisine", p->voisine == ST_VOISINE_INCONNU ? sj_null() : sj_bool(p->voisine == ST_VOISINE_OUI)) &&
                       sj_set(o, "autonome_ecef_m", p->autonome ? xyz_json(p->autonome_ecef_m) : sj_null()));
}

static sj *produits_json(const st_suivi *e)
{
    sj *o = sj_obj();
    return fini(o, o && sj_set(o, VISE[0], lot_json(e->produits[0])) && sj_set(o, VISE[1], lot_json(e->produits[1])));
}

static sj *jour_json(const st_suivi *e)
{
    if (!e->id[0]) return sj_null();
    int64_t a;
    uint32_t m, d;
    ge_civil_from_days(e->jour, &a, &m, &d);
    char b[32];
    snprintf(b, sizeof b, "%04d-%02u-%02u", (int)a, (unsigned)m, (unsigned)d);
    return sj_str(b);
}

static sj *resultat_json(const sj *r) { return r ? sj_clone(r) : sj_null(); }

bool st_suivi_json(const st_suivi *e, ge_ds *out)
{
    if (!coherent(e)) return false;
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "format", sj_u64(1)) && sj_set(o, "id", sj_str(e->id)) && sj_set(o, "pipeline", sj_str(e->pipeline)) &&
              sj_set(o, "jour", jour_json(e)) && sj_set(o, "etape", sj_str(ETAPES[e->etape])) &&
              sj_set(o, "depuis_ms", ms_json(e->depuis_ms)) && sj_set(o, "prochain_ms", ms_json(e->prochain_ms)) &&
              sj_set(o, "vise", sj_str(VISE[e->vise_final])) && sj_set(o, "essais", sj_u64(e->essais)) &&
              sj_set(o, "remises", sj_u64(e->remises)) && sj_set(o, "refus", sj_u64(e->refus)) &&
              sj_set(o, "produits_repris", sj_bool(e->produits_repris)) && sj_set(o, "table_reprise", sj_bool(e->table_reprise)) &&
              sj_set(o, "retenu_ms", ms_json(e->retenu_ms)) && sj_set(o, "raison", sj_str(e->raison)) &&
              sj_set(o, "options", options_json(e)) && sj_set(o, "saisie", saisie_json(&e->saisie)) &&
              sj_set(o, "provenance", provenance_json(&e->provenance)) && sj_set(o, "table", fichier_json(&e->table)) &&
              sj_set(o, "produits", produits_json(e)) && sj_set(o, "resultat", resultat_json(e->resultat[0])) &&
              sj_set(o, "resultat_final", resultat_json(e->resultat[1])) && sj_set(o, "controle", controle_json(&e->controle[0])) &&
              sj_set(o, "controle_final", controle_json(&e->controle[1])) &&
              sj_set(o, "raison_pride", sj_str(e->raison_pride[0])) && sj_set(o, "raison_pride_final", sj_str(e->raison_pride[1])) && sj_set(o, "applique", applique_json(&e->applique));
    size_t avant = out->len;
    if (ok) {
        sj_write(out, o);
        ge_ds_ch(out, '\n');
    }
    sj_free(o);
    return ok && !out->oom && out->len - avant <= ST_SUIVI_MAX;
}

bool st_suivi_ecrire(const char *dossier, const st_suivi *e)
{
    ge_ds t = {0}, c = {0};
    st_ds_printf(&c, "%s/" ST_SUIVI_ETAT, dossier);
    bool ok = !c.oom && st_suivi_json(e, &t) && st_cf_publish(c.s, t.s, t.len, true) == 0;
    ge_ds_free(&t);
    ge_ds_free(&c);
    return ok;
}

/* ==== Lecture ================================================================================= */
#define CLES(...) ((const char *const[]){__VA_ARGS__, nullptr})

/* L'objet a exactement ces clés, une fois chacune. */
static bool cles(const sj *o, const char *const *c)
{
    size_t n = 0;
    if (!o || o->kind != SJ_OBJ) return false;
    for (; c[n]; n++)
        if (sj_count_key(o, c[n]) != 1) return false;
    return sj_len(o) == n;
}

static bool l_texte(const sj *o, const char *cle, char *out, size_t cap)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, cle), &p, &n) || n >= cap || memchr(p, '\0', n)) return false;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

static bool l_ms(const sj *o, const char *cle, int64_t *t)
{
    const sj *v = sj_get(o, cle);
    uint64_t u;
    *t = 0;
    if (!v) return false;
    if (sj_is_null(v)) return true;
    if (!sj_as_u64(v, &u) || u == 0 || u >= MS_MAX) return false;
    *t = (int64_t)u;
    return true;
}

static bool l_u32(const sj *o, const char *cle, uint32_t *out)
{
    uint64_t u;
    if (!sj_as_u64(sj_get(o, cle), &u) || u > 1000000) return false;
    *out = (uint32_t)u;
    return true;
}

static bool l_bool(const sj *o, const char *cle, bool *b) { return sj_as_bool(sj_get(o, cle), b); }

/* Trois nombres, ou null (*la faux). */
static bool l_xyz(const sj *v, double out[3], bool *la)
{
    *la = false;
    if (!v) return false;
    if (sj_is_null(v)) return true;
    if (v->kind != SJ_ARR || sj_len(v) != 3) return false;
    for (size_t k = 0; k < 3; k++)
        if (!sj_as_f64(sj_at(v, k), &out[k])) return false;
    *la = true;
    return true;
}

static int l_nom(const sj *o, const char *cle, const char *const *noms, int n)
{
    char b[32];
    if (!l_texte(o, cle, b, sizeof b)) return -1;
    for (int k = 0; k < n; k++)
        if (!strcmp(b, noms[k])) return k;
    return -1;
}

static bool l_fichier(const sj *o, st_prod_fichier *f)
{
    if (!o) return false;
    if (sj_is_null(o)) return true;
    int64_t recu;
    if (!cles(o, CLES("nom", "adresse", "taille", "date_ms", "recu_ms", "sha256")) || !l_texte(o, "nom", f->nom, sizeof f->nom) ||
        !l_texte(o, "adresse", f->adresse, sizeof f->adresse) || !sj_as_u64(sj_get(o, "taille"), &f->taille) ||
        !l_ms(o, "date_ms", &f->date_ms) || !l_ms(o, "recu_ms", &recu) || !l_texte(o, "sha256", f->sha256, sizeof f->sha256))
        return false;
    f->recu_ms = recu;
    return fichier_ok(f);
}

static bool l_lot(const sj *o, st_prod_fichier f[ST_PROD_LOT])
{
    if (!o) return false;
    if (sj_is_null(o)) return true;
    if (!cles(o, CLES("orbites", "biais", "horloges"))) return false;
    for (size_t k = 0; k < ST_PROD_LOT; k++)
        if (!l_fichier(sj_get(o, LOT[k]), &f[k]) || !f[k].nom[0]) return false;
    return true;
}

static bool l_controle(const sj *o, st_suivi_controle *c)
{
    if (!cles(o, CLES("etat", "plat_m", "haut_m"))) return false;
    int k = l_nom(o, "etat", CTRLS, ST_CTRL_N);
    if (k < 0) return false;
    c->etat = (st_suivi_ctrl)k;
    if (k == ST_CTRL_ACCORD || k == ST_CTRL_ECART)
        return sj_as_f64(sj_get(o, "plat_m"), &c->plat_m) && sj_as_f64(sj_get(o, "haut_m"), &c->haut_m);
    return sj_is_null(sj_get(o, "plat_m")) && sj_is_null(sj_get(o, "haut_m"));
}

static bool l_position(const sj *o, st_suivi_position *p)
{
    bool la;
    return cles(o, CLES("ecef_m", "repere", "origine", "pco_l1_neu_mm")) && l_xyz(sj_get(o, "ecef_m"), p->ecef_m, &la) && la &&
           l_texte(o, "repere", p->repere, sizeof p->repere) && l_texte(o, "origine", p->origine, sizeof p->origine) &&
           l_xyz(sj_get(o, "pco_l1_neu_mm"), p->pco_mm, &p->pco);
}

static bool l_applique(const sj *o, st_suivi_applique *a)
{
    if (!o) return false;
    if (sj_is_null(o)) return true;
    if (!cles(o, CLES("date_ms", "id", "final", "apres", "avant")) || !l_ms(o, "date_ms", &a->date_ms) ||
        !l_texte(o, "id", a->id, sizeof a->id) || !l_bool(o, "final", &a->final) || !l_position(sj_get(o, "apres"), &a->apres))
        return false;
    const sj *v = sj_get(o, "avant");
    a->est = true;
    a->a_avant = !sj_is_null(v);
    return !a->a_avant || l_position(v, &a->avant);
}

static bool l_options(const sj *o, st_suivi *e)
{
    return cles(o, CLES("final", "arreter_apres", "sortie")) && l_bool(o, "final", &e->options.final) &&
           l_bool(o, "arreter_apres", &e->options.arreter_apres) && l_texte(o, "sortie", e->options.sortie, sizeof e->options.sortie);
}

static bool l_saisie(const sj *o, st_suivi_saisie *s)
{
    return cles(o, CLES("antenne", "radome", "serie", "hauteur_m", "recepteur", "antenne_confirmee")) &&
           l_texte(o, "antenne", s->antenne, sizeof s->antenne) && l_texte(o, "radome", s->radome, sizeof s->radome) &&
           l_texte(o, "serie", s->serie, sizeof s->serie) && sj_as_f64(sj_get(o, "hauteur_m"), &s->hauteur_m) &&
           l_texte(o, "recepteur", s->recepteur, sizeof s->recepteur) && l_bool(o, "antenne_confirmee", &s->antenne_confirmee);
}

static bool l_provenance(const sj *o, st_suivi_provenance *p)
{
    if (!cles(o, CLES("voisine", "autonome_ecef_m"))) return false;
    bool v = false;
    if (!sj_is_null(sj_get(o, "voisine"))) {
        if (!l_bool(o, "voisine", &v)) return false;
        p->voisine = v ? ST_VOISINE_OUI : ST_VOISINE_NON;
    }
    return l_xyz(sj_get(o, "autonome_ecef_m"), p->autonome_ecef_m, &p->autonome);
}

static bool l_jour(const sj *o, char texte[11], int64_t *j)
{
    if (sj_is_null(sj_get(o, "jour"))) return true;
    if (!l_texte(o, "jour", texte, 11) || strlen(texte) != 10) return false;
    unsigned v[3] = {0}, c = 0;
    for (size_t k = 0; k < 10; k++) {
        if (k == 4 || k == 7) {
            if (texte[k] != '-') return false;
            c++;
        } else if (texte[k] >= '0' && texte[k] <= '9') {
            v[c] = v[c] * 10 + (unsigned)(texte[k] - '0');
        } else {
            return false;
        }
    }
    return st_prep_jour((int)v[0], v[1], v[2], j);
}

/* Un résultat passe par la même lecture que celui du processus de calcul, et il est de ce jour. */
static bool l_resultat(const sj *o, const char *id, const char *jour, st_calc_raison_connue connue, sj **out)
{
    if (!o) return false;
    if (sj_is_null(o)) return true;
    ge_ds t = {0};
    sj_write(&t, o);
    st_calc_resultat r;
    char j[11];
    bool ok = !t.oom && t.len <= ST_SUIVI_RESULTAT_MAX && st_calc_resultat_texte(t.s, t.len, id, connue, &r);
    ge_ds_free(&t);
    if (!ok) return false;
    *out = r.o;
    return l_texte(r.o, "jour", j, sizeof j) && !strcmp(j, jour);
}

static bool lire(const sj *o, st_calc_raison_connue connue, st_suivi *e)
{
    uint64_t format;
    char jour[11] = "";
    int k;
    if (!o || o->kind != SJ_OBJ || !sj_as_u64(sj_get(o, "format"), &format) || format != 1) return false;
    if (!cles(o, CLES("format", "id", "pipeline", "jour", "etape", "depuis_ms", "prochain_ms", "vise", "essais", "remises", "refus",
                      "produits_repris", "table_reprise", "retenu_ms", "raison", "options", "saisie", "provenance", "table", "produits",
                      "resultat", "resultat_final", "controle", "controle_final", "raison_pride", "raison_pride_final", "applique")))
        return false;
    if (!l_texte(o, "id", e->id, sizeof e->id) || !l_texte(o, "pipeline", e->pipeline, sizeof e->pipeline) || !l_jour(o, jour, &e->jour) ||
        (jour[0] != 0) != (e->id[0] != 0))
        return false;
    if ((k = l_nom(o, "etape", ETAPES, ST_ETAPE_N)) < 0) return false;
    e->etape = (st_suivi_etape)k;
    if ((k = l_nom(o, "vise", VISE, 2)) < 0) return false;
    e->vise_final = k == 1;
    const sj *p = sj_get(o, "produits");
    if (!l_ms(o, "depuis_ms", &e->depuis_ms) || !l_ms(o, "prochain_ms", &e->prochain_ms) || !l_ms(o, "retenu_ms", &e->retenu_ms) ||
        !l_u32(o, "essais", &e->essais) || !l_u32(o, "remises", &e->remises) || !l_u32(o, "refus", &e->refus) ||
        !l_bool(o, "produits_repris", &e->produits_repris) || !l_bool(o, "table_reprise", &e->table_reprise) ||
        !l_texte(o, "raison", e->raison, sizeof e->raison) || !l_options(sj_get(o, "options"), e) ||
        !l_saisie(sj_get(o, "saisie"), &e->saisie) || !l_provenance(sj_get(o, "provenance"), &e->provenance) ||
        !l_fichier(sj_get(o, "table"), &e->table) || !cles(p, CLES("rapide", "final")) || !l_lot(sj_get(p, VISE[0]), e->produits[0]) ||
        !l_lot(sj_get(p, VISE[1]), e->produits[1]) || !l_controle(sj_get(o, "controle"), &e->controle[0]) ||
        !l_controle(sj_get(o, "controle_final"), &e->controle[1]) ||
        !l_texte(o, "raison_pride", e->raison_pride[0], sizeof e->raison_pride[0]) ||
        !l_texte(o, "raison_pride_final", e->raison_pride[1], sizeof e->raison_pride[1]) || !l_applique(sj_get(o, "applique"), &e->applique))
        return false;
    if (!l_resultat(sj_get(o, "resultat"), e->id, jour, connue, &e->resultat[0]) ||
        !l_resultat(sj_get(o, "resultat_final"), e->id, jour, connue, &e->resultat[1]))
        return false;
    /* Résultat d'une autre version, relu comme refusé parce que sa raison est inconnue ici : le contrôle ne
     * vaut plus, et l'étape le dit au lieu de faire rejeter tout l'état. */
    for (k = 0; k < 2; k++)
        if (e->resultat[k] && !st_suivi_accepte(e, k)) e->controle[k] = (st_suivi_controle){0};
    if ((e->etape == ST_ETAPE_PRET || e->etape == ST_ETAPE_CONTROLE) && !accepte(e) && (e->resultat[0] || e->resultat[1])) {
        e->etape = ST_ETAPE_REFUSE;
        e->prochain_ms = 0;
        raison(e, "raison_inconnue");
    }
    return coherent(e);
}

bool st_suivi_texte(const char *t, size_t n, st_calc_raison_connue connue, st_suivi *e)
{
    *e = (st_suivi){0};
    sj *o = t && n <= ST_SUIVI_MAX ? sj_parse_multi(t, n) : nullptr;
    bool ok = lire(o, connue, e);
    sj_free(o);
    if (!ok) st_suivi_liberer(e);
    return ok;
}

/* ==== Dossier ================================================================================= */
/* Vide le dossier ouvert `fd` (fermé au retour), sans suivre de lien. */
static bool vider_dossier(int fd, unsigned profondeur)
{
    DIR *d = fdopendir(fd);
    if (!d) {
        close(fd);
        return false;
    }
    bool ok = true;
    struct dirent *f;
    while ((f = readdir(d)) != nullptr) {
        if (!strcmp(f->d_name, ".") || !strcmp(f->d_name, "..")) continue;
        if (unlinkat(dirfd(d), f->d_name, 0) == 0) continue;
        int s = profondeur ? openat(dirfd(d), f->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
        ok = s >= 0 && vider_dossier(s, profondeur - 1) && unlinkat(dirfd(d), f->d_name, AT_REMOVEDIR) == 0 && ok;
    }
    closedir(d);
    return ok;
}

bool st_suivi_vider_travail(const char *dossier)
{
    int p = st_ad_open(dossier);
    int t = p >= 0 ? st_ad_child(p, ST_PROD_TRAVAIL) : -1;
    if (p >= 0) close(p);
    return t >= 0 && vider_dossier(t, 4);
}

/* Dossier privé `nom` de `parent`, créé au besoin ; rend son descripteur, ou -1. */
static int dossier_prive(int parent, const char *nom)
{
    if (mkdirat(parent, nom, 0700) != 0 && errno != EEXIST) return -1;
    int fd = st_ad_child(parent, nom);
    if (fd >= 0 && fchmod(fd, 0700) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

/* Écritures d'etat.json interrompues (st_cf_publish). */
static void retirer_brouillons(int fd)
{
    int c = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *d = c >= 0 ? fdopendir(c) : nullptr;
    if (!d) {
        if (c >= 0) close(c);
        return;
    }
    struct dirent *f;
    while ((f = readdir(d)) != nullptr) {
        size_t n = strlen(f->d_name);
        if (n > 11 && !strncmp(f->d_name, ".prive-", 7) && !strcmp(f->d_name + n - 4, ".tmp")) (void)unlinkat(fd, f->d_name, 0);
    }
    closedir(d);
}

/* 1 : lu ; 0 : absent ; -1 : illisible ; -2 : à réessayer (mémoire, descripteurs). */
static int lire_etat(int dir, st_calc_raison_connue connue, st_suivi *e)
{
    int fd = openat(dir, ST_SUIVI_ETAT, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? 0 : errno == ENOMEM || errno == EMFILE || errno == ENFILE ? -2 : -1;
    struct stat s;
    bool ordinaire = fstat(fd, &s) == 0 && S_ISREG(s.st_mode);
    char *t = ordinaire ? malloc(ST_SUIVI_MAX + 1) : nullptr;
    if (!t) {
        close(fd);
        return ordinaire ? -2 : -1;
    }
    size_t n = 0;
    ssize_t k = 1;
    while (k > 0 && n <= ST_SUIVI_MAX) {
        do k = read(fd, t + n, ST_SUIVI_MAX + 1 - n);
        while (k < 0 && errno == EINTR);
        if (k > 0) n += (size_t)k;
    }
    close(fd);
    int r = k >= 0 && st_suivi_texte(t, n, connue, e) ? 1 : -1;
    free(t);
    return r;
}

static bool present(int dir, const char *nom)
{
    struct stat s;
    return fstatat(dir, nom, &s, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(s.st_mode);
}

/* Parent et nom de `dossier` ; faux s'il n'a pas de nom simple. */
static bool couper(const char *dossier, char **parent, const char **nom)
{
    const char *b = strrchr(dossier, '/');
    *nom = b ? b + 1 : dossier;
    *parent = !b ? st_strdup(".") : b == dossier ? st_strdup("/") : st_strndup(dossier, (size_t)(b - dossier));
    return *parent && **nom && strcmp(*nom, ".") != 0 && strcmp(*nom, "..") != 0;
}

st_suivi_ouverture st_suivi_ouvrir(const char *dossier, int64_t maintenant, st_calc_raison_connue connue, st_suivi *e)
{
    *e = (st_suivi){0};
    char *parent;
    const char *nom;
    int p = couper(dossier, &parent, &nom) ? st_ad_open(parent) : -1;
    free(parent);
    int d = p >= 0 ? dossier_prive(p, nom) : -1;
    if (p >= 0) close(p);
    int t = d >= 0 ? dossier_prive(d, ST_PROD_TRAVAIL) : -1;
    if (t < 0 || !vider_dossier(t, 4)) {
        if (d >= 0) close(d);
        return ST_SUIVI_PANNE;
    }
    retirer_brouillons(d);
    st_suivi_ouverture o = ST_SUIVI_PANNE;
    int r = lire_etat(d, connue, e);
    if (r == 0) {
        o = ST_SUIVI_ABSENT;
    } else if (r == -1) {
        if (renameat(d, ST_SUIVI_ETAT, d, ST_SUIVI_ILLISIBLE) == 0) {
            (void)fsync(d);
            o = ST_SUIVI_DE_COTE;
        }
    } else if (r == 1) {
        bool change = st_suivi_reprise(e, maintenant);
        /* Table ou journée disparues du disque : ne pas compter dessus. */
        if (e->table.nom[0] && !present(d, ST_PROD_TABLE)) {
            e->table = (st_prod_fichier){0};
            change = true;
        }
        if ((e->etape == ST_ETAPE_ATTENTE_PRODUITS || (e->etape == ST_ETAPE_PRET && e->prochain_ms)) && !present(d, ST_SUIVI_MESURES)) {
            finir(e, maintenant, ST_ETAPE_ECHEC, "mesures_absentes");
            change = true;
        }
        o = !change ? ST_SUIVI_LU : st_suivi_ecrire(dossier, e) ? ST_SUIVI_REPRIS : ST_SUIVI_PANNE;
        if (o == ST_SUIVI_PANNE) st_suivi_liberer(e);
    }
    close(d);
    return o;
}
