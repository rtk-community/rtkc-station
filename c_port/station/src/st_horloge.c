/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Horloge de la Station : durées monotones, sauts de l'heure, attente de la synchronisation
 * (voir st_horloge.h). C seulement : correction de sécurité sans équivalent dans le Rust. */
#define _DEFAULT_SOURCE
#include "station/st_horloge.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timex.h>
#include <time.h>

#include "st_util.h"

int64_t st_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t wsub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }

int64_t st_horloge_duree_ms(int64_t mur_debut, int64_t mur_fin, bool has_mono, int64_t mono_debut, int64_t mono_fin)
{
    return has_mono ? wsub(mono_fin, mono_debut) : wsub(mur_fin, mur_debut);
}

void st_horloge_veille_init(st_horloge_veille *v) { *v = (st_horloge_veille){0}; }

int64_t st_horloge_saut(st_horloge_veille *v, int64_t mur_ms, int64_t mono_ms, int64_t seuil_ms)
{
    int64_t ecart = wsub(mur_ms, mono_ms);
    if (!v->has) {
        v->has = true;
        v->ecart_ms = ecart;
        return 0;
    }
    int64_t saut = wsub(ecart, v->ecart_ms);
    v->ecart_ms = ecart;
    if (saut > seuil_ms || saut < -seuil_ms) return saut;
    return 0;
}

char *st_horloge_message_saut(int64_t saut_ms)
{
    ge_ds d = {0};
    /* arrondi à la seconde la plus proche, signe toujours écrit */
    int64_t s = saut_ms >= 0 ? (saut_ms + 500) / 1000 : -((-saut_ms + 500) / 1000);
    st_ds_printf(&d, "heure corrigée de %+lld s (horloge de la station remise à l'heure ; les durées de coupure "
                     "sont mesurées sur l'horloge monotone et ne comptent pas ce saut)",
                 (long long)s);
    return st_ds_take(&d);
}

st_horloge_etat st_horloge_etat_noyau(void)
{
    const char *f = getenv("ST_HORLOGE_ETAT");
    if (f && *f) {
        if (!strcmp(f, "synchro")) return ST_HORLOGE_SYNCHRO;
        if (!strcmp(f, "non")) return ST_HORLOGE_NON_SYNCHRO;
        return ST_HORLOGE_INCONNUE;
    }
    struct timex tx;
    memset(&tx, 0, sizeof tx); /* modes = 0 : lecture seule, sans privilège */
    int r = adjtimex(&tx);
    if (r < 0) return ST_HORLOGE_INCONNUE;
    return r == TIME_ERROR ? ST_HORLOGE_NON_SYNCHRO : ST_HORLOGE_SYNCHRO;
}

st_horloge_attente st_horloge_attendre(unsigned max_s, st_horloge_sonde sonde, st_horloge_dormir dormir, void *ctx,
                                       unsigned *attendu_s)
{
    *attendu_s = 0;
    for (;;) {
        st_horloge_etat e = sonde(ctx);
        if (e == ST_HORLOGE_SYNCHRO) return ST_HORLOGE_ATTENTE_SYNCHRO;
        if (e == ST_HORLOGE_INCONNUE) return ST_HORLOGE_ATTENTE_INCONNUE;
        if (*attendu_s >= max_s) return ST_HORLOGE_ATTENTE_DEPASSEE;
        dormir(ctx, 1000);
        ++*attendu_s;
    }
}

static st_horloge_etat sonde_noyau(void *ctx)
{
    (void)ctx;
    return st_horloge_etat_noyau();
}

static void dormir_vrai(void *ctx, unsigned ms)
{
    (void)ctx;
    struct timespec ts = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

int st_horloge_commande(const char *secondes)
{
    char *fin = nullptr;
    errno = 0;
    unsigned long n = secondes ? strtoul(secondes, &fin, 10) : 0;
    if (!secondes || !*secondes || *fin || errno || secondes[0] == '-' || n > ST_HORLOGE_ATTENTE_MAX_S) {
        fprintf(stderr, "--attendre-heure attend un nombre de secondes de 0 à %d\n", ST_HORLOGE_ATTENTE_MAX_S);
        return 2;
    }
    unsigned attendu = 0;
    switch (st_horloge_attendre((unsigned)n, sonde_noyau, dormir_vrai, nullptr, &attendu)) {
    case ST_HORLOGE_ATTENTE_SYNCHRO:
        fprintf(stderr, "heure synchronisée%s\n", attendu ? "" : " (sans attente)");
        if (attendu) fprintf(stderr, "attente de la synchronisation de l'heure : %u s\n", attendu);
        break;
    case ST_HORLOGE_ATTENTE_DEPASSEE:
        fprintf(stderr,
                "heure toujours non synchronisée après %u s : la station démarre quand même ; l'heure peut être "
                "fausse jusqu'à sa correction (événement « heure corrigée » dans la surveillance)\n",
                attendu);
        break;
    case ST_HORLOGE_ATTENTE_INCONNUE:
        fprintf(stderr, "état de synchronisation de l'heure illisible : démarrage sans attendre\n");
        break;
    }
    return 0;
}
