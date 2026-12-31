/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Lecture bornée du fichier « pos_ » de PRIDE PPP-AR. Écrit d'après des fichiers rendus par le programme :
 * valeur dans les colonnes 1 à 60, nom du champ à partir de la colonne 61. */
#include <math.h>
#include <string.h>

#include "station/st_pride.h"

#define LIGNES_MAX 400
#define LIGNE_MAX 400
#define ETIQUETTE 60

static bool copier(char *out, size_t cap, ge_sv s)
{
    s = ge_sv_trim(s);
    if (!s.n || s.n >= cap) return false;
    for (size_t i = 0; i < s.n; i++)
        if (s.p[i] < ' ' || s.p[i] > '~') return false;
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return true;
}

/* k nombres finis en tête de s ; *reste : ce qui suit. */
static bool nombres(ge_sv s, double *v, size_t k, ge_sv *reste)
{
    ge_ws_iter it = ge_ws(s);
    ge_sv m;
    for (size_t i = 0; i < k; i++)
        if (!ge_ws_next(&it, &m) || !ge_parse_f64(m, &v[i]) || !isfinite(v[i])) return false;
    if (reste) *reste = (ge_sv){s.p + it.pos, s.n - it.pos};
    return true;
}

static bool epoque(ge_sv s, double *mjd)
{
    double v[6];
    long j;
    if (!nombres(s, v, 6, nullptr)) return false;
    for (int i = 0; i < 5; i++)
        if (v[i] != floor(v[i]) || v[i] < 0 || v[i] > 9999) return false;
    if (v[3] > 23 || v[4] > 59 || !(v[5] >= 0 && v[5] < 60)) return false;
    if (!st_pride_mjd((int)v[0], (unsigned)v[1], (unsigned)v[2], &j)) return false;
    *mjd = (double)j + (v[3] * 3600 + v[4] * 60 + v[5]) / 86400.0;
    return true;
}

/* « G  L1   1       0.32      0.77     64.24 » */
static bool centre_phase(ge_sv s, st_pride_pos *p)
{
    ge_ws_iter it = ge_ws(s);
    ge_sv sys, nom, bande;
    if (!ge_ws_next(&it, &sys) || !ge_ws_next(&it, &nom) || !ge_ws_next(&it, &bande)) return false;
    double v[3];
    if (!nombres((ge_sv){s.p + it.pos, s.n - it.pos}, v, 3, nullptr)) return false;
    int c = ge_sv_eq(sys, "G") ? ST_PRIDE_G : ge_sv_eq(sys, "E") ? ST_PRIDE_E : -1;
    if (c < 0) return true; /* autre constellation : sans usage ici */
    int k = ge_sv_eq(bande, "1") ? 0 : ge_sv_eq(bande, c == ST_PRIDE_G ? "2" : "5") ? 1 : -1;
    if (k < 0 || p->pco_lu[c][k]) return false;
    memcpy(p->pco_mm[c][k], v, sizeof v);
    p->pco_lu[c][k] = true;
    return true;
}

static bool marees(ge_sv s, st_pride_pos *p)
{
    ge_ws_iter it = ge_ws(s);
    ge_sv m;
    while (ge_ws_next(&it, &m)) {
        if (ge_sv_eq(m, "SOLID")) p->maree_solide = true;
        else if (ge_sv_eq(m, "POLE")) p->maree_pole = true;
        else if (ge_sv_starts_with(m, "OCEAN")) p->maree_ocean = true;
        else if (!ge_sv_eq(m, "NON") && !ge_sv_eq(m, "NONE")) return false;
    }
    return true;
}

/* « YES  GPS    49  GAL    40  BDS2 0 ... » */
static bool ambiguites(ge_sv s, st_pride_pos *p)
{
    ge_ws_iter it = ge_ws(s);
    ge_sv m, v;
    if (!ge_ws_next(&it, &m)) return false;
    p->ambiguites = ge_sv_eq(m, "YES");
    bool vu[ST_PRIDE_SYS] = {0};
    while (ge_ws_next(&it, &m)) {
        uint64_t u;
        if (!ge_ws_next(&it, &v) || !ge_parse_uint(v, 100000, &u)) return !p->ambiguites;
        int c = ge_sv_eq(m, "GPS") ? ST_PRIDE_G : ge_sv_eq(m, "GAL") ? ST_PRIDE_E : -1;
        if (c < 0) continue;
        if (vu[c]) return false;
        vu[c] = true;
        p->fixees[c] = (unsigned)u;
    }
    return true;
}

