/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrat 20. Une démarche par Station, indépendante de la connexion du navigateur.
 * Les rappels et le minuteur tournent sur la même boucle libevent. */
/* Corps `PairingAction` / `PairingStart` : champs connus seulement (`deny_unknown_fields`). */
static bool known_fields(const sj *v, const char *const *ok, size_t n, st_resp *out)
{
    for (size_t i = 0; v->kind == SJ_OBJ && i < v->o.n; i++) {
        bool k = false;
        for (size_t j = 0; j < n; j++) k |= strcmp(v->o.m[i].k, ok[j]) == 0;
        if (!k) {
            data_refused(out, "unknown field");
            return false;
        }
    }
    return true;
}

static bool pairing_action(ctx_t *c, st_resp *out)
{
    sj *v;
    sf_value none[1];
    if (!json_value(c, "PairingAction", nullptr, 0, none, &v, out)) return false;
    static const char *const OK[] = {"code"};
    bool ok = known_fields(v, OK, 1, out);
    sj_free(v);
    return ok && !need_login(c, out);
}

/* Un récepteur sans entrée disponible ne peut pas commencer ou terminer une liaison. */
static bool unplugged(const st_config *cfg, const sj *snap, const char *id)
{
    size_t index = 0;
    while (index < cfg->n_pipelines && strcmp(cfg->pipelines[index].id, id)) index++;
    if (index == cfg->n_pipelines) return true;
    const st_pipeline *pl = &cfg->pipelines[index];
    const sj *ps = sj_get(snap, "pipelines");
    for (size_t i = 0; ps && i < sj_len(ps); i++) {
        const sj *p = sj_at(ps, i);
        const char *s;
        size_t n;
        if (!(sj_as_str(sj_get(p, "id"), &s, &n) && n == strlen(id) && memcmp(s, id, n) == 0)) continue;
        const sj *ins = sj_get(p, "inputs");
        if (!ins || ins->kind != SJ_ARR) return false;
        for (size_t k = 0; k < ins->a.n; k++) {
            /* Les éphémérides seules ne rendent pas le récepteur disponible. */
            if (k >= pl->n_inputs || st_input_role_of(&pl->inputs[k]) != ST_ROLE_RECEIVER) continue;
            const sj *st = sj_get(ins->a.v[k], "state");
            bool absent = sj_as_str(st, &s, &n) && n == 6 && !memcmp(s, "absent", 6);
            bool disabled = sj_as_str(st, &s, &n) && n == 8 && !memcmp(s, "disabled", 8);
            if (!absent && !disabled) return false;
        }
        return true;
    }
    return true;
}

struct st_pairing_flow {
    st_pair_session session;
    st_later *reply;
    char *pipelines[16];
    size_t np;
    bool replace, installed, automatic, restart, stopped, reset_trust, reopened, accepted, dropped;
    int64_t serial_until;
    char expected[65];
    char *name;
    sj *extra, *decision, *receipts, *hardware;
    char state[20], message[300], message_code[32];
    int64_t next, blocked, last;
    st_pair_op step;
};

static void flow_free(st_pairing_flow *f)
{
    if (!f) return;
    st_pair_clear(&f->session);
    for (size_t j = 0; j < f->np; j++) free(f->pipelines[j]);
    free(f->name);
    sj_free(f->decision);
    sj_free(f->extra);
    sj_free(f->hardware);
    sj_free(f->receipts);
    free(f);
}

static const char *pair_text(const sj *v, const char *k)
{
    const char *p;
    size_t n;
    return sj_as_str(sj_get(v, k), &p, &n) && strlen(p) == n ? p : "";
}

static bool pair_bool(const sj *v, const char *k)
{
    bool b;
    return sj_as_bool(sj_get(v, k), &b) && b;
}

static int64_t pair_time(const sj *v, const char *k)
{
    int64_t t;
    return sj_as_i64(sj_get(v, k), &t) ? t : 0;
}

static const char *pair_pipeline(const st_config *cfg, const st_hub_config *h)
{
    return h->pipeline ? h->pipeline : cfg->n_pipelines ? cfg->pipelines[0].id : "";
}

static sj *pair_ids(const st_pairing_flow *f)
{
    sj *ids = sj_arr();
    for (size_t j = 0; j < f->np; j++) {
        if (!ids || !sj_push(ids, sj_str(f->pipelines[j]))) {
            sj_free(ids);
            return nullptr;
        }
    }
    return ids;
}

/* Deux ensembles durables dans le même fichier privé. L'autorité reste mémorisée même après
 * annulation. Aucun jeton ni aléa de demande ici. Les reçus identifient l'écriture exacte. */
static bool pair_save(st_api *a)
{
    st_pairing_flow *f = a->flow;
    sj *v = f ? sj_obj() : sj_null();
    if (f && (!v || !sj_set(v, "url", sj_str(f->session.origin)) || !sj_set(v, "pipelines", pair_ids(f)) ||
              !sj_set(v, "expected", sj_str(f->expected)) || !sj_set(v, "replace", sj_bool(f->replace)) ||
              !sj_set(v, "automatic", sj_bool(f->automatic)) || !sj_set(v, "blocked", sj_i64(f->blocked)) ||
              !sj_set(v, "reset_trust", sj_bool(f->reset_trust)) || !sj_set(v, "reopened", sj_bool(f->reopened)) ||
              !sj_set(v, "message_code", sj_str(f->message_code)) ||
              !sj_set(v, "state", sj_str(f->state)) || !sj_set(v, "stopped", sj_bool(f->stopped)) ||
              !sj_set(v, "message", sj_str(f->message)) ||
              (f->decision && !sj_set(v, "decision", sj_clone(f->decision))) ||
              (f->hardware && !sj_set(v, "hardware", sj_clone(f->hardware))) ||
              !sj_set(v, "id", sj_str(f->session.id)) ||
              (f->receipts && !sj_set(v, "receipts", sj_clone(f->receipts))))) {
        sj_free(v);
        return false;
    }
    if (!sj_set(a->pair_book, "request", v)) return false;
    ge_ds path = {0}, data = {0};
    st_ds_printf(&path, "%s/.station-liaison.json", a->pair_dir);
    sj_write(&data, a->pair_book);
    bool ok = !path.oom && !data.oom && data.len <= 1024 * 1024 && st_cf_publish(path.s, data.s, data.len, true) == 0;
    ge_ds_free(&data);
    ge_ds_free(&path);
    return ok;
}

