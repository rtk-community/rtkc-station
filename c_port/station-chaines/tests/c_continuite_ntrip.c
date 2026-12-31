/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "c_pairs.h"
#include <errno.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_sat.h"
#include "gnss_codec/gc_station.h"
#include "station/st_horloge.h"
#include "station/st_settings.h"

#define CHECK(quoi, condition) ((condition) ? c_ok() : c_fail(quoi, #condition))

void c_continuite_ntrip(void);

enum { IN, ANCIEN, TEMOIN, NOUVEAU, N_PAIRS };
enum { TAILLE_MSM = 28 };

static bool configuration(const peer *p, st_config *cfg, st_config *apres, bool *modifiee)
{
    *modifiee = false;
    char toml[768], json[384];
    int n = snprintf(toml, sizeof toml,
                     "[[pipeline]]\nid=\"base\"\n[[pipeline.input]]\n"
                     "kind=\"tcp\"\naddress=\"127.0.0.1:%u\"\n[[pipeline.output]]\n"
                     "kind=\"ntrip\"\nversion=1\nhost=\"127.0.0.1\"\nport=%u\nmountpoint=\"AVANT\"\n"
                     "[[pipeline.output]]\nkind=\"ntrip\"\nversion=1\nhost=\"127.0.0.1\"\n"
                     "port=%u\nmountpoint=\"TEMOIN\"\ndrop_types=[1097]\n",
                     p[IN].port, p[ANCIEN].port, p[TEMOIN].port);
    if (n < 0 || (size_t)n >= sizeof toml || !st_config_parse(toml, (size_t)n, cfg)) return false;

    int j = snprintf(json, sizeof json,
                     "{\"op\":\"caster_set\",\"pipeline\":\"base\",\"index\":0,\"version\":1,"
                     "\"host\":\"127.0.0.1\",\"port\":%u,\"mountpoint\":\"APRES\"}", p[NOUVEAU].port);
    sj *v = j >= 0 && (size_t)j < sizeof json ? sj_parse(json, (size_t)j) : nullptr;
    st_change changement;
    st_te_doc doc;
    if (v && st_change_from_json(v, &changement)) {
        if (st_te_parse(toml, (size_t)n, &doc) == 0) {
            st_applied a = {0};
            ge_ds texte = {0}, erreur = {0};
            *modifiee = st_settings_apply(&doc, &changement, cfg, &a, &erreur) == 0 &&
                        st_te_display(&doc, &texte) && st_config_parse(texte.s, texte.len, apres);
            st_applied_free(&a);
            ge_ds_free(&texte);
            ge_ds_free(&erreur);
            st_te_doc_free(&doc);
        }
        st_change_free(&changement);
    }
    sj_free(v);
    return true;
}

/* Essai autonome sans socket. Les chaînes ouvertes utilisent leurs réglages
 * en mémoire. Après relecture, seule la destination éditée a changé. */
static bool bon_changement(const peer *p, const st_config *cfg, const st_config *apres)
{
    if (cfg->n_pipelines != 1 || apres->n_pipelines != 1) return false;
    const st_pipeline *ancien = &cfg->pipelines[0], *nouveau = &apres->pipelines[0];
    if (ancien->n_outputs != 2 || nouveau->n_outputs != 2 || nouveau->n_inputs != 1) return false;
    const st_output *a = &nouveau->outputs[0], *b = &nouveau->outputs[1];
    return strcmp(nouveau->id, "base") == 0 &&
           strcmp(nouveau->inputs[0].address, ancien->inputs[0].address) == 0 &&
           strcmp(ancien->outputs[0].mountpoint, "AVANT") == 0 && ancien->outputs[0].port == p[ANCIEN].port &&
           a->kind == ST_OUT_NTRIP && a->version == 1 && a->port == p[NOUVEAU].port &&
           strcmp(a->host, "127.0.0.1") == 0 && strcmp(a->mountpoint, "APRES") == 0 &&
           b->kind == ST_OUT_NTRIP && b->version == 1 && b->port == p[TEMOIN].port &&
           strcmp(b->host, "127.0.0.1") == 0 && strcmp(b->mountpoint, "TEMOIN") == 0 &&
           b->n_drop == 1 && b->drop_types[0] == 1097 && b->n_keep == 0;
}

