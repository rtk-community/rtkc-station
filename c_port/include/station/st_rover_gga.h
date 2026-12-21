/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Rovers servis par le caster local de la Station (propre au C, page Vigie « État › Liaisons »,
 * bloc « Rovers connectés »). Un rover NTRIP envoie sa position (phrase NMEA GGA) au caster après
 * la réponse 200 ; le caster local ne s'en servait pas (lue puis jetée). Ici :
 * - st_rover_gga_feed garde la dernière phrase GGA complète reçue d'un rover (en mémoire
 *   seulement, effacée quand le rover s'en va : RGPD, AGENTS.md § 5, aucune position gardée) ;
 * - st_rover_gga_parse la lit (qualité de la solution, latitude, longitude), somme de contrôle
 *   vérifiée quand elle est présente.
 * Fonctions courtes en ligne : partagées par le moteur des chaînes (station-chaines), la lecture
 * de l'API (station-reseau) et le fuzz (station-reseau/fuzz, cible sr_vigie), sans dépendance
 * entre ces bibliothèques. Aucune allocation. */
#ifndef ST_ROVER_GGA_H
#define ST_ROVER_GGA_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ST_GGA_MAX 100 /* phrase NMEA : 82 caractères au plus ; marge pour les récepteurs bavards */

typedef struct {
    char line[ST_GGA_MAX];  /* ligne en cours de lecture */
    size_t n;
    bool skip;              /* ligne trop longue : ignorée jusqu'à la fin de ligne */
    char last[ST_GGA_MAX];  /* dernière phrase GGA complète (sans fin de ligne), "" : aucune */
    size_t last_n;
    uint64_t lines;         /* phrases GGA reçues */
} st_rover_gga;

/* Ajoute des octets reçus du rover ; vrai si une phrase GGA complète vient d'être gardée. */
static inline bool st_rover_gga_feed(st_rover_gga *g, const uint8_t *p, size_t n)
{
    bool got = false;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (c == '\n' || c == '\r') {
            if (!g->skip && g->n >= 7 && g->line[0] == '$' && memcmp(g->line + 3, "GGA,", 4) == 0) {
                memcpy(g->last, g->line, g->n);
                g->last_n = g->n;
                g->last[g->n] = 0;
                g->lines++;
                got = true;
            }
            g->n = 0;
            g->skip = false;
            continue;
        }
        if (g->skip) continue;
        if (g->n + 1 >= ST_GGA_MAX || c < 0x20 || c > 0x7e) {
            g->skip = true;
            g->n = 0;
            continue;
        }
        g->line[g->n++] = (char)c;
    }
    return got;
}

typedef struct {
    int quality;      /* champ 6 de GGA : 0 pas de position, 1 autonome, 2 DGNSS, 4 RTK fixe, 5 RTK flottant… */
    bool has_pos;     /* latitude et longitude lues */
    double lat, lon;  /* degrés */
} st_gga;

/* Champ k (0 : « $xxGGA ») de la phrase, sans la somme de contrôle. */
static inline bool st_gga_field(const char *s, size_t n, int k, const char **f, size_t *fn)
{
    size_t a = 0;
    int i = 0;
    for (size_t j = 0; j <= n; j++) {
        if (j == n || s[j] == ',' || s[j] == '*') {
            if (i == k) {
                *f = s + a;
                *fn = j - a;
                return true;
            }
            if (j == n || s[j] == '*') return false;
            i++;
            a = j + 1;
        }
    }
    return false;
}

/* Nombre décimal simple (chiffres, un point) ; faux si vide ou illisible. */
static inline bool st_gga_num(const char *s, size_t n, double *v)
{
    if (!n || n > 20) return false;
    double x = 0.0, d = 0.0;
    bool dot = false, any = false;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '.' && !dot) {
            dot = true;
            d = 1.0;
        } else if (s[i] >= '0' && s[i] <= '9') {
            any = true;
            if (dot) {
                d /= 10.0;
                x += (s[i] - '0') * d;
            } else {
                x = x * 10.0 + (s[i] - '0');
            }
        } else {
            return false;
        }
    }
    *v = x;
    return any;
}

static inline int st_gga_hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Lecture d'une phrase GGA (« $GPGGA,… », « $GNGGA,… ») ; faux si elle n'en est pas une, si la
 * somme de contrôle donnée est fausse ou si la qualité manque. */
static inline bool st_rover_gga_parse(const char *s, size_t n, st_gga *g)
{
    *g = (st_gga){0};
    if (n < 7 || s[0] != '$' || memcmp(s + 3, "GGA,", 4) != 0) return false;
    const char *star = memchr(s, '*', n);
    if (star) {
        size_t k = (size_t)(star - s);
        if (k + 3 > n) return false;
        int h = st_gga_hex(star[1]), l = st_gga_hex(star[2]);
        if (h < 0 || l < 0) return false;
        uint8_t x = 0;
        for (size_t i = 1; i < k; i++) x ^= (uint8_t)s[i];
        if (x != (uint8_t)(h * 16 + l)) return false;
    }
    const char *f;
    size_t fn;
    double q;
    if (!st_gga_field(s, n, 6, &f, &fn) || !st_gga_num(f, fn, &q) || q > 9.0) return false;
    g->quality = (int)q;
    const char *a, *b, *c, *d;
    size_t an, bn, cn, dn;
    double la, lo;
    if (st_gga_field(s, n, 2, &a, &an) && st_gga_field(s, n, 3, &b, &bn) && st_gga_field(s, n, 4, &c, &cn) &&
        st_gga_field(s, n, 5, &d, &dn) && st_gga_num(a, an, &la) && st_gga_num(c, cn, &lo) && bn == 1 && dn == 1 &&
        (b[0] == 'N' || b[0] == 'S') && (d[0] == 'E' || d[0] == 'W')) {
        double lat = floor(la / 100.0) + fmod(la, 100.0) / 60.0;
        double lon = floor(lo / 100.0) + fmod(lo, 100.0) / 60.0;
        if (lat <= 90.0 && lon <= 180.0 && fmod(la, 100.0) < 60.0 && fmod(lo, 100.0) < 60.0) {
            g->lat = b[0] == 'S' ? -lat : lat;
            g->lon = d[0] == 'W' ? -lon : lon;
            g->has_pos = true;
        }
    }
    return true;
}

#endif