static sj *pair_view(const st_pairing_flow *f)
{
    if (!f) return sj_null();
    sj *v = sj_obj();
    const st_pair_session *s = &f->session;
    if (v && sj_set(v, "state", sj_str(f->state)) && sj_set(v, "url", sj_str(s->origin)) &&
        sj_set(v, "pipelines", pair_ids(f)) && sj_set(v, "verified", sj_bool(s->verified)) &&
        sj_set(v, "legacy", sj_bool(s->legacy)) && sj_set(v, "poll_s", sj_u64(3)) &&
        sj_set(v, "message_code", sj_str(f->message_code)) && sj_set(v, "automatic", sj_bool(f->automatic)) &&
        sj_set(v, "message", sj_str(f->message)) && sj_set(v, "saved", sj_bool(f->installed)) &&
        (!f->restart || sj_set(v, "restart_in_s", sj_u64(2))) &&
        (!s->legacy || strcmp(f->state, "pending") || sj_set(v, "code", sj_str(s->code))) &&
        (!f->decision || sj_set(v, "decision", sj_clone(f->decision)))) return v;
    sj_free(v);
    return nullptr;
}

static void pair_reply(st_pairing_flow *f)
{
    if (!f->reply) return;
    st_resp out = {0};
    sj *v = pair_view(f);
    if (v) json_resp(&out, 200, v);
    else err(&out, 500, "internal", "mémoire épuisée", true);
    hdr(&out, "cache-control", "no-store");
    st_later *l = f->reply;
    f->reply = nullptr;
    later_finish(l, &out);
}

static void pair_status(st_pairing_flow *f, const char *state, const char *code, const char *why)
{
    snprintf(f->state, sizeof f->state, "%s", state);
    snprintf(f->message_code, sizeof f->message_code, "%s", code ? code : "");
    snprintf(f->message, sizeof f->message, "%s", why ? why : "");
}

static void pair_stop(st_api *a, const char *state, const char *code, const char *why)
{
    st_pairing_flow *f = a->flow;
    f->stopped = true;
    pair_status(f, state, code, why);
    if (!pair_save(a)) pair_status(f, "error", "storage", "Impossible d’enregistrer l’arrêt de la demande.");
    /* L’écriture détient le verrou de réglage jusqu’à la sortie 76, même si le hub
     * refuse ensuite la confirmation. Le refus reste lisible après la relance. */
    if (f->restart) restart_later(a, "liaison enregistrée, confirmation refusée");
    pair_reply(a->flow);
}

static void pair_result(void *arg, st_pair_result rc, const sj *v, const char *why);

/* Une décision locale définitive retire la demande encore ouverte. Un accord déjà
 * émis ne peut être retiré. Le refus local reste alors affiché, sans nouvelle écriture. */
static void pair_abort(st_api *a, const char *code, const char *why)
{
    st_pairing_flow *f = a->flow;
    if (f->installed || !f->session.id[0] || st_now_ms() < f->blocked) {
        pair_stop(a, "error", code, why);
        return;
    }
    f->stopped = true;
    pair_status(f, "error", code, why);
    if (!pair_save(a)) pair_status(f, "error", "storage", "Impossible d’enregistrer l’arrêt de la demande.");
    f->step = ST_WITHDRAW;
    a->pairing_busy = true;
    st_pair_request(&f->session, ST_WITHDRAW, pair_result, a);
}

static void pair_wait(st_pairing_flow *f, const char *code, const char *why)
{
    f->last = st_now_ms();
    f->next = f->last + (f->step == ST_POLL && !f->accepted ? 300000 : 3000);
    pair_status(f, "waiting", code, why);
    pair_reply(f);
}

/* Jusqu’à l’accord, reconstruire les propositions sur les réglages actuels.
 * À partir de l’accord, seule leur empreinte exacte est admise. La réécriture
 * la vérifie une dernière fois sous le verrou du fichier. */
static bool pair_ready(st_api *a, bool accepted)
{
    st_pairing_flow *f = a->flow;
    size_t n = 0;
    char *text = st_read_small(a->config_path, 64u << 20, &n), fp[65];
    st_config cfg;
    bool ok = text && ge_utf8_valid(text, n) && st_config_parse(text, n, &cfg);
    free(text);
    if (!ok) {
        pair_wait(f, "settings_unreadable", "Réglages momentanément illisibles.");
        return false;
    }
    ok = st_config_fingerprint(&cfg, fp);
    for (size_t j = 0; j < f->np; j++) {
        size_t k = 0;
        while (k < cfg.n_pipelines && strcmp(cfg.pipelines[k].id, f->pipelines[j])) k++;
        if (k == cfg.n_pipelines) {
            st_config_free(&cfg);
            pair_abort(a, "receiver_missing", "Ce récepteur ne figure plus dans les réglages de la Station.");
            return false;
        }
    }
    bool changed = ok && strcmp(f->expected, fp);
    /* Un réglage en cours d'enregistrement ou une relance prévue : la demande repartira
     * au démarrage avec les nouveaux réglages, le hub la reconnaît à sa clé. */
    if (accepted && st_write_permit_taken()) {
        st_config_free(&cfg);
        pair_wait(f, "writing", "La Station termine un autre enregistrement.");
        return false;
    }
    if (accepted && changed) {
        st_config_free(&cfg);
        pair_abort(a, "settings_conflict", "Réglages modifiés après l’accord. Vérifiez-les avant de recommencer.");
        return false;
    }
    bool opening = f->step == ST_OPEN;
    if (ok && !accepted && (opening || changed)) {
        free(f->name);
        f->name = st_strdup(cfg.name ? cfg.name : "");
        sj_free(f->extra);
        f->extra = st_pair_proposals(&cfg, f->pipelines, f->np, true);
        ok = f->name && f->extra;
        if (ok) memcpy(f->expected, fp, sizeof fp);
    }
    st_config_free(&cfg);
    if (!ok) {
        pair_wait(f, "settings_unreadable", "Réglages momentanément illisibles.");
        return false;
    }
    if (changed && !opening) {
        f->step = ST_OPEN;
        pair_wait(f, "settings_changed", "Réglages modifiés. Nouvelle demande avec les réglages actuels.");
        return false;
    }
    sj *snap = st_shared_snapshot(a->shared, st_now_ms());
    bool absent = !snap, missing_serial = false;
    size_t count = 0;
    const st_pipeline_status *pipes = st_shared_pipelines(a->shared, &count);
    sj *models = sj_get_mut(f->extra, "receivers");
    for (size_t j = 0; j < f->np; j++) {
        const char *id = f->pipelines[j];
        size_t k = 0;
        while (k < count && strcmp(pipes[k].id, id)) k++;
        if (k == count || unplugged(a->cfg, snap, id)) {
            absent = true;
            continue;
        }
        const st_rcv_announced *rx = &pipes[k].announced;
        if (opening && rx->has && rx->receiver[0] && sj_at(models, j)) {
            sj *model = sj_str(rx->receiver);
            if (model) {
                sj_free(models->a.v[j]);
                models->a.v[j] = model;
            }
        }
        const char *prior = pair_text(f->hardware, id);
        if (!rx->has || !rx->receiver_serial[0]) {
            if (*prior) missing_serial = true;
            continue;
        }
        char digest[65];
        st_sha256_hex(rx->receiver_serial, strlen(rx->receiver_serial), digest);
        if (*prior && strcmp(prior, digest)) {
            sj_free(snap);
            pair_abort(a, "serial_changed", "Le numéro de série du récepteur a changé.");
            return false;
        }
        if (!*prior) {
            if (!f->hardware) f->hardware = sj_obj();
            if (!f->hardware || !sj_set(f->hardware, id, sj_str(digest)) || (!opening && !pair_save(a))) ok = false;
        }
    }
    sj_free(snap);
    if (!ok) {
        pair_wait(f, "storage", "Enregistrement de la demande en attente.");
        return false;
    }
    if (absent) {
        f->serial_until = 0;
        pair_wait(f, "receiver_absent", "Récepteur débranché, la demande reprendra à son retour.");
        return false;
    }
    if (accepted && missing_serial) {
        if (!f->serial_until) f->serial_until = st_now_ms() + 180000;
        if (st_now_ms() < f->serial_until) {
            pair_wait(f, "serial_wait", "La Station attend le numéro de série du récepteur.");
            return false;
        }
    }
    return true;
}

