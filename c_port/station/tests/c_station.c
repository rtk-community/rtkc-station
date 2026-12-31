/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C du port de station-core (lot A, tranche 1). */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_advice.h"
#include "station/st_backoff.h"
#include "station/st_config.h"
#include "station/st_correction.h"
#include "station/st_horloge.h"
#include "station/st_json.h"
#include "station/st_rs.h"
#include "station/st_settings.h"

static void c_journal(const char *file, const char *fin, bool lisible)
{
    char dir[] = "/tmp/st-journal-XXXXXX", path[128];
    if (!mkdtemp(dir)) {
        C_CHECK(false, "journal : dossier temporaire");
        return;
    }
    snprintf(path, sizeof path, "%s/%s", dir, file);
    FILE *f = fopen(path, "wb");
    if (!f) {
        C_CHECK(false, "journal : fichier temporaire");
        rmdir(dir);
        return;
    }
    fputs("{\"a\":1}", f);
    fputs(fin, f);
    fclose(f);
    sj *line = sj_obj();
    C_CHECK(sj_set(line, "b", sj_u64(2)), "journal : préparer la reprise");
    st_journal_append(dir, file, line);
    sj_free(line);

    char voulu[128], lu[128];
    size_t n = strlen(fin);
    int len = snprintf(voulu, sizeof voulu, "{\"a\":1}%s%s{\"b\":2}\n", fin, n && fin[n - 1] == '\n' ? "" : "\n");
    f = fopen(path, "rb");
    C_CHECK(f && fread(lu, 1, sizeof lu, f) == (size_t)len && !memcmp(lu, voulu, (size_t)len),
            "journal : préfixe préservé et nouvelle ligne séparée");
    if (f) fclose(f);
    sj *entries = st_read_journal(dir, file, 2);
    uint64_t a, b;
    if (lisible) {
        C_CHECK(sj_len(entries) == 2 && sj_as_u64(sj_get(sj_at(entries, 0), "a"), &a) && a == 1 &&
                sj_as_u64(sj_get(sj_at(entries, 1), "b"), &b) && b == 2, "journal : lignes entières dans l'ordre");
    } else {
        C_CHECK(sj_len(entries) == 0, "journal : UTF-8 invalide hors coupure toujours refusé");
    }
    sj_free(entries);
    unlink(path);
    rmdir(dir);
}

#include "station/st_sky.h"

/* Une remise à l’heure peut laisser dans le ciel des satellites datés du futur.
 * Le premier relevé après la correction doit garder les seules mesures récentes. */
static void c_ciel_horloge(void)
{
    st_sky s;
    st_sky_new(&s, nullptr);
    const int64_t now = 1700000000000;
    const int64_t dates[] = {now + 3600000, now, now - ST_SKY_KEEP_MS, now - ST_SKY_KEEP_MS + 1, INT64_MIN};
    s.n_sats = s.cap_sats = sizeof dates / sizeof *dates;
    s.sats = calloc(s.n_sats, sizeof *s.sats);
    if (!s.sats) {
        C_CHECK(false, "allocation des satellites");
        s.n_sats = 0;
        st_sky_free(&s);
        return;
    }
    for (size_t i = 0; i < s.n_sats; i++) {
        s.sats[i].t = dates[i];
        snprintf(s.sats[i].sat_s, sizeof s.sats[i].sat_s, "G%02u", (unsigned)(i + 1) % 100u);
    }
    const st_sat_view *v;
    size_t n;
    C_CHECK(st_sky_view(&s, now, &v, &n) && n == 2 && !strcmp(v[0].sat, "G02") && !strcmp(v[1].sat, "G04"),
            "ciel après remise à l’heure : mesures de 0 à 9 999 ms uniquement");
    C_CHECK(st_sky_view(&s, now + 1, &v, &n) && n == 1 && !strcmp(v[0].sat, "G02"),
            "ciel : expiration à dix secondes");
    C_CHECK(st_sky_view(&s, now + 3600000, &v, &n) && n == 0, "une ancienne mesure ne réapparaît pas");
    st_sky_free(&s);
}

