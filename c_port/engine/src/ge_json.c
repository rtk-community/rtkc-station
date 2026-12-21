/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Écriture JSON au format de serde_json 1.0.154 (voir ge_json.h). */
#include "ge_json.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"

void ge_json_str(ge_ds *d, const char *p, size_t n)
{
    static const char HEX[] = "0123456789abcdef";
    ge_ds_ch(d, '"');
    size_t start = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        const char *esc = nullptr;
        char u[7];
        if (c == '"')
            esc = "\\\"";
        else if (c == '\\')
            esc = "\\\\";
        else if (c < 0x20) {
            switch (c) {
            case 0x08: esc = "\\b"; break;
            case 0x09: esc = "\\t"; break;
            case 0x0A: esc = "\\n"; break;
            case 0x0C: esc = "\\f"; break;
            case 0x0D: esc = "\\r"; break;
            default:
                u[0] = '\\';
                u[1] = 'u';
                u[2] = '0';
                u[3] = '0';
                u[4] = HEX[c >> 4];
                u[5] = HEX[c & 15];
                u[6] = 0;
                esc = u;
            }
        }
        if (esc) {
            ge_ds_catn(d, p + start, i - start);
            ge_ds_cat(d, esc);
            start = i + 1;
        }
    }
    ge_ds_catn(d, p + start, n - start);
    ge_ds_ch(d, '"');
}


/* f64 comme serde_json 1.0.154 (zmij `format_finite` : plus court, notation fixe pour un
 * exposant décimal de −5 à 15, sinon « 1.234e+33 »), `null` si non fini. */
void ge_json_f64(ge_ds *d, double v)
{
    if (!isfinite(v)) {
        ge_ds_cat(d, "null");
        return;
    }
    if (v == 0.0) {
        ge_ds_cat(d, signbit(v) ? "-0.0" : "0.0");
        return;
    }
    /* chiffres les plus courts : ceux de `{}` (même algorithme du plus court, même choix),
     * écrits sans exposant par Rust : partie entière, point, partie décimale */
    char buf[400];
    size_t n = gc_fmt_display(buf, sizeof buf, fabs(v));
    if (n >= sizeof buf) n = sizeof buf - 1;
    size_t ip = 0;
    while (ip < n && buf[ip] != '.') ip++;
    const char *fr = ip < n ? buf + ip + 1 : buf + n;
    size_t fn = ip < n ? n - ip - 1 : 0;
    char dig[400];
    size_t nd = 0;
    long kk;
    if (!(ip == 1 && buf[0] == '0')) {
        memcpy(dig, buf, ip);
        memcpy(dig + ip, fr, fn);
        nd = ip + fn;
        kk = (long)ip;
    } else {
        size_t z = 0;
        while (z < fn && fr[z] == '0') z++;
        memcpy(dig, fr + z, fn - z);
        nd = fn - z;
        kk = -(long)z;
    }
    while (nd > 1 && dig[nd - 1] == '0') nd--;
    /* Valeur exactement à mi-chemin entre deux candidats du dernier chiffre (chiffres exacts :
     * ceux écrits, le dernier diminué de 1, suivis de « 5 ») : `{}` arrondit vers le haut, zmij
     * (serde_json 1.0.154) non :
     * - cas général (chiffre « supplémentaire » de zmij) : seul « 2,5 » est ramené à 2
     *   (`Round 2.5 to 2`), « 7,5 » donne 8 comme `{}` ;
     * - puissance de deux normale (mantisse nulle, autre chemin de zmij) : arrondi vers le bas
     *   tant que le candidat inférieur se relit en la même valeur.
     * Les 2 046 puissances de deux et les mi-chemins sont vérifiés par l'oracle. */
    uint64_t bits;
    memcpy(&bits, &v, sizeof bits);
    bool pow2 = (bits & UINT64_C(0x000FFFFFFFFFFFFF)) == 0 && (bits & UINT64_C(0x7FF0000000000000)) != 0;
    if (nd >= 1 && nd <= 17 && dig[nd - 1] >= '1') {
        char ex[64], m[48];
        int k = snprintf(ex, sizeof ex, "%.40e", fabs(v));
        size_t nm = 0;
        for (int i = 0; k > 0 && i < k && i < (int)sizeof ex && ex[i] != 'e'; i++)
            if (ex[i] >= '0' && ex[i] <= '9') m[nm++] = ex[i];
        while (nm > 0 && m[nm - 1] == '0') nm--;
        bool tie = nm == nd + 1 && m[nd] == '5' && m[nd - 1] + 1 == dig[nd - 1] && memcmp(m, dig, nd - 1) == 0;
        if (tie && !pow2 && m[nd - 1] == '2') {
            dig[nd - 1] = '2';
        } else if (tie && pow2) {
            char cand[64];
            snprintf(cand, sizeof cand, "0.%.*se%ld", (int)nd - 1, dig, kk);
            size_t cl = strlen(cand);
            /* insère le chiffre inférieur avant l'exposant */
            char cand2[72];
            size_t epos = 0;
            while (epos < cl && cand[epos] != 'e') epos++;
            memcpy(cand2, cand, epos);
            cand2[epos] = m[nd - 1];
            memcpy(cand2 + epos + 1, cand + epos, cl - epos + 1);
            if (strtod(cand2, nullptr) == fabs(v)) dig[nd - 1] = m[nd - 1];
        }
    }
    long length = (long)nd, k = kk - length;
    if (signbit(v)) ge_ds_ch(d, '-');
    if (0 <= k && kk <= 16) {
        ge_ds_catn(d, dig, nd);
        ge_ds_rep(d, '0', (size_t)k);
        ge_ds_cat(d, ".0");
    } else if (0 < kk && kk <= 16) {
        ge_ds_catn(d, dig, (size_t)kk);
        ge_ds_ch(d, '.');
        ge_ds_catn(d, dig + kk, nd - (size_t)kk);
    } else if (-5 < kk && kk <= 0) {
        ge_ds_cat(d, "0.");
        ge_ds_rep(d, '0', (size_t)(-kk));
        ge_ds_catn(d, dig, nd);
    } else {
        ge_ds_ch(d, dig[0]);
        if (length > 1) {
            ge_ds_ch(d, '.');
            ge_ds_catn(d, dig + 1, nd - 1);
        }
        /* zmij (serde_json 1.0.154) : « e », signe toujours écrit, chiffres sans remplissage */
        ge_ds_ch(d, 'e');
        ge_ds_ch(d, kk - 1 < 0 ? '-' : '+');
        ge_ds_int(d, kk - 1 < 0 ? -(kk - 1) : kk - 1, 0, false);
    }
}

void ge_json_key(ge_ds *d, const char *k, bool first)
{
    if (!first) ge_ds_ch(d, ',');
    ge_json_str(d, k, strlen(k));
    ge_ds_ch(d, ':');
}
