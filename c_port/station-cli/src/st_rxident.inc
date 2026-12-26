/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Inclus par st_rxsetup.c. Seulement après accord et écoute passive.
 * La liaison fournie par l'appelant reste la seule voie de lecture et
 * d'écriture. Aucune commande de réglage, de connexion ou de redémarrage. */
#include "station/st_firmware_unicore.h"

typedef struct {
    st_rxlink *io;
    bool mosaic;
    const char *port;
} rxid_liaison;

/* Les lecteurs de maintenance reconnaissent le modèle mais ne rendent pas
 * le nom du port. Attendre la fin de la ligne VERSIONA ou l'invite de lif
 * avant de leur livrer la réponse, y compris si elle arrive par fragments. */
static bool rxid_fin(rxid_liaison *l, const uint8_t *b, size_t n)
{
    ge_lines it;
    ge_sv ligne;
    bool liste = false;
    ge_lines_init(&it, (const char *)b, n);
    while (ge_lines_next(&it, &ligne)) {
        ligne = ge_sv_trim(ligne);
        if (!l->mosaic) {
            if (!ge_sv_starts_with(ligne, "#VERSIONA,")) continue;
            if (ligne.p + ligne.n == (const char *)b + n) return false;
            if (ge_sv_starts_with(ligne, "#VERSIONA,COM1,")) l->port = "uart1";
            if (ge_sv_starts_with(ligne, "#VERSIONA,COM2,")) l->port = "uart2";
            if (ge_sv_starts_with(ligne, "#VERSIONA,COM3,")) l->port = "usb";
            return true;
        }
        if (ge_sv_starts_with(ligne, "$R: lif")) liste = true;
        if (!liste || !ligne.n || ligne.p[ligne.n - 1] != '>') continue;
        if (ge_sv_eq(ligne, "USB1>")) l->port = "usb";
        if (ge_sv_eq(ligne, "USB2>")) l->port = "usb2";
        if (ge_sv_eq(ligne, "COM1>")) l->port = "uart1";
        if (ge_sv_eq(ligne, "COM2>")) l->port = "uart2";
        return true;
    }
    return false;
}

static int rxid_read(st_rxlink *link, uint8_t *b, size_t cap, int64_t fin, int *e)
{
    rxid_liaison *l = link->ctx;
    size_t n = 0;
    while (n < cap) {
        int k = l->io->read(l->io, b + n, cap - n, fin, e);
        if (k == ST_LK_TIMEOUT && n) break;
        if (k < 0) return k;
        if (!k) {
            *e = EPIPE;
            return ST_LK_ERR;
        }
        n += (size_t)k;
        if (rxid_fin(l, b, n) || st_fw_mono_ns() >= fin) break;
    }
    return (int)n;
}

static int rxid_write(st_rxlink *link, const void *b, size_t n, int *e)
{
    rxid_liaison *l = link->ctx;
    return l->io->write(l->io, b, n, e);
}

/* MON-VER : 30 octets logiciel + 10 matériel, extensions de 30 octets.
 * Une seule extension MOD complète. Aucun choix d'après la version,
 * le nom du périphérique, le protocole ou un préfixe de référence. */
static const char *rxid_ubx_modele(const uint8_t *b, size_t n)
{
    if (n < 70 || (n - 40) % 30) return nullptr;
    const char *modele = nullptr;
    for (size_t i = 40; i < n; i += 30) {
        const char *ext = (const char *)b + i;
        if (memcmp(ext, "MOD=", 4)) continue;
        if (modele) return nullptr;
        ge_sv mod = ge_sv_of(ext, strnlen(ext, 30));
        if (ge_sv_eq(mod, "MOD=ZED-F9P")) modele = "ublox_f9p";
        else if (ge_sv_eq(mod, "MOD=ZED-X20P")) modele = "ublox_x20p";
        else return nullptr;
    }
    return modele;
}

static int rxid_ubx(st_rxlink *io, const char **modele, ge_ds *err)
{
    ge_ubx_deframer d = {0};
    size_t n;
    uint8_t *requete = st_ubx_frame(0x0a, 0x04, nullptr, 0, &n);
    int e = ENOMEM, r = ST_LK_ERR;
    if (requete) {
        r = io->write(io, requete, n, &e);
        free(requete);
    }
    int64_t fin = st_fw_mono_ns() + 1000000000;
    while (!r && st_fw_mono_ns() < fin) {
        uint8_t b[4096];
        int k = io->read(io, b, sizeof b, fin, &e);
        if (k == ST_LK_TIMEOUT) break;
        if (k <= 0) {
            if (!k) e = EPIPE;
            r = k ? k : ST_LK_ERR;
            break;
        }
        e = ENOMEM;
        if (ge_ubx_deframer_push(&d, b, (size_t)k) != GC_OK) {
            r = ST_LK_ERR;
            break;
        }
        uint8_t cl, id, *p;
        while ((k = ge_ubx_deframer_next(&d, &cl, &id, &p, &n)) == GC_OK) {
            if (cl == 0x0a && id == 0x04 && n) {
                *modele = rxid_ubx_modele(p, n);
                free(p);
                ge_ubx_deframer_free(&d);
                return *modele ? 1 : 2;
            }
            free(p);
        }
        if (k != GC_NONE) r = ST_LK_ERR;
    }
    ge_ubx_deframer_free(&d);
    if (r == ST_LK_ERR) ge_ds_cat(err, strerror(e));
    return r;
}

/* 1 = modèle exact, 2 = réponse non prise en charge, 0 = silence, ST_LK_ERR ou ST_LK_CANCEL.
 * Chaînes statiques. Port inconnu si l'identification ne le précise pas. */
static int st_rx_identify(st_rxlink *io, const char **modele, ge_ds *err, const char **port)
{
    *modele = *port = nullptr;
    rxid_liaison l = {.io = io};
    st_rxlink lien = {.read = rxid_read, .write = rxid_write, .ctx = &l, .fd = -1, .cancel_fd = -1};
    st_fwu_version v;
    int r = st_fwu_version_query(&lien, 1000, &v, err);
    if (r < 0) return r;
    if (r) {
        ge_sv m = ge_sv_of(v.model.p, v.model.n);
        if (ge_sv_eq(m, "UM980")) *modele = "unicore_um980";
        if (ge_sv_eq(m, "UM982")) *modele = "unicore_um982";
        st_fwu_version_free(&v);
        if (*modele) *port = l.port;
        return *modele ? 1 : 2;
    }
    l = (rxid_liaison){.io = io, .mosaic = true};
    st_fw_ident id;
    r = st_fw_identify(&lien, 1000, &id, err);
    if (r < 0) return r;
    if (r) {
        ge_sv m = ge_sv_of(id.product.p ? id.product.p : "", id.product.n);
        if (ge_sv_eq(m, "mosaic-X5") || ge_sv_eq(m, "mosaic-G5") || ge_sv_eq(m, "mosaic")) {
            *modele = "septentrio_mosaic";
            *port = l.port;
        }
        st_fw_ident_free(&id);
        return *modele ? 1 : 2;
    }
    return rxid_ubx(io, modele, err);
}
