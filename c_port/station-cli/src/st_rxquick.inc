/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Inclus par st_rxsetup.c. Réglage conseillé après accord explicite.
 * Un seul descripteur est conservé jusqu'à la dernière réponse. */
#include "st_rxident.inc"

/* Continuer à écouter pendant l'identification et la lecture des clés.
 * Une mesure tardive arrête la procédure avant la première écriture de profil. */
typedef struct {
    lk_t *l;
    ge_ds bytes;
    bool observations;
} rx_listen;

static bool listening_ok(rx_listen *s)
{
    if (s->bytes.oom || s->bytes.len > 512 * 1024 || s->observations) return false;
    if (s->bytes.len) {
        st_sniff a;
        if (!st_sniff_buf((const uint8_t *)s->bytes.s, s->bytes.len, &a)) return false;
        s->observations = a.has_observations;
    }
    return !s->observations;
}

static ssize_t listen_read(void *ctx, uint8_t *b, size_t n, int64_t ms)
{
    rx_listen *s = ctx;
    ssize_t k = lk_read(s->l, b, n, ms);
    if (k > 0) {
        ge_ds_catn(&s->bytes, (const char *)b, (size_t)k);
        if (s->bytes.oom || s->bytes.len > 512 * 1024) {
            errno = ENOBUFS;
            return -1;
        }
    }
    return k;
}

static bool rx_stopping(const lk_t *l)
{
    struct pollfd p = {.fd = l->cancel, .events = POLLIN};
    return poll(&p, 1, 0) != 0;
}

static int listen_write(void *ctx, const uint8_t *p, size_t n)
{
    rx_listen *s = ctx;
    if (!listening_ok(s) || rx_stopping(s->l)) return ECANCELED;
    return lk_write(s->l, p, n);
}

static void quick_result(rxjob *j, const char *model, const char *backup, int status,
                         const char *code, const char *msg, const st_rxreport *v)
{
    bool already = !code && !v;
    sj *o = code ? st_rx_err_json(code, msg) : sj_obj();
    if (o && sj_set(o, "already", sj_bool(already)) && sj_set(o, "completed", sj_bool(!code)) &&
        sj_set(o, "persist", sj_bool(!code && !already)) &&
        sj_set(o, "model", model ? sj_str(model) : sj_null()) &&
        sj_set(o, "backup", backup ? sj_str(backup) : sj_null()) &&
        sj_set(o, "satellites", v ? sj_u64(v->satellites) : sj_null()) &&
        sj_set(o, "verification", v ? verif_json(v) : sj_null()) &&
        sj_set(o, "unauthorized", sj_bool(code && !strcmp(code, "login_required_mosaic"))))
        set_result(j, status, o);
    else
        sj_free(o);
}

static bool quick_profile(rxjob *j, st_rxlink *io, rx_listen *s, const char **model, ge_ds *e)
{
    st_rxreq *r = &j->req;
    const char *port = nullptr;
    read_for(s->l, 3000, 256 * 1024, &s->bytes);
    if (!listening_ok(s)) return false;
    int result = st_rx_identify(io, model, e, &port);
    if (!listening_ok(s) || result < 0) return false;
    if (!result) {
        quick_result(j, nullptr, nullptr, 422, "unknown_model", "modèle non reconnu", nullptr);
        return false;
    }
    bool ubx = !strncmp(*model, "ublox_", 6);
    /* Un adaptateur USB-série ou le seul nom ttyACM ne désigne pas
     * le port logique. Ne retenir que l'USB natif identifié par udev. */
    const char *id = strrchr(r->input.device, '/');
    if (ubx && id && !strncmp(id, "/usb-u-blox_", 12))
        port = "usb";
    if ((!port && !r->port) || (port && r->port && strcmp(port, r->port))) {
        quick_result(j, *model, nullptr, 422, "port_required", "port du récepteur à préciser", nullptr);
        return false;
    }
    if (!r->port) r->port = st_strdup(port);
    r->model = st_strdup(ubx ? "ublox_brut" : *model);
    if (!r->model || !r->port || rx_profile(j->h, r, j->plan, e)) {
        quick_result(j, *model, nullptr, 422, "bad_profile", "profil indisponible sur ce port", nullptr);
        return false;
    }
    return true;
}

/* Refaire le même profil avec persistance. Sur u-blox le VALSET contient
 * les couches à écrire. En ASCII seule la commande finale est nouvelle. */
static bool quick_save(const rxplan *p, st_rxlink *io, lk_t *l, ge_ds *err)
{
    st_base_setup save = p->setup;
    save.persist = true;
    st_rxcmds cmds = {0};
    st_rxreport ack = {0};
    int e = 0;
    bool ok = false;
    if (st_rx_commands(p->model, &save, p->has_login ? &p->login : nullptr, &cmds, err)) goto out;
    bool ubx = st_rx_model_is_ublox(p->model);
    size_t i = ubx ? 0 : p->cmds.n;
    if (cmds.n != i + 1 || cmds.v[i].kind != (ubx ? ST_RXCMD_UBX : ST_RXCMD_ASCII)) goto out;
    if (!rx_stopping(l) && !st_rx_apply(io, p->model, &cmds.v[i], 1, nullptr, 0, 1500, 0, &ack, &e))
        ok = ack.completed;
out:
    st_rxreport_free(&ack);
    st_rxcmds_free(&cmds);
    return ok;
}