static void c_json(void)
{
    C_CHECK(sj_parse(nullptr, 0) == nullptr, "sj_parse(NULL, 0) refusé (texte vide)");
    C_CHECK(sj_parse(nullptr, 3) == nullptr, "sj_parse(NULL, 3)");
    sj *o = sj_obj();
    C_CHECK(sj_set(o, "b", sj_u64(1)) && sj_set(o, "a", sj_i64(-2)) && sj_set(o, "b", sj_f64(NAN)),
            "sj_set");
    ge_ds d = {0};
    sj_write(&d, o);
    C_CHECK(d.s && strcmp(d.s, "{\"a\":-2,\"b\":null}") == 0, "objet trié, NaN -> null");
    C_CHECK(sj_remove(o, "a") && !sj_remove(o, "a"), "sj_remove");
    C_CHECK(!sj_push(o, sj_null()), "sj_push sur un objet refusé");
    C_CHECK(!sj_set(nullptr, "x", sj_null()), "sj_set(NULL)");
    C_CHECK(sj_get(nullptr, "x") == nullptr && sj_at(nullptr, 0) == nullptr, "accès NULL");
    int64_t i;
    C_CHECK(!sj_as_i64(nullptr, &i), "sj_as_i64(NULL)");
    ge_ds_free(&d);
    sj_free(o);
    sj_free(nullptr);
}

static void c_dur(void)
{
    st_dur d;
    C_CHECK(!st_dur_from_secs_f64(-1.0, &d), "from_secs_f64(-1)");
    C_CHECK(!st_dur_from_secs_f64(NAN, &d), "from_secs_f64(NaN)");
    C_CHECK(!st_dur_from_secs_f64(INFINITY, &d), "from_secs_f64(inf)");
    C_CHECK(!st_dur_from_secs_f64(18446744073709551616.0, &d), "from_secs_f64(2^64)");
    C_CHECK(st_dur_from_secs_f64(0.4e-9, &d) && d.secs == 0 && d.nanos == 0, "0,4 ns -> 0");
    C_CHECK(st_dur_from_secs_f64(0.5e-9, &d) && d.secs == 0 && d.nanos == 1,
            "0,5e-9 (un peu plus que 0,5 ns) -> 1 ns");
    C_CHECK(st_dur_from_secs_f64(0x1p-31, &d) && d.nanos == 0, "2^-31 s -> 0");
    C_CHECK(st_dur_from_secs_f64(1.5, &d) && d.secs == 1 && d.nanos == 500000000, "1,5 s");
    C_CHECK(st_dur_from_secs_f64(0.9999999999, &d) && d.secs == 1 && d.nanos == 0, "retenue");
    st_dur s;
    C_CHECK(!st_dur_add((st_dur){UINT64_MAX, 999999999}, (st_dur){0, 1}, &s), "débordement");
    C_CHECK(st_backoff_classify(ST_NTRIP_BAD_RESPONSE, "HTTP/1.1 409 Conflict") ==
                    ST_CAUSE_CONFLICT &&
                st_backoff_classify(ST_NTRIP_BAD_RESPONSE, "500") == ST_CAUSE_DISCONNECT &&
                st_backoff_classify(ST_NTRIP_BAD_RESPONSE, nullptr) == ST_CAUSE_DISCONNECT &&
                st_backoff_classify(ST_NTRIP_UNAUTHORIZED, nullptr) == ST_CAUSE_UNAUTHORIZED &&
                st_backoff_classify(ST_NTRIP_MOUNTPOINT_NOT_FOUND, nullptr) == ST_CAUSE_NOT_FOUND &&
                st_backoff_classify(ST_NTRIP_CONFLICT, nullptr) == ST_CAUSE_CONFLICT &&
                st_backoff_classify(ST_NTRIP_OTHER, nullptr) == ST_CAUSE_DISCONNECT,
            "classify (essai classement_des_erreurs)");
}

/* `warn_if_readable_by_others` de config.rs : absent du port jusqu'à la vérification de bout en bout
 * (étape 3, Station autonome : la Station Rust reliée à un hub lui envoyait ce rapport, pas la C). */
static char g_cible[64], g_texte[512];
static int g_avertis;

static void note_avertissement(const char *target, const char *message)
{
    g_avertis++;
    snprintf(g_cible, sizeof g_cible, "%s", target);
    snprintf(g_texte, sizeof g_texte, "%s", message);
}

