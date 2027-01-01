/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Comparaison du second calcul avec le nôtre. Notre règle décide d'abord ; PRIDE peut au plus faire demander une
 * confirmation. Jamais de moyenne, ni d'adoption, ni de refus venu de lui. */
#include <math.h>
#include <string.h>

#include "gnss_codec/gc_geo.h"
#include "station/st_pride.h"
#include "../../station/src/st_util.h"

#define PLAT_MM 10.0
#define HAUT_MM 20.0
#define GRAND_MM 50.0

static const char *difference(const st_pride_nous *n, const st_pride_second *s)
{
    if (n->annee != s->annee || n->mois != s->mois || n->jour != s->jour) return "jour";
    /* Même session : bornes à dix minutes près, les époques du bord pouvant être écartées. */
    if (!(fabs(n->debut_mjd - s->debut_mjd) <= 600 / 86400.0 && fabs(n->fin_mjd - s->fin_mjd) <= 600 / 86400.0)) return "session";
    if (!ge_sv_eq_sv(ge_sv_trim(ge_sv_cstr(n->antenne)), ge_sv_trim(ge_sv_cstr(s->antenne)))) return "antenne";
    if (!(fabs(n->hauteur_m - s->hauteur_m) <= 1.01e-4)) return "hauteur";
    if (!n->itrf2020) return "repere";
    return nullptr;
}

st_pride_comparaison st_pride_comparer(const st_pride_nous *nous, const st_pride_second *s)
{
    st_pride_comparaison c = {.avis = ST_PRIDE_AVIS_SEUL, .verdict = nous->verdict};
    if (nous->verdict == ST_PRIDE_NOUS_REFUSE) c.avis = ST_PRIDE_AVIS_REFUSE;
    if (!s || s->err) return c;
    if ((c.different = difference(nous, s))) return c;
    gc_ecef a = {nous->ecef_m[0], nous->ecef_m[1], nous->ecef_m[2]}, b = {s->ecef_m[0], s->ecef_m[1], s->ecef_m[2]};
    double e, n, u;
    gc_enu_delta(a, b, &e, &n, &u);
    /* Le bas de l'antenne est à hauteur_m au-dessus du repère au sol que donne PRIDE. */
    if (nous->bas_antenne) u += s->hauteur_m;
    if (!isfinite(e) || !isfinite(n) || !isfinite(u)) {
        c.different = "position";
        return c;
    }
    c.mesure = true;
    c.plat_mm = hypot(e, n) * 1000;
    c.haut_mm = u * 1000;
    c.grand = c.plat_mm > GRAND_MM || fabs(c.haut_mm) > GRAND_MM;
    if (c.avis == ST_PRIDE_AVIS_REFUSE) return c;
    if (c.plat_mm <= PLAT_MM && fabs(c.haut_mm) <= HAUT_MM) {
        c.avis = ST_PRIDE_AVIS_ACCORD;
    } else {
        c.avis = ST_PRIDE_AVIS_EXAMINER;
        c.verdict = ST_PRIDE_NOUS_CONFIRMER;
    }
    return c;
}

const char *st_pride_avis_code(st_pride_avis a)
{
    static const char *const C[] = {"refuse", "seul", "accord", "a_examiner"};
    return (size_t)a < sizeof C / sizeof *C ? C[a] : "seul";
}

void st_pride_phrase(ge_ds *out, const st_pride_comparaison *c, const st_pride_second *s, bool en)
{
    /* Arrondi vers le haut : une phrase « d'accord » ne cache pas un dépassement, ni l'inverse. */
    int p = (int)fmin(ceil(c->plat_mm - 1e-6), 1e9), h = (int)fmin(ceil(fabs(c->haut_mm) - 1e-6), 1e9);
    if (c->avis == ST_PRIDE_AVIS_REFUSE) {
        ge_ds_cat(out, en ? "Refused by the first calculation: the second one changes nothing."
                          : "Refusé par le premier calcul : le second n'y change rien.");
    } else if (c->avis == ST_PRIDE_AVIS_SEUL) {
        if (!s || s->err == ST_PRIDE_ABSENT) return;
        if (s->err == ST_PRIDE_PRODUIT_ABSENT) {
            ge_ds_cat(out, en ? "Second calculation postponed: precise data is unavailable."
                              : "Second calcul remis à plus tard : les données précises sont indisponibles.");
        } else {
            const char *r = s->err ? st_pride_texte(s->err, en)
                            : en   ? "both calculations are not about the same recording"
                                   : "les deux calculs ne portent pas sur le même enregistrement";
            st_ds_printf(out, en ? "Second calculation not done: %s. This does not affect the first one."
                                 : "Second calcul non fait : %s. Cela ne change rien au premier.", r);
        }
    } else if (c->avis == ST_PRIDE_AVIS_ACCORD) {
        st_ds_printf(out, en ? "Both calculations agree: %d mm horizontally, %d mm in height."
                             : "Les deux calculs sont d'accord : %d mm à plat, %d mm en hauteur.", p, h);
    } else if (c->grand) {
        st_ds_printf(out, en ? "Large difference: %d mm horizontally, %d mm in height. Recording 24 hours again is recommended."
                             : "Grand écart : %d mm à plat, %d mm en hauteur. Refaites de préférence un enregistrement de 24 h.", p, h);
    } else {
        st_ds_printf(out, en ? "Please check: %d mm difference horizontally, %d mm in height. Check the antenna and its height before accepting."
                             : "À examiner : %d mm d'écart à plat, %d mm en hauteur. Vérifiez l'antenne et sa hauteur avant d'accepter.", p, h);
    }
}