static bool pair_read_file(const char *dir, const char *file, ge_ds *out)
{
    if (!file) return false;
    ge_ds p = {0};
    if (*file != '/') st_ds_printf(&p, "%s/", dir);
    ge_ds_cat(&p, file);
    bool ok = !p.oom && !st_cf_read_secret(p.s, 64 * 1024, out) && out->len;
    ge_ds_free(&p);
    return ok;
}

static bool pair_matches(st_api *a, const st_hub_config *h, const sj *receipt)
{
    if (!h || !receipt || !h->url || strcmp(pair_text(receipt, "url"), h->url)) return false;
    ge_ds token = {0};
    bool ok = pair_read_file(a->dir, h->token_file, &token);
    if (ok) {
        char fp[65];
        ge_sv t = ge_sv_trim(ge_sv_of(token.s, token.len));
        st_sha256_hex(t.p, t.n, fp);
        ok = !strcmp(fp, pair_text(receipt, "digest"));
    }
    st_secret_free(&token);
    return ok;
}

static bool pair_installed(st_api *a, const st_pairing_flow *f)
{
    if (!f->receipts || f->receipts->kind != SJ_OBJ || f->receipts->o.n != f->np) return false;
    for (size_t j = 0; j < f->np; j++) {
        bool ok = false;
        for (size_t k = 0; !ok && k < a->cfg->n_hub; k++) {
            const st_hub_config *h = &a->cfg->hub[k];
            if (!strcmp(pair_pipeline(a->cfg, h), f->pipelines[j]))
                ok = pair_matches(a, h, sj_get(f->receipts, f->pipelines[j]));
        }
        if (!ok) return false;
    }
    return true;
}

/* L'intention de confirmer précède l'écriture. Si le courant tombe dans cet intervalle,
 * les empreintes des jetons réellement référencés par station.toml départagent les deux cas. */
/* 1 après écriture, 0 pour une remise invalide, -1 si l’écriture doit attendre,
 * -2 si les réglages actuels l’interdisent. */
static int pair_install(st_api *a, const st_pair_binding *b)
{
    st_pairing_flow *f = a->flow;
    if (b->n_bases != f->np) return false;
    st_hub_paired hp;
    if (st_pair_paired_local(a->cfg, edition_mode_of(a), f->pipelines, f->np, f->replace, f->expected, b, &hp) != 1)
        return false;
    if (!f->session.legacy && hp.n_casters != f->np) {
        st_hub_paired_free(&hp);
        return false;
    }
    f->receipts = sj_obj();
    bool ok = f->receipts != nullptr;
    for (size_t j = 0; ok && j < b->n_bases; j++) {
        const st_pair_base *l = &b->bases[j];
        const char *id = l->pipeline ? l->pipeline : f->pipelines[0];
        size_t k = 0;
        while (k < f->np && strcmp(id, f->pipelines[k])) k++;
        char fp[65];
        st_sha256_hex(l->token, strlen(l->token), fp);
        sj *v = sj_obj();
        ok = k < f->np && (l->pipeline || f->session.legacy) && v &&
             sj_set(v, "url", sj_str(f->session.origin)) && sj_set(v, "digest", sj_str(fp)) &&
             sj_set(v, "mountpoint", sj_str(l->mountpoint)) && sj_set(v, "verified", sj_bool(f->session.verified)) &&
             sj_set(v, "proposed", sj_clone(sj_at(sj_get(f->extra, "mountpoints"), k)));
        if (ok) ok = sj_set(f->receipts, id, v);
        else sj_free(v);
    }
    ge_ds backup = {0}, what = {0}, er = {0};
    bool valid = ok, refused = false;
    hp.refused = &refused;
    ok = ok && pair_save(a) && st_write_permit_acquire();
    if (ok) {
        ok = st_settings_rewrite_paired(a->config_path, edition_mode_of(a), &hp, &backup, &what, &er) == 0;
        if (ok) {
            f->installed = f->restart = true;
            st_settings_journal_at(a->dir, what.s ? what.s : "", backup.s ? backup.s : "", -1);
        } else st_write_permit_release();
    }
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&er);
    st_hub_paired_free(&hp);
    if (ok) return 1;
    sj_free(f->receipts);
    f->receipts = nullptr;
    return refused ? -2 : valid ? -1 : 0;
}

static void pair_run(st_api *a);