static void c_secret_lisible(void)
{
    char chemin[] = "/tmp/st-secret-XXXXXX";
    int fd = mkstemp(chemin);
    C_CHECK(fd >= 0 && write(fd, "motdepasse\n", 11) == 11, "fichier de secret d'essai");
    if (fd >= 0) close(fd);
    st_secret s = {chemin, nullptr};
    ge_ds v = {0}, e = {0};
    char attendu[600];
    snprintf(attendu, sizeof attendu, "le fichier de secret %s est lisible par d'autres comptes (chmod 600 conseillé)", chemin);
    st_secret_set_warn(note_avertissement);
    g_avertis = 0;
    C_CHECK(chmod(chemin, 0600) == 0 && st_secret_load(&s, "", &v, &e) == 1 && g_avertis == 0, "mode 600 : aucun avertissement");
    st_secret_free(&v);
    v = (ge_ds){0};
    C_CHECK(chmod(chemin, 0640) == 0 && st_secret_load(&s, "", &v, &e) == 1 && g_avertis == 1 &&
                strcmp(g_cible, "station_core::config") == 0 && strcmp(g_texte, attendu) == 0 &&
                v.s && strcmp(v.s, "motdepasse") == 0,
            "mode 640 : avertissement du Rust, au mot près, et le secret est lu quand même");
    st_secret_free(&v);
    v = (ge_ds){0};
    C_CHECK(chmod(chemin, 0604) == 0 && st_secret_load(&s, "", &v, &e) == 1 && g_avertis == 2, "mode 604 : avertissement");
    st_secret_free(&v);
    v = (ge_ds){0};
    st_secret_set_warn(nullptr);
    C_CHECK(st_secret_load(&s, "", &v, &e) == 1 && g_avertis == 2, "sans fonction d'avertissement : rien");
    st_secret_free(&v);
    ge_ds_free(&e);
    unlink(chemin);
}

/* Horloge (C seulement) : saut de l'heure murale repéré contre l'horloge monotone, durées
 * monotones, attente bornée de la synchronisation. Cas : Raspberry Pi sans pile d'horloge reparti
 * 69 min en retard après une coupure de courant, puis remis à l'heure d'un coup par chrony. */
typedef struct {
    int synchro_apres; /* -1 : jamais ; -2 : état illisible */
    int appels;
    unsigned dormi_ms;
} faux_temps;

static st_horloge_etat fausse_sonde(void *ctx)
{
    faux_temps *f = ctx;
    if (f->synchro_apres == -2) return ST_HORLOGE_INCONNUE;
    return f->synchro_apres >= 0 && f->appels++ >= f->synchro_apres ? ST_HORLOGE_SYNCHRO : ST_HORLOGE_NON_SYNCHRO;
}

static void faux_dormir(void *ctx, unsigned ms) { ((faux_temps *)ctx)->dormi_ms += ms; }