enum { C_STATION, C_MODE, C_DEBUT, C_FIN, C_PAS, C_ORB, C_CLK, C_BIA, C_ERP, C_ANT, C_ENH, C_TABLE, C_MAREE, C_AMB, C_N };
static const char *const CHAMPS[C_N] = {
    "STATION", "POS MODE/PRIORI (meter)", "OBS FIRST EPOCH", "OBS LAST EPOCH", "OBS INTERVAL (sec)", "SAT ORBIT",
    "SAT CLOCK", "SAT BIAS", "EARTH ROTATION PARAMETERS", "SITE ANTENNA TYPE", "SITE ANTENNA E/N/H (meter)",
    "TABLE ANTEX", "TIDES", "AMB FIXING"};

static bool champ(int c, ge_sv v, st_pride_pos *p)
{
    switch (c) {
    case C_STATION: return copier(p->station, sizeof p->station, v);
    case C_MODE: {
        ge_ws_iter it = ge_ws(v);
        ge_sv m;
        return ge_ws_next(&it, &m) && copier(p->mode, sizeof p->mode, m);
    }
    case C_DEBUT: return epoque(v, &p->debut_mjd);
    case C_FIN: return epoque(v, &p->fin_mjd);
    case C_PAS: return nombres(v, &p->pas_s, 1, nullptr) && p->pas_s > 0;
    case C_ORB: return copier(p->orbites, sizeof p->orbites, v);
    case C_CLK: return copier(p->horloges, sizeof p->horloges, v);
    case C_BIA: return copier(p->biais, sizeof p->biais, v);
    case C_ERP: return copier(p->rotation, sizeof p->rotation, v);
    case C_ANT: return copier(p->antenne, sizeof p->antenne, v);
    case C_ENH: return nombres(v, p->enh_m, 3, nullptr);
    case C_TABLE: return copier(p->table, sizeof p->table, v);
    case C_MAREE: return marees(v, p);
    default: return ambiguites(v, p);
    }
}

static bool position(ge_sv l, st_pride_pos *p)
{
    ge_ws_iter it = ge_ws(l);
    ge_sv nom;
    /* Mjd, X Y Z, six cofacteurs, Sig0, Nobs. */
    double v[12];
    ge_sv reste;
    if (!ge_ws_next(&it, &nom) || !ge_sv_eq(nom, p->station)) return false;
    if (!nombres((ge_sv){l.p + it.pos, l.n - it.pos}, v, 12, &reste) || ge_sv_trim(reste).n) return false;
    double r = sqrt(v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);
    if (!(r > 6.30e6 && r < 6.42e6)) return false;
    if (!(v[4] > 0 && v[5] > 0 && v[6] > 0 && v[10] > 0)) return false;
    if (!(v[11] >= 1 && v[11] <= 1e9) || v[11] != floor(v[11])) return false;
    if (!(v[0] >= p->debut_mjd - 0.01 && v[0] <= p->fin_mjd + 0.01)) return false;
    p->mjd = v[0];
    memcpy(p->ecef_m, v + 1, sizeof p->ecef_m);
    p->mesures = (unsigned long)v[11];
    return true;
}

bool st_pride_pos_lire(const char *t, size_t n, st_pride_pos *p)
{
    *p = (st_pride_pos){0};
    if (!t || !n || n > ST_PRIDE_POS_MAX || memchr(t, 0, n)) return false;
    ge_lines it;
    ge_lines_init(&it, t, n);
    ge_sv l;
    bool vu[C_N] = {0}, fin = false, titre = false, trouvee = false;
    size_t nl = 0;
    while (ge_lines_next(&it, &l)) {
        if (++nl > LIGNES_MAX || l.n > LIGNE_MAX) return false;
        if (fin) {
            if (!ge_sv_trim(l).n) continue;
            if (l.p[0] == '*') {
                if (titre) return false;
                titre = true;
                continue;
            }
            if (!titre || trouvee || !position(l, p)) return false;
            trouvee = true;
            continue;
        }
        if (l.n <= ETIQUETTE) continue;
        ge_sv nom = ge_sv_trim_end((ge_sv){l.p + ETIQUETTE, l.n - ETIQUETTE}), v = {l.p, ETIQUETTE};
        if (ge_sv_eq(nom, "END OF HEADER")) {
            for (int c = 0; c < C_N; c++)
                if (!vu[c]) return false;
            if (!(p->fin_mjd > p->debut_mjd)) return false;
            fin = true;
            continue;
        }
        if (ge_sv_starts_with(nom, "SITE ANTENNA PCO ")) {
            if (!centre_phase(v, p)) return false;
            continue;
        }
        for (int c = 0; c < C_N; c++)
            if (ge_sv_eq(nom, CHAMPS[c])) {
                if (vu[c] || !champ(c, v, p)) return false;
                vu[c] = true;
                break;
            }
    }
    return trouvee;
}
