/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Cibles libFuzzer de la liste des antennes de l'IGS. FZ_CIBLE choisit l'entrée lue :
 *   0 atx : fichier ANTEX téléchargé (st_atx_lire, st_atx_verifier, st_atx_edition) ; invariants
 *           de la liste (noms triés, distincts, ASCII imprimable, 20 caractères au plus,
 *           décalages finis, comptes cohérents) ;
 *   1 ant : premier octet = aiguillage, le reste : antennes.toml, antennes-igs.json, adresse
 *           saisie (st_ant_adresse_valide), corps JSON des réglages de la page, fichier reçu
 *           (st_antennes_traiter, sans écriture). */
#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_antex.h"
#if FZ_CIBLE == 1
#include "station/st_antennes.h"
#endif

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n);

#if FZ_CIBLE == 0
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    st_atx_liste l;
    st_atx_err e = st_atx_lire(p, n, &l);
    if (e == ST_ATX_OK) {
        if (l.n > ST_ATX_MAX_ANTENNES || l.n_sans_g01 > l.n) abort();
        for (size_t i = 0; i < l.n; i++) {
            size_t m = strlen(l.a[i].nom);
            if (m == 0 || m > ST_ATX_NOM) abort();
            for (size_t j = 0; j < m; j++)
                if (l.a[i].nom[j] < 0x20 || l.a[i].nom[j] > 0x7e) abort();
            if (l.a[i].nom[m - 1] == ' ') abort();
            if (i && strcmp(l.a[i - 1].nom, l.a[i].nom) >= 0) abort();
            for (size_t j = 0; l.a[i].g01 && j < 3; j++)
                if (!isfinite(l.a[i].neu[j]) || !isfinite(st_atx_arrondi2(l.a[i].neu[j]))) abort();
        }
        st_atx_err v = st_atx_verifier(p, n, &l);
        if (v == ST_ATX_OK && (l.n == 0 || (l.version_majeure != 1 && l.version_majeure != 2))) abort();
        if (strlen(l.edition) > ST_ATX_EDITION) abort();
    } else if (l.n != 0 || l.a) {
        abort();
    }
    st_atx_liberer(&l);
    char ed[ST_ATX_EDITION + 1];
    if (st_atx_edition((const char *)p, n, ed) && (strlen(ed) < 7 || strlen(ed) > ST_ATX_EDITION)) abort();
    (void)st_atx_message(e);
    return 0;
}
#else
static st_antennes *g_ant;

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    if (!g_ant) {
        /* Dossier sans fichier : réglages par défaut (éteint), aucune liste ; jamais écrit. */
        g_ant = st_antennes_new(nullptr, "/nonexistent-fz-antennes");
        if (!g_ant) abort();
    }
    if (n == 0) return 0;
    const char *t = (const char *)p + 1;
    size_t m = n - 1;
    ge_ds e = {0}, norm = {0};
    switch (p[0] % 5) {
    case 0: {
        st_ant_reglages r;
        st_ant_reglages_defaut(&r);
        if (st_ant_reglages_texte_lire(t, m, &r, &e)) {
            ge_ds d = {0};
            st_ant_reglages_texte(&d, &r);
            st_ant_reglages r2;
            ge_ds e2 = {0};
            /* Le texte écrit se relit à l'identique. */
            if (!d.oom && (!st_ant_reglages_texte_lire(d.s, d.len, &r2, &e2) || r2.telechargement != r.telechargement ||
                           strcmp(r2.adresse, r.adresse) != 0))
                abort();
            ge_ds_free(&d);
            ge_ds_free(&e2);
        }
        break;
    }
    case 1:
        if (st_antennes_etat_lire_texte(g_ant, t, m)) {
            sj *l = st_antennes_liste(g_ant), *v = st_antennes_vue(g_ant);
            if (!l || !v) abort();
            sj_free(l);
            sj_free(v);
        }
        break;
    case 2:
        if (st_ant_adresse_valide(t, m, &norm, &e)) {
            ge_ds n2 = {0}, e2 = {0};
            /* Forme normalisée : acceptée et inchangée. */
            if (!norm.oom && (norm.len > ST_ANT_ADRESSE_MAX || !st_ant_adresse_valide(norm.s, norm.len, &n2, &e2) ||
                              strcmp(n2.s, norm.s) != 0))
                abort();
            ge_ds_free(&n2);
            ge_ds_free(&e2);
        } else if (!e.len && !e.oom) {
            abort();
        }
        break;
    case 3: {
        /* Corps des réglages : refusés seulement (aucune écriture : le dossier n'existe pas). */
        sj *patch = sj_parse(t, m);
        if (patch && st_antennes_appliquer(g_ant, patch, &e)) abort();
        sj_free(patch);
        break;
    }
    default:
        (void)st_antennes_traiter(g_ant, "https://x/igs20_2447.atx", (const uint8_t *)t, m, false, &e);
        break;
    }
    ge_ds_free(&e);
    ge_ds_free(&norm);
    return 0;
}
#endif