static void c_horloge(void)
{
    const int64_t mur = 1797600000000, mono = 5000;
    st_horloge_veille v;
    st_horloge_veille_init(&v);
    C_CHECK(st_horloge_saut(&v, mur, mono, ST_HORLOGE_SEUIL_MS) == 0, "premier relevé : pas de saut");
    C_CHECK(st_horloge_saut(&v, mur + 10000, mono + 10000, ST_HORLOGE_SEUIL_MS) == 0, "10 s sur les deux horloges");
    C_CHECK(st_horloge_saut(&v, mur + 21500, mono + 20000, ST_HORLOGE_SEUIL_MS) == 0, "dérive de 1,5 s : sous le seuil");
    C_CHECK(st_horloge_saut(&v, mur + 23000, mono + 20000 + 1500, ST_HORLOGE_SEUIL_MS) == 0,
            "dérive lente : la référence suit, pas de faux saut cumulé");
    int64_t s = st_horloge_saut(&v, mur + 33000 + 4140000, mono + 31500, ST_HORLOGE_SEUIL_MS);
    C_CHECK(s == 4140000, "heure remise à l'heure : saut de +4140 s repéré");
    C_CHECK(st_horloge_saut(&v, mur + 43000 + 4140000, mono + 41500, ST_HORLOGE_SEUIL_MS) == 0,
            "après le saut : plus rien");
    C_CHECK(st_horloge_saut(&v, mur + 50000, mono + 51500, ST_HORLOGE_SEUIL_MS) == -4143000,
            "heure reculée : saut négatif");
    char *m = st_horloge_message_saut(4140000);
    C_CHECK(m && strncmp(m, "heure corrigée de +4140 s", 25) == 0, "message « heure corrigée de +4140 s »");
    free(m);
    m = st_horloge_message_saut(-2600);
    C_CHECK(m && strncmp(m, "heure corrigée de -3 s", 22) == 0, "message d'un recul, arrondi à la seconde");
    free(m);
    /* Trou de flux de 5 s pendant lequel l'heure murale saute de 4 195 s : la durée monotone est
     * 5 s, l'heure murale en donnerait 4 200. */
    C_CHECK(st_horloge_duree_ms(mur, mur + 4200000, true, mono, mono + 5000) == 5000, "durée monotone");
    C_CHECK(st_horloge_duree_ms(mur, mur + 4200000, false, 0, 0) == 4200000, "sans horloge monotone : heure murale");
    unsigned att = 99;
    faux_temps f = {.synchro_apres = 0};
    C_CHECK(st_horloge_attendre(90, fausse_sonde, faux_dormir, &f, &att) == ST_HORLOGE_ATTENTE_SYNCHRO && att == 0 &&
                f.dormi_ms == 0,
            "heure déjà synchronisée : pas d'attente");
    f = (faux_temps){.synchro_apres = 7};
    C_CHECK(st_horloge_attendre(90, fausse_sonde, faux_dormir, &f, &att) == ST_HORLOGE_ATTENTE_SYNCHRO && att == 7 &&
                f.dormi_ms == 7000,
            "synchronisée après 7 s : 7 s d'attente");
    f = (faux_temps){.synchro_apres = -1};
    C_CHECK(st_horloge_attendre(90, fausse_sonde, faux_dormir, &f, &att) == ST_HORLOGE_ATTENTE_DEPASSEE && att == 90 &&
                f.dormi_ms == 90000,
            "jamais synchronisée : attente bornée à 90 s, puis démarrage");
    f = (faux_temps){.synchro_apres = -2};
    C_CHECK(st_horloge_attendre(90, fausse_sonde, faux_dormir, &f, &att) == ST_HORLOGE_ATTENTE_INCONNUE && att == 0,
            "état illisible : démarrage sans attendre");
    C_CHECK(st_horloge_commande("abc") == 2 && st_horloge_commande("-1") == 2 && st_horloge_commande("601") == 2 &&
                st_horloge_commande("") == 2,
            "--attendre-heure : nombre de secondes invalide refusé");
    setenv("ST_HORLOGE_ETAT", "synchro", 1);
    C_CHECK(st_horloge_etat_noyau() == ST_HORLOGE_SYNCHRO && st_horloge_commande("90") == 0,
            "--attendre-heure : heure synchronisée, sortie tout de suite");
    setenv("ST_HORLOGE_ETAT", "non", 1);
    C_CHECK(st_horloge_etat_noyau() == ST_HORLOGE_NON_SYNCHRO && st_horloge_commande("1") == 0,
            "--attendre-heure 1 : jamais synchronisée, rend 0 après 1 s (le service démarre)");
    unsetenv("ST_HORLOGE_ETAT");
    int64_t a = st_mono_ms(), b = st_mono_ms();
    C_CHECK(a > 0 && b >= a, "st_mono_ms croissante");
}

void run_c_provenance(void);
void run_c_u128(void);
void run_c_capacite32(void);
void run_c_toml11(void);
void run_c_enregistrement(void);

void run_c_specific(void)
{
    c_horloge();
    c_ciel_horloge();
    run_c_provenance();
    run_c_u128();
    run_c_capacite32();
    run_c_toml11();
    run_c_enregistrement();
    c_json();
    c_journal(ST_ADVICE_JOURNAL, "\n", true);
    c_journal(ST_SETTINGS_JOURNAL, "", true);
    c_journal(ST_ADVICE_JOURNAL, "\n{\"what\":\"avant la cou", true);
    c_journal(ST_SETTINGS_JOURNAL, "\n{\"what\":\"r\xc3", true);
    c_journal(ST_ADVICE_JOURNAL, "\n{\"what\":\"\xe2\x82", true);
    c_journal(ST_SETTINGS_JOURNAL, "\n{\"what\":\"\xf0\x9f\x8c", true);
    c_journal(ST_ADVICE_JOURNAL, "\n\xff\n", false);
    c_journal(ST_SETTINGS_JOURNAL, "\n{\"what\":\"\xff", false);
    c_dur();
    c_secret_lisible();
}
