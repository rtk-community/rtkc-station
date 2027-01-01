/* SPDX-License-Identifier: AGPL-3.0-or-later
 * IGS SSR v1.00, tableaux 7, 8 et 12.
 * Les vecteurs sont construits sans l'encodeur du codec. */
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_sat.h"
#include "gnss_codec/gc_ssr.h"
#include "gnss_engine/ge_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int echecs;
#define VERIFIER(c)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "IGS SSR, ligne %d : %s\n", __LINE__, #c);                             \
            echecs++;                                                                              \
        }                                                                                          \
    } while (0)

static void bits(uint8_t *p, size_t *pos, unsigned valeur, unsigned largeur)
{
    while (largeur-- > 0) {
        if ((valeur >> largeur) & 1u) p[*pos / 8] |= (uint8_t)(128u >> (*pos % 8));
        (*pos)++;
    }
}

/* Même entrée binaire que le diagnostic Pilier et la vue du ciel de Station. */
static void verifier_flux(const uint8_t *trame, size_t n, unsigned cadres, unsigned ssr, unsigned crc)
{
    ge_feeder f;
    ge_feeder_new(&f);
    ge_epoch_obs *epochs = nullptr;
    size_t nombre = 0;
    ge_epoch instant = ge_epoch_from_unix_utc(1700000000.0, nullptr);
    VERIFIER(ge_feeder_push(&f, trame, n, instant, &epochs, &nombre) == GC_OK);
    VERIFIER(f.stats.frames == cadres && f.stats.ssr == ssr && f.framer.crc_errors == crc);
    for (size_t i = 0; i < nombre; i++) ge_epoch_obs_free(&epochs[i]);
    free(epochs);
    ge_feeder_free(&f);
}

static void entete(unsigned version, unsigned sous_type, unsigned epoque, bool valide)
{
    uint8_t p[48] = {0}, retour[sizeof p];
    size_t pos = 0, n = 0;
    bits(p, &pos, 4076, 12);
    bits(p, &pos, version, 3);
    bits(p, &pos, sous_type, 8);
    bits(p, &pos, epoque, 20);
    bits(p, &pos, 2, 4);
    bits(p, &pos, 1, 1);
    bits(p, &pos, 9, 4);      /* IOD SSR */
    bits(p, &pos, 0xA5C3, 16); /* fournisseur */
    bits(p, &pos, 6, 4);      /* solution */
    bits(p, &pos, 1, 1);      /* repère régional */
    bits(p, &pos, 1, 6);      /* nombre de satellites */
    bits(p, &pos, 17, 6);     /* satellite */
    bits(p, &pos, 11, 8);     /* IOD du satellite */
    pos += 22 + 20 + 20 + 21 + 19 + 19;
    if (sous_type == 23) pos += 22 + 21 + 27;
    size_t longueur = (pos + 7) / 8;

    gc_igs_ssr_header h;
    int rc = gc_decode_igs_ssr_header(p, longueur, &h);
    VERIFIER(rc == (valide ? GC_OK : GC_NONE));
    if (rc == GC_OK)
        VERIFIER(h.version == version && h.epoch_s == epoque && h.iod_ssr == 9 && h.provider_id == 0xA5C3 &&
                 h.solution_id == 6 && h.has_regional_crs && h.regional_crs && h.n_satellites == 1);

    gc_ssr_message m;
    rc = gc_decode_ssr(p, longueur, &m);
    VERIFIER(rc == (valide ? GC_OK : GC_NONE));
    if (rc == GC_OK) {
        VERIFIER(m.header.format.version == version && m.header.epoch_s == epoque && m.header.iod_ssr == 9 &&
                 m.header.provider_id == 0xA5C3 && m.header.solution_id == 6 &&
                 m.header.has_regional_crs && m.header.regional_crs);
        if (valide)
            VERIFIER(gc_encode_ssr_igs(&m, retour, sizeof retour, &n, nullptr) == GC_OK &&
                     n == longueur && memcmp(retour, p, n) == 0);
        gc_ssr_message_free(&m);
    }

    uint8_t trame[GC_MAX_FRAME];
    size_t nt = 0;
    rc = gc_encode_frame(p, longueur, trame, sizeof trame, &nt);
    VERIFIER(rc == GC_OK);
    if (rc == GC_OK) {
        verifier_flux(trame, nt, 1, valide ? 1 : 0, 0);
        /* Conserve les champs IGS et invalide seulement la somme de contrôle. */
        trame[nt - 1] = trame[nt - 1] == 0 ? 1 : 0;
        verifier_flux(trame, nt, 0, 0, 1);
    }
}