static void pair_forget(st_api *a)
{
    st_pairing_flow *f = a->flow;
    a->flow = nullptr;
    if (!pair_save(a)) {
        a->flow = f;
        pair_stop(a, "error", "storage", "Impossible d’enregistrer la fin de la demande.");
        return;
    }
    pair_reply(f);
    flow_free(f);
}

/* La Station oublie toujours la demande. Dire si le hub la garde. */
static void pair_drop(st_api *a, st_pair_result rc)
{
    st_pairing_flow *f = a->flow;
    if (rc == ST_PAIR_OK || rc == ST_PAIR_REOPEN) /* retirée, déjà close ou inconnue du hub */
        pair_status(f, "cancelled", "cancelled", "Demande annulée.");
    else if (rc == ST_PAIR_READ)
        pair_status(f, "cancelled", "already_accepted",
                    "Demande oubliée par la Station. Le hub l’avait déjà acceptée. "
                    "Demandez à son administrateur de vérifier la liaison.");
    else {
        fprintf(stderr, "Demande oubliée par la Station, non retirée du hub.\n");
        pair_status(f, "cancelled", "not_withdrawn",
                    "Demande oubliée par la Station, mais pas retirée du hub. Demandez à son administrateur "
                    "de la refuser, sinon elle expirera dans sept jours au plus.");
    }
    pair_forget(a);
}

static void pair_done(st_api *a)
{
    st_pairing_flow *f = a->flow;
    sj *links = sj_get_mut(a->pair_book, "links");
    for (size_t j = 0; j < f->np; j++) {
        const char *id = f->pipelines[j];
        if (!sj_set(links, id, sj_clone(sj_get(f->receipts, id)))) {
            pair_stop(a, "error", "storage", "Impossible d’enregistrer les noms attribués.");
            return;
        }
    }
    if (f->restart) restart_later(a, "liaison au hub enregistrée");
    pair_status(f, "done", "", "Reliée.");
    pair_forget(a);
}

static void pair_follow(st_api *a, const sj *v)
{
    st_pairing_flow *f = a->flow;
    char *state = nullptr;
    sj *decision = nullptr;
    bool accepted = false;
    const char *why = nullptr;
    st_pair_binding b;
    st_pair_session *s = &f->session;
    if (st_pair_read_reply(!s->legacy, v, s->code, s->ca, s->origin, &state, &decision, &accepted, &b, &why)) {
        if (why && !strcmp(why, "AC modifiée"))
            pair_stop(a, "ca_changed", "identity", "Autorité du hub modifiée. Vérifiez-la auprès de l’exploitant.");
        else {
            bool other = why && !strcmp(why, "code d'appairage modifié");
            pair_stop(a, "error", other ? "identity" : "bad_reply", "La réponse du hub ne correspond pas à la demande.");
        }
        return;
    }
    sj_free(f->decision);
    f->decision = decision;
    f->accepted = accepted;
    if (accepted) {
        uint64_t port;
        const sj *h = sj_get(v, "hub");
        bool complete = s->legacy || (sj_len(sj_get(h, "bases")) == f->np &&
                                      sj_as_u64(sj_get(h, "caster_port"), &port) && port > 0 && port <= 65535);
        if (!f->installed && !pair_ready(a, true)) {
            st_pair_binding_free(&b);
            free(state);
            return;
        }
        int result = f->installed ? 1 : complete ? pair_install(a, &b) : 0;
        st_pair_binding_free(&b);
        if (result == -2)
            pair_stop(a, "error", "output_conflict",
                      "Une autre sortie de la Station utilise déjà cette adresse. Retirez-la dans les réglages, puis recommencez.");
        else if (result < 0) {
            f->blocked = st_now_ms() + 30000;
            pair_wait(f, "storage", "Écriture impossible. Vérifiez le stockage. La Station va réessayer.");
        } else if (!result) pair_stop(a, "error", "bad_reply", "Liaison non enregistrée. Vérifiez les récepteurs et les réglages.");
        else {
            pair_status(f, "confirming", "confirming", "Réglages enregistrés. Confirmation en cours.");
            f->step = ST_CONFIRM;
            pair_run(a);
        }
    } else if (!strcmp(state, "pending")) {
        if (!pair_ready(a, false)) {
            free(state);
            return;
        }
        if (!s->legacy) s->expires = st_now_ms() + 7LL * 86400000;
        f->last = st_now_ms();
        f->next = f->last + 300000;
        pair_status(f, "pending", "", "");
        pair_reply(a->flow);
    } else if (!strcmp(state, "done") && f->installed) pair_done(a);
    else if (!strcmp(state, "refused")) pair_stop(a, state, "refused", "Demande refusée par l’administrateur du hub.");
    else if (!strcmp(state, "expired") && f->installed && !s->legacy && !f->reopened) {
        /* Réglages écrits mais confirmation arrivée trop tard. La liaison sert déjà :
         * rouvrir une fois avec la même clé, au lieu d'annoncer un échec. */
        f->reopened = true;
        pair_result(a, ST_PAIR_REOPEN, nullptr, nullptr);
    } else if (!strcmp(state, "expired")) {
        /* Une remise expire en une heure, bien avant l’attente de sept jours.
         * Une décision automatique peut être dépourvue de decided_by. */
        if (!s->legacy && !f->installed && !f->reopened &&
            (*pair_text(v, "decided_at") || (s->expires > st_now_ms() && st_now_ms() - f->last >= 3600000))) {
            f->reopened = true;
            f->step = ST_OPEN;
            if (!pair_save(a)) pair_stop(a, "error", "storage", "Reprise impossible à enregistrer.");
            else pair_wait(f, "reopening", "Remise expirée. Renouvellement de la demande.");
        } else pair_stop(a, state, "expired", "Demande expirée.");
    } else pair_stop(a, "cancelled", "cancelled", "Demande terminée.");
    free(state);
}