static bool source(struct event_base *base, peer *p, const char *montage)
{
    char entete[1024] = {0};
    size_t n = 0;
    for (int i = 0; i < 3000 && n < sizeof entete - 1; i++) {
        pump(base);
        if (p->fd < 0) p->fd = accept(p->listener, nullptr, nullptr);
        if (p->fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            return false;
        }
        ssize_t lus = recv(p->fd, entete + n, sizeof entete - n - 1, MSG_DONTWAIT);
        if (lus < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (lus <= 0) return false;
        n += (size_t)lus;
        if (!strstr(entete, "\r\n\r\n")) continue;
        char attendu[64];
        int longueur = snprintf(attendu, sizeof attendu, " /%s\r\n", montage);
        const char *fin = strstr(entete, "\r\n");
        return longueur > 0 && (size_t)longueur < sizeof attendu &&
               !strncmp(entete, "SOURCE ", 7) && fin - entete >= longueur + 5 &&
               !memcmp(fin + 2 - longueur, attendu, (size_t)longueur) &&
               send(p->fd, "ICY 200 OK\r\n", 12, MSG_NOSIGNAL) == 12;
    }
    return false;
}

/* Chaque époque a des octets distincts, même pour un type identique. */
static bool envoyer(peer *p, unsigned type, unsigned epoque, uint8_t frame[TAILLE_MSM])
{
    uint8_t payload[22] = {0};
    gc_bitwriter w;
    gc_bw_init(&w, payload, sizeof payload);
    gc_bw_u(&w, type, 12);
    gc_bw_u(&w, 7, 12);
    gc_bw_u(&w, epoque, 30);
    gc_bw_bool(&w, false);
    size_t n;
    return gc_encode_frame(payload, sizeof payload, frame, TAILLE_MSM, &n) == GC_OK && n == TAILLE_MSM &&
           send(p->fd, frame, n, MSG_NOSIGNAL) == (ssize_t)n;
}

static bool recevoir(struct event_base *base, peer *p, const uint8_t frame[TAILLE_MSM])
{
    uint8_t recu[TAILLE_MSM];
    return read_bytes(base, p, recu, sizeof recu) && memcmp(frame, recu, sizeof recu) == 0;
}

static bool echange(struct event_base *base, peer *in, peer *a, peer *b, const uint8_t *pl, size_t longueur)
{
    uint8_t trame[GC_MAX_FRAME], recu[GC_MAX_FRAME];
    size_t n;
    return gc_encode_frame(pl, longueur, trame, sizeof trame, &n) == GC_OK &&
           send(in->fd, trame, n, MSG_NOSIGNAL) == (ssize_t)n &&
           read_bytes(base, a, recu, n) && memcmp(trame, recu, n) == 0 &&
           read_bytes(base, b, recu, n) && memcmp(trame, recu, n) == 0;
}

static bool observation(struct event_base *base, peer *in, peer *a, peer *b, double seconde)
{
    ge_obs_signal signal = {.sig = gc_signal_new(1, 'C'), .has_code = true, .code = 22000000.0,
                            .has_cnr = true, .cnr = 44.0, .has_lock = true, .lock_ms = 20000};
    ge_sat_obs sat = {.sat = gc_sat_new(GC_GPS, 8), .signals = &signal, .n_signals = 1, .cap_signals = 1};
    ge_epoch_obs ep = {.t = ge_epoch_from_gps(2400, seconde), .station_id = 7, .sats = &sat,
                       .n_sats = 1, .cap_sats = 1};
    ge_payloads mes = {0};
    bool ok = ge_encode_msm7(&ep, 7, &mes) == GC_OK && mes.n == 1 &&
              echange(base, in, a, b, mes.items[0].data, mes.items[0].len);
    ge_payloads_free(&mes);
    return ok;
}

static bool position(struct event_base *base, peer *in, peer *a, peer *b)
{
    gc_station_position v = {.msg_type = 1005, .station_id = 7, .x = 4201000.5, .y = 177000.25, .z = 4779000.75};
    uint8_t pl[GC_1005_MAX_LEN];
    size_t n;
    return gc_encode_1005(&v, pl, sizeof pl, &n) == GC_OK && echange(base, in, a, b, pl, n);
}

static bool mesure(st_shared *sh, size_t indice, const char *attendue, bool attente, uint64_t *duree)
{
    sj *r = st_shared_rtcm(sh);
    const sj *reprise = sj_get(sj_at(sj_get(r, "outputs"), indice), "recovery");
    const char *phase;
    size_t n;
    bool pending;
    bool ok = sj_as_str(sj_get(reprise, "phase"), &phase, &n) &&
              n == strlen(attendue) && memcmp(phase, attendue, n) == 0 &&
              sj_as_bool(sj_get(reprise, "pending"), &pending) && pending == attente &&
              sj_as_u64(sj_get(reprise, "duration_ms"), duree);
    sj_free(r);
    return ok;
}

static bool sans_plus(const peer *p)
{
    uint8_t octet;
    return recv(p->fd, &octet, sizeof octet, MSG_DONTWAIT) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}

static bool couper(peer *p)
{
    struct linger rst = {1, 0};
    if (setsockopt(p->fd, SOL_SOCKET, SO_LINGER, &rst, sizeof rst)) return false;
    close(p->fd);
    p->fd = -1;
    return true;
}

static bool reconnexion(struct event_base *base, st_chaines *ch, st_shared *sh, peer *p)
{
    uint8_t frame[TAILLE_MSM];
    peer *in = &p[IN], *ancien = &p[ANCIEN], *temoin = &p[TEMOIN];
    st_output_status *a = st_shared_output_mut(sh, 0, 0), *b = st_shared_output_mut(sh, 0, 1);
    bool ok = a && b && connected(base, in, false) && envoyer(in, 1077, 1000, frame) &&
              source(base, ancien, "AVANT") && source(base, temoin, "TEMOIN") &&
              recevoir(base, ancien, frame) && recevoir(base, temoin, frame);
    CHECK("RTCM initiale reçue sur les deux montages", ok);
    if (!ok) return false;
    uint64_t a_mesure, b_demarrage, b_suivi;
    CHECK("Le premier MSM sans satellite ne termine pas le démarrage",
          mesure(sh, 0, "startup", true, &a_mesure) && mesure(sh, 1, "startup", true, &b_demarrage));
    ok = observation(base, in, ancien, temoin, 1.5);
    CHECK("Une observation GNSS valide atteint chaque sortie", ok);
    if (!ok) return false;
    bool mesures = mesure(sh, 0, "startup", false, &a_mesure) && mesure(sh, 1, "startup", false, &b_demarrage);
    CHECK("Le démarrage est mesuré séparément pour les deux sorties", mesures);
    int64_t avant_coupure = st_mono_ms();
    ok = couper(ancien);
    CHECK("Coupure du premier caster", ok);
    if (!ok) return false;
    /* Une source ne lit plus le socket après son en-tête. Une écriture
     * déclenche le constat de coupure, avec un type écarté par le témoin. */
    for (int i = 0; i < 1000 && !a->has_next_retry_ms; i++) {
        if (i % 20 == 0 && !envoyer(in, 1097, (unsigned)(1100 + i), frame)) {
            c_fail("Détecter la coupure du caster", "l'entrée TCP a refusé la trame d'essai");
            return false;
        }
        pump(base);
    }
    ok = a->has_next_retry_ms && a->sessions == 1 && b->sessions == 1 &&
         envoyer(in, 1077, 2000, frame) && recevoir(base, temoin, frame);
    CHECK("Sortie témoin continue pendant l'attente de l'autre", ok);
    if (!ok) return false;

    uint64_t attente = 0;
    CHECK("Délai de reprise en cours pour la seule sortie coupée",
          mesure(sh, 0, "reconnect", true, &attente) && mesure(sh, 1, "startup", false, &b_suivi) &&
          mesures && b_suivi == b_demarrage);
    ok = st_chaines_reconnect_now(ch) == 1;
    CHECK("Une seule sortie est relancée", ok);
    if (!ok) return false;
    pump(base);
    ok = envoyer(in, 1077, 3000, frame) && source(base, ancien, "AVANT") &&
         recevoir(base, ancien, frame) && recevoir(base, temoin, frame) &&
         a->sessions == 2 && b->sessions == 1;
    CHECK("Reprise sur la nouvelle époque, sans rouvrir le témoin", ok);
    if (!ok) return false;
    CHECK("Un MSM sans satellite après reconnexion ne termine pas la mesure",
          mesure(sh, 0, "reconnect", true, &attente));
    ok = observation(base, in, ancien, temoin, 3.5);
    int64_t arrivee = st_mono_ms();
    CHECK("Première vraie observation reçue après reconnexion", ok);
    if (!ok) return false;
    bool lue = mesure(sh, 0, "reconnect", false, &a_mesure);
    CHECK("Dernière reprise figée, mesure bornée par l'interruption observée",
          lue && a_mesure >= attente && a_mesure <= (uint64_t)(arrivee - avant_coupure));
    if (lue && getenv("ST_MESURE_REPRISE"))
        fprintf(stderr, "reconnexion : Station %llu ms, témoin %lld ms\n",
                (unsigned long long)a_mesure, (long long)(arrivee - avant_coupure));

    ok = envoyer(in, 1097, 4000, frame) && recevoir(base, ancien, frame);
    for (int i = 0; ok && i < 200; i++) pump(base);
    ok = ok && sans_plus(ancien) && sans_plus(temoin);
    CHECK("Filtrage de la 1097 et absence de doublon après reconnexion", ok);
    return ok;
}

static bool redemarrage(struct event_base *base, st_shared *sh, peer *p)
{
    int64_t debut = st_mono_ms();
    uint8_t frame[TAILLE_MSM];
    peer *in = &p[IN], *nouveau = &p[NOUVEAU], *temoin = &p[TEMOIN];
    bool ok = connected(base, in, false) && envoyer(in, 1077, 5000, frame) &&
              source(base, nouveau, "APRES") && source(base, temoin, "TEMOIN") &&
              recevoir(base, nouveau, frame) && recevoir(base, temoin, frame) &&
              position(base, in, nouveau, temoin);
    CHECK("Premiers envois après redémarrage, dont la position de base", ok);
    if (!ok) return false;
    uint64_t nouveau_ms, temoin_ms;
    CHECK("La référence 1005 ne termine pas la mesure de démarrage",
          mesure(sh, 0, "startup", true, &nouveau_ms) && mesure(sh, 1, "startup", true, &temoin_ms));
    ok = observation(base, in, nouveau, temoin, 5.5);
    int64_t arrivee = st_mono_ms();
    bool lue = mesure(sh, 0, "startup", false, &nouveau_ms) && mesure(sh, 1, "startup", false, &temoin_ms);
    CHECK("Délai au démarrage mesuré pour le nouveau montage et le témoin", ok && lue);
    if (lue && getenv("ST_MESURE_REPRISE"))
        fprintf(stderr, "redémarrage : nouvelle sortie %llu ms, sortie témoin %llu ms, mesures reçues %lld ms\n",
                (unsigned long long)nouveau_ms, (unsigned long long)temoin_ms, (long long)(arrivee - debut));
    ok = ok && envoyer(in, 1097, 6000, frame) && recevoir(base, nouveau, frame);
    CHECK("Après redémarrage, nouveaux envois au montage choisi et témoin filtré", ok);
    for (int i = 0; ok && i < 200; i++) pump(base);
    int fd = accept(p[ANCIEN].listener, nullptr, nullptr);
    bool ferme = fd < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
    if (fd >= 0) close(fd);
    ok = ok && ferme && sans_plus(nouveau) && sans_plus(temoin);
    CHECK("Aucune connexion à l'ancien caster et aucune trame en trop après redémarrage", ok);
    return ok;
}

static bool essayer(const st_config *cfg, const char *dir, peer *p, bool reprise)
{
    struct event_base *base = event_base_new();
    st_shared *sh = base ? st_shared_new(cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts opts = {0};
    st_chaines *ch = sh ? st_chaines_start(base, cfg, dir, sh, &opts) : nullptr;
    CHECK("Démarrage des chaînes NTRIP", ch != nullptr);
    bool ok = ch && (reprise ? reconnexion(base, ch, sh, p) : redemarrage(base, sh, p));
    stop_local(base, ch, sh);
    for (size_t i = 0; i < N_PAIRS; i++) {
        if (p[i].fd >= 0) close(p[i].fd);
        p[i].fd = -1;
    }
    return ok;
}

void c_continuite_ntrip(void)
{
    char dir[] = "/tmp/c-continuite-XXXXXX";
    peer p[N_PAIRS] = {{-1, -1, 2101}, {-1, -1, 2102}, {-1, -1, 2103}, {-1, -1, 2104}};
    st_config cfg = {0}, apres = {0};
    bool modifiee = false;
    st_mode_herite_set(false);
    bool lue = configuration(p, &cfg, &apres, &modifiee);
    CHECK("Changer une destination sans socket laisse intacte la sortie témoin",
          lue && modifiee && bon_changement(p, &cfg, &apres));
    st_config_free(&cfg);
    st_config_free(&apres);

    bool temporaire = mkdtemp(dir) != nullptr;
    bool ports = temporaire;
    for (size_t i = 0; ports && i < N_PAIRS; i++) ports = listen_local(&p[i]);
    CHECK("Écoute sur quatre ports éphémères de la boucle locale", ports);
    if (ports && configuration(p, &cfg, &apres, &modifiee) && modifiee) {
        if (essayer(&cfg, dir, p, true)) essayer(&apres, dir, p, false);
    } else if (ports) {
        c_fail("Réglages pour les ports découverts", "les deux configurations doivent être lisibles");
    }
    for (size_t i = 0; i < N_PAIRS; i++) close_local(&p[i]);
    if (temporaire) rmdir(dir);
    st_config_free(&cfg);
    st_config_free(&apres);
    st_mode_herite_set(true);
}
