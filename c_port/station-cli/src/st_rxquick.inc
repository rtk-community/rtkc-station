/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Inclus par st_rxsetup.c. Réglage conseillé après accord explicite.
 * Un seul descripteur est conservé jusqu'à la dernière réponse. */
#include "st_rxident.inc"
#include "st_rxpending.inc"

/* Continuer à écouter pendant l'identification et la lecture des clés.
 * Une mesure tardive arrête la procédure avant la première écriture de profil. */
typedef struct {
    lk_t *l;
    rx_identity identity;
    ge_ds bytes; /* reçus à la vitesse baud seulement */
    uint32_t baud;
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

/* L'Accueil enregistre la vitesse reconnue pour la chaîne et attend sa
 * relance. Modèle inconnu si le récepteur envoyait déjà ses mesures. */
static void quick_baud(rxjob *j, const char *model, uint32_t baud)
{
    quick_result(j, model, nullptr, 409, "baud_found", "vitesse du port reconnue", nullptr);
    if (j->body && !sj_set(j->body, "baud", sj_u64(baud))) {
        sj_free(j->body);
        j->body = nullptr;
    }
}

static const uint32_t RX_SPEEDS[] = {115200, 460800, 921600, 230400, 38400, 57600, 9600, 19200};
#define N_RX_SPEEDS (sizeof RX_SPEEDS / sizeof *RX_SPEEDS)

/* Changer la vitesse d'écoute du port, jamais celle du récepteur. Lire
 * d'abord ce qui est arrivé à l'ancienne, pour n'attribuer aucune mesure
 * à une vitesse qui n'est pas la sienne. */
static bool listen_at(rx_listen *s, uint32_t baud)
{
    if (baud == s->baud) return true;
    read_for(s->l, 0, 256 * 1024, &s->bytes);
    if (!listening_ok(s) || st_serial_listen_baud(s->l->fd, baud)) return false;
    (void)tcflush(s->l->fd, TCIFLUSH);
    ge_ds_free(&s->bytes);
    s->baud = baud;
    return true;
}

/* Une trame à somme juste prouve la vitesse, un octet quelconque non. */
static bool known_frames(const rx_listen *s)
{
    st_sniff a;
    bool usable;
    if (!s->bytes.len || !st_sniff_buf((const uint8_t *)s->bytes.s, s->bytes.len, &a)) return false;
    a.nmea_sentences = st_hotplug_valid_nmea((const uint8_t *)s->bytes.s, s->bytes.len);
    return st_hotplug_classify(&a, &usable) != nullptr;
}

/* Après accord, écouter chaque vitesse avant la moindre commande. S'arrêter
 * à celle qui donne des trames et y laisser venir les mesures lentes. Deux
 * secondes suffisent à des mesures envoyées chaque seconde.
 * L'USB direct n'a pas de vitesse à chercher. */
static bool quick_listen(rx_listen *s, bool native, bool *known)
{
    const uint32_t first = s->baud;
    for (size_t i = 0; i <= (native ? 0 : N_RX_SPEEDS); i++) {
        if (i && RX_SPEEDS[i - 1] == first) continue;
        if (i && !listen_at(s, RX_SPEEDS[i - 1])) return false;
        int64_t end = st_rx_now_ms() + 35000;
        read_for(s->l, i ? 2000 : 3000, 256 * 1024, &s->bytes);
        if (!listening_ok(s) || rx_stopping(s->l)) return false;
        if (native ? !s->bytes.len : !known_frames(s)) continue;
        *known = true;
        while (st_rx_now_ms() < end) {
            /* Conserver les fragments des décodeurs d'un bloc au suivant. */
            if (s->bytes.len > 128 * 1024) {
                memmove(s->bytes.s, s->bytes.s + s->bytes.len - 65536, 65536);
                s->bytes.len = 65536;
                s->bytes.s[s->bytes.len] = 0;
            }
            uint8_t bytes[8192];
            ssize_t n = listen_read(s, bytes, sizeof bytes, end - st_rx_now_ms());
            if (n == -2) break;
            if (n <= 0 || !listening_ok(s)) return false;
        }
        break;
    }
    return true;
}

/* Interroger à la vitesse reconnue. Si le récepteur est resté muet, essayer
 * chaque vitesse. Le service ne règle jamais le débit du récepteur. */
static bool probe_model(rxjob *j, st_rxlink *io, rx_listen *s, const char **model,
                        const char **port, ge_ds *e)
{
    const st_setup_input *in = &j->req.input;
    const char *label = strrchr(in->device, '/');
    bool native = st_hotplug_native_label(label ? label + 1 : in->device), known = false;
    if (!quick_listen(s, native, &known)) return false;
    const uint32_t first = known ? s->baud : 115200;
    for (size_t i = 0; i <= (native || known ? 0 : N_RX_SPEEDS); i++) {
        uint32_t baud = i ? RX_SPEEDS[i - 1] : first;
        if (i && baud == first) continue;
        if (!listen_at(s, baud)) return false;
        int result = st_rx_identify(io, model, e, port, &s->identity);
        if (!listening_ok(s) || result < 0) return false;
        if (result == 2) {
            quick_result(j, nullptr, nullptr, 422, "unknown_model", "modèle non pris en charge", nullptr);
            return false;
        }
        if (!result) continue;
        if (baud == in->baud) return true;
        /* Aucun envoi de profil sur cette première ouverture. */
        quick_baud(j, *model, baud);
        return false;
    }
    quick_result(j, nullptr, nullptr, 422, "no_response", "aucune réponse du récepteur", nullptr);
    return false;
}

/* Unicore N4, Reference Commands §3.1, et mosaic-X5, Reference Guide,
 * getPVTMode. Ne jamais remplacer une base fixe ou un mode indéterminé. */
static int current_mode(rx_listen *s, bool mosaic)
{
    const char *request = mosaic ? "getPVTMode\r\n" : "MODE\r\n";
    if (listen_write(s, (const uint8_t *)request, strlen(request))) return -1;
    int64_t until = st_rx_now_ms() + 1500;
    ge_ds b = {0};
    int result = -1;
    while (st_rx_now_ms() < until && b.len < 16384) {
        uint8_t data[2048];
        ssize_t k = listen_read(s, data, sizeof data, until - st_rx_now_ms());
        if (k <= 0 || !listening_ok(s)) break;
        ge_ds_catn(&b, (const char *)data, (size_t)k);
        if (b.oom) break;
        ge_lines it;
        ge_sv line;
        ge_lines_init(&it, b.s, b.len);
        while (ge_lines_next(&it, &line)) {
            if (line.p + line.n == b.s + b.len) continue;
            line = ge_sv_trim(line);
            if (mosaic) {
                if (!ge_sv_starts_with(line, "PVTMode,")) continue;
                if (ge_sv_starts_with(line, "PVTMode, Rover,") || ge_sv_eq(line, "PVTMode, Static, , auto"))
                    result = 0;
                else if (ge_sv_starts_with(line, "PVTMode, Static,")) result = 1;
                else result = 2;
            } else {
                /* Même précaution que pour VERSIONA. */
                const char *m = sm_memmem(line.p, line.n, "#MODE,", 6);
                if (!m) continue;
                m = memchr(m, ';', (size_t)(line.p + line.n - m));
                if (!m) { result = 2; break; }
                ge_sv mode = ge_sv_of(m + 1, (size_t)(line.p + line.n - m - 1));
                if (ge_sv_starts_with(mode, "MODE ROVER ") || ge_sv_starts_with(mode, "MODE BASE TIME,") ||
                    ge_sv_starts_with(mode, "MODE BASE TIME "))
                    result = 0;
                else if (ge_sv_starts_with(mode, "MODE BASE,") || ge_sv_starts_with(mode, "MODE BASE ")) result = 1;
                else result = 2;
            }
            if (result >= 0) break;
        }
        if (result >= 0) break;
    }
    ge_ds_free(&b);
    return result;
}

static bool quick_profile(rxjob *j, st_rxlink *io, rx_listen *s, const char **model, ge_ds *e)
{
    st_rxreq *r = &j->req;
    const char *port = nullptr;
    if (!probe_model(j, io, s, model, &port, e)) return false;
    bool ubx = !strncmp(*model, "ublox_", 6);
    /* Un adaptateur USB-série ou le seul nom ttyACM ne désigne pas
     * le port logique. Ne retenir que l'USB natif identifié par udev. */
    const char *id = strrchr(r->input.device, '/');
    const char *hint = id ? st_hotplug_model_hint(id + 1) : nullptr;
    if (ubx && hint && !strcmp(hint, "u-blox")) port = "usb";
    if ((!port && !r->port) || (port && r->port && strcmp(port, r->port))) {
        quick_result(j, *model, nullptr, 422, "port_required", "port du récepteur à préciser", nullptr);
        return false;
    }
    if (!r->port) r->port = st_strdup(port);
    if (ubx && r->input.baud < 115200 && (!r->port || strcmp(r->port, "usb"))) {
        quick_result(j, *model, nullptr, 422, "slow_link", "liaison trop lente, utilisez l’USB", nullptr);
        return false;
    }
    if (ubx) {
        if (rxid_ubx(io, nullptr, &s->identity, e) < 0 || !listening_ok(s)) return false;
    } else {
        int mode = current_mode(s, !strcmp(*model, "septentrio_mosaic"));
        if (!listening_ok(s)) return false;
        if (mode == 2) {
            quick_result(j, *model, nullptr, 422, "unknown_mode",
                         "Mode du récepteur non reconnu. Aucun réglage envoyé.", nullptr);
            return false;
        }
        if (mode) {
            quick_result(j, *model, nullptr, 422, mode > 0 ? "fixed_position" : "no_response",
                         mode > 0 ? "position fixe conservée" : "mode du récepteur non confirmé", nullptr);
            return false;
        }
    }
    r->model = st_strdup(ubx ? "ublox_brut" : *model);
    if (!r->model || !r->port || rx_profile(j->h, r, j->plan, e)) {
        quick_result(j, *model, nullptr, 422, "bad_profile", "profil indisponible sur ce port", nullptr);
        return false;
    }
    return true;
}

static bool refused_login(const st_rxstep *step)
{
    if (step->reply != ST_REPLY_REFUSED) return false;
    const ge_ds *t = &step->detail;
    for (size_t k = 0; t->s && k + 14 <= t->len; k++) {
        bool match = true;
        for (size_t i = 0; i < 14 && match; i++) {
            char c = t->s[k + i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            match = c == "not authorized"[i];
        }
        if (match) return true;
    }
    return false;
}

/* Refaire le même profil avec persistance. Sur u-blox le VALSET contient
 * les couches à écrire. En ASCII seule la commande finale est nouvelle. */
static void quick_save(rxjob *j, st_rxlink *io, lk_t *l, ge_ds *err, const char *dir, const char *model,
                       const char *backup, const st_rxreport *rep)
{
    const rxplan *p = j->plan;
    st_base_setup save = p->setup;
    save.persist = true;
    st_rxcmds cmds = {0};
    st_rxreport ack = {0};
    int e = 0;
    bool ok = false, refused = false, required = false;
    if (st_rx_commands(p->model, &save, p->has_login ? &p->login : nullptr, &cmds, err)) goto out;
    bool ubx = st_rx_model_is_ublox(p->model);
    size_t i = ubx ? 0 : p->cmds.n;
    if (cmds.n != i + 1 || cmds.v[i].kind != (ubx ? ST_RXCMD_UBX : ST_RXCMD_ASCII)) goto out;
    /* Une reprise ne renvoie jamais le profil. Le mosaic peut avoir
     * refermé sa session. Se connecter uniquement sur demande explicite. */
    if (j->req.save_only && j->req.has_login && p->model == ST_RX_SEPTENTRIO_MOSAIC) {
        if (!i || cmds.v[0].kind != ST_RXCMD_LOGIN || rx_stopping(l) ||
            st_rx_apply(io, p->model, cmds.v, 1, nullptr, 0, 1500, 0, &ack, &e)) goto out;
        if (!ack.completed) {
            refused = ack.n_steps && ack.steps[0].reply == ST_REPLY_REFUSED;
            goto out;
        }
        st_rxreport_free(&ack);
        ack = (st_rxreport){0};
    }
    if (!rx_stopping(l) && !st_rx_apply(io, p->model, &cmds.v[i], 1, nullptr, 0, 1500, 0, &ack, &e)) {
        ok = ack.completed;
        required = p->model == ST_RX_SEPTENTRIO_MOSAIC && ack.n_steps && refused_login(ack.steps);
    }
out:
    st_rxreport_free(&ack);
    st_rxcmds_free(&cmds);
    if (ok) {
        pending_clear(dir, &j->req.input);
        quick_result(j, model, backup, 200, nullptr, nullptr, rep);
    } else if (refused || required) {
        quick_result(j, model, backup, 403, refused ? "login_refused_mosaic" : "login_required_mosaic",
                     refused ? "connexion refusée" : "utilisateur requis", nullptr);
        if (j->body && !sj_set(j->body, "save_only", sj_bool(true))) {
            sj_free(j->body);
            j->body = nullptr;
        }
    } else
        quick_result(j, model, backup, 502, "save_failed", "enregistrement non confirmé", rep);
}