static void pair_result(void *arg, st_pair_result rc, const sj *v, const char *why)
{
    st_api *a = arg;
    a->pairing_busy = false;
    st_pairing_flow *f = a->flow;
    st_pair_session *s = &f->session;
    int64_t now = st_now_ms();
    if (s->closing) {
        pair_reply(f);
        return;
    }
    if (f->step == ST_WITHDRAW && f->stopped && !f->dropped) {
        if (rc == ST_PAIR_OK || rc == ST_PAIR_REOPEN) {
            /* Le hub n’a plus cette demande, l’abandon n’aura rien à lui retirer. */
            s->id[0] = 0;
            (void)pair_save(a);
        } else if (rc != ST_PAIR_READ) fprintf(stderr, "Retrait de la demande non transmis au hub.\n");
        pair_reply(f);
        return;
    }
    /* Accord reçu pendant l’annulation d’une demande suivie : reprendre la lecture. Une demande
     * déjà arrêtée est oubliée dans tous les cas. */
    if (f->step == ST_WITHDRAW && (rc != ST_PAIR_READ || f->stopped)) {
        pair_drop(a, rc);
        return;
    }
    if (rc == ST_PAIR_CLOCK || (rc == ST_PAIR_LATER && !st_pair_clock_ok())) {
        /* Ne fixer aucune échéance à partir d’une horloge fausse, ni réécrire
         * le fichier à chaque passage du minuteur. */
        f->next = 0;
        pair_status(f, f->installed ? "confirming" : "waiting", "clock",
                    "En attente de la synchronisation de l’heure de la Station.");
        if (f->restart) {
            f->stopped = true;
            restart_later(a, "liaison enregistrée, horloge en attente");
        }
        pair_reply(f);
        return;
    }
    if (rc == ST_PAIR_LATER) {
        int64_t delay = s->retry > (uint64_t)((INT64_MAX - now) / 1000) ? INT64_MAX - now : (int64_t)s->retry * 1000;
        f->next = f->blocked = now + delay;
        pair_status(f, f->installed ? "confirming" : "waiting", s->problem, why);
        if (!pair_save(a)) pair_stop(a, "error", "storage", "Reprise impossible à enregistrer.");
        else pair_reply(a->flow);
        if (f->restart) restart_later(a, "liaison au hub enregistrée");
        return;
    }
    if (rc == ST_PAIR_STOP || rc == ST_PAIR_CA) {
        if (rc == ST_PAIR_CA) pair_stop(a, "ca_changed", "identity", why);
        else if (f->installed) pair_stop(a, "error", "confirmation_failed", "Confirmation refusée par le hub.");
        else pair_stop(a, "error", s->problem, why);
        return;
    }
    if (rc == ST_PAIR_REOPEN) {
        if (f->installed) {
            /* Remise perdue. Repartir du fichier effectivement écrit. */
            if (f->restart) {
                f->session.id[0] = 0;
                if (!pair_save(a)) pair_stop(a, "error", "storage", "Reprise impossible à enregistrer.");
                else {
                    /* L’identifiant vide ordonne une nouvelle ouverture au démarrage.
                     * D’ici là le minuteur ne doit plus envoyer de confirmation. */
                    f->stopped = true;
                    pair_reply(f);
                    restart_later(a, "liaison au hub enregistrée");
                }
                return;
            }
            f->replace = true;
            f->installed = false;
            sj_free(f->receipts);
            f->receipts = nullptr;
            if (!st_config_fingerprint(a->cfg, f->expected)) {
                pair_stop(a, "error", "settings_unreadable", "Réglages illisibles.");
                return;
            }
        }
        f->step = ST_OPEN;
        f->next = now + 3000;
        pair_status(f, "waiting", "reopening", "Renouvellement de la demande.");
        pair_reply(a->flow);
        return;
    }
    if (rc == ST_PAIR_READ) {
        f->step = ST_POLL;
        f->next = now + 3000;
        f->last = now;
        pair_reply(f);
        return;
    }
    switch (f->step) {
    case ST_OPEN: {
        f->reset_trust = false;
        sj *t = sj_obj();
        bool ok = t && sj_set(t, "ca", sj_str(s->ca)) && sj_set(t, "verified", sj_bool(s->verified));
        if (ok) ok = sj_set(sj_get_mut(a->pair_book, "trust"), s->origin, t);
        else sj_free(t);
        if (!ok || !pair_save(a)) {
            pair_stop(a, "error", "storage", "Impossible de mémoriser l’autorité du hub.");
            return;
        }
        f->step = ST_REVEAL;
        pair_run(a);
        break;
    }
    case ST_REVEAL:
        f->step = ST_POLL;
        f->last = now;
        f->next = now + 300000;
        pair_status(f, "pending", "", "");
        if (!strcmp(pair_text(v, "state"), "accepted")) pair_run(a);
        else pair_reply(a->flow);
        break;
    case ST_POLL: pair_follow(a, v); break;
    case ST_CONFIRM: pair_done(a); break;
    case ST_WITHDRAW: break;
    }
}

static void pair_run(st_api *a)
{
    st_pairing_flow *f = a->flow;
    if (!f || f->session.closing || f->stopped || a->pairing_busy || st_now_ms() < f->blocked) return;
    if (f->step != ST_WITHDRAW && !st_pair_clock_ok()) {
        pair_result(a, ST_PAIR_CLOCK, nullptr, "En attente de la synchronisation de l’heure de la Station.");
        return;
    }
    if (f->step == ST_POLL && !f->installed && f->session.expires && st_now_ms() >= f->session.expires) {
        if (f->session.legacy) {
            pair_stop(a, "expired", "expired", "Demande expirée.");
            return;
        }
        /* Sept jours sans réponse, hub arrêté ou récepteur débranché : ce n'est
         * pas un refus. Présenter de nouveau la demande avec la même clé. */
        f->step = ST_OPEN;
        f->accepted = false;
    }
    /* Après l’accord, attendre le matériel localement. Ne redemander les
     * secrets au hub qu’une fois prêt à les écrire. */
    if (f->step == ST_POLL && f->accepted && !f->installed && !pair_ready(a, true)) return;
    if (f->step == ST_OPEN) {
        f->accepted = false;
        f->serial_until = 0;
        if (!pair_ready(a, false)) return;
        if (f->automatic) {
            int64_t now = st_now_ms(), due = pair_time(a->pair_book, "renew_after");
            if (now < due) {
                f->next = due;
                pair_status(f, "waiting", "renewal_delay", "Renouvellement différé. Une demande par heure au maximum.");
                pair_reply(f);
                return;
            }
            if (!sj_set(a->pair_book, "renew_after", sj_i64(now + 3600000)) || !pair_save(a)) {
                pair_stop(a, "error", "storage", "Impossible d’enregistrer le délai de renouvellement.");
                return;
            }
        }
        a->pairing_busy = true;
        st_pair_open(&f->session, f->name, f->extra, pair_result, a);
    } else {
        a->pairing_busy = true;
        st_pair_request(&f->session, f->step, pair_result, a);
    }
}