/* Le repère des orbites reste avant l'IOD dans le RTCM natif 1057. */
static void orbite_rtcm(void)
{
    uint8_t p[48] = {0}, retour[sizeof p];
    size_t pos = 0, n = 0;
    bits(p, &pos, 1057, 12);
    bits(p, &pos, 604799, 20);
    bits(p, &pos, 2, 4);
    bits(p, &pos, 1, 1);
    bits(p, &pos, 1, 1);
    bits(p, &pos, 9, 4);
    bits(p, &pos, 0xA5C3, 16);
    bits(p, &pos, 6, 4);
    bits(p, &pos, 1, 6);
    bits(p, &pos, 17, 6);
    bits(p, &pos, 11, 8);
    pos += 22 + 20 + 20 + 21 + 19 + 19;
    size_t longueur = (pos + 7) / 8;
    gc_ssr_message m;
    int rc = gc_decode_ssr(p, longueur, &m);
    VERIFIER(rc == GC_OK);
    if (rc == GC_OK) {
        VERIFIER(!m.header.format.igs && m.header.epoch_s == 604799 && m.header.iod_ssr == 9 &&
                 m.header.provider_id == 0xA5C3 && m.header.solution_id == 6 &&
                 m.header.has_regional_crs && m.header.regional_crs);
        VERIFIER(gc_encode_ssr_rtcm(&m, retour, sizeof retour, &n, nullptr) == GC_OK &&
                 n == longueur && memcmp(retour, p, n) == 0);
        gc_ssr_message_free(&m);
    }
}

static void ecriture_invalide(unsigned version, unsigned epoque, const char *champ, double valeur)
{
    gc_ssr_message m = {
        .header = {.format = {.igs = true, .version = (uint8_t)version}, .constellation = GC_GPS,
                   .kind = GC_SSR_CLOCK, .epoch_s = epoque},
        .body = {.kind = GC_SSR_CLOCK}
    };
    uint8_t p[32];
    gc_ssr_encode_error err;
    int rc = gc_encode_ssr_igs(&m, p, sizeof p, nullptr, &err);
    VERIFIER(rc == GC_ERR_DOMAIN);
    if (rc == GC_ERR_DOMAIN)
        VERIFIER(err.kind == GC_SSR_ENC_HEADER && err.value == valeur &&
                 err.field && strcmp(err.field, champ) == 0);
    gc_ssr_encoded morceaux;
    VERIFIER(gc_encode_ssr_igs_split(&m, &morceaux) == GC_OK);
    VERIFIER(morceaux.n_payloads == 0 && morceaux.has_error);
    gc_ssr_encoded_free(&morceaux);
}

/* IDF024 du tableau 7, incluant les emplacements réservés et l'inversion d'indice. */
static void signaux(void)
{
    static const struct {
        gc_constellation c;
        const char *table;
    } refs[] = {
        {GC_GPS,    "1C 1P 1W 1S 1L 2C 2D 2S 2L -- 2P 2W -- -- 5I 5Q"},
        {GC_GLONASS,"1C 1P 2C 2P 4A 4B 6A 6B 3I 3Q"},
        {GC_GALILEO,"1A 1B 1C -- -- 5I 5Q -- 7I 7Q -- -- -- -- 6A 6B 6C"},
        {GC_QZSS,   "1C 1S 1L 2S 2L -- 5I 5Q -- 6S 6L -- -- -- -- -- -- 6E"},
        {GC_BEIDOU, "2I 2Q -- 6I 6Q -- 7I 7Q -- 1D 1P -- 5D 5P -- 1A -- -- 6A"},
        {GC_SBAS,   "1C 5I 5Q"}
    };
    for (size_t c = 0; c < sizeof refs / sizeof *refs; c++) {
        const char *table = refs[c].table;
        size_t longueur = strlen(table);
        for (uint8_t i = 0; i < 32; i++) {
            gc_signal attendu, lu;
            int rc = gc_igs_signal(refs[c].c, i, &lu);
            if (3u * i >= longueur || table[3u * i] == '-') {
                VERIFIER(rc == GC_NONE);
                continue;
            }
            uint8_t retour = 255;
            VERIFIER(gc_signal_parse(table + 3u * i, 2, &attendu) == GC_OK);
            VERIFIER(rc == GC_OK && gc_signal_eq(lu, attendu));
            VERIFIER(gc_igs_signal_indicator(refs[c].c, attendu, &retour) == GC_OK && retour == i);
        }
    }
}

int main(void)
{
    entete(1, 21, 0, true);
    entete(1, 23, 604799, true);
    entete(1, 21, 604800, false);
    entete(1, 23, 1048575, false);
    entete(0, 21, 0, true);
    entete(6, 21, 0, true);
    entete(7, 21, 0, false);
    orbite_rtcm();
    ecriture_invalide(1, 604800, "époque", 604800);
    ecriture_invalide(7, 0, "version IGS SSR", 7);
    ecriture_invalide(8, 0, "version IGS SSR", 8);
    signaux();
    printf("test_igs_ssr : %d échec(s)\n", echecs);
    return echecs != 0;
}
