/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Inclus par st_rxsetup.c. Seulement après accord et écoute passive.
 * La liaison fournie par l'appelant reste la seule voie de lecture et
 * d'écriture. Aucune commande de réglage, de connexion ou de redémarrage. */
#include "station/st_firmware_unicore.h"
#include "station/st_update.h"

/* Seule l'empreinte du couple produit / numéro reste dans le dossier privé.
 * Ni le chemin USB ni la version du logiciel ne désignent un exemplaire. */
typedef struct {
    char key[65];
} rx_identity;

static void rxid_serial(rx_identity *id, ge_sv product, ge_sv serial)
{
    if (!serial.p || serial.n < 4 || serial.n > 66 || product.n > 32) return;
    bool digit = false;
    for (size_t i = 0; i < serial.n; i++) {
        char c = serial.p[i];
        if (c >= '1' && c <= '9') digit = true;
        else if (c != '0' && c != '-' && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z')) return;
    }
    if (!digit) return;
    char pair[32 + 1 + 66];
    memcpy(pair, product.p, product.n);
    pair[product.n] = '/';
    memcpy(pair + product.n + 1, serial.p, serial.n);
    st_upd_sha256_hex(pair, product.n + 1 + serial.n, id->key);
}

/* N4, VERSIONA : modèle, logiciel, matériel, Psn, autorisations, date.
 * Un Psn absent (« - ») ou tronqué ne permet aucune reprise différée. */
static void rxid_psn(rx_identity *id, ge_sv line)
{
    const char *end = line.p + line.n;
    const char *p = memchr(line.p, ';', line.n);
    ge_sv fields[4];
    for (size_t i = 0; i < 4; ++i) {
        if (!p || end - p < 3 || p[1] != '"') return;
        const char *start = p + 2;
        p = memchr(start, '"', (size_t)(end - start));
        if (!p || p + 1 == end || p[1] != ',') return;
        fields[i] = ge_sv_of(start, (size_t)(p - start));
        p++;
    }
    rxid_serial(id, fields[0], fields[3]);
}

typedef struct {
    st_rxlink *io;
    rx_identity *identity;
    bool mosaic;
    const char *port;
} rxid_liaison;

/* Les lecteurs de maintenance reconnaissent le modèle mais ne rendent pas
 * le nom du port. Attendre la fin de la ligne VERSIONA ou l'invite de lif
 * avant de leur livrer la réponse, y compris si elle arrive par fragments. */
static bool rxid_fin(rxid_liaison *l, const uint8_t *b, size_t n)
{
    if (!l->mosaic) {
        /* Une trame binaire peut précéder la réponse sans fin de ligne. */
        const char *p = sm_memmem((const char *)b, n, "#VERSIONA,", 10);
        const char *fin = p ? memchr(p, '\n', (size_t)((const char *)b + n - p)) : nullptr;
        if (!fin) return false;
        ge_sv version = ge_sv_trim(ge_sv_of(p, (size_t)(fin - p)));
        rxid_psn(l->identity, version);
        if (ge_sv_starts_with(version, "#VERSIONA,COM1,")) l->port = "uart1";
        if (ge_sv_starts_with(version, "#VERSIONA,COM2,")) l->port = "uart2";
        if (ge_sv_starts_with(version, "#VERSIONA,COM3,")) l->port = "usb";
        return true;
    }
    ge_lines it;
    ge_sv ligne;
    bool liste = false;
    ge_lines_init(&it, (const char *)b, n);
    while (ge_lines_next(&it, &ligne)) {
        ligne = ge_sv_trim(ligne);
        if (sm_memmem(ligne.p, ligne.n, "$R: lif", 7)) liste = true;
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

static int rxid_ubx(st_rxlink *io, const char **modele, rx_identity *identity, ge_ds *err)
{
    ge_ubx_deframer d = {0};
    size_t n;
    /* MON-VER, puis SEC-UNIQID uniquement pour un modèle reconnu. */
    uint8_t cls = identity ? 0x27 : 0x0a, msg = identity ? 0x03 : 0x04;
    uint8_t *requete = st_ubx_frame(cls, msg, nullptr, 0, &n);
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
            if (cl == cls && id == msg && n) {
                if (!identity) {
                    *modele = rxid_ubx_modele(p, n);
                } else if ((n == 9 && p[0] == 1) || (n == 10 && p[0] == 2)) {
                    /* SEC-UNIQID v1 et v2 : 3 octets réservés, puis 40 ou 48 bits. */
                    bool nonzero = false, valid = false;
                    for (size_t i = 4; i < n; ++i) {
                        nonzero |= p[i] != 0;
                        valid |= p[i] != 0xff;
                    }
                    if (nonzero && valid) st_upd_sha256_hex(p + 4, n - 4, identity->key);
                }
                free(p);
                ge_ubx_deframer_free(&d);
                return (identity ? identity->key[0] != 0 : *modele != nullptr) ? 1 : 2;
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
static int st_rx_identify(st_rxlink *io, const char **modele, ge_ds *err, const char **port, rx_identity *identity)
{
    *modele = *port = nullptr;
    *identity = (rx_identity){0};
    rxid_liaison l = {.io = io, .identity = identity};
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
            rxid_serial(identity, m, ge_sv_of(id.serial.p, id.serial.n));
            *port = l.port;
        }
        st_fw_ident_free(&id);
        return *modele ? 1 : 2;
    }
    return rxid_ubx(io, modele, nullptr, err);
}