/* Les anciennes URL sans port utilisaient le port HTTPS 443. */
static bool pair_same_origin(const char *old, const char *url)
{
    ge_ds from = {0}, to = {0}, why = {0};
    bool tls;
    bool same = old && !st_hub_check_url(old, strlen(old), &tls, &from, &why) &&
                !st_hub_check_url(url, strlen(url), &tls, &to, &why) &&
                from.s && to.s && !strcmp(from.s, to.s);
    ge_ds_free(&from);
    ge_ds_free(&to);
    ge_ds_free(&why);
    return same;
}

static bool pair_prepare(st_api *a, st_pairing_flow *f, const char *url, bool reset, bool create)
{
    const sj *pin = reset ? nullptr : sj_get(sj_get(a->pair_book, "trust"), url);
    ge_ds old = {0};
    const char *ca = pin ? pair_text(pin, "ca") : nullptr;
    if (!reset && !pin) {
        for (size_t j = 0; j < a->cfg->n_hub; j++) {
            const st_hub_config *h = &a->cfg->hub[j];
            if (!pair_same_origin(h->url, url) || !h->ca_file) continue;
            if (!pair_read_file(a->dir, h->ca_file, &old)) {
                ge_ds_free(&old);
                return false;
            }
            ca = old.s;
            break;
        }
    }
    bool ok = f->np && st_pair_init(&f->session, a->base, a->pair_dir, url, ca, pair_bool(pin, "verified"), create);
    ge_ds_free(&old);
    if (!ok) return false;
    pair_status(f, "waiting", "opening", "Connexion au hub…");
    return true;
}

static bool pair_add(st_pairing_flow *f, const char *p, size_t n)
{
    ge_sv id = ge_sv_trim(ge_sv_of(p, n));
    if (!id.n || id.n > 64) return false;
    for (size_t j = 0; j < f->np; j++)
        if (strlen(f->pipelines[j]) == id.n && !memcmp(f->pipelines[j], id.p, id.n)) return true;
    if (f->np == 16) return false;
    char *copy = st_strndup(id.p, id.n);
    if (!copy || strspn(copy, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_.") != id.n) {
        free(copy);
        return false;
    }
    f->pipelines[f->np++] = copy;
    return true;
}

static bool pair_list(st_pairing_flow *f, const sj *ids)
{
    if (!ids || ids->kind != SJ_ARR || sj_len(ids) > 16) return false;
    for (size_t j = 0; j < sj_len(ids); j++) {
        const char *p;
        size_t n;
        if (!sj_as_str(sj_at(ids, j), &p, &n) || !pair_add(f, p, n)) return false;
    }
    return true;
}

static void pair_recover_id(st_pairing_flow *f, const sj *q)
{
    const char *id = pair_text(q, "id");
    if (!strncmp(id, "pr1.", 4) && strlen(id) < sizeof f->session.id &&
        strspn(id, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_.") == strlen(id))
        memcpy(f->session.id, id, strlen(id) + 1);
}

static void pair_recover(st_api *a)
{
    const sj *q = sj_get(a->pair_book, "request");
    if (!q || q->kind != SJ_OBJ) return;
    st_pairing_flow *f = calloc(1, sizeof *f);
    const char *url = pair_text(q, "url"), *expected = pair_text(q, "expected");
    ge_ds norm = {0};
    bool ok = f && strlen(expected) == 64 && pair_list(f, sj_get(q, "pipelines")) &&
              st_pair_address(url, &norm) && !strcmp(norm.s, url);
    ge_ds_free(&norm);
    if (!ok) {
        flow_free(f);
        sj_free(a->pair_book);
        a->pair_book = nullptr;
        return;
    }
    a->flow = f;
    memcpy(f->expected, expected, 65);
    f->replace = pair_bool(q, "replace");
    f->automatic = pair_bool(q, "automatic");
    f->reset_trust = pair_bool(q, "reset_trust");
    f->reopened = pair_bool(q, "reopened");
    if (!pair_prepare(a, f, url, f->reset_trust, false)) {
        /* La disparition de la clé ne rend pas les autres reçus illisibles.
         * Garder le diagnostic jusqu’à l’abandon ou au prochain clic explicite. */
        f->session.origin = st_strdup(url);
        pair_recover_id(f, q);
        pair_stop(a, "error", "key_invalid", "Clé absente ou illisible. Les liaisons existantes sont conservées.");
        return;
    }
    pair_recover_id(f, q);
    f->blocked = pair_time(q, "blocked");
    f->next = f->blocked;
    if (sj_get(q, "decision")) f->decision = sj_clone(sj_get(q, "decision"));
    if (sj_get(q, "hardware")) f->hardware = sj_clone(sj_get(q, "hardware"));
    if (pair_bool(q, "stopped")) {
        f->stopped = true;
        pair_status(f, pair_text(q, "state"), pair_text(q, "message_code"), pair_text(q, "message"));
        return;
    }
    if (sj_get(q, "receipts")) {
        f->receipts = sj_clone(sj_get(q, "receipts"));
        if (pair_installed(a, f)) {
            if (f->session.id[0]) {
                f->installed = true;
                f->step = ST_CONFIRM;
                pair_status(f, "confirming", "confirming", "Réglages enregistrés. Confirmation en cours.");
                return;
            }
            f->replace = true;
            if (!st_config_fingerprint(a->cfg, f->expected)) f->expected[0] = 0;
        }
        sj_free(f->receipts);
        f->receipts = nullptr;
    }
    /* L’ancien identifiant ne sert qu’à un éventuel retrait. ST_OPEN en crée un nouveau. */
    f->step = ST_OPEN;
}

static void pair_renew(st_api *a, int64_t now)
{
    if (!a->cfg->n_hub || st_write_permit_taken() || now < pair_time(a->pair_book, "renew_after")) return;
    const sj *links = sj_get(a->pair_book, "links");
    if (!links || links->kind != SJ_OBJ || !links->o.n) return;
    const char *url = nullptr;
    st_pairing_flow *f = nullptr;
    for (size_t j = 0; j < a->cfg->n_hub; j++) {
        const st_hub_config *h = &a->cfg->hub[j];
        const char *id = pair_pipeline(a->cfg, h);
        const sj *link = sj_get(links, id);
        st_hub_link *client = st_shared_hub_link(a->shared, j);
        if (!link || pair_bool(link, "halt") || !st_hub_link_401(client) ||
            !h->url || (url && strcmp(url, h->url)) || !pair_matches(a, h, link) ||
            !sj_get(sj_get(a->pair_book, "trust"), h->url)) continue;
        /* Laisser arriver les réponses simultanées des autres chaînes du même hub. */
        if (!a->pair_collect_at) a->pair_collect_at = now + 3000;
        if (now < a->pair_collect_at) return;
        if (!f) f = calloc(1, sizeof *f);
        if (!f || !pair_add(f, id, strlen(id))) {
            flow_free(f);
            return;
        }
        url = h->url;
    }
    a->pair_collect_at = 0;
    if (!f) return;
    if (!st_config_fingerprint(a->cfg, f->expected)) {
        flow_free(f);
        return;
    }
    f->replace = f->automatic = true;
    a->flow = f;
    if (!pair_prepare(a, f, url, false, false)) {
        f->session.origin = st_strdup(url);
        pair_stop(a, "error", "key_invalid", "Clé absente ou illisible. Les liaisons existantes sont conservées.");
    } else if (!pair_save(a)) pair_stop(a, "error", "storage", "Impossible d’enregistrer le renouvellement.");
}

static void pair_tick(evutil_socket_t fd, short events, void *arg)
{
    (void)fd;
    (void)events;
    st_api *a = arg;
    if (a->pairing_busy || !a->pair_book) return;
    int64_t now = st_now_ms();
    if (!a->flow && st_pair_clock_ok()) pair_renew(a, now);
    if (a->flow && now >= a->flow->next) pair_run(a);
}

static void pair_boot(st_api *a)
{
    if (!a->base) return;
    /* Avec « --config station.toml » le dossier est relatif, et les fichiers privés refusent
     * un chemin sans dossier parent. */
    a->pair_dir = *a->dir == '/' ? st_strdup(a->dir) : realpath(a->dir, nullptr);
    if (!a->pair_dir) {
        fprintf(stderr, "Liaison suspendue. Dossier des réglages illisible.\n");
        return;
    }
    ge_ds path = {0}, data = {0};
    st_ds_printf(&path, "%s/.station-liaison.json", a->pair_dir);
    int rc = path.oom ? -ENOMEM : st_cf_read_secret(path.s, 1024 * 1024, &data);
    if (!rc) a->pair_book = sj_parse(data.s, data.len);
    else if (rc == -ENOENT) {
        a->pair_book = sj_obj();
        if (!sj_set(a->pair_book, "trust", sj_obj()) || !sj_set(a->pair_book, "links", sj_obj())) {
            sj_free(a->pair_book);
            a->pair_book = nullptr;
        }
    }
    ge_ds_free(&path);
    ge_ds_free(&data);
    const sj *trust = sj_get(a->pair_book, "trust"), *links = sj_get(a->pair_book, "links");
    if (!trust || trust->kind != SJ_OBJ || !links || links->kind != SJ_OBJ) {
        sj_free(a->pair_book);
        a->pair_book = nullptr;
    } else pair_recover(a);
    if (!a->pair_book) {
        fprintf(stderr, "Liaison suspendue. Fichier de confiance illisible.\n");
        return;
    }
    a->pair_timer = event_new(a->base, -1, EV_PERSIST, pair_tick, a);
    struct timeval interval = {1, 0};
    if (a->pair_timer && event_add(a->pair_timer, &interval)) {
        event_free(a->pair_timer);
        a->pair_timer = nullptr;
    }
}

static void pair_begin(ctx_t *c, st_resp *out, const sj *v, const sf_value *b)
{
    st_api *a = c->a;
    const sj *pl = sj_get(v, "pipelines");
    ge_ds url = {0};
    st_pairing_flow *f = calloc(1, sizeof *f);
    if (!f) err(out, 500, "internal", "mémoire épuisée", true);
    else if (a->pairing_busy) err(out, 409, "pairing_busy", "appairage en cours", true);
    else if (a->flow) err(out, 409, "pairing_exists", "annulez la demande précédente", false);
    else if (!a->pair_book || !a->pair_timer) err(out, 503, "unavailable", "liaison indisponible", false);
    else if (strlen(b[0].s) != b[0].sn || !st_pair_address(b[0].s, &url))
        err(out, 422, "hub_address_invalid", "adresse du hub illisible", false);
    else if ((pl && !pair_list(f, pl)) || (b[1].s && b[1].sn && !pair_add(f, b[1].s, b[1].sn)) || !f->np)
        err(out, 422, "pipeline_invalid", "cocher au moins un récepteur branché", false);
    else {
        sj *snap = st_shared_snapshot(a->shared, st_now_ms());
        bool linked = false, missing = !snap;
        for (size_t j = 0; j < f->np; j++) {
            missing |= unplugged(a->cfg, snap, f->pipelines[j]);
            for (size_t k = 0; k < a->cfg->n_hub; k++)
                linked |= !strcmp(f->pipelines[j], pair_pipeline(a->cfg, &a->cfg->hub[k]));
        }
        sj_free(snap);
        f->replace = b[2].b;
        f->reset_trust = b[3].b;
        if (missing) err(out, 422, "pipeline_invalid", "récepteur absent ou inconnu", false);
        else if (linked && !f->replace)
            err(out, 409, "replace_confirmation_required", "confirmez le remplacement de la liaison", false);
        else if (!st_config_fingerprint(a->cfg, f->expected))
            err(out, 422, "config_invalid", "vérifiez les réglages et les récepteurs", false);
        else if (!pair_prepare(a, f, url.s, b[3].b, true))
            err(out, 500, "pairing_key", "clé ou autorité indisponible", false);
        else if ((f->reply = later_new(c, out))) {
            a->flow = f;
            f = nullptr;
            st_pair_remember(a->dir, url.s);
            if (!pair_save(a)) pair_stop(a, "error", "storage", "Impossible de conserver la demande.");
            else pair_run(a);
        }
    }
    flow_free(f);
    ge_ds_free(&url);
}

static void pairing_start(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"url", SF_STRING, false}, {"pipeline", SF_STRING, true},
                                 {"replace", SF_BOOL, true}, {"reset_trust", SF_BOOL, true}};
    sf_value b[4];
    sj *v;
    if (!json_value(c, "PairingStart", F, 4, b, &v, out)) return;
    static const char *const OK[] = {"url", "pipeline", "pipelines", "code", "replace", "reset_trust"};
    const sj *pl = sj_get(v, "pipelines");
    bool pl_ok = !pl || pl->kind == SJ_ARR;
    for (size_t j = 0; pl_ok && pl && j < pl->a.n; j++) pl_ok = pl->a.v[j]->kind == SJ_STR;
    if (!pl_ok) data_refused(out, "pipelines: invalid type");
    else if (known_fields(v, OK, 6, out) && !need_login(c, out)) {
        if (!ge_sv_trim(ge_sv_of(b[0].s, b[0].sn)).n)
            err(out, 422, "hub_address_missing", "adresse du hub manquante", false);
        else pair_begin(c, out, v, b);
    }
    sj_free(v);
    st_serde_values_free(b, 4);
}

static void pairing_poll(ctx_t *c, st_resp *out)
{
    if (!pairing_action(c, out)) return;
    st_api *a = c->a;
    st_pairing_flow *f = a->flow;
    int64_t now = st_now_ms();
    if (!f) err(out, 404, "no_pairing", "aucune demande", false);
    else if (!f->stopped && !a->pairing_busy && now >= f->blocked &&
             (now >= f->next || (f->step == ST_POLL && now - f->last >= 3000))) {
        f->reply = later_new(c, out);
        if (f->reply) pair_run(a);
    } else {
        json_resp(out, 200, pair_view(f));
        hdr(out, "cache-control", "no-store");
    }
}

/* Rien à retirer : demande jamais numérotée, close par le hub, ou liaison déjà écrite. */
static bool pair_closed(const st_pairing_flow *f)
{
    return !f->session.id[0] || f->installed || !strcmp(f->message_code, "confirmation_failed") ||
           (f->stopped && (!strcmp(f->state, "refused") || !strcmp(f->state, "expired") || !strcmp(f->state, "cancelled")));
}

static void pairing_cancel(ctx_t *c, st_resp *out)
{
    if (!pairing_action(c, out)) return;
    st_api *a = c->a;
    st_pairing_flow *f = a->flow;
    if (!f) json_resp(out, 200, sj_parse("{\"state\":\"cancelled\"}", 21));
    else if (a->pairing_busy) err(out, 409, "pairing_busy", "appairage en cours", true);
    else if (f->installed && !f->stopped)
        err(out, 409, "already_saved", "liaison enregistrée, confirmation en attente", true);
    else if ((f->reply = later_new(c, out))) {
        for (size_t j = 0; f->automatic && j < f->np; j++) {
            sj *link = sj_get_mut(sj_get_mut(a->pair_book, "links"), f->pipelines[j]);
            if (link) (void)sj_set(link, "halt", sj_bool(true));
        }
        if (pair_closed(f)) pair_drop(a, ST_PAIR_OK);
        else if (!strcmp(f->message_code, "identity") || st_now_ms() < f->blocked) pair_drop(a, ST_PAIR_STOP);
        else {
            /* Un seul envoi, cinq secondes au plus, même après un arrêt. */
            f->dropped = f->stopped;
            a->pairing_busy = true;
            f->step = ST_WITHDRAW;
            st_pair_request(&f->session, ST_WITHDRAW, pair_result, a);
        }
    }
}

static void pairing_discover(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    /* Compatibilité de route, aucune recherche sur le réseau. */
    sj *v = st_pair_hint(c->a->dir, c->a->cfg);
    if (v && sj_set(v, "found", sj_arr())) json_resp(out, 200, v);
    else sj_free(v);
}

static void pairing_restart(ctx_t *c, st_resp *out)
{
    if (!pairing_action(c, out) || reglage_en_cours(c, out)) return;
    st_api *a = c->a;
    if (a->pairing_busy) {
        err(out, 409, "pairing_busy", "appairage en cours", true);
        return;
    }
    if (!(a->flow && a->flow->installed)) {
        err(out, 409, "not_saved", "aucune liaison enregistrée", false);
        return;
    }
    fprintf(stderr, "appairage enregistré : redémarrage demandé sans accusé de confirmation du hub\n");
    restart_later(a, "liaison au hub enregistrée");
    sj *o = sj_obj();
    if (o && sj_set(o, "state", sj_str("saved_confirmation_unknown")) && sj_set(o, "restart_in_s", sj_u64(2)))
        json_resp(out, 200, o);
    else
        sj_free(o);
}

/* ---- /api/receiver/webui (webrelay.rs) ------------------------------------------------------ */
static void webui_status(ctx_t *c, st_resp *out)
{
    (void)c;
    json_resp(out, 200, st_webrelay_status());
    hdr(out, "cache-control", "no-store");
}

static void webui_opened(void *arg, sj *v, const char *e)
{
    st_later *l = arg;
    st_resp out = {0};
    if (v)
        json_resp(&out, 202, v);
    else
        err(&out, 422, "webui_refused", e, false);
    later_finish(l, &out);
}

static void webui_open(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"target", SF_OPT_STRING, true}};
    sf_value b[1];
    sj *v;
    if (!json_value(c, "WebUiOpen", F, 1, b, &v, out)) return;
    const sj *mv = sj_get(v, "minutes");
    uint64_t minutes = 30;
    bool ok = !mv || mv->kind == SJ_NULL || (mv->kind == SJ_U64 && sj_as_u64(mv, &minutes));
    if (!ok) {
        data_refused(out, "minutes: invalid type");
    } else if (!need_login(c, out)) {
        if (!c->a->base) {
            err(out, 503, "unavailable", "boucle absente", true);
        } else {
            st_later *l = later_new(c, out);
            const char *t = b[0].present && !b[0].is_null && ge_sv_trim(ge_sv_of(b[0].s, b[0].sn)).n ? b[0].s : "192.168.3.1:80";
            if (l) st_webrelay_open(c->a->base, t, c->r->peer_ip, minutes, webui_opened, l);
        }
    }
    sj_free(v);
    st_serde_values_free(b, 1);
}

static void webui_close(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"action", SF_STRING, true}};
    sf_value b[1];
    if (!json_extract(c->r, "ActionOnly", F, 1, b, out)) return;
    st_serde_values_free(b, 1);
    if (need_login(c, out)) return;
    st_webrelay_close();
    json_resp(out, 200, st_webrelay_status());
}
